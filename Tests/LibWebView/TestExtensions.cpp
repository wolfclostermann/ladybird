/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Base64.h>
#include <AK/JsonParser.h>
#include <AK/LexicalPath.h>
#include <LibCompress/Deflate.h>
#include <LibCore/Directory.h>
#include <LibCore/File.h>
#include <LibCore/System.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TemporaryDirectory.h>
#include <LibTest/TestCase.h>
#include <LibURL/Origin.h>
#include <LibURL/Parser.h>
#include <LibWebView/ExtensionActions.h>
#include <LibWebView/ExtensionInstaller.h>
#include <LibWebView/ExtensionNavigation.h>
#include <LibWebView/ExtensionPackage.h>
#include <LibWebView/ExtensionRecords.h>
#include <LibWebView/ExtensionUpdater.h>
#include <LibWebView/Extensions.h>
#include <LibWebView/NotificationManager.h>
#include <LibWebView/RecordingNotificationBackend.h>

static WebView::LoadedExtension extension_with_manifest(StringView manifest)
{
    return WebView::LoadedExtension {
        .id = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"_string,
        .name = "Test"_string,
        .version = "1"_string,
        .directory = "/nonexistent"sv,
        .manifest = JsonParser::parse(manifest).release_value().as_object(),
        .content_scripts = {},
        .registered_content_scripts = {},
        .messages_json = {},
        .ui_locale = {},
        .granted_permissions = {},
        .granted_origins = {},
    };
}

static Optional<URL::Origin> origin_of(StringView url)
{
    return URL::Parser::basic_parse(url)->origin();
}

static Web::Extensions::ResourcePath resource(StringView path)
{
    return Web::Extensions::ResourcePath::from_manifest_string(path).release_value();
}

TEST_CASE(manifest_v2_resources_are_accessible_to_every_page)
{
    auto extension = extension_with_manifest(R"({ "manifest_version": 2, "web_accessible_resources": ["images/*.png", "/page.html"] })"sv);

    EXPECT(WebView::is_web_accessible(extension, resource("images/icon.png"sv), origin_of("https://example.com/"sv)));
    EXPECT(WebView::is_web_accessible(extension, resource("page.html"sv), {}));
    EXPECT(!WebView::is_web_accessible(extension, resource("secret.html"sv), origin_of("https://example.com/"sv)));
}

TEST_CASE(manifest_v3_resources_are_accessible_to_the_sites_they_match)
{
    auto extension = extension_with_manifest(R"({ "manifest_version": 3, "web_accessible_resources": [
        { "resources": ["frame.html"], "matches": ["https://*.example.com/*"] },
        { "resources": ["everywhere.css"], "matches": ["<all_urls>"] }
    ] })"sv);

    EXPECT(WebView::is_web_accessible(extension, resource("frame.html"sv), origin_of("https://www.example.com/page"sv)));
    EXPECT(WebView::is_web_accessible(extension, resource("frame.html"sv), origin_of("https://example.com/"sv)));
    EXPECT(!WebView::is_web_accessible(extension, resource("frame.html"sv), origin_of("https://example.org/"sv)));
    EXPECT(!WebView::is_web_accessible(extension, resource("frame.html"sv), origin_of("http://www.example.com/"sv)));
    EXPECT(!WebView::is_web_accessible(extension, resource("frame.html"sv), {}));

    EXPECT(WebView::is_web_accessible(extension, resource("everywhere.css"sv), origin_of("http://127.0.0.1:8000/"sv)));
    EXPECT(!WebView::is_web_accessible(extension, resource("everywhere.css"sv), URL::Origin::create_opaque()));
    EXPECT(!WebView::is_web_accessible(extension, resource("secret.html"sv), origin_of("https://www.example.com/"sv)));
}

// A local file's page is matched as file:///, so patterns that cover local files let it use the resources, as in
// Chromium; a sandboxed local file, like any other opaque origin, still may not.
TEST_CASE(manifest_v3_resources_are_accessible_to_local_files_their_patterns_cover)
{
    auto extension = extension_with_manifest(R"({ "manifest_version": 3, "web_accessible_resources": [
        { "resources": ["everywhere.html"], "matches": ["<all_urls>"] },
        { "resources": ["files.html"], "matches": ["file:///*"] },
        { "resources": ["web.html"], "matches": ["*://*/*"] }
    ] })"sv);

    auto local_file = origin_of("file:///Users/someone/page.html"sv);
    VERIFY(local_file->is_opaque_file_origin());

    EXPECT(WebView::is_web_accessible(extension, resource("everywhere.html"sv), local_file));
    EXPECT(WebView::is_web_accessible(extension, resource("files.html"sv), local_file));
    EXPECT(!WebView::is_web_accessible(extension, resource("web.html"sv), local_file));
    EXPECT(!WebView::is_web_accessible(extension, resource("files.html"sv), origin_of("https://example.com/"sv)));
    EXPECT(!WebView::is_web_accessible(extension, resource("everywhere.html"sv), URL::Origin::create_opaque(URL::Origin::OpaqueData::Type::SandboxedFile)));
    EXPECT(!WebView::is_web_accessible(extension, resource("everywhere.html"sv), URL::Origin::create_opaque()));
}

TEST_CASE(manifest_v3_resources_are_accessible_to_the_extensions_they_name)
{
    auto extension = extension_with_manifest(R"({ "manifest_version": 3, "web_accessible_resources": [
        { "resources": ["for-one.js"], "extension_ids": ["bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"] },
        { "resources": ["for-all.js"], "extension_ids": ["*"] },
        { "resources": ["for-pages.js"], "matches": ["<all_urls>"] }
    ] })"sv);

    auto named = origin_of("chrome-extension://bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb/"sv);
    auto other = origin_of("chrome-extension://cccccccccccccccccccccccccccccccc/"sv);

    EXPECT(WebView::is_web_accessible(extension, resource("for-one.js"sv), named));
    EXPECT(!WebView::is_web_accessible(extension, resource("for-one.js"sv), other));
    EXPECT(WebView::is_web_accessible(extension, resource("for-all.js"sv), other));
    EXPECT(!WebView::is_web_accessible(extension, resource("for-pages.js"sv), other));
    EXPECT(!WebView::is_web_accessible(extension, resource("for-all.js"sv), origin_of("https://example.com/"sv)));
}

namespace {

// An extension's directory, ext/, with a file outside it, secret.txt, beside it.
class ExtensionDirectory {
public:
    ExtensionDirectory()
        : m_root(MUST(FileSystem::real_path(m_directory.path().string())))
    {
        MUST(Core::System::mkdir(directory(), 0700));
        MUST(Core::System::mkdir(join("ext/sub"sv), 0700));
        write_file("ext/page.html"sv, "page"sv);
        write_file("ext/sub/script.js"sv, "script"sv);
        write_file("secret.txt"sv, "secret"sv);
    }

    ByteString directory() const { return join("ext"sv); }
    ByteString join(StringView name) const { return LexicalPath::join(m_root, name).string(); }

    void write_file(StringView name, StringView content) const
    {
        auto file = MUST(Core::File::open(join(name), Core::File::OpenMode::Write));
        MUST(file->write_until_depleted(content));
    }

    WebView::LoadedExtension extension(StringView manifest = "{}"sv) const
    {
        auto extension = extension_with_manifest(manifest);
        extension.directory = directory();
        return extension;
    }

private:
    Test::TemporaryDirectory m_directory { "TestExtensions"sv };
    ByteString m_root;
};

}

// Opens the file a chrome-extension: URL with the path names, as the browser does for a page of https://example.com.
static ErrorOr<IPC::File> open_url_path(WebView::LoadedExtension const& extension, StringView url_path, WebView::ExtensionFileRequester requester)
{
    auto url = URL::Parser::basic_parse(ByteString::formatted("chrome-extension://{}{}", extension.id, url_path));
    if (!url.has_value())
        return Error::from_errno(EACCES);
    auto path = Web::Extensions::ResourcePath::from_url_path(url->serialize_path());
    if (!path.has_value())
        return Error::from_errno(EACCES);
    return WebView::open_extension_resource(extension, *path, requester, origin_of("https://example.com/"sv));
}

static ByteString read_file_of(WebView::LoadedExtension const& extension, StringView url_path, WebView::ExtensionFileRequester requester = WebView::ExtensionFileRequester::ExtensionPage)
{
    auto file = open_url_path(extension, url_path, requester);
    if (file.is_error())
        return {};
    auto stream = MUST(Core::File::adopt_fd(file.value().take_fd(), Core::File::OpenMode::Read));
    auto bytes = MUST(stream->read_until_eof());
    return ByteString { bytes.bytes() };
}

static void expect_refused(WebView::LoadedExtension const& extension, StringView url_path, WebView::ExtensionFileRequester requester = WebView::ExtensionFileRequester::ExtensionPage)
{
    if (!open_url_path(extension, url_path, requester).is_error())
        FAIL(ByteString::formatted("{} was opened", url_path));
}

TEST_CASE(extension_files_open)
{
    ExtensionDirectory directory;
    auto extension = directory.extension();

    EXPECT_EQ(read_file_of(extension, "/page.html"sv), "page"sv);
    EXPECT_EQ(read_file_of(extension, "/sub/script.js"sv), "script"sv);
    EXPECT_EQ(read_file_of(extension, "/sub/../page.html"sv), "page"sv);
    EXPECT_EQ(read_file_of(extension, "/%70age.html"sv), "page"sv);
}

TEST_CASE(paths_leading_out_of_the_extension_are_refused)
{
    ExtensionDirectory directory;
    auto extension = directory.extension();

    // A URL's path has its dot segments resolved, but not those it spells with percent-encoded characters.
    for (auto path : {
             "/../secret.txt"sv,
             "/sub/../../secret.txt"sv,
             "/%2e%2e/secret.txt"sv,
             "/%2E%2E/secret.txt"sv,
             "/%2e%2e%2fsecret.txt"sv,
             "/..%2fsecret.txt"sv,
             "/sub/%2e%2e/%2e%2e/secret.txt"sv,
             "/sub%2f..%2f..%2fsecret.txt"sv,
             "/..%5csecret.txt"sv,
         }) {
        expect_refused(extension, path);
    }

    // An absolute path in the URL's path stays under the extension's directory.
    auto absolute = ByteString::formatted("/{}", directory.join("secret.txt"sv));
    expect_refused(extension, absolute);
    expect_refused(extension, ByteString::formatted("//{}", directory.join("secret.txt"sv)));
}

TEST_CASE(links_leading_out_of_the_extension_are_refused)
{
    ExtensionDirectory directory;
    auto extension = directory.extension();

    MUST(Core::System::symlink(directory.join("secret.txt"sv), directory.join("ext/link.txt"sv)));
    MUST(Core::System::symlink(directory.join(""sv), directory.join("ext/outside"sv)));
    MUST(Core::System::symlink(directory.join("ext/page.html"sv), directory.join("ext/inside.html"sv)));

    expect_refused(extension, "/link.txt"sv);
    expect_refused(extension, "/outside/secret.txt"sv);
    EXPECT_EQ(read_file_of(extension, "/inside.html"sv), "page"sv);
}

TEST_CASE(web_accessible_globs_do_not_lead_out_of_the_extension)
{
    ExtensionDirectory directory;
    auto extension = directory.extension(R"({ "manifest_version": 3, "web_accessible_resources": [
        { "resources": ["*"], "matches": ["<all_urls>"] }
    ] })"sv);

    EXPECT_EQ(read_file_of(extension, "/page.html"sv, WebView::ExtensionFileRequester::WebPage), "page"sv);
    expect_refused(extension, "/%2e%2e/secret.txt"sv, WebView::ExtensionFileRequester::WebPage);
    expect_refused(extension, "/..%2fsecret.txt"sv, WebView::ExtensionFileRequester::WebPage);

    // Web pages may not read the page the browser generates for the extension's background scripts.
    expect_refused(extension, ByteString::formatted("/{}", WebView::generated_background_page_path), WebView::ExtensionFileRequester::WebPage);
}

TEST_CASE(web_pages_read_only_web_accessible_files)
{
    ExtensionDirectory directory;
    auto extension = directory.extension(R"({ "manifest_version": 3, "web_accessible_resources": [
        { "resources": ["sub/*"], "matches": ["<all_urls>"] }
    ] })"sv);

    EXPECT_EQ(read_file_of(extension, "/sub/script.js"sv, WebView::ExtensionFileRequester::WebPage), "script"sv);
    expect_refused(extension, "/page.html"sv, WebView::ExtensionFileRequester::WebPage);
    expect_refused(extension, "/sub/../page.html"sv, WebView::ExtensionFileRequester::WebPage);
    expect_refused(extension, "/sub/%2e%2e/page.html"sv, WebView::ExtensionFileRequester::WebPage);
    expect_refused(extension, "/sub/..%2fpage.html"sv, WebView::ExtensionFileRequester::WebPage);
    expect_refused(extension, "/sub%2f..%2fpage.html"sv, WebView::ExtensionFileRequester::WebPage);
    // An encoded '/' names no file, even where it would lead to one that is web accessible.
    expect_refused(extension, "/page.html/..%2fsub/script.js"sv, WebView::ExtensionFileRequester::WebPage);
}

// A NUL, '/' or '\' that a path spells with percent-encoding would let what checks the path and what opens the file
// disagree about which file it is: "hidden.txt%00.js" is web accessible as a .js file, but was opened as hidden.txt.
TEST_CASE(encoded_nuls_and_separators_do_not_reach_web_accessible_files)
{
    ExtensionDirectory directory;
    directory.write_file("ext/hidden.txt"sv, "hidden"sv);
    auto extension = directory.extension(R"({ "manifest_version": 3, "web_accessible_resources": [
        { "resources": ["*.js"], "matches": ["<all_urls>"] }
    ] })"sv);

    EXPECT_EQ(read_file_of(extension, "/sub/script.js"sv, WebView::ExtensionFileRequester::WebPage), "script"sv);
    for (auto path : { "/hidden.txt%00.js"sv, "/hidden.txt%00/x.js"sv, "/sub%2fscript.js"sv, "/sub%2Fscript.js"sv, "/sub%5cscript.js"sv, "/hidden.txt%0a.js"sv })
        expect_refused(extension, path, WebView::ExtensionFileRequester::WebPage);
}

