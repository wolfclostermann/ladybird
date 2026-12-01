/*
 * Copyright (c) 2025, Tim Flynn <trflynn89@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/JsonValue.h>
#include <AK/NonnullRefPtr.h>
#include <AK/Optional.h>
#include <AK/RefPtr.h>
#include <AK/Span.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Types.h>
#include <AK/WeakPtr.h>
#include <LibIPC/ConnectionToServer.h>
#include <LibIPC/Transport.h>
#include <LibWebCommon/HTML/CrossProcessId.h>
#include <LibWebCommon/Page/PageId.h>
#include <LibWebView/Forward.h>
#include <LibWebView/WebUIActivation.h>
#include <WebContent/WebUIClientEndpoint.h>
#include <WebContent/WebUIServerEndpoint.h>

namespace WebView {

class WEBVIEW_API WebUI
    : public IPC::ConnectionToServer<WebUIClientEndpoint, WebUIServerEndpoint>
    , public WebUIClientEndpoint {
public:
    enum class PageType {
        Static,
        Dynamic,
        Application,
    };

    struct Page {
        StringView host;
        StringView title;
        PageType type;
    };

    static Vector<Page> pages();
    static Optional<Page> page_for_host(StringView);

    // Pages that the application adds are answered by the application, through an ApplicationWebUI. They take only the
    // messages given, each of which asks of the user what it is given with.
    static void add_application_page(String host, String title, WebUIInterfaceActivations);
    static WebUIInterfaceActivations const* application_page_interfaces(StringView host);

    static ErrorOr<RefPtr<WebUI>> create(WebContentClient&, Web::PageId page_id, String host);
    virtual ~WebUI();

    String const& host() const { return m_host; }
    Web::PageId page_id() const { return m_page_id; }

protected:
    WebUI(WebContentClient&, Web::PageId, NonnullOwnPtr<IPC::Transport>, String host);

    // NB: The client of a WebUI is destroyed when its process exits, which can happen before the WebUI's own
    //     connection closes. Code that can run after that checks has_client() first.
    WebContentClient& client() const { return *m_client; }
    bool has_client() const { return !m_client.is_null(); }

    using Interface = Function<void(JsonValue)>;

    virtual void register_interfaces() { }

    // Every message the page may send, and what it asks of the user. A message whose activation isn't there is dropped
    // before its interface runs, as is a message from a page that no longer shows the WebUI's document.
    void register_interface(String name, WebUIActivation, Interface);

private:
    virtual void die() override;
    virtual void received_message(String name, JsonValue data) override;

    bool has_activation_for(StringView name, WebUIActivation);

    WeakPtr<WebContentClient> m_client;
    Web::PageId m_page_id;
    String m_host;

    // The document the UI process gave the WebUI to, which the user's input must be in.
    Optional<Web::HTML::CrossProcessId> m_document_id;

    struct RegisteredInterface {
        WebUIActivation activation;
        Interface interface;
    };
    HashMap<String, RegisteredInterface> m_interfaces;
};

#define WEB_UI(WebUIType)                                                                                                                       \
public:                                                                                                                                         \
    static NonnullRefPtr<WebUIType> create(WebContentClient& client, Web::PageId page_id, NonnullOwnPtr<IPC::Transport> transport, String host) \
    {                                                                                                                                           \
        return adopt_ref(*new WebUIType(client, page_id, move(transport), move(host)));                                                         \
    }                                                                                                                                           \
                                                                                                                                                \
private:                                                                                                                                        \
    WebUIType(WebContentClient& client, Web::PageId page_id, NonnullOwnPtr<IPC::Transport> transport, String host)                              \
        : WebView::WebUI(client, page_id, move(transport), move(host))                                                                          \
    {                                                                                                                                           \
    }

}
