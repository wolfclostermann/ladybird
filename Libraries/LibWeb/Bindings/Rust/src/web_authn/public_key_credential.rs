/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! PublicKeyCredential, https://w3c.github.io/webauthn/#publickeycredential

use ak::Utf16String;
use libjs_rust::api::{ArrayBuffer, Gc, Object, PropertyKey, Trace, Value};

use super::authenticator_response::AnyAuthenticatorResponse;
use crate::bindings::interface::{Inherits, Wrappable, create_dictionary_object};
use crate::bindings::promise::{WebIdlPromise, create_resolved_promise};
use crate::bindings::{CallContext, WebIdlResult};
use crate::credential_management::credential::Credential;

#[derive(Trace)]
#[gc(crate = libjs_rust)]
pub(crate) struct PublicKeyCredential {
    credential: Credential,
    raw_id: Gc<ArrayBuffer>,
    response: AnyAuthenticatorResponse,
    authenticator_attachment: Option<Utf16String>,
}

impl Wrappable for PublicKeyCredential {}

impl Inherits<Credential> for PublicKeyCredential {
    fn parent(&self) -> &Credential {
        &self.credential
    }
}

impl PublicKeyCredential {
    #[allow(dead_code, reason = "nothing creates credentials yet")]
    pub(crate) fn new(
        credential: Credential,
        raw_id: Gc<ArrayBuffer>,
        response: AnyAuthenticatorResponse,
        authenticator_attachment: Option<Utf16String>,
    ) -> Self {
        Self {
            credential,
            raw_id,
            response,
            authenticator_attachment,
        }
    }

    // https://w3c.github.io/webauthn/#dom-publickeycredential-rawid
    pub(crate) fn raw_id(&self, _: &mut CallContext) -> WebIdlResult<Gc<ArrayBuffer>> {
        Ok(self.raw_id)
    }

    // https://w3c.github.io/webauthn/#dom-publickeycredential-response
    pub(crate) fn response(&self, _: &mut CallContext) -> WebIdlResult<AnyAuthenticatorResponse> {
        Ok(self.response)
    }

    // https://w3c.github.io/webauthn/#dom-publickeycredential-authenticatorattachment
    pub(crate) fn authenticator_attachment(&self, _: &mut CallContext) -> WebIdlResult<Option<Utf16String>> {
        Ok(self.authenticator_attachment.clone())
    }

    // https://w3c.github.io/webauthn/#dom-publickeycredential-getclientextensionresults
    pub(crate) fn get_client_extension_results(&self, cx: &mut CallContext) -> WebIdlResult<Gc<Object>> {
        // NB: No extension is supported, so none has results.
        Ok(create_dictionary_object(cx))
    }

    // https://w3c.github.io/webauthn/#dom-publickeycredential-isuserverifyingplatformauthenticatoravailable
    pub(crate) fn is_user_verifying_platform_authenticator_available(
        cx: &mut CallContext,
    ) -> WebIdlResult<WebIdlPromise> {
        // NB: There is no platform authenticator.
        Ok(create_resolved_promise(cx.vm(), cx.realm(), Value::from_bool(false)))
    }

    // https://w3c.github.io/webauthn/#dom-publickeycredential-getclientcapabilities
    pub(crate) fn get_client_capabilities(cx: &mut CallContext) -> WebIdlResult<WebIdlPromise> {
        // NB: Without an authenticator, nothing is supported.
        let capabilities = create_dictionary_object(cx);
        for capability in [
            "conditionalCreate",
            "conditionalGet",
            "hybridTransport",
            "passkeyPlatformAuthenticator",
            "userVerifyingPlatformAuthenticator",
            "relatedOrigins",
            "signalAllAcceptedCredentials",
            "signalCurrentUserDetails",
            "signalUnknownCredential",
        ] {
            capabilities.create_data_property_or_throw(
                cx.vm(),
                &PropertyKey::from_utf8(capability),
                Value::from_bool(false),
            )?;
        }
        Ok(create_resolved_promise(
            cx.vm(),
            cx.realm(),
            Value::from_object(capabilities),
        ))
    }
}
