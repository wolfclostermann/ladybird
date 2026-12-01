/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonObject.h>
#include <AK/JsonParser.h>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Extensions/ContentSecurityPolicy.h>

using Web::Extensions::manifest_content_security_policy;

static JsonObject manifest(StringView json)
{
    return MUST(JsonParser::parse(json)).as_object();
}

TEST_CASE(manifests_without_a_policy_get_chromiums)
{
    Vector<String> warnings;
    auto v3 = manifest_content_security_policy(manifest(R"({"manifest_version":3})"sv), warnings);
    EXPECT(!v3.is_error());
    EXPECT_EQ(v3.value().extension_pages, Web::Extensions::default_manifest_v3_content_security_policy);
    EXPECT(!v3.value().sandbox.has_value());

    auto v2 = manifest_content_security_policy(manifest(R"({"manifest_version":2})"sv), warnings);
    EXPECT(!v2.is_error());
    EXPECT_EQ(v2.value().extension_pages, Web::Extensions::default_manifest_v2_content_security_policy);
    EXPECT(warnings.is_empty());
}

TEST_CASE(secure_manifest_v3_policies_are_kept)
{
    // Bitwarden's.
    Vector<String> warnings;
    auto policy = manifest_content_security_policy(manifest(R"({"manifest_version":3,"content_security_policy":{
        "extension_pages":"script-src 'self' 'wasm-unsafe-eval'; object-src 'self'",
        "sandbox":"sandbox allow-scripts; script-src 'self'"}})"sv),
        warnings);
    if (policy.is_error())
        FAIL(policy.error());
    EXPECT_EQ(policy.value().extension_pages, "script-src 'self' 'wasm-unsafe-eval'; object-src 'self'"sv);
    EXPECT_EQ(policy.value().sandbox, "sandbox allow-scripts; script-src 'self'"sv);
    EXPECT(warnings.is_empty());

    for (auto json : {
             R"({"manifest_version":3,"content_security_policy":{"extension_pages":"default-src 'self'; img-src *"}})"sv,
             R"({"manifest_version":3,"content_security_policy":{"extension_pages":"script-src 'none'; object-src 'none'; style-src 'unsafe-inline' https:"}})"sv,
         }) {
        auto kept = manifest_content_security_policy(manifest(json), warnings);
        EXPECT(!kept.is_error());
    }
    EXPECT(warnings.is_empty());
}

