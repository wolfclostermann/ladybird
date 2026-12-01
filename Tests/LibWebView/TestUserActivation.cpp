/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "HeadlessTest.h"
#include <AK/LexicalPath.h>
#include <AK/String.h>
#include <LibCore/EventLoop.h>
#include <LibGfx/SystemTheme.h>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Page/InputEvent.h>
#include <LibWebCommon/PermissionsPolicy/PermissionsPolicy.h>
#include <LibWebView/Application.h>
#include <LibWebView/CanonicalDocument.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/GamepadManager.h>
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

    // NB: Outside test mode, automation, and the internals object, a renderer cannot synthesize input, so the UI process
    //     honors only user activation from input it delivered.
    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions&, WebView::WebContentOptions&) override
    {
        browser_options.headless_mode = WebView::HeadlessMode::Test;
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::Yes;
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

void click(WebView::ViewImplementation& view, Web::DevicePixelPoint position, Web::UIEvents::MouseButton button)
{
    view.enqueue_input_event(Web::MouseEvent {
        .type = Web::MouseEvent::Type::MouseDown,
        .position = position,
        .screen_position = position,
        .button = button,
        .buttons = button,
        .click_count = 1,
        .browser_data = nullptr,
    });
    view.enqueue_input_event(Web::MouseEvent {
        .type = Web::MouseEvent::Type::MouseUp,
        .position = position,
        .screen_position = position,
        .button = button,
        .click_count = 1,
        .browser_data = nullptr,
    });
}

void press_key(WebView::ViewImplementation& view, Web::UIEvents::KeyCode key, u32 code_point)
{
    for (auto type : { Web::KeyEvent::Type::KeyDown, Web::KeyEvent::Type::KeyUp }) {
        view.enqueue_input_event(Web::KeyEvent {
            .type = type,
            .key = key,
            .modifiers = Web::UIEvents::KeyModifier::Mod_None,
            .code_point = code_point,
            .browser_data = nullptr,
        });
    }
}

// Lets the views open what they will for a while, and gives how many there are then.
size_t view_count_after_a_while()
{
    auto deadline = MonotonicTime::now() + AK::Duration::from_milliseconds(1500);
    Core::EventLoop::current().spin_until([&] { return MonotonicTime::now() >= deadline; });
    return view_count();
}

void start_using_gamepads(WebView::ViewImplementation& view)
{
    bool title_changed = false;
    view.on_title_change = [&](auto const&) { title_changed = true; };
    view.run_javascript("navigator.getGamepads(); document.title = 'Using gamepads';"_string);
    Core::EventLoop::current().spin_until([&] { return title_changed; });
    view.on_title_change = nullptr;
}

void press_gamepad_button(WebView::WebContentClient& client, Web::Gamepad::VirtualGamepad const& gamepad)
{
    auto& gamepad_manager = WebView::GamepadManager::the();
    gamepad_manager.set_virtual_gamepad_button(client, gamepad.handle, gamepad.buttons[0], true);
    gamepad_manager.set_virtual_gamepad_button(client, gamepad.handle, gamepad.buttons[0], false);
}

}

// Each key or mouse press the UI process delivers gives the page one popup, and one link opened in a new tab, even when
// presses queue up before the page handles the first. Consuming the activation of the press the page is handling leaves
// the presses queued behind it theirs, and a click that opens a popup still opens its link in a new tab.