// A web page learns nothing from why it may not read a file: whether it is there, private, or named by a malformed path.
TEST_CASE(web_pages_get_the_same_error_for_missing_and_private_files)
{
    ExtensionDirectory directory;
    directory.write_file("ext/hidden.txt"sv, "hidden"sv);
    auto extension = directory.extension(R"({ "manifest_version": 3, "web_accessible_resources": [
        { "resources": ["*.js"], "matches": ["<all_urls>"] }
    ] })"sv);

    for (auto path : { "/hidden.txt"sv, "/missing.txt"sv, "/missing.js"sv, "/hidden.txt%00.js"sv, "/missing.txt%00.js"sv, "/..%2fsecret.txt"sv }) {
        auto file = open_url_path(extension, path, WebView::ExtensionFileRequester::WebPage);
        EXPECT(file.is_error());
        if (file.is_error()) {
            EXPECT(file.error().is_errno());
            EXPECT_EQ(file.error().code(), EACCES);
        }
    }
}

// The browser keeps what it knows of the extension in _metadata, which no page may read, in any case.
TEST_CASE(the_metadata_folder_is_not_a_file_of_the_extension)
{
    ExtensionDirectory directory;
    MUST(Core::System::mkdir(directory.join("ext/_metadata"sv), 0700));
    directory.write_file("ext/_metadata/verified_contents.json"sv, "{}"sv);
    auto extension = directory.extension(R"({ "manifest_version": 2, "web_accessible_resources": ["*"] })"sv);

    for (auto path : { "/_metadata/verified_contents.json"sv, "/_METADATA/verified_contents.json"sv, "/_Metadata/verified_contents.json"sv }) {
        expect_refused(extension, path);
        expect_refused(extension, path, WebView::ExtensionFileRequester::WebPage);
    }
}

// On a file system that ignores case, a path may name a file whose name on disk is spelled otherwise. A web page may
// read it only if its name on disk is web accessible too.
TEST_CASE(web_accessible_files_are_matched_by_their_names_on_disk)
{
    ExtensionDirectory directory;
    directory.write_file("ext/Hidden.txt"sv, "hidden"sv);
    auto extension = directory.extension(R"({ "manifest_version": 3, "web_accessible_resources": [
        { "resources": ["hidden.txt", "HIDDEN.TXT"], "matches": ["<all_urls>"] }
    ] })"sv);

    expect_refused(extension, "/hidden.txt"sv, WebView::ExtensionFileRequester::WebPage);
    expect_refused(extension, "/HIDDEN.TXT"sv, WebView::ExtensionFileRequester::WebPage);
    EXPECT_EQ(read_file_of(extension, "/Hidden.txt"sv), "hidden"sv);
}

// The browser unpacks a package's files with one name each. Another name of one would be a hard link from elsewhere.
TEST_CASE(files_of_packages_with_other_names_are_refused)
{
    ExtensionDirectory directory;
    MUST(Core::System::link(directory.join("secret.txt"sv), directory.join("ext/linked.txt"sv)));
    auto extension = directory.extension(R"({ "manifest_version": 2, "web_accessible_resources": ["*"] })"sv);

    EXPECT_EQ(read_file_of(extension, "/linked.txt"sv), "secret"sv);

    extension.location = WebView::ExtensionLocation::ZipFile;
    EXPECT_EQ(read_file_of(extension, "/page.html"sv), "page"sv);
    EXPECT_EQ(read_file_of(extension, "/page.html"sv, WebView::ExtensionFileRequester::WebPage), "page"sv);
    expect_refused(extension, "/linked.txt"sv);
    expect_refused(extension, "/linked.txt"sv, WebView::ExtensionFileRequester::WebPage);
    EXPECT(WebView::read_extension_resource(extension, resource("linked.txt"sv)).is_error());
}

// The files a manifest names are read through the same opener as those pages ask for: a link may not lead out of the
// extension's directory, and a path with a NUL names no file.
TEST_CASE(manifest_files_may_not_be_links_out_of_the_extension)
{
    ExtensionDirectory directory;
    directory.write_file("secret.json"sv, R"({ "secret": { "message": "secret" } })"sv);
    directory.write_file("ext/messages.json"sv, R"({ "name": { "message": "name" } })"sv);
    MUST(Core::System::mkdir(directory.join("ext/_locales"sv), 0700));
    MUST(Core::System::mkdir(directory.join("ext/_locales/en"sv), 0700));
    MUST(Core::System::mkdir(directory.join("ext/_locales/de"sv), 0700));

    auto write_manifest = [&](StringView js) {
        directory.write_file("ext/manifest.json"sv, ByteString::formatted(R"({{ "manifest_version": 3, "name": "__MSG_name__", "version": "1",
            "default_locale": "en", "content_scripts": [{{ "matches": ["<all_urls>"], "js": [{}] }}] }})",
                                                        js));
    };

    // A link inside the directory is followed.
    MUST(Core::System::symlink(directory.join("ext/sub/script.js"sv), directory.join("ext/inside.js"sv)));
    MUST(Core::System::symlink(directory.join("ext/messages.json"sv), directory.join("ext/_locales/en/messages.json"sv)));
    write_manifest(R"("inside.js")"sv);
    auto extension = MUST(WebView::load_unpacked_extension(directory.directory()));
    WebView::localize_extension(extension, Vector { "en"_string });
    EXPECT_EQ(extension.content_scripts.serialized().contains("script"sv), true);
    EXPECT_EQ(extension.name, "name"sv);

    // One that leads out of it is not.
    MUST(Core::System::symlink(directory.join("secret.txt"sv), directory.join("ext/content.js"sv)));
    write_manifest(R"("content.js")"sv);
    EXPECT(WebView::load_unpacked_extension(directory.directory()).is_error());

    MUST(Core::System::symlink(directory.join("secret.json"sv), directory.join("ext/_locales/de/messages.json"sv)));
    write_manifest(R"("sub/script.js")"sv);
    extension = MUST(WebView::load_unpacked_extension(directory.directory()));
    WebView::localize_extension(extension, Vector { "de"_string });
    EXPECT(!extension.messages_json.contains("secret"sv));

    for (auto js : { R"("sub/script.js\u0000.txt")"sv, R"("../secret.txt")"sv, R"("./sub/script.js")"sv, R"("sub//script.js")"sv, R"("sub\\script.js")"sv }) {
        write_manifest(js);
        EXPECT(WebView::load_unpacked_extension(directory.directory()).is_error());
    }
}

// A CRX3 file Chromium packed (--pack-extension) from a folder whose only file is this manifest.json:
// { "manifest_version": 3, "name": "Tiny", "version": "1" }
static constexpr u8 tiny_crx[] = {
    0x43, 0x72, 0x32, 0x34, 0x03, 0x00, 0x00, 0x00, 0x45, 0x02, 0x00, 0x00, 0x12, 0xac, 0x04, 0x0a, 0xa6, 0x02, 0x30,
    0x82, 0x01, 0x22, 0x30, 0x0d, 0x06, 0x09, 0x2a, 0x86, 0x48, 0x86, 0xf7, 0x0d, 0x01, 0x01, 0x01, 0x05, 0x00, 0x03,
    0x82, 0x01, 0x0f, 0x00, 0x30, 0x82, 0x01, 0x0a, 0x02, 0x82, 0x01, 0x01, 0x00, 0xa7, 0xf0, 0xba, 0x4f, 0xf6, 0xd9,
    0x7a, 0x85, 0xb5, 0xe1, 0x5c, 0x79, 0x17, 0x54, 0xec, 0xb4, 0x1e, 0x0f, 0xde, 0xb6, 0xbf, 0x4c, 0x15, 0x33, 0x07,
    0x07, 0x8d, 0x74, 0x3d, 0xc2, 0x74, 0xe4, 0x41, 0x38, 0x3e, 0xa1, 0xd1, 0xd5, 0x57, 0xe3, 0xe8, 0xa6, 0x6e, 0x82,
    0xc8, 0xe3, 0xc3, 0xab, 0x2c, 0x7d, 0x26, 0x7b, 0xf4, 0x47, 0x21, 0x9d, 0x98, 0x37, 0x43, 0x15, 0x61, 0x0d, 0x80,
    0x8e, 0xbc, 0x79, 0x63, 0x9b, 0xd6, 0xdf, 0x2e, 0x5b, 0xee, 0xb9, 0x9e, 0x80, 0xd2, 0x59, 0xe4, 0x69, 0x22, 0x6f,
    0x0f, 0xd8, 0x80, 0xb4, 0x6f, 0x61, 0x93, 0x2a, 0x47, 0xc5, 0xa0, 0xb3, 0x61, 0x5d, 0xe4, 0xb2, 0xe1, 0xf0, 0xd4,
    0x82, 0x1c, 0xe4, 0x01, 0x12, 0x21, 0x39, 0x49, 0xb6, 0x9a, 0xb2, 0x0d, 0x83, 0x0c, 0x78, 0x6e, 0x19, 0xea, 0x47,
    0x9a, 0x65, 0xb0, 0x36, 0xff, 0x1c, 0x67, 0x3d, 0x01, 0xd8, 0xb3, 0x72, 0xef, 0xb9, 0x48, 0xd8, 0x81, 0xca, 0x9f,
    0xc8, 0x55, 0x0f, 0xf3, 0xea, 0x03, 0x93, 0x67, 0x68, 0x32, 0x57, 0x3b, 0xb4, 0x67, 0xe7, 0xbe, 0xdf, 0xf7, 0x7a,
    0x61, 0x49, 0x23, 0xde, 0x0f, 0x5a, 0x68, 0x92, 0x59, 0xe7, 0x22, 0xa6, 0xec, 0x7b, 0x96, 0xdf, 0x4d, 0x1d, 0xe2,
    0x2a, 0xc6, 0xe2, 0x68, 0xcd, 0x4a, 0x07, 0x81, 0xd2, 0x92, 0x51, 0x4a, 0x2f, 0xdd, 0xa5, 0x1e, 0x24, 0x6b, 0x76,
    0x5f, 0x3a, 0xfd, 0x7b, 0x1e, 0x59, 0xe2, 0x2b, 0xd8, 0xec, 0xca, 0xad, 0x7b, 0x93, 0xfc, 0x3b, 0xba, 0x71, 0xd6,
    0x67, 0x47, 0x83, 0x80, 0x26, 0x8c, 0xee, 0x71, 0xf3, 0x0e, 0xee, 0x03, 0xb9, 0x16, 0xb7, 0xf1, 0xb0, 0x4c, 0xef,
    0x43, 0x38, 0x80, 0x37, 0xe3, 0xa6, 0xc9, 0x63, 0xe3, 0x35, 0xf7, 0x66, 0xde, 0x47, 0xd5, 0xb9, 0x0c, 0x0a, 0xba,
    0xb8, 0xcc, 0xa9, 0x02, 0x03, 0x01, 0x00, 0x01, 0x12, 0x80, 0x02, 0x8f, 0x4d, 0x2b, 0xf5, 0xb1, 0xd1, 0xdc, 0x24,
    0x05, 0x3d, 0xd7, 0xcf, 0xa9, 0x21, 0xde, 0xcd, 0xf5, 0x74, 0x9a, 0xe0, 0x55, 0x25, 0x9f, 0x50, 0x50, 0x69, 0xa2,
    0x16, 0xc1, 0xbc, 0x2c, 0x78, 0x99, 0x29, 0x66, 0xfd, 0x75, 0xc4, 0x12, 0x7e, 0xae, 0x30, 0x40, 0x60, 0x65, 0xda,
    0xbc, 0x7f, 0x48, 0xe4, 0x4a, 0xe0, 0xdb, 0xb3, 0xb5, 0xd3, 0xf3, 0x23, 0x8b, 0x3b, 0x04, 0xc9, 0x99, 0x88, 0x6d,
    0x1e, 0x76, 0xc8, 0xea, 0x6f, 0x8c, 0xb8, 0xd3, 0xf0, 0xb9, 0x3f, 0x0b, 0xa2, 0x21, 0x42, 0x45, 0xa2, 0x5a, 0x40,
    0x22, 0x3c, 0xa7, 0x15, 0x47, 0xd6, 0x36, 0xb5, 0xcd, 0x51, 0x97, 0xe8, 0x75, 0x48, 0x68, 0x82, 0xf8, 0xa0, 0xa1,
    0x82, 0xb5, 0x35, 0x10, 0x53, 0x73, 0xc3, 0xb4, 0x46, 0x94, 0xb2, 0x26, 0x92, 0x79, 0xfd, 0x06, 0x17, 0xb1, 0xd3,
    0x7b, 0x02, 0xaa, 0xdf, 0x70, 0xdc, 0x28, 0xe9, 0xbe, 0x79, 0x87, 0xb1, 0x05, 0xd0, 0xa4, 0x0a, 0xf1, 0xf1, 0x04,
    0xba, 0xb1, 0x2a, 0x5b, 0x11, 0xfb, 0x57, 0xb6, 0xa3, 0x40, 0x35, 0x4f, 0xc3, 0x66, 0x81, 0x2b, 0x58, 0xc9, 0x0e,
    0x50, 0xf9, 0xb0, 0xd1, 0x37, 0x48, 0x5e, 0x98, 0x85, 0x68, 0x45, 0xc0, 0x29, 0xfc, 0x16, 0xd1, 0xeb, 0x8e, 0xf2,
    0xa8, 0xb2, 0x83, 0x0d, 0x63, 0xc7, 0xa3, 0x55, 0x18, 0x88, 0x24, 0x93, 0xd5, 0x0c, 0x70, 0xb5, 0x9f, 0xf3, 0x11,
    0xbf, 0x94, 0x84, 0x46, 0xb6, 0x58, 0x27, 0x0b, 0x78, 0xb3, 0xbe, 0x8d, 0x11, 0x60, 0xe4, 0xf0, 0xf9, 0xf8, 0xce,
    0x3f, 0xa9, 0xe1, 0x79, 0x14, 0xb6, 0xbd, 0xa9, 0x4b, 0xfd, 0x59, 0x04, 0x04, 0x86, 0xa8, 0x7e, 0x25, 0x7e, 0xa8,
    0xce, 0xc7, 0xfd, 0x2f, 0x7f, 0xf7, 0x9b, 0x25, 0x15, 0x9f, 0xca, 0x26, 0x6d, 0x4b, 0xde, 0xda, 0xbc, 0x70, 0xa8,
    0xb2, 0x82, 0xf1, 0x04, 0x12, 0x0a, 0x10, 0xd2, 0x86, 0xf6, 0xa0, 0xa2, 0xeb, 0x6e, 0x5a, 0x39, 0x51, 0x2e, 0x6e,
    0x95, 0xd5, 0xa6, 0x2a, 0x50, 0x4b, 0x03, 0x04, 0x2d, 0x00, 0x00, 0x08, 0x08, 0x00, 0x37, 0x77, 0x7a, 0x5d, 0x24,
    0x29, 0x94, 0xb7, 0x34, 0x00, 0x00, 0x00, 0x3a, 0x00, 0x00, 0x00, 0x0d, 0x00, 0x14, 0x00, 0x6d, 0x61, 0x6e, 0x69,
    0x66, 0x65, 0x73, 0x74, 0x2e, 0x6a, 0x73, 0x6f, 0x6e, 0x01, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xab, 0x56, 0x50, 0xca, 0x4d, 0xcc, 0xcb, 0x4c, 0x4b,
    0x2d, 0x2e, 0x89, 0x2f, 0x4b, 0x2d, 0x2a, 0xce, 0xcc, 0xcf, 0x53, 0xb2, 0x52, 0x30, 0xd6, 0x51, 0x50, 0xca, 0x4b,
    0xcc, 0x4d, 0x55, 0xb2, 0x52, 0x50, 0x0a, 0xc9, 0xcc, 0xab, 0x54, 0xd2, 0x51, 0x50, 0x42, 0xc8, 0x2a, 0x19, 0x2a,
    0x29, 0xd4, 0x72, 0x01, 0x00, 0x50, 0x4b, 0x01, 0x02, 0x00, 0x00, 0x14, 0x00, 0x00, 0x08, 0x08, 0x00, 0x37, 0x77,
    0x7a, 0x5d, 0x24, 0x29, 0x94, 0xb7, 0x34, 0x00, 0x00, 0x00, 0x3a, 0x00, 0x00, 0x00, 0x0d, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x6d, 0x61, 0x6e, 0x69, 0x66, 0x65,
    0x73, 0x74, 0x2e, 0x6a, 0x73, 0x6f, 0x6e, 0x50, 0x4b, 0x05, 0x06, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00,
    0x3b, 0x00, 0x00, 0x00, 0x73, 0x00, 0x00, 0x00, 0x00, 0x00
};
static constexpr auto tiny_crx_id = "ncigpgkakcolgofkdjfbcogojfnfkgck"sv;

