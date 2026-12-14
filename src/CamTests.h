#pragma once

#include <juce_core/juce_core.h>

namespace taw
{
// Take cams' self-tests (CamTests.cpp).
int camSpike (const juce::String& device, const juce::File& scratch); // taw --camtest: a real camera's numbers
int camGridTest();                                                   // taw --camgridtest
int camTakesTest (const juce::File& dir);                            // taw --camtakestest <dir>
} // namespace taw
