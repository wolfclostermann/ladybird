/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/StringView.h>
#include <AK/Vector.h>
#include <LibWebCommon/ContentSecurityPolicy/Directives/SerializedDirective.h>
#include <LibWebCommon/Export.h>

namespace Web::ContentSecurityPolicy {

// The directives of a serialized CSP, split out as step 3 of "parse a serialized CSP" does, from a string that is
// already decoded. Whatever reads a policy outside of LibWeb, such as the browser when it checks the policy an
// extension's manifest asks for, splits it here, so that it sees the directives LibWeb enforces.
// https://w3c.github.io/webappsec-csp/#abstract-opdef-parse-a-serialized-csp
WEBCOMMON_API Vector<Directives::SerializedDirective> parse_the_directives_of_a_serialized_csp(StringView serialized);

}