struct ZipFile {
    StringView name;
    StringView contents;
};

// Builds a zip archive of stored (uncompressed) files.
static ByteBuffer zip_of(Vector<ZipFile> const& files)
{
    ByteBuffer archive;
    ByteBuffer central_directory;
    auto append_u16 = [](ByteBuffer& buffer, u16 value) { buffer.append(&value, sizeof(value)); };
    auto append_u32 = [](ByteBuffer& buffer, u32 value) { buffer.append(&value, sizeof(value)); };

    for (auto const& [name, contents] : files) {
        auto offset = static_cast<u32>(archive.size());
        auto crc = Compress::crc32(contents.bytes());
        auto size = static_cast<u32>(contents.length());

        append_u32(archive, 0x04034b50);
        for (u16 field : { 20, 0, 0, 0, 0 })
            append_u16(archive, field); // Version, flags, method, time, date.
        append_u32(archive, crc);
        append_u32(archive, size);
        append_u32(archive, size);
        append_u16(archive, static_cast<u16>(name.length()));
        append_u16(archive, 0);
        archive.append(name.bytes());
        archive.append(contents.bytes());

        append_u32(central_directory, 0x02014b50);
        for (u16 field : { 20, 20, 0, 0, 0, 0 })
            append_u16(central_directory, field); // Versions, flags, method, time, date.
        append_u32(central_directory, crc);
        append_u32(central_directory, size);
        append_u32(central_directory, size);
        append_u16(central_directory, static_cast<u16>(name.length()));
        for (u16 field : { 0, 0, 0, 0 })
            append_u16(central_directory, field); // Extra and comment lengths, disk, internal attributes.
        append_u32(central_directory, 0);
        append_u32(central_directory, offset);
        central_directory.append(name.bytes());
    }

    auto central_directory_offset = static_cast<u32>(archive.size());
    archive.append(central_directory);
    append_u32(archive, 0x06054b50);
    append_u16(archive, 0);
    append_u16(archive, 0);
    append_u16(archive, static_cast<u16>(files.size()));
    append_u16(archive, static_cast<u16>(files.size()));
    append_u32(archive, static_cast<u32>(central_directory.size()));
    append_u32(archive, central_directory_offset);
    append_u16(archive, 0);
    return archive;
}

static ByteString contents_of(LexicalPath const& path)
{
    auto file = MUST(Core::File::open(path.string(), Core::File::OpenMode::Read));
    auto bytes = MUST(file->read_until_eof());
    return ByteString { bytes.bytes() };
}

static void write_file(LexicalPath const& path, ReadonlyBytes contents)
{
    auto file = MUST(Core::File::open(path.string(), Core::File::OpenMode::Write));
    MUST(file->write_until_depleted(contents));
}

TEST_CASE(crx_files_from_chromium_are_read_and_their_signatures_checked)
{
    auto crx = MUST(WebView::read_crx({ tiny_crx, sizeof(tiny_crx) }));
    EXPECT_EQ(WebView::extension_id_for_public_key(crx.public_key), tiny_crx_id);

    Test::TemporaryDirectory directory { "TestExtensions"sv };
    MUST(WebView::extract_zip(crx.archive, directory.path().string()));
    EXPECT(contents_of(directory.path().append("manifest.json"sv)).contains("\"Tiny\""sv));
}

TEST_CASE(crx_files_that_were_changed_are_refused)
{
    // A byte of the archive, which the signature covers.
    auto changed = MUST(ByteBuffer::copy(ReadonlyBytes { tiny_crx, sizeof(tiny_crx) }));
    changed[changed.size() - 30] ^= 1;
    EXPECT(WebView::read_crx(changed).is_error());

    // The old CRX2 format, and files that are cut short.
    auto crx2 = MUST(ByteBuffer::copy(ReadonlyBytes { tiny_crx, sizeof(tiny_crx) }));
    crx2[4] = 2;
    EXPECT(WebView::read_crx(crx2).is_error());
    EXPECT(WebView::read_crx(ReadonlyBytes { tiny_crx, 100 }).is_error());
    EXPECT(WebView::read_crx("Cr24"sv.bytes()).is_error());
}

TEST_CASE(unpacked_crx_files_keep_their_extension_id)
{
    Test::TemporaryDirectory directory { "TestExtensions"sv };
    auto package = directory.path().append("tiny.crx"sv);
    write_file(package, { tiny_crx, sizeof(tiny_crx) });

    auto packages = directory.path().append("Packed"sv).string();
    auto unpacked = MUST(WebView::unpack_extension_package(package.string(), packages));
    auto extension = MUST(WebView::load_unpacked_extension(unpacked, WebView::ExtensionLocation::CrxFile));
    EXPECT_EQ(extension.id, tiny_crx_id);
    EXPECT_EQ(LexicalPath { unpacked }.basename(), tiny_crx_id);

    // Unpacking it again replaces the files, and leaves nothing else behind.
    EXPECT_EQ(MUST(WebView::unpack_extension_package(package.string(), packages)), unpacked);
    size_t entries = 0;
    MUST(Core::Directory::for_each_entry(packages, Core::DirIterator::SkipParentAndBaseDir, [&](auto const&, auto const&) {
        ++entries;
        return IterationDecision::Continue;
    }));
    EXPECT_EQ(entries, 1u);
}

TEST_CASE(zip_files_are_unpacked)
{
    Test::TemporaryDirectory directory { "TestExtensions"sv };
    auto package = directory.path().append("ext.zip"sv);
    auto archive = zip_of({
        { "manifest.json"sv, R"({ "manifest_version": 3, "name": "Zipped", "version": "2" })"sv },
        { "scripts/"sv, ""sv },
        { "scripts/cs.js"sv, "console.log(1);"sv },
    });
    write_file(package, archive);

    auto packages = directory.path().append("Packed"sv).string();
    auto unpacked = MUST(WebView::unpack_extension_package(package.string(), packages));
    auto extension = MUST(WebView::load_unpacked_extension(unpacked, WebView::ExtensionLocation::ZipFile));
    EXPECT_EQ(extension.name, "Zipped"sv);
    EXPECT_EQ(extension.id, LexicalPath { unpacked }.basename());
    EXPECT_EQ(contents_of(LexicalPath { unpacked }.append("scripts/cs.js"sv)), "console.log(1);"sv);
}

// A .zip archive proves nothing of who made it. Each one installed is a new extension, even one saved where another was,
// and a key in its manifest claims nothing: neither another extension's ID, nor, through runtime.getManifest(), a key.
TEST_CASE(zip_files_get_a_new_id_each_time_and_lose_their_key)
{
    Test::TemporaryDirectory directory { "TestExtensions"sv };
    auto crx = MUST(WebView::read_crx({ tiny_crx, sizeof(tiny_crx) }));
    auto manifest = ByteString::formatted(R"({{ "manifest_version": 3, "name": "Zipped", "version": "2", "key": "{}" }})", MUST(encode_base64(crx.public_key)));
    auto package = directory.path().append("ext.zip"sv);
    auto archive = zip_of({ { "manifest.json"sv, manifest.view() } });
    write_file(package, archive);

    auto packages = directory.path().append("Packed"sv).string();
    auto first = MUST(WebView::unpack_extension_package(package.string(), packages));
    auto second = MUST(WebView::unpack_extension_package(package.string(), packages));
    EXPECT_NE(first, second);

    for (auto const& unpacked : { first, second }) {
        auto extension = MUST(WebView::load_unpacked_extension(unpacked, WebView::ExtensionLocation::ZipFile));
        EXPECT(WebView::is_valid_extension_id(extension.id));
        EXPECT_NE(extension.id, tiny_crx_id);
        EXPECT(!extension.manifest.has("key"sv));
        EXPECT(!contents_of(LexicalPath { unpacked }.append("manifest.json"sv)).contains("key"sv));
    }
    EXPECT_NE(LexicalPath { first }.basename(), LexicalPath { second }.basename());
}

TEST_CASE(zip_files_of_an_extension_folder_are_unpacked_without_the_folder)
{
    Test::TemporaryDirectory directory { "TestExtensions"sv };
    auto archive = zip_of({
        { "ext-1.0/manifest.json"sv, R"({ "manifest_version": 3, "name": "Foldered", "version": "1" })"sv },
        { "ext-1.0/cs.js"sv, "1"sv },
        { "__MACOSX/ext-1.0/._cs.js"sv, "resource fork"sv },
    });
    MUST(WebView::extract_zip(archive, directory.path().string()));
    EXPECT(FileSystem::exists(directory.path().append("manifest.json"sv).string()));
    EXPECT(FileSystem::exists(directory.path().append("cs.js"sv).string()));
    EXPECT(!FileSystem::exists(directory.path().append("__MACOSX"sv).string()));
}

TEST_CASE(zip_files_may_not_write_outside_their_folder)
{
    for (auto name : { "../escape.txt"sv, "/tmp/escape.txt"sv, "sub/../../escape.txt"sv, "sub\\..\\..\\escape.txt"sv, "./manifest.json"sv }) {
        Test::TemporaryDirectory directory { "TestExtensions"sv };
        auto target = directory.path().append("target"sv);
        MUST(Core::System::mkdir(target.string(), 0755));
        auto archive = zip_of({ { "manifest.json"sv, "{}"sv }, { name, "escaped"sv } });
        EXPECT(WebView::extract_zip(archive, target.string()).is_error());
        EXPECT(!FileSystem::exists(directory.path().append("escape.txt"sv).string()));
    }
}

TEST_CASE(damaged_packages_are_refused)
{
    Test::TemporaryDirectory directory { "TestExtensions"sv };

    // A file whose checksum does not match.
    auto archive = zip_of({ { "manifest.json"sv, "{}"sv } });
    archive[30 + "manifest.json"sv.length()] = '[';
    EXPECT(WebView::extract_zip(archive, directory.path().string()).is_error());

    // Neither a zip archive nor a .crx file.
    auto package = directory.path().append("ext.zip"sv);
    write_file(package, "not an archive"sv.bytes());
    EXPECT(WebView::unpack_extension_package(package.string(), directory.path().append("Packed"sv).string()).is_error());

    // An archive without a manifest leaves nothing behind.
    auto no_manifest = zip_of({ { "readme.txt"sv, "hi"sv } });
    write_file(package, no_manifest);
    auto packages = directory.path().append("Packed"sv);
    EXPECT(WebView::unpack_extension_package(package.string(), packages.string()).is_error());
    size_t entries = 0;
    MUST(Core::Directory::for_each_entry(packages.string(), Core::DirIterator::SkipParentAndBaseDir, [&](auto const&, auto const&) {
        ++entries;
        return IterationDecision::Continue;
    }));
    EXPECT_EQ(entries, 0u);
}

