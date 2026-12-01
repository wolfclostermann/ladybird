/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibURL/Origin.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Export.h>

namespace Web::HTML {

// Whether a document may have its URL changed to target without a navigation to another document, as the renderer
// hosting it may report: by a fragment navigation, history.pushState() or replaceState(), the navigation API's
// intercept(), or document.open().
// https://html.spec.whatwg.org/multipage/browsing-the-web.html#url-and-history-update-steps
// Each of these keeps the document's origin, so a URL of another origin is one no honest renderer reports; like
// Chromium's check that a same-document navigation cannot change origins (CanCommitOriginAndUrl). A document with an
// opaque origin may have the URLs of the origin of its creation URL, if it has one, or else only its own and data:
// URLs. Any document may become about:blank or about:srcdoc, which claim no origin.
WEBCOMMON_API bool may_change_url_within_document(URL::Origin const& document_origin, URL::URL const& creation_url, URL::URL const& current_url, URL::URL const& target);

}
