/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Extensions/MatchPattern.h>

using Web::Extensions::MatchPattern;
using Web::Extensions::MatchPatternKind;
using Web::Extensions::MatchPatternSet;

static URL::URL url(StringView string)
{
    auto result = URL::Parser::basic_parse(string);
    EXPECT(result.has_value());
    return result.release_value();
}

static MatchPattern pattern(StringView text, MatchPatternKind kind = MatchPatternKind::ContentScript)
{
    auto result = MatchPattern::parse(text, kind);
    EXPECT(!result.is_error());
    return result.release_value();
}

// Whether a pattern parses and matches the URL.
static bool pattern_matches(StringView text, URL::URL const& url)
{
    auto result = MatchPattern::parse(text, MatchPatternKind::ContentScript);
    return !result.is_error() && result.value().matches(url);
}

static bool parses(StringView text, MatchPatternKind kind = MatchPatternKind::ContentScript)
{
    return !MatchPattern::parse(text, kind).is_error();
}

TEST_CASE(all_urls)
{
    EXPECT(pattern_matches("<all_urls>"sv, url("https://example.com/"sv)));
    EXPECT(pattern_matches("<all_urls>"sv, url("http://example.com:8080/a?b"sv)));
    EXPECT(pattern_matches("<all_urls>"sv, url("file:///Users/someone/page.html"sv)));
    EXPECT(!pattern_matches("<all_urls>"sv, url("about:blank"sv)));
    EXPECT(!pattern_matches("<all_urls>"sv, url("chrome-extension://abc/page.html"sv)));
}

TEST_CASE(scheme)
{
    EXPECT(pattern_matches("*://example.com/*"sv, url("http://example.com/"sv)));
    EXPECT(pattern_matches("*://example.com/*"sv, url("https://example.com/"sv)));
    EXPECT(!pattern_matches("*://example.com/*"sv, url("file:///example.com/"sv)));
    EXPECT(pattern_matches("https://example.com/*"sv, url("https://example.com/"sv)));
    EXPECT(!pattern_matches("https://example.com/*"sv, url("http://example.com/"sv)));
}

TEST_CASE(host)
{
    EXPECT(pattern_matches("https://*/*"sv, url("https://anything.test/"sv)));
    EXPECT(pattern_matches("https://*.example.com/*"sv, url("https://example.com/"sv)));
    EXPECT(pattern_matches("https://*.example.com/*"sv, url("https://a.b.example.com/"sv)));
    EXPECT(!pattern_matches("https://*.example.com/*"sv, url("https://notexample.com/"sv)));
    EXPECT(!pattern_matches("https://example.com/*"sv, url("https://www.example.com/"sv)));
    EXPECT(pattern_matches("https://EXAMPLE.com/*"sv, url("https://example.com/"sv)));
}

TEST_CASE(port)
{
    EXPECT(pattern_matches("http://localhost/*"sv, url("http://localhost:8000/"sv)));
    EXPECT(pattern_matches("http://localhost:8000/*"sv, url("http://localhost:8000/"sv)));
    EXPECT(!pattern_matches("http://localhost:8000/*"sv, url("http://localhost:9000/"sv)));
    EXPECT(pattern_matches("http://localhost:80/*"sv, url("http://localhost/"sv)));
}

TEST_CASE(path)
{
    EXPECT(pattern_matches("https://example.com/foo*"sv, url("https://example.com/foobar"sv)));
    EXPECT(!pattern_matches("https://example.com/foo*"sv, url("https://example.com/bar"sv)));
    EXPECT(pattern_matches("https://example.com/*/c"sv, url("https://example.com/a/b/c"sv)));
    EXPECT(pattern_matches("https://example.com/*?q=1"sv, url("https://example.com/x?q=1"sv)));
    EXPECT(!pattern_matches("https://example.com/"sv, url("https://example.com/x"sv)));
    EXPECT(pattern_matches("file:///*"sv, url("file:///tmp/a.html"sv)));
    EXPECT(pattern_matches("file:///"sv, url("file:///"sv)));
    EXPECT(!pattern_matches("file:///"sv, url("file:///tmp/"sv)));
}

TEST_CASE(malformed)
{
    EXPECT(!pattern_matches(""sv, url("https://example.com/"sv)));
    EXPECT(!pattern_matches("example.com"sv, url("https://example.com/"sv)));
    EXPECT(!pattern_matches("https://example.com"sv, url("https://example.com/"sv)));
}

