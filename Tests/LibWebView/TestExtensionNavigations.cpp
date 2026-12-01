/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "HeadlessTest.h"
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
#include <LibWebView/ExtensionNavigation.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/Utilities.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebContentPage.h>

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

// Answers every connection with a web page.
class TestWebServer {
public:
    TestWebServer()
    {
        m_server = MUST(Core::TCPServer::try_create());
        MUST(m_server->listen(IPv4Address { 127, 0, 0, 1 }, 0));
        m_server->on_ready_to_accept = [this] {
            auto connection = MUST(m_server->accept());
            constexpr auto body = "<!DOCTYPE html><title>web page</title>"sv;
            auto response = ByteString::formatted("HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}", body.length(), body);
            MUST(connection->write_until_depleted(response.bytes()));
            m_connections.append(move(connection));
        };
    }

    URL::URL url() const { return URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/", *m_server->local_port())).release_value(); }

private:
    RefPtr<Core::TCPServer> m_server;
    Vector<NonnullOwnPtr<Core::TCPSocket>> m_connections;
};

// Takes every connection and never answers, so that a navigation to it stays pending.
class SilentWebServer {
public:
    SilentWebServer()
    {
        m_server = MUST(Core::TCPServer::try_create());
        MUST(m_server->listen(IPv4Address { 127, 0, 0, 1 }, 0));
        m_server->on_ready_to_accept = [this] { m_connections.append(MUST(m_server->accept())); };
    }

    URL::URL url() const { return URL::Parser::basic_parse(ByteString::formatted("http://127.0.0.1:{}/pending", *m_server->local_port())).release_value(); }

private:
    RefPtr<Core::TCPServer> m_server;
    Vector<NonnullOwnPtr<Core::TCPSocket>> m_connections;
};

void wait_for(AK::Duration duration)
{
    bool waited = false;
    auto timer = Core::Timer::create_single_shot(duration, [&] { waited = true; });
    timer->start();
    Core::EventLoop::current().spin_until([&] { return waited; });
}

ErrorOr<void> write_file(ByteString const& path, StringView contents)
{
    auto file = TRY(Core::File::open(path, Core::File::OpenMode::Write | Core::File::OpenMode::Truncate));
    TRY(file->write_until_depleted(contents.bytes()));
    return {};
}

}

// The document of a navigation to a page of an extension is read by the UI process, for the process creating it. So the
// process of the page the navigation replaces, which can host web content, may read no more of the extension's files
// while the page loads than at any other time: only those the extension makes accessible to it. The user may open any
// page of the extension, and a web page only those it makes accessible.
TEST_CASE(extension_pages_are_read_for_the_navigations_that_load_them)
{
    Test::HeadlessTestEnvironment environment { "TestExtensionNavigations"sv };

    auto extension_directory = LexicalPath::join(environment.directory(), "navigated-ext"sv).string();
    TRY_OR_FAIL(Core::Directory::create(extension_directory, Core::Directory::CreateDirectories::Yes));
    TRY_OR_FAIL(write_file(LexicalPath::join(extension_directory, "manifest.json"sv).string(), R"({
        "manifest_version": 3, "name": "Navigated", "version": "1",
        "web_accessible_resources": [{"resources": ["shared.html"], "matches": ["<all_urls>"]}]
    })"sv));
    TRY_OR_FAIL(write_file(LexicalPath::join(extension_directory, "page.html"sv).string(), "<!DOCTYPE html><title>private page</title>"sv));
    TRY_OR_FAIL(write_file(LexicalPath::join(extension_directory, "shared.html"sv).string(), "<!DOCTYPE html><title>shared page</title>"sv));

    // NB: A profile of the test's own keeps the user's extensions out.
    auto profile_path = ByteString::formatted("--profile-path={}", LexicalPath::join(environment.directory(), "profile"sv).string());
    auto load_extension = ByteString::formatted("--load-extension={}", extension_directory);
    StringView arguments[] = { profile_path.view(), load_extension.view() };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>(arguments));
    VERIFY(app->extensions().size() == 1);
    auto extension_id = app->extensions().first().id;
    auto page_url = URL::Parser::basic_parse(MUST(String::formatted("chrome-extension://{}/page.html", extension_id))).release_value();
    auto shared_url = URL::Parser::basic_parse(MUST(String::formatted("chrome-extension://{}/shared.html", extension_id))).release_value();

    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    auto view = WebView::HeadlessWebView::create(TRY_OR_FAIL(Gfx::load_system_theme(theme_path.string())), { 800, 600 });

    Optional<URL::URL> loaded_url;
    Utf16String title;
    view->on_load_finish = [&](auto const& url) { loaded_url = url; };
    view->on_title_change = [&](auto const& new_title) { title = new_title; };
    auto wait_for_load_of = [&](URL::URL const& url) {
        Core::EventLoop::current().spin_until([&] { return loaded_url == url; });
    };
    auto load = [&](URL::URL const& url) {
        loaded_url = {};
        view->load_from_browser_ui(url);
        wait_for_load_of(url);
    };

    TestWebServer server;
    auto web_page_url = server.url();
    load(web_page_url);
    NonnullRefPtr<WebView::WebContentPage> web_page = view->page();
    VERIFY(!web_page->client().may_speak_for_extension(extension_id));

    // While the browser loads the extension's page, the web page's process may not read it.
    loaded_url = {};
    view->load_from_browser_ui(page_url);
    if (!app->open_extension_file_for_page(*web_page, page_url, {}).is_error())
        FAIL("The process of a web page read the extension's page that the browser was loading");
    wait_for_load_of(page_url);
    Core::EventLoop::current().spin_until([&] { return title == "private page"sv; });

    // A web page that navigates to the page gets an error document, but one the extension makes accessible loads.
    load(web_page_url);
    title = {};
    loaded_url = {};
    view->run_javascript(MUST(String::formatted("location.href = '{}';", page_url)));
    wait_for_load_of(page_url);
    if (title == "private page"sv)
        FAIL("A web page navigated to a page the extension does not make accessible to it, and got its content");

    load(web_page_url);
    loaded_url = {};
    view->run_javascript(MUST(String::formatted("location.href = '{}';", shared_url)));
    wait_for_load_of(shared_url);
    Core::EventLoop::current().spin_until([&] { return title == "shared page"sv; });
}

