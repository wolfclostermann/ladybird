#!/usr/bin/env python3

# Text an extension gives (its name, its button's title and badge, the titles of its context menu items, the
# permissions and sites it asks for) is shown by the Qt UI as it is. Qt takes text that looks like HTML for rich text in
# labels and message boxes, and an ampersand in a menu item for a mnemonic. So code of the Qt UI that has to do with
# extensions shows text only through the helpers in UI/Qt/PlainText.h:
#   - create_plain_text_label() for labels;
#   - set_plain_message_box_text() for a message box's text and informative text;
#   - plain_menu_text() for the text of a menu or menu item that isn't a string literal.
# Tooltips are always plain text (PlainTextEventFilter), as are window titles, accessible names and painted text.
#
# A file of the extensions' own UI (UI/Qt/Extension*) is checked whole. Elsewhere, a function, or a class defined in a
# .cpp file, is checked when it names an extension's ID, name, items, actions, buttons or popup.

import pathlib
import re
import sys

REPO_ROOT = pathlib.Path(__file__).resolve().parents[2]
CHECKED_GLOBS = ("UI/Qt/*.cpp", "UI/Qt/*.mm")
EXCLUDED = {"UI/Qt/PlainText.cpp"}

EXTENSION_MARKER = re.compile(
    r"\bextension_(id|name|items|actions?|buttons?|popup|icon)\b|\w_extension_(permissions|install|button|popup)|Extension(s)?(ActionButton|Popover|Popup|ContextMenu)"
)

FORBIDDEN = (
    (
        re.compile(
            r"\bnew\s+QLabel\s*\(([^)]*,|\s*(\"|QObject::tr|tr\(|qstring_from|QString))|\bQLabel\s+\w+\s*[({]\s*[^)}\s]"
        ),
        "a label made with text; use create_plain_text_label()",
    ),
    (
        re.compile(r"(\.|->)set(Informative|Detailed)?Text\s*\("),
        "setText() and the like; use set_plain_message_box_text() or create_plain_text_label()",
    ),
    (
        re.compile(r"\bQMessageBox::(information|warning|critical|question|about)\s*\("),
        "a static QMessageBox function, whose text may be rich text; use set_plain_message_box_text()",
    ),
    (re.compile(r"\bQToolTip::showText\s*\("), "QToolTip::showText(), which takes rich text; use setToolTip()"),
    (re.compile(r"(\.|->)setTextFormat\s*\(\s*Qt::(RichText|AutoText|MarkdownText)"), "rich text"),
)

# Calls whose first argument becomes the text of a menu or a menu item.
MENU_TEXT_CALL = re.compile(
    r"(?:(?:\.|->)(?:addAction|addMenu|setTitle)|\bAction::create(?:_checkable)?|\bMenu::create|\bnew\s+QAction|\bnew\s+QMenu)\s*\("
)
# A first argument that is a string literal, a translated literal, plain_menu_text(), the browser's own actions, or a
# QAction/QMenu/icon (the overloads that take no text).
ALLOWED_MENU_ARGUMENT = re.compile(
    r"""\s*(\)|"|u"|(\w+\s*\?\s*)?(QObject::)?tr\s*\(\s*"|QString\s*\(\s*"|plain_menu_text\s*\(|create_application_(action|menu)\s*\(|[\w:.>-]*action[\w:.>-]*(\(\))?\s*[,)]|[\w:.>-]*[Mm]enu\b[\w:.>-]*(\(\))?\s*\)|[\w:.>-]*icon[\w:.>-]*(\([^)]*\))?\s*,)"""
)


def blocks(lines):
    """Yields (first line number, lines) for each top-level block: the lines after the previous closing brace in the
    first column, up to and including the next one. A block is a function, or a class, with what comes before it."""
    start = 0
    for index, line in enumerate(lines):
        if line.startswith("}"):
            yield start + 1, lines[start : index + 1]
            start = index + 1


def first_argument_is_allowed(text):
    return ALLOWED_MENU_ARGUMENT.match(text) is not None


def main() -> int:
    offenders = []
    for glob in CHECKED_GLOBS:
        for path in sorted(REPO_ROOT.glob(glob)):
            relative_path = path.relative_to(REPO_ROOT).as_posix()
            if relative_path in EXCLUDED:
                continue
            lines = path.read_text(encoding="utf-8").splitlines()
            for first_line_number, block in blocks(lines):
                if not path.name.startswith("Extension") and not any(EXTENSION_MARKER.search(line) for line in block):
                    continue
                for offset, line in enumerate(block):
                    code = line.split("//", 1)[0]
                    line_number = first_line_number + offset
                    for pattern, reason in FORBIDDEN:
                        if pattern.search(code):
                            offenders.append(f"{relative_path}:{line_number}: {reason}: {line.strip()}")
                            break
                    for match in MENU_TEXT_CALL.finditer(code):
                        if not first_argument_is_allowed(code[match.end() :]):
                            offenders.append(
                                f"{relative_path}:{line_number}: menu text that isn't a literal; use plain_menu_text(): {line.strip()}"
                            )

    if not offenders:
        return 0

    print(
        "Qt code that has to do with extensions must show text as plain text (see UI/Qt/PlainText.h):", file=sys.stderr
    )
    for offender in offenders:
        print(f"  {offender}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    sys.exit(main())