// An ID is a capability: other extensions, web pages and native hosts trust messages from it, and the browser keeps what
// the extension stored and the permissions it was granted under it. So only a developer's own --load-extension takes it
// from the manifest's key, as Chromium does. A folder the user installs takes it from its path, and a package the browser
// unpacked from the name of its folder.
TEST_CASE(manifest_keys_give_the_extension_id_only_on_the_command_line)
{
    Test::TemporaryDirectory directory { "TestExtensions"sv };
    auto root = MUST(FileSystem::real_path(directory.path().string()));
    auto crx = MUST(WebView::read_crx({ tiny_crx, sizeof(tiny_crx) }));
    auto manifest = ByteString::formatted(R"({{ "manifest_version": 3, "name": "Keyed", "version": "1", "key": "{}" }})", MUST(encode_base64(crx.public_key)));
    write_file(directory.path().append("manifest.json"sv), manifest.bytes());

    EXPECT_EQ(MUST(WebView::load_unpacked_extension(root, WebView::ExtensionLocation::CommandLine)).id, tiny_crx_id);
    EXPECT_EQ(MUST(WebView::load_unpacked_extension(root, WebView::ExtensionLocation::Unpacked)).id, WebView::extension_id_for_public_key(root.bytes()));

    // A package's folder is named after its ID, whatever the manifest's key says.
    auto other_id = WebView::extension_id_for_public_key("someone else"sv.bytes());
    auto package = LexicalPath::join(root, other_id).string();
    MUST(Core::System::mkdir(package, 0700));
    write_file(LexicalPath { package }.append("manifest.json"sv), manifest.bytes());
    for (auto location : { WebView::ExtensionLocation::WebStore, WebView::ExtensionLocation::CrxFile, WebView::ExtensionLocation::ZipFile })
        EXPECT_EQ(MUST(WebView::load_unpacked_extension(package, location)).id, other_id);
    EXPECT_EQ(MUST(WebView::load_unpacked_extension(package, WebView::ExtensionLocation::ZipFile, MUST(String::from_utf8(tiny_crx_id)))).id, tiny_crx_id);
    // And a folder that isn't named after one is no package.
    EXPECT(WebView::load_unpacked_extension(root, WebView::ExtensionLocation::WebStore).is_error());

    write_file(directory.path().append("manifest.json"sv), R"({ "manifest_version": 3, "name": "Keyed", "version": "1", "key": "%%%" })"sv.bytes());
    EXPECT(WebView::load_unpacked_extension(root, WebView::ExtensionLocation::CommandLine).is_error());
}

// An exclude_matches pattern that does not parse would exclude nothing, so the content script would run where the
// extension meant it not to. The extension does not load instead, as in Chromium.
TEST_CASE(invalid_exclude_matches_fail_the_load)
{
    Test::TemporaryDirectory directory { "TestExtensions"sv };
    write_file(directory.path().append("cs.js"sv), "0"sv.bytes());

    auto manifest_with_exclude_matches = [](StringView exclude_matches) {
        return ByteString::formatted(R"({{ "manifest_version": 3, "name": "Excluding", "version": "1",
            "content_scripts": [{{ "matches": ["<all_urls>"], "exclude_matches": [{}], "js": ["cs.js"] }}] }})",
            exclude_matches);
    };

    auto manifest = manifest_with_exclude_matches(R"("*://bank.test/*")"sv);
    write_file(directory.path().append("manifest.json"sv), manifest.bytes());
    EXPECT(!WebView::load_unpacked_extension(directory.path().string()).is_error());

    for (auto exclude_matches : { R"("http://a*b/*")"sv, R"("*://bank.test/*", "*://*../*")"sv, R"("https://user@bank.test/*")"sv, R"("bank.test")"sv }) {
        manifest = manifest_with_exclude_matches(exclude_matches);
        write_file(directory.path().append("manifest.json"sv), manifest.bytes());
        auto result = WebView::load_unpacked_extension(directory.path().string());
        EXPECT(result.is_error());
    }
}

// Like Chromium, an extension whose manifest lets its pages run script from elsewhere, or inline script, does not load;
// in Manifest V2, what is insecure is taken out of the policy instead, with a warning.
TEST_CASE(manifest_policies_that_allow_remote_script_fail_the_load)
{
    Test::TemporaryDirectory directory { "TestExtensions"sv };
    auto load_with = [&](StringView manifest) {
        write_file(directory.path().append("manifest.json"sv), manifest.bytes());
        return WebView::load_unpacked_extension(directory.path().string());
    };

    EXPECT(load_with(R"({ "manifest_version": 3, "name": "Remote", "version": "1",
        "content_security_policy": { "extension_pages": "script-src 'self' https://example.com; object-src 'self'" } })"sv)
            .is_error());
    EXPECT(load_with(R"({ "manifest_version": 3, "name": "Same origin", "version": "1",
        "content_security_policy": { "sandbox": "sandbox allow-scripts allow-same-origin" } })"sv)
            .is_error());

    auto extension = MUST(load_with(R"({ "manifest_version": 3, "name": "Secure", "version": "1",
        "content_security_policy": { "extension_pages": "script-src 'self' 'wasm-unsafe-eval'; object-src 'self'" } })"sv));
    EXPECT_EQ(extension.content_security_policy.extension_pages, "script-src 'self' 'wasm-unsafe-eval'; object-src 'self'"sv);
    EXPECT(extension.load_warnings.is_empty());

    extension = MUST(load_with(R"({ "manifest_version": 2, "name": "Remote", "version": "1",
        "content_security_policy": "script-src 'self' http://example.com; object-src 'self'" })"sv));
    EXPECT_EQ(extension.content_security_policy.extension_pages, "script-src 'self'; object-src 'self';"sv);
    EXPECT_EQ(extension.load_warnings.size(), 1u);
}

// Like Chromium, a version is one to four integers from 0 to 65535, separated by dots, none of them but 0 starting with
// a 0, so that comparing two versions can never be fooled by what one says.
// https://developer.chrome.com/docs/extensions/reference/manifest/version
TEST_CASE(manifest_versions_must_be_chromium_versions)
{
    Test::TemporaryDirectory directory { "TestExtensions"sv };
    auto loads_with_version = [&](Optional<StringView> version) {
        auto manifest = ByteString::formatted(R"({{ "manifest_version": 3, "name": "Versioned"{} }})",
            version.has_value() ? ByteString::formatted(R"(, "version": "{}")", *version) : ByteString {});
        write_file(directory.path().append("manifest.json"sv), manifest.bytes());
        return !WebView::load_unpacked_extension(directory.path().string()).is_error();
    };

    for (auto version : { "0"sv, "1"sv, "1.0"sv, "2.4.2"sv, "2026.11.0"sv, "1.2.3.4"sv, "65535.65535.65535.65535"sv, "10.0.0"sv })
        EXPECT(loads_with_version(version));
    for (auto version : { ""sv, "1."sv, ".1"sv, "1..2"sv, "1.2.3.4.5"sv, "2.0.evil"sv, "65536"sv, "99999999999999999999"sv,
             "01"sv, "1.02"sv, "1.00"sv, "-1"sv, "+1"sv, "1.2a"sv, " 1"sv, "1 "sv, "1,2"sv, "0x10"sv }) {
        if (loads_with_version(version))
            FAIL(ByteString::formatted("version \"{}\" loaded", version));
    }
    EXPECT(!loads_with_version({}));

    EXPECT(WebView::is_valid_extension_version("1.0.0.0"sv));
    EXPECT(!WebView::is_valid_extension_version("1.0.0.0.0"sv));
    EXPECT(!WebView::is_valid_extension_version("00"sv));
    EXPECT(!WebView::is_valid_extension_version("1.65536"sv));
}

