# Extensions: What Was Left Out

Some things were left out on purpose. Others just haven't been done yet. This page lists both. The live to-do list is
`TODO.md` at the top of the repository.

## Left out on purpose

* **Ad blocking APIs (`declarativeNetRequest`, `webRequest`).** These exist mainly for ad blockers, and ad blocking
  isn't planned here. Ladybird already has a built-in content blocker. The `webRequest` events exist, so extensions
  that register listeners still load, but they never fire. Requests don't pass through the browser process, so making
  them fire would be a large change. Bitwarden uses `webRequest` only to read sites' Permissions-Policy for passkeys,
  and works without it.
* **Extensions on Ladybird's own pages.** Content scripts and `scripting` never run on `about:` pages or on other
  extensions' pages, and extensions can't open `about:settings` or `about:extensions` through the tabs API.
* **Taking over Ladybird's own shortcuts.** Extension shortcuts can't replace Ladybird's reserved shortcuts, such as new
  tab. This keeps Ladybird's own decisions where they differ from Chromium.
* **Global shortcuts.** `commands` with `global: true` (shortcuts that work while Ladybird isn't focused) aren't
  supported.
* **CRX2 packages.** Only CRX3 `.crx` files install, as in current Chromium.
* **Requiring Google's signature.** Chromium installs `.crx` files from outside the Web Store only in special setups.
  Here, any validly self-signed `.crx` installs after the prompt.
* **Disabling an extension whose update asks for more.** Chromium turns such an extension off until the user approves.
  Here the old version keeps running, and the update waits on `about:extensions` for **Update and Allow**.
* **A dedicated extension process type.** Background pages run in hidden views, in ordinary WebContent processes kept
  apart from web content, rather than in a separate kind of process.
* **Several rules stricter than Chromium's.** They are listed in [Security](Security.md#stricter-than-chromium).
* **Upstreaming, so far.** None of this has been offered to upstream Ladybird. Upstream wants extensions too: it
  opened a tracking issue in November 2026 ([#16223](https://github.com/LadybirdBrowser/ladybird/issues/16223)) whose
  open questions include which of Chrome's and Firefox's APIs to support. This fork chose Chrome's alone, and its code
  touches core engine code (origins, CSP, Fetch, style) in ways upstream may not want. See
  [Upstream Ladybird's plans](README.md#upstream-ladybirds-plans).

## Not done yet

### Install prompt

* The Install button turns on after 1 second; it should wait longer, and the permission and update prompts should use
  the same delay.
* Installing the same `.zip` twice gives two copies. The prompt should say that one is already installed and offer to
  replace it.

### APIs

* **A `browser.*` namespace** (Firefox's name for the APIs). Only `chrome.*` exists, so Firefox-only extensions won't
  work.
* **Bookmarks** are read-only. Extensions can't add, change or remove them.
* **History:** no `addUrl`, `deleteUrl`, `deleteRange`, `deleteAll` or `getVisits`. Search and the events work.
* **`contextMenus`:** no `frame` context, no items on the toolbar button's own menu, no icons.
* **`alarms`** are kept in memory, so they're lost when Ladybird restarts.
* **`idle`** knows the real idle time and screen lock on macOS only.
* **`notifications`:** no icons, images or buttons. List items and progress are shown as text. Nothing shows in
  headless mode.
* **`commands`** work only while a page has the keyboard focus, not in the address bar or a popup.
* **Manifest V3 service workers** run as background pages. They have a `document`, and no `self.registration`,
  `clients` or `install`/`activate` events.
* **Background pages:** `runtime.getBackgroundPage()` isn't implemented, and WebSocket traffic doesn't keep a background
  running (Chromium 116 does). `--extension-background-idle-timeout=0` keeps backgrounds running for extensions that
  need it.
* **Native messaging**, `chrome.privacy` and `chrome.extension.getViews` aren't implemented.

### Windows

As far as extensions know, most tabs live in one window (id 1). Windows created with `windows.create` are separate,
but:

* `tabs.move` can't move a tab to another window, and `tabs.onAttached`/`onDetached` never fire.
* `windows.create` opens only the first of several URLs, and can't move an existing tab into the new window (Vimium's
  `W`).

### Smaller gaps

* `search.query` fails until a search engine is chosen in `about:settings`. Ladybird has none by default.
* `_favicon/` has no default icon for pages without one, and no HiDPI sizes.
* `sessions`: a closed window lists only the tab that was active in it, and `restore` doesn't report the new tabs' IDs.
* A `runtime.onMessage` listener that returns `true` and never responds leaves the sender waiting. Chromium fails the
  call once the page goes away.
* Content-script CSS cascades as a user style sheet, not as an author one as in Chrome. This changes how `!important`
  and specificity interact with the page's own styles.
* Toolbar buttons don't show in the collapsed rail of the sidebar layouts.
* Extensions installed from a `.zip` or a folder are never updated automatically.
* Nothing cleans up the stored data of extensions that were loaded with `--load-extension` and then dropped. Only
  **Remove** deletes it.

### Security follow-ups

The known gaps are listed in [Security](Security.md#known-gaps-and-accepted-risks).
