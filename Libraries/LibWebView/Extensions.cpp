/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AllOf.h>
#include <AK/Base64.h>
#include <AK/CharacterTypes.h>
#include <AK/JsonParser.h>
#include <AK/LexicalPath.h>
#include <AK/StringBuilder.h>
#include <LibCore/File.h>
#include <LibCore/StandardPaths.h>
#include <LibCore/System.h>
#include <LibFileSystem/FileSystem.h>
#include <LibURL/Origin.h>
#include <LibURL/URL.h>
#include <LibUnicode/CharacterTypes.h>
#include <LibUnicode/Segmenter.h>
#include <LibWebCommon/Extensions/MatchPattern.h>
#include <LibWebCommon/Extensions/WebAccessibleResources.h>
#include <LibWebView/ExtensionPackage.h>
#include <LibWebView/Extensions.h>
#include <LibWebView/LocalFileRoot.h>
#include <LibWebView/Utilities.h>

namespace WebView {

String strip_json_comments(StringView json)
{
    StringBuilder builder;
    bool in_string = false;

    for (size_t i = 0; i < json.length(); ++i) {
        auto c = json[i];

        if (in_string) {
            builder.append(c);
            if (c == '\\' && i + 1 < json.length()) {
                builder.append(json[++i]);
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }

        if (c == '"') {
            in_string = true;
            builder.append(c);
        } else if (c == '/' && i + 1 < json.length() && json[i + 1] == '/') {
            while (i < json.length() && json[i] != '\n')
                ++i;
            builder.append('\n');
        } else if (c == '/' && i + 1 < json.length() && json[i + 1] == '*') {
            i += 2;
            while (i + 1 < json.length() && !(json[i] == '*' && json[i + 1] == '/'))
                ++i;
            ++i;
            builder.append(' ');
        } else {
            builder.append(c);
        }
    }

    return MUST(builder.to_string());
}

// https://chromium.googlesource.com/chromium/src/+/main/components/crx_file/id_util.cc
// An ID is the first 16 bytes of a SHA-256 digest, written with the letters a to p for the hex digits 0 to f.
bool is_valid_extension_id(StringView id)
{
    return id.length() == 32 && all_of(id, [](char c) { return c >= 'a' && c <= 'p'; });
}

// An extension's ID says who it is, so it comes only from something that proves it: for a package the browser unpacked,
// the folder it unpacked it into, which it named after the ID the package's signature proved or gave it afresh; for a
// folder the user installed, the folder's path. Only a folder that --load-extension names, as a developer does, takes
// its ID from the manifest's "key" (a developer's public key, in base64), as in Chromium, which keeps an extension's ID
// the same wherever its developer keeps its files.
static ErrorOr<String> extension_id_for(JsonObject const& manifest, StringView directory, ExtensionLocation location, Optional<String> const& package_id)
{
    if (is_package_location(location)) {
        auto id = package_id.has_value() ? *package_id : TRY(String::from_byte_string(LexicalPath::basename(directory)));
        if (!is_valid_extension_id(id))
            return Error::from_string_literal("The folder of a packed extension is not named after an extension ID");
        return id;
    }
    if (location == ExtensionLocation::CommandLine) {
        if (auto key = manifest.get("key"sv); key.has_value()) {
            if (!key->is_string())
                return Error::from_string_literal("manifest.json has a \"key\" that is not a string");
            auto public_key = decode_base64(key->as_string());
            if (public_key.is_error() || public_key.value().is_empty())
                return Error::from_string_literal("manifest.json has a \"key\" that is not valid base64");
            return extension_id_for_public_key(public_key.value());
        }
    }
    return extension_id_for_public_key(directory.bytes());
}

// Opens the file at a path in an extension's directory, if it is still inside it once the path's symbolic links are
// resolved. Whatever decides that the file may be opened is asked again of the file's own name, as it is spelled on
// disk, relative to the directory.
static ErrorOr<IPC::File> open_resource_in(LoadedExtension const& extension, Web::Extensions::ResourcePath const& path, Function<bool(Web::Extensions::ResourcePath const&)> const& may_open)
{
    // The root keeps the path, once its symbolic links are resolved, in the extension's directory, and the file is
    // opened without following any.
    LocalFileRoot root { .path = extension.directory, .scope = LocalFileRoot::Scope::Directory };
    auto opened = TRY(open_local_file_for_renderer(LexicalPath::join(extension.directory, path.string()).string(), { &root, 1 }));

    // NB: On a file system that ignores case, the path may spell the file's name otherwise than the disk does. The
    //     canonical path has the names as the disk spells them on macOS, whose realpath() asks the file system for them.
    //     A descriptor's own path, from F_GETPATH, would do too, but for a file with several names it is any of them.
    // FIXME: Ask for the names the disk keeps on Linux and Windows too, where a file system may ignore case as well.
    auto const& on_disk = opened.canonical_path;
    if (!on_disk.starts_with(extension.directory) || on_disk.length() <= extension.directory.length() + 1 || on_disk[extension.directory.length()] != '/')
        return Error::from_errno(EACCES);
    auto path_on_disk = Web::Extensions::ResourcePath::from_manifest_string(on_disk.substring_view(extension.directory.length() + 1));
    if (!path_on_disk.has_value() || !may_open(*path_on_disk))
        return Error::from_errno(EACCES);

    // A file the browser unpacked has only the one name. Another name would be a hard link from somewhere else, which
    // the directory's own rules would then expose.
    if (is_package_location(extension.location)) {
        auto stat = TRY(Core::System::fstat(opened.file.fd()));
        if (S_ISREG(stat.st_mode) && stat.st_nlink > 1)
            return Error::from_errno(EACCES);
    }
    return move(opened.file);
}

ErrorOr<ByteBuffer> read_extension_resource(LoadedExtension const& extension, Web::Extensions::ResourcePath const& path)
{
    auto opened = TRY(open_resource_in(extension, path, [](auto const&) { return true; }));
    auto file = TRY(Core::File::adopt_fd(opened.take_fd(), Core::File::OpenMode::Read));
    return file->read_until_eof();
}

ErrorOr<String> read_extension_text_resource(LoadedExtension const& extension, Web::Extensions::ResourcePath const& path)
{
    auto contents = TRY(read_extension_resource(extension, path));
    return String::from_utf8(contents);
}

// A file the manifest names, which fails what reads it if the path names none of the extension's files.
static ErrorOr<String> read_text_file_named_by_manifest(LoadedExtension const& extension, StringView path)
{
    auto resource_path = Web::Extensions::ResourcePath::from_manifest_string(path);
    if (!resource_path.has_value())
        return Error::from_string_literal("The manifest names a file by a path that is not one inside the extension");
    return read_extension_text_resource(extension, *resource_path);
}

StringView extension_location_name(ExtensionLocation location)
{
    switch (location) {
    case ExtensionLocation::WebStore:
        return "web-store"sv;
    case ExtensionLocation::CrxFile:
        return "crx-file"sv;
    case ExtensionLocation::ZipFile:
        return "zip-file"sv;
    case ExtensionLocation::Unpacked:
        return "unpacked"sv;
    case ExtensionLocation::CommandLine:
        return "command-line"sv;
    }
    VERIFY_NOT_REACHED();
}

StringView describe_extension_location(ExtensionLocation location)
{
    switch (location) {
    case ExtensionLocation::WebStore:
        return "From the Chrome Web Store"sv;
    case ExtensionLocation::CrxFile:
        return "Installed from a .crx file"sv;
    case ExtensionLocation::ZipFile:
        return "Installed from a .zip file"sv;
    case ExtensionLocation::Unpacked:
        return "Loaded unpacked from a folder"sv;
    case ExtensionLocation::CommandLine:
        return "Loaded from a folder on the command line"sv;
    }
    VERIFY_NOT_REACHED();
}

Optional<ExtensionLocation> extension_location_from_name(StringView name)
{
    for (auto location : { ExtensionLocation::WebStore, ExtensionLocation::CrxFile, ExtensionLocation::ZipFile, ExtensionLocation::Unpacked, ExtensionLocation::CommandLine }) {
        if (extension_location_name(location) == name)
            return location;
    }
    return {};
}

bool is_package_location(ExtensionLocation location)
{
    return location == ExtensionLocation::WebStore || location == ExtensionLocation::CrxFile || location == ExtensionLocation::ZipFile;
}

static Vector<String> strings_of(JsonObject const& object, StringView key)
{
    Vector<String> strings;
    if (auto array = object.get_array(key); array.has_value()) {
        for (auto const& value : array->values()) {
            if (value.is_string())
                strings.append(value.as_string());
        }
    }
    return strings;
}

static JsonArray strings_as_json(Vector<String> const& strings)
{
    JsonArray array;
    for (auto const& string : strings)
        array.must_append(string);
    return array;
}

ErrorOr<JsonObject> content_script_for_web_content(LoadedExtension const& extension, ContentScriptDeclaration const& declaration)
{
    JsonObject serialized;
    serialized.set("matches"sv, strings_as_json(declaration.matches));
    serialized.set("exclude_matches"sv, strings_as_json(declaration.exclude_matches));
    serialized.set("run_at"sv, declaration.run_at);
    serialized.set("all_frames"sv, declaration.all_frames);
    serialized.set("match_about_blank"sv, declaration.match_about_blank);
    serialized.set("world"sv, declaration.world == "MAIN"sv ? "MAIN"sv : "ISOLATED"sv);
    if (declaration.source == Web::Extensions::ContentScriptSource::Dynamic)
        serialized.set("source"sv, "dynamic"sv);

    JsonArray js;
    for (auto const& path : declaration.js) {
        JsonObject file;
        file.set("path"sv, path);
        file.set("source"sv, TRY(read_text_file_named_by_manifest(extension, path)));
        js.must_append(move(file));
    }
    serialized.set("js"sv, move(js));

    StringBuilder css;
    for (auto const& path : declaration.css) {
        css.append(TRY(read_text_file_named_by_manifest(extension, path)));
        css.append('\n');
    }
    serialized.set("css"sv, TRY(css.to_string()));
    return serialized;
}

bool is_valid_extension_version(StringView version)
{
    auto parts = version.split_view('.', SplitBehavior::KeepEmpty);
    if (parts.is_empty() || parts.size() > 4)
        return false;
    return all_of(parts, [](StringView part) {
        if (part.is_empty() || part.length() > 5 || !all_of(part, is_ascii_digit))
            return false;
        if (part.length() > 1 && part[0] == '0')
            return false;
        return part.to_number<u32>().value() <= 65535;
    });
}

ErrorOr<LoadedExtension> load_unpacked_extension(StringView directory_path, ExtensionLocation location, Optional<String> const& package_id)
{
    LoadedExtension extension;
    extension.directory = TRY(FileSystem::real_path(directory_path));
    extension.location = location;
    auto const& directory = extension.directory;

    auto manifest_source = TRY(read_text_file_named_by_manifest(extension, "manifest.json"sv));
    auto manifest_value = TRY(JsonParser::parse(strip_json_comments(manifest_source)));
    if (!manifest_value.is_object())
        return Error::from_string_literal("manifest.json is not a JSON object");
    auto const& manifest = manifest_value.as_object();

    auto manifest_version = manifest.get_integer<i64>("manifest_version"sv);
    if (!manifest_version.has_value() || (*manifest_version != 2 && *manifest_version != 3))
        return Error::from_string_literal("manifest.json has no supported manifest_version");

    // NB: The version decides which of two packages is the newer, which a version that is not one would leave to chance.
    auto version = manifest.get_string("version"sv);
    if (!version.has_value() || !is_valid_extension_version(*version)) {
        auto value = manifest.get("version"sv);
        dbgln("Extension in {}: invalid value for 'version': {}", directory, value.has_value() ? value->serialized() : "nothing"_string);
        return Error::from_string_literal("manifest.json has no valid version");
    }

    // NB: Like Chromium, an extension whose pages could run script from elsewhere, or inline script, does not load.
    auto content_security_policy = Web::Extensions::manifest_content_security_policy(manifest, extension.load_warnings);
    if (content_security_policy.is_error()) {
        dbgln("Extension in {}: {}", directory, content_security_policy.error());
        return Error::from_string_literal("manifest.json has a content_security_policy that lets the extension's pages run script from elsewhere, or inline script");
    }
    extension.content_security_policy = content_security_policy.release_value();
    // As in Chromium, a host permission that does not parse, or names a scheme it may not, such as another extension's
    // pages, is ignored with a warning.
    for (auto key : { "host_permissions"sv, "optional_host_permissions"sv, "permissions"sv, "optional_permissions"sv }) {
        for (auto const& pattern : strings_of(manifest, key)) {
            if (!key.contains("host"sv) && !Web::Extensions::looks_like_match_pattern(pattern))
                continue;
            if (Web::Extensions::MatchPattern::parse(pattern, Web::Extensions::MatchPatternKind::HostPermission).is_error())
                extension.load_warnings.append(MUST(String::formatted("Permission '{}' is unknown or URL pattern is malformed.", pattern)));
        }
    }
    for (auto const& warning : extension.load_warnings)
        warnln("Extension in {}: {}", directory, warning);

    extension.id = TRY(extension_id_for(manifest, directory, location, package_id));
    extension.name = manifest.get_string("name"sv).value_or(extension.id);
    extension.version = version.release_value();
    extension.manifest = manifest;

    if (auto content_scripts = manifest.get_array("content_scripts"sv); content_scripts.has_value()) {
        for (size_t i = 0; i < content_scripts->size(); ++i) {
            auto const& content_script_value = content_scripts->at(i);
            if (!content_script_value.is_object())
                continue;
            auto const& content_script = content_script_value.as_object();

            // As in Chromium, a content script whose pattern does not parse, or names a scheme content scripts may not
            // run in, such as another extension's pages, fails the load.
            auto matches = strings_of(content_script, "matches"sv);
            for (size_t j = 0; j < matches.size(); ++j) {
                if (Web::Extensions::MatchPattern::parse(matches[j], Web::Extensions::MatchPatternKind::ContentScript).is_error()) {
                    dbgln("Extension in {}: invalid value for 'content_scripts[{}].matches[{}]': {}", directory, i, j, matches[j]);
                    return Error::from_string_literal("manifest.json has a content script with an invalid matches pattern");
                }
            }
            // NB: A pattern that does not parse matches nothing, so an invalid exclusion would let the script run where
            //     the extension meant it not to. As in Chromium, the extension does not load instead.
            auto exclude_matches = strings_of(content_script, "exclude_matches"sv);
            for (size_t j = 0; j < exclude_matches.size(); ++j) {
                if (Web::Extensions::MatchPattern::parse(exclude_matches[j], Web::Extensions::MatchPatternKind::ContentScript).is_error()) {
                    dbgln("Extension in {}: invalid value for 'content_scripts[{}].exclude_matches[{}]': {}", directory, i, j, exclude_matches[j]);
                    return Error::from_string_literal("manifest.json has a content script with an invalid exclude_matches pattern");
                }
            }
            ContentScriptDeclaration declaration {
                .matches = strings_of(content_script, "matches"sv),
                .exclude_matches = strings_of(content_script, "exclude_matches"sv),
                .js = strings_of(content_script, "js"sv),
                .css = strings_of(content_script, "css"sv),
                .run_at = content_script.get_string("run_at"sv).value_or("document_idle"_string),
                .all_frames = content_script.get_bool("all_frames"sv).value_or(false),
                .match_about_blank = content_script.get_bool("match_about_blank"sv).value_or(false),
                .world = content_script.get_string("world"sv).value_or("ISOLATED"_string),
            };
            extension.content_scripts.must_append(TRY(content_script_for_web_content(extension, declaration)));
        }
    }

    return extension;
}

// https://developer.chrome.com/docs/extensions/reference/api/i18n#examples-getmessage
// "$1" to "$9" stand for the substitutions, "$name$" for a named placeholder, whose content may hold those, and "$$"
// for a dollar sign.
String format_extension_message(JsonObject const& message, ReadonlySpan<String> substitutions)
{
    auto text = message.get_string("message"sv).value_or({});
    auto placeholders = message.get_object("placeholders"sv);

    auto put_in_substitutions = [&](StringView source, StringBuilder& builder) {
        for (size_t i = 0; i < source.length(); ++i) {
            if (source[i] == '$' && i + 1 < source.length()) {
                if (source[i + 1] == '$') {
                    builder.append('$');
                    ++i;
                    continue;
                }
                if (source[i + 1] >= '1' && source[i + 1] <= '9') {
                    auto index = static_cast<size_t>(source[i + 1] - '1');
                    if (index < substitutions.size())
                        builder.append(substitutions[index]);
                    ++i;
                    continue;
                }
            }
            builder.append(source[i]);
        }
    };

    StringBuilder builder;
    auto source = text.bytes_as_string_view();
    for (size_t i = 0; i < source.length(); ++i) {
        if (source[i] != '$') {
            builder.append(source[i]);
            continue;
        }
        // A named placeholder, whose name is matched without regard to case.
        auto end = source.find('$', i + 1);
        if (end.has_value() && *end > i + 1 && placeholders.has_value()) {
            auto name = source.substring_view(i + 1, *end - i - 1);
            Optional<String> content;
            placeholders->for_each_member([&](String const& key, JsonValue const& value) {
                if (!content.has_value() && key.equals_ignoring_ascii_case(name) && value.is_object())
                    content = value.as_object().get_string("content"sv).value_or({});
            });
            if (content.has_value()) {
                put_in_substitutions(*content, builder);
                i = *end;
                continue;
            }
        }
        // Otherwise "$1" or "$$", or a dollar sign of its own.
        auto rest_end = min(source.length(), i + 2);
        put_in_substitutions(source.substring_view(i, rest_end - i), builder);
        i = rest_end - 1;
    }
    return MUST(builder.to_string());
}

static Optional<JsonObject> read_locale_messages(LoadedExtension const& extension, StringView locale)
{
    auto source = read_text_file_named_by_manifest(extension, ByteString::formatted("_locales/{}/messages.json", locale));
    if (source.is_error())
        return {};
    auto parsed = JsonParser::parse(strip_json_comments(source.value()));
    if (parsed.is_error() || !parsed.value().is_object())
        return {};
    return parsed.value().as_object();
}

static String localize_string(JsonObject const& messages, StringView text)
{
    if (!text.contains("__MSG_"sv))
        return MUST(String::from_utf8(text));
    StringBuilder builder;
    size_t i = 0;
    while (i < text.length()) {
        auto start = text.find("__MSG_"sv, i);
        if (!start.has_value()) {
            builder.append(text.substring_view(i));
            break;
        }
        builder.append(text.substring_view(i, *start - i));
        auto end = text.find("__"sv, *start + 6);
        if (!end.has_value()) {
            builder.append(text.substring_view(*start));
            break;
        }
        auto name = text.substring_view(*start + 6, *end - *start - 6).to_ascii_lowercase_string();
        if (auto message = messages.get_object(name); message.has_value())
            builder.append(format_extension_message(*message, {}));
        i = *end + 2;
    }
    return MUST(builder.to_string());
}

void localize_extension(LoadedExtension& extension, ReadonlySpan<String> languages)
{
    auto default_locale = extension.manifest.get_string("default_locale"sv);
    if (!default_locale.has_value())
        return;

    // Like Chromium, the messages of the user's language and region win over those of the language alone, which win
    // over the default locale's.
    Vector<String> locales;
    if (!languages.is_empty()) {
        auto language = MUST(languages[0].replace("-"sv, "_"sv, ReplaceMode::All));
        locales.append(language);
        if (auto underscore = language.find_byte_offset('_'); underscore.has_value())
            locales.append(MUST(language.substring_from_byte_offset(0, *underscore)));
    }

    JsonObject messages;
    auto add_messages_of = [&](StringView locale) {
        auto locale_messages = read_locale_messages(extension, locale);
        if (!locale_messages.has_value())
            return false;
        locale_messages->for_each_member([&](String const& name, JsonValue const& value) {
            if (value.is_object())
                messages.set(name.to_ascii_lowercase(), value);
        });
        return true;
    };
    add_messages_of(*default_locale);
    for (auto const& locale : locales.in_reverse()) {
        if (locale != *default_locale)
            add_messages_of(locale);
    }
    extension.ui_locale = locales.is_empty() ? *default_locale : locales[0];
    extension.messages_json = messages.serialized();

    auto localize = [&](JsonObject& object, StringView key) {
        if (auto text = object.get_string(key); text.has_value())
            object.set(key, localize_string(messages, *text));
    };
    localize(extension.manifest, "name"sv);
    localize(extension.manifest, "short_name"sv);
    localize(extension.manifest, "description"sv);
    for (auto action_key : { "action"sv, "browser_action"sv, "page_action"sv }) {
        if (auto action = extension.manifest.get_object(action_key); action.has_value()) {
            auto localized = *action;
            localize(localized, "default_title"sv);
            extension.manifest.set(action_key, move(localized));
        }
    }
    if (auto commands = extension.manifest.get_object("commands"sv); commands.has_value()) {
        JsonObject localized_commands;
        commands->for_each_member([&](String const& name, JsonValue const& value) {
            if (!value.is_object()) {
                localized_commands.set(name, value);
                return;
            }
            auto command = value.as_object();
            localize(command, "description"sv);
            localized_commands.set(name, move(command));
        });
        extension.manifest.set("commands"sv, move(localized_commands));
    }
    extension.name = extension.manifest.get_string("name"sv).value_or(extension.id);
}

Optional<String> best_icon_path(JsonObject const& icons, int size)
{
    // The smallest icon at least as large as asked for, or else the largest there is.
    Optional<String> best_path;
    int best_size = 0;
    icons.for_each_member([&](String const& key, JsonValue const& value) {
        auto icon_size = key.to_number<int>();
        if (!icon_size.has_value() || *icon_size <= 0 || !value.is_string())
            return;
        bool is_better = !best_path.has_value()
            || (best_size < size && *icon_size > best_size)
            || (*icon_size >= size && *icon_size < best_size);
        if (is_better) {
            best_path = value.as_string();
            best_size = *icon_size;
        }
    });
    return best_path;
}

Optional<JsonObject const&> action_of(LoadedExtension const& extension)
{
    if (auto action = extension.manifest.get_object("action"sv); action.has_value())
        return action;
    return extension.manifest.get_object("browser_action"sv);
}

static Optional<String> action_default_icon_path(LoadedExtension const& extension, int size)
{
    auto action = action_of(extension);
    if (!action.has_value())
        return {};
    if (auto icon = action->get_string("default_icon"sv); icon.has_value())
        return icon.copy();
    if (auto icons = action->get_object("default_icon"sv); icons.has_value())
        return best_icon_path(*icons, size);
    return {};
}

// https://developer.chrome.com/docs/extensions/reference/manifest/icons
Optional<String> icon_path(LoadedExtension const& extension, int size)
{
    if (auto icons = extension.manifest.get_object("icons"sv); icons.has_value()) {
        if (auto path = best_icon_path(*icons, size); path.has_value())
            return path;
    }
    // Without icons of its own, an extension is shown with its toolbar button's.
    return action_default_icon_path(extension, size);
}

Optional<String> action_icon_path(LoadedExtension const& extension, int size)
{
    if (auto path = action_default_icon_path(extension, size); path.has_value())
        return path;
    if (auto icons = extension.manifest.get_object("icons"sv); icons.has_value())
        return best_icon_path(*icons, size);
    return {};
}

// https://developer.chrome.com/docs/extensions/develop/ui/options-page
Optional<String> options_page_path(LoadedExtension const& extension)
{
    if (auto options_ui = extension.manifest.get_object("options_ui"sv); options_ui.has_value()) {
        if (auto page = options_ui->get_string("page"sv); page.has_value())
            return page.copy();
    }
    return extension.manifest.get_string("options_page"sv).copy();
}

Optional<String> background_page_path(LoadedExtension const& extension)
{
    auto background = extension.manifest.get_object("background"sv);
    if (!background.has_value())
        return {};
    if (auto page = background->get_string("page"sv); page.has_value())
        return *page;
    if (background->has("service_worker"sv) || background->has("scripts"sv))
        return String::from_utf8_without_validation(generated_background_page_path.bytes());
    return {};
}

static String escape_html_attribute(StringView value)
{
    StringBuilder builder;
    for (auto c : value) {
        if (c == '"')
            builder.append("&quot;"sv);
        else if (c == '&')
            builder.append("&amp;"sv);
        else if (c == '<')
            builder.append("&lt;"sv);
        else
            builder.append(c);
    }
    return MUST(builder.to_string());
}

// Like Firefox, this runs a Manifest V3 service worker as the scripts of a background page rather than as a service
// worker. An extension's background code mostly uses the extension APIs, which both offer alike.
static String generated_background_page(LoadedExtension const& extension)
{
    StringBuilder builder;
    builder.append("<!DOCTYPE html>\n<meta charset=\"utf-8\">\n"sv);

    auto background = extension.manifest.get_object("background"sv);
    if (background.has_value()) {
        auto is_module = background->get_string("type"sv).value_or({}) == "module"sv;
        auto append_script = [&](StringView path) {
            builder.appendff("<script{} src=\"/{}\"></script>\n", is_module ? " type=\"module\""sv : ""sv, escape_html_attribute(path.trim("/"sv, TrimMode::Left)));
        };

        if (auto service_worker = background->get_string("service_worker"sv); service_worker.has_value()) {
            append_script(*service_worker);
        } else {
            for (auto const& script : strings_of(*background, "scripts"sv))
                append_script(script);
        }
    }

    return MUST(builder.to_string());
}

ErrorOr<IPC::File> file_with_contents(ReadonlyBytes contents)
{
    // Contents larger than the buffer of a pipe go to a file that nothing else can open, so that writing them doesn't
    // wait for a reader.
    static constexpr size_t smallest_pipe_buffer_size = 16 * KiB;
    if (contents.size() > smallest_pipe_buffer_size) {
        auto pattern = ByteString::formatted("{}/ladybird-extension-XXXXXX", Core::StandardPaths::tempfile_directory());
        Vector<char> path;
        path.append(pattern.characters(), pattern.length());
        path.append('\0');
        auto fd = TRY(Core::System::mkstemp(path.span()));
        (void)Core::System::unlink(StringView { path.data(), pattern.length() });
        auto file = TRY(Core::File::adopt_fd(fd, Core::File::OpenMode::ReadWrite, Core::File::ShouldCloseFileDescriptor::No));
        auto write_and_rewind = [&]() -> ErrorOr<void> {
            TRY(file->write_until_depleted(contents));
            TRY(file->seek(0, SeekMode::SetPosition));
            return {};
        };
        if (auto result = write_and_rewind(); result.is_error()) {
            (void)Core::System::close(fd);
            return result.release_error();
        }
        return IPC::File::adopt_fd(fd);
    }

    // Otherwise a pipe holds the contents, so that nothing has to be written to disk.
    auto fds = TRY(Core::System::pipe2(O_CLOEXEC));
    auto write_end = TRY(Core::File::adopt_fd(fds[1], Core::File::OpenMode::Write));
    if (auto result = write_end->write_until_depleted(contents); result.is_error()) {
        (void)Core::System::close(fds[0]);
        return result.release_error();
    }
    return IPC::File::adopt_fd(fds[0]);
}

bool manifest_keeps_out_of_private_browsing(LoadedExtension const& extension)
{
    return extension.manifest.get_string("incognito"sv) == "not_allowed"sv;
}

bool extension_has_permission(LoadedExtension const& extension, StringView permission)
{
    return strings_of(extension.manifest, "permissions"sv).contains_slow(permission) || extension.granted_permissions.contains_slow(permission);
}

static ExtensionPermissions permissions_in(LoadedExtension const& extension, StringView permissions_key, StringView host_permissions_key)
{
    ExtensionPermissions result;
    for (auto& permission : strings_of(extension.manifest, permissions_key))
        (Web::Extensions::looks_like_match_pattern(permission) ? result.origins : result.permissions).append(move(permission));
    result.origins.extend(strings_of(extension.manifest, host_permissions_key));
    return result;
}

bool match_pattern_covers(StringView held, StringView wanted)
{
    auto held_pattern = Web::Extensions::MatchPattern::parse(held, Web::Extensions::MatchPatternKind::HostPermission);
    auto wanted_pattern = Web::Extensions::MatchPattern::parse(wanted, Web::Extensions::MatchPatternKind::HostPermission);
    return !held_pattern.is_error() && !wanted_pattern.is_error() && held_pattern.value().covers(wanted_pattern.value());
}

ExtensionPermissions required_permissions_of(LoadedExtension const& extension)
{
    return permissions_in(extension, "permissions"sv, "host_permissions"sv);
}

ExtensionPermissions optional_permissions_of(LoadedExtension const& extension)
{
    return permissions_in(extension, "optional_permissions"sv, "optional_host_permissions"sv);
}

// What the user is told an extension asks for, much as Chromium words its warnings.
// https://developer.chrome.com/docs/extensions/reference/permissions-list
Optional<String> describe_extension_permission(StringView permission)
{
    if (permission == "bookmarks"sv)
        return "Read and change your bookmarks"_string;
    if (permission == "clipboardRead"sv)
        return "Read data you copy and paste"_string;
    if (permission == "clipboardWrite"sv)
        return "Modify data you copy and paste"_string;
    if (permission == "contentSettings"sv)
        return "Change your settings that control websites' access to features such as cookies, JavaScript, geolocation, microphone and camera"_string;
    if (permission == "debugger"sv)
        return "Access the page debugger backend"_string;
    if (permission == "declarativeNetRequest"sv)
        return "Block content on any page"_string;
    if (permission == "declarativeNetRequestWithHostAccess"sv)
        return "Block content on the pages it may access"_string;
    if (permission == "desktopCapture"sv)
        return "Capture content of your screen"_string;
    if (permission == "downloads"sv)
        return "Manage your downloads"_string;
    if (permission == "geolocation"sv)
        return "Detect your physical location"_string;
    if (permission == "history"sv)
        return "Read and change your browsing history"_string;
    if (permission == "management"sv)
        return "Manage your apps, extensions, and themes"_string;
    if (permission == "nativeMessaging"sv)
        return "Communicate with cooperating native applications"_string;
    if (permission == "notifications"sv)
        return "Display notifications"_string;
    if (permission.is_one_of("pageCapture"sv, "proxy"sv, "tabCapture"sv, "webAuthenticationProxy"sv))
        return "Read and change all your data on all websites"_string;
    if (permission == "privacy"sv)
        return "Change your privacy-related settings"_string;
    if (permission == "readingList"sv)
        return "Read and change entries in the reading list"_string;
    if (permission == "sessions"sv)
        return "Read your recently closed tabs"_string;
    if (permission == "system.storage"sv)
        return "Identify and eject storage devices"_string;
    if (permission == "tabGroups"sv)
        return "View and manage your tab groups"_string;
    if (permission == "tabs"sv || permission == "webNavigation"sv)
        return "Read your browsing history"_string;
    if (permission == "topSites"sv)
        return "Read a list of your most frequently visited websites"_string;
    if (permission == "ttsEngine"sv)
        return "Read all text spoken using synthesized speech"_string;
    return {};
}

static constexpr StringView all_websites_description = "Read and change all your data on all websites"sv;

// Like Chromium, which words a host permission by the hosts it reaches, whatever its path.
String describe_extension_origin(Web::Extensions::MatchPattern const& pattern)
{
    auto const& schemes = pattern.schemes();
    if (pattern.is_all_urls() || pattern.matches_all_hosts())
        return MUST(String::from_utf8(all_websites_description));
    if (all_of(schemes, [](auto const& scheme) { return scheme == "file"sv; }))
        return "Read and change files on your computer"_string;
    // NB: A pattern for any host of any scheme reaches every site of it, which the user is told as all websites.
    if (!pattern.host().has_value())
        return MUST(String::from_utf8(all_websites_description));

    auto host = extension_display_text(*pattern.host(), maximum_extension_title_length);
    if (pattern.matches_subdomains())
        return MUST(String::formatted("Read and change your data on all {} sites", host));
    if (pattern.port().has_value())
        return MUST(String::formatted("Read and change your data on {}:{}", host, *pattern.port()));
    return MUST(String::formatted("Read and change your data on {}", host));
}

String describe_extension_origin(StringView origin)
{
    auto pattern = Web::Extensions::MatchPattern::parse(origin, Web::Extensions::MatchPatternKind::HostPermission);
    if (!pattern.is_error())
        return describe_extension_origin(pattern.value());
    // NB: Only a grant recorded before patterns were checked can be one that does not parse, which matches nothing.
    return MUST(String::formatted("Read and change your data on sites that match {}", extension_display_text(origin, maximum_extension_title_length)));
}

Vector<String> describe_extension_permissions(ExtensionPermissions const& permissions)
{
    Vector<String> descriptions;
    auto describe = [&](String description) {
        if (!descriptions.contains_slow(description))
            descriptions.append(move(description));
    };
    // NB: Like Chromium, access to all websites says all there is to say of the hosts.
    auto origins = Web::Extensions::MatchPatternSet::parse_valid(permissions.origins, Web::Extensions::MatchPatternKind::HostPermission);
    if (any_of(origins.patterns(), [](auto const& pattern) { return describe_extension_origin(pattern) == all_websites_description; })) {
        describe(MUST(String::from_utf8(all_websites_description)));
    } else {
        for (auto const& origin : permissions.origins)
            describe(describe_extension_origin(origin));
    }
    // NB: Like Chromium, the user is told only of the permissions it warns of.
    for (auto const& permission : permissions.permissions) {
        if (auto description = describe_extension_permission(permission); description.has_value())
            describe(description.release_value());
    }
    return descriptions;
}

static bool is_shown_as_space(u32 code_point)
{
    // NB: Line and paragraph separators and the other ASCII whitespace would break the line the text is shown on.
    return code_point == '\t' || code_point == '\n' || code_point == '\v' || code_point == '\f' || code_point == '\r'
        || code_point == 0x2028 || code_point == 0x2029 || Unicode::code_point_has_space_separator_general_category(code_point);
}

static bool is_left_out_of_display_text(u32 code_point)
{
    if (Unicode::code_point_has_control_general_category(code_point))
        return true;

    // The embeddings, overrides and isolates of the bidirectional algorithm, which would turn the text around them.
    if ((code_point >= 0x202A && code_point <= 0x202E) || (code_point >= 0x2066 && code_point <= 0x2069))
        return true;

    // Other invisible formatting characters, but the joiners that emoji and some scripts need, and the marks that set
    // the direction of right-to-left text only where they are.
    static auto format = Unicode::general_category_from_string("Cf"sv);
    if (format.has_value() && Unicode::code_point_has_general_category(code_point, *format))
        return !(code_point == 0x200C || code_point == 0x200D || code_point == 0x200E || code_point == 0x200F);

    return false;
}

String extension_display_text(StringView text, size_t maximum_length, StringView fallback)
{
    StringBuilder builder;
    bool space_before_next = false;
    for (auto code_point : Utf8View { text }) {
        if (is_shown_as_space(code_point)) {
            space_before_next = !builder.is_empty();
            continue;
        }
        if (is_left_out_of_display_text(code_point))
            continue;
        if (space_before_next)
            builder.append(' ');
        space_before_next = false;
        builder.append_code_point(code_point);
    }
    if (builder.is_empty())
        return fallback.is_empty() ? String {} : extension_display_text(fallback, maximum_length);

    auto cleaned = builder.to_string_without_validation();
    size_t graphemes = 0;
    size_t end_of_last_kept = 0;
    bool is_cut_short = false;
    Unicode::Segmenter::create(Unicode::SegmenterGranularity::Grapheme)->for_each_boundary(cleaned, [&](size_t boundary) {
        if (boundary == 0)
            return IterationDecision::Continue;
        if (++graphemes > maximum_length) {
            is_cut_short = true;
            return IterationDecision::Break;
        }
        end_of_last_kept = boundary;
        return IterationDecision::Continue;
    });
    if (!is_cut_short)
        return cleaned;
    return MUST(String::formatted("{}…", cleaned.bytes_as_string_view().substring_view(0, end_of_last_kept).trim_whitespace(TrimMode::Right)));
}

Web::Extensions::ExtensionAccess extension_access_of(LoadedExtension const& extension)
{
    return Web::Extensions::ExtensionAccess::from(extension.id, extension.manifest, extension.granted_origins, extension.file_access);
}

bool extension_has_host_access(LoadedExtension const& extension, URL::URL const& url, HostAccess access)
{
    if (extension_access_of(extension).has_host_access(url))
        return true;

    if (access == HostAccess::IncludingContentScripts && (url.scheme() != "file"sv || extension.file_access)) {
        for (auto const& content_script : extension.content_scripts.values()) {
            if (content_script.is_object() && Web::Extensions::MatchPatternSet::parse_valid(strings_of(content_script.as_object(), "matches"sv), Web::Extensions::MatchPatternKind::ContentScript).matches(url))
                return true;
        }
    }
    return false;
}

bool extension_may_see_tab_with_url(LoadedExtension const& extension, URL::URL const& url)
{
    // NB: An extension sees the tabs that show its own pages, to which it has no host access.
    if (url.scheme() == "chrome-extension"sv && url.serialized_host() == extension.id.bytes_as_string_view())
        return true;
    return extension_has_permission(extension, "tabs"sv) || extension_has_host_access(extension, url, HostAccess::IncludingContentScripts);
}

bool is_web_accessible(LoadedExtension const& extension, Web::Extensions::ResourcePath const& path, Optional<URL::Origin> const& requesting_origin)
{
    return Web::Extensions::is_web_accessible_resource(extension.manifest, path, requesting_origin);
}

Vector<String> content_security_policies_for(LoadedExtension const& extension, Web::Extensions::ResourcePath const& path)
{
    auto const& policy = extension.content_security_policy;
    if (is_sandboxed_page(extension, path)) {
        auto sandbox = policy.sandbox.value_or(MUST(String::from_utf8(Web::Extensions::default_sandboxed_page_content_security_policy)));
        return { move(sandbox), MUST(String::from_utf8(Web::Extensions::sandboxed_page_content_security_policy_floor)) };
    }
    auto is_manifest_v2 = extension.manifest.get_integer<i64>("manifest_version"sv) == 2;
    auto floor = is_manifest_v2 ? Web::Extensions::manifest_v2_content_security_policy_floor : Web::Extensions::manifest_v3_content_security_policy_floor;
    auto extension_pages = policy.extension_pages;
    if (extension_pages.is_empty())
        extension_pages = MUST(String::from_utf8(is_manifest_v2 ? Web::Extensions::default_manifest_v2_content_security_policy : Web::Extensions::default_manifest_v3_content_security_policy));
    return { move(extension_pages), MUST(String::from_utf8(floor)) };
}

bool is_sandboxed_page(LoadedExtension const& extension, Web::Extensions::ResourcePath const& path)
{
    auto sandbox = extension.manifest.get_object("sandbox"sv);
    if (!sandbox.has_value())
        return false;
    auto pages = sandbox->get_array("pages"sv);
    if (!pages.has_value())
        return false;
    // NB: Like Chromium, the paths may be globs.
    return any_of(pages->values(), [&](auto const& page) {
        return page.is_string() && path.string().matches(page.as_string().bytes_as_string_view().trim("/"sv, TrimMode::Left), CaseSensitivity::CaseSensitive);
    });
}

ErrorOr<IPC::File> open_extension_resource(LoadedExtension const& extension, Web::Extensions::ResourcePath const& path, ExtensionFileRequester requester, Optional<URL::Origin> const& requesting_origin)
{
    if (requester == ExtensionFileRequester::ExtensionPage) {
        if (path.string() == generated_background_page_path) {
            auto page = generated_background_page(extension);
            return file_with_contents(page.bytes());
        }
        return open_resource_in(extension, path, [](auto const&) { return true; });
    }

    // NB: Every refusal is the same one, so that a page cannot tell which files the extension has.
    if (!is_web_accessible(extension, path, requesting_origin) || path.string() == generated_background_page_path)
        return Error::from_errno(EACCES);
    auto file = open_resource_in(extension, path, [&](auto const& path_on_disk) {
        return is_web_accessible(extension, path_on_disk, requesting_origin);
    });
    if (file.is_error())
        return Error::from_errno(EACCES);
    return file.release_value();
}

String serialize_extensions_for_web_content(Vector<LoadedExtension> const& extensions, Function<bool(LoadedExtension const&)> const& include)
{
    JsonArray array;
    for (auto const& extension : extensions) {
        if (include && !include(extension))
            continue;
        JsonObject object;
        object.set("id"sv, extension.id);
        object.set("manifest"sv, extension.manifest.serialized());
        // The scripts it registered with chrome.scripting come after those of its manifest.
        auto content_scripts = extension.content_scripts;
        for (auto const& registered : extension.registered_content_scripts.values()) {
            if (auto script = registered.as_object().get_object("script"sv); script.has_value())
                content_scripts.must_append(*script);
        }
        object.set("content_scripts"sv, move(content_scripts));
        object.set("granted_origins"sv, strings_as_json(extension.granted_origins));
        object.set("file_access"sv, extension.file_access);
        object.set("messages"sv, extension.messages_json);
        object.set("ui_locale"sv, extension.ui_locale);
        array.must_append(move(object));
    }
    return array.serialized();
}

ShortcutPlatform current_shortcut_platform()
{
#if defined(AK_OS_MACOS)
    return ShortcutPlatform::MacOS;
#elif defined(AK_OS_WINDOWS)
    return ShortcutPlatform::Windows;
#else
    return ShortcutPlatform::Linux;
#endif
}

using Web::UIEvents::KeyCode;
using Web::UIEvents::KeyModifier;

static constexpr auto shortcut_modifiers = KeyModifier::Mod_Ctrl | KeyModifier::Mod_Alt | KeyModifier::Mod_Shift | KeyModifier::Mod_Super;

// The keys other than letters and digits that a shortcut may use, with the names manifests give them.
// https://developer.chrome.com/docs/extensions/reference/api/commands#supported_keys
struct ShortcutKeyName {
    KeyCode key;
    StringView name;
    // What macOS shows for the key, if not its name.
    StringView macos_symbol;
};
static constexpr ShortcutKeyName shortcut_key_names[] = {
    { KeyCode::Key_Comma, "Comma"sv, ","sv },
    { KeyCode::Key_Period, "Period"sv, "."sv },
    { KeyCode::Key_Home, "Home"sv, "↖"sv },
    { KeyCode::Key_End, "End"sv, "↘"sv },
    { KeyCode::Key_PageUp, "PageUp"sv, "⇞"sv },
    { KeyCode::Key_PageDown, "PageDown"sv, "⇟"sv },
    { KeyCode::Key_Space, "Space"sv, {} },
    { KeyCode::Key_Insert, "Insert"sv, {} },
    { KeyCode::Key_Delete, "Delete"sv, "⌦"sv },
    { KeyCode::Key_Up, "Up"sv, "↑"sv },
    { KeyCode::Key_Down, "Down"sv, "↓"sv },
    { KeyCode::Key_Left, "Left"sv, "←"sv },
    { KeyCode::Key_Right, "Right"sv, "→"sv },
};

static bool is_letter_or_digit_key(KeyCode key)
{
    return (key >= KeyCode::Key_A && key <= KeyCode::Key_Z) || (key >= KeyCode::Key_0 && key <= KeyCode::Key_9);
}

static Optional<KeyCode> shortcut_key_named(StringView name)
{
    if (name.length() == 1) {
        auto character = to_ascii_uppercase(name[0]);
        if (is_ascii_upper_alpha(character) || is_ascii_digit(character))
            return Web::UIEvents::code_point_to_key_code(character);
        return {};
    }
    for (auto const& key_name : shortcut_key_names) {
        if (key_name.name.equals_ignoring_ascii_case(name))
            return key_name.key;
    }
    return {};
}

static String shortcut_key_name(KeyCode key, ShortcutPlatform platform)
{
    if (is_letter_or_digit_key(key))
        return String::from_code_point(static_cast<u32>(key));
    for (auto const& key_name : shortcut_key_names) {
        if (key_name.key != key)
            continue;
        if (platform == ShortcutPlatform::MacOS && !key_name.macos_symbol.is_empty())
            return MUST(String::from_utf8(key_name.macos_symbol));
        return MUST(String::from_utf8(key_name.name));
    }
    return {};
}

bool is_valid_extension_shortcut(ExtensionShortcut shortcut, ShortcutPlatform platform)
{
    if (!is_letter_or_digit_key(shortcut.key) && !any_of(ReadonlySpan<ShortcutKeyName> { shortcut_key_names }, [&](auto const& name) { return name.key == shortcut.key; }))
        return false;
    auto modifiers = shortcut.modifiers;
    if ((modifiers & ~shortcut_modifiers) != 0)
        return false;
    if ((modifiers & (KeyModifier::Mod_Ctrl | KeyModifier::Mod_Alt | KeyModifier::Mod_Super)) == 0)
        return false;
    if (platform != ShortcutPlatform::MacOS) {
        // Only macOS has a Command key, and elsewhere Ctrl+Alt is AltGr, which types characters.
        if ((modifiers & KeyModifier::Mod_Super) != 0)
            return false;
        if ((modifiers & KeyModifier::Mod_Ctrl) != 0 && (modifiers & KeyModifier::Mod_Alt) != 0)
            return false;
    }
    return true;
}

enum class ShortcutSyntax : u8 {
    Manifest,
    Stored,
};

static Optional<ExtensionShortcut> parse_shortcut(StringView text, ShortcutPlatform platform, ShortcutSyntax syntax)
{
    ExtensionShortcut shortcut;
    for (auto token : text.split_view('+', SplitBehavior::KeepEmpty)) {
        token = token.trim_whitespace();
        Optional<KeyModifier> modifier;
        if (token.equals_ignoring_ascii_case("Ctrl"sv))
            modifier = syntax == ShortcutSyntax::Manifest && platform == ShortcutPlatform::MacOS ? KeyModifier::Mod_Super : KeyModifier::Mod_Ctrl;
        else if (token.equals_ignoring_ascii_case("Command"sv) && platform == ShortcutPlatform::MacOS)
            modifier = KeyModifier::Mod_Super;
        else if (token.equals_ignoring_ascii_case("MacCtrl"sv) && syntax == ShortcutSyntax::Manifest && platform == ShortcutPlatform::MacOS)
            modifier = KeyModifier::Mod_Ctrl;
        else if (token.equals_ignoring_ascii_case("Alt"sv))
            modifier = KeyModifier::Mod_Alt;
        else if (token.equals_ignoring_ascii_case("Shift"sv))
            modifier = KeyModifier::Mod_Shift;

        if (modifier.has_value()) {
            if ((shortcut.modifiers & *modifier) != 0)
                return {};
            shortcut.modifiers |= *modifier;
            continue;
        }

        auto key = shortcut_key_named(token);
        if (!key.has_value() || shortcut.key != KeyCode::Key_Invalid)
            return {};
        shortcut.key = *key;
    }
    if (!is_valid_extension_shortcut(shortcut, platform))
        return {};
    return shortcut;
}

Optional<ExtensionShortcut> parse_manifest_shortcut(StringView text, ShortcutPlatform platform)
{
    return parse_shortcut(text, platform, ShortcutSyntax::Manifest);
}

Optional<ExtensionShortcut> parse_stored_shortcut(StringView text, ShortcutPlatform platform)
{
    return parse_shortcut(text, platform, ShortcutSyntax::Stored);
}

String stored_shortcut_text(ExtensionShortcut shortcut)
{
    StringBuilder builder;
    auto add = [&](KeyModifier modifier, StringView name) {
        if ((shortcut.modifiers & modifier) != 0)
            builder.appendff("{}+", name);
    };
    add(KeyModifier::Mod_Ctrl, "Ctrl"sv);
    add(KeyModifier::Mod_Alt, "Alt"sv);
    add(KeyModifier::Mod_Shift, "Shift"sv);
    add(KeyModifier::Mod_Super, "Command"sv);
    builder.append(shortcut_key_name(shortcut.key, ShortcutPlatform::Linux));
    return builder.to_string_without_validation();
}

String display_shortcut_text(ExtensionShortcut shortcut, ShortcutPlatform platform)
{
    StringBuilder builder;
    if (platform == ShortcutPlatform::MacOS) {
        // In the order macOS shows modifiers in, with no separators.
        if ((shortcut.modifiers & KeyModifier::Mod_Ctrl) != 0)
            builder.append("⌃"sv);
        if ((shortcut.modifiers & KeyModifier::Mod_Alt) != 0)
            builder.append("⌥"sv);
        if ((shortcut.modifiers & KeyModifier::Mod_Shift) != 0)
            builder.append("⇧"sv);
        if ((shortcut.modifiers & KeyModifier::Mod_Super) != 0)
            builder.append("⌘"sv);
    } else {
        if ((shortcut.modifiers & KeyModifier::Mod_Ctrl) != 0)
            builder.append("Ctrl+"sv);
        if ((shortcut.modifiers & KeyModifier::Mod_Alt) != 0)
            builder.append("Alt+"sv);
        if ((shortcut.modifiers & KeyModifier::Mod_Shift) != 0)
            builder.append("Shift+"sv);
    }
    builder.append(shortcut_key_name(shortcut.key, platform));
    return builder.to_string_without_validation();
}

bool is_execute_action_command(StringView name)
{
    return name.is_one_of("_execute_action"sv, "_execute_browser_action"sv, "_execute_page_action"sv);
}

// https://developer.chrome.com/docs/extensions/reference/api/commands#manifest
static Optional<StringView> suggested_key_text(JsonValue const& suggested_key, ShortcutPlatform platform)
{
    if (suggested_key.is_string())
        return suggested_key.as_string().bytes_as_string_view();
    if (!suggested_key.is_object())
        return {};
    auto const& keys = suggested_key.as_object();
    auto platform_key = [&] {
        switch (platform) {
        case ShortcutPlatform::MacOS:
            return "mac"sv;
        case ShortcutPlatform::Windows:
            return "windows"sv;
        case ShortcutPlatform::Linux:
            return "linux"sv;
        }
        VERIFY_NOT_REACHED();
    }();
    if (auto text = keys.get_string(platform_key); text.has_value())
        return text->bytes_as_string_view();
    if (auto text = keys.get_string("default"sv); text.has_value())
        return text->bytes_as_string_view();
    return {};
}

Vector<ExtensionCommand> commands_of(LoadedExtension const& extension, ShortcutPlatform platform)
{
    static constexpr size_t maximum_suggested_shortcuts = 4;

    Vector<ExtensionCommand> commands;
    size_t suggested_shortcuts = 0;
    if (auto declared = extension.manifest.get_object("commands"sv); declared.has_value()) {
        declared->for_each_member([&](String const& name, JsonValue const& value) {
            ExtensionCommand command { .name = name, .description = {}, .suggested_shortcut = {} };
            if (value.is_object()) {
                command.description = value.as_object().get_string("description"sv).value_or({});
                if (auto suggested_key = value.as_object().get("suggested_key"sv); suggested_key.has_value()) {
                    auto text = suggested_key_text(*suggested_key, platform);
                    auto shortcut = text.has_value() ? parse_manifest_shortcut(*text, platform) : Optional<ExtensionShortcut> {};
                    if (text.has_value() && !shortcut.has_value())
                        dbgln("Extension {}: ignoring the shortcut \"{}\" of its command {}", extension.id, *text, name);
                    if (shortcut.has_value() && suggested_shortcuts++ < maximum_suggested_shortcuts)
                        command.suggested_shortcut = shortcut;
                }
            }
            commands.append(move(command));
        });
    }

    // The command that clicks the toolbar button, whether the manifest names it or not.
    if (action_of(extension).has_value() && !any_of(commands, [](auto const& command) { return is_execute_action_command(command.name); })) {
        auto name = extension.manifest.get_integer<i64>("manifest_version"sv).value_or(2) >= 3 ? "_execute_action"_string : "_execute_browser_action"_string;
        commands.append({ .name = move(name), .description = {}, .suggested_shortcut = {} });
    }
    return commands;
}

Vector<AssignedExtensionShortcut> assign_extension_shortcuts(ReadonlySpan<LoadedExtension> extensions, ExtensionShortcutChoices const& choices, ShortcutPlatform platform)
{
    Vector<AssignedExtensionShortcut> assigned;
    auto is_taken = [&](ExtensionShortcut shortcut) {
        return any_of(assigned, [&](auto const& other) { return other.shortcut == shortcut; });
    };

    Vector<Vector<ExtensionCommand>> commands;
    for (auto const& extension : extensions)
        commands.append(commands_of(extension, platform));

    // What the user chose comes first, then what the manifests suggest for the commands the user left alone.
    for (size_t i = 0; i < extensions.size(); ++i) {
        auto chosen = choices.get(extensions[i].id);
        if (!chosen.has_value())
            continue;
        for (auto const& command : commands[i]) {
            auto text = chosen->get(command.name);
            if (!text.has_value() || text->is_empty())
                continue;
            if (auto shortcut = parse_stored_shortcut(*text, platform); shortcut.has_value() && !is_taken(*shortcut))
                assigned.append({ extensions[i].id, command.name, *shortcut });
        }
    }
    for (size_t i = 0; i < extensions.size(); ++i) {
        auto chosen = choices.get(extensions[i].id);
        for (auto const& command : commands[i]) {
            if (chosen.has_value() && chosen->contains(command.name))
                continue;
            if (command.suggested_shortcut.has_value() && !is_taken(*command.suggested_shortcut))
                assigned.append({ extensions[i].id, command.name, *command.suggested_shortcut });
        }
    }
    return assigned;
}

// https://developer.chrome.com/docs/extensions/reference/api/tabs#event-onMoved
Vector<TabMove> tab_moves_between(ReadonlySpan<u64> before, ReadonlySpan<u64> after, HashTable<u64> const& requested_moves)
{
    VERIFY(before.size() == after.size());
    Vector<u64> order { before };

    // The tabs that stayed put are the most that kept their order. The tabs an extension just asked to move are
    // taken to have moved, which also settles which of two neighbours moved when they swap places.
    Vector<u64> candidates;
    Vector<size_t> old_indices;
    for (auto view_id : after) {
        if (!requested_moves.contains(view_id)) {
            candidates.append(view_id);
            old_indices.append(order.find_first_index(view_id).value());
        }
    }
    // The longest run of candidates whose old places increase, by dynamic programming (there are only so many tabs).
    Vector<size_t> run_length;
    Vector<Optional<size_t>> previous_in_run;
    Optional<size_t> run_end;
    for (size_t i = 0; i < candidates.size(); ++i) {
        run_length.append(1);
        previous_in_run.append({});
        for (size_t j = 0; j < i; ++j) {
            if (old_indices[j] < old_indices[i] && run_length[j] + 1 > run_length[i]) {
                run_length[i] = run_length[j] + 1;
                previous_in_run[i] = j;
            }
        }
        if (!run_end.has_value() || run_length[i] > run_length[*run_end])
            run_end = i;
    }
    HashTable<u64> stayed;
    for (auto i = run_end; i.has_value(); i = previous_in_run[*i])
        stayed.set(candidates[*i]);

    // Each moved tab, from the first place on, goes right after the tab before it in the new order, as Chromium tells
    // of the moves of tabs.move with several tabs.
    Vector<TabMove> moves;
    for (size_t to_index = 0; to_index < after.size(); ++to_index) {
        auto view_id = after[to_index];
        if (stayed.contains(view_id))
            continue;
        auto from_index = order.find_first_index(view_id).value();
        order.remove(from_index);
        auto new_index = to_index == 0 ? 0 : order.find_first_index(after[to_index - 1]).value() + 1;
        order.insert(new_index, view_id);
        if (from_index != new_index)
            moves.append({ view_id, from_index, new_index });
    }
    return moves;
}

}
