/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/HashMap.h>
#include <AK/String.h>
#include <AK/Types.h>

namespace WebView {

// What a message a WebUI page sends to the browser asks of the user. Script in the page may send any message by itself,
// so a message that changes what only the user may change needs the user's own input in the page, which the UI process
// saw. See WebContentPage::has_user_gesture_for_privileged_action().
enum class WebUIActivation : u8 {
    // A message that only reads, or that the page sends by itself, such as on a timer.
    NotNeeded,
    // A message that the user's click or key press in the page asks for. One input may send several, such as the
    // settings a form saves at once.
    Needed,
    // A message that can't be undone, or that opens something outside the page, such as removing an extension or opening
    // a download. It uses up the input, so one input sends one.
    Consumed,
};

// The messages a page of the application's takes, and what each of them asks of the user. The page takes no others.
using WebUIInterfaceActivations = HashMap<String, WebUIActivation>;

}
