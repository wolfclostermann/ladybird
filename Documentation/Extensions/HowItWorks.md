# Extensions: How It Works

This page explains how extension support fits into Ladybird's [process architecture](../ProcessArchitecture.md). It's
meant for people working on the code. For how to use extensions, see the [User Guide](UserGuide.md).

## The aim

Run existing Chrome extensions unchanged by implementing the real `chrome.*` APIs and copying Chromium's observable
behaviour: the `chrome-extension://<id>/` scheme, Chromium's extension IDs, its origins and its API shapes. Where
Chromium and Firefox differ, the code follows Chromium unless there is a security reason not to (see
[Security](Security.md)).

WebExtensions has no finished specification, so most of this code is marked `AD-HOC:` or `INTEROP:` and links to
Chrome's developer documentation rather than to spec steps.

## Where each part runs

```
   UI (Qt)                     toolbar buttons, popups, extensions menu, context menu items, prompts
     |
    Hub                        ExtensionHost: every API call, every event, all extension state
     |
     +-- WebContent (web page)          content scripts in isolated worlds
     +-- WebContent (extension pages)   background page, popup, options page, extension frames
```

* **Hub** (the browser process) holds everything that matters: which extensions are loaded, their permissions,
  storage, alarms, context menu items, toolbar button state, ports and so on. Every `chrome.*` call is carried out
  there, and every event starts there. The code is in `Libraries/LibWebView/`, mainly `ExtensionHost.cpp`.
* **WebContent** processes run extension JavaScript. A web page's process runs the content scripts that match it; the
  extension's own pages (background, popup, options, frames such as Vimium's Vomnibar) run in processes of their own
  that never host web pages. The renderer side is in `Libraries/LibWeb/Extensions/`.
* **UI** draws what the user sees: the toolbar buttons and their badges, popups, the extensions menu, extension items
  in context menus, notifications and the install and permission prompts. It talks to Hub over
  `Services/Hub/HubServer.ipc` and `HubClient.ipc`.

Code shared by both sides (match patterns, frame IDs, the injection rules, web-accessible resources, extension CSP) is
in `Libraries/LibWebCommon/Extensions/`, because LibWebView doesn't link LibWeb.

## Loading and installing

`Libraries/LibWebView/Extensions.cpp` reads an extension folder: `manifest.json`, `_locales/` for localized names, and
the icons. It works out the extension's ID the way Chromium does: from the public key of a `.crx`, from the folder's
path for an unpacked extension, or from the manifest's `key` for `--load-extension` folders.

Every install goes through one function, `decide_install()` in `ExtensionInstaller.cpp`. That covers Load Unpacked…,
Install from File…, Web Store downloads, updates, reloads, turning an extension back on and Try Again. It checks the
ID, refuses downgrades, shows the native prompt and swaps folders atomically.

* `ExtensionPackage.cpp` reads `.crx` (CRX3) files and `.zip` archives, checks `.crx` signatures and unpacks them into
  `<profile data>/Extensions/Packed/<id>/`.
* `ExtensionUpdater.cpp` downloads from the Chrome Web Store and checks for updates using Chromium's update2 protocol.
* `ExtensionRecords.cpp` keeps `extensions.json`: what is installed, on or off, pinned, its shortcuts and its granted
  permissions.

## The `chrome-extension:` scheme

`chrome-extension://<id>/` URLs get a tuple origin of their own per extension (`LibURL/Rust/src/origin.rs`) and count
as secure contexts. The renderer never reads extension files from disk. It asks Hub, which opens the file through a
single function, `open_extension_resource()`, and passes the file back. That function:

* refuses paths that try to leave the extension's folder (encoded separators, NUL bytes, symlinks, hard links), and
  never serves `_metadata/`;
* lets web pages load only the files the manifest lists in `web_accessible_resources`, and only for the sites it
  allows;
* attaches the Content-Security-Policy for extension pages (the manifest's policy plus Chromium's minimum).

A web page's own Content-Security-Policy doesn't block the web-accessible resources it embeds, so Vimium's frames load
on sites with strict policies, as in Chrome.

## Content scripts and isolated worlds

`Libraries/LibWeb/Extensions/ContentScripts.cpp` decides which content scripts and stylesheets match each document,
and runs them at `document_start`, `document_end` or `document_idle`.

Each extension's content scripts run in an **isolated world**: they share the page's DOM but have their own JavaScript
globals, so the page can't see or tamper with the extension's variables, and the extension doesn't see the page's.
`MAIN`-world scripts (from `scripting.executeScript` and registered content scripts) run in the page's own world.
Values passed between worlds are re-created in the receiving world, never shared (`Bindings/CrossWorld.h`).

Content scripts are exempt from the page's Trusted Types and inline-style CSP rules, as in Chromium; that is what makes
Vimium work on strict sites. Their CSS joins the document's user style sheet.

## Extension pages and background pages

