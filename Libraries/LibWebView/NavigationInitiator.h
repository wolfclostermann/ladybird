/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Variant.h>
#include <LibURL/Origin.h>
#include <LibWebCommon/HTML/CrossProcessId.h>

namespace Hub {

class ConnectionFromUI;

}

namespace WebView {

class Application;
class ViewImplementation;

// Who started a navigation, as the UI process knows it. The UI code path that starts a navigation says so; it is never
// read from a renderer. Policies that depend on who started a navigation read this, rather than inferring it from the
// spec's userInvolvement, from whether a navigation has a fetch client, or from which method started it.
class NavigationInitiator {
public:
    // The user, through the browser's own UI: what they typed, a bookmark, a menu. Only the browser's UI entry points
    // may say so, so that code acting for an extension or a page cannot.
    class BrowserUI {
    private:
        friend class WebView::Application;
        friend class WebView::ViewImplementation;
        friend class ::Hub::ConnectionFromUI;

        BrowserUI() = default;
    };

    // A WebDriver command.
    struct WebDriver { };

    // The DevTools client.
    struct DevTools { };

    // Moving through session history, or doing again what an entry of it did.
    struct Traversal { };

    // An extension, through the extension APIs or for its own pages.
    struct Extension {
        String id;
    };

    // A document, in a navigation its renderer started, which the UI process checked.
    struct Document {
        URL::Origin origin;
        // FIXME: Known only where the UI process looked the source document up.
        Optional<Web::HTML::CrossProcessId> document_id;
        // The WebUI the document is a page of, if it is one, as the UI process knows it.
        Optional<String> web_ui_host {};
    };

    NavigationInitiator(BrowserUI value)
        : m_value(value)
    {
    }
    NavigationInitiator(WebDriver value)
        : m_value(value)
    {
    }
    NavigationInitiator(DevTools value)
        : m_value(value)
    {
    }
    NavigationInitiator(Traversal value)
        : m_value(value)
    {
    }
    NavigationInitiator(Extension value)
        : m_value(move(value))
    {
    }
    NavigationInitiator(Document value)
        : m_value(move(value))
    {
    }

    template<typename T>
    bool has() const { return m_value.has<T>(); }

    template<typename T>
    T const* get_pointer() const { return m_value.get_pointer<T>(); }

private:
    Variant<BrowserUI, WebDriver, DevTools, Traversal, Extension, Document> m_value;
};

}
