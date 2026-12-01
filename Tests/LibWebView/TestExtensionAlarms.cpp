/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonObject.h>
#include <AK/JsonParser.h>
#include <LibCore/EventLoop.h>
#include <LibTest/TestCase.h>
#include <LibWebView/ExtensionAlarms.h>

using WebView::ExtensionAlarms;

static auto const extension_id = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"_string;
static auto const other_extension_id = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"_string;
static constexpr double start_time = 1'800'000'000'000;

// Alarms on a clock the test moves, with the alarms that went off and when.
struct Fixture {
    struct Fired {
        String extension_id;
        String name;
        double time { 0 };
    };

    Core::EventLoop event_loop;
    double now { start_time };
    Vector<Fired> fired;
    ExtensionAlarms alarms {
        [this](String const& id, JsonObject alarm) { fired.append({ id, alarm.get_string("name"sv).value_or({}), now }); },
        [this] { return now; },
    };

    ExtensionAlarms::Result call(StringView function, StringView arguments_json, String const& id = extension_id, double minimum_interval = ExtensionAlarms::minimum_interval_in_milliseconds)
    {
        auto arguments = MUST(JsonParser::parse(arguments_json));
        return alarms.call(id, function, arguments.as_array(), minimum_interval);
    }

    // Moves the clock on to the extension's next poll, as its timer would, if that is no later than until.
    bool run_next_poll(double until, String const& id = extension_id)
    {
        auto next = alarms.next_poll_time(id);
        if (!next.has_value() || *next > until)
            return false;
        now = max(now, *next);
        alarms.poll(id);
        return true;
    }

    void run_until(double until, String const& id = extension_id)
    {
        while (run_next_poll(until, id)) { }
        now = until;
    }
};

