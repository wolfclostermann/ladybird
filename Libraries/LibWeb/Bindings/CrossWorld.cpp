/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibJS/Runtime/Error.h>
#include <LibWeb/Bindings/CrossWorld.h>
#include <LibWeb/Bindings/HostDefined.h>
#include <LibWeb/Bindings/WrapperWorld.h>

namespace Web::Bindings {

bool realms_share_values(JS::Realm const& first, JS::Realm const& second)
{
    if (&first == &second)
        return true;
    // NB: A remote WindowProxy moves to the VM's empty realm, which has no host-defined data.
    if (!first.host_defined() || !second.host_defined())
        return true;
    auto const& first_world = host_defined_wrapper_world(first);
    auto const& second_world = host_defined_wrapper_world(second);
    // NB: Each agent has a main world of its own, but values pass between the main worlds of two agents as the HTML
    //     specification allows, such as through a cross-origin WindowProxy, which checks them itself.
    if (first_world.is_main_world() && second_world.is_main_world())
        return true;
    return first_world.is_same_logical_world(second_world);
}

JS::ThrowCompletionOr<void> throw_for_receiver_of_another_world(JS::VM& vm)
{
    return vm.throw_completion<JS::TypeError>("Illegal invocation: the object belongs to another world"_utf16);
}

}
