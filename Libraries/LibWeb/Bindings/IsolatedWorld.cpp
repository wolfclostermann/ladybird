/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibGC/Heap.h>
#include <LibJS/Console.h>
#include <LibJS/Runtime/ConsoleObject.h>
#include <LibJS/Runtime/Realm.h>
#include <LibJS/Runtime/VM.h>
#include <LibWeb/Bindings/HostDefined.h>
#include <LibWeb/Bindings/Intrinsics.h>
#include <LibWeb/Bindings/IsolatedWorld.h>
#include <LibWeb/Bindings/MainThreadVM.h>
#include <LibWeb/Bindings/Wrappable.h>
#include <LibWeb/Bindings/WrapperWorld.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/HTML/Scripting/Environments.h>
#include <LibWeb/HTML/Window.h>

namespace Web::Bindings {

static bool s_isolated_worlds_exist = false;

bool isolated_worlds_exist()
{
    return s_isolated_worlds_exist;
}

GC::Ref<JS::Realm> create_isolated_world_realm(HTML::Window& window, FlyString logical_id)
{
    VERIFY(!logical_id.is_empty());
    auto& window_realm = HTML::relevant_realm(window);
    auto& vm = main_thread_vm();

    GC::Ptr<JS::HostObject> global_object;
    auto execution_context = create_a_new_javascript_realm(
        vm,
        HTML::CrossOriginIsolationMode::None,
        [&](JS::Realm& realm) -> GC::Ref<JS::Object> {
            global_object = create_global_object_wrapper(realm, GC::Ref<HTML::Window> { window });
            return global_object.as_nonnull();
        },
        [&](JS::Realm&) -> GC::Ref<JS::Object> {
            return global_object.as_nonnull();
        });

    auto& realm = *execution_context->realm();
    auto intrinsics = realm.create<Intrinsics>(realm);
    auto wrapper_world = vm.heap().allocate<WrapperWorld>(WrapperWorld::Type::Extension, move(logical_id));
    realm.set_host_defined(vm.heap().allocate<HostDefined>(intrinsics, wrapper_world, window_realm));
    cache_global_object_wrapper(realm);
    s_isolated_worlds_exist = true;

    // The members of Window are defined on its wrapper once the realm has its intrinsics, as for the realm of the page.
    MUST(initialize_window_web_interfaces(window, realm));

    // What script in the world logs goes where the page's own logging goes.
    if (auto console_client = window.associated_document().console_client())
        realm.intrinsics().console_object()->console().set_client(*console_client);
    return realm;
}

}
