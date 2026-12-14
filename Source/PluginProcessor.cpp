#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "ParameterText.h"
#include <charconv>

namespace {
constexpr const char* levelerIds[] { "learnedLeveler", "levelUp", "levelDown", "levelFloor", "levelUpTime", "levelDownTime" };
constexpr float levelerDefaults[] { 0, 3, 4, 16, 1.5f, 0.8f };
}

DoppelgangerProcessor::DoppelgangerProcessor()
    : AudioProcessor (BusesProperties()
                        .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                        .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "PARAMS", createLayout())
{
    pAmount = apvts.getRawParameterValue ("amount");
    pRegister = apvts.getRawParameterValue ("register");
    pLowcut = apvts.getRawParameterValue ("lowcut");
    pMatchLo = apvts.getRawParameterValue ("matchLow");
    pMatchHi = apvts.getRawParameterValue ("matchHigh");
    pDeess = apvts.getRawParameterValue ("deess");
    pLeveler = apvts.getRawParameterValue ("leveler");
    for (size_t i = 0; i < pLearnedLeveler.size(); ++i) pLearnedLeveler[i] = apvts.getRawParameterValue (levelerIds[i]);
    pTarget = apvts.getRawParameterValue ("target");
    pDeessOn = apvts.getRawParameterValue ("deessOn");
    pDeessFreq = apvts.getRawParameterValue ("deessFreq");
    pDeessListen = apvts.getRawParameterValue ("deessListen");
    pDeessHigh = apvts.getRawParameterValue ("deessHigh");
    pDeessAudition = apvts.getRawParameterValue ("deessAudition");
    pDeessNatural = apvts.getRawParameterValue ("deessNatural");
    pPreparation = apvts.getRawParameterValue ("preparation");
    pGuardMode = apvts.getRawParameterValue ("guardMode");
    pFineOn = apvts.getRawParameterValue ("fineOn");
    for (int k = 0; k < dop::kFineBands; ++k)
    {
        const auto n = juce::String (k + 1);
        pFineHz[(size_t) k] = apvts.getRawParameterValue ("fineHz" + n);
        pFineDb[(size_t) k] = apvts.getRawParameterValue ("fineDb" + n);
        pFineQ[(size_t) k] = apvts.getRawParameterValue ("fineQ" + n);
    }
    pAutopilot = apvts.getRawParameterValue ("autopilot");
    learner.prepare (currentFs);
    calibWorker.startThread();
    startTimer (200); // no profile/learning: only lightweight parameter polling

}

DoppelgangerProcessor::~DoppelgangerProcessor()
{
    stopTimer();
}

juce::StringArray DoppelgangerProcessor::registerNames()
{
    return { "Auto", "Tief (Mann)", "Mittel (Frau)", "Hoch (Frau)" };
}

juce::AudioProcessorValueTreeState::ParameterLayout DoppelgangerProcessor::createLayout()
{
    using namespace juce;
    std::vector<std::unique_ptr<RangedAudioParameter>> params;
    auto pct = [] (float v, int) { return String (juce::roundToInt (v)) + " %"; };

    params.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "amount", 1 }, "Angleichung",
        NormalisableRange<float> (0.0f, 100.0f, 1.0f), 60.0f,
        AudioParameterFloatAttributes().withStringFromValueFunction (pct)));

    params.push_back (std::make_unique<AudioParameterChoice> (ParameterID { "register", 1 }, "Stimmlage",
        registerNames(), 0));

    // Autopilot: stellt nach dem Lernen Angleichung und Lowcut selbst ein und misst die Lautheit der ganzen Kette nach
    params.push_back (std::make_unique<AudioParameterBool> (ParameterID { "autopilot", 2 }, "Autopilot", true));

    NormalisableRange<float> lcRange (20.0f, 200.0f, 1.0f);
    lcRange.setSkewForCentre (80.0f);
    params.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "lowcut", 1 }, "Lowcut", lcRange, 80.0f,
        AudioParameterFloatAttributes().withStringFromValueFunction ([] (float v, int)
            { return v <= 20.5f ? String ("aus") : String (juce::roundToInt (v)) + " Hz"; }).withValueFromStringFunction (stromtext::frequency)));

    // Angleich-Bereich: nur dazwischen wird angeglichen, ausserhalb bleibt der Take unveraendert
    auto hzText = [] (float v, int) { return v >= 1000.0f ? String (v / 1000.0f, v >= 10000.0f ? 1 : 2) + " kHz" : String (juce::roundToInt (v)) + " Hz"; };
    NormalisableRange<float> mloRange (dop::kMatchLoMin, dop::kMatchLoMax, 1.0f);
    mloRange.setSkewForCentre (200.0f);
    params.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "matchLow", 1 }, "Angleich ab", mloRange, dop::kMatchLoDefault,
        AudioParameterFloatAttributes().withStringFromValueFunction ([hzText] (float v, int n)
            { return v <= dop::kMatchLoMin + 0.5f ? String ("ganz unten") : hzText (v, n); }).withValueFromStringFunction (stromtext::frequency)));
    NormalisableRange<float> mhiRange (dop::kMatchHiMin, dop::kMatchHiMax, 10.0f);
    mhiRange.setSkewForCentre (6000.0f);
    params.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "matchHigh", 1 }, "Angleich bis", mhiRange, dop::kMatchHiDefault,
        AudioParameterFloatAttributes().withStringFromValueFunction ([hzText] (float v, int n)
            { return v >= dop::kMatchHiMax - 0.5f ? String ("ganz oben") : hzText (v, n); }).withValueFromStringFunction ([] (const String& t) { return t.trim().equalsIgnoreCase ("ganz oben") ? dop::kMatchHiMax : stromtext::frequency (t); })));

    params.push_back (std::make_unique<AudioParameterBool> (ParameterID { "deessOn", 1 }, "De-Esser an", true));
    params.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "deess", 1 }, String (CharPointer_UTF8 ("De-Esser Stärke")),
        NormalisableRange<float> (0.0f, 100.0f, 1.0f), 25.0f,
        AudioParameterFloatAttributes().withStringFromValueFunction (pct)));
    NormalisableRange<float> dfRange (3000.0f, 10000.0f, 10.0f);
    dfRange.setSkewForCentre (5500.0f);
    params.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "deessFreq", 1 }, "De-Esser Frequenz", dfRange, 5500.0f,
        AudioParameterFloatAttributes().withStringFromValueFunction ([] (float v, int)
            { return String (v / 1000.0f, 1) + " kHz"; }).withValueFromStringFunction (stromtext::frequency)));
    params.push_back (std::make_unique<AudioParameterBool> (ParameterID { "deessListen", 1 }, String (CharPointer_UTF8 ("De-Esser nur S hören")), false));

    params.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "leveler", 1 }, "Leveler",
        NormalisableRange<float> (0.0f, 100.0f, 1.0f), 0.0f,
        AudioParameterFloatAttributes().withStringFromValueFunction (pct)));

    params.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "target", 1 }, "Ziel-Lautheit",
        NormalisableRange<float> (-30.0f, -14.0f, 0.5f), -23.0f,
        AudioParameterFloatAttributes().withStringFromValueFunction ([] (float v, int)
            { return String (v, 1) + " LUFS"; }).withValueFromStringFunction ([] (const String& t) { return stromtext::number (t, -23.0f); })));

    // Feinabstimmung: fuenf optionale Glockenfilter, Standard flach (0 dB)
    params.push_back (std::make_unique<AudioParameterBool> (ParameterID { "fineOn", 1 }, "Feinabstimmung an", false));
    const float fineDefaults[dop::kFineBands] { 100.0f, 300.0f, 1000.0f, 3000.0f, 8000.0f };
    for (int k = 0; k < dop::kFineBands; ++k)
    {
        const auto n = String (k + 1);
        NormalisableRange<float> fRange (40.0f, 20000.0f, 1.0f);
        fRange.setSkewForCentre (1000.0f);
        params.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "fineHz" + n, 1 }, "Band " + n + " Frequenz", fRange, fineDefaults[k],
            AudioParameterFloatAttributes().withStringFromValueFunction ([] (float v, int)
                { return v >= 1000.0f ? String (v / 1000.0f, 2) + " kHz" : String (juce::roundToInt (v)) + " Hz"; }).withValueFromStringFunction (stromtext::frequency)));
        params.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "fineDb" + n, 1 }, "Band " + n + " Gain",
            NormalisableRange<float> (-12.0f, 12.0f, 0.1f), 0.0f,
            AudioParameterFloatAttributes().withStringFromValueFunction ([] (float v, int)
                { return String (v, 1) + " dB"; }).withValueFromStringFunction ([] (const String& t) { return stromtext::number (t); })));
        params.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "fineQ" + n, 1 }, "Band " + n + String (CharPointer_UTF8 (" Güte")),
            NormalisableRange<float> (0.3f, 8.0f, 0.01f, 0.5f), 1.0f,
            AudioParameterFloatAttributes().withStringFromValueFunction ([] (float v, int)
                { return String (v, 2); }).withValueFromStringFunction ([] (const String& t) { return stromtext::number (t); })));
    }

    params.push_back (std::make_unique<AudioParameterBool> (ParameterID { "learnedLeveler", 1 }, "Gelernter Leveler", false));
    const char* titles[] { "", "Leveler Anheben", "Leveler Absenken", "Leveler Schwelle unter Ziel", "Leveler Anheben Zeit", "Leveler Absenken Zeit" };
    const float minimum[] { 0, 0, 0, 6, 0.5f, 0.3f };
    const float maximum[] { 1, 10, 10, 40, 4, 3 };
    for (int i = 1; i < 6; ++i)
        params.push_back (std::make_unique<AudioParameterFloat> (ParameterID { levelerIds[i], 1 }, titles[i],
            NormalisableRange<float> (minimum[i], maximum[i], i >= 4 ? 0.1f : 0.25f), levelerDefaults[i],
            AudioParameterFloatAttributes().withStringFromValueFunction ([i] (float value, int)
                { return String (value, i >= 4 ? 1 : 2) + (i >= 4 ? " s" : " dB"); }).withValueFromStringFunction ([] (const String& t) { return stromtext::number (t); })));

    // Appended only: existing host indices and saved automation remain stable.
    NormalisableRange<float> deessHighRange (3500.0f, 20000.0f, 10.0f);
    deessHighRange.setSkewForCentre (12000.0f);
    params.push_back (std::make_unique<AudioParameterFloat> (ParameterID { "deessHigh", 1 }, "De-Esser obere Grenze", deessHighRange, 12000.0f,
        AudioParameterFloatAttributes().withStringFromValueFunction ([] (float v, int)
            { return String (v / 1000.0f, 1) + " kHz"; }).withValueFromStringFunction (stromtext::frequency)));
    params.push_back (std::make_unique<AudioParameterBool> (ParameterID { "deessAudition", 1 }, "De-Esser Bereich vorhoeren", false));
    params.push_back (std::make_unique<AudioParameterBool> (ParameterID { "deessNatural", 1 }, "Natuerlicher De-Esser", true));

    params.push_back (std::make_unique<AudioParameterBool> (ParameterID { "preparation", 1 }, "Spurvorbereitung", true));
    params.push_back (std::make_unique<AudioParameterChoice> (ParameterID { "guardMode", 1 }, "Spitzenschutz",
        StringArray { "Bestehendes Projekt", "Aus", "An" }, 1));
    return { params.begin(), params.end() };
}

void DoppelgangerProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    const juce::ScopedLock stateGuard (stateLock);
    const double nextFs = dop::validSampleRate (sampleRate);
    if (nextFs != currentFs && info.profile.valid)
    {
        // Hosts may restore state before prepareToPlay. Keep a stored measurement only if it explicitly
        // belongs to the upcoming rate; a live capture always belongs to the rate at which it was recorded.
        const bool storedForNextRate = calibAudio == nullptr && calibratedKey.size() == calibrationKey().size()
                                       && ! calibratedKey.empty() && calibratedKey.back() == (float) nextFs;
        if (! storedForNextRate)
        {
            invalidateCalibration();
            calibAudio.reset();
            calibAudioFs = 0.0;
            info.canRecalibrate = false;
            info.message = juce::String::fromUTF8 ("Abtastrate geändert: Für eine neue Lautheitsprüfung bitte neu lernen.");
        }
    }
    currentFs = audioFs = nextFs;
    sampleRate = currentFs;
    engine.prepare (sampleRate);
    wasPlaying = false;
    {
        const juce::ScopedLock sl (stateLock);
        learner.prepare (sampleRate);
    }
    juce::ignoreUnused (samplesPerBlock);
    cancelLearning(); // invalidate queued data from the old sample rate
    liveFill = 0;
    livePrimed = false;
    liveGeneration.fetch_add (2); // preserve enabled state, discard old frames
    setLatencySamples (engine.latencySamples());   // 0: latenzfrei
    designDirty = true;
    redesign();
    calibDb = info.calibration.ok && calibrationKeysMatch (calibrationKey(), calibratedKey)
                ? info.calibration.calibDb : 0.0f;
}

bool DoppelgangerProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto in = layouts.getMainInputChannelSet();
    const auto out = layouts.getMainOutputChannelSet();
    return in == out && (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo());
}

void DoppelgangerProcessor::fillLevelerParams (dop::EngineParams& p) const
{
    p.learnedLeveler = pLearnedLeveler[0]->load() > 0.5f;
    p.levelerSettings.upDb = pLearnedLeveler[1]->load();
    p.levelerSettings.downDb = pLearnedLeveler[2]->load();
    p.levelerSettings.floorBelowTargetDb = pLearnedLeveler[3]->load();
    p.levelerSettings.upSeconds = pLearnedLeveler[4]->load();
    p.levelerSettings.downSeconds = pLearnedLeveler[5]->load();
}

void DoppelgangerProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    float correctionDb = calibDb.load();
    if (isNonRealtime())
    {
        // Offline audio can run far faster than the message loop. Rebuild before processing this block,
        // including the gain estimate for the fine EQ. Allocation/locking is confined to this offline path.
        const juce::ScopedLock stateGuard (stateLock);
        refreshDesign();
        const bool current = info.calibration.ok && calibrationKeysMatch (calibrationKey(), calibratedKey);
        correctionDb = current ? info.calibration.calibDb : 0.0f;
        info.calibrationCurrent = current && pAutopilot->load() > 0.5f;
    }
    for (int c = getTotalNumInputChannels(); c < getTotalNumOutputChannels(); ++c)
        buffer.clear (c, 0, buffer.getNumSamples());

    dop::EngineParams p;
    p.lowcutHz = pLowcut->load();
    p.deess = pDeess->load() * 0.01f;
    p.deessOn = pDeessOn->load() > 0.5f;
    p.deessFreqHz = pDeessFreq->load();
    p.deessListen = pDeessListen->load() > 0.5f;
    p.deessHighHz = pDeessHigh->load();
    p.deessAudition = pDeessAudition->load() > 0.5f;
    p.deessNatural = pDeessNatural->load() > 0.5f;
    p.takeLufs = takeLufs.load();
    p.rideOffsetDb = rideOffset.load();
    p.calibDb = pAutopilot->load() > 0.5f ? correctionDb : 0.0f;
    p.preparation = isPreparationMode();
    p.peakGuard = isPeakGuardEnabled();
    p.trimCeilingDb = trimMeasured.load() ? trimCeilingDb.load() : 0.0f;
    p.leveler = pLeveler->load() * 0.01f;
    fillLevelerParams (p);
    p.targetLufs = pTarget->load();
    p.fineOn = pFineOn->load() > 0.5f;
    for (size_t k = 0; k < (size_t) dop::kFineBands; ++k)
    {
        p.fineHz[k] = pFineHz[k]->load();
        p.fineDb[k] = pFineDb[k]->load();
        p.fineQ[k] = pFineQ[k]->load();
    }
    engine.setParams (p);

    if (auto* ph = getPlayHead())
        if (const auto pos = ph->getPosition())
        {
            const bool playing = pos->getIsPlaying();
            if (playing && ! wasPlaying) { engine.resetIntegrated(); engine.resetLeveler(); }
            wasPlaying = playing;
        }

    {
        const juce::SpinLock::ScopedTryLockType tl (bankLock);
        if (tl.isLocked() && bankPending)
        {
            engine.setBank (pendingBank);
            bankPending = false;
        }
    }

    const int numCh = juce::jmin (2, buffer.getNumChannels());
    const int n = buffer.getNumSamples();
    if (numCh == 0 || n == 0) return;
    const auto session = learnGeneration.load (std::memory_order_acquire);
    const bool learnNow = (session & 1u) != 0;
    if (learnNow && audioLearnBlock.generation != session) engine.resetLearningMeter();
    const auto liveSession = liveGeneration.load (std::memory_order_acquire);
    const bool capture = (liveSession & 1u) != 0;
    if (audioLiveGeneration != liveSession)
    {
        audioLiveGeneration = liveSession;
        liveFill = 0;
        livePrimed = false;
    }
    for (int off = 0; off < n;)
    {
        const int m = std::min ({ 512, n - off, capture ? 1024 - liveFill % 1024 : 512 });
        float* ptrs[2] = { buffer.getWritePointer (0, off), numCh > 1 ? buffer.getWritePointer (1, off) : nullptr };
        if (learnNow)
        {
            int clipped = 0;
            for (int c = 0; c < numCh; ++c)
                for (int i = 0; i < m; ++i) clipped += std::abs (ptrs[c][i]) >= 0.999f ? 1 : 0;
            audioLearnBlock.clipped = clipped;
            // vor dem Lowcut, damit die Nachmessung jeden Lowcut nachrechnen kann; Kanaele getrennt, damit sie
            // Lautheit und gekoppelten Spitzenschutz wie der Stereo-Ausgang nachrechnet
            std::copy (ptrs[0], ptrs[0] + m, audioLearnBlock.raw.begin());
            if (numCh > 1) std::copy (ptrs[1], ptrs[1] + m, audioLearnBlock.rawRight.begin());
        }
        if (capture)
            for (int i = 0; i < m; ++i)
            {
                audioLiveFrame.input[(size_t) (liveFill + i)] = ptrs[0][i];
                audioLiveFrame.inputRight[(size_t) (liveFill + i)] = ptrs[1] ? ptrs[1][i] : ptrs[0][i];
            }
        engine.process (ptrs, numCh, m, learnNow ? audioLearnBlock.samples.data() : nullptr,
                        learnNow ? audioLearnBlock.loudnessPower.data() : nullptr,
                        capture ? audioLiveFrame.deesser.data() + liveFill : nullptr,
                        capture ? audioLiveFrame.deesserRight.data() + liveFill : nullptr);
        if (capture)
        {
            for (int i = 0; i < m; ++i)
            {
                audioLiveFrame.output[(size_t) (liveFill + i)] = ptrs[0][i];
                audioLiveFrame.outputRight[(size_t) (liveFill + i)] = ptrs[1] ? ptrs[1][i] : ptrs[0][i];
            }
            liveFill += m;
            if (liveFill == dop::kLiveFft) { liveFill = 0; livePrimed = true; }
            if (livePrimed && liveFill % 1024 == 0)
            {
                audioLiveFrame.end = liveFill;
                audioLiveFrame.generation = liveSession;
                audioLiveFrame.sampleRate = audioFs;
                audioLiveFrame.channels = numCh;
                liveQueue.push (audioLiveFrame); // full: skip frame, never wait
            }
        }
        if (learnNow)
        {
            audioLearnBlock.count = m;
            audioLearnBlock.channels = numCh;
            audioLearnBlock.generation = session;
            if (! learnQueue.push (audioLearnBlock))
                overflowGeneration.store (session, std::memory_order_release);
        }
        off += m;
    }
}

// Message thread only; opening/closing never resets shared queue indices.
void DoppelgangerProcessor::setLiveSpectrumEnabled (bool enabled)
{
    const auto generation = liveGeneration.load();
    if (((generation & 1u) != 0) != enabled) liveGeneration.fetch_add (1);
}

bool DoppelgangerProcessor::getLiveSpectrum (dop::GridCurve& inDb, dop::GridCurve& outDb, dop::GridCurve* deesserDb)
{
    const auto generation = liveGeneration.load();
    bool fresh = false;
    // Bound consumer work even when offline audio is producing continuously.
    for (int i = 0; i < 3 && liveQueue.pop (readFrame); ++i)
        if ((generation & 1u) != 0 && readFrame.generation == generation)
        { displayFrame = readFrame; fresh = true; }
    return fresh && liveSpectrum.analyse (displayFrame, inDb, outDb, deesserDb);
}

//==============================================================================
void DoppelgangerProcessor::drainFifo()
{
    const auto session = learnGeneration.load();
    for (int i = 0; i < 256 && learnQueue.pop (drainBlock); ++i)
        if ((session & 1u) != 0 && drainBlock.generation == session)
            learner.push (drainBlock.samples.data(), drainBlock.count, drainBlock.loudnessPower.data(), drainBlock.channels, drainBlock.clipped,
                          drainBlock.raw.data(), drainBlock.channels > 1 ? drainBlock.rawRight.data() : nullptr);
    if ((session & 1u) != 0 && overflowGeneration.load() == session)
    {
        learnGeneration.fetch_add (1);
        info.message = juce::String::fromUTF8 ("Lernen unterbrochen: Analyse konnte nicht folgen. Bitte erneut lernen.");
    }
}

void DoppelgangerProcessor::timerCallback()
{
    // Do not let background completion or a wall-clock timer change the chain halfway through an export.
    if (isNonRealtime()) return;
    applyAutopilotSettings();   // pending flags are checked/consumed under stateLock; host notifications outside
    applyDeesserChoice();
    const juce::ScopedLock stateGuard (stateLock);
    if (isLearning()) drainFifo();
    if (isLearning())
    {
        const float sec = learnedSecondsSoFar();
        bool enough = sec >= kAutoStopSeconds;
        if (! enough && sec >= kConvergeCheckFromSeconds && sec >= nextConvergeCheck)
        {
            nextConvergeCheck = sec + 1.0f;
            dop::LearnedProfile snap;
            float recentShift = std::numeric_limits<float>::quiet_NaN();
            {
                const juce::ScopedLock sl (stateLock);
                snap = learner.finish();
                recentShift = learner.recentLoudnessShift (dop::ConvergenceTracker::kRecentSeconds);
            }
            enough = convergence.update (snap, recentShift);
        }
        if (enough)
        {
            finishLearning();
            stoppedAuto = info.message.isEmpty();
        }
    }

    refreshDesign();
    updateCalibration();
    const int interval = isLearning() || info.profile.valid ? 33 : 200;
    if (getTimerInterval() != interval) startTimer (interval);
}

