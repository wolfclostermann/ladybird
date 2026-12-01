# WebExtensions in this Ladybird fork: status, remaining work and security review

Branch: `web-extensions`, merged into this fork's `master` on 2026-11-25 (22 commits, about 4,250 lines added
across 67 files). Upstream Ladybird is the `upstream` remote; none of this has been offered upstream.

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

Bitwarden 2026.11 (Chrome MV3 build), headless against a local Vaultwarden 1.37: the background starts without errors,
the popup logs in and shows the vault, and its `autofill_login` command (⌘⇧L) fills a login form. Not yet tried in the
Qt UI with real input.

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

- Run `clang-format` on the new code (it has never been formatted).
- Move the test extensions and test pages out of the session scratchpad into the repo, and add automated tests
  (currently only match patterns have unit tests).
- The security items in section 4.

---

## 3. Choices the upstream Ladybird project has not made

Upstream Ladybird has **no extension support** at all. I found no written policy on extensions in this checkout
(`CONTRIBUTING.md`, `Documentation/`); the closest thing upstream ships is the built-in **content blocker**
(`Document::content_blocker_style_sheet`), which covers the most popular reason people install extensions without
running third-party code in the browser. So this branch takes a direction upstream hasn't. Specifically:

1. **Adopting the Chrome extension model at all.** WebExtensions is not a web standard in the sense that the HTML,
   DOM and Fetch specs are: the W3C WebExtensions Community Group has no finished spec, and behaviour is defined by
   Chromium's and Firefox's implementations. Ladybird's code style is built around following specs step by step;
   most of this branch is unavoidably `AD-HOC:` / `INTEROP:` code with links to Chrome's developer docs instead of
   spec steps.
2. **Naming the scheme `chrome-extension:`** and copying Chromium's behaviour (IDs, origins, API shapes) so that
   existing extensions work unchanged. Firefox uses `moz-extension:` and random per-install UUIDs; there is no
   `browser.*` alias yet.
3. **Special cases inside core engine code.** Origin computation, secure-context checks, CSP, Fetch, the resource
   loader, `Document` and style cascading now all know about extensions. Upstream tends to keep such things out of
   the core algorithms.
4. **A large browser-process component** (`ExtensionHost`, about 1,400 lines) that accepts calls from renderers and
   can open tabs, navigate them, inject script into them, and read history and bookmarks. That widens what a
   compromised renderer can ask the browser process to do (see below).
5. **Content-script CSS cascades as a user style sheet**, not an author one as in Chrome (a known FIXME; it changes
   how `!important` and specificity interact with the page).
6. **Background pages run in hidden `HeadlessWebView`s**, rather than in a dedicated extension process type.
7. **Script ctrl/cmd-clicks open new tabs** (`c836168a572`). Upstream deliberately leaves the ctrl/cmd click alone in
   the renderer so that only the browser process acts on the user's real clicks. The change lets any page script do
   this too, but only while the page has transient user activation, which is what Chromium does.

If the intent is ever to upstream this, expect resistance mainly on points 1, 3 and 4. Keeping it as a fork-only
feature is the realistic assumption.

---

## 4. Does any of it make the browser less secure?

**Short answer:** with no extension loaded, very little changes. Almost every new path checks `has_extensions()` or
returns early. **With an extension loaded, there are real gaps**, several of which matter even if you trust the
extension, because they let a *compromised web content process* or a *malicious web page* take advantage of the
extension's privileges. The three high-severity items below are fixed, and the first two medium ones; the rest remain.

### High

1. **Fixed: the browser process trusted the renderer about which extension is calling.**
   `ExtensionHost::handle_api_call` now works out who is calling from what the page hosts (`ExtensionHost::caller_for`),
   not from the `extension_id` in the IPC message. A page hosting a document of the extension's own origin gets the
   full API. A page whose documents the extension's content scripts match, or that the extension injected a script
   into (`scripting.executeScript`, isolated world), counts as a content script: it may only message the extension and
   use storage (session storage once `storage.session.setAccessLevel` allows it), and its frame ID and URL are taken
   from the browser's own records. Any other page is refused. Answers to events are also accepted only from the page
   the event went to. What remains is item 2: a web page that shares a process with an extension frame can still act
   as that extension.

