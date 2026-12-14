#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "TestSupport.h"
#include "SpeechSynth.h"
#include <thread>
#include <memory>
#include <limits>
#include <new>

// Count C++ allocations only inside the current thread's audio callback.
thread_local bool audioAllocationGuard = false;
thread_local size_t audioAllocations = 0;
void* operator new (size_t size) { if (audioAllocationGuard) ++audioAllocations; if (auto* p = std::malloc (size ? size : 1)) return p; throw std::bad_alloc(); }
void* operator new[] (size_t size) { return ::operator new (size); }
void operator delete (void* p) noexcept { std::free (p); }
void operator delete[] (void* p) noexcept { std::free (p); }
void operator delete (void* p, size_t) noexcept { std::free (p); }
void operator delete[] (void* p, size_t) noexcept { std::free (p); }

struct DoppelgangerProcessorTestAccess
{
    static void tick (DoppelgangerProcessor& p) { p.timerCallback(); }
    static int interval (DoppelgangerProcessor& p) { return p.getTimerInterval(); }
    static float takeLufs (DoppelgangerProcessor& p) { return p.takeLufs.load(); }
    static float calibrationGain (DoppelgangerProcessor& p) { return p.calibDb.load(); }
    static bool workerReady (DoppelgangerProcessor& p)
    {
        const juce::ScopedLock sl (p.calibWorker.lock);
        return p.calibWorker.hasResult;
    }
    static void repeatCalibration (DoppelgangerProcessor& p)
    {
        DoppelgangerProcessor::CalibrationWorker::Request r;
        r.audio = p.calibAudio; r.fs = p.currentFs; r.bank = p.designedBank;
        r.params.takeLufs = p.takeLufs.load(); r.learnedLowcutHz = p.learnedWithLowcut;
        r.id = p.calibRequestId;
        p.calibWorker.submit (std::move (r));
    }
};
void process (DoppelgangerProcessor& p, juce::AudioBuffer<float>& b)
{
    juce::MidiBuffer midi;
    audioAllocationGuard = ! p.isNonRealtime(); // synchronous offline filter design may allocate; real-time may not
    p.processBlock (b, midi);
    audioAllocationGuard = false;
    CHECK (audioAllocations == 0);
    for (int c = 0; c < b.getNumChannels(); ++c)
        for (int i = 0; i < b.getNumSamples(); ++i) CHECK (std::isfinite (b.getSample (c, i)));
}
void feed (DoppelgangerProcessor& p, double fs, double seconds, bool tick = true)
{
    auto x = voice (fs, seconds);
    juce::AudioBuffer<float> b (2, 512);
    for (size_t off = 0; off < x.size(); off += 512)
    {
        const int n = (int) std::min ((size_t) 512, x.size() - off);
        b.setSize (2, n, false, false, true);
        for (int c = 0; c < 2; ++c) std::copy_n (x.data() + off, n, b.getWritePointer (c));
        process (p, b);
        if (tick) DoppelgangerProcessorTestAccess::tick (p);
    }
}
void stateAndLearning()
{
    auto p = std::make_unique<DoppelgangerProcessor>(); p->prepareToPlay (48000, 128);
    p->startLearning(); feed (*p, 48000, 5); p->finishLearning();
    auto learned = p->getDisplayInfo(); CHECK (learned.profile.valid && learned.profile.speechSeconds >= 4);
    juce::MemoryBlock state; p->getStateInformation (state);
    p->startLearning(); feed (*p, 48000, 0.05); p->finishLearning(); CHECK (p->getDisplayInfo().profile.curveDb == learned.profile.curveDb);
    p->forgetProfile(); CHECK (! p->getDisplayInfo().profile.valid);
    p->setStateInformation (state.getData(), (int) state.getSize());
    CHECK (p->getDisplayInfo().profile.valid);
    CHECK (dop::curveDistanceDb (p->getDisplayInfo().profile.curveDb, learned.profile.curveDb) < 0.001);
    p->startLearning(); feed (*p, 48000, 16); CHECK (p->isLearning());   // fruehestens nach 20 s Sprache
    feed (*p, 48000, 14); CHECK (! p->isLearning()); CHECK (p->wasStoppedAutomatically());
    CHECK (p->getDisplayInfo().profile.speechSeconds >= 19.9f && p->getDisplayInfo().profile.speechSeconds <= 30.5f);   // nicht vor 20 s
    CHECK (p->getDisplayInfo().profile.valid);
    // Overflow must be reported instead of silently saving a biased profile.
    p->startLearning(); feed (*p, 48000, 4, false); DoppelgangerProcessorTestAccess::tick (*p);
    CHECK (! p->isLearning()); CHECK (p->getDisplayInfo().message.isNotEmpty()); CHECK (p->getDisplayInfo().profile.valid);
    // Queued old-generation samples cannot count towards a new take.
    p->startLearning(); feed (*p, 48000, 0.2, false); p->cancelLearning(); p->startLearning();
    DoppelgangerProcessorTestAccess::tick (*p); CHECK (p->learnedSecondsSoFar() == 0); p->cancelLearning();
    p->startLearning(); p->setStateInformation (state.getData(), (int) state.getSize()); CHECK (! p->isLearning());
    // Legacy loudness fields remain optional; malformed curves must not reach the EQ.
    auto xml = juce::AudioProcessor::getXmlFromBinary (state.getData(), (int) state.getSize()); CHECK (xml != nullptr);
    auto tree = juce::ValueTree::fromXml (*xml); auto profile = tree.getChildWithName ("PROFILE");
    profile.removeProperty ("lufs", nullptr); profile.removeProperty ("typical", nullptr);
    auto writeTree = [&] { auto x = tree.createXml(); juce::AudioProcessor::copyXmlToBinary (*x, state); p->setStateInformation (state.getData(), (int) state.getSize()); };
    writeTree(); CHECK (p->getDisplayInfo().needsRelearnForLoudness);
    juce::StringArray values; for (int i = 0; i < dop::kRefGridPoints; ++i) values.add (i == 7 ? "nan" : "0");
    profile.setProperty ("curve", values.joinIntoString (" "), nullptr); writeTree(); CHECK (! p->getDisplayInfo().profile.valid);
    p->setStateInformation ("bad", 3); CHECK (! p->getDisplayInfo().profile.valid);
    p->forgetProfile(); DoppelgangerProcessorTestAccess::tick (*p); CHECK (DoppelgangerProcessorTestAccess::interval (*p) == 200);
    p->startLearning(); CHECK (DoppelgangerProcessorTestAccess::interval (*p) <= 34); p->cancelLearning();
}
void rateAndDisplay()
{
    auto p = std::make_unique<DoppelgangerProcessor>();
    dop::GridCurve in {}, out {};
    for (double fs : { 8000., 22050., 44100., 48000., 96000., 192000. })
    {
        p->prepareToPlay (fs, 31); p->setLiveSpectrumEnabled (true); CHECK (! p->getLiveSpectrum (in, out));
        for (int n : { 0, 1, 7, 31, 512, 8193, 32769 })
        {
            juce::AudioBuffer<float> b (2, n);
            for (int i = 0; i < n; ++i) for (int c = 0; c < 2; ++c) b.setSample (c, i, (float) (0.1 * std::sin (i * 0.1)));
            process (*p, b);
        }
        CHECK (p->getLiveSpectrum (in, out)); CHECK (! p->getLiveSpectrum (in, out));
        p->setLiveSpectrumEnabled (false); feed (*p, fs, 0.2); CHECK (! p->getLiveSpectrum (in, out));
        p->setLiveSpectrumEnabled (true); CHECK (! p->getLiveSpectrum (in, out));
        feed (*p, fs, 0.6); CHECK (p->getLiveSpectrum (in, out));
        for (int j = 0; j < 3; ++j)
        {
            std::unique_ptr<juce::AudioProcessorEditor> editor (p->createEditor());
            editor->setVisible (true); editor->setVisible (false);
        }
        p->setLiveSpectrumEnabled (false);
    }
    auto layout = p->getBusesLayout(); layout.inputBuses.set (0, juce::AudioChannelSet::mono()); layout.outputBuses.set (0, juce::AudioChannelSet::mono());
    CHECK (p->setBusesLayout (layout)); p->prepareToPlay (48000, 512);
    juce::AudioBuffer<float> mono (1, 8193); mono.clear(); process (*p, mono);
}
void concurrentHostAndAudio()
{
    auto p = std::make_unique<DoppelgangerProcessor>(); auto other = std::make_unique<DoppelgangerProcessor>();
    p->prepareToPlay (48000, 512); other->prepareToPlay (22050, 31);
    juce::MemoryBlock state; p->getStateInformation (state);
    std::atomic<bool> stop { false };
    std::thread audio ([&] { juce::AudioBuffer<float> b (2, 512); while (! stop.load()) { for (int c=0;c<2;++c) for (int i=0;i<512;++i) b.setSample(c,i,(float)(0.1*std::sin(i*.1))); process (*p, b); } });
    std::thread secondAudio ([&]
    {
        juce::AudioBuffer<float> b (2, 31);
        while (! stop.load()) { b.clear(); process (*other, b); }
    });
    std::thread host ([&] { for (int i = 0; i < 80; ++i) { juce::MemoryBlock copy; p->getStateInformation(copy); p->setStateInformation(state.getData(), (int)state.getSize()); } });
    dop::GridCurve in {}, out {};
    for (int i = 0; i < 100; ++i)
    {
        p->setLiveSpectrumEnabled (i % 3 != 0); p->getLiveSpectrum (in, out);
        p->startLearning(); DoppelgangerProcessorTestAccess::tick (*p); p->cancelLearning();
        p->setUiProperty ("theme", i % 2);
        CHECK (! other->isLearning() && ! other->getDisplayInfo().profile.valid);
    }
    host.join(); stop = true; audio.join(); secondAudio.join();
}
void fineTuning()
{
    auto learn = []
    {
        auto p = std::make_unique<DoppelgangerProcessor>(); p->prepareToPlay (48000, 128);
        p->startLearning(); feed (*p, 48000, 5); p->finishLearning();
        DoppelgangerProcessorTestAccess::tick (*p);
        return p;
    };
    auto set = [] (DoppelgangerProcessor& p, const char* id, float v)
    { auto* q = p.apvts.getParameter (id); q->setValueNotifyingHost (q->convertTo0to1 (v)); DoppelgangerProcessorTestAccess::tick (p); };

    auto p = learn();
    const float base = DoppelgangerProcessorTestAccess::takeLufs (*p);
    CHECK (base > -99.0f);
    set (*p, "fineDb1", 6.0f);                                               // Band 1 (100 Hz): Testsignal hat dort die meiste Energie
    CHECK (DoppelgangerProcessorTestAccess::takeLufs (*p) == base);          // aus: keine Wirkung
    set (*p, "fineOn", 1.0f);
    const float boosted = DoppelgangerProcessorTestAccess::takeLufs (*p);
    CHECK (boosted > base + 3.0f && boosted < base + 6.5f);
    juce::MemoryBlock state; p->getStateInformation (state);
    set (*p, "fineOn", 0.0f);
    CHECK (std::abs (DoppelgangerProcessorTestAccess::takeLufs (*p) - base) < 1e-4f);
    p->setStateInformation (state.getData(), (int) state.getSize()); DoppelgangerProcessorTestAccess::tick (*p);
    CHECK (p->apvts.getRawParameterValue ("fineOn")->load() > 0.5f);
    CHECK (std::abs (p->apvts.getRawParameterValue ("fineDb1")->load() - 6.0f) < 1e-4f);
    CHECK (std::abs (DoppelgangerProcessorTestAccess::takeLufs (*p) - boosted) < 1e-3f);

    // Projekt aus 1.1.1 (ohne Feinabstimmungs-Parameter) in neuer Instanz: Feinabstimmung aus und flach, gleiche Lautheit
    {
        auto xml = juce::AudioProcessor::getXmlFromBinary (state.getData(), (int) state.getSize()); CHECK (xml != nullptr);
        auto tree = juce::ValueTree::fromXml (*xml);
        for (int i = tree.getNumChildren(); --i >= 0;)
            if (tree.getChild (i).getProperty ("id").toString().startsWith ("fine")) tree.removeChild (i, nullptr);
        juce::MemoryBlock old; auto oldXml = tree.createXml(); juce::AudioProcessor::copyXmlToBinary (*oldXml, old);
        auto fresh = std::make_unique<DoppelgangerProcessor>(); fresh->prepareToPlay (48000, 128);
        fresh->setStateInformation (old.getData(), (int) old.getSize()); DoppelgangerProcessorTestAccess::tick (*fresh);
        CHECK (fresh->apvts.getRawParameterValue ("fineOn")->load() < 0.5f);
        for (int k = 1; k <= dop::kFineBands; ++k) CHECK (fresh->apvts.getRawParameterValue ("fineDb" + juce::String (k))->load() == 0.0f);
        CHECK (fresh->getDisplayInfo().profile.valid);
        CHECK (std::abs (DoppelgangerProcessorTestAccess::takeLufs (*fresh) - base) < 1e-3f);
        // Also load the old project into the already-used, boosted instance.
        p->setStateInformation (old.getData(), (int) old.getSize());
        CHECK (p->apvts.getRawParameterValue ("fineOn")->load() < 0.5f);
        CHECK (p->apvts.getRawParameterValue ("fineDb1")->load() == 0.0f);
    }

    // Ausgang: mit und ohne Feinabstimmung gleich laut, weil die Grundverstaerkung ausgleicht
    auto plain = learn(), tuned = learn();
    for (auto* q : { plain.get(), tuned.get() }) set (*q, "leveler", 0.0f);
    set (*tuned, "fineDb1", 6.0f); set (*tuned, "fineOn", 1.0f);
    plain->waitForCalibration (20000); tuned->waitForCalibration (20000); // new positive trim waits for measured headroom
    CHECK (plain->getDisplayInfo().calibration.trimMeasured && tuned->getDisplayInfo().calibration.trimMeasured);
    feed (*plain, 48000, 2.0); feed (*tuned, 48000, 2.0);
    const float a = plain->getEngine().meterOutLufs.load(), b = tuned->getEngine().meterOutLufs.load();
    // Ohne Ausgleich laege der Ausgang gut 4 dB hoeher. Das Testsignal besteht aus drei Sinustoenen, der unguenstigste Fall
    // fuer die Schaetzung auf dem Spektralgitter (hier 0,6 dB Rest); auf echter Sprache blieb der Rest bei hoechstens 0,5 dB.
    CHECK (a > -60.0f && std::abs (a - b) < 1.0f);
}
void fineMouseTests()
{
    auto processor = std::make_unique<DoppelgangerProcessor>();
    FineNodes nodes (processor->apvts); nodes.setBounds (0, 0, 636, 108);
    const float x = 636 * std::log2 (1000.0f / 40) / std::log2 (20000.0f / 40);
    auto event = [&] (juce::Point<float> p, juce::ModifierKeys mods)
    {
        return juce::MouseEvent (juce::Desktop::getInstance().getMainMouseSource(), p, mods, 1.0f,
            0, 0, 0, 0, &nodes, &nodes, juce::Time::getCurrentTime(), p,
            juce::Time::getCurrentTime(), 1, false);
    };
    const auto point = juce::Point<float> (x, 54);
    juce::MouseWheelDetails wheel {}; wheel.deltaY = 0.2f;
    auto* q = processor->apvts.getRawParameterValue ("fineQ3");
    nodes.mouseWheelMove (event (point, {}), wheel); CHECK (q->load() > 1);
    const float increased = q->load();
    wheel.isReversed = true;
    nodes.mouseWheelMove (event (point, {}), wheel); CHECK (q->load() < increased);
    nodes.mouseWheelMove (event ({ 0, 0 }, {}), wheel); CHECK (q->load() < increased);
    CHECK (processor->apvts.getRawParameterValue ("fineOn")->load() > 0.5f);
    // Clicking off-centre must not jump the node to the cursor.
    const auto press = event (point + juce::Point<float> (5, 4), juce::ModifierKeys::leftButtonModifier);
    nodes.mouseDown (press); nodes.mouseDrag (press); nodes.mouseUp (press);
    CHECK (std::abs (processor->apvts.getRawParameterValue ("fineHz3")->load() - 1000) < 2);
    CHECK (processor->apvts.getRawParameterValue ("fineDb3")->load() == 0);
    auto* db = processor->apvts.getParameter ("fineDb3");
    db->setValueNotifyingHost (db->convertTo0to1 (6));
    nodes.mouseDoubleClick (event ({ x, 30 }, {}));
    CHECK (processor->apvts.getRawParameterValue ("fineDb3")->load() == 0);
}

