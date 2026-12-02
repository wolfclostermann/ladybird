/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/StringBuilder.h>
#include <LibURL/Parser.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Extensions/MatchPattern.h>

namespace Web::Extensions {

// Whether text matches glob, in which "*" matches any run of characters, including none.
static bool glob_matches(StringView glob, StringView text)
{
    size_t glob_index = 0;
    size_t text_index = 0;
    Optional<size_t> star_index;
    size_t text_index_at_star = 0;

    while (text_index < text.length()) {
        if (glob_index < glob.length() && glob[glob_index] == '*') {
            star_index = glob_index++;
            text_index_at_star = text_index;
        } else if (glob_index < glob.length() && glob[glob_index] == text[text_index]) {
            ++glob_index;
            ++text_index;
        } else if (star_index.has_value()) {
            glob_index = *star_index + 1;
            text_index = ++text_index_at_star;
        } else {
            return false;
        }
    }

    while (glob_index < glob.length() && glob[glob_index] == '*')
        ++glob_index;
    return glob_index == glob.length();
}

static ErrorOr<u16> parse_port(StringView port)
{
    // NB: Only the decimal form a URL serializes its port in can ever match, so nothing else is taken.
    if (port.is_empty() || port.length() > 5 || !all_of(port, is_ascii_digit) || (port.length() > 1 && port[0] == '0'))
        return Error::from_string_literal("Invalid port in match pattern");
    auto value = port.to_number<u32>();
    if (!value.has_value() || *value > 65535)
        return Error::from_string_literal("Invalid port in match pattern");
    return static_cast<u16>(*value);
}

// https://source.chromium.org/chromium/chromium/src/+/main:extensions/common/user_script.cc (kValidUserScriptSchemes)
// https://source.chromium.org/chromium/chromium/src/+/main:extensions/common/permissions/api_permission_set.cc (kValidHostPermissionSchemes)
static bool kind_may_name_scheme(MatchPatternKind kind, StringView scheme)
{
    switch (kind) {
    case MatchPatternKind::ContentScript:
        return scheme.is_one_of("http"sv, "https"sv, "file"sv, "ftp"sv);
    case MatchPatternKind::HostPermission:
        return scheme.is_one_of("http"sv, "https"sv, "ws"sv, "wss"sv, "file"sv, "ftp"sv);
    case MatchPatternKind::Filter:
        return true;
    }
    VERIFY_NOT_REACHED();
}

// https://developer.chrome.com/docs/extensions/develop/concepts/match-patterns
ErrorOr<MatchPattern> MatchPattern::parse(StringView text, MatchPatternKind kind)
{
    MatchPattern pattern;
    pattern.m_text = TRY(String::from_utf8(text));
    pattern.m_kind = kind;

    // NB: <all_urls> names the schemes of web pages, web sockets and local files that the kind of pattern may name, as
    //     in Chromium. It never names data:, whose documents are not those of a site, nor an extension's pages.
    if (text == "<all_urls>"sv) {
        pattern.m_is_all_urls = true;
        for (auto scheme : { "http"sv, "https"sv, "ws"sv, "wss"sv, "ftp"sv, "file"sv }) {
            if (kind_may_name_scheme(kind, scheme))
                pattern.m_schemes.append(MUST(String::from_utf8(scheme)));
        }
        pattern.m_path = "*"_string;
        return pattern;
    }

    auto scheme_separator = text.find("://"sv);
    if (!scheme_separator.has_value())
        return Error::from_string_literal("Match pattern has no scheme");

    auto scheme = text.substring_view(0, *scheme_separator);
    auto rest = text.substring_view(*scheme_separator + 3);

    // As in Chromium, the "*" scheme names those of web pages, http and https, and not those of web sockets.
    if (scheme == "*"sv) {
        for (auto any_scheme : { "http"sv, "https"sv })
            pattern.m_schemes.append(MUST(String::from_utf8(any_scheme)));
    } else {
        // NB: URLs have their schemes in lowercase, so a scheme with any other character would never match.
        if (scheme.is_empty() || !is_ascii_lower_alpha(scheme[0]) || !all_of(scheme, [](char c) { return is_ascii_lower_alpha(c) || is_ascii_digit(c) || c == '+' || c == '-' || c == '.'; }))
            return Error::from_string_literal("Invalid scheme in match pattern");
        if (!kind_may_name_scheme(kind, scheme))
            return Error::from_string_literal("A match pattern of this kind cannot name that scheme");
        pattern.m_schemes.append(TRY(String::from_utf8(scheme)));
    }

    // A pattern has a path, if only "/".
    auto path_start = rest.find('/');
    if (!path_start.has_value())
        return Error::from_string_literal("Match pattern has no path");
    auto host = rest.substring_view(0, *path_start);
    pattern.m_path = TRY(String::from_utf8(rest.substring_view(*path_start)));

    if (scheme == "file"sv) {
        if (!host.is_empty() && host != "*"sv)
            return Error::from_string_literal("A file match pattern cannot name a host");
        return pattern;
    }

    // A host may name a port, which a URL then has to be on. Without one, any port matches.
    if (auto port_separator = host.find_last(':'); port_separator.has_value() && !host.ends_with(']')) {
        auto port = host.substring_view(*port_separator + 1);
        if (port != "*"sv)
            pattern.m_port = TRY(parse_port(port));
        host = host.substring_view(0, *port_separator);
    }

    if (host == "*"sv)
        return pattern;

    if (host.starts_with("*."sv)) {
        pattern.m_matches_subdomains = true;
        host = host.substring_view(2);
    }
    if (host.contains('*'))
        return Error::from_string_literal("Invalid host in match pattern");

    // The host is parsed as a URL's is, so that it is compared with the hosts of URLs in the form they have them: in
    // lowercase, with internationalized domain names in punycode, and IPv4 addresses in dotted decimal. A domain may
    // end in one dot, which names the same host, and the URLs it matches may or may not have it.
    if (host.ends_with('.'))
        host = host.substring_view(0, host.length() - 1);
    if (host.is_empty())
        return Error::from_string_literal("Invalid host in match pattern");
    // NB: A pattern of the "*" scheme names http and https, which are special.
    auto is_special = scheme == "*"sv || URL::is_special_scheme(scheme);
    auto parsed_host = URL::Parser::parse_host(host, !is_special);
    if (!parsed_host.has_value() || parsed_host->is_empty_host())
        return Error::from_string_literal("Invalid host in match pattern");

    auto is_address = parsed_host->has<IPv4Address>() || parsed_host->has<IPv6Address>();
    if (pattern.m_matches_subdomains && is_address)
        return Error::from_string_literal("A match pattern cannot match the subdomains of an IP address");

    auto serialized_host = parsed_host->serialize();
    if (!is_address && serialized_host.ends_with_bytes("."sv))
        return Error::from_string_literal("Invalid host in match pattern");
    pattern.m_host = move(serialized_host);
    return pattern;
}

// The host of a URL as patterns name it: a domain without the dot it may end in.
static StringView host_for_matching(URL::URL const& url)
{
    auto host = url.serialized_host();
    if (url.host().has_value() && url.host()->is_domain()) {
        while (host.ends_with('.'))
            host = host.substring_view(0, host.length() - 1);
    }
    return host;
}

bool MatchPattern::scheme_is_matched(StringView scheme) const
{
    return any_of(m_schemes, [&](auto const& matched_scheme) { return matched_scheme == scheme; });
}

bool MatchPattern::matches(URL::URL const& url) const
{
    if (!scheme_is_matched(url.scheme()))
        return false;
    if (m_is_all_urls)
        return true;

    if (m_host.has_value()) {
        auto host = host_for_matching(url);
        auto pattern_host = m_host->bytes_as_string_view();
        auto is_subdomain = m_matches_subdomains
            && host.length() > pattern_host.length()
            && host.ends_with(pattern_host, CaseSensitivity::CaseInsensitive)
            && host[host.length() - pattern_host.length() - 1] == '.';
        if (!host.equals_ignoring_ascii_case(pattern_host) && !is_subdomain)
            return false;
    }

    if (m_port.has_value() && url.port_or_default() != *m_port)
        return false;

    // The path of a pattern is matched against the path of the URL with its query.
    StringBuilder path;
    path.append(url.serialize_path());
    if (auto query = url.query(); query.has_value()) {
        path.append('?');
        path.append(*query);
    }
    return glob_matches(m_path, path.string_view());
}

bool MatchPattern::covers(MatchPattern const& other) const
{
    if (!all_of(other.m_schemes, [&](auto const& scheme) { return scheme_is_matched(scheme); }))
        return false;
    if (m_is_all_urls)
        return true;
    if (other.m_is_all_urls)
        return false;

    if (m_host.has_value()) {
        if (!other.m_host.has_value())
            return false;
        auto const& host = *m_host;
        auto const& other_host = *other.m_host;
        if (m_matches_subdomains) {
            if (other_host != host && !other_host.ends_with_bytes(MUST(String::formatted(".{}", host))))
                return false;
        } else if (other.m_matches_subdomains || other_host != host) {
            return false;
        }
    }

    if (m_port.has_value() && other.m_port != m_port)
        return false;

    // NB: Matching this path's glob against the other's, with its "*" taken as itself, errs on the side of not covering.
    return glob_matches(m_path, other.m_path);
}

bool MatchPattern::matches_all_hosts() const
{
    if (m_is_all_urls)
        return true;
    return !m_host.has_value() && scheme_is_matched("http"sv) && scheme_is_matched("https"sv);
}

ErrorOr<MatchPatternSet> MatchPatternSet::parse(ReadonlySpan<String> texts, MatchPatternKind kind)
{
    MatchPatternSet set;
    for (auto const& text : texts)
        set.append(TRY(MatchPattern::parse(text, kind)));
    return set;
}

MatchPatternSet MatchPatternSet::parse_valid(ReadonlySpan<String> texts, MatchPatternKind kind)
{
    MatchPatternSet set;
    for (auto const& text : texts) {
        if (auto pattern = MatchPattern::parse(text, kind); !pattern.is_error())
            set.append(pattern.release_value());
    }
    return set;
}

bool MatchPatternSet::matches(URL::URL const& url) const
{
    return any_of(m_patterns, [&](auto const& pattern) { return pattern.matches(url); });
}

bool MatchPatternSet::covers(MatchPattern const& other) const
{
    return any_of(m_patterns, [&](auto const& pattern) { return pattern.covers(other); });
}

bool looks_like_match_pattern(StringView string)
{
    return string == "<all_urls>"sv || string.contains("://"sv);
}

}
