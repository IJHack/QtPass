// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @brief Tests for PasswordDialog's handling of the asynchronous Show().
 *
 * For an existing entry, Show() is asynchronous: the decrypted content only
 * lands after the event loop runs again, so right after construction the
 * fields are empty. These tests pin the behaviour that fixes that window:
 * the editor and Ok button stay locked until setPass() runs, and a decrypt
 * error keeps the dialog open with the reason shown instead of closing it.
 */

#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QTimer>
#include <QToolButton>
#include <QtTest>

#include "../../../src/pass.h"
#include "../../../src/passworddialog.h"
#include "../../../src/qtpasssettings.h"
#include "../../../src/secretlineedit.h"
#include "../testsettings.h"

namespace {

/**
 * @brief Minimal Pass stub with no-op operations.
 *
 * Show() never touches the executor, so finishedShow/processErrorExit are
 * only emitted when the test calls deliverShow()/deliverError() – making the
 * asynchronous decrypt deterministic to test.
 */
class FakePass : public Pass {
public:
  FakePass() { init(QtPassSettings::load()); }

  void GitInit() override {}
  void GitPull() override {}
  void GitPull_b() override {}
  void GitPush() override {}
  void Show(QString) override {}
  void OtpGenerate(QString) override {}
  void Insert(QString file, QString value, bool) override {
    inserted = file;
    insertedContent = value;
    // The backends refuse before starting anything through critical(),
    // and report a started insert asynchronously.
    if (!refuseWith.isEmpty()) {
      emit critical(QStringLiteral("Can not edit"), refuseWith);
      return;
    }
    if (holdResult) {
      return;
    }
    if (!failWith.isEmpty()) {
      QTimer::singleShot(0, this, [this, why = failWith] {
        emit insertFailed(why, failWritten);
      });
      return;
    }
    emit finishedInsert(QString(), QString());
  }
  QString inserted;
  /// The content the last Insert() was called with.
  QString insertedContent;
  /// Refuse the next Insert() synchronously with this reason.
  QString refuseWith;
  /// Fail the next Insert() asynchronously with this reason.
  QString failWith;
  /// Whether that failure says the entry was written (a git step failed).
  bool failWritten = false;
  /// Report nothing yet, as while gpg is still running.
  bool holdResult = false;
  void Remove(QString, bool) override {}
  void Move(const QString, const QString, const bool) override {}
  void Copy(const QString, const QString, const bool) override {}
  void Init(QString, const QList<UserInfo> &) override {}
  void Grep(QString, bool) override {}

  /// What readersAnEditWouldAdd() answers, one per call; the last repeats.
  QList<QStringList> gains;
  /// How often it was asked.
  int gainCalls = 0;
  auto readersAnEditWouldAdd(const QString &) -> QStringList override {
    ++gainCalls;
    if (gains.isEmpty()) {
      return {};
    }
    return gains.size() > 1 ? gains.takeFirst() : gains.first();
  }

  void deliverShow(const QString &out) { emit finishedShow(out); }
  void deliverError(int exitCode, const QString &err) {
    emit processErrorExit(exitCode, err);
  }
};

auto okButton(QDialog &d) -> QPushButton * {
  auto *box = d.findChild<QDialogButtonBox *>(QStringLiteral("buttonBox"));
  return box == nullptr ? nullptr : box->button(QDialogButtonBox::Ok);
}

} // namespace

class tst_passworddialog : public QObject {
  Q_OBJECT

private Q_SLOTS:
  void initTestCase() { isolateTestSettings(); }

  void existingEntryLocksEditorUntilContentLoads();
  void failedInsertKeepsWhatWasTyped();
  void refusedInsertKeepsWhatWasTyped();
  void savingCancelAsksBeforeClosing();
  void savingIgnoresATemplateSwitch();
  void enterAfterAFailedSaveTriesAgain();
  void newEntryWrittenBeforeAFailedGitStepCloses();
  void contentLoadUnlocksEditorAndOk();
  void aLineLongerThanQLineEditsDefaultIsKeptWhole();
  void aLineTooLongForTheFieldsIsNotLoaded();
  void decryptErrorKeepsDialogOpenWithReason();
  void lateErrorAfterContentLoadIsIgnored();
  void newEntryStartsEditable();
  void okKeepsNoBreakSpacesInUntouchedNotes();
  void untouchedNotesAreSavedAsTheyWere();
  void okWritesUntouchedFieldLinesVerbatim();
  void okWritesAnUntouchedOtpUriVerbatim();
  void pastedLineBreaksStayOutOfTheEntry();
  void editThatAddsReadersAsksFirst();
};

