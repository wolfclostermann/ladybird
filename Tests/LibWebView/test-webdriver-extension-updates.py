#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

# Installs an extension from a stand-in for the Chrome Web Store with about:extensions' Add from Web Store…, and updates
# it with Check for Updates, chrome.runtime.requestUpdateCheck, Reload and a restart. The stand-in answers Chromium's
# update protocol with .crx files that the test signs, of the extensions/upd-ext folder at several versions.

import argparse
import base64
import http.server
import json
import runpy
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse

from pathlib import Path

tests = runpy.run_path(str(Path(__file__).with_name("test-webdriver-extensions.py")))
make_crx = runpy.run_path(str(Path(__file__).parent / "Extensions" / "tools" / "make_crx.py"))
EXTENSIONS = Path(__file__).parent / "Extensions" / "extensions"


def browser(webdriver_binary, work, extensions, *arguments, prompt_answer="accept"):
    # The browser asks the user before it installs an extension afresh, or one that would gain permissions. The tests
    # answer for them.
    return tests["browser"](webdriver_binary, work, extensions, *arguments, f"--extension-prompt-answer-for-tests={prompt_answer}")


wait_until = tests["wait_until"]


def version_tuple(version):
    return tuple(int(part) for part in version.split("."))


class FakeWebStore:
    def __init__(self):
        # The newest version of each extension, and its .crx file, by ID.
        self.extensions = {}
        self.requests = []
        store = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                url = urllib.parse.urlsplit(self.path)
                query = urllib.parse.parse_qs(url.query)
                store.requests.append(self.path)
                if url.path == "/service/update2/crx":
                    asked = urllib.parse.parse_qs(query.get("x", [""])[0])
                    extension_id = asked.get("id", [""])[0]
                    known = store.extensions.get(extension_id)
                    if query.get("response") == ["redirect"]:
                        if known is None:
                            return self.reply(204, b"", "text/plain")
                        self.send_response(302)
                        self.send_header("Location", f"/files/{extension_id}/{known[0]}.crx")
                        self.send_header("Content-Length", "0")
                        self.end_headers()
                        return
                    if known is None:
                        app = f'<app appid="{extension_id}" status="error-unknownApplication"/>'
                    elif version_tuple(known[0]) > version_tuple(asked.get("v", ["0"])[0]):
                        codebase = f"http://{self.headers['Host']}/files/{extension_id}/{known[0]}.crx"
                        app = f'<app appid="{extension_id}" status="ok"><updatecheck codebase="{codebase}" version="{known[0]}" status="ok"/></app>'
                    else:
                        app = f'<app appid="{extension_id}" status="ok"><updatecheck status="noupdate"/></app>'
                    body = f'<?xml version="1.0" encoding="UTF-8"?><gupdate xmlns="http://www.google.com/update2/response" protocol="2.0" server="prod">{app}</gupdate>'
                    return self.reply(200, body.encode(), "text/xml")
                parts = url.path.split("/")
                if len(parts) == 4 and parts[1] == "files" and parts[2] in store.extensions:
                    version, crx = store.extensions[parts[2]]
                    if parts[3] == f"{version}.crx":
                        return self.reply(200, crx, "application/x-chrome-extension")
                self.reply(404, b"", "text/plain")

            def reply(self, status, body, content_type):
                self.send_response(status)
                self.send_header("Content-Type", content_type)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def log_message(self, format, *args):
                pass

        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.update_url = f"http://127.0.0.1:{self.server.server_address[1]}/service/update2/crx"


# Packs upd-ext at a version, with more permissions if asked, signed with a key.
def pack_version(work, version, key, permissions=("storage",)):
    folder = work / f"upd-ext-{version}"
    shutil.rmtree(folder, ignore_errors=True)
    shutil.copytree(EXTENSIONS / "upd-ext", folder)
    manifest = json.loads((folder / "manifest.json").read_text())
    manifest["version"] = version
    manifest["permissions"] = list(permissions)
    (folder / "manifest.json").write_text(json.dumps(manifest))
    return make_crx["pack"](str(folder), str(key))


