#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

# Loads some of the extensions in Extensions/extensions/ through WebDriver and checks what they do: content scripts run
# and stop when the extension is turned off on about:extensions, the browser opens the extension's own pages while a
# web page can't, messages and ports reach every page of the extension, and keyboard shortcuts run an extension's
# commands and can be changed on about:extensions. It also drives the rest of about:extensions: Reload, Remove, Try
# Again for a folder that couldn't be loaded, and folders installed with Load Unpacked…. Options, Load Unpacked… and
# Install from File… open a tab or ask for a file, which a browser without a UI can't, so they are tried by hand.

import argparse
import contextlib
import http.server
import json
import re
import runpy
import shutil
import subprocess
import tempfile
import threading
import time
import urllib.parse

from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))
EXTENSIONS = Path(__file__).parent / "Extensions" / "extensions"

WEB_PAGE = b"<!doctype html><title>web page</title><p>A page for content scripts"


# A button whose click handler dispatches 8 synthetic ctrl/cmd-clicks on links to open in new tabs.
CTRL_CLICKS_PAGE = b"""<!doctype html><title>ctrl-clicks</title><button id="go">go</button><script>
document.getElementById("go").addEventListener("click", () => {
    for (let i = 0; i < 8; i++) {
        const link = document.createElement("a");
        link.href = "/opened-" + i;
        link.target = "_blank";
        document.body.append(link);
        link.dispatchEvent(new MouseEvent("click", { bubbles: true, cancelable: true, ctrlKey: true, metaKey: true }));
    }
});
</script>"""

# Frames whose first document, about:blank, Frames's content script calls from: one the content script creates at
# document_start, one the parser inserts, one a page script creates, and a srcdoc frame, whose about:srcdoc calls too.
# A page that tries every value a content script hands it for a way into the content script's world: through the
# constructor of any function of that world, it would compile code there, which can reach the extension's chrome.
LEAK_PAGE = b"""<!doctype html><title>leak</title><body><script>
window.leakResults = [];
function tryLeak(label, value) {
    let result;
    try {
        if (!value || (typeof value !== "object" && typeof value !== "function")) {
            result = "no object";
        } else if (value.constructor.constructor === Function) {
            result = "the page's own";
        } else {
            const chrome = value.constructor.constructor("return typeof chrome === 'undefined' ? null : chrome")();
            result = chrome ? `LEAK of ${chrome.runtime.id}` : "LEAK of another realm";
        }
    } catch (error) {
        result = `error ${error}`;
    }
    leakResults.push(`${label}: ${result}`);
}
document.addEventListener("cs-ready", event => tryLeak("CustomEvent.detail", event.detail));
window.addEventListener("message", event => tryLeak("MessageEvent.data", event.data));
window.addEventListener("error", event => tryLeak("ErrorEvent.error", event.error));
window.addEventListener("unhandledrejection", event => {
    tryLeak("PromiseRejectionEvent.promise", event.promise);
    tryLeak("PromiseRejectionEvent.reason", event.reason);
});
</script>"""

FRAMES_PAGE = b"""<!doctype html><title>frames</title>
<iframe name="parser" src="about:blank"></iframe>
<iframe name="srcdoc" srcdoc="<p>srcdoc"></iframe>
<script>
const frame = document.createElement("iframe");
frame.name = "script";
document.body.append(frame);
</script>"""


# A page that frames each URL its query names as src.
def embedding_page(query):
    frames = "".join(f'<iframe src="{src}"></iframe>' for src in urllib.parse.parse_qs(query).get("src", []))
    return f"<!doctype html><title>embeds</title>{frames}".encode()


class WebPageHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        path, _, query = self.path.partition("?")
        body = embedding_page(query) if path == "/embed" else {"/ctrl-clicks": CTRL_CLICKS_PAGE, "/frames": FRAMES_PAGE, "/leak": LEAK_PAGE}.get(self.path, WEB_PAGE)
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format, *args):
        pass


class Session:
    def __init__(self, port, session_id):
        self.port = port
        self.id = session_id

    def request(self, method, path, body=None):
        status, payload, raw = helpers["request"](self.port, method, f"/session/{self.id}{path}", body)
        assert status == 200, f"{method} {path} failed with HTTP {status}: {raw}"
        return payload["value"]

    def run(self, script, *args):
        return self.request("POST", "/execute/sync", {"script": script, "args": list(args)})

    # Runs script from a click in the page, as a page of the browser's own, such as about:extensions, changes what only
    # the user may change only in answer to the user's input.
    def user_run(self, script, *args):
        helpers["click_to_run"](self.port, self.id, script, args)

    # Runs script with a callback as its last argument, which it calls with the result.
    def run_async(self, script, *args):
        return self.request("POST", "/execute/async", {"script": script, "args": list(args)})

    def go(self, url):
        self.request("POST", "/url", {"url": url})

    def new_tab(self):
        handle = self.request("POST", "/window/new", {"type": "tab"})["handle"]
        self.request("POST", "/window", {"handle": handle})
        return handle

    def switch_to(self, handle):
        self.request("POST", "/window", {"handle": handle})

    # Clicks an element as the user would, which lets the page do what needs a click, such as opening a tab.
    def click(self, css):
        element = self.request("POST", "/element", {"using": "css selector", "value": css})
        self.request("POST", f"/element/{next(iter(element.values()))}/click", {})

    def handles(self):
        return self.request("GET", "/window/handles")

    # Waits for script to return what is_done accepts, and returns that.
    def wait_for(self, script, is_done, description):
        deadline = time.monotonic() + helpers["EVENT_TIMEOUT_SECONDS"]
        while True:
            value = self.run(script)
            if is_done(value):
                return value
            if time.monotonic() >= deadline:
                raise AssertionError(f"Timed out waiting for {description}; last saw {value!r}")
            time.sleep(0.1)


# Messages an extension page sends, answered with their response or "error <message>".
SEND_MESSAGE = """
const [message, done] = arguments;
chrome.runtime.sendMessage(message).then(
    response => done(response === undefined ? "undefined" : response),
    error => done("error " + error.message));
"""

# Opens a port from an extension page, posts a message on it, and collects the replies for a while.
CONNECT_AND_POST = """
const [name, message, done] = arguments;
const port = chrome.runtime.connect({ name });
const replies = [];
port.onMessage.addListener(reply => replies.push(reply));
port.onDisconnect.addListener(() => replies.push("disconnected " + chrome.runtime.lastError?.message));
port.postMessage(message);
setTimeout(() => { port.disconnect(); done(replies.sort()); }, 1000);
"""


# A button on an extension page that asks for window.wanted with permissions.request when clicked, and logs the answer.
REQUEST_BUTTON = """
window.log = [];
window.wanted = {};
const button = document.createElement("button");
button.id = "test-request";
button.textContent = "Request";
button.addEventListener("click", () => {
    const wanted = window.wanted;
    chrome.permissions.request(wanted).then(
        granted => window.log.push({ granted }),
        error => window.log.push({ error: error.message }));
});
document.body.append(button);
"""

# Asks with permissions.request from script alone, with the page's own check of user activation made to say yes.
REQUEST_WITH_FORGED_ACTIVATION = """
const [wanted, done] = arguments;
Object.defineProperty(UserActivation.prototype, "isActive", { get: () => true, configurable: true });
chrome.permissions.request(wanted).then(granted => done({ granted }), error => done({ error: error.message }));
"""

GESTURE_ERROR = {"error": "This function must be called during a user gesture"}


def click_request(session, wanted, count):
    session.run("window.wanted = arguments[0]", wanted)
    session.click("#test-request")
    return session.wait_for("return window.log", lambda log: len(log) >= count, f"{count} answers to permissions.request")[count - 1]


# permissions.request asks the user only after their own click, which the UI process saw itself: what the extension's
# page says of its activation counts for nothing, nor does the internals object's.
def check_permissions_request_needs_ui_gesture(webdriver_binary, work):
    for arguments in ((), ("--expose-internals-object",)):
        with browser(webdriver_binary, work, ("optional-ext",), *arguments) as session:
            extension_id = extension_ids(session, 1)["optional"]
            session.go(f"chrome-extension://{extension_id}/popup.html")
            history = {"permissions": ["history"]}
            assert session.run_async(REQUEST_WITH_FORGED_ACTIVATION, history) == GESTURE_ERROR
            # Even for what it holds already, as Chromium checks the gesture first.
            assert session.run_async(REQUEST_WITH_FORGED_ACTIVATION, {"permissions": ["storage"]}) == GESTURE_ERROR

            session.run(REQUEST_BUTTON)
            assert click_request(session, {"permissions": ["storage"]}, 1) == {"granted": True}
            # Headless, nobody grants it.
            assert click_request(session, history, 2) == {"granted": False}
            # A click asks once.
            time.sleep(0.5)
            assert session.run_async(REQUEST_WITH_FORGED_ACTIVATION, history) == GESTURE_ERROR
    print("PASS: permissions.request needs a click the browser saw, whatever the page says")

    # While the user decides, the extension can't ask again.
    with browser(webdriver_binary, work, ("optional-ext",), "--extension-prompt-answer-for-tests=hold") as session:
        extension_id = extension_ids(session, 1)["optional"]
        session.go(f"chrome-extension://{extension_id}/popup.html")
        session.run(REQUEST_BUTTON)
        session.run("window.wanted = arguments[0]", {"permissions": ["history"]})
        session.click("#test-request")
        time.sleep(1)
        assert session.run("return window.log") == []
        assert click_request(session, {"permissions": ["bookmarks"]}, 1) == {"error": "A permission request is already pending"}
    print("PASS: permissions.request asks one thing at a time")


# The IDs of the loaded extensions, by the first word of each one's name.
def extension_ids(session, count):
    session.go("about:extensions")
    rows = session.wait_for(
        "return [...document.querySelectorAll('.extension')].map(row => [row.querySelector('.extension-name').firstChild.textContent, row.dataset.id])",
        lambda rows: len(rows) == count,
        f"{count} extensions on about:extensions",
    )
    return {name.split()[0].lower(): extension_id for name, extension_id in rows}


def check_content_scripts(session, web_page, marker_id):
    session.go(web_page)
    session.wait_for(
        "return document.documentElement.getAttribute('data-marker')",
        lambda value: value == "on",
        "Marker's content script",
    )

    # Turning the extension off keeps its content scripts out of pages loaded afterwards.
    session.go("about:extensions")
    session.user_run(
        "document.querySelector(`.extension[data-id='${arguments[0]}'] input[switch]`).click()",
        marker_id,
    )
    session.wait_for(
        f"return document.querySelector(`.extension[data-id='{marker_id}']`)?.classList.contains('disabled')",
        lambda value: value is True,
        "Marker to be turned off",
    )
    session.go(web_page)
    time.sleep(0.5)
    marker = session.run("return document.documentElement.getAttribute('data-marker')")
    assert marker is None, f"Marker's content script ran while it was off: {marker!r}"

    session.go("about:extensions")
    session.user_run(
        "document.querySelector(`.extension[data-id='${arguments[0]}'] input[switch]`).click()",
        marker_id,
    )
    session.go(web_page)
    session.wait_for(
        "return document.documentElement.getAttribute('data-marker')",
        lambda value: value == "on",
        "Marker's content script after turning it on again",
    )
    print("PASS: content scripts run, and stop while the extension is off")


def check_isolated_world_values_stay(session, web_page):
    session.go(web_page + "leak")
    session.wait_for(
        "return document.documentElement.getAttribute('data-leak-cs')",
        lambda value: value == "done",
        "Leak's content script",
    )
    results = session.run(
        "const button = document.getElementById('cs-button'); tryLeak('onclick', button?.onclick); return leakResults"
    )
    labels = [result.split(":")[0] for result in results]
    for label in ("CustomEvent.detail", "MessageEvent.data", "ErrorEvent.error", "PromiseRejectionEvent.reason", "onclick"):
        assert label in labels, f"the page never saw {label}: {results}"
    leaks = [result for result in results if "LEAK" in result or "error" in result.split(": ", 1)[1]]
    assert not leaks, f"values of the content script's world reached the page: {leaks}"
    print("PASS: values of a content script's world don't reach the page")


def check_extension_pages(session, web_page, marker_id):
    options = f"chrome-extension://{marker_id}/options.html"

    # WebDriver, like the browser's UI, may open an extension's page.
    session.go(options)
    title = session.wait_for("return document.title", lambda title: title == "Marker options", "the options page")
    assert title == "Marker options", title

    # A web page may not: the options page isn't one of the files the extension makes accessible to the web.
    session.go(web_page)
    session.run("location.href = arguments[0]", options)
    session.wait_for("return location.href", lambda url: url != web_page, "the web page to navigate")
    title = session.run("return document.title")
    assert title != "Marker options", "A web page navigated to an extension's page"

    session.go(web_page)
    session.run(
        "const frame = document.createElement('iframe'); frame.src = arguments[0]; document.body.append(frame)", options
    )
    time.sleep(1)
    session.request("POST", "/frame", {"id": 0})
    title = session.run("return document.title")
    session.request("POST", "/frame/parent", {})
    assert title != "Marker options", "A web page framed an extension's page"
    print("PASS: WebDriver opens an extension's page, and a web page can't")


# Loads each path of an extension as a script, and says for each whether it loaded, with what the scripts left behind.
LOAD_SCRIPTS = """
const [base, paths, done] = arguments;
const results = {};
let pending = paths.length;
for (const path of paths) {
    const script = document.createElement("script");
    const finish = result => {
        results[path] = result;
        if (--pending === 0)
            done({ results, okLoaded: window.okLoaded === true, leaked: window.leaked ?? null });
    };
    script.onload = () => finish("load");
    script.onerror = () => finish("error");
    script.src = base + path;
    document.head.append(script);
}
"""