void tst_passworddialog::existingEntryLocksEditorUntilContentLoads() {
  FakePass pass;
  const AppSettings s = QtPassSettings::load();
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);

  QVERIFY2(okButton(d) != nullptr, "the dialog must have an Ok button");
  QVERIFY2(!okButton(d)->isEnabled(),
           "Ok must be disabled until the decrypted content has loaded");
  auto *pw = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  QVERIFY2(pw != nullptr, "the dialog must have the password line edit");
  QVERIFY2(!pw->isEnabled(),
           "the editor must be locked until the content has loaded");
  auto *generate =
      d.findChild<QToolButton *>(QStringLiteral("createPasswordButton"));
  QVERIFY2(generate != nullptr, "the dialog must have the generate button");
  QVERIFY2(!generate->isEnabled(),
           "the generate button must be locked while loading");
  auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));
  QVERIFY2(status != nullptr, "the dialog must have a status label");
  QVERIFY2(!status->text().isEmpty(),
           "the status label must indicate the entry is being decrypted");
}

void tst_passworddialog::contentLoadUnlocksEditorAndOk() {
  FakePass pass;
  const AppSettings s = QtPassSettings::load();
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  QVERIFY2(!okButton(d)->isEnabled(), "Ok must start disabled");

  pass.deliverShow(QStringLiteral("secret\nurl: example.com\n"));

  QVERIFY2(okButton(d)->isEnabled(),
           "Ok must be re-enabled once the content has loaded");
  auto *pw = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  QVERIFY2(pw != nullptr, "the dialog must have the password line edit");
  QVERIFY2(pw->isEnabled(), "the editor must be unlocked after the load");
  QCOMPARE(pw->text(), QStringLiteral("secret"));
  auto *generate =
      d.findChild<QToolButton *>(QStringLiteral("createPasswordButton"));
  QVERIFY2(generate->isEnabled(),
           "the generate button must be re-enabled after the load");
  auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));
  QVERIFY2(status->text().isEmpty(),
           "the status label must be cleared once the content has loaded");
}

/**
 * @brief Scan ANT-2026-0OJ00WWX, the rest of it: a line longer than the
 *        fields hold (1 MiB of characters) was loaded cut, and OK saved the
 *        cut value over the entry. Such an entry is not loaded: the editor
 *        and OK stay locked and the dialog says why. A long line in the
 *        notes counts too, and a later long answer takes an earlier load
 *        back.
 */
void tst_passworddialog::aLineTooLongForTheFieldsIsNotLoaded() {
  const QString tooLong(SecretLineEdit::kMaxLength + 1, QLatin1Char('a'));
  const QString fits(SecretLineEdit::kMaxLength, QLatin1Char('a'));
  const AppSettings s = QtPassSettings::load();
  {
    FakePass pass;
    PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
    pass.deliverShow(tooLong + QStringLiteral("\nurl: example.com\n"));
    QVERIFY2(!okButton(d)->isEnabled(), "Ok must stay locked");
    auto *pw = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
    QVERIFY(pw != nullptr);
    QVERIFY2(!pw->isEnabled(), "the editor must stay locked");
    QVERIFY2(pw->text().isEmpty(), "nothing of the entry must be loaded");
    auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));
    QVERIFY2(status->text().contains(QStringLiteral("too long to edit")),
             qPrintable(status->text()));
  }
  {
    // In the notes, with a CRLF end: the CR is not counted.
    FakePass pass;
    PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
    pass.deliverShow(QStringLiteral("secret\r\n") + fits +
                     QStringLiteral("\r\n"));
    QVERIFY2(okButton(d)->isEnabled(), "a line of the limit itself loads");
    pass.deliverShow(QStringLiteral("secret\n") + tooLong +
                     QStringLiteral("\n"));
    QVERIFY2(!okButton(d)->isEnabled(),
             "a later answer that is too long takes the load back");
  }
}