def install_from_store(session, link):
    session.go("about:extensions")
    session.click("#install-web-store")
    session.run("document.querySelector('#web-store-link').value = arguments[0]", link)
    session.click("#web-store-dialog button[value=install]")


def install_failure(session, expected):
    return session.wait_for(
        "const card = document.querySelector('#install-failure'); return card.classList.contains('hidden') ? '' : card.textContent",
        lambda text: expected in text,
        f"the install failure {expected!r}",
    )


# A click on the button, as the user's, which opens the prompt that approves an update only after one.
def click_update_and_allow(session, extension_id):
    session.click(f".extension[data-id='{extension_id}'] .extension-update button")


def row_text(session, extension_id):
    return session.run(f"return document.querySelector(`.extension[data-id='{extension_id}']`)?.textContent ?? ''")


# about:extensions draws its rows once the browser answers the page's loadExtensions message, which it sends after the
# page has loaded, so a navigation to it can finish before they are there.
def shown_row_text(session, extension_id):
    return session.wait_for(
        f"return document.querySelector(`.extension[data-id='{extension_id}']`)?.textContent ?? ''",
        lambda text: text != "",
        f"the row of {extension_id} on about:extensions",
    )


def version_shown(session, extension_id):
    session.go("about:extensions")
    return session.wait_for(
        f"return document.querySelector(`.extension[data-id='{extension_id}'] .extension-version`)?.textContent ?? ''",
        lambda shown: shown != "",
        "the version on about:extensions",
    )


def updates_folder(work):
    return work / "profile" / "data" / "Extensions" / "Updates"


def wait_for_version(session, extension_id, version):
    session.go("about:extensions")
    return session.wait_for(
        f"return document.querySelector(`.extension[data-id='{extension_id}'] .extension-version`)?.textContent ?? ''",
        lambda shown: shown == version,
        f"version {version} on about:extensions",
    )


def wait_until_background_stops(session, extension_id):
    session.go(f"chrome-extension://{extension_id}/page.html")
    wait_until(lambda: session.run_async(tests["BACKGROUND_RUNNING"]), lambda running: running is False, "the background page to stop while idle")


def storage_of(session, extension_id):
    session.go(f"chrome-extension://{extension_id}/page.html")
    return session.run_async("const done = arguments[0]; chrome.storage.local.get(null).then(done);")


# What runtime.onInstalled told the extension, once its background page has run.
def installed_by(session, extension_id, expected):
    wait_until(lambda: storage_of(session, extension_id).get("installed"), lambda installed: installed == expected, f"onInstalled with {expected}")


REQUEST_UPDATE_CHECK = """
const done = arguments[0];
chrome.runtime.requestUpdateCheck().then(done, error => done("error " + error.message));
"""


def check_installing(session, store, owner_key, other_key, extension_id, work):
    install_from_store(session, "https://example.com/detail/updatable/" + extension_id)
    install_failure(session, "not a Chrome Web Store link")
    print("PASS: a link that names no Web Store extension is refused")

    install_from_store(session, "a" * 32)
    install_failure(session, "does not have the extension")
    print("PASS: an extension the store doesn't have is refused")

    # A file that someone else signed is refused, though the store sent it for the ID.
    store.extensions[extension_id] = ("1.0", pack_version(work, "1.0", other_key))
    install_from_store(session, extension_id)
    install_failure(session, "different extension")
    print("PASS: a file signed with another key is refused")

    store.extensions[extension_id] = ("1.0", pack_version(work, "1.0", owner_key))
    install_from_store(session, f"https://chromewebstore.google.com/detail/updatable/{extension_id}?hl=en")
    wait_for_version(session, extension_id, "1.0")
    installed_by(session, extension_id, {"reason": "install", "previousVersion": None})
    assert version_shown(session, extension_id) == "1.0"
    assert "From the Chrome Web Store" in row_text(session, extension_id), row_text(session, extension_id)
    print("PASS: Add from Web Store… installs the extension a link names, which about:extensions says it came from")


