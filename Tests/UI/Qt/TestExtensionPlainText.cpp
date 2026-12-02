/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <UI/Qt/ExtensionsPopover.h>
#include <UI/Qt/PlainText.h>

#include <QAction>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QToolButton>

// A name an extension could give itself, which Qt would show as rich text with a link in it.
static QString const rich_name = "<b>Bit</b><a href=\"https://example.com/\">warden</a> & Co";

TEST_CASE(message_box_text_is_plain)
{
    QMessageBox dialog;
    Ladybird::set_plain_message_box_text(dialog, rich_name, QString("It could:\n• %1").arg(rich_name));

    EXPECT(dialog.textFormat() == Qt::PlainText);
    auto* informative_label = dialog.findChild<QLabel*>("qt_msgbox_informativelabel");
    VERIFY(informative_label);
    EXPECT(informative_label->textFormat() == Qt::PlainText);
    EXPECT(!informative_label->openExternalLinks());
    EXPECT(informative_label->text().contains(rich_name));
}

TEST_CASE(labels_are_plain_before_they_are_polished)
{
    QWidget parent;
    auto* label = Ladybird::create_plain_text_label(rich_name, &parent);
    EXPECT(label->textFormat() == Qt::PlainText);
    EXPECT(label->text() == rich_name);
}

TEST_CASE(menu_text_keeps_its_ampersands)
{
    EXPECT(Ladybird::plain_menu_text(QString("Save & Fill")) == QString("Save && Fill"));
    EXPECT_EQ(Ladybird::plain_menu_text("Save & Fill && more"_string), "Save && Fill &&&& more"sv);

    QMenu menu;
    auto* action = menu.addAction(Ladybird::plain_menu_text(QString("Save & Fill")));
    EXPECT(action->iconText() == QString("Save & Fill"));
}

TEST_CASE(isolated_text_is_wrapped_in_an_isolate)
{
    auto isolated = Ladybird::isolated_text(QString::fromUtf8("אב"));
    EXPECT(isolated.size() == 4);
    EXPECT(isolated.front().unicode() == 0x2068);
    EXPECT(isolated.back().unicode() == 0x2069);
}

// The extensions menu shows each extension's name as it is, in its row and in its buttons' tooltips.
TEST_CASE(extensions_menu_shows_names_as_plain_text)
{
    QWidget parent;
    Ladybird::ExtensionsPopover popover(&parent);
    popover.set_entries({ Ladybird::ExtensionsPopover::Entry { .extension_id = "abcdefghijklmnopabcdefghijklmnop"_string, .icon = {}, .name = rich_name, .title = {}, .enabled = true, .pinned = false } });

    bool found_name = false;
    for (auto* label : popover.findChildren<QLabel*>()) {
        // NB: The icon's label shows a pixmap.
        if (label->text().isEmpty())
            continue;
        EXPECT(label->textFormat() == Qt::PlainText);
        if (label->text() == rich_name)
            found_name = true;
    }
    EXPECT(found_name);

    bool found_tooltip = false;
    for (auto* button : popover.findChildren<QToolButton*>()) {
        if (button->toolTip().contains(rich_name))
            found_tooltip = true;
    }
    EXPECT(found_tooltip);
}
