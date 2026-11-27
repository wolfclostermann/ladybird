/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/HashMap.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibURL/URL.h>
#include <LibWebView/ContextMenuRequest.h>
#include <LibWebView/Export.h>

namespace WebView {

// The items extensions add to the context menus of pages.
// https://developer.chrome.com/docs/extensions/reference/api/contextMenus
//
// Like Chromium, which keeps them while the browser runs, they are kept in memory; extensions add them again when they
// start, as runtime.onInstalled and runtime.onStartup tell them to.
class WEBVIEW_API ExtensionContextMenus {
    AK_MAKE_NONCOPYABLE(ExtensionContextMenus);
    AK_MAKE_NONMOVABLE(ExtensionContextMenus);
    AK_ALLOC_WITH_KMALLOC;

public:
    ExtensionContextMenus() = default;

    struct Result {
        bool is_error { false };
        JsonValue value;
        String error;

        static Result ok(JsonValue value = {}) { return { false, move(value), {} }; }
        static Result fail(String error) { return { true, {}, move(error) }; }
    };
    Result call(String const& extension_id, StringView function, JsonArray const& arguments);

    // What a context menu was opened on.
    struct Target {
        URL::URL page_url;
        Optional<URL::URL> link_url;
        Optional<URL::URL> src_url;
        // "image", "video" or "audio".
        Optional<StringView> media_type;
        Optional<String> selection_text;
        bool editable { false };

        bool has_context(StringView context) const;
    };

    // The items of an extension that a context menu on target shows, in order. An extension with more than one at the
    // top gets a submenu named after it, as in Chromium.
    Vector<ExtensionContextMenuItem> items_for(String const& extension_id, String const& extension_name, Target const&) const;

    // The user chose an item: a checkbox is toggled and a radio item is checked. Returns the OnClickData for
    // contextMenus.onClicked, or nothing if the item is gone.
    // https://developer.chrome.com/docs/extensions/reference/api/contextMenus#type-OnClickData
    Optional<JsonObject> click(String const& extension_id, StringView item_id, Target const&);

    // The target of the last context menu a view showed, which a click on one of its items is about.
    void set_target_for_view(u64 view_id, Target target) { m_targets.set(view_id, move(target)); }
    Optional<Target const&> target_for_view(u64 view_id) const { return m_targets.get(view_id); }
    void view_will_be_destroyed(u64 view_id) { m_targets.remove(view_id); }

    void extension_did_unload(String const& extension_id);

private:
    struct Item {
        JsonValue id;
        // The JSON of the ID, which identifies the item.
        String key;
        Optional<String> parent_key;
        String type { "normal"_string };
        String title;
        Vector<String> contexts;
        bool checked { false };
        bool enabled { true };
        bool visible { true };
        Vector<String> document_url_patterns;
        Vector<String> target_url_patterns;
    };

    static Optional<String> apply_properties(Item&, JsonObject const& properties);
    bool is_shown(Item const&, Target const&) const;
    void append_items(Vector<ExtensionContextMenuItem>&, String const& extension_id, Vector<Item> const&, Optional<String> const& parent_key, u32 depth, Target const&) const;
    static Optional<size_t> index_of(Vector<Item> const&, StringView key);
    static bool is_descendant(Vector<Item> const&, StringView key, StringView ancestor_key);

    HashMap<String, Vector<Item>> m_items;
    HashMap<u64, Target> m_targets;
};

}
