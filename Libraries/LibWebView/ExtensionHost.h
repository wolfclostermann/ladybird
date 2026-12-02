/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/HashTable.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/Optional.h>
#include <AK/OwnPtr.h>
#include <AK/RefPtr.h>
#include <AK/String.h>
#include <AK/Time.h>
#include <AK/Vector.h>
#include <LibDatabase/Forward.h>
#include <LibURL/Forward.h>
#include <LibURL/Origin.h>
#include <LibWebCommon/Extensions/DocumentTarget.h>
#include <LibWebCommon/Forward.h>
#include <LibWebCommon/HTML/CrossProcessId.h>
#include <LibWebCommon/Page/PageId.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/Export.h>
#include <LibWebView/ExtensionBackgroundLifetimes.h>
#include <LibWebView/Forward.h>

namespace WebView {

class ExtensionActions;
class ExtensionAlarms;
class ExtensionContextMenus;
struct ContextMenuRequest;
struct ExtensionContextMenuItem;
class ExtensionIdle;
struct ExtensionPermissions;
struct LoadedExtension;
class WebContentPage;

// Carries out the calls that extensions make to the extension APIs, and dispatches their events, in the UI process.
class WEBVIEW_API ExtensionHost {
    AK_MAKE_NONCOPYABLE(ExtensionHost);
    AK_MAKE_NONMOVABLE(ExtensionHost);

public:
    ExtensionHost();
    ~ExtensionHost();

    struct CallResult {
        bool is_error { false };
        // The JSON of the result, or the message of the error. Empty for an undefined result.
        String payload;
    };
    using Completion = Function<void(CallResult)>;

    void handle_api_call(WebContentPage&, String const& extension_id, String const& context_json, String const& api, String const& arguments_json, u64 call_id);
    void did_finish_event(WebContentPage&, u64 dispatch_id, Optional<String> response_json);
    // The page answers nothing it was sent now, and its documents are no ends of ports.
    void page_did_close(WebContentPage&);

    // Dispatches an event to every context of an extension that may receive it, in every view.
    void broadcast_event(String const& extension_id, StringView event, JsonArray const& arguments);

    // What happens to tabs and their frames, which the events of the tabs and webNavigation APIs tell extensions of.
    void navigable_did_commit(CanonicalNavigable const&);
    void navigable_will_be_removed(CanonicalNavigable const&);
    void navigable_did_navigate_within_document(CanonicalNavigable const&, URL::URL const& previous_url);
    void view_did_finish_load(ViewImplementation&);
    void view_did_change_title(ViewImplementation&);
    void view_did_change_pinned(ViewImplementation&);
    // The UI reports the order of its tab strips after each change, which tells of the tabs moved since.
    void tab_order_did_change(ReadonlySpan<u64> previous_order, ReadonlySpan<u64> order);
    // The UI reports the tabs and windows the user may reopen, for the sessions API.
    void recently_closed_did_change(StringView entries_json);
    // The UI reports what happens to the history, for the events of the history API.
    struct HistoryVisit {
        String url;
        String title;
        i64 last_visit_time_ms { 0 };
        i64 visit_count { 0 };
        i64 typed_count { 0 };
    };
    void history_visit_was_recorded(HistoryVisit const&);
    // The URLs whose entries were removed, or nothing when the whole history was.
    void history_entries_were_removed(Optional<Vector<String>> const& urls);
    void view_will_be_destroyed(u64 view_id);
    void active_view_did_change(Optional<u64> view_id);

    // The favicon of a page, as PNG no larger than size pixels on either side: what a tab showing the page shows, or
    // else what the history keeps.
    Optional<ByteBuffer> favicon_png_for_page(LoadedExtension const&, URL::URL const&, int size);

    // The toolbar buttons of extensions, as JSON for the UI.
    String serialized_actions();
    // The user clicked the toolbar button of an extension while a tab showed: the button opens its popup, or else the
    // extension is told of the click.
    // https://developer.chrome.com/docs/extensions/reference/api/action#event-onClicked
    void action_clicked(String const& extension_id, u64 view_id);

