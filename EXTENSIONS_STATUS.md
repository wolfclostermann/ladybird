# WebExtensions in this Ladybird fork: status, remaining work and security review

Started on the `web-extensions` branch (merged into this fork's `master` on 2026-11-25); later work, including the
security fixes of 2026-12-01/02 and the manual checks, is merged into `master` too. Upstream Ladybird is the
`upstream` remote; none of this has been offered upstream. The user-facing documentation is in
`Documentation/Extensions/`.

Goal: load unpacked Chrome extensions with `--load-extension=<dir>`, starting with Vimium, by implementing the real
`chrome.*` APIs rather than a custom clone.

---

## 1. What has been changed

### Commits so far

| Commit | What it does |
|---|---|
| `39bce1ff4bc` | Runs extensions' content scripts in isolated JS worlds (their own globals, shared DOM). |
| `33b5ac657c1` | Loads unpacked extensions from `--load-extension`, reads `manifest.json`, works out extension IDs. |
| `dc442f2dd5d` | Adds the `chrome-extension://` scheme, with its own origin per extension, and hosts background pages in hidden views. |
| `5a5a8306c0d` | Messaging between content scripts and the background page (`runtime.sendMessage`, `tabs.sendMessage`), and `storage.local` / `storage.sync` saved to disk. |
| `a5ddee06707` | Wider API surface: `tabs.*`, `scripting.*`, `webNavigation.*`, `history.search`, read-only `bookmarks.*`, `runtime.onInstalled` / `onStartup`. |
| `4c2890b4ea1` | Stops content scripts running inside the documents of SVG images. |
| `66109c94250` | Lets `chrome-extension:` URLs bypass the page's Content Security Policy, so Vimium's HUD and Vomnibar frames load. |
| `3e271cdbcea` | Adds `TODO.md`. |
| `24e4b3bcf0f` | Gives tabs their tab-strip order (`tab.index`), which fixes Vimium's reversed `J` / `K`. |
| `c836168a572` | A script's ctrl/cmd click on a link opens it in a new tab, if the page has transient user activation (Vimium `F`). |
| `44d371f6570`, `3bc8a269fb5`, `d2c495f7e07` | Extensions' pages may read and write the clipboard (Vimium `yy`, `p`, `P`). |
| `3d8b5e05318` | Focusing a frame's window keeps the frame's focused element (Vimium's find bar kept losing focus). |
| `09724bdb333` | No focus ring around a focused iframe (the blue outline around the Vomnibar). |
| `80f6a92b8eb` | Content scripts' `console.log` reaches the terminal. |
| `567672df201` | `tabs.move` (Vimium `<<` / `>>`), within a window; tabs report `pinned`. |
| `927566db3de` | `sessions.restore()` reopens the most recently closed tab (Vimium `X`). |
| `4205c821878` | `search.query`, with the search engine chosen in settings (searching from Vimium's `o`). |
| `2363946e694`, `7f78b453e1c` | The `_favicon/` endpoint, scaled to the requested size (icons in Vimium's `T`). |
| `f9a3a3748a7`, `c795f44bd0a` | The browser process checks which extension a page may speak for, and limits content scripts to messaging and storage. |
| `617357367ee` | Extensions are held to the permissions and host permissions their manifests ask for. |
| `9764428c80b` | A page's CSP no longer applies Trusted Types or inline-style rules to content scripts' DOM changes (Vimium on strict sites such as ai.google). |
| `ee07bc3403f` | An `about:extensions` page: loaded extensions with icon, version, details and an Options button, and the ones that failed to load. |
| `30dd514e73f` | Pages of an extension load when the browser itself opens them (options page, `tabs.create`, popups); before, only pages already hosting the extension could read its files. |
| `2fd7010643e` | Toolbar buttons for extensions (`chrome.action`): icon, title, badge per tab, `onClicked`, and popups sized to their page. |
| `7fd30c09527` | `about:extensions` turns extensions on and off (kept in `<profile data>/Extensions/extensions.json`) and removes them, deleting what they stored. |
| `3ed85fc4beb` | `about:extensions` reloads an extension from its folder, and tries again to load a folder that failed. |
| `a49aaa5cd4d` | `WebDriver --load-extension=<dir>` passes the option on to the browser, for scripted tests. |
| `77cd95fe528` | `about:extensions` has a Load Unpacked… button that installs an extension folder for good (listed under `unpacked` in `extensions.json`), so it loads without `--load-extension`. |
| `f01bd5cdd96` | `tabs.update({pinned})` pins and unpins tabs (Vimium's pin toggle); `tabs.onUpdated` tells of pin changes and `tabs.query` filters by `pinned`. |
| `5b56f978882` | `tabs.onMoved`, for moves by extensions and by the user, worked out from the tab strip order the UI reports. |
| `2bf3d16bf1c` | `sessions.getRecentlyClosed`, `sessions.restore` by session ID, `sessions.onChanged`; the UI reports what may be reopened (`recently_closed_changed`). |
| `6454eb37f56` | `runtime.connect`, `tabs.connect` and ports, relayed by the browser process between the two ends it recorded. |
| `7be35cc1f1d` | `about:extensions` has an Install from File… button for `.crx` (CRX3, signatures checked) and `.zip` files, unpacked into `<profile data>/Extensions/Packed/<id>/`. A manifest `key` now gives the key's ID, so a `.crx` keeps Chromium's ID. |
| `1e80de73c4b`, `ae5cda5e046` | `runtime.sendMessage` and `runtime.connect` reach every page of the extension but the sending frame (popup, pages in tabs, its frames in web pages); a port connects to every frame that takes it, and closes when its frame is removed. |
| `54f57d7ca44`, `1e7e10c9d08`, `a9729c36f26` | clang-format, prettier and ruff over the extensions code and its test scripts; `check_libweb_realm_mentions.py` allows `LibWeb/Extensions`. |
| `d8e58ab9470`, `218fc55c0e2`, `d4770d432f7` | WebDriver's Navigate To opens an extension's pages; `Tests/LibWebView/test-webdriver-extensions.py` (CTest) checks content scripts, extension pages, messaging, reload, remove and state across a restart. |
| `fb940498c5e` | An unpinned extension's toolbar button shows while its popup is open, and the popup hangs from it (Chromium). |
| `cac7f68559b` | An Extensions item in the Ladybird and File menus, and an Extensions tab in `about:settings` with a switch that keeps the puzzle-piece button while no extensions are loaded. |
| `6c4d206e759` | `history.onVisited` and `history.onVisitRemoved`, so pages visited since Vimium started reach the Vomnibar and removed ones leave it. |
| `2e20729f8bc` | Keyboard commands: shortcuts from the manifest run `commands.onCommand` (granting `activeTab`) or `_execute_action`; `commands.getAll`; a Keyboard Shortcuts view on `about:extensions` changes or removes them. |
| `a5c13d4fa22` | `chrome.notifications` (`create`, `update`, `clear`, `getAll`, `onClicked`, `onClosed`), shown through the platform's notifications. |
| `abea9a519e8` | `test-webdriver-extensions.py` checks commands, shortcut editing, notifications, Try Again and installed folders (the old `drive*.py` checks). |
| `17795089a87` | Bitwarden's MV3 build runs: `importScripts()` in the service worker page, localized names and `i18n.getMessage` with placeholders, `alarms`, `idle`, `management.getSelf`, and extension pages and backgrounds fetching from their host permissions without CORS. |
| `d004f4fabc4` | `runtime.getContexts`, `runtime.reload`, `chrome.offscreen`, `scripting.registerContentScripts` and the rest, and content scripts in the `MAIN` world; `webRequest`'s events exist but never fire. |
| `a4c63961169` | `chrome.contextMenus`: items in the Qt UI's context menus (nested, checkbox and radio), `onClicked` with the tab and `activeTab`. |
| `6a6c5a7efad` | `test-webdriver-extensions.py` checks those APIs with `extensions/mv3-ext`; `offscreen.createDocument` resolves once the document has loaded. |

### Where the code lives

**New code**

- `Libraries/LibWeb/Extensions/ContentScripts.{h,cpp}`: decides which content scripts and CSS match a document, runs
  them at `document_start` / `document_end` / `document_idle`, and sets up extension pages.
- `Libraries/LibWeb/Extensions/ExtensionContext.{h,cpp}`: the `chrome.*` JavaScript surface given to each context and
  the `nativeCall` bridge that sends API calls to the browser process over IPC.
- `Libraries/LibWebView/Extensions.{h,cpp}`: loading, IDs, and access to extension files.
- `Libraries/LibWebView/ExtensionUpdater.{h,cpp}`: Web Store downloads and update checks (see "Chrome Web Store
  installs and updates").
- `Libraries/LibWebView/ExtensionPackage.{h,cpp}`: reads `.crx` files and zip archives and unpacks them. Uses
  `LibCompress/Deflate.{h,cpp}` (raw deflate, CRC-32) and `LibCrypto/PK/PublicKey.{h,cpp}` (signature checks).
- `Libraries/LibWebView/ExtensionHost.{h,cpp}` (about 1,400 lines): carries out every API call in the browser
  process and dispatches events.
- `Libraries/LibWebCommon/Extensions/MatchPattern.{h,cpp}` and `FrameId.h`, plus `Tests/LibWeb/TestExtensionMatchPatterns.cpp`.

**Changes to existing engine code** (these are the parts that touch upstream behaviour)

- `LibURL/Rust/src/origin.rs`: `chrome-extension://<id>` gets a tuple origin of its own.
- `LibWebCommon/SecureContexts/AbstractOperations.cpp`: `chrome-extension:` origins count as potentially trustworthy
  (secure contexts).
- `LibWebCommon/Fetch/Infrastructure/URL.h`, `LibWeb/Fetch/Fetching/Fetching.cpp`, `LibWeb/Loader/ResourceLoader.*`:
  `chrome-extension:` is a fetch scheme whose files are opened by the browser process and handed to the renderer.
- `LibWeb/ContentSecurityPolicy/*`: requests, responses and navigations to `chrome-extension:` URLs skip the page's CSP.
- `LibWeb/DOM/Document.*`, `LibWeb/HTML/LocalNavigable.cpp`: hooks that run content scripts and hold each
  extension's isolated world per document.
- `LibWeb/CSS/StyleScope.cpp`: content-script CSS joins the user style sheet.
- `Services/WebContent/*.ipc`, `ConnectionFromClient.*`, `PageClient.*`: new IPC messages for API calls, events,
  script injection and file requests.
- `LibWebView/Application.*`, `WebContentPage.*`, `CanonicalNavigable.cpp`, `CanonicalTraversable.cpp`,
  `ViewImplementation.cpp`, `Services/Hub/*`, `UI/Qt/*`: lifecycle hooks, background views and tab order.
- `LibWeb/WebAuthn/*.idl` and their Rust bindings: `PublicKeyCredential` and the `Authenticator*Response` interfaces,
  which password managers such as Bitwarden build their passkey results on. Ladybird has no authenticator, so a page
  that only checked for `PublicKeyCredential` would think it had passkeys: the interfaces are marked
  `[OnlyWithExtensions]` (`Meta/Utils/webidl_parser.py`, `Meta/Generators/libweb_bindings/intrinsics.py`) and exist
  only while an extension is loaded. A browser without extensions exposes the same interfaces as stock Ladybird. A
  page keeps the interfaces it was created with if extensions are loaded or removed while it is open.

Every hook returns early when no extension is loaded, so a browser started without `--load-extension` should behave
as before.

### Background pages that stop while idle

A Manifest V3 extension's background, and a Manifest V2 event page (`"persistent": false`), stops after 30 seconds
without activity, as Chromium stops a service worker and Firefox an event page. `--extension-background-idle-timeout
<seconds>` (also a WebDriver option) changes that; 0 keeps every background running. Other Manifest V2 backgrounds run
as long as their extension. The code is in `LibWebView/ExtensionBackgroundLifetimes.*` (timers and the events a page
listens for) and the "Stopping idle background pages" part of `ExtensionHost.cpp`; about:extensions says "inactive".

- **What counts as activity:** an event the page has listeners for, a message on one of its ports, and a call it makes
  to an extension API (Chromium 110 and Firefox both count calls). Events it doesn't listen for, such as the
  `storage.onChanged` its own writes cause, don't. Open ports don't keep it: they close when it stops, as in Chromium.
- **What keeps it running:** a listener that hasn't responded yet (`return true` in `runtime.onMessage`), or an API
  call it still waits for (such as `permissions.request`), for up to five minutes each.
- **Stopping:** it gets `runtime.onSuspend` and stops once the listeners have run and the promises they returned have
  settled, or after five seconds, as in Firefox. An event for it meanwhile keeps it and sends
  `runtime.onSuspendCanceled`; what it does itself meanwhile (its calls, and the events they cause) doesn't.
- **Starting again:** the page tells the browser process which events it has listeners for as it adds and removes them
  (`_background.setListening`, accepted only from its background view). An event in that set starts it again;
  `runtime.sendMessage` and `runtime.connect` wait for it, and the port is offered to it once it has loaded. Events wait
  until it has loaded, so listeners must be added as the script starts, as in Chromium and Firefox: one added after an
  `await` misses the event that started the page. A page started again isn't sent `runtime.onStartup` or
  `runtime.onInstalled` again.
- **What outlives it:** everything the browser process keeps: `storage.session`, alarms, context menu items, action
  and badge state, registered content scripts, the offscreen document and the session storage access level.

Lessons taken from Firefox's event pages: arm the idle timer only once the page has loaded (bug 1905505); don't let
work done in `onSuspend` cancel the stop; fire `onStartup`/`onInstalled` once per run; every API that emits events
needs a way to start the page (bug 1932263 lost notification clicks), which here all events get by going through
`broadcast_event` and `broadcast_to_extension_pages`.

Not done: `runtime.getBackgroundPage()` (not implemented at all), keeping a page with an attached inspector running,
and WebSocket traffic keeping it (Chromium 116); a page that needs those can be kept running with a timeout of 0.

#### Real extensions with idle backgrounds (headless, 2026-12-01)

- **Bitwarden 2026.11** (against Vaultwarden 1.37.5): at the default 30 s its background never goes idle. While it
  runs it calls `permissions.contains(nativeMessaging)` every 10 s (its desktop-app reconnect loop), and an API call
  counts as activity here as in Chrome; it also keeps a notifications WebSocket. With 30 s: login (even after 90 s on
  the password screen), unlock, vault list, context-menu autofill, ⌘⇧L autofill, passkey save and passkey sign-in
  (signature checked by the page) all work.
- With an artificial 3 s timeout Bitwarden breaks in ways Chrome would share if its worker stopped: the popup's
  `session` storage port is opened once and never reopened (popup stuck on "Loading vault" until reopened); a
  background restarted mid-login wipes `activeAccountId` while racing the popup's writes; content scripts treat a
  closed port as the extension going away and tear down (Bitwarden re-injects them on start), so a context-menu click
  or passkey request that itself wakes the background is lost. Not Ladybird bugs; don't test Bitwarden below ~15 s.
- **Vimium 2.4.2** with a 3 s timeout: `j`/`G`/`gg`, `f` link hints (6/6 runs, also with a stop while hints are
  shown) and the Vomnibar (`o`, suggestions from the background) all work after the background has stopped.

### Chrome Web Store installs and updates

- about:extensions → **Add from Web Store…** takes a `chromewebstore.google.com` link (or a bare ID), downloads the
  `.crx` from Google's update server (`clients2.google.com/service/update2/crx?response=redirect…`), checks that it is
  signed with the extension's own key, and installs it like Install from File…. Tried against the real store with
  Vimium 2.4.2 and Bitwarden 2026.11.0 (33 MB).
- `Libraries/LibWebView/ExtensionUpdater.{h,cpp}` checks every `.crx`-installed extension with an `update_url`, in
  Chromium's update2 protocol (XML `gupdate` answers): 2 minutes after start if 5 hours have passed since the last
  check (kept in `<profile data>/Extensions/update-check.json`), then every 5 hours, only while background networking
  is allowed in settings. **Check for Updates** checks at once. `runtime.requestUpdateCheck` works too.
- An update must be signed with the installed extension's key and be newer. If it asks for permissions Chromium warns
  of, or host access (including content-script matches) not held, it waits on about:extensions for **Update and
  Allow** (Chromium disables the extension instead; here the old version keeps running). Otherwise it installs at once
  if the extension is turned off, has no background page, or its background page stopped while idle; else it waits in
  `<profile data>/Extensions/Updates/<id>.crx`, `runtime.onUpdateAvailable` fires, and it installs when the background
  stops while idle, when the extension reloads (`runtime.reload` or Reload), or when Ladybird next starts. Bitwarden's
  background never goes idle, so its updates install on Reload or restart.
- `--extension-web-store-url=<url>` (also a WebDriver option) points Web Store downloads and updates at another
  server; `Tests/LibWebView/test-webdriver-extension-updates.py` uses a stand-in store with `.crx` files it signs
  (`Extensions/tools/make_crx.py`). `TestExtensions.cpp` covers links, the update manifest, versions and permissions.
- Not done: Chromium's batching of several extensions into one request, its update throttling for
  `requestUpdateCheck`, differential (`puff`) updates, and updates of extensions installed from a `.zip`.

### What works

Bitwarden 2026.11 (Chrome MV3 build) against a local Vaultwarden 1.37: the background starts without errors, the popup
logs in and shows the vault, the context menu items and inline menu autofill, its `autofill_login` command (⌘⇧L) fills
a login form, and passkeys save and sign in. Tried headless and in the Qt UI with real input (2026-11-30, and the
manual checks of 2026-12-02, section 4.5).

Tested in the Qt UI with Vimium 2.4.2 and real input: `j`/`k`/`d`/`u`/`gg`/`G` scrolling, `f` and `F` link hints,
`t`, `x`, `X`, `^`, `yt`, `yy`, `p`/`P`, `r`, `H`/`L`, `o` (URLs and searches), `b`, `T` (with favicons), `gi`,
`i`/`Esc`, `J`/`K`, `<<`/`>>`, `/` find, zoom (`zi`/`zo`/`z0`), help (`?`).

---

## 2. What else is needed

### Bugs from interactive testing

All fixed. `TODO.md` is the live checklist.

### Gaps in what is implemented

- `tabs.move` can't move a tab to another window. `windows.create` opens only the first of several URLs, and can't
  move an existing tab (`tabId`) into the new window. The window a tab opens in by itself (not by `windows.create`)
  counts as the main window, id 1.
- A closed window in `sessions.getRecentlyClosed` lists only the tab that was active in it, and `sessions.restore`
  resolves with the session as it was listed rather than with the new tabs' IDs.
- `search.query` fails until the user chooses a search engine (Ladybird has none by default).
- `_favicon/` serves no default icon, nothing larger than 1x for HiDPI, and a favicon from history only if it is
  already small enough (decoding happens in another process).
- `runtime.sendMessage` with no listener anywhere fails with "Receiving end does not exist", as in Chromium; a
  listener that returns `true` and never responds leaves the sender waiting (Chromium fails it once the page goes).

### APIs still missing

- Writing bookmarks.
- `contextMenus`: no "frame" context, items on the toolbar button's menu (`action` contexts), or icons. Items are
  kept in memory, as in Chromium, so extensions add them again when they start.
- `alarms` are kept in memory and gone after a restart. `idle` knows the real idle time and screen lock on macOS only.
- `webRequest`: its events exist but never fire (requests don't pass through the browser process). Bitwarden uses
  `onHeadersReceived` only to read sites' Permissions-Policy for passkeys, and does without it.
- `notifications`: no icons, images or buttons; list items and progress are shown as text. Without a notification
  platform (headless), nothing shows and the notification is forgotten at once.
- Changing the history (`history.addUrl`, `deleteUrl`, `deleteRange`, `deleteAll`) and `history.getVisits`. Its events
  work.
- `commands`: shortcuts work only while a tab's page has the keyboard focus (they are caught in the browser process
  before the page sees the key), not in the address bar or an extension's popup. `global` commands are not supported.
  A shortcut may hide one of Ladybird's own that isn't reserved (reserved ones, such as new tab, always win).
- `declarativeNetRequest` / `webRequest`: needed by any ad blocker. Out of scope: ad blocking isn't planned.
- Manifest V3 service workers run as background pages, as in Firefox: `importScripts()` works in a classic one and
  `import` in a module one, but they have a `document`, and no `self.registration`, `clients` or `install`/`activate`
  events. They do stop while idle and start again for their events (see "Background pages that stop while idle").

### UI

- `about:extensions` turns extensions on and off, reloads and removes them. Content scripts' CSS comes and goes at
  once in open pages (it is part of each document's user style sheet); their JavaScript, once run, stays in a page
  until it reloads, as in Chromium. Removing one loaded with `--load-extension` lasts until
  Ladybird next starts with that option; ones installed with Load Unpacked… are gone for good.
- What an extension stored stays in `<profile data>/Extensions/<id>/` when Ladybird stops being started with its
  `--load-extension` option, so its settings are there if the option comes back. Nothing tidies up those folders;
  only Remove deletes one.
- As in Chromium, extensions with an action are listed in the extensions menu (puzzle-piece button), and only the
  ones the user pins get a toolbar button; new extensions start unpinned. Pins and their order are kept in
  `extensions.json` (`"pinned"`). Pinned buttons can be dragged into another order (Hub `move_pinned_extension`). Right-clicking a button (or ⋮
  in the menu) offers Options, Pin/Unpin, Turn Off, Remove from Ladybird… and Manage Extensions. As in Chromium, an
  unpinned extension's button shows while its popup is open, and the popup hangs from it.
- The puzzle-piece button shows while no extensions are loaded, unless the switch on `about:settings` → Extensions
  (`ui.toolbar.show_extensions_button_without_extensions`) is off. The Ladybird and File menus have an Extensions item.
  `action.openPopup` opens the popup in the active tab and resolves before it has opened. The buttons are not shown
  in the sidebar layouts' collapsed rail.
- Packed extensions install with Install from File…, but only CRX3 files (CRX2 is refused, as in current Chromium)
  and zip archives without ZIP64, encryption or compression other than deflate. Chromium's requirement of a Web Store
  signature does not apply: any validly self-signed `.crx` installs.
- Updates come only to `.crx` extensions whose manifest has an `update_url` (Web Store ones have it). A `.zip`
  install, or a folder, is never updated; installing a newer file replaces the old one.
- Only one window exists as far as extensions are concerned (window id 1).

### Housekeeping

- The Vimium and Bitwarden gates live outside the repo (`~/.agent-handover/ladybird-security-review/`); moving them
  in would need Vimium and a Vaultwarden server as test fixtures.
- The known gaps in section 4.4. (The checks in section 4.5 were done on 2026-12-02.)

---

## 3. Upstream Ladybird's plans, and where this fork's choices may differ

Upstream Ladybird has **no extension support yet, but wants it**:

- Its FAQ (`Documentation/FAQ.md`, "Will you have a built in ad blocker?") says it already has open issues about
  supporting uBlock via extensions, alongside its built-in content blocker
  (`Document::content_blocker_style_sheet`).
- In August 2024 Sam Atkins answered "No plans, other than 'we want extensions eventually'", expected to follow the
  W3C WebExtensions draft, and gave the reason for waiting: "the focus for now is just on making the browser run the
  web well" (https://github.com/LadybirdBrowser/ladybird/issues/976#issuecomment-2269710093).
- On 2026-11-27 Tim Flynn opened a tracking issue, "Support web extensions"
  (https://github.com/LadybirdBrowser/ladybird/issues/16223). Its requested workflows are uBlock Origin (full
  version), password managers (Bitwarden first), download managers, userscripts and keyboard navigation (Vimium,
  Tridactyl), and others. Its open platform decisions are: which manifest versions and Chromium and Firefox APIs
  (`browser.*` and `chrome.*`) to support, with a compatibility reference; isolation, host and API permissions and
  private windows; and how users install, update, disable and remove extensions, how developers load unpacked ones,
  and which distribution channels to support.

This fork has already made each of those platform decisions one way (sections 1, 2 and 4). Where upstream may
choose differently:

1. **Chrome only.** Only `chrome.*` and the `chrome-extension:` scheme exist, copying Chromium's IDs, origins and API
   shapes so existing extensions run unchanged. Upstream's issue asks for `browser.*` too; Firefox uses
   `moz-extension:` and random per-install UUIDs.
2. **Ad-hoc code rather than spec steps.** The W3C WebExtensions Community Group's draft is far from complete, so most
   of this code is `AD-HOC:` / `INTEROP:` with links to Chrome's developer docs. Ladybird's style follows specs step
   by step.
3. **Special cases inside core engine code.** Origin computation, secure-context checks, CSP, Fetch, the resource
   loader, `Document` and style cascading now all know about extensions. Upstream tends to keep such things out of
   the core algorithms.
4. **A large browser-process component** (`ExtensionHost`) that accepts calls from renderers and can open tabs,
   navigate them, inject script into them, and read history and bookmarks. Section 4 covers how that is contained.
5. **No content blocking APIs.** `webRequest` events never fire and `declarativeNetRequest` is missing, so the full
   uBlock Origin, upstream's first requested workflow, doesn't run here.
6. **Content-script CSS cascades as a user style sheet**, not an author one as in Chrome (a known FIXME).
7. **Background pages run in hidden `HeadlessWebView`s**, rather than in a dedicated extension process type.
8. **Script ctrl/cmd-clicks open new tabs** (`c836168a572`). Upstream deliberately leaves the ctrl/cmd click alone in
   the renderer so that only the browser process acts on the user's real clicks. The change lets any page script do
   this too, but only while the page has transient user activation, which is what Chromium does. Since `cc67012a3ac`,
   `d81088c0362` and `811fd57d8fd` each press opens at most one such tab, the click uses up the activation, and a
   page's own script opens the tab in the foreground (only the user and extensions such as Vimium get background
   tabs).

None of this has been offered upstream. Now that upstream is planning the feature, this fork could serve as a
reference or a source of pieces (the security model, the WebDriver tests, the install and update code), but
upstreaming it as is would mean reopening points 1–4 and adding `browser.*`.

---

## 4. Security model and what is left

**Short answer:** with no extension loaded, very little changes; almost every new path checks `has_extensions()` or
returns early. With extensions loaded, the browser now treats the renderer, web pages and extensions as untrusted in
the way Chromium does, apart from the gaps listed in 4.4.

An earlier version of this section said "the three high-severity items are fixed". That was wrong: an adversarial
review on 2026-12-01 at `9626dcea4b6` (findings in `~/.agent-handover/ladybird-security-review/FINDINGS.md`) found
three critical, three high, five medium and about fifteen lower issues, several reproduced with proofs of concept.
They were fixed by the commits after `9626dcea4b6` (up to the one that wrote this section), in the order of
`~/.agent-handover/ladybird-security-review/plans/MASTER.md` (its §3 numbers are given as "M<n>" below), with the
decisions in `plans/DECISIONS.md` (all recommendations accepted). Threat models: A = a malicious web page,
B = a compromised WebContent process, C = a malicious extension, D = a malicious package or update server.

### 4.1 The model

Each of these is one piece of code that every caller goes through, so that a new API can't forget the check.

- **The UI process knows which document called.** Every extension API call, event, reply, port and injection names
  its frame and document by the UI-side document ID (`CrossProcessId`, `LibWebCommon/Extensions/DocumentTarget.h`).
  The UI process looks the document up among those the calling page hosts, and decides what it is to the extension
  from its own records (`ExtensionHost::context_type_of()`): one of the extension's pages only if it has the
  extension's origin and the process may speak for the extension, a content script only if the extension's content
  scripts match the document or the extension injected a script into that document. Injections are kept with the
  document and end with it. Events go only to the contexts the UI picks, and only the recipient may answer
  (M3, M4, M46–M51). A new child frame is announced before scripts run in it, so there is no about:blank fallback.
- **Extension documents stay in processes of their own,** with or without site isolation (M52), and only such a
  process may speak for the extension or read its files.
- **The UI process says who started a navigation** (`NavigationInitiator`, M6). Code acting for an extension starts
  navigations as the extension (`ViewImplementation::load_for_extension()`, M22), never as the browser's UI, after
  `classify_extension_navigation()` has refused `javascript:`, WebUI (`about:settings`, `about:extensions` …),
  external protocols and `file:` unless allowed (M17). `Meta/Linters/check_extension_navigations.py` keeps it so.
  WebUI documents are committed only for browser-UI navigations and never run `javascript:` URLs (M18, M19); the UI
  process reads `chrome-extension:`, `about:` and `file:` documents itself (M21).
- **Privileged actions need the user's real input.** A per-document gesture stamped by the UI process for input it
  delivered (`WebContentPage::has_user_gesture_for_privileged_action()`), never by `--expose-internals-object` or test
  mode (M5). Every WebUI message is declared `NotNeeded`/`Needed`/`Consumed` (`WebUIActivation.h`, M20).
  `permissions.request` is checked against it in the UI process (M65). A press opens at most one link tab and only
  while it gives activation (M75, M76); a page's script opens link tabs in the foreground (M77).
- **One match-pattern type and one injection gate** (`LibWebCommon/Extensions/MatchPattern.h`,
  `InjectionPolicy.h`, M7–M9, M23, M24, M60, M61). Content scripts, `scripting`, host access and `activeTab` go
  through `ExtensionAccess` (`LibWebView/Extensions.h`) and `content_script_matches()`/`is_restricted_for_injection()`
  in both processes. Patterns
  match only http, https, ws, wss and file (ftp parses but never matches); no extension's script runs in any
  extension's page; registered scripts need host access; `file:` needs the user's per-extension switch.
- **One extension file opener** (`open_extension_resource()` with a `ResourcePath`, M10–M13): no NUL bytes, no
  encoded separators, no symlinks or hard links out of the folder, `_metadata` never readable, web-accessible checks
  against the on-disk name; it serves each page with its Content-Security-Policy (manifest policy plus Chromium's
  floor, sandbox pages in an opaque origin, M56–M58), and refuses private pages the files of extensions not allowed
  there (M62).
- **One install decision** (`decide_install()` in `ExtensionInstaller`, M14–M16, M53–M55, M71–M74) for every install,
  update, reload, re-enable and Try Again: IDs come only from what proves them (a `.crx` signature, a fresh random ID
  for a `.zip`, the path digest for Load Unpacked; a manifest `key` only for `--load-extension`), no downgrades, a
  native prompt listing what the extension may do before any install or permission-growing update, update approvals
  bound to version and hash, and atomic folder swaps.
- **Values don't cross wrapper worlds** (`Bindings/CrossWorld.h`, `WorldSafeValue`, M25–M43). Callback arguments and
  IDL results are made in the receiving world's realm, with `value_for_world()` as a backstop at every generated
  binding (C++ and Rust): wrappers are rewrapped, promises are followed, functions become null, other objects are
  copied. Event payloads, handlers, `window.event`, history state, navigate info, `opener` and child WindowProxies are
  kept per world; code is compiled only for script of the same world; isolated worlds have no `customElements`.
  `LIBWEB_STRICT_CROSS_WORLD=ON` turns a missed site into a `VERIFY`.
- **Renderers are held to what they could honestly report:** URLs for history entries (killed if impossible, M44,
  M45), WebDriver and test-only IPC gated on test mode, extension text cleaned in LibWebView and shown as plain text
  in Qt (M68, M69, `Meta/Linters/check_extension_text_in_qt.py`).
- **Private browsing is opt-in per extension** (M62–M64): processes of private tabs aren't told of other extensions,
  their APIs don't list or act on private tabs, and extension pages are never private.

### 4.2 What each finding became

| Finding (FINDINGS.md) | Status | Commits |
|---|---|---|
| C1 `javascript:` and WebUI URLs from `tabs`/`windows` | Fixed | M6, M17–M22 (`1bfbc8884a2`, `80a8535794b`, `3f5e85a8683`, `2daf7a9cde3`, `92e230b888a`, `701bb2d6c07`) |
| C2 isolated-world leaks through raw JS values | Fixed, plus channels the review missed (callback arguments, `onerror`, promise resolutions, `opener`, `frames[i]`, string compilation, `customElements`) | M25–M43 (`04ab6f90431` … `c5a0f31981a`) |
| C3 `chrome-extension://*` patterns | Fixed | M7–M9, M23 (`bfcb4f02379`) |
| H4 registered scripts ignore host permissions | Fixed | M24 (`8dcba326c89`) |
| H5 events to every renderer, any recipient answers | Fixed | M46–M51 (`7c232600e10`, `3a6752ca2bf`, `c2f9e820ba3`, `1b3ee2971f3`, `cc6ef12a292`) |
| H6 renderer-chosen same-document URLs | Fixed (dropped, then the renderer is killed) | M44, M45 (`403a4bf82b7`, `4cb79b603f2`) |
| M7 `%00` past `web_accessible_resources` | Fixed | M10–M13 (`70a0d22de3d`) |
| M8 no CSP for extension pages | Fixed | M56–M59 (`17497819e84`, `f7c16aad439`, `1815b7c35d1`) |
| M9 `.zip` takes another extension's ID | Fixed | M53, M54 (`4ec3c3e1614`, `fa950c1d15e`) |
| M10 `.crx` reinstall downgrades | Fixed | M54, M55 (`fa950c1d15e`, `d1ee8d2c903`) |
| M11 extensions in private windows | Fixed (opt-in, D13) | M62–M64 (`fc668d66f36`, `c393f00b054`, `a52becbba22`, `c22409edae6`) |
| `permissions.request` activation in extension JS | Fixed | M65 (`67a13f3ff03`) |
| Frame-ID forging via about:blank fallback; injections never dropped | Fixed | M46, M47 (`dca3729d5f7`, `48b58c25ac9`, `7c232600e10`) |
| executeScript TOCTOU | Fixed (bound to the checked document) | M66 (`2dfbefa4038`) |
| Browser-started extension load readable by any page in the view | Fixed | M21, M22 |
| Manifest files follow symlinks | Fixed | M13 |
| Qt rich text from extension text | Fixed | M68, M69 (`bd557134940`, `9a61c7f0c74`) |
| Update approval not bound to version | Fixed | M55, M72 |
| `describe_extension_origin` (`file:///*`, `ws://*/*`) | Fixed | M70 (`95c84f8d71a`) |
| No install confirmation | Fixed (native prompt; Load Unpacked prompts for new folders only, D10) | M71 (`76b390b038f`) |
| `windows.onCreated` not scrubbed | Fixed | M51 |
| `m_pending_dispatches` not cleared | Fixed | M50 |
| Alarms not clamped | Fixed (Chromium's minimums and rate limit, D20) | M67 (`d094f2d5ea9`) |
| Synthetic ctrl/cmd-click tabs | Fixed. The review's "unlimited tabs" was WebDriver's exemption; the real issues were banked presses, no consumption and tab-under | M75–M77 (`cc67012a3ac`, `d81088c0362`, `811fd57d8fd`) |
| `[OnlyWithExtensions]` WebAuthn interfaces reveal that an extension is installed | **Accepted risk** (D8): kept as in `1b8333c05e7`, since exposing them without an authenticator breaks sites for everyone | — |
| `exclude_matches` and a trailing-dot host | Fixed (hosts canonicalized; an invalid `exclude_matches` fails the load) | M8 (`9ac3ade0cbc`) |

### 4.3 Deliberately stricter than Chromium

- No content scripts or `executeScript` in `data:` frames (Chromium matches `executeScript` there by origin), and
  the about:blank climb stops at an ancestor of another origin; an opaque about:blank (sandboxed) gets nothing (D21).
- `scripting.executeScript`/`insertCSS` into the extension's own pages is refused (D1). Bitwarden's pop-out logs a
  harmless error for it.
- `file:` access is off for every source until the user turns it on, also for unpacked extensions, which Chromium
  allows by default (D2).
- A manifest `key` gives an unpacked folder its ID only with `--load-extension` (D14); a `.zip` gets a fresh ID on
  every install (D15).
- Opening `about:settings`/`about:extensions`, `mailto:`/`tel:` and other external protocols from the tabs API is
  refused (D4, D6).
- MV2 manifest policies lose unsafe sources with a warning rather than loading as written (D12).
- A renderer that reports an impossible history URL, or sends extension IPC it could not honestly send, is killed.

### 4.4 Known gaps and accepted risks

- **Tab IDs are global.** An extension that isn't allowed in private browsing can't list, query or act on private
  tabs, but tab IDs count across both sessions, so a gap in the IDs it sees tells it that private tabs were opened.
  Chromium keeps separate ID spaces only per profile, so this is close to its behaviour, but not the same.
- **M66's optional extras were not done:** frame IDs are still derived from `CrossProcessId`s rather than kept per
  document in a table the UI owns, and `getAllFrames` reports what the UI knows at call time.
- **No CSP for extension workers:** workers can't load an extension's files yet, so no policy is delivered to them.
  When they can, the opener must add the policy there too.
- **M42 and Bitwarden's polyfill:** isolated worlds have no `customElements` (Blink behaviour), so Bitwarden installs
  its bundled custom-elements polyfill in its content scripts. The inline menu works. The Bitwarden rig's
  `autofill-shortcut` gate fails in 1 run in 8 to 1 in 4 ("vault list still loading after unlock"; 2 of 8 runs on
  2026-12-02), with and without M42; the cause is not known.
- WebAuthn interfaces reveal that an extension is installed (accepted, D8, above).
- `chrome-extension:` origins are secure contexts, as in every browser.
- WebDriver's key actions are dispatched inside the renderer, so since M76 a page or extension can't open a link tab
  from a WebDriver key press (its mouse input goes through the UI process and can). Tests press keys through the UI
  with `internals.sendTextThroughUIProcess`.
- Installing is still a trust decision: a validly self-signed `.crx` installs after the prompt, and a Web Store
  download is trusted through TLS to Google, not Google's signature.

### 4.5 Checks that need a person at the Qt UI

Done on 2026-12-02 at `fc2de575242`, with real input in the Qt UI: all 15 checks of
`~/.agent-handover/ladybird-security-review/manual/MANUAL_TESTS.md` pass. Only the update-approval prompt was left to
`test-webdriver-extension-updates.py`. The one failure, Vimium's Vomnibar and find bar in local files (`file:` pages
have an opaque origin, which the web_accessible_resources check refused), was fixed in `4242d6da3ce` and passed on
retest. Follow-ups the tester asked for are in `TODO.md`.

The checks were:

- the install and update prompts (M71, M72) and the permission prompt (M65), with a long and a right-to-left name;
- a click on an extension's toolbar button (popup, `activeTab`);
- Bitwarden's ⌘⇧L autofill with a real key press;
- the page context menu with extension items (Bitwarden), including an item title with `&`;
- Bitwarden's inline menu chosen with a real mouse;
- how Qt on macOS shows extension text (M69). Load an unpacked extension named, say,
  `<b>Bit</b><a href=x>warden</a> & Co` with an action, a context menu item titled `Save & <i>Fill</i>` and an optional
  permission, and a second one with a right-to-left name. Then check that the extensions menu's rows and tooltips,
  the toolbar button's menu title, the Remove dialog, the install prompt (Load Unpacked… on a new folder, and Install
  from File…), the update prompt and the `permissions.request` prompt show the tags and `&` literally, with no bold
  text, no clickable link and no underlined mnemonic; that the isolate characters around names draw nothing (no
  boxes or gaps); that a right-to-left name doesn't reorder the sentence around it; and whether macOS draws the
  message boxes as native alerts (the informative text must be plain there too).

### 4.6 Running the gates

- Unit and headless tests: `cd Build/release && ctest --output-on-failure` (WebDriver suites included), and
  `Build/release/bin/test-web` for all of `Tests/LibWeb`. Extension-specific: `TestLibWebView --suite TestExtensions`
  (and `TestExtension*`), `TestLibWeb --suite TestExtensionMatchPatterns`/`TestExtensionInjectionPolicy`,
  `TestUserActivation`, `TestPrivilegedUserActivation`, `TestUIQt --suite TestExtensionPlainText`,
  `Tests/LibWeb/Text/input/isolated-worlds/`, `Tests/LibWebView/test-webdriver-extensions.py` and
  `test-webdriver-extension-updates.py`.
- Lints: `Meta/Linters/check_extension_navigations.py` and `check_extension_text_in_qt.py` (both in
  `Meta/lint-ci.sh`).
- Vimium: `python3 ~/.agent-handover/ladybird-security-review/phase2/vimium_gates.py <WebDriver> <vimium folder>`
  (scroll, hints, Vomnibar, help, and F opening a new tab).
- Bitwarden: `~/.agent-handover/ladybird-security-review/bitwarden-gate/run-gates.sh <Unofficial Ladybird with Extensions.app>` after its
  `start.sh` (Vaultwarden in Podman). Leave at least two minutes between runs, or Vaultwarden rate-limits logins.
- Negative tests run without `--expose-internals-object`, which fakes user activation; Bitwarden needs the default
  30 s background idle timeout.

---

## 5. Picking the work up again

- Build: `ninja -C Build/release`. Run: `"Build/release/bin/Unofficial Ladybird with Extensions.app/Contents/MacOS/Unofficial Ladybird with Extensions"
  --load-extension=<unpacked extension dir> <url>` (repeat `--load-extension` for more; log stderr to a file).
- Tests: `Build/release/bin/TestLibWeb --suite TestExtensionMatchPatterns`, and
  `Build/release/bin/test-web --test-path Tests/LibWeb --filter "*navigation*"` as a regression check.
- WebDriver tests: `WebDriver --headless --port=<p> --profile-path=<abs dir> --load-extension=<dir>`, then drive
  `about:extensions` and test pages over HTTP (execute/sync, element click, screenshot). Background pages show up
  as extra window handles.
- Headless scripted tests: `--expose-internals-object --headless=screenshot` with a page that calls
  `internals.sendTextThroughUIProcess` (Vimium ignores untrusted events). That flag also fakes user activation in
  the UI process, so clipboard and new-tab behaviour must be confirmed with real input.
- The test extensions and pages are in `Tests/LibWebView/Extensions/` (see its README);
  `tools/fetch-vimium.sh` there fetches Vimium 2.4.2.
- Code map: `Libraries/LibWeb/Extensions/` (content scripts, the `chrome.*` JS surface), `Libraries/LibWebView/
  ExtensionHost.cpp` (every API call, in the browser process), `Libraries/LibWebView/Extensions.cpp` (loading and
  file access). New Hub↔UI messages: `tab_order_changed` (UI→Hub), `view_move_tab` and
  `app_reopen_recently_closed_tab` (Hub→UI).
- Suggested next steps: the two install-prompt follow-ups in `TODO.md`, then the gaps in section 4.4. New Hub↔UI
  messages for the toolbar buttons:
  `app_extension_actions_changed`, `app_show_extension_popup`, `app_extension_popup_did_request_size` (Hub→UI) and
  `extension_action_clicked` (UI→Hub).
