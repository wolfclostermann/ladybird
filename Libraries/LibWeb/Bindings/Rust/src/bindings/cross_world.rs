/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! JS values that cross between wrapper worlds. The gate is LibWeb's C++ Bindings::value_for_world()
//! (Libraries/LibWeb/Bindings/CrossWorld.h), so that there is one.

use libjs_rust::api::Value;

use crate::bindings::CallContext;
use crate::bindings::services::web_bindings_value_for_world;

/// The value as script of the realm of the call context may see it: the value itself if it is a primitive or belongs
/// to the realm, and otherwise what Bindings::value_for_world() gives for a value of another wrapper world.
pub(crate) fn value_for_world(cx: &CallContext, value: Value) -> Value {
    if !value.is_object() {
        return value;
    }
    let realm = cx.realm();
    if value.as_object().shape().realm() == realm {
        return value;
    }
    // SAFETY: The realm and the value are live, and LibWeb returns a live value.
    unsafe { Value::from_raw(web_bindings_value_for_world(realm.as_ptr().cast(), value.to_raw())) }
}
