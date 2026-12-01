/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "HeadlessTest.h"
#include <AK/Array.h>
#include <AK/LexicalPath.h>
#include <AK/String.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Timer.h>
#include <LibGfx/SystemTheme.h>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebView/Application.h>
#include <LibWebView/CanonicalDocument.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/Utilities.h>

// NB: These tests check what input the UI process delivered may authorise. The application in this executable runs
//     neither in test mode nor with the internals object, so a renderer cannot synthesize input: only the input a test
//     enqueues on a view counts, as the user's own would. They live apart from TestLibWebView, whose other suites run
//     their applications in test mode.

namespace {

class TestApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(TestApplication)

public:
    explicit TestApplication(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }

    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions&, WebView::WebContentOptions& web_content_options) override
    {
        browser_options.headless_mode = WebView::HeadlessMode::Test;
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::Yes;
        VERIFY(web_content_options.is_test_mode == WebView::IsTestMode::No);
        VERIFY(web_content_options.expose_internals_object == WebView::ExposeInternalsObject::No);
    }
};

// NB: Outside test mode, the application would open the user's own profile.
constexpr Array temporary_profile_arguments { "--temporary-profile"sv };

// The same application with the internals object, which lets a renderer synthesize input, as some tests need. It must not
// let the renderer authorise privileged browser actions.
class InternalsTestApplication : public Test::HeadlessApplication {
    WEB_VIEW_APPLICATION(InternalsTestApplication)

public:
    explicit InternalsTestApplication(Optional<ByteString> ladybird_binary_path)
        : Test::HeadlessApplication(move(ladybird_binary_path))
    {
    }

    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions&, WebView::WebContentOptions& web_content_options) override
    {
        browser_options.headless_mode = WebView::HeadlessMode::Test;
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::Yes;
        web_content_options.expose_internals_object = WebView::ExposeInternalsObject::Yes;
    }
};

size_t view_count()
{
    size_t count = 0;
    WebView::ViewImplementation::for_each_view([&](auto&) {
        ++count;
        return IterationDecision::Continue;
    });
    return count;
}

void click(WebView::ViewImplementation& view, Web::DevicePixelPoint position)
{
    view.enqueue_input_event(Web::MouseEvent {
        .type = Web::MouseEvent::Type::MouseDown,
        .position = position,
        .screen_position = position,
        .button = Web::UIEvents::MouseButton::Primary,
        .buttons = Web::UIEvents::MouseButton::Primary,
        .click_count = 1,
        .browser_data = nullptr,
    });
    view.enqueue_input_event(Web::MouseEvent {
        .type = Web::MouseEvent::Type::MouseUp,
        .position = position,
        .screen_position = position,
        .button = Web::UIEvents::MouseButton::Primary,
        .click_count = 1,
        .browser_data = nullptr,
    });
}

void spin_for(AK::Duration duration)
{
    bool elapsed = false;
    auto timer = Core::Timer::create_single_shot(duration, [&] { elapsed = true; });
    timer->start();
    Core::EventLoop::current().spin_until([&] { return elapsed; });
}

NonnullOwnPtr<WebView::HeadlessWebView> create_view_with_html(StringView html)
{
    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    auto theme = MUST(Gfx::load_system_theme(theme_path.string()));
    auto view = WebView::HeadlessWebView::create(move(theme), { 800, 600 });

    size_t loads_finished = 0;
    view->on_load_finish = [&](auto const&) { ++loads_finished; };

    // Wait out the initial about:blank load; navigating before it completes would drop the navigation.
    Core::EventLoop::current().spin_until([&] { return loads_finished >= 1; });
    view->load_html(html);
    Core::EventLoop::current().spin_until([&] { return loads_finished >= 2; });

    view->on_load_finish = nullptr;
    return view;
}

}