// Every way an extension's files can be installed is decided by one table: an ID stays with the source and folder it was
// installed from, a signed package never goes back to an older version, and the user is asked about the permissions
// that Chromium warns of whenever an extension would gain them.
TEST_CASE(extension_installs_are_decided_by_one_table)
{
    using WebView::ExtensionLocation;
    using WebView::InstallKind;
    using WebView::InstallRequest;

    auto extension = [](StringView version, StringView manifest = R"({ "manifest_version": 3, "permissions": ["storage"] })"sv) {
        auto extension = extension_with_manifest(manifest);
        extension.version = MUST(String::from_utf8(version));
        return extension;
    };
    auto store_directory = "/profile/Extensions/Packed/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"sv;
    auto installed_v2 = extension("2"sv);
    WebView::InstalledExtension store_install { ExtensionLocation::WebStore, store_directory, installed_v2 };
    WebView::InstalledExtension unpacked_install { ExtensionLocation::Unpacked, "/home/me/ext"sv, installed_v2 };

    auto decide = [](Optional<WebView::InstalledExtension const&> installed, WebView::LoadedExtension const& staged, ExtensionLocation location, StringView directory, InstallRequest request, Optional<String> expected_version = {}) {
        return WebView::decide_install(installed, { staged, location, directory, move(expected_version) }, request);
    };
    auto kind_of = [](ErrorOr<WebView::InstallDecision> const& decision) -> Optional<InstallKind> {
        if (decision.is_error())
            return {};
        return decision.value().kind;
    };

    auto v1 = extension("1"sv);
    auto v2 = extension("2"sv);
    auto v3 = extension("3"sv);
    auto v10 = extension("10"sv);

    // A new extension.
    EXPECT(kind_of(decide({}, v1, ExtensionLocation::WebStore, store_directory, InstallRequest::Install)) == InstallKind::Fresh);
    EXPECT(kind_of(decide({}, v1, ExtensionLocation::Unpacked, "/home/me/ext"sv, InstallRequest::Install)) == InstallKind::Fresh);
    EXPECT(decide({}, v1, ExtensionLocation::WebStore, store_directory, InstallRequest::Update).is_error());
    EXPECT(decide({}, v1, ExtensionLocation::WebStore, store_directory, InstallRequest::Reload).is_error());

    // A package from the store, again: newer, the same, older, as the updater downloads it, and loaded again.
    EXPECT(kind_of(decide(store_install, v3, ExtensionLocation::WebStore, store_directory, InstallRequest::Install)) == InstallKind::Update);
    EXPECT(kind_of(decide(store_install, v10, ExtensionLocation::WebStore, store_directory, InstallRequest::Install)) == InstallKind::Update);
    EXPECT(kind_of(decide(store_install, v2, ExtensionLocation::WebStore, store_directory, InstallRequest::Install)) == InstallKind::Reinstall);
    EXPECT(decide(store_install, v1, ExtensionLocation::WebStore, store_directory, InstallRequest::Install).is_error());
    EXPECT(kind_of(decide(store_install, v3, ExtensionLocation::WebStore, store_directory, InstallRequest::Update)) == InstallKind::Update);
    EXPECT(decide(store_install, v2, ExtensionLocation::WebStore, store_directory, InstallRequest::Update).is_error());
    EXPECT(decide(store_install, v1, ExtensionLocation::WebStore, store_directory, InstallRequest::Update).is_error());
    EXPECT(kind_of(decide(store_install, v2, ExtensionLocation::WebStore, store_directory, InstallRequest::Reload)) == InstallKind::Reload);
    EXPECT(decide(store_install, v1, ExtensionLocation::WebStore, store_directory, InstallRequest::Reload).is_error());
    EXPECT(decide(store_install, v3, ExtensionLocation::WebStore, store_directory, InstallRequest::Reload).is_error());

    // An update is the version its update manifest said it is.
    EXPECT(kind_of(decide(store_install, v3, ExtensionLocation::WebStore, store_directory, InstallRequest::Update, "3"_string)) == InstallKind::Update);
    EXPECT(decide(store_install, v3, ExtensionLocation::WebStore, store_directory, InstallRequest::Update, "4"_string).is_error());

    // The ID stays with the source and the folder it was installed from, both ways.
    EXPECT(decide(store_install, v3, ExtensionLocation::CrxFile, store_directory, InstallRequest::Install).is_error());
    EXPECT(decide(store_install, v3, ExtensionLocation::ZipFile, "/profile/Extensions/Packed/bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"sv, InstallRequest::Install).is_error());
    EXPECT(decide(store_install, v3, ExtensionLocation::Unpacked, "/home/me/impostor"sv, InstallRequest::Install).is_error());
    EXPECT(decide(store_install, v3, ExtensionLocation::CommandLine, "/home/me/impostor"sv, InstallRequest::Install).is_error());
    EXPECT(decide(unpacked_install, v3, ExtensionLocation::WebStore, store_directory, InstallRequest::Install).is_error());
    EXPECT(decide(unpacked_install, v3, ExtensionLocation::Unpacked, "/home/me/another"sv, InstallRequest::Install).is_error());

    // Nor may files of another ID come in its place.
    auto other = extension("3"sv);
    other.id = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"_string;
    EXPECT(decide(store_install, other, ExtensionLocation::WebStore, store_directory, InstallRequest::Reload).is_error());

    // The user's own folder is loaded again whatever its version, and never updated.
    EXPECT(kind_of(decide(unpacked_install, v1, ExtensionLocation::Unpacked, "/home/me/ext"sv, InstallRequest::Install)) == InstallKind::DeveloperReload);
    EXPECT(kind_of(decide(unpacked_install, v3, ExtensionLocation::Unpacked, "/home/me/ext"sv, InstallRequest::Reload)) == InstallKind::DeveloperReload);
    EXPECT(decide(unpacked_install, v3, ExtensionLocation::Unpacked, "/home/me/ext"sv, InstallRequest::Update).is_error());

    // A package from a .zip file is not updated, though installed again it may be.
    WebView::InstalledExtension zip_install { ExtensionLocation::ZipFile, "/profile/Extensions/Packed/cccccccccccccccccccccccccccccccc"sv, installed_v2 };
    EXPECT(kind_of(decide(zip_install, v3, ExtensionLocation::ZipFile, zip_install.directory, InstallRequest::Install)) == InstallKind::Update);
    EXPECT(decide(zip_install, v3, ExtensionLocation::ZipFile, zip_install.directory, InstallRequest::Update).is_error());

    // The user is asked about everything a new extension asks for that Chromium warns of, and about what a version
    // gains over the one installed. A host pattern the installed one covers gains nothing.
    auto asks_for_tabs = extension("3"sv, R"({ "manifest_version": 3, "permissions": ["storage", "tabs"], "host_permissions": ["https://example.com/*"] })"sv);
    auto fresh = MUST(decide({}, asks_for_tabs, ExtensionLocation::WebStore, store_directory, InstallRequest::Install));
    EXPECT_EQ(fresh.needs_approval.permissions, Vector<String> { "tabs"_string });
    EXPECT_EQ(fresh.needs_approval.origins, Vector<String> { "https://example.com/*"_string });
    auto update = MUST(decide(store_install, asks_for_tabs, ExtensionLocation::WebStore, store_directory, InstallRequest::Update));
    EXPECT_EQ(update.needs_approval.permissions, Vector<String> { "tabs"_string });
    EXPECT_EQ(update.needs_approval.origins, Vector<String> { "https://example.com/*"_string });

    auto everywhere = extension("2"sv, R"({ "manifest_version": 3, "host_permissions": ["<all_urls>"] })"sv);
    auto narrower = extension("3"sv, R"({ "manifest_version": 3, "host_permissions": ["*://*/*"] })"sv);
    WebView::InstalledExtension everywhere_install { ExtensionLocation::WebStore, store_directory, everywhere };
    auto narrowed = MUST(decide(everywhere_install, narrower, ExtensionLocation::WebStore, store_directory, InstallRequest::Update));
    EXPECT(narrowed.needs_approval.permissions.is_empty());
    EXPECT(narrowed.needs_approval.origins.is_empty());

    // Nothing is asked of the user's own folders loaded again, nor of those --load-extension names.
    EXPECT(MUST(decide(unpacked_install, asks_for_tabs, ExtensionLocation::Unpacked, "/home/me/ext"sv, InstallRequest::Reload)).needs_approval.permissions.is_empty());
    EXPECT(MUST(decide({}, asks_for_tabs, ExtensionLocation::CommandLine, "/home/me/ext"sv, InstallRequest::Install)).needs_approval.permissions.is_empty());
    EXPECT(!MUST(decide({}, asks_for_tabs, ExtensionLocation::Unpacked, "/home/me/ext"sv, InstallRequest::Install)).needs_approval.permissions.is_empty());
}

// The first format of extensions.json listed the folders to load, and kept what the user chose in lists by ID. Each
// folder becomes the record of the extension it loads as, with where it came from, which only its files tell.
TEST_CASE(extensions_json_of_the_first_format_is_migrated)
{
    Test::TemporaryDirectory directory { "TestExtensions"sv };
    auto root = MUST(FileSystem::real_path(directory.path().string()));
    auto packages = LexicalPath::join(root, "Packed"sv).string();
    MUST(Core::System::mkdir(packages, 0700));

    // NB: Nothing checks a key when loading, so any bytes make one, and the ID is that of their digest.
    auto key_for = [](StringView bytes) { return MUST(encode_base64(bytes.bytes())); };
    auto id_for = [](StringView bytes) { return WebView::extension_id_for_public_key(bytes.bytes()); };
    auto store_id = id_for("store"sv);
    auto crx_id = id_for("crx"sv);
    auto command_line_id = id_for("command line"sv);
    auto zip_folder = id_for("the path of a .zip file"sv);

    auto make_folder = [&](ByteString const& folder, Optional<StringView> key, Optional<StringView> update_url = {}) {
        MUST(Core::System::mkdir(folder, 0700));
        auto manifest = ByteString::formatted(R"({{ "manifest_version": 3, "name": "{}", "version": "1.2"{}{} }})",
            LexicalPath::basename(folder),
            key.has_value() ? ByteString::formatted(R"(, "key": "{}")", key_for(*key)) : ByteString {},
            update_url.has_value() ? ByteString::formatted(R"(, "update_url": "{}")", *update_url) : ByteString {});
        write_file(LexicalPath { folder }.append("manifest.json"sv), manifest.bytes());
        return folder;
    };
    auto store = make_folder(LexicalPath::join(packages, store_id).string(), "store"sv, "https://clients2.google.com/service/update2/crx"sv);
    auto crx = make_folder(LexicalPath::join(packages, crx_id).string(), "crx"sv, "https://example.com/updates.xml"sv);
    // A .zip file's folder is named after the archive's path, so a key in it proves nothing.
    auto zip = make_folder(LexicalPath::join(packages, zip_folder).string(), "someone else's"sv, "https://clients2.google.com/service/update2/crx"sv);
    auto unpacked = make_folder(LexicalPath::join(root, "unpacked"sv).string(), "unpacked"sv);
    // A folder the user installed has the ID of its path, whatever its key says, so a second path to it holds that ID.
    auto unpacked_id = WebView::extension_id_for_public_key(unpacked.bytes());
    auto duplicate = LexicalPath::join(root, "duplicate"sv).string();
    MUST(Core::System::symlink(unpacked, duplicate));
    auto broken = LexicalPath::join(root, "broken"sv).string();

    auto first_format = MUST(JsonParser::parse(ByteString::formatted(R"({{
        "disabled": ["{}", "{}"],
        "unpacked": ["{}", "{}", "{}", "{}", "{}", "{}"],
        "pinned": ["{}", "{}", "{}"],
        "granted": {{ "{}": {{ "permissions": ["history"], "origins": ["https://example.com/*"] }} }},
        "shortcuts": {{ "{}": {{ "go": "Alt+Shift+G" }}, "{}": {{ "_execute_action": "" }} }}
    }})",
                                 crx_id, command_line_id,
                                 store, crx, zip, unpacked, duplicate, broken,
                                 unpacked_id, store_id, command_line_id,
                                 store_id,
                                 unpacked_id, command_line_id)))
                            .as_object();
    EXPECT(WebView::is_first_extensions_state_format(first_format));

    // As the browser loads a folder: one where it unpacks packages is named after its ID.
    auto load = [&](ByteString const& path) -> ErrorOr<WebView::LoadedExtension> {
        auto real_path = TRY(FileSystem::real_path(path));
        auto is_package = LexicalPath { real_path }.parent().string() == packages;
        return WebView::load_unpacked_extension(real_path, is_package ? WebView::ExtensionLocation::ZipFile : WebView::ExtensionLocation::Unpacked);
    };
    auto state = WebView::migrate_extensions_state(first_format, packages, move(load));

    auto install_of = [&](StringView id) { return state.extensions.get(id).value().install; };
    EXPECT_EQ(state.extensions.keys(), (Vector<String> { store_id, crx_id, zip_folder, unpacked_id, command_line_id }));
    EXPECT(install_of(store_id) == WebView::ExtensionInstall { WebView::ExtensionLocation::WebStore, store, "1.2"_string });
    EXPECT(install_of(crx_id) == WebView::ExtensionInstall { WebView::ExtensionLocation::CrxFile, crx, "1.2"_string });
    EXPECT(install_of(zip_folder) == WebView::ExtensionInstall { WebView::ExtensionLocation::ZipFile, zip, "1.2"_string });
    EXPECT(install_of(unpacked_id) == WebView::ExtensionInstall { WebView::ExtensionLocation::Unpacked, unpacked, "1.2"_string });
    EXPECT(!install_of(command_line_id).has_value());

    // The second folder of one ID, and one that does not load, are tried again each time the browser starts.
    EXPECT_EQ(state.unpacked_failures, (Vector<ByteString> { duplicate, broken }));

    // What the user chose stays with the IDs, whether installed or not.
    EXPECT(state.extensions.get(store_id)->settings.enabled);
    EXPECT(!state.extensions.get(crx_id)->settings.enabled);
    EXPECT(!state.extensions.get(command_line_id)->settings.enabled);
    EXPECT(!state.extensions.get(store_id)->settings.file_access);
    EXPECT(!state.extensions.get(store_id)->settings.allowed_in_private);
    EXPECT_EQ(state.extensions.get(store_id)->granted.permissions, Vector<String> { "history"_string });
    EXPECT_EQ(state.extensions.get(store_id)->granted.origins, Vector<String> { "https://example.com/*"_string });
    EXPECT_EQ(state.extensions.get(unpacked_id)->shortcuts.get("go"sv), "Alt+Shift+G"_string);
    EXPECT_EQ(state.extensions.get(command_line_id)->shortcuts.get("_execute_action"sv), String {});
    EXPECT_EQ(state.pinned, (Vector<String> { unpacked_id, store_id, command_line_id }));

    // The records are written with the schema, and read back the same.
    auto json = state.to_json();
    EXPECT(!WebView::is_first_extensions_state_format(json));
    EXPECT_EQ(json.get_integer<i64>("schema"sv), 2);
    auto read_back = WebView::ExtensionsState::from_json(MUST(JsonParser::parse(json.serialized())).as_object());
    EXPECT_EQ(read_back.extensions.keys(), state.extensions.keys());
    for (auto const& [id, record] : state.extensions) {
        auto const& other = read_back.extensions.get(id).value();
        EXPECT(other.install == record.install);
        EXPECT(other.settings == record.settings);
        EXPECT_EQ(other.granted.permissions, record.granted.permissions);
        EXPECT_EQ(other.granted.origins, record.granted.origins);
        EXPECT(other.shortcuts == record.shortcuts);
    }
    EXPECT_EQ(read_back.unpacked_failures, state.unpacked_failures);
    EXPECT_EQ(read_back.pinned, state.pinned);
    EXPECT_EQ(read_back.to_json().serialized(), json.serialized());

    // A record never says that --load-extension named a folder, which it does only while it does.
    auto with_command_line = MUST(JsonParser::parse(ByteString::formatted(R"({{ "schema": 2, "extensions": {{
        "{}": {{ "location": "command-line", "directory": "{}", "version": "1" }} }} }})",
                                      unpacked_id, unpacked)))
                                 .as_object();
    EXPECT(!WebView::ExtensionsState::from_json(with_command_line).extensions.get(unpacked_id)->install.has_value());
}

// Records written while IDs came from manifests' keys move to the IDs their folders give them now. The user's choices go
// along, but not the permissions granted to whatever held the old ID.
TEST_CASE(extension_records_move_to_the_ids_of_their_folders)
{
    auto id_for = [](StringView bytes) { return WebView::extension_id_for_public_key(bytes.bytes()); };
    auto store_id = id_for("store"sv);
    auto zip_folder = id_for("zip folder"sv);
    auto keyed_id = id_for("a key"sv);
    auto other_keyed_id = id_for("another key"sv);
    auto taken_id = id_for("taken"sv);
    auto unpacked = ByteString { "/home/me/unpacked"sv };
    auto unpacked_id = WebView::extension_id_for_public_key(unpacked.bytes());

    WebView::ExtensionsState state;
    state.record_for(store_id).install = WebView::ExtensionInstall { WebView::ExtensionLocation::WebStore, ByteString::formatted("/Packed/{}", store_id), "1"_string };
    auto& zip = state.record_for(keyed_id);
    zip.install = WebView::ExtensionInstall { WebView::ExtensionLocation::ZipFile, ByteString::formatted("/Packed/{}", zip_folder), "1"_string };
    zip.settings.enabled = false;
    zip.granted.permissions.append("history"_string);
    zip.shortcuts.set("go"_string, "Alt+Shift+G"_string);
    state.record_for(other_keyed_id).install = WebView::ExtensionInstall { WebView::ExtensionLocation::Unpacked, unpacked, "1"_string };
    // A folder whose ID another record holds stays where it is, and then fails to load.
    state.record_for(taken_id).install = WebView::ExtensionInstall { WebView::ExtensionLocation::ZipFile, ByteString::formatted("/Packed/{}", store_id), "1"_string };
    state.pinned = { keyed_id, store_id };

    auto moves = state.give_records_the_ids_of_their_folders();
    EXPECT_EQ(moves.size(), 2u);
    EXPECT_EQ(moves[0].from, keyed_id);
    EXPECT_EQ(moves[0].to, zip_folder);
    EXPECT_EQ(moves[1].from, other_keyed_id);
    EXPECT_EQ(moves[1].to, unpacked_id);
    EXPECT_EQ(state.extensions.keys(), (Vector<String> { store_id, zip_folder, unpacked_id, taken_id }));

    auto const& moved = state.extensions.get(zip_folder).value();
    EXPECT(!moved.settings.enabled);
    EXPECT(moved.granted.permissions.is_empty());
    EXPECT_EQ(moved.shortcuts.get("go"sv), "Alt+Shift+G"_string);
    EXPECT_EQ(state.pinned, (Vector<String> { zip_folder, store_id }));

    // Done once, there is nothing more to move.
    EXPECT(state.give_records_the_ids_of_their_folders().is_empty());
}

TEST_CASE(manifests_name_required_and_optional_permissions)
{
    auto extension = extension_with_manifest(R"~~~({"manifest_version": 3,
        "permissions": ["storage", "tabs"], "host_permissions": ["https://example.com/*"],
        "optional_permissions": ["history"], "optional_host_permissions": ["https://*.example.org/*"]})~~~"sv);
    auto required = WebView::required_permissions_of(extension);
    EXPECT_EQ(required.permissions, (Vector<String> { "storage"_string, "tabs"_string }));
    EXPECT_EQ(required.origins, (Vector<String> { "https://example.com/*"_string }));
    auto optional = WebView::optional_permissions_of(extension);
    EXPECT_EQ(optional.permissions, (Vector<String> { "history"_string }));
    EXPECT_EQ(optional.origins, (Vector<String> { "https://*.example.org/*"_string }));

    // Manifest V2 names hosts among the permissions.
    auto v2 = extension_with_manifest(R"~~~({"manifest_version": 2,
        "permissions": ["storage", "<all_urls>"], "optional_permissions": ["bookmarks", "https://example.net/*"]})~~~"sv);
    EXPECT_EQ(WebView::required_permissions_of(v2).permissions, (Vector<String> { "storage"_string }));
    EXPECT_EQ(WebView::required_permissions_of(v2).origins, (Vector<String> { "<all_urls>"_string }));
    EXPECT_EQ(WebView::optional_permissions_of(v2).permissions, (Vector<String> { "bookmarks"_string }));
    EXPECT_EQ(WebView::optional_permissions_of(v2).origins, (Vector<String> { "https://example.net/*"_string }));
}

