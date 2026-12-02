/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Base64.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <LibWebCommon/Extensions/MatchPattern.h>
#include <LibWebView/Application.h>
#include <LibWebView/ExtensionHost.h>
#include <LibWebView/ExtensionUpdater.h>
#include <LibWebView/Extensions.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebContentPage.h>
#include <LibWebView/WebUI/ExtensionsUI.h>

namespace WebView {

// The size at which the page shows icons, in CSS pixels, doubled for high-density displays.
static constexpr int icon_size = 48 * 2;

// The about:extensions pages that are open, which are told whenever extensions change.
static Vector<ExtensionsUI*>& open_pages()
{
    static auto* pages = new Vector<ExtensionsUI*>;
    return *pages;
}

ExtensionsUI::~ExtensionsUI()
{
    open_pages().remove_first_matching([this](auto* page) { return page == this; });
}

void ExtensionsUI::extensions_did_change()
{
    for (auto* page : open_pages()) {
        if (page->has_client())
            page->load_extensions();
    }
}

void ExtensionsUI::register_interfaces()
{
    open_pages().append(this);
    register_interface("loadExtensions"_string, WebUIActivation::NotNeeded, [this](auto const&) {
        load_extensions();
    });
    register_interface("openOptionsPage"_string, WebUIActivation::Consumed, [this](auto const& data) {
        open_options_page(data);
    });
    register_interface("setExtensionEnabled"_string, WebUIActivation::Consumed, [this](auto const& data) {
        set_extension_enabled(data);
    });
    register_interface("setExtensionFileAccess"_string, WebUIActivation::Consumed, [this](auto const& data) {
        set_extension_file_access(data);
    });
    register_interface("setExtensionAllowedInPrivate"_string, WebUIActivation::Consumed, [this](auto const& data) {
        set_extension_allowed_in_private(data);
    });
    register_interface("removeExtension"_string, WebUIActivation::Consumed, [this](auto const& data) {
        remove_extension(data);
    });
    register_interface("reloadExtension"_string, WebUIActivation::Needed, [this](auto const& data) {
        reload_extension(data);
    });
    register_interface("retryExtensionLoad"_string, WebUIActivation::Needed, [this](auto const& data) {
        retry_extension_load(data);
    });
    register_interface("loadUnpacked"_string, WebUIActivation::Consumed, [this](auto const&) {
        install_extension(false);
    });
    register_interface("installPackage"_string, WebUIActivation::Consumed, [this](auto const&) {
        install_extension(true);
    });
    register_interface("installFromWebStore"_string, WebUIActivation::Consumed, [this](auto const& data) {
        install_from_web_store(data);
    });
    register_interface("checkForUpdates"_string, WebUIActivation::Needed, [](auto const&) {
        Application::the().extension_updater().check_for_updates(ExtensionUpdater::Trigger::User);
    });
    register_interface("approveExtensionUpdate"_string, WebUIActivation::Consumed, [this](auto const& data) {
        approve_extension_update(data);
    });
    register_interface("forgetExtensionFolder"_string, WebUIActivation::Consumed, [this](auto const& data) {
        forget_extension_folder(data);
    });
    register_interface("revokeExtensionPermission"_string, WebUIActivation::Consumed, [this](auto const& data) {
        revoke_extension_permission(data);
    });
    register_interface("setExtensionShortcut"_string, WebUIActivation::Needed, [this](auto const& data) {
        set_extension_shortcut(data);
    });
}

static JsonArray strings_of(JsonObject const& object, StringView key)
{
    JsonArray strings;
    if (auto array = object.get_array(key); array.has_value()) {
        for (auto const& value : array->values()) {
            if (value.is_string())
                strings.must_append(value.as_string());
        }
    }
    return strings;
}

static Optional<String> icon_data_url(LoadedExtension const& extension)
{
    auto path = icon_path(extension, icon_size);
    if (!path.has_value())
        return {};

    auto resource_path = Web::Extensions::ResourcePath::from_manifest_string(*path);
    if (!resource_path.has_value())
        return {};
    auto contents = read_extension_resource(extension, *resource_path);
    if (contents.is_error())
        return {};

    // Icons are PNG files, as the manifest's documentation asks of them, though some extensions use SVG.
    auto type = path->bytes_as_string_view().ends_with(".svg"sv, CaseSensitivity::CaseInsensitive) ? "image/svg+xml"sv : "image/png"sv;
    auto encoded = encode_base64(contents.value());
    if (encoded.is_error())
        return {};
    return MUST(String::formatted("data:{};base64,{}", type, encoded.value()));
}

// The commands of an extension, with the shortcuts that run them, for the page's list of shortcuts.
static JsonArray serialize_commands(LoadedExtension const& extension, Vector<AssignedExtensionShortcut> const& assigned)
{
    auto platform = current_shortcut_platform();
    JsonArray commands;
    for (auto const& command : commands_of(extension, platform)) {
        JsonObject serialized;
        serialized.set("name"sv, command.name);
        // Like Chromium, which names the command that clicks the toolbar button for the user.
        if (command.description.is_empty() && is_execute_action_command(command.name))
            serialized.set("description"sv, "Activate the extension"sv);
        else
            serialized.set("description"sv, extension_display_text(command.description, maximum_extension_title_length, command.name));
        for (auto const& assignment : assigned) {
            if (assignment.extension_id == extension.id && assignment.command == command.name)
                serialized.set("shortcut"sv, display_shortcut_text(assignment.shortcut, platform));
        }
        commands.must_append(move(serialized));
    }
    return commands;
}

// NB: This is what the page shows of an extension, so the text the extension gave is cleaned here.
static JsonObject serialize_extension(LoadedExtension const& extension, bool enabled, Vector<AssignedExtensionShortcut> const& assigned)
{
    auto const& manifest = extension.manifest;

    JsonObject serialized;
    serialized.set("id"sv, extension.id);
    serialized.set("enabled"sv, enabled);
    serialized.set("fileAccess"sv, extension.file_access);
    serialized.set("allowedInPrivate"sv, Application::the().is_extension_allowed_in_private(extension.id));
    serialized.set("keptOutOfPrivate"sv, manifest_keeps_out_of_private_browsing(extension));
    serialized.set("name"sv, extension_display_text(extension.name, maximum_extension_name_length, extension.id));
    serialized.set("version"sv, extension.version);
    serialized.set("description"sv, extension_display_text(manifest.get_string("description"sv).value_or({}), maximum_extension_description_length));
    serialized.set("directory"sv, String::from_utf8_with_replacement_character(extension.directory));
    // Where it came from, which tells the user who put its files where they are, and who updates them.
    serialized.set("location"sv, extension_location_name(extension.location));
    serialized.set("source"sv, describe_extension_location(extension.location));
    serialized.set("fromCommandLine"sv, Application::the().is_extension_folder_from_command_line(extension.directory));
    serialized.set("packed"sv, Application::the().is_unpacked_extension_package(extension.directory));
    serialized.set("manifestVersion"sv, manifest.get_integer<i64>("manifest_version"sv).value_or(0));
    if (auto icon = icon_data_url(extension); icon.has_value())
        serialized.set("icon"sv, icon.release_value());

    // Manifest V2 lists the hosts it may access among its permissions; Manifest V3 has a key of their own for them.
    JsonArray permissions;
    JsonArray host_permissions;
    auto display = [](JsonValue const& permission) { return extension_display_text(permission.as_string(), maximum_extension_title_length); };
    strings_of(manifest, "host_permissions"sv).for_each([&](JsonValue const& permission) {
        host_permissions.must_append(display(permission));
    });
    strings_of(manifest, "permissions"sv).for_each([&](JsonValue const& permission) {
        if (Web::Extensions::looks_like_match_pattern(permission.as_string()))
            host_permissions.must_append(display(permission));
        else
            permissions.must_append(display(permission));
    });
    serialized.set("permissions"sv, move(permissions));
    serialized.set("hostPermissions"sv, move(host_permissions));

    // What the user granted it since, which they may take back.
    JsonArray granted;
    auto add_granted = [&](StringView kind, String const& value, String description) {
        JsonObject item;
        item.set("kind"sv, kind);
        item.set("value"sv, value);
        item.set("displayValue"sv, extension_display_text(value, maximum_extension_title_length));
        item.set("description"sv, move(description));
        granted.must_append(move(item));
    };
    for (auto const& origin : extension.granted_origins)
        add_granted("origin"sv, origin, describe_extension_origin(origin));
    // NB: A permission the browser doesn't warn of is shown by its name.
    for (auto const& permission : extension.granted_permissions)
        add_granted("permission"sv, permission, describe_extension_permission(permission).value_or_lazy_evaluated([&] { return extension_display_text(permission, maximum_extension_title_length); }));
    serialized.set("grantedPermissions"sv, move(granted));

    Vector<String> content_script_matches;
    extension.content_scripts.for_each([&](JsonValue const& content_script) {
        if (!content_script.is_object())
            return;
        strings_of(content_script.as_object(), "matches"sv).for_each([&](JsonValue const& match) {
            auto display_match = extension_display_text(match.as_string(), maximum_extension_title_length);
            if (!content_script_matches.contains_slow(display_match))
                content_script_matches.append(move(display_match));
        });
    });
    JsonArray serialized_content_script_matches;
    for (auto const& match : content_script_matches)
        serialized_content_script_matches.must_append(match);
    serialized.set("contentScriptMatches"sv, move(serialized_content_script_matches));

    if (background_page_path(extension).has_value()) {
        auto background = manifest.get_object("background"sv);
        bool is_service_worker = background.has_value() && background->has_string("service_worker"sv);
        serialized.set("background"sv, is_service_worker ? "Service worker"sv : "Background page"sv);
        // Like Chromium's "service worker (inactive)": stopped while idle, and started again by its events.
        auto is_inactive = Application::the().extension_host().is_background_page_stopped(extension.id);
        serialized.set("backgroundRunning"sv, !is_inactive && Application::the().extension_background_view(extension.id) != nullptr);
        serialized.set("backgroundInactive"sv, is_inactive);
    }

    JsonArray warnings;
    for (auto const& warning : extension.load_warnings)
        warnings.must_append(extension_display_text(warning, maximum_extension_title_length));
    serialized.set("warnings"sv, move(warnings));

    // An update that waits for the extension to go idle, or for the user to agree to what it asks for.
    if (auto pending = Application::the().extension_updater().pending_update(extension.id); pending.has_value()) {
        JsonObject update;
        update.set("version"sv, pending->version);
        update.set("waitsUntilIdle"sv, pending->waits_until_idle);
        JsonArray added;
        for (auto const& permission : pending->added_permissions.permissions) {
            if (auto description = describe_extension_permission(permission); description.has_value())
                added.must_append(description.release_value());
        }
        for (auto const& origin : pending->added_permissions.origins)
            added.must_append(describe_extension_origin(origin));
        update.set("addedPermissions"sv, move(added));
        serialized.set("update"sv, move(update));
    }

    serialized.set("hasOptionsPage"sv, options_page_path(extension).has_value());
    serialized.set("commands"sv, serialize_commands(extension, assigned));
    return serialized;
}

void ExtensionsUI::load_extensions()
{
    auto const& application = Application::the();

    // NB: Turned-off extensions have no shortcuts.
    auto assigned = application.assigned_extension_shortcuts();
    JsonArray extensions;
    for (auto const& extension : application.extensions())
        extensions.must_append(serialize_extension(extension, true, assigned));
    for (auto const& extension : application.disabled_extensions())
        extensions.must_append(serialize_extension(extension, false, {}));

    JsonArray errors;
    for (auto const& [directory, error] : application.extension_load_errors()) {
        JsonObject serialized;
        serialized.set("directory"sv, String::from_utf8_with_replacement_character(directory));
        serialized.set("error"sv, error);
        errors.must_append(move(serialized));
    }

    JsonObject message;
    message.set("extensions"sv, move(extensions));
    message.set("errors"sv, move(errors));

    auto const& updater = Application::the().extension_updater();
    JsonObject update_check;
    update_check.set("checking"sv, updater.is_checking());
    update_check.set("summary"sv, updater.last_check_summary());
    if (auto last_check = updater.last_check(); last_check.has_value())
        update_check.set("lastCheck"sv, last_check->milliseconds_since_epoch());
    message.set("updateCheck"sv, move(update_check));
    async_send_message("loadExtensions"sv, move(message));
}

void ExtensionsUI::open_options_page(JsonValue const& data)
{
    if (!data.is_string() || !has_client())
        return;

    Application::the().open_extension_options_page(data.as_string());
}

void ExtensionsUI::set_extension_enabled(JsonValue const& data)
{
    if (!data.is_object())
        return;
    auto id = data.as_object().get_string("id"sv);
    auto enabled = data.as_object().get_bool("enabled"sv);
    if (!id.has_value() || !enabled.has_value())
        return;

    if (auto result = Application::the().set_extension_enabled(*id, *enabled); result.is_error())
        report_failure(*enabled ? "turn on"sv : "turn off"sv, *id, result.error());
    load_extensions();
}

void ExtensionsUI::set_extension_file_access(JsonValue const& data)
{
    if (!data.is_object())
        return;
    auto id = data.as_object().get_string("id"sv);
    auto allowed = data.as_object().get_bool("allowed"sv);
    if (!id.has_value() || !allowed.has_value())
        return;

    if (auto result = Application::the().set_extension_file_access(*id, *allowed); result.is_error())
        report_failure(*allowed ? "allow access to file URLs for"sv : "take access to file URLs from"sv, *id, result.error());
    load_extensions();
}

void ExtensionsUI::set_extension_allowed_in_private(JsonValue const& data)
{
    if (!data.is_object())
        return;
    auto id = data.as_object().get_string("id"sv);
    auto allowed = data.as_object().get_bool("allowed"sv);
    if (!id.has_value() || !allowed.has_value())
        return;

    if (auto result = Application::the().set_extension_allowed_in_private(*id, *allowed); result.is_error())
        report_failure(*allowed ? "allow private browsing for"sv : "take private browsing from"sv, *id, result.error());
    load_extensions();
}

void ExtensionsUI::remove_extension(JsonValue const& data)
{
    if (!data.is_string())
        return;

    if (auto result = Application::the().remove_extension(data.as_string()); result.is_error())
        report_failure("remove"sv, data.as_string(), result.error());
    load_extensions();
}

void ExtensionsUI::reload_extension(JsonValue const& data)
{
    if (!data.is_string())
        return;

    if (auto result = Application::the().reload_extension(data.as_string()); result.is_error())
        report_failure("reload"sv, data.as_string(), result.error());
    load_extensions();
}

void ExtensionsUI::retry_extension_load(JsonValue const& data)
{
    if (!data.is_string())
        return;

    // A failure shows as the folder's new reason, in the list of extensions that could not be loaded.
    (void)Application::the().retry_extension_load(data.as_string().to_byte_string());
    load_extensions();
}

void ExtensionsUI::install_extension(bool package)
{
    if (!has_client())
        return;

    Application::the().ask_user_for_extension_path(package)->when_resolved([weak_this = make_weak_ptr<ExtensionsUI>(), package](ByteString const& path) {
        auto on_complete = [weak_this, path](ErrorOr<void> result) {
            auto self = weak_this.strong_ref();
            if (!self)
                return;
            if (result.is_error()) {
                JsonObject message;
                message.set("directory"sv, String::from_utf8_with_replacement_character(path));
                message.set("error"sv, MUST(String::formatted("{}", result.error())));
                self->async_send_message("installFailed"sv, move(message));
            }
            self->load_extensions();
        };
        if (package)
            Application::the().install_extension_package(path, {}, move(on_complete));
        else
            Application::the().install_unpacked_extension(path, move(on_complete));
    });
}

void ExtensionsUI::install_from_web_store(JsonValue const& data)
{
    if (!data.is_string() || !has_client())
        return;

    auto link = data.as_string();
    auto report = [weak_this = make_weak_ptr<ExtensionsUI>(), link](StringView name, Optional<String> error) {
        auto self = weak_this.strong_ref();
        if (!self)
            return;
        JsonObject message;
        message.set("directory"sv, link);
        if (error.has_value())
            message.set("error"sv, *error);
        self->async_send_message(name, move(message));
        self->load_extensions();
    };

    auto id = extension_id_from_web_store_link(link);
    if (!id.has_value()) {
        report("installFailed"sv, "That is not a Chrome Web Store link or extension ID"_string);
        return;
    }
    report("installStarted"sv, {});
    Application::the().extension_updater().install_from_web_store(*id, [report = move(report)](ErrorOr<void> result) {
        if (result.is_error())
            report("installFailed"sv, MUST(String::formatted("{}", result.error())));
        else
            report("installFinished"sv, {});
    });
}

// NB: The page only asks for the native prompt, which alone approves the update, so a page made to run script here can
//     at most show the prompt, and only after a click on it.
void ExtensionsUI::approve_extension_update(JsonValue const& data)
{
    if (!data.is_string() || !has_client())
        return;
    auto* page = client().page(page_id());
    if (!page || !page->consume_transient_user_activation())
        return;

    auto result = Application::the().confirm_extension_update(data.as_string(), [weak_this = make_weak_ptr<ExtensionsUI>(), id = data.as_string()](ErrorOr<void> result) {
        auto self = weak_this.strong_ref();
        if (!self)
            return;
        if (result.is_error())
            self->report_failure("update"sv, id, result.error());
        self->load_extensions();
    });
    if (result.is_error())
        report_failure("update"sv, data.as_string(), result.error());
}

void ExtensionsUI::forget_extension_folder(JsonValue const& data)
{
    if (!data.is_string())
        return;

    Application::the().forget_extension_folder(data.as_string());
    load_extensions();
}

void ExtensionsUI::revoke_extension_permission(JsonValue const& data)
{
    if (!data.is_object())
        return;
    auto const& object = data.as_object();
    auto id = object.get_string("id"sv);
    auto kind = object.get_string("kind"sv);
    auto value = object.get_string("value"sv);
    if (!id.has_value() || !kind.has_value() || !value.has_value())
        return;

    ExtensionPermissions revoked;
    if (*kind == "permission"sv)
        revoked.permissions.append(*value);
    else if (*kind == "origin"sv)
        revoked.origins.append(*value);
    else
        return;

    // NB: Every open page is drawn again when the grants change. This one is also drawn when nothing did, such as when
    //     the extension had already given the permission up.
    Application::the().extension_host().revoke_granted_permissions(*id, revoked);
    load_extensions();
}

void ExtensionsUI::set_extension_shortcut(JsonValue const& data)
{
    if (!data.is_object())
        return;
    auto const& object = data.as_object();
    auto id = object.get_string("id"sv);
    auto command = object.get_string("command"sv);
    if (!id.has_value() || !command.has_value())
        return;

    // The page names the keys the user held, as the profile keeps them; null takes the shortcut away.
    Optional<ExtensionShortcut> shortcut;
    Optional<String> failure;
    if (auto text = object.get_string("shortcut"sv); text.has_value()) {
        shortcut = parse_stored_shortcut(*text, current_shortcut_platform());
        if (!shortcut.has_value())
            failure = current_shortcut_platform() == ShortcutPlatform::MacOS
                ? "Hold Command, Control or Option with a letter, a digit or one of a few other keys"_string
                : "Hold Ctrl or Alt (but not both) with a letter, a digit or one of a few other keys"_string;
    }
    if (!failure.has_value())
        failure = Application::the().set_extension_shortcut(*id, *command, shortcut);

    if (failure.has_value()) {
        JsonObject message;
        message.set("id"sv, *id);
        message.set("command"sv, *command);
        message.set("error"sv, failure.release_value());
        async_send_message("shortcutFailed"sv, move(message));
    }
    load_extensions();
}

void ExtensionsUI::report_failure(StringView action, String const& extension_id, Error const& error)
{
    JsonObject message;
    message.set("id"sv, extension_id);
    message.set("error"sv, MUST(String::formatted("Could not {} the extension: {}", action, error)));
    async_send_message("extensionActionFailed"sv, move(message));
}

}
