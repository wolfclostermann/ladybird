# Extensions

This fork of Ladybird can run Chrome extensions (WebExtensions), such as Vimium and Bitwarden. Upstream Ladybird
doesn't support extensions yet, so everything described here is specific to this fork.

* [User Guide](UserGuide.md): installing, managing and using extensions.
* [How It Works](HowItWorks.md): the processes, APIs and code involved.
* [Security](Security.md): how extensions were added without weakening the browser, and the gaps that remain.
* [What Was Left Out](WhatWasLeftOut.md): features left out on purpose, and ones not done yet.

The working notes behind these pages are `EXTENSIONS_STATUS.md` (status, the security review and its outcome) and
`TODO.md` (the live to-do list), both at the top of the repository.

## Upstream Ladybird's plans

Upstream Ladybird intends to support extensions, but hasn't started:

* Its [FAQ](../FAQ.md) says there are open issues about supporting uBlock through extensions, alongside the built-in
  content blocker.
* In 2024 a core contributor said there were no plans beyond "we want extensions eventually", because "the focus for
  now is just on making the browser run the web well"
  ([#976](https://github.com/LadybirdBrowser/ladybird/issues/976#issuecomment-2269710093)).
* In November 2026 a maintainer opened a tracking issue,
  [Support web extensions (#16223)](https://github.com/LadybirdBrowser/ladybird/issues/16223). It collects the
  workflows users want (uBlock Origin, Bitwarden and other password managers, Vimium and userscripts among them) and
  the decisions still open: which manifest versions and which of Chrome's and Firefox's APIs to support, how
  extensions are isolated and given permissions, and how they are installed, updated and distributed.

This fork has already answered those questions one way: Chrome's APIs (`chrome.*`) and Manifest V2 and V3, Chromium's
permission model with some stricter rules, and installs from folders, files and the Chrome Web Store. It doesn't yet
cover upstream's first request, the full uBlock Origin, which needs the content-blocking APIs left out here.