void matchRange()
{
    auto p = std::make_unique<DoppelgangerProcessor>(); p->prepareToPlay (48000, 128);
    p->startLearning(); feed (*p, 48000, 5); p->finishLearning();
    DoppelgangerProcessorTestAccess::tick (*p);
    auto set = [&] (const char* id, float v) { auto* q = p->apvts.getParameter (id); q->setValueNotifyingHost (q->convertTo0to1 (v)); DoppelgangerProcessorTestAccess::tick (*p); };
    CHECK (std::abs (p->apvts.getRawParameterValue ("matchHigh")->load() - 12000.0f) < 1.0f);   // Standard: bis 12 kHz
    set ("matchLow", 300.0f); set ("matchHigh", 4000.0f);
    const auto c = p->getDisplayInfo().correction;
    for (int i = 0; i < dop::kRefGridPoints; ++i)
        if (dop::kRefGridHz[i] < 230.0f || dop::kRefGridHz[i] > 5100.0f) CHECK (c[(size_t) i] == 0.0f);
    juce::MemoryBlock state; p->getStateInformation (state);
    auto q = std::make_unique<DoppelgangerProcessor>(); q->prepareToPlay (48000, 128);
    q->setStateInformation (state.getData(), (int) state.getSize()); DoppelgangerProcessorTestAccess::tick (*q);
    CHECK (std::abs (q->apvts.getRawParameterValue ("matchLow")->load() - 300.0f) < 1.0f);
    { float md = 0; const auto c2 = q->getDisplayInfo().correction; for (size_t i = 0; i < c.size(); ++i) md = std::max (md, std::abs (c2[i] - c[i])); CHECK (md < 1e-3f); }
}

