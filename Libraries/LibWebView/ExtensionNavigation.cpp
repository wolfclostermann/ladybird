/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibURL/Origin.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Extensions/ResourcePath.h>
#include <LibWebView/ExtensionNavigation.h>

namespace WebView {

bool extension_may_access_file_urls(LoadedExtension const& extension)
{
    return extension_access_of(extension).file_access;
}

static URL::Origin origin_of_extension(LoadedExtension const& extension)
{
    return URL::Parser::basic_parse(MUST(String::formatted("chrome-extension://{}/", extension.id)))->origin();
}

ExtensionNavigationVerdict classify_extension_navigation(LoadedExtension const& extension, URL::URL const& url, ExtensionWithID const& extension_with_id)
{
    // NB: The URL parser has lowercased the scheme and taken out the tabs and newlines in it, so "JAVA\tSCRIPT:" is a
    //     javascript: URL here.
    auto const& scheme = url.scheme();

    if (scheme == "javascript"sv)
        return ExtensionNavigationVerdict::JavaScript;

    // Every about: page but about:blank is one of the browser's own, some of which talk to it through ladybird.sendMessage().
    // NB: This takes no list of those pages, so that a page missing from one can't slip through. The path is compared as
    //     it is spelled, as the URL standard matches about:blank, so "about:%62lank" and "about:BLANK" are refused too.
    if (scheme == "about"sv)
        return url.serialize_path() == "blank"sv ? ExtensionNavigationVerdict::Allowed : ExtensionNavigationVerdict::PrivilegedAbout;

    if (scheme == "chrome-extension"sv) {
        // NB: The host of a chrome-extension: URL is opaque, so keeps its case. An ID in capitals is no extension's.
        auto id = url.host().has_value() ? url.host()->serialize() : String {};
        if (id == extension.id)
            return ExtensionNavigationVerdict::Allowed;

        auto const* other = extension_with_id(id);
        auto path = Web::Extensions::ResourcePath::from_url_path(url.serialize_path());
        if (other && path.has_value() && is_web_accessible(*other, *path, origin_of_extension(extension)))
            return ExtensionNavigationVerdict::Allowed;
        return ExtensionNavigationVerdict::OtherExtension;
    }

    if (scheme == "file"sv)
        return extension_may_access_file_urls(extension) ? ExtensionNavigationVerdict::Allowed : ExtensionNavigationVerdict::File;

    if (scheme.is_one_of("http"sv, "https"sv))
        return ExtensionNavigationVerdict::Allowed;

    // A data: URL makes a document of an opaque origin, which Vimium opens to search in a new tab.
    if (scheme == "data"sv)
        return ExtensionNavigationVerdict::Allowed;

    // A blob: URL that the extension's own pages made.
    // NB: The URL standard gives blob: URLs of chrome-extension: URLs an opaque origin, so the URL inside is compared.
    if (scheme == "blob"sv) {
        auto inner = URL::Parser::basic_parse(url.serialize_path());
        if (inner.has_value() && inner->scheme() == "chrome-extension"sv && inner->host().has_value() && inner->host()->serialize() == extension.id)
            return ExtensionNavigationVerdict::Allowed;
    }

    return ExtensionNavigationVerdict::Scheme;
}

ErrorOr<ExtensionNavigation, String> ExtensionNavigation::create(LoadedExtension const& extension, StringView url_string, ExtensionWithID const& extension_with_id)
{
    // A relative URL is relative to the extension's root.
    auto base = URL::Parser::basic_parse(MUST(String::formatted("chrome-extension://{}/", extension.id)));
    auto url = URL::Parser::basic_parse(url_string, base.value());
    if (!url.has_value())
        return MUST(String::formatted("Invalid url: \"{}\"", url_string));
    return create(extension, url.release_value(), extension_with_id);
}

ErrorOr<ExtensionNavigation, String> ExtensionNavigation::create(LoadedExtension const& extension, URL::URL url, ExtensionWithID const& extension_with_id)
{
    switch (classify_extension_navigation(extension, url, extension_with_id)) {
    case ExtensionNavigationVerdict::Allowed:
        return ExtensionNavigation { move(url), extension.id };
    case ExtensionNavigationVerdict::JavaScript:
        return "JavaScript URLs are not allowed in API based extension navigations. Use chrome.scripting.executeScript instead."_string;
    case ExtensionNavigationVerdict::PrivilegedAbout:
        return MUST(String::formatted("Cannot navigate to {}", url.serialize()));
    case ExtensionNavigationVerdict::File:
        return "Cannot navigate to a file: URL without access to file URLs"_string;
    case ExtensionNavigationVerdict::OtherExtension:
        return "Cannot navigate to a page of another extension that it does not make web accessible"_string;
    case ExtensionNavigationVerdict::Scheme:
        return MUST(String::formatted("Cannot navigate to {}: URLs", url.scheme()));
    }
    VERIFY_NOT_REACHED();
}

URL::URL ExtensionNavigation::initiator_base_url() const
{
    return URL::Parser::basic_parse(MUST(String::formatted("chrome-extension://{}/", m_extension_id))).release_value();
}

URL::Origin ExtensionNavigation::initiator_origin() const
{
    return initiator_base_url().origin();
}

LocalFileAccess ExtensionNavigation::local_file_access() const
{
    // NB: The root names the file by the path the URL gives. A file that path does not name canonically, as through a
    //     symbolic link, is not covered by it, and is not read.
    if (m_url.scheme() == "file"sv)
        return Vector { LocalFileRoot { m_url.file_path(), LocalFileRoot::Scope::File } };
    return Empty {};
}

}
