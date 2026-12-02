/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! JS values that objects shared between wrapper worlds keep. The implementation is LibWeb's C++
//! Bindings::WorldSafeValue (Libraries/LibWeb/Bindings/WorldSafeValue.h), so that there is one.

use core::ptr::null_mut;

use libjs_rust::api::{Trace, Value, Vm};

use crate::bindings::CallContext;
use crate::bindings::cpp_cell::CppCell;
use crate::bindings::services::{web_bindings_world_safe_value_get, web_bindings_world_safe_value_state_create};

/// A JS value that an object shared between wrapper worlds keeps, such as the detail of an event. Script of the world
/// that stored it reads the value itself, and script of any other world a copy of it.
#[derive(Trace)]
#[gc(crate = libjs_rust)]
pub(crate) struct WorldSafeValue {
    value: Value,
    state: Option<CppCell>,
}

impl WorldSafeValue {
    /// The value as script of the current realm hands it over, or as the implementation does with no script running.
    pub(crate) fn new(vm: &Vm, value: Value) -> Self {
        if !value.is_object() {
            return Self { value, state: None };
        }
        // SAFETY: The VM and the object are live, and LibWeb returns a live cell or null.
        let state = unsafe {
            web_bindings_world_safe_value_state_create(
                core::ptr::from_ref(vm).cast_mut().cast(),
                value.as_object().as_ptr().cast(),
            )
        };
        let state = if state.is_null() {
            None
        } else {
            // SAFETY: The state is a live cell of LibWeb's C++ code.
            Some(unsafe { CppCell::from_raw(state) })
        };
        Self { value, state }
    }

    /// The value as script of the realm of the call context may see it.
    pub(crate) fn get(&self, cx: &CallContext) -> Value {
        if !self.value.is_object() {
            return self.value;
        }
        let realm = cx.realm();
        if self.state.is_none() && self.value.as_object().shape().realm() == realm {
            return self.value;
        }
        let state = self.state.as_ref().map_or(null_mut(), CppCell::as_ptr);
        // SAFETY: The realm, the value and the state are live, and LibWeb returns a live value.
        unsafe {
            Value::from_raw(web_bindings_world_safe_value_get(
                realm.as_ptr().cast(),
                self.value.to_raw(),
                state,
            ))
        }
    }

    /// The value itself, for steps of the implementation that never hand it to script.
    pub(crate) fn get_without_world_check(&self) -> Value {
        self.value
    }
}