void channelLearning()
{
    constexpr double fs = 48000;
    auto make = [fs] (int channels)
    {
        auto p = std::make_unique<DoppelgangerProcessor>();
        auto layout = p->getBusesLayout();
        const auto set = channels == 1 ? juce::AudioChannelSet::mono() : juce::AudioChannelSet::stereo();
        layout.inputBuses.set (0, set); layout.outputBuses.set (0, set); CHECK (p->setBusesLayout (layout));
        p->apvts.getParameter ("autopilot")->setValueNotifyingHost (0.0f);   // feste Einstellungen pruefen
        auto* lowcut = p->apvts.getParameter ("lowcut"); lowcut->setValueNotifyingHost (lowcut->convertTo0to1 (20));
        auto* amount = p->apvts.getParameter ("amount"); amount->setValueNotifyingHost (0);
        p->prepareToPlay (fs, 512);
        return p;
    };
    auto learn = [fs] (DoppelgangerProcessor& p, double right)
    {
        p.startLearning(); auto x = voice (fs, 5);
        const int channels = p.getTotalNumInputChannels(); juce::AudioBuffer<float> b (channels, 512);
        for (size_t off = 0; off < x.size(); off += 512)
        {
            const int n = (int) std::min (size_t (512), x.size() - off); b.setSize (channels, n, false, false, true);
            for (int c = 0; c < channels; ++c) for (int i = 0; i < n; ++i)
                b.setSample (c, i, (float) (x[off + (size_t) i] * (c == 0 ? 1 : right)));
            process (p, b); DoppelgangerProcessorTestAccess::tick (p);
        }
        p.finishLearning(); DoppelgangerProcessorTestAccess::tick (p);
        const auto profile = p.getDisplayInfo().profile; CHECK (profile.valid); return profile;
    };
    auto mono = make (1), stereo = make (2);
    const auto m = learn (*mono, 0), s = learn (*stereo, 1);
    CHECK (m.loudnessChannels == 1 && s.loudnessChannels == 2);
    CHECK (std::abs (s.loudnessLufs - m.loudnessLufs - 3.0103f) < .002f);
    CHECK (std::abs (DoppelgangerProcessorTestAccess::takeLufs (*mono) - DoppelgangerProcessorTestAccess::takeLufs (*stereo)) < .002f);
    const auto asymmetric = learn (*stereo, -.5);
    CHECK (std::abs (asymmetric.loudnessLufs - m.loudnessLufs - 10 * std::log10 (1.25)) < .002);
    juce::MemoryBlock state; stereo->getStateInformation (state);
    auto restored = make (1); restored->setStateInformation (state.getData(), (int) state.getSize());
    CHECK (restored->getDisplayInfo().profile.loudnessChannels == 2);
    CHECK (std::abs (DoppelgangerProcessorTestAccess::takeLufs (*restored) - DoppelgangerProcessorTestAccess::takeLufs (*stereo)) < .002f);
    auto xml = juce::AudioProcessor::getXmlFromBinary (state.getData(), (int) state.getSize()); CHECK (xml != nullptr);
    auto tree = juce::ValueTree::fromXml (*xml); auto pt = tree.getChildWithName ("PROFILE");
    pt.removeProperty ("loudnessChannels", nullptr);
    pt.setProperty ("lufs", asymmetric.loudnessLufs - 3.0103f, nullptr); // old mono-equivalent representation
    auto legacy = tree.createXml(); juce::AudioProcessor::copyXmlToBinary (*legacy, state);
    restored->setStateInformation (state.getData(), (int) state.getSize());
    CHECK (restored->getDisplayInfo().profile.valid && restored->getDisplayInfo().profile.loudnessChannels == 1);
    CHECK (std::abs (DoppelgangerProcessorTestAccess::takeLufs (*restored) - DoppelgangerProcessorTestAccess::takeLufs (*stereo)) < .002f);
}
// Autopilot: nach dem Lernen stellt er Angleichung und Lowcut ein, misst die Kette nach, und die Spur landet auf dem Ziel
void autopilotProcessor()
{
    constexpr double fs = 48000;
    auto measure = [fs] (DoppelgangerProcessor& p, double seconds)
    {
        p.getEngine().resetIntegrated();
        p.getEngine().resetLeveler();   // wie beim Wiedergabestart
        feed (p, fs, seconds, false);
        return p.getEngine().meterIntLufs.load();
    };
    auto setParam = [] (DoppelgangerProcessor& p, const char* id, float v)
    { auto* q = p.apvts.getParameter (id); q->setValueNotifyingHost (q->convertTo0to1 (v)); };

    auto p = std::make_unique<DoppelgangerProcessor>(); p->prepareToPlay (fs, 512);
    CHECK (p->isAutopilotOn());   // Standard: an
    setParam (*p, "deess", 100);  // starker De-Esser verschiebt die Lautheit, die Nachmessung muss das ausgleichen
    p->startLearning(); feed (*p, fs, 12); p->finishLearning();
    DoppelgangerProcessorTestAccess::tick (*p);   // uebernimmt die Autopilot-Einstellungen
    DoppelgangerProcessorTestAccess::tick (*p);
    auto info = p->getDisplayInfo();
    CHECK (info.profile.valid && info.autopilot);
    const float amount = p->apvts.getRawParameterValue ("amount")->load();
    const float lowcut = p->apvts.getRawParameterValue ("lowcut")->load();
    CHECK (amount == std::round (100 * dop::autopilot::suggestAmount (info.profile.curveDb, info.effectiveRegister, lowcut, 20, 12000)));
    CHECK (lowcut == dop::autopilot::suggestLowcut (info.profile.pitchHz, 80));
    CHECK (info.colourAfterDb < info.colourBeforeDb);
    p->waitForCalibration (20000);
    info = p->getDisplayInfo();
    CHECK (info.calibration.ok && info.calibrationCurrent && ! info.calibrationPending && info.canRecalibrate);
    CHECK (std::abs (info.calibration.outLufs + 23.0f) <= 0.05f);
    CHECK (info.calibration.peakDb <= -0.99f);
    // Wiedergabe derselben Art von Material: integrierte Lautheit am Ausgang trifft das Ziel
    const float onTarget = measure (*p, 12);
    CHECK (std::abs (onTarget + 23.0f) <= 0.1f);

    // Ziel aendern: neue Nachmessung, Ausgang folgt
    setParam (*p, "target", -18); DoppelgangerProcessorTestAccess::tick (*p);
    p->waitForCalibration (20000);
    info = p->getDisplayInfo();
    CHECK (info.calibrationCurrent && std::abs (info.calibration.outLufs + 18.0f) <= 0.05f);
    CHECK (std::abs (measure (*p, 12) + 18.0f) <= 0.1f);

    // Projekt speichern/laden: Nachmessung bleibt erhalten, ohne erneut zu lernen
    juce::MemoryBlock state; p->getStateInformation (state);
    // Derselbe Zustand in dieselbe Instanz (Undo, Preset-Vergleich): gelerntes Audio bleibt, Nachmessung weiter moeglich
    p->setStateInformation (state.getData(), (int) state.getSize()); DoppelgangerProcessorTestAccess::tick (*p);
    CHECK (p->getDisplayInfo().canRecalibrate && p->getDisplayInfo().calibration.ok);
    auto q = std::make_unique<DoppelgangerProcessor>(); q->prepareToPlay (fs, 512);
    q->setStateInformation (state.getData(), (int) state.getSize()); DoppelgangerProcessorTestAccess::tick (*q);
    auto qi = q->getDisplayInfo();
    CHECK (qi.calibration.ok && qi.calibrationCurrent && ! qi.canRecalibrate);
    CHECK (std::abs (qi.calibration.calibDb - info.calibration.calibDb) < 1e-3f);
    CHECK (std::abs (measure (*q, 12) + 18.0f) <= 0.1f);
    setParam (*q, "leveler", 10); DoppelgangerProcessorTestAccess::tick (*q);
    CHECK (! q->getDisplayInfo().calibrationCurrent);   // geaendert, ohne gelerntes Audio nicht nachmessbar

    // Autopilot aus: bisheriges Verhalten, Regler bleiben wie eingestellt, keine Nachkorrektur
    auto r = std::make_unique<DoppelgangerProcessor>(); r->prepareToPlay (fs, 512);
    setParam (*r, "autopilot", 0); setParam (*r, "amount", 33); setParam (*r, "lowcut", 60);
    r->startLearning(); feed (*r, fs, 12); r->finishLearning();
    DoppelgangerProcessorTestAccess::tick (*r); DoppelgangerProcessorTestAccess::tick (*r);
    CHECK (r->apvts.getRawParameterValue ("amount")->load() == 33 && r->apvts.getRawParameterValue ("lowcut")->load() == 60);
    r->waitForCalibration (500);
    CHECK (! r->getDisplayInfo().calibrationCurrent && ! r->getDisplayInfo().autopilot);

    // Fehler aus 1.9: Regler geaendert und gespeichert, bevor die neue Nachmessung fertig ist. Nach dem Laden darf die
    // alte Messung nicht als geprueft gelten (sie gehoert zu anderen Einstellungen).
    {
        setParam (*p, "leveler", 90); DoppelgangerProcessorTestAccess::tick (*p);   // Nachmessung noch nicht fertig
        CHECK (! p->getDisplayInfo().calibrationCurrent);
        juce::MemoryBlock early; p->getStateInformation (early);
        auto loaded = std::make_unique<DoppelgangerProcessor>(); loaded->prepareToPlay (fs, 512);
        loaded->setStateInformation (early.getData(), (int) early.getSize()); DoppelgangerProcessorTestAccess::tick (*loaded);
        CHECK (loaded->getDisplayInfo().calibration.ok && ! loaded->getDisplayInfo().calibrationCurrent);
        // fertig gemessen und dann gespeichert: nach dem Laden geprueft
        p->waitForCalibration (20000);
        CHECK (p->getDisplayInfo().calibrationCurrent);
        juce::MemoryBlock done; p->getStateInformation (done);
        auto loaded2 = std::make_unique<DoppelgangerProcessor>(); loaded2->prepareToPlay (fs, 512);
        loaded2->setStateInformation (done.getData(), (int) done.getSize()); DoppelgangerProcessorTestAccess::tick (*loaded2);
        CHECK (loaded2->getDisplayInfo().calibrationCurrent);
        CHECK (std::abs (measure (*loaded2, 12) - loaded2->getDisplayInfo().calibration.outLufs) <= 0.1f);
        // Projekt ohne Fingerabdruck (aus 1.8/1.9): Messung bleibt wirksam, gilt aber nicht als geprueft
        auto xml = juce::AudioProcessor::getXmlFromBinary (done.getData(), (int) done.getSize());
        CHECK (xml != nullptr);
        if (auto* prof = xml->getChildByName ("PROFILE")) prof->removeAttribute ("calibKey");
        juce::MemoryBlock old; juce::AudioProcessor::copyXmlToBinary (*xml, old);
        auto loaded3 = std::make_unique<DoppelgangerProcessor>(); loaded3->prepareToPlay (fs, 512);
        loaded3->setStateInformation (old.getData(), (int) old.getSize()); DoppelgangerProcessorTestAccess::tick (*loaded3);
        CHECK (loaded3->getDisplayInfo().calibration.ok && ! loaded3->getDisplayInfo().calibrationCurrent);
    }

    // Fehler aus 1.9: Lowcut nach dem Lernen geaendert. Die Nachmessung muss den neuen Lowcut auf das ungefilterte
    // Eingangssignal rechnen, sonst weicht der Ausgang vom gemeldeten Wert ab.
    for (float newLowcut : { 150.0f, 40.0f })
    {
        setParam (*p, "lowcut", newLowcut); DoppelgangerProcessorTestAccess::tick (*p);
        p->waitForCalibration (20000);
        const auto li = p->getDisplayInfo();
        CHECK (li.calibrationCurrent && std::abs (li.calibration.outLufs + 18.0f) <= 0.05f);
        const float live = measure (*p, 12);
        CHECK (std::abs (live + 18.0f) <= 0.1f);
    }

    // Vergessen raeumt alles ab
    p->forgetProfile(); DoppelgangerProcessorTestAccess::tick (*p);
    info = p->getDisplayInfo();
    CHECK (! info.profile.valid && ! info.calibration.ok && ! info.canRecalibrate);

    // Leise, saubere Aufnahme (30 dB unter normal, etwa -54 LUFS): Lernen wird fertig, Ausgang landet trotzdem auf dem Ziel
    {
        auto quiet = std::make_unique<DoppelgangerProcessor>(); quiet->prepareToPlay (fs, 512);
        auto feedQuiet = [&] (bool tick)
        {
            auto x = voice (fs, 26); juce::AudioBuffer<float> b (2, 512);
            for (size_t off = 0; off < x.size(); off += 512)
            {
                const int n = (int) std::min ((size_t) 512, x.size() - off); b.setSize (2, n, false, false, true);
                for (int ch = 0; ch < 2; ++ch) for (int i = 0; i < n; ++i) b.setSample (ch, i, x[off + (size_t) i] * 0.0316f);
                process (*quiet, b); if (tick) DoppelgangerProcessorTestAccess::tick (*quiet);
            }
        };
        quiet->startLearning(); feedQuiet (true);
        CHECK (! quiet->isLearning());   // von selbst fertig geworden
        DoppelgangerProcessorTestAccess::tick (*quiet); DoppelgangerProcessorTestAccess::tick (*quiet);
        quiet->waitForCalibration (20000);
        const auto quietInfo = quiet->getDisplayInfo();
        CHECK (quietInfo.profile.valid && quietInfo.calibrationCurrent && std::abs (quietInfo.calibration.outLufs + 23.0f) <= 0.05f);
        quiet->getEngine().resetIntegrated(); quiet->getEngine().resetLeveler();
        feedQuiet (false);
        CHECK (std::abs (quiet->getEngine().meterIntLufs.load() + 23.0f) <= 0.1f);
    }

    // Uebersteuerung am Eingang wird beim Lernen gezaehlt
    auto c = std::make_unique<DoppelgangerProcessor>(); c->prepareToPlay (fs, 512);
    c->startLearning();
    {
        auto x = voice (fs, 6); juce::AudioBuffer<float> b (2, 512);
        for (size_t off = 0; off < x.size(); off += 512)
        {
            const int n = (int) std::min ((size_t) 512, x.size() - off); b.setSize (2, n, false, false, true);
            for (int ch = 0; ch < 2; ++ch) for (int i = 0; i < n; ++i) b.setSample (ch, i, juce::jlimit (-1.0f, 1.0f, x[off + (size_t) i] * 12.0f));
            process (*c, b); DoppelgangerProcessorTestAccess::tick (*c);
        }
    }
    c->finishLearning();
    CHECK (c->getDisplayInfo().profile.clippedSamples > 100);
}