/**
 * @brief Scan ANT-2026-0OJ00WWX: QLineEdit keeps 32767 characters by
 *        default and drops the rest without a word, and OK saves what the
 *        fields hold. A password, a template field and another field of
 *        40000 characters each (a key file as one line of base64) load
 *        whole and are saved whole; the display panel's password field
 *        holds one too.
 */
void tst_passworddialog::aLineLongerThanQLineEditsDefaultIsKeptWhole() {
  FakePass pass;
  AppSettings s = QtPassSettings::load();
  s.useTemplate = true;
  s.passTemplate = QStringLiteral("login");
  s.templateAllFields = true;
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  const QString password(40000, QLatin1Char('a'));
  const QString login(40000, QLatin1Char('b'));
  const QString url(40000, QLatin1Char('c'));
  pass.deliverShow(password + QStringLiteral("\nlogin: ") + login +
                   QStringLiteral("\nurl: ") + url + QStringLiteral("\n"));
  for (const QString &name : {QStringLiteral("lineEditPassword"),
                              QStringLiteral("login"), QStringLiteral("url")}) {
    auto *line = d.findChild<QLineEdit *>(name);
    QVERIFY2(line != nullptr, qPrintable(name));
    QVERIFY2(line->text().size() == 40000, qPrintable(name));
    QCOMPARE(line->maxLength(), SecretLineEdit::kMaxLength);
  }
  const QString saved = d.getPassword();
  QVERIFY(saved.startsWith(password + QLatin1Char('\n')));
  QVERIFY(saved.contains(QStringLiteral("login: ") + login + u'\n'));
  QVERIFY(saved.contains(QStringLiteral("url: ") + url + u'\n'));

  SecretLineEdit shown;
  shown.setText(url);
  QCOMPARE(shown.text().size(), url.size());
}

void tst_passworddialog::decryptErrorKeepsDialogOpenWithReason() {
  FakePass pass;
  const AppSettings s = QtPassSettings::load();
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  d.show();
  QVERIFY2(d.isVisible(), "the dialog must be shown before the error");

  QSignalSpy rejectedSpy(&d, &QDialog::rejected);
  pass.deliverError(1, QStringLiteral("gpg: decryption failed"));

  QVERIFY2(d.isVisible(),
           "a decrypt error must keep the dialog open, not close it");
  QVERIFY2(rejectedSpy.isEmpty(), "a decrypt error must not reject the dialog");
  QVERIFY2(!okButton(d)->isEnabled(),
           "Ok must stay disabled after a decrypt error");
  auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));
  QVERIFY2(status != nullptr, "the dialog must have a status label");
  QCOMPARE(status->text(), QStringLiteral("gpg: decryption failed"));
}

void tst_passworddialog::lateErrorAfterContentLoadIsIgnored() {
  FakePass pass;
  const AppSettings s = QtPassSettings::load();
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  pass.deliverShow(QStringLiteral("secret\n"));

  pass.deliverError(1, QStringLiteral("unrelated late error"));

  auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));
  QVERIFY2(status->text().isEmpty(),
           "an error after the content loaded belongs to another operation "
           "and must not touch the dialog");
}

void tst_passworddialog::newEntryStartsEditable() {
  FakePass pass;
  const AppSettings s = QtPassSettings::load();
  PasswordDialog d(&pass, s, QStringLiteral("newentry.gpg"), true);

  QVERIFY2(okButton(d)->isEnabled(),
           "a new entry has nothing to fetch, so Ok must be usable");
  auto *pw = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  QVERIFY2(pw->isEnabled(), "a new entry must be editable immediately");
}

/**
 * @brief #1944: when encrypting fails (a missing recipient key, say) the
 *        dialog stays open with what was typed and says why; OK then tries
 *        again. It used to close before gpg ran, and the entry was lost.
 */
