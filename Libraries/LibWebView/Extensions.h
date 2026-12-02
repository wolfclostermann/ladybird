/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteBuffer.h>
#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/HashTable.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibIPC/File.h>
#include <LibURL/Forward.h>
#include <LibWebCommon/Extensions/ContentSecurityPolicy.h>
#include <LibWebCommon/Extensions/InjectionPolicy.h>
#include <LibWebCommon/Extensions/MatchPattern.h>
#include <LibWebCommon/Extensions/ResourcePath.h>
#include <LibWebCommon/UIEvents/KeyCode.h>
#include <LibWebView/Export.h>

// WebExtensions, loaded from directories that hold them unpacked: https://developer.chrome.com/docs/extensions
namespace WebView {

// Where an extension came from, which decides who put its files where they are: the user, in a folder they load it
// from, or the browser, which unpacked a package it installed into the profile.
enum class ExtensionLocation : u8 {
    // A package from the Chrome Web Store.
    WebStore,
    // A signed package the user installed from a .crx file.
    CrxFile,
    // An unsigned package the user installed from a .zip file.
    ZipFile,
    // A folder the user installed with Load Unpacked.
    Unpacked,
    // A folder that --load-extension names, which is loaded only while it does.
    CommandLine,
};
WEBVIEW_API StringView extension_location_name(ExtensionLocation);
// Where the user is told an extension came from.
WEBVIEW_API StringView describe_extension_location(ExtensionLocation);
WEBVIEW_API Optional<ExtensionLocation> extension_location_from_name(StringView);
// Whether the browser unpacked the extension's files from a package.
WEBVIEW_API bool is_package_location(ExtensionLocation);

struct LoadedExtension {
    // Its ID, which comes from where it is (see load_unpacked_extension()), so it stays the same across runs.
    String id;
    String name;
    String version;
    ByteString directory;
    JsonObject manifest;

    // The content scripts, with the sources of their files, as the WebContent processes take them.
    JsonArray content_scripts;
    // Those it registered with chrome.scripting, in the order it did: {"registration": what scripting's functions give,
    // "script": the script as content_scripts holds them}.
    // https://developer.chrome.com/docs/extensions/reference/api/scripting#method-registerContentScripts
    JsonArray registered_content_scripts;

    // The messages of its _locales folder for the user's language, falling back to the default locale's, by their
    // names in lowercase, as JSON. https://developer.chrome.com/docs/extensions/reference/api/i18n
    String messages_json;
    // The locale they are for, as @@ui_locale names it, such as "en_US".
    String ui_locale;

    // The optional permissions and host permissions the user granted, with permissions.request.
    // https://developer.chrome.com/docs/extensions/reference/api/permissions
    Vector<String> granted_permissions;
    Vector<String> granted_origins;
    // Whether the user let it reach file: URLs, as Chromium's "Allow access to file URLs".
    bool file_access { false };

    ExtensionLocation location { ExtensionLocation::Unpacked };

