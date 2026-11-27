/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/Timer.h>
#include <LibWebView/ExtensionIdle.h>
#include <LibWebView/SystemIdle.h>

namespace WebView {

// Like Chromium, which takes no detection interval shorter than 15 seconds.
static constexpr double minimum_detection_interval_in_seconds = 15;
static constexpr auto polling_interval = AK::Duration::from_seconds(2);

ExtensionIdle::ExtensionIdle(Function<void(String const&, StringView)> state_changed)
    : m_state_changed(move(state_changed))
{
}

ExtensionIdle::~ExtensionIdle()
{
    if (m_timer)
        m_timer->stop();
}

// https://developer.chrome.com/docs/extensions/reference/api/idle#type-IdleState
StringView ExtensionIdle::state_for(double detection_interval_in_seconds)
{
    if (system_screen_is_locked().value_or(false))
        return "locked"sv;
    // Without a way to tell, the user is taken to be there.
    if (system_idle_seconds().value_or(0) >= detection_interval_in_seconds)
        return "idle"sv;
    return "active"sv;
}

static double detection_interval_from(JsonValue const& value)
{
    auto seconds = value.is_number() ? value.get_double_with_precision_loss().value_or(60) : 60;
    return max(seconds, minimum_detection_interval_in_seconds);
}

ExtensionIdle::Result ExtensionIdle::call(String const& extension_id, StringView function, JsonArray const& arguments)
{
    auto argument = [&](size_t index) -> JsonValue {
        return index < arguments.size() ? arguments.at(index) : JsonValue {};
    };

    // An extension that uses the API at all may listen for its event.
    watch(extension_id);

    if (function == "queryState"sv)
        return Result::ok(state_for(detection_interval_from(argument(0))));

    if (function == "setDetectionInterval"sv) {
        auto& watcher = m_watchers.find(extension_id)->value;
        watcher.detection_interval_in_seconds = detection_interval_from(argument(0));
        watcher.last_state = state_for(watcher.detection_interval_in_seconds);
        return Result::ok();
    }

    // The screen locks by itself after this many seconds, which only ChromeOS tells.
    if (function == "getAutoLockDelay"sv)
        return Result::ok(0);

    return Result::fail(MUST(String::formatted("chrome.idle.{} is not implemented yet", function)));
}

void ExtensionIdle::watch(String const& extension_id)
{
    m_watchers.ensure(extension_id, [] {
        return Watcher { .detection_interval_in_seconds = 60, .last_state = state_for(60) };
    });
    if (!m_timer) {
        m_timer = Core::Timer::create_repeating(polling_interval, [this] { check(); });
        m_timer->start();
    }
}

void ExtensionIdle::check()
{
    Vector<String> extension_ids;
    for (auto const& [extension_id, watcher] : m_watchers)
        extension_ids.append(extension_id);

    for (auto const& extension_id : extension_ids) {
        auto watcher = m_watchers.find(extension_id);
        if (watcher == m_watchers.end())
            continue;
        auto state = state_for(watcher->value.detection_interval_in_seconds);
        if (state == watcher->value.last_state)
            continue;
        watcher->value.last_state = state;
        m_state_changed(extension_id, state);
    }
}

void ExtensionIdle::extension_did_unload(String const& extension_id)
{
    m_watchers.remove(extension_id);
    if (m_watchers.is_empty() && m_timer) {
        m_timer->stop();
        m_timer = nullptr;
    }
}

}
