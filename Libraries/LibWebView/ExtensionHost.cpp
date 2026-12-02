/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonParser.h>
#include <AK/LexicalPath.h>
#include <AK/QuickSort.h>
#include <AK/Random.h>
#include <LibCore/EventLoop.h>
#include <LibCore/File.h>
#include <LibCore/Timer.h>
#include <LibDatabase/Database.h>
#include <LibGfx/Bitmap.h>
#include <LibGfx/ImageFormats/PNGWriter.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Extensions/DocumentTarget.h>
#include <LibWebCommon/Extensions/FrameId.h>
#include <LibWebCommon/Extensions/MatchPattern.h>
#include <LibWebCommon/HTML/SameDocumentURL.h>
#include <LibWebCommon/StorageAPI/StorageKey.h>
#include <LibWebView/Application.h>
#include <LibWebView/CanonicalDocument.h>
#include <LibWebView/CanonicalNavigable.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/ExtensionActions.h>
#include <LibWebView/ExtensionAlarms.h>
#include <LibWebView/ExtensionBackgroundLifetimes.h>
#include <LibWebView/ExtensionContextMenus.h>
#include <LibWebView/ExtensionHost.h>
#include <LibWebView/ExtensionIdle.h>
#include <LibWebView/ExtensionNavigation.h>
#include <LibWebView/ExtensionUpdater.h>
#include <LibWebView/Extensions.h>
#include <LibWebView/HistoryStore.h>
#include <LibWebView/NotificationManager.h>
#include <LibWebView/SearchEngine.h>
#include <LibWebView/Settings.h>
#include <LibWebView/Utilities.h>
#include <LibWebView/ViewImplementation.h>
#include <LibWebView/WebContentPage.h>

