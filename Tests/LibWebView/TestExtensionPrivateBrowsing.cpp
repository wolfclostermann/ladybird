/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "HeadlessTest.h"
#include <AK/JsonObject.h>
#include <AK/JsonParser.h>
#include <AK/LexicalPath.h>
#include <LibCore/Directory.h>
#include <LibCore/EventLoop.h>
#include <LibCore/File.h>
#include <LibCore/Socket.h>
#include <LibCore/TCPServer.h>
#include <LibCore/Timer.h>
#include <LibGfx/SystemTheme.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/Application.h>
#include <LibWebView/ContextMenuRequest.h>
#include <LibWebView/ExtensionContextMenus.h>
#include <LibWebView/ExtensionHost.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/Utilities.h>

namespace {

class TestApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(TestApplication)

public:
    explicit TestApplication(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }

    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions&, WebView::WebContentOptions&) override
    {
        browser_options.headless_mode = WebView::HeadlessMode::Test;
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::Yes;
    }
};

ErrorOr<void> write_file(ByteString const& path, StringView contents)
{
    auto file = TRY(Core::File::open(path, Core::File::OpenMode::Write | Core::File::OpenMode::Truncate));
    TRY(file->write_until_depleted(contents.bytes()));
    return {};
}

ErrorOr<ByteString> make_extension(ByteString const& parent, StringView name, StringView manifest)
{
    auto directory = LexicalPath::join(parent, name).string();
    TRY(Core::Directory::create(directory, Core::Directory::CreateDirectories::Yes));
    TRY(write_file(LexicalPath::join(directory, "manifest.json"sv).string(), manifest));
    TRY(write_file(LexicalPath::join(directory, "cs.js"sv).string(), "document.documentElement.dataset.marker = 'content script ran';"sv));
    TRY(write_file(LexicalPath::join(directory, "war.js"sv).string(), "window.war = 'loaded';"sv));
    return directory;
}

// Serves the page to every request.
class PageServer {
public:
    explicit PageServer(StringView body)
        : m_response(ByteString::formatted("HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}", body.length(), body))
    {
        m_server = MUST(Core::TCPServer::try_create());
        MUST(m_server->listen(IPv4Address { 127, 0, 0, 1 }, 0));
        m_server->on_ready_to_accept = [this] {
            auto connection = MUST(m_server->accept());
            MUST(connection->write_until_depleted(m_response.bytes()));
            m_connections.append(move(connection));
        };
    }

    URL::URL url() const { return URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/", *m_server->local_port())).release_value(); }

private:
    ByteString m_response;
    RefPtr<Core::TCPServer> m_server;
    Vector<NonnullOwnPtr<Core::TCPSocket>> m_connections;
};

// The page says in its title whether the extension's content script ran in it and whether it could load the script the
// extension makes accessible to the web.
constexpr auto page_template = R"~~~(<!DOCTYPE html><script>
addEventListener("load", () => {
    const script = document.createElement("script");
    script.src = "chrome-extension://EXTENSION_ID/war.js";
    const done = () => document.title = `${document.documentElement.dataset.marker ?? "no content script"}, war ${window.war ?? "refused"}`;
    script.onload = done;
    script.onerror = done;
    document.body.append(script);
});
</script><body>)~~~"sv;

constexpr auto manifest = R"({"manifest_version": 3, "name": "Watcher", "version": "1",
    "content_scripts": [{"matches": ["http://127.0.0.1/*"], "js": ["cs.js"], "run_at": "document_end"}],
    "web_accessible_resources": [{"resources": ["war.js"], "matches": ["<all_urls>"]}]})"sv;

constexpr auto not_allowed_manifest = R"({"manifest_version": 3, "name": "Never", "version": "1", "incognito": "not_allowed"})"sv;

}