TEST_CASE(user_activation)
{
    Test::HeadlessTestEnvironment environment { "TestUserActivation"sv };

    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    VERIFY(app->blocks_pop_ups());

    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    auto theme = TRY_OR_FAIL(Gfx::load_system_theme(theme_path.string()));

    auto view = WebView::HeadlessWebView::create(move(theme), { 800, 600 });

    size_t loads_finished = 0;
    view->on_load_finish = [&](auto const&) { ++loads_finished; };

    // NB: The UI process counts the popups it lets the page open. The view creates no window for them.
    size_t popups_opened = 0;
    view->on_new_web_view = [&](auto, auto, auto&) {
        ++popups_opened;
        return String {};
    };

    // Wait out the initial about:blank load; navigating before it completes would drop the navigation.
    Core::EventLoop::current().spin_until([&]() { return loads_finished >= 1; });

    // A button over the left half of the viewport opens a popup per click, and a link filling the right half opens one
    // per middle-click too, before the browser opens the link in a new tab.
    view->load_html("<!DOCTYPE html>"
                    "<button onclick=\"window.open('about:blank')\" style=\"position:fixed;left:0;top:0;width:400px;height:600px\">Popup</button>"
                    "<a href=\"https://example.com/\" onauxclick=\"window.open('about:blank')\" style=\"position:fixed;left:400px;top:0;width:400px;height:600px\">Link</a>"sv);
    Core::EventLoop::current().spin_until([&]() { return loads_finished >= 2; });

    click(*view, { 200, 300 }, Web::UIEvents::MouseButton::Primary);
    click(*view, { 200, 300 }, Web::UIEvents::MouseButton::Primary);
    Core::EventLoop::current().spin_until([&]() { return popups_opened >= 2; });
    outln("two queued clicks open two popups");

    // NB: The headless view opens each new tab in a view of its own.
    auto views_before_links = view_count();
    click(*view, { 600, 300 }, Web::UIEvents::MouseButton::Middle);
    click(*view, { 600, 300 }, Web::UIEvents::MouseButton::Middle);
    Core::EventLoop::current().spin_until([&]() { return view_count() >= views_before_links + 2 && popups_opened >= 4; });
    outln("two queued middle-clicks open two popups and two tabs");

    VERIFY(popups_opened == 4);

    // A script's ctrl/cmd click on a link opens it in a new tab, as Chromium does, but a press opens one tab however
    // many such clicks the script makes.
    view->load_html("<!DOCTYPE html>"
                    "<a id=link href=\"https://example.com/\" target=_blank>Link</a>"
                    "<button style=\"position:fixed;left:0;top:0;width:800px;height:600px\">Clicks</button>"
                    "<script>"
                    "function ctrlClicks(count) {"
                    "    for (let i = 0; i < count; ++i)"
                    "        link.dispatchEvent(new MouseEvent('click', { bubbles: true, cancelable: true, ctrlKey: true, metaKey: true }));"
                    "}"
                    "document.querySelector('button').onclick = () => ctrlClicks(20);"
                    "let keys = 0;"
                    "addEventListener('keydown', () => { if (++keys === 10) setTimeout(() => ctrlClicks(10), 100); });"
                    "</script>"sv);
    Core::EventLoop::current().spin_until([&]() { return loads_finished >= 3; });

    auto views_before_script_clicks = view_count();
    click(*view, { 400, 300 }, Web::UIEvents::MouseButton::Primary);
    Core::EventLoop::current().spin_until([&]() { return view_count() >= views_before_script_clicks + 1; });
    EXPECT_EQ(view_count_after_a_while(), views_before_script_clicks + 1);
    outln("a script's ctrl-clicks open one tab per press");

    // Presses the page has already handled are not kept for a script to open tabs with later: opening one uses the
    // activation up, as opening a popup does.
    auto views_before_key_presses = view_count();
    for (size_t i = 0; i < 10; ++i)
        press_key(*view, Web::UIEvents::KeyCode::Key_A, 'a');
    Core::EventLoop::current().spin_until([&]() { return view_count() >= views_before_key_presses + 1; });
    EXPECT_EQ(view_count_after_a_while(), views_before_key_presses + 1);
    outln("ten key presses earlier let a script's ctrl-clicks open one tab");

    // A gamepad user gesture gives activation too, to a page with the user's attention.
    auto gamepad_view = WebView::HeadlessWebView::create(TRY_OR_FAIL(Gfx::load_system_theme(theme_path.string())), { 800, 600 });
    auto& gamepad_page = gamepad_view->page();
    gamepad_view->set_system_visibility_state(Web::HTML::VisibilityState::Visible);
    gamepad_view->set_has_system_focus(true);
    start_using_gamepads(*gamepad_view);
    auto gamepad = WebView::GamepadManager::the().create_virtual_gamepad(gamepad_page.client()).release_value();
    (void)WebView::GamepadManager::the().pump_gamepad_events(gamepad_page.client());
    VERIFY(!gamepad_page.has_transient_user_activation());

    press_gamepad_button(gamepad_page.client(), gamepad);
    VERIFY(gamepad_page.has_transient_user_activation());
    outln("a gamepad user gesture gives activation");

    VERIFY(gamepad_page.consume_transient_user_activation());
    gamepad_view->set_has_system_focus(false);
    press_gamepad_button(gamepad_page.client(), gamepad);
    VERIFY(!gamepad_page.has_transient_user_activation());
    outln("a gamepad user gesture without the user's attention gives none");

    // Only a document allowed to use gamepads starts the activation of a gesture, in a process that has the gamepad.
    gamepad_view->set_has_system_focus(true);
    auto& gamepad_document = gamepad_view->traversable().active_document();
    auto permissions_policy = gamepad_document.permissions_policy();
    auto permissions_policy_without_gamepads = permissions_policy;
    permissions_policy_without_gamepads.inherited_policy[to_underlying(Web::PermissionsPolicy::PolicyControlledFeature::Gamepad)] = Web::PermissionsPolicy::FeatureValue::Disabled;
    gamepad_document.set_permissions_policy(move(permissions_policy_without_gamepads));
    (void)gamepad_page.consume_transient_user_activation();
    press_gamepad_button(gamepad_page.client(), gamepad);
    VERIFY(!gamepad_page.has_transient_user_activation());
    outln("a gamepad user gesture for a document not allowed to use gamepads gives none");

    gamepad_document.set_permissions_policy(move(permissions_policy));
    press_gamepad_button(gamepad_page.client(), gamepad);
    VERIFY(gamepad_page.has_transient_user_activation());
    outln("a gamepad user gesture for a document allowed to use gamepads again gives activation");
}

