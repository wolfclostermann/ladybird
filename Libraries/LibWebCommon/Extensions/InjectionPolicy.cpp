/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <LibWebCommon/Extensions/InjectionPolicy.h>

namespace Web::Extensions {

static Vector<String> strings_of(JsonObject const& object, StringView key)
{
    Vector<String> strings;
    if (auto array = object.get_array(key); array.has_value()) {
        for (auto const& value : array->values()) {
            if (value.is_string())
                strings.append(value.as_string());
        }
    }
    return strings;
}

ExtensionAccess ExtensionAccess::from(String extension_id, JsonObject const& manifest, ReadonlySpan<String> granted_origins, bool file_access)
{
    // Manifest V3 names hosts in host_permissions, and Manifest V2 among its permissions.
    auto patterns = strings_of(manifest, "host_permissions"sv);
    for (auto& permission : strings_of(manifest, "permissions"sv)) {
        if (looks_like_match_pattern(permission))
            patterns.append(move(permission));
    }
    for (auto const& origin : granted_origins)
        patterns.append(origin);

    return {
        .extension_id = move(extension_id),
        .host_permissions = MatchPatternSet::parse_valid(patterns, MatchPatternKind::HostPermission),
        .file_access = file_access,
    };
}

// NB: Host permissions name no extension pages, so an extension has no host access to any, its own included: its own
//     pages have its APIs, and its scripts are kept out of them.
// https://developer.chrome.com/docs/extensions/develop/concepts/match-patterns#file-urls
// As in Chromium, no pattern reaches a local file until the user lets the extension, whatever its manifest asks for.
bool ExtensionAccess::has_host_access(URL::URL const& url) const
{
    if (url.scheme() == "file"sv && !file_access)
        return false;
    return host_permissions.matches(url);
}

ErrorOr<ContentScriptMatcher> ContentScriptMatcher::from_json(JsonObject const& content_script)
{
    ContentScriptMatcher matcher;
    matcher.matches = MatchPatternSet::parse_valid(strings_of(content_script, "matches"sv), MatchPatternKind::ContentScript);
    matcher.exclude_matches = TRY(MatchPatternSet::parse(strings_of(content_script, "exclude_matches"sv), MatchPatternKind::ContentScript));
    matcher.source = content_script.get_string("source"sv).value_or({}) == "dynamic"sv ? ContentScriptSource::Dynamic : ContentScriptSource::Manifest;
    matcher.all_frames = content_script.get_bool("all_frames"sv).value_or(false);
    matcher.match_about_blank = content_script.get_bool("match_about_blank"sv).value_or(false);
    matcher.runs_in_main_world = content_script.get_string("world"sv).value_or({}) == "MAIN"sv;
    return matcher;
}

bool ContentScriptMatcher::url_is_matched(URL::URL const& url) const
{
    return matches.matches(url) && !exclude_matches.matches(url);
}

bool is_matched_by_an_ancestors_url(URL::URL const& url)
{
    return url.scheme() == "about"sv && url.serialize_path().is_one_of("blank"sv, "srcdoc"sv);
}

bool InjectionTarget::matches_by_an_ancestors_url() const
{
    return is_matched_by_an_ancestors_url(url);
}

// NB: Like Chromium's ContentScriptInjectionUrlGetter, the walk stops at an ancestor of another origin than the
//     document's own, which an about:blank document takes from whoever made it rather than from its parent. Otherwise a
//     page could navigate a frame of another site's page to about:blank and have the scripts meant for that site run
//     in a document of its own origin. Chromium goes by the origin an opaque one came from; here, a document of an
//     opaque origin, as a sandboxed one has, is of no ancestor's origin, and matches nothing.
Optional<URL::URL> url_for_matching(FrameInfo const& self, bool match_about_blank, Function<Optional<FrameInfo>(size_t depth)> const& ancestor)
{
    if (!is_matched_by_an_ancestors_url(self.url))
        return self.url;
    if (!match_about_blank || self.origin.is_opaque())
        return {};

    for (size_t depth = 1;; ++depth) {
        auto frame = ancestor(depth);
        if (!frame.has_value() || frame->origin != self.origin)
            return {};
        if (!is_matched_by_an_ancestors_url(frame->url))
            return frame->url;
    }
}

// The schemes of the documents extensions' scripts and styles may enter, as Chromium's content scripts can.
static bool is_injectable_scheme(StringView scheme)
{
    return scheme.is_one_of("http"sv, "https"sv, "file"sv, "ftp"sv);
}

static bool is_extension_url_or_origin(URL::URL const& url, URL::Origin const& origin, Optional<StringView> other_than = {})
{
    auto is_other = [&](StringView id) { return !other_than.has_value() || id != *other_than; };
    if (url.scheme() == "chrome-extension"sv && is_other(url.serialized_host()))
        return true;
    return !origin.is_opaque() && origin.scheme() == "chrome-extension"sv && is_other(origin.host().serialize());
}

// https://source.chromium.org/chromium/chromium/src/+/main:extensions/common/permissions/permissions_data.cc (IsRestrictedUrl, CanExecuteScriptOnPage)
bool is_restricted_for_injection(InjectionTarget const& target, StringView extension_id)
{
    // No extension's scripts enter an extension's documents: those of its pages, those of its origin, as an about:blank
    // document one of them made is, and those of its sandboxed pages, whose origin is opaque.
    if (is_extension_url_or_origin(target.url, target.origin))
        return true;

    // Only web pages and local files are entered: never a data: or blob: URL, nor an about:blank document that can't be
    // matched by an ancestor of its origin.
    if (!target.url_for_matching.has_value() || !is_injectable_scheme(target.url_for_matching->scheme()))
        return true;

    // A web page framed by another extension's page is part of that extension's UI. One framed by the extension's own
    // pages may be entered, as Chromium allows.
    if (is_extension_url_or_origin(target.top_level_url, target.top_level_origin, extension_id))
        return true;

    // Nor is one framed by a page of the browser's own.
    if (target.top_level_url.scheme() == "about"sv && !is_matched_by_an_ancestors_url(target.top_level_url))
        return true;
    return false;
}

bool content_script_matches(ContentScriptMatcher const& matcher, ExtensionAccess const& access, InjectionTarget const& target)
{
    if (is_restricted_for_injection(target, access.extension_id))
        return false;
    if (!matcher.all_frames && !target.is_top_level)
        return false;
    if (target.matches_by_an_ancestors_url() && !matcher.match_about_blank)
        return false;
    if (!target.url_for_matching.has_value())
        return false;
    if (target.url_for_matching->scheme() == "file"sv && !access.file_access)
        return false;
    // A script registered with chrome.scripting runs only where the extension has host access, unlike one in its
    // manifest, whose patterns the user saw as it was installed. Otherwise it could register a script for any page.
    if (matcher.source == ContentScriptSource::Dynamic && !access.has_host_access(*target.url_for_matching))
        return false;
    return matcher.url_is_matched(*target.url_for_matching);
}

bool may_inject_programmatically(ExtensionAccess const& access, InjectionTarget const& target, bool has_active_tab_grant)
{
    if (is_restricted_for_injection(target, access.extension_id))
        return false;
    if (!target.url_for_matching.has_value())
        return false;
    if (target.url_for_matching->scheme() == "file"sv && !access.file_access)
        return false;
    return access.has_host_access(*target.url_for_matching) || has_active_tab_grant;
}

}