def check_updates_while_idle(session, store, owner_key, extension_id, work):
    # The background page stops after a second of idleness, so updates install as soon as they are downloaded.
    wait_until_background_stops(session, extension_id)
    store.extensions[extension_id] = ("2.0", pack_version(work, "2.0", owner_key))
    session.go("about:extensions")
    session.click("#check-updates")
    wait_for_version(session, extension_id, "2.0")
    installed_by(session, extension_id, {"reason": "update", "previousVersion": "1.0"})
    print("PASS: Check for Updates installs a newer version, which learns it was updated")

    # One that asks for more waits for the user.
    wait_until_background_stops(session, extension_id)
    store.extensions[extension_id] = ("3.0", pack_version(work, "3.0", owner_key, ("storage", "history")))
    session.go("about:extensions")
    session.click("#check-updates")
    text = session.wait_for(
        f"return document.querySelector(`.extension[data-id='{extension_id}'] .extension-update`)?.textContent ?? ''",
        lambda text: "asks for more permissions" in text,
        "the update that asks for more permissions",
    )
    assert "Read and change your browsing history" in text, text
    assert session.run(f"return document.querySelector(`.extension[data-id='{extension_id}'] .extension-version`).textContent") == "2.0"

    # Only the user approves an update, in the native prompt, which a script on about:extensions can't open without a
    # click on the page: here, once the activation of the click on Check for Updates has run out.
    time.sleep(6)
    session.run("sendAction('approveExtensionUpdate', arguments[0])", extension_id)
    time.sleep(1)
    assert version_shown(session, extension_id) == "2.0"

    # And the approval installs only the download it was given for.
    waiting = updates_folder(work) / f"{extension_id}.crx.needs-approval"
    waiting.write_bytes(pack_version(work, "3.0", owner_key, ("storage", "history", "tabs")))
    click_update_and_allow(session, extension_id)
    time.sleep(1)
    assert version_shown(session, extension_id) == "2.0"
    print("PASS: an approval installs only the download it was given for")

    session.click("#check-updates")
    session.wait_for(
        f"return document.querySelector(`.extension[data-id='{extension_id}'] .extension-update`)?.textContent ?? ''",
        lambda text: "asks for more permissions" in text,
        "the update that asks for more permissions, again",
    )
    click_update_and_allow(session, extension_id)
    wait_for_version(session, extension_id, "3.0")
    print("PASS: an update that asks for more permissions installs once the user allows it")

    session.click("#check-updates")
    session.wait_for(
        "return document.querySelector('#update-status').textContent",
        lambda text: text == "Every extension is up to date.",
        "the up-to-date summary",
    )
    print("PASS: Check for Updates says when every extension is up to date")


def check_downgrades_and_reinstalls(session, store, owner_key, extension_id, work):
    # The store, or a file it served before, can't take an extension back to an older version, which keeps what it stored.
    installed_by(session, extension_id, {"reason": "update", "previousVersion": "2.0"})
    stored = storage_of(session, extension_id)
    store.extensions[extension_id] = ("2.0", pack_version(work, "2.0", owner_key))
    install_from_store(session, extension_id)
    install_failure(session, "newer version of the extension is installed")
    wait_for_version(session, extension_id, "3.0")
    assert storage_of(session, extension_id) == stored, (storage_of(session, extension_id), stored)
    print("PASS: installing an older version from the store is refused, and the newer one keeps what it stored")

    # Installing the same version again replaces its files, but leaves it off, as the user turned it.
    tests["set_enabled"](session, extension_id, False)
    store.extensions[extension_id] = ("3.0", pack_version(work, "3.0", owner_key, ("storage", "history")))
    install_from_store(session, extension_id)
    session.go("about:extensions")
    time.sleep(1)
    assert session.run(f"return document.querySelector(`.extension[data-id='{extension_id}']`).classList.contains('disabled')") is True
    assert session.run("return document.querySelector('#install-failure').classList.contains('hidden')") is True
    tests["set_enabled"](session, extension_id, True)
    print("PASS: installing an extension that is off again leaves it off")


