# Extensions: User Guide

This fork of Ladybird runs Chrome extensions. It has been tested most with **Vimium 2.4.2** and **Bitwarden 2026.11**
(the Chrome builds of both), and is built to run other Manifest V2 and V3 Chrome extensions unchanged. Some APIs are
still missing (see [What Was Left Out](WhatWasLeftOut.md)), so not every extension will work.

## Opening the Extensions page

Everything to do with extensions starts at `about:extensions`. You can get there by:

* typing `about:extensions` in the address bar;
* choosing **Extensions** from the Ladybird menu or the File menu;
* clicking the puzzle-piece button in the toolbar and choosing **Manage Extensions**;
* opening `about:settings` → **Extensions** → **Manage extensions**.

## Installing an extension

There are three ways to install from `about:extensions`. Each shows a prompt that lists what the extension will be able
to do before anything is installed. The Install button turns on after a short pause, so a stray click or key press
can't approve it.

* **Add from Web Store…**: paste the link of an extension's page on `chromewebstore.google.com`, or just its ID.
  Ladybird downloads the extension from Google, checks its signature and installs it. Extensions installed this way
  are kept up to date.
* **Install from File…**: choose a packed extension, either a `.crx` file (CRX3 only) or a `.zip` archive. A `.crx`
  keeps the same ID it has in Chrome. A `.zip` gets a new ID each time it is installed, so installing the same `.zip`
  twice gives you two copies.
* **Load Unpacked…**: choose a folder containing an extension's `manifest.json`. This is the way to try an extension
  you are developing. Ladybird remembers the folder and loads it every time it starts. The install prompt is shown the
  first time a folder is loaded.

For development and testing you can also load a folder for a single session from the command line, without installing
it:

```
Ladybird --load-extension=/path/to/extension [--load-extension=/path/to/another] [url]
```

An extension loaded this way is listed on `about:extensions` while Ladybird runs with that option.

## Using extensions

* **Toolbar buttons.** Extensions with a toolbar button are listed in the extensions menu (the puzzle-piece button).
  New extensions start unpinned, as in Chrome. Pin one from the menu to give it its own button; drag pinned buttons to
  reorder them. Clicking a button opens the extension's popup, or tells the extension it was clicked.
* **Button menu.** Right-click a toolbar button (or use ⋮ in the extensions menu) for **Options**, **Pin**/**Unpin**,
  **Turn Off**, **Remove from Ladybird…** and **Manage Extensions**.
* **Page context menu.** Extensions can add their own items to the menu you get by right-clicking a page (Bitwarden's
  autofill items, for example).
* **Keyboard shortcuts.** Extensions can suggest shortcuts, such as Bitwarden's ⌘⇧L to autofill. To see, change or
  remove them, open `about:extensions` and choose **Keyboard Shortcuts**. Ladybird's own shortcuts (new tab, close tab
  and so on) can't be taken over. Extension shortcuts work while a page has the keyboard focus, not while you are typing
  in the address bar.
* **Notifications** from extensions appear as your system's notifications.

## Managing extensions

Each extension on `about:extensions` has:

* a switch to turn it on or off (an extension that is off stays off after a restart);
* **Options**, if the extension has an options page;
* **Reload**, which loads the extension again from its folder (useful while developing one);
* **Remove**, which uninstalls it and deletes everything it has stored. For an unpacked extension the folder itself is
  left alone;
* **Details**: its ID, version, where it came from, and whether its background page is running;
* **Allow access to file URLs**: off by default. Turn it on to let the extension work on local `file:` pages;
* **Allow in private windows**: off by default. Until you turn it on, the extension doesn't run in private windows and
  can't see private tabs;
* the optional permissions you have granted it, each with a **Remove** button to take it back.

Extensions that failed to load are listed separately, with the reason and a **Try Again** button.

## Permissions

An extension can only use what its manifest asks for. The install prompt lists those permissions, including which sites
it can read and change.

* **Optional permissions.** Some extensions ask for more later. Ladybird shows a prompt, and only when the request comes
  from something you did (a click or a key press). Deny is the default.
* **activeTab.** Some extensions ask only for access to the tab you are using. Clicking their toolbar button, or using
  one of their keyboard shortcuts, gives them access to that tab's page until it navigates to another site or closes.

## Updates

Extensions installed from the Chrome Web Store, or from a `.crx` whose manifest has an update URL, are checked for
updates every five hours. Choose **Check for Updates** on `about:extensions` to check now. Updates are installed when
the extension is idle or next reloads. If an update asks for more permissions than the extension has now, it waits on
`about:extensions` until you choose **Update and Allow**; the old version keeps running meanwhile.

Extensions installed from a `.zip` or a folder are never updated automatically. Install the newer version over them.

## Settings

`about:settings` → **Extensions** has a switch that keeps the puzzle-piece button in the toolbar even when no extensions
are installed (on by default).

## Where extensions keep their data

Everything lives in the `Extensions` folder of your Ladybird profile's data folder:

* `extensions.json`: which extensions are installed, turned on or off, pinned, their shortcuts and granted permissions;
* `<extension ID>/`: what each extension has stored (its `chrome.storage` data);
* `Packed/<extension ID>/`: the unpacked contents of extensions installed from the Web Store or a file;
* `Updates/`: downloaded updates waiting to be installed.

An extension loaded with `--load-extension` keeps its stored data when you stop using the option, so its settings are
there if you load it again. Only **Remove** deletes it.

## Command-line options

| Option | What it does |
|---|---|
| `--load-extension=<folder>` | Load an unpacked extension for this session. Can be given more than once. |
| `--extension-background-idle-timeout=<seconds>` | Stop idle background pages after this long (default 30). `0` keeps them running. Don't set it below about 15 for Bitwarden. |
| `--extension-web-store-url=<url>` | Download Web Store extensions and their updates from another server (for testing). |

`WebDriver` accepts the same three options and passes them on to Ladybird, for scripted tests.

## Troubleshooting

* **An extension doesn't do anything on a page.** Check that it has access to the site (the install prompt and
  **Details** say which sites), that it's turned on, and, for local files, that **Allow access to file URLs** is on.
  Extensions never run on Ladybird's own pages (`about:` pages) or on other extensions' pages.
* **It doesn't run in a private window.** Turn on **Allow in private windows** for it.
* **Messages from an extension.** Content scripts' `console.log` output, and errors from extensions, go to the terminal
  Ladybird was started from.
* **A web search from an extension fails** (Vimium's `o`, for example). Choose a search engine in `about:settings`;
  Ladybird has none by default.
