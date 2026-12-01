/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AnyOf.h>
#include <AK/CharacterTypes.h>
#include <AK/JsonObject.h>
#include <AK/LexicalPath.h>
#include <AK/QuickSort.h>
#include <AK/Random.h>
#include <AK/ScopeGuard.h>
#include <LibCore/Directory.h>
#include <LibCore/EventLoop.h>
#include <LibCore/File.h>
#include <LibCore/Timer.h>
#include <LibFileSystem/FileSystem.h>
#include <LibHTTP/HeaderList.h>
#include <LibRequests/NetworkError.h>
#include <LibRequests/Request.h>
#include <LibRequests/RequestClient.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Loader/UserAgent.h>
#include <LibWebView/Application.h>
#include <LibWebView/ExtensionHost.h>
#include <LibWebView/ExtensionPackage.h>
#include <LibWebView/ExtensionUpdater.h>
#include <LibWebView/Settings.h>
#include <LibWebView/Utilities.h>
#include <LibWebView/WebUI/ExtensionsUI.h>
#include <LibXML/Parser/Parser.h>

namespace WebView {

// The Chromium version the Web Store is told of, which it compares with the minimum_chrome_version of extensions.
// NB: The Web Store refuses to say anything of an extension to a browser that names no version.
static constexpr auto web_store_chromium_version = "140.0.0.0"sv;

// Like Chromium, which checks every five hours, and first a little while after it starts.
static constexpr auto automatic_check_interval = AK::Duration::from_seconds(5 * 60 * 60);
static constexpr auto first_automatic_check_delay = AK::Duration::from_seconds(2 * 60);

// An update manifest is a few hundred bytes; an extension may be as large as ExtensionPackage allows.
static constexpr size_t maximum_update_manifest_size = 1 * MiB;
static constexpr size_t maximum_extension_download_size = 512 * MiB;

// A request that receives nothing for this long is given up.
static constexpr auto download_inactivity_timeout = AK::Duration::from_seconds(60);

URL::URL default_web_store_update_url()
{
    return URL::Parser::basic_parse("https://clients2.google.com/service/update2/crx"sv).release_value();
}

static bool is_extension_id(StringView string)
{
    return string.length() == 32 && all_of(string, [](char c) { return c >= 'a' && c <= 'p'; });
}

Optional<String> extension_id_from_web_store_link(StringView input)
{
    auto trimmed = input.trim_whitespace();
    if (is_extension_id(trimmed))
        return MUST(String::from_utf8(trimmed));

    auto url = URL::Parser::basic_parse(trimmed);
    if (!url.has_value() || !url->scheme().is_one_of("https"sv, "http"sv))
        return {};
    if (!url->serialized_host().is_one_of("chromewebstore.google.com"sv, "chrome.google.com"sv))
        return {};

    // The ID is a segment after "detail", which is followed by the extension's name in most links, but not all.
    Optional<size_t> detail;
    for (size_t i = 0; i < url->path_segment_count(); ++i) {
        auto segment = url->path_segment_at_index(i);
        if (!detail.has_value()) {
            if (segment == "detail"sv)
                detail = i;
            continue;
        }
        if (is_extension_id(segment))
            return MUST(String::from_byte_string(segment));
    }
    return {};
}

bool is_web_store_update_url(StringView update_url)
{
    auto url = URL::Parser::basic_parse(update_url);
    if (!url.has_value())
        return false;
    return url->serialized_host().is_one_of("clients2.google.com"sv, "update.googleapis.com"sv) && url->serialize_path().starts_with("/service/update2/crx"sv);
}

static URL::URL with_query(URL::URL const& base, StringView query)
{
    // The parameters are added to those the URL may have.
    auto separator = !base.query().has_value() ? "?"sv : (base.query()->is_empty() ? ""sv : "&"sv);
    auto serialized = ByteString::formatted("{}{}{}", base.serialize(URL::ExcludeFragment::Yes), separator, query);
    return URL::Parser::basic_parse(serialized).value_or(base);
}

// https://developer.chrome.com/docs/extensions/how-to/distribute/host-on-linux#update_url
URL::URL extension_update_check_url(URL::URL const& update_url, StringView id, StringView version)
{
    return with_query(update_url, ByteString::formatted("prodversion={}&acceptformat=crx3&x=id%3D{}%26v%3D{}%26uc", web_store_chromium_version, id, version));
}

URL::URL web_store_download_url(URL::URL const& update_url, StringView id)
{
    return with_query(update_url, ByteString::formatted("response=redirect&prodversion={}&acceptformat=crx3&x=id%3D{}%26installsource%3Dondemand%26uc", web_store_chromium_version, id));
}

static Vector<XML::Node::Element const*> child_elements(XML::Node::Element const& parent, StringView name)
{
    Vector<XML::Node::Element const*> children;
    for (auto const& child : parent.children) {
        if (child->is_element() && child->as_element().name == name)
            children.append(&child->as_element());
    }
    return children;
}

ErrorOr<Optional<AvailableExtensionUpdate>> parse_extension_update_manifest(StringView xml, StringView id, URL::URL const& base)
{
    XML::Parser parser { xml };
    auto document = parser.parse();
    if (document.is_error() || !document.value().root().is_element())
        return Error::from_string_literal("The update manifest is not valid XML");
    auto const& root = document.value().root().as_element();
    if (root.name != "gupdate"sv)
        return Error::from_string_literal("The update manifest is not a gupdate document");

    for (auto const* app : child_elements(root, "app"sv)) {
        if (app->attributes.get("appid"sv) != id)
            continue;

        // The Web Store answers for an extension it does not have with status="error-unknownApplication".
        if (auto status = app->attributes.get("status"sv); status.has_value() && *status != "ok"sv)
            return Error::from_string_literal("The update server does not have the extension");

        auto checks = child_elements(*app, "updatecheck"sv);
        if (checks.is_empty())
            return Optional<AvailableExtensionUpdate> {};
        auto const& check = *checks.first();

        // A self-hosted manifest has no status; the Web Store's says "noupdate" when the version asked about is newest.
        if (auto status = check.attributes.get("status"sv); status.has_value() && *status != "ok"sv) {
            if (*status == "noupdate"sv)
                return Optional<AvailableExtensionUpdate> {};
            return Error::from_string_literal("The update server could not give the extension");
        }

        auto version = check.attributes.get("version"sv);
        auto codebase = check.attributes.get("codebase"sv);
        if (!version.has_value() || !codebase.has_value())
            return Error::from_string_literal("The update manifest names no version or file");
        auto url = URL::Parser::basic_parse(*codebase, base);
        if (!url.has_value() || !url->scheme().is_one_of("https"sv, "http"sv))
            return Error::from_string_literal("The update manifest names a file that cannot be downloaded");
        return AvailableExtensionUpdate { MUST(String::from_byte_string(*version)), url.release_value() };
    }
    return Error::from_string_literal("The update manifest does not name the extension");
}

int compare_extension_versions(StringView a, StringView b)
{
    auto a_parts = a.split_view('.', SplitBehavior::KeepEmpty);
    auto b_parts = b.split_view('.', SplitBehavior::KeepEmpty);
    for (size_t i = 0; i < max(a_parts.size(), b_parts.size()); ++i) {
        auto a_part = i < a_parts.size() ? a_parts[i].to_number<u64>().value_or(0) : 0;
        auto b_part = i < b_parts.size() ? b_parts[i].to_number<u64>().value_or(0) : 0;
        if (a_part != b_part)
            return a_part < b_part ? -1 : 1;
    }
    return 0;
}

static Vector<String> host_patterns_of(LoadedExtension const& extension, bool include_granted)
{
    auto patterns = required_permissions_of(extension).origins;
    if (include_granted)
        patterns.extend(extension.granted_origins);
    for (auto const& content_script : extension.content_scripts.values()) {
        if (!content_script.is_object())
            continue;
        if (auto matches = content_script.as_object().get_array("matches"sv); matches.has_value()) {
            matches->for_each([&](JsonValue const& match) {
                if (match.is_string())
                    patterns.append(match.as_string());
            });
        }
    }
    return patterns;
}

ExtensionPermissions permissions_added_by_update(LoadedExtension const& installed, LoadedExtension const& update)
{
    auto held_permissions = required_permissions_of(installed).permissions;
    held_permissions.extend(installed.granted_permissions);
    auto held_origins = host_patterns_of(installed, true);

    ExtensionPermissions added;
    for (auto const& permission : required_permissions_of(update).permissions) {
        // NB: An update that adds only permissions Chromium doesn't warn of installs without asking.
        if (describe_extension_permission(permission).has_value() && !held_permissions.contains_slow(permission) && !added.permissions.contains_slow(permission))
            added.permissions.append(permission);
    }
    for (auto const& origin : host_patterns_of(update, false)) {
        if (!any_of(held_origins, [&](auto const& held) { return match_pattern_covers(held, origin); }) && !added.origins.contains_slow(origin))
            added.origins.append(origin);
    }
    return added;
}

NonnullRefPtr<ExtensionDownload> ExtensionDownload::start(URL::URL url, size_t maximum_size, Callback callback)
{
    auto download = adopt_ref(*new ExtensionDownload(move(url), maximum_size, move(callback)));
    download->m_self = download;
    download->begin();
    return download;
}

ExtensionDownload::ExtensionDownload(URL::URL url, size_t maximum_size, Callback callback)
    : m_url(move(url))
    , m_maximum_size(maximum_size)
    , m_callback(move(callback))
{
}

ExtensionDownload::~ExtensionDownload() = default;

void ExtensionDownload::stop_request()
{
    ++m_generation;
    if (m_timeout)
        m_timeout->stop();
    if (auto request = move(m_request)) {
        request->stop();
        // A request cannot be destroyed from inside its own callback.
        Core::deferred_invoke([request = move(request)] { });
    }
}

void ExtensionDownload::begin()
{
    auto client = Application::request_server_client(IsPrivate::No);
    if (client.is_error()) {
        finish(client.release_error());
        return;
    }

    auto headers = HTTP::HeaderList::create();
    headers->set({ "User-Agent"sv, Web::default_user_agent });
    m_payload.clear();
    m_request = client.value()->start_request("GET"sv, m_url, {}, *headers, {}, HTTP::CacheMode::NoStore, HTTP::Cookie::IncludeCredentials::No);
    if (!m_request) {
        finish(Error::from_string_literal("The download could not start"));
        return;
    }

    auto generation = ++m_generation;
    m_timeout = Core::Timer::create_single_shot(download_inactivity_timeout, [weak_this = make_weak_ptr()] {
        if (!weak_this)
            return;
        weak_this->stop_request();
        weak_this->finish(Error::from_string_literal("The download timed out"));
    });
    m_timeout->start();

    auto is_current = [weak_this = make_weak_ptr(), generation] { return weak_this && !weak_this->m_finished && weak_this->m_generation == generation; };

    m_request->set_unbuffered_request_callbacks(
        [this, is_current](NonnullRefPtr<HTTP::HeaderList> headers, Optional<u32> response_code, Optional<String> const&, Requests::CacheState) {
            if (!is_current())
                return;
            auto code = response_code.value_or(0);
            if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
                auto location = headers->get("Location"sv);
                auto url = location.has_value() ? URL::Parser::basic_parse(*location, m_url) : Optional<URL::URL> {};
                // A redirect may not lead from HTTPS to plain HTTP.
                if (!url.has_value() || !url->scheme().is_one_of("https"sv, "http"sv) || (url->scheme() == "http"sv && m_url.scheme() == "https"sv) || m_redirect_count >= 10) {
                    stop_request();
                    finish(Error::from_string_literal("The server sent a redirect that cannot be followed"));
                    return;
                }
                ++m_redirect_count;
                m_url = url.release_value();
                stop_request();
                Core::deferred_invoke([weak_this = make_weak_ptr()] {
                    if (weak_this && !weak_this->m_finished)
                        weak_this->begin();
                });
                return;
            }
            // The Web Store answers 204 (No Content) or 404 for an extension it does not have.
            if (code < 200 || code >= 300 || code == 204) {
                stop_request();
                if (code == 204 || code == 404)
                    finish(Error::from_string_literal("The server does not have the extension"));
                else
                    finish(Error::from_string_literal("The server refused the download"));
            }
        },
        [this, is_current](Requests::ResponseData data) {
            if (is_current())
                receive(data.bytes());
        },
        [this, is_current](Core::ImmutableBytes data) {
            if (is_current())
                receive(data.bytes());
        },
        [this, is_current](u64, Requests::RequestTimingInfo const&, Optional<Requests::NetworkError> network_error) {
            if (!is_current())
                return;
            if (m_timeout)
                m_timeout->stop();
            // A request cannot be destroyed from inside its own callback.
            Core::deferred_invoke([request = move(m_request)] { });
            if (network_error.has_value()) {
                warnln("Unable to download {}: {}", m_url, Requests::network_error_to_string(*network_error));
                finish(Error::from_string_literal("The download failed"));
                return;
            }
            finish(move(m_payload));
        });
}