// Automatischer De-Esser im Prozessor: nach dem Lernen gewaehlt, danach Lautheit neu nachgemessen
void deesserAutopilotProcessor()
{
    using DC = dop::autopilot::DeesserChoice;
    constexpr double fs = 48000;
    auto learnWith = [fs] (const SpeechOptions& o, bool autopilot)
    {
        auto p = std::make_unique<DoppelgangerProcessor>(); p->prepareToPlay (fs, 512);
        if (! autopilot) p->apvts.getParameter ("autopilot")->setValueNotifyingHost (0.0f);
        const auto x = synthSpeech (fs, 20.0, o);
        p->startLearning();
        juce::AudioBuffer<float> b (2, 512);
        for (size_t off = 0; off < x.size(); off += 512)
        {
            const int n = (int) std::min ((size_t) 512, x.size() - off); b.setSize (2, n, false, false, true);
            for (int c = 0; c < 2; ++c) std::copy_n (x.data() + off, n, b.getWritePointer (c));
            process (*p, b); DoppelgangerProcessorTestAccess::tick (*p);
        }
        if (p->isLearning()) p->finishLearning();
        p->waitForCalibration (30000);
        return p;
    };
    auto param = [] (DoppelgangerProcessor& p, const char* id) { return p.apvts.getRawParameterValue (id)->load(); };

    // Scharfe S-Laute: angewandt, Werte gesetzt, Lautheit danach mit diesen Werten geprueft
    {
        SpeechOptions o; o.sibDb = -3.0;
        auto p = learnWith (o, true);
        const auto i = p->getDisplayInfo();
        CHECK (i.deesser.decision == DC::kApplied && i.deesser.amount > 0.0f);
        CHECK (param (*p, "deessOn") > 0.5f && param (*p, "deess") == std::round (i.deesser.amount * 100.0f));
        CHECK (std::abs (param (*p, "deessFreq") - i.deesser.freqHz) < 10.0f);
        CHECK (i.calibrationCurrent && std::abs (i.calibration.outLufs + 23.0f) <= 0.05f);
        // Speichern/Laden: Bericht bleibt erhalten, Einstellung ebenso
        juce::MemoryBlock state; p->getStateInformation (state);
        auto q = std::make_unique<DoppelgangerProcessor>(); q->prepareToPlay (fs, 512);
        q->setStateInformation (state.getData(), (int) state.getSize()); DoppelgangerProcessorTestAccess::tick (*q);
        const auto qi = q->getDisplayInfo();
        CHECK (qi.deesser.decision == DC::kApplied && qi.deesser.events == i.deesser.events);
        CHECK (std::abs (qi.deesser.amount - i.deesser.amount) < 1e-4f && param (*q, "deess") == param (*p, "deess"));
        CHECK (qi.calibrationCurrent);
    }
    // Unauffaellige S-Laute: Staerke 0, De-Esser bleibt an, bearbeitet aber nichts
    {
        SpeechOptions o; o.sibDb = -18.0;
        auto p = learnWith (o, true);
        const auto i = p->getDisplayInfo();
        CHECK (i.deesser.decision == DC::kNotNeeded && param (*p, "deess") == 0.0f && param (*p, "deessOn") > 0.5f);
        CHECK (std::abs (param (*p, "deessFreq") - 5500.0f) < 1.0f);   // Frequenz unberuehrt
        CHECK (i.calibrationCurrent);
    }
    // Fluestern: unzureichend, sichere Neutralstellung (0 %, Frequenz unveraendert)
    {
        SpeechOptions o; o.whisper = true; o.sibDb = 0.0;
        auto p = learnWith (o, true);
        const auto i = p->getDisplayInfo();
        CHECK (i.deesser.decision == DC::kInsufficient && i.deesser.reason == DC::kNoVoicedSpeech);
        CHECK (param (*p, "deess") == 0.0f && std::abs (param (*p, "deessFreq") - 5500.0f) < 1.0f);
    }
    // Autopilot aus: keine Analyse, nichts veraendert
    {
        SpeechOptions o; o.sibDb = 0.0;
        auto p = learnWith (o, false);
        CHECK (p->getDisplayInfo().deesser.decision == DC::kNone && param (*p, "deess") == 25.0f);
    }
}