void DoppelgangerProcessor::refreshDesign()
{
    const float amount = pAmount->load(), lowcut = pLowcut->load();
    const int reg = (int) dop::finiteClamp (pRegister->load(), 0, 3, 0);
    const float mlo = pMatchLo->load(), mhi = pMatchHi->load();
    if (amount != lastAmount || lowcut != lastLowcut || reg != lastRegister || mlo != lastMatchLo || mhi != lastMatchHi)
        designDirty = true;
    if (designDirty.load())
        redesign();

    // Feinabstimmung aendert nur die Grundverstaerkung, kein Neudesign des Angleichs
    {
        std::array<float, 3 * dop::kFineBands + 1> now {};
        now[0] = pFineOn->load() > 0.5f ? 1.0f : 0.0f;
        for (size_t k = 0; k < (size_t) dop::kFineBands; ++k)
        {
            now[1 + 3 * k] = pFineHz[k]->load();
            now[2 + 3 * k] = pFineDb[k]->load();
            now[3 + 3 * k] = pFineQ[k]->load();
        }
        if (now != lastFineSnap)
            updateTakeLoudness();
    }
}

int DoppelgangerProcessor::effectiveRegister() const
{
    const int choice = (int) dop::finiteClamp (pRegister->load(), 0, 3, 0);
    if (choice > 0) return choice - 1;
    return dop::registerForPitch (info.profile.pitchHz);
}

void DoppelgangerProcessor::updateTakeLoudness()
{
    // Lautheit der Spur nach Angleich und Feinabstimmung: daraus ergibt sich die feste Grundverstaerkung
    dop::GridCurve total = info.correction;
    dop::GridCurve fine {};
    std::array<float, dop::kFineBands> hz {}, db {}, q {};
    for (size_t k = 0; k < (size_t) dop::kFineBands; ++k)
    {
        hz[k] = pFineHz[k]->load();
        db[k] = pFineDb[k]->load();
        q[k] = pFineQ[k]->load();
    }
    const bool fineOn = pFineOn->load() > 0.5f;
    fine = dop::fineCurveDb (fineOn, hz, db, q, currentFs);
    for (size_t i = 0; i < total.size(); ++i) total[i] += fine[i];

    eqDeltaDb = info.profile.valid ? dop::eqLoudnessDeltaDb (info.profile.curveDb, total) : 0.0f;
    if (info.profile.valid && info.profile.loudnessLufs > -99.0f)
        takeLufs = info.profile.loudnessLufs - (float) (10.0 * std::log10 ((double) info.profile.loudnessChannels))
                   + eqDeltaDb;
    else
        takeLufs = -100.0f;

    lastFineSnap[0] = fineOn ? 1.0f : 0.0f;
    for (size_t k = 0; k < (size_t) dop::kFineBands; ++k)
    {
        lastFineSnap[1 + 3 * k] = hz[k];
        lastFineSnap[2 + 3 * k] = db[k];
        lastFineSnap[3 + 3 * k] = q[k];
    }
}

void DoppelgangerProcessor::redesign()
{
    const juce::ScopedLock stateGuard (stateLock);
    designDirty = false;
    lastAmount = dop::finiteClamp (pAmount->load(), 0, 100, 60);
    lastLowcut = dop::finiteClamp (pLowcut->load(), 20, 200, 80);
    lastRegister = (int) dop::finiteClamp (pRegister->load(), 0, 3, 0);
    lastMatchLo = pMatchLo->load();
    lastMatchHi = pMatchHi->load();

    dop::BankDesign d = dop::flatBank();
    {
        const juce::ScopedLock sl (stateLock);
        info.effectiveRegister = effectiveRegister();
        info.correction.fill (0.0f);
        info.fitErrorDb = 0.0f;
        if (info.profile.valid && lastAmount > 0.0f)
        {
            info.correction = dop::correctionCurve (info.profile.curveDb, info.effectiveRegister, lastAmount * 0.01f, lastLowcut, lastMatchLo, lastMatchHi);
            d = dop::fitBank (info.correction, currentFs);
            info.fitErrorDb = d.maxErrorDb;
        }
        info.colourBeforeDb = info.colourAfterDb = 0.0f;
        if (info.profile.valid)
        {
            const auto full = dop::correctionCurve (info.profile.curveDb, info.effectiveRegister, 1.0f, lastLowcut, lastMatchLo, lastMatchHi);
            dop::GridCurve rest {};
            for (size_t i = 0; i < rest.size(); ++i) rest[i] = full[i] - info.correction[i];
            info.colourBeforeDb = dop::autopilot::meanAbsDb (full);
            info.colourAfterDb = dop::autopilot::meanAbsDb (rest);
        }
        designedBank = d.coeffs;
        updateTakeLoudness();
        rideOffset = info.profile.valid ? info.profile.typicalOffsetDb : -2.5f;
        info.needsRelearnForLoudness = info.profile.valid && info.profile.loudnessLufs <= -99.0f;
    }
    {
        const juce::SpinLock::ScopedLockType sl (bankLock);
        pendingBank = d.coeffs;
        bankPending = true;
    }
    const int interval = isLearning() || info.profile.valid ? 33 : 200;
    if (getTimerInterval() != interval) startTimer (interval);
}

//==============================================================================
void DoppelgangerProcessor::startLearning()
{
    const juce::ScopedLock stateGuard (stateLock);
    cancelLearning();
    ++calibRequestId;
    calibWorker.cancelPending();
    autoApplyPending = false;
    deessAnalysisWanted = deessAnalysisRunning = deessApplyPending = false;
    info.calibrationPending = false;
    submittedCalibKey.clear();
    drainFifo(); // discard old generations
    {
        const juce::ScopedLock sl (stateLock);
        learner.reset();
        learner.beginCapture (kCaptureSeconds);
    }
    {
        const juce::ScopedLock sl (stateLock);
        info.message = {};
    }
    convergence.reset();
    nextConvergeCheck = kConvergeCheckFromSeconds;
    stoppedAuto = false;
    learnGeneration.fetch_add (1);
    startTimerHz (30);
}

void DoppelgangerProcessor::finishLearning()
{
    const juce::ScopedLock stateGuard (stateLock);
    if (! isLearning()) return;
    drainFifo();
    if (! isLearning()) return; // overflow: keep the existing profile
    learnGeneration.fetch_add (1);
    dop::LearnedProfile p;
    {
        const juce::ScopedLock sl (stateLock);
        p = learner.finish();
    }
    const juce::ScopedLock sl (stateLock);
    auto captured = learner.takeCapturedChannels();
    if (p.valid && p.speechSeconds >= kMinLearnSeconds)
    {
        invalidateCalibration();
        info.profile = p;
        info.message = {};
        trimMeasured = false; trimCeilingDb = 0;
        calibAudio = std::make_shared<const dop::CapturedAudio> (std::move (captured));
        calibAudioFs = currentFs;
        info.canRecalibrate = true;
        learnedWithLowcut = dop::finiteClamp (pLowcut->load(), 20, 200, 80);
        autoApplyPending = pAutopilot->load() > 0.5f;
        deessAnalysisWanted = autoApplyPending;   // danach den De-Esser aus den Zischlauten waehlen
        deessAnalysisRunning = deessApplyPending = false;
        info.deesser = {};
        designDirty = true;
        redesign();
    }
    else
        info.message = "Zu wenig Sprache erkannt (" + juce::String (p.speechSeconds, 1)
                       + " s). Bitte mindestens " + juce::String ((int) kMinLearnSeconds) + " s Sprache abspielen.";
}