void ExtensionDownload::receive(ReadonlyBytes data)
{
    if (m_timeout)
        m_timeout->restart();
    if (data.size() > m_maximum_size - m_payload.size()) {
        stop_request();
        finish(Error::from_string_literal("The download is too large"));
        return;
    }
    if (auto result = m_payload.try_append(data); result.is_error()) {
        stop_request();
        finish(result.release_error());
    }
}

void ExtensionDownload::finish(ErrorOr<ByteBuffer> result)
{
    if (m_finished)
        return;
    m_finished = true;
    auto callback = move(m_callback);
    // It lets go of itself once the caller has the result, not from inside a request's callback.
    Core::deferred_invoke([self = move(m_self), callback = move(callback), result = move(result)]() mutable {
        if (callback)
            callback(move(result));
    });
}

static ByteString extensions_data_path()
{
    return LexicalPath::join(Application::profile().paths().data, "Extensions"sv).string();
}

ByteString ExtensionUpdater::updates_path()
{
    // NB: Like the Packed folder, never the name of an extension's own folder there, which is its ID.
    return LexicalPath::join(extensions_data_path(), "Updates"sv).string();
}

ByteString ExtensionUpdater::waiting_update_path(StringView id)
{
    return LexicalPath::join(updates_path(), ByteString::formatted("{}.crx", id)).string();
}

