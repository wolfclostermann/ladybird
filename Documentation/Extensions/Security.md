# Extensions: Security

Extensions are powerful: they can read and change the pages you visit, open and close tabs, and read your history. So
extension support has to do two things: give each extension only what it was granted, and avoid giving web pages, or a
compromised renderer, a new way into the browser.

This page describes how that was approached. The finding-by-finding record is in section 4 of `EXTENSIONS_STATUS.md`
at the top of the repository.

## Starting points

* **No extensions, no change.** Almost every new code path checks whether any extension is loaded and returns early if
  not. A browser with no extensions exposes the same web-facing behaviour as upstream Ladybird. Even the WebAuthn
  interfaces that Bitwarden needs exist only while an extension is loaded (`[OnlyWithExtensions]`), so pages can't be
  fooled into thinking Ladybird supports passkeys by itself.
* **Follow Chromium, and be stricter where it costs nothing.** Matching Chromium's behaviour is what makes extensions
  work unchanged, and Chromium's model has been tested by attackers for years. Where a stricter rule breaks no
  extension that was tried, the stricter rule wins (see below).
* **Assume four kinds of attacker:** (A) a malicious web page; (B) a compromised WebContent process, which can send any
  IPC message it likes; (C) a malicious extension; (D) a malicious package or update server.

## How the work was done

1. The APIs were built first, to get Vimium and then Bitwarden working.
2. On 2026-12-01 an adversarial security review went through all the extension code (IPC entry points, the scheme,
   path handling, permission checks, process isolation, package parsing) looking for ways around the existing checks.
   It found three critical, three high and five medium issues, and about fifteen lesser ones. Several were reproduced
   with working proofs of concept.
3. A fix plan of 79 commits followed. Each fix came with a test that failed before it, and design choices were recorded
   as decisions (D1–D25) before work started. Real extensions (Vimium and Bitwarden against a local Vaultwarden server)
   were run as gates before merging the riskier changes.
4. Fifteen checks that need real input in the Qt UI (prompts, toolbar buttons, keyboard shortcuts, context menus, how
   extension-supplied text is shown) were done by hand on 2026-12-02. All passed after one fix.

## The model

Each rule below is enforced in one place that every caller goes through, so a new API can't forget the check.

### Hub decides who is calling

The renderer is never trusted to say which extension it speaks for, or whether it is a content script or an extension
page. Every API call, event, reply, port and script injection names its document. Hub looks that document up among
the ones the calling process actually hosts, then decides from its own records what the document is:

* one of the extension's own pages, if it has the extension's origin and the process is allowed to speak for that
  extension; or
* a content script, if the extension's content scripts match the document or the extension injected a script into it.

Content scripts get only messaging and storage, as in Chrome. Events go only to the contexts Hub picks, and only the
recipient may answer.

### Extension pages get processes of their own

Extension documents never share a process with web pages, whether or not site isolation is on. Only such a process may
call the full API for its extension or read its files. Without this, a web frame inside a popup could have read every
file of the extension.

### Navigations say who started them

When an extension opens or navigates a tab, the navigation is marked as coming from the extension, not from the
browser's own UI. Extensions can't navigate to `javascript:` URLs, Ladybird's own pages (`about:settings`,
`about:extensions` and so on), external protocols, or `file:` URLs unless the user has allowed it. A linter
(`Meta/Linters/check_extension_navigations.py`) makes sure new code goes through the same path.

### Privileged actions need real user input

Permission prompts, opening links in new tabs from a script's click, and the like need a gesture that Hub recorded for
input it delivered itself. A renderer can't invent one. A key press opens at most one link tab.

### One rule for where scripts may run

Content scripts, `scripting.executeScript`, host permissions and `activeTab` all use the same match-pattern code and
the same injection rules, in both processes. Patterns match only `http`, `https`, `ws`, `wss` and `file` URLs. No
extension's scripts run in another extension's pages, and `file:` pages need the user's per-extension switch.

### One way to open extension files

All extension files are opened by one function in Hub, which refuses paths that try to escape the extension's folder,
never serves `_metadata/`, checks `web_accessible_resources` against the real file name, and attaches the extension's
Content-Security-Policy to its pages.

### One install decision

Installs, updates, reloads and re-enabling all go through `decide_install()`:

* An extension's ID comes only from something that proves it: a `.crx` signature, a fresh random ID for each `.zip`,
  or the folder path for Load Unpacked. Without this, a `.zip` could take over another extension's ID and its data.
* Downgrades are refused.
* A native prompt lists what the extension may do before it is installed, and before an update that asks for more.
  Update approvals are tied to the exact version and file.
* Folders are swapped atomically, so an interrupted install can't leave half an extension.

### Isolated worlds stay isolated

The review found many ways a JavaScript value could cross from a page's world into an extension's world: event
objects, callback arguments, promise results, `window.opener`, frames, `onerror` handlers. Values that cross worlds are
now re-created in the receiving world, with a check at every generated binding as a backstop. A build option,
`LIBWEB_STRICT_CROSS_WORLD=ON`, turns any missed case into a crash so tests catch it.

### Renderers are held to what they could honestly report

A renderer that reports an impossible history URL, or sends extension IPC it couldn't honestly send, is killed.
Test-only IPC works only in test mode.

### Extension-supplied text is shown as plain text

Names, titles and menu items come from the extension and could contain markup. They are cleaned in LibWebView and shown
as plain text in Qt, so an extension can't put links or formatting into the browser's own prompts and menus. A linter
(`Meta/Linters/check_extension_text_in_qt.py`) checks new Qt code.

### Private browsing is opt-in

An extension doesn't run in private windows until the user allows it. Until then, private tabs' processes aren't told
about the extension, and its APIs can't list or act on private tabs.

## Stricter than Chromium

* No content scripts or `executeScript` in `data:` frames, or in sandboxed `about:blank` frames.
* `scripting.executeScript` and `insertCSS` into the extension's own pages are refused.
* `file:` access is off for every extension until the user turns it on, including unpacked ones (Chromium allows it
  for those by default).
* A manifest `key` sets an unpacked folder's ID only with `--load-extension`; a `.zip` gets a fresh ID on every
  install.
* Extensions can't open Ladybird's own settings pages, or `mailto:`, `tel:` and other external protocols, through the
  tabs API.
* Unsafe sources in a Manifest V2 extension's Content-Security-Policy are dropped with a warning.

## Known gaps and accepted risks

* **Tab IDs are shared across normal and private tabs.** An extension not allowed in private windows can't see private
  tabs, but a gap in the tab IDs it sees tells it that some were opened. Chromium keeps separate ID spaces only per
  profile, so this is close to its behaviour, but not the same.
* **Frame IDs are derived from document IDs** rather than kept in a table Hub owns, and `webNavigation.getAllFrames`
  reports what Hub knows at the time of the call.
* **No Content-Security-Policy for extension workers.** Workers can't load extension files yet. When they can, they
  need the policy too.
* **WebAuthn interfaces reveal that an extension is installed.** They exist only while one is loaded (accepted, D8).
  Exposing them always would make sites think Ladybird supports passkeys when it doesn't.
* **Installing is a trust decision.** Any validly self-signed `.crx` installs after the prompt. Web Store downloads are
  trusted through TLS to Google rather than through Google's own signature.
* **Testing gaps.** A Bitwarden autofill test fails intermittently, about one run in four to eight, for an unknown
  reason. WebDriver key presses don't count as real input for opening link tabs, so tests send keys through the UI
  process instead.