// An extension sees nothing of private browsing until the user allows it there: its content scripts don't run in private
// tabs and pages there can't load its files. Once allowed, it runs there as in any other tab.
TEST_CASE(extensions_stay_out_of_private_browsing_until_allowed)
{
    Test::HeadlessTestEnvironment environment { "TestExtensionPrivateBrowsing"sv };

    auto watcher_directory = TRY_OR_FAIL(make_extension(environment.directory(), "watcher-ext"sv, manifest));
    auto never_directory = TRY_OR_FAIL(make_extension(environment.directory(), "never-ext"sv, not_allowed_manifest));

    // NB: A profile of the test's own keeps the user's extensions out.
    auto profile_directory = LexicalPath::join(environment.directory(), "profile"sv).string();
    auto profile_path = ByteString::formatted("--profile-path={}", profile_directory);
    auto load_watcher = ByteString::formatted("--load-extension={}", watcher_directory);
    auto load_never = ByteString::formatted("--load-extension={}", never_directory);
    StringView arguments[] = { profile_path.view(), load_watcher.view(), load_never.view() };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>(arguments));
    VERIFY(app->extensions().size() == 2);
    auto id_named = [&](StringView name) {
        for (auto const& extension : app->extensions()) {
            if (extension.name == name)
                return extension.id;
        }
        VERIFY_NOT_REACHED();
    };
    auto watcher_id = id_named("Watcher"sv);
    auto never_id = id_named("Never"sv);

    PageServer server { ByteString(page_template).replace("EXTENSION_ID"sv, watcher_id, ReplaceMode::FirstOnly) };

    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    auto theme = TRY_OR_FAIL(Gfx::load_system_theme(theme_path.string()));
    auto title_of_page_in = [&](WebView::IsPrivate is_private) {
        auto view = WebView::HeadlessWebView::create(theme, { 800, 600 }, is_private);
        Optional<Utf16String> title;
        view->on_title_change = [&](auto const& new_title) {
            if (new_title.contains(", war "sv))
                title = new_title;
        };
        view->load_from_browser_ui(server.url());
        Core::EventLoop::current().spin_until([&] { return title.has_value(); });
        return title.release_value().to_utf8_but_should_be_ported_to_utf16();
    };

    // Off by default.
    EXPECT(!app->is_extension_allowed_in_private(watcher_id));
    EXPECT(app->extension_may_see_session(watcher_id, WebView::IsPrivate::No));
    EXPECT(!app->extension_may_see_session(watcher_id, WebView::IsPrivate::Yes));

    EXPECT_EQ(title_of_page_in(WebView::IsPrivate::No), "content script ran, war loaded"sv);
    EXPECT_EQ(title_of_page_in(WebView::IsPrivate::Yes), "no content script, war refused"sv);

    // Allowed, it runs in private browsing too.
    TRY_OR_FAIL(app->set_extension_allowed_in_private(watcher_id, true));
    EXPECT(app->extension_may_see_session(watcher_id, WebView::IsPrivate::Yes));
    EXPECT_EQ(title_of_page_in(WebView::IsPrivate::Yes), "content script ran, war loaded"sv);

    // The choice is kept with the extension's record.
    auto state = TRY_OR_FAIL(Core::File::open(LexicalPath::join(WebView::Application::profile().paths().data, "Extensions"sv, "extensions.json"sv).string(), Core::File::OpenMode::Read));
    auto state_json = TRY_OR_FAIL(JsonParser::parse(TRY_OR_FAIL(state->read_until_eof())));
    auto watcher_record = state_json.as_object().get_object("extensions"sv)->get_object(watcher_id);
    VERIFY(watcher_record.has_value());
    EXPECT_EQ(watcher_record->get_bool("allowed_in_private"sv), true);

    // And it can be taken back.
    TRY_OR_FAIL(app->set_extension_allowed_in_private(watcher_id, false));
    EXPECT_EQ(title_of_page_in(WebView::IsPrivate::Yes), "no content script, war refused"sv);

    // An extension whose manifest keeps it out of private browsing can't be allowed there.
    EXPECT(app->set_extension_allowed_in_private(never_id, true).is_error());
    EXPECT(!app->is_extension_allowed_in_private(never_id));
    EXPECT(app->set_extension_allowed_in_private("abcdefghijklmnopabcdefghijklmnop"sv, true).is_error());
}

