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
#include <AK/String.h>
#include <LibCore/Forward.h>

namespace WebView {

// Whether the user is at the computer, for the idle API: https://developer.chrome.com/docs/extensions/reference/api/idle
//
// Once an extension uses the API, the state is checked every few seconds, and the extension told when it changes.
class ExtensionIdle {
    AK_MAKE_NONCOPYABLE(ExtensionIdle);
    AK_MAKE_NONMOVABLE(ExtensionIdle);
    AK_ALLOC_WITH_KMALLOC;

public:
    // state_changed is called with an extension's ID and the new state, for idle.onStateChanged.
    explicit ExtensionIdle(Function<void(String const& extension_id, StringView state)> state_changed);
    ~ExtensionIdle();

    struct Result {
        bool is_error { false };
        JsonValue value;
        String error;

        static Result ok(JsonValue value = {}) { return { false, move(value), {} }; }
        static Result fail(String error) { return { true, {}, move(error) }; }
    };
    Result call(String const& extension_id, StringView function, JsonArray const& arguments);

    void extension_did_unload(String const& extension_id);

    // The state the user is in, given how long they must leave the computer alone to be idle.
    static StringView state_for(double detection_interval_in_seconds);

private:
    struct Watcher {
        double detection_interval_in_seconds { 60 };
        StringView last_state;
    };

    void watch(String const& extension_id);
    void check();

    Function<void(String const&, StringView)> m_state_changed;
    HashMap<String, Watcher> m_watchers;
    RefPtr<Core::Timer> m_timer;
};

}
