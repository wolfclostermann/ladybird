/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! AuthenticatorAttestationResponse, https://w3c.github.io/webauthn/#authenticatorattestationresponse

use ak::Utf16String;
use libjs_rust::api::{ArrayBuffer, Gc, Trace};

use super::authenticator_response::AuthenticatorResponse;
use crate::bindings::interface::{Inherits, Wrappable};
use crate::bindings::{CallContext, WebIdlResult};

#[derive(Trace)]
#[gc(crate = libjs_rust)]
pub(crate) struct AuthenticatorAttestationResponse {
    response: AuthenticatorResponse,
    attestation_object: Gc<ArrayBuffer>,
    authenticator_data: Gc<ArrayBuffer>,
    public_key: Option<Gc<ArrayBuffer>>,
    #[gc(untraced)]
    public_key_algorithm: i32,
    #[gc(untraced)]
    transports: Vec<Utf16String>,
}

impl Wrappable for AuthenticatorAttestationResponse {}

impl Inherits<AuthenticatorResponse> for AuthenticatorAttestationResponse {
    fn parent(&self) -> &AuthenticatorResponse {
        &self.response
    }
}

impl AuthenticatorAttestationResponse {
    #[allow(dead_code, reason = "nothing creates credentials yet")]
    pub(crate) fn new(
        response: AuthenticatorResponse,
        attestation_object: Gc<ArrayBuffer>,
        authenticator_data: Gc<ArrayBuffer>,
        public_key: Option<Gc<ArrayBuffer>>,
        public_key_algorithm: i32,
        transports: Vec<Utf16String>,
    ) -> Self {
        Self {
            response,
            attestation_object,
            authenticator_data,
            public_key,
            public_key_algorithm,
            transports,
        }
    }

    // https://w3c.github.io/webauthn/#dom-authenticatorattestationresponse-attestationobject
    pub(crate) fn attestation_object(&self, _: &mut CallContext) -> WebIdlResult<Gc<ArrayBuffer>> {
        Ok(self.attestation_object)
    }

    // https://w3c.github.io/webauthn/#dom-authenticatorattestationresponse-gettransports
    pub(crate) fn get_transports(&self, _: &mut CallContext) -> WebIdlResult<Vec<Utf16String>> {
        Ok(self.transports.clone())
    }

    // https://w3c.github.io/webauthn/#dom-authenticatorattestationresponse-getauthenticatordata
    pub(crate) fn get_authenticator_data(&self, _: &mut CallContext) -> WebIdlResult<Gc<ArrayBuffer>> {
        Ok(self.authenticator_data)
    }

    // https://w3c.github.io/webauthn/#dom-authenticatorattestationresponse-getpublickey
    pub(crate) fn get_public_key(&self, _: &mut CallContext) -> WebIdlResult<Option<Gc<ArrayBuffer>>> {
        Ok(self.public_key)
    }

    // https://w3c.github.io/webauthn/#dom-authenticatorattestationresponse-getpublickeyalgorithm
    pub(crate) fn get_public_key_algorithm(&self, _: &mut CallContext) -> WebIdlResult<i32> {
        Ok(self.public_key_algorithm)
    }
}