namespace WebView {

// Every tab is in the main window, but for those windows.create opened.
static constexpr i64 window_id = ExtensionHost::main_window_id;
// chrome.windows.WINDOW_ID_NONE
static constexpr i64 window_id_none = -1;

static i64 window_id_of_view(ViewImplementation const& view)
{
    return Application::the().extension_host().window_id_of(view.view_id());
}

static bool is_tab_view(ViewImplementation const&);

// Whether the extension may see the view's tab: every extension sees the tabs of the regular session, and only those the
// user allowed in private browsing see its tabs, as in Chromium and Firefox. Every API that tells of tabs, and every
// event about one, goes by this.
static bool extension_may_see_view(LoadedExtension const& extension, ViewImplementation const& view)
{
    return Application::the().extension_may_see_session(extension.id, view.is_private());
}

// The views that show tabs, in the order the extension APIs index them: the order of the UI's tab strips. Views the UI
// hasn't placed yet follow, oldest first. Views without a window, such as those of background pages, are not tabs.
// NB: The extension APIs go by tab_views(extension), which leaves out the tabs an extension may not see.
static Vector<ViewImplementation&> all_tab_views()
{
    Vector<ViewImplementation&> views;
    auto tab_order = Application::the().tab_order();
    for (auto view_id : tab_order) {
        if (auto view = ViewImplementation::find_view_by_id(view_id); view.has_value() && is_tab_view(*view))
            views.append(*view);
    }

    Vector<ViewImplementation*> unplaced_views;
    ViewImplementation::for_each_view([&](ViewImplementation& view) {
        if (is_tab_view(view) && !tab_order.contains_slow(view.view_id()))
            unplaced_views.append(&view);
        return IterationDecision::Continue;
    });
    quick_sort(unplaced_views, [](auto const* a, auto const* b) { return a->view_id() < b->view_id(); });
    for (auto* view : unplaced_views)
        views.append(*view);
    return views;
}

// The tabs the extension may see, in that order. Their indices count only these, so a tab the extension may not see
// shifts no index.
static Vector<ViewImplementation&> tab_views(LoadedExtension const& extension)
{
    auto views = all_tab_views();
    views.remove_all_matching([&](auto const& view) { return !extension_may_see_view(extension, view); });
    return views;
}

static Optional<ViewImplementation&> tab_view_with_id(LoadedExtension const& extension, i64 tab_id)
{
    for (auto& view : tab_views(extension)) {
        if (static_cast<i64>(view.view_id()) == tab_id)
            return view;
    }
    return {};
}

static bool is_tab_view(ViewImplementation const& view)
{
    return !Application::the().is_extension_background_view(view) && !Application::the().is_extension_offscreen_view(view)
        && !view.owner_view_id().has_value();
}

static bool view_is_active(ViewImplementation& view)
{
    // The application knows which view is active when a UI shows it. Otherwise, the visible views are.
    if (auto active_view = Application::the().active_web_view(); active_view.has_value())
        return &*active_view == &view;
    return view.has_traversable() && view.traversable().system_visibility_state() == Web::HTML::VisibilityState::Visible;
}

// The tab that a call without a tab ID acts on: the active one, as Chromium picks in the current window.
static Optional<ViewImplementation&> active_tab_view(LoadedExtension const& extension)
{
    Optional<ViewImplementation&> first_tab;
    for (auto& view : tab_views(extension)) {
        if (view_is_active(view))
            return view;
        if (!first_tab.has_value())
            first_tab = view;
    }
    return first_tab;
}

static Optional<ViewImplementation&> tab_view_for_argument(LoadedExtension const& extension, JsonValue const& tab_id)
{
    if (tab_id.is_null())
        return active_tab_view(extension);
    if (auto id = tab_id.get_integer<i64>(); id.has_value())
        return tab_view_with_id(extension, *id);
    return {};
}

static u64 milliseconds_since_epoch()
{
    return static_cast<u64>(UnixDateTime::now().milliseconds_since_epoch());
}

static u64 frame_id_of(CanonicalNavigable const& navigable)
{
    return Web::Extensions::frame_id_for_navigable(navigable.id(), navigable.is_top_level_traversable());
}

// https://developer.chrome.com/docs/extensions/reference/api/webNavigation#method-getAllFrames
static JsonObject frame_details_for(CanonicalNavigable const& navigable)
{
    JsonObject frame;
    frame.set("frameId"sv, frame_id_of(navigable));
    frame.set("parentFrameId"sv, navigable.parent() ? static_cast<i64>(frame_id_of(*navigable.parent())) : -1);
    frame.set("url"sv, navigable.active_session_history_entry() ? navigable.active_document_url().serialize() : "about:blank"_string);
    frame.set("errorOccurred"sv, false);
    frame.set("frameType"sv, navigable.parent() ? "sub_frame"sv : "outermost_frame"sv);
    frame.set("documentLifecycle"sv, "active"sv);
    return frame;
}

JsonObject tab_object_for(LoadedExtension const& extension, ViewImplementation& view, size_t index)
{
    auto active = view_is_active(view);
    auto tab_window_id = window_id_of_view(view);

    // A tab's index counts the tabs before it in its window.
    if (Application::the().extension_host().window_ids().size() > 1) {
        index = 0;
        for (auto& other : tab_views(extension)) {
            if (&other == &view)
                break;
            if (window_id_of_view(other) == tab_window_id)
                ++index;
        }
    }

    JsonObject tab;
    tab.set("id"sv, static_cast<i64>(view.view_id()));
    tab.set("index"sv, static_cast<i64>(index));
    tab.set("windowId"sv, tab_window_id);
    tab.set("active"sv, active);
    tab.set("highlighted"sv, active);
    tab.set("selected"sv, active);
    tab.set("pinned"sv, view.is_pinned());
    tab.set("audible"sv, false);
    tab.set("discarded"sv, false);
    tab.set("autoDiscardable"sv, true);
    tab.set("frozen"sv, false);
    tab.set("groupId"sv, -1);
    tab.set("incognito"sv, view.is_private() == IsPrivate::Yes);
    tab.set("url"sv, view.url().serialize());
    tab.set("title"sv, view.title().to_well_formed_utf8());
    tab.set("status"sv, view.is_loading() ? "loading"sv : "complete"sv);
    tab.set("mutedInfo"sv, JsonObject {});
    return tab;
}

static Optional<JsonObject> tab_object_with_id(LoadedExtension const& extension, i64 tab_id)
{
    auto views = tab_views(extension);
    for (size_t i = 0; i < views.size(); ++i) {
        if (static_cast<i64>(views[i].view_id()) == tab_id)
            return tab_object_for(extension, views[i], i);
    }
    return {};
}

// https://developer.chrome.com/docs/extensions/reference/api/windows#type-Window
static Optional<JsonObject> window_object(LoadedExtension const& extension, i64 id, bool with_tabs)
{
    auto& host = Application::the().extension_host();
    auto created = host.created_window(id);
    if (id != window_id && !created.has_value())
        return {};

    JsonObject window;
    window.set("id"sv, id);
    window.set("focused"sv, host.last_focused_window_id() == id);
    window.set("top"sv, 0);
    window.set("left"sv, 0);
    window.set("alwaysOnTop"sv, false);
    window.set("incognito"sv, false);
    window.set("type"sv, created.has_value() ? created->type : "normal"_string);
    window.set("state"sv, "normal"sv);
    if (with_tabs) {
        JsonArray tabs;
        auto views = tab_views(extension);
        for (size_t i = 0; i < views.size(); ++i) {
            if (window_id_of_view(views[i]) == id)
                tabs.must_append(tab_object_for(extension, views[i], i));
        }
        window.set("tabs"sv, move(tabs));
    }
    return window;
}

// https://developer.chrome.com/docs/extensions/reference/api/runtime#type-ExtensionContext
// The contexts of an extension that runtime.getContexts tells of: its background, its popup and its pages in tabs and in
// their frames. Like Chromium's service worker, a Manifest V3 extension's background has no document to tell of.
static JsonArray extension_contexts(LoadedExtension const& extension, JsonObject const& filter)
{
    auto is_service_worker = extension.manifest.get_object("background"sv).map([](auto const& background) { return background.has("service_worker"sv); }).value_or(false);

    auto matches_filter = [&](JsonObject const& context) {
        auto matches = [&](StringView key, StringView context_key) {
            auto wanted = filter.get_array(key);
            if (!wanted.has_value())
                return true;
            auto value = context.get(context_key);
            return value.has_value() && any_of(wanted->values(), [&](auto const& candidate) { return candidate.serialized() == value->serialized(); });
        };
        if (auto incognito = filter.get_bool("incognito"sv); incognito.has_value() && *incognito != context.get_bool("incognito"sv).value_or(false))
            return false;
        return matches("contextIds"sv, "contextId"sv) && matches("contextTypes"sv, "contextType"sv)
            && matches("documentIds"sv, "documentId"sv) && matches("documentOrigins"sv, "documentOrigin"sv)
            && matches("documentUrls"sv, "documentUrl"sv) && matches("frameIds"sv, "frameId"sv)
            && matches("tabIds"sv, "tabId"sv) && matches("windowIds"sv, "windowId"sv);
    };

    JsonArray contexts;
    ViewImplementation::for_each_view([&](ViewImplementation& view) {
        if (!view.has_traversable() || !extension_may_see_view(extension, view))
            return IterationDecision::Continue;
        auto add = [&](JsonObject context) {
            context.set("incognito"sv, view.is_private() == IsPrivate::Yes);
            if (matches_filter(context))
                contexts.must_append(move(context));
        };

        auto is_background = Application::the().is_extension_background_view(view);
        if (is_background && Application::the().extension_background_view(extension.id) != &view)
            return IterationDecision::Continue;
        auto is_popup = view.owner_view_id().has_value();
        auto is_tab = is_tab_view(view);

        view.traversable().for_each_in_inclusive_subtree([&](CanonicalNavigable const& navigable) {
            if (!navigable.active_session_history_entry())
                return IterationDecision::Continue;
            auto const& document = navigable.active_document();
            if (document.extension_id() != extension.id)
                return IterationDecision::Continue;

            auto document_id = Web::Extensions::serialize_document_id(document.id());
            JsonObject context;
            context.set("contextId"sv, document_id);
            if (is_background && navigable.is_top_level_traversable()) {
                context.set("contextType"sv, "BACKGROUND"sv);
            } else if (is_tab) {
                context.set("contextType"sv, "TAB"sv);
            } else if (is_popup) {
                context.set("contextType"sv, "POPUP"sv);
            } else if (Application::the().is_extension_offscreen_view(view)) {
                context.set("contextType"sv, "OFFSCREEN_DOCUMENT"sv);
            } else {
                // A frame of the extension in its background page.
                return IterationDecision::Continue;
            }

            if (is_background && is_service_worker && navigable.is_top_level_traversable()) {
                context.set("frameId"sv, -1);
            } else {
                context.set("documentId"sv, document_id);
                context.set("documentUrl"sv, navigable.active_document_url().serialize());
                context.set("documentOrigin"sv, document.origin().serialize());
                context.set("frameId"sv, static_cast<i64>(frame_id_of(navigable)));
            }
            context.set("tabId"sv, is_tab ? static_cast<i64>(view.view_id()) : -1);
            context.set("windowId"sv, is_tab ? window_id_of_view(view) : is_popup ? window_id
                                                                                  : -1);
            add(move(context));
            return IterationDecision::Continue;
        });
        return IterationDecision::Continue;
    });
    return contexts;
}

// https://developer.chrome.com/docs/extensions/reference/api/management#type-ExtensionInfo
static JsonObject extension_info_for(LoadedExtension const& extension)
{
    JsonObject info;
    info.set("id"sv, extension.id);
    info.set("name"sv, extension.name);
    info.set("shortName"sv, extension.manifest.get_string("short_name"sv).value_or(extension.name));
    info.set("description"sv, extension.manifest.get_string("description"sv).value_or({}));
    info.set("version"sv, extension.version);
    if (auto version_name = extension.manifest.get_string("version_name"sv); version_name.has_value())
        info.set("versionName"sv, *version_name);
    info.set("enabled"sv, true);
    info.set("mayDisable"sv, true);
    info.set("mayEnable"sv, true);
    info.set("isApp"sv, false);
    info.set("type"sv, "extension"sv);
    info.set("offlineEnabled"sv, extension.manifest.get_bool("offline_enabled"sv).value_or(false));
    info.set("homepageUrl"sv, extension.manifest.get_string("homepage_url"sv).value_or({}));
    if (auto options = options_page_path(extension); options.has_value())
        info.set("optionsUrl"sv, MUST(String::formatted("chrome-extension://{}/{}", extension.id, options->bytes_as_string_view().trim("/"sv, TrimMode::Left))));
    else
        info.set("optionsUrl"sv, ""sv);
    // Ladybird has no extension store: every extension is loaded from a folder or a file the user chose.
    info.set("installType"sv, "development"sv);

    auto permissions = required_permissions_of(extension);
    JsonArray api_permissions;
    for (auto const& permission : permissions.permissions)
        api_permissions.must_append(permission);
    for (auto const& permission : extension.granted_permissions)
        api_permissions.must_append(permission);
    info.set("permissions"sv, move(api_permissions));
    JsonArray host_permissions;
    for (auto const& origin : permissions.origins)
        host_permissions.must_append(origin);
    for (auto const& origin : extension.granted_origins)
        host_permissions.must_append(origin);
    info.set("hostPermissions"sv, move(host_permissions));

    JsonArray icons;
    if (auto manifest_icons = extension.manifest.get_object("icons"sv); manifest_icons.has_value()) {
        manifest_icons->for_each_member([&](String const& size, JsonValue const& path) {
            auto pixels = size.to_number<i64>();
            if (!pixels.has_value() || !path.is_string())
                return;
            JsonObject icon;
            icon.set("size"sv, *pixels);
            icon.set("url"sv, MUST(String::formatted("chrome-extension://{}/{}", extension.id, path.as_string().bytes_as_string_view().trim("/"sv, TrimMode::Left))));
            icons.must_append(move(icon));
        });
    }
    info.set("icons"sv, move(icons));
    return info;
}

static ExtensionHost::CallResult result(JsonValue const& value)
{
    return { .is_error = false, .payload = value.serialized() };
}

static ExtensionHost::CallResult undefined_result()
{
    return { .is_error = false, .payload = {} };
}

static ExtensionHost::CallResult error(StringView message)
{
    return { .is_error = true, .payload = MUST(String::from_utf8(message)) };
}

// The permission that the functions of an API namespace need, if they need one. Those of tabs, windows, runtime and
// the like need none, though the tabs API leaves out what a tab shows unless the extension may see it.
// https://developer.chrome.com/docs/extensions/reference/permissions-list
static Optional<StringView> permission_needed_for(StringView api)
{
    auto name = api.substring_view(0, api.find('.').value_or(api.length()));
    if (name.is_one_of("storage"sv, "history"sv, "bookmarks"sv, "sessions"sv, "search"sv, "scripting"sv, "webNavigation"sv,
            "notifications"sv, "alarms"sv, "contextMenus"sv, "offscreen"sv, "idle"sv, "webRequest"sv))
        return name;
    return {};
}

// A tab object as an extension may see it: without the URL and title of a page it has no access to, as Chromium
// scrubs them.
// https://developer.chrome.com/docs/extensions/reference/api/tabs#type-Tab
static JsonObject tab_as_seen_by(LoadedExtension const& extension, JsonObject tab)
{
    auto tab_id = tab.get_integer<i64>("id"sv);
    auto may_see = [&](StringView key) {
        auto url = tab.get_string(key);
        if (!url.has_value())
            return true;
        auto parsed = URL::Parser::basic_parse(*url);
        if (!parsed.has_value())
            return false;
        if (extension_may_see_tab_with_url(extension, *parsed))
            return true;
        return tab_id.has_value() && *tab_id >= 0 && Application::the().extension_host().has_active_tab_access(extension.id, static_cast<u64>(*tab_id), *parsed);
    };
    if (!may_see("url"sv)) {
        tab.remove("url"sv);
        tab.remove("title"sv);
        tab.remove("favIconUrl"sv);
    }
    if (!may_see("pendingUrl"sv))
        tab.remove("pendingUrl"sv);
    return tab;
}

// What activeTab gave of a tab that showed granted: its origin, or a local file, whose origin is opaque, alone.
static bool active_tab_grant_covers(URL::URL const& granted, URL::URL const& url)
{
    if (granted.scheme() == "file"sv)
        return url.scheme() == "file"sv && url.serialize(URL::ExcludeFragment::Yes) == granted.serialize(URL::ExcludeFragment::Yes);
    return granted.origin().is_same_origin(url.origin());
}

// Scrubs the tabs in what the tabs and windows APIs give: a tab, a window with its tabs, or an array of either.
static JsonValue tabs_as_seen_by(LoadedExtension const& extension, JsonValue const& value)
{
    if (value.is_array()) {
        JsonArray array;
        value.as_array().for_each([&](auto const& element) { array.must_append(tabs_as_seen_by(extension, element)); });
        return array;
    }
    if (!value.is_object())
        return value;
    auto const& object = value.as_object();
    if (object.has("index"sv) && object.has("windowId"sv))
        return tab_as_seen_by(extension, object);
    if (auto tabs = object.get_array("tabs"sv); tabs.has_value()) {
        auto window = object;
        window.set("tabs"sv, tabs_as_seen_by(extension, *tabs));
        return window;
    }
    return value;
}

// The document a navigable shows, as the shared checks of where extensions' scripts run take it, or nothing if it shows
// none yet. The UI process sees every ancestor, whichever process hosts it.
// NB: A navigable with no active session history entry yet is passed over for its nearest ancestor that has one.
static Optional<Web::Extensions::InjectionTarget> injection_target_for(CanonicalNavigable const& navigable)
{
    auto frame_info_of = [](CanonicalNavigable const& frame) -> Optional<Web::Extensions::FrameInfo> {
        auto const& entry = frame.active_session_history_entry();
        if (!entry)
            return {};
        auto const& document = entry->document_state->document;
        return Web::Extensions::FrameInfo { entry->url, document ? document->origin() : entry->url.origin() };
    };

    Vector<Web::Extensions::FrameInfo> frames;
    for (auto const* frame = &navigable; frame; frame = frame->parent()) {
        if (auto info = frame_info_of(*frame); info.has_value())
            frames.append(info.release_value());
    }
    if (frames.is_empty())
        return {};

    auto top_level = frame_info_of(navigable.top_level_traversable()).value_or(frames.last());
    return Web::Extensions::InjectionTarget {
        .url = frames.first().url,
        .origin = frames.first().origin,
        .url_for_matching = Web::Extensions::url_for_matching(frames.first(), true, [&](size_t depth) -> Optional<Web::Extensions::FrameInfo> {
            if (depth >= frames.size())
                return {};
            return frames[depth];
        }),
        .top_level_url = top_level.url,
        .top_level_origin = top_level.origin,
        .is_top_level = navigable.is_top_level_traversable(),
    };
}

// Whether a frame's active document could have run one of the extension's content scripts in the extension's world, by
// the checks the WebContent process makes before it runs one: those of where an extension's scripts may run, and the
// script's patterns, matched against the document's URL, or an about:blank or srcdoc document's ancestor's.
bool ExtensionHost::navigable_matches_content_scripts_of(CanonicalNavigable const& navigable, LoadedExtension const& extension) const
{
    // Scripts in the page's own world have no extension APIs, so only those in the extension's world count.
    Vector<JsonObject const&> content_scripts;
    for (auto const& value : extension.content_scripts.values()) {
        if (value.is_object())
            content_scripts.append(value.as_object());
    }
    for (auto const& value : extension.registered_content_scripts.values()) {
        if (auto script = value.as_object().get_object("script"sv); script.has_value())
            content_scripts.append(*script);
    }

    // NB: As the WebContent process does, a script with an exclusion that does not parse is taken not to run.
    Vector<Web::Extensions::ContentScriptMatcher> matchers;
    for (auto const& content_script : content_scripts) {
        auto matcher = Web::Extensions::ContentScriptMatcher::from_json(content_script);
        if (!matcher.is_error() && !matcher.value().runs_in_main_world)
            matchers.append(matcher.release_value());
    }
    if (matchers.is_empty())
        return false;

    auto access = extension_access_of(extension);
    auto target = injection_target_for(navigable);
    return target.has_value() && any_of(matchers, [&](auto const& matcher) { return Web::Extensions::content_script_matches(matcher, access, *target); });
}

// Like Chromium, the UI process decides what a frame is to an extension by the document the frame shows and the process
// hosting it, so that a WebContent process which has been taken over cannot speak for an extension it doesn't host, nor
// for a frame other than its own.
// NB: Without site isolation, an extension's frame shares a process with the web page around it, which can therefore
//     act as the extension.
Optional<ExtensionHost::Caller> ExtensionHost::context_type_of(WebContentPage const& page, CanonicalNavigable const& navigable, LoadedExtension const& extension) const
{
    auto const& document = navigable.active_document();

    // NB: What a process says it hosts can't be trusted; which documents the UI process gave it can. Site isolation
    //     gives the extension's documents a process of their own.
    if (auto extension_id = document.extension_id(); extension_id.has_value()) {
        if (*extension_id == extension.id && page.client().may_speak_for_extension(extension.id))
            return Caller::ExtensionPage;
        // No content script runs in a page of an extension.
        return {};
    }

    if (document.has_extension_scripts_injected(extension.id) || navigable_matches_content_scripts_of(navigable, extension))
        return Caller::ContentScript;
    return {};
}

// Like Chromium's, which a WebContent process only routes within, the recipients of an event are the contexts the UI
// process knows of: a frame's active document, as context_type_of() tells what it is to the extension, hosted by an open
// page. A process is sent an event only for the contexts it hosts that may receive it.
Vector<ExtensionHost::Recipient> ExtensionHost::recipients(LoadedExtension const& extension, RecipientQuery const& query) const
{
    Vector<Recipient> recipients;
    auto add_recipients_in = [&](ViewImplementation& view) {
        // NB: A view of private browsing hosts nothing of an extension the user didn't allow there, whatever its
        //     renderer says.
        if (!view.has_traversable() || !extension_may_see_view(extension, view))
            return;
        view.traversable().for_each_in_inclusive_subtree([&](CanonicalNavigable const& navigable) {
            if (!navigable.active_session_history_entry())
                return IterationDecision::Continue;
            auto frame_id = frame_id_of(navigable);
            if (query.frame_id.has_value() && *query.frame_id != frame_id)
                return IterationDecision::Continue;
            auto const& document = navigable.active_document();
            if (query.document_id.has_value() && *query.document_id != document.id())
                return IterationDecision::Continue;
            if (query.excluded_document_id.has_value() && *query.excluded_document_id == document.id())
                return IterationDecision::Continue;
            auto const& host = document.host();
            if (!host || !host->is_open())
                return IterationDecision::Continue;
            // NB: Only the documents of the extension's origin can be its pages, and only the others run its content
            //     scripts, so most frames are passed over before the content scripts are matched against them.
            if (auto extension_id = document.extension_id(); extension_id.has_value() ? (!query.extension_pages || *extension_id != extension.id) : !query.content_scripts)
                return IterationDecision::Continue;
            auto type = context_type_of(*host, navigable, extension);
            if (!type.has_value() || (*type == Caller::ExtensionPage ? !query.extension_pages : !query.content_scripts))
                return IterationDecision::Continue;
            recipients.append({ .page = *host, .view_id = view.view_id(), .frame_id = frame_id, .document_id = document.id(), .type = *type });
            return IterationDecision::Continue;
        });
    };

    if (query.view_id.has_value()) {
        if (auto view = ViewImplementation::find_view_by_id(*query.view_id); view.has_value())
            add_recipients_in(*view);
        return recipients;
    }
    ViewImplementation::for_each_view([&](ViewImplementation& view) {
        if (view.view_id() != query.excluded_view_id)
            add_recipients_in(view);
        return IterationDecision::Continue;
    });
    return recipients;
}

// https://developer.chrome.com/docs/extensions/reference/api/storage#storage-areas
// Of the events dispatched to all of an extension, content scripts have those of storage. Those of session storage
// are theirs only while the extension lets them use it, as Chromium decides when it dispatches each change.
bool ExtensionHost::content_scripts_receive(LoadedExtension const& extension, StringView event, JsonArray const& arguments) const
{
    auto session_is_open = m_session_storage_open_to_content_scripts.contains(extension.id);
    if (event == "storage.onChanged"sv) {
        auto area = arguments.size() > 1 && arguments.at(1).is_string() ? arguments.at(1).as_string() : String {};
        return area != "session"sv || session_is_open;
    }
    if (event == "storage.session.onChanged"sv)
        return session_is_open;
    return event.is_one_of("storage.local.onChanged"sv, "storage.sync.onChanged"sv, "storage.managed.onChanged"sv);
}

// https://developer.chrome.com/docs/extensions/develop/concepts/content-scripts#capabilities
// Content scripts may use storage, and runtime only to message the extension. Session storage is theirs only once the
// extension allows it.
bool ExtensionHost::content_script_may_call(LoadedExtension const& extension, StringView api) const
{
    if (api.is_one_of("runtime.sendMessage"sv, "runtime.connect"sv, "runtime.port.postMessage"sv, "runtime.port.disconnect"sv))
        return true;
    if (api.starts_with("storage."sv)) {
        if (api.ends_with(".setAccessLevel"sv))
            return false;
        if (api.starts_with("storage.session."sv))
            return m_session_storage_open_to_content_scripts.contains(extension.id);
        return true;
    }
    return false;
}

void ExtensionHost::handle_api_call(WebContentPage& page, String const& extension_id, String const& context_json, String const& api, String const& arguments_json, u64 call_id)
{
    // A call that a background page is waiting for keeps it from stopping, as Firefox keeps an event page while it
    // waits for permissions.request.
    Optional<u64> call_in_flight;
    if (Application::the().is_extension_background_view(page.view())) {
        call_in_flight = ++m_next_background_call_id;
        m_background_calls_in_flight.set(*call_in_flight, { .view_id = page.view().view_id(), .started = MonotonicTime::now_coarse() });
    }
    auto complete = [this, page = NonnullRefPtr { page }, call_id, call_in_flight](CallResult result) {
        if (call_in_flight.has_value())
            m_background_calls_in_flight.remove(*call_in_flight);
        page->async_complete_extension_api_call(call_id, result.is_error, result.payload);
    };

    auto const* extension = Application::the().extension_with_id(extension_id);
    if (!extension) {
        complete(error("No such extension"sv));
        return;
    }

    // A process of private browsing was given nothing of an extension the user didn't allow there.
    if (!Application::the().extension_may_see_session(extension->id, page.client().is_private())) {
        dbgln("Extension API: refused {} for extension {} from private browsing, which it may not see", api, extension_id);
        complete(error("This page has no context of the extension"sv));
        return;
    }

    // The renderer names the frame and the document that made the call, which the UI process finds among those the
    // page hosts. It is what the frame's document is to the extension, whatever the renderer says.
    Context context;
    Optional<String> claimed_type;
    Optional<URL::URL> claimed_url;
    if (auto parsed = JsonParser::parse(context_json); !parsed.is_error() && parsed.value().is_object()) {
        auto const& object = parsed.value().as_object();
        if (auto type = object.get_string("contextType"sv); type.has_value())
            claimed_type = *type;
        context.frame_id = object.get_integer<u64>("frameId"sv).value_or(0);
        if (auto url = object.get_string("url"sv); url.has_value())
            claimed_url = URL::Parser::basic_parse(*url);
        context.document_id = object.get_string("documentId"sv).map([](auto const& id) { return Web::Extensions::parse_document_id(id); }).value_or({});
    }

    Optional<CanonicalNavigable const&> frame;
    page.for_each_navigable_with_a_hosted_active_document([&](CanonicalNavigable const& navigable) {
        if (frame_id_of(navigable) != context.frame_id)
            return IterationDecision::Continue;
        frame = navigable;
        return IterationDecision::Break;
    });
    // NB: A renderer tells of a new frame before scripts run in its first document, so every honest call comes from a
    //     frame the UI process knows, and names the document it knows the frame by. A call from a document the frame
    //     no longer shows can still arrive, though, so this is refused without killing the renderer.
    if (!frame.has_value()) {
        dbgln("Extension API: refused {} for extension {} from frame {}, which shows no document the page hosts", api, extension_id, context.frame_id);
        complete(error("The frame of the context is gone"sv));
        return;
    }
    if (!context.document_id.has_value() || frame->active_document().id() != *context.document_id) {
        dbgln("Extension API: refused {} for extension {} from a document that frame {} no longer shows", api, extension_id, context.frame_id);
        complete(error("The document of the context is gone"sv));
        return;
    }

    auto caller = context_type_of(page, *frame, *extension);
    if (!caller.has_value()) {
        dbgln("Extension API: refused {} for extension {} from a frame that is none of its contexts", api, extension_id);
        complete(error("This page has no context of the extension"sv));
        return;
    }
    // An honest renderer runs no extension page in a frame whose document isn't the extension's.
    if (*caller == Caller::ContentScript && claimed_type == "extension_page"sv) {
        page.client().did_misbehave("did_call_extension_api"sv, "claims an extension page in a frame that has none"sv);
        return;
    }
    context.type = *caller == Caller::ExtensionPage ? "extension_page"_string : "content_script"_string;
    // NB: A document's URL changes without a navigation, which the renderer may tell of after a call it makes at once,
    //     as a page that routes by its fragment does. The URL it names is believed only if the document could have
    //     taken it so, which the UI process checks of every such change: one of the document's origin.
    auto const& document = frame->active_document();
    auto url = frame->active_document_url();
    if (claimed_url.has_value() && Web::HTML::may_change_url_within_document(document.origin(), document.creation_url(), url, *claimed_url))
        url = claimed_url.release_value();
    context.url = url.serialize();
    context.origin = document.origin();

    // Like Chromium since version 110, a call to an extension API keeps the background page that made it from stopping.
    note_background_activity(page, ExtensionBackgroundLifetimes::Activity::ApiCall);

    // The background page tells which events it listens for, which start it again once it has stopped.
    if (api == "_background.setListening"sv) {
        auto parsed = JsonParser::parse(arguments_json);
        if (*caller != Caller::ContentScript && Application::the().extension_background_view(extension_id) == &page.view()
            && !parsed.is_error() && parsed.value().is_array() && parsed.value().as_array().size() == 2) {
            auto const& listening_arguments = parsed.value().as_array();
            if (listening_arguments.at(0).is_string() && listening_arguments.at(1).is_bool())
                m_background_lifetimes->set_listening(extension_id, listening_arguments.at(0).as_string(), listening_arguments.at(1).as_bool());
        }
        complete(undefined_result());
        return;
    }

    if (auto permission = permission_needed_for(api); permission.has_value() && !extension_has_permission(*extension, *permission)) {
        complete(error(MUST(String::formatted("chrome.{} needs the \"{}\" permission", api, *permission))));
        return;
    }

    JsonArray arguments;
    if (auto parsed = JsonParser::parse(arguments_json); !parsed.is_error() && parsed.value().is_array())
        arguments = parsed.value().as_array();

    // The background page opens session storage to content scripts as it starts, which those in a tab that loaded first
    // must wait for, as Chromium starts an extension's service worker before its tabs load.
    if (*caller == Caller::ContentScript && api.starts_with_bytes("storage.session."sv) && !content_script_may_call(*extension, api)
        && Application::the().extension_background_view(extension->id) && !m_loaded_background_pages.contains(extension->id)) {
        m_waiting_for_background_page.ensure(extension->id).append([this, page = NonnullRefPtr { page }, extension_id, context_json, api, arguments_json, call_id] {
            handle_api_call(*page, extension_id, context_json, api, arguments_json, call_id);
        });
        return;
    }

    if (*caller == Caller::ContentScript) {
        if (!content_script_may_call(*extension, api)) {
            dbgln("Extension API: refused {} for a content script of extension {}", api, extension_id);
            complete(error(MUST(String::formatted("chrome.{} is not available to content scripts", api))));
            return;
        }
    }

    call(page, *extension, context, api, arguments, move(complete));
}

// The URL against which a context's relative paths are resolved. A service worker's are relative to its script, which
// runs in a page made for it here.
static URL::URL base_url_for_paths(LoadedExtension const& extension, auto const& context)
{
    auto root = URL::Parser::basic_parse(MUST(String::formatted("chrome-extension://{}/", extension.id)));
    VERIFY(root.has_value());

    auto url = URL::Parser::basic_parse(context.url);
    if (!url.has_value())
        return *root;
    if (url->serialize_path() == MUST(String::formatted("/{}", generated_background_page_path))) {
        if (auto background = extension.manifest.get_object("background"sv); background.has_value()) {
            if (auto worker = background->get_string("service_worker"sv); worker.has_value()) {
                if (auto worker_url = URL::Parser::basic_parse(*worker, *root); worker_url.has_value())
                    return *worker_url;
            }
        }
    }
    return *url;
}

// https://developer.chrome.com/docs/extensions/reference/api/offscreen
static void offscreen_call(LoadedExtension const& extension, StringView function, JsonArray const& arguments, ExtensionHost::Completion complete)
{
    if (function == "createDocument"sv) {
        auto parameters = !arguments.is_empty() && arguments.at(0).is_object() ? arguments.at(0).as_object() : JsonObject {};
        auto url_string = parameters.get_string("url"sv);
        if (!url_string.has_value())
            return complete(error("offscreen.createDocument needs a url"sv));
        auto reasons = parameters.get_array("reasons"sv);
        if (!reasons.has_value() || reasons->is_empty())
            return complete(error("offscreen.createDocument needs at least one reason"sv));
        if (!parameters.get_string("justification"sv).has_value())
            return complete(error("offscreen.createDocument needs a justification"sv));

        // The document must be one of the extension's own.
        auto root = URL::Parser::basic_parse(MUST(String::formatted("chrome-extension://{}/", extension.id)));
        auto url = URL::Parser::basic_parse(*url_string, *root);
        if (!url.has_value() || url->scheme() != "chrome-extension"sv || url->serialized_host() != extension.id)
            return complete(error("The offscreen document must be one of the extension's own pages"sv));

        // NB: The call completes once the document has loaded, unless it fails first, so either may complete it.
        struct PendingCompletion : RefCounted<PendingCompletion> {
            ExtensionHost::Completion complete;
        };
        auto pending = make_ref_counted<PendingCompletion>();
        pending->complete = move(complete);
        auto created = Application::the().create_extension_offscreen_document(extension.id, *url, [pending] {
            if (pending->complete)
                exchange(pending->complete, nullptr)(undefined_result());
        });
        if (created.is_error() && pending->complete)
            exchange(pending->complete, nullptr)(error(created.error().string_literal()));
        return;
    }
    if (function == "closeDocument"sv) {
        if (!Application::the().close_extension_offscreen_document(extension.id))
            return complete(error("No current offscreen document."sv));
        return complete(undefined_result());
    }
    if (function == "hasDocument"sv)
        return complete(result(Application::the().has_extension_offscreen_document(extension.id)));
    return complete(error(MUST(String::formatted("chrome.offscreen.{} is not implemented yet", function))));
}

void ExtensionHost::call(WebContentPage& page, LoadedExtension const& extension, Context const& context, StringView api, JsonArray const& arguments, Completion complete)
{
    // What the tabs and windows APIs give leaves out what the extension may not see of the tabs.
    if (api.starts_with("tabs."sv) || api.starts_with("windows."sv)) {
        // NB: The extension may be turned off or removed before the call completes, so it is looked up again.
        complete = [extension_id = extension.id, complete = move(complete)](CallResult call_result) mutable {
            if (!call_result.is_error && !call_result.payload.is_empty()) {
                auto const* extension = Application::the().extension_with_id(extension_id);
                if (!extension) {
                    complete(error("The extension was turned off"sv));
                    return;
                }
                if (auto parsed = JsonParser::parse(call_result.payload); !parsed.is_error())
                    call_result.payload = tabs_as_seen_by(*extension, parsed.value()).serialized();
            }
            complete(move(call_result));
        };
    }

    auto argument = [&](size_t index) -> JsonValue {
        return index < arguments.size() ? arguments.at(index) : JsonValue {};
    };

    if (api == "runtime.sendMessage"sv)
        return runtime_send_message(page, extension, context, arguments, move(complete));
    if (api == "tabs.sendMessage"sv)
        return tabs_send_message(extension, arguments, move(complete));

    if (api.starts_with("storage."sv)) {
        auto parts = api.split_view('.');
        if (parts.size() == 3)
            return storage_call(extension, parts[1], parts[2], arguments, move(complete));
    }

    if (api == "runtime.getPlatformInfo"sv) {
        JsonObject info;
#if defined(AK_OS_MACOS)
        info.set("os"sv, "mac"sv);
#elif defined(AK_OS_WINDOWS)
        info.set("os"sv, "win"sv);
#else
        info.set("os"sv, "linux"sv);
#endif
#if ARCH(AARCH64)
        info.set("arch"sv, "arm64"sv);
#else
        info.set("arch"sv, "x86-64"sv);
#endif
        return complete(result(info));
    }

    if (api == "tabs.query"sv) {
        auto query = argument(0).is_object() ? argument(0).as_object() : JsonObject {};
        // As in Chromium, a URL pattern that is not one is an error, rather than one that matches no tab.
        Optional<Web::Extensions::MatchPatternSet> url_patterns;
        if (auto url = query.get("url"sv); url.has_value()) {
            Vector<String> patterns;
            if (url->is_string())
                patterns.append(url->as_string());
            else if (url->is_array())
                url->as_array().for_each([&](auto const& value) { if (value.is_string()) patterns.append(value.as_string()); });
            url_patterns = Web::Extensions::MatchPatternSet {};
            for (auto const& text : patterns) {
                auto pattern = Web::Extensions::MatchPattern::parse(text, Web::Extensions::MatchPatternKind::Filter);
                if (pattern.is_error())
                    return complete(error(MUST(String::formatted("Invalid url pattern '{}'", text))));
                url_patterns->append(pattern.release_value());
            }
        }
        JsonArray tabs;
        auto views = tab_views(extension);
        for (size_t i = 0; i < views.size(); ++i) {
            auto& view = views[i];
            if (auto active = query.get_bool("active"sv); active.has_value() && *active != view_is_active(view))
                continue;
            if (auto pinned = query.get_bool("pinned"sv); pinned.has_value() && *pinned != view.is_pinned())
                continue;
            auto tab_window_id = window_id_of_view(view);
            if (auto id = query.get_integer<i64>("windowId"sv); id.has_value() && *id != -1) {
                // -2 is chrome.windows.WINDOW_ID_CURRENT.
                if (tab_window_id != (*id == -2 ? current_window_id_for(page) : *id))
                    continue;
            }
            if (auto current = query.get_bool("currentWindow"sv); current.has_value() && *current != (tab_window_id == current_window_id_for(page)))
                continue;
            if (auto last_focused = query.get_bool("lastFocusedWindow"sv); last_focused.has_value() && *last_focused != (tab_window_id == last_focused_window_id()))
                continue;
            if (auto type = query.get_string("windowType"sv); type.has_value()) {
                auto created = created_window(tab_window_id);
                if (*type != (created.has_value() ? created->type.bytes_as_string_view() : "normal"sv))
                    continue;
            }

            if (url_patterns.has_value()) {
                // Only a tab whose URL the extension may see can match one.
                auto view_url = view.url();
                if (!extension_may_see_tab_with_url(extension, view_url) && !has_active_tab_access(extension.id, view.view_id(), view_url))
                    continue;
                if (!url_patterns->matches(view_url))
                    continue;
            }

            tabs.must_append(tab_object_for(extension, view, i));
        }
        return complete(result(tabs));
    }

    if (api == "tabs.get"sv) {
        auto tab = argument(0).get_integer<i64>().has_value() ? tab_object_with_id(extension, *argument(0).get_integer<i64>()) : Optional<JsonObject> {};
        if (!tab.has_value())
            return complete(error(MUST(String::formatted("No tab with id: {}", argument(0)))));
        return complete(result(*tab));
    }

    if (api == "tabs.getCurrent"sv) {
        // Only an extension page shown in a tab is in one.
        if (Application::the().is_extension_background_view(page.view()))
            return complete(undefined_result());
        auto tab = tab_object_with_id(extension, static_cast<i64>(page.view().view_id()));
        return complete(tab.has_value() ? result(*tab) : undefined_result());
    }

    if (api == "webNavigation.getAllFrames"sv || api == "webNavigation.getFrame"sv) {
        auto details = argument(0).is_object() ? argument(0).as_object() : JsonObject {};
        auto view = tab_view_with_id(extension, details.get_integer<i64>("tabId"sv).value_or(-1));
        if (!view.has_value() || !view->has_traversable())
            return complete(api == "webNavigation.getFrame"sv ? result(JsonValue {}) : error("No tab with that id"sv));

        auto wanted_frame_id = details.get_integer<u64>("frameId"sv);
        JsonArray frames;
        view->traversable().for_each_in_inclusive_subtree([&](CanonicalNavigable const& navigable) {
            if (api == "webNavigation.getFrame"sv && frame_id_of(navigable) != wanted_frame_id.value_or(0))
                return IterationDecision::Continue;
            // NB: Like Chromium, the frames of other extensions' pages are left out, which would tell what extensions
            //     the user has, and what their pages in the tab show.
            if (navigable.active_session_history_entry()) {
                auto const& url = navigable.active_document_url();
                if (url.scheme() == "chrome-extension"sv && url.serialized_host() != extension.id.bytes_as_string_view())
                    return IterationDecision::Continue;
            }
            frames.must_append(frame_details_for(navigable));
            return IterationDecision::Continue;
        });
        if (api == "webNavigation.getFrame"sv)
            return complete(result(frames.is_empty() ? JsonValue {} : frames.at(0)));
        return complete(result(frames));
    }

    if (api.starts_with("windows."sv))
        return windows_call(page, extension, api.substring_view(8), arguments, move(complete));

    // https://developer.chrome.com/docs/extensions/reference/api/runtime#method-getContexts
    if (api == "runtime.getContexts"sv)
        return complete(result(extension_contexts(extension, argument(0).is_object() ? argument(0).as_object() : JsonObject {})));

    // https://developer.chrome.com/docs/extensions/reference/api/runtime#method-reload
    // The extension reloads once the call returns, as the page that made it goes with it.
    if (api == "runtime.reload"sv) {
        Core::deferred_invoke([extension_id = extension.id] {
            if (auto reloaded = Application::the().reload_extension(extension_id); reloaded.is_error())
                dbgln("Extension {} could not reload itself: {}", extension_id, reloaded.error());
        });
        return complete(undefined_result());
    }

    // https://developer.chrome.com/docs/extensions/reference/api/runtime#method-requestUpdateCheck
    // An update that is found installs as any other, and the extension learns of it with onUpdateAvailable too.
    if (api == "runtime.requestUpdateCheck"sv) {
        Application::the().extension_updater().check_for_updates(ExtensionUpdater::Trigger::Extension, extension.id, [complete = move(complete)](ExtensionUpdater::CheckResult check_result, Optional<String> version) mutable {
            JsonObject details;
            switch (check_result) {
            case ExtensionUpdater::CheckResult::UpdateAvailable:
                details.set("status"sv, "update_available"sv);
                break;
            case ExtensionUpdater::CheckResult::Throttled:
                details.set("status"sv, "throttled"sv);
                break;
            case ExtensionUpdater::CheckResult::NoUpdate:
            case ExtensionUpdater::CheckResult::Failed:
                details.set("status"sv, "no_update"sv);
                break;
            }
            if (version.has_value())
                details.set("version"sv, *version);
            complete(result(details));
        });
        return;
    }

    // https://developer.chrome.com/docs/extensions/reference/api/management#method-getSelf
    // An extension may learn of itself without the "management" permission. Of others, only with it, which Ladybird
    // doesn't give yet.
    if (api == "management.getSelf"sv)
        return complete(result(extension_info_for(extension)));

    if (api.starts_with("offscreen."sv))
        return offscreen_call(extension, api.substring_view(10), arguments, move(complete));

    // Nothing is cached to clear, as no request is observed yet.
    if (api == "webRequest.handlerBehaviorChanged"sv)
        return complete(undefined_result());

    // The size the page in a view would fit in, which only the popup of a toolbar button takes on, as in Chromium.
    // https://developer.chrome.com/docs/extensions/develop/ui/add-popup
    if (api == "_popup.setSize"sv) {
        auto& view = page.view();
        auto width = argument(0).get_double_with_precision_loss();
        auto height = argument(1).get_double_with_precision_loss();
        if (view.owner_view_id().has_value() && width.has_value() && height.has_value())
            Application::the().extension_popup_did_request_size(view.view_id(), { clamp(*width, 0.0, 10000.0), clamp(*height, 0.0, 10000.0) });
        return complete(undefined_result());
    }

    if (api.starts_with("action."sv) || api.starts_with("browserAction."sv)) {
        auto function = api.substring_view(api.find('.').value() + 1);
        if (function == "openPopup"sv)
            return complete(open_action_popup(extension, argument(0)));
        return complete(m_actions->call(extension, base_url_for_paths(extension, context), function, arguments));
    }

    if (api.is_one_of("runtime.connect"sv, "tabs.connect"sv) || api.starts_with("runtime.port."sv))
        return port_call(page, extension, context, api, arguments, move(complete));

    if (api.starts_with("tabs."sv))
        return tabs_call(page, extension, api.substring_view(5), arguments, move(complete));
    if (api.starts_with("scripting."sv))
        return scripting_call(page, extension, api.substring_view(10), arguments, move(complete));

    if (api.starts_with("history."sv))
        return history_call(api.substring_view(8), arguments, move(complete));
    if (api.starts_with("bookmarks."sv))
        return bookmarks_call(api.substring_view(10), arguments, move(complete));

    if (api == "search.query"sv)
        return search_query(page, extension, arguments, move(complete));

    if (api.starts_with("sessions."sv))
        return sessions_call(extension, api.substring_view(9), arguments, move(complete));

    if (api == "commands.getAll"sv)
        return complete(commands_get_all(extension));

    if (api.starts_with("notifications."sv))
        return complete(notifications_call(extension, api.substring_view(14), arguments));

    if (api.starts_with("alarms."sv)) {
        // Like Chromium, packed Manifest V2 extensions' alarms go off at most once a minute, and others' once a second.
        auto is_packed_manifest_v2 = extension.manifest.get_integer<i64>("manifest_version"sv) == 2
            && Application::the().is_unpacked_extension_package(extension.directory);
        auto minimum_interval = is_packed_manifest_v2 ? ExtensionAlarms::minimum_interval_of_packed_manifest_v2_in_milliseconds
                                                      : ExtensionAlarms::minimum_interval_in_milliseconds;
        auto alarms_result = m_alarms->call(extension.id, api.substring_view(7), arguments, minimum_interval);
        return complete(alarms_result.is_error ? error(alarms_result.error) : alarms_result.value.is_null() ? undefined_result()
                                                                                                            : result(alarms_result.value));
    }
    if (api.starts_with("contextMenus."sv)) {
        auto menus_result = m_context_menus->call(extension.id, api.substring_view(13), arguments);
        return complete(menus_result.is_error ? error(menus_result.error) : undefined_result());
    }
    if (api.starts_with("idle."sv)) {
        auto idle_result = m_idle->call(extension.id, api.substring_view(5), arguments);
        return complete(idle_result.is_error ? error(idle_result.error) : idle_result.value.is_null() ? undefined_result()
                                                                                                      : result(idle_result.value));
    }

    // https://developer.chrome.com/docs/extensions/reference/api/permissions
    if (api.starts_with("permissions."sv))
        return permissions_call(page, extension, context, api.substring_view(12), arguments, move(complete));

    complete(error(MUST(String::formatted("chrome.{} is not implemented yet", api))));
}

JsonObject ExtensionHost::sender_for(WebContentPage& page, LoadedExtension const& extension, Context const& context) const
{
    JsonObject sender;
    sender.set("id"sv, extension.id);
    sender.set("url"sv, context.url);
    // As in Chromium and Firefox, the origin is the document's, which a sandboxed document has none of.
    if (context.origin.has_value())
        sender.set("origin"sv, context.origin->serialize());

    // A content script, or an extension page shown in a tab, is in that tab.
    if (!Application::the().is_extension_background_view(page.view())) {
        auto views = tab_views(extension);
        for (size_t i = 0; i < views.size(); ++i) {
            if (&views[i] == &page.view()) {
                sender.set("tab"sv, tab_as_seen_by(extension, tab_object_for(extension, views[i], i)));
                sender.set("frameId"sv, context.frame_id);
                break;
            }
        }
    }
    return sender;
}

// https://developer.chrome.com/docs/extensions/reference/api/runtime#method-sendMessage
void ExtensionHost::runtime_send_message(WebContentPage& page, LoadedExtension const& extension, Context const& context, JsonArray const& arguments, Completion complete)
{
    // The message goes to every page of the extension but the frame that sent it, as in Chromium: its background page,
    // its popup, its pages in tabs and its frames in web pages. The first response wins.
    JsonArray event_arguments;
    event_arguments.must_append(arguments.is_empty() ? JsonValue {} : arguments.at(0));
    event_arguments.must_append(sender_for(page, extension, context));

    // NB: The message may wait for the background page, and the extension may be turned off meanwhile. The recipients
    //     are those there when it goes.
    auto send = [this, extension_id = extension.id, sender_document_id = context.document_id, event_arguments = move(event_arguments), complete = move(complete)]() mutable {
        auto const* extension = Application::the().extension_with_id(extension_id);
        if (!extension) {
            complete(error("Could not establish connection. Receiving end does not exist."sv));
            return;
        }
        auto to = recipients(*extension, RecipientQuery::pages(sender_document_id));
        dispatch_to(move(to), extension_id, "runtime.onMessage"sv, event_arguments, [complete = move(complete)](Optional<String> response) mutable {
            if (!response.has_value()) {
                complete(error("Could not establish connection. Receiving end does not exist."sv));
                return;
            }
            complete({ .is_error = false, .payload = response.release_value() });
        });
    };
    if (wake_background_page_for(extension.id, "runtime.onMessage"sv)) {
        m_waiting_for_background_page.ensure(extension.id).append(move(send));
        return;
    }
    send();
}

// https://developer.chrome.com/docs/extensions/reference/api/runtime#event-onInstalled
// https://developer.chrome.com/docs/extensions/reference/api/runtime#event-onStartup
void ExtensionHost::background_page_did_load(LoadedExtension const& extension)
{
    if (m_loaded_background_pages.contains(extension.id))
        return;
    m_loaded_background_pages.set(extension.id);
    if (background_page_may_stop(extension))
        m_background_lifetimes->background_did_start(extension.id);

    // A page started again after it stopped while idle isn't told of the installation or the browser's start again,
    // as Chromium and Firefox don't. Only the events that waited for it go.
    if (m_started_background_pages.contains(extension.id)) {
        for (auto& send : m_waiting_for_background_page.take(extension.id).value_or({}))
            send();
        return;
    }
    m_started_background_pages.set(extension.id);

    // An extension is installed when the profile first runs it, and updated when it runs with another version.
    auto path = LexicalPath::join(Application::profile().paths().data, "Extensions"sv, extension.id, "installed.json"sv).string();
    Optional<String> previous_version;
    if (auto installed = read_json_file(path); !installed.is_error()) {
        if (auto version = installed.value().get_string("version"sv); version.has_value())
            previous_version = *version;
    }

    JsonArray arguments;
    StringView event = "runtime.onStartup"sv;
    if (previous_version != extension.version) {
        JsonObject details;
        details.set("reason"sv, previous_version.has_value() ? "update"sv : "install"sv);
        if (previous_version.has_value())
            details.set("previousVersion"sv, *previous_version);
        arguments.must_append(move(details));
        event = "runtime.onInstalled"sv;

        JsonObject installed;
        installed.set("version"sv, extension.version);
        if (auto result = write_json_file(path, installed); result.is_error())
            warnln("Unable to note the installation of extension {}: {}", extension.name, result.error());
    }

    if (auto const* view = Application::the().extension_background_view(extension.id))
        dispatch_to(recipients(extension, RecipientQuery::in_view(view->view_id(), 0)), extension.id, event, arguments, [](Optional<String>) { });

    // The messages that waited go once the listeners of the event have run, as the event was dispatched first.
    for (auto& send : m_waiting_for_background_page.take(extension.id).value_or({}))
        send();
}

// https://developer.chrome.com/docs/extensions/develop/concepts/service-workers/lifecycle
// Like Chromium's service workers and Firefox's event pages, a Manifest V3 extension's background stops once idle. So
// does a Manifest V2 event page ("persistent": false); other Manifest V2 background pages run as long as the extension.
bool ExtensionHost::background_page_may_stop(LoadedExtension const& extension)
{
    auto background = extension.manifest.get_object("background"sv);
    if (!background.has_value())
        return false;
    if (extension.manifest.get_integer<i64>("manifest_version"sv).value_or(2) >= 3)
        return true;
    return background->get_bool("persistent"sv) == false;
}

void ExtensionHost::set_background_idle_timeout(AK::Duration timeout)
{
    m_background_lifetimes->set_idle_timeout(timeout);
}

bool ExtensionHost::is_background_page_stopped(String const& extension_id) const
{
    return m_background_lifetimes->is_stopped(extension_id);
}

void ExtensionHost::note_background_activity(WebContentPage const& page, ExtensionBackgroundLifetimes::Activity activity)
{
    if (!Application::the().is_extension_background_view(page.view()))
        return;
    for (auto const& extension : Application::the().extensions()) {
        if (Application::the().extension_background_view(extension.id) == &page.view()) {
            m_background_lifetimes->note_activity(extension.id, activity);
            return;
        }
    }
}

// Like Chromium, which lets an event's listener take up to five minutes to respond before the service worker may stop.
static constexpr auto longest_wait_for_a_listener = AK::Duration::from_seconds(5 * 60);

bool ExtensionHost::is_background_page_busy(ViewImplementation const& view, MonotonicTime started_before) const
{
    auto now = MonotonicTime::now_coarse();
    auto counts = [&](u64 view_id, MonotonicTime started) {
        return view_id == view.view_id() && started < started_before && now - started < longest_wait_for_a_listener;
    };
    for (auto const& [id, dispatch] : m_pending_dispatches) {
        if (counts(dispatch.view_id, dispatch.started))
            return true;
    }
    for (auto const& [id, call] : m_background_calls_in_flight) {
        if (counts(call.view_id, call.started))
            return true;
    }
    return false;
}

// Like Firefox, which waits up to five seconds for runtime.onSuspend's listeners.
static constexpr auto longest_wait_for_on_suspend = AK::Duration::from_seconds(5);

// https://developer.chrome.com/docs/extensions/reference/api/runtime#event-onSuspend
void ExtensionHost::background_page_became_idle(String const& extension_id)
{
    auto const* extension = Application::the().extension_with_id(extension_id);
    auto* view = Application::the().extension_background_view(extension_id);
    if (!m_dispatches_events || !extension || !view || !background_page_may_stop(*extension) || !m_loaded_background_pages.contains(extension_id))
        return;

    // A listener that hasn't responded yet, or a call the page waits for, keeps it running, so that nothing is lost.
    if (is_background_page_busy(*view, MonotonicTime::now_coarse())) {
        m_background_lifetimes->background_did_start(extension_id);
        return;
    }

    // The page is told it is about to stop, and stops once its listeners have run, or after a while if they hang. If an
    // event comes for it meanwhile, it stays, and is told so. What it does itself meanwhile doesn't keep it, nor do
    // the events that answer it (the responses its listeners give).
    struct Suspension : RefCounted<Suspension> {
        String extension_id;
        u64 event_count { 0 };
        MonotonicTime started { MonotonicTime::now_coarse() };
        RefPtr<Core::Timer> timeout;
        bool is_decided { false };
    };
    auto suspension = make_ref_counted<Suspension>();
    suspension->extension_id = extension_id;
    suspension->event_count = m_background_lifetimes->event_count(extension_id);

    auto decide = [this](Suspension& suspension) {
        if (suspension.is_decided)
            return;
        suspension.is_decided = true;
        if (suspension.timeout) {
            suspension.timeout->stop();
            // NB: The timer's handler holds the suspension, which holds the timer, until now.
            suspension.timeout = nullptr;
        }

        auto const& extension_id = suspension.extension_id;
        auto* view = Application::the().extension_background_view(extension_id);
        if (!view || !m_loaded_background_pages.contains(extension_id) || m_background_lifetimes->is_stopped(extension_id))
            return;
        // NB: The calls that its listeners of runtime.onSuspend made reached the host before they finished running, and
        //     neither those calls nor their answers keep it, as in Firefox.
        if (m_background_lifetimes->event_count(extension_id) != suspension.event_count || is_background_page_busy(*view, suspension.started)) {
            m_background_lifetimes->background_did_start(extension_id);
            dispatch_event_to_background_document(extension_id, "runtime.onSuspendCanceled"sv);
            return;
        }
        stop_background_page(extension_id);
    };

    suspension->timeout = Core::Timer::create_single_shot(longest_wait_for_on_suspend, [suspension, decide] {
        decide(*suspension);
    });
    suspension->timeout->start();

    dispatch_event_to_background_document(extension_id, "runtime.onSuspend"sv, [suspension, decide](auto) {
        decide(*suspension);
    });
}

void ExtensionHost::stop_background_page(String const& extension_id)
{
    auto* view = Application::the().extension_background_view(extension_id);
    if (!view)
        return;
    auto view_id = view->view_id();

    m_loaded_background_pages.remove(extension_id);
    m_background_lifetimes->background_did_stop(extension_id);

    // Its ends of ports close, as Chromium closes them when a service worker stops.
    close_ports_matching([&](Port const& port, PortEnd const& end) {
        return port.extension_id == extension_id && end.view_id == view_id;
    });

    // Listeners that never responded never will.
    abandon_dispatches_matching([&](PendingDispatch const& dispatch) { return dispatch.view_id == view_id; });

    // NB: This may run while the view's own messages are handled, so the view goes once they have been.
    // An update that waited for the extension to go idle is installed now.
    Core::deferred_invoke([extension_id] {
        if (!Application::the().extension_host().is_background_page_stopped(extension_id))
            return;
        Application::the().stop_extension_background_page(extension_id);
        Application::the().extension_updater().extension_became_idle(extension_id);
    });
}

bool ExtensionHost::wake_background_page_for(String const& extension_id, StringView event)
{
    if (Application::the().extension_background_view(extension_id) && m_background_lifetimes->is_stopped(extension_id)) {
        // It stopped a moment ago and its view hasn't gone yet; it goes now, and a new one starts.
        Application::the().stop_extension_background_page(extension_id);
    }

    if (!Application::the().extension_background_view(extension_id)) {
        if (!m_background_lifetimes->is_stopped(extension_id) || !m_background_lifetimes->listens_for(extension_id, event))
            return false;
        // The page adds its listeners again as it starts, and the events it no longer listens for stop starting it.
        m_background_lifetimes->forget_listeners(extension_id);
        m_background_lifetimes->background_will_start(extension_id);
        Application::the().restart_extension_background_page(extension_id);
        if (!Application::the().extension_background_view(extension_id))
            return false;
    }
    return !m_loaded_background_pages.contains(extension_id);
}

void ExtensionHost::dispatch_event_to_background_page(String const& extension_id, StringView event, JsonArray const& arguments)
{
    auto dispatch = [this, extension_id, event = String::from_utf8_without_validation(event.bytes()), arguments] {
        auto const* extension = Application::the().extension_with_id(extension_id);
        auto const* view = Application::the().extension_background_view(extension_id);
        if (extension && view && m_loaded_background_pages.contains(extension_id))
            dispatch_to(recipients(*extension, RecipientQuery::in_view(view->view_id())), extension_id, event, arguments, [](Optional<String>) { });
    };
    if (wake_background_page_for(extension_id, event)) {
        m_waiting_for_background_page.ensure(extension_id).append(move(dispatch));
        return;
    }
    dispatch();
}

void ExtensionHost::dispatch_event_to_background_document(String const& extension_id, StringView event, Function<void(Optional<String>)> on_complete)
{
    auto const* extension = Application::the().extension_with_id(extension_id);
    auto const* view = Application::the().extension_background_view(extension_id);
    if (!extension || !view) {
        on_complete({});
        return;
    }
    dispatch_to(recipients(*extension, RecipientQuery::in_view(view->view_id(), 0)), extension_id, event, {}, move(on_complete));
}

// https://developer.chrome.com/docs/extensions/develop/concepts/messaging#connect
void ExtensionHost::port_call(WebContentPage& page, LoadedExtension const& extension, Context const& context, StringView api, JsonArray const& arguments, Completion complete)
{
    auto argument = [&](size_t index) { return index < arguments.size() ? arguments.at(index) : JsonValue {}; };
    auto port_id = argument(0).is_string() ? argument(0).as_string() : String {};
    auto caller_view_id = page.view().view_id();

    if (api == "runtime.port.postMessage"sv || api == "runtime.port.disconnect"sv) {
        // Only the contexts at the ends of a port may use it: the documents that opened and took it, which the UI
        // process found the caller to be, and not the next document of their frames.
        auto port = m_ports.get(port_id);
        if (!port.has_value() || port->extension_id != extension.id)
            return complete(error("Attempting to use a disconnected port object"sv));
        PortEnd caller { .view_id = caller_view_id, .frame_id = context.frame_id, .document_id = *context.document_id, .type = context.type == "content_script"sv ? Caller::ContentScript : Caller::ExtensionPage };
        auto from_opener = port->opener == caller;
        auto receiver_index = port->receivers.find_first_index(caller);
        if (!from_opener && !receiver_index.has_value())
            return complete(error("Attempting to use a disconnected port object"sv));

        if (api == "runtime.port.disconnect"sv) {
            if (from_opener) {
                close_port(port_id, port->opener);
                return complete(undefined_result());
            }
            // The opener is told once the last of the frames that took the port lets go of it.
            auto receiver = port->receivers[*receiver_index];
            if (port->receivers_are_known && port->receivers.size() > 1) {
                port->receivers.remove(*receiver_index);
                return complete(undefined_result());
            }
            close_port(port_id, move(receiver));
            return complete(undefined_result());
        }

        auto message = argument(1);
        if (from_opener && !port->receivers_are_known) {
            port->waiting_messages.append(move(message));
            return complete(undefined_result());
        }
        JsonArray event_arguments;
        event_arguments.must_append(port_id);
        event_arguments.must_append(move(message));
        if (from_opener) {
            for (auto const& receiver : port->receivers)
                send_to_port_end(extension.id, receiver, "runtime.port.onMessage"sv, event_arguments);
        } else {
            send_to_port_end(extension.id, port->opener, "runtime.port.onMessage"sv, event_arguments);
        }
        return complete(undefined_result());
    }

    // The port's ID is the opener's to choose. It is random, and one in use can't be taken over.
    if (port_id.bytes().size() != 32 || !all_of(port_id.bytes(), is_ascii_hex_digit) || m_ports.contains(port_id))
        return complete(error("Invalid port ID"sv));

    Port port {
        .extension_id = extension.id,
        .name = argument(1).is_string() ? argument(1).as_string() : String {},
        .opener = { .view_id = caller_view_id, .frame_id = context.frame_id, .document_id = *context.document_id, .type = context.type == "content_script"sv ? Caller::ContentScript : Caller::ExtensionPage },
        .offer = {},
        .receivers = {},
        .receivers_were_told = false,
        .receivers_are_known = false,
        .waiting_messages = {},
    };

    JsonObject sender;
    if (api == "runtime.connect"sv) {
        // As for runtime.sendMessage, the port is offered to every page of the extension but the document that opened
        // it, as they are once the background page is there.
        port.offer = RecipientQuery::pages(context.document_id);
        sender = sender_for(page, extension, context);
    } else {
        auto tab_id = argument(2).get_integer<i64>();
        auto view = tab_id.has_value() ? tab_view_with_id(extension, *tab_id) : Optional<ViewImplementation&> {};
        if (!view.has_value())
            return complete(error("Could not establish connection. Receiving end does not exist."sv));
        // As for tabs.sendMessage, the port is offered to the extension's contexts in the tab.
        port.offer = RecipientQuery::in_view(view->view_id(), argument(3).get_integer<u64>(), true);

        sender.set("id"sv, extension.id);
        sender.set("url"sv, context.url);
        if (context.origin.has_value())
            sender.set("origin"sv, context.origin->serialize());
    }
    m_ports.set(port_id, move(port));
    complete(undefined_result());

    // The background page may still be loading, as for runtime.sendMessage.
    if (api == "runtime.connect"sv && wake_background_page_for(extension.id, "runtime.onConnect"sv)) {
        m_waiting_for_background_page.ensure(extension.id).append([this, port_id, sender = move(sender)]() mutable {
            connect_port(port_id, move(sender));
        });
        return;
    }
    connect_port(port_id, move(sender));
}

void ExtensionHost::connect_port(String const& port_id, JsonObject sender)
{
    auto port = m_ports.get(port_id);
    if (!port.has_value())
        return;
    auto const* extension = Application::the().extension_with_id(port->extension_id);
    if (!extension) {
        close_port(port_id, {}, "Could not establish connection. Receiving end does not exist."sv);
        return;
    }

    JsonArray arguments;
    arguments.must_append(port_id);
    arguments.must_append(port->name);
    arguments.must_append(move(sender));

    // The port is offered to the contexts there now, which may use it until they answer.
    auto offers = recipients(*extension, port->offer);
    port->receivers.clear();
    for (auto const& offer : offers)
        port->receivers.append({ .view_id = offer.view_id, .frame_id = offer.frame_id, .document_id = offer.document_id, .type = offer.type });
    port->receivers_were_told = true;

    // Each page answers with the frames whose contexts listen, and so have taken the port.
    dispatch_to(move(offers), port->extension_id, "runtime.onConnect"sv, arguments, [this, port_id](Vector<Reply> replies) {
        auto port = m_ports.get(port_id);
        if (!port.has_value())
            return;

        Vector<PortEnd> receivers;
        for (auto const& reply : replies) {
            for (auto const& recipient : reply.recipients) {
                PortEnd receiver { .view_id = recipient.view_id, .frame_id = recipient.frame_id, .document_id = recipient.document_id, .type = recipient.type };
                // NB: A context that let go of the port while it was offered no longer takes it.
                if (port->receivers.contains_slow(receiver) && !receivers.contains_slow(receiver))
                    receivers.append(receiver);
            }
        }
        if (receivers.is_empty()) {
            close_port(port_id, {}, "Could not establish connection. Receiving end does not exist."sv);
            return;
        }

        port->receivers = move(receivers);
        port->receivers_are_known = true;
        for (auto& message : port->waiting_messages) {
            JsonArray message_arguments;
            message_arguments.must_append(port_id);
            message_arguments.must_append(move(message));
            for (auto const& receiver : port->receivers)
                send_to_port_end(port->extension_id, receiver, "runtime.port.onMessage"sv, message_arguments);
        }
        port->waiting_messages.clear();
    });
}

void ExtensionHost::send_to_port_end(String const& extension_id, PortEnd const& end, StringView event, JsonArray const& arguments, Function<void(Optional<String>)> on_complete)
{
    auto const* extension = Application::the().extension_with_id(extension_id);
    if (!extension) {
        on_complete({});
        return;
    }
    auto query = RecipientQuery::in_view(end.view_id, end.frame_id, end.type == Caller::ContentScript);
    query.extension_pages = end.type == Caller::ExtensionPage;
    query.document_id = end.document_id;
    auto to = recipients(*extension, query);
    dispatch_to(move(to), extension_id, event, arguments, move(on_complete));
}

void ExtensionHost::close_port(String const& port_id, Optional<PortEnd> closed_by, Optional<StringView> error)
{
    auto port = m_ports.take(port_id);
    if (!port.has_value())
        return;

    JsonArray arguments;
    arguments.must_append(port_id);
    if (error.has_value())
        arguments.must_append(MUST(String::from_utf8(*error)));
    // NB: An end that closed the port knows; telling it again would do nothing, as it has forgotten the port.
    if (closed_by != port->opener)
        send_to_port_end(port->extension_id, port->opener, "runtime.port.onDisconnect"sv, arguments);
    if (!port->receivers_were_told)
        return;
    for (auto const& receiver : port->receivers) {
        if (closed_by != receiver)
            send_to_port_end(port->extension_id, receiver, "runtime.port.onDisconnect"sv, arguments);
    }
}

void ExtensionHost::abandon_dispatches_matching(Function<bool(PendingDispatch const&)> matches)
{
    Vector<u64> abandoned;
    for (auto const& [id, dispatch] : m_pending_dispatches) {
        if (matches(dispatch))
            abandoned.append(id);
    }
    for (auto id : abandoned) {
        // NB: A dispatch completed by an earlier one's completion is gone already.
        auto dispatch = m_pending_dispatches.take(id);
        if (dispatch.has_value())
            dispatch->on_complete({});
    }
}

// As Chromium does when a frame goes, the browser gives up at once on what a page that closed was sent, whether it was
// closed or its process ended, so that the sender of a message hears that nothing will answer.
void ExtensionHost::page_did_close(WebContentPage& page)
{
    abandon_dispatches_matching([&](PendingDispatch const& dispatch) { return dispatch.page_id == page.id(); });

    if (m_ports.is_empty())
        return;
    close_ports_matching([&](Port const&, PortEnd const& end) {
        auto view = ViewImplementation::find_view_by_id(end.view_id);
        if (!view.has_value() || !view->has_traversable())
            return true;
        bool is_on_page = false;
        view->traversable().for_each_in_inclusive_subtree([&](CanonicalNavigable const& navigable) {
            if (!navigable.active_session_history_entry() || navigable.active_document().id() != end.document_id)
                return IterationDecision::Continue;
            is_on_page = navigable.active_document().host() == &page;
            return IterationDecision::Break;
        });
        return is_on_page;
    });
}

bool ExtensionHost::port_end_is_current(PortEnd const& end)
{
    auto view = ViewImplementation::find_view_by_id(end.view_id);
    if (!view.has_value() || !view->has_traversable())
        return false;
    bool is_current = false;
    view->traversable().for_each_in_inclusive_subtree([&](CanonicalNavigable const& navigable) {
        if (!navigable.active_session_history_entry() || frame_id_of(navigable) != end.frame_id)
            return IterationDecision::Continue;
        is_current = navigable.active_document().id() == end.document_id;
        return IterationDecision::Break;
    });
    return is_current;
}

// Closes the ports with an end that is gone: its view closed, its document was replaced, or its extension went. A port with
// several receivers stays open until the last goes.
void ExtensionHost::close_ports_matching(Function<bool(Port const&, PortEnd const&)> end_is_gone)
{
    Vector<String> port_ids;
    Vector<PortEnd> gone_ends;
    for (auto& [port_id, port] : m_ports) {
        if (end_is_gone(port, port.opener)) {
            port_ids.append(port_id);
            gone_ends.append(port.opener);
            continue;
        }
        Optional<PortEnd> gone_receiver;
        port.receivers.remove_all_matching([&](PortEnd const& receiver) {
            if (!end_is_gone(port, receiver))
                return false;
            gone_receiver = receiver;
            return true;
        });
        if (gone_receiver.has_value() && port.receivers_are_known && port.receivers.is_empty()) {
            port_ids.append(port_id);
            gone_ends.append(gone_receiver.release_value());
        }
    }
    for (size_t i = 0; i < port_ids.size(); ++i)
        close_port(port_ids[i], gone_ends[i]);
}

// https://developer.chrome.com/docs/extensions/reference/api/tabs#method-sendMessage
void ExtensionHost::tabs_send_message(LoadedExtension const& extension, JsonArray const& arguments, Completion complete)
{
    auto tab_id = arguments.is_empty() ? Optional<i64> {} : arguments.at(0).get_integer<i64>();
    auto view = tab_id.has_value() ? tab_view_with_id(extension, *tab_id) : Optional<ViewImplementation&> {};
    if (!view.has_value()) {
        complete(error("Could not establish connection. Receiving end does not exist."sv));
        return;
    }

    JsonObject sender;
    sender.set("id"sv, extension.id);
    if (auto path = background_page_path(extension); path.has_value())
        sender.set("url"sv, MUST(String::formatted("chrome-extension://{}/{}", extension.id, *path)));
    sender.set("origin"sv, MUST(String::formatted("chrome-extension://{}", extension.id)));

    JsonArray event_arguments;
    event_arguments.must_append(arguments.size() > 1 ? arguments.at(1) : JsonValue {});
    event_arguments.must_append(move(sender));

    // As in Chromium, the message goes to the extension's contexts in the tab, or in one frame or document of it: its
    // content scripts, and its own pages framed there.
    auto query = RecipientQuery::in_view(view->view_id(), {}, true);
    if (arguments.size() > 2 && arguments.at(2).is_object()) {
        auto const& options = arguments.at(2).as_object();
        query.frame_id = options.get_integer<u64>("frameId"sv);
        if (auto document_id = options.get_string("documentId"sv); document_id.has_value()) {
            query.document_id = Web::Extensions::parse_document_id(*document_id);
            if (!query.document_id.has_value()) {
                complete(error(MUST(String::formatted("Invalid document id {}", *document_id))));
                return;
            }
        }
    }

    dispatch_to(recipients(extension, query), extension.id, "runtime.onMessage"sv, event_arguments, [complete = move(complete)](Optional<String> response) mutable {
        // Without a listener in the tab, no one received the message.
        if (!response.has_value()) {
            complete(error("Could not establish connection. Receiving end does not exist."sv));
            return;
        }
        complete({ .is_error = false, .payload = response.release_value() });
    });
}

JsonObject& ExtensionHost::storage_area(LoadedExtension const& extension, StringView area)
{
    auto& storage = m_storage.ensure(extension.id, [&] {
        ExtensionStorage storage;
        auto path = LexicalPath::join(Application::profile().paths().data, "Extensions"sv, extension.id, "storage.json"sv).string();
        if (auto saved = read_json_file(path); !saved.is_error()) {
            if (auto local = saved.value().get_object("local"sv); local.has_value())
                storage.local = *local;
            if (auto sync = saved.value().get_object("sync"sv); sync.has_value())
                storage.sync = *sync;
        }
        return storage;
    });

    if (area == "local"sv)
        return storage.local;
    if (area == "sync"sv)
        return storage.sync;
    if (area == "managed"sv)
        return storage.managed;
    return storage.session;
}

void ExtensionHost::save_storage(LoadedExtension const& extension)
{
    auto storage = m_storage.get(extension.id);
    if (!storage.has_value())
        return;

    // Like Firefox, the sync area stays on this device.
    JsonObject saved;
    saved.set("local"sv, storage->local);
    saved.set("sync"sv, storage->sync);

    auto path = LexicalPath::join(Application::profile().paths().data, "Extensions"sv, extension.id, "storage.json"sv).string();
    if (auto result = write_json_file(path, saved); result.is_error())
        warnln("Unable to save the storage of extension {}: {}", extension.name, result.error());
}

// https://developer.chrome.com/docs/extensions/reference/api/storage
void ExtensionHost::storage_call(LoadedExtension const& extension, StringView area, StringView function, JsonArray const& arguments, Completion complete)
{
    if (!area.is_one_of("local"sv, "sync"sv, "session"sv, "managed"sv)) {
        complete(error("No such storage area"sv));
        return;
    }

    auto& items = storage_area(extension, area);
    auto argument = arguments.is_empty() ? JsonValue {} : arguments.at(0);

    if (function == "get"sv) {
        JsonObject values;
        if (argument.is_null()) {
            values = items;
        } else if (argument.is_string()) {
            if (auto value = items.get(argument.as_string()); value.has_value())
                values.set(argument.as_string(), *value);
        } else if (argument.is_array()) {
            argument.as_array().for_each([&](auto const& key) {
                if (!key.is_string())
                    return;
                if (auto value = items.get(key.as_string()); value.has_value())
                    values.set(key.as_string(), *value);
            });
        } else if (argument.is_object()) {
            // An object names the keys with their defaults.
            argument.as_object().for_each_member([&](auto const& key, auto const& default_value) {
                auto value = items.get(key);
                values.set(key, value.has_value() ? *value : default_value);
            });
        }
        complete(result(values));
        return;
    }

    if (function == "getKeys"sv) {
        JsonArray keys;
        items.for_each_member([&](auto const& key, auto const&) { keys.must_append(key); });
        complete(result(keys));
        return;
    }

    if (function == "getBytesInUse"sv) {
        complete(result(static_cast<i64>(items.serialized().byte_count())));
        return;
    }

    // https://developer.chrome.com/docs/extensions/reference/api/storage#method-StorageArea-setAccessLevel
    if (function == "setAccessLevel"sv) {
        if (area != "session"sv) {
            complete(error("Only the session storage area has an access level"sv));
            return;
        }
        auto access_level = argument.is_object() ? argument.as_object().get_string("accessLevel"sv) : Optional<String> {};
        if (access_level == "TRUSTED_AND_UNTRUSTED_CONTEXTS"sv)
            m_session_storage_open_to_content_scripts.set(extension.id);
        else if (access_level == "TRUSTED_CONTEXTS"sv)
            m_session_storage_open_to_content_scripts.remove(extension.id);
        else {
            complete(error("Unknown access level"sv));
            return;
        }
        complete(undefined_result());
        return;
    }

    if (area == "managed"sv) {
        complete(error("The managed storage area cannot be changed"sv));
        return;
    }

    // Each change names a key with its old value and new value, either absent where the key was or is unset.
    JsonObject changes;
    auto note_change = [&](String const& key, Optional<JsonValue> old_value, Optional<JsonValue> new_value) {
        JsonObject change;
        if (old_value.has_value())
            change.set("oldValue"sv, *old_value);
        if (new_value.has_value())
            change.set("newValue"sv, *new_value);
        changes.set(key, move(change));
    };

    if (function == "set"sv) {
        if (!argument.is_object()) {
            complete(error("storage.set takes an object"sv));
            return;
        }
        argument.as_object().for_each_member([&](auto const& key, auto const& value) {
            auto old_value = items.get(key).copy();
            if (old_value.has_value() && old_value->serialized() == value.serialized())
                return;
            items.set(key, value);
            note_change(key, move(old_value), value);
        });
    } else if (function == "remove"sv) {
        Vector<String> keys;
        if (argument.is_string())
            keys.append(argument.as_string());
        else if (argument.is_array())
            argument.as_array().for_each([&](auto const& key) { if (key.is_string()) keys.append(key.as_string()); });
        for (auto const& key : keys) {
            auto old_value = items.get(key).copy();
            if (!old_value.has_value())
                continue;
            items.remove(key);
            note_change(key, move(old_value), {});
        }
    } else if (function == "clear"sv) {
        items.for_each_member([&](auto const& key, auto const& value) { note_change(key, value, {}); });
        items = {};
    } else {
        complete(error(MUST(String::formatted("chrome.storage.{}.{} is not implemented yet", area, function))));
        return;
    }

    if (area != "session"sv)
        save_storage(extension);
    complete(undefined_result());

    if (changes.size() > 0) {
        JsonArray arguments_with_area;
        arguments_with_area.must_append(changes);
        arguments_with_area.must_append(area);
        broadcast_event(extension.id, "storage.onChanged"sv, arguments_with_area);

        JsonArray area_arguments;
        area_arguments.must_append(changes);
        broadcast_event(extension.id, MUST(String::formatted("storage.{}.onChanged", area)), area_arguments);
    }
}

// Sends a page the event or injection for its frames, which it answers once with the dispatch ID.
u64 ExtensionHost::send_to_page(WebContentPage& page, Vector<u64> frame_ids, ReplyKind kind, Function<void(Optional<String>)> on_complete)
{
    auto dispatch_id = ++m_next_dispatch_id;
    m_pending_dispatches.set(dispatch_id, { .page_id = page.id(), .view_id = page.view().view_id(), .frame_ids = move(frame_ids), .kind = kind, .started = MonotonicTime::now_coarse(), .on_complete = move(on_complete) });
    return dispatch_id;
}

Optional<String> ExtensionHost::winning_response(Vector<Reply> const& replies)
{
    for (auto const& reply : replies) {
        if (!reply.response.is_empty())
            return reply.response;
    }
    if (!replies.is_empty())
        return String {};
    return {};
}

void ExtensionHost::dispatch_to(Vector<Recipient> recipients, String const& extension_id, StringView event, JsonArray const& arguments, Function<void(Optional<String>)> on_complete)
{
    dispatch_to(move(recipients), extension_id, event, arguments, [on_complete = move(on_complete)](Vector<Reply> replies) mutable {
        on_complete(winning_response(replies));
    });
}

void ExtensionHost::dispatch_to(Vector<Recipient> recipients, String const& extension_id, StringView event, JsonArray const& arguments, Function<void(Vector<Reply>)> on_complete)
{
    // One message goes to each page, naming the contexts of its frames that the event is for.
    struct PageDispatch {
        NonnullRefPtr<WebContentPage> page;
        u64 view_id { 0 };
        Vector<Recipient> recipients;
    };
    Vector<PageDispatch> dispatches;
    for (auto& recipient : recipients) {
        auto existing = dispatches.find_if([&](auto const& dispatch) { return dispatch.page.ptr() == recipient.page.ptr(); });
        if (existing == dispatches.end()) {
            dispatches.append({ .page = recipient.page, .view_id = recipient.view_id, .recipients = {} });
            existing = --dispatches.end();
        }
        existing->recipients.append(move(recipient));
    }
    if (dispatches.is_empty()) {
        on_complete({});
        return;
    }

    struct State : RefCounted<State> {
        Function<void(Vector<Reply>)> on_complete;
        Vector<Reply> replies;
        size_t remaining { 0 };
    };
    auto state = make_ref_counted<State>();
    state->on_complete = move(on_complete);
    state->remaining = dispatches.size();

    auto kind = event == "runtime.onConnect"sv ? ReplyKind::FrameList : ReplyKind::Response;
    auto event_name = MUST(String::from_utf8(event));
    auto serialized_arguments = arguments.serialized();
    for (auto& dispatch : dispatches) {
        JsonArray frames;
        Vector<u64> frame_ids;
        for (auto const& recipient : dispatch.recipients) {
            JsonObject frame;
            frame.set("frameId"sv, recipient.frame_id);
            frame.set("documentId"sv, Web::Extensions::serialize_document_id(recipient.document_id));
            frame.set("contextType"sv, recipient.type == Caller::ContentScript ? "content_script"sv : "extension_page"sv);
            frames.must_append(move(frame));
            frame_ids.append(recipient.frame_id);
        }
        JsonObject target;
        target.set("frames"sv, move(frames));

        auto dispatch_id = send_to_page(dispatch.page, move(frame_ids), kind, [state, view_id = dispatch.view_id, kind, sent = move(dispatch.recipients)](Optional<String> response) {
            if (response.has_value()) {
                Reply reply { .view_id = view_id, .response = response.release_value(), .recipients = {} };
                // NB: did_finish_event() checked that the page answered only for frames it was sent the event for.
                if (kind == ReplyKind::FrameList) {
                    if (auto frame_ids = JsonParser::parse(reply.response); !frame_ids.is_error() && frame_ids.value().is_array()) {
                        frame_ids.value().as_array().for_each([&](JsonValue const& frame_id) {
                            if (auto recipient = sent.first_matching([&](auto const& recipient) { return frame_id.get_integer<u64>() == recipient.frame_id; }); recipient.has_value())
                                reply.recipients.append(*recipient);
                        });
                    }
                }
                state->replies.append(move(reply));
            }
            if (--state->remaining == 0 && state->on_complete) {
                auto on_complete = move(state->on_complete);
                on_complete(move(state->replies));
            }
        });

        // An event for a background page keeps it from stopping, as in Chromium, if the page listens for it (the ones
        // about its stopping aside). Messages on its ports do too.
        if (!event.is_one_of("runtime.onSuspend"sv, "runtime.onSuspendCanceled"sv)
            && (event.starts_with("runtime.port."sv) || m_background_lifetimes->listens_for(extension_id, event)))
            note_background_activity(dispatch.page, ExtensionBackgroundLifetimes::Activity::Event);
        dispatch.page->async_dispatch_extension_event(extension_id, target.serialized(), event_name, serialized_arguments, dispatch_id);
    }
}

// Whether what a page answered for its frames is all about frames it was sent the event or injection for.
static bool reply_is_about_frames_sent(StringView response, Vector<u64> const& frame_ids, bool is_injection_results)
{
    auto parsed = JsonParser::parse(response);
    if (parsed.is_error() || !parsed.value().is_array())
        return false;
    auto all_sent = true;
    parsed.value().as_array().for_each([&](JsonValue const& value) {
        auto frame_id = is_injection_results
            ? (value.is_object() ? value.as_object().get_integer<u64>("frameId"sv) : Optional<u64> {})
            : value.get_integer<u64>();
        if (!frame_id.has_value() || !frame_ids.contains_slow(*frame_id))
            all_sent = false;
    });
    return all_sent;
}

void ExtensionHost::did_finish_event(WebContentPage& page, u64 dispatch_id, Optional<String> response_json)
{
    // An honest renderer answers only what it was sent, and once. A dispatch that was answered, or given up on as its
    // page closed or its background page stopped, can still be answered by a renderer that didn't know.
    if (dispatch_id == 0 || dispatch_id > m_next_dispatch_id) {
        page.client().did_misbehave("did_finish_extension_event"sv, "answers an event it was never sent"sv);
        return;
    }
    auto pending = m_pending_dispatches.get(dispatch_id);
    if (!pending.has_value())
        return;
    if (pending->page_id != page.id()) {
        page.client().did_misbehave("did_finish_extension_event"sv, "answers an event another page was sent"sv);
        return;
    }
    if (response_json.has_value() && pending->kind != ReplyKind::Response
        && !reply_is_about_frames_sent(*response_json, pending->frame_ids, pending->kind == ReplyKind::InjectionResults)) {
        page.client().did_misbehave("did_finish_extension_event"sv, "answers for a frame it was not sent the event for"sv);
        return;
    }

    auto on_complete = move(m_pending_dispatches.take(dispatch_id)->on_complete);
    // A listener that responded late kept its page busy until it did.
    note_background_activity(page, ExtensionBackgroundLifetimes::Activity::ApiCall);
    on_complete(move(response_json));
}

void ExtensionHost::broadcast_event(String const& extension_id, StringView event, JsonArray const& arguments)
{
    auto const* extension = Application::the().extension_with_id(extension_id);
    if (!extension)
        return;

    // The background page gets the event once it has loaded, and is started again for it if it stopped while idle.
    auto const* background_view = Application::the().extension_background_view(extension_id);
    auto query = RecipientQuery::pages({}, background_view ? background_view->view_id() : Optional<u64> {});
    query.content_scripts = content_scripts_receive(*extension, event, arguments);
    dispatch_to(recipients(*extension, query), extension_id, event, arguments, [](Optional<String>) { });
    dispatch_event_to_background_page(extension_id, event, arguments);
}

// The tab that a page shows, for a call from a content script or an extension page in a tab.
static Optional<ViewImplementation&> tab_view_of_page(WebContentPage& page)
{
    if (!is_tab_view(page.view()))
        return {};
    return page.view();
}

// A URL the extension asks to open, if it may. Every API that opens a URL the extension chose goes through here.
static ErrorOr<ExtensionNavigation, String> extension_navigation(LoadedExtension const& extension, StringView url)
{
    return ExtensionNavigation::create(extension, url, [](StringView id) { return Application::the().extension_with_id(id); });
}

// Private browsing shows nothing of an extension the user didn't allow there, and no extension's page as a tab's page.
// A view opened for the extension has the privacy of the view it is opened from.
static ErrorOr<void, String> may_open_extension_navigation(LoadedExtension const& extension, URL::URL const& url, IsPrivate is_private)
{
    if (!Application::the().extension_may_open_in_session(extension.id, url, is_private))
        return "Cannot open this URL in private browsing"_string;
    return {};
}

static ErrorOr<void, String> may_open_extension_navigation(LoadedExtension const& extension, URL::URL const& url, ViewImplementation const* source_view)
{
    return may_open_extension_navigation(extension, url, source_view ? source_view->is_private() : IsPrivate::No);
}

// Every navigation the extension chose is opened through here.
static ErrorOr<void, String> open_extension_navigation(LoadedExtension const& extension, ViewImplementation& view, ExtensionNavigation const& navigation)
{
    TRY(may_open_extension_navigation(extension, navigation.url(), view.is_private()));
    view.load_for_extension(navigation);
    return {};
}

// https://developer.chrome.com/docs/extensions/reference/api/tabs
void ExtensionHost::tabs_call(WebContentPage& page, LoadedExtension const& extension, StringView function, JsonArray const& arguments, Completion complete)
{
    auto argument = [&](size_t index) -> JsonValue {
        return index < arguments.size() ? arguments.at(index) : JsonValue {};
    };
    auto tab_result = [&](ViewImplementation& view) {
        auto tab = tab_object_with_id(extension, static_cast<i64>(view.view_id()));
        return tab.has_value() ? result(*tab) : undefined_result();
    };
    auto no_tab = [&](JsonValue const& tab_id) {
        return error(MUST(String::formatted("No tab with id: {}", tab_id)));
    };

    if (function == "create"sv) {
        auto properties = argument(0).is_object() ? argument(0).as_object() : JsonObject {};
        Optional<ExtensionNavigation> navigation;
        if (auto url_string = properties.get_string("url"sv); url_string.has_value()) {
            auto allowed = extension_navigation(extension, *url_string);
            if (allowed.is_error())
                return complete(error(allowed.release_error()));
            navigation = allowed.release_value();
        }

        // The new tab goes with the tab it was opened from, as Chromium places it next to that tab.
        Optional<ViewImplementation&> source_view;
        if (auto opener = properties.get_integer<i64>("openerTabId"sv); opener.has_value())
            source_view = tab_view_with_id(extension, *opener);
        if (!source_view.has_value())
            source_view = tab_view_of_page(page);
        if (!source_view.has_value())
            source_view = active_tab_view(extension);

        auto const* source = source_view.has_value() ? &*source_view : nullptr;
        if (auto allowed = may_open_extension_navigation(extension, navigation.has_value() ? navigation->url() : URL::about_blank(), source); allowed.is_error())
            return complete(error(allowed.release_error()));

        auto activate = properties.get_bool("active"sv).value_or(true) ? Web::HTML::ActivateTab::Yes : Web::HTML::ActivateTab::No;
        auto view = Application::the().open_blank_new_tab(activate, source);
        if (!view.has_value())
            return complete(error("Tabs cannot be created here"sv));

        if (navigation.has_value()) {
            if (auto opened = open_extension_navigation(extension, *view, *navigation); opened.is_error()) {
                view->request_close();
                return complete(error(opened.release_error()));
            }
        }

        auto tab = tab_object_with_id(extension, static_cast<i64>(view->view_id())).value_or(tab_object_for(extension, *view, 0));
        if (navigation.has_value())
            tab.set("pendingUrl"sv, navigation->url().serialize());
        return complete(result(tab));
    }

    // The functions that take a tab ID first default to the active tab without one.
    auto tab_id = argument(0);
    auto rest = [&](size_t index) { return argument(tab_id.is_object() ? index - 1 : index); };
    if (tab_id.is_object() && function.is_one_of("update"sv, "reload"sv))
        tab_id = JsonValue {};

    if (function == "remove"sv) {
        Vector<ViewImplementation*> views;
        auto add = [&](JsonValue const& id) {
            auto view = tab_view_for_argument(extension, id);
            if (view.has_value())
                views.append(&*view);
            return view.has_value();
        };
        if (tab_id.is_array()) {
            for (auto const& id : tab_id.as_array().values()) {
                if (!add(id))
                    return complete(no_tab(id));
            }
        } else if (!add(tab_id)) {
            return complete(no_tab(tab_id));
        }
        for (auto* view : views)
            view->request_close();
        return complete(undefined_result());
    }

    if (function == "move"sv) {
        Vector<ViewImplementation*> moving_views;
        auto ids = tab_id.is_array() ? tab_id.as_array().values() : Vector<JsonValue> { tab_id };
        for (auto const& id : ids) {
            auto id_value = id.get_integer<i64>();
            auto view = id_value.has_value() ? tab_view_with_id(extension, *id_value) : Optional<ViewImplementation&> {};
            if (!view.has_value())
                return complete(no_tab(id));
            moving_views.append(&*view);
        }

        auto properties = argument(1).is_object() ? argument(1).as_object() : JsonObject {};
        auto index = properties.get_integer<i64>("index"sv);
        if (!index.has_value())
            return complete(error("No index given to move tabs to"sv));

        // The tabs go to consecutive positions from the index, in the order given, where -1 is the end. The UI moves
        // them one after another, so each move names the tab whose place the tab takes once the earlier ones are done.
        Vector<ViewImplementation*> order;
        for (auto& view : tab_views(extension))
            order.append(&view);
        Vector<size_t> new_indices;
        for (size_t i = 0; i < moving_views.size(); ++i) {
            auto* view = moving_views[i];
            auto old_index = order.find_first_index(view);
            VERIFY(old_index.has_value());

            auto new_index = order.size() - 1;
            if (*index >= 0)
                new_index = min(static_cast<size_t>(*index) + i, order.size() - 1);

            Optional<u64> target_view_id;
            if (new_index < order.size() - 1)
                target_view_id = order[new_index]->view_id();
            if (new_index != *old_index && view->on_move_tab) {
                m_requested_tab_moves.set(view->view_id());
                view->on_move_tab(target_view_id);
            }

            order.remove(*old_index);
            order.insert(new_index, view);
        }
        // tabs.onMoved fires once the UI reports the new order, as for the moves the user makes.

        // The UI hasn't moved the tabs yet, so the tabs report the places they are about to have.
        JsonArray tabs;
        for (auto* view : moving_views) {
            auto tab = tab_object_for(extension, *view, order.find_first_index(view).value());
            tabs.must_append(move(tab));
        }
        if (tab_id.is_array())
            return complete(result(move(tabs)));
        return complete(result(tabs.at(0)));
    }

    auto view = tab_view_for_argument(extension, tab_id);
    if (!view.has_value())
        return complete(no_tab(tab_id));

    if (function == "update"sv) {
        auto properties = rest(1).is_object() ? rest(1).as_object() : JsonObject {};
        if (auto url_string = properties.get_string("url"sv); url_string.has_value()) {
            auto navigation = extension_navigation(extension, *url_string);
            if (navigation.is_error())
                return complete(error(navigation.release_error()));
            if (auto opened = open_extension_navigation(extension, *view, navigation.value()); opened.is_error())
                return complete(error(opened.release_error()));
        }
        if (properties.get_bool("active"sv).value_or(false) || properties.get_bool("highlighted"sv).value_or(false)) {
            if (view->on_activate_tab)
                view->on_activate_tab();
        }
        if (auto muted = properties.get_bool("muted"sv); muted.has_value())
            view->set_page_mute_state(*muted ? Web::HTML::MuteState::Muted : Web::HTML::MuteState::Unmuted);
        auto pinned = properties.get_bool("pinned"sv);
        if (pinned.has_value() && *pinned != view->is_pinned() && view->on_pin_tab) {
            // Pinning moves the tab to the end of the pinned tabs, and unpinning may move it to after them.
            m_requested_tab_moves.set(view->view_id());
            view->on_pin_tab(*pinned);
        }

        // The UI hasn't pinned or unpinned the tab yet, so the tab reports the state it is about to have.
        auto tab = tab_object_with_id(extension, static_cast<i64>(view->view_id()));
        if (!tab.has_value())
            return complete(undefined_result());
        if (pinned.has_value() && view->on_pin_tab)
            tab->set("pinned"sv, *pinned);
        return complete(result(tab.release_value()));
    }

    if (function == "reload"sv) {
        auto properties = rest(1).is_object() ? rest(1).as_object() : JsonObject {};
        view->reload(properties.get_bool("bypassCache"sv).value_or(false) ? BypassCache::Yes : BypassCache::No);
        return complete(undefined_result());
    }

    // NB: Duplicating a tab opens what the tab shows, which the extension did not choose, so it doesn't go through
    //     extension_navigation(). The copy may read no more local files than the original does, and a page of the
    //     browser's, whose page talks to the browser, is not copied.
    if (function == "duplicate"sv) {
        LocalFileAccess local_file_access;
        if (view->has_traversable()) {
            auto const& document = view->traversable().active_document();
            if (document.web_ui_host().has_value())
                return complete(error(MUST(String::formatted("Cannot duplicate a tab showing {}", view->url().serialize()))));
            if (auto const& root = document.local_file_root(); root.has_value())
                local_file_access = Vector { *root };
        }

        auto url = view->url();
        auto new_view = Application::the().open_blank_new_tab(Web::HTML::ActivateTab::Yes, &*view);
        if (!new_view.has_value())
            return complete(error("Tabs cannot be created here"sv));
        new_view->load(new_view->traversable().prepare_navigation(url), NavigationInitiator::Extension { extension.id }, move(local_file_access));
        return complete(tab_result(*new_view));
    }

    if (function == "getZoom"sv)
        return complete(result(view->zoom_level()));

    if (function == "setZoom"sv) {
        // A zoom factor of 0 resets the tab to the default.
        auto factor = rest(1).get_double_with_precision_loss().value_or(0);
        if (factor <= 0)
            view->reset_zoom();
        else
            view->set_zoom(factor);
        return complete(undefined_result());
    }

    if (function == "goBack"sv || function == "goForward"sv) {
        view->traverse_the_history_by_delta(function == "goBack"sv ? -1 : 1);
        return complete(undefined_result());
    }

    complete(error(MUST(String::formatted("chrome.tabs.{} is not implemented yet", function))));
}

// https://developer.chrome.com/docs/extensions/reference/api/search#method-query
void ExtensionHost::search_query(WebContentPage& page, LoadedExtension const& extension, JsonArray const& arguments, Completion complete)
{
    auto query_info = !arguments.is_empty() && arguments.at(0).is_object() ? arguments.at(0).as_object() : JsonObject {};
    auto text = query_info.get_string("text"sv);
    if (!text.has_value())
        return complete(error("No text given to search for"sv));

    auto const& engine = Application::settings().search_engine_settings().engine;
    if (!engine.has_value())
        return complete(error("No search engine is set"sv));
    // NB: The user chose the search engine, but the extension chose the terms, so the URL goes where the extension's
    //     own URLs may. A search engine whose template is a javascript: URL runs no script for it.
    auto url = URL::Parser::basic_parse(engine->format_search_query_for_navigation(*text));
    if (!url.has_value())
        return complete(error("The search engine gave an invalid URL"sv));
    auto navigation = ExtensionNavigation::create(extension, url.release_value(), [](StringView id) { return Application::the().extension_with_id(id); });
    if (navigation.is_error())
        return complete(error(navigation.release_error()));

    auto disposition = query_info.get_string("disposition"sv);
    auto tab_id = query_info.get_integer<i64>("tabId"sv);
    if (disposition.has_value() && tab_id.has_value())
        return complete(error("Cannot set both 'disposition' and 'tabId'"sv));

    if (disposition.has_value() && disposition->is_one_of("NEW_TAB"sv, "NEW_WINDOW"sv)) {
        Optional<ViewImplementation&> source_view = tab_view_of_page(page);
        if (!source_view.has_value())
            source_view = active_tab_view(extension);
        auto const* source = source_view.has_value() ? &*source_view : nullptr;
        if (auto allowed = may_open_extension_navigation(extension, navigation.value().url(), source); allowed.is_error())
            return complete(error(allowed.release_error()));
        auto view = disposition == "NEW_TAB"sv
            ? Application::the().open_blank_new_tab(Web::HTML::ActivateTab::Yes, source)
            : Application::the().open_blank_new_window({}, source);
        if (!view.has_value())
            return complete(error("Tabs cannot be created here"sv));
        if (auto opened = open_extension_navigation(extension, *view, navigation.value()); opened.is_error()) {
            view->request_close();
            return complete(error(opened.release_error()));
        }
        return complete(undefined_result());
    }

    // Otherwise the search is shown in the given tab, or the active one.
    auto view = tab_id.has_value() ? tab_view_with_id(extension, *tab_id) : active_tab_view(extension);
    if (!view.has_value())
        return complete(error(MUST(String::formatted("No tab with id: {}", tab_id.value_or(-1)))));
    if (auto opened = open_extension_navigation(extension, *view, navigation.value()); opened.is_error())
        return complete(error(opened.release_error()));
    complete(undefined_result());
}

// https://developer.chrome.com/docs/extensions/reference/api/scripting
// https://developer.chrome.com/docs/extensions/reference/api/scripting#type-RegisteredContentScript
static ExtensionHost::CallResult registered_content_scripts_call(LoadedExtension const& extension, StringView function, JsonArray const& arguments)
{
    auto argument = arguments.is_empty() ? JsonValue {} : arguments.at(0);
    auto registered = extension.registered_content_scripts;

    auto index_of = [&](StringView id) -> Optional<size_t> {
        for (size_t i = 0; i < registered.size(); ++i) {
            if (registered.at(i).as_object().get_object("registration"sv)->get_string("id"sv) == id)
                return i;
        }
        return {};
    };

    // The IDs a filter names, or all of them without one.
    auto ids_in_filter = [&]() -> Optional<Vector<String>> {
        if (!argument.is_object())
            return {};
        auto ids = argument.as_object().get_array("ids"sv);
        if (!ids.has_value())
            return {};
        Vector<String> result;
        for (auto const& id : ids->values()) {
            if (id.is_string())
                result.append(id.as_string());
        }
        return result;
    };

    if (function == "getRegisteredContentScripts"sv) {
        auto ids = ids_in_filter();
        JsonArray scripts;
        for (auto const& entry : registered.values()) {
            auto const& registration = *entry.as_object().get_object("registration"sv);
            if (!ids.has_value() || ids->contains_slow(registration.get_string("id"sv).value_or({})))
                scripts.must_append(registration);
        }
        return result(scripts);
    }

    if (function == "unregisterContentScripts"sv) {
        auto ids = ids_in_filter();
        if (ids.has_value()) {
            for (auto const& id : *ids) {
                if (!index_of(id).has_value())
                    return error(MUST(String::formatted("Nonexistent script ID '{}'", id)));
            }
        }
        JsonArray remaining;
        for (auto const& entry : registered.values()) {
            auto id = entry.as_object().get_object("registration"sv)->get_string("id"sv).value_or({});
            if (ids.has_value() && !ids->contains_slow(id))
                remaining.must_append(entry);
        }
        Application::the().set_extension_registered_content_scripts(extension.id, move(remaining));
        return undefined_result();
    }

    if (!function.is_one_of("registerContentScripts"sv, "updateContentScripts"sv))
        return error(MUST(String::formatted("chrome.scripting.{} is not implemented yet", function)));
    if (!argument.is_array())
        return error("Expected an array of content scripts"sv);

    auto is_update = function == "updateContentScripts"sv;
    HashTable<String> seen_ids;
    for (auto const& script_value : argument.as_array().values()) {
        if (!script_value.is_object())
            return error("Each content script must be an object"sv);
        auto const& script = script_value.as_object();
        auto id = script.get_string("id"sv);
        if (!id.has_value() || id->is_empty())
            return error("A content script needs an id"sv);
        if (id->starts_with('_'))
            return error(MUST(String::formatted("Content script's ID '{}' must not start with '_'", *id)));
        if (seen_ids.set(*id) != HashSetResult::InsertedNewEntry)
            return error(MUST(String::formatted("Duplicate script ID '{}'", *id)));

        auto existing_index = index_of(*id);
        if (is_update && !existing_index.has_value())
            return error(MUST(String::formatted("Content script with ID '{}' does not exist", *id)));
        if (!is_update && existing_index.has_value())
            return error(MUST(String::formatted("Duplicate script ID '{}'", *id)));

        // An update changes only what it names.
        auto registration = existing_index.has_value() ? *registered.at(*existing_index).as_object().get_object("registration"sv) : JsonObject {};
        script.for_each_member([&](String const& key, JsonValue const& value) {
            if (!value.is_null())
                registration.set(key, value);
        });
        if (!registration.has("runAt"sv))
            registration.set("runAt"sv, "document_idle"sv);
        if (!registration.has("allFrames"sv))
            registration.set("allFrames"sv, false);
        if (!registration.has("persistAcrossSessions"sv))
            registration.set("persistAcrossSessions"sv, true);
        if (!registration.has("world"sv))
            registration.set("world"sv, "ISOLATED"sv);

        auto strings = [&](StringView key) {
            Vector<String> values;
            if (auto array = registration.get_array(key); array.has_value()) {
                for (auto const& value : array->values()) {
                    if (value.is_string())
                        values.append(value.as_string());
                }
            }
            return values;
        };
        ContentScriptDeclaration declaration {
            .matches = strings("matches"sv),
            .exclude_matches = strings("excludeMatches"sv),
            .js = strings("js"sv),
            .css = strings("css"sv),
            .run_at = registration.get_string("runAt"sv).value_or("document_idle"_string),
            .all_frames = registration.get_bool("allFrames"sv).value_or(false),
            .match_about_blank = registration.get_bool("matchOriginAsFallback"sv).value_or(false),
            .world = registration.get_string("world"sv).value_or("ISOLATED"_string),
            .source = Web::Extensions::ContentScriptSource::Dynamic,
        };
        if (declaration.matches.is_empty())
            return error(MUST(String::formatted("Script with ID '{}' must specify 'matches'", *id)));
        // NB: As in Chromium, a pattern is checked as a pattern, not against the extension's host permissions, which
        //     it may be granted later. The script runs only where it has them, when it would run.
        for (auto const& pattern : declaration.matches) {
            if (Web::Extensions::MatchPattern::parse(pattern, Web::Extensions::MatchPatternKind::ContentScript).is_error())
                return error(MUST(String::formatted("Invalid url pattern '{}'", pattern)));
        }
        for (auto const& pattern : declaration.exclude_matches) {
            if (Web::Extensions::MatchPattern::parse(pattern, Web::Extensions::MatchPatternKind::ContentScript).is_error())
                return error(MUST(String::formatted("Invalid url pattern '{}'", pattern)));
        }
        if (declaration.js.is_empty() && declaration.css.is_empty())
            return error(MUST(String::formatted("Script with ID '{}' must specify at least one 'css' or 'js' file", *id)));

        auto serialized = content_script_for_web_content(extension, declaration);
        if (serialized.is_error())
            return error(MUST(String::formatted("Could not load a file of the script with ID '{}': {}", *id, serialized.error())));

        JsonObject entry;
        entry.set("registration"sv, move(registration));
        entry.set("script"sv, serialized.release_value());
        if (existing_index.has_value())
            registered.set(*existing_index, move(entry));
        else
            registered.must_append(move(entry));
    }

    Application::the().set_extension_registered_content_scripts(extension.id, move(registered));
    return undefined_result();
}

void ExtensionHost::scripting_call(WebContentPage&, LoadedExtension const& extension, StringView function, JsonArray const& arguments, Completion complete)
{
    if (function.is_one_of("registerContentScripts"sv, "updateContentScripts"sv, "unregisterContentScripts"sv, "getRegisteredContentScripts"sv)) {
        complete(registered_content_scripts_call(extension, function, arguments));
        return;
    }

    if (!function.is_one_of("executeScript"sv, "insertCSS"sv, "removeCSS"sv)) {
        complete(error(MUST(String::formatted("chrome.scripting.{} is not implemented yet", function))));
        return;
    }

    auto injection = arguments.is_empty() || !arguments.at(0).is_object() ? JsonObject {} : arguments.at(0).as_object();
    auto target = injection.get_object("target"sv).value_or({});
    auto tab_id = target.get_integer<i64>("tabId"sv);
    auto view = tab_id.has_value() ? tab_view_with_id(extension, *tab_id) : Optional<ViewImplementation&> {};
    if (!view.has_value()) {
        complete(error(MUST(String::formatted("No tab with id: {}", tab_id.value_or(-1)))));
        return;
    }

    // The extension needs host permissions for each frame it injects into, as in Chromium, or activeTab access to the
    // tab for the frames of the origin it was granted for. A frame showing about:blank or about:srcdoc is its parent's
    // to script.
    auto access = extension_access_of(extension);
    auto may_access = [&](Web::Extensions::InjectionTarget const& target) {
        auto has_active_tab_grant = target.url_for_matching.has_value() && has_active_tab_access(extension.id, view->view_id(), *target.url_for_matching);
        return Web::Extensions::may_inject_programmatically(access, target, has_active_tab_grant);
    };
    HashMap<u64, bool> frame_access;
    // The document each frame shows, which access is decided for, and which alone the injection may then enter.
    HashMap<u64, Web::HTML::CrossProcessId> checked_documents;
    // NB: As in Chromium, the extension is told when it is kept out of another extension's page.
    HashTable<u64> frames_of_other_extensions;
    if (view->has_traversable()) {
        view->traversable().for_each_in_inclusive_subtree([&](CanonicalNavigable const& navigable) {
            auto target = injection_target_for(navigable);
            frame_access.set(frame_id_of(navigable), target.has_value() && may_access(*target));
            if (navigable.active_session_history_entry())
                checked_documents.set(frame_id_of(navigable), navigable.active_document().id());
            if (target.has_value() && target->url.scheme() == "chrome-extension"sv && target->url.serialized_host() != extension.id.bytes_as_string_view())
                frames_of_other_extensions.set(frame_id_of(navigable));
            return IterationDecision::Continue;
        });
    }
    auto no_access = [&](u64 frame_id) {
        if (frames_of_other_extensions.contains(frame_id))
            return complete(error("Cannot access a chrome-extension:// URL of different extension"_string));
        complete(error(MUST(String::formatted("Cannot access the contents of frame {} of tab {}. The extension's manifest must ask for permission to access its host.", frame_id, *tab_id))));
    };

    // The frames to inject into, all of which the extension may access.
    Vector<u64> targeted_frame_ids;
    if (auto frame_ids = target.get_array("frameIds"sv); frame_ids.has_value()) {
        for (auto const& frame_id : frame_ids->values()) {
            auto id = frame_id.get_integer<u64>();
            if (!id.has_value() || !frame_access.get(*id).value_or(false))
                return no_access(id.value_or(0));
            if (!targeted_frame_ids.contains_slow(*id))
                targeted_frame_ids.append(*id);
        }
    } else if (target.get_bool("allFrames"sv).value_or(false)) {
        // Frames the extension may not access are left out, but the tab's own document must be one it may.
        if (!frame_access.get(0).value_or(false))
            return no_access(0);
        for (auto const& [frame_id, has_access] : frame_access) {
            if (has_access)
                targeted_frame_ids.append(frame_id);
        }
    } else {
        if (!frame_access.get(0).value_or(false))
            return no_access(0);
        targeted_frame_ids.append(0);
    }

    auto files = injection.get_array("files"sv);
    JsonObject details;

    if (function == "executeScript"sv) {
        details.set("kind"sv, "script"sv);
        details.set("world"sv, injection.get_string("world"sv).value_or("ISOLATED"_string));

        JsonArray sources;
        if (files.has_value()) {
            for (auto const& file : files->values()) {
                if (!file.is_string())
                    continue;
                ErrorOr<String> source = Error::from_errno(ENOENT);
                if (auto path = Web::Extensions::ResourcePath::from_manifest_string(file.as_string()); path.has_value())
                    source = read_extension_text_resource(extension, *path);
                if (source.is_error()) {
                    complete(error(MUST(String::formatted("Could not load file: '{}'.", file.as_string()))));
                    return;
                }
                JsonObject entry;
                entry.set("path"sv, file.as_string());
                entry.set("source"sv, source.release_value());
                sources.must_append(move(entry));
            }
        } else if (auto func = injection.get_string("func"sv); func.has_value()) {
            // The runtime sends the source of the function, which runs with the arguments given.
            auto args = injection.get_array("args"sv).value_or({});
            JsonObject entry;
            entry.set("path"sv, "_injected_function.js"sv);
            entry.set("source"sv, MUST(String::formatted("({}).apply(null, {});", *func, args.serialized())));
            sources.must_append(move(entry));
        } else {
            complete(error("Exactly one of 'func' and 'files' must be specified"sv));
            return;
        }
        details.set("sources"sv, move(sources));
    } else {
        details.set("kind"sv, function == "insertCSS"sv ? "insert_css"sv : "remove_css"sv);

        StringBuilder css;
        if (auto code = injection.get_string("css"sv); code.has_value()) {
            css.append(*code);
        } else if (files.has_value()) {
            for (auto const& file : files->values()) {
                if (!file.is_string())
                    continue;
                ErrorOr<String> source = Error::from_errno(ENOENT);
                if (auto path = Web::Extensions::ResourcePath::from_manifest_string(file.as_string()); path.has_value())
                    source = read_extension_text_resource(extension, *path);
                if (source.is_error()) {
                    complete(error(MUST(String::formatted("Could not load file: '{}'.", file.as_string()))));
                    return;
                }
                css.append(source.value());
                css.append('\n');
            }
        } else {
            complete(error("Exactly one of 'css' and 'files' must be specified"sv));
            return;
        }
        details.set("css"sv, MUST(css.to_string()));
    }

    // Scripts injected into the isolated world are content scripts, which may then call the extension's APIs from the
    // documents they were injected into, which are those of the frames targeted that the extension may access.
    if (details.get_string("kind"sv) == "script"sv && details.get_string("world"sv) != "MAIN"sv && view->has_traversable()) {
        view->traversable().for_each_in_inclusive_subtree([&](CanonicalNavigable& navigable) {
            auto frame_id = frame_id_of(navigable);
            auto const& entry = navigable.active_session_history_entry();
            if (targeted_frame_ids.contains_slow(frame_id) && entry && entry->document_state->document)
                entry->document_state->document->note_extension_scripts_injected(extension.id);
            return IterationDecision::Continue;
        });
    }

    // NB: A frame the UI process knows no document of yet shows none the extension could have been allowed into.
    Vector<Web::Extensions::DocumentTarget> targets;
    for (auto frame_id : targeted_frame_ids) {
        if (auto document_id = checked_documents.get(frame_id); document_id.has_value())
            targets.append({ .frame_id = frame_id, .document_id = *document_id });
    }

    auto returns_results = function == "executeScript"sv;
    inject(*view, extension, targets, details, [complete = move(complete), returns_results](JsonArray results) mutable {
        complete(returns_results ? result(results) : undefined_result());
    });
}

void ExtensionHost::inject(ViewImplementation& view, LoadedExtension const& extension, Vector<Web::Extensions::DocumentTarget> const& targets, JsonObject const& details, Function<void(JsonArray)> on_complete)
{
    // A document is hosted by one page, but the documents of a tab may be hosted by several. Each page is sent only the
    // documents it hosts, each with its frame.
    struct PageInjection {
        NonnullRefPtr<WebContentPage> page;
        Vector<Web::Extensions::DocumentTarget> targets;
    };
    Vector<PageInjection> injections;
    if (view.has_traversable()) {
        view.traversable().for_each_in_inclusive_subtree([&](CanonicalNavigable const& navigable) {
            if (!navigable.active_session_history_entry())
                return IterationDecision::Continue;
            auto const& document = navigable.active_document();
            auto target = targets.find_if([&](auto const& target) { return target.frame_id == frame_id_of(navigable) && target.document_id == document.id(); });
            auto const& host = document.host();
            if (target == targets.end() || !host || !host->is_open())
                return IterationDecision::Continue;
            auto existing = injections.find_if([&](auto const& injection) { return injection.page.ptr() == host.ptr(); });
            if (existing == injections.end())
                injections.append({ .page = *host, .targets = { *target } });
            else
                existing->targets.append(*target);
            return IterationDecision::Continue;
        });
    }
    if (injections.is_empty()) {
        on_complete({});
        return;
    }

    struct State : RefCounted<State> {
        Function<void(JsonArray)> on_complete;
        JsonArray results;
        size_t remaining { 0 };
    };
    auto state = make_ref_counted<State>();
    state->on_complete = move(on_complete);
    state->remaining = injections.size();

    auto serialized_details = details.serialized();
    for (auto& injection : injections) {
        JsonArray frames;
        Vector<u64> frame_ids;
        for (auto const& target : injection.targets) {
            JsonObject frame;
            frame.set("frameId"sv, target.frame_id);
            frame.set("documentId"sv, Web::Extensions::serialize_document_id(target.document_id));
            frames.must_append(move(frame));
            frame_ids.append(target.frame_id);
        }
        JsonObject target;
        target.set("frames"sv, move(frames));

        // NB: did_finish_event() checked that the page answered only for frames it was sent.
        auto dispatch_id = send_to_page(injection.page, move(frame_ids), ReplyKind::InjectionResults, [state](Optional<String> results_json) {
            if (results_json.has_value()) {
                if (auto results = JsonParser::parse(*results_json); !results.is_error() && results.value().is_array())
                    results.value().as_array().for_each([&](auto const& result) { state->results.must_append(result); });
            }
            if (--state->remaining == 0) {
                // The top-level frame comes first, as in Chromium.
                auto frame_id_of_result = [](JsonValue const& result) { return result.as_object().get_u64("frameId"sv).value_or(0); };
                quick_sort(state->results.values(), [&](JsonValue const& a, JsonValue const& b) {
                    return frame_id_of_result(a) < frame_id_of_result(b);
                });
                state->on_complete(move(state->results));
            }
        });
        injection.page->async_inject_into_extension_frames(extension.id, target.serialized(), serialized_details, dispatch_id);
    }
}

bool ExtensionHost::dispatches_events() const
{
    return m_dispatches_events && !Application::the().extensions().is_empty();
}

// The events of the tabs, windows, webNavigation, history and sessions APIs go to the pages of extensions, not to their
// content scripts. The arguments of such an event as an extension may see them, or nothing if it may not see the event
// at all: the events of an API that needs a permission go only to extensions with it, and the tabs in them leave out
// what the extension may not see of them, as Chromium scrubs them. An event this doesn't know of goes to no extension,
// so that a new one can't tell of URLs by being left out here.
static Optional<JsonArray> event_arguments_for(LoadedExtension const& extension, StringView event, JsonArray const& arguments)
{
    if (auto permission = permission_needed_for(event); permission.has_value() && !extension_has_permission(extension, *permission))
        return {};

    // Events that name no URL, or that only extensions with the permission that shows URLs get.
    if (event.is_one_of("tabs.onActivated"sv, "tabs.onMoved"sv, "tabs.onRemoved"sv, "windows.onRemoved"sv, "windows.onFocusChanged"sv,
            "sessions.onChanged"sv, "webNavigation.onCommitted"sv, "webNavigation.onCompleted"sv, "webNavigation.onHistoryStateUpdated"sv,
            "webNavigation.onReferenceFragmentUpdated"sv, "history.onVisited"sv, "history.onVisitRemoved"sv))
        return arguments;

    // Events that carry tabs, or windows with their tabs.
    if (event.is_one_of("tabs.onCreated"sv, "windows.onCreated"sv) && arguments.size() == 1 && arguments.at(0).is_object()) {
        JsonArray scrubbed;
        scrubbed.must_append(tabs_as_seen_by(extension, arguments.at(0)));
        return scrubbed;
    }

    // An update to what the extension may not see of a tab, and nothing else, is not told of.
    if (event == "tabs.onUpdated"sv && arguments.size() == 3 && arguments.at(1).is_object() && arguments.at(2).is_object()) {
        auto tab = tab_as_seen_by(extension, arguments.at(2).as_object());
        auto change_info = arguments.at(1).as_object();
        if (!tab.has("url"sv)) {
            change_info.remove("url"sv);
            change_info.remove("title"sv);
            change_info.remove("favIconUrl"sv);
            if (change_info.size() == 0)
                return {};
        }
        JsonArray scrubbed;
        scrubbed.must_append(arguments.at(0));
        scrubbed.must_append(move(change_info));
        scrubbed.must_append(move(tab));
        return scrubbed;
    }

    dbgln("Extension events: {} is not known to tell of nothing an extension may not see, so no extension gets it", event);
    // NB: In tests, an event that was left out fails loudly.
    VERIFY(Application::web_content_options().is_test_mode == IsTestMode::No);
    return {};
}

void ExtensionHost::send_event_to_extension_pages(LoadedExtension const& extension, StringView event, JsonArray const& arguments)
{
    auto extension_arguments = event_arguments_for(extension, event, arguments);
    if (!extension_arguments.has_value())
        return;

    // NB: Which documents are the extension's pages is the UI process's to know, whatever URL a view shows.
    auto const* background_view = Application::the().extension_background_view(extension.id);
    auto query = RecipientQuery::pages({}, background_view ? background_view->view_id() : Optional<u64> {});
    dispatch_to(recipients(extension, query), extension.id, event, *extension_arguments, [](Optional<String>) { });
    dispatch_event_to_background_page(extension.id, event, *extension_arguments);
}

void ExtensionHost::broadcast_to_extension_pages(StringView event, JsonArray const& arguments)
{
    for (auto const& extension : Application::the().extensions())
        send_event_to_extension_pages(extension, event, arguments);
}

void ExtensionHost::broadcast_about_tab(IsPrivate is_private, StringView event, Function<Optional<JsonArray>(LoadedExtension const&)> const& arguments_for)
{
    for (auto const& extension : Application::the().extensions()) {
        if (!Application::the().extension_may_see_session(extension.id, is_private))
            continue;
        if (auto arguments = arguments_for(extension); arguments.has_value())
            send_event_to_extension_pages(extension, event, *arguments);
    }
}

static Function<Optional<JsonArray>(LoadedExtension const&)> the_same_for_every_extension(JsonArray arguments)
{
    return [arguments = move(arguments)](LoadedExtension const&) -> Optional<JsonArray> { return arguments; };
}

void ExtensionHost::tab_did_update(ViewImplementation& view, JsonObject change_info)
{
    // Each extension is told of the tab as it sees it, at its index among the tabs it may see.
    broadcast_about_tab(view.is_private(), "tabs.onUpdated"sv, [&](LoadedExtension const& extension) -> Optional<JsonArray> {
        auto tab = tab_object_with_id(extension, static_cast<i64>(view.view_id()));
        if (!tab.has_value())
            return {};
        JsonArray arguments;
        arguments.must_append(static_cast<i64>(view.view_id()));
        arguments.must_append(change_info);
        arguments.must_append(tab.release_value());
        return arguments;
    });
}

// https://developer.chrome.com/docs/extensions/reference/api/webNavigation#event-onCommitted
// A frame whose container went away takes its contexts with it, and their ends of ports.
void ExtensionHost::navigable_will_be_removed(CanonicalNavigable const& navigable)
{
    if (m_ports.is_empty())
        return;
    auto view = navigable.top_level_traversable().view();
    if (!view.has_value())
        return;
    auto view_id = view->view_id();
    auto frame_id = frame_id_of(navigable);
    close_ports_matching([&](Port const&, PortEnd const& end) {
        return end.view_id == view_id && end.frame_id == frame_id;
    });
}

void ExtensionHost::navigable_did_commit(CanonicalNavigable const& navigable)
{
    auto view = navigable.top_level_traversable().view();
    if (!view.has_value())
        return;

    // The contexts of the frame's old document are gone, and with them their ends of ports. A new top-level document
    // replaces every frame.
    if (!m_ports.is_empty()) {
        auto view_id = view->view_id();
        close_ports_matching([&](Port const&, PortEnd const& end) {
            return end.view_id == view_id && !port_end_is_current(end);
        });
    }

    if (!is_tab_view(*view))
        return;

    // As in Chromium, a tab navigating to another origin takes away the access activeTab gave to it.
    if (navigable.is_top_level_traversable()) {
        auto const& url = navigable.active_document_url();
        for (auto& [extension_id, grants] : m_active_tab_grants) {
            if (auto granted = grants.get(view->view_id()); granted.has_value() && !active_tab_grant_covers(*granted, url))
                grants.remove(view->view_id());
        }
    }

    if (!dispatches_events())
        return;
    auto tab_id = static_cast<i64>(view->view_id());

    if (navigable.is_top_level_traversable() && !m_announced_tabs.contains(view->view_id())) {
        m_announced_tabs.set(view->view_id(), view->is_private());
        broadcast_about_tab(view->is_private(), "tabs.onCreated"sv, [&](LoadedExtension const& extension) -> Optional<JsonArray> {
            auto tab = tab_object_with_id(extension, tab_id);
            if (!tab.has_value())
                return {};
            JsonArray arguments;
            arguments.must_append(tab.release_value());
            return arguments;
        });
    }

    auto details = frame_details_for(navigable);
    details.set("tabId"sv, tab_id);
    details.set("processId"sv, -1);
    details.set("timeStamp"sv, milliseconds_since_epoch());
    details.set("transitionType"sv, "link"sv);
    details.set("transitionQualifiers"sv, JsonArray {});
    JsonArray arguments;
    arguments.must_append(move(details));
    broadcast_about_tab(view->is_private(), "webNavigation.onCommitted"sv, the_same_for_every_extension(move(arguments)));

    if (navigable.is_top_level_traversable()) {
        JsonObject change_info;
        change_info.set("status"sv, "loading"sv);
        change_info.set("url"sv, navigable.active_document_url().serialize());
        tab_did_update(*view, move(change_info));
    }
}

// https://developer.chrome.com/docs/extensions/reference/api/webNavigation#event-onHistoryStateUpdated
// https://developer.chrome.com/docs/extensions/reference/api/webNavigation#event-onReferenceFragmentUpdated
void ExtensionHost::navigable_did_navigate_within_document(CanonicalNavigable const& navigable, URL::URL const& previous_url)
{
    if (!dispatches_events())
        return;
    auto view = navigable.top_level_traversable().view();
    if (!view.has_value() || !is_tab_view(*view))
        return;

    auto const& url = navigable.active_document_url();
    // FIXME: Chromium tells a fragment navigation from history.pushState(), even to a URL that differs only in its
    //        fragment. The canonical side is not told which navigation this was, so it goes by the URLs.
    auto only_fragment_changed = url.equals(previous_url, URL::ExcludeFragment::Yes);

    auto details = frame_details_for(navigable);
    details.set("tabId"sv, static_cast<i64>(view->view_id()));
    details.set("processId"sv, -1);
    details.set("timeStamp"sv, milliseconds_since_epoch());
    details.set("transitionType"sv, "link"sv);
    details.set("transitionQualifiers"sv, JsonArray {});
    JsonArray arguments;
    arguments.must_append(move(details));
    broadcast_about_tab(view->is_private(), only_fragment_changed ? "webNavigation.onReferenceFragmentUpdated"sv : "webNavigation.onHistoryStateUpdated"sv, the_same_for_every_extension(move(arguments)));

    if (navigable.is_top_level_traversable()) {
        JsonObject change_info;
        change_info.set("url"sv, url.serialize());
        tab_did_update(*view, move(change_info));
    }
}

// https://developer.chrome.com/docs/extensions/reference/api/tabs#event-onUpdated
void ExtensionHost::view_did_finish_load(ViewImplementation& view)
{
    if (m_dispatches_events && Application::the().is_extension_background_view(view)) {
        for (auto const& extension : Application::the().extensions()) {
            if (Application::the().extension_background_view(extension.id) == &view)
                background_page_did_load(extension);
        }
        return;
    }

    if (!dispatches_events() || !is_tab_view(view))
        return;

    if (view.has_traversable()) {
        auto details = frame_details_for(view.traversable());
        details.set("tabId"sv, static_cast<i64>(view.view_id()));
        details.set("processId"sv, -1);
        details.set("timeStamp"sv, milliseconds_since_epoch());
        JsonArray arguments;
        arguments.must_append(move(details));
        broadcast_about_tab(view.is_private(), "webNavigation.onCompleted"sv, the_same_for_every_extension(move(arguments)));
    }

    JsonObject change_info;
    change_info.set("status"sv, "complete"sv);
    tab_did_update(view, move(change_info));
}

void ExtensionHost::view_did_change_title(ViewImplementation& view)
{
    if (!dispatches_events() || !is_tab_view(view) || !m_announced_tabs.contains(view.view_id()))
        return;
    JsonObject change_info;
    change_info.set("title"sv, view.title().to_well_formed_utf8());
    tab_did_update(view, move(change_info));
}

void ExtensionHost::view_did_change_pinned(ViewImplementation& view)
{
    if (!dispatches_events() || !is_tab_view(view) || !m_announced_tabs.contains(view.view_id()))
        return;
    JsonObject change_info;
    change_info.set("pinned"sv, view.is_pinned());
    tab_did_update(view, move(change_info));
}

// https://developer.chrome.com/docs/extensions/reference/api/tabs#event-onMoved
void ExtensionHost::tab_order_did_change(ReadonlySpan<u64> previous_order, ReadonlySpan<u64> order)
{
    auto requested_moves = move(m_requested_tab_moves);
    if (!dispatches_events())
        return;

    // Only the tabs in both orders count: tabs that opened or closed in between aren't moves, and onCreated and
    // onRemoved tell of them.
    auto is_tab = [&](u64 view_id) {
        auto view = ViewImplementation::find_view_by_id(view_id);
        return view.has_value() && is_tab_view(*view);
    };
    auto extension_may_see_tab = [&](LoadedExtension const& extension, u64 view_id) {
        auto view = ViewImplementation::find_view_by_id(view_id);
        return view.has_value() && extension_may_see_view(extension, *view);
    };
    Vector<u64> before;
    for (auto view_id : previous_order) {
        if (order.contains_slow(view_id) && is_tab(view_id))
            before.append(view_id);
    }
    Vector<u64> after;
    for (auto view_id : order) {
        if (before.contains_slow(view_id))
            after.append(view_id);
    }
    if (before == after)
        return;

    // Each extension is told of the moves among the tabs it may see, by their indices among those.
    for (auto const& extension : Application::the().extensions()) {
        auto seen_before = before;
        seen_before.remove_all_matching([&](u64 view_id) { return !extension_may_see_tab(extension, view_id); });
        auto seen_after = after;
        seen_after.remove_all_matching([&](u64 view_id) { return !extension_may_see_tab(extension, view_id); });
        if (seen_before == seen_after)
            continue;
        for (auto const& tab_move : tab_moves_between(seen_before, seen_after, requested_moves)) {
            JsonObject move_info;
            move_info.set("windowId"sv, window_id);
            move_info.set("fromIndex"sv, static_cast<i64>(tab_move.from_index));
            move_info.set("toIndex"sv, static_cast<i64>(tab_move.to_index));
            JsonArray arguments;
            arguments.must_append(static_cast<i64>(tab_move.view_id));
            arguments.must_append(move(move_info));
            send_event_to_extension_pages(extension, "tabs.onMoved"sv, arguments);
        }
    }
}

// https://developer.chrome.com/docs/extensions/reference/api/tabs#event-onRemoved
void ExtensionHost::view_will_be_destroyed(u64 view_id)
{
    close_ports_matching([&](Port const&, PortEnd const& end) { return end.view_id == view_id; });
    m_actions->view_will_be_destroyed(view_id);
    m_context_menus->view_will_be_destroyed(view_id);
    for (auto& [extension_id, grants] : m_active_tab_grants)
        grants.remove(view_id);

    // A window windows.create opened closes with its view.
    auto tab_window_id = window_id_of(view_id);
    Optional<i64> closed_window_id;
    if (tab_window_id != window_id) {
        m_created_windows.remove(tab_window_id);
        closed_window_id = tab_window_id;
        // Whichever window gets focus next, extensions are told it has, as Chromium tells them when the focused
        // window closes.
        if (m_focused_window_id == tab_window_id)
            m_focused_window_id = window_id_none;
    }

    if (auto announced_session = m_announced_tabs.take(view_id); announced_session.has_value() && dispatches_events()) {
        JsonObject remove_info;
        remove_info.set("windowId"sv, tab_window_id);
        remove_info.set("isWindowClosing"sv, closed_window_id.has_value());
        JsonArray arguments;
        arguments.must_append(static_cast<i64>(view_id));
        arguments.must_append(move(remove_info));
        broadcast_about_tab(*announced_session, "tabs.onRemoved"sv, the_same_for_every_extension(move(arguments)));
    }

    // https://developer.chrome.com/docs/extensions/reference/api/windows#event-onRemoved
    if (closed_window_id.has_value() && dispatches_events()) {
        JsonArray arguments;
        arguments.must_append(*closed_window_id);
        broadcast_to_extension_pages("windows.onRemoved"sv, arguments);
    }
}

// https://developer.chrome.com/docs/extensions/reference/api/tabs#event-onActivated
void ExtensionHost::active_view_did_change(Optional<u64> view_id)
{
    if (m_active_view_id == view_id)
        return;
    m_active_view_id = view_id;

    if (!view_id.has_value())
        return;
    auto view = ViewImplementation::find_view_by_id(*view_id);
    if (!view.has_value() || !is_tab_view(*view))
        return;

    // NB: The window that had focus is remembered, rather than worked out from the view that was active before: that
    //     view may be in a window that has closed since, or be no tab at all (WebDriver switching to a background
    //     page), and either way the window that gets focus now would look like the one that had it.
    auto focused_window_id = window_id_of(*view_id);
    auto previous_window_id = exchange(m_focused_window_id, focused_window_id);
    if (!dispatches_events())
        return;

    // https://developer.chrome.com/docs/extensions/reference/api/windows#event-onFocusChanged
    // As in Chromium, an extension that may not see the tab is told that no window it knows has focus.
    if (focused_window_id != previous_window_id) {
        for (auto const& extension : Application::the().extensions()) {
            JsonArray arguments;
            arguments.must_append(extension_may_see_view(extension, *view) ? focused_window_id : -1);
            send_event_to_extension_pages(extension, "windows.onFocusChanged"sv, arguments);
        }
    }

    JsonObject active_info;
    active_info.set("tabId"sv, static_cast<i64>(*view_id));
    active_info.set("windowId"sv, window_id_of_view(*view));
    JsonArray arguments;
    arguments.must_append(move(active_info));
    broadcast_about_tab(view->is_private(), "tabs.onActivated"sv, the_same_for_every_extension(move(arguments)));
}

i64 ExtensionHost::window_id_of(u64 view_id) const
{
    for (auto const& [id, window] : m_created_windows) {
        if (window.view_id == view_id)
            return id;
    }
    return main_window_id;
}

i64 ExtensionHost::last_focused_window_id() const
{
    if (auto active_view = Application::the().active_web_view(); active_view.has_value())
        return window_id_of(active_view->view_id());
    return main_window_id;
}

Optional<ExtensionHost::CreatedWindow const&> ExtensionHost::created_window(i64 window_id) const
{
    return m_created_windows.get(window_id);
}

Vector<i64> ExtensionHost::window_ids() const
{
    Vector<i64> ids { main_window_id };
    for (auto const& [id, window] : m_created_windows)
        ids.append(id);
    quick_sort(ids);
    return ids;
}

// The window a context is in: a tab's own, or for a context without one (a background page, a popup), the window the
// user last used.
i64 ExtensionHost::current_window_id_for(WebContentPage& page) const
{
    if (is_tab_view(page.view()))
        return window_id_of(page.view().view_id());
    return last_focused_window_id();
}

// https://developer.chrome.com/docs/extensions/reference/api/windows
void ExtensionHost::windows_call(WebContentPage& page, LoadedExtension const& extension, StringView function, JsonArray const& arguments, Completion complete)
{
    auto argument = [&](size_t index) -> JsonValue {
        return index < arguments.size() ? arguments.at(index) : JsonValue {};
    };
    auto populate_in = [&](JsonValue const& options) {
        return options.is_object() && options.as_object().get_bool("populate"sv).value_or(false);
    };
    auto window_result = [&](i64 id, bool populate) {
        auto window = window_object(extension, id, populate);
        if (!window.has_value())
            return error(MUST(String::formatted("No window with id: {}.", id)));
        return result(tabs_as_seen_by(extension, window.release_value()));
    };

    if (function == "getCurrent"sv)
        return complete(window_result(current_window_id_for(page), populate_in(argument(0))));
    if (function == "getLastFocused"sv)
        return complete(window_result(last_focused_window_id(), populate_in(argument(0))));
    if (function == "get"sv) {
        auto id = argument(0).get_integer<i64>();
        if (!id.has_value())
            return complete(error("windows.get needs a window ID"sv));
        return complete(window_result(*id == -2 ? current_window_id_for(page) : *id, populate_in(argument(1))));
    }
    if (function == "getAll"sv) {
        auto options = argument(0);
        Optional<JsonArray const&> types;
        if (options.is_object())
            types = options.as_object().get_array("windowTypes"sv);
        JsonArray windows;
        for (auto id : window_ids()) {
            auto window = window_object(extension, id, populate_in(options));
            auto type = window->get_string("type"sv).value();
            // Like Chromium, only normal and popup windows are listed unless other types are asked for.
            if (types.has_value() && !any_of(types->values(), [&](auto const& wanted) { return wanted.is_string() && wanted.as_string() == type; }))
                continue;
            windows.must_append(tabs_as_seen_by(extension, window.release_value()));
        }
        return complete(result(windows));
    }

    // https://developer.chrome.com/docs/extensions/reference/api/windows#method-create
    if (function == "create"sv) {
        auto data = argument(0).is_object() ? argument(0).as_object() : JsonObject {};
        if (data.has("tabId"sv))
            return complete(error("Moving a tab to a new window is not supported yet"sv));

        // Every URL is checked before the window opens, so that one the extension may not open fails the whole call.
        Vector<ExtensionNavigation> navigations;
        if (auto url = data.get("url"sv); url.has_value() && !url->is_null()) {
            auto values = url->is_array() ? url->as_array().values() : Vector<JsonValue> { *url };
            for (auto const& value : values) {
                if (!value.is_string())
                    return complete(error(MUST(String::formatted("Invalid url: {}", value.serialized()))));
                auto navigation = extension_navigation(extension, value.as_string());
                if (navigation.is_error())
                    return complete(error(navigation.release_error()));
                navigations.append(navigation.release_value());
            }
        }

        auto type = data.get_string("type"sv).value_or("normal"_string);
        // A panel is a popup window in Chromium now.
        if (type == "panel"sv)
            type = "popup"_string;
        if (!type.is_one_of("normal"sv, "popup"sv))
            return complete(error(MUST(String::formatted("Windows of type {} are not supported", type))));

        Web::HTML::WebViewHints hints;
        hints.popup = type == "popup"sv;
        auto pixels = [&](StringView name) -> Optional<Web::DevicePixels> {
            if (auto value = data.get_integer<i64>(name); value.has_value())
                return Web::DevicePixels { static_cast<int>(*value) };
            return {};
        };
        hints.width = pixels("width"sv);
        hints.height = pixels("height"sv);
        hints.screen_x = pixels("left"sv);
        hints.screen_y = pixels("top"sv);

        auto source_view = tab_view_of_page(page);
        if (!source_view.has_value())
            source_view = active_tab_view(extension);
        auto const* source = source_view.has_value() ? &*source_view : nullptr;
        if (navigations.is_empty())
            navigations.append(MUST(extension_navigation(extension, "about:blank"sv)));
        for (auto const& navigation : navigations) {
            if (auto allowed = may_open_extension_navigation(extension, navigation.url(), source); allowed.is_error())
                return complete(error(allowed.release_error()));
        }
        auto view = Application::the().open_blank_new_window(hints, source);
        if (!view.has_value())
            return complete(error("Windows cannot be created here"sv));
        if (auto opened = open_extension_navigation(extension, *view, navigations.first()); opened.is_error()) {
            view->request_close();
            return complete(error(opened.release_error()));
        }

        // FIXME: Open every URL given, each in a tab of the window.
        auto id = m_next_window_id++;
        m_created_windows.set(id, { view->view_id(), type });

        auto window = window_object(extension, id, true).release_value();
        // As in Chromium, windows.onCreated tells of the window without its tabs.
        if (dispatches_events()) {
            broadcast_about_tab(view->is_private(), "windows.onCreated"sv, [&](LoadedExtension const& other_extension) -> Optional<JsonArray> {
                JsonArray created_arguments;
                created_arguments.must_append(window_object(other_extension, id, false).release_value());
                return created_arguments;
            });
        }
        return complete(result(tabs_as_seen_by(extension, move(window))));
    }

    // https://developer.chrome.com/docs/extensions/reference/api/windows#method-update
    if (function == "update"sv) {
        auto id = argument(0).get_integer<i64>().value_or(-1);
        if (id == -2)
            id = current_window_id_for(page);
        if (!window_object(extension, id, false).has_value())
            return complete(error(MUST(String::formatted("No window with id: {}.", id))));
        auto properties = argument(1).is_object() ? argument(1).as_object() : JsonObject {};
        if (properties.get_bool("focused"sv).value_or(false) || properties.get_bool("drawAttention"sv).value_or(false)) {
            if (auto created = created_window(id); created.has_value()) {
                if (auto view = ViewImplementation::find_view_by_id(created->view_id); view.has_value() && view->on_activate_tab)
                    view->on_activate_tab();
            }
        }
        // FIXME: Move, resize, minimize and maximize windows.
        return complete(window_result(id, false));
    }

    // https://developer.chrome.com/docs/extensions/reference/api/windows#method-remove
    if (function == "remove"sv) {
        auto id = argument(0).get_integer<i64>().value_or(-1);
        if (id == -2)
            id = current_window_id_for(page);
        auto created = created_window(id);
        if (!created.has_value()) {
            if (id == window_id)
                return complete(error("The main window can't be closed by an extension yet"sv));
            return complete(error(MUST(String::formatted("No window with id: {}.", id))));
        }
        if (auto view = ViewImplementation::find_view_by_id(created->view_id); view.has_value())
            view->request_close();
        return complete(undefined_result());
    }

    complete(error(MUST(String::formatted("chrome.windows.{} is not implemented yet", function))));
}

ExtensionHost::ExtensionHost()
    : m_actions(make<ExtensionActions>())
    , m_alarms(make<ExtensionAlarms>([this](String const& extension_id, JsonObject alarm) {
        JsonArray arguments;
        arguments.must_append(move(alarm));
        broadcast_event(extension_id, "alarms.onAlarm"sv, arguments);
    }))
    , m_idle(make<ExtensionIdle>([this](String const& extension_id, StringView state) {
        JsonArray arguments;
        arguments.must_append(state);
        broadcast_event(extension_id, "idle.onStateChanged"sv, arguments);
    }))
    , m_context_menus(make<ExtensionContextMenus>())
    , m_background_lifetimes(make<ExtensionBackgroundLifetimes>([this](String const& extension_id) {
        background_page_became_idle(extension_id);
    }))
{
    m_actions->on_change = [] {
        Application::the().extension_actions_changed();
    };
}
ExtensionHost::~ExtensionHost()
{
    // NB: The notifications outlive the host, and their handlers must not reach it once it is gone.
    for (auto const& extension_id : m_notifications.keys())
        NotificationManager::the().close_all_for_extension(extension_id);
}

HistoryStore* ExtensionHost::history_store()
{
    if (m_tried_opening_history)
        return m_history_store.ptr();
    m_tried_opening_history = true;

    if (Application::browser_options().disable_sql_database == DisableSQLDatabase::Yes)
        return nullptr;

    auto database = Database::Database::create(Application::profile().paths().data, "History"sv);
    if (database.is_error()) {
        warnln("Extensions: Unable to open the history database: {}", database.error());
        return nullptr;
    }
    auto store = HistoryStore::create(*database.value());
    if (store.is_error()) {
        warnln("Extensions: Unable to read the history: {}", store.error());
        return nullptr;
    }
    m_history_database = database.release_value();
    m_history_store = store.release_value();
    return m_history_store.ptr();
}

// Scales a bitmap down to fit in a square of the given size, keeping its aspect ratio, by averaging the pixels that
// each pixel of the result covers. A bitmap that fits already is left alone.
static ErrorOr<NonnullRefPtr<Gfx::Bitmap const>> fit_bitmap_in_square(Gfx::Bitmap const& bitmap, int size)
{
    auto width = bitmap.width();
    auto height = bitmap.height();
    if (width <= size && height <= size)
        return NonnullRefPtr<Gfx::Bitmap const> { bitmap };

    auto scale = static_cast<double>(size) / max(width, height);
    auto new_width = max(1, static_cast<int>(round(width * scale)));
    auto new_height = max(1, static_cast<int>(round(height * scale)));
    auto result = TRY(Gfx::Bitmap::create(Gfx::BitmapFormat::BGRA8888, Gfx::AlphaType::Unpremultiplied, { new_width, new_height }));

    for (int y = 0; y < new_height; ++y) {
        auto y0 = y * height / new_height;
        auto y1 = max(y0 + 1, (y + 1) * height / new_height);
        for (int x = 0; x < new_width; ++x) {
            auto x0 = x * width / new_width;
            auto x1 = max(x0 + 1, (x + 1) * width / new_width);

            // The colours are weighted by their alpha, so that transparent pixels don't darken the edges.
            u64 red = 0, green = 0, blue = 0, alpha = 0, count = 0;
            for (int source_y = y0; source_y < y1; ++source_y) {
                for (int source_x = x0; source_x < x1; ++source_x) {
                    auto color = bitmap.get_pixel(source_x, source_y);
                    red += color.red() * color.alpha();
                    green += color.green() * color.alpha();
                    blue += color.blue() * color.alpha();
                    alpha += color.alpha();
                    ++count;
                }
            }
            if (alpha == 0) {
                result->set_pixel(x, y, Gfx::Color::Transparent);
                continue;
            }
            result->set_pixel(x, y, Gfx::Color(red / alpha, green / alpha, blue / alpha, alpha / count));
        }
    }
    return NonnullRefPtr<Gfx::Bitmap const> { move(result) };
}

// The size a PNG gives in its header.
// https://www.w3.org/TR/png-3/#11IHDR
static Optional<Gfx::IntSize> png_dimensions(ReadonlyBytes png)
{
    static constexpr u8 signature[] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    if (png.size() < 24 || png.slice(0, 8) != ReadonlyBytes { signature, 8 } || png.slice(12, 4) != "IHDR"sv.bytes())
        return {};
    auto read_u32 = [&](size_t offset) {
        return static_cast<u32>(png[offset]) << 24 | static_cast<u32>(png[offset + 1]) << 16 | static_cast<u32>(png[offset + 2]) << 8 | png[offset + 3];
    };
    auto width = read_u32(16);
    auto height = read_u32(20);
    if (width > NumericLimits<i32>::max() || height > NumericLimits<i32>::max())
        return {};
    return Gfx::IntSize { static_cast<int>(width), static_cast<int>(height) };
}

Optional<ByteBuffer> ExtensionHost::favicon_png_for_page(LoadedExtension const& extension, URL::URL const& page_url, int size)
{
    RefPtr<Gfx::Bitmap const> favicon;
    for (auto& view : tab_views(extension)) {
        if (view.url() == page_url && view.favicon()) {
            favicon = view.favicon();
            break;
        }
    }

    if (!favicon) {
        auto* store = history_store();
        auto entry = store ? store->entry_for_url(page_url) : Optional<HistoryEntry> {};
        if (!entry.has_value() || !entry->favicon_png.has_value())
            return {};

        // FIXME: Scale down a larger favicon from the history too. Images are decoded in another process, so this
        //        would have to wait for it. Until then, only one that fits is given out.
        auto png_size = png_dimensions(entry->favicon_png->bytes());
        if (!png_size.has_value() || png_size->width() > size || png_size->height() > size)
            return {};
        return move(entry->favicon_png);
    }

    auto fitted = fit_bitmap_in_square(*favicon, size);
    if (fitted.is_error())
        return {};
    auto png = Gfx::PNGWriter::encode(*fitted.value());
    if (png.is_error())
        return {};
    return png.release_value();
}

// https://developer.chrome.com/docs/extensions/reference/api/history
// A closed tab or window that the UI reported, as a session of the sessions API sees it.
// https://developer.chrome.com/docs/extensions/reference/api/sessions#type-Session
static JsonObject session_for(LoadedExtension const& extension, JsonObject const& entry)
{
    auto session_id = MUST(String::formatted("{}", entry.get_integer<i64>("id"sv).value_or(0)));
    auto was_window = entry.get_bool("wasWindow"sv).value_or(false);

    // FIXME: The UI tells only of the page a closed window's active tab was on, so a window has that one tab.
    JsonObject tab;
    tab.set("index"sv, 0);
    tab.set("windowId"sv, -1);
    tab.set("highlighted"sv, false);
    tab.set("active"sv, was_window);
    tab.set("pinned"sv, false);
    tab.set("incognito"sv, false);
    tab.set("url"sv, entry.get_string("url"sv).value_or({}));
    tab.set("title"sv, entry.get_string("title"sv).value_or({}));
    if (!was_window)
        tab.set("sessionId"sv, session_id);
    tab = tab_as_seen_by(extension, move(tab));

    JsonObject session;
    session.set("lastModified"sv, entry.get_integer<i64>("closedAt"sv).value_or(0));
    if (!was_window) {
        session.set("tab"sv, move(tab));
        return session;
    }
    JsonArray tabs;
    tabs.must_append(move(tab));
    JsonObject window;
    window.set("id"sv, -1);
    window.set("sessionId"sv, session_id);
    window.set("focused"sv, false);
    window.set("incognito"sv, false);
    window.set("alwaysOnTop"sv, false);
    window.set("type"sv, "normal"sv);
    window.set("state"sv, "normal"sv);
    window.set("tabs"sv, move(tabs));
    session.set("window"sv, move(window));
    return session;
}

// https://developer.chrome.com/docs/extensions/reference/api/sessions
void ExtensionHost::sessions_call(LoadedExtension const& extension, StringView function, JsonArray const& arguments, Completion complete)
{
    auto entries = m_recently_closed.value_or({});
    auto argument = [&](size_t index) { return index < arguments.size() ? arguments.at(index) : JsonValue {}; };

    if (function == "getRecentlyClosed"sv) {
        auto filter = argument(0).is_object() ? argument(0).as_object() : JsonObject {};
        auto max_results = clamp(filter.get_integer<i64>("maxResults"sv).value_or(25), 0, 25);
        JsonArray sessions;
        for (size_t i = 0; i < entries.size() && sessions.size() < static_cast<size_t>(max_results); ++i) {
            if (entries.at(i).is_object())
                sessions.must_append(session_for(extension, entries.at(i).as_object()));
        }
        return complete(result(move(sessions)));
    }

    // Ladybird doesn't sync, so there are no other devices.
    if (function == "getDevices"sv)
        return complete(result(JsonArray {}));

    if (function == "restore"sv) {
        // Without an ID, the most recently closed tab or window comes back.
        Optional<JsonObject> entry;
        if (argument(0).is_null()) {
            if (!entries.is_empty() && entries.at(0).is_object())
                entry = entries.at(0).as_object();
        } else {
            auto session_id = argument(0).is_string() ? argument(0).as_string().to_number<i64>() : Optional<i64> {};
            for (size_t i = 0; session_id.has_value() && i < entries.size(); ++i) {
                if (entries.at(i).is_object() && entries.at(i).as_object().get_integer<i64>("id"sv) == session_id)
                    entry = entries.at(i).as_object();
            }
            if (!entry.has_value())
                return complete(error(MUST(String::formatted("Invalid session id: \"{}\"", argument(0).is_string() ? argument(0).as_string() : argument(0).serialized()))));
        }
        if (!entry.has_value())
            return complete(error("There are no recently closed tabs or windows"sv));

        Application::the().reopen_recently_closed_tab(entry->get_integer<i64>("id"sv));
        // FIXME: Resolve with the session as it came back, with the IDs of its new tabs.
        return complete(result(session_for(extension, *entry)));
    }

    complete(error(MUST(String::formatted("chrome.sessions.{} is not implemented yet", function))));
}

void ExtensionHost::recently_closed_did_change(StringView entries_json)
{
    auto entries = JsonValue::from_string(entries_json);
    if (entries.is_error() || !entries.value().is_array())
        return;
    auto is_first_report = !m_recently_closed.has_value();
    m_recently_closed = entries.value().as_array();

    // https://developer.chrome.com/docs/extensions/reference/api/sessions#event-onChanged
    if (!is_first_report && dispatches_events())
        broadcast_to_extension_pages("sessions.onChanged"sv, {});
}

// https://developer.chrome.com/docs/extensions/reference/api/history#type-HistoryItem
static JsonObject history_item(ExtensionHost::HistoryVisit const& visit)
{
    JsonObject item;
    item.set("id"sv, visit.url);
    item.set("url"sv, visit.url);
    item.set("title"sv, visit.title);
    item.set("lastVisitTime"sv, static_cast<double>(visit.last_visit_time_ms));
    item.set("visitCount"sv, visit.visit_count);
    item.set("typedCount"sv, visit.typed_count);
    return item;
}

// https://developer.chrome.com/docs/extensions/reference/api/history#event-onVisited
void ExtensionHost::history_visit_was_recorded(HistoryVisit const& visit)
{
    if (!dispatches_events())
        return;
    JsonArray arguments;
    arguments.must_append(history_item(visit));
    broadcast_to_extension_pages("history.onVisited"sv, arguments);
}

// https://developer.chrome.com/docs/extensions/reference/api/history#event-onVisitRemoved
void ExtensionHost::history_entries_were_removed(Optional<Vector<String>> const& urls)
{
    if (!dispatches_events())
        return;
    // Like Chromium, the URLs are left empty when the whole history was removed.
    JsonArray removed_urls;
    if (urls.has_value()) {
        for (auto const& url : *urls)
            removed_urls.must_append(url);
    }
    JsonObject removed;
    removed.set("allHistory"sv, !urls.has_value());
    removed.set("urls"sv, move(removed_urls));
    JsonArray arguments;
    arguments.must_append(move(removed));
    broadcast_to_extension_pages("history.onVisitRemoved"sv, arguments);
}

void ExtensionHost::history_call(StringView function, JsonArray const& arguments, Completion complete)
{
    if (function != "search"sv) {
        complete(error(MUST(String::formatted("chrome.history.{} is not implemented yet", function))));
        return;
    }

    auto query = arguments.is_empty() || !arguments.at(0).is_object() ? JsonObject {} : arguments.at(0).as_object();
    auto text = query.get_string("text"sv).value_or({});
    // Without a start time, Chromium searches the last 24 hours.
    auto start_time = query.get_double_with_precision_loss("startTime"sv).value_or(static_cast<double>(milliseconds_since_epoch()) - 24 * 60 * 60 * 1000);
    auto end_time = query.get_double_with_precision_loss("endTime"sv);
    auto max_results = query.get_integer<i64>("maxResults"sv).value_or(100);

    JsonArray items;
    auto* store = history_store();
    if (store && max_results > 0) {
        // The entries come most recent first, so those before the start time end the search.
        auto entries = store->list_entries(text, 0, end_time.has_value() ? 1000 : static_cast<size_t>(max_results));
        for (auto const& entry : entries) {
            auto visited = static_cast<double>(entry.last_visited_time.milliseconds_since_epoch());
            if (end_time.has_value() && visited > *end_time)
                continue;
            if (visited < start_time || items.size() >= static_cast<size_t>(max_results))
                break;
            items.must_append(history_item({
                .url = entry.url,
                .title = entry.title.value_or({}),
                .last_visit_time_ms = entry.last_visited_time.milliseconds_since_epoch(),
                .visit_count = entry.visit_count,
                .typed_count = entry.direct_visit_count,
            }));
        }
    }
    complete(result(items));
}

// The bookmarks that the UI keeps, as the nodes of the bookmarks API. Like Chromium, the root holds the bookmarks
// bar, which holds the bookmarks, and the other bookmarks, which are none.
static JsonObject bookmark_tree()
{
    auto path = LexicalPath::join(Application::profile().paths().config, "Bookmarks.json"sv).string();
    JsonArray items;
    if (auto saved = read_json_file(path); !saved.is_error()) {
        if (auto saved_items = saved.value().get_array("items"sv); saved_items.has_value())
            items = *saved_items;
    }

    Function<JsonObject(JsonObject const&, StringView, size_t)> node_for = [&](JsonObject const& item, StringView parent_id, size_t index) {
        JsonObject node;
        node.set("id"sv, item.get_string("id"sv).value_or({}));
        node.set("parentId"sv, parent_id);
        node.set("index"sv, static_cast<i64>(index));
        node.set("title"sv, item.get_string("title"sv).value_or({}));
        if (auto date_added = item.get_integer<i64>("dateAdded"sv); date_added.has_value())
            node.set("dateAdded"sv, *date_added);
        if (item.get_string("type"sv).value_or({}) == "folder"sv) {
            JsonArray children;
            auto id = item.get_string("id"sv).value_or({});
            if (auto item_children = item.get_array("children"sv); item_children.has_value()) {
                for (size_t i = 0; i < item_children->size(); ++i) {
                    if (item_children->at(i).is_object())
                        children.must_append(node_for(item_children->at(i).as_object(), id, i));
                }
            }
            node.set("children"sv, move(children));
        } else {
            node.set("url"sv, item.get_string("url"sv).value_or({}));
        }
        return node;
    };

    auto folder = [](StringView id, StringView title, size_t index, JsonArray children) {
        JsonObject node;
        node.set("id"sv, id);
        node.set("parentId"sv, "0"sv);
        node.set("index"sv, static_cast<i64>(index));
        node.set("title"sv, title);
        node.set("children"sv, move(children));
        return node;
    };

    JsonArray bar_children;
    for (size_t i = 0; i < items.size(); ++i) {
        if (items.at(i).is_object())
            bar_children.must_append(node_for(items.at(i).as_object(), "1"sv, i));
    }

    JsonArray root_children;
    root_children.must_append(folder("1"sv, "Bookmarks bar"sv, 0, move(bar_children)));
    root_children.must_append(folder("2"sv, "Other bookmarks"sv, 1, {}));

    JsonObject root;
    root.set("id"sv, "0"sv);
    root.set("title"sv, ""sv);
    root.set("children"sv, move(root_children));
    return root;
}

static void for_each_bookmark_node(JsonObject const& node, Function<void(JsonObject const&)> const& callback)
{
    callback(node);
    if (auto children = node.get_array("children"sv); children.has_value()) {
        children->for_each([&](auto const& child) {
            if (child.is_object())
                for_each_bookmark_node(child.as_object(), callback);
        });
    }
}

static JsonObject without_children(JsonObject node)
{
    node.remove("children"sv);
    return node;
}

// https://developer.chrome.com/docs/extensions/reference/api/bookmarks
void ExtensionHost::bookmarks_call(StringView function, JsonArray const& arguments, Completion complete)
{
    auto argument = arguments.is_empty() ? JsonValue {} : arguments.at(0);
    auto tree = bookmark_tree();

    if (function == "getTree"sv) {
        JsonArray roots;
        roots.must_append(move(tree));
        return complete(result(roots));
    }

    auto ids_of = [&](JsonValue const& value) {
        Vector<String> ids;
        if (value.is_string())
            ids.append(value.as_string());
        else if (value.is_array())
            value.as_array().for_each([&](auto const& id) { if (id.is_string()) ids.append(id.as_string()); });
        return ids;
    };

    if (function == "get"sv || function == "getChildren"sv || function == "getSubTree"sv) {
        auto ids = ids_of(argument);
        JsonArray nodes;
        for_each_bookmark_node(tree, [&](JsonObject const& node) {
            auto id = node.get_string("id"sv).value_or({});
            if (!ids.contains_slow(id))
                return;
            if (function == "getChildren"sv) {
                if (auto children = node.get_array("children"sv); children.has_value())
                    children->for_each([&](auto const& child) { nodes.must_append(without_children(child.as_object())); });
            } else {
                nodes.must_append(function == "get"sv ? without_children(node) : node);
            }
        });
        if (nodes.is_empty() && function != "getChildren"sv)
            return complete(error("Can't find bookmark for id."sv));
        return complete(result(nodes));
    }

    if (function == "search"sv || function == "getRecent"sv) {
        // A search matches bookmarks whose URL or title has every word of the query.
        Vector<String> words;
        Optional<String> url;
        Optional<String> title;
        if (argument.is_string()) {
            for (auto word : argument.as_string().bytes_as_string_view().split_view(' '))
                words.append(MUST(String::from_utf8(word)));
        } else if (argument.is_object()) {
            if (auto query = argument.as_object().get_string("query"sv); query.has_value()) {
                for (auto word : query->bytes_as_string_view().split_view(' '))
                    words.append(MUST(String::from_utf8(word)));
            }
            if (auto value = argument.as_object().get_string("url"sv); value.has_value())
                url = *value;
            if (auto value = argument.as_object().get_string("title"sv); value.has_value())
                title = *value;
        }

        Vector<JsonObject> bookmarks;
        for_each_bookmark_node(tree, [&](JsonObject const& node) {
            auto node_url = node.get_string("url"sv);
            if (!node_url.has_value())
                return;
            auto node_title = node.get_string("title"sv).value_or({});
            if (url.has_value() && *url != *node_url)
                return;
            if (title.has_value() && *title != node_title)
                return;
            for (auto const& word : words) {
                if (!node_url->contains(word, CaseSensitivity::CaseInsensitive) && !node_title.contains(word, CaseSensitivity::CaseInsensitive))
                    return;
            }
            bookmarks.append(node);
        });

        if (function == "getRecent"sv) {
            quick_sort(bookmarks, [](auto const& a, auto const& b) {
                return a.get_double_with_precision_loss("dateAdded"sv).value_or(0) > b.get_double_with_precision_loss("dateAdded"sv).value_or(0);
            });
            auto count = argument.get_integer<i64>().value_or(0);
            if (count >= 0 && bookmarks.size() > static_cast<size_t>(count))
                bookmarks.shrink(static_cast<size_t>(count));
        }

        JsonArray nodes;
        for (auto& bookmark : bookmarks)
            nodes.must_append(move(bookmark));
        return complete(result(nodes));
    }

    // FIXME: Change bookmarks, which the UI keeps, through the UI.
    complete(error(MUST(String::formatted("chrome.bookmarks.{} is not implemented yet", function))));
}

void ExtensionHost::extension_did_unload(String const& extension_id)
{
    // NB: Storage is saved as it changes, so nothing is lost by dropping it.
    m_storage.remove(extension_id);
    m_session_storage_open_to_content_scripts.remove(extension_id);
    // An extension loaded again under the ID has injected nothing yet.
    ViewImplementation::for_each_view([&](ViewImplementation& view) {
        if (view.has_traversable()) {
            view.traversable().for_each_in_inclusive_subtree([&](CanonicalNavigable& navigable) {
                if (auto const& entry = navigable.active_session_history_entry(); entry && entry->document_state->document)
                    entry->document_state->document->forget_extension_scripts_injected(extension_id);
                return IterationDecision::Continue;
            });
        }
        return IterationDecision::Continue;
    });
    m_loaded_background_pages.remove(extension_id);
    m_started_background_pages.remove(extension_id);
    m_background_lifetimes->extension_did_unload(extension_id);
    m_active_tab_grants.remove(extension_id);
    // NB: The prompt of a permissions.request may still be open, which answers nothing now; an extension loaded again
    //     may ask again.
    m_pending_permission_prompts.remove(extension_id);
    // Its content scripts' ends of ports are told that the extension's ends went.
    close_ports_matching([&](Port const& port, PortEnd const& end) {
        return port.extension_id == extension_id && end.type == Caller::ExtensionPage;
    });

    // The calls that waited for its background page fail now that it is gone.
    for (auto& send : m_waiting_for_background_page.take(extension_id).value_or({}))
        send();

    m_actions->forget(extension_id);
    m_alarms->extension_did_unload(extension_id);
    m_idle->extension_did_unload(extension_id);
    m_context_menus->extension_did_unload(extension_id);

    // Like Chromium, which takes an extension's notifications down with it.
    if (m_notifications.remove(extension_id))
        NotificationManager::the().close_all_for_extension(extension_id);
}

String ExtensionHost::serialized_actions()
{
    Vector<String> allowed_in_private_ids;
    for (auto const& extension : Application::the().extensions()) {
        if (Application::the().is_extension_allowed_in_private(extension.id))
            allowed_in_private_ids.append(extension.id);
    }
    return m_actions->serialized(Application::the().extensions(), Application::the().pinned_extension_ids(), allowed_in_private_ids);
}

static Optional<URL::URL> action_popup_url(LoadedExtension const& extension, StringView popup)
{
    return URL::Parser::basic_parse(MUST(String::formatted("chrome-extension://{}/{}", extension.id, popup.trim("/"sv, TrimMode::Left))));
}

// https://developer.chrome.com/docs/extensions/reference/api/action#method-openPopup
ExtensionHost::CallResult ExtensionHost::open_action_popup(LoadedExtension const& extension, JsonValue const& options)
{
    if (!action_of(extension).has_value())
        return error("The extension has no action"sv);

    // There is a single window, whose ID is 1.
    if (options.is_object()) {
        if (auto window_id = options.as_object().get("windowId"sv); window_id.has_value() && !window_id->is_null()) {
            auto id = window_id->get_double_with_precision_loss();
            if (!id.has_value() || (*id != 1 && *id != -2))
                return error(MUST(String::formatted("No window with id: {}.", window_id->serialized())));
        }
    }

    auto view = active_tab_view(extension);
    if (!view.has_value())
        return error("Could not find an active browser window."sv);

    auto click = m_actions->click(extension, view->view_id());
    if (!click.popup.has_value())
        return error("Extension does not have a popup on the active tab."sv);
    auto url = action_popup_url(extension, *click.popup);
    if (!url.has_value())
        return error("Extension does not have a popup on the active tab."sv);

    // NB: Unlike Chromium, the promise settles before the popup has opened, as the UI does not say when it has.
    Application::the().show_extension_popup(extension.id, view->view_id(), *url);
    return undefined_result();
}

void ExtensionHost::action_clicked(String const& extension_id, u64 view_id)
{
    auto const* extension = Application::the().extension_with_id(extension_id);
    if (!extension || !action_of(*extension).has_value())
        return;
    auto views = tab_views(*extension);
    Optional<size_t> index;
    for (size_t i = 0; i < views.size(); ++i) {
        if (views[i].view_id() == view_id)
            index = i;
    }
    if (!index.has_value())
        return;

    auto click = m_actions->click(*extension, view_id);
    if (!click.enabled)
        return;

    // Clicking the button invokes the extension on the tab, whether it opens a popup or not.
    grant_active_tab(*extension, views[*index]);

    if (click.popup.has_value()) {
        auto url = action_popup_url(*extension, *click.popup);
        if (url.has_value())
            Application::the().show_extension_popup(extension->id, view_id, *url);
        return;
    }

    if (!dispatches_events())
        return;
    JsonArray arguments;
    arguments.must_append(tabs_as_seen_by(*extension, tab_object_for(*extension, views[*index], *index)));
    broadcast_event(extension->id, "action.onClicked"sv, arguments);
}

// What the platform shows of an extension's notification. It has no buttons or images, so a list's items, a progress
// bar's value and the context message are shown as lines of text.
// https://developer.chrome.com/docs/extensions/reference/api/notifications#type-NotificationOptions
static Web::NotificationsAPI::NotificationData notification_data_for(JsonObject const& options)
{
    StringBuilder body;
    auto add_line = [&](StringView line) {
        if (line.is_empty())
            return;
        if (!body.is_empty())
            body.append('\n');
        body.append(line);
    };
    add_line(options.get_string("message"sv).value_or({}));
    if (auto items = options.get_array("items"sv); items.has_value()) {
        items->for_each([&](JsonValue const& item) {
            if (!item.is_object())
                return;
            add_line(MUST(String::formatted("{}: {}", item.as_object().get_string("title"sv).value_or({}), item.as_object().get_string("message"sv).value_or({}))));
        });
    }
    if (options.get_string("type"sv) == "progress"sv) {
        if (auto progress = options.get_integer<i64>("progress"sv); progress.has_value())
            add_line(MUST(String::formatted("{}%", clamp(*progress, 0, 100))));
    }
    add_line(options.get_string("contextMessage"sv).value_or({}));

    Web::NotificationsAPI::NotificationData data;
    data.title = Utf16String::from_utf8(options.get_string("title"sv).value_or({}));
    data.body = Utf16String::from_utf8(body.string_view());
    data.require_interaction = options.get_bool("requireInteraction"sv).value_or(false);
    if (auto silent = options.get_bool("silent"sv); silent.has_value())
        data.silent = *silent;
    return data;
}

void ExtensionHost::show_notification(LoadedExtension const& extension, String const& notification_id, JsonObject options, Optional<u64> replaces)
{
    using Event = NotificationManager::ExtensionNotificationEvent;
    auto data = notification_data_for(options);

    // NB: The platform may answer before the notification manager returns, such as when it can't show notifications,
    //     so the notification is known by then.
    m_notifications.ensure(extension.id).set(notification_id, { 0, move(options) });
    auto id = NotificationManager::the().show_for_extension(extension.id, extension.name, move(data), replaces,
        [this, extension_id = extension.id, notification_id](Event event) {
            auto notifications = m_notifications.get(extension_id);
            if (!notifications.has_value() || !notifications->contains(notification_id))
                return;

            JsonArray arguments;
            arguments.must_append(notification_id);
            if (event == Event::Clicked) {
                if (dispatches_events())
                    broadcast_event(extension_id, "notifications.onClicked"sv, arguments);
                return;
            }

            notifications->remove(notification_id);
            // Like Chromium, which tells of no notification it couldn't show.
            if (event == Event::Failed || !dispatches_events())
                return;
            arguments.must_append(event == Event::ClosedByUser);
            broadcast_event(extension_id, "notifications.onClosed"sv, arguments);
        });

    if (auto notifications = m_notifications.get(extension.id); notifications.has_value()) {
        if (auto notification = notifications->get(notification_id); notification.has_value())
            notification->id = id;
    }
}

// https://developer.chrome.com/docs/extensions/reference/api/notifications
ExtensionHost::CallResult ExtensionHost::notifications_call(LoadedExtension const& extension, StringView function, JsonArray const& arguments)
{
    auto argument = [&](size_t index) -> JsonValue {
        return index < arguments.size() ? arguments.at(index) : JsonValue {};
    };
    auto existing = [&](String const& notification_id) -> Optional<ExtensionNotification&> {
        auto notifications = m_notifications.get(extension.id);
        if (!notifications.has_value())
            return {};
        return notifications->get(notification_id);
    };

    if (function == "create"sv) {
        // The notification's ID may come first, and one is made up when it doesn't or is empty.
        String notification_id;
        JsonValue options_value = argument(0);
        if (argument(0).is_string() || argument(0).is_null()) {
            if (argument(0).is_string())
                notification_id = argument(0).as_string();
            options_value = argument(1);
        }
        if (!options_value.is_object())
            return error("notifications.create needs options"sv);
        auto const& options = options_value.as_object();
        // Like Chromium, which also asks for an icon, though one isn't shown here.
        if (!options.has_string("type"sv) || !options.has_string("title"sv) || !options.has_string("message"sv))
            return error("Some of the required properties are missing: type, iconUrl, title and message."sv);
        if (notification_id.is_empty())
            notification_id = MUST(String::formatted("{:016x}{:016x}", get_random<u64>(), get_random<u64>()));

        // A notification with the same ID takes the place of the one before.
        Optional<u64> replaces;
        if (auto notification = existing(notification_id); notification.has_value())
            replaces = notification->id;
        show_notification(extension, notification_id, options, replaces);
        return result(notification_id);
    }

    if (function == "update"sv) {
        if (!argument(0).is_string() || !argument(1).is_object())
            return error("notifications.update needs an ID and options"sv);
        auto notification_id = argument(0).as_string();
        auto notification = existing(notification_id);
        if (!notification.has_value())
            return result(false);
        auto options = notification->options;
        argument(1).as_object().for_each_member([&](String const& key, JsonValue const& value) { options.set(key, value); });
        show_notification(extension, notification_id, move(options), notification->id);
        return result(true);
    }

    if (function == "clear"sv) {
        if (!argument(0).is_string())
            return error("notifications.clear needs an ID"sv);
        auto notification = existing(argument(0).as_string());
        if (!notification.has_value())
            return result(false);
        // Like Chromium, which doesn't tell the extension of a notification it cleared itself.
        auto id = notification->id;
        m_notifications.get(extension.id)->remove(argument(0).as_string());
        NotificationManager::the().close_for_extension(id);
        return result(true);
    }

    if (function == "getAll"sv) {
        JsonObject all;
        if (auto notifications = m_notifications.get(extension.id); notifications.has_value()) {
            for (auto const& notification_id : notifications->keys())
                all.set(notification_id, true);
        }
        return result(all);
    }

    if (function == "getPermissionLevel"sv)
        return result("granted"sv);

    return error(MUST(String::formatted("chrome.notifications.{} is not implemented yet", function)));
}

// https://developer.chrome.com/docs/extensions/reference/api/commands#method-getAll
ExtensionHost::CallResult ExtensionHost::commands_get_all(LoadedExtension const& extension)
{
    auto platform = current_shortcut_platform();
    auto assigned = Application::the().assigned_extension_shortcuts();

    JsonArray commands;
    for (auto const& command : commands_of(extension, platform)) {
        JsonObject object;
        object.set("name"sv, command.name);
        object.set("description"sv, command.description);
        String shortcut;
        for (auto const& assignment : assigned) {
            if (assignment.extension_id == extension.id && assignment.command == command.name)
                shortcut = display_shortcut_text(assignment.shortcut, platform);
        }
        object.set("shortcut"sv, move(shortcut));
        commands.must_append(move(object));
    }
    return result(commands);
}

bool ExtensionHost::handle_key_event_for_commands(ViewImplementation& view, Web::KeyEvent const& event)
{
    using Web::UIEvents::KeyModifier;

    // Every shortcut holds Ctrl, Alt or Command, so other keys go straight to the page.
    if (event.type != Web::KeyEvent::Type::KeyDown || (event.modifiers & (KeyModifier::Mod_Ctrl | KeyModifier::Mod_Alt | KeyModifier::Mod_Super)) == 0)
        return false;
    if (Application::the().extensions().is_empty())
        return false;

    // NB: about:extensions takes the keys the user presses to choose a shortcut, including those in use.
    if (view.url().scheme() == "about"sv && view.url().serialize_path() == "extensions"sv)
        return false;

    ExtensionShortcut pressed { event.key, event.modifiers & (KeyModifier::Mod_Ctrl | KeyModifier::Mod_Alt | KeyModifier::Mod_Shift | KeyModifier::Mod_Super) };
    for (auto const& assignment : Application::the().assigned_extension_shortcuts()) {
        if (assignment.shortcut != pressed)
            continue;

        auto const* extension = Application::the().extension_with_id(assignment.extension_id);
        if (!extension)
            return false;
        auto views = tab_views(*extension);
        Optional<size_t> index;
        for (size_t i = 0; i < views.size(); ++i) {
            if (&views[i] == &view)
                index = i;
        }
        // Only tabs the extension may see run its commands; the key goes on to a popup, another view, or a tab of
        // private browsing the extension wasn't allowed in.
        if (!index.has_value())
            return false;

        // A held key runs its command once.
        if (!event.repeat)
            run_command(*extension, assignment.command, views[*index], *index);
        return true;
    }
    return false;
}

// https://developer.chrome.com/docs/extensions/reference/api/contextMenus
Vector<ExtensionContextMenuItem> ExtensionHost::context_menu_items_for(ViewImplementation& view, ContextMenuRequest const& request)
{
    Vector<ExtensionContextMenuItem> items;
    if (Application::the().extensions().is_empty())
        return items;
    // Like Chromium, which leaves them off the menus of its own pages, and those of extensions other than their own.
    if (view.url().scheme() == "about"sv)
        return items;

    ExtensionContextMenus::Target target;
    target.page_url = view.url();
    target.editable = request.is_editable;
    if (request.selected_text.has_value() && !request.selected_text->is_empty())
        target.selection_text = request.selected_text;
    if (request.link_navigation.has_value())
        target.link_url = request.link_navigation->url;
    switch (request.kind) {
    case ContextMenuKind::Image:
        target.media_type = "image"sv;
        if (request.navigation.has_value())
            target.src_url = request.navigation->url;
        break;
    case ContextMenuKind::Media:
        if (request.media.has_value()) {
            target.media_type = request.media->is_video ? "video"sv : "audio"sv;
            target.src_url = request.media->media_url;
        }
        break;
    case ContextMenuKind::Page:
    case ContextMenuKind::Link:
        break;
    }

    for (auto const& extension : Application::the().extensions()) {
        if (!extension_has_permission(extension, "contextMenus"sv))
            continue;
        if (view.url().scheme() == "chrome-extension"sv && view.url().serialized_host() != extension.id)
            continue;
        // Nor on the menus of private tabs, unless the user allowed the extension there.
        if (!extension_may_see_view(extension, view))
            continue;
        items.extend(m_context_menus->items_for(extension.id, extension.name, target));
    }
    m_context_menus->set_target_for_view(view.view_id(), move(target));
    return items;
}

// https://developer.chrome.com/docs/extensions/reference/api/contextMenus#event-onClicked
void ExtensionHost::context_menu_item_clicked(u64 view_id, String const& extension_id, String const& item_id)
{
    auto const* extension = Application::the().extension_with_id(extension_id);
    auto target = m_context_menus->target_for_view(view_id);
    if (!extension || !target.has_value())
        return;
    auto info = m_context_menus->click(extension_id, item_id, *target);
    if (!info.has_value())
        return;

    auto views = tab_views(*extension);
    Optional<size_t> index;
    for (size_t i = 0; i < views.size(); ++i) {
        if (views[i].view_id() == view_id)
            index = i;
    }

    JsonArray arguments;
    arguments.must_append(info.release_value());
    // Like a click on the toolbar button, a click on an item in a tab gives the extension the tab.
    // https://developer.chrome.com/docs/extensions/develop/concepts/activeTab#invoking-activeTab
    if (index.has_value()) {
        grant_active_tab(*extension, views[*index]);
        arguments.must_append(tabs_as_seen_by(*extension, tab_object_for(*extension, views[*index], *index)));
    }
    if (dispatches_events())
        broadcast_event(extension_id, "contextMenus.onClicked"sv, arguments);
}

void ExtensionHost::run_command(LoadedExtension const& extension, StringView command, ViewImplementation& view, size_t tab_index)
{
    // The command that clicks the toolbar button does what a click does, popup and all.
    if (is_execute_action_command(command)) {
        action_clicked(extension.id, view.view_id());
        return;
    }

    // Like a click on the toolbar button, a command the user ran on a tab gives the extension the tab.
    // https://developer.chrome.com/docs/extensions/develop/concepts/activeTab#invoking-activeTab
    grant_active_tab(extension, view);
    if (!dispatches_events())
        return;
    JsonArray arguments;
    arguments.must_append(MUST(String::from_utf8(command)));
    arguments.must_append(tabs_as_seen_by(extension, tab_object_for(extension, view, tab_index)));
    broadcast_event(extension.id, "commands.onCommand"sv, arguments);
}

static Vector<String> strings_in(JsonObject const& object, StringView key)
{
    Vector<String> strings;
    if (auto array = object.get_array(key); array.has_value())
        array->for_each([&](auto const& value) { if (value.is_string()) strings.append(value.as_string()); });
    return strings;
}

static JsonObject permissions_as_json(Vector<String> const& permissions, Vector<String> const& origins)
{
    JsonArray permissions_json;
    for (auto const& permission : permissions)
        permissions_json.must_append(permission);
    JsonArray origins_json;
    for (auto const& origin : origins)
        origins_json.must_append(origin);
    JsonObject object;
    object.set("permissions"sv, move(permissions_json));
    object.set("origins"sv, move(origins_json));
    return object;
}

void ExtensionHost::permissions_call(WebContentPage& page, LoadedExtension const& extension, Context const& context, StringView function, JsonArray const& arguments, Completion complete)
{
    auto wanted = !arguments.is_empty() && arguments.at(0).is_object() ? arguments.at(0).as_object() : JsonObject {};
    auto wanted_permissions = strings_in(wanted, "permissions"sv);
    auto wanted_origins = strings_in(wanted, "origins"sv);

    auto required = required_permissions_of(extension);
    auto optional = optional_permissions_of(extension);

    auto holds_permission = [&](StringView permission) { return extension_has_permission(extension, permission); };
    auto holds_origin = [&](StringView origin) {
        return any_of(required.origins, [&](auto const& held) { return match_pattern_covers(held, origin); })
            || any_of(extension.granted_origins, [&](auto const& held) { return match_pattern_covers(held, origin); });
    };

    if (function == "getAll"sv) {
        auto permissions = required.permissions;
        for (auto const& permission : extension.granted_permissions) {
            if (!permissions.contains_slow(permission))
                permissions.append(permission);
        }
        // NB: Only patterns that name hosts are host permissions; the extension holds none of the others.
        auto is_host_permission = [](StringView origin) { return !Web::Extensions::MatchPattern::parse(origin, Web::Extensions::MatchPatternKind::HostPermission).is_error(); };
        Vector<String> origins;
        for (auto const& origin : required.origins) {
            if (is_host_permission(origin) && !origins.contains_slow(origin))
                origins.append(origin);
        }
        for (auto const& origin : extension.granted_origins) {
            if (is_host_permission(origin) && !origins.contains_slow(origin))
                origins.append(origin);
        }
        return complete(result(permissions_as_json(permissions, origins)));
    }

    if (function == "contains"sv)
        return complete(result(all_of(wanted_permissions, holds_permission) && all_of(wanted_origins, holds_origin)));

    if (function == "request"sv) {
        // An extension may ask only for what its manifest names, as Chromium checks.
        for (auto const& permission : wanted_permissions) {
            if (!required.permissions.contains_slow(permission) && !optional.permissions.contains_slow(permission))
                return complete(error(MUST(String::formatted("Only permissions specified in the manifest may be requested. \"{}\" is not.", permission))));
        }
        for (auto const& origin : wanted_origins) {
            // NB: Before anything is asked of the user, as in Chromium. A host permission names no extension's pages.
            if (Web::Extensions::MatchPattern::parse(origin, Web::Extensions::MatchPatternKind::HostPermission).is_error())
                return complete(error(MUST(String::formatted("Invalid value for origin pattern {}", origin))));
            auto covers = [&](auto const& declared) { return match_pattern_covers(declared, origin); };
            if (!any_of(required.origins, covers) && !any_of(optional.origins, covers))
                return complete(error(MUST(String::formatted("Only permissions specified in the manifest may be requested. \"{}\" is not.", origin))));
        }

        // Like Chromium, the extension may ask only when the user did something that led to it, even for what it holds.
        // NB: The UI process decides by input it delivered to the calling document itself, which a renderer can't claim.
        if (!context.document_id.has_value() || !page.consume_user_gesture_for_privileged_action(*context.document_id))
            return complete(error("This function must be called during a user gesture"_string));

        Vector<String> new_permissions;
        for (auto const& permission : wanted_permissions) {
            if (!holds_permission(permission) && !new_permissions.contains_slow(permission))
                new_permissions.append(permission);
        }
        Vector<String> new_origins;
        for (auto const& origin : wanted_origins) {
            if (!holds_origin(origin) && !new_origins.contains_slow(origin))
                new_origins.append(origin);
        }
        if (new_permissions.is_empty() && new_origins.is_empty())
            return complete(result(true));

        if (m_pending_permission_prompts.contains(extension.id))
            return complete(error("A permission request is already pending"_string));
        auto prompt = ++m_next_permission_prompt;
        m_pending_permission_prompts.set(extension.id, prompt);

        auto descriptions = describe_extension_permissions({ .permissions = new_permissions, .origins = new_origins });

        // NB: The extension may be turned off or removed while the user decides, so it is looked up again.
        Application::the().confirm_extension_permissions(extension_display_text(extension.name, maximum_extension_name_length, extension.id), descriptions)->when_resolved([this, extension_id = extension.id, prompt, new_permissions, new_origins, complete = move(complete)](bool granted) mutable {
            if (m_pending_permission_prompts.get(extension_id) == prompt)
                m_pending_permission_prompts.remove(extension_id);
            auto const* extension = Application::the().extension_with_id(extension_id);
            if (!extension) {
                complete(error("The extension was turned off"_string));
                return;
            }
            if (!granted) {
                complete(result(false));
                return;
            }
            ExtensionPermissions now_granted { extension->granted_permissions, extension->granted_origins };
            now_granted.permissions.extend(new_permissions);
            now_granted.origins.extend(new_origins);
            Application::the().set_extension_granted_permissions(extension_id, move(now_granted));

            complete(result(true));
            JsonArray event_arguments;
            event_arguments.must_append(permissions_as_json(new_permissions, new_origins));
            broadcast_event(extension_id, "permissions.onAdded"sv, event_arguments);
        });
        return;
    }

    if (function == "remove"sv) {
        // https://developer.chrome.com/docs/extensions/reference/api/permissions#method-remove
        if (any_of(wanted_permissions, [&](auto const& permission) { return required.permissions.contains_slow(permission); })
            || any_of(wanted_origins, [&](auto const& origin) { return required.origins.contains_slow(origin); }))
            return complete(error("You cannot remove required permissions."_string));

        // NB: Revoking changes the extension, so the ID is copied first.
        auto extension_id = extension.id;
        revoke_granted_permissions(extension_id, { wanted_permissions, wanted_origins });
        return complete(result(true));
    }

    complete(error(MUST(String::formatted("chrome.permissions.{} is not implemented yet", function))));
}

void ExtensionHost::revoke_granted_permissions(String const& extension_id, ExtensionPermissions const& revoked)
{
    auto const* extension = Application::the().extension_with_id(extension_id);
    if (!extension)
        return;

    ExtensionPermissions now_granted;
    ExtensionPermissions removed;
    for (auto const& permission : extension->granted_permissions)
        (revoked.permissions.contains_slow(permission) ? removed.permissions : now_granted.permissions).append(permission);
    for (auto const& origin : extension->granted_origins)
        (revoked.origins.contains_slow(origin) ? removed.origins : now_granted.origins).append(origin);
    if (removed.permissions.is_empty() && removed.origins.is_empty())
        return;

    Application::the().set_extension_granted_permissions(extension_id, move(now_granted));
    // https://developer.chrome.com/docs/extensions/reference/api/permissions#event-onRemoved
    JsonArray event_arguments;
    event_arguments.must_append(permissions_as_json(removed.permissions, removed.origins));
    broadcast_event(extension_id, "permissions.onRemoved"sv, event_arguments);
}

// https://developer.chrome.com/docs/extensions/develop/concepts/activeTab#what-activeTab-allows
void ExtensionHost::grant_active_tab(LoadedExtension const& extension, ViewImplementation& view)
{
    if (!extension_has_permission(extension, "activeTab"sv))
        return;
    // Like host permissions, activeTab reaches web pages only, not the browser's own pages or other extensions', and
    // local files only once the user lets the extension at them, as in Chromium.
    auto url = view.url();
    if (!url.scheme().is_one_of("http"sv, "https"sv) && !(url.scheme() == "file"sv && extension.file_access))
        return;
    m_active_tab_grants.ensure(extension.id).set(view.view_id(), move(url));
}

bool ExtensionHost::has_active_tab_access(String const& extension_id, u64 view_id, URL::URL const& url) const
{
    auto grants = m_active_tab_grants.find(extension_id);
    if (grants == m_active_tab_grants.end())
        return false;
    auto granted = grants->value.get(view_id);
    return granted.has_value() && active_tab_grant_covers(*granted, url);
}

}
