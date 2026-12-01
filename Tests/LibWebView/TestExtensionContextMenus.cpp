/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonParser.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/ExtensionContextMenus.h>

using WebView::ExtensionContextMenus;

static auto const extension_id = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"_string;

static ExtensionContextMenus::Result call(ExtensionContextMenus& menus, StringView function, StringView arguments_json)
{
    auto arguments = MUST(JsonParser::parse(arguments_json));
    return menus.call(extension_id, function, arguments.as_array());
}

static ExtensionContextMenus::Target page_target(StringView url = "https://example.com/"sv)
{
    ExtensionContextMenus::Target target;
    target.page_url = URL::Parser::basic_parse(url).release_value();
    return target;
}

static String describe(Vector<WebView::ExtensionContextMenuItem> const& items)
{
    StringBuilder builder;
    for (auto const& item : items) {
        if (!builder.is_empty())
            builder.append(", "sv);
        builder.appendff("{}{}", MUST(String::repeated('>', item.depth)), item.title);
        if (item.checked)
            builder.append("*"sv);
        if (!item.enabled)
            builder.append(" (disabled)"sv);
    }
    return builder.to_string_without_validation();
}

TEST_CASE(items_nest_and_several_go_under_the_extension)
{
    ExtensionContextMenus menus;
    EXPECT(!call(menus, "create"sv, R"([{"id":"fill","title":"Fill"}])"sv).is_error);
    EXPECT_EQ(describe(menus.items_for(extension_id, "Ext"_string, page_target())), "Fill"sv);

    EXPECT(!call(menus, "create"sv, R"([{"id":"login","parentId":"fill","title":"Login"}])"sv).is_error);
    EXPECT(!call(menus, "create"sv, R"([{"id":2,"title":"Generate"}])"sv).is_error);
    auto items = menus.items_for(extension_id, "Ext"_string, page_target());
    EXPECT_EQ(describe(items), "Ext, >Fill, >>Login, >Generate"sv);
    EXPECT(items[0].item_id.is_empty());
    EXPECT_EQ(items[3].item_id, "2"sv);
    EXPECT_EQ(items[2].item_id, "\"login\""sv);
}

TEST_CASE(errors_are_those_of_chromium)
{
    ExtensionContextMenus menus;
    EXPECT(!call(menus, "create"sv, R"([{"id":"a","title":"A"}])"sv).is_error);
    EXPECT_EQ(call(menus, "create"sv, R"([{"id":"a","title":"A"}])"sv).error, "Cannot create item with duplicate id a"sv);
    EXPECT_EQ(call(menus, "create"sv, R"([{"id":"b","parentId":"x","title":"B"}])"sv).error, "Cannot find menu item with id x"sv);
    EXPECT_EQ(call(menus, "update"sv, R"([7,{"title":"B"}])"sv).error, "Cannot find menu item with id 7"sv);
    EXPECT_EQ(call(menus, "remove"sv, R"(["zz"])"sv).error, "Cannot find menu item with id zz"sv);
    EXPECT(call(menus, "create"sv, R"([{"id":"c","title":"C","contexts":["nowhere"]}])"sv).is_error);
    EXPECT(call(menus, "create"sv, R"([{"id":"d"}])"sv).is_error);
    EXPECT(!call(menus, "create"sv, R"([{"id":"e","type":"separator"}])"sv).is_error);
}

