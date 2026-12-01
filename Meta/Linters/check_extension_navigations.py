#!/usr/bin/env python3

# Code acting for an extension must start its navigations as the extension (NavigationInitiator::Extension), never as
# the browser's UI, which grants what only the user may: a folder of local files, a pending URL in the address bar, and
# the right to run javascript: URLs in WebUI documents. A URL the extension chose is loaded only through an
# ExtensionNavigation, with ViewImplementation::load_for_extension().

import pathlib
import re
import sys

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
CHECKED_GLOB = "Libraries/LibWebView/Extension*.cpp"
FORBIDDEN = re.compile(
    r"\bload_from_browser_ui\s*\(|\bload_url\s*\(|\bopen_url_in_new_(tab|window)\s*\(|NavigationInitiator::BrowserUI\b"
)


def main() -> int:
    offenders = []
    for path in sorted(REPO_ROOT.glob(CHECKED_GLOB)):
        for line_number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
            if FORBIDDEN.search(line):
                offenders.append(f"{path.relative_to(REPO_ROOT)}:{line_number}: {line.strip()}")

    if not offenders:
        return 0

    print("Extension code must start navigations with NavigationInitiator::Extension, not as the browser's UI:", file=sys.stderr)
    for offender in offenders:
        print(f"  {offender}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