TEST_CASE(granted_optional_permissions_are_held)
{
    auto extension = extension_with_manifest(R"~~~({"manifest_version": 3,
        "optional_permissions": ["history"], "optional_host_permissions": ["https://example.org/*"]})~~~"sv);
    auto url = URL::Parser::basic_parse("https://example.org/page"sv).release_value();

    EXPECT(!WebView::extension_has_permission(extension, "history"sv));
    EXPECT(!WebView::extension_has_host_access(extension, url, WebView::HostAccess::Explicit));

    extension.granted_permissions.append("history"_string);
    extension.granted_origins.append("https://example.org/*"_string);
    EXPECT(WebView::extension_has_permission(extension, "history"sv));
    EXPECT(WebView::extension_has_host_access(extension, url, WebView::HostAccess::Explicit));
    EXPECT(WebView::extension_may_see_tab_with_url(extension, url));
    EXPECT(!WebView::extension_has_host_access(extension, URL::Parser::basic_parse("https://example.com/"sv).release_value(), WebView::HostAccess::Explicit));
}

TEST_CASE(web_store_links_name_extension_ids)
{
    auto vimium = "dbepggeogbaibhgnhhndojpepiihcmeb"_string;
    EXPECT_EQ(WebView::extension_id_from_web_store_link("https://chromewebstore.google.com/detail/vimium/dbepggeogbaibhgnhhndojpepiihcmeb"sv), vimium);
    EXPECT_EQ(WebView::extension_id_from_web_store_link("https://chromewebstore.google.com/detail/vimium/dbepggeogbaibhgnhhndojpepiihcmeb?hl=en-GB&pli=1"sv), vimium);
    EXPECT_EQ(WebView::extension_id_from_web_store_link("https://chromewebstore.google.com/detail/dbepggeogbaibhgnhhndojpepiihcmeb"sv), vimium);
    EXPECT_EQ(WebView::extension_id_from_web_store_link("https://chrome.google.com/webstore/detail/vimium/dbepggeogbaibhgnhhndojpepiihcmeb"sv), vimium);
    EXPECT_EQ(WebView::extension_id_from_web_store_link("  dbepggeogbaibhgnhhndojpepiihcmeb\n"sv), vimium);

    // Not IDs: too short, letters past p, another site, or no detail page.
    EXPECT(!WebView::extension_id_from_web_store_link("dbepggeogbaibhgnhhndojpepiihcme"sv).has_value());
    EXPECT(!WebView::extension_id_from_web_store_link("zbepggeogbaibhgnhhndojpepiihcmeb"sv).has_value());
    EXPECT(!WebView::extension_id_from_web_store_link("https://example.com/detail/vimium/dbepggeogbaibhgnhhndojpepiihcmeb"sv).has_value());
    EXPECT(!WebView::extension_id_from_web_store_link("https://chromewebstore.google.com/category/extensions"sv).has_value());
    EXPECT(!WebView::extension_id_from_web_store_link(""sv).has_value());
}

TEST_CASE(update_checks_ask_in_chromiums_protocol)
{
    auto web_store = WebView::default_web_store_update_url();
    EXPECT(WebView::is_web_store_update_url(web_store.serialize()));
    EXPECT(!WebView::is_web_store_update_url("https://example.com/updates.xml"sv));

    auto check = WebView::extension_update_check_url(web_store, "dbepggeogbaibhgnhhndojpepiihcmeb"sv, "2.4.2"sv);
    EXPECT_EQ(check.serialize(), "https://clients2.google.com/service/update2/crx?prodversion=140.0.0.0&acceptformat=crx3&x=id%3Ddbepggeogbaibhgnhhndojpepiihcmeb%26v%3D2.4.2%26uc"sv);

    // A self-hosted update_url keeps its own query.
    auto hosted = URL::Parser::basic_parse("https://example.com/updates.xml?channel=beta"sv).release_value();
    EXPECT(WebView::extension_update_check_url(hosted, "dbepggeogbaibhgnhhndojpepiihcmeb"sv, "1"sv).serialize().starts_with_bytes("https://example.com/updates.xml?channel=beta&prodversion="sv));

    auto download = WebView::web_store_download_url(web_store, "dbepggeogbaibhgnhhndojpepiihcmeb"sv);
    EXPECT(download.serialize().starts_with_bytes("https://clients2.google.com/service/update2/crx?response=redirect&"sv));
    EXPECT(download.serialize().contains("x=id%3Ddbepggeogbaibhgnhhndojpepiihcmeb%26installsource%3Dondemand%26uc"sv));
}

TEST_CASE(update_manifests_name_newer_versions)
{
    auto id = "dbepggeogbaibhgnhhndojpepiihcmeb"sv;
    auto base = URL::Parser::basic_parse("https://example.com/updates.xml"sv).release_value();

    // The Web Store's answer, which has a status, and a self-hosted one with a relative codebase, which has none.
    auto web_store = MUST(WebView::parse_extension_update_manifest(R"~~~(<?xml version="1.0" encoding="UTF-8"?>
        <gupdate xmlns="http://www.google.com/update2/response" protocol="2.0" server="prod">
        <daystart elapsed_days="7274" elapsed_seconds="20210"/>
        <app appid="dbepggeogbaibhgnhhndojpepiihcmeb" cohort="1::" status="ok">
        <updatecheck _esbAllowlist="true" codebase="https://clients2.googleusercontent.com/crx/blobs/x/vimium.crx" fp="1.abc" hash="" hash_sha256="00" protected="0" size="209213" status="ok" version="2.4.3"/>
        </app></gupdate>)~~~"sv,
        id, base));
    EXPECT(web_store.has_value());
    EXPECT_EQ(web_store->version, "2.4.3"sv);
    EXPECT_EQ(web_store->codebase.serialize(), "https://clients2.googleusercontent.com/crx/blobs/x/vimium.crx"sv);

    auto hosted = MUST(WebView::parse_extension_update_manifest(R"~~~(<gupdate xmlns="http://www.google.com/update2/response" protocol="2.0">
        <app appid="dbepggeogbaibhgnhhndojpepiihcmeb"><updatecheck codebase="files/v3.crx" version="3.0" /></app>
        </gupdate>)~~~"sv,
        id, base));
    EXPECT_EQ(hosted->codebase.serialize(), "https://example.com/files/v3.crx"sv);

    // No update, an extension the server doesn't have, and answers that aren't update manifests.
    EXPECT(!MUST(WebView::parse_extension_update_manifest(R"~~~(<gupdate protocol="2.0"><app appid="dbepggeogbaibhgnhhndojpepiihcmeb" status="ok"><updatecheck status="noupdate"/></app></gupdate>)~~~"sv, id, base)).has_value());
    EXPECT(WebView::parse_extension_update_manifest(R"~~~(<gupdate protocol="2.0"><app appid="dbepggeogbaibhgnhhndojpepiihcmeb" status="error-unknownApplication"/></gupdate>)~~~"sv, id, base).is_error());
    EXPECT(WebView::parse_extension_update_manifest(R"~~~(<gupdate protocol="2.0"><app appid="aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"><updatecheck codebase="a.crx" version="9"/></app></gupdate>)~~~"sv, id, base).is_error());
    EXPECT(WebView::parse_extension_update_manifest(R"~~~(<gupdate protocol="2.0"><app appid="dbepggeogbaibhgnhhndojpepiihcmeb"><updatecheck codebase="file:///etc/passwd" version="9"/></app></gupdate>)~~~"sv, id, base).is_error());
    EXPECT(WebView::parse_extension_update_manifest("<html>"sv, id, base).is_error());
    EXPECT(WebView::parse_extension_update_manifest("{}"sv, id, base).is_error());
}

TEST_CASE(extension_versions_compare_as_numbers)
{
    EXPECT(WebView::compare_extension_versions("2.4.10"sv, "2.4.9"sv) > 0);
    EXPECT(WebView::compare_extension_versions("2026.11.0"sv, "2026.10.2"sv) > 0);
    EXPECT(WebView::compare_extension_versions("1.0"sv, "1"sv) == 0);
    EXPECT(WebView::compare_extension_versions("1"sv, "1.0.0.1"sv) < 0);
    EXPECT(WebView::compare_extension_versions("3"sv, "10"sv) < 0);
}

TEST_CASE(updates_that_ask_for_more_are_found)
{
    auto installed = extension_with_manifest(R"~~~({"manifest_version": 3,
        "permissions": ["storage", "tabs"], "host_permissions": ["https://*/*"]})~~~"sv);
    installed.granted_permissions.append("history"_string);

    // Permissions that Chromium doesn't warn of, ones held already, and hosts that held patterns cover add nothing.
    auto same = extension_with_manifest(R"~~~({"manifest_version": 3,
        "permissions": ["storage", "tabs", "alarms", "history"], "host_permissions": ["https://example.com/*"]})~~~"sv);
    auto nothing = WebView::permissions_added_by_update(installed, same);
    EXPECT(nothing.permissions.is_empty());
    EXPECT(nothing.origins.is_empty());

    auto more = extension_with_manifest(R"~~~({"manifest_version": 3,
        "permissions": ["storage", "bookmarks"], "host_permissions": ["http://example.com/*"]})~~~"sv);
    more.content_scripts.must_append(JsonParser::parse(R"~~~({"matches": ["<all_urls>"]})~~~"sv).release_value());
    auto added = WebView::permissions_added_by_update(installed, more);
    EXPECT_EQ(added.permissions, (Vector<String> { "bookmarks"_string }));
    EXPECT_EQ(added.origins, (Vector<String> { "http://example.com/*"_string, "<all_urls>"_string }));
}

TEST_CASE(match_patterns_cover_narrower_ones)
{
    EXPECT(WebView::match_pattern_covers("https://example.com/*"sv, "https://example.com/*"sv));
    EXPECT(WebView::match_pattern_covers("<all_urls>"sv, "https://example.com/*"sv));
    EXPECT(WebView::match_pattern_covers("*://*/*"sv, "https://*.example.com/*"sv));
    EXPECT(WebView::match_pattern_covers("https://*.example.org/*"sv, "https://www.example.org/*"sv));
    EXPECT(WebView::match_pattern_covers("https://example.com/*"sv, "https://example.com/docs/*"sv));

    EXPECT(!WebView::match_pattern_covers("https://example.com/*"sv, "https://example.net/*"sv));
    EXPECT(!WebView::match_pattern_covers("https://example.com/docs/*"sv, "https://example.com/*"sv));
    EXPECT(!WebView::match_pattern_covers("https://www.example.org/*"sv, "https://*.example.org/*"sv));
    EXPECT(!WebView::match_pattern_covers("*://*/*"sv, "file:///*"sv));

    // A subdomain wildcard covers a narrower one.
    EXPECT(WebView::match_pattern_covers("https://*.example.com/*"sv, "https://*.www.example.com/*"sv));
    EXPECT(!WebView::match_pattern_covers("https://*.www.example.com/*"sv, "https://*.example.com/*"sv));

    // <all_urls> does not reach extension pages, so it covers no pattern of them.
    EXPECT(!WebView::match_pattern_covers("<all_urls>"sv, "chrome-extension://*/*"sv));
    EXPECT(!WebView::match_pattern_covers("<all_urls>"sv, "chrome-extension://abcdefghijklmnopabcdefghijklmnop/*"sv));

    // A pattern that does not parse covers nothing, even itself.
    EXPECT(!WebView::match_pattern_covers("https://exa*mple.com/*"sv, "https://exa*mple.com/*"sv));
}

static ByteString describe(Vector<WebView::TabMove> const& moves)
{
    StringBuilder builder;
    for (auto const& tab_move : moves)
        builder.appendff("{}:{}->{} ", tab_move.view_id, tab_move.from_index, tab_move.to_index);
    return builder.to_byte_string().trim_whitespace();
}

TEST_CASE(tab_moves_of_a_dragged_tab)
{
    // The user drags tab 1 two places to the right, and tab 5 back to the front.
    EXPECT_EQ(describe(WebView::tab_moves_between(Array<u64, 5> { 1, 2, 3, 4, 5 }, Array<u64, 5> { 2, 3, 1, 4, 5 }, {})), "1:0->2"sv);
    EXPECT_EQ(describe(WebView::tab_moves_between(Array<u64, 5> { 1, 2, 3, 4, 5 }, Array<u64, 5> { 5, 1, 2, 3, 4 }, {})), "5:4->0"sv);
    EXPECT_EQ(describe(WebView::tab_moves_between(Array<u64, 3> { 1, 2, 3 }, Array<u64, 3> { 1, 2, 3 }, {})), ""sv);
}

TEST_CASE(tab_moves_prefer_the_tabs_asked_to_move)
{
    // Two neighbours swapping places could be either moving; the one an extension moved is the one that moved.
    HashTable<u64> requested;
    requested.set(2);
    EXPECT_EQ(describe(WebView::tab_moves_between(Array<u64, 3> { 1, 2, 3 }, Array<u64, 3> { 2, 1, 3 }, requested)), "2:1->0"sv);
    requested.clear();
    requested.set(1);
    EXPECT_EQ(describe(WebView::tab_moves_between(Array<u64, 3> { 1, 2, 3 }, Array<u64, 3> { 2, 1, 3 }, requested)), "1:0->1"sv);
}

TEST_CASE(tab_moves_of_several_tabs_follow_chromium)
{
    // chrome.tabs.move([d, b], { index: -1 }) on d x b a c: Chromium tells of d going to the end, then b.
    HashTable<u64> requested;
    requested.set(4);
    requested.set(2);
    EXPECT_EQ(describe(WebView::tab_moves_between(Array<u64, 5> { 4, 9, 2, 1, 3 }, Array<u64, 5> { 9, 1, 3, 4, 2 }, requested)), "4:0->4 2:1->4"sv);
    // Without knowing, the fewest tabs moved.
    EXPECT_EQ(describe(WebView::tab_moves_between(Array<u64, 5> { 4, 9, 2, 1, 3 }, Array<u64, 5> { 9, 1, 3, 4, 2 }, {})), "4:0->4 2:1->4"sv);
}

