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