// A click handler that dispatches many ctrl/cmd-clicks on a link gets one new tab for the one press that ran it. Each
// press the UI process delivered opens at most one link in a new tab, whatever the renderer asks for.
TEST_CASE(script_ctrl_clicks_open_one_tab_per_press)
{
    Test::HeadlessTestEnvironment environment { "TestPrivilegedUserActivation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>(temporary_profile_arguments));

    auto view = create_view_with_html("<!DOCTYPE html>"
                                      "<a id=\"link\" href=\"about:blank\" target=\"_blank\">Link</a>"
                                      "<button style=\"position:fixed;left:0;top:0;width:800px;height:600px\" onclick=\""
                                      "for (let i = 0; i < 20; ++i) "
                                      "link.dispatchEvent(new MouseEvent('click', { bubbles: true, cancelable: true, ctrlKey: true, metaKey: true }));"
                                      "\">Go</button>"sv);

    auto views_before_click = view_count();
    click(*view, { 400, 300 });
    Core::EventLoop::current().spin_until([&] { return view_count() > views_before_click; });

    // NB: Give the renderer's other requests time to reach the UI process; none of them may open another tab.
    spin_for(AK::Duration::from_milliseconds(1000));
    EXPECT_EQ(view_count(), views_before_click + 1);
}

static constexpr auto button_page = "<!DOCTYPE html><button style=\"position:fixed;left:0;top:0;width:800px;height:600px\">Go</button>"sv;

// Runs script in the view's page and waits for it to set the title, which it does after anything it sent the UI process.
static void run_and_wait_for_title(WebView::HeadlessWebView& view, StringView script)
{
    bool title_changed = false;
    view.on_title_change = [&](auto const&) { title_changed = true; };
    view.run_javascript(MUST(String::formatted("{}; document.title = 'ran ' + Math.random();", script)));
    Core::EventLoop::current().spin_until([&] { return title_changed; });
    view.on_title_change = nullptr;
}

// A click the user makes gives the document one gesture that may authorise a privileged browser action, which checking
// leaves and consuming uses up for the whole tab.
TEST_CASE(privileged_gesture_needs_ui_input)
{
    Test::HeadlessTestEnvironment environment { "TestPrivilegedUserActivation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>(temporary_profile_arguments));

    auto view = create_view_with_html(button_page);
    auto& page = view->page();
    auto document_id = view->traversable().active_document().id();

    EXPECT(!page.has_user_gesture_for_privileged_action(document_id));
    EXPECT(!page.consume_user_gesture_for_privileged_action(document_id));

    click(*view, { 400, 300 });
    Core::EventLoop::current().spin_until([&] { return page.has_user_gesture_for_privileged_action(document_id); });
    EXPECT(page.has_user_gesture_for_privileged_action(document_id));

    // Another document's ID is not this one's gesture.
    EXPECT(!page.has_user_gesture_for_privileged_action({ document_id.namespace_id, document_id.local_id + 1000 }));

    EXPECT(page.consume_user_gesture_for_privileged_action(document_id));
    EXPECT(!page.has_user_gesture_for_privileged_action(document_id));
    EXPECT(!page.consume_user_gesture_for_privileged_action(document_id));
}

// With the internals object, a renderer may claim activation for input it made up. That counts for the web platform, not
// for privileged browser actions; input that internals sends through the UI process does.
TEST_CASE(privileged_gesture_ignores_input_internals_synthesizes)
{
    Test::HeadlessTestEnvironment environment { "TestPrivilegedUserActivation"sv };
    auto app = TRY_OR_FAIL(environment.create_application<InternalsTestApplication>(temporary_profile_arguments));

    auto view = create_view_with_html(button_page);
    auto& page = view->page();
    auto document_id = view->traversable().active_document().id();

    EXPECT(page.has_transient_user_activation());
    EXPECT(!page.has_user_gesture_for_privileged_action(document_id));

    run_and_wait_for_title(*view, "internals.click(400, 300)"sv);
    EXPECT(!page.has_user_gesture_for_privileged_action(document_id));
    EXPECT(!page.consume_user_gesture_for_privileged_action(document_id));

    view->run_javascript("internals.clickThroughUIProcess(400, 300)"_string);
    Core::EventLoop::current().spin_until([&] { return page.has_user_gesture_for_privileged_action(document_id); });
    EXPECT(page.consume_user_gesture_for_privileged_action(document_id));
}
