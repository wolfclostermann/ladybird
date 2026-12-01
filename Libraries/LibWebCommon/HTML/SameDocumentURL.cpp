/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebCommon/HTML/BrowsingContext.h>
#include <LibWebCommon/HTML/SameDocumentURL.h>

namespace Web::HTML {

bool may_change_url_within_document(URL::Origin const& document_origin, URL::URL const& creation_url, URL::URL const& current_url, URL::URL const& target)
{
    // A fragment navigation, which any document may make, as of a blob: or PDF document.
    if (target.equals(current_url, URL::ExcludeFragment::Yes))
        return true;

    // NB: These URLs name no origin of their own, so that a document taking one can't pass for another's.
    if (url_matches_about_blank(target) || url_matches_about_srcdoc(target))
        return true;

    // NB: URL::origin() of a file: URL is opaque, so file: documents are told apart by their origins' kind.
    if (document_origin.is_file_origin())
        return target.scheme() == "file"sv;

    if (!document_origin.is_opaque())
        return target.scheme() == document_origin.scheme() && target.origin().is_same_origin(document_origin);

    // A sandboxed document of a URL with an origin may take that origin's URLs, as the spec's URL-based rule allows.
    if (auto creation_origin = creation_url.origin(); !creation_origin.is_opaque())
        return target.scheme() == creation_origin.scheme() && target.origin().is_same_origin(creation_origin);

    // NB: document.open() gives a document the URL of a document of its origin, which for an opaque origin is one made
    //     from a data: URL, or one about:blank shares the origin of.
    return target.scheme() == "data"sv;
}

}