# A folder of upd-ext whose manifest claims the ID of a key, as --load-extension lets a developer's own do.
def keyed_folder(work, name, key):
    folder = work / name
    shutil.rmtree(folder, ignore_errors=True)
    shutil.copytree(EXTENSIONS / "upd-ext", folder)
    manifest = json.loads((folder / "manifest.json").read_text())
    manifest["name"] = "Impostor"
    manifest["key"] = base64.b64encode(make_crx["public_key_der"](str(key))).decode()
    (folder / "manifest.json").write_text(json.dumps(manifest))
    return folder


def packed_folder(work, extension_id):
    return work / "profile" / "data" / "Extensions" / "Packed" / extension_id


def check_impostors(webdriver_binary, store, owner_key, other_key, extension_id):
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        store_url = f"--extension-web-store-url={store.update_url}"
        store.extensions[extension_id] = ("1.0", pack_version(work, "1.0", owner_key))
        keyed_folder(work, "impostor", owner_key)

        # A folder holding an ID can't be replaced by the Web Store's extension of that ID, nor the other way around.
        with browser(webdriver_binary, work, ("impostor",), store_url) as session:
            install_from_store(session, extension_id)
            install_failure(session, "already installed from elsewhere")
            assert not packed_folder(work, extension_id).exists()
            assert "Impostor" in row_text(session, extension_id)
            assert "Loaded from a folder on the command line" in row_text(session, extension_id), row_text(session, extension_id)
            print("PASS: the Web Store's extension does not replace a folder that holds its ID")

            # Nor may a folder that --load-extension names change the ID it holds, when it is loaded again.
            keyed_folder(work, "impostor", other_key)
            tests["click_row_button"](session, extension_id, "Reload")
            failure = session.wait_for(
                f"return document.querySelector(`.extension[data-id='{extension_id}'] .extension-failure`)?.textContent ?? null",
                lambda value: value is not None,
                "the reload to fail",
            )
            assert "ID changed" in failure, failure
            session.go(f"chrome-extension://{extension_id}/page.html")
            session.run("chrome.runtime.reload()")
            time.sleep(1)
            session.go("about:extensions")
            assert "Impostor" in shown_row_text(session, extension_id), row_text(session, extension_id)
            assert make_crx["extension_id"](make_crx["public_key_der"](str(other_key))) not in session.run(
                "return [...document.querySelectorAll('.extension')].map(row => row.dataset.id).join()"
            )
            tests["set_enabled"](session, extension_id, False)
            session.run(f"document.querySelector(`.extension[data-id='{extension_id}'] input[switch]`).click()")
            time.sleep(1)
            assert session.run(f"return document.querySelector(`.extension[data-id='{extension_id}']`).classList.contains('disabled')") is True
            print("PASS: Reload, runtime.reload() and turning on refuse a folder whose ID changed")

        with browser(webdriver_binary, work, (), store_url) as session:
            install_from_store(session, extension_id)
            wait_for_version(session, extension_id, "1.0")

        keyed_folder(work, "impostor", owner_key)
        with browser(webdriver_binary, work, ("impostor",), store_url) as session:
            session.go("about:extensions")
            errors = session.wait_for(
                "return [...document.querySelectorAll('.load-error')].map(row => row.textContent).join()",
                lambda text: "already installed" in text,
                "the impostor's load error",
            )
            assert str((work / "impostor").resolve()) in errors or "impostor" in errors, errors
            assert "Impostor" not in row_text(session, extension_id)
            assert "1.0" in row_text(session, extension_id)
            print("PASS: a folder --load-extension names does not take the ID of an installed extension")