2. **Fixed: extension frames could share a process with web content.** Site isolation (on by default) already put
   cross-origin `chrome-extension:` frames, such as Vimium's HUD and Vomnibar, in processes of their own, but what a
   process may do for an extension was decided by what it reported hosting, and file reads trusted every page of a
   background view, so a web iframe inside a background page or popup could read all of the extension's files. Now the
   UI process records which extension's documents it gave each process (`WebContentClient::note_hosted_extension`),
   and `CanonicalNavigable::process_to_host` keeps them apart as it does WebUIs: a process that hosted an extension's
   documents hosts only that extension's documents and about:blank documents nothing else can reach, and the
   extension's documents go to no other process. Full API access and file reads go by
   `WebContentClient::may_speak_for_extension`. Remaining: with site isolation off (only possible when debugging
   WebContent), extension frames stay in the page's process, which may then act as the extension.

3. **Fixed: no permission enforcement.** API namespaces that need a permission (`storage`, `history`, `bookmarks`,
   `sessions`, `search`, `scripting`, `webNavigation`, ...) exist only with it, and the browser process refuses calls
   without it. `scripting.*` needs host permissions for every frame it touches (`allFrames` skips the rest). Tab URLs,
   titles and favicons are only shown with `tabs` or host access, in results, `sender.tab` and `tabs` events;
   `webNavigation` events need their permission.
   `activeTab`: clicking an extension's toolbar button gives it the tab's origin (http/https only) for scripting and
   seeing the tab, until the tab goes to another origin or closes. Running one of its keyboard commands grants it too.
   There are no context menu items yet, which also grant it in Chromium.
   Optional permissions: `permissions.request` (needs user activation) asks the user in a Qt dialog, and grants persist
   in `extensions.json` under `"granted"` until `permissions.remove` or removing the extension. `contains`/`getAll`
   count them, `onAdded`/`onRemoved` fire. Without a UI (WebDriver) requests are declined. A requested host may be
   narrower than the declared optional one (`https://www.example.org/*` under `https://*.example.org/*`), see
   `match_pattern_covers`. about:extensions lists the granted ones under an extension's Details ("Granted by you"),
   each with a Remove button that takes it back as `permissions.remove` would (`onRemoved` fires). Not yet: the
   per-site "allow access to file URLs" switch Chromium has.

### Medium

4. **Fixed: `web_accessible_resources` `matches` were not checked.** A WebContent process now says which origin made each
   `chrome-extension:` request (`LoadRequest::origin`), and the browser process believes it only for the site whose
   documents it gave that process (`WebContentClient::may_make_requests_for_origin`). A Manifest V3 entry's resources
   then load only for origins its `matches` cover, or for the extensions its `extension_ids` name (`*` for all);
   Manifest V2 entries stay open to every page, as in Chromium. Remaining: `use_dynamic_url` is ignored; an opaque
   origin (a sandboxed frame) matches nothing, where Chromium goes by the origin it came from; and a process that has
   hosted documents of several sites (only without site isolation) is believed for any origin.

5. **Fixed: CSP bypass for all `chrome-extension:` URLs.** A page's Content Security Policy now leaves alone only
   requests for files of a loaded extension that it makes web accessible to the request's origin
   (`Extensions::request_bypasses_content_security_policy`), by the same rule the UI process applies
   (`Web::Extensions::is_web_accessible_resource` in LibWebCommon). Chromium and Firefox exempt extension resources in
   the same way. The policy governs every other `chrome-extension:` load.

6. **`chrome-extension:` origins are treated as secure contexts.** This is correct and matches other browsers, but
   it means anything running at that origin (including in a shared process, item 2) gets the powerful APIs that
   require secure contexts.

### Low or acceptable

7. **Isolated worlds.** Content scripts get their own JS globals, so the page cannot directly reach `chrome.*` or
   `nativeCall`. While their script runs, the page's Trusted Types and inline-style rules don't apply to what they do
   to the DOM (`Extensions::is_running_in_an_isolated_world`), as in Chromium; inline scripts they insert are still
   subject to the page's policy. This matches Chrome's model. The `MAIN` world option of `scripting.executeScript` deliberately runs
   in the page's world, as in Chrome; such code must not be given privileged objects.

8. **Script ctrl/cmd-click opening tabs.** Needs transient user activation, so a page cannot spam new
   tabs; Chromium behaves the same. Small increase in what pages can do; acceptable.

