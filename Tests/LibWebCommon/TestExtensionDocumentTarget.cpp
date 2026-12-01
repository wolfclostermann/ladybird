/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/MemoryStream.h>
#include <AK/NumericLimits.h>
#include <AK/Queue.h>
#include <LibIPC/Attachment.h>
#include <LibIPC/Decoder.h>
#include <LibIPC/Encoder.h>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Extensions/DocumentTarget.h>

using Web::Extensions::parse_document_id;
using Web::Extensions::serialize_document_id;
using Web::HTML::CrossProcessId;

TEST_CASE(document_ids_round_trip)
{
    for (auto id : { CrossProcessId { 1, 1 }, CrossProcessId { 0x1234, 0xabcdef }, CrossProcessId { NumericLimits<u64>::max(), NumericLimits<u64>::max() } }) {
        auto text = serialize_document_id(id);
        EXPECT_EQ(text.bytes().size(), 32u);
        EXPECT_EQ(parse_document_id(text), id);
    }
    EXPECT_EQ(serialize_document_id({ 0x1234, 0xabcdef }), "00000000000012340000000000ABCDEF"sv);
    EXPECT_EQ(parse_document_id("00000000000012340000000000abcdef"sv), (CrossProcessId { 0x1234, 0xabcdef }));
}

TEST_CASE(document_ids_that_name_no_document_are_refused)
{
    // Wrong lengths.
    EXPECT(!parse_document_id(""sv).has_value());
    EXPECT(!parse_document_id("0000000000001234000000000ABCDEF"sv).has_value());
    EXPECT(!parse_document_id("00000000000012340000000000ABCDEF0"sv).has_value());
    // Not hexadecimal, or not only.
    EXPECT(!parse_document_id("0000000000001234000000000ABCDEFG"sv).has_value());
    EXPECT(!parse_document_id("+000000000001234000000000ABCDEF0"sv).has_value());
    EXPECT(!parse_document_id(" 0000000000012340000000000ABCDEF"sv).has_value());
    EXPECT(!parse_document_id("0x00000000001234000000000ABCDEF0"sv).has_value());
    // No process allocates either part as 0.
    EXPECT(!parse_document_id("00000000000000000000000000ABCDEF"sv).has_value());
    EXPECT(!parse_document_id("00000000000012340000000000000000"sv).has_value());
}

TEST_CASE(document_targets_cross_ipc)
{
    Web::Extensions::DocumentTarget target { .frame_id = 0x1fffff00000001, .document_id = { 7, 42 } };

    IPC::MessageBuffer buffer;
    IPC::Encoder encoder { buffer };
    TRY_OR_FAIL(encoder.encode(target));

    auto bytes = buffer.take_data();
    FixedMemoryStream stream { bytes.span() };
    Queue<IPC::Attachment> attachments;
    IPC::Decoder decoder { stream, attachments };
    EXPECT_EQ(TRY_OR_FAIL(decoder.decode<Web::Extensions::DocumentTarget>()), target);
}
