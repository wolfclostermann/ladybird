/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/HTML/SameDocumentURL.h>

static URL::URL url(StringView text)
{
    auto parsed = URL::Parser::basic_parse(text);
    VERIFY(parsed.has_value());
    return parsed.release_value();
}

struct Row {
    StringView creation_url;
    StringView current_url;
    StringView target;
    bool allowed;
};

// The document's origin is its creation URL's, unless the row says it is opaque.
static void check(Row const& row, Optional<URL::Origin> document_origin = {})
{
    auto creation_url = url(row.creation_url);
    auto origin = document_origin.value_or_lazy_evaluated([&] { return creation_url.origin(); });
    auto allowed = Web::HTML::may_change_url_within_document(origin, creation_url, url(row.current_url), url(row.target));
    if (allowed != row.allowed)
        FAIL(ByteString::formatted("{} -> {} from {}: expected {}", row.current_url, row.target, row.creation_url, row.allowed ? "allowed" : "refused"));
}

TEST_CASE(same_origin_urls_are_allowed)
{
    for (auto const& row : Array {
             Row { "https://a.test/page"sv, "https://a.test/page"sv, "https://a.test/other?query#fragment"sv, true },
             Row { "https://a.test/page"sv, "https://a.test/page"sv, "https://a.test/page#fragment"sv, true },
             Row { "https://a.test/page"sv, "https://a.test/pushed"sv, "https://a.test/"sv, true },
             Row { "https://a.test/page"sv, "https://a.test/page"sv, "about:blank"sv, true },
             Row { "https://a.test/page"sv, "https://a.test/page"sv, "about:srcdoc"sv, true },
             Row { "chrome-extension://abcdefghijklmnopabcdefghijklmnop/page.html"sv, "chrome-extension://abcdefghijklmnopabcdefghijklmnop/page.html"sv, "chrome-extension://abcdefghijklmnopabcdefghijklmnop/other.html"sv, true },
             // A blob: or PDF document's fragment navigations.
             Row { "blob:https://a.test/0e4a7a5c-7c0f-4f53-8f00-3a2c5a1c2d3e"sv, "blob:https://a.test/0e4a7a5c-7c0f-4f53-8f00-3a2c5a1c2d3e"sv, "blob:https://a.test/0e4a7a5c-7c0f-4f53-8f00-3a2c5a1c2d3e#anchor"sv, true },
             Row { "https://a.test/doc.pdf"sv, "https://a.test/doc.pdf"sv, "https://a.test/doc.pdf#page=2"sv, true },
             // An initial about:blank document that document.open() gives the URL of its creator's document.
             Row { "https://a.test/"sv, "about:blank"sv, "https://a.test/parent"sv, true },
             Row { "file:///home/user/a.html"sv, "file:///home/user/a.html"sv, "file:///home/user/b.html?x"sv, true },
         }) {
        check(row);
    }
}

TEST_CASE(urls_of_other_origins_are_refused)
{
    for (auto const& row : Array {
             Row { "https://a.test/page"sv, "https://a.test/page"sv, "https://b.test/page"sv, false },
             Row { "https://a.test/page"sv, "https://a.test/page"sv, "http://a.test/page"sv, false },
             Row { "https://a.test/page"sv, "https://a.test/page"sv, "https://a.test:8443/page"sv, false },
             Row { "https://a.test/page"sv, "https://a.test/page"sv, "https://sub.a.test/page"sv, false },
             Row { "https://a.test/page"sv, "https://a.test/page"sv, "chrome-extension://abcdefghijklmnopabcdefghijklmnop/page.html"sv, false },
             Row { "https://a.test/page"sv, "https://a.test/page"sv, "file:///etc/passwd"sv, false },
             Row { "https://a.test/page"sv, "https://a.test/page"sv, "data:text/html,x"sv, false },
             Row { "https://a.test/page"sv, "https://a.test/page"sv, "blob:https://a.test/0e4a7a5c-7c0f-4f53-8f00-3a2c5a1c2d3e"sv, false },
             Row { "file:///home/user/a.html"sv, "file:///home/user/a.html"sv, "https://a.test/"sv, false },
             Row { "blob:https://a.test/0e4a7a5c-7c0f-4f53-8f00-3a2c5a1c2d3e"sv, "blob:https://a.test/0e4a7a5c-7c0f-4f53-8f00-3a2c5a1c2d3e"sv, "https://b.test/"sv, false },
         }) {
        check(row);
    }
}

TEST_CASE(documents_with_opaque_origins_keep_to_the_urls_they_could_have)
{
    auto opaque = URL::Origin::create_opaque();

    // A sandboxed document of an https: URL, which may still take that origin's URLs.
    check({ "https://a.test/sandboxed"sv, "https://a.test/sandboxed"sv, "https://a.test/pushed"sv, true }, opaque);
    check({ "https://a.test/sandboxed"sv, "https://a.test/sandboxed"sv, "https://b.test/"sv, false }, opaque);

    // A data: document, and the about:blank documents of its origin, which document.open() can give its URL.
    check({ "data:text/html,x"sv, "data:text/html,x"sv, "data:text/html,x#fragment"sv, true }, opaque);
    check({ "about:blank"sv, "about:blank"sv, "data:text/html,x"sv, true }, opaque);
    check({ "data:text/html,x"sv, "data:text/html,x"sv, "https://a.test/"sv, false }, opaque);
    check({ "data:text/html,x"sv, "data:text/html,x"sv, "chrome-extension://abcdefghijklmnopabcdefghijklmnop/page.html"sv, false }, opaque);
    check({ "data:text/html,x"sv, "data:text/html,x"sv, "file:///etc/passwd"sv, false }, opaque);
    check({ "data:text/html,x"sv, "data:text/html,x"sv, "about:blank"sv, true }, opaque);
}