9. **Files on disk.** Extension files are read only by the browser process and passed to renderers as file
   descriptors. Paths come from parsed URLs under a known extension's directory, and `Tests/LibWebView/TestExtensions.cpp`
   checks that `..` segments, percent-encoded or not, absolute paths and symbolic links cannot leave it. The tests
   found that a web page could get past the web-accessible check with an encoded slash: with `sub/*` web accessible,
   `sub/..%2fpage.html` opened `page.html`. The decoded path is now resolved before it is checked or opened.

10. **Storage, history and bookmarks.** `storage.json` is plain JSON in the profile directory, which is the same as
    Chrome's unencrypted extension storage. The Hub opens its own connection to the history database, which adds
    another process that reads browsing history.

11. **Installing and updating.** Extensions load from the command line, from a folder (Load Unpacked…), from a file
    (Install from File…) or from the Chrome Web Store (Add from Web Store…). A `.crx` file's signature is checked,
    which proves only that it was not changed after whoever holds its key signed it, and that its ID is theirs; it
    says nothing about whether to trust them. A user can be talked into installing a malicious extension, as in
    Chromium's developer mode. Updates are fetched over HTTPS from the manifest's `update_url` (a self-hosted one may
    be plain HTTP, as in Chromium) and must carry the same key; Google's own Web Store signature is not checked, so
    trust in a Web Store download rests on TLS to Google. Updates that ask for more wait for the user.

12. **Stopping idle background pages.** A background page may tell the browser process which events start it again
    (`_background.setListening`). Only its own background view is listened to, and the most it can do is be started
    again for its own events, which its listeners would have received had it kept running.

### Suggested order of fixes

1. ~~Track, in the browser process, which WebContent page hosts which extension's contexts, and reject API calls that
   don't match (item 1).~~ Done. File reads already decide by what the page hosts.
2. ~~Run extension frames and background pages in their own WebContent processes (item 2).~~ Done. This also
   tightens items 5 and 6.
3. ~~Enforce `permissions` and `host_permissions` (item 3).~~ Done.
4. ~~Check `web_accessible_resources` `matches`, and limit the CSP bypass to web-accessible resources (items 4 and
   5).~~ Done.
5. ~~Add tests for path traversal in `open_extension_file` (item 9).~~ Done.

---

## 5. Picking the work up again

- Build: `ninja -C Build/release`. Run: `Build/release/bin/Ladybird.app/Contents/MacOS/Ladybird
  --load-extension=<unpacked extension dir> <url>` (repeat `--load-extension` for more; log stderr to a file).
- Tests: `Build/release/bin/TestLibWeb --suite TestExtensionMatchPatterns`, and
  `Build/release/bin/test-web --test-path Tests/LibWeb --filter "*navigation*"` as a regression check.
- WebDriver tests: `WebDriver --headless --port=<p> --profile-path=<abs dir> --load-extension=<dir>`, then drive
  `about:extensions` and test pages over HTTP (execute/sync, element click, screenshot). Background pages show up
  as extra window handles.
- Headless scripted tests: `--expose-internals-object --headless=screenshot` with a page that calls
  `internals.sendTextThroughUIProcess` (Vimium ignores untrusted events). That flag also fakes user activation in
  the UI process, so clipboard and new-tab behaviour must be confirmed with real input.
- The test extensions and pages (a Vimium 2.4.2 copy, probes for tab order, search, favicons, a toy messaging
  extension) have lived in temporary session folders and are not in the repo; keeping them is a `TODO.md` item.
- Code map: `Libraries/LibWeb/Extensions/` (content scripts, the `chrome.*` JS surface), `Libraries/LibWebView/
  ExtensionHost.cpp` (every API call, in the browser process), `Libraries/LibWebView/Extensions.cpp` (loading and
  file access). New Hub↔UI messages: `tab_order_changed` (UI→Hub), `view_move_tab` and
  `app_reopen_recently_closed_tab` (Hub→UI).
- Suggested next steps, in order: the remaining high-severity security item in section 4 (2); clang-format the new
  code. New Hub↔UI messages for the toolbar buttons:
  `app_extension_actions_changed`, `app_show_extension_popup`, `app_extension_popup_did_request_size` (Hub→UI) and
  `extension_action_clicked` (UI→Hub).