    // The Content Security Policies its manifest asks for, checked.
    Web::Extensions::ManifestContentSecurityPolicy content_security_policy {};
    // What was wrong with its manifest that did not keep it from loading, as Chromium warns of it.
    Vector<String> load_warnings {};
};

// An extension that could not be loaded, and why.
struct ExtensionLoadError {
    ByteString directory;
    String error;
};

// A content script, as a manifest or chrome.scripting.registerContentScripts declares one.
struct ContentScriptDeclaration {
    Vector<String> matches;
    Vector<String> exclude_matches;
    Vector<String> js;
    Vector<String> css;
    String run_at;
    bool all_frames { false };
    bool match_about_blank { false };
    // "ISOLATED", the extension's own world, or "MAIN", the page's.
    String world;
    // A script registered with chrome.scripting runs only where the extension has host access.
    Web::Extensions::ContentScriptSource source { Web::Extensions::ContentScriptSource::Manifest };
};
// The content script with the sources of its files, as the WebContent processes take it. A file it names by a path that
// is not one of the extension's files fails it.
WEBVIEW_API ErrorOr<JsonObject> content_script_for_web_content(LoadedExtension const&, ContentScriptDeclaration const&);

// Whether a manifest's version is one Chromium takes: one to four integers from 0 to 65535, separated by dots, none of
// them but 0 itself starting with a 0. https://developer.chrome.com/docs/extensions/reference/manifest/version
WEBVIEW_API bool is_valid_extension_version(StringView);

// Whether a string is an extension ID: 32 letters from a to p.
WEBVIEW_API bool is_valid_extension_id(StringView);

// Loads the extension in a directory, which came from a location. The ID of a package the browser unpacked is the name
// of its folder, or package_id while it is unpacked elsewhere first; that of a folder the user installed derives from
// its path; and that of a folder --load-extension names from the manifest's "key", if it has one, else from its path.
WEBVIEW_API ErrorOr<LoadedExtension> load_unpacked_extension(StringView directory, ExtensionLocation = ExtensionLocation::Unpacked, Optional<String> const& package_id = {});

// Picks the messages of an extension for the first of the user's languages, and puts them in place of the __MSG_name__
// references of its manifest's name, description, toolbar button title and command descriptions.
// https://developer.chrome.com/docs/extensions/reference/api/i18n#how-to-support-multiple-languages
WEBVIEW_API void localize_extension(LoadedExtension&, ReadonlySpan<String> languages);

// The text of a message of an extension's messages.json, with its placeholders and up to nine substitutions put in.
WEBVIEW_API String format_extension_message(JsonObject const& message, ReadonlySpan<String> substitutions);

// Reads a file of an extension for the browser itself, as open_extension_resource() opens it for the extension's pages.
WEBVIEW_API ErrorOr<ByteBuffer> read_extension_resource(LoadedExtension const&, Web::Extensions::ResourcePath const&);
WEBVIEW_API ErrorOr<String> read_extension_text_resource(LoadedExtension const&, Web::Extensions::ResourcePath const&);

// Of icons keyed by their sizes, as manifests list them, the path of the one that best shows at a size, in pixels.
WEBVIEW_API Optional<String> best_icon_path(JsonObject const& icons, int size);

// The path of the icon that best shows an extension at a size, in pixels: one of its own, or else its toolbar
// button's.
WEBVIEW_API Optional<String> icon_path(LoadedExtension const&, int size);

// The manifest's description of the extension's toolbar button, if it has one: "action", or "browser_action" in
// Manifest V2. https://developer.chrome.com/docs/extensions/reference/api/action#manifest
WEBVIEW_API Optional<JsonObject const&> action_of(LoadedExtension const&);

// The path of the icon of the extension's toolbar button at a size: the button's own, or else the extension's.
WEBVIEW_API Optional<String> action_icon_path(LoadedExtension const&, int size);

// The path of an extension's options page, if it has one.
WEBVIEW_API Optional<String> options_page_path(LoadedExtension const&);

// The page that hosts an extension's background scripts, if it has any. For background scripts or a service worker,
// it is generated, at this path.
inline constexpr StringView generated_background_page_path = "_generated_background_page.html"sv;
WEBVIEW_API Optional<String> background_page_path(LoadedExtension const&);

enum class ExtensionFileRequester : u8 {
    // The extension's own pages may read any of its files.
    ExtensionPage,
    // Other pages may read only the files it makes web accessible.
    WebPage,
};

// The path at which an extension with the "favicon" permission finds the favicons of pages, as
// _favicon/?pageUrl=<url>&size=<pixels>.
// https://developer.chrome.com/docs/extensions/how-to/ui/favicons
inline constexpr StringView favicon_path = "_favicon"sv;

// https://developer.chrome.com/docs/extensions/develop/concepts/declare-permissions
WEBVIEW_API bool extension_has_permission(LoadedExtension const&, StringView permission);
// Whether the extension's manifest keeps it out of private browsing, where the user then can't allow it.
// https://developer.chrome.com/docs/extensions/reference/manifest/incognito
WEBVIEW_API bool manifest_keeps_out_of_private_browsing(LoadedExtension const&);

// What an extension's manifest asks for, as permissions.getAll gives them: API permissions, and the match patterns of
// host permissions. Manifest V2 names both in "permissions", and Manifest V3 the hosts in "host_permissions".
struct ExtensionPermissions {
    Vector<String> permissions;
    Vector<String> origins;
};
WEBVIEW_API ExtensionPermissions required_permissions_of(LoadedExtension const&);
// What it may ask the user for later, with permissions.request.
WEBVIEW_API ExtensionPermissions optional_permissions_of(LoadedExtension const&);
// What the user is told a permission or host permission gives an extension, much as Chromium words its warnings.
// Like Chromium, the browser warns of only some permissions, and says nothing of others or of names it doesn't know.
WEBVIEW_API Optional<String> describe_extension_permission(StringView permission);
WEBVIEW_API String describe_extension_origin(Web::Extensions::MatchPattern const&);
// As above, for the text of a pattern, which is described as it is if it does not parse.
WEBVIEW_API String describe_extension_origin(StringView origin);
// What the user is told the permissions and host permissions give an extension, each once, host permissions first.
WEBVIEW_API Vector<String> describe_extension_permissions(ExtensionPermissions const&);

// How long the text extensions give, which the browser shows, may be, in grapheme clusters. Names are as long as
// Chromium's Web Store and Firefox let them be.
static constexpr size_t maximum_extension_name_length = 75;
static constexpr size_t maximum_extension_description_length = 132;
static constexpr size_t maximum_extension_title_length = 256;
static constexpr size_t maximum_extension_badge_text_length = 4;

// Text an extension or a page gave, made fit for the browser to show: without control characters, line breaks and
// characters that change the direction of the text around them, with its runs of whitespace made one space, and cut
// short at a number of grapheme clusters. Text that ends up empty is shown as the fallback.
// NB: The text an extension set is kept as it is, and given back to it so. Only what the browser shows of it is
//     cleaned, where LibWebView hands it to the browser's UI.
WEBVIEW_API String extension_display_text(StringView, size_t maximum_length, StringView fallback = {});

// Whether a held host permission covers one an extension asks about: whether it matches every URL the other does, by
// their schemes, hosts, ports and paths. A pattern that does not parse covers nothing and is covered by nothing.
WEBVIEW_API bool match_pattern_covers(StringView held, StringView wanted);

enum class HostAccess : u8 {
    // The hosts that the manifest's host permissions name, which scripting needs.
    Explicit,
    // Those, and the hosts its content scripts match, which let it see the URLs and titles of tabs.
    IncludingContentScripts,
};
// Whether an extension may access a URL: its own, or one its host permissions match.
// https://developer.chrome.com/docs/extensions/develop/concepts/declare-permissions#host-permissions
WEBVIEW_API bool extension_has_host_access(LoadedExtension const&, URL::URL const&, HostAccess);

// The hosts an extension may reach, as the WebContent process has them too.
WEBVIEW_API Web::Extensions::ExtensionAccess extension_access_of(LoadedExtension const&);
// Whether an extension may see the URL and title of a tab that shows a URL: with the "tabs" permission or host access.
WEBVIEW_API bool extension_may_see_tab_with_url(LoadedExtension const&, URL::URL const&);
// Whether a web page may load the file at the path, relative to the extension's root. Manifest V3 names the sites and
// extensions that may load each file, so it takes the origin of what made the request, if it is known.
WEBVIEW_API bool is_web_accessible(LoadedExtension const&, Web::Extensions::ResourcePath const&, Optional<URL::Origin> const& requesting_origin);

// Whether the file at the path, relative to the extension's root, is one of the pages that its manifest's "sandbox" lists,
// which run with an opaque origin and without the extension APIs, but may still load the extension's own files.
// https://developer.chrome.com/docs/extensions/reference/manifest/sandbox
WEBVIEW_API bool is_sandboxed_page(LoadedExtension const&, Web::Extensions::ResourcePath const&);

// The Content Security Policies a file of an extension is served with, as Chromium serves them: the policy its manifest
// asks for, or the default, and the floor no manifest can loosen; or for a page the manifest lists as sandboxed, the
// sandbox policy, and the floor that sandboxes it.
// https://developer.chrome.com/docs/extensions/reference/manifest/content-security-policy
WEBVIEW_API Vector<String> content_security_policies_for(LoadedExtension const&, Web::Extensions::ResourcePath const&);

// A file a renderer can read the bytes from.
WEBVIEW_API ErrorOr<IPC::File> file_with_contents(ReadonlyBytes);

// Opens a file of an extension, for a renderer. Every file of an extension is read through here, so that one place
// decides which file a path names: one inside the extension's directory once its symbolic links are resolved, that the
// path names as it is spelled on disk too, and in a package, that has no other names. A web page may open it only if
// both names of it are web accessible, and is refused alike whatever the reason, so that it cannot tell a missing file
// from a private one.
WEBVIEW_API ErrorOr<IPC::File> open_extension_resource(LoadedExtension const&, Web::Extensions::ResourcePath const&, ExtensionFileRequester, Optional<URL::Origin> const& requesting_origin);

// The extensions as JSON, for a WebContent process.
// The extensions as a WebContent process takes them. A process of a private browsing session gets only those that may run
// there.
WEBVIEW_API String serialize_extensions_for_web_content(Vector<LoadedExtension> const&, Function<bool(LoadedExtension const&)> const& include = nullptr);

// JSON with the comments that Chromium accepts in a manifest taken out.
WEBVIEW_API String strip_json_comments(StringView);

// Keyboard shortcuts for the commands of extensions: https://developer.chrome.com/docs/extensions/reference/api/commands
// Manifests suggest different keys for different platforms, and some modifiers mean different keys on macOS.
enum class ShortcutPlatform : u8 {
    MacOS,
    Windows,
    Linux,
};
WEBVIEW_API ShortcutPlatform current_shortcut_platform();

struct ExtensionShortcut {
    Web::UIEvents::KeyCode key { Web::UIEvents::KeyCode::Key_Invalid };
    // The keys held with it, of Mod_Ctrl, Mod_Alt, Mod_Shift and Mod_Super (Command, on macOS), as key events name them.
    Web::UIEvents::KeyModifier modifiers { Web::UIEvents::KeyModifier::Mod_None };

