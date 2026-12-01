/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <LibGC/Cell.h>
#include <LibGC/CellAllocator.h>
#include <LibGC/Ptr.h>
#include <LibJS/Forward.h>
#include <LibWeb/Export.h>
#include <LibWeb/Forward.h>

namespace Web::Extensions {

struct Extension;

// A realm in which an extension's code runs, with the extension APIs: the isolated world of its content scripts in a
// document, or the realm of one of its own pages.
class ExtensionContext final : public GC::Cell {
    GC_CELL(ExtensionContext, GC::Cell);
    GC_DECLARE_ALLOCATOR(ExtensionContext);

public:
    enum class Type : u8 {
        ContentScript,
        ExtensionPage,
    };

    // Sets up the extension APIs in realm, a realm of document.
    static GC::Ref<ExtensionContext> create(DOM::Document&, JS::Realm&, Extension const&, Type);

    String const& extension_id() const { return m_extension_id; }
    Type type() const { return m_type; }
    JS::Realm& realm() const { return *m_realm; }

    // Runs the listeners of an event of the extension APIs in this context. Calls on_complete with the JSON of a response
    // that a listener gave, if one did.
    void dispatch_event(String const& event, String const& arguments_json, Function<void(Optional<String>)> on_complete);

private:
    ExtensionContext(String extension_id, Type, JS::Realm&);

    virtual void visit_edges(Cell::Visitor&) override;

    String m_extension_id;
    Type m_type;
    GC::Ref<JS::Realm> m_realm;
    GC::Ptr<JS::FunctionObject> m_dispatcher;
};

// Settles the promise of a call to the extension APIs, with the JSON of its result or an error message.
WEB_API void complete_api_call(u64 call_id, bool is_error, String const& payload);

// Dispatches an event of the extension APIs to the contexts of an extension in page's documents. target_json picks
// them: {"contextType": "content_script" or "extension_page", "frameId": n}, each optional. Calls on_complete with the
// JSON of the first response a listener gave, if one did.
WEB_API void dispatch_event(Page&, String const& extension_id, String const& target_json, String const& event, String const& arguments_json, Function<void(Optional<String>)> on_complete);

// The ID by which the extension APIs name a document's frame: 0 for that of a top-level traversable.
u64 frame_id_of(DOM::Document const&);

// For tests of the UI process's checks, with the internals object: sends a call to the extension APIs from document as
// a renderer that lies would. fields may set "extension_id", "api", "arguments" (the JSON text of the arguments) and
// "context", whose members replace those of the context a content script in document would claim (null removes one).
// The promise settles with the call's result as that of a context's call would, in realm.
WEB_API GC::Ref<WebIDL::Promise> call_api_for_testing(DOM::Document&, JS::Realm&, JsonObject const& fields);

// For tests of what the UI process sends where, with the internals object: each extension event and injection that this
// process received, as a JSON array.
WEB_API void record_received_extension_ipc_for_testing(JsonObject);
WEB_API String received_extension_ipc_for_testing();

}
