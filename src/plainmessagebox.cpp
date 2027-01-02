// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements the PlainMessageBox helpers; the text format is set before
 * the text so it is never laid out as rich text.
 */
#include "plainmessagebox.h"
#include "util.h"
#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QInputDialog>
#include <QLabel>

namespace {
/// Lines and characters of a message a box shows whole.
constexpr qsizetype kMaxLines = 40;
/// See kMaxLines.
constexpr qsizetype kMaxChars = 4000;
/// Characters of a message kept whole under "Show Details...".
constexpr qsizetype kMaxDetailChars = qsizetype{256} * 1024;

/**
 * @brief The first @p chars UTF-16 units of @p text, or its last with
 * @p fromEnd, one fewer where the cut would split a surrogate pair: half a
 * pair shows as a broken glyph.
 * @param text The text.
 * @param chars The most UTF-16 units.
 * @param fromEnd Take the end, not the start.
 * @return That part of @p text, valid UTF-16 where @p text is.
 */
auto slice(const QString &text, qsizetype chars, bool fromEnd) -> QString {
  if (chars >= text.size()) {
    return text;
  }
  if (fromEnd) {
    const qsizetype from = text.size() - chars;
    return text.right(text.at(from).isLowSurrogate() ? chars - 1 : chars);
  }
  return text.left(text.at(chars - 1).isHighSurrogate() ? chars - 1 : chars);
}

/**
 * @brief At most @p lines lines and @p chars characters from the start of
 * @p text, or from its end with @p fromEnd.
 * @param text The text.
 * @param lines The most lines.
 * @param chars The most characters.
 * @param fromEnd Take the end, not the start.
 * @return That part of @p text.
 */
auto part(const QString &text, qsizetype lines, qsizetype chars, bool fromEnd)
    -> QString {
  QString piece = slice(text, chars, fromEnd);
  qsizetype seen = 0;
  if (fromEnd) {
    for (qsizetype i = piece.size() - 1; i >= 0; --i) {
      if (piece.at(i) == QLatin1Char('\n') && ++seen == lines) {
        return piece.mid(i + 1);
      }
    }
  } else {
    for (qsizetype i = 0; i < piece.size(); ++i) {
      if (piece.at(i) == QLatin1Char('\n') && ++seen == lines) {
        return piece.left(i);
      }
    }
  }
  return piece;
}

/**
 * @brief @p text as a box shows it: whole up to kMaxLines lines and
 * kMaxChars characters, else its start and its end with an ellipsis
 * between.
 *
 * A message quoting git's or gpg's error output is as long as that output,
 * and a pushed .gitattributes with many bad lines decides its length: laid
 * out whole, the box froze the GUI. The end stays because that is where git
 * puts what went wrong ("fatal: ..."), after its warnings.
 * @param text The message.
 * @param cut Set to whether anything was left out.
 * @return The message to show.
 */
auto bounded(const QString &text, bool *cut) -> QString {
  *cut = text.size() > kMaxChars || text.count(QLatin1Char('\n')) >= kMaxLines;
  return *cut ? PlainMessageBox::abridged(text, kMaxLines, kMaxChars) : text;
}
} // namespace

auto PlainMessageBox::abridged(const QString &text, qsizetype lines,
                               qsizetype chars) -> QString {
  if (text.size() <= chars && text.count(QLatin1Char('\n')) < lines) {
    return text;
  }
  return part(text, lines / 2, chars / 2, false) +
         QStringLiteral("\n\u2026\n") + part(text, lines / 2, chars / 2, true);
}

