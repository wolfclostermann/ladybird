/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Platform.h>
#include <LibWebView/SystemIdle.h>

#if defined(AK_OS_MACOS)
#    include <CoreFoundation/CoreFoundation.h>
#    include <CoreGraphics/CoreGraphics.h>
#endif

namespace WebView {

Optional<double> system_idle_seconds()
{
#if defined(AK_OS_MACOS)
    return CGEventSourceSecondsSinceLastEventType(kCGEventSourceStateCombinedSessionState, kCGAnyInputEventType);
#else
    // FIXME: Ask the platform: XScreenSaverQueryInfo on X11, ext-idle-notify on Wayland, GetLastInputInfo on Windows.
    return {};
#endif
}

Optional<bool> system_screen_is_locked()
{
#if defined(AK_OS_MACOS)
    auto session = CGSessionCopyCurrentDictionary();
    if (!session)
        return {};
    bool is_locked = false;
    if (auto value = CFDictionaryGetValue(session, CFSTR("CGSSessionScreenIsLocked")); value && CFGetTypeID(value) == CFBooleanGetTypeID())
        is_locked = CFBooleanGetValue(static_cast<CFBooleanRef>(value));
    CFRelease(session);
    return is_locked;
#else
    // FIXME: Ask the platform, such as logind's LockedHint on Linux.
    return {};
#endif
}

}
