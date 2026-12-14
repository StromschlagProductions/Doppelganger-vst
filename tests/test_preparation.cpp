#include "TestSupport.h"
#include <memory>

namespace {
std::vector<float> tone (double fs, double seconds, double amplitude)
{
    std::vector<float> x ((size_t) (fs * seconds));
    for (size_t i = 0; i < x.size(); ++i) x[i] = (float) (amplitude * std::sin (2 * dop::kPi * 1000 * i / fs));
    return x;
}
void fixedTrim()
{
    dop::EngineParams p; p.lowcutHz = 20; p.deessOn = false; p.leveler = 0; p.preparation = true;
    p.takeLufs = -30; p.targetLufs = -23; p.trimCeilingDb = 40;
    dop::Engine e; e.prepare (48000); e.setParams (p); e.reset();
    auto x = tone (48000, 2, .01); auto source = x; float* ch[] { x.data() };
    e.process (ch, 1, (int) x.size(), nullptr);
    const double gain = std::pow (10.0, 7.0 / 20);
    for (size_t i = 0; i < x.size(); ++i) CHECK (std::abs (x[i] - source[i] * gain) < 1e-7);
    CHECK (e.meterRideDb.load() == 0 && e.meterGuardDb.load() == 0);
    p.targetLufs = -26; e.setParams (p); x = source; ch[0] = x.data(); e.process (ch, 1, (int) x.size(), nullptr);
    CHECK (std::abs (e.meterStaticDb.load() - 4) < .001);
    p.targetLufs = -14; p.trimCeilingDb = 2; e.setParams (p); e.reset(); x = source; ch[0] = x.data(); e.process (ch, 1, (int) x.size(), nullptr);
    CHECK (std::abs (e.meterStaticDb.load() - 2) < .001);
}
void pause (double fs, int block)
{
    const auto reference = tone (fs, 4, .1);
    const double level = dop::autopilot::integratedLoudness (reference, fs, 20);
    const double amplitude = .1 * std::pow (10., (-23 - level) / 20);
    dop::EngineParams p; p.lowcutHz = 20; p.deessOn = false; p.preparation = true; p.trimCeilingDb = 40;
    p.learnedLeveler = true; p.leveler = .5f; p.rideOffsetDb = 0;
    p.levelerSettings.upDb = 3; p.levelerSettings.downDb = 4;
    auto e = std::make_unique<dop::Engine>(); e->prepare (fs); e->setParams (p); e->reset();
    double pauseMax = 0, restartMax = 0, quietGain = 0, loudGain = 0, tailPower = 0;
    std::vector<float> buffer ((size_t) block);
    for (int off = 0; off < (int) (34 * fs); off += block)
    {
        const int n = std::min (block, (int) (34 * fs) - off);
        for (int i = 0; i < n; ++i)
        {
            const double t = (off + i) / fs;
            const double scale = t < 8 ? 1 : t < 10 ? 0 : t < 18 ? 1 : t < 25 ? .45 : t < 32 ? 2 : 1e-5;
            buffer[(size_t) i] = (float) (scale * amplitude * std::sin (2 * dop::kPi * 1000 * (off + i) / fs));
        }
        float* ch[] { buffer.data() }; e->process (ch, 1, n, nullptr);
        const double t = (off + n) / fs, ride = e->meterRideDb.load();
        if (t >= 8 && t < 10) pauseMax = std::max (pauseMax, ride);
        if (t >= 10 && t < 11) restartMax = std::max (restartMax, ride);
        if (t > 24 && t < 25) quietGain = ride;
        if (t > 31 && t < 32) loudGain = ride;
        if (t > 33) for (int i = 0; i < n; ++i) tailPower += buffer[(size_t) i] * buffer[(size_t) i];
    }
    CHECK (pauseMax < .1 && restartMax < .1); // old 2.6 rises by about 0.9 dB in this pause
    CHECK (quietGain > 1.2 && quietGain <= 1.501); // real quiet speech still gets a bounded lift
    CHECK (loudGain < -1.5 && loudGain >= -2.001);
    CHECK (tailPower > 0); // control hold, never an audio gate
}
void measuredTrim (double fs, bool stereo)
{
    dop::CapturedAudio audio; audio.left = voice (fs, 5);
    audio.left[(size_t) (2 * fs)] = .8f; // isolated high crest, no input clipping
    if (stereo) { audio.right = audio.left; for (auto& v : audio.right) v *= -.6f; }
    dop::EngineParams p; p.preparation = true; p.leveler = 0; p.deessOn = false; p.lowcutHz = 20;
    p.targetLufs = -14;
    p.takeLufs = dop::autopilot::integratedLoudness (audio, fs, 20) - (stereo ? 3.0103f : 0);
    const auto r = dop::autopilot::calibrate (audio, fs, p, dop::flatBank().coeffs, 0, 20);
    CHECK (r.ok && r.trimMeasured && r.headroomLimited);
    CHECK (r.guardDb == 0 && r.truePeakDb <= -.99f && r.outLufs < p.targetLufs - 1);
    p.calibDb = r.calibDb; p.trimCeilingDb = r.trimCeilingDb;
    dop::Engine engine; engine.prepare (fs); engine.setParams (p); engine.reset();
    auto left = audio.left, right = audio.right; float* channels[] { left.data(), stereo ? right.data() : nullptr };
    engine.process (channels, stereo ? 2 : 1, (int) left.size(), nullptr);
    CHECK (std::abs (engine.meterIntLufs.load() - r.outLufs) < .06f);
    CHECK (engine.meterGuardDb.load() == 0);
    p.targetLufs = -30;
    const auto lower = dop::autopilot::calibrate (audio, fs, p, dop::flatBank().coeffs, 0, 20);
    CHECK (lower.ok && lower.trimMeasured && ! lower.headroomLimited);
    CHECK (std::abs (lower.outLufs + 30) < .1f);
    CHECK (std::abs (lower.trimCeilingDb - r.trimCeilingDb) < .001f); // headroom does not assume -23
}
}
int main()
{
    fixedTrim();
    for (double fs : { 44100., 48000., 96000., 192000. })
    { pause (fs, 137); measuredTrim (fs, false); measuredTrim (fs, true); }
    std::puts ("Track preparation: fixed trim, headroom, target changes, pause/onset control and open tails passed");
}
