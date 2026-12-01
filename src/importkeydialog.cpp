// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements ImportKeyDialog: the guarded key-file read, the blocking
 * `gpg --import` call and the status-line parser for the imported key id.
 */
#include "importkeydialog.h"
#include "plainmessagebox.h"
#include "util.h"

#include "executor.h"
#include "ui_importkeydialog.h"

#include <QApplication>
#include <QClipboard>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QRegularExpression>
#include <QString>
#include <utility>

namespace {

/// A line break, a CRLF one included (gpg on Windows). Not
/// Util::newLinesRegex(): a lone carriage return stays inside its line,
/// so that one in a user ID gpg echoes cannot start a line of its own.
auto lineBreak() -> const QRegularExpression & {
  static const QRegularExpression regex(QStringLiteral("\\r?\\n"));
  return regex;
}

} // namespace

ImportKeyDialog::ImportKeyDialog(QString gpgExe, QWidget *parent, int timeoutMs)
    : QDialog(parent), ui(new Ui::ImportKeyDialog), m_gpgExe(std::move(gpgExe)),
      m_timeoutMs(timeoutMs) {
  ui->setupUi(this);
  ui->importButton->setEnabled(false);
}

ImportKeyDialog::~ImportKeyDialog() = default;

auto ImportKeyDialog::importedKeyId() const -> QString {
  return m_importedKeyId;
}

// Every character the editor starts a new block (or line) at counts, as
// QTextCursor::insertText() splits: LF, a CR alone or before an LF (one
// separator), the paragraph and line separators and Qt's frame markers. A
// CR ignored, a file of CRs only made millions of blocks all the same.
auto ImportKeyDialog::fitsTheEditor(QStringView text) -> bool {
  qsizetype lines = 1;
  qsizetype run = 0;
  for (qsizetype i = 0; i < text.size(); ++i) {
    switch (text.at(i).unicode()) {
    case u'\r':
      if (i + 1 < text.size() && text.at(i + 1) == QLatin1Char('\n')) {
        ++i;
      }
      [[fallthrough]];
    case u'\n':
    case QChar::LineSeparator:
    case QChar::ParagraphSeparator:
    case 0xFDD0: // QTextBeginningOfFrame
    case 0xFDD1: // QTextEndOfFrame
      if (++lines > kMaxKeyLines) {
        return false;
      }
      run = 0;
      break;
    default:
      if (++run > kMaxKeyLine) {
        return false;
      }
    }
  }
  return true;
}

/**
 * @brief The message for text that fails ImportKeyDialog::fitsTheEditor().
 * @param what What holds the text: a file name, or "The clipboard".
 * @return The plain-text message.
 */
static auto notLaidOutLikeAKey(const QString &what) -> QString {
  return QCoreApplication::translate(
             "ImportKeyDialog",
             "%1 is not laid out like an ASCII-armored key: it has a line of "
             "more than %2 characters or more than %3 lines.")
      .arg(what, QString::number(ImportKeyDialog::kMaxKeyLine),
           QString::number(ImportKeyDialog::kMaxKeyLines));
}

void ImportKeyDialog::on_fileButton_clicked() {
  const QString fileName = QFileDialog::getOpenFileName(
      this, tr("Import GPG key"), QString(),
      tr("ASCII-armored GPG key") + " (*.asc);;" + tr("All files") + " (*)");

  if (fileName.isEmpty()) {
    return;
  }

  // A key file, so a regular one of sensible size: a FIFO would block the
  // GUI and /dev/zero (or a sparse file) would be read without end.
  constexpr qint64 kMaxKeyFileBytes = 16LL * 1024 * 1024;
  // A link is followed, deliberately: the user picked this file, unlike a
  // name found in the store. Its target is then opened as the regular file
  // it is at the moment of the open, without blocking: a FIFO swapped in
  // after the pick would otherwise hang the GUI waiting for a writer.
  QFile file;
  const QString target = QFileInfo(fileName).canonicalFilePath();
  if (target.isEmpty() || !Util::openRegularFile(target, file)) {
    PlainMessageBox::warning(this, tr("Import key"),
                             tr("Could not open file: %1").arg(fileName));
    return;
  }

  // The size first, so a large file is not read at all; the read limit
  // still guards one that grows meanwhile.
  const bool tooLarge = file.size() > kMaxKeyFileBytes;
  const QByteArray bytes =
      tooLarge ? QByteArray() : file.read(kMaxKeyFileBytes + 1);
  file.close();
  if (tooLarge || bytes.size() > kMaxKeyFileBytes) {
    PlainMessageBox::warning(
        this, tr("Import key"),
        tr("%1 is larger than a key file can be.").arg(fileName));
    return;
  }

  // Only ASCII-armored content is shown in the text edit; binary keyrings
  // would lose bytes through UTF-8 conversion. Reject anything that doesn't
  // start with the PGP armor header.
  if (!bytes.trimmed().startsWith("-----BEGIN PGP")) {
    // Message body is rich text (uses <code>/<b>); escape the path so any
    // characters in it cannot reach the HTML subset Qt renders.
    QMessageBox::warning(
        this, tr("Import key"),
        tr("%1 does not look like an ASCII-armored GPG key. Convert it with "
           "<code>gpg --armor --export</code> first, or paste the armored "
           "block via <b>From clipboard</b>.")
            .arg(fileName.toHtmlEscaped()));
    return;
  }

  const QString text = QString::fromUtf8(bytes);
  if (!fitsTheEditor(text)) {
    PlainMessageBox::warning(this, tr("Import key"),
                             notLaidOutLikeAKey(fileName));
    return;
  }
  ui->inputTextEdit->setPlainText(text);
}