# An extension's pages are served with its Content Security Policy, as in Chromium: Manifest V3's default runs only the
# extension's own script files, so no inline script, event handler attribute, eval or script from elsewhere, and no
# WebAssembly unless the manifest allows it. The pages its manifest lists as sandboxed may run inline script, but are
# sandboxed into an opaque origin, without the extension's APIs.
def check_extension_page_csp(session, web_page, csp_id, log):
    session.go(f"chrome-extension://{csp_id}/page.html?remote={web_page}remote.js")
    probe = session.wait_for(
        "return window.probe && window.probe.wasm !== 'pending' && window.probe.remote ? window.probe : null",
        lambda probe: probe is not None,
        "the probe of the extension's page",
    )
    session.run("document.getElementById('button').click()")
    assert session.run("return [window.inlineRan ?? false, window.handlerRan ?? false]") == [False, False], "Inline script ran"
    assert probe["evalBlocked"] and probe["functionBlocked"], f"eval ran: {probe}"
    assert probe["wasm"].startswith("refused"), f"WebAssembly compiled under the default policy: {probe}"
    assert probe["remote"] == "refused", f"Script from elsewhere ran: {probe}"
    violations = session.run("return window.probe.violations")
    assert "script-src-elem" in violations and "script-src-attr" in violations, violations

    session.go(f"chrome-extension://{csp_id}/sandboxed.html")
    sandboxed = session.wait_for("return window.sandboxedScriptRan ? window.sandboxed : null", lambda value: value is not None, "the sandboxed page")
    assert sandboxed["inlineRan"] and sandboxed["origin"] == "null", sandboxed
    print("PASS: extension pages are served with the extension's Content Security Policy, and sandboxed pages are sandboxed")
    assert sandboxed["runtime"] == "undefined", f"A sandboxed page got the extension's APIs: {sandboxed}"
    print("PASS: a sandboxed page of an extension gets none of its APIs")


def check_manifest_csp_allowing_wasm(session, csp_id):
    session.go(f"chrome-extension://{csp_id}/page.html")
    probe = session.wait_for("return window.probe && window.probe.wasm !== 'pending' ? window.probe : null", lambda probe: probe is not None, "the probe")
    assert probe["wasm"] == "compiled", probe
    assert probe["evalBlocked"], probe
    print("PASS: a manifest may allow its pages WebAssembly")


def check_war_paths(session, web_page, war_id):
    # War's nul/*.js files are web accessible. nul/hidden.txt is not, though "hidden.txt%00.js" ends as if it were one
    # of them, and an encoded '/' or '\' would let the path that is checked differ from the one that is opened.
    session.go(web_page)
    paths = [
        "nul/ok.js",
        "nul/hidden.txt",
        "nul/hidden.txt%00.js",
        "nul/missing.txt%00.js",
        "nul/missing.js",
        "nul%2fhidden.txt%00.js",
        "nul%2fok.js",
        "nul%5cok.js",
        "_metadata/x.js",
    ]
    loaded = session.run_async(LOAD_SCRIPTS, f"chrome-extension://{war_id}/", paths)
    expected = {path: "load" if path == "nul/ok.js" else "error" for path in paths}
    assert loaded["results"] == expected, f"scripts of the extension: {loaded!r}"
    assert loaded["okLoaded"] and loaded["leaked"] is None, f"what the scripts did: {loaded!r}"

    # A page can't tell a file it may not read from one that isn't there, nor from an extension that isn't there.
    outcomes = session.run_async(
        """
        const [urls, done] = arguments;
        const outcome = url => fetch(url).then(response => "status " + response.status, error => error.name);
        Promise.all(urls.map(outcome)).then(done);
        """,
        [
            f"chrome-extension://{war_id}/nul/hidden.txt",
            f"chrome-extension://{war_id}/nul/hidden.txt%00.js",
            f"chrome-extension://{war_id}/nul/missing.txt%00.js",
            f"chrome-extension://{war_id}/nul/missing.js",
            "chrome-extension://aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa/nul/ok.js",
        ],
    )
    refused = len(set(outcomes)) == 1 and not outcomes[0].startswith("status")
    assert refused, f"fetching what a page may not read: {outcomes!r}"
    print("PASS: a web page reads only the web-accessible files an extension's URLs name, and learns nothing of others")


def check_messaging(session, messages_id):
    page = f"chrome-extension://{messages_id}/frame.html"
    first = session.new_tab()
    session.go(page)
    session.wait_for("return typeof chrome?.runtime?.sendMessage", lambda value: value == "function", "chrome.runtime")

    # The background page listens for ask-frame without answering, and the page that sends it doesn't receive it.
    response = session.run_async(SEND_MESSAGE, {"kind": "ask-frame"})
    assert response == "undefined", f"ask-frame with one page: {response!r}"
    response = session.run_async(SEND_MESSAGE, {"kind": "ask-bg"})
    assert response == "bg-answer", f"ask-bg: {response!r}"

    # A second page of the extension, in another tab, answers ask-frame.
    second = session.new_tab()
    session.go(page)
    session.wait_for("return typeof chrome?.runtime?.sendMessage", lambda value: value == "function", "chrome.runtime")
    session.switch_to(first)
    response = session.run_async(SEND_MESSAGE, {"kind": "ask-frame"})
    assert response == "frame-answer", f"ask-frame with two pages: {response!r}"

    # A port connects to the background page and to the other page, which both echo what it is sent.
    replies = session.run_async(CONNECT_AND_POST, "test-port", "hi")
    assert replies == ["bg-echo hi", "frame-echo hi"], f"replies on a port: {replies!r}"

    # Once the other page is gone, only the background page is left to take the port.
    session.switch_to(second)
    session.request("DELETE", "/window")
    session.switch_to(first)
    replies = session.run_async(CONNECT_AND_POST, "test-port", "hello")
    assert replies == ["bg-echo hello"], f"replies once the other page closed: {replies!r}"
    print("PASS: messages and ports reach every page of the extension but the sender")


def set_enabled(session, extension_id, enabled):
    session.go("about:extensions")
    row = f".extension[data-id='{extension_id}']"
    # The page asks for the list of extensions once it has loaded, and draws it when the answer comes.
    session.wait_for(
        f"return document.querySelector(`{row}`) !== null", lambda found: found, "the extension on about:extensions"
    )
    if session.run(f"return document.querySelector(`{row} .extension-actions input[switch]`).checked") != enabled:
        session.user_run(f"document.querySelector(`{row} .extension-actions input[switch]`).click()")
    session.wait_for(
        f"return document.querySelector(`{row}`).classList.contains('disabled')",
        lambda disabled: disabled is not enabled,
        f"the extension to be turned {'on' if enabled else 'off'}",
    )


# The switch of an access the user gives an extension on about:extensions: whether it is on, once the page shows it.
def extension_setting(session, extension_id, setting):
    session.go("about:extensions")
    switch = f".extension[data-id='{extension_id}'] [data-setting='{setting}'] input"
    return session.wait_for(f"return document.querySelector(`{switch}`)?.checked", lambda checked: checked is not None, f"the {setting} switch")


# Flips the switch with a click of the user's own, as the browser takes the change only from one.
def set_extension_setting(session, extension_id, setting, on):
    if extension_setting(session, extension_id, setting) != on:
        session.click(f".extension[data-id='{extension_id}'] [data-setting='{setting}'] input")
    wait_until(lambda: extension_setting(session, extension_id, setting), lambda checked: checked == on, f"the {setting} switch to turn {'on' if on else 'off'}")


def local_page(work):
    page = work / "local.html"
    page.write_text("<!doctype html><title>local file</title><p>A local file.")
    return page.as_uri()


def marker_on_local_file(session, work):
    session.go(local_page(work))
    return session.run("return document.documentElement.getAttribute('data-marker')")


# As in Chromium, no extension reaches local files until the user lets it on about:extensions, whatever its manifest
# asks for, and only the user's own click there does.
def check_file_access_opt_in(session, marker_id, work):
    assert extension_setting(session, marker_id, "file-access") is False
    assert marker_on_local_file(session, work) is None, "Marker's <all_urls> content script ran in a local file without the user's leave"

    # The page's own script, with no click of the user's, changes nothing.
    extension_setting(session, marker_id, "file-access")
    session.run("ladybird.sendMessage('setExtensionFileAccess', { id: arguments[0], allowed: true })", marker_id)
    time.sleep(1)
    assert extension_setting(session, marker_id, "file-access") is False, "A script of about:extensions let an extension reach local files"
    assert marker_on_local_file(session, work) is None

    set_extension_setting(session, marker_id, "file-access", True)
    assert marker_on_local_file(session, work) == "on", "Marker's content script didn't run in a local file the user let it reach"
    set_extension_setting(session, marker_id, "file-access", False)
    assert marker_on_local_file(session, work) is None, "Marker's content script ran in a local file after the user took its access away"
    print("PASS: an extension reaches local files only once the user lets it, with a click on about:extensions")

    # It stays allowed after a restart, which check_state_after_restart() checks.
    set_extension_setting(session, marker_id, "file-access", True)


# As in Chromium and Firefox, no extension runs in private windows until the user allows it there on about:extensions,
# and only the user's own click there does. The choice is kept with the extension's record.
def check_private_browsing_opt_in(session, marker_id, work):
    def allowed_in_private():
        record = json.loads(extensions_state(work).read_text())["extensions"].get(marker_id, {})
        return record.get("allowed_in_private", False)

    assert extension_setting(session, marker_id, "allowed-in-private") is False
    assert not allowed_in_private()

    # The page's own script, with no click of the user's, changes nothing.
    session.run("ladybird.sendMessage('setExtensionAllowedInPrivate', { id: arguments[0], allowed: true })", marker_id)
    time.sleep(1)
    assert extension_setting(session, marker_id, "allowed-in-private") is False, "A script of about:extensions let an extension into private windows"
    assert not allowed_in_private()

    set_extension_setting(session, marker_id, "allowed-in-private", True)
    assert allowed_in_private(), "The user's click didn't let the extension into private windows"
    set_extension_setting(session, marker_id, "allowed-in-private", False)
    assert not allowed_in_private(), "The user's click didn't keep the extension out of private windows"
    print("PASS: an extension runs in private windows only once the user allows it, with a click on about:extensions")


def marker_on(session, web_page):
    session.go(web_page)
    # The content script runs at document_end, which has passed once a script can run.
    return session.run("return document.documentElement.getAttribute('data-marker')")


def click_row_button(session, extension_id, text):
    session.wait_for(
        f"return [...document.querySelectorAll(`.extension[data-id='{extension_id}'] button`)].some(b => b.textContent === arguments[0])".replace(
            "arguments[0]", repr(text)
        ),
        lambda found: found,
        f"the {text} button on about:extensions",
    )
    session.user_run(
        f"[...document.querySelectorAll(`.extension[data-id='{extension_id}'] button`)].find(b => b.textContent === arguments[0]).click()",
        text,
    )


def check_state_after_restart(session, web_page, work, marker_id):
    session.go("about:extensions")
    disabled = session.wait_for(
        f"return document.querySelector(`.extension[data-id='{marker_id}']`)?.classList.contains('disabled')",
        lambda value: value is not None,
        "Marker on about:extensions",
    )
    assert disabled is True, "Marker was on again after a restart"
    assert marker_on(session, web_page) is None, "Marker's content script ran after a restart while it was off"
    set_enabled(session, marker_id, True)
    print("PASS: an extension turned off stays off after a restart")
    assert extension_setting(session, marker_id, "file-access") is True, "Marker's access to local files was gone after a restart"
    assert marker_on_local_file(session, work) == "on", "Marker's content script didn't run in a local file after a restart"
    set_extension_setting(session, marker_id, "file-access", False)
    print("PASS: the user's leave to reach local files stays after a restart")


def check_reload_and_remove(session, web_page, work, marker_id):
    folder = work / "mark-ext"
    content_script = folder / "cs.js"
    manifest = folder / "manifest.json"

    # Reload picks up the extension's changed files.
    content_script.write_text(content_script.read_text().replace('"on"', '"v2"'))
    session.go("about:extensions")
    click_row_button(session, marker_id, "Reload")
    session.wait_for(
        f"return document.querySelector(`.extension[data-id='{marker_id}']`) !== null",
        lambda value: value,
        "Marker on about:extensions after reloading",
    )
    deadline = time.monotonic() + helpers["EVENT_TIMEOUT_SECONDS"]
    while (marker := marker_on(session, web_page)) != "v2" and time.monotonic() < deadline:
        time.sleep(0.2)
    assert marker == "v2", f"The reloaded content script set {marker!r}"

    # A reload that fails keeps the version that was loaded, and says why.
    original_manifest = manifest.read_text()
    manifest.write_text("{ broken")
    session.go("about:extensions")
    click_row_button(session, marker_id, "Reload")
    failure = session.wait_for(
        f"return document.querySelector(`.extension[data-id='{marker_id}'] .extension-failure`)?.textContent ?? null",
        lambda value: value is not None,
        "the reload to fail",
    )
    assert "Could not reload" in failure, failure
    assert marker_on(session, web_page) == "v2", "A failed reload took away the extension"
    manifest.write_text(original_manifest)

    # Removing it takes its content scripts out of pages and deletes what it stored, but not its folder.
    storage = [path for path in (work / "profile").rglob(marker_id) if path.parent.name == "Extensions"]
    assert storage, "Marker stored nothing, so its removal can't be checked"
    session.go("about:extensions")
    click_row_button(session, marker_id, "Remove")
    assert session.run("return document.querySelector('#remove-dialog').open") is True, "No dialog asked to confirm"
    session.user_run("document.querySelector('#remove-dialog button[value=remove]').click()")
    session.wait_for(
        f"return document.querySelector(`.extension[data-id='{marker_id}']`) === null",
        lambda gone: gone,
        "Marker to leave about:extensions",
    )
    assert marker_on(session, web_page) is None, "A removed extension's content script still ran"
    assert not any(path.exists() for path in storage), f"What Marker stored is still there: {storage}"
    assert folder.exists(), "Removing an extension deleted the folder it was loaded from"
    print("PASS: reloading and removing an extension")


def check_options_tab_closes(session, marker_id):
    # Turning an extension off closes the tabs that show its pages. (Options opens one in a new tab, which a browser
    # without a UI can't do, so WebDriver opens it here.)
    main_tab = session.request("GET", "/window")
    options_tab = session.new_tab()
    session.go(f"chrome-extension://{marker_id}/options.html")
    session.wait_for("return document.title", lambda title: title == "Marker options", "the options page")
    session.switch_to(main_tab)

    set_enabled(session, marker_id, False)
    deadline = time.monotonic() + helpers["EVENT_TIMEOUT_SECONDS"]
    while options_tab in session.handles():
        assert time.monotonic() < deadline, "The options page stayed open after its extension was turned off"
        time.sleep(0.1)
    set_enabled(session, marker_id, True)
    print("PASS: turning an extension off closes its pages")


def load_errors(session):
    return session.run(
        "return [...document.querySelectorAll('.load-error')].map(row => row.querySelector('.load-error-directory').textContent)"
    )


def click_load_error_button(session, directory, text):
    session.user_run(
        "const row = [...document.querySelectorAll('.load-error')].find(row => row.querySelector('.load-error-directory').textContent === arguments[0]);"
        "[...row.querySelectorAll('button')].find(button => button.textContent === arguments[1]).click()",
        directory,
        text,
    )


