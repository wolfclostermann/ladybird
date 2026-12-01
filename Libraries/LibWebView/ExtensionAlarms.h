/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/JsonArray.h>
#include <AK/JsonValue.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <LibCore/Forward.h>
#include <LibWebView/Export.h>

namespace WebView {

// The alarms of extensions, which wake them up at a time or every so often.
// https://developer.chrome.com/docs/extensions/reference/api/alarms
//
// Like Chromium, which keeps them while the browser runs but not always across restarts, they are kept in memory.
//
// Like Chromium, an alarm keeps the times it was given, but an extension's alarms go off together, at most once in
// its minimum interval. However many alarms it makes, and however short their periods, an extension is woken up no
// more often than that.
class WEBVIEW_API ExtensionAlarms {
    AK_MAKE_NONCOPYABLE(ExtensionAlarms);
    AK_MAKE_NONMOVABLE(ExtensionAlarms);
    AK_ALLOC_WITH_KMALLOC;

public:
    // Chromium's minimum intervals: a minute for packed Manifest V2 extensions, and a second for the others.
    static constexpr double minimum_interval_in_milliseconds = 1'000;
    static constexpr double minimum_interval_of_packed_manifest_v2_in_milliseconds = 60'000;

    // Chromium's limits on the length of a name, in bytes, and on the number of alarms of an extension.
    static constexpr size_t maximum_name_length = 1024;
    static constexpr size_t maximum_alarms_per_extension = 500;

    // How far ahead an alarm may be, so that the times worked out from it stay finite.
    static constexpr double maximum_horizon_in_milliseconds = 10.0 * 365 * 24 * 60 * 60 * 1000;

    // The longest a timer waits before the alarms are looked at again. Timers may not be able to wait much longer (Qt
    // cuts them at about 24.8 days), and an alarm may not go off when one ends early.
    static constexpr double maximum_timer_delay_in_milliseconds = 24 * 60 * 60 * 1000;

    // fire is called with an extension's ID and the alarm, for alarms.onAlarm. now gives the time in milliseconds since
    // the epoch, the current one by default.
    explicit ExtensionAlarms(Function<void(String const& extension_id, JsonObject alarm)> fire, Function<double()> now = {});
    ~ExtensionAlarms();

    struct Result {
        bool is_error { false };
        JsonValue value;
        String error;

        static Result ok(JsonValue value = {}) { return { false, move(value), {} }; }
        static Result fail(String error) { return { true, {}, move(error) }; }
    };
    // The extension's alarms go off at most once in its minimum interval, in milliseconds.
    Result call(String const& extension_id, StringView function, JsonArray const& arguments, double minimum_interval = minimum_interval_in_milliseconds);

    void extension_did_unload(String const& extension_id);

    // Sets off the extension's alarms that are due, unless its last ones went off less than its minimum interval ago,
    // and sets its timer for the next. Its timer calls this.
    void poll(String const& extension_id);

    // When the extension's timer goes off next, in milliseconds since the epoch, if it is set.
    Optional<double> next_poll_time(String const& extension_id) const;

private:
    struct Alarm {
        String name;
        // When it next goes off, in milliseconds since the epoch.
        double scheduled_time { 0 };
        Optional<double> period_in_minutes;
    };

    struct ExtensionState {
        HashMap<String, Alarm> alarms;
        double minimum_interval { minimum_interval_in_milliseconds };
        // When its alarms last went off.
        Optional<double> last_poll_time;
        RefPtr<Core::Timer> timer;
        Optional<double> next_poll_time;
    };

    static JsonObject alarm_object(Alarm const&);
    void schedule_next_poll(String const& extension_id, ExtensionState&);

    Function<void(String const&, JsonObject)> m_fire;
    Function<double()> m_now;
    HashMap<String, ExtensionState> m_extensions;
};

}