    // Runs the command of an extension whose shortcut the user pressed in a tab, before the page sees the key, as
    // Chromium does. Returns whether the key was taken for a command.
    // https://developer.chrome.com/docs/extensions/reference/api/commands
    bool handle_key_event_for_commands(ViewImplementation&, Web::KeyEvent const&);

    // The items extensions added to context menus that a context menu the view is about to show takes.
    // https://developer.chrome.com/docs/extensions/reference/api/contextMenus
    Vector<ExtensionContextMenuItem> context_menu_items_for(ViewImplementation&, ContextMenuRequest const&);
    // The user chose an item an extension added to the last context menu of a view.
    void context_menu_item_clicked(u64 view_id, String const& extension_id, String const& item_id);

    // The windows windows.create opened, each showing one view. Every other tab is in the main window.
    // FIXME: Tell extensions of every window the UI has, rather than only of these and the main one.
    static constexpr i64 main_window_id = 1;
    i64 window_id_of(u64 view_id) const;
    // The window of the active view, which is the current window of a context that isn't in one.
    i64 last_focused_window_id() const;
    struct CreatedWindow {
        u64 view_id { 0 };
        // "popup" or "normal".
        String type;
    };
    Optional<CreatedWindow const&> created_window(i64 window_id) const;
    Vector<i64> window_ids() const;

    // Whether the activeTab permission lets an extension at a URL shown in a tab: the user invoked the extension on the
    // tab, which still shows a page of the origin it showed then.
    // https://developer.chrome.com/docs/extensions/develop/concepts/activeTab
    bool has_active_tab_access(String const& extension_id, u64 view_id, URL::URL const&) const;

    // Takes back optional permissions and host permissions the user granted an extension, as permissions.remove does,
    // and tells the extension with permissions.onRemoved. Required ones, and ones it was not granted, are left alone.
    void revoke_granted_permissions(String const& extension_id, ExtensionPermissions const&);

    // Forgets what the host keeps of an extension that was turned off or removed. What it stored stays on disk.
    void extension_did_unload(String const& extension_id);

    // How long a background page that may stop (a Manifest V3 one, or an event page) may be idle before it does.
    void set_background_idle_timeout(AK::Duration);
    // Whether an extension's background page is stopped because it was idle, until an event starts it again.
    bool is_background_page_stopped(String const& extension_id) const;

    // Called as the application tears down, after which no event is dispatched.
    void stop_dispatching_events() { m_dispatches_events = false; }

private:
    // Who may call an extension's APIs, as the UI process tells from the documents a page hosts rather than from what
    // the page says of itself.
    enum class Caller : u8 {
        // A document of the extension's own origin, such as its background page or a frame of it in a tab.
        ExtensionPage,
        // A content script of the extension, in a web page it matches or was injected into.
        ContentScript,
    };
    // What a frame's active document is to the extension, if anything. The only place that decides it.
    Optional<Caller> context_type_of(WebContentPage const&, CanonicalNavigable const&, LoadedExtension const&) const;
    bool navigable_matches_content_scripts_of(CanonicalNavigable const&, LoadedExtension const&) const;
    bool content_script_may_call(LoadedExtension const&, StringView api) const;

    struct Context {
        String type;
        u64 frame_id { 0 };
        // The URL and origin of the document that made the call, as the UI process knows them.
        String url;
        Optional<URL::Origin> origin;
        // The document that made the call, which the UI process found among those the page hosts.
        Optional<Web::HTML::CrossProcessId> document_id;
    };

    void call(WebContentPage&, LoadedExtension const&, Context const&, StringView api, JsonArray const& arguments, Completion);

    void runtime_send_message(WebContentPage&, LoadedExtension const&, Context const&, JsonArray const& arguments, Completion);
    void tabs_send_message(LoadedExtension const&, JsonArray const& arguments, Completion);