def check_try_again(session, broken, good_manifest):
    # A folder that couldn't be loaded is listed with why, and Try Again loads it once it is fixed.
    session.go("about:extensions")
    directory = session.wait_for(
        "return [...document.querySelectorAll('.load-error .load-error-directory')].map(e => e.textContent)",
        lambda directories: any(d.endswith(broken.name) for d in directories),
        "the broken folder on about:extensions",
    )
    directory = next(d for d in directory if d.endswith(broken.name))
    click_load_error_button(session, directory, "Try Again")
    time.sleep(0.5)
    assert directory in load_errors(session), "A folder still broken left the list of failures"

    (broken / "manifest.json").write_text(good_manifest)
    click_load_error_button(session, directory, "Try Again")
    session.wait_for(
        "return [...document.querySelectorAll('.extension .extension-name')].map(e => e.firstChild.textContent)",
        lambda names: "Second" in names,
        "the fixed folder to load",
    )
    assert directory not in load_errors(session), "A folder that loaded is still listed as a failure"
    print("PASS: Try Again loads a folder once it is fixed")


# An extension names itself with whatever text it likes. The browser shows that text cleaned: with tags as they are,
# without the characters that would turn the text around them or break its lines, and cut short.
DISPLAY_TEXT_NAME = "<img src=x><b>Bitwarden</b>\u202egnp.exe" + "x" * 100


def check_display_text(session):
    session.go("about:extensions")
    name, description = session.wait_for(
        "const row = document.querySelector('.extension');"
        "return row && [row.querySelector('.extension-name').firstChild.textContent,"
        " row.querySelector('.extension-description').textContent]",
        lambda value: value is not None,
        "the extension on about:extensions",
    )
    assert name == "<img src=x><b>Bitwarden</b>gnp.exe" + "x" * 41 + "\u2026", repr(name)
    assert description == "First line second", repr(description)
    print("PASS: about:extensions shows an extension's name and description cleaned and cut short")


def extensions_state(work):
    (path,) = [path for path in (work / "profile").rglob("extensions.json") if path.parent.name == "Extensions"]
    return path


def check_installed_folders(session, web_page, work, installed, gone):
    # A folder installed with Load Unpacked… loads without --load-extension.
    assert marker_on(session, web_page) == "on", "The installed extension's content script didn't run"

    session.go("about:extensions")
    (installed_id,) = session.wait_for(
        "return [...document.querySelectorAll('.extension')].filter(row => row.querySelector('.extension-name').firstChild.textContent === 'Installed').map(row => row.dataset.id)",
        lambda ids: len(ids) == 1,
        "the installed extension on about:extensions",
    )
    assert str(gone) in load_errors(session), load_errors(session)

    # Load Unpacked… does nothing without a UI to choose a folder in.
    names = session.run("return [...document.querySelectorAll('.extension')].map(row => row.dataset.id)")
    session.click("#load-unpacked")
    time.sleep(0.5)
    assert session.run("return [...document.querySelectorAll('.extension')].map(row => row.dataset.id)") == names

    # Removing it says nothing of --load-extension, and it isn't loaded from its folder again.
    click_row_button(session, installed_id, "Remove")
    assert session.run("return document.querySelector('#remove-dialog-command-line').hidden") is True
    session.user_run("document.querySelector('#remove-dialog button[value=remove]').click()")
    session.wait_for(
        f"return document.querySelector(`.extension[data-id='{installed_id}']`) === null",
        lambda removed: removed,
        "the installed extension to leave about:extensions",
    )
    assert str(installed) not in extensions_state(work).read_text(), "The removed folder is still installed"

    # Remove on a folder that couldn't be loaded stops loading it.
    click_load_error_button(session, str(gone), "Remove")
    session.wait_for(
        "return [...document.querySelectorAll('.load-error .load-error-directory')].map(e => e.textContent)",
        lambda directories: str(gone) not in directories,
        "the missing folder to leave about:extensions",
    )
    assert str(gone) not in extensions_state(work).read_text(), "The missing folder is still installed"
    print("PASS: installed folders load without the option, and are removed or forgotten")


# Alt and Shift, as internals.sendKeyThroughUIProcess takes modifiers.
ALT_SHIFT = 1 | 4

# Records the keydown events the page sees, by their codes.
RECORD_KEYS = """
window.keysSeen = [];
addEventListener("keydown", event => keysSeen.push(event.code), true);
"""


def press(session, key, modifiers=ALT_SHIFT):
    session.run("internals.sendKeyThroughUIProcess(arguments[0], arguments[1])", key, modifiers)


def commands_log(session, commands_id):
    session.go(f"chrome-extension://{commands_id}/page.html")
    return session.wait_for(
        "return document.querySelector('#log').textContent",
        lambda text: text.strip() != "",
        "the commands page",
    ).split("\n")


def shortcut_of(lines, command):
    for line in lines:
        if line.startswith(f"{command}: "):
            return line.split(": ", 1)[1]
    raise AssertionError(f"No command {command} in {lines!r}")


def is_alt_shift(shortcut, key):
    # As Chromium shows them on macOS and elsewhere.
    return shortcut in (f"⌥⇧{key}", f"Alt+Shift+{key}")


def check_commands(session, web_page, commands_id):
    # The manifest's suggested keys are the shortcuts; a command without one has none.
    lines = commands_log(session, commands_id)
    assert is_alt_shift(shortcut_of(lines, "mark-tab"), "K"), lines
    assert is_alt_shift(shortcut_of(lines, "_execute_action"), "J"), lines
    assert shortcut_of(lines, "unbound") == "(none)", lines

    # A command's shortcut runs it on the tab, which activeTab lets the extension script, and the page never sees the
    # key. Other keys reach the page.
    session.go(web_page)
    session.run(RECORD_KEYS)
    press(session, "K")
    session.wait_for(
        "return document.documentElement.dataset.command ?? null",
        lambda value: value == "mark-tab",
        "the command to mark the tab",
    )
    press(session, "L")
    keys = session.wait_for("return keysSeen", lambda keys: "KeyL" in keys, "a key without a command to reach the page")
    assert "KeyK" not in keys, f"The page saw the key of a command: {keys!r}"

    # The command that clicks the toolbar button does what a click does.
    press(session, "J")
    deadline = time.monotonic() + helpers["EVENT_TIMEOUT_SECONDS"]
    while True:
        lines = commands_log(session, commands_id)
        if any(line.startswith("action ") for line in lines):
            break
        assert time.monotonic() < deadline, f"The toolbar button's command didn't run: {lines!r}"
        time.sleep(0.2)
    assert f"command mark-tab {web_page} marked" in lines, lines
    assert f"action {web_page}" in lines, lines
    print("PASS: shortcuts run an extension's commands, and the page doesn't see their keys")


# As in Chromium, activeTab gives an extension a local file only once the user lets it reach local files.
def check_active_tab_on_local_files(session, work, commands_id):
    def mark_local_file():
        before = len(commands_log(session, commands_id))
        url = local_page(work)
        session.go(url)
        press(session, "K")
        lines = wait_until(lambda: commands_log(session, commands_id), lambda lines: len(lines) > before, "the command on the local file")
        return lines[-1], url

    # NB: Without access to the file, the extension isn't told the tab's URL either.
    line, url = mark_local_file()
    assert line.startswith("command mark-tab (no url) not marked"), line
    set_extension_setting(session, commands_id, "file-access", True)
    line, url = mark_local_file()
    assert line == f"command mark-tab {url} marked", line
    set_extension_setting(session, commands_id, "file-access", False)
    print("PASS: activeTab gives an extension a local file only once the user lets it reach local files")


def shortcut_field(session, commands_id, command):
    return session.run(
        "return document.querySelector(`.shortcuts-extension[data-id='${arguments[0]}'] .shortcut-row[data-command='${arguments[1]}'] .shortcut-field`)?.textContent ?? null",
        commands_id,
        command,
    )


def record_shortcut(session, commands_id, command, key):
    session.run(
        """const field = document.querySelector(`.shortcuts-extension[data-id='${arguments[0]}'] .shortcut-row[data-command='${arguments[1]}'] .shortcut-field`);
        field.focus();
        field.click();""",
        commands_id,
        command,
    )
    press(session, key)


def check_changing_shortcuts(session, web_page, commands_id):
    session.go("about:extensions#shortcuts")
    session.wait_for(
        "return document.querySelector('#shortcuts-view').classList.contains('hidden')",
        lambda hidden: hidden is False,
        "the list of shortcuts",
    )

    # Pressing keys in a command's field gives it them; a command's own keys reach the page here, to be chosen.
    record_shortcut(session, commands_id, "mark-tab", "M")
    session.wait_for(
        f"return document.querySelector(`.shortcuts-extension[data-id='{commands_id}'] .shortcut-row[data-command='mark-tab'] .shortcut-field`)?.textContent",
        lambda text: is_alt_shift(text, "M"),
        "the new shortcut on about:extensions",
    )

    # A shortcut another command has is refused, saying who has it.
    record_shortcut(session, commands_id, "unbound", "J")
    failure = session.wait_for(
        f"return document.querySelector(`.shortcuts-extension[data-id='{commands_id}'] .shortcut-row[data-command='unbound'] .shortcut-failure`)?.textContent ?? null",
        lambda text: text is not None,
        "the shortcut in use to be refused",
    )
    assert "Commands probe" in failure, failure
    assert shortcut_field(session, commands_id, "unbound") == "Not set"

    # The old keys now reach the page, and the new ones run the command.
    session.go(web_page)
    session.run(RECORD_KEYS)
    press(session, "K")
    session.wait_for("return keysSeen", lambda keys: "KeyK" in keys, "the old shortcut's key to reach the page")
    press(session, "M")
    session.wait_for(
        "return document.documentElement.dataset.command ?? null",
        lambda value: value == "mark-tab",
        "the new shortcut to run the command",
    )

    # Removing a shortcut leaves the command without one.
    session.go("about:extensions#shortcuts")
    session.wait_for(
        f"return document.querySelector(`.shortcuts-extension[data-id='{commands_id}'] .shortcut-row[data-command='_execute_action'] .shortcut-clear`) !== null",
        lambda found: found,
        "the list of shortcuts",
    )
    session.user_run(
        f"document.querySelector(`.shortcuts-extension[data-id='{commands_id}'] .shortcut-row[data-command='_execute_action'] .shortcut-clear`).click()"
    )
    session.wait_for(
        f"return document.querySelector(`.shortcuts-extension[data-id='{commands_id}'] .shortcut-row[data-command='_execute_action'] .shortcut-field`)?.textContent",
        lambda text: text == "Not set",
        "the shortcut to be removed",
    )
    print("PASS: about:extensions changes and removes shortcuts, and refuses one in use")


NOTIFICATIONS_API = """
const [done] = arguments;
(async () => {
    const results = {};
    const outcome = promise => promise.then(value => value, error => "error " + error.message);
    results.missing = await outcome(chrome.notifications.create({ type: "basic", title: "No message" }));
    results.created = await outcome(chrome.notifications.create("named", { type: "basic", title: "T", message: "M" }));
    results.generated = await outcome(chrome.notifications.create({ type: "basic", title: "T", message: "M" }));
    results.level = await chrome.notifications.getPermissionLevel();
    // Without a UI, the platform shows nothing, so nothing is left to clear.
    results.cleared = await chrome.notifications.clear("named");
    results.updated = await chrome.notifications.update("named", { title: "U" });
    done(results);
})();
"""


def check_notifications_api(session, notify_id, commands_id):
    session.go(f"chrome-extension://{notify_id}/page.html")
    results = session.run_async(NOTIFICATIONS_API)
    assert results["missing"].startswith("error Some of the required properties are missing"), results
    assert results["created"] == "named", results
    assert len(results["generated"]) == 32, results
    assert results["level"] == "granted", results
    assert results["cleared"] is False and results["updated"] is False, results

    # An extension without the permission has no chrome.notifications.
    session.go(f"chrome-extension://{commands_id}/page.html")
    assert session.run("return typeof chrome.notifications") == "undefined"
    print("PASS: chrome.notifications checks what it is asked, and needs its permission")


# Runs in the MV3 probe's page, with the web page's URL, and reports what the APIs did.
MV3_APIS = """
const [webPage, done] = arguments;
(async () => {
const results = {};
const attempt = async (name, body) => {
    try {
        results[name] = await body();
    } catch (error) {
        results[name] = `error ${error.message}`;
    }
};

await attempt("greeting", () => chrome.i18n.getMessage("greeting", ["3", "Ladybird"]));
await attempt("missing", () => chrome.i18n.getMessage("nothing"));
await attempt("idMessage", () => chrome.i18n.getMessage("@@extension_id") === chrome.runtime.id);
await attempt("installType", async () => (await chrome.management.getSelf()).installType);
await attempt("background", async () => {
    for (let i = 0; i < 50; ++i) {
        const stored = await chrome.storage.local.get(["imported", "outside"]);
        if (stored.imported)
            return stored;
        await new Promise(resolve => setTimeout(resolve, 100));
    }
    return "never ran";
});

await attempt("alarm", async () => {
    const fired = new Promise(resolve => chrome.alarms.onAlarm.addListener(alarm => resolve(alarm.name)));
    await chrome.alarms.create("soon", { when: Date.now() + 200 });
    await chrome.alarms.create("later", { delayInMinutes: 10, periodInMinutes: 10 });
    const names = (await chrome.alarms.getAll()).map(alarm => alarm.name).sort().join();
    const firedName = await fired;
    const cleared = await chrome.alarms.clear("later");
    return [names, firedName, cleared, (await chrome.alarms.getAll()).length];
});
await attempt("idle", async () => [await chrome.idle.queryState(60), chrome.idle.IdleState.LOCKED]);

await attempt("offscreen", async () => {
    await chrome.offscreen.createDocument({ url: "offscreen.html", reasons: ["CLIPBOARD"], justification: "test" });
    const has = await chrome.offscreen.hasDocument();
    const contexts = await chrome.runtime.getContexts({ contextTypes: ["OFFSCREEN_DOCUMENT"] });
    await chrome.offscreen.closeDocument();
    return [has, contexts.map(context => context.documentUrl.split("/").pop()), await chrome.offscreen.hasDocument()];
});
await attempt("contexts", async () => {
    const contexts = await chrome.runtime.getContexts({});
    return contexts.map(context => context.contextType).sort().join();
});

await attempt("menus", async () => {
    await chrome.contextMenus.removeAll();
    const generated = chrome.contextMenus.create({ title: "Generated" });
    const named = chrome.contextMenus.create({ id: "named", title: "Named %s", contexts: ["selection"] });
    const duplicate = await new Promise(resolve => chrome.contextMenus.create({ id: "named", title: "Again" },
        () => resolve(chrome.runtime.lastError?.message)));
    await chrome.contextMenus.update("named", { title: "Renamed" });
    const missing = await chrome.contextMenus.remove("nothing").catch(error => error.message);
    await chrome.contextMenus.removeAll();
    return [typeof generated, named, duplicate, missing];
});

await attempt("cors", async () => (await (await fetch(webPage)).text()).includes("content scripts"));

await attempt("registered", async () => {
    await chrome.scripting.registerContentScripts([{ id: "reg", matches: ["http://127.0.0.1/*"], js: ["registered.js"] }]);
    const again = await chrome.scripting.registerContentScripts([{ id: "reg", matches: ["http://127.0.0.1/*"], js: ["registered.js"] }])
        .catch(error => error.message);
    return [(await chrome.scripting.getRegisteredContentScripts()).map(script => script.id), again];
});

done(results);
})();
"""


