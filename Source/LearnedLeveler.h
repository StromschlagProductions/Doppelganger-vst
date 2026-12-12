#pragma once
#include <algorithm>
#include <cmath>
#include <vector>

namespace dop {

// Settings are measured off the audio thread from 400 ms K-weighted blocks.
// They describe a slow gain rider, not a compressor or noise gate.
struct LevelerSettings
{
    bool valid = false;
    float upDb = 3.0f, downDb = 4.0f;
    float floorBelowTargetDb = 16.0f;
    float upSeconds = 1.5f, downSeconds = 0.8f;
};

inline bool validLevelerSettings (const LevelerSettings& s)
{
    return std::isfinite (s.upDb) && s.upDb >= 0 && s.upDb <= 10
        && std::isfinite (s.downDb) && s.downDb >= 0 && s.downDb <= 10
        && std::isfinite (s.floorBelowTargetDb) && s.floorBelowTargetDb >= 6 && s.floorBelowTargetDb <= 40
        && std::isfinite (s.upSeconds) && s.upSeconds >= .5f && s.upSeconds <= 4
        && std::isfinite (s.downSeconds) && s.downSeconds >= .3f && s.downSeconds <= 3;
}

inline LevelerSettings learnLeveler (const std::vector<double>& powers, float integratedLufs)
{
    LevelerSettings result;
    if (! std::isfinite (integratedLufs) || integratedLufs <= -70.0f) return result;
    std::vector<double> active, quiet, changes;
    double previous = 0; bool previousActive = false;
    for (double power : powers)
    {
        if (! std::isfinite (power) || power <= 0) { previousActive = false; continue; }
        const double level = -0.691 + 10.0 * std::log10 (power);
        const bool speech = level > integratedLufs - 10.0 && level > -70.0;
        if (speech)
        {
            active.push_back (level);
            if (previousActive) changes.push_back (std::abs (level - previous));
        }
        else if (level > -90.0) quiet.push_back (level);
        previous = level; previousActive = speech;
    }
    // At least four seconds of useful observations; leave existing settings alone otherwise.
    if (active.size() < 40) return result;
    auto percentile = [] (std::vector<double> values, double q)
    {
        std::sort (values.begin(), values.end());
        return values[(size_t) std::lround (q * (values.size() - 1))];
    };
    double typical = 0;
    for (double v : active) typical += v;
    typical /= active.size();
    auto quarterDb = [] (double v) { return (float) (std::round (v * 4.0) / 4.0); };
    // One LU dead band keeps small expressive differences out of the control signal.
    result.upDb = quarterDb (std::clamp (0.7 * (typical - percentile (active, .10) - 1.0), 0.0, 4.0));
    result.downDb = quarterDb (std::clamp (0.7 * (percentile (active, .90) - typical - 1.0), 0.0, 6.0));
    // Relative to the target, so changing target or recording gain does not change pause handling.
    // Only use a measured background cluster with a clear separation. This is not a speech classifier.
    double distance = 16.0;
    if (quiet.size() >= 8)
    {
        const double background = percentile (quiet, .50);
        const double lowSpeech = percentile (active, .05);
        if (lowSpeech - background >= 10.0)
            distance = std::clamp ((double) integratedLufs - (background + lowSpeech) * 0.5, 12.0, 32.0);
    }
    result.floorBelowTargetDb = quarterDb (distance);
    // Fast syllabic changes ask for MORE smoothing, not syllable-by-syllable gain correction.
    const double movement = changes.empty() ? 0.0 : std::clamp (percentile (changes, .75), 0.0, 1.5);
    result.upSeconds = (float) (std::round ((1.5 + movement) * 10.0) / 10.0);
    result.downSeconds = (float) (std::round ((0.8 + movement * 0.4) * 10.0) / 10.0);
    result.valid = true;
    return result;
}
} // namespace dop
