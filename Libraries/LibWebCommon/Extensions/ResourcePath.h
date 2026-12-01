/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteString.h>
#include <AK/Optional.h>
#include <AK/StringView.h>
#include <LibWebCommon/Export.h>

namespace Web::Extensions {

// The path of a file in an extension, relative to its root, as it is both checked and opened: '/'-separated segments,
// none of them empty, "." or "..", with no byte below 0x20, no 0x7F and no '\'. Its first segment is not "_metadata",
// in any case, which holds what the browser keeps about the extension, nor has a ':', as a drive on Windows does. A
// path may end in '/', for a directory.
//
// A path that breaks these rules is refused rather than repaired, as Chromium does, so that what decides whether a file
// may be read and what opens it can never disagree about which file it is.
class WEBCOMMON_API ResourcePath {
public:
    // From the serialized path of a chrome-extension: URL, which is still percent-encoded. Besides the rules above, an
    // encoded control character, '/' or '\' is refused: the URL parser has already resolved the dot segments, so
    // whatever spells one only once decoded came from them.
    static Optional<ResourcePath> from_url_path(StringView serialized_path);

    // From a manifest or an extension API, such as the files of a content script. Nothing is decoded, and the path may
    // start with one '/'.
    static Optional<ResourcePath> from_manifest_string(StringView);

    StringView string() const { return m_path; }

    bool operator==(ResourcePath const&) const = default;

private:
    explicit ResourcePath(ByteString path)
        : m_path(move(path))
    {
    }

    ByteString m_path;
};

}
