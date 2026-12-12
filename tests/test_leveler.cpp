#include "TestSupport.h"
#include <limits>

static double powerAt (double lufs) { return std::pow (10.0, (lufs + .691) / 10.0); }

static void learning()
{
    std::vector<double> blocks;
    for (int i = 0; i < 240; ++i)
        blocks.push_back (powerAt (i % 60 < 10 ? -65 : i % 60 < 25 ? -31 : i % 60 < 50 ? -24 : -20));
    const auto a = dop::learnLeveler (blocks, -25);
    for (double& p : blocks) p *= std::pow (10.0, -24.0 / 10.0);
    const auto b = dop::learnLeveler (blocks, -49);
    CHECK (a.valid && b.valid);
    CHECK (a.upDb == b.upDb && a.downDb == b.downDb);
    CHECK (a.floorBelowTargetDb == b.floorBelowTargetDb);
    CHECK (a.upSeconds == b.upSeconds && a.downSeconds == b.downSeconds);
    CHECK (a.upDb <= 4 && a.downDb <= 6 && a.floorBelowTargetDb >= 12);
    const auto steady = dop::learnLeveler (std::vector<double> (100, powerAt (-23)), -23);
    CHECK (steady.valid && steady.upDb == 0 && steady.downDb == 0);
    CHECK (! dop::learnLeveler ({}, -23).valid);
    CHECK (! dop::learnLeveler (std::vector<double> (20, powerAt (-23)), -23).valid);
    CHECK (! dop::learnLeveler (blocks, std::numeric_limits<float>::quiet_NaN()).valid);
}

static void ride (double fs)
{
    dop::Engine engine; engine.prepare (fs);
    dop::EngineParams p; p.lowcutHz = 20; p.deessOn = false;
    p.learnedLeveler = true; p.leveler = 1;
    p.levelerSettings.upDb = 3; p.levelerSettings.downDb = 5;
    engine.setParams (p);
    double held = 0, later = 0, quietPower = 0;
    for (int block = 0; block < (int) (44 * fs / 512); ++block)
    {
        float samples[512];
        const double time = block * 512.0 / fs;
        const double amplitude = time < 8 ? .1 : time < 18 ? .4 : time < 30 ? .025 : .00001;
        for (int i = 0; i < 512; ++i) samples[i] = (float) (amplitude * std::sin (2 * dop::kPi * 1000 * (block * 512.0 + i) / fs));
        float* channels[] { samples }; engine.process (channels, 1, 512, nullptr);
        const double gain = engine.meterRideDb.load();
        CHECK (gain >= -5.001 && gain <= 3.001);
        if (time > 17 && time < 17.1) CHECK (gain < -4.8);
        if (time > 29 && time < 29.1) CHECK (gain > 2.8);
        if (time > 35 && time < 35.1) held = gain;
        if (time > 42) { later = gain; for (float v : samples) quietPower += v * v; }
    }
    CHECK (std::abs (held - later) < .001); // no noise chasing after detector/second smoothing settle
    CHECK (quietPower > 0);                // no gate: quiet tails remain audible in the signal
    engine.prepare (fs * 2); engine.setParams (p); // configured times survive re-prepare
    CHECK (engine.latencySamples() == 0);
}

static std::vector<float> render (dop::EngineParams p, int chunk)
{
    auto x = voice (48000, 5);
    dop::Engine engine; engine.prepare (48000); engine.setParams (p);
    for (size_t off = 0; off < x.size(); off += (size_t) chunk)
    {
        float* channels[] { x.data() + off };
        engine.process (channels, 1, (int) std::min ((size_t) chunk, x.size() - off), nullptr);
    }
    return x;
}

static void calibratedPlayback()
{
    for (double fs : { 44100., 48000. })
        for (float scale : { 1.0f, 0.063095734f }) // same recording at -24 dB
        {
            auto input = voice (fs, 12);
            for (size_t i = 0; i < input.size(); ++i)
                input[i] *= scale * (i < (size_t) (4 * fs) ? 0.6f : i < (size_t) (8 * fs) ? 1.4f : 1.0f);
            dop::Learner learner; learner.prepare (fs); learner.push (input.data(), (int) input.size());
            const auto profile = learner.finish(); CHECK (profile.leveler.valid);
            dop::EngineParams p; p.lowcutHz = 20; p.deessOn = false;
            p.takeLufs = profile.loudnessLufs; p.rideOffsetDb = profile.typicalOffsetDb;
            p.learnedLeveler = true; p.levelerSettings = profile.leveler;
            const auto calibration = dop::autopilot::calibrate (input, fs, p, dop::flatBank().coeffs, 0, 20);
            CHECK (calibration.ok && std::abs (calibration.outLufs - p.targetLufs) < .1f);
            p.calibDb = calibration.calibDb; p.peakGuard = true;
            dop::Engine engine; engine.prepare (fs); engine.setParams (p);
            auto output = input; float* channels[] { output.data() };
            engine.process (channels, 1, (int) output.size(), nullptr);
            const float actual = dop::autopilot::integratedLoudness (output, fs);
            CHECK (std::abs (actual - calibration.outLufs) < .06f);
            std::printf ("fs %.0f, recording scale %.4f, calibration %.3f, playback %.3f LUFS\n", fs, scale, calibration.outLufs, actual);
        }
}

int main()
{
    dop::LearnedProfile malformed; malformed.leveler.valid = true;
    malformed.leveler.upSeconds = std::numeric_limits<float>::quiet_NaN();
    CHECK (! dop::isValidProfile (malformed));
    learning(); calibratedPlayback();
    ride (44100); ride (48000);
    dop::EngineParams p; p.learnedLeveler = true;
    CHECK (render (p, 17) == render (p, 1024));
    p.learnedLeveler = false;
    const auto legacy = render (p, 512);
    p.levelerSettings.upDb = 0; p.levelerSettings.downDb = 10;
    p.levelerSettings.floorBelowTargetDb = 40; p.levelerSettings.upSeconds = 4;
    CHECK (legacy == render (p, 512)); // saved 2.3 mode ignores learned settings
    std::puts ("Learned leveler: gain invariance, conservative ranges, pause hold, open tails and block-size checks passed");
}