void tst_passworddialog::failedInsertKeepsWhatWasTyped() {
  FakePass pass;
  pass.failWith = QStringLiteral("gpg: alice@example.org: No public key");
  PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("mail"), true);
  auto *password = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));
  QVERIFY(password != nullptr && status != nullptr);
  password->setText(QStringLiteral("s3cret"));
  QSignalSpy accepted(&d, &QDialog::accepted);

  okButton(d)->click();
  QTRY_VERIFY2(status->text().contains(QStringLiteral("No public key")),
               qPrintable("the reason must be shown: " + status->text()));
  QVERIFY2(accepted.isEmpty(), "a failed save must not close the dialog");
  QCOMPARE(password->text(), QStringLiteral("s3cret"));
  QVERIFY(password->isEnabled() && okButton(d)->isEnabled());

  pass.failWith.clear();
  okButton(d)->click();
  QCOMPARE(accepted.size(), 1);
  QCOMPARE(pass.inserted, QStringLiteral("mail"));
}

/**
 * @brief A refusal before anything starts (an unusable .gpg-id) keeps the
 *        dialog open the same way.
 */
void tst_passworddialog::refusedInsertKeepsWhatWasTyped() {
  FakePass pass;
  pass.refuseWith = QStringLiteral("Could not read encryption key to use");
  PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("mail"), true);
  auto *password = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  password->setText(QStringLiteral("s3cret"));
  QSignalSpy accepted(&d, &QDialog::accepted);

  okButton(d)->click();
  QVERIFY2(accepted.isEmpty(), "a refused save must not close the dialog");
  QVERIFY(d.findChild<QLabel *>(QStringLiteral("statusLabel"))
              ->text()
              .contains(QStringLiteral("encryption key")));
  QCOMPARE(password->text(), QStringLiteral("s3cret"));
  QVERIFY(okButton(d)->isEnabled());
}

namespace {
/// Answer the next modal question box with @p button once it is up.
void answerNextQuestion(QMessageBox::StandardButton button, int tries = 50) {
  QTimer::singleShot(10, [button, tries] {
    auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
    if (box == nullptr) {
      if (tries > 0) {
        answerNextQuestion(button, tries - 1);
      }
      return;
    }
    box->button(button)->click();
  });
}
} // namespace

/**
 * @brief A save that never reports (an unanswered PIN prompt, a queue held
 *        up by a hanging pull) must not trap the user: Cancel stays on while
 *        saving, and Cancel, Esc or closing ask first. No keeps waiting; Yes
 *        closes, and a result arriving later no longer touches the dialog.
 */
void tst_passworddialog::savingCancelAsksBeforeClosing() {
  FakePass pass;
  pass.holdResult = true;
  PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("mail"), true);
  d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"))
      ->setText(QStringLiteral("s3cret"));
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  QSignalSpy rejected(&d, &QDialog::rejected);
  QSignalSpy accepted(&d, &QDialog::accepted);
  auto *box = d.findChild<QDialogButtonBox *>(QStringLiteral("buttonBox"));

  okButton(d)->click();
  QVERIFY2(box->button(QDialogButtonBox::Cancel)->isEnabled(),
           "Cancel is the way out of a save that never reports");
  answerNextQuestion(QMessageBox::No);
  d.reject();
  QVERIFY2(rejected.isEmpty() && d.isVisible(), "No keeps waiting");
  answerNextQuestion(QMessageBox::No);
  QTest::keyClick(&d, Qt::Key_Escape);
  QVERIFY2(rejected.isEmpty() && d.isVisible(), "Esc asks the same");

  answerNextQuestion(QMessageBox::Yes);
  box->button(QDialogButtonBox::Cancel)->click();
  QCOMPARE(rejected.size(), 1);
  emit pass.finishedInsert(QString(), QString());
  emit pass.insertFailed(QStringLiteral("late"), false);
  QVERIFY2(accepted.isEmpty(), "a late result does not reopen or accept");
}

/**
 * @brief After a save started with a click on OK fails, Enter tries again.
 *        Locking the dialog moved the focus onto Cancel, the only widget left
 *        enabled, and made it the default: the next Enter closed the dialog
 *        and dropped what was typed (scan ANT-2026-FJJBL9H5).
 */
