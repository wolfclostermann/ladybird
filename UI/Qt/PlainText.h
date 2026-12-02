/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/String.h>
#include <AK/kmalloc.h>

#include <QObject>
#include <QPoint>
#include <QRect>
#include <QString>

class QLabel;
class QMessageBox;
class QWidget;

namespace Ladybird {

// Tooltips and labels can hold text from web pages, and Qt treats any text that looks like rich text as rich text.
//
// So all tooltips are shown by this filter instead, as plain text in a window of ours: Widgets keep their tooltip text
// as it is, and no widget gets to see a QEvent::ToolTip. A tooltip that isn't found here is not shown.
//
// Labels become Qt::PlainText as they are polished, unless they explicitly ask for another format. A label that has its
// heightForWidth() called before it is polished has to set its format itself.
class PlainTextEventFilter final : public QObject {
    Q_OBJECT

public:
    AK_ALLOC_WITH_KMALLOC;

    virtual bool eventFilter(QObject*, QEvent*) override;
};

struct ToolTipContent {
    QString text;
    QRect rect;
};

// If the rect isn't empty, the tooltip hides when the mouse leaves it. It is in the coordinates of the given widget.
void show_tooltip(QPoint global_position, QString const& text, QWidget& widget, QRect rect = {}, int display_time_ms = -1);
void hide_tooltip();

// Text an extension or a page gave, such as an extension's name, is shown with these, never with a widget that may take
// it for rich text or for a menu's mnemonics. Meta/Linters/check_extension_text_in_qt.py holds the code that shows
// extensions' text to them.

// A label that shows its text as it is, also before it is polished.
QLabel* create_plain_text_label(QString const& text, QWidget* parent);

// A message box's text and informative text, both shown as they are. Qt's informative label is otherwise rich text when
// it looks like it, and its links open.
void set_plain_message_box_text(QMessageBox&, QString const& text, QString const& informative_text = {});

// The text of a menu item or a menu, with its ampersands shown rather than taken as mnemonics.
QString plain_menu_text(QString const&);
String plain_menu_text(String const&);

// Text put into a sentence of ours, isolated (FSI ... PDI) so that right-to-left text in it doesn't reorder the rest of
// the sentence, as Chromium does with base::i18n::WrapStringWithLTRFormatting().
QString isolated_text(QString const&);

}