// Stereo-Nachmessung durch den echten Prozessorpfad (Audio-Thread, Queue, Learner, Worker): Bei hohem Ziel und
// stark eingreifendem Spitzenschutz muss die Nachmessung zum Stereo-Ausgang passen. Frueher wurde 0,5*(L+R)
// einkanalig nachgerechnet; bei L=R lag der Ausgang dann fast 1 LU ueber der gemeldeten Lautheit.
void stereoCalibrationProcessor()
{
    constexpr double fs = 48000;
    auto x = voice (fs, 12);
    for (size_t i = 0; i < x.size(); ++i)   // kurze, starke Plosiv-Spitzen
    {
        const double t = std::fmod (i / fs, 0.2);
        if (t < 0.006) x[i] += (float) (0.95 * std::exp (-t / 0.0015) * std::sin (2.0 * dop::kPi * 120.0 * t));
    }
    auto play = [&] (DoppelgangerProcessor& p, double right, bool tick)
    {
        juce::AudioBuffer<float> b (2, 512);
        for (size_t off = 0; off < x.size(); off += 512)
        {
            const int n = (int) std::min ((size_t) 512, x.size() - off);
            b.setSize (2, n, false, false, true);
            for (int i = 0; i < n; ++i) { b.setSample (0, i, x[off + (size_t) i]); b.setSample (1, i, (float) (right * x[off + (size_t) i])); }
            process (p, b);
            if (tick) DoppelgangerProcessorTestAccess::tick (p);
        }
    };
    for (double right : { 1.0, -0.5 })
    {
        auto p = std::make_unique<DoppelgangerProcessor>(); p->prepareToPlay (fs, 512);
        CHECK (p->getTotalNumInputChannels() == 2 && p->isAutopilotOn());
        auto* target = p->apvts.getParameter ("target"); target->setValueNotifyingHost (target->convertTo0to1 (-16));
        p->startLearning(); play (*p, right, true);
        if (p->isLearning()) p->finishLearning();
        DoppelgangerProcessorTestAccess::tick (*p); DoppelgangerProcessorTestAccess::tick (*p);
        for (auto pair : { std::pair<const char*, float> { "preparation", 0 }, { "guardMode", 0 }, { "leveler", 50 } })
        { auto* control = p->apvts.getParameter (pair.first); control->setValueNotifyingHost (control->convertTo0to1 (pair.second)); }
        p->waitForCalibration (30000);
        const auto info = p->getDisplayInfo();
        CHECK (info.profile.valid && info.calibration.ok && info.calibrationCurrent);
        // BS.1770 gating can change the contributing window set discontinuously.
        // Allow 0.1 LU at the target, but keep the independent live/render agreement below at 0.06 LU.
        CHECK (std::abs (info.calibration.outLufs + 16.0f) <= 0.1f);
        p->getEngine().resetIntegrated(); p->getEngine().resetLeveler();
        play (*p, right, false);
        const float out = p->getEngine().meterIntLufs.load();
        if (std::getenv ("DOP_VERBOSE")) std::printf ("Stereo-Prozessor R=%.1f*L: Nachmessung %.2f, Ausgang %.2f LUFS, Schutz %.1f dB\n", right, info.calibration.outLufs, out, info.calibration.guardDb);
        CHECK (std::abs (out - info.calibration.outLufs) <= 0.06f);   // die fruehere einkanalige Nachmessung faellt hier durch
        // Projekt: kanalgetrennte Nachmessung bleibt geprueft; eine aeltere (einkanalig gerechnete) nicht mehr
        juce::MemoryBlock state; p->getStateInformation (state);
        auto loaded = std::make_unique<DoppelgangerProcessor>(); loaded->prepareToPlay (fs, 512);
        loaded->setStateInformation (state.getData(), (int) state.getSize()); DoppelgangerProcessorTestAccess::tick (*loaded);
        CHECK (loaded->getDisplayInfo().calibration.ok && loaded->getDisplayInfo().calibrationCurrent);
        auto xml = juce::AudioProcessor::getXmlFromBinary (state.getData(), (int) state.getSize()); CHECK (xml != nullptr);
        if (auto* prof = xml->getChildByName ("PROFILE")) prof->removeAttribute ("calibPerChannel");
        juce::AudioProcessor::copyXmlToBinary (*xml, state);
        auto old = std::make_unique<DoppelgangerProcessor>(); old->prepareToPlay (fs, 512);
        old->setStateInformation (state.getData(), (int) state.getSize()); DoppelgangerProcessorTestAccess::tick (*old);
        CHECK (old->getDisplayInfo().calibration.ok && ! old->getDisplayInfo().calibrationCurrent);
    }
}

// Host automation must reach the next offline block without servicing the message loop.
void offlineAutomation()
{
    for (double fs : { 44100., 48000. })
    {
        auto source = std::make_unique<DoppelgangerProcessor>(); source->prepareToPlay (fs, 512);
        auto set = [] (DoppelgangerProcessor& p, const char* id, float value)
        { auto* q = p.apvts.getParameter (id); q->setValueNotifyingHost (q->convertTo0to1 (value)); };
        set (*source, "autopilot", 0); set (*source, "amount", 0);
        source->startLearning(); feed (*source, fs, 5); source->finishLearning();
        juce::MemoryBlock state; source->getStateInformation (state);
        auto actual = std::make_unique<DoppelgangerProcessor>(), reference = std::make_unique<DoppelgangerProcessor>();
        for (auto* p : { actual.get(), reference.get() })
        { p->prepareToPlay (fs, 512); p->setStateInformation (state.getData(), (int) state.getSize()); p->setNonRealtime (true); }
        struct Change { const char* id; float value; };
        const Change changes[] { { "amount", 100 }, { "register", 3 }, { "matchLow", 400 }, { "matchHigh", 4000 },
                                 { "fineOn", 1 }, { "fineDb3", 6 }, { "fineHz3", 1600 }, { "fineOn", 0 } };
        const auto input = voice (fs, 0.15);
        for (const auto& change : changes)
        {
            set (*actual, change.id, change.value); set (*reference, change.id, change.value);
            // Control: exactly the same automation, with the message-loop update that the old code required.
            reference->setNonRealtime (false); DoppelgangerProcessorTestAccess::tick (*reference); reference->setNonRealtime (true);
            juce::AudioBuffer<float> a (2, (int) input.size()), b (2, (int) input.size());
            for (int c = 0; c < 2; ++c)
            { std::copy (input.begin(), input.end(), a.getWritePointer (c)); std::copy (input.begin(), input.end(), b.getWritePointer (c)); }
            process (*actual, a); process (*reference, b);
            for (int c = 0; c < 2; ++c) for (int i = 0; i < a.getNumSamples(); ++i)
                CHECK (a.getSample (c, i) == b.getSample (c, i));
        }
    }
}

void rateInvalidatesCalibration()
{
    for (double fs : { 44100., 48000. })
    {
        auto p = std::make_unique<DoppelgangerProcessor>(); p->prepareToPlay (fs, 512);
        p->startLearning(); feed (*p, fs, 6); p->finishLearning(); p->waitForCalibration (20000);
        CHECK (p->getDisplayInfo().calibrationCurrent && p->getDisplayInfo().canRecalibrate);
        juce::MemoryBlock state; p->getStateInformation (state);
        p->prepareToPlay (fs, 128); DoppelgangerProcessorTestAccess::tick (*p);
        CHECK (p->getDisplayInfo().canRecalibrate); // buffer-size-only changes preserve the recording
        const double otherFs = fs == 44100. ? 48000. : 44100.;
        p->prepareToPlay (otherFs, 512); DoppelgangerProcessorTestAccess::tick (*p);
        const auto changed = p->getDisplayInfo();
        CHECK (changed.profile.valid && ! changed.canRecalibrate && ! changed.calibrationCurrent && ! changed.calibration.ok);
        CHECK (changed.message.isNotEmpty());

        // Both host orderings: state before prepare, or prepare before state.
        for (bool stateFirst : { false, true })
        {
            auto restored = std::make_unique<DoppelgangerProcessor>();
            if (stateFirst) restored->setStateInformation (state.getData(), (int) state.getSize());
            restored->prepareToPlay (fs, 512);
            if (! stateFirst) restored->setStateInformation (state.getData(), (int) state.getSize());
            DoppelgangerProcessorTestAccess::tick (*restored);
            CHECK (restored->getDisplayInfo().calibrationCurrent);
            for (double wrongFs : { otherFs, 96000., 192000. })
            {
                auto wrongRate = std::make_unique<DoppelgangerProcessor>(); wrongRate->prepareToPlay (wrongFs, 512);
                wrongRate->setStateInformation (state.getData(), (int) state.getSize()); DoppelgangerProcessorTestAccess::tick (*wrongRate);
                CHECK (! wrongRate->getDisplayInfo().calibrationCurrent);
                CHECK (DoppelgangerProcessorTestAccess::calibrationGain (*wrongRate) == 0.0f);
            }
        }
        // 2.2 states have no sample rate in their measurement key; retain the profile, never certify it.
        auto xml = juce::AudioProcessor::getXmlFromBinary (state.getData(), (int) state.getSize()); CHECK (xml != nullptr);
        auto* profile = xml->getChildByName ("PROFILE"); CHECK (profile != nullptr);
        auto key = juce::StringArray::fromTokens (profile->getStringAttribute ("calibKey"), " ", "");
        key.remove (key.size() - 1); profile->setAttribute ("calibKey", key.joinIntoString (" "));
        juce::AudioProcessor::copyXmlToBinary (*xml, state);
        auto legacy = std::make_unique<DoppelgangerProcessor>(); legacy->prepareToPlay (fs, 512);
        legacy->setStateInformation (state.getData(), (int) state.getSize()); DoppelgangerProcessorTestAccess::tick (*legacy);
        CHECK (legacy->getDisplayInfo().profile.valid && ! legacy->getDisplayInfo().calibrationCurrent);
    }
}