void tst_passworddialog::enterAfterAFailedSaveTriesAgain() {
  FakePass pass;
  pass.holdResult = true;
  PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("mail"), true);
  auto *password = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  password->setText(QStringLiteral("s3cret"));
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  d.activateWindow();
  QTRY_VERIFY(d.isActiveWindow());
  QSignalSpy rejected(&d, &QDialog::rejected);
  // Typed into the password, then a click on OK (which takes the focus
  // where buttons do, as on Linux and Windows).
  password->setFocus();

  QPushButton *ok = okButton(d);
  QVERIFY(ok != nullptr);
  QTest::mouseClick(ok, Qt::LeftButton);
  QCOMPARE(pass.inserted, QStringLiteral("mail"));
  emit pass.insertFailed(QStringLiteral("gpg: no public key"), false);
  QVERIFY(ok->isEnabled());
  auto *cancel = d.findChild<QDialogButtonBox *>(QStringLiteral("buttonBox"))
                     ->button(QDialogButtonBox::Cancel);
  QVERIFY(d.focusWidget() != nullptr);
  QVERIFY2(d.focusWidget() != cancel, "the focus is not left on Cancel");

  pass.inserted.clear();
  QTest::keyClick(d.focusWidget(), Qt::Key_Return);
  QVERIFY2(rejected.isEmpty() && d.isVisible(), "Enter did not cancel");
  QCOMPARE(pass.inserted, QStringLiteral("mail"));
  QCOMPARE(password->text(), QStringLiteral("s3cret"));
}

/**
 * @brief Ctrl+T while an insert is pending would rebuild the field rows
 *        under it; the switch is ignored until the result.
 */
void tst_passworddialog::savingIgnoresATemplateSwitch() {
  FakePass pass;
  pass.holdResult = true;
  PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("mail"), true);
  QHash<QString, QStringList> templates;
  templates.insert(QStringLiteral("login"), {QStringLiteral("login")});
  templates.insert(QStringLiteral("card"), {QStringLiteral("number")});
  d.setAvailableTemplates(templates, QStringLiteral("login"));
  auto *login = d.findChild<QLineEdit *>(QStringLiteral("login"));
  QVERIFY(login != nullptr);
  login->setText(QStringLiteral("bob"));

  okButton(d)->click();
  d.cycleTemplate();
  QVERIFY2(d.findChild<QLineEdit *>(QStringLiteral("login")) != nullptr,
           "the typed field must survive a template switch while saving");
  emit pass.insertFailed(QStringLiteral("gpg: no public key"), false);
  QCOMPARE(d.findChild<QLineEdit *>(QStringLiteral("login"))->text(),
           QStringLiteral("bob"));
}

/**
 * @brief When the entry was written and only a later step failed (git add
 *        or commit), the dialog closes: the entry is saved, and the main
 *        window reports the git error.
 */
void tst_passworddialog::newEntryWrittenBeforeAFailedGitStepCloses() {
  FakePass pass;
  pass.failWith = QStringLiteral("fatal: unable to write new index file");
  pass.failWritten = true;
  PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("mail"), true);
  QSignalSpy accepted(&d, &QDialog::accepted);

  okButton(d)->click();
  QTRY_COMPARE(accepted.size(), 1);
}

/**
 * @brief Scan ANT-2026-S22NOKXC, the rest on 1.8 (main: #2551): the editor
 *        cannot hold every character of the notes as it is (a CR, CRLF,
 *        U+2028, U+2029 or U+FDD0 becomes a line break), so an OK without
 *        edits rewrote them. Untouched, the notes are saved as the entry
 *        held them; edited, what the editor holds is saved, as before.
 */