    // A context that an event goes to, as the UI process chose it: what a frame's active document is to the extension,
    // and the page hosting it.
    struct Recipient {
        NonnullRefPtr<WebContentPage> page;
        u64 view_id { 0 };
        u64 frame_id { 0 };
        Web::HTML::CrossProcessId document_id;
        Caller type { Caller::ExtensionPage };
    };
    // Which of an extension's contexts an event goes to.
    struct RecipientQuery {
        bool extension_pages { true };
        bool content_scripts { false };
        // Only those of a view, of one frame of it, or of one document.
        Optional<u64> view_id;
        Optional<u64> frame_id;
        Optional<Web::HTML::CrossProcessId> document_id;
        // The document of the context that sent a message, which doesn't receive it.
        Optional<Web::HTML::CrossProcessId> excluded_document_id;
        // The background page's view, which gets events once it has loaded.
        Optional<u64> excluded_view_id;

        // The extension's pages in every view, or every view but one.
        static RecipientQuery pages(Optional<Web::HTML::CrossProcessId> excluded_document_id = {}, Optional<u64> excluded_view_id = {})
        {
            RecipientQuery query;
            query.excluded_document_id = excluded_document_id;
            query.excluded_view_id = excluded_view_id;
            return query;
        }
        // The extension's pages, and its content scripts if asked, in a view, or in one frame of it.
        static RecipientQuery in_view(u64 view_id, Optional<u64> frame_id = {}, bool content_scripts = false)
        {
            RecipientQuery query;
            query.content_scripts = content_scripts;
            query.view_id = view_id;
            query.frame_id = frame_id;
            return query;
        }
    };
    // The one place that decides which contexts an event of an extension goes to. Every dispatch goes through it.
    Vector<Recipient> recipients(LoadedExtension const&, RecipientQuery const&) const;
    // Whether the content scripts of the extension may receive an event, besides its pages: only those of storage,
    // and those of session storage only while the extension lets content scripts use it.
    bool content_scripts_receive(LoadedExtension const&, StringView event, JsonArray const& arguments) const;

    // https://developer.chrome.com/docs/extensions/develop/concepts/messaging#connect
    // One end of a port: a context of a document, shown by a frame of a view. The end goes with the document.
    struct PortEnd {
        u64 view_id { 0 };
        u64 frame_id { 0 };
        Web::HTML::CrossProcessId document_id;
        Caller type { Caller::ExtensionPage };

        bool operator==(PortEnd const&) const = default;
    };
    // As in Chromium, a port connects its opener to every frame that took it in a listener of runtime.onConnect.
    struct Port {
        String extension_id;
        String name;
        PortEnd opener;
        // Which contexts the port is offered to, once the receiving end is there.
        RecipientQuery offer;
        // The contexts the port was offered to until they answer, then those that took it.
        Vector<PortEnd> receivers;
        bool receivers_were_told { false };
        bool receivers_are_known { false };
        // Until the receivers are known, the opener's messages wait.
        Vector<JsonValue> waiting_messages;
    };
    void port_call(WebContentPage&, LoadedExtension const&, Context const&, StringView api, JsonArray const& arguments, Completion);
    void connect_port(String const& port_id, JsonObject sender);
    void send_to_port_end(String const& extension_id, PortEnd const&, StringView event, JsonArray const& arguments, Function<void(Optional<String>)> on_complete = [](auto) { });
    // Closes the port, telling the ends that are not the one that closed it, with the error if there is one.
    void close_port(String const& port_id, Optional<PortEnd> closed_by, Optional<StringView> error = {});
    void close_ports_matching(Function<bool(Port const&, PortEnd const&)> end_is_gone);
    // Whether the end's document is still the active document of its frame.
    static bool port_end_is_current(PortEnd const&);
    void storage_call(LoadedExtension const&, StringView area, StringView function, JsonArray const& arguments, Completion);

    void tabs_call(WebContentPage&, LoadedExtension const&, StringView function, JsonArray const& arguments, Completion);
    void scripting_call(WebContentPage&, LoadedExtension const&, StringView function, JsonArray const& arguments, Completion);
    void sessions_call(LoadedExtension const&, StringView function, JsonArray const& arguments, Completion);
    void history_call(StringView function, JsonArray const& arguments, Completion);
    void search_query(WebContentPage&, LoadedExtension const&, JsonArray const& arguments, Completion);
    void bookmarks_call(StringView function, JsonArray const& arguments, Completion);
    void permissions_call(WebContentPage&, LoadedExtension const&, Context const&, StringView function, JsonArray const& arguments, Completion);
    CallResult notifications_call(LoadedExtension const&, StringView function, JsonArray const& arguments);
    void show_notification(LoadedExtension const&, String const& notification_id, JsonObject options, Optional<u64> replaces);
    CallResult open_action_popup(LoadedExtension const&, JsonValue const& options);
    CallResult commands_get_all(LoadedExtension const&);
    i64 current_window_id_for(WebContentPage&) const;
    void windows_call(WebContentPage&, LoadedExtension const&, StringView function, JsonArray const& arguments, Completion);
    void run_command(LoadedExtension const&, StringView command, ViewImplementation&, size_t tab_index);
    HistoryStore* history_store();

