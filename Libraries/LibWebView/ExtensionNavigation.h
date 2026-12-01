/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <LibURL/URL.h>
#include <LibWebView/Export.h>
#include <LibWebView/Extensions.h>
#include <LibWebView/LocalFileRoot.h>
#include <LibWebView/NavigationInitiator.h>

// Where the URLs an extension asks the browser to open may go: tabs.create, tabs.update, windows.create and
// search.query take a URL from the extension, and each of them opens it only through an ExtensionNavigation.
namespace WebView {

enum class ExtensionNavigationVerdict : u8 {
    Allowed,
    // A javascript: URL, which would run the extension's script in whatever the tab shows.
    JavaScript,
    // An about: page other than about:blank, such as about:settings, whose page talks to the browser.
    PrivilegedAbout,
    // A file: URL, which the extension may open only if the user lets it reach local files.
    File,
    // A page of another extension, which that extension does not make accessible to this one.
    OtherExtension,
    // Any other scheme: view-source:, resource:, blob: of another origin, mailto: and other external protocols.
    Scheme,
};

using ExtensionWithID = Function<LoadedExtension const*(StringView id)>;

// Whether an extension may open a URL in a tab, by its own choice, as Chromium decides for its API based navigations:
// its own pages, those other extensions make accessible to it, web pages, about:blank and data: URLs, and file: URLs
// if it may reach them. Nothing that runs script in the page a tab shows, nor any of the browser's own pages.
// https://source.chromium.org/chromium/chromium/src/+/main:chrome/browser/extensions/api/tabs/tabs_api.cc (PrepareURLForNavigation)
WEBVIEW_API ExtensionNavigationVerdict classify_extension_navigation(LoadedExtension const&, URL::URL const&, ExtensionWithID const&);

// Whether the user let an extension reach file: URLs, as Chromium's "Allow access to file URLs" does.
WEBVIEW_API bool extension_may_access_file_urls(LoadedExtension const&);

// A URL that an extension may open, as classify_extension_navigation() allows. Every extension API that opens a URL the
// extension chose makes one of these, which is the only way it has to load that URL.
class WEBVIEW_API ExtensionNavigation {
public:
    // A URL as the extension gave it: absolute, or relative to the extension's root. The error is the one to give the
    // extension, in Chromium's words where Chromium has them.
    static ErrorOr<ExtensionNavigation, String> create(LoadedExtension const&, StringView url, ExtensionWithID const&);
    static ErrorOr<ExtensionNavigation, String> create(LoadedExtension const&, URL::URL, ExtensionWithID const&);

    URL::URL const& url() const { return m_url; }
    NavigationInitiator::Extension initiator() const { return { m_extension_id }; }
    // The origin and base URL of the extension, which starts the navigation as a document of its own would.
    URL::Origin initiator_origin() const;
    URL::URL initiator_base_url() const;
    // What the navigation may read of local files: a file: URL, which only an extension that may reach file: URLs
    // opens, reads only that file, never the folder around it as a file the user chose does. Nothing else does.
    LocalFileAccess local_file_access() const;

private:
    ExtensionNavigation(URL::URL url, String extension_id)
        : m_url(move(url))
        , m_extension_id(move(extension_id))
    {
    }

    URL::URL m_url;
    String m_extension_id;
};

}
