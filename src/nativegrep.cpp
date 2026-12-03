// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements NativeGrep: the store walk, the per-file gpg runs and the
 * hand-over of results from the worker thread.
 */
#include "nativegrep.h"
#include "executor.h"
#include "filecontent.h"
#include "pass.h"
#include "util.h"
#include <QDir>
#include <QElapsedTimer>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QStringTokenizer>
#include <QThread>
#include <algorithm>
#include <utility>

NativeGrep::NativeGrep(QObject *parent) : QObject(parent) {}

NativeGrep::~NativeGrep() {
  static constexpr int kThreadTimeoutMs = 5000;
  cancel();
  QElapsedTimer elapsed;
  elapsed.start();
  for (const Worker &w : std::as_const(m_workers)) {
    if (w.thread && w.thread->isRunning()) {
      const int remaining =
          kThreadTimeoutMs - static_cast<int>(elapsed.elapsed());
      if (remaining > 0)
        w.thread->wait(remaining);
    }
  }
}

/**
 * @brief Decrypt one .gpg file and return lines matching rx.
 */
namespace {
/**
 * @brief Decrypt the entry @p filePath for a search: read without following
 * a link, capped, and handed to gpg on stdin.
 * @param env Environment for gpg.
 * @param gpgExe The gpg executable.
 * @param filePath The entry.
 * @param cancel Stops gpg when set; may be null.
 * @param storeDir The store, whose folders are opened without following a
 *        link; empty to read @p filePath as it is named.
 * @return The plaintext, or empty when it could not be read or decrypted.
 */
auto decryptForSearch(const QProcessEnvironment &env, const QString &gpgExe,
                      const QString &filePath, const std::atomic_bool *cancel,
                      const QString &storeDir) -> QString {
  // Read here, without following a link, and handed to gpg on stdin: the
  // name was listed as a regular file when the search began, and a pull
  // since may have put a link there (or on a folder on the way). gpg given
  // the name would follow it and decrypt a file outside the store into the
  // results. With the store given, every folder on the way down is opened
  // without following a link, so none can be swapped between a check and
  // the read. The cap is on what decrypts; the ciphertext of an entry just
  // under it is a little larger.
  constexpr qint64 kCiphertextMargin = 1024LL * 1024;
  constexpr qint64 kMaxCiphertext =
      Pass::kMaxPlaintextBytes + kCiphertextMargin;
  const std::optional<QByteArray> ciphertext =
      storeDir.isEmpty()
          ? Util::readRegularFile(filePath, kMaxCiphertext)
          : Util::readRegularFileUnder(storeDir, filePath, kMaxCiphertext);
  if (!ciphertext) {
    return {};
  }
  QByteArray decrypted;
  // The QProcess overload is the one that takes the cancel flag; it polls
  // the flag while waiting and terminates (then kills) gpg from this thread,
  // the one that owns the process.
  QProcess gpg;
  gpg.setProcessEnvironment(env);
  const int rc = Executor::executeBlockingRaw(
      gpg, gpgExe,
      QStringList{"-d", "--quiet", "--yes", "--no-encrypt-to", "--batch",
                  "--use-agent"} +
          Pass::maxOutputArgs(),
      *ciphertext, &decrypted, nullptr, cancel);
  if (rc != 0) {
    return {};
  }
  // Decoded as executeBlocking() decoded it before: UTF-8, else the system
  // encoding, so an entry in a Windows code page is still searched.
  return Executor::decodeText(decrypted);
}

/**
 * @brief The part of a long line a result shows: up to
 * NativeGrep::kMaxPreviewLength characters around the match, a little
 * context before it, never half a surrogate pair at either edge.
 * @param line The line, without its line ending.
 * @param t @p line trimmed (a view into it).
 * @param m The match in @p line.
 * @return Start and end of the window in @p t.
 */
auto windowAround(QStringView line, QStringView t,
                  const QRegularExpressionMatch &m)
    -> std::pair<qsizetype, qsizetype> {
  const qsizetype at =
      qMax<qsizetype>(0, m.capturedStart() - (t.data() - line.data()));
  qsizetype start = qBound<qsizetype>(0, at - NativeGrep::kMaxPreviewLength / 4,
                                      t.size() - NativeGrep::kMaxPreviewLength);
  qsizetype end = start + NativeGrep::kMaxPreviewLength;
  // Never half a surrogate pair (an emoji, CJK Extension B) at either
  // edge: the window takes the whole character.
  if (start > 0 && t[start].isLowSurrogate())
    --start;
  if (end < t.size() && t[end - 1].isHighSurrogate())
    ++end;
  return {start, end};
}

/**
 * @brief What the results show for a matching @p line: an OTP marker, the
 * line, or a window of it around the match that keeps a field's name.
 * @param line The line, without its line ending.
 * @param t @p line trimmed (a view into it).
 * @param m The match in @p line.
 * @param password Whether it is the entry's first line, the password.
 * @return The result line, marked as NativeGrep::isOtpMarker() and
 *         NativeGrep::isPasswordMatch() read it.
 */
auto previewOfMatch(QStringView line, QStringView t,
                    const QRegularExpressionMatch &m, bool password)
    -> QString {
  // A shared secret is never shown, as in the display panel: only that
  // there was a match (isOtpMarker()).
  const QString whole = t.toString();
  if (password ? FileContent::isOtpPasswordLine(whole)
               : FileContent::isOtpLine(whole)) {
    return QStringLiteral("\n");
  }
  // Marked, so the window shows it only where the panel would
  // (isPasswordMatch()).
  const QString mark = password ? QStringLiteral("\n") : QString();
  if (t.size() <= NativeGrep::kMaxPreviewLength) {
    return mark + whole;
  }
  // A window of the line that holds the match, a little context before
  // it; "…" marks what was left out on either side.
  const auto [start, end] = windowAround(line, t, m);
  // A field's name decides whether its value is hidden, so a window that
  // cuts into a `name: value` line keeps the whole name in front. A name
  // too long for that is shown cut, and then none of the value is.
  const qsizetype colon = password ? -1 : t.indexOf(u':');
  QString preview;
  qsizetype from = start;
  if (colon > 0 && start > 0) {
    if (colon >= NativeGrep::kMaxPreviewLength / 2) {
      return t.first(NativeGrep::kMaxPreviewLength / 2).toString() +
             QChar(0x2026) + QStringLiteral(": ") + QChar(0x2026);
    }
    from = std::max(start, colon + 1);
    preview = t.first(colon + 1).toString() + u' ';
    if (from > colon + 1)
      preview += QChar(0x2026);
  } else if (start > 0) {
    preview = QChar(0x2026);
  }
  preview += t.sliced(from, end - from).toString();
  if (end < t.size())
    preview.append(QChar(0x2026));
  return mark + preview;
}
} // namespace

