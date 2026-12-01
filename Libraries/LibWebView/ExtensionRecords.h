/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/JsonObject.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibWebView/Export.h>
#include <LibWebView/Extensions.h>

// What a profile keeps of its extensions, in its Extensions/extensions.json: one record for each extension, by its ID.
namespace WebView {

// What the user chose for an extension.
struct ExtensionUserSettings {
    bool enabled { true };
    // FIXME: Whether the extension may reach file: URLs. Nothing asks yet.
    bool file_access { false };
    // Whether the extension may run in private browsing, as Chromium's "Allow in Incognito". It may not until the user
    // allows it.
    bool allowed_in_private { false };

    bool operator==(ExtensionUserSettings const&) const = default;
};

// Where an installed extension's files are, and where they came from.
struct ExtensionInstall {
    ExtensionLocation location { ExtensionLocation::Unpacked };
    ByteString directory;
    String version;

    bool operator==(ExtensionInstall const&) const = default;
};

struct ExtensionRecord {
    // Nothing for an extension that --load-extension names, which is never installed, though the user's choices for it
    // are kept.
    Optional<ExtensionInstall> install;
    ExtensionUserSettings settings;
    // The optional permissions and host permissions the user granted it.
    ExtensionPermissions granted;
    // The shortcuts the user chose for its commands, by their names, as stored_shortcut_text() gives them.
    HashMap<String, String> shortcuts;
};

// An extension whose record was moved to another ID.
struct ExtensionRecordMove {
    String from;
    String to;
};

struct WEBVIEW_API ExtensionsState {
    static constexpr i64 schema = 2;

    // By ID, in the order they were installed.
    OrderedHashMap<String, ExtensionRecord> extensions;
    // Folders the user installed, or the browser unpacked, that did not load as an extension the last time they were
    // tried, so have no ID. They are tried again each time the browser starts.
    Vector<ByteString> unpacked_failures;
    // The extensions pinned to the toolbar, in the order of their buttons, which the user may change.
    Vector<String> pinned;

    static ExtensionsState from_json(JsonObject const&);
    JsonObject to_json() const;

    ExtensionRecord& record_for(StringView id);
    // The ID of the extension installed from a directory, if one is.
    Optional<String> id_installed_from(ByteString const& directory) const;
    ExtensionShortcutChoices shortcut_choices() const;

    // Moves each record whose folder now gives its extension another ID to that ID, as the IDs of extensions came from
    // their manifests' keys before they came from where their folders are. The user's choices go with it, except for
    // the permissions they granted. What the extension stored stays with the ID it had.
    Vector<ExtensionRecordMove> give_records_the_ids_of_their_folders();
};

// The ID that the folder of an installed extension gives it: for a package the browser unpacked, the folder's name, and
// for a folder the user installed, the digest of its path.
WEBVIEW_API String extension_id_of_installed_folder(ExtensionInstall const&);

// Whether extensions.json is in the first format, which listed the folders to load and kept what the user chose in
// lists by ID, so does not say where each extension came from.
WEBVIEW_API bool is_first_extensions_state_format(JsonObject const&);

// Where an extension that was loaded from a directory came from, as far as its files tell: a package the browser unpacked
// into packages_directory, from the Chrome Web Store or a .crx file if the folder is named after the ID its key proves,
// and from a .zip file otherwise; or else a folder the user installed.
WEBVIEW_API ExtensionLocation infer_extension_location(LoadedExtension const&, StringView packages_directory);

// The one migration from the first format. Each folder it lists becomes the record of the extension it loads as, by
// load, and a folder that does not load, or loads as an extension that an earlier folder holds, is kept to be tried
// again.
WEBVIEW_API ExtensionsState migrate_extensions_state(JsonObject const& first_format, StringView packages_directory, Function<ErrorOr<LoadedExtension>(ByteString const&)> const& load);

}