// The pages an extension's manifest lists as sandboxed have an opaque origin, but run what the extension wrote, and like
// Chromium they may load the extension's own files, such as their scripts. The UI process decides so for the documents
// it read from those pages, and gives them a process of their own, which may not call the extension's APIs. Another
// sandboxed frame of the extension, and the web page around a sandboxed frame, may still read only the files the
// extension makes accessible.
TEST_CASE(sandboxed_pages_of_an_extension_load_its_files)
{
    Test::HeadlessTestEnvironment environment { "TestExtensionNavigations"sv };

    auto extension_directory = LexicalPath::join(environment.directory(), "sandboxed-ext"sv).string();
    TRY_OR_FAIL(Core::Directory::create(extension_directory, Core::Directory::CreateDirectories::Yes));
    TRY_OR_FAIL(write_file(LexicalPath::join(extension_directory, "manifest.json"sv).string(), R"({
        "manifest_version": 3, "name": "Sandboxed", "version": "1",
        "sandbox": {"pages": ["sandboxed.html"]}
    })"sv));
    // NB: The frames report whether their script ran. One that never runs leaves the page to say so once it gives up.
    //     The page's script is a file of its own, as an extension page's Content-Security-Policy refuses inline script.
    TRY_OR_FAIL(write_file(LexicalPath::join(extension_directory, "page.html"sv).string(), R"(<!DOCTYPE html><title>waiting</title>
        <script src="page.js"></script>
        <iframe sandbox="allow-scripts" src="sandboxed.html"></iframe>
        <iframe sandbox="allow-scripts" src="unlisted.html"></iframe>)"sv));
    TRY_OR_FAIL(write_file(LexicalPath::join(extension_directory, "page.js"sv).string(), R"(
        const results = {};
        const report = () => { if (Object.keys(results).length === 2) document.title = `${results.listed} ${results.unlisted}`; };
        onmessage = event => { results[event.data] = "ran"; report(); };
        setTimeout(() => { results.listed ??= "refused"; results.unlisted ??= "refused"; report(); }, 3000);)"sv));
    TRY_OR_FAIL(write_file(LexicalPath::join(extension_directory, "sandboxed.html"sv).string(), R"(<!DOCTYPE html><script src="listed.js"></script>)"sv));
    TRY_OR_FAIL(write_file(LexicalPath::join(extension_directory, "unlisted.html"sv).string(), R"(<!DOCTYPE html><script src="unlisted.js"></script>)"sv));
    TRY_OR_FAIL(write_file(LexicalPath::join(extension_directory, "listed.js"sv).string(), R"(parent.postMessage("listed", "*");)"sv));
    TRY_OR_FAIL(write_file(LexicalPath::join(extension_directory, "unlisted.js"sv).string(), R"(parent.postMessage("unlisted", "*");)"sv));

    auto profile_path = ByteString::formatted("--profile-path={}", LexicalPath::join(environment.directory(), "profile"sv).string());
    auto load_extension = ByteString::formatted("--load-extension={}", extension_directory);
    StringView arguments[] = { profile_path.view(), load_extension.view() };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>(arguments));
    VERIFY(app->extensions().size() == 1);
    auto extension_id = app->extensions().first().id;
    auto page_url = URL::Parser::basic_parse(MUST(String::formatted("chrome-extension://{}/page.html", extension_id))).release_value();

    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    auto view = WebView::HeadlessWebView::create(TRY_OR_FAIL(Gfx::load_system_theme(theme_path.string())), { 800, 600 });

    Utf16String title;
    view->on_title_change = [&](auto const& new_title) { title = new_title; };
    view->load_from_browser_ui(page_url);
    Core::EventLoop::current().spin_until([&] { return title.contains("ran"sv) || title.contains("refused"sv); });
    EXPECT_EQ(title, "ran refused"sv);

    // The process of the sandboxed page reads the extension's files, but does not speak for it.
    size_t processes_of_sandboxed_pages = 0;
    WebView::WebContentClient::for_each_client([&](WebView::WebContentClient& client) {
        if (client.hosts_only_sandboxed_pages_of_extension(extension_id)) {
            ++processes_of_sandboxed_pages;
            EXPECT(client.may_read_files_of_extension(extension_id));
            EXPECT(!client.may_speak_for_extension(extension_id));
        }
        return IterationDecision::Continue;
    });
    EXPECT_EQ(processes_of_sandboxed_pages, 1u);
}

// A URL an extension opens in a tab is opened as the extension: the address bar keeps showing the page the tab shows
// until the URL's document commits, so that the extension can't show the user its URL over another site's page, and an
// about:blank document it opens is the extension's own, in a process of the extension's.
TEST_CASE(extensions_open_urls_as_themselves)
{
    Test::HeadlessTestEnvironment environment { "TestExtensionNavigations"sv };

    auto extension_directory = LexicalPath::join(environment.directory(), "opening-ext"sv).string();
    TRY_OR_FAIL(Core::Directory::create(extension_directory, Core::Directory::CreateDirectories::Yes));
    TRY_OR_FAIL(write_file(LexicalPath::join(extension_directory, "manifest.json"sv).string(), R"({"manifest_version": 3, "name": "Opening", "version": "1"})"sv));

    auto profile_path = ByteString::formatted("--profile-path={}", LexicalPath::join(environment.directory(), "profile"sv).string());
    auto load_extension = ByteString::formatted("--load-extension={}", extension_directory);
    StringView arguments[] = { profile_path.view(), load_extension.view() };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>(arguments));
    VERIFY(app->extensions().size() == 1);
    auto const& extension = app->extensions().first();

    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    auto view = WebView::HeadlessWebView::create(TRY_OR_FAIL(Gfx::load_system_theme(theme_path.string())), { 800, 600 });
    Optional<URL::URL> loaded_url;
    view->on_load_finish = [&](auto const& url) { loaded_url = url; };

    TestWebServer server;
    auto web_page_url = server.url();
    view->load_from_browser_ui(web_page_url);
    Core::EventLoop::current().spin_until([&] { return loaded_url == web_page_url; });

    SilentWebServer silent_server;
    auto pending = WebView::ExtensionNavigation::create(extension, silent_server.url(), [&](StringView id) { return app->extension_with_id(id); });
    VERIFY(!pending.is_error());
    view->load_for_extension(pending.value());
    wait_for(AK::Duration::from_milliseconds(500));
    EXPECT(view->traversable().has_uncommitted_navigation());
    EXPECT_EQ(view->displayed_url(), web_page_url);

    loaded_url = {};
    auto blank = WebView::ExtensionNavigation::create(extension, "about:blank"sv, [&](StringView id) { return app->extension_with_id(id); });
    VERIFY(!blank.is_error());
    view->load_for_extension(blank.value());
    Core::EventLoop::current().spin_until([&] { return loaded_url == URL::about_blank(); });
    EXPECT_EQ(view->traversable().active_document().origin(), blank.value().initiator_origin());
    EXPECT(view->page().client().may_speak_for_extension(extension.id));
}