ByteString ExtensionUpdater::approval_update_path(StringView id)
{
    return LexicalPath::join(updates_path(), ByteString::formatted("{}.crx.needs-approval", id)).string();
}

static ByteString check_state_path()
{
    return LexicalPath::join(extensions_data_path(), "update-check.json"sv).string();
}

void ExtensionUpdater::install_waiting_updates(Function<ErrorOr<void>(String const& id, ByteString const& path)> const& install)
{
    auto directory = updates_path();
    if (!FileSystem::is_directory(directory))
        return;

    // Updates that asked for more permissions are dropped, as the next check downloads them again.
    (void)Core::Directory::for_each_entry(directory, Core::DirIterator::SkipParentAndBaseDir, [&](auto const& entry, auto const&) -> ErrorOr<IterationDecision> {
        auto path = LexicalPath::join(directory, entry.name).string();
        auto name = LexicalPath { entry.name };
        if (name.extension() == "crx"sv && is_valid_extension_id(name.title())) {
            auto id = MUST(String::from_utf8(name.title()));
            if (auto result = install(id, path); result.is_error())
                warnln("Unable to install the update of extension {}: {}", id, result.error());
            else
                dbgln("Installed the update that waited of extension {}", id);
        }
        (void)FileSystem::remove(path, FileSystem::RecursionMode::Allowed);
        return IterationDecision::Continue;
    });
}

