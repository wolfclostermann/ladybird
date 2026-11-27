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

namespace WebView {

// The alarms of extensions, which wake them up at a time or every so often.
// https://developer.chrome.com/docs/extensions/reference/api/alarms
//
// Like Chromium, which keeps them while the browser runs but not always across restarts, they are kept in memory.
class ExtensionAlarms {
    AK_MAKE_NONCOPYABLE(ExtensionAlarms);
    AK_MAKE_NONMOVABLE(ExtensionAlarms);
    AK_ALLOC_WITH_KMALLOC;

public:
    // fire is called with an extension's ID and the alarm, for alarms.onAlarm.
    explicit ExtensionAlarms(Function<void(String const& extension_id, JsonObject alarm)> fire);
    ~ExtensionAlarms();

    struct Result {
        bool is_error { false };
        JsonValue value;
        String error;

        static Result ok(JsonValue value = {}) { return { false, move(value), {} }; }
        static Result fail(String error) { return { true, {}, move(error) }; }
    };
    Result call(String const& extension_id, StringView function, JsonArray const& arguments);

    void extension_did_unload(String const& extension_id);

private:
    struct Alarm {
        String name;
        // When it next goes off, in milliseconds since the epoch.
        double scheduled_time { 0 };
        Optional<double> period_in_minutes;
        RefPtr<Core::Timer> timer;
    };

    static JsonObject alarm_object(Alarm const&);
    void schedule(String const& extension_id, Alarm&);
    void alarm_went_off(String const& extension_id, String const& name);

    Function<void(String const&, JsonObject)> m_fire;
    HashMap<String, HashMap<String, Alarm>> m_alarms;
};

}
