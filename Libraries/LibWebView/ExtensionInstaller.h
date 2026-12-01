/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <LibWebView/Export.h>
#include <LibWebView/Extensions.h>

// Whether a package or folder may become an installed extension, decided the same way for every way one can: Load
// Unpacked, --load-extension, Install from File, the Chrome Web Store, updates, and loading an installed extension again.
namespace WebView {

// What the browser is asked to do with an extension's files.
enum class InstallRequest : u8 {
    // Install them, as the user asked: Load Unpacked, --load-extension, Install from File, or Add from Web Store.
    Install,
    // Install them over an installed extension, as a newer version the updater downloaded.
    Update,
    // Load an installed extension again from its folder: Reload, turning it on, Try Again, or runtime.reload().
    Reload,
};

// What installing them would be.
enum class InstallKind : u8 {
    // An extension that is not installed.
    Fresh,
    // A newer version of an installed package.
    Update,
    // The same version of an installed package again, which may have other files.
    Reinstall,
    // A folder the user installed, or that --load-extension names, again: it is the user's own code, whose version may
    // go down as well as up.
    DeveloperReload,
    // An installed package, again from the files it was installed with.
    Reload,
};

struct InstallDecision {
    InstallKind kind { InstallKind::Fresh };
    // The permissions and host permissions the user is to be asked for before it is installed, of those that Chromium
    // warns of: all of them for a new extension, and those it would gain for another version of one.
    ExtensionPermissions needs_approval;
};

// An extension that is installed, or that --load-extension named.
struct InstalledExtension {
    ExtensionLocation location { ExtensionLocation::Unpacked };
    ByteString directory;
    LoadedExtension const& extension;
};

// The files that would be installed: loaded from where they are, with the location they come from, and the directory
// they would be installed in, which for a package is where the browser unpacks it.
struct StagedExtension {
    LoadedExtension const& extension;
    ExtensionLocation location { ExtensionLocation::Unpacked };
    ByteString directory;
    // The version an update manifest said the package has, which it must have.
    Optional<String> expected_version;
};

// What the user is told when asked whether to install an extension.
struct ExtensionInstallPrompt {
    // Its name, as the browser shows text extensions give.
    String name;
    String id;
    String version;
    // The version installed, if this is another version of an installed extension.
    Optional<String> installed_version;
    // Where it comes from.
    String source;
    // What it may do that Chromium warns of, or would gain, for another version.
    Vector<String> warnings;
};

// Decides whether the staged files may become the extension of their ID, which installed is, if there is one, and as
// what. Nothing here installs, enables or turns on anything: an extension the user turned off stays off.
WEBVIEW_API ErrorOr<InstallDecision> decide_install(Optional<InstalledExtension const&>, StagedExtension const&, InstallRequest);

}
