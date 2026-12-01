/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonParser.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Extensions/InjectionPolicy.h>

using namespace Web::Extensions;

static URL::URL url(StringView string)
{
    auto result = URL::Parser::basic_parse(string);
    VERIFY(result.has_value());
    return result.release_value();
}

static FrameInfo frame(StringView url_string)
{
    auto frame_url = url(url_string);
    return { frame_url, frame_url.origin() };
}

static JsonObject json(StringView source)
{
    return JsonParser::parse(source).release_value().as_object();
}

// A chain of frames, from the document to the top level, of which the process asking sees only the first few.
struct AncestorChain {
    Vector<FrameInfo> frames;
    size_t visible { NumericLimits<size_t>::max() };

    Optional<URL::URL> url_for_matching(bool match_about_blank) const
    {
        return Web::Extensions::url_for_matching(frames.first(), match_about_blank, [&](size_t depth) -> Optional<FrameInfo> {
            if (depth >= frames.size() || depth >= visible)
                return {};
            return frames[depth];
        });
    }

    InjectionTarget target() const
    {
        return {
            .url = frames.first().url,
            .origin = frames.first().origin,
            .url_for_matching = url_for_matching(true),
            .top_level_url = frames.last().url,
            .top_level_origin = frames.last().origin,
            .is_top_level = frames.size() == 1,
        };
    }
};

// The same chains, as the WebContent process sees them (only the ancestors it hosts) and as the UI process does (all of
// them), give the same URL wherever both see far enough.
TEST_CASE(url_for_matching_walks_up_from_about_blank_and_srcdoc)
{
    struct Row {
        Vector<StringView> chain;
        Optional<StringView> expected;
    };
    Vector<Row> rows {
        { { "https://a.test/page"sv }, "https://a.test/page"sv },
        { { "https://a.test/frame"sv, "https://b.test/"sv }, "https://a.test/frame"sv },
        { { "about:blank"sv, "https://a.test/"sv }, "https://a.test/"sv },
        { { "about:srcdoc"sv, "https://a.test/"sv }, "https://a.test/"sv },
        { { "about:blank"sv, "about:srcdoc"sv, "about:blank"sv, "https://a.test/x"sv, "https://b.test/"sv }, "https://a.test/x"sv },
        { { "about:blank"sv, "chrome-extension://abcdefghijklmnopabcdefghijklmnop/page.html"sv }, "chrome-extension://abcdefghijklmnopabcdefghijklmnop/page.html"sv },
        { { "about:blank"sv }, {} },
        { { "about:blank"sv, "about:blank"sv }, {} },
        // An about: page other than about:blank and about:srcdoc is matched by its own URL, which no pattern matches.
        { { "about:settings"sv, "https://a.test/"sv }, "about:settings"sv },
    };

    for (auto const& row : rows) {
        AncestorChain chain;
        for (auto frame_url : row.chain)
            chain.frames.append(frame(frame_url));

        auto expected = row.expected.map([](auto expected) { return url(expected); });
        EXPECT_EQ(chain.url_for_matching(true), expected);

        // Without match_about_blank, about:blank and about:srcdoc documents are not matched at all.
        if (is_matched_by_an_ancestors_url(chain.frames.first().url))
            EXPECT_EQ(chain.url_for_matching(false), Optional<URL::URL> {});
        else
            EXPECT_EQ(chain.url_for_matching(false), expected);

        // A process that sees fewer ancestors finds the same URL, or none when the one it needs is out of its sight.
        for (size_t visible = 1; visible <= row.chain.size(); ++visible) {
            chain.visible = visible;
            auto seen = chain.url_for_matching(true);
            EXPECT(!seen.has_value() || seen == expected);
        }
    }
}

