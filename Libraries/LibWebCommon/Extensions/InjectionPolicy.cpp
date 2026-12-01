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

bool ExtensionAccess::has_host_access(URL::URL const& url) const
{
    // FIXME: An extension's own pages are not a host it has access to, and its scripts are to be kept out of them.
    if (url.scheme() == "chrome-extension"sv && url.serialized_host() == extension_id)
        return true;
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

Optional<URL::URL> url_for_matching(FrameInfo const& self, bool match_about_blank, Function<Optional<FrameInfo>(size_t depth)> const& ancestor)
{
    if (!is_matched_by_an_ancestors_url(self.url))
        return self.url;
    if (!match_about_blank)
        return {};

    for (size_t depth = 1;; ++depth) {
        auto frame = ancestor(depth);
        if (!frame.has_value())
            return {};
        if (!is_matched_by_an_ancestors_url(frame->url))
            return frame->url;
    }
}

bool is_restricted_for_injection(InjectionTarget const&, StringView)
{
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
    return matcher.url_is_matched(*target.url_for_matching);
}

bool may_inject_programmatically(ExtensionAccess const& access, InjectionTarget const& target, bool has_active_tab_grant)
{
    if (is_restricted_for_injection(target, access.extension_id))
        return false;
    if (!target.url_for_matching.has_value())
        return false;
    return access.has_host_access(*target.url_for_matching) || has_active_tab_grant;
}

}