TEST_CASE(malformed_patterns_do_not_parse)
{
    EXPECT(!parses(""sv));
    EXPECT(!parses("example.com"sv));
    EXPECT(!parses("https://example.com"sv));
    EXPECT(!parses("://example.com/*"sv));
    EXPECT(!parses("HTTPS://example.com/*"sv));
    EXPECT(!parses("http:///*"sv));
    EXPECT(!parses("http://*./*"sv));
    EXPECT(!parses("http://a*b/*"sv));
    EXPECT(!parses("http://*.a*b/*"sv));
    EXPECT(!parses("http://a:port/*"sv));
    EXPECT(!parses("http://a:99999/*"sv));
    EXPECT(!parses("http://a:080/*"sv));
    EXPECT(!parses("http://a:/*"sv));
    EXPECT(!parses("file://host/*"sv));

    EXPECT(parses("<all_urls>"sv));
    EXPECT(parses("*://*/*"sv));
    EXPECT(parses("http://a:*/*"sv));
    EXPECT(parses("http://[::1]/*"sv));
    EXPECT(parses("http://[::1]:8080/*"sv));
    EXPECT(parses("file://*/*"sv));
}

TEST_CASE(parsed_parts)
{
    auto subdomains = pattern("https://*.Example.com:8080/a*"sv, MatchPatternKind::HostPermission);
    EXPECT_EQ(subdomains.text(), "https://*.Example.com:8080/a*"sv);
    EXPECT(subdomains.kind() == MatchPatternKind::HostPermission);
    EXPECT_EQ(subdomains.schemes().size(), 1u);
    EXPECT_EQ(subdomains.schemes()[0], "https"sv);
    EXPECT_EQ(subdomains.host(), "example.com"sv);
    EXPECT(subdomains.matches_subdomains());
    EXPECT_EQ(subdomains.port(), 8080);
    EXPECT_EQ(subdomains.path(), "/a*"sv);
    EXPECT(!subdomains.matches_all_hosts());
    EXPECT(!subdomains.is_all_urls());

    EXPECT(pattern("<all_urls>"sv).is_all_urls());
    EXPECT(pattern("<all_urls>"sv).matches_all_hosts());
    EXPECT(pattern("*://*/*"sv).matches_all_hosts());
    EXPECT(!pattern("*://*/*"sv).host().has_value());
    EXPECT(!pattern("https://*/*"sv).matches_all_hosts());
}

TEST_CASE(ipv6_hosts_and_ports)
{
    EXPECT(pattern_matches("http://[::1]/*"sv, url("http://[::1]:8080/"sv)));
    EXPECT(pattern_matches("http://[::1]:8080/*"sv, url("http://[::1]:8080/"sv)));
    EXPECT(!pattern_matches("http://[::1]:8080/*"sv, url("http://[::1]:9090/"sv)));
}

TEST_CASE(covers)
{
    auto covers = [](StringView held, StringView wanted) {
        return pattern(held, MatchPatternKind::HostPermission).covers(pattern(wanted, MatchPatternKind::HostPermission));
    };
    EXPECT(covers("https://example.com/*"sv, "https://example.com/*"sv));
    EXPECT(covers("<all_urls>"sv, "https://example.com/*"sv));
    EXPECT(covers("<all_urls>"sv, "<all_urls>"sv));
    EXPECT(covers("<all_urls>"sv, "file:///*"sv));
    EXPECT(covers("*://*/*"sv, "https://*.example.com/*"sv));
    EXPECT(covers("https://*.example.org/*"sv, "https://www.example.org/*"sv));
    EXPECT(covers("https://*.example.org/*"sv, "https://example.org/*"sv));
    EXPECT(covers("https://*.example.com/*"sv, "https://*.www.example.com/*"sv));
    EXPECT(covers("https://example.com/*"sv, "https://example.com/docs/*"sv));
    EXPECT(covers("http://localhost/*"sv, "http://localhost:8000/*"sv));
    EXPECT(covers("http://localhost:*/*"sv, "http://localhost:8000/*"sv));

    EXPECT(!covers("https://example.com/*"sv, "https://example.net/*"sv));
    EXPECT(!covers("https://example.com/docs/*"sv, "https://example.com/*"sv));
    EXPECT(!covers("https://www.example.org/*"sv, "https://*.example.org/*"sv));
    EXPECT(!covers("https://*.www.example.com/*"sv, "https://*.example.com/*"sv));
    EXPECT(!covers("https://*.example.org/*"sv, "https://notexample.org/*"sv));
    EXPECT(!covers("*://*/*"sv, "file:///*"sv));
    EXPECT(!covers("*://*/*"sv, "<all_urls>"sv));
    EXPECT(!covers("https://*/*"sv, "*://*/*"sv));
    EXPECT(!covers("http://localhost:8000/*"sv, "http://localhost/*"sv));
    EXPECT(!covers("http://localhost:8000/*"sv, "http://localhost:9000/*"sv));

    // <all_urls> does not match extension pages, so it covers no filter of them.
    auto filter_covers = [](StringView held, StringView wanted) {
        return pattern(held, MatchPatternKind::Filter).covers(pattern(wanted, MatchPatternKind::Filter));
    };
    EXPECT(!filter_covers("<all_urls>"sv, "chrome-extension://*/*"sv));
    EXPECT(!filter_covers("<all_urls>"sv, "chrome-extension://abcdefghijklmnopabcdefghijklmnop/*"sv));
}

