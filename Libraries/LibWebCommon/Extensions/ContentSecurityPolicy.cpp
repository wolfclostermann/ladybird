/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AllOf.h>
#include <AK/AnyOf.h>
#include <AK/CharacterTypes.h>
#include <AK/StringBuilder.h>
#include <LibWebCommon/ContentSecurityPolicy/SerializedPolicyDirectives.h>
#include <LibWebCommon/Extensions/ContentSecurityPolicy.h>

namespace Web::Extensions {

using ContentSecurityPolicy::Directives::SerializedDirective;

// The directives that decide what script, workers and plugins a page may run, each with the directives it falls back
// to when the policy lacks it, as CSP3 says, in order.
// https://w3c.github.io/webappsec-csp/#directive-fallback-list
struct ScriptDirective {
    StringView name;
    Array<StringView, 4> fallbacks;
};
static constexpr ScriptDirective script_directives[] = {
    { "script-src-elem"sv, { "script-src-elem"sv, "script-src"sv, "default-src"sv, {} } },
    { "script-src-attr"sv, { "script-src-attr"sv, "script-src"sv, "default-src"sv, {} } },
    { "script-src"sv, { "script-src"sv, "default-src"sv, {}, {} } },
    { "worker-src"sv, { "worker-src"sv, "child-src"sv, "script-src"sv, "default-src"sv } },
    { "object-src"sv, { "object-src"sv, "default-src"sv, {}, {} } },
};

// The sources a policy may give script in Manifest V3: none but the extension's own files, and WebAssembly.
static bool is_secure_manifest_v3_source(StringView source)
{
    return source.equals_ignoring_ascii_case("'self'"sv)
        || source.equals_ignoring_ascii_case("'none'"sv)
        || source.equals_ignoring_ascii_case("'wasm-unsafe-eval'"sv);
}

// In Manifest V2, also eval(), blob: and filesystem: URLs, and script from a named host over HTTPS.
static bool is_secure_manifest_v2_source(StringView source)
{
    if (is_secure_manifest_v3_source(source)
        || source.equals_ignoring_ascii_case("'unsafe-eval'"sv)
        || source.equals_ignoring_ascii_case("blob:"sv)
        || source.equals_ignoring_ascii_case("filesystem:"sv))
        return true;

    // NB: A host with a wildcard, or none, would let any site serve the script.
    if (!source.starts_with("https://"sv, CaseSensitivity::CaseInsensitive))
        return false;
    auto host = source.substring_view("https://"sv.length());
    if (auto end = host.find_any_of("/:"sv); end.has_value())
        host = host.substring_view(0, *end);
    if (host.is_empty() || host.contains('*') || !host.contains('.') || host.starts_with('.') || host.ends_with('.'))
        return false;
    return all_of(host, [](char c) { return is_ascii_alphanumeric(c) || c == '-' || c == '.'; });
}

static Optional<size_t> index_of_directive(Vector<SerializedDirective> const& directives, StringView name)
{
    return directives.find_first_index_if([&](SerializedDirective const& directive) { return directive.name == name; });
}

static String serialize(Vector<SerializedDirective> const& directives)
{
    StringBuilder builder;
    for (auto const& directive : directives) {
        if (!builder.is_empty())
            builder.append(' ');
        builder.append(MUST(directive.name.view().to_utf8()));
        for (auto const& source : directive.value) {
            builder.append(' ');
            builder.append(source.to_utf8());
        }
        builder.append(';');
    }
    return MUST(builder.to_string());
}

// A policy is served as a response header, which no control character or byte beyond ASCII may break into.
static bool is_serializable_policy(StringView policy)
{
    return all_of(policy, [](char c) { return c >= 0x20 && c < 0x7f; });
}

enum class Insecure : u8 {
    IsAnError,
    IsTakenOut,
};

// NB: These return the policy as it is to be used, or why it may not be, in a struct of its own, as ErrorOr cannot tell
//     a String it holds from a String error.
struct CheckedPolicy {
    String policy;
};

static ErrorOr<CheckedPolicy, String> checked_policy(String const& policy, StringView key, Insecure insecure, bool (*is_secure)(StringView), Vector<String>& warnings)
{
    if (!is_serializable_policy(policy))
        return MUST(String::formatted("'{}': The policy holds a character that is not printable ASCII.", key));

    auto directives = ContentSecurityPolicy::parse_the_directives_of_a_serialized_csp(policy);

    // NB: A policy without script-src or object-src, nor default-src for them to fall back to, would leave script and
    //     plugins unrestricted. So, as Chromium does, it gets the default for each.
    auto changed = false;
    for (auto name : { "script-src"sv, "object-src"sv }) {
        if (index_of_directive(directives, name).has_value() || index_of_directive(directives, "default-src"sv).has_value())
            continue;
        directives.append({ .name = Utf16FlyString::from_utf8(name), .value = { Utf16String::from_utf8("'self'"sv) } });
        changed = true;
    }

    // Each directive that decides what script runs, as the policy has it once directives fall back to others.
    Vector<size_t> deciding;
    for (auto const& script_directive : script_directives) {
        for (auto fallback : script_directive.fallbacks) {
            if (fallback.is_empty())
                break;
            if (auto index = index_of_directive(directives, fallback); index.has_value()) {
                if (!deciding.contains_slow(*index))
                    deciding.append(*index);
                break;
            }
        }
    }

    for (auto index : deciding) {
        auto& directive = directives[index];
        auto name = MUST(directive.name.view().to_utf8());
        Vector<Utf16String> kept;
        for (auto const& source : directive.value) {
            auto text = source.to_utf8();
            if (is_secure(text)) {
                kept.append(source);
                continue;
            }
            if (insecure == Insecure::IsAnError)
                return MUST(String::formatted("'{}': Insecure CSP value \"{}\" in directive '{}'.", key, text, name));
            warnings.append(MUST(String::formatted("'{}': Ignored insecure CSP value \"{}\" in directive '{}'.", key, text, name)));
            changed = true;
        }
        if (kept.is_empty() && !directive.value.is_empty())
            kept.append(Utf16String::from_utf8("'none'"sv));
        directive.value = move(kept);
    }
    if (!changed)
        return CheckedPolicy { policy };
    return CheckedPolicy { serialize(directives) };
}

// A sandboxed page may run its own inline script, as it has an opaque origin and no extension APIs. So its policy must
// sandbox it, without giving it the extension's origin back.
static ErrorOr<CheckedPolicy, String> checked_sandbox_policy(String const& policy)
{
    static constexpr auto key = "content_security_policy.sandbox"sv;
    if (!is_serializable_policy(policy))
        return MUST(String::formatted("'{}': The policy holds a character that is not printable ASCII.", key));

    auto directives = ContentSecurityPolicy::parse_the_directives_of_a_serialized_csp(policy);
    auto sandbox = index_of_directive(directives, "sandbox"sv);
    if (!sandbox.has_value())
        return MUST(String::formatted("'{}': The policy does not sandbox the pages.", key));
    if (any_of(directives[*sandbox].value, [](auto const& token) { return token.to_utf8().equals_ignoring_ascii_case("allow-same-origin"sv); }))
        return MUST(String::formatted("'{}': The policy gives the sandboxed pages the extension's origin.", key));
    return CheckedPolicy { policy };
}

ErrorOr<ManifestContentSecurityPolicy, String> manifest_content_security_policy(JsonObject const& manifest, Vector<String>& warnings)
{
    auto manifest_version = manifest.get_integer<i64>("manifest_version"sv).value_or(3);
    auto value = manifest.get("content_security_policy"sv);

    if (manifest_version == 2) {
        if (!value.has_value())
            return ManifestContentSecurityPolicy { .extension_pages = MUST(String::from_utf8(default_manifest_v2_content_security_policy)), .sandbox = {} };
        if (!value->is_string())
            return "Invalid value for 'content_security_policy'."_string;
        auto checked = TRY(checked_policy(value->as_string(), "content_security_policy"sv, Insecure::IsTakenOut, is_secure_manifest_v2_source, warnings));
        return ManifestContentSecurityPolicy { .extension_pages = move(checked.policy), .sandbox = {} };
    }

    ManifestContentSecurityPolicy result { .extension_pages = MUST(String::from_utf8(default_manifest_v3_content_security_policy)), .sandbox = {} };
    if (!value.has_value())
        return result;
    if (!value->is_object())
        return "Invalid value for 'content_security_policy'."_string;

    auto const& policies = value->as_object();
    if (auto extension_pages = policies.get("extension_pages"sv); extension_pages.has_value()) {
        if (!extension_pages->is_string())
            return "Invalid value for 'content_security_policy.extension_pages'."_string;
        result.extension_pages = TRY(checked_policy(extension_pages->as_string(), "content_security_policy.extension_pages"sv, Insecure::IsAnError, is_secure_manifest_v3_source, warnings)).policy;
    }
    if (auto sandbox = policies.get("sandbox"sv); sandbox.has_value()) {
        if (!sandbox->is_string())
            return "Invalid value for 'content_security_policy.sandbox'."_string;
        result.sandbox = TRY(checked_sandbox_policy(sandbox->as_string())).policy;
    }
    return result;
}

}