void ImportKeyDialog::on_pasteButton_clicked() {
  const QClipboard *clipboard = QApplication::clipboard();
  const QString text = clipboard->text();
  if (text.isEmpty()) {
    // Don't wipe whatever the user already typed/loaded for an empty
    // clipboard.
    return;
  }
  if (!fitsTheEditor(text)) {
    PlainMessageBox::warning(this, tr("Import key"),
                             notLaidOutLikeAKey(tr("The clipboard")));
    return;
  }
  ui->inputTextEdit->setPlainText(text);
}

void ImportKeyDialog::on_importButton_clicked() {
  const QString input = ui->inputTextEdit->toPlainText().trimmed();
  if (input.isEmpty()) {
    return;
  }

  if (importFromString(input)) {
    accept();
  }
}

void ImportKeyDialog::on_inputTextEdit_textChanged() {
  const bool hasInput = !ui->inputTextEdit->toPlainText().trimmed().isEmpty();
  ui->importButton->setEnabled(hasInput);
}

bool ImportKeyDialog::importFromString(const QString &input) {
  QElapsedTimer timer;
  timer.start();

  // gpg imports every key in the block, and all the user learns is the one
  // fingerprint named below. List the block first, writing nothing, so a
  // second key or a private key cannot come along unmentioned. Both runs
  // skip gpg.conf, so they judge the block alike: a list-filter there hides
  // keys from this listing only, and allow-non-selfsigned-uid lets the
  // import take a key the listing would have skipped.
  QString listing;
  QString listErr;
  if (!runGpg({QStringLiteral("--no-options"), QStringLiteral("--batch"),
               QStringLiteral("--with-colons"),
               QStringLiteral("--import-options"), QStringLiteral("show-only"),
               QStringLiteral("--import")},
              input, &listing, &listErr, timer)) {
    return false;
  }
  const BlockKeys keys = keysInBlock(listing);
  if (keys.secretKeys > 0) {
    showError(tr("This text holds a private key. QtPass imports public keys "
                 "only, so nothing was imported. Import the public key: "
                 "gpg --armor --export writes it."));
    return false;
  }
  if (keys.publicKeys == 0) {
    showError(tr("gpg found no key in this text, so nothing was imported."));
    return false;
  }
  if (keys.publicKeys > 1) {
    showError(tr("This text holds %n keys. QtPass imports one key at a time "
                 "and names it, so you can check its fingerprint: nothing "
                 "was imported. Import each key on its own.",
                 nullptr, keys.publicKeys));
    return false;
  }

  QString stdOut;
  QString stdErr;
  if (!runGpg({QStringLiteral("--no-options"), QStringLiteral("--status-fd"),
               QStringLiteral("1"), QStringLiteral("--import"),
               QStringLiteral("--batch"), QStringLiteral("--yes")},
              input, &stdOut, &stdErr, timer)) {
    return false;
  }

  QString keyId = parseGpgImportOutput(stdOut);
  if (keyId.isEmpty()) {
    keyId = parseGpgImportOutput(stdErr);
  }

  if (keyId.isEmpty()) {
    showError(tr("Could not parse imported key id from GPG output."));
    return false;
  }

  m_importedKeyId = keyId;
  showSuccess(keyId);
  return true;
}