void staleWorkerResults()
{
    auto p = std::make_unique<DoppelgangerProcessor>(); p->prepareToPlay (48000, 512);
    p->startLearning(); feed (*p, 48000, 5); p->finishLearning(); p->waitForCalibration (20000);
    CHECK (p->getDisplayInfo().calibrationCurrent);
    auto completeOldJob = [&]
    {
        DoppelgangerProcessorTestAccess::repeatCalibration (*p);
        const auto start = juce::Time::getMillisecondCounter();
        while (! DoppelgangerProcessorTestAccess::workerReady (*p) && juce::Time::getMillisecondCounter() - start < 10000)
            juce::Thread::sleep (1);
        CHECK (DoppelgangerProcessorTestAccess::workerReady (*p)); // completed, not yet consumed by the timer
    };
    completeOldJob();
    p->startLearning(); DoppelgangerProcessorTestAccess::tick (*p);
    CHECK (! DoppelgangerProcessorTestAccess::workerReady (*p));
    feed (*p, 48000, 5); p->finishLearning();
    CHECK (! p->getDisplayInfo().calibration.ok); // old success must not certify the new profile
    p->waitForCalibration (20000); CHECK (p->getDisplayInfo().calibrationCurrent);
    completeOldJob();
    p->forgetProfile(); DoppelgangerProcessorTestAccess::tick (*p);
    const auto info = p->getDisplayInfo();
    CHECK (! info.profile.valid && ! info.calibration.ok && ! info.calibrationCurrent && ! info.calibrationPending);
}

void concurrentStateRestore()
{
    auto p = std::make_unique<DoppelgangerProcessor>(); p->prepareToPlay (48000, 512);
    juce::MemoryBlock state; p->getStateInformation (state);
    std::atomic<bool> start { false }, done { false };
    std::thread host ([&]
    {
        while (! start.load()) std::this_thread::yield();
        for (int i = 0; i < 500; ++i) p->setStateInformation (state.getData(), (int) state.getSize());
        done = true;
    });
    start = true;
    do { DoppelgangerProcessorTestAccess::tick (*p); } while (! done.load());
    host.join();
}

void learnedLevelerState()
{
    auto p = std::make_unique<DoppelgangerProcessor>(); p->prepareToPlay (48000, 512);
    p->startLearning(); feed (*p, 48000, 8); p->finishLearning();
    juce::MemoryBlock pending; p->getStateInformation (pending);
    p->setStateInformation (pending.getData(), (int) pending.getSize());
    const auto curve = p->getDisplayInfo().profile.curveDb;
    CHECK (p->getDisplayInfo().profile.leveler.valid);
    DoppelgangerProcessorTestAccess::tick (*p);
    CHECK (p->apvts.getRawParameterValue ("learnedLeveler")->load() > .5f);
    CHECK (p->getDisplayInfo().profile.curveDb == curve); // learning dynamics must never rewrite the EQ profile
    p->waitForCalibration (20000);
    CHECK (p->getDisplayInfo().calibrationCurrent);
    juce::MemoryBlock state; p->getStateInformation (state);
    auto restored = std::make_unique<DoppelgangerProcessor>(); restored->prepareToPlay (48000, 512);
    restored->setStateInformation (state.getData(), (int) state.getSize());
    for (const char* id : { "learnedLeveler", "levelUp", "levelDown", "levelFloor", "levelUpTime", "levelDownTime" })
        CHECK (restored->apvts.getRawParameterValue (id)->load() == p->apvts.getRawParameterValue (id)->load());
    // Any dynamic control change invalidates certification, including offline without a timer callback.
    restored->setNonRealtime (true);
    auto* floor = restored->apvts.getParameter ("levelFloor");
    floor->setValueNotifyingHost (floor->convertTo0to1 (25));
    juce::AudioBuffer<float> silent (2, 128); silent.clear(); process (*restored, silent);
    CHECK (! restored->getDisplayInfo().calibrationCurrent);
    // Make a true legacy-mode calibration before removing the new parameters from its saved state.
    auto* mode = p->apvts.getParameter ("learnedLeveler"); mode->setValueNotifyingHost (0);
    p->apvts.getParameter ("preparation")->setValueNotifyingHost (0);
    p->apvts.getParameter ("guardMode")->setValueNotifyingHost (0);
    p->waitForCalibration (20000);
    CHECK (p->getDisplayInfo().calibrationCurrent);
    p->getStateInformation (state);
    // Loading an old state into a previously learned instance must not inherit its new controls.
    auto xml = juce::AudioProcessor::getXmlFromBinary (state.getData(), (int) state.getSize());
    auto tree = juce::ValueTree::fromXml (*xml);
    for (const char* id : { "learnedLeveler", "levelUp", "levelDown", "levelFloor", "levelUpTime", "levelDownTime" })
        tree.removeChild (tree.getChildWithProperty ("id", id), nullptr);
    auto profile = tree.getChildWithName ("PROFILE");
    juce::StringArray key; key.addTokens (profile.getProperty ("calibKey").toString(), " ", "");
    CHECK (key.size() >= 7);
    for (int i = 0; i < 6; ++i) key.remove (key.size() - 6); // keep de-esser/preparation controls and sample rate
    profile.setProperty ("calibKey", key.joinIntoString (" "), nullptr);
    for (const char* id : { "levelerMeasured", "levelUp", "levelDown", "levelFloor", "levelUpTime", "levelDownTime" })
        profile.removeProperty (id, nullptr);
    auto oldXml = tree.createXml(); juce::MemoryBlock old; juce::AudioProcessor::copyXmlToBinary (*oldXml, old);
    restored->setStateInformation (old.getData(), (int) old.getSize());
    CHECK (restored->apvts.getRawParameterValue ("learnedLeveler")->load() == 0);
    CHECK (restored->apvts.getRawParameterValue ("levelFloor")->load() == 16);
    silent.clear(); process (*restored, silent);
    CHECK (restored->getDisplayInfo().calibrationCurrent);
}

