/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Extensions/ResourcePath.h>

namespace Web::Extensions {

static bool is_valid_relative_path(StringView path)
{
    if (path.is_empty())
        return false;
    if (any_of(path, [](char c) { return static_cast<u8>(c) < 0x20 || c == 0x7F || c == '\\'; }))
        return false;

    auto segments = path.split_view('/', SplitBehavior::KeepEmpty);
    for (size_t i = 0; i < segments.size(); ++i) {
        auto segment = segments[i];
        // NB: Only the last segment may be empty, for a path that ends in '/'.
        if (segment.is_empty() && (i + 1 < segments.size() || segments.size() == 1))
            return false;
        if (segment == "."sv || segment == ".."sv)
            return false;
    }

    auto first_segment = segments.first();
    if (first_segment.contains(':'))
        return false;
    if (first_segment.equals_ignoring_ascii_case("_metadata"sv))
        return false;
    return true;
}

// Whether a percent-encoded path encodes a byte that it may not have once decoded: a control character, '/' or '\'.
static bool encodes_a_refused_byte(StringView path)
{
    for (size_t i = 0; i < path.length(); ++i) {
        if (path[i] != '%')
            continue;
        if (i + 2 >= path.length() || !is_ascii_hex_digit(path[i + 1]) || !is_ascii_hex_digit(path[i + 2]))
            continue;
        auto byte = static_cast<u8>(parse_ascii_hex_digit(path[i + 1]) * 16 + parse_ascii_hex_digit(path[i + 2]));
        if (byte < 0x20 || byte == 0x7F || byte == '/' || byte == '\\')
            return true;
    }
    return false;
}

Optional<ResourcePath> ResourcePath::from_url_path(StringView serialized_path)
{
    if (!serialized_path.starts_with('/'))
        return {};
    auto encoded = serialized_path.substring_view(1);
    if (encoded.contains('\\') || encodes_a_refused_byte(encoded))
        return {};

    auto decoded = URL::percent_decode(encoded);
    if (!is_valid_relative_path(decoded))
        return {};
    return ResourcePath { move(decoded) };
}

Optional<ResourcePath> ResourcePath::from_manifest_string(StringView string)
{
    if (string.starts_with('/'))
        string = string.substring_view(1);
    if (!is_valid_relative_path(string))
        return {};
    return ResourcePath { string };
}

}
