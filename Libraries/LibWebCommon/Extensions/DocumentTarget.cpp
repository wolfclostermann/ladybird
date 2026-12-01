/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/StringConversions.h>
#include <LibIPC/Decoder.h>
#include <LibIPC/Encoder.h>
#include <LibWebCommon/Extensions/DocumentTarget.h>

namespace Web::Extensions {

String serialize_document_id(HTML::CrossProcessId id)
{
    return MUST(String::formatted("{:016X}{:016X}", id.namespace_id, id.local_id));
}

Optional<HTML::CrossProcessId> parse_document_id(StringView text)
{
    if (text.length() != 32)
        return {};
    for (auto character : text) {
        if (!is_ascii_hex_digit(character))
            return {};
    }
    auto namespace_id = AK::parse_hexadecimal_number<u64>(text.substring_view(0, 16), TrimWhitespace::No);
    auto local_id = AK::parse_hexadecimal_number<u64>(text.substring_view(16), TrimWhitespace::No);
    if (!namespace_id.has_value() || !local_id.has_value())
        return {};
    // NB: CrossProcessIdAllocator hands out neither part as 0.
    if (*namespace_id == 0 || *local_id == 0)
        return {};
    return HTML::CrossProcessId { .namespace_id = *namespace_id, .local_id = *local_id };
}

}

namespace IPC {

template<>
ErrorOr<void> encode(Encoder& encoder, Web::Extensions::DocumentTarget const& target)
{
    TRY(encoder.encode(target.frame_id));
    TRY(encoder.encode(target.document_id));
    return {};
}

template<>
ErrorOr<Web::Extensions::DocumentTarget> decode(Decoder& decoder)
{
    return Web::Extensions::DocumentTarget {
        .frame_id = TRY(decoder.decode<u64>()),
        .document_id = TRY(decoder.decode<Web::HTML::CrossProcessId>()),
    };
}

}
