/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibWebView/NavigationInitiator.h>
#include <type_traits>

using WebView::NavigationInitiator;

// Only the browser's UI entry points may say that the user started a navigation. Code anywhere else, such as code
// acting for an extension, can't make a BrowserUI initiator, and a navigation always says who started it.
static_assert(!std::is_default_constructible_v<NavigationInitiator::BrowserUI>);
static_assert(!std::is_default_constructible_v<NavigationInitiator>);
static_assert(std::is_constructible_v<NavigationInitiator, NavigationInitiator::Extension>);
static_assert(std::is_constructible_v<NavigationInitiator, NavigationInitiator::WebDriver>);

TEST_CASE(navigation_initiators_say_who_started_a_navigation)
{
    NavigationInitiator extension = NavigationInitiator::Extension { "abcdefghijklmnopabcdefghijklmnop"_string };
    EXPECT(extension.has<NavigationInitiator::Extension>());
    EXPECT(!extension.has<NavigationInitiator::BrowserUI>());
    EXPECT_EQ(extension.get_pointer<NavigationInitiator::Extension>()->id, "abcdefghijklmnopabcdefghijklmnop"sv);

    NavigationInitiator document = NavigationInitiator::Document { URL::Origin::create_opaque(), {} };
    EXPECT(document.has<NavigationInitiator::Document>());
}
