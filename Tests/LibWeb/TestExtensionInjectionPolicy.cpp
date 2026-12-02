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

static FrameInfo frame_of_origin(StringView url_string, StringView origin_url)
{
    return { url(url_string), url(origin_url).origin() };
}

// Frames from a document up to the top level, in which an about:blank or srcdoc document has the origin of the nearest
// ancestor that is neither, as it would if that ancestor made it, or an opaque one if there is none.
static Vector<FrameInfo> frames_inheriting_origins(ReadonlySpan<StringView> urls)
{
    Vector<FrameInfo> frames;
    for (size_t i = 0; i < urls.size(); ++i) {
        auto frame_url = url(urls[i]);
        if (!is_matched_by_an_ancestors_url(frame_url)) {
            frames.append({ frame_url, frame_url.origin() });
            continue;
        }
        Optional<URL::Origin> origin;
        for (size_t j = i + 1; j < urls.size() && !origin.has_value(); ++j) {
            if (auto ancestor_url = url(urls[j]); !is_matched_by_an_ancestors_url(ancestor_url))
                origin = ancestor_url.origin();
        }
        frames.append({ frame_url, origin.value_or(URL::Origin::create_opaque()) });
    }
    return frames;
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
        AncestorChain chain { frames_inheriting_origins(row.chain) };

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
    auto blank_child = AncestorChain { { frame_of_origin("about:blank"sv, "https://a.test/"sv), frame("https://a.test/"sv) } }.target();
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
    auto blank_child = AncestorChain { { frame_of_origin("about:blank"sv, "https://a.test/"sv), frame("https://a.test/"sv) } }.target();
    auto other_site = AncestorChain { { frame("https://b.test/"sv) } }.target();
    auto lone_blank = AncestorChain { { frame("about:blank"sv) } }.target();

    EXPECT(may_inject_programmatically(access, permitted, false));
    EXPECT(may_inject_programmatically(access, blank_child, false));
    EXPECT(!may_inject_programmatically(access, other_site, false));
    EXPECT(may_inject_programmatically(access, other_site, true));
    EXPECT(!may_inject_programmatically(access, lone_blank, true));
}

static constexpr auto own_id = "abcdefghijklmnopabcdefghijklmnop"sv;
static constexpr auto other_id = "ponmlkjihgfedcbaponmlkjihgfedcba"sv;

// No extension's scripts enter an extension's documents, nor documents that are not web pages or local files, nor web
// pages framed by another extension's pages or the browser's own. A web page framed by the extension's own may be.
TEST_CASE(extension_documents_and_other_extensions_frames_are_restricted)
{
    auto restricted = [](Vector<FrameInfo> frames) {
        return is_restricted_for_injection(AncestorChain { move(frames) }.target(), own_id);
    };
    auto other_page = MUST(String::formatted("chrome-extension://{}/page.html", other_id));
    auto own_page = MUST(String::formatted("chrome-extension://{}/page.html", own_id));

    EXPECT(!restricted({ frame("https://a.test/"sv) }));
    EXPECT(!restricted({ frame("file:///tmp/a.html"sv) }));
    EXPECT(!restricted({ frame("https://a.test/frame"sv), frame("https://b.test/"sv) }));

    // Extension pages, the extension's own too, as the top level and as frames of a web page.
    EXPECT(restricted({ frame(other_page) }));
    EXPECT(restricted({ frame(own_page) }));
    EXPECT(restricted({ frame(other_page), frame("https://a.test/"sv) }));
    // A sandboxed page of an extension has an opaque origin, but the extension's URL.
    EXPECT(restricted({ { url(other_page), URL::Origin::create_opaque() }, frame("https://a.test/"sv) }));
    // An about:blank or srcdoc document of an extension's origin, under the extension's page or a web page.
    EXPECT(restricted({ frame_of_origin("about:blank"sv, other_page), frame(other_page) }));
    EXPECT(restricted({ frame_of_origin("about:srcdoc"sv, other_page), frame(other_page), frame("https://a.test/"sv) }));
    EXPECT(restricted({ frame_of_origin("about:blank"sv, other_page), frame("https://w.test/"sv), frame(other_page), frame("https://a.test/"sv) }));

    // A web page framed by another extension's page, but not one framed by the extension's own.
    EXPECT(restricted({ frame("https://a.test/"sv), frame(other_page) }));
    EXPECT(!restricted({ frame("https://a.test/"sv), frame(own_page) }));
    // A web page framed by a page of the browser's own.
    EXPECT(restricted({ frame("https://a.test/"sv), frame("about:settings"sv) }));

    // Documents that are neither web pages nor local files.
    EXPECT(restricted({ frame("data:text/html,x"sv) }));
    EXPECT(restricted({ frame("data:text/html,x"sv), frame("https://a.test/"sv) }));
    EXPECT(restricted({ frame_of_origin("blob:https://a.test/0b6c6b2e-4a43-4d6f-9b55-4b7a32b31d6a"sv, "https://a.test/"sv) }));
    EXPECT(restricted({ frame("about:blank"sv) }));
}