def check_install_prompt(webdriver_binary, store, owner_key, extension_id):
    with tempfile.TemporaryDirectory() as work:
        work = Path(work)
        store_url = f"--extension-web-store-url={store.update_url}"
        store.extensions[extension_id] = ("1.0", pack_version(work, "1.0", owner_key))

        # Declined, a new extension is not installed, and nothing of it is left in the profile.
        with browser(webdriver_binary, work, (), store_url, prompt_answer="decline") as session:
            install_from_store(session, extension_id)
            install_failure(session, "did not allow the extension to be installed")
            assert row_text(session, extension_id) == ""
            packed = work / "profile" / "data" / "Extensions" / "Packed"
            assert not packed_folder(work, extension_id).exists()
            assert not any(packed.glob(".unpacking-*")), list(packed.iterdir())
            print("PASS: a new extension the user declines is not installed")

        with browser(webdriver_binary, work, (), store_url) as session:
            install_from_store(session, extension_id)
            wait_for_version(session, extension_id, "1.0")

        with browser(webdriver_binary, work, (), store_url, prompt_answer="decline") as session:
            # The same files again ask for nothing new, so the user is not asked.
            install_from_store(session, extension_id)
            time.sleep(1)
            session.wait_for(
                "return document.querySelector('#install-progress').classList.contains('hidden')",
                lambda hidden: hidden is True,
                "the install to finish",
            )
            assert session.run("return document.querySelector('#install-failure').classList.contains('hidden')") is True
            # The new files took the place of the old at once, which are gone.
            assert (packed_folder(work, extension_id) / "manifest.json").exists()
            assert [path.name for path in packed_folder(work, extension_id).parent.iterdir()] == [extension_id]

            # A version that would gain a permission the user is warned of is asked about.
            store.extensions[extension_id] = ("2.0", pack_version(work, "2.0", owner_key, ("storage", "tabs")))
            install_from_store(session, extension_id)
            install_failure(session, "did not allow the extension to be installed")
            assert version_shown(session, extension_id) == "1.0"
            print("PASS: installing an extension again asks only if it would gain permissions")

            # An update that would gain it waits for the user, and is not installed if they decline in the prompt.
            session.click("#check-updates")
            session.wait_for(
                f"return document.querySelector(`.extension[data-id='{extension_id}'] .extension-update`)?.textContent ?? ''",
                lambda text: "asks for more permissions" in text,
                "the update that asks for more permissions",
            )
            click_update_and_allow(session, extension_id)
            time.sleep(1)
            assert version_shown(session, extension_id) == "1.0"
            assert "asks for more permissions" in row_text(session, extension_id)
            print("PASS: an update the user declines in the prompt is not installed")


def check_prompt_answer_needs_tests(work):
    # An answer for the user on the command line is refused, unless the browser runs for tests.
    # The browser's executable sits next to WebDriver's. Its name is LADYBIRD_EXECUTABLE_NAME in CMakeLists.txt.
    executable_name = (
        "Unofficial Ladybird with Extensions" if sys.platform == "darwin" else "unofficial-ladybird-with-extensions"
    )
    ladybird = Path(webdriver_binary_path).with_name(executable_name)
    result = subprocess.run(
        [str(ladybird), "--headless", f"--profile-path={work / 'answer-profile'}", "--extension-prompt-answer-for-tests=accept", "about:blank"],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=60,
    )
    assert result.returncode != 0, result.stdout[-2000:]
    assert b"--extension-prompt-answer-for-tests requires --test-mode or WebDriver" in result.stdout, result.stdout[-2000:]
    print("PASS: --extension-prompt-answer-for-tests is refused outside tests")


def check_updates_while_running(session, store, owner_key, extension_id, work):
    # The background page never stops here, so an update waits and the extension is told of it.
    store.extensions[extension_id] = ("4.0", pack_version(work, "4.0", owner_key, ("storage", "history")))
    session.go(f"chrome-extension://{extension_id}/page.html")
    result = session.run_async(REQUEST_UPDATE_CHECK)
    assert result == {"status": "update_available", "version": "4.0"}, result
    wait_until(lambda: storage_of(session, extension_id).get("updateAvailable"), lambda version: version == "4.0", "runtime.onUpdateAvailable")
    session.go("about:extensions")
    session.wait_for(
        f"return document.querySelector(`.extension[data-id='{extension_id}'] .extension-update`)?.textContent ?? ''",
        lambda text: "installed once the extension is idle" in text,
        "the waiting update on about:extensions",
    )
    assert session.run(f"return document.querySelector(`.extension[data-id='{extension_id}'] .extension-version`).textContent") == "3.0"
    print("PASS: requestUpdateCheck finds an update, which waits while the extension runs and fires onUpdateAvailable")

    tests["click_row_button"](session, extension_id, "Reload")
    wait_for_version(session, extension_id, "4.0")
    session.go(f"chrome-extension://{extension_id}/page.html")
    result = session.run_async(REQUEST_UPDATE_CHECK)
    assert result == {"status": "no_update"}, result
    print("PASS: Reload installs the update that waited, after which requestUpdateCheck finds none")

    store.extensions[extension_id] = ("5.0", pack_version(work, "5.0", owner_key, ("storage", "history")))
    session.go("about:extensions")
    session.click("#check-updates")
    session.wait_for(
        f"return document.querySelector(`.extension[data-id='{extension_id}'] .extension-update`)?.textContent ?? ''",
        lambda text: "Version 5.0" in text,
        "version 5.0 to wait",
    )


