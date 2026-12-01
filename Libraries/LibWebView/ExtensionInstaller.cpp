/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebView/ExtensionInstaller.h>
#include <LibWebView/ExtensionUpdater.h>

namespace WebView {

static bool is_signed_package(ExtensionLocation location)
{
    return location == ExtensionLocation::WebStore || location == ExtensionLocation::CrxFile;
}

static bool is_users_folder(ExtensionLocation location)
{
    return location == ExtensionLocation::Unpacked || location == ExtensionLocation::CommandLine;
}

// What a new extension asks for that Chromium warns of.
static ExtensionPermissions permissions_to_approve(LoadedExtension const& extension)
{
    LoadedExtension nothing_held;
    return permissions_added_by_update(nothing_held, extension);
}

ErrorOr<InstallDecision> decide_install(Optional<InstalledExtension const&> installed, StagedExtension const& staged, InstallRequest request)
{
    auto const& extension = staged.extension;
    if (staged.expected_version.has_value() && *staged.expected_version != extension.version)
        return Error::from_string_literal("The package is not the version it was said to be");

    if (!installed.has_value()) {
        if (request != InstallRequest::Install)
            return Error::from_string_literal("The extension is not installed");
        // NB: Like Chromium, a folder that --load-extension names is the developer's own, and is not asked about.
        if (staged.location == ExtensionLocation::CommandLine)
            return InstallDecision { .kind = InstallKind::Fresh, .needs_approval = {} };
        return InstallDecision { .kind = InstallKind::Fresh, .needs_approval = permissions_to_approve(extension) };
    }

    // An installed extension's ID stays with where it came from: no other source or folder may take it over, nor may it
    // change its ID.
    if (installed->extension.id != extension.id)
        return Error::from_string_literal("The files are those of another extension");
    if (installed->location != staged.location || installed->directory != staged.directory)
        return Error::from_string_literal("An extension with this ID is already installed from elsewhere. Remove it first");

    if (is_users_folder(staged.location)) {
        if (request == InstallRequest::Update)
            return Error::from_string_literal("Only packages are updated");
        return InstallDecision { .kind = InstallKind::DeveloperReload, .needs_approval = {} };
    }

    auto order = compare_extension_versions(extension.version, installed->extension.version);
    switch (request) {
    case InstallRequest::Reload:
        // The installed files are loaded again as they are. Another version must come as an update or an install.
        if (order != 0)
            return Error::from_string_literal("The files of the extension are not those of the version installed");
        return InstallDecision { .kind = InstallKind::Reload, .needs_approval = {} };
    case InstallRequest::Update:
        if (!is_signed_package(staged.location))
            return Error::from_string_literal("Only signed packages are updated");
        if (order <= 0)
            return Error::from_string_literal("The update is not a newer version of the extension");
        return InstallDecision { .kind = InstallKind::Update, .needs_approval = permissions_added_by_update(installed->extension, extension) };
    case InstallRequest::Install:
        if (order < 0)
            return Error::from_string_literal("A newer version of the extension is installed already");
        return InstallDecision {
            .kind = order == 0 ? InstallKind::Reinstall : InstallKind::Update,
            .needs_approval = permissions_added_by_update(installed->extension, extension),
        };
    }
    VERIFY_NOT_REACHED();
}

}