void tst_passworddialog::untouchedNotesAreSavedAsTheyWere() {
  FakePass pass;
  const AppSettings s = QtPassSettings::load();
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  const QString entry = QStringLiteral("secret\n"
                                       "crlf\r\nlone\rcr\nls\u2028ps\u2029"
                                       "nb\u00A0sp\nnc\uFDD0x\n");
  pass.deliverShow(entry);
  QCOMPARE(d.getPassword(), entry);

  auto *notes = d.findChild<QPlainTextEdit *>(QStringLiteral("plainTextEdit"));
  QVERIFY(notes != nullptr);
  notes->moveCursor(QTextCursor::End);
  notes->insertPlainText(QStringLiteral("added"));
  const QString saved = d.getPassword();
  QVERIFY2(saved.endsWith(QStringLiteral("added")) &&
               saved.contains(QStringLiteral("nb\u00A0sp")),
           qPrintable(saved));
  // Undone again: the same text as loaded is untouched once more.
  notes->undo();
  QCOMPARE(d.getPassword(), entry);
}

void tst_passworddialog::okKeepsNoBreakSpacesInUntouchedNotes() {
  // A no-break space (U+00A0) in multiline notes must survive an OK the user
  // did not use to change those lines: toPlainText() would save it as a plain
  // space, silently corrupting a passphrase or recovery code. The lines must
  // also come back separated by "\n", not the paragraph/line separators the
  // document uses internally.
  FakePass pass;
  const AppSettings s = QtPassSettings::load();
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  const QChar nbsp(0x00A0);
  const QString body = QStringLiteral("orange") + nbsp +
                       QStringLiteral("bleu\nsecond") + nbsp +
                       QStringLiteral("line\nthird");
  pass.deliverShow(QStringLiteral("secret\n") + body);

  okButton(d)->click();
  QCOMPARE(pass.insertedContent, QStringLiteral("secret\n") + body + "\n");
  QVERIFY2(pass.insertedContent.contains(nbsp),
           "the no-break spaces must be kept, not turned into plain spaces");
  QVERIFY2(!pass.insertedContent.contains(QChar(QChar::ParagraphSeparator)) &&
               !pass.insertedContent.contains(QChar(QChar::LineSeparator)),
           "the notes' lines must be separated by '\\n', not U+2028/U+2029");
}

void tst_passworddialog::okWritesUntouchedFieldLinesVerbatim() {
  // A field the user did not touch must be written back exactly as it was
  // read. Reserialising every row as "name: value" dropped a field with an
  // empty value, trimmed a value's own spacing, and turned "key:value" into
  // "key: value" — all silent edits to lines the user never opened.
  FakePass pass;
  AppSettings s = QtPassSettings::load();
  s.useTemplate = true;
  s.passTemplate.clear();
  s.templateAllFields = true;
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  const QString body = QStringLiteral(
      "secret\nurl:example.com\nrecovery:\nspaced:   padded   \nlogin: bob\n");
  pass.deliverShow(body);

  QString written = d.getPassword();
  QVERIFY2(written.contains(QStringLiteral("\nurl:example.com\n")),
           qPrintable("a tight colon must not gain a space:\n" + written));
  QVERIFY2(written.contains(QStringLiteral("\nrecovery:\n")),
           qPrintable("an empty-value field must not be dropped:\n" + written));
  QVERIFY2(written.contains(QStringLiteral("\nspaced:   padded   \n")),
           qPrintable("a value's own spacing must survive:\n" + written));
  QVERIFY2(written.contains(QStringLiteral("\nlogin: bob\n")),
           qPrintable("an already-canonical line is unchanged:\n" + written));

  // Editing a field's value reserialises that one row to "name: value"; the
  // others still come back verbatim.
  auto *url = d.findChild<QLineEdit *>(QStringLiteral("url"));
  QVERIFY(url != nullptr);
  url->setText(QStringLiteral("changed.example"));
  written = d.getPassword();
  QVERIFY2(written.contains(QStringLiteral("\nurl: changed.example\n")),
           qPrintable("an edited field is written canonically:\n" + written));
  QVERIFY2(written.contains(QStringLiteral("\nrecovery:\n")),
           qPrintable("an untouched field stays verbatim after an edit:\n" +
                      written));
}