    // Injects into the frames of the view, which the extension may access.
    // Injects into the documents the UI process checked the extension may access, each named with its frame.
    void inject(ViewImplementation&, LoadedExtension const&, Vector<Web::Extensions::DocumentTarget> const&, JsonObject const& details, Function<void(JsonArray)> on_complete);

    bool dispatches_events() const;
    void background_page_did_load(LoadedExtension const&);

    // Stopping idle background pages, and starting them again for the events they listen for.
    static bool background_page_may_stop(LoadedExtension const&);
    void note_background_activity(WebContentPage const&, ExtensionBackgroundLifetimes::Activity);
    void background_page_became_idle(String const& extension_id);
    void stop_background_page(String const& extension_id);
    // Whether a listener of the page that was given an event before the time hasn't responded yet, or the page still
    // waits for a call it made before then.
    bool is_background_page_busy(ViewImplementation const&, MonotonicTime started_before) const;
    // Starts the background page of the extension again if it was stopped and listened for the event. Returns whether
    // the page is starting, in which case what is meant for it must wait until it has loaded.
    bool wake_background_page_for(String const& extension_id, StringView event);
    // Dispatches the event to the background page, once it has loaded if it is starting.
    void dispatch_event_to_background_page(String const& extension_id, StringView event, JsonArray const& arguments);
    // Dispatches the event to the background page's own document, if it has loaded.
    void dispatch_event_to_background_document(String const& extension_id, StringView event, Function<void(Optional<String>)> on_complete = [](auto) { });
    void broadcast_to_extension_pages(StringView event, JsonArray const& arguments);
    // Tells the extensions that may see a tab of the session of an event about the tab, each with the arguments it
    // gives for the extension, if any.
    void broadcast_about_tab(IsPrivate, StringView event, Function<Optional<JsonArray>(LoadedExtension const&)> const& arguments_for);
    void send_event_to_extension_pages(LoadedExtension const&, StringView event, JsonArray const& arguments);
    void tab_did_update(ViewImplementation&, JsonObject change_info);
    void grant_active_tab(LoadedExtension const&, ViewImplementation&);

    JsonObject sender_for(WebContentPage&, LoadedExtension const&, Context const&) const;
    JsonObject& storage_area(LoadedExtension const&, StringView area);
    void save_storage(LoadedExtension const&);

    // What a page answers to an event or an injection: the response of a listener, the frames whose contexts took a
    // port, or the results of the injection in each frame.
    enum class ReplyKind : u8 {
        Response,
        FrameList,
        InjectionResults,
    };
    struct Reply {
        u64 view_id { 0 };
        String response;
        // For ReplyKind::FrameList, the recipients that took the port.
        Vector<Recipient> recipients;
    };
    // The response that wins: the first that isn't empty, else an empty one, from a context that listened but didn't
    // respond.
    static Optional<String> winning_response(Vector<Reply> const&);
    // Dispatches the event to exactly these contexts, one message to each page hosting some, and collects the replies,
    // in the order they came.
    void dispatch_to(Vector<Recipient> recipients, String const& extension_id, StringView event, JsonArray const& arguments, Function<void(Vector<Reply>)> on_complete);
    void dispatch_to(Vector<Recipient> recipients, String const& extension_id, StringView event, JsonArray const& arguments, Function<void(Optional<String>)> on_complete);

