/*
 * Copyright (c) 2021, Luke Wilde <lukew@serenityos.org>
 * Copyright (c) 2022, Andreas Kling <andreas@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibGC/CellAllocator.h>
#include <LibJS/Heap/Cell.h>
#include <LibWeb/Export.h>
#include <LibWeb/Forward.h>

namespace Web::WebIDL {

enum class OperationReturnsPromise {
    Yes,
    No,
};

// https://webidl.spec.whatwg.org/#idl-callback-interface
class WEB_API CallbackType final : public JS::Cell {
    GC_CELL(CallbackType, JS::Cell);
    GC_DECLARE_ALLOCATOR(CallbackType);

public:
    // The realm that the callback's arguments are made in is the callback object's own.
    CallbackType(JS::Object& callback, HTML::EnvironmentSettingsObject& callback_context, OperationReturnsPromise = OperationReturnsPromise::No);
    CallbackType(JS::Object& callback, JS::Realm& callback_context, OperationReturnsPromise = OperationReturnsPromise::No);
    // For a callback that script passes in: callback_realm is the current realm, the realm of the script that passed it.
    CallbackType(JS::Object& callback, HTML::EnvironmentSettingsObject& callback_context, JS::Realm& callback_realm, OperationReturnsPromise = OperationReturnsPromise::No);

    JS::Realm& associated_realm() const;

    GC::NonnullMember<JS::Object> callback;

    // https://webidl.spec.whatwg.org/#dfn-callback-context
    GC::NonnullMember<HTML::EnvironmentSettingsObject> callback_context;

    // AD-HOC: The realm that the JS values made for the callback, such as its arguments and its this value, are made in.
    //         The callback context is a settings object, and an isolated world shares its settings object with the
    //         page, so its realm is the page's even for a content script's callback. Values made there would hand the
    //         content script the page's objects, and through them, the page the content script's functions. Blink makes
    //         them in the callback's own ScriptState instead.
    GC::NonnullMember<JS::Realm> callback_realm;

    // Non-standard property used to distinguish Promise-returning callbacks in callback-related AOs
    OperationReturnsPromise operation_returns_promise;

private:
    virtual void visit_edges(Cell::Visitor&) override;
};

// The callback that script passes in as callback: the incumbent settings object is its callback context, and the current
// realm, the realm of the script that passed it, its callback realm.
WEB_API GC::Ref<CallbackType> create_callback_from_script(JS::VM&, JS::Object& callback, OperationReturnsPromise = OperationReturnsPromise::No);

}