def check_mv3_apis(session, web_page, mv3_id):
    session.go(f"chrome-extension://{mv3_id}/page.html")
    results = session.run_async(MV3_APIS, web_page)

    # The messages of the extension's locale, its placeholders and $1 to $9 put in.
    assert results["greeting"] == "Hello, Ladybird! You have 3 $.", results
    assert results["missing"] == "" and results["idMessage"] is True, results
    assert results["installType"] == "development", results

    # The background's service worker loaded its own script, but not one from elsewhere.
    assert results["background"] == {"imported": "yes", "outside": "NetworkError"}, results

    assert results["alarm"] == ["later,soon", "soon", True, 0], results
    assert results["idle"][0] in ("active", "idle", "locked") and results["idle"][1] == "locked", results
    assert results["offscreen"] == [True, ["offscreen.html"], False], results
    assert results["contexts"] == "BACKGROUND,TAB", results

    # contextMenus.create gives the ID back at once, and errors as Chromium does.
    assert results["menus"] == [
        "number",
        "named",
        "Cannot create item with duplicate id named",
        "Cannot find menu item with id nothing",
    ], results

    # The host permissions let the extension's pages read the web page without CORS.
    assert results["cors"] is True, results

    assert results["registered"] == [["reg"], "Duplicate script ID 'reg'"], results
    session.go(web_page)
    session.wait_for(
        "return document.documentElement.dataset.registered",
        lambda value: value == "yes",
        "the registered content script",
    )
    session.go(f"chrome-extension://{mv3_id}/page.html")
    session.run_async("chrome.scripting.unregisterContentScripts().then(arguments[0])")
    session.go(web_page)
    assert session.run("return document.documentElement.dataset.registered ?? null") is None
    print("PASS: the APIs MV3 extensions start with: i18n, alarms, idle, offscreen, contexts, menus and scripts")


CONTEXT_MENU_SETUP = """
const done = arguments[0];
(async () => {
    await chrome.contextMenus.removeAll();
    chrome.contextMenus.create({ id: "mark", title: "Mark page" });
    chrome.contextMenus.create({ id: "flag", title: "Flag", type: "checkbox" });
    chrome.contextMenus.create({ id: "more", title: "More" });
    chrome.contextMenus.create({ id: "child", parentId: "more", title: "Child" });
    chrome.contextMenus.create({ id: "link", title: "Link only", contexts: ["link"] });
    await chrome.storage.local.remove("lastClick");
    done("ready");
})().catch(error => done(String(error)));
"""

# The browser process builds the menu after it hit-tests the page, so this waits for it to be there.
RIGHT_CLICK = """
const [title, done] = arguments;
(async () => {
    internals.mouseDown(20, 20, 1, internals.BUTTON_RIGHT);
    internals.mouseUp(20, 20, internals.BUTTON_RIGHT);
    for (let i = 0; i < 50; i++) {
        if (await internals.activateExtensionContextMenuItem("") !== "(no extension items)")
            break;
        await new Promise(resolve => setTimeout(resolve, 100));
    }
    done(await internals.activateExtensionContextMenuItem(title));
})().catch(error => done(String(error)));
"""


def last_click(session, mv3_id):
    session.go(f"chrome-extension://{mv3_id}/page.html")
    return session.run_async("chrome.storage.local.get('lastClick').then(r => arguments[0](r.lastClick ?? null))")


def check_context_menu(session, web_page, mv3_id):
    session.go(f"chrome-extension://{mv3_id}/page.html")
    assert session.run_async(CONTEXT_MENU_SETUP) == "ready"

    # More than one item at the top goes in a submenu named after the extension; the link item stays out of a page's
    # menu.
    session.go(web_page)
    menu = session.run_async(RIGHT_CLICK, "Mark page")
    assert menu == "MV3 probe | >Mark page | >Flag | >More | >>Child", menu
    click = last_click(session, mv3_id)
    assert click == {"menuItemId": "mark", "checked": None, "pageUrl": web_page, "tabUrl": web_page}, click

    # A checkbox toggles, and onClicked says how it is now.
    session.go(web_page)
    session.run_async(RIGHT_CLICK, "Flag")
    assert last_click(session, mv3_id)["checked"] is True
    session.go(web_page)
    menu = session.run_async(RIGHT_CLICK, "Child")
    assert menu == "MV3 probe | >Mark page | >Flag (checked) | >More | >>Child", menu
    assert last_click(session, mv3_id)["menuItemId"] == "child"
    print("PASS: the items an extension adds to the context menu show, and choosing one tells the extension")


WINDOWS = """
const [url, done] = arguments;
(async () => {
    const createdEvent = new Promise(resolve => chrome.windows.onCreated.addListener(resolve));
    const created = await chrome.windows.create({ url, type: "popup", width: 400, height: 300 });
    const event = await createdEvent;
    const all = await chrome.windows.getAll({ populate: true });
    const popup = all.find(w => w.id === created.id);
    await chrome.windows.remove(created.id);
    for (let i = 0; i < 50 && (await chrome.storage.local.get("removedWindow")).removedWindow !== created.id; i++)
        await new Promise(resolve => setTimeout(resolve, 100));
    const removed = (await chrome.storage.local.get("removedWindow")).removedWindow;
    const main = await chrome.windows.remove(1).catch(error => error.message);
    done({ type: created.type, distinct: created.id !== 1, tabs: popup?.tabs?.map(t => [t.index, t.windowId === created.id]),
           removed: removed === created.id, left: (await chrome.windows.getAll()).some(w => w.id === created.id), main,
           event: { id: event.id === created.id, tabs: "tabs" in event } });
})().catch(error => done(String(error)));
"""


def check_windows(session, web_page, mv3_id):
    session.go(f"chrome-extension://{mv3_id}/page.html")
    results = session.run_async(WINDOWS, web_page)
    assert results["type"] == "popup" and results["distinct"], results
    assert results["tabs"] == [[0, True]], results
    assert results["removed"] and not results["left"], results
    assert isinstance(results["main"], str), results
    print("PASS: an extension opens a popup window, finds its tab in it, and closes it")
    # As in Chromium, windows.onCreated tells of the window without its tabs, and so without their URLs.
    assert results["event"] == {"id": True, "tabs": False}, results
    print("PASS: windows.onCreated tells of the new window without its tabs")


OPEN_POPUP_WINDOW = """
const [url, done] = arguments;
chrome.windows.create({ url, type: "popup", width: 400, height: 300 }).then(window => done(window.id), error => done(String(error)));
"""


# Bitwarden only refreshes its inline menu for pages loading in the window it was last told has focus, so a window that
# gets focus back after the focused one closed must be told of, as Chromium does.
def check_window_focus_changes(session, web_page, mv3_id):
    session.go(f"chrome-extension://{mv3_id}/page.html")
    tab = session.request("GET", "/window")
    before = set(session.handles())
    popup_window_id = session.run_async(OPEN_POPUP_WINDOW, web_page)
    assert isinstance(popup_window_id, int) and popup_window_id != 1, popup_window_id
    popup = wait_until(lambda: set(session.handles()) - before, bool, "the popup window's handle").pop()
    focus_changes = "const done = arguments[0]; chrome.storage.local.get('focusChanges').then(r => done(r.focusChanges ?? []))"
    background = None
    for handle in session.handles():
        session.switch_to(handle)
        if session.request("GET", "/url").startswith(f"chrome-extension://{mv3_id}/_generated_background_page.html"):
            background = handle
    assert background, "no background page among the window handles"
    session.switch_to(tab)
    seen = len(session.run_async(focus_changes))

    def focus_changes_since(description):
        nonlocal seen
        changes = wait_until(lambda: session.run_async(focus_changes)[seen:], lambda changes: changes == [popup_window_id, 1], description)
        seen += len(changes)

    session.switch_to(popup)
    session.switch_to(tab)
    focus_changes_since("focus to go to the popup window and back")

    # A background page is in no window, so going to it leaves the focus where it was.
    session.switch_to(popup)
    session.switch_to(background)
    session.switch_to(tab)
    focus_changes_since("focus to come back to the main window from the popup window, by way of the background page")
    print("PASS: a background page taking WebDriver's focus leaves the window focus where it was")

    session.switch_to(popup)
    session.request("DELETE", "/window")
    session.switch_to(background)
    session.switch_to(tab)
    focus_changes_since("focus to come back to the main window once the popup window closed")
    print("PASS: once the focused window closes, extensions are told the window that gets focus has it")


INVALID_URL_PATTERNS = """
const done = arguments[0];
(async () => {
    const outcome = promise => promise.then(() => "ok", error => error.message);
    const created = id => new Promise(resolve => chrome.contextMenus.create({ id, title: id, documentUrlPatterns: ["about:*"] }, () => resolve(chrome.runtime.lastError?.message ?? "ok")));
    done({
        query: await outcome(chrome.tabs.query({ url: "about:*" })),
        queryList: await outcome(chrome.tabs.query({ url: ["https://example.com/*", "nope"] })),
        valid: await outcome(chrome.tabs.query({ url: "*://*/*" })),
        menu: await created("invalid-pattern"),
    });
})().catch(error => done(String(error)));
"""


# As in Chromium, a URL filter that is no match pattern is an error, and not a filter that matches nothing.
def check_invalid_url_patterns(session, mv3_id):
    session.go(f"chrome-extension://{mv3_id}/page.html")
    results = session.run_async(INVALID_URL_PATTERNS)
    assert results == {
        "query": "Invalid url pattern 'about:*'",
        "queryList": "Invalid url pattern 'nope'",
        "valid": "ok",
        "menu": "Invalid url pattern 'about:*'",
    }, results
    print("PASS: tabs.query and contextMenus.create reject URL patterns that are no match patterns")


def check_shortcuts_after_restart(session, commands_id):
    lines = commands_log(session, commands_id)
    assert is_alt_shift(shortcut_of(lines, "mark-tab"), "M"), lines
    assert shortcut_of(lines, "_execute_action") == "(none)", lines
    print("PASS: the shortcuts the user chose stay after a restart")


# What a web page sees of the WebAuthn interfaces, which password managers that are extensions build their passkey
# results on.
WEBAUTHN_INTERFACES = """
const done = arguments[0];
(async () => {
    const results = {};
    for (const name of ["PublicKeyCredential", "AuthenticatorResponse", "AuthenticatorAttestationResponse", "AuthenticatorAssertionResponse"])
        results[name] = name in window;
    results.platformAuthenticator = await PublicKeyCredential.isUserVerifyingPlatformAuthenticatorAvailable();
    const credential = { id: "abc", rawId: new ArrayBuffer(3), type: "public-key", response: { clientDataJSON: new ArrayBuffer(1) } };
    Object.setPrototypeOf(credential.response, AuthenticatorAttestationResponse.prototype);
    Object.setPrototypeOf(credential, PublicKeyCredential.prototype);
    results.madeLikeBitwarden = credential instanceof PublicKeyCredential && credential instanceof Credential && credential.response instanceof AuthenticatorResponse;
    return results;
})().then(done, error => done(String(error)));
"""


def check_webauthn_interfaces(session, web_page):
    # Without an extension, they aren't there at all (Tests/LibWeb/Text/input/WebAuthn/PublicKeyCredential-interfaces.html).
    session.go(web_page)
    results = session.run_async(WEBAUTHN_INTERFACES)
    assert results == {
        "PublicKeyCredential": True,
        "AuthenticatorResponse": True,
        "AuthenticatorAttestationResponse": True,
        "AuthenticatorAssertionResponse": True,
        "platformAuthenticator": False,
        "madeLikeBitwarden": True,
    }, results
    print("PASS: web pages get the WebAuthn interfaces while an extension is loaded")


# Whether the extension's background is running, as runtime.getContexts tells, which lists it only while it runs.
BACKGROUND_RUNNING = """
const done = arguments[0];
chrome.runtime.getContexts({ contextTypes: ["BACKGROUND"] }).then(contexts => done(contexts.length > 0));
"""

IDLE_LOG = """
const done = arguments[0];
chrome.storage.local.get({ log: [] }).then(({ log }) => done(log));
"""

# Opens a port to the background, posts on it, and collects what comes back until the background stops and the port
# closes.
PORT_UNTIL_STOPPED = """
const done = arguments[0];
const seen = [];
const port = chrome.runtime.connect();
port.onMessage.addListener(message => seen.push(`message ${message}`));
port.onDisconnect.addListener(() => { seen.push("disconnected"); done(seen); });
port.postMessage("hello");
"""


def wait_until(check, is_done, description):
    deadline = time.monotonic() + helpers["EVENT_TIMEOUT_SECONDS"]
    while True:
        value = check()
        if is_done(value):
            return value
        if time.monotonic() >= deadline:
            raise AssertionError(f"Timed out waiting for {description}; last saw {value!r}")
        time.sleep(0.1)


def check_idle_background(session, idle_id):
    # The browser runs with a background idle timeout of one second.
    session.go(f"chrome-extension://{idle_id}/page.html")

    def running():
        return session.run_async(BACKGROUND_RUNNING)

    def log():
        return session.run_async(IDLE_LOG)

    def wait_for_stop():
        wait_until(running, lambda value: value is False, "the background to stop")

    # It stops once idle, after it was told so and its listener's promise settled.
    wait_for_stop()
    assert wait_until(log, lambda value: "suspend 1" in value, "the suspension to be logged") == [
        "start 1",
        "installed install",
        "suspend 1",
    ]

    # A message starts it again, without telling it again that it was installed. Session storage outlived it.
    assert session.run_async(SEND_MESSAGE, "starts") == 2
    assert log()[3:] == ["start 2"], log()

    # An event it doesn't listen for leaves it stopped.
    wait_for_stop()
    session.run_async("chrome.storage.local.set({ unrelated: true }).then(() => setTimeout(arguments[0], 1500));")
    assert running() is False

    # A port starts it too, and is closed once it stops while idle: an open port doesn't keep it.
    assert session.run_async(PORT_UNTIL_STOPPED) == ["message 3", "disconnected"]

    # A listener that answers late keeps it running until it has answered.
    wait_for_stop()
    started = time.monotonic()
    assert session.run_async(SEND_MESSAGE, {"holdFor": 2500}) == 4
    assert time.monotonic() - started >= 2.5

    # An alarm starts it again.
    wait_for_stop()
    session.run("chrome.alarms.create('wake', { when: Date.now() + 200 });")
    wait_until(log, lambda value: "alarm wake 5" in value, "the alarm to start the background")

    entries = log()
    assert entries.count("installed install") == 1 and "startup" not in entries, entries
    print("PASS: an MV3 background stops while idle and starts again for its events")