void DoppelgangerProcessor::cancelLearning()
{
    const juce::ScopedLock stateGuard (stateLock);
    if (isLearning()) learnGeneration.fetch_add (1);
    drainFifo();
}

void DoppelgangerProcessor::forgetProfile()
{
    const juce::ScopedLock stateGuard (stateLock);
    cancelLearning();
    const juce::ScopedLock sl (stateLock);
    invalidateCalibration();
    info.profile = {};
    info.message = {};
    calibAudio.reset();
    calibAudioFs = 0.0;
    info.canRecalibrate = false;
    stoppedAuto = false;
    designDirty = true;
    redesign();
}

//==============================================================================
void DoppelgangerProcessor::applyAutopilotSettings()
{
    dop::GridCurve curve {};
    float pitch = 0.0f, mlo = 20.0f, mhi = 12000.0f, learnedLowcut = 80.0f;
    int reg = dop::kMittel;
    dop::LevelerSettings learnedLeveler;
    {
        const juce::ScopedLock sl (stateLock);
        if (! autoApplyPending) return;
        autoApplyPending = false;
        if (! info.profile.valid || pAutopilot->load() <= 0.5f) return;
        learnedLeveler = info.profile.leveler;
        curve = info.profile.curveDb;
        pitch = info.profile.pitchHz;
        reg = effectiveRegister();
        mlo = pMatchLo->load();
        mhi = pMatchHi->load();
        learnedLowcut = learnedWithLowcut;
    }
    const float lowcut = dop::autopilot::suggestLowcut (pitch, learnedLowcut);
    const float amount = dop::autopilot::suggestAmount (curve, reg, lowcut, mlo, mhi);
    auto set = [this] (const char* id, float value)
    {
        if (auto* prm = apvts.getParameter (id))
        {
            prm->beginChangeGesture();
            prm->setValueNotifyingHost (prm->convertTo0to1 (value));
            prm->endChangeGesture();
        }
    };
    if (pGuardMode->load() < .5f) set ("guardMode", isPeakGuardEnabled() ? 2.0f : 1.0f);
    set ("preparation", 1.0f);
    set ("deessNatural", 1.0f);
    set ("lowcut", lowcut);
    set ("amount", std::round (amount * 100.0f));
    if (learnedLeveler.valid)
    {
        set ("levelUp", learnedLeveler.upDb);
        set ("levelDown", learnedLeveler.downDb);
        set ("levelFloor", learnedLeveler.floorBelowTargetDb);
        set ("levelUpTime", learnedLeveler.upSeconds);
        set ("levelDownTime", learnedLeveler.downSeconds);
    }
    set ("learnedLeveler", learnedLeveler.valid ? 1.0f : 0.0f);
}

void DoppelgangerProcessor::applyDeesserChoice()
{
    dop::autopilot::DeesserChoice c;
    {
        const juce::ScopedLock sl (stateLock);
        if (! deessApplyPending) return;
        deessApplyPending = false;
        if (! info.profile.valid || pAutopilot->load() <= 0.5f) return;
        c = info.deesser;
    }
    const bool safeBypass = c.decision == dop::autopilot::DeesserChoice::kInsufficient && pDeessNatural->load() > .5f;
    if (c.decision != dop::autopilot::DeesserChoice::kApplied && c.decision != dop::autopilot::DeesserChoice::kNotNeeded && ! safeBypass) return;
    auto set = [this] (const char* id, float value)
    {
        if (auto* prm = apvts.getParameter (id))
        {
            prm->beginChangeGesture();
            prm->setValueNotifyingHost (prm->convertTo0to1 (value));
            prm->endChangeGesture();
        }
    };
    set ("deessOn", 1.0f);
    set ("deess", safeBypass ? 0.0f : std::round (c.amount * 100.0f));   // nicht noetig: 0 % = Stimme unbearbeitet
    if (c.decision == dop::autopilot::DeesserChoice::kApplied) set ("deessFreq", c.freqHz);
}

std::vector<float> DoppelgangerProcessor::calibrationKey() const
{
    // alles, was die Lautheit nach der Kette veraendert
    std::vector<float> k { lastAmount, lastLowcut, (float) lastRegister, lastMatchLo, lastMatchHi,
                           pDeess->load(), pDeessOn->load(), pDeessFreq->load(), pLeveler->load(), pTarget->load(),
                           rideOffset.load(), eqDeltaDb };
    k.insert (k.end(), lastFineSnap.begin(), lastFineSnap.end());
    for (auto* value : pLearnedLeveler) k.push_back (value->load());
    k.push_back (pDeessHigh->load());
    k.push_back (pDeessNatural->load());
    k.push_back (pPreparation->load());
    k.push_back (pGuardMode->load());
    k.push_back ((float) currentFs);   // measurements from another (or unknown legacy) rate are never certified
    return k;
}

void DoppelgangerProcessor::invalidateCalibration()
{
    ++calibRequestId;
    calibWorker.cancelPending();
    info.calibration = {};
    info.calibrationCurrent = info.calibrationPending = false;
    storedCalibration = {};
    calibratedKey.clear();
    lastCalibKey.clear();
    submittedCalibKey.clear();
    calibDb = 0.0f;
    trimMeasured = false; trimCeilingDb = 0;
    autoApplyPending = false;
    deessAnalysisWanted = deessAnalysisRunning = deessApplyPending = false;
    info.deesser = {};
}

