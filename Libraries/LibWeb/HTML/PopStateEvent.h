/*
 * Copyright (c) 2024, Aliaksandr Kalenik <kalenik.aliaksandr@gmail.com>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Utf16FlyString.h>
#include <AK/Utf16String.h>
#include <LibJS/Forward.h>
#include <LibWeb/Bindings/PopStateEvent.h>
#include <LibWeb/Bindings/WorldSafeValue.h>
#include <LibWeb/DOM/Event.h>
#include <LibWebCommon/HighResolutionTime/DOMHighResTimeStamp.h>

namespace Web::HTML {

using PopStateEventInit = Bindings::PopStateEventInit;

class PopStateEvent final : public DOM::Event {
    WEB_WRAPPABLE(PopStateEvent, DOM::Event);
    GC_DECLARE_ALLOCATOR(PopStateEvent);

public:
    [[nodiscard]] static GC::Ref<PopStateEvent> create(FlyString const& event_name, PopStateEventInit const&, HighResolutionTime::DOMHighResTimeStamp);
    [[nodiscard]] static GC::Ref<PopStateEvent> create(Utf16String const& event_name, PopStateEventInit const&, HighResolutionTime::DOMHighResTimeStamp);
    [[nodiscard]] static GC::Ref<PopStateEvent> create(Utf16FlyString const& event_name, PopStateEventInit const&);
    [[nodiscard]] static GC::Ref<PopStateEvent> create(FlyString const& event_name, Bindings::WorldSafeValue state, HighResolutionTime::DOMHighResTimeStamp);

    JS::Value state(JS::Realm& realm) const { return m_state.get(realm); }
    bool has_ua_visual_transition() const { return m_has_ua_visual_transition; }

private:
    PopStateEvent(FlyString const& event_name, PopStateEventInit const& event_init, HighResolutionTime::DOMHighResTimeStamp);
    PopStateEvent(Utf16FlyString const& event_name, PopStateEventInit const& event_init, HighResolutionTime::DOMHighResTimeStamp);
    PopStateEvent(FlyString const& event_name, Bindings::WorldSafeValue state, HighResolutionTime::DOMHighResTimeStamp);

    virtual void visit_edges(GC::Cell::Visitor& visitor) override;

    Bindings::WorldSafeValue m_state;
    bool m_has_ua_visual_transition { false };
};

}