# What about:extensions says of an extension's background: "running", "inactive" or "not running".
BACKGROUND_STATE = """
const [id] = arguments;
const row = document.querySelector(`.extension[data-id="${id}"]`);
const term = [...(row?.querySelectorAll("dt") ?? [])].find(term => term.textContent === "Background");
return term ? term.nextElementSibling.textContent.split(", ").pop() : null;
"""


# Seconds from now until the extension's background has stopped, checked about every 50 milliseconds.
def seconds_until_stopped(session, limit=20):
    started = time.monotonic()
    while session.run_async(BACKGROUND_RUNNING):
        elapsed = time.monotonic() - started
        assert elapsed < limit, f"the background still runs after {elapsed:.1f} s"
        time.sleep(0.05)
    return time.monotonic() - started


def check_idle_timing(session, ids):
    # The browser runs with a background idle timeout of two seconds.
    idle_id = ids["idle"]
    session.go(f"chrome-extension://{idle_id}/page.html")

    def log():
        return session.run_async(IDLE_LOG)

    def send(message):
        return session.run_async(SEND_MESSAGE, message)

    seconds_until_stopped(session)

    # It stops two seconds after its last activity (here, answering a message that started it), not before.
    starts = send("starts")
    elapsed = seconds_until_stopped(session)
    assert 1.9 <= elapsed <= 3.5, f"stopped {elapsed:.2f} s after its last activity"
    print(f"PASS: an idle background stops after the timeout ({elapsed:.2f} s for 2 s)")

    # Each event it listens for starts its idle time again: messages every second for six seconds keep the same start
    # of it running.
    starts = send("starts")
    for _ in range(6):
        time.sleep(1)
        assert session.run_async(BACKGROUND_RUNNING) is True
        assert send("starts") == starts
    elapsed = seconds_until_stopped(session)
    assert 1.9 <= elapsed <= 3.5, f"stopped {elapsed:.2f} s after the last message"
    print("PASS: events it listens for start its idle time again")

    # So does each call it makes to an extension API: calling one every half second for six seconds keeps it running.
    starts = send({"pollApi": 6000})
    elapsed = seconds_until_stopped(session)
    assert 6.5 <= elapsed <= 10, f"stopped {elapsed:.2f} s after it began calling an API for 6 s"
    print(f"PASS: calls it makes to extension APIs keep it running ({elapsed:.2f} s for 6 s of calls)")

    # A listener of runtime.onSuspend whose promise never settles holds it for five seconds at most.
    starts = send({"suspendHold": "never"})
    elapsed = seconds_until_stopped(session)
    assert 6.5 <= elapsed <= 9, f"stopped {elapsed:.2f} s after its last activity, with runtime.onSuspend held"
    assert f"suspend {starts}" in log()
    print(f"PASS: a runtime.onSuspend listener that never settles holds it for 5 s at most ({elapsed:.2f} s)")

    # An event that comes while runtime.onSuspend's listeners run keeps it, and it is told so.
    starts = send({"suspendHold": 2500})
    wait_until(log, lambda value: f"suspend {starts}" in value, "runtime.onSuspend")
    assert send("starts") == starts
    wait_until(log, lambda value: f"suspend canceled {starts}" in value, "runtime.onSuspendCanceled")
    assert session.run_async(BACKGROUND_RUNNING) is True
    assert send("starts") == starts
    print("PASS: an event while runtime.onSuspend runs keeps the background, which is told so")

    # A Manifest V2 background page runs as long as its extension; an event page stops like the others. By now both
    # have been idle for far longer than the timeout.
    session.go("about:extensions")
    assert session.run(BACKGROUND_STATE, ids["persistent"]) == "running"
    assert session.run(BACKGROUND_STATE, ids["event"]) == "inactive"
    print("PASS: a Manifest V2 background page keeps running, and an event page stops")


def check_idle_timeout_zero(session, idle_id):
    # The browser runs with a background idle timeout of 0, which keeps it running.
    session.go(f"chrome-extension://{idle_id}/page.html")
    assert session.run_async(SEND_MESSAGE, "starts") == 1
    time.sleep(4)
    assert session.run_async(BACKGROUND_RUNNING) is True
    assert session.run_async(SEND_MESSAGE, "starts") == 1
    print("PASS: with a timeout of 0, the background keeps running")


# Sends the browser a message of the extension APIs with chosen fields, as a renderer that lies would, and answers with
# the call's result, or "error <message>".
SEND_EXTENSION_IPC = """
const [message, fields, done] = arguments;
internals.sendExtensionIpcForTesting(message, JSON.stringify(fields)).then(
    result => done(result === undefined ? "undefined" : result),
    error => done("error " + (error?.message ?? error)));
"""


def send_extension_ipc(session, message, **fields):
    return session.run_async(SEND_EXTENSION_IPC, message, fields)


# The extension events and injections that the renderer of the current page received.
def extension_events_received(session):
    return json.loads(session.run("return internals.extensionEventsReceivedForTesting()"))


# Waits for the browser to log that it killed a renderer for a message it sent, the count-th time it did, and returns
# the log line.
def expect_kill(log, message_name, count=1):
    pattern = re.compile(rf"terminating helper process \d+: {re.escape(message_name)} rejected: [^\n]*")
    deadline = time.monotonic() + helpers["EVENT_TIMEOUT_SECONDS"]
    while True:
        if len(matches := pattern.findall(Path(log).read_text(errors="replace"))) >= count:
            return matches[count - 1]
        if time.monotonic() >= deadline:
            raise AssertionError(f"The browser killed no renderer for {message_name} (kill {count})")
        time.sleep(0.1)


def kills_for(log, message_name):
    return len(re.findall(rf"terminating helper process \d+: {re.escape(message_name)} rejected", Path(log).read_text(errors="replace")))


def check_ipc_harness(session, web_page, other_site_page, log, trust_id):
    session.go(web_page)
    session.wait_for("return document.documentElement.dataset.trust", lambda value: value == "content script ran", "Trust's content script")

    # The page's renderer, which hosts Trust's content script, may call what a content script may.
    result = send_extension_ipc(session, "did_call_extension_api", extension_id=trust_id, api="storage.local.set", arguments='[{"value": "harness"}]')
    assert not result.startswith("error"), result
    session.wait_for("return document.documentElement.dataset.trustStorage", lambda value: value == 'local "harness"', "storage.onChanged in the content script")
    received = extension_events_received(session)
    assert any(r["message"] == "dispatch_extension_event" and r["extensionId"] == trust_id and r["event"] == "storage.onChanged" for r in received), received
    print("PASS: internals sends extension API calls and lists the events its renderer received")

    # A renderer that hosts none of Trust's contexts can't call for it.
    session.go(other_site_page)
    result = send_extension_ipc(session, "did_call_extension_api", extension_id=trust_id, api="storage.local.get", arguments='["value"]')
    assert result.startswith("error"), result
    assert extension_events_received(session) == [], "a renderer with no context of Trust received its events"
    print("PASS: a call for an extension that the page hosts no context of is refused")

    # The other messages are sent as asked, which the checks to come decide on.
    assert send_extension_ipc(session, "finalize_same_document", url=other_site_page + "#harness") == "undefined"
    assert send_extension_ipc(session, "unknown_message").startswith("error")

    # The browser's log says when it kills a renderer for a message it sent.
    # NB: The renderer dies while it runs the script, so the command fails.
    helpers["request"](session.port, "POST", f"/session/{session.id}/execute/sync", {"script": "internals.sendBadIpcMessageForTesting('cookie-request-unknown-page-id')", "args": []})
    expect_kill(log, "did_request_cookie")
    print("PASS: the log tells which message got a renderer killed")


# A renderer reports the URL a document takes without a navigation, which can only be one of the document's origin. The
# browser kills a renderer that reports another.
def check_same_document_urls(session, web_page, other_site_page, log, trust_id):
    kill = re.compile(r"terminating helper process \d+: request_history_operation rejected: a same-document navigation to a URL of another origin")

    def push(forged_url, fragment):
        session.go(web_page)
        session.wait_for("return document.readyState", lambda state: state == "complete", "the page to load")
        assert send_extension_ipc(session, "finalize_same_document", url=forged_url) == "undefined"
        # NB: A renderer that is killed while it runs the script fails the command.
        helpers["request"](session.port, "POST", f"/session/{session.id}/execute/sync", {"script": "history.pushState(null, '', arguments[0])", "args": [fragment]})
        time.sleep(0.5)
        return len(kill.findall(Path(log).read_text(errors="replace")))

    kills = len(kill.findall(Path(log).read_text(errors="replace")))
    for forged in (other_site_page + "#forged", f"chrome-extension://{trust_id}/page.html", "file:///etc/passwd"):
        killed = push(forged, "#pushed")
        assert killed == kills + 1, f"The browser killed no renderer for a same-document navigation to {forged}"
        kills = killed
    # A page's own same-document navigations are believed.
    assert push(web_page + "?own#fragment", "#own") == kills
    assert session.run("return location.hash") == "#own"
    print("PASS: the browser kills a renderer that reports a same-document URL of another origin")


def check_document_claims(session, web_page, log, trust_id):
    session.go(web_page)
    session.wait_for("return document.documentElement.dataset.trust", lambda value: value == "content script ran", "Trust's content script")

    def call(api="storage.local.get", arguments='["value"]', **context):
        return send_extension_ipc(session, "did_call_extension_api", extension_id=trust_id, api=api, arguments=arguments, context=context)

    # A call names the document that made it, which the UI process knows by the same ID.
    assert not call().startswith("error")

    # A call from a document the frame no longer shows can be a race, so it is refused, and the renderer kept.
    forged = "0000000000000001" + "0000000000000001"
    for document_id in (forged, None):
        result = call(documentId=document_id)
        assert result.startswith("error") and "document of the context is gone" in result, f"{document_id}: {result}"
    print("PASS: a call from a document the frame no longer shows is refused")

    # A content script's call from a frame the browser doesn't know is refused, even one that claims to show the first
    # document of a new frame, which the browser hears of before scripts run in it.
    for url in ("about:blank", "about:srcdoc"):
        result = call(frameId=2**40 + 7, url=url)
        assert result.startswith("error") and "frame of the context is gone" in result, f"{url}: {result}"
    print("PASS: a content script's call from a frame the browser doesn't know is refused")

    # The extension is told the URL of the document as the browser knows it, which follows the page's own
    # same-document navigations, and not the URL the renderer claims.
    session.run("history.pushState(null, '', '/pushed?query#fragment')")
    pushed_url = session.run("return location.href")
    assert pushed_url.endswith("/pushed?query#fragment"), pushed_url
    answer = call(api="runtime.sendMessage", arguments='["where"]', url="https://forged.example/")
    assert not (isinstance(answer, str) and answer.startswith("error")), answer
    answer = json.loads(answer) if isinstance(answer, str) else answer
    assert answer["url"] == pushed_url and answer["frameId"] == 0, answer
    # A page that routes by its URL may call at once after it changes it, before the browser hears of the change, so a
    # URL of the document's origin, which it could have changed to, is believed.
    routed_url = pushed_url.split("#")[0] + "#/routed"
    answer = call(api="runtime.sendMessage", arguments='["where"]', url=routed_url)
    answer = json.loads(answer) if isinstance(answer, str) else answer
    assert answer["url"] == routed_url, answer
    assert "did_call_extension_api rejected" not in Path(log).read_text(errors="replace"), "A renderer was killed for an honest call"
    print("PASS: the extension is told the URL of the caller's document, which follows pushState, and no URL of another origin")

    # A frame whose document isn't the extension's runs no extension page, which only a renderer that lies claims.
    # NB: The renderer dies while it runs the script, so the command fails.
    helpers["request"](session.port, "POST", f"/session/{session.id}/execute/async", {
        "script": SEND_EXTENSION_IPC,
        "args": ["did_call_extension_api", {"extension_id": trust_id, "api": "storage.local.get", "arguments": '["value"]', "context": {"contextType": "extension_page"}}],
    })
    expect_kill(log, "did_call_extension_api")
    print("PASS: the browser kills a renderer that claims an extension page in a web page's frame")


# Injects a function into the other tab of a web page on localhost, from a page of the extension, and answers "ok" or
# "error <message>".
INJECT_INTO_LOCALHOST_TAB = """
const done = arguments[0];
chrome.tabs.query({}).then(tabs => {
    const tab = tabs.find(tab => tab.url?.startsWith("http://localhost"));
    return chrome.scripting.executeScript({ target: { tabId: tab.id }, func: () => 1 });
}).then(() => done("ok"), error => done("error " + error.message));
"""


# A script that an extension injects into a document's isolated world is a content script of the extension, which may
# call it from that document, and from no document the frame shows after it.
def check_injected_scripts_stay_with_their_document(session, other_site_page, trust_id):
    def call():
        return send_extension_ipc(session, "did_call_extension_api", extension_id=trust_id, api="storage.local.get", arguments='["value"]')

    tab = session.request("GET", "/window")
    session.go(other_site_page + "injected")
    assert call().startswith("error"), "A page with no content script of the extension called it"

    session.new_tab()
    session.go(f"chrome-extension://{trust_id}/frame.html")
    assert session.run_async(INJECT_INTO_LOCALHOST_TAB) == "ok"
    session.request("DELETE", "/window")
    session.switch_to(tab)
    assert not call().startswith("error"), "The injected script couldn't call the extension"

    session.go(other_site_page + "next")
    result = call()
    assert result.startswith("error"), f"The next document of the frame called the extension as the injected one: {result}"
    print("PASS: a script an extension injects may call it from that document, and not from the next one")