TEST_CASE(contexts_and_patterns_pick_the_items_shown)
{
    ExtensionContextMenus menus;
    EXPECT(!call(menus, "create"sv, R"([{"id":"page","title":"Page"}])"sv).is_error);
    EXPECT(!call(menus, "create"sv, R"([{"id":"link","title":"Link","contexts":["link"],"targetUrlPatterns":["https://*.example.org/*"]}])"sv).is_error);
    EXPECT(!call(menus, "create"sv, R"([{"id":"field","title":"Search %s","contexts":["editable","selection"],"documentUrlPatterns":["https://example.com/*"]}])"sv).is_error);
    EXPECT(!call(menus, "create"sv, R"([{"id":"hidden","title":"Hidden","contexts":["all"],"visible":false}])"sv).is_error);

    EXPECT_EQ(describe(menus.items_for(extension_id, "Ext"_string, page_target())), "Page"sv);

    auto on_link = page_target();
    on_link.link_url = URL::Parser::basic_parse("https://www.example.org/a"sv);
    EXPECT_EQ(describe(menus.items_for(extension_id, "Ext"_string, on_link)), "Link"sv);
    on_link.link_url = URL::Parser::basic_parse("https://example.net/"sv);
    EXPECT_EQ(describe(menus.items_for(extension_id, "Ext"_string, on_link)), ""sv);

    auto on_selection = page_target();
    on_selection.selection_text = "a selection longer than thirty-two characters"_string;
    EXPECT_EQ(describe(menus.items_for(extension_id, "Ext"_string, on_selection)), "Search a selection longer than thirty-t…"sv);
    auto elsewhere = page_target("https://example.org/"sv);
    elsewhere.editable = true;
    EXPECT_EQ(describe(menus.items_for(extension_id, "Ext"_string, elsewhere)), ""sv);
}

TEST_CASE(update_and_remove)
{
    ExtensionContextMenus menus;
    EXPECT(!call(menus, "create"sv, R"([{"id":"a","title":"A"}])"sv).is_error);
    EXPECT(!call(menus, "create"sv, R"([{"id":"b","parentId":"a","title":"B"}])"sv).is_error);
    EXPECT(!call(menus, "create"sv, R"([{"id":"c","parentId":"b","title":"C"}])"sv).is_error);
    EXPECT(call(menus, "update"sv, R"(["a",{"parentId":"c"}])"sv).is_error);
    EXPECT(!call(menus, "update"sv, R"(["b",{"title":"Bee","enabled":false}])"sv).is_error);
    EXPECT_EQ(describe(menus.items_for(extension_id, "Ext"_string, page_target())), "A, >Bee (disabled), >>C"sv);

    EXPECT(!call(menus, "remove"sv, R"(["b"])"sv).is_error);
    EXPECT_EQ(describe(menus.items_for(extension_id, "Ext"_string, page_target())), "A"sv);
    EXPECT(call(menus, "update"sv, R"(["c",{"title":"Gone"}])"sv).is_error);

    EXPECT(!call(menus, "removeAll"sv, "[]"sv).is_error);
    EXPECT_EQ(describe(menus.items_for(extension_id, "Ext"_string, page_target())), ""sv);
}

TEST_CASE(clicks_toggle_checkboxes_and_radio_groups)
{
    ExtensionContextMenus menus;
    EXPECT(!call(menus, "create"sv, R"([{"id":"box","type":"checkbox","title":"Box"}])"sv).is_error);
    EXPECT(!call(menus, "create"sv, R"([{"id":"r1","type":"radio","title":"R1","checked":true}])"sv).is_error);
    EXPECT(!call(menus, "create"sv, R"([{"id":"r2","type":"radio","title":"R2"}])"sv).is_error);
    EXPECT(!call(menus, "create"sv, R"([{"id":"sep","type":"separator"}])"sv).is_error);
    EXPECT(!call(menus, "create"sv, R"([{"id":"r3","type":"radio","title":"R3","checked":true}])"sv).is_error);

    auto target = page_target();
    auto info = menus.click(extension_id, "\"box\""sv, target);
    EXPECT(info.has_value());
    EXPECT_EQ(info->get_string("menuItemId"sv), "box"sv);
    EXPECT_EQ(info->get_bool("wasChecked"sv), false);
    EXPECT_EQ(info->get_bool("checked"sv), true);
    EXPECT_EQ(info->get_string("pageUrl"sv), "https://example.com/"sv);

    info = menus.click(extension_id, "\"r2\""sv, target);
    EXPECT_EQ(info->get_bool("checked"sv), true);
    // The separator ends the group, so R3 stays checked.
    EXPECT_EQ(describe(menus.items_for(extension_id, "Ext"_string, target)), "Ext, >Box*, >R1, >R2*, >, >R3*"sv);

    EXPECT(!menus.click(extension_id, "\"nothing\""sv, target).has_value());
    menus.extension_did_unload(extension_id);
    EXPECT(!menus.click(extension_id, "\"box\""sv, target).has_value());
}

TEST_CASE(titles_are_cleaned_once_the_selection_is_in_them)
{
    ExtensionContextMenus menus;
    EXPECT(!call(menus, "create"sv, R"([{"id":"search","title":"Search\n%s","contexts":["selection"]}])"sv).is_error);

    // A page picks the text that goes in place of %s, so what the browser shows is cleaned only once it is in.
    auto target = page_target();
    target.selection_text = "evil\u202Etxt.exe\u2066\r\n\tnext"_string;
    auto items = menus.items_for(extension_id, "Ext"_string, target);
    EXPECT_EQ(items.size(), 1u);
    EXPECT_EQ(items[0].title, "Search eviltxt.exe next"sv);

    // An extension named with nothing to show is shown by its ID.
    EXPECT(!call(menus, "create"sv, R"([{"id":"other","title":"\u202Eother","contexts":["selection"]}])"sv).is_error);
    items = menus.items_for(extension_id, "\u202E\x07"_string, target);
    EXPECT_EQ(items.size(), 3u);
    EXPECT_EQ(items[0].title, extension_id);
    EXPECT_EQ(items[2].title, "other"sv);
}
