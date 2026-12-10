#pragma once
#include <juce_core/juce_core.h>
#include <cmath>

// Display units and editable values must describe the same physical quantity.
namespace stromtext
{
inline float number (juce::String text, float fallback = 0.0f)
{
    text = text.trim().replaceCharacter (',', '.').replace (juce::CharPointer_UTF8 ("\xe2\x88\x92"), "-");
    if (! text.containsAnyOf ("0123456789")) return fallback;
    const float value = text.getFloatValue();
    return std::isfinite (value) ? value : fallback;
}
inline float percent (const juce::String& text) { return number (text) * 0.01f; }
inline float frequency (const juce::String& text)
{ return number (text) * (text.containsIgnoreCase ("khz") ? 1000.0f : 1.0f); }
inline float pan (juce::String text)
{
    text = text.trim();
    if (text.equalsIgnoreCase ("Mitte")) return 0;
    const bool left = text.startsWithIgnoreCase ("L");
    const bool directed = left || text.startsWithIgnoreCase ("R");
    if (directed) text = text.substring (1).trim();
    const float value = percent (text);
    return directed ? (left ? -1.0f : 1.0f) * std::abs (value) : value;
}
}
