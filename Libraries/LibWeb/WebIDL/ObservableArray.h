/*
 * Copyright (c) 2024, Aliaksandr Kalenik <kalenik.aliaksandr@gmail.com>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/Vector.h>
#include <LibGC/CellAllocator.h>
#include <LibGC/Function.h>
#include <LibJS/Forward.h>
#include <LibJS/Heap/Cell.h>
#include <LibJS/Runtime/Value.h>
#include <LibWeb/Export.h>
#include <LibWeb/WebIDL/ExceptionOr.h>

namespace Web::WebIDL {

// https://webidl.spec.whatwg.org/#idl-observable-array
// Script sees an observable array as an Array exotic object of its own host class, whose [[Set]] and [[Delete]] follow
// the set and deleteProperty traps of observable arrays, running the callbacks kept in this companion cell.
class WEB_API ObservableArray final : public JS::Cell {
    GC_CELL(ObservableArray, JS::Cell);
    GC_DECLARE_ALLOCATOR(ObservableArray);

public:
    using JSValueConversionIsForbidden = void;

    static GC::Ref<ObservableArray> create(JS::Realm&);

    // Throws if the value does not convert to the type of the elements.
    using ConvertToIDLValueCallbackFunction = Function<ExceptionOr<void>(JS::Value)>;
    using SetAnIndexedValueCallbackFunction = Function<ExceptionOr<void>(u32 index, JS::Value&)>;
    using DeleteAnIndexedValueCallbackFunction = Function<ExceptionOr<void>(JS::Value, u32 index)>;

    void set_convert_to_idl_value_callback(GC::Ref<GC::Function<ConvertToIDLValueCallbackFunction::FunctionType>> callback);

    void set_on_set_an_indexed_value_callback(GC::Ref<GC::Function<SetAnIndexedValueCallbackFunction::FunctionType>> callback);
    void set_on_delete_an_indexed_value_callback(GC::Ref<GC::Function<DeleteAnIndexedValueCallbackFunction::FunctionType>> callback);

    void set_on_backing_list_changed(GC::Ref<GC::Function<void()>> callback) { m_on_backing_list_changed = callback; }

    // The value as script in the realm sees it, such as the wrapper of a platform object in the realm's world. With this
    // callback, the array keeps its values as its own realm's world sees them, and each world sees an array of its own.
    using ValueForRealmCallbackFunction = JS::Value(JS::Realm&, JS::Value);
    void set_value_for_realm_callback(GC::Ref<GC::Function<ValueForRealmCallbackFunction>> callback) { m_value_for_realm = callback; }

    GC::Ref<JS::Object> array_object() const { return m_array_object; }

    // AD-HOC: The array as script in realm sees it. An isolated world shares the DOM with the page, but must not share the
    //         page's JS objects: an Array of the page's realm, or the wrappers of another world in it, would let one
    //         world run the other's code. So each other wrapper world sees an array of its own, made in its own realm,
    //         holding the values as value_for_realm gives them for that realm. A change made through any world's array
    //         becomes a change of this array, with its callbacks, and every world's array then shows it. Blink also keeps
    //         one backing list and a wrapper of it per world.
    GC::Ref<JS::Object> array_object_for(JS::Realm&);

    u32 length() const;

    // The value of the element at index, which is nothing for a hole, an accessor or an index past the end. Reading it
    // never runs script.
    Optional<JS::Value> element_value(u32 index) const;

    template<typename Callback>
    void for_each_element_value(Callback callback) const
    {
        for (u32 index = 0; index < length(); ++index) {
            if (auto value = element_value(index); value.has_value())
                callback(*value);
        }
    }

    JS::ThrowCompletionOr<void> append(JS::Value value);
    void clear();

private:
    friend struct ObservableArrayHostClassTraits;

    ObservableArray(JS::Realm&, JS::Object& array_object);

    virtual void visit_edges(JS::Cell::Visitor&) override;

    JS::ThrowCompletionOr<void> run_convert_to_idl_value_callback(JS::Value);
    JS::ThrowCompletionOr<void> run_set_an_indexed_value_callback(u32 index, JS::Value& value);
    JS::ThrowCompletionOr<void> run_delete_an_indexed_value_callback(u32 index);

    void did_change_backing_list();

    JS::Value value_for_realm(JS::Realm&, JS::Value) const;
    void replace_elements_of_view(ObservableArray& view);
    void update_from_view(ObservableArray& view);

    using ConvertToIDLValueCallbackHeapFunction = GC::Function<ConvertToIDLValueCallbackFunction::FunctionType>;
    using SetAnIndexedValueCallbackHeapFunction = GC::Function<SetAnIndexedValueCallbackFunction::FunctionType>;
    using DeleteAnIndexedValueCallbackHeapFunction = GC::Function<DeleteAnIndexedValueCallbackFunction::FunctionType>;

    GC::Ref<JS::Realm> m_realm;
    GC::Ref<JS::Object> m_array_object;
    GC::Ptr<ConvertToIDLValueCallbackHeapFunction> m_convert_to_idl_value;
    GC::Ptr<SetAnIndexedValueCallbackHeapFunction> m_on_set_an_indexed_value;
    GC::Ptr<DeleteAnIndexedValueCallbackHeapFunction> m_on_delete_an_indexed_value;
    GC::Ptr<GC::Function<void()>> m_on_backing_list_changed;
    GC::Ptr<GC::Function<ValueForRealmCallbackFunction>> m_value_for_realm;

    // The arrays that other wrapper worlds see, if this is the array of the realm it was created in.
    Vector<GC::Ref<ObservableArray>> m_views;
    // The array whose values this one shows in another world, if this is such a view.
    GC::Ptr<ObservableArray> m_viewed_array;
    bool m_updating_views { false };
};

}
