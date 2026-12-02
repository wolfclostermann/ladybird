/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Vector.h>
#include <LibGC/Cell.h>
#include <LibGC/CellAllocator.h>
#include <LibGC/Ptr.h>
#include <LibJS/Forward.h>
#include <LibJS/Runtime/Value.h>
#include <LibWeb/Export.h>

namespace Web::Bindings {

class WorldSafeValueState;

// A JS value that an object shared between wrapper worlds keeps, such as the detail of an event that script of any
// world may read. This is Blink's WorldSafeV8Reference.
//
// Script of the world that stored the value reads it as it is, if the value is of that world too. Script of any other
// world reads a copy of the value as it was when it was stored, made by the cross-world gate (see CrossWorld.h), one per
// realm, so that it is the same copy each time.
//
// Both worlds count: the value's own, and that of the script that stored it. Script of an isolated world that holds a
// page's object could otherwise fill it with its own functions and hand it to the page through the object, which, being
// the page's, the gate would let through. So the copy is made when the value is stored, if script of an isolated world
// stored it or it is of one, and the page then sees the value as it was dispatched. A value that the page stored is
// copied for an isolated world when that world first reads it.
class WEB_API WorldSafeValue {
public:
    WorldSafeValue() = default;
    // The value as script of the current realm hands it over, or as the implementation does with no script running.
    WorldSafeValue(JS::VM&, JS::Value);

    // The value as script of the realm may see it.
    JS::Value get(JS::Realm&) const;

    // The value itself, for steps of the implementation that never hand it to script.
    JS::Value get_without_world_check() const { return m_value; }

    void visit_edges(GC::Cell::Visitor&) const;

private:
    JS::Value m_value { JS::js_undefined() };
    GC::Ptr<WorldSafeValueState> m_state;
};

// What a WorldSafeValue knows of an object it keeps: the realm of the script that stored it, the copy it made then, if
// any, and the copies it gave each realm since.
class WEB_API WorldSafeValueState final : public GC::Cell {
    GC_CELL(WorldSafeValueState, GC::Cell);
    GC_DECLARE_ALLOCATOR(WorldSafeValueState);

public:
    // The state of the object as script of the current realm stores it, or null if there is nothing to keep, because no
    // isolated world exists yet.
    static GC::Ptr<WorldSafeValueState> create_for(JS::VM&, JS::Object&);

    JS::Value get(JS::Realm&, JS::Object& value);

private:
    explicit WorldSafeValueState(JS::Realm& store_realm);

    virtual void visit_edges(Visitor&) override;

    GC::Ref<JS::Realm> m_store_realm;
    // The copy made when the value was stored, in the realm of the script that stored it, or empty if both the value
    // and that script are of main worlds.
    JS::Value m_snapshot { JS::js_special_empty_value() };
    Vector<GC::Ref<JS::Realm>, 1> m_copy_realms;
    Vector<JS::Value, 1> m_copies;
};

}
