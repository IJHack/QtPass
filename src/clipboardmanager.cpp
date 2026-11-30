// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements ClipboardManager and the per-platform clipboard hints that
 * keep secrets out of clipboard histories.
 */
#include "clipboardmanager.h"
#include "qtpasssettings.h"
#include "util.h"
#include <QApplication>
#include <QClipboard>
#include <QMimeData>
#include <utility>
#include <vector>

ClipboardManager::ClipboardManager(QObject *parent) : QObject(parent) {
  setAutoclearTimer();
  m_clearTimer.setSingleShot(true);
  connect(&m_clearTimer, &QTimer::timeout, this, &ClipboardManager::clear);
  connect(QApplication::instance(), &QApplication::aboutToQuit, this,
          &ClipboardManager::clear);
}

void ClipboardManager::setAutoclearTimer() {
  m_clearTimer.setInterval(MS_PER_SECOND *
                           QtPassSettings::getAutoclearSeconds());
}

namespace {
/**
 * @brief Whether @p data carries a mark password managers (QtPass included)
 * put on a secret, on any platform.
 *
 * Matched within each format name: Qt shows another program's clipboard
 * format wrapped (application/x-qt-windows-mime;value="...", or a
 * com.trolltech.anymime name on macOS), not under the bare name.
 * @param data The clipboard's current content, or null.
 * @return true for a marked secret.
 */
auto markedSecret(const QMimeData *data) -> bool {
  if (data == nullptr) {
    return false;
  }
  const QStringList formats = data->formats();
  for (const QString &format : formats) {
    for (const char *mark :
         {"passwordManagerHint", "nspasteboard-concealed-type",
          "nspasteboard.ConcealedType",
          "ExcludeClipboardContentFromMonitorProcessing"}) {
      if (format.contains(QLatin1String(mark), Qt::CaseInsensitive)) {
        return true;
      }
    }
  }
  return false;
}

/**
 * @brief Whether one text holds the other, in time linear in both lengths.
 *
 * Knuth-Morris-Pratt: QString::contains() can take the product of the two
 * lengths ("baaa..." in "aaaa..."), and both texts come from an entry.
 * @param a One text.
 * @param b The other text.
 * @return True when the shorter one occurs in the longer one.
 */
auto oneHoldsTheOther(const QString &a, const QString &b) -> bool {
  const QString &longer = a.size() >= b.size() ? a : b;
  const QString &part = a.size() >= b.size() ? b : a;
  const qsizetype m = part.size();
  if (m == 0) {
    return true;
  }
  // fallback[i]: length of the longest proper prefix of part[0..i] that
  // also ends there, so a mismatch resumes there instead of from the start.
  std::vector<qsizetype> fallback(static_cast<size_t>(m), 0);
  for (qsizetype i = 1, k = 0; i < m; ++i) {
    while (k > 0 && part.at(i) != part.at(k)) {
      k = fallback[static_cast<size_t>(k - 1)];
    }
    if (part.at(i) == part.at(k)) {
      ++k;
    }
    fallback[static_cast<size_t>(i)] = k;
  }
  for (qsizetype i = 0, k = 0; i < longer.size(); ++i) {
    while (k > 0 && longer.at(i) != part.at(k)) {
      k = fallback[static_cast<size_t>(k - 1)];
    }
    if (longer.at(i) == part.at(k)) {
      ++k;
    }
    if (k == m) {
      return true;
    }
  }
  return false;
}
} // namespace

void ClipboardManager::copyIfAlways(const QString &text,
                                    const QString &p_output) {
  const AppSettings s = QtPassSettings::load();
  // Only "always copy" mode actually places text on the clipboard here; in
  // on-demand mode the copy happens later from the field's copy button.
  // Crucially, do not touch m_clippedText otherwise — it tracks what is
  // currently on the clipboard so the autoclear timer knows what to clear.
  // Overwriting it when merely showing another entry left a previously copied
  // password on the clipboard past its autoclear window (#1607).
  if (s.clipBoardType == Enums::CLIPBOARD_ALWAYS && !p_output.isEmpty()) {
    copyText(text);
  }
}