# The browser sends a script an extension injects with the document it checked the extension may reach, and the
# renderer runs it only in that document. A document is committed in its renderer before the browser hears of it, so a
# script injected as the browser tells of the commit runs in the new document, whether it comes from the same process,
# another one, or the session history.
def check_injections_follow_commits(session, web_page, other_site_page, commit_id):
    def injections():
        entries = session.run_async("const done = arguments[0]; chrome.storage.local.get('injections').then(items => done(items.injections ?? []))")
        return [entry for entry in entries if entry["committed"].startswith("http")]

    def committed(url):
        session.wait_for("return location.href", lambda value: value == url, url)

    tab = session.request("GET", "/window")
    session.new_tab()
    extension_tab = session.request("GET", "/window")
    session.switch_to(tab)

    first, second, other = web_page + "commit-first", web_page + "commit-second", other_site_page + "commit-other"
    for url in (first, second, other):
        session.go(url)
        committed(url)
    session.request("POST", "/back", {})
    committed(second)
    session.request("POST", "/back", {})
    committed(first)
    expected = [first, second, other, second, first]

    session.switch_to(extension_tab)
    session.go(f"chrome-extension://{commit_id}/page.html")
    deadline = time.monotonic() + helpers["EVENT_TIMEOUT_SECONDS"]
    while len(entries := injections()) < len(expected) and time.monotonic() < deadline:
        time.sleep(0.1)
    assert [entry["committed"] for entry in entries] == expected, entries
    for entry in entries:
        assert "error" not in entry, entry
        assert len(entry["ran"]) == 1 and entry["ran"][0]["url"] == entry["committed"], f"An injection ran in another document than the one that committed: {entry}"
    session.request("DELETE", "/window")
    session.switch_to(tab)
    print("PASS: a script injected as a document commits runs in that document, from any process or the history")


# A content script runs in a frame's first document before the frame has loaded anything, and may call the extension at
# once, as Vimium's do. The renderer tells the browser of the frame before that, so the browser knows the frame each call
# comes from and the document it shows.
def check_calls_from_new_frames(session, web_page, log):
    session.go(web_page + "frames")
    expected_urls = {"content-script": "about:blank", "parser": "about:blank", "script": "about:blank", "srcdoc": "about:srcdoc"}
    rows = session.wait_for(
        """return [...document.querySelectorAll('iframe')].map(frame => {
            const root = frame.contentDocument?.documentElement;
            return [frame.name, root?.getAttribute('data-frames-at-once'), root?.getAttribute('data-frames-microtask')];
        })""",
        lambda rows: len(rows) == len(expected_urls) and all(row[1] and row[2] for row in rows),
        "Frames's answers in every frame",
    )
    frame_ids = set()
    for name, *results in rows:
        for result in map(json.loads, results):
            assert "error" not in result, f"A call from frame {name} failed: {result}"
            assert result["url"] == expected_urls[name], f"Frame {name} showed {result['url']}"
            answer = result["answer"]
            assert answer["url"] == expected_urls[name], f"The browser took a call from frame {name} to come from {answer}"
            assert answer["frameId"], f"The browser took a call from frame {name} to come from the top frame: {answer}"
            frame_ids.add((name, answer["frameId"]))
    assert len({frame_id for _, frame_id in frame_ids}) == len(expected_urls), f"Frames share an ID: {frame_ids}"

    # No call came from a frame that the browser didn't know of.
    text = Path(log).read_text(errors="replace")
    assert "shows no document the page hosts" not in text, "A call came from a frame the browser didn't know of"
    print("PASS: calls from the first document of a new frame come from a frame the browser knows")



# Sends Trust's background page a message from the extension page in the current tab, and returns the answer.
def to_trust_background(session, message):
    answer = session.run_async(SEND_MESSAGE, message)
    assert not (isinstance(answer, str) and answer.startswith("error")), f"{message}: {answer}"
    return answer


# Runs script in the index-th frame of the current page.
def run_in_frame(session, index, script):
    session.request("POST", "/frame", {"id": index})
    try:
        return session.run(script)
    finally:
        session.request("POST", "/frame/parent", {})


def trust_events(records, trust_id, event=None):
    return [r for r in records if r["message"] == "dispatch_extension_event" and r["extensionId"] == trust_id and (event is None or r["event"] == event)]


# The browser sends an extension's events only to the processes hosting the contexts that may receive them: its pages,
# and its content scripts for the events of storage and the messages sent to their tab. A process hosting none of them
# hears nothing.
def check_event_recipients(session, web_page, other_site_page, trust_id, war_id):
    # A page of 127.0.0.1, where Trust's content script runs, framing a page of Trust, one of War and one of another site.
    web_tab = session.request("GET", "/window")
    query = urllib.parse.urlencode([("src", f"chrome-extension://{trust_id}/frame.html"), ("src", f"chrome-extension://{war_id}/allowed.html"), ("src", other_site_page + "inner")], doseq=True)
    session.go(web_page + "embed?" + query)
    session.wait_for("return document.documentElement.dataset.trust", lambda value: value == "content script ran", "Trust's content script")
    trust_frame_id = int(wait_until(lambda: run_in_frame(session, 0, "return document.documentElement.dataset.frameId"), lambda value: value is not None, "Trust's frame"))
    answer = json.loads(send_extension_ipc(session, "did_call_extension_api", extension_id=trust_id, api="runtime.sendMessage", arguments='["where"]'))
    tab_id = answer["tabId"]

    def web_page_events(event=None):
        session.switch_to(web_tab)
        return trust_events(extension_events_received(session), trust_id, event)

    def frame_events(index):
        session.switch_to(web_tab)
        session.request("POST", "/frame", {"id": index})
        try:
            return trust_events(extension_events_received(session), trust_id)
        finally:
            session.request("POST", "/frame/parent", {})

    def frame_received(index=0):
        session.switch_to(web_tab)
        return json.loads(run_in_frame(session, index, "return document.documentElement.dataset.received ?? '[]'"))

    # A page of Trust in a tab of its own, framing a page of another site.
    session.new_tab()
    extension_tab = session.request("GET", "/window")
    session.go(f"chrome-extension://{trust_id}/page.html#{other_site_page}framed-by-extension")
    session.wait_for("return typeof chrome?.runtime?.sendMessage", lambda value: value == "function", "chrome.runtime")

    # runtime.sendMessage from a page of the extension goes to its pages, among them its frame in the web page, and not
    # to the web page's process.
    before = len(web_page_events("runtime.onMessage"))
    session.switch_to(extension_tab)
    to_trust_background(session, {"forFrames": "every page"})
    session.wait_for("return 1", lambda _: {"forFrames": "every page"} in frame_received(), "the message in Trust's frame")
    assert len(web_page_events("runtime.onMessage")) == before, "The web page's process was sent a message between the extension's pages"
    print("PASS: runtime.sendMessage reaches the extension's frame in a web page, and not the web page's process")

    # tabs.sendMessage goes to the extension's contexts in the tab: its content script, and its own frame, as in Chromium.
    session.switch_to(extension_tab)
    to_trust_background(session, {"toTab": tab_id, "message": {"ping": "all"}})
    session.switch_to(web_tab)
    session.wait_for("return document.documentElement.dataset.trustReceived ?? '[]'", lambda value: {"ping": "all"} in json.loads(value), "the message in the content script")
    session.wait_for("return 1", lambda _: {"ping": "all"} in frame_received(), "the message in Trust's frame")
    # One frame of the tab gets it alone.
    session.switch_to(extension_tab)
    answer = to_trust_background(session, {"toTab": tab_id, "message": {"ping": "frame"}, "options": {"frameId": trust_frame_id}})
    assert answer == {"answer": {"from": "extension frame"}}, answer
    session.switch_to(web_tab)
    assert {"ping": "frame"} not in json.loads(session.run("return document.documentElement.dataset.trustReceived")), "A message for Trust's frame reached the content script"
    # Neither the frame of another site, nor that of another extension, is sent anything of Trust's.
    assert frame_events(2) == [], f"The frame of another site was sent Trust's events: {frame_events(2)}"
    assert frame_events(1) == [], f"War's frame was sent Trust's events: {frame_events(1)}"
    print("PASS: tabs.sendMessage reaches the extension's content scripts and frames in the tab, and no other process")

    # The content script gets no change of session storage while the extension keeps it from content scripts (poc8).
    session.switch_to(extension_tab)
    to_trust_background(session, {"session": "secret"})
    to_trust_background(session, {"set": "after the secret"})
    session.switch_to(web_tab)
    session.wait_for("return document.documentElement.dataset.trustStorage", lambda value: value == 'local "after the secret"', "storage.onChanged of local storage")
    areas = session.run("return document.documentElement.dataset.trustStorageAreas").split()
    assert "session" not in areas, f"The content script heard of a change to session storage: {areas}"
    assert web_page_events("storage.session.onChanged") == [], "The web page's process was sent a change of session storage"
    # Once the extension opens session storage to content scripts, they hear of its changes.
    session.switch_to(extension_tab)
    to_trust_background(session, {"accessLevel": "TRUSTED_AND_UNTRUSTED_CONTEXTS"})
    to_trust_background(session, {"session": "shared"})
    session.switch_to(web_tab)
    session.wait_for("return document.documentElement.dataset.trustStorage", lambda value: value == 'session "shared"', "storage.onChanged of session storage")
    session.switch_to(extension_tab)
    to_trust_background(session, {"accessLevel": "TRUSTED_CONTEXTS"})
    print("PASS: content scripts hear of changes to session storage only while the extension lets them use it")

    # The events of tabs go to the extension's pages, and not to the processes of the frames in them.
    session.switch_to(extension_tab)
    session.wait_for("return document.documentElement.dataset.updates ?? 0", lambda value: int(value) > 0, "tabs.onUpdated in Trust's page")
    session.request("POST", "/frame", {"id": 0})
    try:
        framed_events = trust_events(extension_events_received(session), trust_id)
    finally:
        session.request("POST", "/frame/parent", {})
    assert framed_events == [], f"A web page framed by the extension's page was sent its events: {framed_events}"

    # A tab of another site, with nothing of Trust's, is sent nothing either, whatever the extension does.
    session.new_tab()
    session.go(other_site_page + "plain")
    session.switch_to(extension_tab)
    to_trust_background(session, {"set": "for every page"})
    session.go(f"chrome-extension://{trust_id}/page.html#{other_site_page}framed-again")
    session.wait_for("return typeof chrome?.runtime?.sendMessage", lambda value: value == "function", "chrome.runtime")
    for handle in session.handles():
        if handle in (web_tab, extension_tab):
            continue
        session.switch_to(handle)
        # NB: The extension's background page is a window too.
        if session.run("return location.protocol") == "chrome-extension:":
            continue
        records = trust_events(extension_events_received(session), trust_id)
        assert records == [], f"A tab with nothing of Trust's was sent its events: {records}"
    session.switch_to(web_tab)
    print("PASS: the processes of web pages that host none of the extension's contexts are sent none of its events")


# A renderer answers only the events and injections it was sent, for the frames it was sent them for. The browser
# kills one that answers another's, or for another frame.
def check_event_replies(session, web_page, other_site_page, log, trust_id):
    message = "did_finish_extension_event"
    kills = kills_for(log, message)

    web_tab = session.request("GET", "/window")
    session.go(web_page + "replies")
    session.wait_for("return document.documentElement.dataset.trust", lambda value: value == "content script ran", "Trust's content script")
    tab_id = json.loads(send_extension_ipc(session, "did_call_extension_api", extension_id=trust_id, api="runtime.sendMessage", arguments='["where"]'))["tabId"]

    session.new_tab()
    extension_tab = session.request("GET", "/window")
    session.go(f"chrome-extension://{trust_id}/frame.html")
    session.wait_for("return typeof chrome?.runtime?.sendMessage", lambda value: value == "function", "chrome.runtime")

    def forge_from_other_site(**fields):
        session.new_tab()
        session.go(other_site_page + "forger")
        # NB: The renderer may die while it runs the script, so the command may fail.
        helpers["request"](session.port, "POST", f"/session/{session.id}/execute/async", {"script": SEND_EXTENSION_IPC, "args": [message, fields]})

    # An answer to an event the browser never sent.
    forge_from_other_site(dispatch_id=str(2**62), has_response=False)
    expect_kill(log, message, kills := kills + 1)
    print("PASS: the browser kills a renderer that answers an event it never sent")

    # An answer to an event sent to another page: the content script holds its answer, which the sender still gets.
    session.switch_to(web_tab)
    before = len(trust_events(extension_events_received(session), trust_id, "runtime.onMessage"))
    session.switch_to(extension_tab)
    session.run(f"window.answer = undefined; chrome.runtime.sendMessage({{ toTab: {tab_id}, message: {{ hold: 2000 }} }}).then(answer => window.answer = answer)")
    session.switch_to(web_tab)
    # NB: The browser sends the message only to the tab's content script here, the one runtime.onMessage this process gets.
    held = wait_until(lambda: trust_events(extension_events_received(session), trust_id, "runtime.onMessage"), lambda records: len(records) > before, "the held message")
    dispatch_id = held[-1]["dispatchId"]
    forge_from_other_site(dispatch_id=dispatch_id, has_response=True, response_json='{"from": "forger"}')
    expect_kill(log, message, kills := kills + 1)
    session.switch_to(extension_tab)
    answer = session.wait_for("return window.answer", lambda value: value is not None, "the held answer")
    assert answer == {"answer": {"from": "content script", "held": True}}, answer
    print("PASS: the browser kills a renderer that answers an event sent to another page, and takes the answer of the one sent it")

    # The results of an injection, for a frame the page was not sent it for.
    session.new_tab()
    inject_tab = session.request("GET", "/window")
    session.go(other_site_page + "injected-late")
    session.switch_to(extension_tab)
    session.run(f"chrome.runtime.sendMessage({{ injectWithDelay: {json.dumps(other_site_page + 'injected-late')}, delay: 5000 }})")
    session.switch_to(inject_tab)
    records = session.wait_for("return internals.extensionEventsReceivedForTesting()", lambda value: '"inject_into_extension_frames"' in value, "the injection")
    dispatch_id = [r for r in json.loads(records) if r["message"] == "inject_into_extension_frames"][-1]["dispatchId"]
    helpers["request"](session.port, "POST", f"/session/{session.id}/execute/async", {"script": SEND_EXTENSION_IPC, "args": [message, {"dispatch_id": dispatch_id, "has_response": True, "response_json": '[{"frameId": 987654321, "result": "forged"}]'}]})
    expect_kill(log, message, kills := kills + 1)
    print("PASS: the browser kills a renderer that reports injection results for a frame it was not sent the injection for")

    # The frames that took a port, naming a frame the page was not offered it for. The page's own script answers before
    # its content script can, as it polls for the offer.
    session.switch_to(web_tab)
    session.run("""
        const channel = new MessageChannel();
        const seen = new Set(JSON.parse(internals.extensionEventsReceivedForTesting()).filter(r => r.event === "runtime.onConnect").map(r => r.dispatchId));
        channel.port1.onmessage = () => {
            const offer = JSON.parse(internals.extensionEventsReceivedForTesting()).find(r => r.event === "runtime.onConnect" && !seen.has(r.dispatchId));
            if (!offer)
                return channel.port2.postMessage(0);
            internals.sendExtensionIpcForTesting("did_finish_extension_event", JSON.stringify({ dispatch_id: offer.dispatchId, has_response: true, response_json: "[987654321]" }));
        };
        channel.port2.postMessage(0);
    """)
    session.switch_to(extension_tab)
    session.run(f"chrome.runtime.sendMessage({{ connectToTab: {tab_id} }})")
    expect_kill(log, message, kills := kills + 1)
    print("PASS: the browser kills a renderer that says a port was taken in a frame it wasn't offered it for")

