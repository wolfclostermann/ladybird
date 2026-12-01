#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

# The browser's own pages, such as about:settings, talk to the browser through ladybird.sendMessage(), which changes its
# settings and extensions. Checks that nothing but the user gets a page to use that bridge: no javascript: URL runs in
# such a page, whoever navigates it to one.
# NB: This runs without --expose-internals-object, which would let script fake the user's input.

import argparse
import runpy
import subprocess
import tempfile
import time

from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))
extensions = runpy.run_path(str(Path(__file__).with_name("test-webdriver-extensions.py")))
Session = extensions["Session"]

WEB_UI_PAGES = ("about:settings", "about:extensions", "about:crashes")


# A javascript: URL that the address bar, WebDriver or an extension sends a page of the browser's does not run in it,
# nor one that the page navigates itself to.
def check_no_javascript_urls(session):
    for page in WEB_UI_PAGES:
        session.go(page)
        title = session.run("return document.title")
        session.go("javascript:document.title='PWNED';void 0")
        time.sleep(0.5)
        assert session.run("return [document.title, location.href]") == [title, page], f"a javascript: URL ran in {page}"

        session.run("location.href = \"javascript:document.title='PWNED';void 0\"")
        time.sleep(0.5)
        assert session.run("return document.title") == title, f"{page} ran a javascript: URL it navigated itself to"
    print("PASS: no javascript: URL runs in the browser's own pages")


def run_test(webdriver_binary):
    with tempfile.TemporaryDirectory() as directory:
        process, port = helpers["launch_webdriver"](webdriver_binary, "--headless", "--profile-path", directory)
        session = None
        try:
            session = Session(port, helpers["create_session"](port))
            check_no_javascript_urls(session)
        finally:
            try:
                if session is not None:
                    helpers["request"](port, "DELETE", f"/session/{session.id}")
            finally:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    run_test(parser.parse_args().webdriver_binary)
