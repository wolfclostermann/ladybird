/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibTest/TestCase.h>
#include <LibWebView/ExtensionBackgroundLifetimes.h>

using WebView::ExtensionBackgroundLifetimes;
using Activity = ExtensionBackgroundLifetimes::Activity;

static auto const extension_id = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"_string;
static auto const short_timeout = AK::Duration::from_milliseconds(50);

TEST_CASE(a_loaded_page_becomes_idle)
{
    Core::EventLoop loop;
    Vector<String> idle;
    ExtensionBackgroundLifetimes lifetimes([&](String const& id) { idle.append(id); });
    lifetimes.set_idle_timeout(short_timeout);

    lifetimes.background_did_start(extension_id);
    loop.spin_until([&] { return !idle.is_empty(); });
    EXPECT_EQ(idle.size(), 1u);
    EXPECT_EQ(idle[0], extension_id);
}

TEST_CASE(a_page_that_is_starting_has_no_idle_time)
{
    Core::EventLoop loop;
    size_t idle_count = 0;
    ExtensionBackgroundLifetimes lifetimes([&](String const&) { ++idle_count; });
    lifetimes.set_idle_timeout(short_timeout);

    lifetimes.background_did_start(extension_id);
    lifetimes.background_did_stop(extension_id);
    EXPECT(lifetimes.is_stopped(extension_id));

    // Activity while it starts again doesn't start the timer that would stop it before it has loaded.
    lifetimes.background_will_start(extension_id);
    EXPECT(!lifetimes.is_stopped(extension_id));
    lifetimes.note_activity(extension_id, Activity::Event);

    auto waited = false;
    auto timer = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(150), [&] { waited = true; });
    timer->start();
    loop.spin_until([&] { return waited; });
    EXPECT_EQ(idle_count, 0u);
}

TEST_CASE(only_events_count_for_cancelling_a_stop)
{
    ExtensionBackgroundLifetimes lifetimes([](String const&) { });
    lifetimes.set_idle_timeout(AK::Duration::zero());
    lifetimes.background_did_start(extension_id);

    auto before = lifetimes.event_count(extension_id);
    lifetimes.note_activity(extension_id, Activity::ApiCall);
    EXPECT_EQ(lifetimes.event_count(extension_id), before);
    lifetimes.note_activity(extension_id, Activity::Event);
    EXPECT_EQ(lifetimes.event_count(extension_id), before + 1);

    // A stopped page has no activity.
    lifetimes.background_did_stop(extension_id);
    lifetimes.note_activity(extension_id, Activity::Event);
    EXPECT_EQ(lifetimes.event_count(extension_id), before + 1);
}

TEST_CASE(listened_events)
{
    ExtensionBackgroundLifetimes lifetimes([](String const&) { });
    lifetimes.set_listening(extension_id, "alarms.onAlarm"_string, true);
    lifetimes.set_listening(extension_id, "runtime.onMessage"_string, true);
    EXPECT(lifetimes.listens_for(extension_id, "alarms.onAlarm"sv));
    EXPECT(!lifetimes.listens_for(extension_id, "tabs.onUpdated"sv));

    lifetimes.set_listening(extension_id, "alarms.onAlarm"_string, false);
    EXPECT(!lifetimes.listens_for(extension_id, "alarms.onAlarm"sv));

    // What the page listened for stays while it is stopped, and goes as it starts again and adds its listeners anew.
    lifetimes.background_did_start(extension_id);
    lifetimes.background_did_stop(extension_id);
    EXPECT(lifetimes.listens_for(extension_id, "runtime.onMessage"sv));
    lifetimes.forget_listeners(extension_id);
    EXPECT(!lifetimes.listens_for(extension_id, "runtime.onMessage"sv));

    // An extension that is unloaded starts afresh.
    lifetimes.set_listening(extension_id, "runtime.onMessage"_string, true);
    lifetimes.background_did_stop(extension_id);
    lifetimes.extension_did_unload(extension_id);
    EXPECT(!lifetimes.listens_for(extension_id, "runtime.onMessage"sv));
    EXPECT(!lifetimes.is_stopped(extension_id));
}
