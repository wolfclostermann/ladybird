/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibWeb/ContentSecurityPolicy/Policy.h>
#include <LibWebCommon/ContentSecurityPolicy/SerializedPolicyDirectives.h>

using namespace Web::ContentSecurityPolicy;

// The directives of a policy, as "name value value; name value", to compare them.
static ByteString describe(Vector<Directives::SerializedDirective> const& directives)
{
    StringBuilder builder;
    for (auto const& directive : directives) {
        if (!builder.is_empty())
            builder.append("; "sv);
        builder.appendff("{}", directive.name.view());
        for (auto const& value : directive.value)
            builder.appendff(" {}", value);
    }
    return builder.to_byte_string();
}

static ByteString describe(Policy const& policy)
{
    Vector<Directives::SerializedDirective> directives;
    for (auto const& directive : policy.directives())
        directives.append(directive.serialize());
    return describe(directives);
}

static constexpr struct {
    StringView serialized;
    StringView directives;
} serialized_policies[] = {
    { ""sv, ""sv },
    { " ; ;; "sv, ""sv },
    { "script-src 'self'"sv, "script-src 'self'"sv },
    { "script-src 'self'; object-src 'self';"sv, "script-src 'self'; object-src 'self'"sv },
    { "  SCRIPT-Src\t'self' \f 'wasm-unsafe-eval'  "sv, "script-src 'self' 'wasm-unsafe-eval'"sv },
    { "default-src"sv, "default-src"sv },
    { "script-src 'none'; script-src *"sv, "script-src 'none'"sv },
    { "script-src 'none'; Script-SRC *"sv, "script-src 'none'"sv },
    { "script-src https://ex\xC3\xA4mple.com; object-src 'none'"sv, "object-src 'none'"sv },
    { "script-src 'self',object-src *"sv, "script-src 'self',object-src *"sv },
    { "sandbox allow-scripts allow-forms; script-src 'self' 'unsafe-inline'"sv, "sandbox allow-scripts allow-forms; script-src 'self' 'unsafe-inline'"sv },
    { "script-src\v'self'"sv, "script-src\v'self'"sv },
};

TEST_CASE(serialized_policies_split_into_their_directives)
{
    for (auto const& [serialized, directives] : serialized_policies)
        EXPECT_EQ(describe(parse_the_directives_of_a_serialized_csp(serialized)), directives);
}

// The browser reads policies with the shared function. It must see the directives LibWeb enforces, or it would let a
// policy through that LibWeb reads otherwise.
TEST_CASE(libweb_parses_the_same_directives)
{
    for (auto const& [serialized, directives] : serialized_policies) {
        auto policy = Policy::parse_a_serialized_csp(MUST(String::from_utf8(serialized)), PolicySource::Header, Policy::Disposition::Enforce);
        EXPECT_EQ(describe(*policy), describe(parse_the_directives_of_a_serialized_csp(serialized)));
        EXPECT_EQ(describe(*policy), directives);
    }
}