// Private browsing shows no extension's page as a page of its own, not even one of an extension the user allowed
// there, as an extension's pages belong to the regular session, as in Chromium. A page there may frame the pages an
// extension makes accessible to the web only once the user allows the extension there.
TEST_CASE(extension_pages_stay_out_of_private_browsing)
{
    Test::HeadlessTestEnvironment environment { "TestExtensionPrivateBrowsing"sv };

    auto directory = TRY_OR_FAIL(make_extension(environment.directory(), "pages-ext"sv, R"({"manifest_version": 3, "name": "Pages", "version": "1",
        "web_accessible_resources": [{"resources": ["frame.html", "frame.js"], "matches": ["<all_urls>"]}]})"sv));
    TRY_OR_FAIL(write_file(LexicalPath::join(directory, "page.html"sv).string(), "<!DOCTYPE html><title>extension page</title>"sv));
    TRY_OR_FAIL(write_file(LexicalPath::join(directory, "frame.html"sv).string(), "<!DOCTYPE html><script src=\"frame.js\"></script>"sv));
    TRY_OR_FAIL(write_file(LexicalPath::join(directory, "frame.js"sv).string(), "parent.postMessage(\"frame loaded\", \"*\");"sv));

    auto profile_directory = LexicalPath::join(environment.directory(), "profile"sv).string();
    auto profile_path = ByteString::formatted("--profile-path={}", profile_directory);
    auto load_pages = ByteString::formatted("--load-extension={}", directory);
    StringView arguments[] = { profile_path.view(), load_pages.view() };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>(arguments));
    VERIFY(app->extensions().size() == 1);
    auto id = app->extensions().first().id;
    auto page_url = URL::Parser::basic_parse(ByteString::formatted("chrome-extension://{}/page.html", id)).release_value();

    PageServer server { ByteString::formatted(R"~~~(<!DOCTYPE html><script>
let loaded = false;
addEventListener("message", event => {{ loaded = event.data === "frame loaded"; }});
</script><iframe src="chrome-extension://{}/frame.html" onload="setTimeout(() => document.title = loaded ? 'frame loaded' : 'frame refused', 200)"></iframe>)~~~",
        id) };

    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    auto theme = TRY_OR_FAIL(Gfx::load_system_theme(theme_path.string()));
    auto title_of = [&](URL::URL const& url, WebView::IsPrivate is_private) {
        auto view = WebView::HeadlessWebView::create(theme, { 800, 600 }, is_private);
        Optional<String> title;
        bool finished = false;
        view->on_title_change = [&](auto const& new_title) {
            auto text = new_title.to_utf8_but_should_be_ported_to_utf16();
            if (text.is_one_of("extension page"sv, "frame loaded"sv, "frame refused"sv))
                title = move(text);
        };
        // NB: A page that isn't shown has no title of its own, so a little while after its load finishes, it won't.
        bool waited = false;
        auto timer = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(500), [&] { waited = true; });
        view->on_load_finish = [&](URL::URL const&) {
            if (!finished)
                timer->start();
            finished = true;
        };
        view->load_from_browser_ui(url);
        Core::EventLoop::current().spin_until([&] { return title.has_value() || waited; });
        return title.value_or("not shown"_string);
    };

    EXPECT(app->may_load_extension_document(page_url, WebView::IsPrivate::No, WebView::Application::IsTopLevel::Yes));
    EXPECT(!app->may_load_extension_document(page_url, WebView::IsPrivate::Yes, WebView::Application::IsTopLevel::Yes));
    EXPECT(!app->may_load_extension_document(page_url, WebView::IsPrivate::Yes, WebView::Application::IsTopLevel::No));
    EXPECT(app->extension_may_open_in_session(id, page_url, WebView::IsPrivate::No));
    EXPECT(!app->extension_may_open_in_session(id, page_url, WebView::IsPrivate::Yes));
    EXPECT(!app->extension_may_open_in_session(id, server.url(), WebView::IsPrivate::Yes));

    EXPECT_EQ(title_of(page_url, WebView::IsPrivate::No), "extension page"sv);
    EXPECT_EQ(title_of(server.url(), WebView::IsPrivate::No), "frame loaded"sv);
    EXPECT_EQ(title_of(page_url, WebView::IsPrivate::Yes), "not shown"sv);
    EXPECT_EQ(title_of(server.url(), WebView::IsPrivate::Yes), "frame refused"sv);

    // Allowed there, the extension may be framed and may open web pages in private browsing, but its pages still
    // don't show as pages of their own.
    TRY_OR_FAIL(app->set_extension_allowed_in_private(id, true));
    EXPECT(!app->may_load_extension_document(page_url, WebView::IsPrivate::Yes, WebView::Application::IsTopLevel::Yes));
    EXPECT(app->may_load_extension_document(page_url, WebView::IsPrivate::Yes, WebView::Application::IsTopLevel::No));
    EXPECT(!app->extension_may_open_in_session(id, page_url, WebView::IsPrivate::Yes));
    EXPECT(app->extension_may_open_in_session(id, server.url(), WebView::IsPrivate::Yes));
    EXPECT_EQ(title_of(page_url, WebView::IsPrivate::Yes), "not shown"sv);
    EXPECT_EQ(title_of(server.url(), WebView::IsPrivate::Yes), "frame loaded"sv);
}

