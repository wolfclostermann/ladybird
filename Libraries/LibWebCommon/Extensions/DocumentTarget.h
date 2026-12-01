/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Types.h>
#include <LibIPC/Forward.h>
#include <LibWebCommon/Export.h>
#include <LibWebCommon/HTML/CrossProcessId.h>

namespace Web::Extensions {

// A document an extension API acts on: the frame the extension names, and the document the UI process checked in it.
// Both processes know a document by the same ID, so the UI decides for that document, and the process that acts refuses
// any other document the frame shows by then.
struct DocumentTarget {
    u64 frame_id { 0 };
    HTML::CrossProcessId document_id;

    bool operator==(DocumentTarget const&) const = default;
};

// The documentId by which the extension APIs show a document (runtime.getContexts, webNavigation, MessageSender): 32
// uppercase hexadecimal digits, as Chromium's.
WEBCOMMON_API String serialize_document_id(HTML::CrossProcessId);

// The document a documentId names, if it is one that serialize_document_id() could have given. Letters may be in either
// case; anything else, and an ID no process could have allocated, is refused.
WEBCOMMON_API Optional<HTML::CrossProcessId> parse_document_id(StringView);

}

namespace IPC {

template<>
WEBCOMMON_API ErrorOr<void> encode(Encoder&, Web::Extensions::DocumentTarget const&);
template<>
WEBCOMMON_API ErrorOr<Web::Extensions::DocumentTarget> decode(Decoder&);

}
