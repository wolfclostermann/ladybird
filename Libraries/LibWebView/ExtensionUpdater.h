/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteBuffer.h>
#include <AK/ByteString.h>
#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Time.h>
#include <AK/Vector.h>
#include <AK/WeakPtr.h>
#include <AK/Weakable.h>
#include <LibCore/Forward.h>
#include <LibRequests/Forward.h>
#include <LibURL/URL.h>
#include <LibWebView/Extensions.h>
#include <LibWebView/Forward.h>

// Installing extensions from the Chrome Web Store, and keeping packed extensions up to date, as Chromium does with the
// update_url of their manifests: https://developer.chrome.com/docs/extensions/how-to/distribute/host-on-linux#update
namespace WebView {

// Where the Chrome Web Store's extensions are downloaded from, and their manifests' update_url.
WEBVIEW_API URL::URL default_web_store_update_url();

// The ID that a Web Store link (https://chromewebstore.google.com/detail/<name>/<id>, or the older
// https://chrome.google.com/webstore/detail/<name>/<id>) or a bare ID names.
WEBVIEW_API Optional<String> extension_id_from_web_store_link(StringView);

// Whether an update_url is the Web Store's, whose extensions are downloaded from wherever --extension-web-store-url says.
WEBVIEW_API bool is_web_store_update_url(StringView);

// The request that asks an update server for the newest version of an extension: Chromium's "update2" protocol, which
// the Web Store and self-hosted servers answer with an XML update manifest.
WEBVIEW_API URL::URL extension_update_check_url(URL::URL const& update_url, StringView id, StringView version);
// The request that downloads the newest .crx file of a Web Store extension, which the server answers with a redirect.
WEBVIEW_API URL::URL web_store_download_url(URL::URL const& update_url, StringView id);

struct AvailableExtensionUpdate {
    String version;
    URL::URL codebase;
};
// What an update manifest says of an extension: a newer version to download, or nothing if it has none.
// https://developer.chrome.com/docs/extensions/how-to/distribute/host-on-linux#update_manifest
WEBVIEW_API ErrorOr<Optional<AvailableExtensionUpdate>> parse_extension_update_manifest(StringView xml, StringView id, URL::URL const& base);

// Compares the versions of an extension, which are up to four dot-separated integers: negative if the first is older.
// https://developer.chrome.com/docs/extensions/reference/manifest/version
WEBVIEW_API int compare_extension_versions(StringView, StringView);

// What an update would let the extension do that the installed version may not, which the user must agree to first, as
// in Chromium. Host access that its content scripts would gain counts too.
WEBVIEW_API ExtensionPermissions permissions_added_by_update(LoadedExtension const& installed, LoadedExtension const& update);

// One GET request that follows redirects and collects the response's body, up to a size.
class ExtensionDownload final
    : public RefCounted<ExtensionDownload>
    , public Weakable<ExtensionDownload> {
public:
    using Callback = Function<void(ErrorOr<ByteBuffer>)>;
    static NonnullRefPtr<ExtensionDownload> start(URL::URL, size_t maximum_size, Callback);
    ~ExtensionDownload();

private:
    ExtensionDownload(URL::URL, size_t maximum_size, Callback);
    void begin();
    void receive(ReadonlyBytes);
    void finish(ErrorOr<ByteBuffer>);
    void stop_request();

    URL::URL m_url;
    size_t m_maximum_size { 0 };
    Callback m_callback;
    RefPtr<Requests::Request> m_request;
    RefPtr<Core::Timer> m_timeout;
    ByteBuffer m_payload;
    u8 m_redirect_count { 0 };
    // Callbacks of a request that a redirect replaced are ignored.
    u32 m_generation { 0 };
    bool m_finished { false };
    // It keeps itself alive until it finishes.
    RefPtr<ExtensionDownload> m_self;
};

class WEBVIEW_API ExtensionUpdater final : public Weakable<ExtensionUpdater> {
    AK_MAKE_NONCOPYABLE(ExtensionUpdater);
    AK_MAKE_NONMOVABLE(ExtensionUpdater);

public:
    AK_ALLOC_WITH_KMALLOC;