ExtensionUpdater::ExtensionUpdater(Optional<URL::URL> web_store_update_url)
    : m_web_store_update_url(move(web_store_update_url))
{
    if (auto state = read_json_file(check_state_path()); !state.is_error()) {
        if (auto last_check = state.value().get_integer<i64>("lastCheck"sv); last_check.has_value())
            m_last_check = UnixDateTime::from_milliseconds_since_epoch(*last_check);
    }
}

ExtensionUpdater::~ExtensionUpdater() = default;

URL::URL ExtensionUpdater::effective_update_url(StringView update_url) const
{
    // The Web Store's extensions come from wherever --extension-web-store-url says, which lets tests stand in for it.
    if (m_web_store_update_url.has_value() && is_web_store_update_url(update_url))
        return *m_web_store_update_url;
    return URL::Parser::basic_parse(update_url).value_or(default_web_store_update_url());
}

void ExtensionUpdater::start_automatic_checks()
{
    schedule_next_automatic_check();
}

void ExtensionUpdater::settings_changed()
{
    schedule_next_automatic_check();
}

void ExtensionUpdater::schedule_next_automatic_check()
{
    if (m_timer)
        m_timer->stop();
    if (!Application::settings().background_networking_enabled())
        return;

    auto wait = first_automatic_check_delay;
    if (m_last_check.has_value()) {
        auto since = UnixDateTime::now() - *m_last_check;
        if (since < automatic_check_interval)
            wait = max(wait, automatic_check_interval - since);
    }
    m_timer = Core::Timer::create_single_shot(wait, [weak_this = make_weak_ptr()] {
        if (weak_this)
            weak_this->check_for_updates(Trigger::Automatic);
    });
    m_timer->start();
}