// Opening the clearer UI must preserve both legacy and learned project settings.
void learningUiCompatibility()
{
    auto findNamed = [] (juce::Component& root, const juce::String& name) -> juce::Component*
    {
        std::function<juce::Component* (juce::Component&)> visit = [&] (juce::Component& c) -> juce::Component*
        {
            if (c.getName() == name) return &c;
            for (auto* child : c.getChildren()) if (auto* found = visit (*child)) return found;
            return nullptr;
        };
        return visit (root);
    };
    for (bool learned : { false, true })
    {
        auto p = std::make_unique<DoppelgangerProcessor>();
        auto set = [&] (const char* id, float v)
        { auto* param = p->apvts.getParameter (id); param->setValueNotifyingHost (param->convertTo0to1 (v)); };
        set ("autopilot", 0); set ("fineOn", 1); set ("fineDb3", -2.5f);
        set ("learnedLeveler", learned ? 1 : 0); set ("leveler", 50); set ("amount", 67);
        set ("levelUp", 2.75f); set ("levelDownTime", 1.1f);
        std::vector<float> before;
        for (auto* param : p->getParameters()) before.push_back (param->getValue());
        std::unique_ptr<juce::AudioProcessorEditor> editor (p->createEditor());
        size_t index = 0;
        for (auto* param : p->getParameters()) CHECK (param->getValue() == before[index++]);
        CHECK (findNamed (*editor, "automaticSetup") == nullptr);
        auto* learn = dynamic_cast<juce::Button*> (findNamed (*editor, "learnProfile"));
        auto* tone = dynamic_cast<juce::Slider*> (findNamed (*editor, "toneMatch"));
        auto* balance = dynamic_cast<juce::Slider*> (findNamed (*editor, "levelBalance"));
        CHECK (learn && tone && balance);
        CHECK (tone->getTextFromValue (67).contains ("%"));
        CHECK (balance->getTextFromValue (50) == "Normal");
        bool displayed = false;
        for (auto* child : balance->getChildren())
            if (auto* label = dynamic_cast<juce::Label*> (child))
                if (label->getText() == "Normal") displayed = true;
        CHECK (displayed); // correct immediately on opening, not only after moving the knob
        for (double strength : { 0., 20., 50., 85., 100. })
        {
            balance->setValue (strength, juce::sendNotificationSync);
            CHECK (std::abs (p->apvts.getRawParameterValue ("leveler")->load() - strength) < .01);
            CHECK (p->apvts.getRawParameterValue ("amount")->load() == 67);
            CHECK (p->apvts.getRawParameterValue ("learnedLeveler")->load() == (learned ? 1 : 0));
            auto* hostParam = p->apvts.getParameter ("leveler");
            CHECK (std::abs (hostParam->getValueForText (hostParam->getCurrentValueAsText()) - hostParam->getValue()) < .001f);
        }
        auto* details = dynamic_cast<juce::Button*> (findNamed (*editor, "levelerDetails"));
        auto* back = dynamic_cast<juce::Button*> (findNamed (*editor, "closeLevelerDetails"));
        auto* eq = dynamic_cast<juce::Button*> (findNamed (*editor, "fineEqToggle"));
        auto* panel = findNamed (*editor, "levelerDetailsPanel");
        CHECK (details && back && eq && panel);
        CHECK (! panel->isVisible() && ! back->isVisible() && eq->isVisible());
        before.clear();
        for (auto* param : p->getParameters()) before.push_back (param->getValue());
        const int modalCount = juce::Component::getNumCurrentlyModalComponents();
        for (int repeat = 0; repeat < 3; ++repeat)
        {
            details->onClick();
            CHECK (panel->isVisible() && back->isVisible() && ! eq->isVisible());
            CHECK (panel->getParentComponent() == eq->getParentComponent());
            CHECK (! panel->isOnDesktop());
            CHECK (panel->getY() >= 450 && panel->getBottom() <= 558);
            CHECK (juce::Component::getNumCurrentlyModalComponents() == modalCount);
            auto* up = dynamic_cast<juce::Slider*> (findNamed (*panel, "levelUp"));
            CHECK (up && up->isEnabled() == (learned || p->isPreparationMode()));
            index = 0;
            for (auto* param : p->getParameters()) CHECK (param->getValue() == before[index++]);
            back->onClick();
            CHECK (! panel->isVisible() && ! back->isVisible() && eq->isVisible());
            CHECK (p->apvts.getRawParameterValue ("fineOn")->load() > .5f);
            CHECK (std::abs (p->apvts.getRawParameterValue ("fineDb3")->load() + 2.5f) < .001f);
        }
        // Absolute threshold editing must preserve the distance-based host/state contract.
        auto* threshold = dynamic_cast<juce::Slider*> (findNamed (*panel, "levelFloor"));
        CHECK (threshold != nullptr);
        CHECK (std::abs (threshold->getValue() + 39.0) < .001);
        CHECK (threshold->getTextFromValue (-39).contains ("LUFS"));
        CHECK (std::abs (threshold->getValueFromText (juce::String::fromUTF8 ("−39,25 LUFS")) + 39.25) < .001);
        if (learned)
        {
            threshold->setValue (-45.25, juce::sendNotificationSync);
            CHECK (std::abs (p->apvts.getRawParameterValue ("levelFloor")->load() - 22.25f) < .001f);
            CHECK (std::abs (p->apvts.getRawParameterValue ("target")->load() + 23.0f) < .001f);
        }
        // Automation/target changes refresh the GUI without feeding clamped UI values back to the host.
        for (float goal : { -14.f, -30.f, -23.f })
            for (float distance : { 6.f, 40.f, 16.25f })
            {
                set ("levelFloor", distance); set ("target", goal);
                CHECK (std::abs (p->apvts.getRawParameterValue ("levelFloor")->load() - distance) < .001f);
                CHECK (std::abs (threshold->getValue() - (goal - distance)) < .001);
                CHECK (std::abs (threshold->getMinimum() - (goal - 40)) < .001);
                CHECK (std::abs (threshold->getMaximum() - (goal - 6)) < .001);
            }
        set ("target", -23); set ("levelFloor", 16);
        CHECK (std::abs (threshold->getValue() + 39) < .001);
        // Reopening retains the actual saved distance and reconstructs the same LUFS display.
        juce::MemoryBlock thresholdState; p->getStateInformation (thresholdState);
        set ("levelFloor", 25);
        p->setStateInformation (thresholdState.getData(), (int) thresholdState.getSize());
        CHECK (std::abs (threshold->getValue() + 39) < .001);
        auto* band = dynamic_cast<juce::Slider*> (findNamed (*editor, "deesserRangeSlider"));
        auto* bandLow = dynamic_cast<juce::Label*> (findNamed (*editor, "deesserRangeLow"));
        auto* bandHigh = dynamic_cast<juce::Label*> (findNamed (*editor, "deesserRangeHigh"));
        auto* audition = dynamic_cast<juce::Button*> (findNamed (*editor, "deesserAudition"));
        auto* removed = dynamic_cast<juce::Button*> (findNamed (*editor, "deesserRemoved"));
        CHECK (band && bandLow && bandHigh && audition && removed);
        auto* reduction = dynamic_cast<juce::Slider*> (findNamed (*editor, "deesserStrength"));
        auto* enabled = dynamic_cast<juce::Button*> (findNamed (*editor, "deesserEnabled"));
        CHECK (reduction && enabled);
        CHECK (enabled->getWidth() == removed->getWidth() && enabled->getHeight() == removed->getHeight());
        CHECK (audition->getWidth() < enabled->getWidth() + removed->getWidth());
        CHECK (audition->getHeight() < removed->getHeight());
        set ("deessNatural", 0); set ("deess", 10);
        CHECK (std::abs (reduction->getValue() - 4.1) < .001); // legacy host values are truthfully displayed in dB
        CHECK (p->apvts.getRawParameterValue ("deessNatural")->load() < .5f); // no feedback writes
        {
            juce::Slider::ScopedDragNotification userEdit (*reduction);
            reduction->setValue (1.4, juce::sendNotificationSync);
        }
        CHECK (p->apvts.getRawParameterValue ("deessNatural")->load() > .5f);
        CHECK (std::abs (p->apvts.getRawParameterValue ("deess")->load() - 10) < .01f);
        CHECK (reduction->getTextFromValue (1.4).contains ("dB"));
        bandLow->setText ("5,8 kHz", juce::sendNotificationSync);
        bandHigh->setText ("10,9 kHz", juce::sendNotificationSync);
        CHECK (std::abs (p->apvts.getRawParameterValue ("deessFreq")->load() - 5800) < .1);
        CHECK (std::abs (p->apvts.getRawParameterValue ("deessHigh")->load() - 10900) < .1);
        band->setMinAndMaxValues (6100, 10000, juce::sendNotificationSync);
        CHECK (std::abs (p->apvts.getRawParameterValue ("deessFreq")->load() - 6100) < .1);
        CHECK (std::abs (p->apvts.getRawParameterValue ("deessHigh")->load() - 10000) < .1);
        set ("deessFreq", 9000); set ("deessHigh", 6000);
        CHECK (std::abs (band->getMaxValue() - 9500) < .1); // same effective upper bound as the DSP
        CHECK (std::abs (p->apvts.getRawParameterValue ("deessHigh")->load() - 6000) < .1); // no feedback writes
        bandHigh->setText ("5 kHz", juce::sendNotificationSync);
        CHECK (std::abs (p->apvts.getRawParameterValue ("deessFreq")->load() - 4500) < .1);
        set ("deessFreq", 5500); set ("deessHigh", 12000);
        set ("deessListen", 1); set ("deessAudition", 1); audition->onClick();
        CHECK (p->apvts.getRawParameterValue ("deessListen")->load() < .5f);
        set ("deessListen", 1); removed->onClick();
        CHECK (p->apvts.getRawParameterValue ("deessAudition")->load() < .5f);
        set ("deessListen", 0);
        // Explicit LERNEN enables the joint workflow even for an old/manual project.
        learn->onClick();
        CHECK (p->isLearning() && p->isAutopilotOn());
        p->cancelLearning();
        details->onClick(); // destroying an editor with the inline panel open must also be safe
        editor.reset();
        CHECK (p->apvts.getRawParameterValue ("learnedLeveler")->load() == (learned ? 1 : 0));
    }
}

