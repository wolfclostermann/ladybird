/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonObject.h>
#include <AK/Time.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibWebView/ExtensionAlarms.h>

namespace WebView {

ExtensionAlarms::ExtensionAlarms(Function<void(String const&, JsonObject)> fire)
    : m_fire(move(fire))
{
}

ExtensionAlarms::~ExtensionAlarms()
{
    for (auto& [extension_id, alarms] : m_alarms) {
        for (auto& [name, alarm] : alarms) {
            if (alarm.timer)
                alarm.timer->stop();
        }
    }
}

static double now_in_milliseconds()
{
    return static_cast<double>(UnixDateTime::now().milliseconds_since_epoch());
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

void ExtensionAlarms::schedule(String const& extension_id, Alarm& alarm)
{
    if (alarm.timer)
        alarm.timer->stop();
    auto delay = max(0.0, alarm.scheduled_time - now_in_milliseconds());
    alarm.timer = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(static_cast<i64>(delay)), [this, extension_id, name = alarm.name] {
        alarm_went_off(extension_id, name);
    });
    alarm.timer->start();
}

void ExtensionAlarms::alarm_went_off(String const& extension_id, String const& name)
{
    auto alarms = m_alarms.find(extension_id);
    if (alarms == m_alarms.end())
        return;
    auto alarm = alarms->value.find(name);
    if (alarm == alarms->value.end())
        return;

    // NB: The timer that called this is replaced or dropped below, so it is kept until this returns.
    auto timer = alarm->value.timer;
    Core::deferred_invoke([timer] { });

    auto object = alarm_object(alarm->value);
    if (alarm->value.period_in_minutes.has_value()) {
        // A repeating alarm goes off next a period after it was due, or after now if the computer slept through that.
        auto period = *alarm->value.period_in_minutes * 60'000;
        alarm->value.scheduled_time = max(alarm->value.scheduled_time + period, now_in_milliseconds() + period);
        schedule(extension_id, alarm->value);
    } else {
        alarms->value.remove(alarm);
    }
    m_fire(extension_id, move(object));
}

static Optional<double> number_in(JsonObject const& object, StringView key)
{
    auto value = object.get(key);
    if (!value.has_value() || !value->is_number())
        return {};
    return value->get_double_with_precision_loss();
}

ExtensionAlarms::Result ExtensionAlarms::call(String const& extension_id, StringView function, JsonArray const& arguments)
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

        auto when = number_in(info, "when"sv);
        auto delay = number_in(info, "delayInMinutes"sv);
        auto period = number_in(info, "periodInMinutes"sv);
        if (when.has_value() && delay.has_value())
            return Result::fail("Cannot set both when and delayInMinutes"_string);
        if ((delay.has_value() && *delay < 0) || (period.has_value() && *period <= 0))
            return Result::fail("Alarm delay and period must be positive"_string);

        Alarm alarm;
        alarm.name = name;
        alarm.period_in_minutes = period;
        if (when.has_value())
            alarm.scheduled_time = *when;
        else if (delay.has_value())
            alarm.scheduled_time = now_in_milliseconds() + *delay * 60'000;
        else if (period.has_value())
            alarm.scheduled_time = now_in_milliseconds() + *period * 60'000;
        else
            return Result::fail("An alarm needs when, delayInMinutes or periodInMinutes"_string);

        // An alarm replaces the one of the same name.
        auto& alarms = m_alarms.ensure(extension_id);
        if (auto existing = alarms.find(name); existing != alarms.end() && existing->value.timer)
            existing->value.timer->stop();
        alarms.set(name, move(alarm));
        schedule(extension_id, alarms.find(name)->value);
        return Result::ok();
    }

    auto alarms = m_alarms.find(extension_id);

    if (function == "get"sv) {
        if (alarms == m_alarms.end())
            return Result::ok();
        auto alarm = alarms->value.find(name_argument());
        if (alarm == alarms->value.end())
            return Result::ok();
        return Result::ok(alarm_object(alarm->value));
    }

    if (function == "getAll"sv) {
        JsonArray all;
        if (alarms != m_alarms.end()) {
            for (auto const& [name, alarm] : alarms->value)
                all.must_append(alarm_object(alarm));
        }
        return Result::ok(move(all));
    }

    if (function == "clear"sv) {
        if (alarms == m_alarms.end())
            return Result::ok(false);
        auto alarm = alarms->value.find(name_argument());
        if (alarm == alarms->value.end())
            return Result::ok(false);
        if (alarm->value.timer)
            alarm->value.timer->stop();
        alarms->value.remove(alarm);
        return Result::ok(true);
    }

    if (function == "clearAll"sv) {
        bool had_any = alarms != m_alarms.end() && !alarms->value.is_empty();
        extension_did_unload(extension_id);
        return Result::ok(had_any);
    }

    return Result::fail(MUST(String::formatted("chrome.alarms.{} is not implemented yet", function)));
}

void ExtensionAlarms::extension_did_unload(String const& extension_id)
{
    auto alarms = m_alarms.take(extension_id);
    if (!alarms.has_value())
        return;
    for (auto& [name, alarm] : *alarms) {
        if (alarm.timer)
            alarm.timer->stop();
    }
}

}