auto NativeGrep::matchFile(const QProcessEnvironment &env,
                           const QString &gpgExe, const QString &filePath,
                           const QRegularExpression &rx,
                           const std::atomic_bool *cancel,
                           const QString &storeDir) -> QStringList {
  const QString plaintext =
      decryptForSearch(env, gpgExe, filePath, cancel, storeDir);
  if (plaintext.isEmpty())
    return {};
  // Line by line over the text, never a list of every line (a compressed
  // entry can expand into tens of millions), and a bounded number taken.
  QStringList matches;
  bool first = true;
  for (QStringView line : QStringView(plaintext).tokenize(u'\n')) {
    // The password is the first line, empty or not.
    const bool password = std::exchange(first, false);
    if (line.endsWith(u'\r'))
      line.chop(1);
    const QStringView t = line.trimmed();
    if (t.isEmpty())
      continue;
    const QRegularExpressionMatch m = rx.matchView(line);
    if (!m.hasMatch())
      continue;
    if (matches.size() == kMaxMatchesPerEntry) {
      matches << QString(); // isMoreMarker(): not a match, not counted
      break;
    }
    matches << previewOfMatch(line, t, m, password);
  }
  return matches;
}

/**
 * @brief Walk the store, decrypt every .gpg file, collect matches.
 */