void deesserStateCompatibility()
{
    auto p = std::make_unique<DoppelgangerProcessor>(); p->prepareToPlay (48000, 512);
    p->startLearning(); feed (*p, 48000, 6); p->finishLearning(); p->waitForCalibration (20000);
    auto set = [] (DoppelgangerProcessor& owner, const char* id, float value)
    { auto* parameter = owner.apvts.getParameter (id); parameter->setValueNotifyingHost (parameter->convertTo0to1 (value)); };
    CHECK (p->apvts.getRawParameterValue ("deessNatural")->load() > .5f);
    set (*p, "deessNatural", 0); set (*p, "deessHigh", 12000); p->waitForCalibration (20000);
    CHECK (p->getDisplayInfo().calibrationCurrent);
    juce::MemoryBlock state; p->getStateInformation (state);
    auto xml = juce::AudioProcessor::getXmlFromBinary (state.getData(), (int) state.getSize());
    auto tree = juce::ValueTree::fromXml (*xml);
    for (const char* id : { "deessHigh", "deessAudition", "deessNatural" })
        tree.removeChild (tree.getChildWithProperty ("id", id), nullptr);
    auto profile = tree.getChildWithName ("PROFILE");
    juce::StringArray key; key.addTokens (profile.getProperty ("calibKey").toString(), " ", "");
    CHECK (key.size() >= 3); key.remove (key.size() - 4); key.remove (key.size() - 4);
    profile.setProperty ("calibKey", key.joinIntoString (" "), nullptr);
    xml = tree.createXml(); juce::AudioProcessor::copyXmlToBinary (*xml, state);
    auto restored = std::make_unique<DoppelgangerProcessor>(); restored->prepareToPlay (48000, 512);
    set (*restored, "deessNatural", 1); set (*restored, "deessHigh", 9000); set (*restored, "deessAudition", 1);
    restored->setStateInformation (state.getData(), (int) state.getSize());
    CHECK (restored->apvts.getRawParameterValue ("deessNatural")->load() < .5f);
    CHECK (restored->apvts.getRawParameterValue ("deessAudition")->load() < .5f);
    CHECK (std::abs (restored->apvts.getRawParameterValue ("deessHigh")->load() - 12000) < .1);
    DoppelgangerProcessorTestAccess::tick (*restored);
    CHECK (restored->getDisplayInfo().calibrationCurrent);
    restored->setNonRealtime (true); set (*restored, "deessHigh", 10000);
    juce::AudioBuffer<float> silent (2, 128); silent.clear(); process (*restored, silent);
    CHECK (! restored->getDisplayInfo().calibrationCurrent);
    restored->setStateInformation (state.getData(), (int) state.getSize());
    silent.clear(); process (*restored, silent); // offline state is consumed by audio, not the disabled timer
    CHECK (restored->getDisplayInfo().calibrationCurrent);
}

void preparationProcessor()
{
    auto p = std::make_unique<DoppelgangerProcessor>(); p->prepareToPlay (48000, 512);
    auto set = [] (DoppelgangerProcessor& owner, const char* id, float value)
    { auto* control = owner.apvts.getParameter (id); control->setValueNotifyingHost (control->convertTo0to1 (value)); };
    CHECK (p->isPreparationMode() && ! p->isPeakGuardEnabled());
    CHECK (p->apvts.getRawParameterValue ("leveler")->load() == 0);
    p->startLearning(); feed (*p, 48000, 8); p->finishLearning(); p->waitForCalibration (20000);
    CHECK (p->apvts.getRawParameterValue ("leveler")->load() == 0);
    auto info = p->getDisplayInfo();
    CHECK (info.calibrationCurrent && info.calibration.trimMeasured && info.calibration.guardDb == 0);
    const float ceiling = info.calibration.trimCeilingDb;
    set (*p, "target", -26); p->waitForCalibration (20000);
    info = p->getDisplayInfo();
    CHECK (info.calibrationCurrent && std::abs (info.calibration.outLufs + 26) < .1f);
    CHECK (std::abs (info.calibration.trimCeilingDb - ceiling) < .001f);
    juce::MemoryBlock state; p->getStateInformation (state);
    auto restored = std::make_unique<DoppelgangerProcessor>(); restored->prepareToPlay (48000, 512);
    restored->setStateInformation (state.getData(), (int) state.getSize()); DoppelgangerProcessorTestAccess::tick (*restored);
    CHECK (restored->getDisplayInfo().calibrationCurrent && restored->getDisplayInfo().calibration.trimMeasured);
    set (*restored, "target", -30); DoppelgangerProcessorTestAccess::tick (*restored);
    CHECK (! restored->getDisplayInfo().calibrationCurrent);
    CHECK (DoppelgangerProcessorTestAccess::calibrationGain (*restored) == 0); // same stale-result policy as offline
    CHECK (restored->getDisplayInfo().calibration.trimCeilingDb == ceiling);
    // Build an authentic 2.6-shaped state from a deliberately legacy signal path.
    set (*p, "preparation", 0); set (*p, "guardMode", 0); set (*p, "leveler", 50); p->waitForCalibration (20000);
    CHECK (p->getDisplayInfo().calibrationCurrent);
    p->getStateInformation (state);
    auto xml = juce::AudioProcessor::getXmlFromBinary (state.getData(), (int) state.getSize());
    auto tree = juce::ValueTree::fromXml (*xml);
    for (const char* id : { "preparation", "guardMode" }) tree.removeChild (tree.getChildWithProperty ("id", id), nullptr);
    auto profile = tree.getChildWithName ("PROFILE");
    profile.removeProperty ("trimCeiling", nullptr); profile.removeProperty ("headroomLimited", nullptr);
    juce::StringArray key; key.addTokens (profile.getProperty ("calibKey").toString(), " ", "");
    key.remove (key.size() - 2); key.remove (key.size() - 2); profile.setProperty ("calibKey", key.joinIntoString (" "), nullptr);
    xml = tree.createXml(); juce::AudioProcessor::copyXmlToBinary (*xml, state);
    restored->setStateInformation (state.getData(), (int) state.getSize()); DoppelgangerProcessorTestAccess::tick (*restored);
    CHECK (! restored->isPreparationMode() && restored->isPeakGuardEnabled());
    CHECK (restored->apvts.getRawParameterValue ("leveler")->load() == 50);
    CHECK (restored->getDisplayInfo().calibrationCurrent);
    set (*restored, "autopilot", 0); CHECK (! restored->isPeakGuardEnabled());
    set (*restored, "autopilot", 1); CHECK (restored->isPeakGuardEnabled()); // old automation keeps its semantics
    std::vector<float> before; for (auto* control : restored->getParameters()) before.push_back (control->getValue());
    std::unique_ptr<juce::AudioProcessorEditor> editor (restored->createEditor());
    size_t index = 0; for (auto* control : restored->getParameters()) CHECK (control->getValue() == before[index++]);
    std::function<juce::Button* (juce::Component&)> find = [&] (juce::Component& c) -> juce::Button*
    {
        if (c.getName() == "peakGuard") return dynamic_cast<juce::Button*> (&c);
        for (auto* child : c.getChildren()) if (auto* b = find (*child)) return b;
        return nullptr;
    };
    auto* button = find (*editor); CHECK (button != nullptr); button->onClick();
    CHECK (! restored->isPeakGuardEnabled() && restored->isPreparationMode());
    button->onClick(); CHECK (restored->isPeakGuardEnabled());
    CHECK (restored->apvts.getRawParameterValue ("autopilot")->load() > .5f);
    editor.reset();
    restored->setStateInformation (state.getData(), (int) state.getSize());
    restored->startLearning(); feed (*restored, 48000, 5); restored->finishLearning(); restored->waitForCalibration (20000);
    CHECK (restored->isPreparationMode() && restored->isPeakGuardEnabled());
    CHECK (restored->apvts.getRawParameterValue ("guardMode")->load() == 2);
    set (*restored, "autopilot", 0); CHECK (restored->isPeakGuardEnabled()); // explicitly learned guard no longer follows autopilot
}

int main (int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    { // Editable text uses the same units as the display and accepts decimal commas.
        auto textOwner = std::make_unique<DoppelgangerProcessor>();
        auto& textProcessor = *textOwner;
        auto parse = [&] (const char* id, const char* text) { auto* p = textProcessor.apvts.getParameter (id); CHECK (p != nullptr); return p->convertFrom0to1 (p->getValueForText (text)); };
        CHECK (std::abs (parse ("deessFreq", "5.5 kHz") - (5500.0f)) < 0.02f);
        CHECK (std::abs (parse ("deessFreq", "5,5 kHz") - (5500.0f)) < 0.02f);
        CHECK (std::abs (parse ("fineHz3", "1.00 kHz") - (1000.0f)) < 0.02f);
        CHECK (std::abs (parse ("fineDb1", "-2,5 dB") - (-2.5f)) < 0.02f);
        CHECK (std::abs (parse ("fineQ1", "0,75") - (0.75f)) < 0.02f);
        CHECK (std::abs (parse ("matchHigh", "ganz oben") - (20000.0f)) < 0.02f);
        CHECK (std::abs (parse ("matchLow", "ganz unten") - (20.0f)) < 0.02f);
        CHECK (std::abs (parse ("levelUp", "2,75 dB") - 2.75f) < .02f);
        CHECK (std::abs (parse ("levelDownTime", "0,9 s") - .9f) < .02f);
    }

    if (argc > 1 && juce::String (argv[1]) == "--concurrency")
    {
        concurrentStateRestore(); concurrentHostAndAudio();
        std::puts ("Concurrent state restore and audio transport passed");
        return 0;
    }
    preparationProcessor(); deesserStateCompatibility(); learningUiCompatibility(); learnedLevelerState(); offlineAutomation(); rateInvalidatesCalibration(); staleWorkerResults(); concurrentStateRestore();
    stateAndLearning(); fineTuning(); matchRange(); channelLearning(); fineMouseTests(); rateAndDisplay(); concurrentHostAndAudio(); autopilotProcessor(); stereoCalibrationProcessor(); deesserAutopilotProcessor();
    std::puts ("Processor state, learning, display, concurrency and allocation checks passed");
}