void ExtensionUpdater::install_from_web_store(String id, Function<void(ErrorOr<void>)> on_complete)
{
    auto url = web_store_download_url(m_web_store_update_url.value_or(default_web_store_update_url()), id);
    (void)ExtensionDownload::start(url, maximum_extension_download_size, [id, on_complete = move(on_complete)](ErrorOr<ByteBuffer> download) mutable {
        auto save = [&]() -> ErrorOr<ByteString> {
            auto contents = TRY(move(download));
            // The file has to be the extension asked for, signed with its key.
            auto crx = TRY(read_crx(contents));
            if (extension_id_for_public_key(crx.public_key) != id)
                return Error::from_string_literal("The server sent a different extension");

            TRY(Core::Directory::create(updates_path(), Core::Directory::CreateDirectories::Yes));
            auto path = LexicalPath::join(updates_path(), ByteString::formatted(".download-{}.crx", id)).string();
            auto file = TRY(Core::File::open(path, Core::File::OpenMode::Write | Core::File::OpenMode::Truncate));
            TRY(file->write_until_depleted(contents));
            return path;
        };
        auto path = save();
        if (path.is_error()) {
            on_complete(path.release_error());
            return;
        }
        // NB: The package is unpacked before this returns, so the file is not needed while the user decides.
        Application::the().install_extension_package(path.value(), ExtensionLocation::WebStore, move(on_complete));
        (void)FileSystem::remove(path.value(), FileSystem::RecursionMode::Disallowed);
    });
}

