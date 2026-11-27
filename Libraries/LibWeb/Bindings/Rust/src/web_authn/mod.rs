/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! Web Authentication, https://w3c.github.io/webauthn/
//!
//! Ladybird has no authenticator yet, so nothing here creates credentials. The interfaces still exist, as sites check
//! for them, and password managers that are extensions make their own objects of them.

pub(crate) mod authenticator_assertion_response;
pub(crate) mod authenticator_attestation_response;
pub(crate) mod authenticator_response;
pub(crate) mod public_key_credential;