void DoppelgangerProcessor::updateCalibration()
{
    if (isLearning()) return; // finish/cancel first; the old profile must not submit new background work meanwhile
    if (calibAudio != nullptr && calibAudioFs != currentFs)
    {
        invalidateCalibration();
        calibAudio.reset();
        calibAudioFs = 0.0;
    }
    // Ergebnis abholen
    CalibrationWorker::Result fetched;
    if (calibWorker.fetch (fetched) && fetched.id == calibRequestId && info.profile.valid)
    {
        if (fetched.isDeesser)
        {
            info.deesser = fetched.deesser;
            deessAnalysisRunning = false;
            deessApplyPending = true;   // im naechsten Takt ausserhalb der Sperre setzen, danach misst die Lautheit neu
        }
        else
        {
            const auto& res = fetched.calibration;
            info.calibration = res;
            calibratedKey = res.ok ? submittedCalibKey : std::vector<float> {};   // die Messung gilt genau fuer diese Einstellungen
            if (res.ok)
            {
                calibDb = res.calibDb; trimCeilingDb = res.trimCeilingDb; trimMeasured = res.trimMeasured;
            }
            info.calibrationPending = false;
        }
    }

    info.autopilot = pAutopilot->load() > 0.5f;
    info.canRecalibrate = calibAudio != nullptr;
    if (! info.profile.valid || ! info.autopilot)
    {
        info.calibrationCurrent = false;
        info.calibrationPending = false;
        deessAnalysisWanted = deessAnalysisRunning = deessApplyPending = false;
        lastCalibKey.clear();
        submittedCalibKey.clear();
        return;
    }
    const auto key = calibrationKey();
    if (key != lastCalibKey)
    {
        lastCalibKey = key;
        calibKeyChangedAt = juce::Time::getMillisecondCounter();
    }
    if (calibAudio == nullptr)
    {
        // Nach dem Laden: gespeicherte Nachmessung gilt nur fuer die Einstellungen, fuer die sie gemessen wurde
        info.calibration = storedCalibration;
        info.calibrationCurrent = storedCalibration.ok && calibrationKeysMatch (key, calibratedKey);
        info.calibrationPending = false;
        calibDb = info.calibrationCurrent ? storedCalibration.calibDb : 0.0f;
        return;
    }
    // Nach dem Lernen zuerst den De-Esser waehlen (mit Angleichung und Lowcut des Autopiloten), dann nachmessen
    if (deessAnalysisWanted && ! autoApplyPending)
    {
        deessAnalysisWanted = false;
        deessAnalysisRunning = true;
        CalibrationWorker::Request r;
        r.deesser = true;
        r.params.deessNatural = pDeessNatural->load() > 0.5f;
        r.params.deessHighHz = pDeessHigh->load();
        r.params.deessFreqHz = pDeessFreq->load();
        r.audio = calibAudio;
        r.fs = currentFs;
        r.params.lowcutHz = dop::finiteClamp (pLowcut->load(), 20, 200, 80);
        r.params.fineOn = pFineOn->load() > 0.5f;
        for (size_t k = 0; k < (size_t) dop::kFineBands; ++k)
        {
            r.params.fineHz[k] = pFineHz[k]->load();
            r.params.fineDb[k] = pFineDb[k]->load();
            r.params.fineQ[k] = pFineQ[k]->load();
        }
        r.bank = designedBank;
        r.id = deessRequestId = ++calibRequestId;
        calibWorker.submit (std::move (r));
        submittedCalibKey.clear();
    }
    if (deessAnalysisRunning || deessApplyPending || autoApplyPending)
    {
        info.calibrationPending = true;
        info.calibrationCurrent = false;
        return;
    }
    if (key != submittedCalibKey && juce::Time::getMillisecondCounter() - calibKeyChangedAt >= 250)
    {
        submittedCalibKey = key;
        CalibrationWorker::Request r;
        r.audio = calibAudio;
        r.fs = currentFs;
        r.params.lowcutHz = dop::finiteClamp (pLowcut->load(), 20, 200, 80);
        r.learnedLowcutHz = learnedWithLowcut;
        r.params.takeLufs = takeLufs.load();   // exactly the gain reference used in processBlock
        r.params.deessOn = pDeessOn->load() > 0.5f;
        r.params.deess = pDeess->load() * 0.01f;
        r.params.deessFreqHz = pDeessFreq->load();
        r.params.deessHighHz = pDeessHigh->load();
        r.params.deessNatural = pDeessNatural->load() > 0.5f;
        r.params.preparation = isPreparationMode();
        r.params.peakGuard = isPeakGuardEnabled();
        r.params.leveler = pLeveler->load() * 0.01f;
        fillLevelerParams (r.params);
        r.params.targetLufs = pTarget->load();
        r.params.rideOffsetDb = rideOffset.load();
        r.params.fineOn = pFineOn->load() > 0.5f;
        for (size_t k = 0; k < (size_t) dop::kFineBands; ++k)
        {
            r.params.fineHz[k] = pFineHz[k]->load();
            r.params.fineDb[k] = pFineDb[k]->load();
            r.params.fineQ[k] = pFineQ[k]->load();
        }
        r.bank = designedBank;
        r.eqDeltaDb = eqDeltaDb;
        r.id = ++calibRequestId;
        info.calibrationPending = true;
        calibWorker.submit (std::move (r));
    }
    info.calibrationCurrent = ! info.calibrationPending && info.calibration.ok && calibrationKeysMatch (key, calibratedKey);
}

bool DoppelgangerProcessor::calibrationKeysMatch (const std::vector<float>& a, const std::vector<float>& b)
{
    // Gespeicherte Werte (Profilkurve mit drei Nachkommastellen) koennen minimal abweichen; 0,01 ist bei allen
    // Eintraegen (Prozent, Hz, LUFS, dB) weit unter jeder hoer- oder messbaren Aenderung.
    if (a.empty() || a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (! (std::abs (a[i] - b[i]) <= 0.01f)) return false;
    return true;
}

void DoppelgangerProcessor::waitForCalibration (int timeoutMs)
{
    const auto start = juce::Time::getMillisecondCounter();
    while (juce::Time::getMillisecondCounter() - start < (juce::uint32) timeoutMs)
    {
        timerCallback();   // wie der Prozessor-Takt: setzt auch ausstehende Autopilot-Werte
        {
            const juce::ScopedLock sl (stateLock);
            if (! info.calibrationPending && ! deessAnalysisRunning && ! deessApplyPending && ! autoApplyPending
                && (info.calibrationCurrent || calibAudio == nullptr || ! info.autopilot)) return;
        }
        juce::Thread::sleep (5);
    }
}

void DoppelgangerProcessor::CalibrationWorker::submit (Request r)
{
    const juce::ScopedLock sl (lock);
    request = std::move (r);
    hasRequest = true;
    cancel = true;   // laufende Rechnung fuer alte Einstellungen abbrechen
    notify();
}

void DoppelgangerProcessor::CalibrationWorker::cancelPending()
{
    const juce::ScopedLock sl (lock);
    cancel = true;
    request = {};
    hasRequest = hasResult = false;
}

bool DoppelgangerProcessor::CalibrationWorker::fetch (Result& out)
{
    const juce::ScopedLock sl (lock);
    if (! hasResult) return false;
    hasResult = false;
    out = result;
    return true;
}

void DoppelgangerProcessor::CalibrationWorker::run()
{
    while (! threadShouldExit())
    {
        Request r;
        {
            const juce::ScopedLock sl (lock);
            if (hasRequest) { r = std::move (request); request = {}; hasRequest = false; cancel = false; }
        }
        if (r.audio == nullptr) { wait (-1); continue; }
        Result res;
        res.id = r.id;
        res.isDeesser = r.deesser;
        if (r.deesser) res.deesser = dop::autopilot::chooseDeesser (r.audio->mono(), r.fs, r.params, r.bank, &cancel);
        else res.calibration = dop::autopilot::calibrate (*r.audio, r.fs, r.params, r.bank, r.eqDeltaDb, r.learnedLowcutHz, &cancel);
        const juce::ScopedLock sl (lock);
        if (! hasRequest && ! cancel.load())   // cancelled jobs must not publish after CLEAR/new learning/rate change
        {
            result = res;
            hasResult = true;
        }
    }
}

float DoppelgangerProcessor::learnedSecondsSoFar() const
{
    const juce::ScopedLock sl (stateLock);
    return learner.speechSeconds();
}

DoppelgangerProcessor::DisplayInfo DoppelgangerProcessor::getDisplayInfo() const
{
    const juce::ScopedLock sl (stateLock);
    return info;
}

//==============================================================================
juce::AudioProcessorEditor* DoppelgangerProcessor::createEditor()
{
    return new DoppelgangerEditor (*this);
}

void DoppelgangerProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    const juce::ScopedLock stateGuard (stateLock);
    auto state = apvts.copyState();
    state.removeChild (state.getChildWithName ("PROFILE"), nullptr);
    {
        const juce::ScopedLock sl (stateLock);
        if (info.profile.valid)
        {
            juce::ValueTree pt ("PROFILE");
            juce::StringArray vals;
            for (float v : info.profile.curveDb) vals.add (juce::String (v, 3));
            pt.setProperty ("curve", vals.joinIntoString (" "), nullptr);
            pt.setProperty ("pitch", info.profile.pitchHz, nullptr);
            pt.setProperty ("seconds", info.profile.speechSeconds, nullptr);
            pt.setProperty ("lufs", info.profile.loudnessLufs, nullptr);
            pt.setProperty ("loudnessChannels", info.profile.loudnessChannels, nullptr);
            pt.setProperty ("typical", info.profile.typicalOffsetDb, nullptr);
            pt.setProperty ("snr", info.profile.noiseSnrDb, nullptr);
            pt.setProperty ("clipped", info.profile.clippedSamples, nullptr);
            if (info.profile.leveler.valid)
            {
                pt.setProperty ("levelerMeasured", true, nullptr);
                pt.setProperty ("levelUp", info.profile.leveler.upDb, nullptr);
                pt.setProperty ("levelDown", info.profile.leveler.downDb, nullptr);
                pt.setProperty ("levelFloor", info.profile.leveler.floorBelowTargetDb, nullptr);
                pt.setProperty ("levelUpTime", info.profile.leveler.upSeconds, nullptr);
                pt.setProperty ("levelDownTime", info.profile.leveler.downSeconds, nullptr);
            }
            if (info.deesser.decision != dop::autopilot::DeesserChoice::kNone)   // nur fuer den Pruefbericht
            {
                const auto& d = info.deesser;
                pt.setProperty ("deessDecision", d.decision, nullptr);
                pt.setProperty ("deessReason", d.reason, nullptr);
                pt.setProperty ("deessEvents", d.events, nullptr);
                pt.setProperty ("deessSeconds", d.sibilantSeconds, nullptr);
                pt.setProperty ("deessFreqChosen", d.freqHz, nullptr);
                pt.setProperty ("deessAmount", d.amount, nullptr);
                pt.setProperty ("deessBefore", d.sharpnessBeforeDb, nullptr);
                pt.setProperty ("deessAfter", d.sharpnessAfterDb, nullptr);
                pt.setProperty ("deessReduction", d.sibilantReductionDb, nullptr);
                pt.setProperty ("deessVowel", d.vowelCostDb, nullptr);
            }
            if (info.calibration.ok)
            {
                pt.setProperty ("calib", info.calibration.calibDb, nullptr);
                pt.setProperty ("calibLufs", info.calibration.outLufs, nullptr);
                pt.setProperty ("calibPeak", info.calibration.peakDb, nullptr);
                pt.setProperty ("calibGuard", info.calibration.guardDb, nullptr);
                pt.setProperty ("calibTruePeak", info.calibration.truePeakDb, nullptr);
                if (info.calibration.trimMeasured)
                {
                    pt.setProperty ("trimCeiling", info.calibration.trimCeilingDb, nullptr);
                    pt.setProperty ("headroomLimited", info.calibration.headroomLimited, nullptr);
                }
                juce::StringArray keyText;   // fuer welche Einstellungen gemessen wurde
                for (float v : calibratedKey) keyText.add (juce::String (v, 6));
                pt.setProperty ("calibKey", keyText.joinIntoString (" "), nullptr);
                pt.setProperty ("calibPerChannel", 1, nullptr);   // Nachmessung kanalgetrennt gerechnet
            }
            state.appendChild (pt, nullptr);
        }
    }
    std::unique_ptr<juce::XmlElement> xml (state.createXml());
    copyXmlToBinary (*xml, destData);
}

void DoppelgangerProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    const juce::ScopedLock stateGuard (stateLock);
    std::unique_ptr<juce::XmlElement> xml (getXmlFromBinary (data, sizeInBytes));
    if (xml == nullptr || ! xml->hasTagName (apvts.state.getType())) return;
    auto state = juce::ValueTree::fromXml (*xml);

    dop::LearnedProfile p;
    dop::autopilot::Calibration loadedCalib;
    dop::autopilot::DeesserChoice loadedDeess;
    std::vector<float> loadedKey;
    const auto pt = state.getChildWithName ("PROFILE");
    if (pt.isValid())
    {
        juce::StringArray vals;
        vals.addTokens (pt.getProperty ("curve").toString(), " ", "");
        vals.removeEmptyStrings();
        if (vals.size() == dop::kRefGridPoints)
        {
            bool parsed = true;
            for (int i = 0; i < dop::kRefGridPoints; ++i)
            {
                const auto* text = vals[i].toRawUTF8();
                const auto* end = text + vals[i].getNumBytesAsUTF8();
                const auto result = std::from_chars (text, end, p.curveDb[(size_t) i]);
                parsed = parsed && result.ec == std::errc {} && result.ptr == end;
            }
            p.pitchHz = (float) pt.getProperty ("pitch", 0.0f);
            p.speechSeconds = (float) pt.getProperty ("seconds", 0.0f);
            p.loudnessLufs = (float) pt.getProperty ("lufs", -100.0f);
            p.loudnessChannels = (int) pt.getProperty ("loudnessChannels", 1);
            p.typicalOffsetDb = (float) pt.getProperty ("typical", -2.5f);
            p.noiseSnrDb = (float) pt.getProperty ("snr", -1.0f);
            p.clippedSamples = (int) pt.getProperty ("clipped", 0);
            p.leveler.valid = (bool) pt.getProperty ("levelerMeasured", false);
            p.leveler.upDb = (float) pt.getProperty ("levelUp", 3.0f);
            p.leveler.downDb = (float) pt.getProperty ("levelDown", 4.0f);
            p.leveler.floorBelowTargetDb = (float) pt.getProperty ("levelFloor", 16.0f);
            p.leveler.upSeconds = (float) pt.getProperty ("levelUpTime", 1.5f);
            p.leveler.downSeconds = (float) pt.getProperty ("levelDownTime", 0.8f);
            p.valid = parsed && dop::isValidProfile (p);
            if (p.valid && pt.hasProperty ("deessDecision"))
            {
                auto num = [&pt] (const char* id) { const float v = (float) pt.getProperty (id, 0.0f); return std::isfinite (v) ? v : 0.0f; };
                loadedDeess.decision = juce::jlimit (0, 3, (int) pt.getProperty ("deessDecision", 0));
                loadedDeess.reason = juce::jlimit (0, 4, (int) pt.getProperty ("deessReason", 0));
                loadedDeess.events = juce::jmax (0, (int) pt.getProperty ("deessEvents", 0));
                loadedDeess.sibilantSeconds = num ("deessSeconds");
                loadedDeess.freqHz = num ("deessFreqChosen");
                loadedDeess.amount = juce::jlimit (0.0f, 1.0f, num ("deessAmount"));
                loadedDeess.sharpnessBeforeDb = num ("deessBefore");
                loadedDeess.sharpnessAfterDb = num ("deessAfter");
                loadedDeess.sibilantReductionDb = num ("deessReduction");
                loadedDeess.vowelCostDb = num ("deessVowel");
            }
            if (p.valid && pt.hasProperty ("calib"))
            {
                loadedCalib.calibDb = (float) pt.getProperty ("calib", 0.0f);
                loadedCalib.trimMeasured = pt.hasProperty ("trimCeiling");
                loadedCalib.trimCeilingDb = (float) pt.getProperty ("trimCeiling", 40.0f);
                if (! std::isfinite (loadedCalib.trimCeilingDb) || loadedCalib.trimCeilingDb < -40 || loadedCalib.trimCeilingDb > 40)
                { loadedCalib.trimMeasured = false; loadedCalib.trimCeilingDb = 0; }
                loadedCalib.headroomLimited = (bool) pt.getProperty ("headroomLimited", false);
                loadedCalib.outLufs = (float) pt.getProperty ("calibLufs", -100.0f);
                loadedCalib.peakDb = (float) pt.getProperty ("calibPeak", -100.0f);
                loadedCalib.guardDb = juce::jlimit (0.0f, 60.0f, (float) pt.getProperty ("calibGuard", 0.0f));
                loadedCalib.truePeakDb = (float) pt.getProperty ("calibTruePeak", -100.0f);
                if (! std::isfinite (loadedCalib.truePeakDb)) loadedCalib.truePeakDb = -100.0f;
                juce::StringArray keyText;   // fehlt in Projekten aus 1.8/1.9: dann gilt die Messung nie als geprueft
                keyText.addTokens (pt.getProperty ("calibKey").toString(), " ", "");
                keyText.removeEmptyStrings();
                for (auto& t : keyText) loadedKey.push_back (t.getFloatValue());
                // Aeltere Stereo-Nachmessungen liefen einkanalig mit 0,5*(L+R) und konnten bei starkem Spitzenschutz
                // vom Ausgang abweichen: Wert behalten, aber nicht als geprueft fuehren (wie Projekte aus 1.8/1.9)
                if (p.loudnessChannels > 1 && ! pt.hasProperty ("calibPerChannel")) loadedKey.clear();
                loadedCalib.ok = std::isfinite (loadedCalib.calibDb) && std::abs (loadedCalib.calibDb) <= dop::Engine::kMaxCalibDb
                                 && std::isfinite (loadedCalib.outLufs) && std::isfinite (loadedCalib.peakDb);
                if (! loadedCalib.ok) loadedCalib = {};
            }
        }
        state.removeChild (pt, nullptr);
    }
    const bool legacyPreparation = ! state.getChildWithProperty ("id", "preparation").isValid()
                                && ! state.getChildWithProperty ("id", "guardMode").isValid();
    for (const char* id : { "preparation", "guardMode", "leveler" })
        if (! state.getChildWithProperty ("id", id).isValid())
        {
            juce::ValueTree parameter ("PARAM"); parameter.setProperty ("id", id, nullptr);
            parameter.setProperty ("value", juce::String (id) == "leveler" ? 50.0f : 0.0f, nullptr);
            state.appendChild (parameter, nullptr);
        }
    const bool legacyLeveler = ! state.getChildWithProperty ("id", "learnedLeveler").isValid();
    const bool legacyDeesser = ! state.getChildWithProperty ("id", "deessNatural").isValid();
    const char* deesserIds[] { "deessHigh", "deessAudition", "deessNatural" };
    const float deesserDefaults[] { 12000.0f, 0.0f, 0.0f };
    for (int i = 0; i < 3; ++i)
        if (! state.getChildWithProperty ("id", deesserIds[i]).isValid())
        {
            juce::ValueTree parameter ("PARAM");
            parameter.setProperty ("id", deesserIds[i], nullptr);
            parameter.setProperty ("value", deesserDefaults[i], nullptr);
            state.appendChild (parameter, nullptr);
        }
    for (size_t i = 0; i < pLearnedLeveler.size(); ++i)
        if (! state.getChildWithProperty ("id", levelerIds[i]).isValid())
        {
            juce::ValueTree parameter ("PARAM");
            parameter.setProperty ("id", levelerIds[i], nullptr);
            parameter.setProperty ("value", levelerDefaults[i], nullptr);
            state.appendChild (parameter, nullptr);
        }
    // Insert missing neutral groups before the rate, respecting any already-present tail groups.
    const int prepTail = legacyPreparation ? 0 : 2;
    if (legacyLeveler && loadedKey.size() + pLearnedLeveler.size() + (legacyDeesser ? 2 : 0) + (legacyPreparation ? 2 : 0) == calibrationKey().size())
        loadedKey.insert (loadedKey.end() - 1 - prepTail - (legacyDeesser ? 0 : 2), std::begin (levelerDefaults), std::end (levelerDefaults));
    if (legacyDeesser && loadedKey.size() + 2 + (legacyPreparation ? 2 : 0) == calibrationKey().size())
        loadedKey.insert (loadedKey.end() - 1 - prepTail, { 12000.0f, 0.0f });
    if (legacyPreparation && loadedKey.size() + 2 == calibrationKey().size())
        loadedKey.insert (loadedKey.end() - 1, { 0.0f, 0.0f });
    cancelLearning();
    stoppedAuto = false;
    apvts.replaceState (state);
    if (isPreparationMode() && ! loadedCalib.trimMeasured)
    { loadedKey.clear(); loadedCalib.ok = false; }
    {
        const juce::ScopedLock sl (stateLock);
        // Derselbe Zustand noch einmal geladen (Undo, Preset-Vergleich, Host-Rundreise): gelerntes Audio und
        // ausstehende Autopilot-Schritte behalten, sonst gilt das Profil als aus einem Projekt geladen.
        bool sameProfile = p.valid && info.profile.valid && std::abs (p.loudnessLufs - info.profile.loudnessLufs) < 1e-3f
                           && std::abs (p.pitchHz - info.profile.pitchHz) < 1e-3f && p.loudnessChannels == info.profile.loudnessChannels;
        for (size_t k = 0; sameProfile && k < p.curveDb.size(); ++k)   // gespeichert mit drei Nachkommastellen
            sameProfile = std::abs (p.curveDb[k] - info.profile.curveDb[k]) < 1e-3f;
        info.profile = p;
        info.message = {};
        if (! sameProfile)
        {
            trimMeasured = loadedCalib.trimMeasured; trimCeilingDb = loadedCalib.trimCeilingDb;
            ++calibRequestId;   // laufende Nachmessung/De-Esser-Wahl gehoert zum alten Profil: Ergebnis verwerfen
            calibWorker.cancelPending();
            info.calibrationPending = false;
            info.calibrationCurrent = false;
            calibAudio.reset();
            calibAudioFs = 0.0;
            autoApplyPending = false;
            deessAnalysisWanted = deessAnalysisRunning = deessApplyPending = false;
            info.deesser = loadedDeess;
        }
        storedCalibration = loadedCalib;
        if (! sameProfile || ! info.calibration.ok
            || (loadedCalib.ok && ! calibrationKeysMatch (loadedKey, calibratedKey)))
        {
            info.calibration = loadedCalib;
            calibratedKey = loadedCalib.ok ? loadedKey : std::vector<float> {};
            calibDb = loadedCalib.ok ? loadedCalib.calibDb : 0.0f;
            trimMeasured = loadedCalib.ok && loadedCalib.trimMeasured;
            trimCeilingDb = loadedCalib.trimCeilingDb;
        }
        lastCalibKey.clear();
        submittedCalibKey.clear();
    }
    designDirty = true;
    redesign(); // state restore must not depend on an editor or message-loop tick
    calibDb = info.calibration.ok && calibrationKeysMatch (calibrationKey(), calibratedKey)
                ? info.calibration.calibDb : 0.0f;
}

juce::var DoppelgangerProcessor::getUiProperty (const juce::Identifier& key, const juce::var& fallback) const
{
    const juce::ScopedLock guard (stateLock);
    return apvts.state.getProperty (key, fallback);
}

void DoppelgangerProcessor::setUiProperty (const juce::Identifier& key, const juce::var& value)
{
    const juce::ScopedLock guard (stateLock);
    apvts.state.setProperty (key, value, nullptr);
}

// Pflicht fuer JUCE: Die Factory-Funktion erzeugt die Instanz des Plugins.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new DoppelgangerProcessor();
}
