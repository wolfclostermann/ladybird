/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonObject.h>
#include <AK/QuickSort.h>
#include <AK/Time.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibWebView/ExtensionAlarms.h>
#include <math.h>

namespace WebView {

static double now_in_milliseconds()
{
    return static_cast<double>(UnixDateTime::now().milliseconds_since_epoch());
}

ExtensionAlarms::ExtensionAlarms(Function<void(String const&, JsonObject)> fire, Function<double()> now)
    : m_fire(move(fire))
    , m_now(now ? move(now) : Function<double()> { now_in_milliseconds })
{
}

ExtensionAlarms::~ExtensionAlarms()
{
    for (auto& [extension_id, state] : m_extensions) {
        if (state.timer)
            state.timer->stop();
    }
}

// https://developer.chrome.com/docs/extensions/reference/api/alarms#type-Alarm
JsonObject ExtensionAlarms::alarm_object(Alarm const& alarm)
{
    JsonObject object;
    object.set("name"sv, alarm.name);
    object.set("scheduledTime"sv, alarm.scheduled_time);
    if (alarm.period_in_minutes.has_value())
        object.set("periodInMinutes"sv, *alarm.period_in_minutes);
    return object;
}

void ExtensionAlarms::schedule_next_poll(String const& extension_id, ExtensionState& state)
{
    if (state.timer)
        state.timer->stop();
    state.timer = nullptr;
    state.next_poll_time = {};

    Optional<double> soonest;
    for (auto const& [name, alarm] : state.alarms) {
        if (!soonest.has_value() || alarm.scheduled_time < *soonest)
            soonest = alarm.scheduled_time;
    }
    if (!soonest.has_value())
        return;

    // Like Chromium, the alarms go off when the soonest is due, but no sooner than the minimum interval after they
    // last did. An extension's first alarm goes off on time.
    auto next_poll_time = *soonest;
    if (state.last_poll_time.has_value())
        next_poll_time = max(next_poll_time, *state.last_poll_time + state.minimum_interval);

    // NB: A far-off alarm is looked at again every so often, and goes off only once it is due.
    auto now = m_now();
    auto delay = ceil(clamp(next_poll_time - now, 0.0, maximum_timer_delay_in_milliseconds));
    state.next_poll_time = now + delay;
    state.timer = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(static_cast<i64>(delay)), [this, extension_id] {
        poll(extension_id);
    });
    state.timer->start();
}

void ExtensionAlarms::poll(String const& extension_id)
{
    auto state = m_extensions.find(extension_id);
    if (state == m_extensions.end())
        return;

    // NB: The timer that called this is replaced below, so it is kept until this returns.
    if (auto timer = state->value.timer)
        Core::deferred_invoke([timer] { });

    auto now = m_now();
    Vector<JsonObject> fired;
    if (!state->value.last_poll_time.has_value() || *state->value.last_poll_time + state->value.minimum_interval <= now) {
        Vector<String> due;
        for (auto const& [name, alarm] : state->value.alarms) {
            if (alarm.scheduled_time <= now)
                due.append(name);
        }
        quick_sort(due, [&](auto const& a, auto const& b) {
            return state->value.alarms.get(a)->scheduled_time < state->value.alarms.get(b)->scheduled_time;
        });

        for (auto const& name : due) {
            auto alarm = state->value.alarms.find(name);
            fired.append(alarm_object(alarm->value));
            if (alarm->value.period_in_minutes.has_value()) {
                // A repeating alarm goes off next a period after it was due, or after now if the computer slept through
                // that.
                auto period = *alarm->value.period_in_minutes * 60'000;
                alarm->value.scheduled_time = max(alarm->value.scheduled_time + period, now + period);
            } else {
                state->value.alarms.remove(alarm);
            }
        }
        if (!fired.is_empty())
            state->value.last_poll_time = now;
    }

    schedule_next_poll(extension_id, state->value);

    // NB: An extension's listeners may change its alarms, so they are told only once those are up to date.
    for (auto& alarm : fired)
        m_fire(extension_id, move(alarm));
}

Optional<double> ExtensionAlarms::next_poll_time(String const& extension_id) const
{
    auto state = m_extensions.get(extension_id);
    if (!state.has_value())
        return {};
    return state->next_poll_time;
}

static Optional<double> number_in(JsonObject const& object, StringView key)
{
    auto value = object.get(key);
    if (!value.has_value() || !value->is_number())
        return {};
    return value->get_double_with_precision_loss();
}

