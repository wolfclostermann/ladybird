/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/HashMap.h>
#include <LibGC/Root.h>
#include <LibJS/HostClassBuilder.h>
#include <LibJS/Runtime/Array.h>
#include <LibJS/Runtime/Error.h>
#include <LibJS/Runtime/HostObject.h>
#include <LibJS/Runtime/NativeFunction.h>
#include <LibJS/Runtime/Promise.h>
#include <LibJS/Runtime/PropertyDescriptor.h>
#include <LibWeb/Bindings/CrossWorld.h>
#include <LibWeb/Bindings/HostDefined.h>
#include <LibWeb/Bindings/Wrappable.h>
#include <LibWeb/Bindings/WrapperWorld.h>
#include <LibWeb/HTML/BrowsingContext.h>
#include <LibWeb/HTML/Scripting/TemporaryExecutionContext.h>
#include <LibWeb/HTML/StructuredSerialize.h>
#include <LibWeb/HTML/Window.h>
#include <LibWeb/HTML/WindowProxy.h>
#include <LibWeb/WebIDL/Promise.h>

// The wrapper of the object that a wrapper of an interface implemented in Rust wraps in the wrapper world of the realm,
// or null if the object is no such wrapper. The Rust bindings generated for those interfaces define it.
extern "C" JSObject* web_rust_bindings_rewrap(JSVM*, void* realm, JSObject* object);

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

namespace {

// How deep the copy of an array or a plain object goes. Below that, values become null, as do the values of a cycle
// deeper than that, which the copy otherwise keeps.
constexpr size_t max_copy_depth = 64;

enum class CopyValuesOfTargetWorld : u8 {
    No,
    Yes,
};

class CrossWorldCopier {
public:
    explicit CrossWorldCopier(JS::Realm& target_realm, CopyValuesOfTargetWorld copy_values_of_target_world = CopyValuesOfTargetWorld::No)
        : m_target_realm(target_realm)
        , m_target_world(host_defined_wrapper_world(target_realm))
        , m_copy_values_of_target_world(copy_values_of_target_world)
    {
    }

    JS::Value value(JS::Value value, size_t depth = 0)
    {
        if (!value.is_object())
            return value;
        auto& object = value.as_object();
        if (realms_share_values(object.shape().realm(), m_target_realm) && !must_copy_value_of_target_world(object))
            return value;
        if (depth > max_copy_depth)
            return JS::js_null();
        if (auto copy = m_copies.get(&object); copy.has_value())
            return copy->ptr();

        auto adapted = adapt(object, depth);
#ifdef LIBWEB_STRICT_CROSS_WORLD
        dbgln("CrossWorld: adapted a {} for a realm of another world", object.class_name());
#endif
        return adapted;
    }

private:
    // A copy of a container, such as an array, made for a WorldSafeValue copies the target world's own containers in
    // it too: script of another world may have put its values in them. What isn't a container stays as it is.
    bool must_copy_value_of_target_world(JS::Object& object) const
    {
        if (m_copy_values_of_target_world == CopyValuesOfTargetWorld::No)
            return false;
        if (HTML::WindowProxy::from_object(object) || object.is_platform_object() || object.is_function() || is<JS::Promise>(object))
            return false;
        return true;
    }

    JS::Value adapt(JS::Object& object, size_t depth)
    {
        if (auto* window_proxy = HTML::WindowProxy::from_object(object))
            return window_proxy_for(window_proxy->associated_browsing_context());

        if (object.is_platform_object())
            return platform_object(object);

        // A function of another world is the way into it. It cannot be copied.
        if (object.is_function())
            return JS::js_null();

        if (auto* promise = as_if<JS::Promise>(object))
            return derived_promise(*promise);

        if (is<JS::Array>(object) && !object.is_platform_object())
            return copy_array(object, depth);

        if (object.engine_class_id() == JS_LAYOUT_CLASS_ID_OBJECT && !object.is_proxy())
            return copy_plain_object(object, depth);

        return structured_clone(object);
    }

