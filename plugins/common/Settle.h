#pragma once

#include <juce_events/juce_events.h>

#if JUCE_MAC
 #include <CoreFoundation/CoreFoundation.h>
#endif

namespace taw::stock
{
// For the test tools: delivers the messages and timers of the next ms milliseconds. Message
// thread. On macOS JUCE's own loop is [NSApp run], and a command-line tool has no NSApp: it would
// return at once, with nothing delivered.
inline void settle (int ms)
{
#if JUCE_MAC
    const auto until = juce::Time::getMillisecondCounterHiRes() + ms;

    for (double left = ms; left > 0.0; left = until - juce::Time::getMillisecondCounterHiRes())
        CFRunLoopRunInMode (kCFRunLoopDefaultMode, left / 1000.0, true);
#else
    juce::Timer::callAfterDelay (ms, [] { juce::MessageManager::getInstance()->stopDispatchLoop(); });
    juce::MessageManager::getInstance()->runDispatchLoop();
#endif
}
} // namespace taw::stock
