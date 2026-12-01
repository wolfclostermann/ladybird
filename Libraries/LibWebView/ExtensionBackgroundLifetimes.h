/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/HashTable.h>
#include <AK/String.h>
#include <AK/Time.h>
#include <LibCore/Forward.h>
#include <LibWebView/Export.h>

namespace WebView {

// Keeps the time that each extension's background page has been idle, so that it can be stopped and started again when
// an event for it comes, as Chromium does with an extension's service worker and Firefox with an event page.
// https://developer.chrome.com/docs/extensions/develop/concepts/service-workers/lifecycle
// https://developer.mozilla.org/en-US/docs/Mozilla/Add-ons/WebExtensions/Background_scripts
//
// Only the time and the events the page listens for are kept here. The extension host decides what counts as activity,
// what keeps a page alive, and how to stop and start it.
class WEBVIEW_API ExtensionBackgroundLifetimes {
    AK_MAKE_NONCOPYABLE(ExtensionBackgroundLifetimes);
    AK_MAKE_NONMOVABLE(ExtensionBackgroundLifetimes);
    AK_ALLOC_WITH_KMALLOC;

public:
    // became_idle is called with an extension's ID once its background page has had no activity for the idle timeout.
    explicit ExtensionBackgroundLifetimes(Function<void(String const& extension_id)> became_idle);
    ~ExtensionBackgroundLifetimes();

    // How long a background page may be idle before it is stopped. Zero keeps every background page running.
    static constexpr AK::Duration default_idle_timeout = AK::Duration::from_seconds(30);
    void set_idle_timeout(AK::Duration timeout) { m_idle_timeout = timeout; }
    AK::Duration idle_timeout() const { return m_idle_timeout; }

    // The page is starting again. Its idle time starts only once it has loaded, so that a page slow to load isn't
    // stopped as it wakes (Firefox bug 1905505).
    void background_will_start(String const& extension_id);
    // The page has loaded (or loaded again), and its idle time starts.
    void background_did_start(String const& extension_id);
    // The page was stopped because it was idle. What it listens for is kept, to know which events start it again.
    void background_did_stop(String const& extension_id);
    bool is_stopped(String const& extension_id) const;

    // Something happened in or for the page, which starts its idle time again: an event for it, or a call it made to an
    // extension API.
    enum class Activity {
        Event,
        ApiCall,
    };
    void note_activity(String const& extension_id, Activity);
    // A count that goes up with every event for the page, to tell whether one came between two moments. Calls the page
    // makes don't count, so that what it does as it is told it will stop doesn't keep it from stopping (as in Firefox).
    u64 event_count(String const& extension_id) const;

    // The events whose listeners the page has, as it adds and removes them. A page started again adds them again, so
    // the ones it no longer adds are forgotten once it has loaded.
    void set_listening(String const& extension_id, String const& event, bool);
    bool listens_for(String const& extension_id, StringView event) const;
    void forget_listeners(String const& extension_id);

    // The extension was turned off, reloaded or removed: it starts afresh.
    void extension_did_unload(String const& extension_id);

private:
    struct Lifetime {
        HashTable<String> listened_events;
        RefPtr<Core::Timer> idle_timer;
        u64 event_count { 0 };
        bool is_stopped { false };
        bool has_loaded { false };
    };

    void restart_timer(String const& extension_id, Lifetime&);

    Function<void(String const&)> m_became_idle;
    AK::Duration m_idle_timeout { default_idle_timeout };
    HashMap<String, Lifetime> m_lifetimes;
};

}