// As in Chromium, content scripts may name only the schemes of web pages and local files, and host permissions those of
// web sockets too. Neither may name an extension's pages, so no extension's scripts or access reach them; only the URL
// filters of APIs may.
TEST_CASE(kinds_of_patterns_name_only_their_schemes)
{
    for (auto text : { "chrome-extension://*/*"sv, "chrome-extension://abcdefghijklmnopabcdefghijklmnop/*"sv, "resource://*/*"sv, "about://*/*"sv, "view-source://*/*"sv, "custom://host/*"sv }) {
        EXPECT(!parses(text, MatchPatternKind::ContentScript));
        EXPECT(!parses(text, MatchPatternKind::HostPermission));
        EXPECT(parses(text, MatchPatternKind::Filter));
    }
    for (auto text : { "http://a.test/*"sv, "https://a.test/*"sv, "file:///*"sv, "ftp://a.test/*"sv, "*://*/*"sv, "<all_urls>"sv }) {
        EXPECT(parses(text, MatchPatternKind::ContentScript));
        EXPECT(parses(text, MatchPatternKind::HostPermission));
    }
    EXPECT(!parses("wss://a.test/*"sv, MatchPatternKind::ContentScript));
    EXPECT(parses("wss://a.test/*"sv, MatchPatternKind::HostPermission));
}

// As in Chromium, "*" names the schemes of web pages alone, and <all_urls> those of the kind of pattern, never data:.
TEST_CASE(any_scheme_and_all_urls_name_only_web_schemes)
{
    for (auto kind : { MatchPatternKind::ContentScript, MatchPatternKind::HostPermission, MatchPatternKind::Filter }) {
        auto any = pattern("*://example.com/*"sv, kind);
        EXPECT(any.matches(url("https://example.com/"sv)));
        EXPECT(!any.matches(url("ws://example.com/"sv)));
        EXPECT(!any.matches(url("wss://example.com/"sv)));

        auto all = pattern("<all_urls>"sv, kind);
        EXPECT(!all.matches(url("data:text/html,x"sv)));
        EXPECT(!all.matches(url("chrome-extension://abc/page.html"sv)));
        EXPECT(!all.matches(url("about:blank"sv)));
        EXPECT(all.matches(url("file:///page.html"sv)));
    }
    EXPECT(!pattern("<all_urls>"sv, MatchPatternKind::ContentScript).matches(url("ws://a.test/"sv)));
    EXPECT(pattern("<all_urls>"sv, MatchPatternKind::HostPermission).matches(url("wss://a.test/"sv)));

    auto host_permission_covers = [](StringView held, StringView wanted) {
        return pattern(held, MatchPatternKind::HostPermission).covers(pattern(wanted, MatchPatternKind::HostPermission));
    };
    EXPECT(host_permission_covers("<all_urls>"sv, "https://*/*"sv));
    EXPECT(host_permission_covers("<all_urls>"sv, "ws://a.test/*"sv));
    EXPECT(!host_permission_covers("*://*/*"sv, "ws://*/*"sv));
    EXPECT(!host_permission_covers("*://*/*"sv, "file:///*"sv));
}