void ExtensionUpdater::check_for_updates(Trigger trigger, Optional<String> only_id, Function<void(CheckResult, Optional<String>)> on_single_result)
{
    if (m_checking) {
        // An extension that asks while a check runs learns that it has to wait, as in Chromium.
        if (on_single_result)
            on_single_result(CheckResult::Throttled, {});
        return;
    }
    if (trigger == Trigger::Automatic && !Application::settings().background_networking_enabled())
        return;

    m_checking = true;
    m_trigger = trigger;
    m_only_id = move(only_id);
    m_on_single_result = move(on_single_result);
    m_single_result_reported = false;
    m_installed_count = 0;
    m_waiting_count = 0;
    m_failed_count = 0;
    m_queue.clear();

    // Only packed extensions are updated, those with an update_url, as in Chromium. Unpacked ones are the user's own.
    auto& application = Application::the();
    for (auto const* extensions : { &application.extensions(), &application.disabled_extensions() }) {
        for (auto const& extension : *extensions) {
            if (m_only_id.has_value() && extension.id != *m_only_id)
                continue;
            if (!application.is_unpacked_extension_package(extension.directory))
                continue;
            auto update_url = extension.manifest.get_string("update_url"sv);
            if (!update_url.has_value())
                continue;
            m_queue.append({ extension.id, extension.version, effective_update_url(*update_url) });
        }
    }
    if (m_only_id.has_value() && m_queue.is_empty()) {
        report_single(CheckResult::NoUpdate);
    }

    ExtensionsUI::extensions_did_change();
    check_next();
}

void ExtensionUpdater::report_single(CheckResult result, Optional<String> version)
{
    if (m_single_result_reported)
        return;
    m_single_result_reported = true;
    if (auto callback = move(m_on_single_result))
        callback(result, move(version));
}

void ExtensionUpdater::check_next()
{
    if (m_queue.is_empty()) {
        finish_check();
        return;
    }
    check_one(m_queue.take_first());
}

void ExtensionUpdater::finish_check()
{
    m_checking = false;
    m_download = nullptr;

    // A check of one extension, which it asked for, leaves the others' due as they were.
    if (!m_only_id.has_value()) {
        m_last_check = UnixDateTime::now();
        JsonObject state;
        state.set("lastCheck"sv, m_last_check->milliseconds_since_epoch());
        if (auto result = write_json_file(check_state_path(), state); result.is_error())
            warnln("Unable to save when extensions were checked for updates: {}", result.error());
    }

    if (!m_only_id.has_value()) {
        StringBuilder summary;
        if (m_installed_count == 0 && m_waiting_count == 0 && m_failed_count == 0)
            summary.append("Every extension is up to date."sv);
        if (m_installed_count > 0)
            summary.appendff("{} {} updated. ", m_installed_count, m_installed_count == 1 ? "extension was" : "extensions were");
        if (m_waiting_count > 0)
            summary.appendff("{} {} waiting. ", m_waiting_count, m_waiting_count == 1 ? "update is" : "updates are");
        if (m_failed_count > 0)
            summary.appendff("{} {} not be updated.", m_failed_count, m_failed_count == 1 ? "extension could" : "extensions could");
        m_last_check_summary = MUST(String::from_utf8(summary.string_view().trim_whitespace()));
    }

    report_single(CheckResult::NoUpdate);
    schedule_next_automatic_check();
    ExtensionsUI::extensions_did_change();
}

void ExtensionUpdater::check_one(Candidate candidate)
{
    auto url = extension_update_check_url(candidate.update_url, candidate.id, candidate.version);
    m_download = ExtensionDownload::start(url, maximum_update_manifest_size, [weak_this = make_weak_ptr(), candidate, url](ErrorOr<ByteBuffer> response) {
        if (!weak_this)
            return;
        auto& self = *weak_this;

        auto update = [&]() -> ErrorOr<Optional<AvailableExtensionUpdate>> {
            auto body = TRY(move(response));
            return parse_extension_update_manifest(StringView { body.bytes() }, candidate.id, url);
        }();
        if (update.is_error()) {
            warnln("Unable to check extension {} for updates: {}", candidate.id, update.error());
            ++self.m_failed_count;
            if (self.m_only_id.has_value())
                self.report_single(CheckResult::Failed);
            self.check_next();
            return;
        }

        // A version that is no newer than the installed one is not an update.
        auto const& available = update.value();
        // NB: A version that is not one could not be told from another, and would never be the version downloaded.
        if (available.has_value() && !is_valid_extension_version(available->version)) {
            warnln("The update manifest of extension {} names the version \"{}\", which is not one", candidate.id, available->version);
            ++self.m_failed_count;
            if (self.m_only_id.has_value())
                self.report_single(CheckResult::Failed);
            self.check_next();
            return;
        }
        if (!available.has_value() || compare_extension_versions(available->version, candidate.version) <= 0) {
            if (self.m_only_id.has_value())
                self.report_single(CheckResult::NoUpdate);
            self.check_next();
            return;
        }

        // An extension that asked learns of the update at once, and the update installs as usual.
        if (self.m_only_id.has_value())
            self.report_single(CheckResult::UpdateAvailable, available->version);
        if (auto pending = self.m_pending_updates.get(candidate.id); pending.has_value() && pending->version == available->version) {
            self.check_next();
            return;
        }

        auto version = available->version;
        self.m_download = ExtensionDownload::start(available->codebase, maximum_extension_download_size, [weak_this, candidate, version](ErrorOr<ByteBuffer> download) {
            if (!weak_this)
                return;
            weak_this->did_download_update(candidate, version, move(download));
            weak_this->check_next();
        });
    });
}

