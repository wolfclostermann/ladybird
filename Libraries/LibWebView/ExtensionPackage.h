/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteBuffer.h>
#include <AK/ByteString.h>
#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <LibWebView/Extensions.h>
#include <LibWebView/Forward.h>

// Packed extensions: .crx files (CRX3, as Chromium makes them) and plain .zip archives of an extension's folder.
namespace WebView {

struct CrxContents {
    // The developer's public key (a DER SubjectPublicKeyInfo), from which the extension's ID derives.
    ByteBuffer public_key;
    // The zip archive within the file.
    ReadonlyBytes archive;
};

// Reads a CRX3 file and checks its signatures: https://chromium.googlesource.com/chromium/src/+/main/components/crx_file/
WEBVIEW_API ErrorOr<CrxContents> read_crx(ReadonlyBytes);

// Writes the files of a zip archive into an empty directory. Only stored and deflated files are supported, and no
// file may land outside the directory. If the extension's files all sit in one folder (as in the archives made by
// zipping that folder), that folder's contents are written instead.
WEBVIEW_API ErrorOr<void> extract_zip(ReadonlyBytes, StringView directory);

// Like Chromium, an extension packed with a key has the ID that derives from the key.
WEBVIEW_API String extension_id_for_public_key(ReadonlyBytes);

// A .crx or .zip file unpacked beside the folder it would be installed in, so that what it is can be looked at first.
struct StagedPackage {
    // The ID it would be installed as, which names its folder.
    String id;
    // CrxFile or ZipFile, as the file's contents tell.
    ExtensionLocation location { ExtensionLocation::ZipFile };
    ByteString staging_directory;
    // The folder it would be installed in, by its real path.
    ByteString destination;
    // The SHA-256 digest of the file.
    ByteBuffer package_sha256;
};
// Unpacks a .crx or .zip file beside its folder within the given directory, as unpack_extension_package() would, once its
// files load as an extension.
WEBVIEW_API ErrorOr<StagedPackage> stage_extension_package(StringView package_path, StringView packages_directory);
// Puts the unpacked files in place of what was installed in their folder, and returns the folder.
WEBVIEW_API ErrorOr<ByteString> commit_staged_package(StagedPackage const&);
WEBVIEW_API void discard_staged_package(StagedPackage const&);

// Unpacks a .crx or .zip file into a folder of its own within the given directory, and returns that folder, whose name
// the browser takes as the extension's ID. A .crx file's folder is named after the ID its key proves, which is written
// into its manifest as "key", as Chromium does. A .zip file's is named after a new random ID each time, and any "key"
// is taken out of its manifest.
// The folder replaces what was unpacked there before only once the new files load as an extension.
WEBVIEW_API ErrorOr<ByteString> unpack_extension_package(StringView package_path, StringView packages_directory);

}