TEST_CASE(pattern_sets)
{
    Vector<String> texts { "https://a.test/*"_string, "not a pattern"_string, "https://b.test/*"_string };
    EXPECT(MatchPatternSet::parse(texts, MatchPatternKind::ContentScript).is_error());

    auto set = MatchPatternSet::parse_valid(texts, MatchPatternKind::ContentScript);
    EXPECT_EQ(set.patterns().size(), 2u);
    EXPECT(set.matches(url("https://a.test/x"sv)));
    EXPECT(set.matches(url("https://b.test/"sv)));
    EXPECT(!set.matches(url("https://c.test/"sv)));
    EXPECT(set.covers(pattern("https://b.test/docs/*"sv)));
    EXPECT(!set.covers(pattern("https://*.b.test/*"sv)));

    EXPECT(MatchPatternSet {}.is_empty());
    EXPECT(!MatchPatternSet {}.matches(url("https://a.test/"sv)));
}

TEST_CASE(looks_like_match_pattern)
{
    EXPECT(Web::Extensions::looks_like_match_pattern("<all_urls>"sv));
    EXPECT(Web::Extensions::looks_like_match_pattern("https://*/*"sv));
    EXPECT(Web::Extensions::looks_like_match_pattern("bad://"sv));
    EXPECT(!Web::Extensions::looks_like_match_pattern("storage"sv));
    EXPECT(!Web::Extensions::looks_like_match_pattern("tabs"sv));
}

TEST_CASE(hosts_are_matched_as_urls_have_them)
{
    // A URL may name a host with a trailing dot, which is the same host.
    EXPECT(pattern_matches("*://bank.test/*"sv, url("https://bank.test./"sv)));
    EXPECT(pattern_matches("*://bank.test/*"sv, url("https://BANK.test/"sv)));
    EXPECT(pattern_matches("*://bank.test/*"sv, url("https://bank.test:443/"sv)));
    EXPECT(pattern_matches("*://*.bank.test/*"sv, url("https://www.bank.test./"sv)));
    EXPECT(pattern_matches("*://bank.test./*"sv, url("https://bank.test/"sv)));
    EXPECT(pattern_matches("*://bank.test./*"sv, url("https://bank.test./"sv)));

    // An exclusion of a host excludes it with a trailing dot too.
    Vector<String> excluded { "*://bank.test/*"_string };
    EXPECT(MatchPatternSet::parse_valid(excluded, MatchPatternKind::ContentScript).matches(url("https://bank.test./login"sv)));

    // Hosts are compared as the URL parser leaves them.
    EXPECT(pattern_matches("*://bücher.test/*"sv, url("https://xn--bcher-kva.test/"sv)));
    EXPECT(pattern_matches("*://*.bücher.test/*"sv, url("https://www.xn--bcher-kva.test/"sv)));
    EXPECT(pattern_matches("*://0x7f.1/*"sv, url("http://127.0.0.1/"sv)));
    EXPECT(pattern_matches("*://2130706433/*"sv, url("http://127.0.0.1/"sv)));
    EXPECT(pattern_matches("*://[0:0::1]/*"sv, url("http://[::1]:8080/"sv)));
    EXPECT_EQ(pattern("*://Bücher.test/*"sv).host(), "xn--bcher-kva.test"sv);
    EXPECT_EQ(pattern("*://0x7f.1/*"sv).host(), "127.0.0.1"sv);

    // A subdomain wildcard names domains, not addresses.
    EXPECT(!pattern_matches("http://*.0.1/*"sv, url("http://127.0.0.1/"sv)));
}

TEST_CASE(degenerate_hosts_do_not_parse)
{
    EXPECT(!parses("*://*../*"sv));
    EXPECT(!parses("*://*.com../*"sv));
    EXPECT(!parses("http://./*"sv));
    EXPECT(!parses("http://../*"sv));
    EXPECT(!parses("http://*./*"sv));
    EXPECT(!parses("http://*.0.0.1/*"sv));
    EXPECT(!parses("http://*.127.0.0.1/*"sv));
    EXPECT(!parses("http://*.[::1]/*"sv));
    EXPECT(!parses("http://exa%00mple/*"sv));
    EXPECT(!parses(StringView { "http://exa\0mple/*", 17 }));
    EXPECT(!parses("http://exa mple/*"sv));
    EXPECT(!parses("http://user@example.com/*"sv));
    EXPECT(!parses("http://user:pass@example.com/*"sv));
    EXPECT(!parses("http://[::1/*"sv));
    EXPECT(!parses("http://999.1.1.1/*"sv));

    EXPECT(parses("http://localhost/*"sv));
    EXPECT(parses("http://localhost./*"sv));
}
