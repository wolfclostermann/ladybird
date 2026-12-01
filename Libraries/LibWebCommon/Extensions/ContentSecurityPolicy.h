/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/JsonObject.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibWebCommon/Export.h>

// The Content Security Policy of an extension's pages, which its manifest may ask for, within limits: no page of an
// extension may run script from anywhere but the extension itself, nor inline script.
// https://developer.chrome.com/docs/extensions/reference/manifest/content-security-policy
namespace Web::Extensions {

// What Chromium gives an extension's pages when the manifest asks for nothing.
inline constexpr StringView default_manifest_v3_content_security_policy = "script-src 'self'; object-src 'self';"sv;
inline constexpr StringView default_manifest_v2_content_security_policy = "script-src 'self' blob: filesystem:; object-src 'self' blob: filesystem:;"sv;

// What an extension's pages are held to whatever the manifest asks for, as a policy of its own, so that no mistake in
// reading the manifest's can loosen it. Unlike Chromium, no page may load script from localhost.
inline constexpr StringView manifest_v3_content_security_policy_floor = "script-src 'self' 'wasm-unsafe-eval'; object-src 'self';"sv;
inline constexpr StringView manifest_v2_content_security_policy_floor = "script-src 'self' 'unsafe-eval' 'wasm-unsafe-eval' blob: filesystem: https:; object-src 'self' blob: filesystem: https:;"sv;
// What the sandboxed pages a manifest lists are held to, last, as LibWeb takes the last sandbox directive.
inline constexpr StringView sandboxed_page_content_security_policy_floor = "sandbox allow-scripts allow-forms allow-popups allow-modals"sv;
// What Chromium gives the sandboxed pages when the manifest asks for nothing.
inline constexpr StringView default_sandboxed_page_content_security_policy = "sandbox allow-scripts allow-forms allow-popups allow-modals; script-src 'self' 'unsafe-inline' 'unsafe-eval'; child-src 'self';"sv;

struct ManifestContentSecurityPolicy {
    // The policy of the extension's pages.
    String extension_pages;
    // The policy of the pages its manifest lists as sandboxed, if it asks for one.
    Optional<String> sandbox;
};

// Reads the policies a manifest asks for: content_security_policy.extension_pages and .sandbox in Manifest V3, or
// content_security_policy, a string, in Manifest V2. A Manifest V3 policy that would let an extension's pages run
// script from elsewhere, or inline script, is an error, as in Chromium; in Manifest V2, what it allows of that is taken
// out of the policy, with a warning each, as Chromium does. The error says why, as Chromium does.
WEBCOMMON_API ErrorOr<ManifestContentSecurityPolicy, String> manifest_content_security_policy(JsonObject const& manifest, Vector<String>& warnings);

}
