/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/FlyString.h>
#include <AK/OwnPtr.h>
#include <LibGC/Cell.h>
#include <LibGC/CellAllocator.h>
#include <LibGC/Ptr.h>
#include <LibGC/Root.h>
#include <LibGC/WeakHashMap.h>
#include <LibGC/WeakHashSet.h>
#include <LibGC/WeakInlines.h>
#include <LibWeb/Bindings/PlatformObject.h>
#include <LibWeb/Bindings/RustInterface.h>
#include <LibWeb/Bindings/Wrappable.h>
#include <LibWeb/Export.h>
#include <LibWeb/Forward.h>

namespace Web::Bindings {

class WEB_API WrapperWorld final : public GC::Cell {
    GC_CELL(WrapperWorld, GC::Cell);
    GC_DECLARE_ALLOCATOR(WrapperWorld);

public:
    using Type = WrapperWorldType;

    // logical_id names the isolated world that this cell is a part of, such as an extension's ID. See logical_id().
    explicit WrapperWorld(Type, FlyString logical_id = {});
    // WrapperWorld destruction intentionally does not detach the world. Non-main
    // worlds that may hold preserved wrappers must be explicitly detached before
    // the embedder drops the world; the destructor verifies this except during
    // CollectEverything collection, where it is not safe to walk weak
    // wrappable references and mutate their preserved-wrapper lists.
    virtual ~WrapperWorld() override;

    [[nodiscard]] Type type() const { return m_type; }
    [[nodiscard]] bool is_main_world() const { return m_type == Type::Main; }
    [[nodiscard]] bool is_detached() const { return m_detached; }

    // An isolated world that spans several realms, such as an extension's content scripts in a page and in a frame of
    // the same process, has one cell per realm (see m_wrappers), and these cells share a logical ID. Chromium keys its
    // worlds the same way: the scripts of one extension see one world, whichever frame they run in. The ID is
    // interned, so comparing two is comparing their strings, never a hash of them. Main and internal worlds have none.
    [[nodiscard]] FlyString const& logical_id() const { return m_logical_id; }

    // Whether a JS value created by script in this world may be handed to script in other as it is. That is so for
    // the cells of one logical isolated world and for the main world cell, which its agent's realms share; never
    // across worlds, nor between two internal worlds, which are one per realm.
    [[nodiscard]] bool is_same_logical_world(WrapperWorld const& other) const
    {
        if (this == &other)
            return true;
        return m_type == Type::Extension && other.m_type == Type::Extension && !m_logical_id.is_empty() && m_logical_id == other.m_logical_id;
    }
    // Clear all preservation edges and cache entries owned by this non-main
    // world. Main worlds are agent-lifetime objects and must not detach.
    void detach();

    [[nodiscard]] GC::Ptr<JS::HostObject> wrapper_for(Wrappable const&, JS::Realm&) const;
    void set_wrapper(Wrappable&, JS::HostObject&);
    void clear_wrapper(Wrappable&, JS::HostObject const&);
    void register_preserved_wrappable(GCAllocatedWrappable&);

    // The wrappers of the objects of the interfaces implemented in Rust. An object keeps its wrapper in the main
    // world itself, so only non-main worlds hold them here.
    [[nodiscard]] GC::Ptr<JS::HostObject> rust_wrapper_for(RustInterfaceCell const&, JS::Realm&) const;
    void set_rust_wrapper(RustInterfaceCell&, JS::HostObject&);

    // The promises of this world that follow promises of other worlds, which the cross-world gate hands out in their
    // place (see CrossWorld.h), so that a promise is the same promise each time it crosses to the same realm.
    [[nodiscard]] GC::Ptr<JS::Object> derived_promise_for(JS::Object const& source_promise, JS::Realm const&) const;
    void set_derived_promise(JS::Object& source_promise, JS::Object& derived_promise);

private:
    virtual void finalize() override;

    Type m_type { Type::Main };
    bool m_detached { false };
    FlyString m_logical_id;
    // Main-world cache cells are agent-local and may span same-agent realms.
    // Non-main cache cells are realm-local; a logical isolated world that spans
    // multiple realms must allocate one WrapperWorld cell per realm. Both sides
    // are weak; the cache cannot keep either implementation or wrapper alive.
    GC::WeakHashMap<Wrappable, JS::HostObject> m_wrappers;
    GC::WeakHashMap<RustInterfaceCell, JS::HostObject> m_rust_wrappers;
    // NB: A pending promise keeps the promise that follows it alive through its reactions, so the derived promise
    //     only goes away once nothing can observe it.
    GC::WeakHashMap<JS::Object, JS::Object> m_derived_promises;
    GC::WeakHashSet<GCAllocatedWrappable> m_preserved_wrappables;
};

WEB_API WrapperWorld& host_defined_wrapper_world(JS::Realm&);
WEB_API WrapperWorld const& host_defined_wrapper_world(JS::Realm const&);

template<typename T>
class WrapperWorldWeakValueCache {
public:
    AK_ALLOC_WITH_KMALLOC;

    [[nodiscard]] GC::Ptr<T> get(WrapperWorld const& wrapper_world)
    {
        return m_values.get(wrapper_world);
    }

    void set(WrapperWorld const& wrapper_world, GC::Ptr<T> value)
    {
        if (value)
            m_values.set(wrapper_world, *value);
        else
            m_values.remove(wrapper_world);
    }

    template<typename Callback>
    void for_each(Callback callback)
    {
        m_values.for_each_live_value([&](T& live_value) {
            auto value = GC::make_root(live_value);
            callback(*value);
        });
    }

    void clear()
    {
        m_values.clear();
    }

private:
    GC::WeakHashMap<WrapperWorld, T> m_values;
};

template<typename Key, typename Value>
class WrapperWorldWeakValueCacheMap {
public:
    // Returned cache references stay valid across rehashes (the caches live behind
    // an OwnPtr), but callers must not hold one across later calls into this map:
    // cache_for() and for_each() prune dead keys and may remove the referenced entry.
    [[nodiscard]] WrapperWorldWeakValueCache<Value>& cache_for(Key& key)
    {
        return *m_entries.ensure(key, [] { return make<WrapperWorldWeakValueCache<Value>>(); });
    }

    template<typename Callback>
    void for_each(Callback callback)
    {
        // The callback must not reenter this map through cache_for() or
        // for_each(); pruning or insertion would invalidate this iteration.
        m_entries.for_each_live_value([&](auto& cache) { callback(*cache); });
    }

    void clear() { m_entries.clear(); }

private:
    // The per-key cache is held behind an OwnPtr so this map can be embedded as a
    // member with only a forward declaration of Value (e.g. WindowProxy in
    // BrowsingContext). Value only needs to be complete where cache_for() is
    // instantiated and where this map is destroyed.
    GC::WeakHashMap<Key, NonnullOwnPtr<WrapperWorldWeakValueCache<Value>>> m_entries;
};

}
