/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <AK/Utf8View.h>
#include <LibWebCommon/Extensions/MatchPattern.h>
#include <LibWebView/ExtensionContextMenus.h>
#include <LibWebView/Extensions.h>

namespace WebView {

// https://developer.chrome.com/docs/extensions/reference/api/contextMenus#type-ContextType
static constexpr Array known_contexts { "all"sv, "page"sv, "frame"sv, "selection"sv, "link"sv, "editable"sv, "image"sv,
    "video"sv, "audio"sv, "launcher"sv, "browser_action"sv, "page_action"sv, "action"sv };

// https://developer.chrome.com/docs/extensions/reference/api/contextMenus#type-ItemType
static constexpr Array known_types { "normal"sv, "checkbox"sv, "radio"sv, "separator"sv };

// An ID as error messages show it: a string as itself, a number as JSON.
static String id_for_message(JsonValue const& id)
{
    if (id.is_string())
        return id.as_string();
    return id.serialized();
}

static bool is_valid_id(JsonValue const& id)
{
    return id.is_string() || id.get_integer<i64>().has_value();
}

bool ExtensionContextMenus::Target::has_context(StringView context) const
{
    if (context == "all"sv)
        return true;
    if (context == "page"sv)
        return !link_url.has_value() && !media_type.has_value() && !selection_text.has_value() && !editable;
    if (context == "link"sv)
        return link_url.has_value();
    if (context == "selection"sv)
        return selection_text.has_value() && !selection_text->is_empty();
    if (context == "editable"sv)
        return editable;
    if (context == "image"sv || context == "video"sv || context == "audio"sv)
        return media_type == context;
    // FIXME: Tell a menu opened in a frame from one opened in the top-level document, for the "frame" context.
    return false;
}

Optional<String> ExtensionContextMenus::apply_properties(Item& item, JsonObject const& properties)
{
    Optional<String> error;
    auto strings = [&](StringView name, Vector<String>& into) {
        auto value = properties.get(name);
        if (!value.has_value() || value->is_null())
            return;
        if (!value->is_array()) {
            error = MUST(String::formatted("Property '{}' must be an array of strings", name));
            return;
        }
        Vector<String> list;
        value->as_array().for_each([&](JsonValue const& element) {
            if (element.is_string())
                list.append(element.as_string());
            else
                error = MUST(String::formatted("Property '{}' must be an array of strings", name));
        });
        into = move(list);
    };

    if (auto type = properties.get_string("type"sv); type.has_value()) {
        if (!known_types.contains_slow(type->bytes_as_string_view()))
            return MUST(String::formatted("Invalid menu item type '{}'", *type));
        item.type = *type;
    }
    if (auto title = properties.get_string("title"sv); title.has_value())
        item.title = *title;
    if (auto checked = properties.get_bool("checked"sv); checked.has_value())
        item.checked = *checked;
    if (auto enabled = properties.get_bool("enabled"sv); enabled.has_value())
        item.enabled = *enabled;
    if (auto visible = properties.get_bool("visible"sv); visible.has_value())
        item.visible = *visible;

    strings("contexts"sv, item.contexts);
    for (auto const& context : item.contexts) {
        if (!known_contexts.contains_slow(context.bytes_as_string_view()))
            return MUST(String::formatted("Invalid context '{}'", context));
    }
    strings("documentUrlPatterns"sv, item.document_url_patterns);
    strings("targetUrlPatterns"sv, item.target_url_patterns);
    if (error.has_value())
        return error;
    // As in Chromium, a URL pattern that is not one is an error, rather than one that matches nothing.
    for (auto const* patterns : { &item.document_url_patterns, &item.target_url_patterns }) {
        for (auto const& pattern : *patterns) {
            if (Web::Extensions::MatchPattern::parse(pattern, Web::Extensions::MatchPatternKind::Filter).is_error())
                return MUST(String::formatted("Invalid url pattern '{}'", pattern));
        }
    }

    if (item.type != "separator"sv && item.title.is_empty())
        return "Menu items other than separators need a title"_string;
    return {};
}

Optional<size_t> ExtensionContextMenus::index_of(Vector<Item> const& items, StringView key)
{
    return items.find_first_index_if([&](auto const& item) { return item.key == key; });
}

bool ExtensionContextMenus::is_descendant(Vector<Item> const& items, StringView key, StringView ancestor_key)
{
    Optional<String> current = MUST(String::from_utf8(key));
    while (current.has_value()) {
        if (*current == ancestor_key)
            return true;
        auto index = index_of(items, *current);
        if (!index.has_value())
            return false;
        current = items[*index].parent_key;
    }
    return false;
}

ExtensionContextMenus::Result ExtensionContextMenus::call(String const& extension_id, StringView function, JsonArray const& arguments)
{
    // NB: The arguments are copied, so that what is read of them stays.
    auto argument = [&](size_t index) -> JsonValue {
        return index < arguments.size() ? arguments.at(index) : JsonValue {};
    };
    auto not_found = [](JsonValue const& id) {
        return Result::fail(MUST(String::formatted("Cannot find menu item with id {}", id_for_message(id))));
    };
    auto& items = m_items.ensure(extension_id);

    // https://developer.chrome.com/docs/extensions/reference/api/contextMenus#method-create
    if (function == "create"sv) {
        auto properties_value = argument(0);
        if (!properties_value.is_object())
            return Result::fail("contextMenus.create needs the properties of the item"_string);
        auto const& properties = properties_value.as_object();
        auto id = properties.get("id"sv).value_or(JsonValue {});
        if (!is_valid_id(id))
            return Result::fail("The ID of a menu item must be a string or an integer"_string);

        Item item;
        item.id = id;
        item.key = id.serialized();
        if (index_of(items, item.key).has_value())
            return Result::fail(MUST(String::formatted("Cannot create item with duplicate id {}", id_for_message(id))));
        if (auto parent = properties.get("parentId"sv); parent.has_value() && !parent->is_null()) {
            auto parent_key = parent->serialized();
            if (!index_of(items, parent_key).has_value())
                return not_found(*parent);
            item.parent_key = move(parent_key);
        }
        if (auto error = apply_properties(item, properties); error.has_value())
            return Result::fail(error.release_value());
        items.append(move(item));
        return Result::ok();
    }

    // https://developer.chrome.com/docs/extensions/reference/api/contextMenus#method-update
    if (function == "update"sv) {
        auto id = argument(0);
        auto index = index_of(items, id.serialized());
        if (!index.has_value())
            return not_found(id);
        auto properties_value = argument(1);
        if (!properties_value.is_object())
            return Result::fail("contextMenus.update needs the properties to change"_string);
        auto const& properties = properties_value.as_object();

        auto item = items[*index];
        Optional<Optional<String>> new_parent;
        if (auto parent = properties.get("parentId"sv); parent.has_value()) {
            if (parent->is_null()) {
                new_parent = Optional<String> {};
            } else {
                auto parent_key = parent->serialized();
                if (!index_of(items, parent_key).has_value())
                    return not_found(*parent);
                if (is_descendant(items, parent_key, item.key))
                    return Result::fail("Cannot make a menu item a descendant of itself"_string);
                new_parent = move(parent_key);
            }
        }
        if (auto error = apply_properties(item, properties); error.has_value())
            return Result::fail(error.release_value());

        // An item given another parent comes after the parent's other items.
        if (new_parent.has_value() && *new_parent != item.parent_key) {
            item.parent_key = new_parent.release_value();
            items.remove(*index);
            items.append(move(item));
        } else {
            items[*index] = move(item);
        }
        return Result::ok();
    }

    // https://developer.chrome.com/docs/extensions/reference/api/contextMenus#method-remove
    if (function == "remove"sv) {
        auto id = argument(0);
        auto key = id.serialized();
        if (!index_of(items, key).has_value())
            return not_found(id);
        // The items under it go with it.
        Vector<String> removed;
        for (auto const& item : items) {
            if (is_descendant(items, item.key, key))
                removed.append(item.key);
        }
        items.remove_all_matching([&](auto const& item) { return removed.contains_slow(item.key); });
        return Result::ok();
    }

    // https://developer.chrome.com/docs/extensions/reference/api/contextMenus#method-removeAll
    if (function == "removeAll"sv) {
        items.clear();
        return Result::ok();
    }

    return Result::fail(MUST(String::formatted("chrome.contextMenus.{} is not implemented yet", function)));
}

bool ExtensionContextMenus::is_shown(Item const& item, Target const& target) const
{
    if (!item.visible)
        return false;

    auto contexts_match = false;
    if (item.contexts.is_empty())
        contexts_match = target.has_context("page"sv);
    for (auto const& context : item.contexts)
        contexts_match = contexts_match || target.has_context(context);
    if (!contexts_match)
        return false;

    auto any_pattern_matches = [](Vector<String> const& patterns, URL::URL const& url) {
        return Web::Extensions::MatchPatternSet::parse_valid(patterns, Web::Extensions::MatchPatternKind::Filter).matches(url);
    };
    if (!item.document_url_patterns.is_empty() && !any_pattern_matches(item.document_url_patterns, target.page_url))
        return false;
    // The patterns for the target apply to the link or the source of the media the menu is on, if any.
    if (!item.target_url_patterns.is_empty()) {
        if (target.link_url.has_value() && !any_pattern_matches(item.target_url_patterns, *target.link_url))
            return false;
        if (target.src_url.has_value() && !any_pattern_matches(item.target_url_patterns, *target.src_url))
            return false;
    }
    return true;
}

// The title with %s standing for the selected text, which is cut short as Chromium cuts it.
static String title_for(String const& title, Optional<String> const& selection_text)
{
    if (!selection_text.has_value() || !title.contains("%s"sv))
        return title;

    static constexpr size_t maximum_selection_length = 32;
    StringBuilder selection;
    size_t length = 0;
    for (auto code_point : Utf8View { *selection_text }) {
        if (length++ == maximum_selection_length) {
            selection.append("…"sv);
            break;
        }
        selection.append_code_point(code_point);
    }
    return MUST(title.replace("%s"sv, selection.string_view(), ReplaceMode::All));
}

void ExtensionContextMenus::append_items(Vector<ExtensionContextMenuItem>& shown, String const& extension_id, Vector<Item> const& items, Optional<String> const& parent_key, u32 depth, Target const& target) const
{
    for (auto const& item : items) {
        if (item.parent_key != parent_key || !is_shown(item, target))
            continue;
        shown.append({
            .extension_id = extension_id,
            .item_id = item.key,
            .title = extension_display_text(title_for(item.title, target.selection_text), maximum_extension_title_length),
            .type = item.type,
            .checked = item.checked,
            .enabled = item.enabled,
            .depth = depth,
        });
        append_items(shown, extension_id, items, item.key, depth + 1, target);
    }
}

Vector<ExtensionContextMenuItem> ExtensionContextMenus::items_for(String const& extension_id, String const& extension_name, Target const& target) const
{
    Vector<ExtensionContextMenuItem> shown;
    auto items = m_items.find(extension_id);
    if (items == m_items.end())
        return shown;
    append_items(shown, extension_id, items->value, {}, 0, target);

    // https://developer.chrome.com/docs/extensions/reference/api/contextMenus#method-create
    // "If you add more than one context menu item, they are automatically collapsed into a single parent item."
    size_t top_level_count = 0;
    for (auto const& item : shown)
        top_level_count += item.depth == 0 ? 1 : 0;
    if (top_level_count > 1) {
        for (auto& item : shown)
            ++item.depth;
        shown.prepend({ .extension_id = extension_id, .item_id = {}, .title = extension_display_text(extension_name, maximum_extension_name_length, extension_id), .type = "normal"_string, .checked = false, .enabled = true, .depth = 0 });
    }
    return shown;
}

Optional<JsonObject> ExtensionContextMenus::click(String const& extension_id, StringView item_id, Target const& target)
{
    auto items = m_items.find(extension_id);
    if (items == m_items.end())
        return {};
    auto index = index_of(items->value, item_id);
    if (!index.has_value())
        return {};
    auto& list = items->value;
    auto& item = list[*index];

    JsonObject info;
    info.set("menuItemId"sv, item.id);
    if (item.parent_key.has_value()) {
        if (auto parent = index_of(list, *item.parent_key); parent.has_value())
            info.set("parentMenuItemId"sv, list[*parent].id);
    }
    info.set("editable"sv, target.editable);
    info.set("frameId"sv, 0);
    info.set("pageUrl"sv, target.page_url.serialize());
    if (target.link_url.has_value())
        info.set("linkUrl"sv, target.link_url->serialize());
    if (target.src_url.has_value())
        info.set("srcUrl"sv, target.src_url->serialize());
    if (target.media_type.has_value())
        info.set("mediaType"sv, *target.media_type);
    if (target.selection_text.has_value() && !target.selection_text->is_empty())
        info.set("selectionText"sv, *target.selection_text);

    if (item.type == "checkbox"sv) {
        info.set("wasChecked"sv, item.checked);
        item.checked = !item.checked;
        info.set("checked"sv, item.checked);
    } else if (item.type == "radio"sv) {
        info.set("wasChecked"sv, item.checked);
        // A radio item unchecks the others of its group: the radio items next to it under the same parent.
        Vector<size_t> siblings;
        for (size_t i = 0; i < list.size(); ++i) {
            if (list[i].parent_key == item.parent_key)
                siblings.append(i);
        }
        auto position = siblings.find_first_index(*index).value();
        for (auto i = position; i > 0 && list[siblings[i - 1]].type == "radio"sv; --i)
            list[siblings[i - 1]].checked = false;
        for (auto i = position + 1; i < siblings.size() && list[siblings[i]].type == "radio"sv; ++i)
            list[siblings[i]].checked = false;
        list[*index].checked = true;
        info.set("checked"sv, true);
    }
    return info;
}

void ExtensionContextMenus::extension_did_unload(String const& extension_id)
{
    m_items.remove(extension_id);
}

}