    struct PendingDispatch {
        Web::PageId page_id;
        u64 view_id { 0 };
        // The frames the page was sent the event or injection for, which are all that may answer.
        Vector<u64> frame_ids;
        ReplyKind kind { ReplyKind::Response };
        MonotonicTime started { MonotonicTime::now_coarse() };
        Function<void(Optional<String>)> on_complete;
    };
    u64 send_to_page(WebContentPage&, Vector<u64> frame_ids, ReplyKind, Function<void(Optional<String>)> on_complete);
    // Completes the dispatches matching with no answer, as their listeners will never answer.
    void abandon_dispatches_matching(Function<bool(PendingDispatch const&)>);
    HashMap<u64, PendingDispatch> m_pending_dispatches;

    // The extensions whose session storage their content scripts may use, as storage.session.setAccessLevel allows.
    HashTable<String> m_session_storage_open_to_content_scripts;
    u64 m_next_dispatch_id { 0 };
    bool m_dispatches_events { true };

    // The tabs that the activeTab permission lets each extension at, by extension ID and then view ID, with the origin
    // each tab showed when the user invoked the extension.
    // The URL of the document each tab showed when the extension was given it.
    HashMap<String, HashMap<u64, URL::URL>> m_active_tab_grants;
    // The extensions whose permissions.request waits for the user, each by the number of its prompt, as Chromium lets an
    // extension ask one thing at a time.
    HashMap<String, u64> m_pending_permission_prompts;
    u64 m_next_permission_prompt { 0 };

    // The tabs that extensions were told of, which they are told are gone once they are, with their sessions, as the
    // extensions that may see them are told.
    HashMap<u64, IsPrivate> m_announced_tabs;
    // The tabs that tabs.move or tabs.update asked the UI to move, until it reports the new order.
    HashTable<u64> m_requested_tab_moves;
    // What the UI last reported of the tabs and windows the user may reopen, most recently closed first.
    Optional<JsonArray> m_recently_closed;
    // The open ports, by their IDs.
    HashMap<String, Port> m_ports;
    Optional<u64> m_active_view_id;
    // The window of the tab that was last active, which extensions were last told has focus.
    i64 m_focused_window_id { main_window_id };
    HashMap<i64, CreatedWindow> m_created_windows;
    i64 m_next_window_id { main_window_id + 1 };

    // Like Chromium, which holds messages for a service worker until it starts, messages wait for a background page
    // until it has loaded.
    HashTable<String> m_loaded_background_pages;
    // The background pages that have loaded since Ladybird started or the extension was loaded, which runtime.onStartup
    // and runtime.onInstalled were dispatched to. A page started again after it stopped is not told again.
    HashTable<String> m_started_background_pages;
    struct BackgroundCall {
        u64 view_id { 0 };
        MonotonicTime started { MonotonicTime::now_coarse() };
    };
    HashMap<u64, BackgroundCall> m_background_calls_in_flight;
    u64 m_next_background_call_id { 0 };
    HashMap<String, Vector<Function<void()>>> m_waiting_for_background_page;

    struct ExtensionStorage {
        JsonObject local;
        JsonObject sync;
        JsonObject session;
        JsonObject managed;
    };
    HashMap<String, ExtensionStorage> m_storage;

    NonnullOwnPtr<ExtensionActions> m_actions;
    NonnullOwnPtr<ExtensionAlarms> m_alarms;
    NonnullOwnPtr<ExtensionIdle> m_idle;
    NonnullOwnPtr<ExtensionContextMenus> m_context_menus;
    NonnullOwnPtr<ExtensionBackgroundLifetimes> m_background_lifetimes;

    // The notifications each extension shows, by extension ID and then by the extension's ID for the notification:
    // the NotificationManager's ID for it, and the options it was last given, which notifications.update adds to.
    struct ExtensionNotification {
        u64 id { 0 };
        JsonObject options;
    };
    HashMap<String, HashMap<String, ExtensionNotification>> m_notifications;

    // NB: The UI keeps the history, in a database this reads too.
    RefPtr<Database::Database> m_history_database;
    OwnPtr<HistoryStore> m_history_store;
    bool m_tried_opening_history { false };
};

// The tab object of a view, as the tabs API describes one: https://developer.chrome.com/docs/extensions/reference/api/tabs#type-Tab
WEBVIEW_API JsonObject tab_object_for(LoadedExtension const&, ViewImplementation&, size_t index);

}
