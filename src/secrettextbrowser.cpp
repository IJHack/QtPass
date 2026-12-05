// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements SecretTextBrowser::createMimeDataFromSelection(), copying
 * plain text only so no unmarked HTML reaches the clipboard.
 */
#include "secrettextbrowser.h"
#include "clipboardmanager.h"
#include <QAction>
#include <QContextMenuEvent>
#include <QMenu>
#include <QScrollBar>
#include <QTextDocumentFragment>

SecretTextBrowser::SecretTextBrowser(QWidget *parent) : QTextBrowser(parent) {}

auto SecretTextBrowser::menuAt(const QPoint &viewportPos) -> QMenu * {
  // createStandardContextMenu() takes document coordinates, anchorAt() and
  // the menu's place viewport ones: scrolled, the menu checked the text
  // above the link and left "Copy Link Location" disabled.
  // Right to left, the horizontal offset counts from the other end.
  const QScrollBar *across = horizontalScrollBar();
  const int dx =
      isRightToLeft() ? across->maximum() - across->value() : across->value();
  QMenu *menu = createStandardContextMenu(
      viewportPos + QPoint(dx, verticalScrollBar()->value()));
  if (auto *copyLink =
          menu->findChild<QAction *>(QStringLiteral("link-copy"))) {
    const QString link = anchorAt(viewportPos);
    disconnect(copyLink, &QAction::triggered, nullptr, nullptr);
    connect(copyLink, &QAction::triggered, this, [this, link] {
      if (!link.isEmpty()) {
        emit linkCopyRequested(link);
      }
    });
  }
  return menu;
}

void SecretTextBrowser::contextMenuEvent(QContextMenuEvent *event) {
  // The position is the viewport's, as QTextEdit's own handler takes it:
  // from the mouse the event comes by way of the viewport, and from the
  // keyboard it arrives with the place of the text cursor in the viewport.
  // Mapped from the widget once more, the menu looked a frame's width off.
  QMenu *menu = menuAt(event->pos());
  menu->setAttribute(Qt::WA_DeleteOnClose);
  menu->popup(event->globalPos());
}

auto SecretTextBrowser::createMimeDataFromSelection() const -> QMimeData * {
  // Plain text only: the default would also put the selection's HTML on the
  // clipboard, without the hints.
  const QString text = textCursor().selection().toPlainText();
  // copied() is a notification, not a change to this widget; the signal is
  // declared non-const as all signals are.
  emit const_cast<SecretTextBrowser *>(this)->copied(text);
  return buildClipboardMimeData(text);
}
