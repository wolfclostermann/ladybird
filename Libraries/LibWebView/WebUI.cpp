/*
 * Copyright (c) 2025, Tim Flynn <trflynn89@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NeverDestroyed.h>
#include <LibIPC/Transport.h>
#include <LibIPC/TransportHandle.h>
#include <LibWebView/CanonicalDocument.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebContentPage.h>
#include <LibWebView/WebUI.h>
#include <LibWebView/WebUI/AboutUI.h>
#include <LibWebView/WebUI/ApplicationWebUI.h>
#include <LibWebView/WebUI/CertificateUI.h>
#include <LibWebView/WebUI/CrashReportsUI.h>
#include <LibWebView/WebUI/ExtensionsUI.h>
#include <LibWebView/WebUI/SettingsUI.h>
#include <LibWebView/WebUI/SupportUI.h>

namespace WebView {

static constexpr auto s_pages = to_array<WebUI::Page>({
    { "about"sv, "About URLs"sv, WebUI::PageType::Dynamic },
    { "certificate"sv, "Certificate Warning"sv, WebUI::PageType::Dynamic },
    { "crashes"sv, "Crash Reports"sv, WebUI::PageType::Dynamic },
    { "extensions"sv, "Extensions"sv, WebUI::PageType::Dynamic },
    { "licenses"sv, "Licenses"sv, WebUI::PageType::Static },
    { "newtab"sv, "New Tab"sv, WebUI::PageType::Static },
    { "settings"sv, "Settings"sv, WebUI::PageType::Dynamic },
    { "support"sv, "Support"sv, WebUI::PageType::Dynamic },
    { "welcome"sv, "Welcome"sv, WebUI::PageType::Dynamic },
});

struct ApplicationPage {
    String host;
    String title;
    WebUIInterfaceActivations interfaces;
};

static Vector<ApplicationPage>& application_pages()
{
    static NeverDestroyed<Vector<ApplicationPage>> s_application_pages;
    return *s_application_pages;
}

Vector<WebUI::Page> WebUI::pages()
{
    Vector<Page> pages;
    pages.ensure_capacity(s_pages.size() + application_pages().size());
    for (auto const& page : s_pages)
        pages.unchecked_append(page);
    for (auto const& page : application_pages())
        pages.unchecked_append({ page.host, page.title, PageType::Application });
    return pages;
}

Optional<WebUI::Page> WebUI::page_for_host(StringView host)
{
    for (auto const& page : s_pages) {
        if (page.host == host)
            return page;
    }
    for (auto const& page : application_pages()) {
        if (page.host == host)
            return Page { page.host, page.title, PageType::Application };
    }
    return {};
}

void WebUI::add_application_page(String host, String title, WebUIInterfaceActivations interfaces)
{
    if (!page_for_host(host).has_value())
        application_pages().append({ move(host), move(title), move(interfaces) });
}

WebUIInterfaceActivations const* WebUI::application_page_interfaces(StringView host)
{
    for (auto const& page : application_pages()) {
        if (page.host == host)
            return &page.interfaces;
    }
    return nullptr;
}

// The document a page shows in its tab, which is the one a WebUI is made for.
static CanonicalDocument const* top_level_document_of(WebContentPage const& page)
{
    if (!page.has_traversable())
        return nullptr;
    auto const& top_level_traversable = page.traversable().top_level_traversable();
    if (!top_level_traversable.active_session_history_entry() || !page.hosts_active_document_of(top_level_traversable))
        return nullptr;
    return &top_level_traversable.active_document();
}

template<typename WebUIType>
static ErrorOr<NonnullRefPtr<WebUIType>> create_web_ui(WebContentClient& client, Web::PageId page_id, String host)
{
    VERIFY(page_id > 0);

    auto paired = TRY(IPC::Transport::create_paired());
    auto handle = move(paired.remote_handle);

    auto web_ui = WebUIType::create(client, page_id, move(paired.local), move(host));
    client.async_connect_to_web_ui(page_id, move(handle));

    return web_ui;
}

ErrorOr<RefPtr<WebUI>> WebUI::create(WebContentClient& client, Web::PageId page_id, String host)
{
    auto page = page_for_host(host);
    if (!page.has_value() || page->type == PageType::Static)
        return nullptr;

    RefPtr<WebUI> web_ui;

    if (page->type == PageType::Application)
        web_ui = TRY(create_web_ui<ApplicationWebUI>(client, page_id, move(host)));
    else if (page->host == "about"sv)
        web_ui = TRY(create_web_ui<AboutUI>(client, page_id, move(host)));
    else if (page->host == "certificate"sv)
        web_ui = TRY(create_web_ui<CertificateUI>(client, page_id, move(host)));
    else if (page->host == "crashes"sv)
        web_ui = TRY(create_web_ui<CrashReportsUI>(client, page_id, move(host)));
    else if (page->host == "extensions"sv)
        web_ui = TRY(create_web_ui<ExtensionsUI>(client, page_id, move(host)));
    else if (page->host.is_one_of("settings"sv, "welcome"sv))
        web_ui = TRY(create_web_ui<SettingsUI>(client, page_id, move(host)));
    else if (page->host == "support"sv)
        web_ui = TRY(create_web_ui<SupportUI>(client, page_id, move(host)));

    VERIFY(web_ui);
    if (auto* page = client.page(page_id)) {
        if (auto const* document = top_level_document_of(*page); document && document->web_ui_host() == web_ui->host())
            web_ui->m_document_id = document->id();
    }
    web_ui->register_interfaces();

    return web_ui;
}

WebUI::WebUI(WebContentClient& client, Web::PageId page_id, NonnullOwnPtr<IPC::Transport> transport, String host)
    : IPC::ConnectionToServer<WebUIClientEndpoint, WebUIServerEndpoint>(*this, move(transport))
    , m_client(client)
    , m_page_id(page_id)
    , m_host(move(host))
{
}

WebUI::~WebUI() = default;

void WebUI::die()
{
    if (auto client = m_client.strong_ref())
        if (auto* page = client->page(m_page_id))
            page->web_ui_disconnected({}, *this);
}

void WebUI::register_interface(String name, WebUIActivation activation, Interface interface)
{
    auto result = m_interfaces.set(move(name), { activation, move(interface) });
    VERIFY(result == HashSetResult::InsertedNewEntry);
}

// NB: The page's script may send any message, whether or not the user did anything, and script that a page of the
//     browser's should never run may run in it. So only input that the UI process delivered to the WebUI's document
//     lets a message change what only the user may change. Test mode and the internals object can't give that input.
bool WebUI::has_activation_for(StringView name, WebUIActivation activation)
{
    auto* page = client().page(page_id());
    auto const* document = page ? top_level_document_of(*page) : nullptr;
    if (!document || document->id() != m_document_id || document->web_ui_host() != m_host) {
        dbgln("Dropped message {} from about:{}, which no longer shows the document of its WebUI", name, m_host);
        return false;
    }

    switch (activation) {
    case WebUIActivation::NotNeeded:
        return true;
    case WebUIActivation::Needed:
        if (page->has_user_gesture_for_privileged_action(document->id()))
            return true;
        break;
    case WebUIActivation::Consumed:
        if (page->consume_user_gesture_for_privileged_action(document->id()))
            return true;
        break;
    }
    dbgln("Dropped message {} from about:{}, which the user's input did not ask for", name, m_host);
    return false;
}

void WebUI::received_message(String name, JsonValue data)
{
    if (!has_client())
        return;

    auto interface = m_interfaces.get(name);
    if (!interface.has_value()) {
        warnln("Received message from WebUI for unrecognized interface: {}", name);
        return;
    }

    if (!has_activation_for(name, interface->activation))
        return;

    interface->interface(move(data));
}

}
