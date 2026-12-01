#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

# The browser's own pages, such as about:settings, talk to the browser through ladybird.sendMessage(), which changes its
# settings and extensions. Checks that nothing but the user gets a page to use that bridge: no javascript: URL runs in
# such a page, whoever navigates it to one, and a web page that navigates to one gets no such page.
# NB: This runs without --expose-internals-object, which would let script fake the user's input.

import argparse
import http.server
import runpy
import subprocess
import tempfile
import threading
import time

from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))
extensions = runpy.run_path(str(Path(__file__).with_name("test-webdriver-extensions.py")))
Session = extensions["Session"]

WEB_UI_PAGES = ("about:settings", "about:extensions", "about:crashes")


PAGES = {
    "/": b"<!doctype html><title>web page</title>",
    "/meta-refresh": b'<!doctype html><title>meta refresh</title><meta http-equiv="refresh" content="0;url=about:settings">',
}


class WebPageHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = PAGES.get(self.path, PAGES["/"])
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format, *args):
        pass


# Whether the page has a working channel to the browser: about:settings answers loadCurrentSettings.
HAS_SETTINGS_BRIDGE = """
const done = arguments[0];
if (typeof ladybird === "undefined" || !ladybird.sendMessage)
    return done(false);
document.addEventListener("WebUIMessage", function listener(event) {
    if (event.detail.name !== "loadSettings") return;
    document.removeEventListener("WebUIMessage", listener);
    done(true);
});
ladybird.sendMessage("loadCurrentSettings");
setTimeout(() => done(false), 2000);
"""


def has_web_ui_bridge(session):
    return session.run("return typeof ladybird !== 'undefined' && !!ladybird.sendMessage")


# The page gets its channel once it has loaded.
def wait_for_web_ui_bridge(session, description):
    session.wait_for("return typeof ladybird !== 'undefined' && !!ladybird.sendMessage", lambda value: value is True, description)


# A web page that navigates to about:settings, by script, a new window or a meta refresh, or by way of a data: URL
# that does it, gets no settings page. One WebUI page may still link to another, and the user may go back to one.
def check_web_ui_only_for_the_user(session, web_page):
    original = session.request("GET", "/window")

    session.go(web_page)
    session.run("location.href = 'about:settings'")
    time.sleep(1)
    assert session.run("return location.href") == web_page, "a web page navigated itself to about:settings"

    session.go(web_page + "meta-refresh")
    time.sleep(1)
    assert session.run("return location.href") == web_page + "meta-refresh", "a meta refresh went to about:settings"

    session.go("data:text/html,<title>bounce</title><script>location.href='about:settings'</script>")
    time.sleep(1)
    assert session.run("return document.title") == "bounce", "a data: URL bounced to about:settings"

    session.go(web_page)
    handles = set(session.handles())
    session.run("window.open('about:settings')")
    time.sleep(1)
    for handle in set(session.handles()) - handles:
        session.switch_to(handle)
        assert session.run("return location.href") != "about:settings" and not has_web_ui_bridge(session), "window.open() opened about:settings"
        session.request("DELETE", "/window")
    session.switch_to(original)
    print("PASS: a web page that navigates to about:settings gets no settings page")

    # A link from one WebUI page to another works, and so does going back to one.
    session.go("about:crashes")
    session.click("#settings")
    session.wait_for("return location.href", lambda url: url == "about:settings#feedback", "about:settings")
    wait_for_web_ui_bridge(session, "the bridge of about:settings opened from about:crashes")
    assert session.run_async(HAS_SETTINGS_BRIDGE), "about:settings opened from about:crashes has no bridge"
    session.go(web_page)
    session.request("POST", "/back", {})
    session.wait_for("return location.href", lambda url: url == "about:settings#feedback", "going back to about:settings")
    wait_for_web_ui_bridge(session, "the bridge of about:settings after going back to it")
    assert session.run_async(HAS_SETTINGS_BRIDGE), "about:settings has no bridge after going back to it"
    session.run("location.href = 'about:extensions'")
    session.wait_for("return location.href", lambda url: url == "about:extensions", "about:extensions")
    wait_for_web_ui_bridge(session, "the bridge of about:extensions opened from about:settings")
    print("PASS: WebUI pages still link to each other, and the user may go back to one")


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
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), WebPageHandler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    web_page = f"http://127.0.0.1:{server.server_address[1]}/"
    with tempfile.TemporaryDirectory() as directory:
        process, port = helpers["launch_webdriver"](webdriver_binary, "--headless", "--profile-path", directory)
        session = None
        try:
            session = Session(port, helpers["create_session"](port))
            check_no_javascript_urls(session)
            check_web_ui_only_for_the_user(session, web_page)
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
                server.shutdown()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    run_test(parser.parse_args().webdriver_binary)