auto NativeGrep::scanStore(const QProcessEnvironment &env,
                           const QString &gpgExe, const QString &storeDir,
                           const QRegularExpression &rx,
                           const std::atomic_bool *cancel)
    -> QList<QPair<QString, QStringList>> {
  QList<QPair<QString, QStringList>> results;
  int total = 0; // matching lines, the markers not counted
  // Regular files only: a link or junction is not an entry, and searching
  // through one would decrypt files outside the store.
  const QStringList files =
      Util::regularFilesUnder(storeDir, QStringList() << "*.gpg");
  for (const QString &filePath : files) {
    if (QThread::currentThread()->isInterruptionRequested() ||
        (cancel != nullptr && cancel->load()))
      return {};
    if (total == kMaxMatches) {
      // The budget is spent and entries remain: the search stopped here.
      results.append({QString(), {}});
      break;
    }
    QStringList matches =
        matchFile(env, gpgExe, filePath, rx, cancel, storeDir);
    if (matches.isEmpty())
      continue;
    const bool more = isMoreMarker(matches.constLast());
    if (more)
      matches.removeLast();
    // The store-wide budget: what still fits, and a marker when that cut
    // the entry short.
    const int room = kMaxMatches - total;
    if (matches.size() > room) {
      matches = matches.mid(0, room);
      matches << QString();
    } else if (more) {
      matches << QString();
    }
    total += static_cast<int>(matches.size()) -
             (isMoreMarker(matches.constLast()) ? 1 : 0);
    QString entry = QDir(storeDir).relativeFilePath(filePath);
    if (entry.endsWith(QLatin1String(".gpg")))
      entry.chop(4);
    results.append({entry, matches});
  }
  return results;
}

/**
 * @brief Start a search on a worker thread.
 *
 * Results are emitted on the owner's thread via QMetaObject::invokeMethod. A
 * sequence counter discards results from superseded searches; the previous
 * search is asked to stop but not waited for, since blocking the UI thread
 * while gpg decrypts would freeze the interface.
 */
void NativeGrep::search(const QString &pattern, bool caseInsensitive,
                        const QString &gpgExe, const QString &storeDir,
                        const QProcessEnvironment &env) {
  cancel();

  // Advance the sequence before any early return so in-flight workers from the
  // previous query fail the seq check and cannot publish stale results.
  const int seq = ++m_seq;

  // Use trimmed() rather than isEmpty(): a whitespace-only string is a valid
  // regex that matches every non-empty line, which is almost never intentional
  // and would decrypt the entire store.
  //
  // Both early returns post finished() via Qt::QueuedConnection so that the
  // signal is always delivered asynchronously after search() returns, matching
  // the contract of the threaded path.
  if (pattern.trimmed().isEmpty()) {
    QMetaObject::invokeMethod(
        this,
        [this, seq]() {
          if (m_seq == seq)
            emit finished({});
        },
        Qt::QueuedConnection);
    return;
  }

  const QRegularExpression rx(
      pattern, caseInsensitive ? QRegularExpression::CaseInsensitiveOption
                               : QRegularExpression::PatternOptions{});
  if (!rx.isValid()) {
    QMetaObject::invokeMethod(
        this,
        [this, seq]() {
          if (m_seq == seq)
            emit finished({});
        },
        Qt::QueuedConnection);
    return;
  }
  auto emitResults = [self = QPointer<NativeGrep>(this),
                      seq](QList<QPair<QString, QStringList>> results) {
    if (!self)
      return;
    QMetaObject::invokeMethod(
        self,
        [self, seq, results = std::move(results)]() {
          if (self && self->m_seq == seq)
            emit self->finished(results);
        },
        Qt::QueuedConnection);
  };

  auto cancelFlag = std::make_shared<std::atomic_bool>(false);
  QThread *thread = QThread::create([gpgExe, storeDir, env, rx, cancelFlag,
                                     emitResults = std::move(emitResults)]() {
    std::move(emitResults)(
        scanStore(env, gpgExe, storeDir, rx, cancelFlag.get()));
  });

  m_workers.append({thread, std::move(cancelFlag)});
  connect(thread, &QThread::finished, thread, &QObject::deleteLater);
  connect(thread, &QThread::finished, this, [this, thread]() {
    m_workers.removeIf(
        [thread](const Worker &w) { return w.thread == thread; });
  });
  thread->start();
}

void NativeGrep::cancel() {
  for (const Worker &w : std::as_const(m_workers)) {
    w.cancel->store(true);
    if (w.thread && w.thread->isRunning())
      w.thread->requestInterruption();
  }
}
