// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#ifndef Q_OS_WIN
#include <sys/stat.h>
#endif

#include <functional>

#include "../../../src/importkeydialog.h"
#include "../testsettings.h"

namespace {
/// Fake-gpg prelude: the dry run (`--import-options show-only`) lists one
/// public key, so the import that follows runs the rest of the script.
const QString kListsOneKey = QStringLiteral(
    "case \"$*\" in *show-only*) cat >/dev/null\n"
    "  echo "
    "'pub:-:255:22:D28866D166E386B7:1795454642:::-:::scSC:::::ed25519:::0:'\n"
    "  echo 'fpr:::::::::D96CB9F0B48FBE9CBD7C8DD2D28866D166E386B7:'\n"
    "  exit 0 ;;\nesac\n");
} // namespace

class tst_importkeydialog : public QObject {
  Q_OBJECT

private Q_SLOTS:
  void initTestCase();
  void parseGpgImportOutput_data();
  void parseGpgImportOutput();
  void parseGpgImportOutputPrefersStatusOverHumanLine();
  void parseGpgImportOutputPrefersImportOkOverImported();
  void initialKeyIdEmpty();
  void importButtonStartsDisabled();
  void parseGpgImportOutputMixedCaseFingerprint();
  void parseGpgImportOutputMultiDigitReasonCode();
  void parseGpgImportOutputImportedNoEmail();
  void parseGpgImportOutputNoTrailingNewline();
  void parseGpgImportOutputFallbackRequires16Or40Chars_data();
  void parseGpgImportOutputFallbackRequires16Or40Chars();
  void parseGpgImportOutputLowercaseOnlyFingerprint();
  void parseGpgImportOutputWhitespaceOnly();
  void parseGpgImportOutputImportResWithoutImportOk();
  void keysInBlock_data();
  void keysInBlock();
  void importButtonEnabledAfterTextInput();
  void importButtonDisabledForWhitespaceOnlyInput();
  void pasteButtonSetsTextFromClipboard();
  void pasteButtonKeepsInputForEmptyClipboard();
  void importButtonIgnoresEmptyInput();
  void importSuccessAcceptsWithKeyIdAndFeedsInputToGpg();
  void anImportThatDoesNotFinishIsStopped();
  void importFailureShowsStderrAndStaysOpen();
  void importUnparseableOutputShowsParseErrorAndStaysOpen();
  void importFallsBackToStderrForKeyId();
  void importRefusesABlockThatIsNotOnePublicKey_data();
  void importRefusesABlockThatIsNotOnePublicKey();
  void theDryRunIgnoresAListFilterInGpgConf();
  void fileButtonCancelLeavesInputUntouched();
  void fileButtonLoadsArmoredFileIntoInput();
  void fileButtonRejectsNonArmoredFile();
  void fileButtonWarnsWhenFileCannotBeOpened();
  void fileButtonDoesNotWaitOnAFifo();
  void onlyArmorShapedTextReachesTheEditor();
  void aKeyGpgCannotImportCleanlyLeavesTheKeyringAlone();

private:
  /**
   * @brief Outcome of driving the modal dialogs a slot opens.
   */
  struct ModalRun {
    int fileDialogs = 0;
    int messageBoxes = 0;
    QString messageText;
    QStringList selectedFiles;
  };

  /// A stand-in gpg at m_dir/@p name: "#!/bin/sh" followed by @p body.
  /// Empty when it could not be written.
  auto writeGpg(const QString &name, const QString &body) -> QString;
  /// Run @p trigger while a timer drives every modal it opens: a QFileDialog
  /// gets @p filePath selected and accepted (or is cancelled when the path
  /// is empty), a QMessageBox has its text captured and is accepted.
  auto driveModals(const std::function<void()> &trigger,
                   const QString &filePath = QString()) -> ModalRun;
  /// Write @p bytes to m_dir/@p name; empty when that failed.
  auto writeFile(const QString &name, const QByteArray &bytes) -> QString;

  QTemporaryDir m_dir;
};

/**
 * @brief Isolate settings, force Qt's own dialogs and claim the scratch dir.
 *
 * driveModals() finds the dialogs a slot opens through
 * QApplication::activeModalWidget(). A native (platform-theme) file dialog
 * or message box never enters that modal-widget stack, so with a desktop
 * theme such as gtk3 the poker would wait forever; the widget-based dialogs
 * behave the same on every platform.
 */
void tst_importkeydialog::initTestCase() {
  isolateTestSettings();
  QApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
  QVERIFY2(m_dir.isValid(), qPrintable(m_dir.errorString()));
}

