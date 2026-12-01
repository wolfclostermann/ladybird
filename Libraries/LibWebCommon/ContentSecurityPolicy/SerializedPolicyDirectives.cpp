/*
 * Copyright (c) 2025, Luke Wilde <luke@ladybird.org>
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/GenericLexer.h>
#include <AK/String.h>
#include <LibWebCommon/ContentSecurityPolicy/SerializedPolicyDirectives.h>
#include <LibWebCommon/Infra/CharacterTypes.h>

namespace Web::ContentSecurityPolicy {

// https://w3c.github.io/webappsec-csp/#abstract-opdef-parse-a-serialized-csp
Vector<Directives::SerializedDirective> parse_the_directives_of_a_serialized_csp(StringView serialized)
{
    Vector<Directives::SerializedDirective> directives;

    // 3. For each token returned by strictly splitting serialized on the U+003B SEMICOLON character (;):
    serialized.for_each_split_view(';', SplitBehavior::KeepEmpty, [&](StringView token) {
        // 1. Strip leading and trailing ASCII whitespace from token.
        auto stripped_token = token.trim(Infra::ASCII_WHITESPACE);

        // 2. If token is an empty string, or if token is not an ASCII string, continue.
        if (stripped_token.is_empty() || !stripped_token.is_ascii())
            return;

        // 3. Let directive name be the result of collecting a sequence of code points from token which are not
        //    ASCII whitespace.
        GenericLexer lexer(stripped_token);
        auto directive_name = lexer.consume_until(Infra::is_ascii_whitespace);

        // 4. Set directive name to be the result of running ASCII lowercase on directive name.
        // Spec Note: Directive names are case-insensitive, that is: script-SRC 'none' and ScRiPt-sRc 'none' are
        //            equivalent.
        auto lowercase_directive_name = Utf16FlyString::from_utf8(directive_name.to_ascii_lowercase_string());

        // 5. If policy’s directive set contains a directive whose name is directive name, continue.
        if (directives.contains([&](auto const& directive) { return directive.name == lowercase_directive_name; })) {
            // Spec Note: In this case, the user agent SHOULD notify developers that a duplicate directive was
            //            ignored. A console warning might be appropriate, for example.
            dbgln("Ignoring duplicate Content Security Policy directive: {}", lowercase_directive_name.view());
            return;
        }

        // 6. Let directive value be the result of splitting token on ASCII whitespace.
        Vector<Utf16String> directive_value;
        for (auto directive_value_view : lexer.consume_all().split_view_if(Infra::is_ascii_whitespace))
            directive_value.append(Utf16String::from_utf8(directive_value_view));

        // 7. Let directive be a new directive whose name is directive name, and value is directive value.
        // 8. Append directive to policy’s directive set.
        directives.append({ move(lowercase_directive_name), move(directive_value) });
    });

    return directives;
}

}