    JS::Value window_proxy_for(GC::Ptr<HTML::BrowsingContext> browsing_context)
    {
        if (!browsing_context)
            return JS::js_null();
        auto* window_proxy = browsing_context->window_proxy_for(m_target_world, m_target_realm);
        if (!window_proxy)
            return JS::js_null();
        return &window_proxy->object();
    }

    JS::Value platform_object(JS::Object& object)
    {
        auto& vm = m_target_realm.vm();
        if (auto* wrapper = web_rust_bindings_rewrap(JS::HostABI::vm_to_abi(vm), &m_target_realm, JS::HostABI::object_to_abi(&object)))
            return JS::HostABI::object_from_abi(wrapper);

        auto* wrappable = wrappable_impl_from(&object);
        if (!wrappable || wrappable->is_owned_by_rust_interface_object())
            return JS::js_null();

        // NB: Script sees a window through its WindowProxy.
        if (auto* window = as_if<HTML::Window>(*wrappable))
            return window_proxy_for(window->browsing_context());

        return wrap(m_target_world, m_target_realm, GC::Ref { *wrappable });
    }

    JS::Value derived_promise(JS::Promise& source_promise)
    {
        if (auto derived_promise = m_target_world.derived_promise_for(source_promise, m_target_realm))
            return derived_promise;

        auto& realm = m_target_realm;
        auto capability = WebIDL::create_promise(realm);
        // NB: The source promise's own world reports it if nothing handles it. The promise that follows it is a view.
        WebIDL::mark_promise_as_handled(capability);

        auto on_fulfilled_steps = GC::create_function<JS::ThrowCompletionOr<JS::Value>(JS::VM&)>(realm.heap(), GC::captures(realm, capability), [](JS::Realm& realm, GC::Ref<WebIDL::Promise>& capability, JS::VM& vm) -> JS::ThrowCompletionOr<JS::Value> {
            WebIDL::resolve_promise(realm, capability, value_for_world(realm, vm.argument(0)));
            return JS::js_undefined();
        });
        auto on_rejected_steps = GC::create_function<JS::ThrowCompletionOr<JS::Value>(JS::VM&)>(realm.heap(), GC::captures(realm, capability), [](JS::Realm& realm, GC::Ref<WebIDL::Promise>& capability, JS::VM& vm) -> JS::ThrowCompletionOr<JS::Value> {
            WebIDL::reject_promise(realm, capability, value_for_world(realm, vm.argument(0)));
            return JS::js_undefined();
        });

        // NB: PerformPromiseThen() reacts to the promise without reading its then(), which its world could replace.
        source_promise.perform_then(JS::NativeFunction::create(realm, on_fulfilled_steps, 1), JS::NativeFunction::create(realm, on_rejected_steps, 1), nullptr);

        auto& derived_promise = *capability->promise();
        m_target_world.set_derived_promise(source_promise, derived_promise);
        return &derived_promise;
    }

    JS::Value copy_array(JS::Object& source, size_t depth)
    {
        auto length = source.indexed_array_like_size();
        GC::Ref<JS::Object> copy = MUST(JS::Array::create(m_target_realm, length));
        m_copies.set(&source, GC::make_root(*copy));
        copy_own_data_properties(source, copy, depth);
        return copy;
    }

    JS::Value copy_plain_object(JS::Object& source, size_t depth)
    {
        auto copy = JS::Object::create(m_target_realm, m_target_realm.intrinsics().object_prototype());
        m_copies.set(&source, GC::make_root(*copy));
        copy_own_data_properties(source, copy, depth);
        return copy;
    }

