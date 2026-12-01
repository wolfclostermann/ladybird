/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibJS/Runtime/Completion.h>
#include <LibJS/Runtime/Object.h>
#include <LibJS/Runtime/Realm.h>
#include <LibJS/Runtime/VM.h>
#include <LibWeb/Bindings/IsolatedWorld.h>
#include <LibWeb/Export.h>
#include <LibWeb/Forward.h>

// JS values that cross between wrapper worlds, such as between a page and an extension's content scripts.
//
// Each world sees the DOM through wrappers of its own, but a JS value, such as an object made by script or a wrapper,
// belongs to the realm it was made in, and thus to one world. A value that reaches script of another world lets that
// script call the first world's functions, and through any function's constructor, compile code in the first world's
// realm. These are the checks that keep values in their worlds.
namespace Web::Bindings {

// Whether values may pass unchanged between script of a realm and script of another: whether the realms are in the same
// logical world, or both in a main world (of any agent). A realm without a world, such as that of a remote WindowProxy,
// is in no world, and passes with any.
WEB_API bool realms_share_values(JS::Realm const&, JS::Realm const&);

WEB_API JS::ThrowCompletionOr<void> throw_for_receiver_of_another_world(JS::VM&);

// An attribute or an operation of a platform object runs on its receiver's realm (see REALM_POLICY.md). Script can call
// its own world's accessor on a wrapper of another world, if it ever gets one, and would then read that world's values
// as that world sees them. As in Blink, which binds members to the world of the current context, that is refused.
ALWAYS_INLINE JS::ThrowCompletionOr<void> check_receiver_world(JS::VM& vm, JS::Object const& receiver)
{
    auto const& receiver_realm = receiver.shape().realm();
    auto const* current_realm = vm.current_realm();
    if (&receiver_realm == current_realm || !current_realm || !isolated_worlds_exist()) [[likely]]
        return {};
    if (realms_share_values(receiver_realm, *current_realm))
        return {};
    return throw_for_receiver_of_another_world(vm);
}

}