ExtensionAlarms::Result ExtensionAlarms::call(String const& extension_id, StringView function, JsonArray const& arguments, double minimum_interval)
{
    auto argument = [&](size_t index) -> JsonValue {
        return index < arguments.size() ? arguments.at(index) : JsonValue {};
    };
    auto name_argument = [&]() -> String {
        return argument(0).is_string() ? argument(0).as_string() : String {};
    };

    // https://developer.chrome.com/docs/extensions/reference/api/alarms#method-create
    if (function == "create"sv) {
        // The name may be left out, and the alarm info comes first.
        String name;
        JsonObject info;
        if (argument(0).is_object()) {
            info = argument(0).as_object();
        } else {
            name = name_argument();
            if (argument(1).is_object())
                info = argument(1).as_object();
        }

        if (name.bytes().size() > maximum_name_length)
            return Result::fail(MUST(String::formatted("An alarm's name may be at most {} bytes long", maximum_name_length)));

        auto when = number_in(info, "when"sv);
        auto delay = number_in(info, "delayInMinutes"sv);
        auto period = number_in(info, "periodInMinutes"sv);
        if (when.has_value() && delay.has_value())
            return Result::fail("Cannot set both when and delayInMinutes"_string);
        // NB: JSON has no infinities, but a large enough number turns into one.
        if ((when.has_value() && !isfinite(*when)) || (delay.has_value() && !isfinite(*delay)) || (period.has_value() && !isfinite(*period)))
            return Result::fail("Alarm times must be finite numbers"_string);
        if ((delay.has_value() && *delay < 0) || (period.has_value() && *period <= 0))
            return Result::fail("Alarm delay and period must be positive"_string);
        // NB: These are checked before they are multiplied, so that every time worked out from them is finite.
        if ((delay.has_value() && *delay > maximum_horizon_in_milliseconds / 60'000) || (period.has_value() && *period > maximum_horizon_in_milliseconds / 60'000))
            return Result::fail("An alarm may not be set more than 10 years ahead"_string);

        auto now = m_now();
        Alarm alarm;
        alarm.name = name;
        alarm.period_in_minutes = period;
        if (when.has_value())
            alarm.scheduled_time = *when;
        else if (delay.has_value())
            alarm.scheduled_time = now + *delay * 60'000;
        else if (period.has_value())
            alarm.scheduled_time = now + *period * 60'000;
        else
            return Result::fail("An alarm needs when, delayInMinutes or periodInMinutes"_string);
        if (alarm.scheduled_time > now + maximum_horizon_in_milliseconds)
            return Result::fail("An alarm may not be set more than 10 years ahead"_string);

        auto& state = m_extensions.ensure(extension_id);
        if (!state.alarms.contains(name) && state.alarms.size() >= maximum_alarms_per_extension)
            return Result::fail(MUST(String::formatted("An extension may have at most {} alarms", maximum_alarms_per_extension)));

        // Like Chromium, an alarm keeps the times it was given, and the extension is warned that it may go off later.
        if ((delay.has_value() && *delay * 60'000 < minimum_interval) || (period.has_value() && *period * 60'000 < minimum_interval))
            dbgln("Extension {}: alarm \"{}\" asks to go off sooner or more often than every {} ms, but the alarms of an extension go off at most that often", extension_id, name, minimum_interval);

        // An alarm replaces the one of the same name.
        state.minimum_interval = minimum_interval;
        state.alarms.set(name, move(alarm));
        schedule_next_poll(extension_id, state);
        return Result::ok();
    }

    auto state = m_extensions.find(extension_id);

    if (function == "get"sv) {
        if (state == m_extensions.end())
            return Result::ok();
        auto alarm = state->value.alarms.find(name_argument());
        if (alarm == state->value.alarms.end())
            return Result::ok();
        return Result::ok(alarm_object(alarm->value));
    }

    if (function == "getAll"sv) {
        JsonArray all;
        if (state != m_extensions.end()) {
            for (auto const& [name, alarm] : state->value.alarms)
                all.must_append(alarm_object(alarm));
        }
        return Result::ok(move(all));
    }

    // NB: When the extension's alarms last went off is kept, so that it can't make them go off more often by clearing
    //     and making them again.
    if (function == "clear"sv) {
        if (state == m_extensions.end() || !state->value.alarms.remove(name_argument()))
            return Result::ok(false);
        schedule_next_poll(extension_id, state->value);
        return Result::ok(true);
    }

    if (function == "clearAll"sv) {
        if (state == m_extensions.end() || state->value.alarms.is_empty())
            return Result::ok(false);
        state->value.alarms.clear();
        schedule_next_poll(extension_id, state->value);
        return Result::ok(true);
    }

    return Result::fail(MUST(String::formatted("chrome.alarms.{} is not implemented yet", function)));
}

void ExtensionAlarms::extension_did_unload(String const& extension_id)
{
    auto state = m_extensions.take(extension_id);
    if (state.has_value() && state->timer)
        state->timer->stop();
}

}