    // Only own enumerable data properties are copied, as structured cloning copies them. A getter is not run: it is a
    // function of the source world, and so is not copied either.
    void copy_own_data_properties(JS::Object& source, JS::Object& copy, size_t depth)
    {
        auto keys = source.internal_own_property_keys();
        if (keys.is_error())
            return;
        for (auto key_value : keys.value()) {
            if (key_value.is_symbol())
                continue;
            auto key = MUST(JS::PropertyKey::from_value(m_target_realm.vm(), key_value));
            auto descriptor = source.internal_get_own_property(key);
            if (descriptor.is_error() || !descriptor.value().has_value())
                continue;
            auto const& property = *descriptor.value();
            if (!property.is_data_descriptor() || !property.enumerable.value_or(false))
                continue;
            (void)copy.create_data_property(key, value(property.value.value_or(JS::js_undefined()), depth + 1));
        }
    }

    // Any other object is structured cloned: serialized in its own realm, so that what runs is its own world's, and
    // deserialized into the target realm. What can't be cloned becomes null.
    JS::Value structured_clone(JS::Object& object)
    {
        auto& vm = m_target_realm.vm();
        auto& source_realm = object.shape().realm();
        Optional<HTML::StorageSerializationRecord> record;
        {
            HTML::TemporaryExecutionContext execution_context { source_realm };
            auto serialized = HTML::structured_serialize_for_storage(vm, &object);
            if (serialized.is_error())
                return JS::js_null();
            record = serialized.release_value();
        }
        HTML::TemporaryExecutionContext execution_context { m_target_realm };
        auto deserialized = HTML::structured_deserialize(vm, *record, m_target_realm);
        if (deserialized.is_error())
            return JS::js_null();
        return deserialized.release_value();
    }

    JS::Realm& m_target_realm;
    WrapperWorld& m_target_world;
    CopyValuesOfTargetWorld m_copy_values_of_target_world { CopyValuesOfTargetWorld::No };
    HashMap<JS::Object const*, GC::Root<JS::Object>> m_copies;
};

#ifdef LIBWEB_STRICT_CROSS_WORLD
// A value of the target world can still hold values of another, as an array of a page holds what script of another
// world put in it. The gate passes such a value unchanged, so in strict builds, it looks a few levels into arrays and
// plain objects, and stops at the first value of another world: the code that made the container has to keep it per
// world instead.
constexpr size_t strict_check_depth = 3;

void verify_holds_no_values_of_other_worlds(JS::Realm& target_realm, JS::Object& object, size_t depth = 0)
{
    if (depth >= strict_check_depth || object.is_platform_object() || object.is_proxy())
        return;
    if (!is<JS::Array>(object) && object.engine_class_id() != JS_LAYOUT_CLASS_ID_OBJECT)
        return;
    auto keys = object.internal_own_property_keys();
    if (keys.is_error())
        return;
    for (auto key_value : keys.value()) {
        if (key_value.is_symbol())
            continue;
        auto key = MUST(JS::PropertyKey::from_value(target_realm.vm(), key_value));
        auto descriptor = object.internal_get_own_property(key);
        if (descriptor.is_error() || !descriptor.value().has_value() || !descriptor.value()->is_data_descriptor())
            continue;
        auto value = descriptor.value()->value.value_or(JS::js_undefined());
        if (!value.is_object())
            continue;
        auto& nested = value.as_object();
        if (!realms_share_values(nested.shape().realm(), target_realm)) {
            dbgln("CrossWorld: a {} of the target world holds a {} of another world at {}", object.class_name(), nested.class_name(), key);
            VERIFY_NOT_REACHED();
        }
        verify_holds_no_values_of_other_worlds(target_realm, nested, depth + 1);
    }
}
#endif

}

JS::Value value_for_world_slow(JS::Realm& target_realm, JS::Value value)
{
    auto& object = value.as_object();
    if (realms_share_values(object.shape().realm(), target_realm)) {
#ifdef LIBWEB_STRICT_CROSS_WORLD
        verify_holds_no_values_of_other_worlds(target_realm, object);
#endif
        return value;
    }
    return CrossWorldCopier { target_realm }.value(value);
}

JS::Value copy_for_world(JS::Realm& target_realm, JS::Value value)
{
    if (!value.is_object())
        return value;
    return CrossWorldCopier { target_realm, CopyValuesOfTargetWorld::Yes }.value(value);
}

}