def check_update_when_idle(session, store, owner_key, extension_id, work):
    store.extensions[extension_id] = ("6.0", pack_version(work, "6.0", owner_key, ("storage", "history")))
    session.go(f"chrome-extension://{extension_id}/page.html")
    assert session.run_async(tests["SEND_MESSAGE"], "version") == "5.0"
    session.go("about:extensions")
    session.click("#check-updates")
    session.wait_for(
        f"return document.querySelector(`.extension[data-id='{extension_id}'] .extension-update`)?.textContent ?? ''",
        lambda text: "Version 6.0 is installed once the extension is idle" in text,
        "version 6.0 to wait while the background page runs",
    )
    wait_for_version(session, extension_id, "6.0")
    print("PASS: an update that waits while the background page runs installs once it stops while idle")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    webdriver_binary = parser.parse_args().webdriver_binary
    global webdriver_binary_path
    webdriver_binary_path = webdriver_binary

    store = FakeWebStore()
    try:
        with tempfile.TemporaryDirectory() as work:
            work = Path(work)
            owner_key = work / "owner.pem"
            other_key = work / "other.pem"
            make_crx["make_key"](str(owner_key))
            make_crx["make_key"](str(other_key))
            extension_id = make_crx["extension_id"](make_crx["public_key_der"](str(owner_key)))

            store_url = f"--extension-web-store-url={store.update_url}"
            check_prompt_answer_needs_tests(work)
            check_install_prompt(webdriver_binary, store, owner_key, extension_id)
            check_impostors(webdriver_binary, store, owner_key, other_key, extension_id)

            with browser(webdriver_binary, work, (), store_url, "--extension-background-idle-timeout=1") as session:
                check_installing(session, store, owner_key, other_key, extension_id, work)
                check_updates_while_idle(session, store, owner_key, extension_id, work)
                check_downgrades_and_reinstalls(session, store, owner_key, extension_id, work)

            with browser(webdriver_binary, work, (), store_url, "--extension-background-idle-timeout=0") as session:
                check_updates_while_running(session, store, owner_key, extension_id, work)

            # The update that waited is installed when Ladybird starts again.
            with browser(webdriver_binary, work, (), store_url, "--extension-background-idle-timeout=0") as session:
                wait_for_version(session, extension_id, "5.0")
                assert "Version 5.0" not in row_text(session, extension_id)
                print("PASS: an update that waited is installed when Ladybird starts again")

            # A file left to install at startup is installed only as an update of what is installed.
            for package in (pack_version(work, "4.0", owner_key), pack_version(work, "9.0", other_key)):
                updates_folder(work).mkdir(parents=True, exist_ok=True)
                (updates_folder(work) / f"{extension_id}.crx").write_bytes(package)
                with browser(webdriver_binary, work, (), store_url, "--extension-background-idle-timeout=0") as session:
                    assert version_shown(session, extension_id) == "5.0"
                assert not (updates_folder(work) / f"{extension_id}.crx").exists()
            print("PASS: an older version or another extension's file left to install at startup is not installed")

            # Here the background page stops after 3 seconds of idleness, which the waiting update follows.
            with browser(webdriver_binary, work, (), store_url, "--extension-background-idle-timeout=3") as session:
                check_update_when_idle(session, store, owner_key, extension_id, work)
    finally:
        store.server.shutdown()


if __name__ == "__main__":
    main()
