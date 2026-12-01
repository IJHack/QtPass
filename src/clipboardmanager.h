// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief ClipboardManager, which puts secrets on the clipboard and removes
 * them again, and the MIME data that marks them as secrets.
 */
#ifndef SRC_CLIPBOARDMANAGER_H_
#define SRC_CLIPBOARDMANAGER_H_

#include <QClipboard>
#include <QMimeData>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <optional>

/**
 * @brief Build clipboard MIME data with platform-specific security hints.
 * @param text - Plain text to copy
 * @return QMimeData* - Ownership transferred to caller. Caller must delete
 *         or transfer to QClipboard::setMimeData which takes ownership.
 */
auto buildClipboardMimeData(const QString &text) -> QMimeData *;

/**
 * @brief Convert quint32 to byte array for Windows clipboard formats.
 * @param value - DWORD value
 * @return QByteArray with raw bytes
 */
static inline auto dwordBytes(quint32 value) -> QByteArray {
  return {reinterpret_cast<const char *>(&value), sizeof(value)};
}

/**
 * @class ClipboardManager
 * @ingroup secrets
 * @brief Puts secrets on the system clipboard and takes them off again.
 *
 * Remembers what it copied so the autoclear timer (and the quit handler)
 * only remove that text, never something the user copied in the meantime.
 * Settings (selection vs. clipboard, autoclear on/off, delay) are read from
 * QtPassSettings; call setAutoclearTimer() after they change. Status text
 * for the main window's status bar is emitted, not shown, so this class has
 * no UI dependency and is unit-testable.
 */
class ClipboardManager : public QObject {
  Q_OBJECT

public:
  /**
   * @brief Construct a manager that also clears its text when the
   *        application quits.
   * @param parent Owner.
   */
  explicit ClipboardManager(QObject *parent = nullptr);

  /**
   * @brief Re-read the autoclear delay from the settings.
   */
  void setAutoclearTimer();

  /**
   * @brief Handle clipboard copying for a shown entry.
   *
   * In "always copy" mode (and only then) this copies @p text via copyText(),
   * which also arms the autoclear timer and records the clipboard contents.
   * In other modes it does nothing, leaving any pending autoclear tracking
   * intact.
   * @param text Password (or value) of the entry being shown.
   * @param p_output Full decrypted output; copying is skipped when it is empty.
   */
  void copyIfAlways(const QString &text, const QString &p_output = QString());

  /**
   * @brief The text this manager last put on the clipboard and still tracks.
   * @return Tracked text, empty once cleared.
   */
  [[nodiscard]] auto trackedText() const -> QString { return m_clippedText; }

public slots:
  /**
   * @brief Copy text into the system clipboard (or the X11 primary selection
   *        when configured) and arm the autoclear timer when enabled.
   * @param text Text to copy.
   */
  void copyText(const QString &text);

  /**
   * @brief Track text that got onto the clipboard some other way.
   *
   * For a copy QtPass did not make through copyText(): text selected and
   * copied from a widget showing a secret (Ctrl+C, the context menu, a drag,
   * or the X11 primary selection that a mouse selection fills). The text is
   * cleared with the rest when the autoclear timer runs; what copyText()
   * tracks stays tracked too.
   * @param text The copied text; nothing happens when it is empty.
   */
  void trackCopied(const QString &text);

  /**
   * @brief Remove the tracked text from the clipboard if it is still there.
   *        Silent no-op when nothing is tracked.
   */
  void clear();

signals:
  /**
   * @brief Something worth showing in the status bar happened.
   * @param message Translated text.
   */
  void statusMessage(const QString &message);

private:
  /**
   * @brief Single-shot autoclear timer; started by copyText() when the
   * autoclear setting is on, and calls clear() when it fires.
   */
  QTimer m_clearTimer;
  /**
   * @brief The secret copyText() last put on the clipboard; clear() removes
   * the clipboard content only while it still equals this.
   */
  QString m_clippedText;
  /// What was on the clipboard and in the selection before copyText() first
  /// put a secret there, for clear() to put back (restoreClipboard). Text
  /// only, as pass -c keeps it; absent when nothing was saved.
  std::optional<QString> m_previousClipboard;
  /** @brief As m_previousClipboard, for the X11 primary selection. */
  std::optional<QString> m_previousSelection;
  /**
   * @brief Empty a saved previous text equal to @p text, now copied as a
   * secret, so clear() does not put the secret back.
   * @param text The text that has just been copied as a secret.
   */
  void forgetIfSaved(const QString &text);
  /**
   * @brief Save what @p mode holds before the first secret of an autoclear
   * window, for clear() to put back; saved as nothing when it is a secret
   * itself (ours, @p text, or marked by another password manager).
   * @param clip The application clipboard.
   * @param mode The buffer about to be written.
   * @param text The secret about to be copied.
   */
  void saveWhatWasThere(QClipboard *clip, QClipboard::Mode mode,
                        const QString &text);
  /**
   * @brief Keep m_otherCopies below its cap before trackCopied() appends:
   * drop the oldest text that is neither on the clipboard nor in the
   * selection.
   */
  void makeRoomInOtherCopies();
  QStringList m_otherCopies; ///< trackCopied() texts, cleared with the rest
};

#endif // SRC_CLIPBOARDMANAGER_H_