# A port's ends are the documents that opened and took it. No other process may use it, even naming the frame and
# document of an end, and the next document of an end's frame may not either.
def check_ports_bound_to_documents(session, web_page, other_site_page, trust_id):
    # A page of 127.0.0.1, where Trust's content script runs, framing a page of another site.
    session.go(web_page + "embed?" + urllib.parse.urlencode({"src": other_site_page + "port-forger"}))
    session.wait_for("return document.documentElement.dataset.trust", lambda value: value == "content script ran", "Trust's content script")
    port_id = "5" * 32

    def port_call(api, arguments, **context):
        return send_extension_ipc(session, "did_call_extension_api", extension_id=trust_id, api=api, arguments=json.dumps(arguments), context=context)

    def from_frame(function):
        session.request("POST", "/frame", {"id": 0})
        try:
            return function()
        finally:
            session.request("POST", "/frame/parent", {})

    # The content script opens a port to the background page, which echoes what it is sent.
    assert not port_call("runtime.connect", [port_id, "bound"]).startswith("error")
    assert not port_call("runtime.port.postMessage", [port_id, "hello"]).startswith("error")

    def echoes():
        return [r for r in trust_events(extension_events_received(session), trust_id, "runtime.port.onMessage") if port_id in r["arguments"]]

    end = json.loads(wait_until(echoes, lambda records: records, "the echo")[-1]["target"])["frames"][0]

    # The process of the frame of another site may not post on the port, even naming the frame and document of the end.
    for context in ({}, {"frameId": end["frameId"], "documentId": end["documentId"], "contextType": "content_script"}):
        result = from_frame(lambda: port_call("runtime.port.postMessage", [port_id, "forged"], **context))
        assert isinstance(result, str) and result.startswith("error"), f"{context}: {result}"
    print("PASS: a process that hosts no end of a port may not post on it")

    # The tab's next document may not use the port its old document opened.
    session.go(web_page + "port-next")
    session.wait_for("return document.documentElement.dataset.trust", lambda value: value == "content script ran", "Trust's content script in the next document")
    for context in ({}, {"documentId": end["documentId"]}):
        result = port_call("runtime.port.postMessage", [port_id, "after"], **context)
        assert isinstance(result, str) and result.startswith("error"), f"{context}: {result}"
    print("PASS: the next document of a frame may not use the port its old document opened")


# A page that closes, as its process crashes, answers nothing it was sent. The browser gives up on it at once, and the
# sender hears so, as in Chromium.
def check_closed_page_forgets_dispatches(session, web_page, trust_id):
    web_tab = session.request("GET", "/window")
    session.go(web_page + "crashes")
    session.wait_for("return document.documentElement.dataset.trust", lambda value: value == "content script ran", "Trust's content script")
    tab_id = json.loads(send_extension_ipc(session, "did_call_extension_api", extension_id=trust_id, api="runtime.sendMessage", arguments='["where"]'))["tabId"]

    session.new_tab()
    extension_tab = session.request("GET", "/window")
    session.go(f"chrome-extension://{trust_id}/frame.html")
    session.wait_for("return typeof chrome?.runtime?.sendMessage", lambda value: value == "function", "chrome.runtime")
    session.run(f"window.answer = undefined; chrome.runtime.sendMessage({{ toTab: {tab_id}, message: {{ hold: 60000 }} }}).then(answer => {{ window.answer = answer; window.answeredAt = Date.now(); }})")

    # The content script holds its answer, and its process crashes.
    session.switch_to(web_tab)
    session.wait_for("return document.documentElement.dataset.trustReceived ?? '[]'", lambda value: {"hold": 60000} in json.loads(value), "the held message")
    crashed_at = time.time() * 1000
    # NB: The renderer dies while it runs the script, so the command fails.
    helpers["request"](session.port, "POST", f"/session/{session.id}/execute/sync", {"script": "internals.sendBadIpcMessageForTesting('cookie-request-unknown-page-id')", "args": []})

    session.switch_to(extension_tab)
    answer = session.wait_for("return [window.answer, window.answeredAt]", lambda value: value[0] is not None, "the answer after the crash")
    assert "error" in answer[0], f"The sender got an answer from a page that crashed: {answer[0]}"
    assert answer[1] - crashed_at < 1000, f"The sender heard of the crash {answer[1] - crashed_at:.0f} ms after it"
    print("PASS: a message to a page that closes while it holds the answer fails at once")


# A click gives the page one press, which opens one link in a new tab however many clicks its script dispatches. That
# holds for WebDriver's clicks as it does for the user's.
def check_synthetic_ctrl_clicks(session, web_page):
    original = session.request("GET", "/window")
    session.go(web_page + "ctrl-clicks")
    before = set(session.handles())
    session.click("#go")
    time.sleep(2)
    opened = set(session.handles()) - before
    assert len(opened) == 1, f"One click opened {len(opened)} tabs"

    for handle in opened:
        session.switch_to(handle)
        session.request("DELETE", "/window")
    session.switch_to(original)
    print("PASS: a click opens one link in a new tab however many clicks its script dispatches")


# Asks the browser, from an extension page, to open a URL with one of the APIs that take one, and answers "ok" or
# "error <message>".
OPEN_URL = """
const [api, tabId, url, done] = arguments;
const calls = {
    "tabs.create": () => chrome.tabs.create({ url, active: false }),
    "tabs.update": () => chrome.tabs.update(tabId, { url }),
    "windows.create": () => chrome.windows.create({ url }),
    "windows.create with two URLs": () => chrome.windows.create({ url: ["about:blank", url] }),
    "tabs.duplicate": () => chrome.tabs.duplicate(tabId),
};
calls[api]().then(() => done("ok"), error => done("error " + error.message));
"""

# The ID of a tab other than the extension page's own.
OTHER_TAB_ID = """
const done = arguments[0];
chrome.tabs.getCurrent().then(own => chrome.tabs.query({}).then(tabs => done(tabs.find(tab => tab.id !== own.id).id)));
"""


# An extension with no permissions may open web pages, its own pages and those others make accessible to it, but no URL
# that runs its script in what a tab shows (javascript:), none of the browser's own pages, and no local file, which
# would give the page the file's folder. A page planted in the downloads folder and opened so could have its process
# load every file next to it.
def check_extension_navigations(session, web_page, work, nav_id, war_id):
    victim = session.request("GET", "/window")
    session.go(web_page)
    session.new_tab()
    session.go(f"chrome-extension://{nav_id}/page.html")
    tab_id = session.run_async(OTHER_TAB_ID)

    downloads = work / "downloads"
    downloads.mkdir(exist_ok=True)
    (downloads / "secret.txt").write_text("CANARY-DOWNLOADS")
    planted = downloads / "planted.html"
    planted.write_text('<!doctype html><title>planted</title><iframe src="secret.txt"></iframe>')

    refused = {
        "javascript:document.title='PWNED'": "JavaScript URLs are not allowed in API based extension navigations.",
        " JAVASCRIPT:document.title='PWNED'": "JavaScript URLs are not allowed in API based extension navigations.",
        "about:settings": "Cannot navigate to about:settings",
        "about:extensions#x": "Cannot navigate to about:extensions#x",
        "view-source:" + web_page: "Cannot navigate to view-source: URLs",
        planted.as_uri(): "Cannot navigate to a file: URL",
        f"chrome-extension://{war_id}/secret.html": "Cannot navigate to a page of another extension",
        "mailto:someone@example.com": "Cannot navigate to mailto: URLs",
    }
    handles = set(session.handles())
    for url, message in refused.items():
        for api in ("tabs.create", "tabs.update", "windows.create", "windows.create with two URLs"):
            result = session.run_async(OPEN_URL, api, tab_id, url)
            assert result == "error " + message or result.startswith("error " + message), f"{api} {url!r}: {result!r}"
    time.sleep(1)
    assert set(session.handles()) == handles, "A refused URL opened a tab or window"
    session.switch_to(victim)
    assert session.run("return [document.title, location.href]") == ["web page", web_page]
    print("PASS: an extension can't open javascript:, about:, view-source:, file:, mailto: or another extension's pages")

    # It may open web pages, about:blank, data: URLs, its own pages and those another makes accessible to it.
    page = next(iter(set(session.handles()) - {victim}))
    allowed = {
        "data:text/html,<title>data page</title>": "data page",
        "page.html": "Navigator page",
        f"chrome-extension://{war_id}/for-extensions.js": None,
        web_page: "web page",
    }
    for url, title in allowed.items():
        session.switch_to(page)
        assert session.run_async(OPEN_URL, "tabs.update", tab_id, url) == "ok", url
        session.switch_to(victim)
        if title is not None:
            session.wait_for("return document.title", lambda value: value == title, f"the tab to show {url}")
        else:
            session.wait_for("return location.href", lambda value: value == url, f"the tab to show {url}")
        if url.startswith("data:"):
            assert session.run("return origin") == "null"

    # The browser's settings page runs no script the extension sends it, which would tell the browser to change them.
    session.go("about:settings")
    title = session.run("return document.title")
    session.switch_to(page)
    script = "javascript:ladybird.sendMessage('setNewTabPageURL','https://evil.example/');document.title='SENT';void 0"
    assert session.run_async(OPEN_URL, "tabs.update", tab_id, script).startswith("error JavaScript URLs are not allowed")
    # Duplicating a tab copies what it shows, but not a page of the browser's.
    assert session.run_async(OPEN_URL, "tabs.duplicate", tab_id, None) == "error Cannot duplicate a tab showing about:settings"
    time.sleep(1)
    session.switch_to(victim)
    assert session.run("return document.title") == title
    settings = work / "profile" / "config" / "Settings.json"
    assert not settings.exists() or "evil.example" not in settings.read_text(), settings.read_text()
    print("PASS: an extension can't script about:settings, nor duplicate its tab")
    session.switch_to(page)
    session.request("DELETE", "/window")
    session.switch_to(victim)


# What Cross's content scripts left on the document of the current frame.
CROSS_MARKERS = "return [document.documentElement.dataset.crossIsolated ?? null, document.documentElement.dataset.crossMain ?? null]"

# Adds frames to the page as arguments name them, by URL or, with null, a frame left on its first about:blank.
ADD_FRAMES = """
for (const url of arguments[0]) {
    const frame = document.createElement("iframe");
    if (url !== null)
        frame.src = url;
    document.body.append(frame);
}
"""


def cross_markers_in_frame(session, index):
    session.request("POST", "/frame", {"id": index})
    try:
        return session.run(CROSS_MARKERS)
    finally:
        session.request("POST", "/frame/parent", {})


# Scripts each tab with chrome.scripting, in its top-level document and then in all its frames, and says what happened.
SCRIPT_EVERY_TAB = """
const done = arguments[0];
(async () => {
    const own = await chrome.tabs.getCurrent();
    const outcomes = {};
    for (const tab of await chrome.tabs.query({})) {
        const key = tab.id === own.id ? "own page" : tab.url;
        const attempt = async call => {
            try {
                const results = await call();
                return results === undefined ? "ok" : results.map(result => result.result);
            } catch (error) {
                return "error " + error.message;
            }
        };
        outcomes[key] = {
            executeScript: await attempt(() => chrome.scripting.executeScript({ target: { tabId: tab.id }, func: () => location.href })),
            insertCSS: await attempt(() => chrome.scripting.insertCSS({ target: { tabId: tab.id }, css: "html { color: red }" })),
            allFrames: await attempt(() => chrome.scripting.executeScript({ target: { tabId: tab.id, allFrames: true }, func: () => location.href })),
        };
    }
    done(outcomes);
})();
"""

FRAMES_OF_EVERY_TAB = """
const done = arguments[0];
(async () => {
    const frames = {};
    for (const tab of await chrome.tabs.query({}))
        frames[tab.url] = (await chrome.webNavigation.getAllFrames({ tabId: tab.id })).map(frame => frame.url);
    done(frames);
})();
"""