auto PlainMessageBox::show(QWidget *parent, QMessageBox::Icon icon,
                           const QString &title, const QString &text,
                           QMessageBox::StandardButtons buttons,
                           QMessageBox::StandardButton defaultButton)
    -> QMessageBox::StandardButton {
  QMessageBox box(parent);
  box.setIcon(icon);
  // The text quotes names from the store: a bidi override in a folder name
  // mirrored the rest of a warning, a C1 control cut it short.
  box.setWindowTitle(Util::displayable(title, false));
  // Before the text: set afterwards, the text would already have been laid
  // out as rich text once.
  box.setTextFormat(Qt::PlainText);
  const QString shown = Util::displayable(text);
  bool cut = false;
  box.setText(bounded(shown, &cut));
  if (cut) {
    // All of it under "Show Details...": plain text in a scrolling field,
    // which does not lay it out at once as the label did. Not all tool
    // output reaches the Process Output panel (the set-up runs git while
    // the window waits), so this is where the cause can be read. Past
    // 256 KB its start and end, for the same reason as the box.
    box.setDetailedText(shown.size() <= kMaxDetailChars
                            ? shown
                            : slice(shown, kMaxDetailChars / 2, false) +
                                  QStringLiteral("\n\u2026\n") +
                                  slice(shown, kMaxDetailChars / 2, true));
  }
  box.setStandardButtons(buttons);
  if (defaultButton != QMessageBox::NoButton) {
    box.setDefaultButton(defaultButton);
  }
  return static_cast<QMessageBox::StandardButton>(box.exec());
}

auto PlainMessageBox::getText(QWidget *parent, const QString &title,
                              const QString &label, const QString &text,
                              bool *ok) -> QString {
  QInputDialog dialog(parent);
  dialog.setWindowTitle(Util::displayable(title, false));
  dialog.setInputMode(QInputDialog::TextInput);
  // The dialog makes its label with the first label text. Plain before the
  // real one: set afterwards, it would have been laid out as rich text once.
  dialog.setLabelText(QString());
  if (auto *shown = dialog.findChild<QLabel *>()) {
    shown->setTextFormat(Qt::PlainText);
  }
  dialog.setLabelText(Util::displayable(label));
  dialog.setTextValue(text);
  const bool accepted = dialog.exec() == QDialog::Accepted;
  if (ok != nullptr) {
    *ok = accepted;
  }
  return accepted ? dialog.textValue() : QString();
}

auto PlainMessageBox::askYes(QWidget *parent, const QString &title,
                             const QString &text) -> bool {
  return show(parent, QMessageBox::Question, title, text,
              QMessageBox::Yes | QMessageBox::No) == QMessageBox::Yes;
}

void PlainMessageBox::warning(QWidget *parent, const QString &title,
                              const QString &text) {
  show(parent, QMessageBox::Warning, title, text);
}

void PlainMessageBox::critical(QWidget *parent, const QString &title,
                               const QString &text) {
  show(parent, QMessageBox::Critical, title, text);
}

auto PlainMessageBox::askToGiveNewReaders(QWidget *parent, const QString &store,
                                          const QStringList &entries) -> bool {
  QStringList names;
  for (const QString &entry : entries) {
    names << QDir(store).relativeFilePath(entry);
  }
  names.sort();
  constexpr int kMaxListed = 15;
  QStringList listed = names.mid(0, kMaxListed);
  if (names.size() > kMaxListed) {
    listed << QCoreApplication::translate(
        "PlainMessageBox", "... and %n more", nullptr,
        static_cast<int>(names.size() - kMaxListed));
  }
  return askYes(
      parent,
      QCoreApplication::translate("PlainMessageBox",
                                  "Give these entries new readers?"),
      QCoreApplication::translate(
          "PlainMessageBox",
          "pass re-encrypts every entry here, and these would become "
          "readable by someone on their recipient list who cannot read them "
          "now:\n\n%1\n\nAn entry copied in from another folder can end up "
          "here this way. Go on anyway?")
          .arg(listed.join(QLatin1Char('\n'))));
}

auto PlainMessageBox::confirmPassRun(QWidget *parent, const QString &store,
                                     const std::function<QStringList()> &check)
    -> bool {
  QApplication::setOverrideCursor(Qt::WaitCursor);
  const QStringList entries = check();
  QApplication::restoreOverrideCursor();
  return entries.isEmpty() || askToGiveNewReaders(parent, store, entries);
}