// Opening a popup uses up the activation of the press that let the page open it, in the UI process as in the renderer.
// A compromised renderer that skips its own consumption still gets one popup per press.

TEST_CASE(a_press_lets_a_renderer_open_one_popup)
{
    Test::HeadlessTestEnvironment environment { "TestUserActivation"sv };

    auto app = TRY_OR_FAIL(environment.create_application<TestApplication>());
    VERIFY(app->blocks_pop_ups());

    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    auto view = WebView::HeadlessWebView::create(TRY_OR_FAIL(Gfx::load_system_theme(theme_path.string())), { 800, 600 });

    size_t loads_finished = 0;
    view->on_load_finish = [&](auto const&) { ++loads_finished; };
    Core::EventLoop::current().spin_until([&]() { return loads_finished >= 1; });

    size_t popups_opened = 0;
    view->on_new_web_view = [&](auto, auto, auto&) {
        ++popups_opened;
        return String {};
    };

    view->load_html("<!DOCTYPE html><button onclick=\"document.title = 'Clicked'\" style=\"position:fixed;left:0;top:0;width:800px;height:600px\">Click</button>"sv);
    Core::EventLoop::current().spin_until([&]() { return loads_finished >= 2; });

    bool clicked = false;
    view->on_title_change = [&](auto const&) { clicked = true; };
    click(*view, { 400, 300 }, Web::UIEvents::MouseButton::Primary);
    Core::EventLoop::current().spin_until([&]() { return clicked; });
    view_count_after_a_while();
    VERIFY(view->page().has_transient_user_activation());

    // The renderer asks for two popups for the one press, without consuming the activation in between.
    auto request_popup = [&] {
        auto& page = view->page();
        (void)static_cast<WebContentClientStub&>(page.client()).did_request_new_web_view(page.id(), Web::HTML::ActivateTab::Yes, {}, view->traversable().id(), {}, false, {});
    };
    request_popup();
    request_popup();
    EXPECT_EQ(popups_opened, 1u);
    EXPECT(!view->page().has_transient_user_activation());
    outln("a press lets a renderer open one popup");
}