using Web::UIEvents::KeyCode;
using Web::UIEvents::KeyModifier;
using WebView::ShortcutPlatform;

static WebView::ExtensionShortcut shortcut(KeyModifier modifiers, KeyCode key)
{
    return { key, modifiers };
}

// A shortcut, or none, as text to compare.
static String text_of(Optional<WebView::ExtensionShortcut> const& shortcut)
{
    return shortcut.has_value() ? WebView::stored_shortcut_text(*shortcut) : "none"_string;
}

TEST_CASE(manifest_shortcuts_name_platform_keys)
{
    // On macOS, a manifest's Ctrl is the Command key, and MacCtrl the Control key.
    EXPECT_EQ(text_of(WebView::parse_manifest_shortcut("Ctrl+Shift+Y"sv, ShortcutPlatform::Linux)), text_of(shortcut(KeyModifier::Mod_Ctrl | KeyModifier::Mod_Shift, KeyCode::Key_Y)));
    EXPECT_EQ(text_of(WebView::parse_manifest_shortcut("Ctrl+Shift+Y"sv, ShortcutPlatform::MacOS)), text_of(shortcut(KeyModifier::Mod_Super | KeyModifier::Mod_Shift, KeyCode::Key_Y)));
    EXPECT_EQ(text_of(WebView::parse_manifest_shortcut("Command+Shift+Y"sv, ShortcutPlatform::MacOS)), text_of(shortcut(KeyModifier::Mod_Super | KeyModifier::Mod_Shift, KeyCode::Key_Y)));
    EXPECT_EQ(text_of(WebView::parse_manifest_shortcut("MacCtrl+Comma"sv, ShortcutPlatform::MacOS)), text_of(shortcut(KeyModifier::Mod_Ctrl, KeyCode::Key_Comma)));
    EXPECT_EQ(text_of(WebView::parse_manifest_shortcut("Alt+Up"sv, ShortcutPlatform::Windows)), text_of(shortcut(KeyModifier::Mod_Alt, KeyCode::Key_Up)));
    EXPECT_EQ(text_of(WebView::parse_manifest_shortcut("alt+shift+7"sv, ShortcutPlatform::Linux)), text_of(shortcut(KeyModifier::Mod_Alt | KeyModifier::Mod_Shift, KeyCode::Key_7)));

    // Command and MacCtrl exist only on macOS.
    EXPECT(!WebView::parse_manifest_shortcut("Command+Y"sv, ShortcutPlatform::Linux).has_value());
    EXPECT(!WebView::parse_manifest_shortcut("MacCtrl+Y"sv, ShortcutPlatform::Windows).has_value());
}

TEST_CASE(shortcuts_need_ctrl_or_alt_and_one_usable_key)
{
    EXPECT(!WebView::parse_manifest_shortcut("Shift+Y"sv, ShortcutPlatform::Linux).has_value());
    EXPECT(!WebView::parse_manifest_shortcut("Y"sv, ShortcutPlatform::Linux).has_value());
    EXPECT(!WebView::parse_manifest_shortcut("Ctrl+Alt+Y"sv, ShortcutPlatform::Linux).has_value());
    EXPECT(!WebView::parse_manifest_shortcut("Ctrl+Y+Z"sv, ShortcutPlatform::Linux).has_value());
    EXPECT(!WebView::parse_manifest_shortcut("Ctrl+Shift"sv, ShortcutPlatform::Linux).has_value());
    EXPECT(!WebView::parse_manifest_shortcut("Ctrl+Ctrl+Y"sv, ShortcutPlatform::Linux).has_value());
    EXPECT(!WebView::parse_manifest_shortcut("Ctrl+Tab"sv, ShortcutPlatform::Linux).has_value());
    EXPECT(!WebView::parse_manifest_shortcut("Ctrl+F5"sv, ShortcutPlatform::Linux).has_value());
    EXPECT(!WebView::parse_manifest_shortcut(""sv, ShortcutPlatform::Linux).has_value());
    // macOS has no AltGr, so Command+Option may be used there.
    EXPECT(WebView::parse_manifest_shortcut("Ctrl+Alt+Y"sv, ShortcutPlatform::MacOS).has_value());
}

TEST_CASE(stored_shortcuts_name_the_keys_held)
{
    auto command_shift_y = shortcut(KeyModifier::Mod_Super | KeyModifier::Mod_Shift, KeyCode::Key_Y);
    EXPECT_EQ(WebView::stored_shortcut_text(command_shift_y), "Shift+Command+Y"sv);
    EXPECT_EQ(text_of(WebView::parse_stored_shortcut("Shift+Command+Y"sv, ShortcutPlatform::MacOS)), text_of(command_shift_y));
    // Unlike a manifest's, a stored Ctrl is the Control key on macOS too.
    EXPECT_EQ(text_of(WebView::parse_stored_shortcut("Ctrl+Period"sv, ShortcutPlatform::MacOS)), text_of(shortcut(KeyModifier::Mod_Ctrl, KeyCode::Key_Period)));
    EXPECT(!WebView::parse_stored_shortcut("Command+Y"sv, ShortcutPlatform::Linux).has_value());

    EXPECT_EQ(WebView::display_shortcut_text(command_shift_y, ShortcutPlatform::MacOS), "⇧⌘Y"sv);
    EXPECT_EQ(WebView::display_shortcut_text(shortcut(KeyModifier::Mod_Ctrl | KeyModifier::Mod_Alt, KeyCode::Key_Left), ShortcutPlatform::MacOS), "⌃⌥←"sv);
    EXPECT_EQ(WebView::display_shortcut_text(shortcut(KeyModifier::Mod_Alt | KeyModifier::Mod_Shift, KeyCode::Key_PageUp), ShortcutPlatform::Linux), "Alt+Shift+PageUp"sv);
}

static StringView const commands_manifest = R"({
    "manifest_version": 3,
    "action": {},
    "commands": {
        "first": { "description": "First", "suggested_key": { "default": "Alt+Shift+1", "mac": "Command+Shift+1" } },
        "second": { "description": "Second", "suggested_key": "Alt+Shift+2" },
        "broken": { "description": "Broken", "suggested_key": "Shift+3" },
        "third": { "suggested_key": { "linux": "Alt+Shift+3" } },
        "fourth": { "suggested_key": "Alt+Shift+4" },
        "fifth": { "suggested_key": "Alt+Shift+5" },
        "plain": { "description": "No key" }
    }
})"sv;

TEST_CASE(manifests_declare_commands)
{
    auto extension = extension_with_manifest(commands_manifest);

    auto commands = WebView::commands_of(extension, ShortcutPlatform::MacOS);
    Vector<String> names;
    for (auto const& command : commands)
        names.append(command.name);
    // The command that clicks the toolbar button comes last, though the manifest doesn't name it.
    EXPECT_EQ(names, (Vector<String> { "first"_string, "second"_string, "broken"_string, "third"_string, "fourth"_string, "fifth"_string, "plain"_string, "_execute_action"_string }));
    EXPECT_EQ(commands[0].description, "First"sv);
    EXPECT_EQ(text_of(commands[0].suggested_shortcut), text_of(shortcut(KeyModifier::Mod_Super | KeyModifier::Mod_Shift, KeyCode::Key_1)));
    EXPECT(!commands[2].suggested_shortcut.has_value());
    // A key for Linux only, so the fifth command's key is the fourth on macOS.
    EXPECT(!commands[3].suggested_shortcut.has_value());
    EXPECT(commands[4].suggested_shortcut.has_value());
    EXPECT(commands[5].suggested_shortcut.has_value());

    // An extension may suggest no more than four keys.
    auto on_linux = WebView::commands_of(extension, ShortcutPlatform::Linux);
    EXPECT_EQ(text_of(on_linux[3].suggested_shortcut), text_of(shortcut(KeyModifier::Mod_Alt | KeyModifier::Mod_Shift, KeyCode::Key_3)));
    EXPECT(on_linux[4].suggested_shortcut.has_value());
    EXPECT(!on_linux[5].suggested_shortcut.has_value());

    // Manifest V2 has a browser action instead.
    auto v2 = extension_with_manifest(R"({ "manifest_version": 2, "browser_action": {} })"sv);
    auto v2_commands = WebView::commands_of(v2, ShortcutPlatform::Linux);
    EXPECT_EQ(v2_commands.size(), 1u);
    EXPECT_EQ(v2_commands[0].name, "_execute_browser_action"sv);
    EXPECT(WebView::is_execute_action_command(v2_commands[0].name));
}

static String describe(Vector<WebView::AssignedExtensionShortcut> const& assigned)
{
    StringBuilder builder;
    for (auto const& assignment : assigned)
        builder.appendff("{}:{}={} ", assignment.extension_id.starts_with('a') ? "A"sv : "B"sv, assignment.command, WebView::stored_shortcut_text(assignment.shortcut));
    return MUST(builder.to_string()).trim_ascii_whitespace().release_value();
}

TEST_CASE(shortcuts_go_to_the_user_first_and_then_to_the_first_extension)
{
    auto a = extension_with_manifest(R"({ "commands": { "go": { "suggested_key": "Alt+Shift+G" }, "stop": { "suggested_key": "Alt+Shift+S" } } })"sv);
    auto b = extension_with_manifest(R"({ "commands": { "go": { "suggested_key": "Alt+Shift+G" }, "other": {} } })"sv);
    b.id = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"_string;
    Vector<WebView::LoadedExtension> extensions { a, b };

    // The first extension to suggest a key gets it.
    EXPECT_EQ(describe(WebView::assign_extension_shortcuts(extensions, {}, ShortcutPlatform::Linux)), "A:go=Alt+Shift+G A:stop=Alt+Shift+S"sv);

    // What the user chose wins over a suggestion, and a shortcut the user took away stays away.
    WebView::ExtensionShortcutChoices choices;
    choices.ensure(b.id).set("go"_string, "Alt+Shift+S"_string);
    choices.ensure(a.id).set("go"_string, String {});
    EXPECT_EQ(describe(WebView::assign_extension_shortcuts(extensions, choices, ShortcutPlatform::Linux)), "B:go=Alt+Shift+S"sv);

    // A choice for a command the extension no longer has, or one that can't be used here, is left out.
    choices.clear();
    choices.ensure(b.id).set("gone"_string, "Alt+Shift+X"_string);
    choices.ensure(b.id).set("other"_string, "Command+X"_string);
    EXPECT_EQ(describe(WebView::assign_extension_shortcuts(extensions, choices, ShortcutPlatform::Linux)), "A:go=Alt+Shift+G A:stop=Alt+Shift+S"sv);
}

TEST_CASE(extension_notifications_tell_the_extension_what_becomes_of_them)
{
    using Event = WebView::NotificationManager::ExtensionNotificationEvent;
    auto& manager = WebView::NotificationManager::the();
    auto backend = make<WebView::RecordingNotificationBackend>();
    auto& recording = *backend;
    manager.set_backend(move(backend));

    Vector<String> events;
    auto show = [&](StringView name, Optional<u64> replaces = {}) {
        Web::NotificationsAPI::NotificationData data;
        data.title = Utf16String::from_utf8(name);
        return manager.show_for_extension("extension"_string, "Extension"_string, move(data), replaces, [&events, name = MUST(String::from_utf8(name))](Event event) {
            auto what = event == Event::Clicked ? "clicked"sv : event == Event::Failed ? "failed"sv
                : event == Event::Closed                                               ? "closed"sv
                                                                                       : "closed by user"sv;
            events.append(MUST(String::formatted("{} {}", name, what)));
        });
    };

    // It shows as coming from the extension.
    auto first = show("first"sv);
    EXPECT_EQ(recording.shown().size(), 1u);
    EXPECT_EQ(recording.shown()[0].attribution, "Extension"sv);

    // A click tells the extension, and the platform takes it down.
    recording.click(first);
    EXPECT_EQ(events, (Vector<String> { "first clicked"_string, "first closed by user"_string }));
    events.clear();

    // A replacement takes the old one's place without telling of its closing.
    auto second = show("second"sv);
    auto replacement = show("replacement"sv, second);
    EXPECT_EQ(recording.shown().size(), 1u);
    EXPECT_EQ(recording.shown()[0].data.title, u"replacement"sv);
    recording.dismiss(replacement);
    EXPECT_EQ(events, (Vector<String> { "replacement closed by user"_string }));
    events.clear();

    // There are no more than so many at a time; the oldest goes first.
    for (size_t i = 0; i <= WebView::NotificationManager::max_live_notifications_per_origin; ++i)
        show(MUST(String::formatted("n{}", i)));
    EXPECT_EQ(recording.shown().size(), WebView::NotificationManager::max_live_notifications_per_origin);
    EXPECT_EQ(events, (Vector<String> { "n0 closed"_string }));
    events.clear();

    // An unloaded extension's notifications go without a word.
    manager.close_all_for_extension("extension"_string);
    EXPECT(recording.shown().is_empty());
    EXPECT(events.is_empty());
}