void ExtensionUpdater::did_download_update(Candidate const& candidate, String const& version, ErrorOr<ByteBuffer> download)
{
    auto& application = Application::the();
    auto prepare = [&]() -> ErrorOr<void> {
        auto contents = TRY(move(download));

        // An update has to be signed with the extension's own key, so that no one else can replace it.
        auto crx = TRY(read_crx(contents));
        if (extension_id_for_public_key(crx.public_key) != candidate.id)
            return Error::from_string_literal("The update is a different extension");

        auto const* installed = application.installed_extension_with_id(candidate.id);
        if (!installed)
            return Error::from_string_literal("The extension was removed");

        TRY(Core::Directory::create(updates_path(), Core::Directory::CreateDirectories::Yes));
        auto download_path = LexicalPath::join(updates_path(), ByteString::formatted(".download-{}.crx", candidate.id)).string();
        {
            auto file = TRY(Core::File::open(download_path, Core::File::OpenMode::Write | Core::File::OpenMode::Truncate));
            TRY(file->write_until_depleted(contents));
        }
        ScopeGuard remove_download = [&] { (void)FileSystem::remove(download_path, FileSystem::RecursionMode::Disallowed); };

        // It is unpacked aside, to learn what it would be, and decided on as an update of what is installed: newer, and
        // the version the update manifest said.
        auto staging_directory = LexicalPath::join(updates_path(), ".checking"sv).string();
        ScopeGuard remove_staging = [&] { (void)FileSystem::remove(staging_directory, FileSystem::RecursionMode::Allowed); };
        auto staged = TRY(stage_extension_package(download_path, staging_directory));
        auto update = TRY(load_unpacked_extension(staged.staging_directory, installed->location, staged.id));
        auto decision = TRY(application.decide_extension_install({ update, installed->location, installed->directory, version }, InstallRequest::Update));

        auto const& added = decision.needs_approval;
        if (!added.permissions.is_empty() || !added.origins.is_empty()) {
            TRY(FileSystem::move_file(approval_update_path(candidate.id), download_path, FileSystem::PreserveMode::Nothing));
            dbgln("The update of extension {} to {} asks for more permissions, and waits for the user", candidate.id, update.version);
            // NB: A newer download replaces one that waited for the user, whose approval then no longer installs anything.
            m_pending_updates.set(candidate.id, { update.version, false, added, move(staged.package_sha256), new_approval_token() });
            ++m_waiting_count;
            return {};
        }

        TRY(FileSystem::move_file(waiting_update_path(candidate.id), download_path, FileSystem::PreserveMode::Nothing));
        (void)FileSystem::remove(approval_update_path(candidate.id), FileSystem::RecursionMode::Disallowed);
        install_or_wait(candidate.id, update.version, move(staged.package_sha256));
        return {};
    };

    if (auto result = prepare(); result.is_error()) {
        warnln("Unable to update extension {} to {}: {}", candidate.id, version, result.error());
        ++m_failed_count;
    }
}

u64 ExtensionUpdater::new_approval_token()
{
    u64 token = 0;
    while (token == 0)
        token = get_random<u64>();
    return token;
}

