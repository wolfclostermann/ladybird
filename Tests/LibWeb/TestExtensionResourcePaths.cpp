/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibWebCommon/Extensions/ResourcePath.h>

using Web::Extensions::ResourcePath;

TEST_CASE(url_paths_that_name_a_file_in_the_extension)
{
    struct Row {
        StringView url_path;
        StringView path;
    };
    for (auto [url_path, path] : Array {
             Row { "/page.html"sv, "page.html"sv },
             Row { "/%70age.html"sv, "page.html"sv },
             Row { "/sub/script.js"sv, "sub/script.js"sv },
             Row { "/a%20b.js"sv, "a b.js"sv },
             Row { "/100%25.txt"sv, "100%.txt"sv },
             Row { "/_favicon/"sv, "_favicon/"sv },
             Row { "/sub/"sv, "sub/"sv },
             Row { "/caf%C3%A9.html"sv, "café.html"sv },
             Row { "/metadata/x"sv, "metadata/x"sv },
             Row { "/_metadata_not/x"sv, "_metadata_not/x"sv },
             // A '%' that starts no escape is left as it is.
             Row { "/50%.txt"sv, "50%.txt"sv },
         }) {
        auto parsed = ResourcePath::from_url_path(url_path);
        EXPECT(parsed.has_value());
        if (parsed.has_value())
            EXPECT_EQ(parsed->string(), path);
    }
}

TEST_CASE(url_paths_that_could_name_another_file_are_refused)
{
    for (auto url_path : {
             // A NUL would end the path where the system reads it, after it was checked whole.
             "/hidden.txt%00.js"sv,
             "/hidden.txt%00/x.js"sv,
             // Encoded separators and the dot segments they spell are not resolved by the URL parser.
             "/%2e%2e%2fmanifest.json"sv,
             "/sub%2f..%2fhidden.txt"sv,
             "/sub%2F..%2Fhidden.txt"sv,
             "/sub%5c..%5chidden.txt"sv,
             "/sub%5C..%5Chidden.txt"sv,
             "/a\\b"sv,
             // Other control characters.
             "/hidden.txt%0a.js"sv,
             "/%01"sv,
             "/%7f"sv,
             "/%7F"sv,
             // Empty segments.
             "/"sv,
             "//hidden.txt"sv,
             "/sub//x"sv,
             // What the browser keeps about the extension, in any case.
             "/_metadata/x"sv,
             "/_METADATA/x"sv,
             "/_Metadata/verified_contents.json"sv,
             // A drive on Windows.
             "/c:/x"sv,
             "/C%3A/x"sv,
             // A path is a URL's serialized path, which starts with '/'.
             "page.html"sv,
         }) {
        EXPECT(!ResourcePath::from_url_path(url_path).has_value());
    }
}

TEST_CASE(manifest_strings_that_name_a_file_in_the_extension)
{
    struct Row {
        StringView string;
        StringView path;
    };
    for (auto [string, path] : Array {
             Row { "content.js"sv, "content.js"sv },
             Row { "/content.js"sv, "content.js"sv },
             Row { "sub/content.js"sv, "sub/content.js"sv },
             // Nothing is decoded.
             Row { "a%20b.js"sv, "a%20b.js"sv },
             Row { "_locales/en/messages.json"sv, "_locales/en/messages.json"sv },
         }) {
        auto parsed = ResourcePath::from_manifest_string(string);
        EXPECT(parsed.has_value());
        if (parsed.has_value())
            EXPECT_EQ(parsed->string(), path);
    }
}

TEST_CASE(manifest_strings_that_could_name_another_file_are_refused)
{
    for (auto string : {
             StringView { "a\0b", 3 },
             "a.js\n"sv,
             "../x"sv,
             "sub/../../x"sv,
             "./x"sv,
             "sub/./x"sv,
             // Only one leading '/' is taken.
             "//etc/hosts"sv,
             "a\\b"sv,
             "c:/x"sv,
             "_metadata/x"sv,
             "_METADATA/x"sv,
             ""sv,
             "/"sv,
             "a//b"sv,
         }) {
        EXPECT(!ResourcePath::from_manifest_string(string).has_value());
    }
}