void ClipboardManager::copyText(const QString &text) {
  const AppSettings s = QtPassSettings::load();
  QClipboard *clip = QApplication::clipboard();

  QClipboard::Mode mode = QClipboard::Clipboard;
  if (s.useSelection && clip->supportsSelection()) {
    mode = QClipboard::Selection;
  }

  // What was there before the first secret, to put back when autoclear
  // runs (as pass -c does). Text only, as pass keeps it: rich content comes
  // back as its plain text. Where Qt cannot read the clipboard without focus
  // (some Wayland compositors, a copy from the tray), "before" reads as
  // nothing and autoclear clears instead: the safe way round.
  if (s.useAutoclear && s.restoreClipboard) {
    std::optional<QString> &previous = mode == QClipboard::Selection
                                           ? m_previousSelection
                                           : m_previousClipboard;
    const QString now = clip->text(mode);
    // Taken once per window, at the first copy, whatever is there: a text
    // of ours, or the very text being copied, is saved as nothing (restoring
    // it would leave a secret on the clipboard for good), and a later copy
    // in the window cannot take a snapshot instead.
    if (!previous) {
      // Another password manager's secret is marked as one; put back as
      // plain text it would lose that mark (and go into clipboard history)
      // and nobody would clear it again.
      const bool safe = now != text && now != m_clippedText &&
                        !m_otherCopies.contains(now) &&
                        !markedSecret(clip->mimeData(mode));
      previous = safe ? now : QString();
    }
  }
  forgetIfSaved(text);
  clip->setMimeData(buildClipboardMimeData(text), mode);

  // The text copied before may still be in the other buffer (a PIN copied to
  // the clipboard, then selected, so also in the X11 selection): replacing
  // it here would leave it there past autoclear.
  if (!m_clippedText.isEmpty() && m_clippedText != text &&
      !m_otherCopies.contains(m_clippedText) &&
      (clip->text(QClipboard::Clipboard) == m_clippedText ||
       clip->text(QClipboard::Selection) == m_clippedText)) {
    m_otherCopies.append(m_clippedText);
  }
  m_clippedText = text;
  emit statusMessage(tr("Copied to clipboard"));
  if (s.useAutoclear) {
    m_clearTimer.start();
  }
}

void ClipboardManager::forgetIfSaved(const QString &text) {
  // The saved text is copied as a secret now: putting it back would leave
  // that secret on the clipboard. Emptied, not dropped, so no later copy
  // takes a new snapshot in this window either; clear() then clears.
  for (std::optional<QString> *previous :
       {&m_previousClipboard, &m_previousSelection}) {
    if (*previous && **previous == text) {
      *previous = QString();
    }
  }
}

void ClipboardManager::trackCopied(const QString &text) {
  if (text.isEmpty()) {
    return;
  }
  forgetIfSaved(text);
  // Kept beside m_clippedText, not instead of it: replacing it would leave a
  // password copied earlier on the clipboard past its autoclear (#1607).
  constexpr qsizetype kMaxOtherCopies = 16;
  if (text != m_clippedText && !m_otherCopies.contains(text)) {
    // A mouse selection reports itself on every change while it grows or
    // shrinks (the X11 primary selection); only where it ends counts, or a
    // passing "a" would stay tracked and autoclear could take someone
    // else's "a" later.
    // An earlier copy still on the clipboard proper (Ctrl+C) stays tracked.
    // A step holds the one before or lies in it (a word double-clicked,
    // then Ctrl+A); oneHoldsTheOther() asks that in linear time.
    const QString &last =
        m_otherCopies.isEmpty() ? QString() : m_otherCopies.last();
    if (!last.isEmpty() && oneHoldsTheOther(text, last) &&
        QApplication::clipboard()->text(QClipboard::Clipboard) != last &&
        QApplication::clipboard()->text(QClipboard::Selection) != last) {
      m_otherCopies.last() = text;
    } else {
      if (m_otherCopies.size() >= kMaxOtherCopies) {
        // Make room, but never by forgetting a text that is still on the
        // clipboard or in the selection: it would then outlive autoclear.
        // At most two are, so the oldest of the rest can always go.
        const QString onClipboard =
            QApplication::clipboard()->text(QClipboard::Clipboard);
        const QString inSelection =
            QApplication::clipboard()->text(QClipboard::Selection);
        for (qsizetype i = 0; i < m_otherCopies.size(); ++i) {
          if (m_otherCopies.at(i) != onClipboard &&
              m_otherCopies.at(i) != inSelection) {
            m_otherCopies.removeAt(i);
            break;
          }
        }
      }
      m_otherCopies.append(text);
    }
  }
  // Not pushed back: a selection reports itself on every change, and a drag
  // too, so restarting here gave a password copied earlier a new full
  // period each time. The first deadline clears everything tracked.
  if (QtPassSettings::load().useAutoclear && !m_clearTimer.isActive()) {
    m_clearTimer.start();
  }
}

