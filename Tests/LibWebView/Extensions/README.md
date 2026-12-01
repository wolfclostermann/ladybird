# Extension test fixtures

Extensions, pages and scripts used to try out WebExtensions support by hand and through WebDriver.
`TestExtensions.cpp`, `Tests/LibWebView/test-webdriver-extensions.py` and `test-webdriver-extension-updates.py` hold the automated tests; the rest is for
trying things by hand. The fixtures were made while building each feature and are kept so that the checks can be
repeated.

## Layout

- `extensions/`: small unpacked extensions, each probing one area. Load one with
  `--load-extension=<abs path>`.
  - `toy-ext`: content scripts at every `run_at`, the background service worker (as a module), storage,
    scripting, webNavigation and tabs. Its manifest has comments, which Chromium allows. Goes with `sites/toy-page`.
  - `mark-ext`: "Marker". A content script that sets `data-marker` on pages, plus a style sheet, an options page and a
    toolbar button. Used by the `tools/drive*.py` scripts for about:extensions (off/on, reload, remove, install).
  - `action-ext`, `popup-ext`, `nopopup-ext`: `chrome.action` (badges, per-tab state, `onClicked`, popups,
    `openPopup`).
  - `order-ext`: tab order and `tabs.move` (goes with `sites/pages`).
  - `pin-ext`: `tabs.update({pinned})`, `tabs.onUpdated` and `tabs.query({pinned})`. Pins the active tab 3 seconds
    after start and unpins it again, logging `PIN ...` lines. Needs the Qt UI (headless views can't be pinned).
  - `moved-ext`: `tabs.onMoved`. Opens three tabs, moves them with `tabs.move` (one and several) and by pinning,
    and logs `MOVED ...` lines with each event and the order after each step. Needs the Qt UI. Drag a tab afterwards
    to see the event for a user's move.
  - `sessions-ext`: `chrome.sessions`. Opens and closes two tabs, lists them, restores one by ID and one with no ID,
    logging `SESSIONS ...` lines. Needs the Qt UI.
  - `port-ext`: `runtime.connect`, `tabs.connect` and ports between content scripts on example.com/.org, the
    background page and `page.html`: messages both ways, disconnects from either end, no receiver, navigation and
    closing the tab. Logs `PORT ...` lines.
  - `msg-ext`: `runtime.sendMessage` and `runtime.connect` between the background page, a content script and an
    extension page in a frame of the web page: who receives, whose response wins, ports with several receivers, a
    port closing when its frame navigates or is removed, and `tabs.sendMessage` with no listener. Runs headless on any
    `http://127.0.0.1` page whose URL ends in `#msg-probe`, logging `MSG ...` lines.
    `Tests/LibWebView/test-webdriver-extensions.py` uses its pages too.
  - `tab-watch-ext`: for trying tab moves, pins and `chrome.sessions` by hand. Its popup lists recently closed tabs
    with Restore buttons and shows tab events live, streamed from the background page over a port.
  - `history-ext`: `history.onVisited` and `history.onVisitRemoved`, logged as `HISTORY ...` lines. Needs the Qt UI
    and a profile that keeps history (not WebDriver, whose sessions keep none): visit pages, then use about:history's
    Remove and Forget, or clear the history in about:settings.
  - `bm-ext`, `search-ext`, `fav-ext`: bookmarks, `search.query`, the `_favicon/` endpoint (with `sites/fav-site`).
  - `csp-ext`: content scripts on a page with a strict CSP and Trusted Types (`sites/csp-site`, served by
    `tools/csp-server.py`).
  - `csp-page-ext`: "CSP page". The Content Security Policy an extension's own pages are served with.
    `test-webdriver-extensions.py` checks that `page.html` runs no inline script, handler, `eval`, WebAssembly or
    remote script, that `sandboxed.html` (a manifest `sandbox.pages` page) runs inline script with an opaque origin,
    and, from a copy whose manifest allows `'wasm-unsafe-eval'`, that the manifest's policy is used.
  - `host-ext`, `inject-ext`, `noperm-ext`: permission and host permission enforcement (`sites/perm-page`).
  - `iso-ext`, `war-ext`, `war-other-ext`: process isolation of extension frames and `web_accessible_resources`
    (`sites/iso-site`, `sites/war-site`, `sites/neg-site`). `test-webdriver-extensions.py` loads `war-ext`'s `nul/`
    files by paths that spell a NUL, '/' or '\' with percent-encoding, which must not reach `nul/hidden.txt`.
  - `nav-ext`: "Navigator". No permissions; `test-webdriver-extensions.py` opens URLs from its page with `tabs.create`,
    `tabs.update`, `windows.create` and `tabs.duplicate`, which must refuse `javascript:`, `about:` pages but
    `about:blank`, `file:` and other schemes, and other extensions' pages they don't make accessible to it.
  - `active-tab-ext`: `activeTab`. Its badge says every second whether it can script the active tab: "no" until its
    button is clicked, "yes" after, and "no" again once the tab goes to another origin.
  - `optional-ext`: optional permissions. Its popup asks for `history` and a host and gives them back;
    `tools/optional_permissions.py` drives the rest through WebDriver.
  - `cmd-ext`: `chrome.commands`. `Alt+Shift+K` (⌥⇧K on macOS) marks the tab through `activeTab`, `Alt+Shift+J` runs
    `_execute_action`, and a third command has no key. `page.html` lists the shortcuts and what the background page
    logged (also `COMMANDS ...` lines). `test-webdriver-extensions.py` uses it.
  - `notify-ext`: `chrome.notifications`. `page.html` has buttons for basic, list and progress notifications, an
    update and Clear all; the background page logs clicks and closings as `NOTIFY ...` lines. Needs the Qt UI (no
    notifications show headless).
  - `trust-ext`: "Trust". A target for the tests that send the browser extension messages with chosen fields, through
    `internals.sendExtensionIpcForTesting()`, as a renderer that lies would. Its content script runs on
    `http://127.0.0.1` only; its background answers messages and changes storage when asked, and `frame.html` may be
    embedded by any page. `test-webdriver-extensions.py` uses it.
  - `mv3-ext`: the APIs Manifest V3 extensions such as Bitwarden start with. Its service worker uses `importScripts()`
    and its name comes from `_locales/en`; `test-webdriver-extensions.py` runs its checks of `i18n`, `alarms`, `idle`,
    `offscreen`, `runtime.getContexts`, `contextMenus`, registered content scripts and CORS-free fetches in `page.html`.
    It also right-clicks a web page and chooses its menu items with `internals.activateExtensionContextMenuItem()`,
    and opens and closes a popup window with `windows.create`.
  - `idle-ext`: how a Manifest V3 background stops while idle and starts again. Its background logs each start and
    what it was told (`runtime.onSuspend`, `onInstalled`, alarms) to local storage, counts its starts in session
    storage, and answers messages and ports with that count. Messages set how long its `runtime.onSuspend` listener
    holds it (`{suspendHold: ms or "never"}`) and make it call an API every half second for a while (`{pollApi: ms}`).
    `test-webdriver-extensions.py` runs it with idle timeouts of 1, 2 and 0 seconds.
  - `upd-ext`: an extension with the Web Store's `update_url`, which `test-webdriver-extension-updates.py` packs at
    several versions and serves from a stand-in store; it records `runtime.onInstalled` and `onUpdateAvailable`.
  - `persistent-ext`, `event-page-ext`: a Manifest V2 background page, which keeps running, and an event page
    (`"persistent": false`), which stops while idle.
  - `xext-ext`: "Cross". Content scripts for `<all_urls>` in every frame, one in each world, with every host
    permission, `scripting`, `tabs` and `webNavigation`. `test-webdriver-extensions.py` checks that none of its scripts
    run in its own pages, in `war-ext`'s, in web pages those frame, or in `data:` documents, that `scripting` can't
    reach any extension's page and that `webNavigation.getAllFrames` leaves out other extensions' frames.
    `xext-bad-ext` ("Crossbad") names `chrome-extension://*/*` in its content script's matches and must fail to load.
  - `reg-ext`: "Registrar". Only `scripting`, with `http://127.0.0.1/*` as an optional host permission.
    `test-webdriver-extensions.py` registers content scripts for `<all_urls>` from its page, which must not run until
    the host is granted, and patterns that name extension pages or `data:`, which must be refused.
  - `key-ext`, `log-ext`, `diag-ext`: synthetic key events, content script `console.log`, general diagnostics.
  - `broken-ext` (invalid JSON), `bad-ext` (unsupported manifest version), `nothing-ext` (a manifest and nothing
    else): load failures and the about:extensions layout.
- `sites/`: the pages these extensions run on. Most expect to be served over HTTP from `sites/` as the root, for
  example `python3 -m http.server 8790 --bind 127.0.0.1 --directory sites`. `vimium-page` is the page for trying
  Vimium's keys (`j`/`k`, `f`, `o`, `/`, ...).
- `packages/`: packed versions of `mark-ext` and a minimal `tiny` extension for Install from File…: signed `.crx`
  files, one with a tampered payload, and `.zip` files with and without a top-level folder. The `.pem` files are
  throwaway keys made for these tests; they fix the extension IDs. `tiny.crx` is the one embedded in
  `TestExtensions.cpp`.
- `tools/`:
  - `drive.py`, `drive2.py` (run with `a`, then `b`), `drive3.py`, `drive4.py`, `shot.py`: WebDriver scripts for
    about:extensions. Run each as `python3 tools/drive.py <work dir>`. They copy the fixtures they change into the
    work directory, start a headless WebDriver from `Build/release` (or `$LADYBIRD_BIN_DIR`) and print what they
    see. `shot.py` saves screenshots into the work directory.
  - `probe.py --work <dir> --extension <dir> [--open <url or path>] [--eval <js>] [--background-eval <js>]`: loads a
    real extension headlessly and reports the browser's log, scripts' results and screenshots, to find the APIs it
    trips over.
  - `optional_permissions.py <work dir>`: checks `chrome.permissions` headlessly and prints PASS/FAIL per check.
  - `make_crx.py <folder> <key.pem> <out.crx>`: packs and signs a CRX3 file with `openssl`, printing the ID.
  - `fetch-vimium.sh [dir]`: clones Vimium at the commit that was tested (2.4.2).
  - `csp-server.py <root> <port>`: a static server that sends a strict CSP for `/csp-site/`.
  - `click.swift` (`swift tools/click.swift x y [right]`) and `press.applescript` (`osascript tools/press.applescript
    <button name>`): drive the Qt UI with real input on macOS. These take over the mouse and keyboard.

## Automated tests

- `Tests/LibWebView/test-webdriver-extensions.py` (run by CTest as `test-webdriver-extensions`) loads `mark-ext`,
  `msg-ext`, `cmd-ext`, `notify-ext`, `mv3-ext` and `idle-ext` through WebDriver: content scripts and turning an extension off on
  about:extensions (which closes its pages), WebDriver opening an extension's page while a web page can't, messages and
  ports between the extension's pages, reloading (also with a broken manifest) and removing an extension, Try Again for
  a broken folder, folders installed with Load Unpacked… (and forgetting a missing one), an extension staying off after
  a restart, keyboard commands and changing their shortcuts on `about:extensions#shortcuts`, and the checks
  `chrome.notifications` makes, the MV3 APIs `mv3-ext` uses, and `idle-ext`'s background stopping while idle and
  starting again for a message, a port and an alarm. With a timeout of 2 seconds it also times the stop (about 2 s
  after the last activity, never sooner), checks that events and API calls start the idle time again, that
  `runtime.onSuspend` holds it for 5 s at most and that an event meanwhile cancels the stop, and that a Manifest V2
  background page keeps running while an event page stops; with 0, that nothing stops.
- `TestLibWebView` has `TestExtensionContextMenus`, for which items a context menu shows and what a click does, and
  `TestExtensionBackgroundLifetimes`, for the idle timer and the events that start a background again.
- The `tools/drive*.py` scripts are covered by it now, apart from what needs a UI: Options opening a tab, and Load
  Unpacked… and Install from File… choosing a folder or file. Try those by hand in the Qt UI.