// An extension the user didn't allow in private browsing sees nothing of its tabs: tabs.query leaves them out, tabs.get
// and chrome.scripting don't find them, and no event tells of them. Once allowed, it sees them, as incognito tabs.
TEST_CASE(extensions_see_private_tabs_only_once_allowed)
{
    Test::HeadlessTestEnvironment environment { "TestExtensionPrivateBrowsing"sv };

    auto directory = TRY_OR_FAIL(make_extension(environment.directory(), "tabs-ext"sv, R"({"manifest_version": 3, "name": "Tabs", "version": "1",
        "permissions": ["tabs", "webNavigation", "scripting"], "host_permissions": ["http://127.0.0.1/*"]})"sv));
    // The page tells in its title the tabs that events told it of, and the tabs it can find. With ?probe=<id>, it tells
    // what tabs.get and chrome.scripting give for the tab instead.
    TRY_OR_FAIL(write_file(LexicalPath::join(directory, "watch.html"sv).string(), "<!DOCTYPE html><script src=\"watch.js\"></script>"sv));
    TRY_OR_FAIL(write_file(LexicalPath::join(directory, "watch.js"sv).string(), R"~~~(
const probe = new URLSearchParams(location.search).get("probe");
const attempt = promise => promise.then(value => value, error => "error");
if (probe !== null) {
    const id = Number(probe);
    Promise.all([
        attempt(chrome.tabs.get(id).then(tab => `tab incognito=${tab.incognito}`)),
        attempt(chrome.scripting.executeScript({ target: { tabId: id }, func: () => "ran" }).then(results => results[0].result)),
    ]).then(results => document.title = "probe " + results.join(", "));
} else {
    const told = new Set();
    const report = async () => {
        const tabs = await chrome.tabs.query({});
        document.title = JSON.stringify({ told: [...told].sort(), tabs: tabs.map(tab => [tab.id, tab.incognito]) });
    };
    const tell = id => { told.add(id); report(); };
    chrome.tabs.onCreated.addListener(tab => tell(tab.id));
    chrome.tabs.onUpdated.addListener(id => tell(id));
    chrome.tabs.onActivated.addListener(info => tell(info.tabId));
    chrome.webNavigation.onCommitted.addListener(details => tell(details.tabId));
    chrome.webNavigation.onCompleted.addListener(details => tell(details.tabId));
    report();
}
)~~~"sv));

    auto profile_directory = LexicalPath::join(environment.directory(), "profile"sv).string();
    auto profile_path = ByteString::formatted("--profile-path={}", profile_directory);
    auto load_tabs = ByteString::formatted("--load-extension={}", directory);
    StringView arguments[] = { profile_path.view(), load_tabs.view() };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>(arguments));
    VERIFY(app->extensions().size() == 1);
    auto id = app->extensions().first().id;

    PageServer server { "<!DOCTYPE html><title>web page</title>"sv };

    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    auto theme = TRY_OR_FAIL(Gfx::load_system_theme(theme_path.string()));

    auto open_web_page = [&](WebView::IsPrivate is_private) {
        auto view = WebView::HeadlessWebView::create(theme, { 800, 600 }, is_private);
        bool loaded = false;
        view->on_load_finish = [&](URL::URL const&) { loaded = true; };
        view->load_from_browser_ui(server.url());
        Core::EventLoop::current().spin_until([&] { return loaded; });
        view->on_load_finish = nullptr;
        return view;
    };
    auto watch_url = [&](StringView query) {
        return URL::Parser::basic_parse(ByteString::formatted("chrome-extension://{}/watch.html{}", id, query)).release_value();
    };
    auto probe = [&](u64 tab_id) {
        auto view = WebView::HeadlessWebView::create(theme, { 800, 600 });
        Optional<String> title;
        view->on_title_change = [&](auto const& new_title) {
            auto text = new_title.to_utf8_but_should_be_ported_to_utf16();
            if (text.starts_with_bytes("probe "sv))
                title = move(text);
        };
        view->load_from_browser_ui(watch_url(ByteString::formatted("?probe={}", tab_id)));
        Core::EventLoop::current().spin_until([&] { return title.has_value(); });
        return title.release_value();
    };

    // The page watches from a regular tab. A private tab opens and loads, then a regular one, whose last event comes
    // after every event of the private tab.
    auto watcher = WebView::HeadlessWebView::create(theme, { 800, 600 });
    Optional<JsonObject> report;
    watcher->on_title_change = [&](auto const& new_title) {
        if (auto json = JsonParser::parse(new_title.to_utf8_but_should_be_ported_to_utf16()); !json.is_error() && json.value().is_object())
            report = json.value().as_object();
    };
    watcher->load_from_browser_ui(watch_url(""sv));
    Core::EventLoop::current().spin_until([&] { return report.has_value(); });

    auto private_tab = open_web_page(WebView::IsPrivate::Yes);
    auto regular_tab = open_web_page(WebView::IsPrivate::No);
    auto private_id = static_cast<i64>(private_tab->view_id());
    auto regular_id = static_cast<i64>(regular_tab->view_id());
    auto told_of = [&](i64 tab_id) {
        return any_of(report->get_array("told"sv)->values(), [&](auto const& told) { return told.template get_integer<i64>() == tab_id; });
    };
    auto found = [&](i64 tab_id) -> Optional<bool> {
        for (auto const& tab : report->get_array("tabs"sv)->values()) {
            if (tab.as_array().at(0).get_integer<i64>() == tab_id)
                return tab.as_array().at(1).as_bool();
        }
        return {};
    };
    Core::EventLoop::current().spin_until([&] { return told_of(regular_id) && found(regular_id).has_value(); });
    EXPECT(!told_of(private_id));
    EXPECT(!found(private_id).has_value());
    EXPECT_EQ(probe(private_id), "probe error, error"sv);
    EXPECT_EQ(probe(regular_id), "probe tab incognito=false, ran"sv);

    // Allowed there, the extension sees private tabs, as incognito ones, and the events of those that open since.
    TRY_OR_FAIL(app->set_extension_allowed_in_private(id, true));
    EXPECT_EQ(probe(private_id), "probe tab incognito=true, ran"sv);
    auto allowed_private_tab = open_web_page(WebView::IsPrivate::Yes);
    auto allowed_private_id = static_cast<i64>(allowed_private_tab->view_id());
    Core::EventLoop::current().spin_until([&] { return told_of(allowed_private_id) && found(allowed_private_id).has_value(); });
    EXPECT_EQ(found(allowed_private_id), true);
}

