#include "TestSupport.h"
#include "SpeechSynth.h"
#include <cmath>
#include <memory>
#include <algorithm>

namespace
{
std::vector<float> tone (double fs, double hz, double seconds = .4)
{
    std::vector<float> x ((size_t) (fs * seconds));
    for (size_t i = 0; i < x.size(); ++i) x[i] = (float) (.1 * std::sin (2 * dop::kPi * hz * i / fs));
    return x;
}
std::vector<float> render (std::vector<float> x, double fs, dop::EngineParams p, bool variable = false)
{
    auto e = std::make_unique<dop::Engine>(); e->prepare (fs); e->setParams (p); e->reset();
    const int blocks[] { 1, 17, 256, 511, 1024 }; size_t block = 0;
    for (size_t off = 0; off < x.size(); ++block)
    {
        const int n = (int) std::min (x.size() - off, (size_t) (variable ? blocks[block % 5] : 256));
        float* ptr[] { x.data() + off }; e->process (ptr, 1, n, nullptr); off += (size_t) n;
    }
    for (auto v : x) CHECK (std::isfinite (v));
    return x;
}
double power (const std::vector<float>& x, double fs)
{
    double sum = 0; for (size_t i = (size_t) (fs * .1); i < x.size(); ++i) sum += (double) x[i] * x[i];
    return sum;
}
}
int main()
{
    dop::EngineParams p; p.lowcutHz = 20; p.leveler = 0; p.takeLufs = -100; p.peakGuard = false;
    p.deessNatural = true; p.deessFreqHz = 5500; p.deessHighHz = 11000;
    for (double fs : { 22050., 44100., 48000., 96000., 192000. })
    {
        auto x = tone (fs, 6500);
        double previous = 0;
        for (float strength : { 0.f, .001f, .01f, .05f, .1f, .25f, .5f, 1.f })
        {
            p.deess = strength; auto y = render (x, fs, p);
            const double reduction = -10 * std::log10 (power (y, fs) / power (x, fs));
            CHECK (reduction >= previous - .01 && reduction <= 14 * strength + .05);
            if (strength == 0) CHECK (x == y);
            if (strength <= .01f) CHECK (reduction < .2); // no minimum several-dB jump near zero
            previous = reduction;
        }
        // A narrow whistling S must not be categorically exempted as "tonal".
        p.deess = .25f;
        CHECK (-10 * std::log10 (power (render (x, fs, p), fs) / power (x, fs)) > 1);
        CHECK (render (x, fs, p) == render (x, fs, p, true));
        auto normal = render (x, fs, p); p.deessListen = true; auto removed = render (x, fs, p); p.deessListen = false;
        for (size_t i = 0; i < x.size(); ++i) CHECK (std::abs (normal[i] + removed[i] - x[i]) < 1e-6f);
        p.deessAudition = true; p.deessOn = false; auto bandOff = render (x, fs, p);
        p.deessOn = true; p.deess = 1; auto bandOn = render (x, fs, p);
        CHECK (bandOff == bandOn); // pre-reduction audition, not the removed signal
        CHECK (render (x, fs, p) == render (x, fs, p, true));
        auto low = tone (fs, 500); CHECK (power (render (low, fs, p), fs) < power (low, fs) * .001);
        p.deessAudition = false;
    }
    // Lowering the maximum must also cap the releasing envelope and its meter.
    {
        dop::Engine e; e.prepare (48000); p.deess = 1; e.setParams (p); e.reset();
        auto strong = tone (48000, 6500); float* ptr[] { strong.data() };
        e.process (ptr, 1, (int) strong.size(), nullptr);
        CHECK (e.meterDeessDb.load() > 5);
        p.deess = .1f; e.setParams (p); auto weak = tone (48000, 6500); ptr[0] = weak.data();
        e.process (ptr, 1, (int) weak.size(), nullptr);
        CHECK (e.meterDeessDb.load() <= 1.401f);
        p.deess = 0; e.setParams (p); ptr[0] = weak.data(); e.process (ptr, 1, (int) weak.size(), nullptr);
        CHECK (e.meterDeessDb.load() < .001f);
    }
    // Preview has useful monitoring gain, bounded peaks, and leaves no normal-path ducking.
    {
        p.deess = 0; p.deessAudition = true;
        auto quiet = tone (48000, 6500); for (auto& v : quiet) v *= .01f;
        CHECK (10 * std::log10 (power (render (quiet, 48000, p), 48000) / power (quiet, 48000)) > 12);
        auto hot = tone (48000, 6500); for (auto& v : hot) v *= 8;
        const auto heard = render (hot, 48000, p);
        for (auto v : heard) CHECK (std::abs (v) <= .892f);
        dop::Engine withPreview, reference; withPreview.prepare (48000); reference.prepare (48000);
        withPreview.setParams (p); withPreview.reset();
        auto warm = hot; float* ptr[] { warm.data() }; withPreview.process (ptr, 1, (int) warm.size(), nullptr);
        p.deessAudition = false; withPreview.setParams (p); reference.setParams (p); reference.reset();
        auto after = hot, normal = hot; ptr[0] = after.data(); withPreview.process (ptr, 1, (int) after.size(), nullptr);
        ptr[0] = normal.data(); reference.process (ptr, 1, (int) normal.size(), nullptr);
        for (size_t i = 1024; i < after.size(); ++i) CHECK (std::abs (after[i] - normal[i]) < 1e-6f);
    }
    // Visualisation receives the actual pre-attenuation signal and cannot alter the sound.
    {
        auto source = tone (48000, 6500); auto processed = source;
        std::vector<float> tap (source.size()), right (source.size());
        dop::Engine e; e.prepare (48000); p.deess = .5f; e.setParams (p); e.reset();
        float* audio[] { processed.data() };
        e.process (audio, 1, (int) processed.size(), nullptr, nullptr, tap.data(), right.data());
        CHECK (tap == source && right == source);
        CHECK (processed == render (source, 48000, p));
    }
    // Upper-bound selection materially changes the detector/audition band.
    const double fs = 48000; auto x = tone (fs, 14000);
    p.deess = .5f; p.deessAudition = true; p.deessHighHz = 7000;
    const double narrow = power (render (x, fs, p), fs);
    p.deessHighHz = 18000; const double wide = power (render (x, fs, p), fs);
    CHECK (10 * std::log10 (wide / narrow) > 10);
    p.deessAudition = false; p.deessHighHz = 7000;
    const double narrowReduction = -10 * std::log10 (power (render (x, fs, p), fs) / power (x, fs));
    p.deessHighHz = 18000;
    const double wideReduction = -10 * std::log10 (power (render (x, fs, p), fs) / power (x, fs));
    CHECK (wideReduction > narrowReduction + 2);
    // Learning/calibration helpers always render the normal signal, even while monitoring.
    auto speech = voice (fs, 2.5); p.deessHighHz = 12000; p.deess = .25f;
    auto ordinary = dop::autopilot::detail::render (speech, fs, p, dop::flatBank().coeffs, nullptr);
    p.deessAudition = p.deessListen = true;
    CHECK (ordinary == dop::autopilot::detail::render (speech, fs, p, dop::flatBank().coeffs, nullptr));
    p.deessAudition = p.deessListen = false; p.deessHighHz = 12000;
    for (double f0 : { 120., 220. })
        for (double sibilance : { -18., -6., 0. })
        {
            SpeechOptions o; o.f0 = f0; o.bright = true; o.sibDb = sibilance; o.sibPerSecond = 2;
            auto sample = synthSpeech (48000, 12, o);
            auto legacy = p; legacy.deessNatural = false;
            const auto oldChoice = dop::autopilot::chooseDeesser (sample, 48000, legacy, dop::flatBank().coeffs);
            const auto choice = dop::autopilot::chooseDeesser (sample, 48000, p, dop::flatBank().coeffs);
            CHECK (choice.vowelCostDb <= .3f && choice.amount <= .6f);
            if (sibilance == -18) CHECK (choice.decision == dop::autopilot::DeesserChoice::kNotNeeded && choice.amount == 0);
            else
            {
                CHECK (choice.decision == dop::autopilot::DeesserChoice::kApplied && choice.amount > 0);
                CHECK (choice.sharpnessAfterDb < choice.sharpnessBeforeDb);
                CHECK (choice.sharpnessAfterDb >= oldChoice.sharpnessAfterDb - .5f);
            }
        }
    std::puts ("De-esser dosage, range, audition, difference, learning and block invariance passed");
}
