#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

# Loads unpacked extensions in a headless browser through WebDriver, opens pages, and reports what happened: the
# browser's log (errors from background and extension pages land there), JavaScript run in the pages, and screenshots.
# Meant for trying a real extension and seeing which APIs it trips over.
#
#   python3 tools/probe.py --work <dir> --extension <dir> [--extension <dir> ...]
#       [--open <url or extension-relative path>] [--eval <js>] [--background-eval <js>] [--wait <seconds>]
#
# A path given to --open that doesn't look like a URL is opened from the first extension, for example
# `--open popup/index.html`. --eval runs in the last opened page, --background-eval in the background page. Each
# script is run as the body of an async function whose result is printed. Screenshots of every opened page and the
# browser's log go into the work directory.

import argparse
import base64
import json
import os
import runpy
import subprocess
import sys
import time

from pathlib import Path

ROOT = Path(__file__).resolve().parents[4]
helpers = runpy.run_path(str(ROOT / "Tests" / "LibWebView" / "test-webdriver-delete-session.py"))


class Session:
    def __init__(self, port, session_id):
        self.port = port
        self.id = session_id

    def request(self, method, path, body=None):
        status, payload, raw = helpers["request"](self.port, method, f"/session/{self.id}{path}", body)
        if status != 200:
            raise RuntimeError(f"{method} {path} failed with HTTP {status}: {raw[:500]}")
        return payload["value"]

    def run_async(self, body):
        script = (
            "const done = arguments[arguments.length - 1];"
            f"(async () => {{ {body} }})().then("
            "value => done({ ok: true, value: value === undefined ? null : value }),"
            "error => done({ ok: false, value: String(error && error.stack || error) }));"
        )
        return self.request("POST", "/execute/async", {"script": script, "args": []})

    def go(self, url):
        self.request("POST", "/url", {"url": url})

    def new_tab(self):
        handle = self.request("POST", "/window/new", {"type": "tab"})["handle"]
        self.request("POST", "/window", {"handle": handle})
        return handle

    def switch_to(self, handle):
        self.request("POST", "/window", {"handle": handle})

    def url(self):
        return self.request("GET", "/url")


def extension_ids(session):
    session.go("about:extensions")
    deadline = time.monotonic() + 15
    while True:
        rows = session.request(
            "POST",
            "/execute/sync",
            {
                "script": "return [...document.querySelectorAll('.extension')].map(row => "
                "[row.querySelector('.extension-name')?.firstChild?.textContent, row.dataset.id])",
                "args": [],
            },
        )
        if rows or time.monotonic() > deadline:
            return rows
        time.sleep(0.2)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--work", required=True)
    parser.add_argument("--extension", action="append", required=True)
    parser.add_argument("--open", action="append", default=[])
    parser.add_argument("--eval", action="append", default=[])
    parser.add_argument("--background-eval", action="append", default=[])
    parser.add_argument("--background-eval-after", action="append", default=[], help="like --background-eval, after the pages open")
    parser.add_argument("--wait", type=float, default=3)
    parser.add_argument("--webdriver", default=str(ROOT / "Build" / "release" / "bin" / "Unofficial Ladybird with Extensions.app" / "Contents" / "MacOS" / "WebDriver"))
    parser.add_argument("--arg", action="append", default=[], help="extra argument for WebDriver")
    arguments = parser.parse_args()

    work = Path(arguments.work).resolve()
    work.mkdir(parents=True, exist_ok=True)
    log_path = work / "browser.log"
    log = open(log_path, "w+b")

    process, port = helpers["launch_webdriver"](
        arguments.webdriver,
        "--headless",
        f"--profile-path={work / 'profile'}",
        *(f"--load-extension={Path(extension).resolve()}" for extension in arguments.extension),
        *arguments.arg,
        output=log,
        stderr=subprocess.STDOUT,
    )
    session = Session(port, helpers["create_session"](port))
    try:
        ids = extension_ids(session)
        print("extensions:", json.dumps(ids))
        first_id = ids[0][1] if ids else None
        time.sleep(arguments.wait)

        def run_in_background(scripts, label):
            if not scripts:
                return
            current = session.request("GET", "/window")
            background = None
            for handle in session.request("GET", "/window/handles"):
                session.switch_to(handle)
                if "_generated_background_page" in session.url() or "background" in session.url():
                    background = handle
                    break
            if background is None:
                print("no background page among the window handles")
            else:
                for script in scripts:
                    print(f"{label}:", json.dumps(session.run_async(script))[:4000])
            session.switch_to(current)

        run_in_background(arguments.background_eval, "background eval")

        for index, target in enumerate(arguments.open):
            url = target if "://" in target or target.startswith("about:") else f"chrome-extension://{first_id}/{target}"
            session.new_tab()
            session.go(url)
            time.sleep(arguments.wait)
            shot = session.request("GET", "/screenshot")
            path = work / f"page-{index}.png"
            path.write_bytes(base64.b64decode(shot))
            print(f"opened {url} -> {path}")

        for script in arguments.eval:
            print("eval:", json.dumps(session.run_async(script))[:4000])

        run_in_background(arguments.background_eval_after, "background eval after")
    finally:
        try:
            helpers["request"](port, "DELETE", f"/session/{session.id}")
        except Exception:
            pass
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
        log.flush()
        os.fsync(log.fileno())
        print(f"browser log: {log_path}")


if __name__ == "__main__":
    sys.exit(main())
