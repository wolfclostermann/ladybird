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
#include <LibGfx/SystemTheme.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/Application.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/Utilities.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebContentPage.h>

namespace {

// Tabs without site isolation, as while WebContent is debugged.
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
        browser_options.disable_site_isolation_for_tests = true;
    }
};

ErrorOr<void> write_file(ByteString const& path, StringView contents)
{
    auto file = TRY(Core::File::open(path, Core::File::OpenMode::Write | Core::File::OpenMode::Truncate));
    TRY(file->write_until_depleted(contents.bytes()));
    return {};
}

}

// Even without site isolation, an extension's documents get a process of their own: a process that hosted them may
// read the extension's files and call its APIs, so it hosts nothing else, and no other process may speak for the
// extension.
TEST_CASE(extension_documents_keep_their_own_process_without_site_isolation)
{
    Test::HeadlessTestEnvironment environment { "TestExtensionProcessesWithoutSiteIsolation"sv };

    auto extension_directory = LexicalPath::join(environment.directory(), "isolated-ext"sv).string();
    TRY_OR_FAIL(Core::Directory::create(extension_directory, Core::Directory::CreateDirectories::Yes));
    TRY_OR_FAIL(write_file(LexicalPath::join(extension_directory, "manifest.json"sv).string(), R"({"manifest_version": 3, "name": "Isolated", "version": "1"})"sv));
    TRY_OR_FAIL(write_file(LexicalPath::join(extension_directory, "page.html"sv).string(), "<!DOCTYPE html><p>An extension page"sv));

    // NB: A profile of the test's own keeps the user's extensions out.
    auto profile_path = ByteString::formatted("--profile-path={}", LexicalPath::join(environment.directory(), "profile"sv).string());
    auto load_extension = ByteString::formatted("--load-extension={}", extension_directory);
    StringView arguments[] = { profile_path.view(), load_extension.view() };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>(arguments));
    VERIFY(app->tab_processes() == WebView::TabProcesses::PerTabWithoutSiteIsolation);
    VERIFY(app->extensions().size() == 1);
    auto extension_id = app->extensions().first().id;

    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    auto view = WebView::HeadlessWebView::create(TRY_OR_FAIL(Gfx::load_system_theme(theme_path.string())), { 800, 600 });

    Optional<URL::URL> loaded_url;
    view->on_load_finish = [&](auto const& url) { loaded_url = url; };
    auto load = [&](StringView url_string) {
        auto url = URL::Parser::basic_parse(url_string).release_value();
        loaded_url = {};
        view->load_from_browser_ui(url);
        Core::EventLoop::current().spin_until([&] { return loaded_url == url; });
    };

    load("data:text/html,web"sv);
    auto web_page_process = view->web_content_pid();
    VERIFY(!view->page().client().may_speak_for_extension(extension_id));

    // The extension's page leaves the process of the web page before it.
    load(MUST(String::formatted("chrome-extension://{}/page.html", extension_id)));
    auto extension_process = view->web_content_pid();
    EXPECT_NE(extension_process, web_page_process);
    EXPECT(view->page().client().may_speak_for_extension(extension_id));

    // A web page after it leaves the extension's process, and may not speak for the extension.
    load("data:text/html,another"sv);
    EXPECT_NE(view->web_content_pid(), extension_process);
    EXPECT(!view->page().client().may_speak_for_extension(extension_id));
}