void tst_importkeydialog::parseGpgImportOutput_data() {
  QTest::addColumn<QString>("output");
  QTest::addColumn<QString>("expected");

  QTest::newRow("empty") << QString() << QString();

  QTest::newRow("status_import_ok_fingerprint")
      << QStringLiteral("[GNUPG:] IMPORT_OK 1 "
                        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\n"
                        "[GNUPG:] IMPORT_RES 1 0 0 1 0 0 0 0 0 0 0 0 0 0 0 0\n")
      << QStringLiteral("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");

  QTest::newRow("status_imported_keyid")
      << QStringLiteral("[GNUPG:] IMPORTED DEADBEEFCAFE0123 user@example.com\n")
      << QStringLiteral("DEADBEEFCAFE0123");

  QTest::newRow("english_human_line")
      << QStringLiteral(
             "gpg: key DEADBEEFCAFE0123: public key \"user\" imported\n")
      << QStringLiteral("DEADBEEFCAFE0123");

  QTest::newRow("english_human_line_terse")
      << QStringLiteral("gpg: key DEADBEEFCAFE0123: imported\n")
      << QStringLiteral("DEADBEEFCAFE0123");

  // Non-English locale: only the [GNUPG:] status line should match;
  // the human-readable line uses translated tokens we can't parse.
  QTest::newRow("non_english_locale_with_status")
      << QStringLiteral("gpg: clave DEADBEEFCAFE0123: importada\n"
                        "[GNUPG:] IMPORT_OK 1 "
                        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\n")
      << QStringLiteral("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");

  QTest::newRow("non_english_locale_no_status_returns_empty")
      << QStringLiteral("gpg: clave DEADBEEFCAFE0123: importada\n")
      << QString();

  QTest::newRow("no_match")
      << QStringLiteral("gpg: nothing happened\n") << QString();

  QTest::newRow("multiple_keys_returns_first_status_match")
      << QStringLiteral("[GNUPG:] IMPORT_OK 1 "
                        "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\n"
                        "[GNUPG:] IMPORT_OK 1 "
                        "BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB\n")
      << QStringLiteral("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");

  QTest::newRow("import_ok_with_zero_reason")
      << QStringLiteral("[GNUPG:] IMPORT_OK 0 "
                        "DEADBEEFCAFE0123DEADBEEFCAFE0123DEADBEEF\n")
      << QStringLiteral("DEADBEEFCAFE0123DEADBEEFCAFE0123DEADBEEF");

  // Regression: a 40-character fingerprint on the English fallback line
  // must also be extracted (the fallback accepts 16 or 40 hex chars).
  QTest::newRow("english_human_line_40char_fingerprint")
      << QStringLiteral(
             "gpg: key AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA: imported\n")
      << QStringLiteral("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");

  // The fallback pattern requires exactly 16 or 40 hex chars; 8-char short
  // key ids must NOT match (they would be ambiguous / false positives).
  QTest::newRow("english_human_line_8char_no_match")
      << QStringLiteral("gpg: key DEADBEEF: imported\n") << QString();

  // A user ID is chosen by whoever made the key, and gpg echoes it on the
  // IMPORTED line: status text inside it must not name the fingerprint.
  QTest::newRow("user_id_spoofing_import_ok_loses_to_the_real_one")
      << QStringLiteral(
             "[GNUPG:] IMPORTED 1111222233334444 Alice [GNUPG:] IMPORT_OK 1 "
             "EEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEE\n"
             "[GNUPG:] IMPORT_OK 1 AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\n")
      << QStringLiteral("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
  QTest::newRow("user_id_spoofing_import_ok_alone_gives_the_key_id")
      << QStringLiteral(
             "[GNUPG:] IMPORTED 1111222233334444 Alice [GNUPG:] IMPORT_OK 1 "
             "EEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEE\n")
      << QStringLiteral("1111222233334444");
  // A translated gpg line (no status line to go by) carrying an English
  // "gpg: key …: imported" inside its user ID gives no key, not that one.
  QTest::newRow("user_id_spoofing_the_human_line")
      << QStringLiteral("gpg: clave 1111222233334444: \"gpg: key "
                        "EEEEEEEEEEEEEEEE: imported\" importada\n")
      << QString();
  QTest::newRow("crlf_line_ends")
      << QStringLiteral(
             "[GNUPG:] IMPORT_OK 1 "
             "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\r\n"
             "[GNUPG:] IMPORT_RES 1 0 0 1 0 0 0 0 0 0 0 0 0 0 0 0\r\n")
      << QStringLiteral("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
  QTest::newRow("v5_fingerprint_64_hex")
      << QStringLiteral(
             "[GNUPG:] IMPORT_OK 1 "
             "AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
             "AAAAAA\n")
      << QStringLiteral("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"
                        "AAAAAAAAAA");
  QTest::newRow("imported_without_user_id")
      << QStringLiteral("[GNUPG:] IMPORTED DEADBEEFCAFE0123\n")
      << QStringLiteral("DEADBEEFCAFE0123");
  // An IMPORTED record inside a translated line's user ID is not gpg's own.
  QTest::newRow("translated_line_embedded_imported")
      << QStringLiteral("gpg: clave 1111222233334444: \"[GNUPG:] IMPORTED "
                        "EEEEEEEEEEEEEEEE user\" importada\n")
      << QString();
  // A 17-hex identifier is not cut to its first 16 characters.
  QTest::newRow("imported_17_hex_not_truncated")
      << QStringLiteral("[GNUPG:] IMPORTED DEADBEEFCAFE0123F user\n")
      << QString();

  // IMPORT_OK followed only by IMPORT_RES (no IMPORTED line) still works.
  QTest::newRow("import_ok_then_import_res_only")
      << QStringLiteral(
             "[GNUPG:] IMPORT_OK 1 AABBCCDDEEFF00112233445566778899AABBCCDD\n"
             "[GNUPG:] IMPORT_RES 1 0 0 1 0 0 0 0 0 0 0 0 0 0 0 0\n")
      << QStringLiteral("AABBCCDDEEFF00112233445566778899AABBCCDD");
}

void tst_importkeydialog::parseGpgImportOutput() {
  QFETCH(QString, output);
  QFETCH(QString, expected);
  QCOMPARE(ImportKeyDialog::parseGpgImportOutput(output), expected);
}

void tst_importkeydialog::parseGpgImportOutputPrefersStatusOverHumanLine() {
  // Both lines present; status line is locale-independent so it wins.
  const QString output = QStringLiteral(
      "gpg: key 1111111111111111: imported\n"
      "[GNUPG:] IMPORT_OK 1 AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\n");
  QCOMPARE(ImportKeyDialog::parseGpgImportOutput(output),
           QStringLiteral("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"));
}

void tst_importkeydialog::parseGpgImportOutputPrefersImportOkOverImported() {
  // IMPORT_OK provides a fingerprint, IMPORTED provides a key id; prefer
  // the more specific fingerprint.
  const QString output = QStringLiteral(
      "[GNUPG:] IMPORTED DEADBEEFCAFE0123 user@example.com\n"
      "[GNUPG:] IMPORT_OK 1 AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\n");
  QCOMPARE(ImportKeyDialog::parseGpgImportOutput(output),
           QStringLiteral("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"));
}

void tst_importkeydialog::initialKeyIdEmpty() {
  ImportKeyDialog dialog(QString{});
  QVERIFY(dialog.importedKeyId().isEmpty());
}

void tst_importkeydialog::importButtonStartsDisabled() {
  ImportKeyDialog dialog(QString{});
  auto *button =
      dialog.findChild<QPushButton *>(QStringLiteral("importButton"));
  QVERIFY(button != nullptr);
  QVERIFY(!button->isEnabled());
}

// ---------------------------------------------------------------------------
// Additional tests
// ---------------------------------------------------------------------------

void tst_importkeydialog::parseGpgImportOutputMixedCaseFingerprint() {
  // The IMPORT_OK regex uses [0-9A-Fa-f] so mixed case must be captured
  // exactly as-is (the caller is responsible for normalisation).
  const QString output = QStringLiteral(
      "[GNUPG:] IMPORT_OK 1 aAbBcCdDeEfF00112233445566778899aAbBcCdD\n");
  QCOMPARE(ImportKeyDialog::parseGpgImportOutput(output),
           QStringLiteral("aAbBcCdDeEfF00112233445566778899aAbBcCdD"));
}

void tst_importkeydialog::parseGpgImportOutputMultiDigitReasonCode() {
  // Reason codes are bitmasks; they can be multi-digit (e.g., 17 = new key +
  // signatures). The \d+ in the regex must accept more than one digit.
  const QString output = QStringLiteral(
      "[GNUPG:] IMPORT_OK 17 CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC\n");
  QCOMPARE(ImportKeyDialog::parseGpgImportOutput(output),
           QStringLiteral("CCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCCC"));
}

void tst_importkeydialog::parseGpgImportOutputImportedNoEmail() {
  // IMPORTED lines do not always carry a user-id after the key id.
  const QString output = QStringLiteral("[GNUPG:] IMPORTED DEADBEEFCAFE0123\n");
  QCOMPARE(ImportKeyDialog::parseGpgImportOutput(output),
           QStringLiteral("DEADBEEFCAFE0123"));
}

void tst_importkeydialog::parseGpgImportOutputNoTrailingNewline() {
  // Output from some gpg builds may lack a trailing newline; the split
  // must still find the one line present.
  const QString output = QStringLiteral(
      "[GNUPG:] IMPORT_OK 1 EEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEE");
  QCOMPARE(ImportKeyDialog::parseGpgImportOutput(output),
           QStringLiteral("EEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEEE"));
}

void tst_importkeydialog::
    parseGpgImportOutputFallbackRequires16Or40Chars_data() {
  QTest::addColumn<QString>("output");
  QTest::addColumn<QString>("expected");

  // Exactly 16 hex chars: matches
  QTest::newRow("16_chars")
      << QStringLiteral("gpg: key DEADBEEFCAFE0123: imported\n")
      << QStringLiteral("DEADBEEFCAFE0123");

  // Exactly 40 hex chars: matches
  QTest::newRow("40_chars")
      << QStringLiteral(
             "gpg: key AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA: imported\n")
      << QStringLiteral("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");

  // 8 hex chars: does NOT match (too short)
  QTest::newRow("8_chars_no_match")
      << QStringLiteral("gpg: key DEADBEEF: imported\n") << QString();

  // 32 hex chars: does NOT match (not 16 or 40)
  QTest::newRow("32_chars_no_match")
      << QStringLiteral("gpg: key DEADBEEFCAFE0123DEADBEEFCAFE0123: imported\n")
      << QString();
}

void tst_importkeydialog::parseGpgImportOutputFallbackRequires16Or40Chars() {
  QFETCH(QString, output);
  QFETCH(QString, expected);
  QCOMPARE(ImportKeyDialog::parseGpgImportOutput(output), expected);
}

void tst_importkeydialog::parseGpgImportOutputLowercaseOnlyFingerprint() {
  // Fingerprints are sometimes reported fully lowercase by gpg builds.
  const QString output = QStringLiteral(
      "[GNUPG:] IMPORT_OK 1 aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n");
  QCOMPARE(ImportKeyDialog::parseGpgImportOutput(output),
           QStringLiteral("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"));
}

void tst_importkeydialog::parseGpgImportOutputWhitespaceOnly() {
  // A string of only whitespace / blank lines must return empty.
  QVERIFY(ImportKeyDialog::parseGpgImportOutput(QStringLiteral("   \n\n  \t\n"))
              .isEmpty());
}

void tst_importkeydialog::parseGpgImportOutputImportResWithoutImportOk() {
  // IMPORT_RES without a preceding IMPORT_OK/IMPORTED should return empty
  // rather than attempting to extract anything from the summary line.
  const QString output =
      QStringLiteral("[GNUPG:] IMPORT_RES 0 0 0 0 1 0 0 0 0 0 0 0 0 0 0 0\n");
  QVERIFY(ImportKeyDialog::parseGpgImportOutput(output).isEmpty());
}

void tst_importkeydialog::importButtonEnabledAfterTextInput() {
  // Simulating on_inputTextEdit_textChanged via the text edit widget.
  ImportKeyDialog dialog(QString{});
  auto *button =
      dialog.findChild<QPushButton *>(QStringLiteral("importButton"));
  auto *edit =
      dialog.findChild<QPlainTextEdit *>(QStringLiteral("inputTextEdit"));
  QVERIFY(button != nullptr);
  QVERIFY(edit != nullptr);

  QVERIFY(!button->isEnabled()); // precondition

  // Setting text on the QPlainTextEdit emits textChanged which triggers
  // on_inputTextEdit_textChanged() and should enable the import button.
  edit->setPlainText(QStringLiteral("-----BEGIN PGP PUBLIC KEY BLOCK-----"));
  QVERIFY(button->isEnabled());
}

void tst_importkeydialog::importButtonDisabledForWhitespaceOnlyInput() {
  // Whitespace-only content trims to empty; the button must stay disabled.
  ImportKeyDialog dialog(QString{});
  auto *button =
      dialog.findChild<QPushButton *>(QStringLiteral("importButton"));
  auto *edit =
      dialog.findChild<QPlainTextEdit *>(QStringLiteral("inputTextEdit"));
  QVERIFY(button != nullptr);
  QVERIFY(edit != nullptr);

  edit->setPlainText(QStringLiteral("   \n\t\n   "));
  QVERIFY(!button->isEnabled());
}

void tst_importkeydialog::pasteButtonSetsTextFromClipboard() {
  // Verify clipboard round-trip capability before proceeding.
  QClipboard *clipboard = QApplication::clipboard();
  const QString originalClipboard = clipboard->text();
  // RAII restore so the user's clipboard is reset on every exit path
  // (early QSKIP, normal completion, or QVERIFY/QCOMPARE failure).
  const auto restoreClipboard = qScopeGuard([clipboard, originalClipboard]() {
    clipboard->setText(originalClipboard);
  });
  const QString probe = QStringLiteral("__qtpass_clipboard_probe__");
  clipboard->setText(probe);
  if (clipboard->text() != probe) {
    QSKIP("Clipboard is not functional on this platform");
  }

  ImportKeyDialog dialog(QString{});
  auto *edit =
      dialog.findChild<QPlainTextEdit *>(QStringLiteral("inputTextEdit"));
  QVERIFY(edit != nullptr);
  auto *pasteButton =
      dialog.findChild<QPushButton *>(QStringLiteral("pasteButton"));
  QVERIFY(pasteButton != nullptr);

  const QString payload =
      QStringLiteral("-----BEGIN PGP PUBLIC KEY BLOCK-----\nABC\n"
                     "-----END PGP PUBLIC KEY BLOCK-----\n");
  clipboard->setText(payload);

  pasteButton->click();

  QCOMPARE(edit->toPlainText(), payload);
}

// ---------------------------------------------------------------------------
// Import and file-button behaviour, driven through fake gpg and the modal
// dialogs the slots open
// ---------------------------------------------------------------------------

auto tst_importkeydialog::writeGpg(const QString &name, const QString &body)
    -> QString {
  const QString gpg = QDir(m_dir.path()).filePath(name);
  QFile script(gpg);
  if (!script.open(QIODevice::WriteOnly | QIODevice::Truncate))
    return {};
  QTextStream out(&script);
  out << "#!/bin/sh\n" << body;
  out.flush();
  script.close();
  if (!script.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner))
    return {};
  return gpg;
}

auto tst_importkeydialog::writeFile(const QString &name,
                                    const QByteArray &bytes) -> QString {
  const QString path = QDir(m_dir.path()).filePath(name);
  QFile file(path);
  if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
    return {};
  if (file.write(bytes) != bytes.size())
    return {};
  file.close();
  return path;
}

auto tst_importkeydialog::driveModals(const std::function<void()> &trigger,
                                      const QString &filePath) -> ModalRun {
  ModalRun run;
  QTimer poker;
  poker.setInterval(20);
  QObject::connect(&poker, &QTimer::timeout, [&]() {
    QWidget *modal = QApplication::activeModalWidget();
    if (modal == nullptr || modal->property("tst_driven").toBool()) {
      return;
    }
    if (auto *fileDialog = qobject_cast<QFileDialog *>(modal)) {
      modal->setProperty("tst_driven", true);
      ++run.fileDialogs;
      if (filePath.isEmpty()) {
        fileDialog->reject();
      } else {
        // selectFile() leaves the name edit alone while it has focus (a
        // user is typing); drop focus first so the selection lands.
        if (QWidget *focused = fileDialog->focusWidget()) {
          focused->clearFocus();
        }
        fileDialog->selectFile(filePath);
        run.selectedFiles = fileDialog->selectedFiles();
        // QFileDialog redeclares accept() protected; the QDialog view of it
        // is public and still dispatches virtually to the QFileDialog logic.
        static_cast<QDialog *>(fileDialog)->accept();
      }
      return;
    }
    if (auto *box = qobject_cast<QMessageBox *>(modal)) {
      modal->setProperty("tst_driven", true);
      ++run.messageBoxes;
      run.messageText = box->text();
      box->accept();
    }
  });
  poker.start();
  // The trigger runs the slot, and thus the nested modal loops,
  // synchronously.
  trigger();
  poker.stop();
  return run;
}

/**
 * @brief Pins the empty-clipboard guard of the paste button: whatever the
 *        user already typed or loaded must survive a paste from an empty
 *        clipboard instead of being wiped.
 */
void tst_importkeydialog::pasteButtonKeepsInputForEmptyClipboard() {
  QClipboard *clipboard = QApplication::clipboard();
  const QString originalClipboard = clipboard->text();
  const auto restoreClipboard = qScopeGuard([clipboard, originalClipboard]() {
    clipboard->setText(originalClipboard);
  });
  clipboard->clear();
  if (!clipboard->text().isEmpty()) {
    QSKIP("Clipboard cannot be cleared on this platform");
  }

  ImportKeyDialog dialog(QString{});
  auto *edit =
      dialog.findChild<QPlainTextEdit *>(QStringLiteral("inputTextEdit"));
  auto *pasteButton =
      dialog.findChild<QPushButton *>(QStringLiteral("pasteButton"));
  QVERIFY2(edit != nullptr, "inputTextEdit widget must exist");
  QVERIFY2(pasteButton != nullptr, "pasteButton widget must exist");
  const QString typed = QStringLiteral("-----BEGIN PGP PUBLIC KEY BLOCK-----");
  edit->setPlainText(typed);

  pasteButton->click();

  QCOMPARE(edit->toPlainText(), typed);
}

/**
 * @brief Pins that the import slot is a no-op on empty input: no gpg is
 *        spawned (the fake would leave a marker file), no message box opens
 *        and the dialog stays open with an empty key id. The button itself
 *        is disabled then, so the slot is invoked directly.
 */
void tst_importkeydialog::importButtonIgnoresEmptyInput() {
#ifdef Q_OS_WIN
  QSKIP("Fake gpg is a shell script");
#endif
  const QString gpg = writeGpg(QStringLiteral("gpg-never"),
                               QStringLiteral("touch \"$0.ran\"\nexit 0\n"));
  QVERIFY2(!gpg.isEmpty(), "could not write fake gpg");
  ImportKeyDialog dialog(gpg);
  auto *edit =
      dialog.findChild<QPlainTextEdit *>(QStringLiteral("inputTextEdit"));
  QVERIFY2(edit != nullptr, "inputTextEdit widget must exist");
  edit->setPlainText(QStringLiteral("  \n\t "));
  QSignalSpy accepted(&dialog, &QDialog::accepted);

  const ModalRun run = driveModals([&]() {
    QVERIFY2(QMetaObject::invokeMethod(&dialog, "on_importButton_clicked",
                                       Qt::DirectConnection),
             "on_importButton_clicked slot must be callable through the "
             "meta-object");
  });

  QCOMPARE(run.messageBoxes, 0);
  QVERIFY2(!QFile::exists(gpg + QStringLiteral(".ran")),
           "gpg must not run for empty input");
  QCOMPARE(accepted.count(), 0);
  QVERIFY2(dialog.importedKeyId().isEmpty(), "no key id without an import");
}

/**
 * @brief An import that does not finish is stopped at its deadline and said
 *        to be stopped: a key crafted with many user IDs kept gpg busy for
 *        minutes, the window frozen with it (scan finding
 *        ANT-2026-3JXO7AX0).
 */
void tst_importkeydialog::anImportThatDoesNotFinishIsStopped() {
#ifdef Q_OS_WIN
  QSKIP("Fake gpg is a shell script");
#endif
  const QString gpg = writeGpg(QStringLiteral("gpg-slow"),
                               QStringLiteral("cat >/dev/null\nsleep 10\n"));
  QVERIFY2(!gpg.isEmpty(), "could not write fake gpg");
  ImportKeyDialog dialog(gpg, nullptr, 300);
  auto *edit =
      dialog.findChild<QPlainTextEdit *>(QStringLiteral("inputTextEdit"));
  QVERIFY(edit != nullptr);
  edit->setPlainText(QStringLiteral("-----BEGIN PGP PUBLIC KEY BLOCK-----"));
  QSignalSpy accepted(&dialog, &QDialog::accepted);
  QElapsedTimer timer;
  timer.start();
  const ModalRun run = driveModals([&]() {
    QVERIFY(QMetaObject::invokeMethod(&dialog, "on_importButton_clicked",
                                      Qt::DirectConnection));
  });
  QVERIFY2(timer.elapsed() < 5000,
           qPrintable(QString::number(timer.elapsed())));
  QCOMPARE(run.messageBoxes, 1);
  QVERIFY2(run.messageText.contains(QStringLiteral("did not finish")),
           qPrintable(run.messageText));
  QCOMPARE(accepted.count(), 0);
}

/**
 * @brief Pins the happy path: the armored text is fed to gpg on stdin with
 *        --import and --status-fd 1, the fingerprint from IMPORT_OK is
 *        stored, the success box names it and warns about verifying the
 *        owner, and the dialog accepts itself.
 */
void tst_importkeydialog::importSuccessAcceptsWithKeyIdAndFeedsInputToGpg() {
#ifdef Q_OS_WIN
  QSKIP("Fake gpg is a shell script");
#endif
  const QString fingerprint =
      QStringLiteral("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA");
  const QString gpg = writeGpg(
      QStringLiteral("gpg-ok"),
      kListsOneKey +
          QStringLiteral(
              "cat > \"$0.stdin\"\nprintf '%s\\n' \"$*\" > \"$0.args\"\n"
              "printf '[GNUPG:] IMPORTED DEADBEEFCAFE0123 "
              "user@example.com\\n'\n"
              "printf '[GNUPG:] IMPORT_OK 1 %1\\n'\nexit 0\n")
              .arg(fingerprint));
  QVERIFY2(!gpg.isEmpty(), "could not write fake gpg");
  ImportKeyDialog dialog(gpg);
  auto *edit =
      dialog.findChild<QPlainTextEdit *>(QStringLiteral("inputTextEdit"));
  auto *importButton =
      dialog.findChild<QPushButton *>(QStringLiteral("importButton"));
  QVERIFY2(edit != nullptr, "inputTextEdit widget must exist");
  QVERIFY2(importButton != nullptr, "importButton widget must exist");
  const QString armored =
      QStringLiteral("-----BEGIN PGP PUBLIC KEY BLOCK-----\nABC\n"
                     "-----END PGP PUBLIC KEY BLOCK-----");
  edit->setPlainText(armored + QStringLiteral("\n\n"));
  QVERIFY2(importButton->isEnabled(), "armored input must enable Import");
  QSignalSpy accepted(&dialog, &QDialog::accepted);

  const ModalRun run = driveModals([&]() { importButton->click(); });

  QCOMPARE(run.messageBoxes, 1);
  QVERIFY2(run.messageText.contains(fingerprint),
           qPrintable(QStringLiteral("success box must name the key: %1")
                          .arg(run.messageText)));
  QVERIFY2(run.messageText.contains(QStringLiteral("fingerprint")),
           "success box must tell the user to check the fingerprint");
  QCOMPARE(dialog.importedKeyId(), fingerprint);
  QCOMPARE(accepted.count(), 1);
  QCOMPARE(dialog.result(), static_cast<int>(QDialog::Accepted));

  QFile stdinFile(gpg + QStringLiteral(".stdin"));
  QVERIFY2(stdinFile.open(QIODevice::ReadOnly), "gpg must have read stdin");
  // The slot trims the input before handing it to gpg: the surrounding
  // blank lines typed above must not reach stdin.
  QCOMPARE(QString::fromUtf8(stdinFile.readAll()), armored);
  QFile argsFile(gpg + QStringLiteral(".args"));
  QVERIFY2(argsFile.open(QIODevice::ReadOnly), "gpg must have been invoked");
  const QString args = QString::fromUtf8(argsFile.readAll());
  QVERIFY2(args.contains(QStringLiteral("--import")), qPrintable(args));
  QVERIFY2(args.contains(QStringLiteral("--status-fd 1")), qPrintable(args));
  // As the dry run: gpg.conf options such as allow-non-selfsigned-uid would
  // let the import take a key the listing skipped.
  QVERIFY2(args.contains(QStringLiteral("--no-options")), qPrintable(args));
  QVERIFY2(args.contains(QStringLiteral("--batch")), qPrintable(args));
}

/**
 * @brief Pins the failure path: a non-zero gpg exit shows gpg's own stderr
 *        in a warning box, stores no key id and keeps the dialog open so the
 *        user can fix the input.
 */
void tst_importkeydialog::importFailureShowsStderrAndStaysOpen() {
#ifdef Q_OS_WIN
  QSKIP("Fake gpg is a shell script");
#endif
  const QString gpg = writeGpg(
      QStringLiteral("gpg-fail"),
      QStringLiteral("echo 'gpg: no valid OpenPGP data found.' >&2\n"
                     "echo 'gpg: public key \"Name <a@b>\"' >&2\nexit 2\n"));
  QVERIFY2(!gpg.isEmpty(), "could not write fake gpg");
  ImportKeyDialog dialog(gpg);
  auto *edit =
      dialog.findChild<QPlainTextEdit *>(QStringLiteral("inputTextEdit"));
  auto *importButton =
      dialog.findChild<QPushButton *>(QStringLiteral("importButton"));
  QVERIFY2(edit != nullptr, "inputTextEdit widget must exist");
  QVERIFY2(importButton != nullptr, "importButton widget must exist");
  edit->setPlainText(QStringLiteral("not a key"));
  QSignalSpy accepted(&dialog, &QDialog::accepted);

  const ModalRun run = driveModals([&]() { importButton->click(); });

  QCOMPARE(run.messageBoxes, 1);
  QVERIFY2(run.messageText.startsWith(QStringLiteral("GPG import failed")),
           qPrintable(run.messageText));
  QVERIFY2(run.messageText.contains(
               QStringLiteral("gpg: no valid OpenPGP data found.")),
           qPrintable(run.messageText));
  // gpg quotes user IDs; shown as written, not as &quot;Name &lt;a@b&gt;.
  QVERIFY2(run.messageText.contains(QStringLiteral("\"Name <a@b>\"")),
           qPrintable(run.messageText));
  QVERIFY2(dialog.importedKeyId().isEmpty(), "failed import stores no id");
  QCOMPARE(accepted.count(), 0);
  QCOMPARE(dialog.result(), static_cast<int>(QDialog::Rejected));
}

/**
 * @brief Pins the parse-failure path: gpg exiting 0 without any recognisable
 *        key line yields a dedicated warning, no key id and no accept, rather
 *        than reporting success for an import we cannot identify.
 */
void tst_importkeydialog::importUnparseableOutputShowsParseErrorAndStaysOpen() {
#ifdef Q_OS_WIN
  QSKIP("Fake gpg is a shell script");
#endif
  const QString gpg = writeGpg(
      QStringLiteral("gpg-noid"),
      kListsOneKey +
          QStringLiteral(
              "echo 'gpg: Total number processed: 0'\n"
              "echo '[GNUPG:] IMPORT_RES 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 "
              "0'\nexit 0\n"));
  QVERIFY2(!gpg.isEmpty(), "could not write fake gpg");
  ImportKeyDialog dialog(gpg);
  auto *edit =
      dialog.findChild<QPlainTextEdit *>(QStringLiteral("inputTextEdit"));
  auto *importButton =
      dialog.findChild<QPushButton *>(QStringLiteral("importButton"));
  QVERIFY2(edit != nullptr, "inputTextEdit widget must exist");
  QVERIFY2(importButton != nullptr, "importButton widget must exist");
  edit->setPlainText(QStringLiteral("-----BEGIN PGP PUBLIC KEY BLOCK-----"));
  QSignalSpy accepted(&dialog, &QDialog::accepted);

  const ModalRun run = driveModals([&]() { importButton->click(); });

  QCOMPARE(run.messageBoxes, 1);
  QCOMPARE(run.messageText,
           QStringLiteral("Could not parse imported key id from GPG output."));
  QVERIFY2(dialog.importedKeyId().isEmpty(), "unparsed import stores no id");
  QCOMPARE(accepted.count(), 0);
}

/**
 * @brief Pins the stderr fallback: when stdout carries no key line (older
 *        gpg without --status-fd honoured, or a wrapper that swallows it) the
 *        human-readable line on stderr still identifies the imported key.
 */
void tst_importkeydialog::importFallsBackToStderrForKeyId() {
#ifdef Q_OS_WIN
  QSKIP("Fake gpg is a shell script");
#endif
  const QString gpg = writeGpg(
      QStringLiteral("gpg-stderr"),
      kListsOneKey +
          QStringLiteral("echo 'gpg: key DEADBEEFCAFE0123: public key \"u\" "
                         "imported' >&2\nexit 0\n"));
  QVERIFY2(!gpg.isEmpty(), "could not write fake gpg");
  ImportKeyDialog dialog(gpg);
  auto *edit =
      dialog.findChild<QPlainTextEdit *>(QStringLiteral("inputTextEdit"));
  auto *importButton =
      dialog.findChild<QPushButton *>(QStringLiteral("importButton"));
  QVERIFY2(edit != nullptr, "inputTextEdit widget must exist");
  QVERIFY2(importButton != nullptr, "importButton widget must exist");
  edit->setPlainText(QStringLiteral("-----BEGIN PGP PUBLIC KEY BLOCK-----"));
  QSignalSpy accepted(&dialog, &QDialog::accepted);

  const ModalRun run = driveModals([&]() { importButton->click(); });

  QCOMPARE(run.messageBoxes, 1);
  QVERIFY2(run.messageText.contains(QStringLiteral("DEADBEEFCAFE0123")),
           qPrintable(run.messageText));
  QCOMPARE(dialog.importedKeyId(), QStringLiteral("DEADBEEFCAFE0123"));
  QCOMPARE(accepted.count(), 1);
}

/**
 * @brief Only primary-key records count: subkeys, user IDs and fingerprints
 *        belong to the key before them, and a CRLF listing (gpg on Windows)
 *        counts the same.
 */
void tst_importkeydialog::keysInBlock_data() {
  QTest::addColumn<QString>("listing");
  QTest::addColumn<int>("publicKeys");
  QTest::addColumn<int>("secretKeys");

  const QString pub = QStringLiteral(
      "pub:-:255:22:D28866D166E386B7:1795454642:::-:::scSC:::::ed25519:::0:\n"
      "fpr:::::::::D96CB9F0B48FBE9CBD7C8DD2D28866D166E386B7:\n"
      "uid:-::::1795454642::CE9C::Bob <bob@example.org>::::::::::0:\n"
      "sub:-:255:18:1111111111111111:1795454642::::::e:::::cv25519::\n"
      "fpr:::::::::AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA:\n");
  const QString sec = QStringLiteral(
      "sec:-:255:22:D28866D166E386B7:1795454642:::-:::scSC:::#::ed25519:::0:\n"
      "fpr:::::::::D96CB9F0B48FBE9CBD7C8DD2D28866D166E386B7:\n"
      "ssb:-:255:18:1111111111111111:1795454642::::::e:::::cv25519::\n");
  QTest::newRow("one public key") << pub << 1 << 0;
  QTest::newRow("two public keys") << pub + pub << 2 << 0;
  QTest::newRow("a private key") << sec << 0 << 1;
  QTest::newRow("public and private") << pub + sec << 1 << 1;
  QString crlf = pub;
  crlf.replace(QStringLiteral("\n"), QStringLiteral("\r\n"));
  QTest::newRow("CRLF") << crlf + crlf << 2 << 0;
  QTest::newRow("nothing") << QString() << 0 << 0;
}

void tst_importkeydialog::keysInBlock() {
  QFETCH(QString, listing);
  QFETCH(int, publicKeys);
  QFETCH(int, secretKeys);
  const ImportKeyDialog::BlockKeys keys = ImportKeyDialog::keysInBlock(listing);
  QCOMPARE(keys.publicKeys, publicKeys);
  QCOMPARE(keys.secretKeys, secretKeys);
}

/**
 * @brief A block that is not exactly one public key is refused before gpg
 *        imports anything: gpg would take every key in it, a private one
 *        too, and the success box names only one (scan finding
 *        ANT-2026-5UOLGWA7).
 */
void tst_importkeydialog::importRefusesABlockThatIsNotOnePublicKey_data() {
  QTest::addColumn<QString>("listing");
  QTest::addColumn<QString>("says");

  const QString bob = QStringLiteral(
      "pub:-:255:22:D28866D166E386B7:1795454642:::-:::scSC:::::ed25519:::0:\n"
      "fpr:::::::::D96CB9F0B48FBE9CBD7C8DD2D28866D166E386B7:\n");
  const QString mallory = QStringLiteral(
      "pub:-:255:22:217EDF3BEBABB9D5:1795454642:::-:::scSC:::::ed25519:::0:\n"
      "fpr:::::::::8256A4DC0C565438E30EB7E2217EDF3BEBABB9D5:\n");
  const QString secret = QStringLiteral(
      "sec:-:255:22:217EDF3BEBABB9D5:1795454642:::-:::scSC:::#::ed25519:::0:\n"
      "fpr:::::::::8256A4DC0C565438E30EB7E2217EDF3BEBABB9D5:\n");
  QTest::newRow("two keys") << bob + mallory << QStringLiteral("2 keys");
  QTest::newRow("a private key") << secret << QStringLiteral("private key");
  QTest::newRow("a key and a private key")
      << bob + secret << QStringLiteral("private key");
  QTest::newRow("no key") << QString() << QStringLiteral("no key");
}

void tst_importkeydialog::importRefusesABlockThatIsNotOnePublicKey() {
#ifdef Q_OS_WIN
  QSKIP("Fake gpg is a shell script");
#endif
  QFETCH(QString, listing);
  QFETCH(QString, says);
  const QString name = QStringLiteral("gpg-block-%1")
                           .arg(QString::fromLatin1(QTest::currentDataTag())
                                    .replace(QLatin1Char(' '), u'-'));
  const QString gpg = writeGpg(
      name, QStringLiteral("case \"$*\" in *show-only*) cat >/dev/null\n"
                           "  printf '%1'\n  exit 0 ;;\nesac\n"
                           "touch \"$0.imported\"\n"
                           "printf '[GNUPG:] IMPORT_OK 1 "
                           "D96CB9F0B48FBE9CBD7C8DD2D28866D166E386B7\\n'\n")
                .arg(QString(listing).replace(QStringLiteral("\n"),
                                              QStringLiteral("\\n"))));
  QVERIFY2(!gpg.isEmpty(), "could not write fake gpg");
  ImportKeyDialog dialog(gpg);
  auto *edit =
      dialog.findChild<QPlainTextEdit *>(QStringLiteral("inputTextEdit"));
  QVERIFY(edit != nullptr);
  edit->setPlainText(QStringLiteral("-----BEGIN PGP PUBLIC KEY BLOCK-----"));
  QSignalSpy accepted(&dialog, &QDialog::accepted);

  const ModalRun run = driveModals([&]() {
    QVERIFY(QMetaObject::invokeMethod(&dialog, "on_importButton_clicked",
                                      Qt::DirectConnection));
  });

  QCOMPARE(run.messageBoxes, 1);
  QVERIFY2(run.messageText.contains(says), qPrintable(run.messageText));
  QVERIFY2(!QFile::exists(gpg + QStringLiteral(".imported")),
           "gpg must not import a refused block");
  QVERIFY2(dialog.importedKeyId().isEmpty(), "a refused block stores no id");
  QCOMPARE(accepted.count(), 0);
}

/**
 * @brief The dry run reads no gpg.conf: a `list-filter select=...` there
 *        hides a key from the show-only listing but not from the import, so
 *        a two-key block passed for one key. The stand-in gpg lists only the
 *        first key unless --no-options is given, as gpg 2.5 does with such a
 *        filter.
 */
void tst_importkeydialog::theDryRunIgnoresAListFilterInGpgConf() {
#ifdef Q_OS_WIN
  QSKIP("Fake gpg is a shell script");
#endif
  const QString gpg = writeGpg(
      QStringLiteral("gpg-list-filter"),
      QStringLiteral(
          "case \"$*\" in *show-only*) cat >/dev/null\n"
          "  echo "
          "'pub:-:255:22:D28866D166E386B7:1795454642:::-:::scSC::::::::0:'\n"
          "  case \"$*\" in *--no-options*)\n"
          "    echo "
          "'pub:-:255:22:217EDF3BEBABB9D5:1795454642:::-:::scSC::::::::0:'"
          " ;;\n  esac\n  exit 0 ;;\nesac\n"
          "touch \"$0.imported\"\n"
          "printf '[GNUPG:] IMPORT_OK 1 "
          "D96CB9F0B48FBE9CBD7C8DD2D28866D166E386B7\\n'\n"));
  QVERIFY2(!gpg.isEmpty(), "could not write fake gpg");
  ImportKeyDialog dialog(gpg);
  auto *edit =
      dialog.findChild<QPlainTextEdit *>(QStringLiteral("inputTextEdit"));
  QVERIFY(edit != nullptr);
  edit->setPlainText(QStringLiteral("-----BEGIN PGP PUBLIC KEY BLOCK-----"));
  QSignalSpy accepted(&dialog, &QDialog::accepted);

  const ModalRun run = driveModals([&]() {
    QVERIFY(QMetaObject::invokeMethod(&dialog, "on_importButton_clicked",
                                      Qt::DirectConnection));
  });

  QCOMPARE(run.messageBoxes, 1);
  QVERIFY2(run.messageText.contains(QStringLiteral("2 keys")),
           qPrintable(run.messageText));
  QVERIFY2(!QFile::exists(gpg + QStringLiteral(".imported")),
           "gpg must not import a block the filter thinned out");
  QCOMPARE(accepted.count(), 0);
}

/**
 * @brief Pins that cancelling the file picker is harmless: the input keeps
 *        what the user already had and no message box appears.
 */
void tst_importkeydialog::fileButtonCancelLeavesInputUntouched() {
  ImportKeyDialog dialog(QString{});
  auto *edit =
      dialog.findChild<QPlainTextEdit *>(QStringLiteral("inputTextEdit"));
  auto *fileButton =
      dialog.findChild<QPushButton *>(QStringLiteral("fileButton"));
  QVERIFY2(edit != nullptr, "inputTextEdit widget must exist");
  QVERIFY2(fileButton != nullptr, "fileButton widget must exist");
  const QString typed = QStringLiteral("keep me");
  edit->setPlainText(typed);

  const ModalRun run = driveModals([&]() { fileButton->click(); });

  QCOMPARE(run.fileDialogs, 1);
  QCOMPARE(run.messageBoxes, 0);
  QCOMPARE(edit->toPlainText(), typed);
}

/**
 * @brief Pins the file happy path: picking an ASCII-armored .asc loads its
 *        exact contents into the input, which in turn enables Import.
 */
void tst_importkeydialog::fileButtonLoadsArmoredFileIntoInput() {
  const QByteArray armored =
      QByteArrayLiteral("\n-----BEGIN PGP PUBLIC KEY BLOCK-----\nABC\n"
                        "-----END PGP PUBLIC KEY BLOCK-----\n");
  const QString path = writeFile(QStringLiteral("key.asc"), armored);
  QVERIFY2(!path.isEmpty(), "could not write key file");
  ImportKeyDialog dialog(QString{});
  auto *edit =
      dialog.findChild<QPlainTextEdit *>(QStringLiteral("inputTextEdit"));
  auto *fileButton =
      dialog.findChild<QPushButton *>(QStringLiteral("fileButton"));
  auto *importButton =
      dialog.findChild<QPushButton *>(QStringLiteral("importButton"));
  QVERIFY2(edit != nullptr, "inputTextEdit widget must exist");
  QVERIFY2(fileButton != nullptr, "fileButton widget must exist");
  QVERIFY2(importButton != nullptr, "importButton widget must exist");
  QVERIFY2(!importButton->isEnabled(), "Import starts disabled");

  const ModalRun run = driveModals([&]() { fileButton->click(); }, path);

  QCOMPARE(run.fileDialogs, 1);
  QCOMPARE(run.selectedFiles, QStringList{path});
  QCOMPARE(run.messageBoxes, 0);
  QCOMPARE(edit->toPlainText(), QString::fromUtf8(armored));
  QVERIFY2(importButton->isEnabled(), "loaded key must enable Import");
}

/**
 * @brief Pins the armor check: a binary keyring is refused with a warning
 *        that names the (HTML-escaped) path and points at --armor, and the
 *        input stays empty so bytes are never mangled through UTF-8.
 */
void tst_importkeydialog::fileButtonRejectsNonArmoredFile() {
  const QByteArray binary = QByteArrayLiteral("\x99\x01\x0d\x04\x00\xff<b>");
  // An ampersand: HTML-special, yet legal in a file name everywhere (a
  // "<" or ">" is not on Windows).
  const QString path = writeFile(QStringLiteral("key&b.gpg"), binary);
  QVERIFY2(!path.isEmpty(), "could not write key file");
  ImportKeyDialog dialog(QString{});
  auto *edit =
      dialog.findChild<QPlainTextEdit *>(QStringLiteral("inputTextEdit"));
  auto *fileButton =
      dialog.findChild<QPushButton *>(QStringLiteral("fileButton"));
  QVERIFY2(edit != nullptr, "inputTextEdit widget must exist");
  QVERIFY2(fileButton != nullptr, "fileButton widget must exist");

  const ModalRun run = driveModals([&]() { fileButton->click(); }, path);

  QCOMPARE(run.fileDialogs, 1);
  QCOMPARE(run.selectedFiles, QStringList{path});
  QCOMPARE(run.messageBoxes, 1);
  QVERIFY2(run.messageText.contains(path.toHtmlEscaped()),
           qPrintable(run.messageText));
  QVERIFY2(!run.messageText.contains(QStringLiteral("key&b.gpg")),
           "raw path must not reach the rich-text body");
  QVERIFY2(run.messageText.contains(QStringLiteral("--armor --export")),
           qPrintable(run.messageText));
  QVERIFY2(edit->toPlainText().isEmpty(), "binary content must not be shown");
}

/**
 * @brief Pins the open-failure warning: an unreadable file yields a
 *        "Could not open file" box naming the path and leaves the input
 *        untouched.
 */
void tst_importkeydialog::fileButtonWarnsWhenFileCannotBeOpened() {
#ifdef Q_OS_WIN
  QSKIP("Permission bits are POSIX");
#endif
  const QString path = writeFile(QStringLiteral("locked.asc"),
                                 QByteArrayLiteral("-----BEGIN PGP"));
  QVERIFY2(!path.isEmpty(), "could not write key file");
  QVERIFY2(QFile::setPermissions(path, QFile::Permissions()),
           "could not strip the file permissions");
  const auto restore = qScopeGuard([path]() {
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner);
  });
  {
    QFile probe(path);
    if (probe.open(QIODevice::ReadOnly)) {
      QSKIP("File stays readable (running as root?)");
    }
  }
  ImportKeyDialog dialog(QString{});
  auto *edit =
      dialog.findChild<QPlainTextEdit *>(QStringLiteral("inputTextEdit"));
  auto *fileButton =
      dialog.findChild<QPushButton *>(QStringLiteral("fileButton"));
  QVERIFY2(edit != nullptr, "inputTextEdit widget must exist");
  QVERIFY2(fileButton != nullptr, "fileButton widget must exist");
  const QString typed = QStringLiteral("keep me");
  edit->setPlainText(typed);

  const ModalRun run = driveModals([&]() { fileButton->click(); }, path);

  QCOMPARE(run.fileDialogs, 1);
  QCOMPARE(run.selectedFiles, QStringList{path});
  QCOMPARE(run.messageBoxes, 1);
  QVERIFY2(run.messageText.startsWith(QStringLiteral("Could not open file")),
           qPrintable(run.messageText));
  QVERIFY2(run.messageText.contains(path), qPrintable(run.messageText));
  QCOMPARE(edit->toPlainText(), typed);
}

/**
 * @brief A FIFO picked (or swapped in for the picked file) is not opened
 *        and waited on: the dialog says it cannot open it, at once.
 */
void tst_importkeydialog::fileButtonDoesNotWaitOnAFifo() {
#ifdef Q_OS_WIN
  QSKIP("FIFOs are POSIX");
#else
  const QString path = m_dir.filePath(QStringLiteral("fifo-key.asc"));
  QCOMPARE(::mkfifo(QFile::encodeName(path).constData(), 0600), 0);
  ImportKeyDialog dialog(QString{});
  auto *fileButton =
      dialog.findChild<QPushButton *>(QStringLiteral("fileButton"));
  QVERIFY(fileButton != nullptr);
  QElapsedTimer elapsed;
  elapsed.start();
  const ModalRun run = driveModals([&]() { fileButton->click(); }, path);
  QVERIFY2(elapsed.elapsed() < 5000, "the dialog waited on the FIFO");
  QCOMPARE(run.messageBoxes, 1);
  QVERIFY2(run.messageText.startsWith(QStringLiteral("Could not open file")),
           qPrintable(run.messageText));
#endif
}

/**
 * @brief A key file or clipboard of one long line, or of line breaks only,
 *        never reaches the input field: wrapping the one took Qt minutes and
 *        the other gigabytes, before gpg saw anything. Armor at its usual
 *        64 characters a line still loads. Scan ANT-2026-8KAWLSYI.
 */
void tst_importkeydialog::onlyArmorShapedTextReachesTheEditor() {
  const QString line(ImportKeyDialog::kMaxKeyLine, QLatin1Char('A'));
  QVERIFY(ImportKeyDialog::fitsTheEditor(QString()));
  QVERIFY(ImportKeyDialog::fitsTheEditor(line + QStringLiteral("\r\n") + line));
  QVERIFY(!ImportKeyDialog::fitsTheEditor(line + QLatin1Char('A')));
  QVERIFY(!ImportKeyDialog::fitsTheEditor(QStringLiteral("x\n") + line +
                                          QLatin1Char('A')));
  QVERIFY(ImportKeyDialog::fitsTheEditor(
      QString(ImportKeyDialog::kMaxKeyLines - 1, QLatin1Char('\n'))));
  QVERIFY(!ImportKeyDialog::fitsTheEditor(
      QString(ImportKeyDialog::kMaxKeyLines, QLatin1Char('\n'))));
  // A CR alone and the Unicode separators start a block too; CRLF is one.
  QVERIFY(!ImportKeyDialog::fitsTheEditor(
      QString(ImportKeyDialog::kMaxKeyLines, QLatin1Char('\r'))));
  QVERIFY(ImportKeyDialog::fitsTheEditor(
      QString(ImportKeyDialog::kMaxKeyLines - 1, QLatin1Char('\r')) +
      QLatin1Char('\n')));
  QString crlf;
  for (qsizetype i = 0; i < ImportKeyDialog::kMaxKeyLines - 1; ++i) {
    crlf += QStringLiteral("\r\n");
  }
  QVERIFY(ImportKeyDialog::fitsTheEditor(crlf));
  for (const QChar c :
       {QChar(0x2028), QChar(0x2029), QChar(0xFDD0), QChar(0xFDD1)}) {
    QString grouped;
    for (int i = 0; i < 300; ++i) {
      grouped += QString(1000, c) + QLatin1Char('\n');
    }
    QVERIFY2(!ImportKeyDialog::fitsTheEditor(grouped),
             qPrintable(QString::number(c.unicode(), 16)));
  }

  const QByteArray header("-----BEGIN PGP PUBLIC KEY BLOCK-----\n");
  const QByteArray footer("\n-----END PGP PUBLIC KEY BLOCK-----\n");
  const QList<QPair<QString, QByteArray>> refused = {
      {QStringLiteral("long.asc"),
       header + QByteArray(2 * 1024 * 1024, 'A') + footer},
      {QStringLiteral("breaks.asc"),
       header + QByteArray(2 * 1024 * 1024, '\n') + footer}};
  for (const auto &[name, bytes] : refused) {
    const QString path = writeFile(name, bytes);
    QVERIFY2(!path.isEmpty(), "could not write key file");
    ImportKeyDialog dialog(QString{});
    auto *edit =
        dialog.findChild<QPlainTextEdit *>(QStringLiteral("inputTextEdit"));
    auto *fileButton =
        dialog.findChild<QPushButton *>(QStringLiteral("fileButton"));
    QVERIFY(edit != nullptr && fileButton != nullptr);
    QElapsedTimer clock;
    clock.start();
    const ModalRun run = driveModals([&]() { fileButton->click(); }, path);
    QCOMPARE(run.messageBoxes, 1);
    QVERIFY2(run.messageText.contains(QStringLiteral("not laid out like")),
             qPrintable(run.messageText));
    QVERIFY2(run.messageText.contains(path), qPrintable(run.messageText));
    QVERIFY2(edit->toPlainText().isEmpty(), qPrintable(name));
    QVERIFY2(clock.elapsed() < 10000,
             qPrintable(QString::number(clock.elapsed())));
  }

  // A key of many armor lines loads.
  QByteArray armor = header;
  for (int i = 0; i < 20000; ++i) {
    armor += QByteArray(64, 'B') + '\n';
  }
  armor += footer;
  const QString keyPath = writeFile(QStringLiteral("big.asc"), armor);
  ImportKeyDialog dialog(QString{});
  auto *edit =
      dialog.findChild<QPlainTextEdit *>(QStringLiteral("inputTextEdit"));
  auto *fileButton =
      dialog.findChild<QPushButton *>(QStringLiteral("fileButton"));
  auto *pasteButton =
      dialog.findChild<QPushButton *>(QStringLiteral("pasteButton"));
  QVERIFY(edit != nullptr && fileButton != nullptr && pasteButton != nullptr);
  const ModalRun loaded = driveModals([&]() { fileButton->click(); }, keyPath);
  QCOMPARE(loaded.messageBoxes, 0);
  QCOMPARE(edit->toPlainText(), QString::fromUtf8(armor));

  // The clipboard the same way: refused, and the input kept.
  QClipboard *clipboard = QApplication::clipboard();
  const QString originalClipboard = clipboard->text();
  const auto restoreClipboard = qScopeGuard([clipboard, originalClipboard]() {
    clipboard->setText(originalClipboard);
  });
  const QString flood = QString::fromUtf8(header) + line + line;
  clipboard->setText(flood);
  if (clipboard->text() != flood) {
    QSKIP("Clipboard is not functional on this platform");
  }
  const ModalRun pasted = driveModals([&]() { pasteButton->click(); });
  QCOMPARE(pasted.messageBoxes, 1);
  QVERIFY2(pasted.messageText.startsWith(QStringLiteral("The clipboard")),
           qPrintable(pasted.messageText));
  QCOMPARE(edit->toPlainText(), QString::fromUtf8(armor));
}

namespace {
/**
 * @brief A new public key with one certification by an unknown key whose
 *        hashed "revocable" subpacket (type 7) lacks its content byte,
 *        armored. gpg imports such a block with exit 2 and keeps the
 *        signature.
 * @param gpg The gpg to make the key with, in a scratch home of its own.
 * @return The armored block; empty when gpg failed.
 */
auto keyWithABrokenCertification(const QString &gpg) -> QString {
  QTemporaryDir home;
  if (!home.isValid()) {
    return {};
  }
  const auto run = [&gpg, &home](const QStringList &args, QByteArray *out) {
    QProcess p;
    p.start(gpg, QStringList{QStringLiteral("--homedir"), home.path(),
                             QStringLiteral("--batch")} +
                     args);
    if (!p.waitForFinished(60000) || p.exitCode() != 0) {
      return false;
    }
    if (out != nullptr) {
      *out = p.readAllStandardOutput();
    }
    return true;
  };
  QByteArray key;
  const bool made =
      run({QStringLiteral("--pinentry-mode"), QStringLiteral("loopback"),
           QStringLiteral("--passphrase="), QStringLiteral("--quick-gen-key"),
           QStringLiteral("Victim <victim@example.invalid>"),
           QStringLiteral("ed25519"), QStringLiteral("default"),
           QStringLiteral("never")},
          nullptr) &&
      run({QStringLiteral("--export")}, &key);
  {
    QProcess kill;
    kill.start(QStringLiteral("gpgconf"),
               {QStringLiteral("--homedir"), home.path(),
                QStringLiteral("--kill"), QStringLiteral("all")});
    kill.waitForFinished(5000);
  }
  if (!made || key.isEmpty()) {
    return {};
  }
  // A v4 certification (0x10) by EdDSA over SHA-256: hashed subpackets
  // "revocable" with no content byte and a creation time, unhashed an
  // issuer ID nobody holds, then two dummy MPIs.
  QByteArray sig;
  sig.append(char(4)).append(char(0x10)).append(char(22)).append(char(8));
  const QByteArray hashed = QByteArray::fromHex("0107"
                                                "05026553f100");
  const QByteArray unhashed = QByteArray::fromHex("09101122334455667788");
  sig.append(char(0)).append(char(hashed.size())).append(hashed);
  sig.append(char(0)).append(char(unhashed.size())).append(unhashed);
  sig.append(QByteArray::fromHex("1234"));
  for (int i = 0; i < 2; ++i) {
    sig.append(QByteArray::fromHex("0100")).append(QByteArray(32, '\x01'));
  }
  // Insert it after the user ID packet (tag 13). gpg writes old-format
  // packet headers for most packets and new-format ones for some.
  QByteArray out;
  int pos = 0;
  bool placed = false;
  while (pos < key.size()) {
    const int start = pos;
    const auto header = static_cast<unsigned char>(key.at(pos++));
    if ((header & 0x80) == 0) {
      return {};
    }
    const auto byteAt = [&key](int at) {
      return static_cast<unsigned char>(key.at(at));
    };
    int tag = 0;
    int length = 0;
    if ((header & 0x40) != 0) {
      tag = header & 0x3f;
      const auto first = byteAt(pos);
      if (first < 192) {
        length = first;
        pos += 1;
      } else if (first < 224) {
        length = ((first - 192) << 8) + byteAt(pos + 1) + 192;
        pos += 2;
      } else {
        return {};
      }
    } else {
      tag = (header >> 2) & 0x0f;
      switch (header & 0x03) {
      case 0:
        length = byteAt(pos);
        pos += 1;
        break;
      case 1:
        length = (byteAt(pos) << 8) | byteAt(pos + 1);
        pos += 2;
        break;
      default:
        return {};
      }
    }
    pos += length;
    out.append(key.mid(start, pos - start));
    if (tag == 13 && !placed) {
      out.append(char(0xc2)).append(char(sig.size())).append(sig);
      placed = true;
    }
  }
  if (!placed) {
    return {};
  }
  // The armor: base64 in lines of 64, and the CRC-24 checksum.
  quint32 crc = 0xB704CE;
  for (const char c : std::as_const(out)) {
    crc ^= static_cast<quint32>(static_cast<unsigned char>(c)) << 16;
    for (int i = 0; i < 8; ++i) {
      crc <<= 1;
      if ((crc & 0x1000000) != 0) {
        crc ^= 0x1864CFB;
      }
    }
  }
  crc &= 0xFFFFFF;
  QByteArray crcBytes;
  crcBytes.append(char(crc >> 16))
      .append(char((crc >> 8) & 0xff))
      .append(char(crc & 0xff));
  const QString body = QString::fromLatin1(out.toBase64());
  QString armored = QStringLiteral("-----BEGIN PGP PUBLIC KEY BLOCK-----\n\n");
  for (int i = 0; i < body.size(); i += 64) {
    armored += body.mid(i, 64) + QLatin1Char('\n');
  }
  armored += QLatin1Char('=') + QString::fromLatin1(crcBytes.toBase64()) +
             QStringLiteral("\n-----END PGP PUBLIC KEY BLOCK-----\n");
  return armored;
}
} // namespace

/**
 * @brief A key block with a certification gpg cannot parse (a "revocable"
 *        subpacket without its content byte) is refused before anything
 *        reaches the keyring: gpg --import merges such a signature, exits 2,
 *        and every later gpg run that reads the key then exits 2 as well,
 *        so no entry could be shown or saved. With real gpg, in an empty
 *        GnuPG home (scan finding ANT-2026-T7LG2V4L).
 */
void tst_importkeydialog::aKeyGpgCannotImportCleanlyLeavesTheKeyringAlone() {
#ifdef Q_OS_WIN
  QSKIP("drives a real gpg with a scratch GnuPG home");
#endif
  const QString gpg = QStandardPaths::findExecutable(QStringLiteral("gpg"));
  if (gpg.isEmpty()) {
    QSKIP("gpg is not installed");
  }
  // The victim's own public key, with one certification by an unknown key
  // whose hashed revocable subpacket is one byte short; built here, as a
  // key block in the source looks like a token to secret scanners.
  const QString block = keyWithABrokenCertification(gpg);
  QVERIFY2(!block.isEmpty(), "gpg could not make the test key");
  QTemporaryDir home;
  QVERIFY(home.isValid());
  const QByteArray was = qgetenv("GNUPGHOME");
  const bool had = qEnvironmentVariableIsSet("GNUPGHOME");
  qputenv("GNUPGHOME", home.path().toLocal8Bit());
  // gpg's own words, untranslated, to tell its refusal from a timeout.
  const QByteArray wasLang = qgetenv("LC_ALL");
  const bool hadLang = qEnvironmentVariableIsSet("LC_ALL");
  qputenv("LC_ALL", "C");
  const auto restoreLang = qScopeGuard([&wasLang, hadLang] {
    if (hadLang) {
      qputenv("LC_ALL", wasLang);
    } else {
      qunsetenv("LC_ALL");
    }
  });
  const auto restore = qScopeGuard([&was, had, &home] {
    QProcess kill;
    kill.start(QStringLiteral("gpgconf"),
               {QStringLiteral("--homedir"), home.path(),
                QStringLiteral("--kill"), QStringLiteral("all")});
    kill.waitForFinished(5000);
    if (had) {
      qputenv("GNUPGHOME", was);
    } else {
      qunsetenv("GNUPGHOME");
    }
  });

  ImportKeyDialog dialog(gpg);
  auto *edit =
      dialog.findChild<QPlainTextEdit *>(QStringLiteral("inputTextEdit"));
  QVERIFY(edit != nullptr);
  edit->setPlainText(block);
  const ModalRun run = driveModals([&]() {
    QVERIFY(QMetaObject::invokeMethod(&dialog, "on_importButton_clicked",
                                      Qt::DirectConnection));
  });
  QCOMPARE(run.messageBoxes, 1);
  // gpg refused the packet itself, not a timeout or another error.
  QVERIFY2(
      run.messageText.contains(QStringLiteral("subpacket of type 7 too short")),
      qPrintable(run.messageText));
  QVERIFY(dialog.importedKeyId().isEmpty());

  // The keyring still reads: nothing of the block reached it.
  QProcess list;
  list.start(gpg, {QStringLiteral("--batch"), QStringLiteral("--with-colons"),
                   QStringLiteral("--list-keys")});
  QVERIFY(list.waitForFinished(30000));
  QCOMPARE(list.exitCode(), 0);
  QVERIFY2(!QString::fromUtf8(list.readAllStandardOutput())
                .contains(QStringLiteral("pub:")),
           "no key was imported");
}

QTEST_MAIN(tst_importkeydialog)
#include "tst_importkeydialog.moc"
