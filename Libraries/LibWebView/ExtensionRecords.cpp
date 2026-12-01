/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Base64.h>
#include <AK/JsonArray.h>
#include <AK/LexicalPath.h>
#include <AK/QuickSort.h>
#include <LibFileSystem/FileSystem.h>
#include <LibWebView/ExtensionPackage.h>
#include <LibWebView/ExtensionRecords.h>
#include <LibWebView/ExtensionUpdater.h>

namespace WebView {

static Vector<String> strings_in(Optional<JsonArray const&> array)
{
    Vector<String> strings;
    if (array.has_value()) {
        array->for_each([&](JsonValue const& value) {
            if (value.is_string())
                strings.append(value.as_string());
        });
    }
    return strings;
}

static JsonArray strings_as_json(ReadonlySpan<String> strings)
{
    JsonArray array;
    for (auto const& string : strings)
        array.must_append(string);
    return array;
}

static ExtensionPermissions permissions_from_json(JsonObject const& object)
{
    return {
        .permissions = strings_in(object.get_array("permissions"sv)),
        .origins = strings_in(object.get_array("origins"sv)),
    };
}

static HashMap<String, String> shortcuts_from_json(JsonObject const& object)
{
    HashMap<String, String> shortcuts;
    object.for_each_member([&](String const& command, JsonValue const& shortcut) {
        if (shortcut.is_string())
            shortcuts.set(command, shortcut.as_string());
    });
    return shortcuts;
}

ExtensionsState ExtensionsState::from_json(JsonObject const& json)
{
    ExtensionsState state;
    if (auto extensions = json.get_object("extensions"sv); extensions.has_value()) {
        extensions->for_each_member([&](String const& id, JsonValue const& value) {
            if (!value.is_object())
                return;
            auto const& object = value.as_object();

            ExtensionRecord record;
            auto location = extension_location_from_name(object.get_string("location"sv).value_or({}));
            auto directory = object.get_string("directory"sv);
            // NB: Only what was installed has a location, and an extension that --load-extension names never is.
            if (location.has_value() && *location != ExtensionLocation::CommandLine && directory.has_value()) {
                record.install = ExtensionInstall {
                    .location = *location,
                    .directory = directory->to_byte_string(),
                    .version = object.get_string("version"sv).value_or({}),
                };
            }
            record.settings.enabled = object.get_bool("enabled"sv).value_or(true);
            record.settings.file_access = object.get_bool("file_access"sv).value_or(false);
            record.settings.allowed_in_private = object.get_bool("allowed_in_private"sv).value_or(false);
            if (auto granted = object.get_object("granted"sv); granted.has_value())
                record.granted = permissions_from_json(*granted);
            if (auto shortcuts = object.get_object("shortcuts"sv); shortcuts.has_value())
                record.shortcuts = shortcuts_from_json(*shortcuts);
            state.extensions.set(id, move(record));
        });
    }
    for (auto const& path : strings_in(json.get_array("unpacked_failures"sv)))
        state.unpacked_failures.append(path.to_byte_string());
    for (auto& id : strings_in(json.get_array("pinned"sv))) {
        if (!state.pinned.contains_slow(id))
            state.pinned.append(move(id));
    }
    return state;
}

JsonObject ExtensionsState::to_json() const
{
    JsonObject extensions_json;
    for (auto const& [id, record] : extensions) {
        JsonObject object;
        if (record.install.has_value()) {
            object.set("location"sv, extension_location_name(record.install->location));
            object.set("directory"sv, String::from_utf8_with_replacement_character(record.install->directory));
            object.set("version"sv, record.install->version);
        }
        object.set("enabled"sv, record.settings.enabled);
        object.set("file_access"sv, record.settings.file_access);
        object.set("allowed_in_private"sv, record.settings.allowed_in_private);

        JsonObject granted;
        granted.set("permissions"sv, strings_as_json(record.granted.permissions));
        granted.set("origins"sv, strings_as_json(record.granted.origins));
        object.set("granted"sv, move(granted));

        // Sorted, so that the file changes only when the shortcuts do.
        auto commands = record.shortcuts.keys();
        quick_sort(commands);
        JsonObject shortcuts;
        for (auto const& command : commands)
            shortcuts.set(command, record.shortcuts.get(command).value());
        object.set("shortcuts"sv, move(shortcuts));

        extensions_json.set(id, move(object));
    }

    JsonArray failures;
    for (auto const& path : unpacked_failures)
        failures.must_append(String::from_utf8_with_replacement_character(path));

    JsonObject json;
    json.set("schema"sv, schema);
    json.set("extensions"sv, move(extensions_json));
    json.set("unpacked_failures"sv, move(failures));
    json.set("pinned"sv, strings_as_json(pinned));
    return json;
}

ExtensionRecord& ExtensionsState::record_for(StringView id)
{
    return extensions.ensure(MUST(String::from_utf8(id)));
}

Optional<String> ExtensionsState::id_installed_from(ByteString const& directory) const
{
    for (auto const& [id, record] : extensions) {
        if (record.install.has_value() && record.install->directory == directory)
            return id;
    }
    return {};
}

ExtensionShortcutChoices ExtensionsState::shortcut_choices() const
{
    ExtensionShortcutChoices choices;
    for (auto const& [id, record] : extensions) {
        if (!record.shortcuts.is_empty())
            choices.set(id, record.shortcuts);
    }
    return choices;
}

String extension_id_of_installed_folder(ExtensionInstall const& install)
{
    if (is_package_location(install.location))
        return MUST(String::from_byte_string(LexicalPath::basename(install.directory)));
    return extension_id_for_public_key(install.directory.bytes());
}

Vector<ExtensionRecordMove> ExtensionsState::give_records_the_ids_of_their_folders()
{
    Vector<ExtensionRecordMove> moves;
    for (auto const& [id, record] : extensions) {
        if (!record.install.has_value())
            continue;
        auto folder_id = extension_id_of_installed_folder(*record.install);
        if (folder_id == id)
            continue;
        // NB: An ID that another record holds stays with it, and the folder fails to load as one that holds another
        //     extension now.
        if (extensions.contains(folder_id) || any_of(moves, [&](auto const& record_move) { return record_move.to == folder_id; })) {
            dbgln("Extensions: {} in {} would be {}, which another extension holds", id, record.install->directory, folder_id);
            continue;
        }
        moves.append({ id, move(folder_id) });
    }
    if (moves.is_empty())
        return moves;

    OrderedHashMap<String, ExtensionRecord> moved;
    for (auto& [id, record] : extensions) {
        auto move_of = moves.find_if([&](auto const& record_move) { return record_move.from == id; });
        if (move_of.is_end()) {
            moved.set(id, move(record));
            continue;
        }
        // NB: The permissions the user granted were granted to whatever held the ID, which need not have been this
        //     folder's extension, so they are not taken along.
        record.granted = {};
        moved.set(move_of->to, move(record));
        for (auto& pinned_id : pinned) {
            if (pinned_id == move_of->from)
                pinned_id = move_of->to;
        }
    }
    extensions = move(moved);
    return moves;
}

bool is_first_extensions_state_format(JsonObject const& json)
{
    return !json.has("schema"sv) && !json.is_empty();
}

ExtensionLocation infer_extension_location(LoadedExtension const& extension, StringView packages_directory)
{
    auto packages = FileSystem::real_path(packages_directory);
    if (packages.is_error() || LexicalPath { extension.directory }.parent().string() != packages.value())
        return ExtensionLocation::Unpacked;

    // NB: The browser names the folder of a signed package after the ID its key proves, and that of a .zip file after
    //     the path of the archive. Either may have a key in its manifest, but only a signed package's names its folder.
    auto folder = LexicalPath::basename(extension.directory);
    if (auto key = extension.manifest.get_string("key"sv); key.has_value()) {
        auto public_key = decode_base64(*key);
        if (!public_key.is_error() && !public_key.value().is_empty() && extension_id_for_public_key(public_key.value()) == folder.view()) {
            auto update_url = extension.manifest.get_string("update_url"sv);
            if (update_url.has_value() && is_web_store_update_url(*update_url))
                return ExtensionLocation::WebStore;
            return ExtensionLocation::CrxFile;
        }
    }
    return ExtensionLocation::ZipFile;
}

ExtensionsState migrate_extensions_state(JsonObject const& first_format, StringView packages_directory, Function<ErrorOr<LoadedExtension>(ByteString const&)> const& load)
{
    ExtensionsState state;

    for (auto const& path : strings_in(first_format.get_array("unpacked"sv))) {
        auto directory = path.to_byte_string();
        auto extension = load(directory);
        if (extension.is_error()) {
            dbgln("Extensions: {} did not load, and is kept to be tried again: {}", directory, extension.error());
            state.unpacked_failures.append(move(directory));
            continue;
        }

        // Two folders were never meant to hold one extension. The first keeps it, as the first loaded did.
        auto& record = state.record_for(extension.value().id);
        if (record.install.has_value()) {
            dbgln("Extensions: {} holds extension {}, which {} holds already", directory, extension.value().id, record.install->directory);
            state.unpacked_failures.append(move(directory));
            continue;
        }
        record.install = ExtensionInstall {
            .location = infer_extension_location(extension.value(), packages_directory),
            .directory = extension.value().directory,
            .version = extension.value().version,
        };
        dbgln("Extensions: {} {} ({}) in {} is from {}", extension.value().name, record.install->version, extension.value().id, record.install->directory, extension_location_name(record.install->location));
    }

    // What the user chose is kept for every ID, whether its extension is installed or --load-extension names it.
    for (auto const& id : strings_in(first_format.get_array("disabled"sv)))
        state.record_for(id).settings.enabled = false;
    if (auto granted = first_format.get_object("granted"sv); granted.has_value()) {
        granted->for_each_member([&](String const& id, JsonValue const& value) {
            if (value.is_object())
                state.record_for(id).granted = permissions_from_json(value.as_object());
        });
    }
    if (auto shortcuts = first_format.get_object("shortcuts"sv); shortcuts.has_value()) {
        shortcuts->for_each_member([&](String const& id, JsonValue const& value) {
            if (value.is_object())
                state.record_for(id).shortcuts = shortcuts_from_json(value.as_object());
        });
    }
    for (auto& id : strings_in(first_format.get_array("pinned"sv))) {
        if (!state.pinned.contains_slow(id))
            state.pinned.append(move(id));
    }
    return state;
}

}