    // The folder in the profile where downloaded updates wait to be installed.
    static ByteString updates_path();
    // Installs the updates that waited until Ladybird started again, before any extension is loaded, with install, which
    // gets the ID each file says it updates and the file, and deletes them.
    static void install_waiting_updates(Function<ErrorOr<void>(String const& id, ByteString const& path)> const& install);

    explicit ExtensionUpdater(Optional<URL::URL> web_store_update_url);
    ~ExtensionUpdater();

    // Starts checking for updates now and then, if the settings allow it.
    void start_automatic_checks();
    void settings_changed();

    // Downloads an extension from the Web Store and installs it.
    void install_from_web_store(String id, Function<void(ErrorOr<void>)>);

    enum class CheckResult : u8 {
        NoUpdate,
        UpdateAvailable,
        Throttled,
        Failed,
    };
    // Checks the packed extensions with an update_url for updates, or only one of them, and installs those that need
    // nothing more of the user. The callback learns, for a single extension, what came of it.
    enum class Trigger : u8 {
        Automatic,
        User,
        Extension,
    };
    void check_for_updates(Trigger, Optional<String> only_id = {}, Function<void(CheckResult, Optional<String> version)> = {});
    bool is_checking() const { return m_checking; }
    Optional<UnixDateTime> last_check() const { return m_last_check; }
    // How the last check went, for about:extensions.
    String const& last_check_summary() const { return m_last_check_summary; }

    struct PendingUpdate {
        String version;
        // It waits until the extension's background page stops, or the extension reloads, or Ladybird restarts.
        bool waits_until_idle { false };
        // It asks for more than the installed version, which the user has to agree to.
        ExtensionPermissions added_permissions;
        // The SHA-256 digest of the file downloaded, which is the one installed.
        ByteBuffer sha256;
        // What approves the update that asks for more, and no other: every download that waits for the user gets a new
        // one. 0 for one that does not wait for the user.
        u64 approval_token { 0 };
    };
    Optional<PendingUpdate const&> pending_update(StringView id) const;

    // Installs an update that asks for more permissions, as the user agreed to them, if it is the one that waits, which
    // its approval token names.
    ErrorOr<void> approve_update(StringView id, u64 approval_token);
    // Installs the update that waited for the extension to go idle, if one did.
    void extension_became_idle(StringView id);
    // Unpacks the update that waited, if one did, so that loading the extension again loads the new version.
    bool unpack_waiting_update(StringView id);
    void extension_was_removed(StringView id);

private:
    struct Candidate {
        String id;
        String version;
        URL::URL update_url;
    };
    URL::URL effective_update_url(StringView update_url) const;
    void check_next();
    void finish_check();
    void check_one(Candidate);
    void did_download_update(Candidate const&, String const& version, ErrorOr<ByteBuffer>);
    void install_or_wait(String const& id, String const& version, ByteBuffer sha256);
    static u64 new_approval_token();
    void report_single(CheckResult, Optional<String> version = {});
    void schedule_next_automatic_check();
    static ByteString waiting_update_path(StringView id);
    static ByteString approval_update_path(StringView id);

    Optional<URL::URL> m_web_store_update_url;
    HashMap<String, PendingUpdate> m_pending_updates;
    Vector<Candidate> m_queue;
    bool m_checking { false };
    Trigger m_trigger { Trigger::Automatic };
    Optional<String> m_only_id;
    Function<void(CheckResult, Optional<String>)> m_on_single_result;
    bool m_single_result_reported { false };
    size_t m_installed_count { 0 };
    size_t m_waiting_count { 0 };
    size_t m_failed_count { 0 };
    Optional<UnixDateTime> m_last_check;
    String m_last_check_summary;
    RefPtr<ExtensionDownload> m_download;
    RefPtr<Core::Timer> m_timer;
};

}
