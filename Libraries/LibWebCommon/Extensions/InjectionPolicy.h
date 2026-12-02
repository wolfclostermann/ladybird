/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/JsonObject.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <LibURL/Origin.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Export.h>
#include <LibWebCommon/Extensions/MatchPattern.h>

// Which documents an extension's scripts and styles may enter, decided the same way in the WebContent process, which
// runs them, and in the UI process, which grants access and trusts the callers of extension APIs. Each process describes
// a document as an InjectionTarget, from what it knows of the document and its ancestors, and asks the functions here.
namespace Web::Extensions {

// The hosts an extension may reach.
struct WEBCOMMON_API ExtensionAccess {
    String extension_id;
    // Manifest V3's host_permissions, the patterns among Manifest V2's permissions, and those the user granted since.
    MatchPatternSet host_permissions;
    // Whether the user let the extension reach file: URLs, which no pattern does without it.
    bool file_access { false };

    static ExtensionAccess from(String extension_id, JsonObject const& manifest, ReadonlySpan<String> granted_origins, bool file_access = false);

    bool has_host_access(URL::URL const&) const;
};

enum class ContentScriptSource : u8 {
    // Declared in the manifest.
    Manifest,
    // Registered with chrome.scripting.registerContentScripts().
    Dynamic,
};

// What decides where a content script runs, read from the JSON both processes have it in.
struct WEBCOMMON_API ContentScriptMatcher {
    MatchPatternSet matches;
    MatchPatternSet exclude_matches;
    ContentScriptSource source { ContentScriptSource::Manifest };
    bool all_frames { false };
    bool match_about_blank { false };
    bool runs_in_main_world { false };

    // Fails when an exclude_matches pattern does not parse: it would exclude nothing, so the script must not run at all.
    static ErrorOr<ContentScriptMatcher> from_json(JsonObject const&);

    // Whether the patterns take in url: one of matches does, and none of exclude_matches.
    bool url_is_matched(URL::URL const&) const;
};

// A document, or an ancestor of one, as the process asking can see it.
struct FrameInfo {
    URL::URL url;
    URL::Origin origin;
};

// A document scripts or styles might be injected into.
struct WEBCOMMON_API InjectionTarget {
    URL::URL url;
    URL::Origin origin;
    // The URL it is matched against: its own, or for an about:blank or about:srcdoc document, that of the nearest
    // ancestor that is neither, as for a content script that matches about:blank. Nothing when that ancestor cannot be
    // seen.
    Optional<URL::URL> url_for_matching;
    URL::URL top_level_url;
    URL::Origin top_level_origin;
    bool is_top_level { false };

    // Whether url_for_matching is an ancestor's URL rather than the document's own.
    bool matches_by_an_ancestors_url() const;
};

// Whether a URL is one whose document is matched by an ancestor's URL: about:blank and about:srcdoc.
WEBCOMMON_API bool is_matched_by_an_ancestors_url(URL::URL const&);

// The URL a document is matched against: its own, or for an about:blank or about:srcdoc document, if match_about_blank,
// that of the nearest ancestor that is neither, if it and every ancestor on the way are of the document's origin.
// ancestor(n) is the document's nth ancestor (its parent at 1), or nothing at the top level or when the process asking
// cannot see it.
WEBCOMMON_API Optional<URL::URL> url_for_matching(FrameInfo const& self, bool match_about_blank, Function<Optional<FrameInfo>(size_t depth)> const& ancestor);

// Whether target is a document the extension's scripts and styles may not enter: an extension's document, one that is
// not a web page or a local file, or one framed by another extension's page or a page of the browser's own.
WEBCOMMON_API bool is_restricted_for_injection(InjectionTarget const&, StringView extension_id);

// Whether a content script runs in target. One registered with chrome.scripting runs only where the extension has host
// access. A file: URL needs the user to have let the extension reach local files.
WEBCOMMON_API bool content_script_matches(ContentScriptMatcher const&, ExtensionAccess const&, InjectionTarget const&);

// Whether chrome.scripting may inject into target, for an extension with access, and an activeTab grant for the
// document's origin if has_active_tab_grant. Only the UI process decides this.
WEBCOMMON_API bool may_inject_programmatically(ExtensionAccess const&, InjectionTarget const&, bool has_active_tab_grant);

}
