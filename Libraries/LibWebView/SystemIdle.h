/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <LibWebView/Export.h>

namespace WebView {

// How long the user has left the keyboard and mouse alone, in seconds, if the platform says.
WEBVIEW_API Optional<double> system_idle_seconds();

// Whether the screen is locked, if the platform says.
WEBVIEW_API Optional<bool> system_screen_is_locked();

}