TEST_CASE(manifest_v3_policies_that_allow_remote_or_inline_script_are_errors)
{
    struct Row {
        StringView extension_pages;
        StringView error;
    };
    for (auto [extension_pages, error] : Array {
             Row { "script-src 'self' https://example.com"sv, R"('content_security_policy.extension_pages': Insecure CSP value "https://example.com" in directive 'script-src'.)"sv },
             Row { "script-src 'self' 'unsafe-inline'"sv, R"('content_security_policy.extension_pages': Insecure CSP value "'unsafe-inline'" in directive 'script-src'.)"sv },
             Row { "script-src 'self' 'unsafe-eval'"sv, R"('content_security_policy.extension_pages': Insecure CSP value "'unsafe-eval'" in directive 'script-src'.)"sv },
             Row { "script-src 'self' http://localhost:8080"sv, R"('content_security_policy.extension_pages': Insecure CSP value "http://localhost:8080" in directive 'script-src'.)"sv },
             Row { "default-src *"sv, R"('content_security_policy.extension_pages': Insecure CSP value "*" in directive 'default-src'.)"sv },
             Row { "script-src 'self'; script-src-elem 'self' data:"sv, R"('content_security_policy.extension_pages': Insecure CSP value "data:" in directive 'script-src-elem'.)"sv },
             Row { "script-src 'self'; object-src https:"sv, R"('content_security_policy.extension_pages': Insecure CSP value "https:" in directive 'object-src'.)"sv },
             // Workers fall back to child-src before script-src.
             Row { "script-src 'self'; child-src https://example.com"sv, R"('content_security_policy.extension_pages': Insecure CSP value "https://example.com" in directive 'child-src'.)"sv },
             Row { "script-src 'self' 'nonce-abc'"sv, R"('content_security_policy.extension_pages': Insecure CSP value "'nonce-abc'" in directive 'script-src'.)"sv },
         }) {
        Vector<String> warnings;
        auto json = MUST(String::formatted(R"({{"manifest_version":3,"content_security_policy":{{"extension_pages":"{}"}}}})", extension_pages));
        auto policy = manifest_content_security_policy(manifest(json), warnings);
        EXPECT(policy.is_error());
        if (policy.is_error())
            EXPECT_EQ(policy.error(), error);
    }
}

TEST_CASE(policies_without_script_directives_get_the_defaults)
{
    Vector<String> warnings;
    auto policy = manifest_content_security_policy(manifest(R"({"manifest_version":3,"content_security_policy":{"extension_pages":"img-src *"}})"sv), warnings);
    EXPECT(!policy.is_error());
    EXPECT_EQ(policy.value().extension_pages, "img-src *; script-src 'self'; object-src 'self';"sv);
}

TEST_CASE(manifest_v2_policies_lose_what_is_insecure_with_a_warning)
{
    Vector<String> warnings;
    auto policy = manifest_content_security_policy(manifest(R"({"manifest_version":2,
        "content_security_policy":"script-src 'self' 'unsafe-eval' 'unsafe-inline' https://cdn.example.com http://example.com https://*.example.com http://localhost; object-src 'self' *"})"sv),
        warnings);
    EXPECT(!policy.is_error());
    EXPECT_EQ(policy.value().extension_pages, "script-src 'self' 'unsafe-eval' https://cdn.example.com; object-src 'self';"sv);
    EXPECT_EQ(warnings.size(), 5u);
    if (!warnings.is_empty())
        EXPECT_EQ(warnings[0], R"('content_security_policy': Ignored insecure CSP value "'unsafe-inline'" in directive 'script-src'.)"sv);

    // A directive left with nothing allows nothing.
    warnings.clear();
    policy = manifest_content_security_policy(manifest(R"({"manifest_version":2,"content_security_policy":"default-src *"})"sv), warnings);
    EXPECT(!policy.is_error());
    EXPECT_EQ(policy.value().extension_pages, "default-src 'none';"sv);
    EXPECT_EQ(warnings.size(), 1u);

    // eval() stays allowed in Manifest V2.
    warnings.clear();
    policy = manifest_content_security_policy(manifest(R"({"manifest_version":2,"content_security_policy":"script-src 'self' 'unsafe-eval'; object-src 'self'"})"sv), warnings);
    EXPECT(!policy.is_error());
    EXPECT_EQ(policy.value().extension_pages, "script-src 'self' 'unsafe-eval'; object-src 'self'"sv);
    EXPECT(warnings.is_empty());
}

TEST_CASE(policies_with_characters_a_header_cannot_hold_are_errors)
{
    Vector<String> warnings;
    EXPECT(manifest_content_security_policy(manifest(R"({"manifest_version":3,"content_security_policy":{"extension_pages":"script-src 'self'\r\nX-Other: 1"}})"sv), warnings).is_error());
    EXPECT(manifest_content_security_policy(manifest(R"({"manifest_version":2,"content_security_policy":"script-src 'self' é"})"sv), warnings).is_error());
    EXPECT(manifest_content_security_policy(manifest(R"({"manifest_version":3,"content_security_policy":{"sandbox":"sandbox allow-scripts\n"}})"sv), warnings).is_error());
}

TEST_CASE(sandbox_policies_must_sandbox_without_the_extensions_origin)
{
    Vector<String> warnings;
    EXPECT(manifest_content_security_policy(manifest(R"({"manifest_version":3,"content_security_policy":{"sandbox":"script-src 'self' 'unsafe-inline'"}})"sv), warnings).is_error());
    EXPECT(manifest_content_security_policy(manifest(R"({"manifest_version":3,"content_security_policy":{"sandbox":"sandbox allow-scripts ALLOW-SAME-ORIGIN"}})"sv), warnings).is_error());

    auto policy = manifest_content_security_policy(manifest(R"({"manifest_version":3,"content_security_policy":{"sandbox":"sandbox allow-scripts; script-src 'self' 'unsafe-inline' https://example.com"}})"sv), warnings);
    EXPECT(!policy.is_error());
}

TEST_CASE(policies_of_the_wrong_type_are_errors)
{
    Vector<String> warnings;
    EXPECT(manifest_content_security_policy(manifest(R"({"manifest_version":3,"content_security_policy":"script-src 'self'"})"sv), warnings).is_error());
    EXPECT(manifest_content_security_policy(manifest(R"({"manifest_version":3,"content_security_policy":{"extension_pages":1}})"sv), warnings).is_error());
    EXPECT(manifest_content_security_policy(manifest(R"({"manifest_version":2,"content_security_policy":{"extension_pages":"script-src 'self'"}})"sv), warnings).is_error());
}