// An about:blank or srcdoc document is matched by an ancestor's URL only while the ancestors on the way are of its own
// origin, which it takes from whoever made it. Otherwise a page could have the scripts meant for another site run in a
// document of its own origin, by navigating a frame of that site's page to about:blank.
TEST_CASE(about_blank_is_matched_only_by_ancestors_of_its_origin)
{
    // evil.test navigated the frame of bank.test's frame to about:blank.
    auto foreign = AncestorChain { { frame_of_origin("about:blank"sv, "https://evil.test/"sv), frame("https://bank.test/frame"sv), frame("https://evil.test/"sv) } };
    EXPECT_EQ(foreign.url_for_matching(true), Optional<URL::URL> {});
    EXPECT(is_restricted_for_injection(foreign.target(), own_id));

    auto same = AncestorChain { { frame_of_origin("about:blank"sv, "https://bank.test/"sv), frame("https://bank.test/frame"sv), frame("https://evil.test/"sv) } };
    EXPECT_EQ(same.url_for_matching(true), url("https://bank.test/frame"sv));

    // A srcdoc document with an about:blank one between it and the page.
    auto nested = AncestorChain { { frame_of_origin("about:srcdoc"sv, "https://a.test/"sv), frame_of_origin("about:blank"sv, "https://a.test/"sv), frame("https://a.test/"sv) } };
    EXPECT_EQ(nested.url_for_matching(true), url("https://a.test/"sv));
    auto broken = AncestorChain { { frame_of_origin("about:srcdoc"sv, "https://a.test/"sv), frame_of_origin("about:blank"sv, "https://b.test/"sv), frame("https://a.test/"sv) } };
    EXPECT_EQ(broken.url_for_matching(true), Optional<URL::URL> {});

    // A sandboxed one has an opaque origin, of no ancestor.
    auto sandboxed = AncestorChain { { { url("about:srcdoc"sv), URL::Origin::create_opaque() }, frame("https://a.test/"sv) } };
    EXPECT_EQ(sandboxed.url_for_matching(true), Optional<URL::URL> {});

    auto matcher = MUST(ContentScriptMatcher::from_json(json(R"({"matches": ["https://bank.test/*"], "all_frames": true, "match_about_blank": true})"sv)));
    auto access = ExtensionAccess::from(String::from_utf8_without_validation(own_id.bytes()), {}, {});
    EXPECT(!content_script_matches(matcher, access, foreign.target()));
    EXPECT(content_script_matches(matcher, access, same.target()));
}

// No extension has host access to extension pages, nor may it script its own, which have its APIs already.
TEST_CASE(scripting_reaches_no_extension_page)
{
    auto access = ExtensionAccess::from(String::from_utf8_without_validation(own_id.bytes()), json(R"({"host_permissions": ["<all_urls>"]})"sv), {});
    auto own_page = MUST(String::formatted("chrome-extension://{}/page.html", own_id));
    auto other_page = MUST(String::formatted("chrome-extension://{}/page.html", other_id));
    EXPECT(!access.has_host_access(url(own_page)));
    EXPECT(!may_inject_programmatically(access, AncestorChain { { frame(own_page) } }.target(), true));
    EXPECT(!may_inject_programmatically(access, AncestorChain { { frame(other_page) } }.target(), true));
    EXPECT(!may_inject_programmatically(access, AncestorChain { { frame("data:text/html,x"sv) } }.target(), true));
    EXPECT(may_inject_programmatically(access, AncestorChain { { frame("https://a.test/"sv) } }.target(), false));
}

// A script registered with chrome.scripting runs only where the extension has host access, whatever its patterns, in
// both worlds, and starts to once the user grants it. One in the manifest needs no host access.
TEST_CASE(registered_content_scripts_need_host_access)
{
    auto id = String::from_utf8_without_validation(own_id.bytes());
    auto manifest = json(R"({"manifest_version": 3, "host_permissions": ["https://a.test/*"]})"sv);
    auto access = ExtensionAccess::from(id, manifest, {});
    auto granted = ExtensionAccess::from(id, manifest, Vector { "https://b.test/*"_string });

    auto isolated = MUST(ContentScriptMatcher::from_json(json(R"({"matches": ["<all_urls>"], "all_frames": true, "match_about_blank": true, "source": "dynamic"})"sv)));
    auto main = MUST(ContentScriptMatcher::from_json(json(R"({"matches": ["<all_urls>"], "world": "MAIN", "source": "dynamic"})"sv)));
    auto from_manifest = MUST(ContentScriptMatcher::from_json(json(R"({"matches": ["<all_urls>"]})"sv)));
    EXPECT(isolated.source == ContentScriptSource::Dynamic);
    EXPECT(main.source == ContentScriptSource::Dynamic);

    auto permitted = AncestorChain { { frame("https://a.test/"sv) } }.target();
    auto other_site = AncestorChain { { frame("https://b.test/"sv) } }.target();
    auto blank_in_permitted = AncestorChain { { frame_of_origin("about:blank"sv, "https://a.test/"sv), frame("https://a.test/"sv) } }.target();
    auto blank_in_other_site = AncestorChain { { frame_of_origin("about:blank"sv, "https://b.test/"sv), frame("https://b.test/"sv) } }.target();

    for (auto const* matcher : { &isolated, &main }) {
        EXPECT(content_script_matches(*matcher, access, permitted));
        EXPECT(!content_script_matches(*matcher, access, other_site));
        EXPECT(content_script_matches(*matcher, granted, other_site));
    }
    EXPECT(content_script_matches(isolated, access, blank_in_permitted));
    EXPECT(!content_script_matches(isolated, access, blank_in_other_site));
    EXPECT(content_script_matches(from_manifest, access, other_site));
}

// As in Chromium, no pattern, manifest script or activeTab grant reaches a local file until the user lets the
// extension reach local files.
TEST_CASE(local_files_need_the_users_leave)
{
    auto id = "abcdefghijklmnopabcdefghijklmnop"_string;
    auto manifest = json(R"({"host_permissions": ["<all_urls>", "file:///*"]})"sv);
    auto without = ExtensionAccess::from(id, manifest, {});
    auto with = ExtensionAccess::from(id, manifest, {}, true);
    auto file = url("file:///tmp/a.html"sv);
    EXPECT(!without.has_host_access(file));
    EXPECT(with.has_host_access(file));
    EXPECT(without.has_host_access(url("https://a.test/"sv)));

    auto local_file = AncestorChain { { frame("file:///tmp/a.html"sv) } }.target();
    for (auto source : { R"({"matches": ["<all_urls>"]})"sv, R"({"matches": ["file:///*"], "source": "dynamic"})"sv }) {
        auto matcher = MUST(ContentScriptMatcher::from_json(json(source)));
        EXPECT(!content_script_matches(matcher, without, local_file));
        EXPECT(content_script_matches(matcher, with, local_file));
    }

    EXPECT(!may_inject_programmatically(without, local_file, true));
    EXPECT(may_inject_programmatically(with, local_file, false));
}
