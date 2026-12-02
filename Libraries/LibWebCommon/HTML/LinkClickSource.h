/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Types.h>

namespace Web::HTML {

// Who clicked a link the browser is asked to open in a new tab. The renderer says so, and the browser trusts it only
// as far as the user's press it takes for the tab allows (see WebContentPage::did_click_link()).
enum class LinkClickSource : u8 {
    // The user's own click, which the browser delivered.
    User,
    // A script of the page, or of an extension's main-world content script, as in Chromium.
    PageScript,
    // An extension's content script in its isolated world.
    IsolatedWorldScript,
};

}