void ClipboardManager::clear() {
  // A clear before the deadline (a deselect) ends this window: a copy
  // tracked after it starts a full one, not the rest of the old one.
  m_clearTimer.stop();
  // Whatever happens below, the saved text is forgotten: it is the user's,
  // and no later autoclear may put it back.
  const std::optional<QString> previousClipboard =
      std::exchange(m_previousClipboard, std::nullopt);
  const std::optional<QString> previousSelection =
      std::exchange(m_previousSelection, std::nullopt);
  if (m_clippedText.isEmpty() && m_otherCopies.isEmpty()) {
    // Nothing of ours is out there. The old code compared the empty tracker
    // with an empty selection, "cleared" that and said so on every deselect.
    return;
  }
  const auto ours = [this](const QString &text) {
    return !text.isEmpty() &&
           (text == m_clippedText || m_otherCopies.contains(text));
  };
  QClipboard *clipboard = QApplication::clipboard();
  const bool restore = QtPassSettings::load().restoreClipboard;
  bool cleared = false;
  bool restored = false;
  // Ours still there: the text from before comes back if there was one and
  // what is there is copyText()'s own copy, otherwise it is cleared. A copy
  // from a shown field (trackCopied()) is cleared on purpose, not restored
  // over: it can come long after copyText(), when "before" is stale, and the
  // user chose that copy themselves. Something else copied meanwhile is left
  // alone, even if it has the same text: the secret MIME hint distinguishes
  // our marked copies from a plain-text replacement. The setting is read now:
  // switched off during the window, the saved text was still held until here,
  // and is dropped unused.
  const auto putBack = [&](QClipboard::Mode mode,
                           const std::optional<QString> &previous) {
    const QString now = clipboard->text(mode);
    if (!ours(now) || !markedSecret(clipboard->mimeData(mode))) {
      return;
    }
    if (restore && previous && !previous->isEmpty() && now == m_clippedText) {
      clipboard->setText(*previous, mode);
      restored = true;
      return;
    }
    clipboard->clear(mode);
    if (mode == QClipboard::Selection) {
      clipboard->setText(QString(""), QClipboard::Selection);
    }
    cleared = true;
  };
  putBack(QClipboard::Selection, previousSelection);
  putBack(QClipboard::Clipboard, previousClipboard);
  emit statusMessage(restored  ? tr("Clipboard restored")
                     : cleared ? tr("Clipboard cleared")
                               : tr("Clipboard not cleared"));
  m_clippedText.clear();
  m_otherCopies.clear();
}

auto buildClipboardMimeData(const QString &text) -> QMimeData * {
  auto *mimeData = new QMimeData();
  mimeData->setText(text);
// The KDE hint (what wl-copy --sensitive sets) keeps the secret out of
// Klipper, CopyQ and cliphist history, on the BSDs as well as on Linux.
#if defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
  mimeData->setData("x-kde-passwordManagerHint", QByteArray("secret"));
#endif
#ifdef Q_OS_MAC
  mimeData->setData("application/x-nspasteboard-concealed-type", QByteArray());
#endif
#ifdef Q_OS_WIN
  mimeData->setData("ExcludeClipboardContentFromMonitorProcessing",
                    dwordBytes(1));
  mimeData->setData("CanIncludeInClipboardHistory", dwordBytes(0));
  mimeData->setData("CanUploadToCloudClipboard", dwordBytes(0));
#endif
  return mimeData;
}