TEST_CASE(an_extensions_alarms_go_off_at_most_once_a_second)
{
    Fixture fixture;
    for (auto name : { "a"sv, "b"sv, "c"sv })
        EXPECT(!fixture.call("create"sv, MUST(String::formatted("[\"{}\", {{\"periodInMinutes\": 0.0001}}]", name))).is_error);

    fixture.run_until(start_time + 10'000);

    // Each time the extension is woken up, all of its alarms that are due go off together.
    Vector<double> times;
    for (auto const& fired : fixture.fired) {
        if (times.is_empty() || times.last() != fired.time)
            times.append(fired.time);
    }
    EXPECT(!times.is_empty());
    EXPECT(times.size() <= 11);
    for (size_t i = 1; i < times.size(); ++i)
        EXPECT(times[i] - times[i - 1] >= ExtensionAlarms::minimum_interval_in_milliseconds);
    EXPECT(fixture.fired.size() <= 3 * times.size());
    EXPECT_EQ(fixture.fired.first().time, start_time + 6);
}

TEST_CASE(alarms_keep_the_times_they_were_given)
{
    Fixture fixture;
    EXPECT(!fixture.call("create"sv, "[\"often\", {\"periodInMinutes\": 0.0001}]"sv).is_error);
    EXPECT(!fixture.call("create"sv, "[\"soon\", {\"when\": 1800000000200}]"sv).is_error);

    auto often = fixture.call("get"sv, "[\"often\"]"sv);
    EXPECT_EQ(often.value.as_object().get_double_with_precision_loss("periodInMinutes"sv).value(), 0.0001);
    EXPECT_EQ(often.value.as_object().get_double_with_precision_loss("scheduledTime"sv).value(), start_time + 6);
    auto soon = fixture.call("get"sv, "[\"soon\"]"sv);
    EXPECT_EQ(soon.value.as_object().get_double_with_precision_loss("scheduledTime"sv).value(), start_time + 200);
}

TEST_CASE(the_first_alarm_goes_off_on_time)
{
    Fixture fixture;
    EXPECT(!fixture.call("create"sv, "[\"soon\", {\"when\": 1800000000200}]"sv).is_error);
    EXPECT_EQ(fixture.alarms.next_poll_time(extension_id).value(), start_time + 200);

    fixture.run_until(start_time + 1'000);
    EXPECT_EQ(fixture.fired.size(), 1u);
    EXPECT_EQ(fixture.fired.first().name, "soon"sv);
    EXPECT_EQ(fixture.fired.first().time, start_time + 200);

    // One that is due right after waits for the minimum interval, even when the extension made it after clearing its
    // alarms.
    EXPECT(!fixture.call("clearAll"sv, "[]"sv).is_error);
    EXPECT(!fixture.call("create"sv, "[\"again\", {\"when\": 1800000001000}]"sv).is_error);
    EXPECT_EQ(fixture.alarms.next_poll_time(extension_id).value(), start_time + 1'200);
}

TEST_CASE(packed_manifest_v2_extensions_alarms_go_off_at_most_once_a_minute)
{
    Fixture fixture;
    EXPECT(!fixture.call("create"sv, "[\"often\", {\"periodInMinutes\": 0.0001}]"sv, extension_id, ExtensionAlarms::minimum_interval_of_packed_manifest_v2_in_milliseconds).is_error);
    fixture.run_until(start_time + 120'000);
    EXPECT_EQ(fixture.fired.size(), 2u);
    EXPECT_EQ(fixture.fired[1].time - fixture.fired[0].time, 60'000.0);
}

TEST_CASE(extensions_are_limited_apart)
{
    Fixture fixture;
    EXPECT(!fixture.call("create"sv, "[\"a\", {\"periodInMinutes\": 0.0001}]"sv).is_error);
    EXPECT(!fixture.call("create"sv, "[\"b\", {\"periodInMinutes\": 0.0001}]"sv, other_extension_id).is_error);
    fixture.run_until(start_time + 10);
    fixture.run_until(start_time + 10, other_extension_id);
    EXPECT_EQ(fixture.fired.size(), 2u);
}

TEST_CASE(alarm_times_must_be_finite_and_not_too_far_ahead)
{
    Fixture fixture;
    EXPECT(fixture.call("create"sv, "[\"x\", {\"when\": 1e308}]"sv).is_error);
    EXPECT(fixture.call("create"sv, "[\"x\", {\"delayInMinutes\": 1e305}]"sv).is_error);
    EXPECT(fixture.call("create"sv, "[\"x\", {\"periodInMinutes\": 1e305}]"sv).is_error);

    // A renderer may send numbers that no script can.
    for (auto key : { "when"sv, "delayInMinutes"sv, "periodInMinutes"sv }) {
        for (auto value : { __builtin_huge_val(), -__builtin_huge_val(), __builtin_nan("") }) {
            JsonObject info;
            info.set(key, value);
            JsonArray arguments;
            arguments.must_append("x"sv);
            arguments.must_append(move(info));
            EXPECT(fixture.alarms.call(extension_id, "create"sv, arguments).is_error);
        }
    }
    EXPECT(fixture.call("create"sv, "[\"x\", {\"delayInMinutes\": 6000000}]"sv).is_error);
    EXPECT(fixture.call("getAll"sv, "[]"sv).value.as_array().is_empty());

    // Nine years ahead is fine.
    EXPECT(!fixture.call("create"sv, "[\"x\", {\"delayInMinutes\": 4730400}]"sv).is_error);
}

TEST_CASE(alarm_names_are_at_most_1024_bytes_long)
{
    Fixture fixture;
    auto name = MUST(String::repeated('a', ExtensionAlarms::maximum_name_length));
    EXPECT(!fixture.call("create"sv, MUST(String::formatted("[\"{}\", {{\"delayInMinutes\": 1}}]", name))).is_error);
    EXPECT(fixture.call("create"sv, MUST(String::formatted("[\"{}a\", {{\"delayInMinutes\": 1}}]", name))).is_error);
}

TEST_CASE(an_extension_has_at_most_500_alarms)
{
    Fixture fixture;
    for (size_t i = 0; i < ExtensionAlarms::maximum_alarms_per_extension; ++i)
        EXPECT(!fixture.call("create"sv, MUST(String::formatted("[\"{}\", {{\"delayInMinutes\": 1}}]", i))).is_error);
    EXPECT(fixture.call("create"sv, "[\"one too many\", {\"delayInMinutes\": 1}]"sv).is_error);

    // An alarm of the same name replaces one, and another extension has alarms of its own.
    EXPECT(!fixture.call("create"sv, "[\"0\", {\"delayInMinutes\": 2}]"sv).is_error);
    EXPECT(!fixture.call("create"sv, "[\"one too many\", {\"delayInMinutes\": 1}]"sv, other_extension_id).is_error);
    EXPECT_EQ(fixture.call("getAll"sv, "[]"sv).value.as_array().size(), ExtensionAlarms::maximum_alarms_per_extension);
}

TEST_CASE(a_far_off_alarm_goes_off_only_once_it_is_due)
{
    Fixture fixture;
    // Thirty days ahead: further than a timer may wait.
    EXPECT(!fixture.call("create"sv, "[\"far\", {\"delayInMinutes\": 43200}]"sv).is_error);
    auto due = start_time + 30.0 * 24 * 60 * 60 * 1000;

    EXPECT_EQ(fixture.alarms.next_poll_time(extension_id).value(), start_time + ExtensionAlarms::maximum_timer_delay_in_milliseconds);

    // A timer that ends early does not set it off, and is set again.
    fixture.now = start_time + 1'000;
    fixture.alarms.poll(extension_id);
    EXPECT(fixture.fired.is_empty());
    EXPECT_EQ(fixture.alarms.next_poll_time(extension_id).value(), start_time + 1'000 + ExtensionAlarms::maximum_timer_delay_in_milliseconds);

    fixture.run_until(due - 1);
    EXPECT(fixture.fired.is_empty());
    fixture.run_until(due);
    EXPECT_EQ(fixture.fired.size(), 1u);
    EXPECT_EQ(fixture.fired.first().time, due);
    EXPECT(fixture.call("getAll"sv, "[]"sv).value.as_array().is_empty());
}
