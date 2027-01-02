// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief QMessageBox helpers that force Qt::PlainText so store-controlled names
 * can never be read as rich-text markup.
 */
#ifndef SRC_PLAINMESSAGEBOX_H_
#define SRC_PLAINMESSAGEBOX_H_

#include <QMessageBox>

#include <functional>

/**
 * @ingroup ui
 * @brief Message boxes whose text is shown as the text it is.
 *
 * QMessageBox's static helpers read their text as rich text when it looks
 * like it (Qt::AutoText). A message quoting a name from the store would then
 * be markup that other writers of a shared store control: a folder named
 * `<img src="` with `dev/zero">.gpg` beneath it has Qt read /dev/zero
 * without end. These set Qt::PlainText before the text, for every message
 * that quotes a path, a field or anything else from the store.
 */
namespace PlainMessageBox {

/**
 * @brief @p text whole up to @p lines lines and @p chars characters, else its
 *        start and its end with an ellipsis line between. Tool output
 *        quoted in a message can be any length; the end stays, as that is
 *        where git puts what went wrong.
 * @param text The text.
 * @param lines The most lines to keep, start and end together.
 * @param chars The most characters to keep, start and end together.
 * @return The text to show.
 */
[[nodiscard]] auto abridged(const QString &text, qsizetype lines,
                            qsizetype chars) -> QString;

/**
 * @brief Show a modal message box with plain text and wait for it.
 * @param parent The parent widget.
 * @param icon The icon.
 * @param title The window title.
 * @param text The message, shown as it is: plain, with characters that
 *        turn the text around shown as U+FFFD (Util::displayable()), and cut
 *        longer than 40 lines or 4000 characters to its start and end, as
 *        tool output quoted in it can be any length; all of it (past 256 KB
 *        its start and end) is under "Show Details...".
 * @param buttons The buttons offered.
 * @param defaultButton The button Enter presses; QMessageBox::NoButton
 *        leaves the choice to Qt.
 * @return The button clicked.
 */
auto show(QWidget *parent, QMessageBox::Icon icon, const QString &title,
          const QString &text,
          QMessageBox::StandardButtons buttons = QMessageBox::Ok,
          QMessageBox::StandardButton defaultButton = QMessageBox::NoButton)
    -> QMessageBox::StandardButton;

/**
 * @brief Ask for one line of text under a label shown as plain text.
 *
 * QInputDialog::getText() shows its label as rich text when it looks like
 * it, so a folder name quoted there could hide the rest of the label or
 * have Qt read a file.
 * @param parent The parent widget.
 * @param title The window title.
 * @param label The text above the field, shown as it is, with characters
 *        that turn the text around as U+FFFD (Util::displayable()).
 * @param text What the field starts with.
 * @param ok Set to whether the user accepted; may be null.
 * @return What the user typed; empty when they cancelled.
 */
auto getText(QWidget *parent, const QString &title, const QString &label,
             const QString &text = QString(), bool *ok = nullptr) -> QString;

/**
 * @brief Ask a yes/no question in plain text.
 * @param parent The parent widget.
 * @param title The window title.
 * @param text The question, shown as it is.
 * @return Whether Yes was clicked.
 */
auto askYes(QWidget *parent, const QString &title, const QString &text) -> bool;

/**
 * @brief Ask whether to go on although entries would gain readers: with the
 *        pass backend, pass re-encrypts every entry of a folder itself, so a
 *        copy someone planted from a folder you are not on would be handed
 *        to this folder's recipients.
 * @param parent The parent widget.
 * @param store The store root, for naming the entries.
 * @param entries The entries, absolute paths.
 * @return Whether to go on.
 */
auto askToGiveNewReaders(QWidget *parent, const QString &store,
                         const QStringList &entries) -> bool;

/**
 * @brief Run @p check (which lists the entries a pass run would give new
 *        readers, one gpg call each) under a wait cursor, and ask about what
 *        it finds (askToGiveNewReaders()).
 * @param parent The parent widget.
 * @param store The store root, for naming the entries.
 * @param check Lists the entries.
 * @return Whether to go on: nothing found, or the user agreed.
 */
auto confirmPassRun(QWidget *parent, const QString &store,
                    const std::function<QStringList()> &check) -> bool;

/**
 * @brief Show a warning in plain text.
 * @param parent The parent widget.
 * @param title The window title.
 * @param text The warning, shown as it is.
 */
void warning(QWidget *parent, const QString &title, const QString &text);

/**
 * @brief Show an error in plain text.
 * @param parent The parent widget.
 * @param title The window title.
 * @param text The error, shown as it is.
 */
void critical(QWidget *parent, const QString &title, const QString &text);

} // namespace PlainMessageBox

#endif // SRC_PLAINMESSAGEBOX_H_