auto ImportKeyDialog::runGpg(const QStringList &args, const QString &input,
                             QString *stdOut, QString *stdErr,
                             const QElapsedTimer &timer) -> bool {
  const QString gpgExe = m_gpgExe.isEmpty() ? QStringLiteral("gpg") : m_gpgExe;
  const qint64 left = m_timeoutMs - timer.elapsed();
  int result = -1;
  if (left > 0) {
    QProcess gpg;
    result = Executor::executeBlocking(gpg, gpgExe, args, input, stdOut, stdErr,
                                       nullptr, static_cast<int>(left));
  }
  if (result != 0 && timer.elapsed() >= m_timeoutMs) {
    const int seconds = (m_timeoutMs + 999) / 1000;
    showError(tr("gpg did not finish the import within %n second(s) and was "
                 "stopped. Part of the key may be in your keyring already: "
                 "check it with gpg --list-keys before you use it.",
                 nullptr, seconds));
    return false;
  }
  if (result != 0) {
    showError(tr("GPG import failed:\n%1").arg(*stdErr));
    return false;
  }
  return true;
}

auto ImportKeyDialog::keysInBlock(const QString &listing) -> BlockKeys {
  BlockKeys keys;
  const QStringList lines = listing.split(lineBreak(), Qt::SkipEmptyParts);
  for (const QString &line : lines) {
    if (line.startsWith(QLatin1String("pub:"))) {
      ++keys.publicKeys;
    } else if (line.startsWith(QLatin1String("sec:"))) {
      ++keys.secretKeys;
    }
  }
  return keys;
}

auto ImportKeyDialog::parseGpgImportOutput(const QString &output) -> QString {
  // Line by line, a CRLF end included (gpg on Windows): the patterns are
  // anchored at both ends of the line.
  const QStringList lines = output.split(lineBreak(), Qt::SkipEmptyParts);
  // Locale-independent: gpg's machine-readable status output via --status-fd 1.
  // See doc/DETAILS in the GnuPG source for IMPORT_OK / IMPORTED grammar.
  // All three are anchored at the start of the line: gpg echoes the key's
  // user ID, which whoever made the key chooses, on the IMPORTED line and in
  // the human line, so "[GNUPG:] IMPORT_OK 1 <hex>" inside a user ID must not
  // pass for gpg's own status line and name the fingerprint to verify.
  // `[GNUPG:] IMPORT_OK <reason> <fingerprint>`: captures the full fingerprint
  // (40 hex, or 64 for v5/v6 keys), the preferred identifier, which ends the
  // line.
  static const QRegularExpression importOk(QStringLiteral(
      R"(^\[GNUPG:\] IMPORT_OK \d+ ([0-9A-Fa-f]{40}|[0-9A-Fa-f]{64})$)"));
  // `[GNUPG:] IMPORTED <keyid> <userid>`: captures the 16-hex long key id,
  // tried after importOk.
  static const QRegularExpression imported(
      QStringLiteral(R"(^\[GNUPG:\] IMPORTED ([0-9A-Fa-f]{16})(?: |$))"));
  // Fallback for the human-readable (English-locale) `gpg: key <id>: ...
  // imported` line, last resort when no status line was seen.
  static const QRegularExpression humanImported(QStringLiteral(
      R"(^gpg: key ([0-9A-Fa-f]{40}|[0-9A-Fa-f]{16}):.*imported)"));
  // The order here is the priority order: prefer the locale-independent
  // status lines over the English human-readable line, and within the
  // status lines prefer IMPORT_OK (full fingerprint) over IMPORTED
  // (long key id). Each regex is scanned across every line before we
  // fall through to the next regex; the per-line ordering of gpg's
  // output (which emits IMPORTED before IMPORT_OK) must not pick the
  // weaker identifier.
  for (const QString &line : lines) {
    const QRegularExpressionMatch match = importOk.match(line);
    if (match.hasMatch()) {
      return match.captured(1);
    }
  }
  for (const QString &line : lines) {
    const QRegularExpressionMatch match = imported.match(line);
    if (match.hasMatch()) {
      return match.captured(1);
    }
  }
  for (const QString &line : lines) {
    const QRegularExpressionMatch match = humanImported.match(line);
    if (match.hasMatch()) {
      return match.captured(1);
    }
  }
  return {};
}

void ImportKeyDialog::showError(const QString &message) {
  // gpg's stderr quotes user IDs ("Name <a@b>"): plain, so they show as
  // written and cannot be markup.
  PlainMessageBox::warning(this, tr("Import key"), message);
}

void ImportKeyDialog::showSuccess(const QString &keyId) {
  QMessageBox::information(this, tr("Import key"),
                           tr("Public key %1 imported. Check its fingerprint "
                              "with its owner before encrypting to it: "
                              "importing a key says nothing about who holds "
                              "it.")
                               .arg(keyId));
}