    bool operator==(ExtensionShortcut const&) const = default;
};

// Whether an extension may use a shortcut on a platform. Like Chromium, a shortcut is a letter, a digit, or one of a few
// other keys, held with Ctrl or Alt (or Command or Control, on macOS), and perhaps with Shift. Ctrl+Alt is not allowed
// outside macOS, where it types characters on some keyboards.
WEBVIEW_API bool is_valid_extension_shortcut(ExtensionShortcut, ShortcutPlatform);
// A shortcut as a manifest's suggested_key writes it, such as "Ctrl+Shift+Y". On macOS, "Ctrl" and "Command" mean the
// Command key, and "MacCtrl" the Control key.
WEBVIEW_API Optional<ExtensionShortcut> parse_manifest_shortcut(StringView, ShortcutPlatform);
// A shortcut the user chose, as the profile keeps it, naming the keys held: "Ctrl", "Alt", "Shift" and "Command".
WEBVIEW_API Optional<ExtensionShortcut> parse_stored_shortcut(StringView, ShortcutPlatform);
WEBVIEW_API String stored_shortcut_text(ExtensionShortcut);
// A shortcut as the user reads it, as Chromium shows it: "⌥⇧Y" on macOS, "Alt+Shift+Y" elsewhere.
WEBVIEW_API String display_shortcut_text(ExtensionShortcut, ShortcutPlatform);

// The commands that act as a click on the extension's toolbar button, in Manifest V3 and in Manifest V2.
WEBVIEW_API bool is_execute_action_command(StringView name);

struct ExtensionCommand {
    String name;
    String description;
    // The shortcut the manifest suggests on this platform, if it suggests one Ladybird can use. As in Chromium, an
    // extension may suggest no more than four.
    Optional<ExtensionShortcut> suggested_shortcut;
};
// The commands an extension's manifest declares. An extension with a toolbar button also has the command that clicks
// it, as in Chromium, which lets the user give it a shortcut.
WEBVIEW_API Vector<ExtensionCommand> commands_of(LoadedExtension const&, ShortcutPlatform);

// The shortcuts the user chose, by extension ID and then by command name, as stored_shortcut_text gives them. An empty
// one means the user took the command's shortcut away.
using ExtensionShortcutChoices = HashMap<String, HashMap<String, String>>;

struct AssignedExtensionShortcut {
    String extension_id;
    String command;
    ExtensionShortcut shortcut;
};
// The shortcuts that run the commands of the extensions: the ones the user chose, then the ones the manifests suggest
// that no other command has, in the order the extensions come.
WEBVIEW_API Vector<AssignedExtensionShortcut> assign_extension_shortcuts(ReadonlySpan<LoadedExtension>, ExtensionShortcutChoices const&, ShortcutPlatform);

struct TabMove {
    u64 view_id { 0 };
    size_t from_index { 0 };
    size_t to_index { 0 };
};

// The moves, one after another, that took the tabs from one order to the other, as tabs.onMoved tells of them. Both
// orders hold the same tabs. The tabs in requested_moves are taken to have moved.
WEBVIEW_API Vector<TabMove> tab_moves_between(ReadonlySpan<u64> before, ReadonlySpan<u64> after, HashTable<u64> const& requested_moves);

}