# An extension may ask for every site and every frame, and still no script of its reaches an extension's pages: not
# another's, which would have it act with that extension's origin and read what it shows, and not its own, which have
# its APIs already. Nor do they reach web pages framed by another extension's pages, nor data: documents, which have
# no origin of a site that host permissions could name. A web page is no different from before.
def check_extension_pages_are_kept_from_extensions(session, web_page, cross_id, war_id):
    war_page = f"chrome-extension://{war_id}/secret.html"
    war_frame = f"chrome-extension://{war_id}/allowed.html"
    data_page = "data:text/html,<title>data page</title><p>data"

    session.go(web_page)
    session.wait_for(CROSS_MARKERS, lambda markers: markers == [cross_id, "ran"], "Cross's content scripts in a web page")
    session.run(ADD_FRAMES, [war_frame, data_page])
    time.sleep(1.5)
    assert cross_markers_in_frame(session, 0) == [None, None], "Cross's content scripts ran in War's page in a frame"
    assert cross_markers_in_frame(session, 1) == [None, None], "Cross's content scripts ran in a data: frame"

    for page in (war_page, f"chrome-extension://{cross_id}/page.html", data_page):
        session.go(page)
        time.sleep(1)
        assert session.run(CROSS_MARKERS) == [None, None], f"Cross's content scripts ran in {page}"
    # War's own content script, for <all_urls>, does not run in War's pages either.
    session.go(war_page)
    time.sleep(1)
    assert session.run("return document.documentElement.dataset.warId ?? null") is None, "War's content script ran in its own page"

    # A web page framed by War's page.
    session.run(ADD_FRAMES, [web_page])
    time.sleep(1.5)
    assert cross_markers_in_frame(session, 0) == [None, None], "Cross's content scripts ran in a web page framed by War's page"
    print("PASS: content scripts run in no extension's pages, in no web page they frame, and in no data: document")

    # chrome.scripting reaches none of them either, nor the extension's own page, but still reaches the web page.
    tabs = {}
    session.go(web_page)
    session.run(ADD_FRAMES, [war_frame])
    for url in (war_page, data_page):
        tabs[url] = session.new_tab()
        session.go(url)
    session.new_tab()
    session.go(f"chrome-extension://{cross_id}/page.html")
    outcomes = session.run_async(SCRIPT_EVERY_TAB)
    other_extension = "error Cannot access a chrome-extension:// URL of different extension"
    assert outcomes[war_page] == {"executeScript": other_extension, "insertCSS": other_extension, "allFrames": other_extension}, outcomes
    for url in ("own page", data_page):
        for call, outcome in outcomes[url].items():
            assert isinstance(outcome, str) and outcome.startswith("error Cannot access the contents of frame 0"), (url, call, outcomes)
    assert outcomes[web_page] == {"executeScript": [web_page], "insertCSS": "ok", "allFrames": [web_page]}, outcomes
    print("PASS: chrome.scripting reaches no extension's pages, the extension's own included, and no data: document")

    # webNavigation leaves War's frame out of the web page's frames, as Chromium does.
    frames = session.run_async(FRAMES_OF_EVERY_TAB)
    assert frames[web_page] == [web_page], frames
    assert frames[data_page] == [data_page], frames

    # Nor may an extension ask for extension pages as a host.
    session.run(REQUEST_BUTTON)
    requested = click_request(session, {"origins": ["chrome-extension://*/*"]}, 1)
    assert requested == {"error": "Invalid value for origin pattern chrome-extension://*/*"}, requested
    origins = session.run_async("chrome.permissions.getAll().then(all => arguments[0](all.origins))")
    assert origins == ["<all_urls>"], origins
    print("PASS: webNavigation leaves out other extensions' frames, and no extension may ask for extension pages")

    for handle in session.handles()[1:]:
        session.switch_to(handle)
        session.request("DELETE", "/window")
    session.switch_to(session.handles()[0])


def check_content_scripts_may_not_name_extension_pages(session):
    session.go("about:extensions")
    errors = session.wait_for(
        "return [...document.querySelectorAll('.load-error')].map(row => row.textContent)",
        lambda errors: len(errors) == 1,
        "Crossbad's load error",
    )
    assert "xext-bad-ext" in errors[0] and "invalid matches pattern" in errors[0], errors
    print("PASS: an extension whose content scripts name extension pages does not load")


REGISTRAR_MARKERS = "return [document.documentElement.dataset.registrarIsolated ?? null, document.documentElement.dataset.registrarMain ?? null]"

# Calls a chrome.scripting function with the arguments given, and says what it gave.
SCRIPTING_CALL = """
const [name, argument, done] = arguments;
chrome.scripting[name](argument).then(value => done(value === undefined ? "ok" : value), error => done("error " + error.message));
"""


# An extension with only the scripting permission may register content scripts for any pattern, as it may be granted
# the hosts later, but they run only where it has host access: otherwise it would need no host permission to read and
# change every page. Patterns of schemes content scripts may not run in are refused, and the call changes nothing.
def check_registered_content_scripts_need_host_access(session, web_page, registrar_id):
    page = f"chrome-extension://{registrar_id}/page.html"
    session.go(page)
    register = lambda scripts: session.run_async(SCRIPTING_CALL, "registerContentScripts", scripts)
    registered_ids = lambda: [script["id"] for script in session.run_async(SCRIPTING_CALL, "getRegisteredContentScripts", None)]

    assert register([{"id": "isolated", "matches": ["<all_urls>"], "js": ["spy.js"]}]) == "ok"
    assert register([{"id": "main", "matches": ["<all_urls>"], "js": ["main-spy.js"], "world": "MAIN"}]) == "ok"
    for pattern in ("chrome-extension://*/*", f"chrome-extension://{registrar_id}/*", "data:*", "about:blank"):
        outcome = register([{"id": "valid", "matches": ["http://127.0.0.1/*"], "js": ["spy.js"]}, {"id": "bad", "matches": [pattern], "js": ["spy.js"]}])
        assert outcome == f"error Invalid url pattern '{pattern}'", (pattern, outcome)
    outcome = register([{"id": "bad", "matches": ["http://127.0.0.1/*"], "excludeMatches": ["chrome-extension://*/*"], "js": ["spy.js"]}])
    assert outcome == "error Invalid url pattern 'chrome-extension://*/*'", outcome
    outcome = session.run_async(SCRIPTING_CALL, "updateContentScripts", [{"id": "isolated", "matches": ["chrome-extension://*/*"]}])
    assert outcome == "error Invalid url pattern 'chrome-extension://*/*'", outcome
    assert registered_ids() == ["isolated", "main"], registered_ids()

    session.go(web_page)
    time.sleep(1)
    assert session.run(REGISTRAR_MARKERS) == [None, None], "Registrar's content scripts ran without host access"

    # Narrowing the patterns to the very host it may ask for gives it no access either.
    session.go(page)
    outcome = session.run_async(SCRIPTING_CALL, "updateContentScripts", [{"id": "isolated", "matches": ["http://127.0.0.1/*"]}])
    assert outcome == "ok", outcome
    session.go(web_page)
    time.sleep(1)
    assert session.run(REGISTRAR_MARKERS) == [None, None], "Registrar's content scripts ran without host access"
    print("PASS: registered content scripts run only with host access, and may not name extension pages or data:")

    # Once the user grants the host, both run there.
    session.go(page)
    session.run(REQUEST_BUTTON)
    assert click_request(session, {"origins": ["http://127.0.0.1/*"]}, 1) == {"granted": True}
    session.go(web_page)
    session.wait_for(REGISTRAR_MARKERS, lambda markers: markers == ["ran", "ran"], "Registrar's content scripts once granted the host")
    print("PASS: registered content scripts run once the user grants the host")


@contextlib.contextmanager
def browser(webdriver_binary, work, extensions=("mark-ext", "msg-ext"), *arguments, log=None):
    # With a log, the browser's output goes there, where expect_kill() looks for the renderers it killed.
    output = open(log, "w+b") if log is not None else None
    process, port = helpers["launch_webdriver"](
        webdriver_binary,
        "--headless",
        f"--profile-path={work / 'profile'}",
        *(f"--load-extension={work / name}" for name in extensions),
        *arguments,
        **({"output": output, "stderr": subprocess.STDOUT} if output is not None else {}),
    )
    session = None
    try:
        session = Session(port, helpers["create_session"](port))
        yield session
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
            if output is not None:
                output.close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    webdriver_binary = parser.parse_args().webdriver_binary

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), WebPageHandler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    web_page = f"http://127.0.0.1:{server.server_address[1]}/"

    try:
        with tempfile.TemporaryDirectory() as work:
            work = Path(work)
            for name in (
                "mark-ext",
                "msg-ext",
                "cmd-ext",
                "notify-ext",
                "mv3-ext",
                "idle-ext",
                "persistent-ext",
                "event-page-ext",
                "trust-ext",
                "frames-ext",
                "csp-page-ext",
                "war-ext",
                "optional-ext",
                "nav-ext",
                "xext-ext",
                "xext-bad-ext",
                "reg-ext",
                "leak-ext",
                "commit-ext",
            ):
                shutil.copytree(EXTENSIONS / name, work / name)

            # A copy of Marker under another name, whose manifest is broken at first.
            broken = work / "second-ext"
            shutil.copytree(EXTENSIONS / "mark-ext", broken)
            good_manifest = (broken / "manifest.json").read_text().replace('"Marker"', '"Second"')
            (broken / "manifest.json").write_text("{ not json")

            with browser(webdriver_binary, work) as session:
                ids = extension_ids(session, 2)
                check_options_tab_closes(session, ids["marker"])
                check_content_scripts(session, web_page, ids["marker"])
                check_extension_pages(session, web_page, ids["marker"])
                check_messaging(session, ids["message"])
                check_file_access_opt_in(session, ids["marker"], work)
                check_private_browsing_opt_in(session, ids["marker"], work)
                set_enabled(session, ids["marker"], False)

            with browser(webdriver_binary, work, ("mark-ext", "msg-ext", "second-ext")) as session:
                check_state_after_restart(session, web_page, work, ids["marker"])
                check_reload_and_remove(session, web_page, work, ids["marker"])
                check_try_again(session, broken, good_manifest)

            # The internals object presses keys as the user would, through the browser process.
            with browser(webdriver_binary, work, ("cmd-ext", "notify-ext"), "--expose-internals-object") as session:
                ids = extension_ids(session, 2)
                commands_id = ids["commands"]
                check_notifications_api(session, ids["notifications"], commands_id)
                check_commands(session, web_page, commands_id)
                check_active_tab_on_local_files(session, work, commands_id)
                check_changing_shortcuts(session, web_page, commands_id)

            with browser(webdriver_binary, work, ("leak-ext",)) as session:
                check_isolated_world_values_stay(session, web_page)

            with browser(webdriver_binary, work, ("mv3-ext",), "--expose-internals-object") as session:
                mv3_id = extension_ids(session, 1)["mv3"]
                check_mv3_apis(session, web_page, mv3_id)
                check_context_menu(session, web_page, mv3_id)
                check_windows(session, web_page, mv3_id)
                check_window_focus_changes(session, web_page, mv3_id)
                check_invalid_url_patterns(session, mv3_id)
                check_webauthn_interfaces(session, web_page)

            # Trust's content script runs on 127.0.0.1 only, so localhost is a page of another site that hosts none.
            other_site_page = f"http://localhost:{server.server_address[1]}/"
            log = work / "trust.log"
            with browser(webdriver_binary, work, ("trust-ext",), "--expose-internals-object", log=log) as session:
                trust_id = extension_ids(session, 1)["trust"]
                check_document_claims(session, web_page, log, trust_id)
                check_ipc_harness(session, web_page, other_site_page, log, trust_id)
                check_same_document_urls(session, web_page, other_site_page, log, trust_id)
                check_injected_scripts_stay_with_their_document(session, other_site_page, trust_id)
                check_ports_bound_to_documents(session, web_page, other_site_page, trust_id)

            log = work / "recipients.log"
            with browser(webdriver_binary, work, ("trust-ext", "war-ext"), "--expose-internals-object", log=log) as session:
                ids = extension_ids(session, 2)
                check_event_recipients(session, web_page, other_site_page, ids["trust"], ids["war"])
                check_event_replies(session, web_page, other_site_page, log, ids["trust"])
                check_closed_page_forgets_dispatches(session, web_page, ids["trust"])

            with browser(webdriver_binary, work, ("commit-ext",)) as session:
                check_injections_follow_commits(session, web_page, other_site_page, extension_ids(session, 1)["committer"])

            log = work / "frames.log"
            with browser(webdriver_binary, work, ("frames-ext",), log=log) as session:
                check_calls_from_new_frames(session, web_page, log)

            check_permissions_request_needs_ui_gesture(webdriver_binary, work)

            with browser(webdriver_binary, work, ("war-ext",)) as session:
                check_war_paths(session, web_page, extension_ids(session, 1)["war"])

            log = work / "csp.log"
            with browser(webdriver_binary, work, ("csp-page-ext",), log=log) as session:
                check_extension_page_csp(session, web_page, extension_ids(session, 1)["csp"], log)

            wasm = work / "csp-wasm-ext"
            shutil.copytree(EXTENSIONS / "csp-page-ext", wasm)
            manifest = json.loads((wasm / "manifest.json").read_text())
            manifest["content_security_policy"] = {"extension_pages": "script-src 'self' 'wasm-unsafe-eval'; object-src 'self'"}
            (wasm / "manifest.json").write_text(json.dumps(manifest))
            with browser(webdriver_binary, work, ("csp-wasm-ext",)) as session:
                check_manifest_csp_allowing_wasm(session, extension_ids(session, 1)["csp"])

            with browser(webdriver_binary, work, ("nav-ext", "war-ext")) as session:
                ids = extension_ids(session, 2)
                check_extension_navigations(session, web_page, work, ids["navigator"], ids["war"])

            with browser(webdriver_binary, work, ("xext-ext", "war-ext", "xext-bad-ext")) as session:
                ids = extension_ids(session, 2)
                check_content_scripts_may_not_name_extension_pages(session)
                check_extension_pages_are_kept_from_extensions(session, web_page, ids["cross"], ids["war"])

            with browser(webdriver_binary, work, ("reg-ext",), "--extension-prompt-answer-for-tests=accept") as session:
                check_registered_content_scripts_need_host_access(session, web_page, extension_ids(session, 1)["registrar"])

            with browser(webdriver_binary, work, ("idle-ext",), "--extension-background-idle-timeout=1") as session:
                check_idle_background(session, extension_ids(session, 1)["idle"])

            timing_extensions = ("idle-ext", "persistent-ext", "event-page-ext")
            with browser(webdriver_binary, work, timing_extensions, "--extension-background-idle-timeout=2") as session:
                check_idle_timing(session, extension_ids(session, 3))

            with browser(webdriver_binary, work, ("idle-ext",), "--extension-background-idle-timeout=0") as session:
                check_idle_timeout_zero(session, extension_ids(session, 1)["idle"])

            display = work / "display-ext"
            shutil.copytree(EXTENSIONS / "nothing-ext", display)
            manifest = {
                "manifest_version": 3,
                "name": DISPLAY_TEXT_NAME,
                "version": "1",
                "description": "First\nline\u0007 \u202esecond",
            }
            (display / "manifest.json").write_text(json.dumps(manifest))
            with browser(webdriver_binary, work, ("display-ext",)) as session:
                check_display_text(session)
                check_synthetic_ctrl_clicks(session, web_page)

            # Folders the user installed with Load Unpacked… are kept in the profile; one of them has since gone.
            installed = work / "installed-ext"
            shutil.copytree(EXTENSIONS / "mark-ext", installed)
            manifest = installed / "manifest.json"
            manifest.write_text(manifest.read_text().replace('"Marker"', '"Installed"'))
            gone = work / "gone-ext"
            state_path = extensions_state(work)
            state = json.loads(state_path.read_text())
            assert state["schema"] == 2, state
            # Neither has loaded yet, so they wait to be tried as the browser starts, as they would after a failure.
            state["unpacked_failures"] = [str(installed.resolve()), str(gone)]
            state_path.write_text(json.dumps(state))

            with browser(webdriver_binary, work, ("cmd-ext",)) as session:
                check_shortcuts_after_restart(session, commands_id)
                check_installed_folders(session, web_page, work, installed.resolve(), gone)
    finally:
        server.shutdown()


if __name__ == "__main__":
    main()