TEST_CASE(content_scripts_match_by_their_patterns_and_frames)
{
    auto access = ExtensionAccess::from("abcdefghijklmnopabcdefghijklmnop"_string, {}, {});
    auto top_level_only = MUST(ContentScriptMatcher::from_json(json(R"({"matches": ["https://a.test/*"], "exclude_matches": ["https://a.test/private/*"]})"sv)));
    auto all_frames = MUST(ContentScriptMatcher::from_json(json(R"({"matches": ["https://a.test/*"], "all_frames": true})"sv)));
    auto about_blank = MUST(ContentScriptMatcher::from_json(json(R"({"matches": ["https://a.test/*"], "all_frames": true, "match_about_blank": true, "world": "MAIN"})"sv)));
    EXPECT(!top_level_only.all_frames);
    EXPECT(about_blank.runs_in_main_world);
    EXPECT(about_blank.source == ContentScriptSource::Manifest);

    auto top = AncestorChain { { frame("https://a.test/"sv) } }.target();
    auto excluded = AncestorChain { { frame("https://a.test/private/x"sv) } }.target();
    auto child = AncestorChain { { frame("https://a.test/frame"sv), frame("https://b.test/"sv) } }.target();
    auto blank_child = AncestorChain { { frame("about:blank"sv), frame("https://a.test/"sv) } }.target();
    auto other_site = AncestorChain { { frame("https://b.test/"sv) } }.target();

    EXPECT(content_script_matches(top_level_only, access, top));
    EXPECT(!content_script_matches(top_level_only, access, excluded));
    EXPECT(!content_script_matches(top_level_only, access, child));
    EXPECT(!content_script_matches(top_level_only, access, other_site));
    EXPECT(content_script_matches(all_frames, access, child));
    EXPECT(!content_script_matches(all_frames, access, blank_child));
    EXPECT(content_script_matches(about_blank, access, blank_child));
}

TEST_CASE(exclusions_that_do_not_parse_keep_a_content_script_from_running)
{
    EXPECT(ContentScriptMatcher::from_json(json(R"({"matches": ["<all_urls>"], "exclude_matches": ["http://a*b/*"]})"sv)).is_error());
    // Matches that do not parse match nothing.
    auto matcher = MUST(ContentScriptMatcher::from_json(json(R"({"matches": ["http://a*b/*", "https://a.test/*"]})"sv)));
    EXPECT_EQ(matcher.matches.patterns().size(), 1u);
}

TEST_CASE(host_access_comes_from_permissions_and_grants)
{
    auto manifest = json(R"({"manifest_version": 2, "permissions": ["tabs", "https://a.test/*", "bad pattern"]})"sv);
    Vector<String> granted { "https://b.test/*"_string };
    auto access = ExtensionAccess::from("abcdefghijklmnopabcdefghijklmnop"_string, manifest, granted);
    EXPECT(access.has_host_access(url("https://a.test/x"sv)));
    EXPECT(access.has_host_access(url("https://b.test/"sv)));
    EXPECT(!access.has_host_access(url("https://c.test/"sv)));

    auto v3 = ExtensionAccess::from("abcdefghijklmnopabcdefghijklmnop"_string, json(R"({"manifest_version": 3, "host_permissions": ["<all_urls>"]})"sv), {});
    EXPECT(v3.has_host_access(url("https://c.test/"sv)));
    EXPECT(!v3.has_host_access(url("chrome-extension://ponmlkjihgfedcbaponmlkjihgfedcba/page.html"sv)));
}

TEST_CASE(scripting_needs_host_access_or_an_active_tab_grant)
{
    auto access = ExtensionAccess::from("abcdefghijklmnopabcdefghijklmnop"_string, json(R"({"host_permissions": ["https://a.test/*"]})"sv), {});
    auto permitted = AncestorChain { { frame("https://a.test/"sv) } }.target();
    auto blank_child = AncestorChain { { frame("about:blank"sv), frame("https://a.test/"sv) } }.target();
    auto other_site = AncestorChain { { frame("https://b.test/"sv) } }.target();
    auto lone_blank = AncestorChain { { frame("about:blank"sv) } }.target();

    EXPECT(may_inject_programmatically(access, permitted, false));
    EXPECT(may_inject_programmatically(access, blank_child, false));
    EXPECT(!may_inject_programmatically(access, other_site, false));
    EXPECT(may_inject_programmatically(access, other_site, true));
    EXPECT(!may_inject_programmatically(access, lone_blank, true));
}

// FIXME: Nothing is restricted yet. Extension pages, frames under other extensions' pages and WebUI documents are to be.
TEST_CASE(nothing_is_restricted_for_injection_yet)
{
    EXPECT(!is_restricted_for_injection(AncestorChain { { frame("https://a.test/"sv) } }.target(), "abcdefghijklmnopabcdefghijklmnop"sv));
}
