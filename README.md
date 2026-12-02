# Ladybird

## Unofficial Ladybird with Extension Support

> [!NOTE]
> This is an unofficial fork of the Ladybird browser. No endorsement or permission, formal or informal, has been given or sought from the official maintainers.
>
> Use with caution and don't bug the official maintainers about any issues you may have. They are not affiliated with this fork.

_Ladybird is shaping up to be a fantastic browser and I've found it to be surprisingly usable, even on complex sites that often exhibit issues in less-mainstream browsers. However, to be truly useful for me, a browser has to support extensions, at the very least for a password manager._

_The Ladybird maintainers are [planning extension support](https://github.com/LadybirdBrowser/ladybird/issues/16223), but work is in the early planning stage. To the best of my knowledge, implementation hasn't yet started._

_As such, I fired up Claude and set about adding extension support. Where possible, I have left the core codebase alone. The implementation is based on how Chrome implements extensions, and is intended to be fully compatible where possible without compromising security or substantially changing the core code._

_It has **only** been tested with Bitwarden and Vimium, which are the two extensions I require. Other extensions may have issues and adblockers will not work at all._

> [!CAUTION]
> This work has been carried out by a well-intentioned idiot with no prior browser development experience, using Claude Opus 5.5. Every effort has been made to maintain the security of the original codebase but USE AT YOUR OWN RISK!

See the [extension documentation](Documentation/Extensions/README.md) for the
[user guide](Documentation/Extensions/UserGuide.md), [how it works](Documentation/Extensions/HowItWorks.md),
[security](Documentation/Extensions/Security.md) and [what was left out](Documentation/Extensions/WhatWasLeftOut.md).

## About Ladybird

[Ladybird](https://ladybird.org) is a truly independent web browser, using a novel engine based on web standards.

> [!IMPORTANT]
> Ladybird is in a pre-alpha state, and only suitable for use by developers
>

## Features

We aim to build a complete, usable browser for the modern web.

Ladybird uses a [multi-process architecture](Documentation/ProcessArchitecture.md) with a main UI process,
WebContent renderer processes, and helper processes for tasks such as networking, image decoding, compositing and media.

Documents from different sites run in separate renderer processes, each sandboxed from the rest of the system.
Image decoding and network connections are done out of process, separately for each site, to be more robust against
malicious content.

At the moment, many core library support components are inherited from SerenityOS:

- LibWeb: Web rendering engine
- LibJS: JavaScript engine
- LibWasm: WebAssembly implementation
- LibCrypto/LibTLS: Cryptography primitives and Transport Layer Security
- LibHTTP: HTTP/1.1 client
- LibGfx: 2D Graphics Library, Image Decoding and Rendering
- LibUnicode: Unicode and locale support
- LibMedia: Audio and video playback
- LibCore: Event loop, OS abstraction layer
- LibIPC: Inter-process communication

## How do I build and run this?

See [build instructions](Documentation/BuildInstructionsLadybird.md) for information on how to build Ladybird.

Ladybird runs on Linux, macOS, Windows (with WSL2), and many other \*Nixes.

## How do I read the documentation?

Code-related documentation can be found in the [documentation](Documentation/) folder.

## Get in touch and participate!

Join [our Discord server](https://discord.gg/nvfjVJ4Svh) to participate in issue and development discussions.

Please read [Getting involved with Ladybird](Documentation/GettingStartedContributing.md) if you're new to Ladybird and want to help.

Before opening an issue, please see the [issue policy](CONTRIBUTING.md#issue-policy) and the [detailed issue-reporting guidelines](ISSUES.md).

The project participation guidelines can be found in [`CONTRIBUTING.md`](CONTRIBUTING.md).

## License

Ladybird is licensed under a 2-clause BSD license.
