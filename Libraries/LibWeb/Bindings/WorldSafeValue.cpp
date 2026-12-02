/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibJS/Runtime/Object.h>
#include <LibJS/Runtime/Realm.h>
#include <LibJS/Runtime/VM.h>
#include <LibWeb/Bindings/CrossWorld.h>
#include <LibWeb/Bindings/HostDefined.h>
#include <LibWeb/Bindings/IsolatedWorld.h>
#include <LibWeb/Bindings/WorldSafeValue.h>
#include <LibWeb/Bindings/WrapperWorld.h>

namespace Web::Bindings {

GC_DEFINE_ALLOCATOR(WorldSafeValueState);

WorldSafeValue::WorldSafeValue(JS::VM& vm, JS::Value value)
    : m_value(value)
{
    if (value.is_object())
        m_state = WorldSafeValueState::create_for(vm, value.as_object());
}

JS::Value WorldSafeValue::get(JS::Realm& realm) const
{
    auto value = m_value;
    if (!value.is_object())
        return value;
    // NB: The value was stored before any isolated world existed, so the page stored a value of its own.
    if (!m_state)
        return value_for_world(realm, value);
    return m_state->get(realm, value.as_object());
}

void WorldSafeValue::visit_edges(GC::Cell::Visitor& visitor) const
{
    visitor.visit(m_value);
    visitor.visit(m_state);
}

static bool is_in_main_world(JS::Realm const& realm)
{
    // NB: A realm without host-defined data, such as the VM's empty realm, is in no world, and so in none of the
    //     isolated ones.
    return !realm.host_defined() || host_defined_wrapper_world(realm).is_main_world();
}

GC::Ptr<WorldSafeValueState> WorldSafeValueState::create_for(JS::VM& vm, JS::Object& value)
{
    if (!isolated_worlds_exist())
        return {};
    auto& value_realm = value.shape().realm();
    // NB: The implementation stores values with no script running, such as when it fires an event from a task.
    auto* current_realm = vm.has_running_execution_context() ? vm.current_realm() : nullptr;
    auto& store_realm = current_realm ? *current_realm : value_realm;
    auto state = vm.heap().allocate<WorldSafeValueState>(store_realm);
    if (!is_in_main_world(store_realm) || !is_in_main_world(value_realm))
        state->m_snapshot = copy_for_world(store_realm, &value);
    return state;
}

WorldSafeValueState::WorldSafeValueState(JS::Realm& store_realm)
    : m_store_realm(store_realm)
{
}

JS::Value WorldSafeValueState::get(JS::Realm& realm, JS::Object& value)
{
    if (realms_share_values(m_store_realm, realm) && realms_share_values(value.shape().realm(), realm))
        return &value;

    for (size_t i = 0; i < m_copy_realms.size(); ++i) {
        if (m_copy_realms[i].ptr() == &realm)
            return m_copies[i];
    }

    auto copy = m_snapshot.is_special_empty_value() ? value_for_world(realm, &value) : copy_for_world(realm, m_snapshot);
    m_copy_realms.append(realm);
    m_copies.append(copy);
    return copy;
}

void WorldSafeValueState::visit_edges(Visitor& visitor)
{
    Base::visit_edges(visitor);
    visitor.visit(m_store_realm);
    visitor.visit(m_snapshot);
    visitor.visit(m_copy_realms);
    visitor.visit(m_copies);
}

}