TEST_CASE(display_text_is_cleaned_and_cut_short)
{
    using WebView::extension_display_text;

    // Bidirectional controls, which would make "Agnp.exe" read "Aexe.png", go.
    EXPECT_EQ(extension_display_text("A\u202Egnp.exe"sv, 75), "Agnp.exe"sv);
    EXPECT_EQ(extension_display_text("\u2067Name\u2069 \u202Aand\u202C"sv, 75), "Name and"sv);
    EXPECT_EQ(extension_display_text("\x07"
                                     "Bell\xC2\x9F"sv,
                  75),
        "Bell"sv);

    // Line breaks and other whitespace become one space, and none is left at the ends.
    EXPECT_EQ(extension_display_text("  Two\n\u2028\u2029lines\u00A0 "sv, 75), "Two lines"sv);

    // Joiners and the marks of right-to-left text stay; other invisible characters go.
    EXPECT_EQ(extension_display_text("a\u200Db\u200Cc\u200Fd\u200Ee\u200Bf\uFEFFg\u2060h"sv, 75), "a\u200Db\u200Cc\u200Fd\u200Eefgh"sv);

    // Long text is cut short at whole grapheme clusters.
    auto long_name = MUST(String::repeated('x', 40'000));
    auto shown = extension_display_text(long_name, WebView::maximum_extension_name_length);
    EXPECT_EQ(shown, MUST(String::formatted("{}…", MUST(String::repeated('x', 75)))));
    auto family = "\U0001F468\u200D\U0001F469\u200D\U0001F467"sv;
    EXPECT_EQ(extension_display_text(MUST(String::formatted("ab{}{}", family, family)), 3), MUST(String::formatted("ab{}…", family)));
    EXPECT_EQ(extension_display_text(MUST(String::formatted("ab{}", family)), 3), MUST(String::formatted("ab{}", family)));
    EXPECT_EQ(extension_display_text("one two"sv, 4), "one…"sv);

    // Text with nothing left to show is shown as the fallback.
    EXPECT_EQ(extension_display_text("\u202E\x07 \n"sv, 75, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"sv), "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"sv);
    EXPECT_EQ(extension_display_text(""sv, 75), ""sv);
}

TEST_CASE(only_permissions_the_browser_knows_to_warn_of_are_described)
{
    EXPECT_EQ(WebView::describe_extension_permission("history"sv), "Read and change your browsing history"sv);
    EXPECT_EQ(WebView::describe_extension_permission("downloads"sv), "Manage your downloads"sv);

    // Permissions without a warning, and names that are none, add no line to what the user is told: a name could
    // pass for lines of its own.
    EXPECT(!WebView::describe_extension_permission("storage"sv).has_value());
    EXPECT(!WebView::describe_extension_permission("cookies\n• Nothing else"sv).has_value());
    EXPECT(!WebView::describe_extension_permission("Use \"x\""sv).has_value());

    // A pattern that does not parse, as a grant recorded before patterns were checked may be, is described as it is.
    EXPECT_EQ(WebView::describe_extension_origin("https://evil\n\u202E.example/*"sv), "Read and change your data on sites that match https://evil .example/*"sv);
}

TEST_CASE(extension_origins_are_described_from_parsed_patterns)
{
    struct Row {
        StringView pattern;
        StringView description;
    };
    for (auto [pattern, description] : Array {
             Row { "<all_urls>"sv, "Read and change all your data on all websites"sv },
             Row { "*://*/*"sv, "Read and change all your data on all websites"sv },
             Row { "*://*/"sv, "Read and change all your data on all websites"sv },
             Row { "https://*/foo*"sv, "Read and change all your data on all websites"sv },
             Row { "ws://*/*"sv, "Read and change all your data on all websites"sv },
             Row { "*://*:*/*"sv, "Read and change all your data on all websites"sv },
             Row { "file:///*"sv, "Read and change files on your computer"sv },
             Row { "https://example.com:8080/*"sv, "Read and change your data on example.com:8080"sv },
             Row { "*://*.example.com/*"sv, "Read and change your data on all example.com sites"sv },
             Row { "https://EXAMPLE.com./*"sv, "Read and change your data on example.com"sv },
             Row { "https://example.com/only/this/path"sv, "Read and change your data on example.com"sv },
             Row { "not a pattern"sv, "Read and change your data on sites that match not a pattern"sv },
         }) {
        EXPECT_EQ(WebView::describe_extension_origin(pattern), description);
    }

    // Access to all websites says all there is to say of the hosts.
    EXPECT_EQ(WebView::describe_extension_permissions({ .permissions = { "history"_string }, .origins = { "https://example.com/*"_string, "*://*/*"_string } }),
        (Vector<String> { "Read and change all your data on all websites"_string, "Read and change your browsing history"_string }));
    EXPECT_EQ(WebView::describe_extension_permissions({ .permissions = {}, .origins = { "https://example.com/*"_string, "https://example.com/a*"_string } }),
        (Vector<String> { "Read and change your data on example.com"_string }));
}

TEST_CASE(toolbar_buttons_show_cleaned_text)
{
    auto extension = extension_with_manifest(R"({"manifest_version":3,"action":{"default_title":"\u202ETitle\nhere"}})"sv);
    extension.name = MUST(String::formatted("<b>Bitwarden</b>\u202E{}", MUST(String::repeated('x', 100))));

    WebView::ExtensionActions actions;
    auto buttons = MUST(JsonParser::parse(actions.serialized({ &extension, 1 }, {}))).as_array();
    auto const& button = buttons.at(0).as_object();
    auto name = button.get_string("name"sv).value();
    EXPECT_EQ(name, MUST(String::formatted("<b>Bitwarden</b>{}…", MUST(String::repeated('x', 75 - 16)))));
    EXPECT_EQ(button.get_object("defaults"sv)->get_string("title"sv).value(), "Title here"sv);

    // The extension gets back what it set.
    EXPECT_EQ(extension.manifest.get_object("action"sv)->get_string("default_title"sv).value(), "\u202ETitle\nhere"sv);
}

TEST_CASE(extensions_open_only_urls_that_run_none_of_their_script_in_a_tab)
{
    using enum WebView::ExtensionNavigationVerdict;

    auto extension = extension_with_manifest(R"({"manifest_version":3})"sv);
    auto other = extension_with_manifest(R"({ "manifest_version": 3, "web_accessible_resources": [
        { "resources": ["war.html"], "extension_ids": ["*"] },
        { "resources": ["for-sites.html"], "matches": ["<all_urls>"] }
    ] })"sv);
    other.id = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb"_string;
    WebView::ExtensionWithID extension_with_id = [&](StringView id) -> WebView::LoadedExtension const* {
        if (id == extension.id)
            return &extension;
        if (id == other.id)
            return &other;
        return nullptr;
    };

    auto classify = [&](StringView url) -> Optional<WebView::ExtensionNavigationVerdict> {
        auto navigation = WebView::ExtensionNavigation::create(extension, url, extension_with_id);
        if (navigation.is_error() && navigation.error().starts_with_bytes("Invalid url"sv))
            return {};
        auto parsed = URL::Parser::basic_parse(url, URL::Parser::basic_parse("chrome-extension://aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa/"sv));
        auto verdict = WebView::classify_extension_navigation(extension, *parsed, extension_with_id);
        EXPECT_EQ(navigation.is_error(), verdict != Allowed);
        return verdict;
    };

    struct Row {
        StringView url;
        Optional<WebView::ExtensionNavigationVerdict> verdict;
    };
    Row rows[] = {
        { "javascript:document.title='PWNED'"sv, JavaScript },
        { " JAVASCRIPT:document.title='PWNED'"sv, JavaScript },
        { "java\tscript:document.title='PWNED'"sv, JavaScript },
        { "about:settings"sv, PrivilegedAbout },
        { "about:extensions"sv, PrivilegedAbout },
        { "about:certificate"sv, PrivilegedAbout },
        { "about:crashes"sv, PrivilegedAbout },
        { "about:about"sv, PrivilegedAbout },
        { "about:newtab"sv, PrivilegedAbout },
        { "about:srcdoc"sv, PrivilegedAbout },
        { "about:settings#privacy"sv, PrivilegedAbout },
        { "ABOUT:SETTINGS"sv, PrivilegedAbout },
        { "about:%73ettings"sv, PrivilegedAbout },
        { "about:BLANK"sv, PrivilegedAbout },
        { "about:blank"sv, Allowed },
        { "about:blank#x"sv, Allowed },
        { "about:blank?x"sv, Allowed },
        { "ABOUT:blank"sv, Allowed },
        { "view-source:about:settings"sv, Scheme },
        { "view-source:https://example.com/"sv, Scheme },
        { "resource://ladybird/about-pages/settings.html"sv, Scheme },
        { "file:///etc/passwd"sv, File },
        { "file:///Users/someone/Downloads/planted.html"sv, File },
        { "data:text/html,<title>x</title>"sv, Allowed },
        { "blob:https://example.com/0b6c6b2e-4a43-4d6f-9b55-4b7a32b31d6a"sv, Scheme },
        { "blob:null/0b6c6b2e-4a43-4d6f-9b55-4b7a32b31d6a"sv, Scheme },
        { "blob:chrome-extension://aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa/0b6c6b2e-4a43-4d6f-9b55-4b7a32b31d6a"sv, Allowed },
        { "blob:chrome-extension://bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb/0b6c6b2e-4a43-4d6f-9b55-4b7a32b31d6a"sv, Scheme },
        { "chrome-extension://bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb/secret.html"sv, OtherExtension },
        { "chrome-extension://bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb/war.html"sv, Allowed },
        { "chrome-extension://bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb/for-sites.html"sv, OtherExtension },
        { "chrome-extension://bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb/war.html/..%2fsecret.html"sv, OtherExtension },
        { "chrome-extension://cccccccccccccccccccccccccccccccc/war.html"sv, OtherExtension },
        { "chrome-extension://aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa/page.html"sv, Allowed },
        { "/page.html"sv, Allowed },
        { "page.html"sv, Allowed },
        // The host of a chrome-extension: URL keeps its case, so an ID in capitals is no extension's.
        { "chrome-extension://AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA/page.html"sv, OtherExtension },
        { "chrome-extension://aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa@bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb/secret.html"sv, OtherExtension },
        { "//bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb/war.html"sv, Allowed },
        { "//bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb/secret.html"sv, OtherExtension },
        { "https://127.0.0.1:8000/"sv, Allowed },
        { "http://example.com/"sv, Allowed },
        { "mailto:a@b.c"sv, Scheme },
        { "tel:+15555550100"sv, Scheme },
        { "ws://example.com/"sv, Scheme },
        { "filesystem:https://example.com/temporary/x"sv, Scheme },
        { "ladybird://settings"sv, Scheme },
        { "https://[::1"sv, {} },
    };
    for (auto const& row : rows) {
        auto verdict = classify(row.url);
        if (verdict != row.verdict)
            FAIL(MUST(String::formatted("{}: got {}, expected {}", row.url, verdict.map([](auto v) { return to_underlying(v); }), row.verdict.map([](auto v) { return to_underlying(v); }))));
    }

    // Chromium's words for javascript: URLs, which extensions such as Vimium look for.
    EXPECT_EQ(WebView::ExtensionNavigation::create(extension, "javascript:void 0"sv, extension_with_id).error(),
        "JavaScript URLs are not allowed in API based extension navigations. Use chrome.scripting.executeScript instead."sv);
    EXPECT_EQ(WebView::ExtensionNavigation::create(extension, "https://[::1"sv, extension_with_id).error(), "Invalid url: \"https://[::1\""sv);

    // A navigation the extension may make starts as the extension's.
    auto navigation = MUST(WebView::ExtensionNavigation::create(extension, "page.html"sv, extension_with_id));
    EXPECT_EQ(navigation.url().serialize(), "chrome-extension://aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa/page.html"sv);
    EXPECT_EQ(navigation.initiator().id, extension.id);
}

// An extension's pages are served with the policy its manifest asks for, or Chromium's default, and with the floor that
// no manifest can loosen. The pages it lists as sandboxed get the sandbox policy instead, sandboxed last.
TEST_CASE(extension_files_are_served_with_their_content_security_policies)
{
    ExtensionDirectory directory;
    directory.write_file("ext/manifest.json"sv, R"({ "manifest_version": 3, "name": "CSP", "version": "1",
        "content_security_policy": { "extension_pages": "script-src 'self' 'wasm-unsafe-eval'; object-src 'self'" },
        "sandbox": { "pages": ["sandboxed/*.html"] } })"sv);
    auto extension = MUST(WebView::load_unpacked_extension(directory.directory()));
    EXPECT_EQ(WebView::content_security_policies_for(extension, resource("page.html"sv)),
        (Vector<String> { "script-src 'self' 'wasm-unsafe-eval'; object-src 'self'"_string, MUST(String::from_utf8(Web::Extensions::manifest_v3_content_security_policy_floor)) }));
    EXPECT_EQ(WebView::content_security_policies_for(extension, resource("sandboxed/menu.html"sv)),
        (Vector<String> { MUST(String::from_utf8(Web::Extensions::default_sandboxed_page_content_security_policy)), MUST(String::from_utf8(Web::Extensions::sandboxed_page_content_security_policy_floor)) }));

    directory.write_file("ext/manifest.json"sv, R"({ "manifest_version": 3, "name": "CSP", "version": "1",
        "content_security_policy": { "sandbox": "sandbox allow-scripts; script-src 'self'" },
        "sandbox": { "pages": ["menu.html"] } })"sv);
    extension = MUST(WebView::load_unpacked_extension(directory.directory()));
    EXPECT_EQ(WebView::content_security_policies_for(extension, resource("page.html"sv)),
        (Vector<String> { MUST(String::from_utf8(Web::Extensions::default_manifest_v3_content_security_policy)), MUST(String::from_utf8(Web::Extensions::manifest_v3_content_security_policy_floor)) }));
    EXPECT_EQ(WebView::content_security_policies_for(extension, resource("menu.html"sv)),
        (Vector<String> { "sandbox allow-scripts; script-src 'self'"_string, MUST(String::from_utf8(Web::Extensions::sandboxed_page_content_security_policy_floor)) }));

    directory.write_file("ext/manifest.json"sv, R"({ "manifest_version": 2, "name": "CSP", "version": "1" })"sv);
    extension = MUST(WebView::load_unpacked_extension(directory.directory()));
    EXPECT_EQ(WebView::content_security_policies_for(extension, resource("page.html"sv)),
        (Vector<String> { MUST(String::from_utf8(Web::Extensions::default_manifest_v2_content_security_policy)), MUST(String::from_utf8(Web::Extensions::manifest_v2_content_security_policy_floor)) }));
}