An extension's background runs as a page in a hidden view that Hub owns, for both Manifest V2 background pages and
Manifest V3 service workers. A V3 "service worker" is a page with a `document`, as in Firefox; `importScripts()` works
in a classic one and `import` in a module one.

Manifest V3 backgrounds and Manifest V2 event pages stop after 30 seconds of inactivity
(`ExtensionBackgroundLifetimes.cpp`). The page tells Hub which events it listens for; when one of those events
arrives, Hub starts the page again and delivers the event once it has loaded. State kept in Hub (`storage.session`,
alarms, context menu items, toolbar button state, registered content scripts) survives a stop.

Popups, options pages and pages opened in tabs are ordinary top-level documents with the extension's origin.

## API calls and events

Each extension context gets a `chrome` object built by `Libraries/LibWeb/Extensions/ExtensionContext.cpp`. Namespaces
the extension has no permission for are left out. Calls go to Hub over IPC:

```
extension JS ──chrome.tabs.query()──> WebContent ──did_call_extension_api──> Hub (ExtensionHost::call)
                                                                                  │
extension JS <──── promise resolves ───── WebContent <──complete_extension_api_call─┘
```

Events run the other way: Hub picks which contexts should receive an event (`dispatch_extension_event`), and only
those may reply (`did_finish_extension_event`). Messaging (`runtime.sendMessage`, `tabs.sendMessage`) and ports
(`runtime.connect`, `tabs.connect`) are relayed by Hub between the two ends it recorded.

Hub never trusts the renderer's word about who is calling. Each call names its document, and Hub decides from its own
records whether that document is one of the extension's pages, a content script it injected, or neither. See
[Security](Security.md).

## Which APIs exist

| Area | APIs |
|---|---|
| Runtime and messaging | `runtime` (messages, ports, `onInstalled`, `onStartup`, `onSuspend`, `getContexts`, `reload`, `requestUpdateCheck`), `i18n`, `management.getSelf` |
| Storage | `storage.local`, `storage.sync` (kept locally), `storage.session` |
| Tabs and windows | `tabs` (including `move`, `pinned`, zoom, `connect`), `windows`, `sessions`, `webNavigation` |
| Scripting | `scripting` (`executeScript`, `insertCSS`, `removeCSS`, registered content scripts), `ISOLATED` and `MAIN` worlds |
| Browser data | `history` (`search`, `onVisited`, `onVisitRemoved`), `bookmarks` (read-only), `search.query`, `_favicon/` |
| UI | `action` (buttons, badges, popups, `openPopup`), `contextMenus`, `commands`, `notifications` |
| Background work | `alarms`, `idle`, `offscreen` |
| Permissions | `permissions` (optional permissions with a prompt), `activeTab` |

Some of these are incomplete; see [What Was Left Out](WhatWasLeftOut.md).

## Testing

* Unit tests: `TestLibWebView --suite TestExtensions` (and the other `TestExtension*` suites), `TestLibWeb --suite
  TestExtensionMatchPatterns` and `TestExtensionInjectionPolicy`.
* Isolated-world tests: `Tests/LibWeb/Text/input/isolated-worlds/`.
* WebDriver tests (run by CTest): `Tests/LibWebView/test-webdriver-extensions.py` and
  `test-webdriver-extension-updates.py`.
* Test extensions and pages are in `Tests/LibWebView/Extensions/` (see its README); `tools/fetch-vimium.sh` there
  fetches Vimium 2.4.2.
* Linters: `Meta/Linters/check_extension_navigations.py` and `check_extension_text_in_qt.py`, both run by
  `Meta/lint-ci.sh`.

`--expose-internals-object` fakes user activation, so a test that passes with it doesn't prove that clipboard access,
new tabs or permission prompts work with real input.

## Code map

| Path | What's there |
|---|---|
| `Libraries/LibWebView/ExtensionHost.{h,cpp}` | Every API call and event, in Hub |
| `Libraries/LibWebView/Extensions.{h,cpp}` | Loading, IDs, host access, file access |
| `Libraries/LibWebView/ExtensionInstaller.*`, `ExtensionPackage.*`, `ExtensionUpdater.*`, `ExtensionRecords.*` | Installs, packages, updates, saved state |
| `Libraries/LibWebView/ExtensionActions.*`, `ExtensionContextMenus.*`, `ExtensionAlarms.*`, `ExtensionIdle.*` | State for toolbar buttons, context menus, alarms, idle |
| `Libraries/LibWebView/ExtensionBackgroundLifetimes.*` | Stopping and restarting idle background pages |
| `Libraries/LibWebView/ExtensionNavigation.*` | Which navigations an extension may start |
| `Libraries/LibWeb/Extensions/` | Content scripts and the `chrome.*` JavaScript surface |
| `Libraries/LibWebCommon/Extensions/` | Match patterns, frame IDs, injection rules, web-accessible resources, CSP |
| `Libraries/LibWebView/WebUI/ExtensionsUI.*`, `Base/res/ladybird/about-pages/extensions.html` | `about:extensions` |
| `UI/Qt/` | Toolbar buttons, popups, menus and prompts |
