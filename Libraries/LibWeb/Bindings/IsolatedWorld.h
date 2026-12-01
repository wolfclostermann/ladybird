/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/FlyString.h>
#include <LibGC/Ptr.h>
#include <LibJS/Forward.h>
#include <LibWeb/Export.h>
#include <LibWeb/Forward.h>

namespace Web::Bindings {

// Creates a realm in an isolated world of window: a realm of its own, with its own intrinsics, whose global object is
// another wrapper of window in a wrapper world of its own. Script there shares the DOM with the page, but none of the
// page's JavaScript objects. The world's logical ID says which isolated world it is a part of (see
// WrapperWorld::logical_id()), such as the extension whose content scripts run in it.
//
// NB: This creates the realm for whoever asks. Whether an extension's code may enter the document at all is decided
//     before this, in Extensions::realm_for_extension_code(), the one place extensions get their realms from.
WEB_API GC::Ref<JS::Realm> create_isolated_world_realm(HTML::Window&, FlyString logical_id);

// Whether this process has ever created an isolated world. Until it has, no JS value can be in a world other than the
// main one, so the checks of values that cross worlds have nothing to do.
WEB_API bool isolated_worlds_exist();

}