void tst_passworddialog::okWritesAnUntouchedOtpUriVerbatim() {
  // An OK writes an untouched OTP line back as it was read: it was
  // canonicalised on every save, which lowered parameter names (Digits=8)
  // and dropped the text after a "#" (recovery codes, a remark).
  FakePass pass;
  AppSettings s = QtPassSettings::load();
  s.useTemplate = true;
  s.passTemplate = QStringLiteral("OTP");
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  const QString line =
      QStringLiteral("OTP: otpauth://totp/ACME:bob?secret=JBSWY3DPEHPK3PXP&"
                     "Issuer=ACME&Digits=8#7f3a9-1c2d4 8b6e0-5a9f1\n");
  pass.deliverShow(QStringLiteral("secret\n") + line);
  okButton(d)->click();
  QVERIFY2(pass.insertedContent.contains(line),
           qPrintable(pass.insertedContent));
}

void tst_passworddialog::pastedLineBreaksStayOutOfTheEntry() {
  // A QLineEdit keeps the line breaks of a paste, and each field is written
  // as one line. A password pasted as "\nhunter2" (a selection that began at
  // the end of the line above) was saved as an empty first line with the
  // password below it, so Ctrl+C later copied nothing.
  FakePass pass;
  AppSettings s = QtPassSettings::load();
  s.useTemplate = true;
  s.passTemplate.clear();
  s.templateAllFields = true;
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  pass.deliverShow(QStringLiteral("old\nlogin: alice\n"));
  auto *password = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  auto *login = d.findChild<QLineEdit *>(QStringLiteral("login"));
  QVERIFY(password != nullptr && login != nullptr);

  password->clear();
  password->insert(QStringLiteral("\nhunter2"));
  login->clear();
  login->insert(QStringLiteral("bob\r\nadmin\r\n"));

  const QString written = d.getPassword();
  QVERIFY2(written.startsWith(QStringLiteral("hunter2\n")),
           qPrintable(written));
  QVERIFY2(written.contains(QStringLiteral("\nlogin: bobadmin\n")),
           qPrintable(written));
}

/**
 * @brief Saving over an entry whose folder's list would now include someone
 *        who cannot read it asks first: Cancel saves nothing, a list that
 *        changed while the question was open is asked about again, and Save
 *        saves (scan finding ANT-2026-VO6BE4T0).
 */
void tst_passworddialog::editThatAddsReadersAsksFirst() {
  FakePass pass;
  PasswordDialog d(&pass, QtPassSettings::load(),
                   QStringLiteral("admins.gpg/root-pw"), false);
  pass.deliverShow(QStringLiteral("secret\n"));
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  QStringList asked;
  bool allPlain = true;
  QMessageBox::StandardButton answer = QMessageBox::Cancel;
  QTimer poker;
  poker.setInterval(20);
  QObject::connect(&poker, &QTimer::timeout, [&asked, &answer, &allPlain]() {
    auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
    if (box == nullptr || box->property("tst_driven").toBool()) {
      return;
    }
    box->setProperty("tst_driven", true);
    asked << box->text();
    // The names are user IDs the key holder chose: never read as markup.
    allPlain = allPlain && box->textFormat() == Qt::PlainText;
    box->button(answer)->click();
  });
  poker.start();

  pass.gains = {{QStringLiteral("Mallory (1111111111111111)")}};
  okButton(d)->click();
  QCOMPARE(asked.size(), 1);
  QVERIFY2(asked.first().contains(QStringLiteral("Mallory")),
           qPrintable(asked.first()));
  QVERIFY2(pass.inserted.isEmpty(), "Cancel saves nothing");
  QVERIFY(d.isVisible());

  // The list changes while the question is open: asked again.
  answer = QMessageBox::Save;
  pass.gains = {{QStringLiteral("Mallory (1111111111111111)")},
                {QStringLiteral("Trudy (2222222222222222)")}};
  asked.clear();
  okButton(d)->click();
  QCOMPARE(asked.size(), 2);
  QVERIFY(asked.last().contains(QStringLiteral("Trudy")));
  QCOMPARE(pass.inserted, QStringLiteral("admins.gpg/root-pw"));
  QVERIFY2(allPlain, "the question is plain text");
}

QTEST_MAIN(tst_passworddialog)
#include "tst_passworddialog.moc"
