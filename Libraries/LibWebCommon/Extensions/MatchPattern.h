/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/Span.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Vector.h>
#include <LibURL/Forward.h>
#include <LibWebCommon/Export.h>

namespace Web::Extensions {

// What a pattern is for, which decides the schemes it may name.
// FIXME: Every kind still allows the schemes that patterns could always name. Content scripts are to be held to http,
//        https, file and ftp, host permissions to those and ws and wss, and only filters may name extension pages.
enum class MatchPatternKind : u8 {
    // The matches and exclude_matches of content scripts, and those registered with chrome.scripting.
    ContentScript,
    // host_permissions, the patterns among Manifest V2's permissions, their optional counterparts, and the origins
    // passed to chrome.permissions.
    HostPermission,
    // The URL filters of APIs, such as tabs.query, contextMenus and web_accessible_resources.
    Filter,
};

// A match pattern, parsed once: https://developer.chrome.com/docs/extensions/develop/concepts/match-patterns
// Nothing matches a URL against the text of a pattern, so a pattern that does not parse can never match anything.
class WEBCOMMON_API MatchPattern {
public:
    static ErrorOr<MatchPattern> parse(StringView, MatchPatternKind);

    bool matches(URL::URL const&) const;

    // Whether every URL that other matches, this matches too.
    bool covers(MatchPattern const& other) const;

    bool is_all_urls() const { return m_is_all_urls; }
    // Whether the pattern matches every host of the web: <all_urls>, or any host with both http and https.
    bool matches_all_hosts() const;

    // The text the pattern was parsed from.
    String const& text() const { return m_text; }
    MatchPatternKind kind() const { return m_kind; }

    ReadonlySpan<String> schemes() const { return m_schemes; }
    // The host, as the URL parser leaves it and without the dot a domain may end in, or nothing for any host.
    Optional<String> const& host() const { return m_host; }
    bool matches_subdomains() const { return m_matches_subdomains; }
    // The port, or nothing for any port.
    Optional<u16> port() const { return m_port; }
    // A glob, in which "*" matches any run of characters, matched against a URL's path with its query.
    String const& path() const { return m_path; }

private:
    MatchPattern() = default;

    bool scheme_is_matched(StringView) const;

    String m_text;
    MatchPatternKind m_kind { MatchPatternKind::Filter };
    bool m_is_all_urls { false };
    Vector<String, 8> m_schemes;
    Optional<String> m_host;
    bool m_matches_subdomains { false };
    Optional<u16> m_port;
    String m_path;
};

class WEBCOMMON_API MatchPatternSet {
public:
    MatchPatternSet() = default;

    // Every pattern in texts must parse.
    static ErrorOr<MatchPatternSet> parse(ReadonlySpan<String> texts, MatchPatternKind);
    // The patterns in texts that parse; the others would never match anything anyway.
    static MatchPatternSet parse_valid(ReadonlySpan<String> texts, MatchPatternKind);

    void append(MatchPattern pattern) { m_patterns.append(move(pattern)); }
    void extend(MatchPatternSet other) { m_patterns.extend(move(other.m_patterns)); }

    bool matches(URL::URL const&) const;
    // Whether one pattern of the set covers pattern.
    bool covers(MatchPattern const&) const;

    bool is_empty() const { return m_patterns.is_empty(); }
    ReadonlySpan<MatchPattern> patterns() const { return m_patterns; }

private:
    Vector<MatchPattern> m_patterns;
};

// Whether an entry of Manifest V2's permissions names hosts rather than an API: <all_urls>, or a match pattern.
WEBCOMMON_API bool looks_like_match_pattern(StringView);

}
