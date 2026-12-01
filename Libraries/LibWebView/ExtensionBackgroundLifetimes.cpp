/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibCore/Timer.h>
#include <LibWebView/ExtensionBackgroundLifetimes.h>

namespace WebView {

ExtensionBackgroundLifetimes::ExtensionBackgroundLifetimes(Function<void(String const& extension_id)> became_idle)
    : m_became_idle(move(became_idle))
{
}

ExtensionBackgroundLifetimes::~ExtensionBackgroundLifetimes() = default;

void ExtensionBackgroundLifetimes::background_will_start(String const& extension_id)
{
    auto& lifetime = m_lifetimes.ensure(extension_id);
    lifetime.is_stopped = false;
    lifetime.has_loaded = false;
    if (lifetime.idle_timer)
        lifetime.idle_timer->stop();
}

void ExtensionBackgroundLifetimes::background_did_start(String const& extension_id)
{
    auto& lifetime = m_lifetimes.ensure(extension_id);
    lifetime.is_stopped = false;
    lifetime.has_loaded = true;
    restart_timer(extension_id, lifetime);
}

void ExtensionBackgroundLifetimes::background_did_stop(String const& extension_id)
{
    auto& lifetime = m_lifetimes.ensure(extension_id);
    lifetime.is_stopped = true;
    lifetime.has_loaded = false;
    if (lifetime.idle_timer)
        lifetime.idle_timer->stop();
}

bool ExtensionBackgroundLifetimes::is_stopped(String const& extension_id) const
{
    auto lifetime = m_lifetimes.get(extension_id);
    return lifetime.has_value() && lifetime->is_stopped;
}

void ExtensionBackgroundLifetimes::note_activity(String const& extension_id, Activity activity)
{
    auto lifetime = m_lifetimes.get(extension_id);
    if (!lifetime.has_value() || lifetime->is_stopped)
        return;
    if (activity == Activity::Event)
        ++lifetime->event_count;
    // NB: A page that is still loading has no idle time yet.
    if (lifetime->has_loaded)
        restart_timer(extension_id, *lifetime);
}

u64 ExtensionBackgroundLifetimes::event_count(String const& extension_id) const
{
    auto lifetime = m_lifetimes.get(extension_id);
    return lifetime.has_value() ? lifetime->event_count : 0;
}

void ExtensionBackgroundLifetimes::set_listening(String const& extension_id, String const& event, bool listening)
{
    auto& lifetime = m_lifetimes.ensure(extension_id);
    if (listening)
        lifetime.listened_events.set(event);
    else
        lifetime.listened_events.remove(event);
}

bool ExtensionBackgroundLifetimes::listens_for(String const& extension_id, StringView event) const
{
    auto lifetime = m_lifetimes.get(extension_id);
    if (!lifetime.has_value())
        return false;
    for (auto const& listened : lifetime->listened_events) {
        if (listened == event)
            return true;
    }
    return false;
}

void ExtensionBackgroundLifetimes::forget_listeners(String const& extension_id)
{
    if (auto lifetime = m_lifetimes.get(extension_id); lifetime.has_value())
        lifetime->listened_events.clear();
}

void ExtensionBackgroundLifetimes::extension_did_unload(String const& extension_id)
{
    if (auto lifetime = m_lifetimes.take(extension_id); lifetime.has_value() && lifetime->idle_timer)
        lifetime->idle_timer->stop();
}

void ExtensionBackgroundLifetimes::restart_timer(String const& extension_id, Lifetime& lifetime)
{
    if (m_idle_timeout.is_zero())
        return;
    if (!lifetime.idle_timer) {
        // NB: The timer outlives neither this object nor the extension's entry, which takes the timer with it.
        lifetime.idle_timer = Core::Timer::create_single_shot(m_idle_timeout, [this, extension_id] {
            m_became_idle(extension_id);
        });
    }
    lifetime.idle_timer->restart(m_idle_timeout);
}

}