// A private window leaves out what an extension the user didn't allow there adds to it: its items on the context menu,
// and the tab its toolbar button would give it. Once allowed, they are there.
TEST_CASE(private_windows_leave_out_extensions_not_allowed_there)
{
    Test::HeadlessTestEnvironment environment { "TestExtensionPrivateBrowsing"sv };

    auto directory = TRY_OR_FAIL(make_extension(environment.directory(), "menu-ext"sv, R"({"manifest_version": 3, "name": "Menu", "version": "1",
        "permissions": ["contextMenus", "activeTab"], "action": {}})"sv));
    TRY_OR_FAIL(write_file(LexicalPath::join(directory, "menu.html"sv).string(), "<!DOCTYPE html><script src=\"menu.js\"></script>"sv));
    TRY_OR_FAIL(write_file(LexicalPath::join(directory, "menu.js"sv).string(), R"(chrome.contextMenus.create({ id: "item", title: "Item", contexts: ["page"] });)"sv));

    auto profile_directory = LexicalPath::join(environment.directory(), "profile"sv).string();
    auto profile_path = ByteString::formatted("--profile-path={}", profile_directory);
    auto load_menu = ByteString::formatted("--load-extension={}", directory);
    StringView arguments[] = { profile_path.view(), load_menu.view() };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>(arguments));
    VERIFY(app->extensions().size() == 1);
    auto id = app->extensions().first().id;
    auto& host = app->extension_host();

    PageServer server { "<!DOCTYPE html><title>web page</title>"sv };

    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    auto theme = TRY_OR_FAIL(Gfx::load_system_theme(theme_path.string()));
    auto open_web_page = [&](WebView::IsPrivate is_private) {
        auto view = WebView::HeadlessWebView::create(theme, { 800, 600 }, is_private);
        bool loaded = false;
        view->on_load_finish = [&](URL::URL const&) { loaded = true; };
        view->load_from_browser_ui(server.url());
        Core::EventLoop::current().spin_until([&] { return loaded; });
        view->on_load_finish = nullptr;
        return view;
    };
    auto regular_tab = open_web_page(WebView::IsPrivate::No);
    auto private_tab = open_web_page(WebView::IsPrivate::Yes);

    auto items_on = [&](WebView::ViewImplementation& view) {
        return host.context_menu_items_for(view, WebView::ContextMenuRequest {}).size();
    };
    // A page of the extension adds the item.
    auto extension_page = WebView::HeadlessWebView::create(theme, { 800, 600 });
    extension_page->load_from_browser_ui(URL::Parser::basic_parse(ByteString::formatted("chrome-extension://{}/menu.html", id)).release_value());
    Core::EventLoop::current().spin_until([&] { return items_on(*regular_tab) > 0; });
    EXPECT_EQ(items_on(*private_tab), 0u);

    host.action_clicked(id, regular_tab->view_id());
    host.action_clicked(id, private_tab->view_id());
    EXPECT(host.has_active_tab_access(id, regular_tab->view_id(), server.url()));
    EXPECT(!host.has_active_tab_access(id, private_tab->view_id(), server.url()));

    TRY_OR_FAIL(app->set_extension_allowed_in_private(id, true));
    EXPECT(items_on(*private_tab) > 0);
    host.action_clicked(id, private_tab->view_id());
    EXPECT(host.has_active_tab_access(id, private_tab->view_id(), server.url()));
}