void ExtensionUpdater::install_or_wait(String const& id, String const& version, ByteBuffer sha256)
{
    auto& application = Application::the();
    auto const* enabled = application.extension_with_id(id);

    // Like Chromium, an extension is updated at once only if it is not running: turned off, without a background page,
    // or with one that stopped while idle. Otherwise it is told, and the update waits until it is idle or reloads.
    // https://developer.chrome.com/docs/extensions/reference/api/runtime#event-onUpdateAvailable
    auto is_running = enabled && application.extension_background_view(id) && !application.extension_host().is_background_page_stopped(id);
    if (!is_running) {
        m_pending_updates.remove(id);
        if (auto result = application.install_extension_update(id, waiting_update_path(id), version, sha256); result.is_error()) {
            warnln("Unable to install the update of extension {}: {}", id, result.error());
            ++m_failed_count;
            return;
        }
        ++m_installed_count;
        return;
    }

    m_pending_updates.set(id, { version, true, {}, move(sha256), 0 });
    ++m_waiting_count;
    JsonObject details;
    details.set("version"sv, version);
    JsonArray arguments;
    arguments.must_append(move(details));
    application.extension_host().broadcast_event(id, "runtime.onUpdateAvailable"sv, arguments);
}

Optional<ExtensionUpdater::PendingUpdate const&> ExtensionUpdater::pending_update(StringView id) const
{
    return m_pending_updates.get(id);
}

ErrorOr<void> ExtensionUpdater::approve_update(StringView id, u64 approval_token)
{
    auto pending = m_pending_updates.get(id);
    if (!pending.has_value() || pending->waits_until_idle)
        return Error::from_string_literal("The extension has no update that waits for approval");
    // NB: The user agreed to what one download asks for, which a later one may not take for itself.
    if (approval_token == 0 || pending->approval_token != approval_token)
        return Error::from_string_literal("The update that was approved is not the one that waits");
    auto version = pending->version;
    auto sha256 = pending->sha256;
    auto key = MUST(String::from_utf8(id));
    TRY(FileSystem::move_file(waiting_update_path(id), approval_update_path(id), FileSystem::PreserveMode::Nothing));
    m_pending_updates.remove(key);
    install_or_wait(key, version, move(sha256));
    ExtensionsUI::extensions_did_change();
    return {};
}

void ExtensionUpdater::extension_became_idle(StringView id)
{
    auto pending = m_pending_updates.get(id);
    if (!pending.has_value() || !pending->waits_until_idle)
        return;
    auto key = MUST(String::from_utf8(id));
    auto version = pending->version;
    auto sha256 = pending->sha256;
    m_pending_updates.remove(key);
    // NB: The background page is stopped while this runs, and the update reloads the extension, so it waits a moment.
    Core::deferred_invoke([key, version = move(version), sha256 = move(sha256)] {
        auto& application = Application::the();
        if (auto result = application.install_extension_update(key, waiting_update_path(key), version, sha256); result.is_error())
            warnln("Unable to install the update of extension {}: {}", key, result.error());
    });
}

bool ExtensionUpdater::unpack_waiting_update(StringView id)
{
    auto pending = m_pending_updates.get(id);
    if (!pending.has_value() || !pending->waits_until_idle)
        return false;
    auto version = pending->version;
    auto sha256 = pending->sha256;
    m_pending_updates.remove(MUST(String::from_utf8(id)));
    if (auto result = Application::the().put_extension_update_in_place(id, waiting_update_path(id), version, sha256); result.is_error()) {
        warnln("Unable to install the update of extension {}: {}", id, result.error());
        return false;
    }
    return true;
}

void ExtensionUpdater::extension_was_removed(StringView id)
{
    m_pending_updates.remove(MUST(String::from_utf8(id)));
    (void)FileSystem::remove(waiting_update_path(id), FileSystem::RecursionMode::Disallowed);
    (void)FileSystem::remove(approval_update_path(id), FileSystem::RecursionMode::Disallowed);
}

}
