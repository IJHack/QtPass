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

#include <QAction>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFormLayout>
#include <QImageReader>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QtTest>

#include <functional>

#include "../../../src/fieldlabel.h"
#include "../../../src/filecontent.h"
#include "../../../src/pass.h"
#include "../../../src/passworddialog.h"
#include "../../../src/qtpasssettings.h"
#include "../../../src/secretlineedit.h"
#include "../../../src/util.h"
#include "../testpass.h"
#include "../testsettings.h"

namespace {

/**
 * @brief Minimal Pass stub with no-op operations.
 *
 * Show() never touches the executor, so finishedShow/processErrorExit are
 * only emitted when the test calls deliverShow()/deliverError() – making the
 * asynchronous decrypt deterministic to test.
 */
class FakePass : public NullPass {
public:
  FakePass() { init(QtPassSettings::load()); }

  void Show(QString file) override { shown = file; }
  void Insert(QString file, QString content, bool overwrite) override {
    inserted = file;
    insertedContent = content;
    insertedOverwrite = overwrite;
    // The backends refuse before starting anything through critical(),
    // and report a started insert asynchronously.
    if (!refuseWith.isEmpty()) {
      emit critical(QStringLiteral("Cannot add"), refuseWith);
      return;
    }
    if (holdResult) {
      return;
    }
    if (!failWith.isEmpty()) {
      QTimer::singleShot(0, this, [this, why = failWith] {
        if (beforeFailing) {
          beforeFailing();
        }
        emit insertFailed(why, failWritten);
      });
      return;
    }
    emit finishedInsert(QString(), QString());
  }
  /// Refuse the next Insert() synchronously with this reason.
  QString refuseWith;
  /// Fail the next Insert() asynchronously with this reason.
  QString failWith;
  /// Run just before the asynchronous failure.
  std::function<void()> beforeFailing;
  /// Whether that failure says the entry was written (a git step failed).
  bool failWritten = false;
  /// Report nothing yet, as while gpg is still running.
  bool holdResult = false;
  QString inserted;
  QString insertedContent;
  bool insertedOverwrite = false;

  /// What readersAnEditWouldAdd() answers, one per call; the last one
  /// stays once the list is used up.
  QList<QStringList> wouldAdd;
  /// Whether those answers say the entry was never saved from this device.
  bool wouldAddNotSavedHere = false;
  int wouldAddAsked = 0;
  auto readersAnEditWouldAdd(const QString &) -> EditReaders override {
    ++wouldAddAsked;
    if (wouldAdd.isEmpty()) {
      return {};
    }
    return {wouldAdd.size() > 1 ? wouldAdd.takeFirst() : wouldAdd.first(),
            wouldAddNotSavedHere};
  }

  /// What readersANewEntryWouldGet() answers, one per call; the last one
  /// stays once the list is used up.
  QList<QStringList> newGets;
  int newGetsAsked = 0;
  auto readersANewEntryWouldGet(const QString &) -> QStringList override {
    ++newGetsAsked;
    if (newGets.isEmpty()) {
      return {};
    }
    return newGets.size() > 1 ? newGets.takeFirst() : newGets.first();
  }

  /// Count one insert as already queued and not yet reported, standing in for
  /// an earlier dialog's save that a hanging queue let close while pending.
  void pretendInsertAhead() { queueInsert(); }

  /// Answer the last Show() with @p out, or another entry's decrypt when
  /// @p file is given.
  void deliverShow(const QString &out, const QString &file = QString(),
                   bool lossless = true) {
    emit finishedShow(out, file.isEmpty() ? shown : file, lossless);
  }
  QString shown;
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
  void contentLoadUnlocksEditorAndOk();
  void entryThatWouldNotSaveUnchangedIsNotLoaded();
  void entryWithAReplacementCharacterStaysEditable();
  void anotherEntrysDecryptIsIgnored();
  void laterDecryptKeepsWhatWasTyped();
  void decryptErrorKeepsDialogOpenWithReason();
  void lateErrorAfterContentLoadIsIgnored();
  void newEntryStartsEditable();
  void nameRowOnlyForANewEntryWithALocation();
  void newEntryNameIsValidatedAsTyped();
  void newEntryNameRefusesHiddenAndLinkedPlaces();
  void acceptResolvesTheNameAndCreatesItsFolder();
  void showCheckBoxTogglesPasswordEcho();
  void templateRowHiddenWithoutTemplates();
  void templateBoxListsAndAppliesTemplates();
  void ctrlTCyclesTemplatesAndUpdatesBox();
  void fieldLabelRenamesTheField();
  void anEntryTooLongToEditIsNotLoaded();
  void aLongUnbrokenLineWrapsAnywhereInTheEditor();
  void manyLongFoldersDoNotSizeTheDialog();
  void longFieldAndTemplateNamesAreShownShort();
  void copiesOutOfTheEditorAreReported();
  void savingOverAnEntryAsksWhenItWouldGainReaders();
  void savingANewEntryAsksInAFolderNeverSeenHere();
  void theReadersQuestionShowsAMarkedUpNameAsText();
  void aFieldRenamedAwayFromOtpStillReportsCopies();
  void aCopyOutOfTheNameEditorIsMarkedAndReported();
  void leavingTheNameEditorKeepsThePassword_data();
  void leavingTheNameEditorKeepsThePassword();
  void fieldLabelRefusesADuplicateName();
  void fieldLabelEscapeCancelsAndRemoveDropsTheRow();
  void pastedLineBreaksStayOutOfTheEntry();
  void pasteWithLineBreaksKeepsUndo();
  void pasteIsAnUndoStepOfItsOwn();
  void unicodeLineSeparatorsAreRemoved();
  void untouchedNotesAreSavedAsTheyWere();
  void storedSeparatorsSurviveAnUneditedSave();
  void aLineLongerThanQLineEditsDefaultIsKeptWhole();
  void anEntryWithALineTooLongToHoldIsNotLoaded();
  void ctrlShiftInsertPastesThePrimarySelection();
  void fieldNameDropsLineBreaks();
  void templateFieldsKeepPlainLabels();
  void fieldLabelDoubleClickStartsTheEdit();
  void fieldLabelContextMenuRenamesAndRemoves();
  void fieldLabelEditorTakesTheFormCell();
  void generateButtonFillsThePasswordField();
  void generateButtonIgnoresAnUnknownCharset();
  void okBeforeTheContentLoadedWritesNothing();
  void okWritesTheEntryBackWithATrailingNewline();
  void okKeepsNoBreakSpacesInUntouchedNotes();
  void okWritesUntouchedFieldLinesVerbatim();
  void crlfLineEndStaysOutOfThePasswordField();
  void failedInsertKeepsWhatWasTyped();
  void refusedInsertKeepsWhatWasTyped();
  void savingLocksTheDialogUntilTheResult();
  void anEarlierInsertsResultIsNotTaken();
  void anEarlierInsertsFailureIsNotTaken();
  void aLongSaveErrorIsShortOnTheLabel();
  void newEntryWrittenBeforeAFailedGitStepCloses();
  void existingEntryWrittenBeforeAFailedGitStepCloses();
  void anotherWritersEntryIsNotThisOne();
  void savingCancelAsksBeforeClosing();
  void savingLocksTheTemplate();
  void enterAfterAFailedSaveTriesAgain();
  void cancelClearsTheFields();
  void newEntryNameCannotEndInASlash();
  void acceptRefusesAnInvalidNameAndAnUncreatableFolder();
  void unknownDefaultTemplateFallsBackToTheFirst();
  void reloadAndTemplateChangeKeepEachFieldOnce();
  void typedValuesSurviveATemplateSwitch();
  void emptyStoredFieldSurvivesATemplateSwitch();
  void ctrlTWithOneTemplateKeepsTheRows();
  void typedOtpStaysMarkedAcrossATemplateSwitch();
  void otpFieldFlagsAnInvalidSecret();
  void otpWarningSurvivesAReloadOnlyOnce();
  void otpUriIsNormalisedOnLeavingTheField();
  void otpUntouchedValueIsWrittenBackVerbatim();
  void otpCapitalisedParametersSurviveAnUneditedSave();
  void otpTextAfterAHashSurvivesASave();
  void otpUnknownAlgorithmIsKeptAsTyped();
  void otpOtherUriSchemeIsKeptAsTyped();
  void otpPopulatedFieldWinsOverTheEmptyTemplateOne();
  void renamingTheOtpFieldAwayDropsItsValidation();
  void typingInARenamedAwayOtpFieldLeavesTheCurrentOneAlone();
  void removingTheFocusedOtpFieldRewritesNoOtherField();
  void removingAFieldWhileRenamingItClosesTheEditor();
  void destroyingAShownDialogWithATypedOtpFieldIsSafe();
  void destroyingAShownDialogWithAnOpenRenameEditorIsSafe();
  void reloadingTheEntryForgetsWhatTheUserTyped();
  void theHookedFieldStaysTheOtpFieldWhileTheUserTypes();
};

namespace {
/**
 * @brief Settings with an empty template and "Template all fields" on, so
 *        every `key: value` line of the entry becomes a form row (all-fields
 *        only applies while templating is on, see #1766).
 */
auto allFieldsSettings() -> AppSettings {
  AppSettings s = QtPassSettings::load();
  s.useTemplate = true;
  s.passTemplate.clear();
  s.templateAllFields = true;
  return s;
}

auto fieldLabel(PasswordDialog &d, const QString &name) -> FieldLabel * {
  const auto labels = d.findChildren<FieldLabel *>();
  for (FieldLabel *label : labels) {
    if (label->text() == name) {
      return label;
    }
  }
  return nullptr;
}
} // namespace

/**
 * @brief What is copied out of the password, a template field, another
 * field or the body is put on the clipboard marked and reported through
 * copied(), for autoclear. The entry name is no secret and is not reported.
 */
void tst_passworddialog::copiesOutOfTheEditorAreReported() {
  FakePass pass;
  AppSettings s = allFieldsSettings();
  s.passTemplate = QStringLiteral("login");
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  pass.deliverShow(QStringLiteral("hunter2\nlogin: alice\npin: 1234\nnotes\n"));
  QSignalSpy copied(&d, &PasswordDialog::copied);
  auto *show = d.findChild<QCheckBox *>(QStringLiteral("checkBoxShow"));
  QVERIFY(show != nullptr);
  show->setChecked(true);

  for (const QString &name : {QStringLiteral("lineEditPassword"),
                              QStringLiteral("login"), QStringLiteral("pin")}) {
    auto *line = d.findChild<QLineEdit *>(name);
    QVERIFY2(line != nullptr, qPrintable(name));
    line->selectAll();
    QTest::keySequence(line, QKeySequence::Copy);
  }
  auto *body = d.findChild<QPlainTextEdit *>(QStringLiteral("plainTextEdit"));
  QVERIFY(body != nullptr);
  body->selectAll();
  body->copy();
  QStringList texts;
  for (const QList<QVariant> &call : std::as_const(copied)) {
    texts << call.at(0).toString().trimmed();
  }
  QCOMPARE(texts,
           (QStringList{QStringLiteral("hunter2"), QStringLiteral("alice"),
                        QStringLiteral("1234"), QStringLiteral("notes")}));
}

/**
 * @brief The OTP field loses its OTP hooks when a rename takes the role
 * away, but not its copy reporting: copies out of it still reach copied().
 */
void tst_passworddialog::aFieldRenamedAwayFromOtpStillReportsCopies() {
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  pass.deliverShow(QStringLiteral("secret\notp: JBSWY3DPEHPK3PXP\n"));
  FieldLabel *label = fieldLabel(d, QStringLiteral("otp"));
  QVERIFY(label != nullptr);
  label->startEdit();
  auto *editor = d.findChild<QLineEdit *>(QStringLiteral("fieldNameEditor"));
  QVERIFY(editor != nullptr);
  editor->setText(QStringLiteral("code"));
  QTest::keyClick(editor, Qt::Key_Return);
  QCOMPARE(label->text(), QStringLiteral("code"));

  auto *line = qobject_cast<QLineEdit *>(label->buddy());
  QVERIFY(line != nullptr);
  QSignalSpy copied(&d, &PasswordDialog::copied);
  line->selectAll();
  QTest::keySequence(line, QKeySequence::Copy);
  QCOMPARE(copied.count(), 1);
  QCOMPARE(copied.first().at(0).toString(), QStringLiteral("JBSWY3DPEHPK3PXP"));
}

void tst_passworddialog::leavingTheNameEditorKeepsThePassword_data() {
  QTest::addColumn<int>("key");
  // Tab selects what it lands on, as everywhere; Enter and Esc only close
  // the editor, so the value is not selected for the next key to replace.
  QTest::addColumn<bool>("selected");
  QTest::newRow("Enter") << int(Qt::Key_Return) << false;
  QTest::newRow("Esc") << int(Qt::Key_Escape) << false;
  QTest::newRow("Tab") << int(Qt::Key_Tab) << true;
}

/**
 * @brief Leaving the field name editor with Enter, Esc or Tab puts the focus
 *        on that field's value, not on the password with all of it selected,
 *        where the next keys replaced it (scan ANT-2026-KMM0IZJ2).
 */
void tst_passworddialog::leavingTheNameEditorKeepsThePassword() {
  QFETCH(int, key);
  QFETCH(bool, selected);
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  d.activateWindow();
  QTRY_VERIFY(d.isActiveWindow());
  pass.deliverShow(QStringLiteral("correct-horse\npin: 1234\nlogin: alice\n"));
  FieldLabel *label = fieldLabel(d, QStringLiteral("pin"));
  QVERIFY(label != nullptr);
  // The form shows the new rows on its next pass, as the user sees them.
  QTRY_VERIFY(label->buddy() != nullptr && label->buddy()->isVisible());
  label->startEdit();
  auto *editor = d.findChild<QLineEdit *>(QStringLiteral("fieldNameEditor"));
  QVERIFY(editor != nullptr);
  QTRY_VERIFY(editor->hasFocus());
  editor->setText(QStringLiteral("code"));
  QTest::keyClick(editor, static_cast<Qt::Key>(key));

  QWidget *focus = QApplication::focusWidget();
  QVERIFY(focus != nullptr);
  QCOMPARE(focus, label->buddy());
  auto *value = qobject_cast<QLineEdit *>(focus);
  QVERIFY(value != nullptr);
  QCOMPARE(value->hasSelectedText(), selected);
  QTest::keyClicks(focus, QStringLiteral("9"));
  QCOMPARE(d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"))->text(),
           QStringLiteral("correct-horse"));
}

/**
 * @brief A copy out of the field name editor is marked as a secret and
 *        reaches copied() (and so the autoclear), as a copy out of a field
 *        does: in the "every key: value line" mode the name can be the
 *        sensitive part.
 */
void tst_passworddialog::aCopyOutOfTheNameEditorIsMarkedAndReported() {
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  pass.deliverShow(QStringLiteral("secret\nlogin: alice\n"));
  FieldLabel *label = fieldLabel(d, QStringLiteral("login"));
  QVERIFY(label != nullptr);
  label->startEdit();
  auto *editor = d.findChild<QLineEdit *>(QStringLiteral("fieldNameEditor"));
  QVERIFY(editor != nullptr);
  QSignalSpy copied(&d, &PasswordDialog::copied);
  editor->selectAll();
  QTest::keySequence(editor, QKeySequence::Copy);
  QCOMPARE(copied.count(), 1);
  QCOMPARE(copied.first().at(0).toString(), QStringLiteral("login"));
#if defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
  QVERIFY(QApplication::clipboard()->mimeData()->hasFormat(
      QStringLiteral("x-kde-passwordManagerHint")));
#endif
}

/**
 * @brief An entry of millions of lines (a small compressed one in a shared
 * store can be one) would make an editor block per line. Past
 * FileContent::kMaxDisplayLines it is not loaded at all, the dialog says
 * why, and nothing can be saved over it from here.
 */
void tst_passworddialog::anEntryTooLongToEditIsNotLoaded() {
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  // One line past the limit (the final newline ends a line, it is no line).
  QString entry = QStringLiteral("secret\n");
  for (int i = 1; i <= FileContent::kMaxDisplayLines; ++i) {
    entry += QStringLiteral("l\n");
  }
  pass.deliverShow(entry);
  auto *body = d.findChild<QPlainTextEdit *>(QStringLiteral("plainTextEdit"));
  auto *password = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));
  auto *ok = d.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok);
  QVERIFY(body != nullptr && password != nullptr && status != nullptr);
  QVERIFY(body->toPlainText().isEmpty());
  QVERIFY(password->text().isEmpty());
  QVERIFY2(status->text().contains(QStringLiteral("too many")),
           qPrintable(status->text()));
  QVERIFY2(!ok->isEnabled(), "nothing can be saved over it");
  QVERIFY2(status->text().contains(
               QString::number(FileContent::kMaxDisplayLines + 1)),
           qPrintable(status->text()));

  // Exactly the limit, with the final newline pass writes: loaded.
  FakePass fits;
  PasswordDialog e(&fits, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  e.show();
  QVERIFY(QTest::qWaitForWindowExposed(&e));
  fits.deliverShow(entry.mid(entry.indexOf(QLatin1Char('\n')) + 1));
  QVERIFY(!e.findChild<QPlainTextEdit *>(QStringLiteral("plainTextEdit"))
               ->toPlainText()
               .isEmpty());

  // The editor starts a block at "\r" and U+2029 too: as many of those are
  // refused alike (scan finding ANT-2026-PJR4L456). "\r\n" is one.
  for (const QString &end : {QStringLiteral("\r"), QStringLiteral("\u2029"),
                             QStringLiteral("\uFDD0")}) {
    FakePass other;
    PasswordDialog f(&other, allFieldsSettings(), QStringLiteral("entry.gpg"),
                     false);
    f.show();
    QVERIFY(QTest::qWaitForWindowExposed(&f));
    other.deliverShow(
        QStringLiteral("secret") +
        (end + QStringLiteral("l")).repeated(FileContent::kMaxDisplayLines));
    QVERIFY2(f.findChild<QLabel *>(QStringLiteral("statusLabel"))
                 ->text()
                 .contains(QStringLiteral("too many")),
             qPrintable(end.toUtf8().toHex()));
  }
  FakePass crlf;
  PasswordDialog g(&crlf, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  g.show();
  QVERIFY(QTest::qWaitForWindowExposed(&g));
  crlf.deliverShow(
      QStringLiteral("l\r\n").repeated(FileContent::kMaxDisplayLines));
  QVERIFY2(!g.findChild<QPlainTextEdit *>(QStringLiteral("plainTextEdit"))
                ->toPlainText()
                .isEmpty(),
           "a line ending in \"\\r\\n\" counts once");
}

/**
 * @brief Notes with hundreds of thousands of letters in a row wrap anywhere
 * in the editor: at word boundaries Qt took minutes to lay them out (scan
 * finding ANT-2026-0RRSZ1YR). Notes of words keep word wrap.
 */
void tst_passworddialog::aLongUnbrokenLineWrapsAnywhereInTheEditor() {
  for (const bool longRun : {false, true}) {
    FakePass pass;
    PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                     false);
    pass.deliverShow(QStringLiteral("secret\n") +
                     (longRun ? QString(400000, QLatin1Char('a'))
                              : QStringLiteral("a few words")));
    auto *body = d.findChild<QPlainTextEdit *>(QStringLiteral("plainTextEdit"));
    QVERIFY(body != nullptr);
    QCOMPARE(body->wordWrapMode(),
             longRun ? QTextOption::WrapAnywhere
                     : QTextOption::WrapAtWordBoundaryOrAnywhere);
  }
}

/**
 * @brief Thousands of long folder paths in the folder picker open at once
 * and do not make the dialog as wide as the longest: the combo box shaped
 * every item to size itself, and a co-writer's nested chains froze Add
 * password for half a minute (scan finding ANT-2026-A2HE9KJT).
 */
void tst_passworddialog::manyLongFoldersDoNotSizeTheDialog() {
  FakePass pass;
  QTemporaryDir store;
  QVERIFY(store.isValid());
  PasswordDialog d(&pass, allFieldsSettings(), QString(), true);
  QStringList folders{QString()};
  QString chain;
  for (int i = 0; i < 20000; ++i) {
    chain += (i % 1000 == 0 ? QStringLiteral("c%1").arg(i / 1000)
                            : QStringLiteral("/a"));
    folders << chain;
    if (i % 1000 == 999) {
      chain.clear();
    }
  }
  QElapsedTimer timer;
  timer.start();
  d.setNewEntryLocation(store.path(), folders, QString());
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  const qint64 opened = timer.elapsed();
  QVERIFY2(d.width() < 2000, qPrintable(QString::number(d.width())));
  // The freeze this guards against took half a minute. A loaded macOS
  // runner needed 1552 ms for the fixed code, so the limit leaves room.
  QVERIFY2(opened < 10000, qPrintable(QString::number(opened)));
  auto *box = d.findChild<QComboBox *>(QStringLiteral("folderBox"));
  QVERIFY(box != nullptr);
  QCOMPARE(box->count(), folders.size());
  QCOMPARE(box->sizeAdjustPolicy(),
           QComboBox::AdjustToMinimumContentsLengthWithIcon);
  // A long path is shown cut, whole in its tooltip and in what is picked.
  const int deepest = 1000;
  QVERIFY2(box->itemText(deepest).size() <= 120,
           qPrintable(QString::number(box->itemText(deepest).size())));
  QVERIFY(box->itemText(deepest).contains(QChar(0x2026)));
  QCOMPARE(box->itemData(deepest).toString(), folders.at(deepest));
  QCOMPARE(box->itemData(deepest, Qt::ToolTipRole).toString(),
           Util::plainToolTip(folders.at(deepest) + QLatin1Char('/')));
  QCOMPARE(box->itemText(2), folders.at(2) + QLatin1Char('/'));
  // Chosen, a cut path is named whole on the box, and the status says so.
  d.findChild<QLineEdit *>(QStringLiteral("nameEdit"))
      ->setText(QStringLiteral("entry"));
  box->setCurrentIndex(deepest);
  QCOMPARE(box->toolTip(),
           Util::plainToolTip(folders.at(deepest) + QLatin1Char('/')));
  QVERIFY2(d.findChild<QLabel *>(QStringLiteral("statusLabel"))
               ->text()
               .contains(QStringLiteral("shortened")),
           "the user is told to read the whole path");
  box->setCurrentIndex(2);
  QVERIFY(!d.findChild<QLabel *>(QStringLiteral("statusLabel"))
               ->text()
               .contains(QStringLiteral("shortened")));
  // A cut never splits a surrogate pair, at either end.
  {
    PasswordDialog e(&pass, allFieldsSettings(), QString(), true);
    const QString key = QStringLiteral("\U0001F511");
    const QString path = QString(39, QLatin1Char('h')) + key +
                         QString(200, QLatin1Char('m')) + key +
                         QString(77, QLatin1Char('t'));
    e.setNewEntryLocation(QStringLiteral("/store"), {QString(), path},
                          QString());
    auto *other = e.findChild<QComboBox *>(QStringLiteral("folderBox"));
    QVERIFY(other != nullptr);
    const QString text = other->itemText(1);
    for (qsizetype i = 0; i < text.size(); ++i) {
      if (text.at(i).isHighSurrogate()) {
        QVERIFY(i + 1 < text.size() && text.at(i + 1).isLowSurrogate());
      }
      if (text.at(i).isLowSurrogate()) {
        QVERIFY(i > 0 && text.at(i - 1).isHighSurrogate());
      }
    }
  }
  // The list it drops down measures short rows.
  timer.restart();
  box->showPopup();
  QCoreApplication::processEvents();
  box->hidePopup();
  // The same room as for opening the dialog: this is the check a loaded
  // macOS runner failed, with 1552 and 1621 ms.
  QVERIFY2(timer.elapsed() < 10000,
           qPrintable(QString::number(timer.elapsed())));
}

/**
 * @brief Long names from the entry or the store's .templates are shown
 * short, and kept whole where they are used: a renamed field starts from
 * its whole name, and a template is picked by its whole name (scan finding
 * ANT-2026-MRD4LUFB).
 */
void tst_passworddialog::longFieldAndTemplateNamesAreShownShort() {
  const QString longName =
      QStringLiteral("k") + QString(5000, QLatin1Char('&'));
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  pass.deliverShow(QStringLiteral("secret\n") + longName +
                   QStringLiteral(": bob\n"));
  FieldLabel *label = nullptr;
  for (FieldLabel *candidate : d.findChildren<FieldLabel *>()) {
    if (candidate->name() == longName) {
      label = candidate;
    }
  }
  QVERIFY2(label != nullptr, "the field keeps its whole name");
  QVERIFY(label->text().size() <= Util::kMaxShownName);
  label->startEdit();
  auto *editor = d.findChild<QLineEdit *>(QStringLiteral("fieldNameEditor"));
  QVERIFY(editor != nullptr);
  QCOMPARE(editor->text(), longName);
  QSignalSpy renamed(label, &FieldLabel::renamed);
  editor->setText(QStringLiteral("short"));
  QTest::keyClick(editor, Qt::Key_Return);
  QCOMPARE(renamed.count(), 1);
  QCOMPARE(renamed.first().at(0).toString(), longName);
  QCOMPARE(label->name(), QStringLiteral("short"));
  QCOMPARE(label->text(), QStringLiteral("short"));

  // A template named at length: shown short, picked whole.
  FakePass other;
  PasswordDialog e(&other, allFieldsSettings(), QString(), true);
  const QString longTemplate = QString(65000, QLatin1Char('z'));
  e.setAvailableTemplates({{longTemplate, {QStringLiteral("user")}},
                           {QStringLiteral("wifi"), {QStringLiteral("ssid")}}},
                          longTemplate);
  auto *box = e.findChild<QComboBox *>(QStringLiteral("templateBox"));
  QVERIFY(box != nullptr);
  QCOMPARE(box->currentData().toString(), longTemplate);
  QVERIFY(box->currentText().size() <= Util::kMaxShownName);
  QCOMPARE(box->itemData(box->currentIndex(), Qt::ToolTipRole).toString(),
           Util::plainToolTip(longTemplate));
  // A name with markup is shown as written: as rich text, <img src=...>
  // would make Qt read that file.
  FakePass third;
  PasswordDialog f(&third, allFieldsSettings(), QString(), true);
  const QString markup =
      QStringLiteral("<img src=/dev/zero>") + QString(200, QLatin1Char('x'));
  f.setAvailableTemplates({{markup, {QStringLiteral("user")}}}, markup);
  auto *markupBox = f.findChild<QComboBox *>(QStringLiteral("templateBox"));
  QVERIFY(markupBox != nullptr);
  const QString tip = markupBox->itemData(0, Qt::ToolTipRole).toString();
  QVERIFY2(tip.contains(QStringLiteral("&lt;img")) &&
               !tip.contains(QStringLiteral("<img")),
           qPrintable(tip));
  QCOMPARE(box->sizeAdjustPolicy(),
           QComboBox::AdjustToMinimumContentsLengthWithIcon);
  QVERIFY(e.findChild<QLineEdit *>(QStringLiteral("user")) != nullptr);
  box->setCurrentIndex(box->findData(QStringLiteral("wifi")));
  QVERIFY(e.findChild<QLineEdit *>(QStringLiteral("ssid")) != nullptr);
  QVERIFY(e.findChild<QLineEdit *>(QStringLiteral("user")) == nullptr);
}

/**
 * @brief #132: double-click on a field name (or Rename in its context menu)
 *        edits it in place; Enter renames the field and the entry is written
 *        back under the new key.
 */
void tst_passworddialog::fieldLabelRenamesTheField() {
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  pass.deliverShow(QStringLiteral("secret\nlogin: bob\nurl: example.com\n"));

  FieldLabel *label = fieldLabel(d, QStringLiteral("login"));
  QVERIFY2(label != nullptr, "an all-fields row must get a FieldLabel");
  QVERIFY2(!label->toolTip().isEmpty(), "the label must say it can be renamed");
  label->startEdit();
  auto *editor = d.findChild<QLineEdit *>(QStringLiteral("fieldNameEditor"));
  QVERIFY2(editor != nullptr, "startEdit() must open an editor");
  QCOMPARE(editor->text(), QStringLiteral("login"));
  editor->setText(QStringLiteral(" user:name "));
  QSignalSpy accepted(&d, &QDialog::accepted);
  QTest::keyClick(editor, Qt::Key_Return);

  QCOMPARE(label->text(), QStringLiteral("username"));
  QVERIFY2(accepted.isEmpty() && d.isVisible(),
           "Enter confirms the new name, not the whole dialog");
  QVERIFY(pass.inserted.isEmpty());
  const QString written = d.getPassword();
  QVERIFY2(
      written.contains(QStringLiteral("username: bob\n")),
      qPrintable("the entry must be written under the new key:\n" + written));
  QVERIFY2(!written.contains(QStringLiteral("login:")),
           "the old key must be gone");
  QVERIFY2(written.contains(QStringLiteral("url: example.com\n")),
           "other fields must be untouched");
}

/**
 * @brief Two fields cannot share a key: the rename is refused, the status
 *        label says why, and the field keeps its name.
 */
void tst_passworddialog::fieldLabelRefusesADuplicateName() {
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  pass.deliverShow(QStringLiteral("secret\nlogin: bob\nurl: example.com\n"));

  FieldLabel *label = fieldLabel(d, QStringLiteral("login"));
  QVERIFY(label != nullptr);
  label->startEdit();
  auto *editor = d.findChild<QLineEdit *>(QStringLiteral("fieldNameEditor"));
  QVERIFY(editor != nullptr);
  editor->setText(QStringLiteral("url"));
  QTest::keyClick(editor, Qt::Key_Return);

  QCOMPARE(label->text(), QStringLiteral("login"));
  auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));
  QVERIFY(status != nullptr);
  QVERIFY2(
      status->text().contains(QStringLiteral("url")),
      qPrintable("the status label must name the clash: " + status->text()));
  QVERIFY(d.getPassword().contains(QStringLiteral("login: bob\n")));
}

/**
 * @brief A paste keeps its line breaks out of the one-line fields. A password
 *        pasted as "\nhunter2" (a selection that began at the end of the line
 *        above) was saved as an empty first line with the password below it,
 *        so Ctrl+C later copied nothing.
 */
void tst_passworddialog::pastedLineBreaksStayOutOfTheEntry() {
  FakePass pass;
  AppSettings s = allFieldsSettings();
  s.passTemplate = QStringLiteral("login");
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  pass.deliverShow(QStringLiteral("old\nlogin: alice\n"));
  auto *password = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  auto *login = d.findChild<QLineEdit *>(QStringLiteral("login"));
  QVERIFY(password != nullptr && login != nullptr);

  password->clear();
  QApplication::clipboard()->setText(QStringLiteral("\nhunter2"));
  password->paste();
  QCOMPARE(password->text(), QStringLiteral("hunter2"));

  login->clear();
  login->insert(QStringLiteral("bob\r\nadmin\r\n"));
  QCOMPARE(login->text(), QStringLiteral("bobadmin"));
  QCOMPARE(login->cursorPosition(), 8);
  // A break pasted in the middle keeps the cursor behind what it was behind.
  login->setCursorPosition(3);
  login->insert(QStringLiteral("\n-"));
  QCOMPARE(login->text(), QStringLiteral("bob-admin"));
  QCOMPARE(login->cursorPosition(), 4);

  const QString written = d.getPassword();
  QVERIFY2(written.startsWith(QStringLiteral("hunter2\n")),
           qPrintable(written));
  QVERIFY2(written.contains(QStringLiteral("login: bob-admin\n")),
           qPrintable(written));
}

/**
 * @brief Removing a paste's line breaks keeps Undo. Left to the validator,
 *        the correction resets QLineEdit's undo history, so a paste of
 *        "bob\n" over "alice" could not be undone.
 */
void tst_passworddialog::pasteWithLineBreaksKeepsUndo() {
  FakePass pass;
  AppSettings s = allFieldsSettings();
  s.passTemplate = QStringLiteral("login");
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  pass.deliverShow(QStringLiteral("old\nlogin: alice\n"));
  auto *login = d.findChild<SecretLineEdit *>(QStringLiteral("login"));
  QVERIFY(login != nullptr);
  QCOMPARE(login->text(), QStringLiteral("alice"));
  QApplication::clipboard()->setText(QStringLiteral("bob\n"));

  // Ctrl+V over a selection.
  login->setFocus();
  login->selectAll();
  QTest::keySequence(login, QKeySequence(QKeySequence::Paste));
  QCOMPARE(login->text(), QStringLiteral("bob"));
  login->undo();
  QCOMPARE(login->text(), QStringLiteral("alice"));

  // Paste from the context menu.
  login->selectAll();
  QMenu *menu = login->createSecretContextMenu();
  const auto deleteMenu = qScopeGuard([menu] { delete menu; });
  QAction *paste = nullptr;
  for (QAction *action : menu->actions()) {
    if (action->objectName() == QLatin1String("edit-paste")) {
      paste = action;
    }
  }
  QVERIFY(paste != nullptr);
  paste->trigger();
  QCOMPARE(login->text(), QStringLiteral("bob"));
  login->undo();
  QCOMPARE(login->text(), QStringLiteral("alice"));
}

namespace {
/// The "login" row of a dialog showing "old\nlogin: alice\n".
auto loginRow(PasswordDialog &d, FakePass &pass) -> SecretLineEdit * {
  pass.deliverShow(QStringLiteral("old\nlogin: alice\n"));
  return d.findChild<SecretLineEdit *>(QStringLiteral("login"));
}
} // namespace

/**
 * @brief A paste is an undo step of its own, as QLineEdit::paste() makes it:
 *        Undo after typing, pasting without a selection and typing again
 *        takes back one at a time, with or without line breaks to remove.
 */
void tst_passworddialog::pasteIsAnUndoStepOfItsOwn() {
  for (const QString &clip : {QStringLiteral("bob"), QStringLiteral("bob\n")}) {
    FakePass pass;
    AppSettings s = allFieldsSettings();
    s.passTemplate = QStringLiteral("login");
    PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
    d.show();
    QVERIFY(QTest::qWaitForWindowExposed(&d));
    SecretLineEdit *login = loginRow(d, pass);
    QVERIFY(login != nullptr);
    login->setFocus();
    login->end(false);
    QApplication::clipboard()->setText(clip);

    QTest::keyClick(login, Qt::Key_X);
    QTest::keySequence(login, QKeySequence(QKeySequence::Paste));
    QTest::keyClick(login, Qt::Key_Y);
    QCOMPARE(login->text(), QStringLiteral("alicexboby"));
    login->undo();
    QVERIFY2(login->text() == QStringLiteral("alicexbob"), qPrintable(clip));
    login->undo();
    QVERIFY2(login->text() == QStringLiteral("alicex"), qPrintable(clip));
  }
}

/**
 * @brief Not only CR and LF: NEL and the Unicode line and paragraph
 *        separators are line breaks too, and stay out of a field.
 */
void tst_passworddialog::unicodeLineSeparatorsAreRemoved() {
  FakePass pass;
  AppSettings s = allFieldsSettings();
  s.passTemplate = QStringLiteral("login");
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  SecretLineEdit *login = loginRow(d, pass);
  QVERIFY(login != nullptr);
  login->clear();
  login->insert(QStringLiteral("a\u2028b\u2029c\u0085d"));
  QCOMPARE(login->text(), QStringLiteral("abcd"));
  QApplication::clipboard()->setText(QStringLiteral("\u2028e"));
  login->paste();
  QCOMPARE(login->text(), QStringLiteral("abcde"));
}

/**
 * @brief The line-break filter is for what the user types or pastes, not for
 *        what the entry holds: a password and a field with NEL, U+2028 or
 *        U+2029 inside load as they are, and a save without edits writes
 *        the entry back unchanged.
 */
void tst_passworddialog::storedSeparatorsSurviveAnUneditedSave() {
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  const QString entry =
      QStringLiteral("pa\u2028ss\u0085word\nlogin: a\u2029b\nnotes\n");
  pass.deliverShow(entry);
  auto *password = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  auto *login = d.findChild<QLineEdit *>(QStringLiteral("login"));
  QVERIFY(password != nullptr && login != nullptr);
  QCOMPARE(password->text(), QStringLiteral("pa\u2028ss\u0085word"));
  QCOMPARE(login->text(), QStringLiteral("a\u2029b"));
  QCOMPARE(d.getPassword(), entry);
}

/**
 * @brief Scan ANT-2026-S22NOKXC, the rest: the editor cannot hold every
 *        character of the notes as it is (a CR, CRLF, U+2028, U+2029 or
 *        U+FDD0 becomes a line break), so an OK without edits rewrote them.
 *        Untouched, the notes are saved as the entry held them; edited,
 *        what the editor holds is saved, as before.
 */
void tst_passworddialog::untouchedNotesAreSavedAsTheyWere() {
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  const QString entry = QStringLiteral("secret\nlogin: me\n"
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

/**
 * @brief Scan ANT-2026-0OJ00WWX: QLineEdit keeps 32767 characters by
 *        default and drops the rest without a word. A password or field of
 *        40000 characters (a key file as one line of base64) loads whole, a
 *        save without edits writes it back unchanged, a paste of one into
 *        the password field keeps all of it, and so does a field name
 *        editor (made with its text) given one.
 */
void tst_passworddialog::aLineLongerThanQLineEditsDefaultIsKeptWhole() {
  const QString longPassword(40000, u'a');
  const QString longLogin(40000, u'b');
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  const QString entry = longPassword + QStringLiteral("\nlogin: ") + longLogin +
                        QStringLiteral("\nnotes\n");
  pass.deliverShow(entry);
  auto *password = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  auto *login = d.findChild<QLineEdit *>(QStringLiteral("login"));
  QVERIFY(password != nullptr && login != nullptr);
  QCOMPARE(password->text().size(), longPassword.size());
  QCOMPARE(login->text().size(), longLogin.size());
  QVERIFY2(d.getPassword() == entry, "an unedited save keeps every character");

  password->clear();
  QApplication::clipboard()->setText(longLogin);
  password->paste();
  QCOMPARE(password->text().size(), longLogin.size());

  SecretLineEdit made(QStringLiteral("login"));
  made.setText(longLogin);
  QCOMPARE(made.text().size(), longLogin.size());
}

/**
 * @brief A line longer than SecretLineEdit::kMaxLength would be cut in its
 *        field and the cut value saved, and an unbounded one costs memory
 *        and time on every paint. Such an entry is not loaded, the dialog
 *        says why, and nothing can be saved over it from here, also when
 *        the line is in the notes (a template switch can make it a field).
 *        A line of exactly that length loads whole, also with a CRLF end.
 */
void tst_passworddialog::anEntryWithALineTooLongToHoldIsNotLoaded() {
  const qsizetype limit = SecretLineEdit::kMaxLength;
  for (const bool inNotes : {false, true}) {
    FakePass pass;
    PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                     false);
    const QString line(limit + 1, u'a');
    pass.deliverShow(inNotes ? QStringLiteral("secret\n") + line + u'\n'
                             : line + QStringLiteral("\nnotes\n"));
    auto *password =
        d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
    auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));
    auto *ok = d.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok);
    QVERIFY(password != nullptr && status != nullptr && ok != nullptr);
    QVERIFY(password->text().isEmpty());
    QVERIFY2(status->text().contains(QStringLiteral("too long")),
             qPrintable(status->text()));
    QVERIFY2(status->text().contains(QString::number(limit + 1)),
             qPrintable(status->text()));
    QVERIFY2(!ok->isEnabled(), "nothing can be saved over it");
  }

  FakePass fits;
  PasswordDialog e(&fits, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  const QString entry = QString(limit, u'a') + QStringLiteral("\nnotes\n");
  fits.deliverShow(entry);
  auto *password = e.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  QVERIFY(password != nullptr);
  QCOMPARE(password->maxLength(), SecretLineEdit::kMaxLength);
  QCOMPARE(password->text().size(), limit);
  QVERIFY2(e.getPassword() == entry, "loaded whole, saved unchanged");

  // The CR of a CRLF line end is no part of the password.
  FakePass crlf;
  PasswordDialog f(&crlf, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  const QString windows =
      QString(limit, u'a') + QStringLiteral("\r\nlogin: alice\r\n");
  crlf.deliverShow(windows);
  auto *crlfPassword =
      f.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  QVERIFY(crlfPassword != nullptr);
  QCOMPARE(crlfPassword->text().size(), limit);
  QVERIFY2(f.getPassword() == windows, "loaded whole, saved unchanged");
}

/**
 * @brief With the X11 key bindings Ctrl+Shift+Insert is a Paste key that
 *        pastes the primary selection, not the clipboard. Runs where there
 *        is a primary selection and those bindings (xcb, generic theme).
 */
void tst_passworddialog::ctrlShiftInsertPastesThePrimarySelection() {
  QClipboard *clipboard = QApplication::clipboard();
  if (!clipboard->supportsSelection()) {
    QSKIP("no primary selection on this platform");
  }
  const QKeySequence keys(Qt::ControlModifier | Qt::ShiftModifier |
                          Qt::Key_Insert);
  if (!QKeySequence::keyBindings(QKeySequence::Paste).contains(keys)) {
    QSKIP("Ctrl+Shift+Insert is not a Paste key with these key bindings");
  }
  FakePass pass;
  AppSettings s = allFieldsSettings();
  s.passTemplate = QStringLiteral("login");
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  SecretLineEdit *login = loginRow(d, pass);
  QVERIFY(login != nullptr);
  login->setFocus();
  login->selectAll();
  clipboard->setText(QStringLiteral("from-clipboard"), QClipboard::Clipboard);
  clipboard->setText(QStringLiteral("from-selection\n"), QClipboard::Selection);
  QTest::keySequence(login, keys);
  QCOMPARE(login->text(), QStringLiteral("from-selection"));
}

/**
 * @brief A field name pasted with line breaks is renamed without them; a
 *        break would end the line the field is written back as.
 */
void tst_passworddialog::fieldNameDropsLineBreaks() {
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  pass.deliverShow(QStringLiteral("secret\nlogin: bob\n"));
  FieldLabel *label = fieldLabel(d, QStringLiteral("login"));
  QVERIFY(label != nullptr);
  QSignalSpy renamed(label, &FieldLabel::renamed);
  label->startEdit();
  auto *editor = d.findChild<QLineEdit *>(QStringLiteral("fieldNameEditor"));
  QVERIFY(editor != nullptr);
  editor->setText(QStringLiteral("user\r\nname\n"));
  QTest::keyClick(editor, Qt::Key_Return);
  QCOMPARE(renamed.count(), 1);
  QCOMPARE(renamed.first().at(1).toString(), QStringLiteral("username"));
}

/**
 * @brief Escape leaves the name alone; "Remove field" drops the row and the
 *        line is no longer written back.
 */
void tst_passworddialog::fieldLabelEscapeCancelsAndRemoveDropsTheRow() {
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  pass.deliverShow(QStringLiteral("secret\nlogin: bob\nurl: example.com\n"));

  FieldLabel *label = fieldLabel(d, QStringLiteral("login"));
  QVERIFY(label != nullptr);
  label->startEdit();
  auto *editor = d.findChild<QLineEdit *>(QStringLiteral("fieldNameEditor"));
  QVERIFY(editor != nullptr);
  editor->setText(QStringLiteral("nope"));
  QTest::keyClick(editor, Qt::Key_Escape);
  QCOMPARE(label->text(), QStringLiteral("login"));
  QVERIFY(d.getPassword().contains(QStringLiteral("login: bob\n")));

  QPointer<QLineEdit> line = d.findChild<QLineEdit *>(QStringLiteral("login"));
  QVERIFY(line != nullptr);
  auto *remove =
      line->findChild<QAction *>(QStringLiteral("removeFieldAction"));
  QVERIFY2(remove != nullptr, "the value field must carry a remove action");
  QCOMPARE(remove->toolTip(), QStringLiteral("Remove field"));
  remove->trigger();
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY2(line.isNull(), "the field's line edit must be deleted with its row");
  const QString written = d.getPassword();
  QVERIFY2(!written.contains(QStringLiteral("login")),
           qPrintable("a removed field must not be written back:\n" + written));
  QVERIFY(written.contains(QStringLiteral("url: example.com\n")));
}

/**
 * @brief Fields that come from the template are named by the template, so
 *        their labels stay plain: renaming one would only create a stray key.
 */
void tst_passworddialog::templateFieldsKeepPlainLabels() {
  FakePass pass;
  AppSettings s = allFieldsSettings();
  s.useTemplate = true;
  s.passTemplate = QStringLiteral("login");
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  pass.deliverShow(QStringLiteral("secret\nlogin: bob\nurl: example.com\n"));

  QVERIFY2(fieldLabel(d, QStringLiteral("login")) == nullptr,
           "the template's own field must not get a FieldLabel");
  QVERIFY2(fieldLabel(d, QStringLiteral("url")) != nullptr,
           "the entry's extra field must still be renameable");
}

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
 * @brief An entry whose text does not save back as its bytes (not UTF-8)
 *        is not loaded: OK wrote the whole entry back from text in which
 *        every such byte was U+FFFD, and reported the save as done.
 */
void tst_passworddialog::entryThatWouldNotSaveUnchangedIsNotLoaded() {
  FakePass pass;
  const AppSettings s = QtPassSettings::load();
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  pass.deliverShow(QStringLiteral("Gr\uFFFD\uFFFDe-4711\nlogin: alice\n"),
                   QString(), false);

  QVERIFY2(!okButton(d)->isEnabled(), "Ok must stay disabled");
  auto *pw = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  QVERIFY(pw != nullptr);
  QVERIFY2(!pw->isEnabled(), "the editor must stay locked");
  QVERIFY2(pw->text().isEmpty(), "nothing of the entry is loaded");
  auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));
  QVERIFY(status != nullptr);
  QVERIFY2(status->text().contains(QStringLiteral("cannot save unchanged")),
           qPrintable(status->text()));
  d.accept();
  QVERIFY2(pass.inserted.isEmpty(), "nothing may be saved over the entry");

  // A later answer for the same entry that is refused takes back what an
  // earlier one loaded: OK must not write that over the entry.
  FakePass again;
  PasswordDialog e(&again, s, QStringLiteral("entry.gpg"), false);
  again.deliverShow(QStringLiteral("old\n"));
  QVERIFY(okButton(e)->isEnabled());
  again.deliverShow(QStringLiteral("Gr\uFFFD\n"), QString(), false);
  QVERIFY2(!okButton(e)->isEnabled(), "Ok must be disabled again");
  auto *pw2 = e.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  QVERIFY2(!pw2->isEnabled(), "the editor must be locked again");
  e.accept();
  QVERIFY2(again.inserted.isEmpty(), "the earlier load must not be saved");
}

/**
 * @brief A literal U+FFFD is text like any other: an entry holding one (as
 *        older QtPass versions left behind) still opens and saves as it was.
 */
void tst_passworddialog::entryWithAReplacementCharacterStaysEditable() {
  FakePass pass;
  const AppSettings s = QtPassSettings::load();
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  const QString content = QStringLiteral("Gr\uFFFD\uFFFDe-4711\n");
  pass.deliverShow(content);
  QVERIFY(okButton(d)->isEnabled());
  okButton(d)->click();
  QCOMPARE(pass.insertedContent, content);
}

/**
 * @brief finishedShow names its file: a decrypt still queued from a tree
 *        click when the dialog opened must not unlock it or fill its fields.
 */
void tst_passworddialog::anotherEntrysDecryptIsIgnored() {
  FakePass pass;
  const AppSettings s = QtPassSettings::load();
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  QCOMPARE(pass.shown, QStringLiteral("entry.gpg"));

  pass.deliverShow(QStringLiteral("other-secret\n"),
                   QStringLiteral("other.gpg"));
  QVERIFY2(!okButton(d)->isEnabled(),
           "another entry's decrypt must not unlock Ok");
  auto *pw = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  QVERIFY(pw->text().isEmpty());

  pass.deliverShow(QStringLiteral("mine\n"));
  QVERIFY(okButton(d)->isEnabled());
  QCOMPARE(pw->text(), QStringLiteral("mine"));
}

/**
 * @brief A second decrypt of the same entry, once it is loaded, must not put
 *        the stored text back over what the user typed; OK would save the old
 *        password as if it were the change (scan finding ANT-2026-0RSLK0IT).
 */
void tst_passworddialog::laterDecryptKeepsWhatWasTyped() {
  FakePass pass;
  const AppSettings s = QtPassSettings::load();
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  pass.deliverShow(QStringLiteral("old\n"));
  auto *pw = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  QCOMPARE(pw->text(), QStringLiteral("old"));

  pw->setText(QStringLiteral("new"));
  pass.deliverShow(QStringLiteral("old\n"));
  QCOMPARE(pw->text(), QStringLiteral("new"));
  QVERIFY(okButton(d)->isEnabled());

  // A refusal still takes the load back: OK must not write it.
  pass.deliverShow(QStringLiteral("old\n"), QString(), false);
  QVERIFY(!okButton(d)->isEnabled());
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
 * @brief The folder/name row appears only when the caller says where a new
 *        entry may go; an existing entry keeps the name it was opened with.
 */
void tst_passworddialog::nameRowOnlyForANewEntryWithALocation() {
  FakePass pass;
  const AppSettings s = QtPassSettings::load();
  PasswordDialog existing(&pass, s, QStringLiteral("entry.gpg"), false);
  QVERIFY(!existing.findChild<QWidget *>(QStringLiteral("nameRow"))
               ->isVisibleTo(&existing));
  PasswordDialog fresh(&pass, s, QString(), true);
  QVERIFY(!fresh.findChild<QWidget *>(QStringLiteral("nameRow"))
               ->isVisibleTo(&fresh));
  QCOMPARE(fresh.windowTitle(), QStringLiteral("New password"));
  fresh.setNewEntryLocation(QDir::tempPath(), {QString()}, QString());
  QVERIFY(fresh.findChild<QWidget *>(QStringLiteral("nameRow"))
              ->isVisibleTo(&fresh));
}

/**
 * @brief A name the tree would hide (a part starting with a dot) and one
 *        behind a link (whose folder accept() would create in the link's
 *        target) keep OK off, with the reason in the status line.
 */
void tst_passworddialog::newEntryNameRefusesHiddenAndLinkedPlaces() {
  QTemporaryDir store;
  QVERIFY(QDir(store.path()).mkpath(QStringLiteral("target")));
  FakePass pass;
  const AppSettings s = QtPassSettings::load();
  PasswordDialog d(&pass, s, QString(), true);
  d.setNewEntryLocation(store.path(), {QString()}, QString());
  auto *name = d.findChild<QLineEdit *>(QStringLiteral("nameEdit"));
  auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));
  QVERIFY(name != nullptr && status != nullptr);

  for (const QString &hidden :
       {QStringLiteral(".hidden"), QStringLiteral("sub/.dir/entry")}) {
    name->setText(hidden);
    QVERIFY2(!okButton(d)->isEnabled(), qPrintable(hidden));
    QVERIFY2(status->text().contains(QStringLiteral("dot")),
             qPrintable(status->text()));
  }

  name->setText(QStringLiteral("visible"));
  QVERIFY(okButton(d)->isEnabled());

#ifndef Q_OS_WIN
  // A link to another folder of the store passes the store-boundary check.
  QVERIFY(QFile::link(QDir(store.path()).filePath(QStringLiteral("target")),
                      QDir(store.path()).filePath(QStringLiteral("inlink"))));
  name->setText(QStringLiteral("inlink/entry"));
  QVERIFY2(!okButton(d)->isEnabled(), "behind a link");
  QVERIFY2(status->text().contains(QStringLiteral("symbolic link")),
           qPrintable(status->text()));
  name->setText(QStringLiteral("inlink/new/entry"));
  QVERIFY2(!okButton(d)->isEnabled(), "a new folder behind a link");
#endif
}

/**
 * @brief OK follows the name: empty, escaping the store, taken by an entry
 *        or a folder keep it off with the reason in the status line.
 */
void tst_passworddialog::newEntryNameIsValidatedAsTyped() {
  QTemporaryDir store;
  QVERIFY(QDir(store.path()).mkpath(QStringLiteral("work")));
  QFile vpn(QDir(store.path()).filePath(QStringLiteral("work/vpn.gpg")));
  QVERIFY(vpn.open(QIODevice::WriteOnly));
  vpn.close();

  FakePass pass;
  const AppSettings s = QtPassSettings::load();
  PasswordDialog d(&pass, s, QString(), true);
  d.setNewEntryLocation(store.path(), {QString(), QStringLiteral("work")},
                        QStringLiteral("work"));
  auto *folder = d.findChild<QComboBox *>(QStringLiteral("folderBox"));
  auto *name = d.findChild<QLineEdit *>(QStringLiteral("nameEdit"));
  auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));
  QVERIFY(folder != nullptr && name != nullptr && status != nullptr);
  QCOMPARE(folder->currentData().toString(), QStringLiteral("work"));
  QVERIFY2(!okButton(d)->isEnabled(), "no name yet");
  QVERIFY(status->text().contains(QStringLiteral("name")));

  name->setText(QStringLiteral("vpn"));
  QVERIFY2(!okButton(d)->isEnabled(), "work/vpn exists");
  QVERIFY(status->text().contains(QStringLiteral("already exists")));

  name->setText(QStringLiteral("../../etc/passwd"));
  QVERIFY2(!okButton(d)->isEnabled(), "escapes the store");
  QVERIFY(status->text().contains(QStringLiteral("outside")));

  folder->setCurrentIndex(0);
  name->setText(QStringLiteral("work"));
  QVERIFY2(!okButton(d)->isEnabled(), "work is a folder");
  QVERIFY(status->text().contains(QStringLiteral("folder")));

  name->setText(QStringLiteral("mail"));
  QVERIFY(okButton(d)->isEnabled());
  QVERIFY(status->text().isEmpty());

  // A typed .gpg suffix is the file's, not the entry's.
  folder->setCurrentIndex(1);
  name->setText(QStringLiteral("vpn.GPG"));
  QVERIFY2(!okButton(d)->isEnabled(), "still the existing work/vpn");
  name->setText(QStringLiteral("mail.gpg"));
  QVERIFY(okButton(d)->isEnabled());
  okButton(d)->click();
  QCOMPARE(d.entryPath(), QStringLiteral("work/mail"));
}

/**
 * @brief Accepting composes folder and name into the entry path, creates a
 *        subfolder the name asks for, and hands that path to Insert.
 */
void tst_passworddialog::acceptResolvesTheNameAndCreatesItsFolder() {
  QTemporaryDir store;
  QVERIFY(QDir(store.path()).mkpath(QStringLiteral("work")));

  FakePass pass;
  const AppSettings s = QtPassSettings::load();
  PasswordDialog d(&pass, s, QString(), true);
  d.setNewEntryLocation(store.path(), {QString(), QStringLiteral("work")},
                        QStringLiteral("work"));
  auto *name = d.findChild<QLineEdit *>(QStringLiteral("nameEdit"));
  auto *password = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  name->setText(QStringLiteral("vpn/office"));
  password->setText(QStringLiteral("s3cret"));
  okButton(d)->click();

  QCOMPARE(d.result(), int(QDialog::Accepted));
  QCOMPARE(d.entryPath(), QStringLiteral("work/vpn/office"));
  QCOMPARE(pass.inserted, QStringLiteral("work/vpn/office"));
  QVERIFY2(!pass.insertedOverwrite, "a new entry is not an overwrite");
  QVERIFY2(QDir(store.path()).exists(QStringLiteral("work/vpn")),
           "the folder the name asked for was created");
  QVERIFY(d.windowTitle().endsWith(QStringLiteral("work/vpn/office")));

  // The full path of the entry's file, typed at the store's top: the name
  // handed on is still relative to the store (pass would save an absolute
  // one below the root, for the root's recipients).
  PasswordDialog full(&pass, s, QString(), true);
  full.setNewEntryLocation(store.path(), {QString(), QStringLiteral("work")},
                           QString());
  full.findChild<QLineEdit *>(QStringLiteral("nameEdit"))
      ->setText(QDir(store.path()).filePath(QStringLiteral("work/card")));
  full.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"))
      ->setText(QStringLiteral("s3cret"));
  okButton(full)->click();
  QCOMPARE(full.result(), int(QDialog::Accepted));
  QCOMPARE(full.entryPath(), QStringLiteral("work/card"));
  QCOMPARE(pass.inserted, QStringLiteral("work/card"));

  // Also with another folder chosen: a full path is not put under it.
  QVERIFY(QDir(store.path()).mkpath(QStringLiteral("personal")));
  PasswordDialog other(&pass, s, QString(), true);
  other.setNewEntryLocation(
      store.path(),
      {QString(), QStringLiteral("personal"), QStringLiteral("work")},
      QStringLiteral("personal"));
  other.findChild<QLineEdit *>(QStringLiteral("nameEdit"))
      ->setText(QDir(store.path()).filePath(QStringLiteral("work/pin")));
  other.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"))
      ->setText(QStringLiteral("s3cret"));
  okButton(other)->click();
  QCOMPARE(other.result(), int(QDialog::Accepted));
  QCOMPARE(other.entryPath(), QStringLiteral("work/pin"));
  QCOMPARE(pass.inserted, QStringLiteral("work/pin"));
}

/**
 * @brief The "Show password" box is wired explicitly to QCheckBox::toggled
 *        (not the deprecated stateChanged auto-slot); toggling it must switch
 *        the password field between masked and clear text.
 */
void tst_passworddialog::showCheckBoxTogglesPasswordEcho() {
  FakePass pass;
  const AppSettings s = QtPassSettings::load();
  PasswordDialog d(&pass, s, QStringLiteral("newentry.gpg"), true);

  auto *show = d.findChild<QCheckBox *>(QStringLiteral("checkBoxShow"));
  auto *pw = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  QVERIFY2(show != nullptr, "checkBoxShow widget must exist");
  QVERIFY2(pw != nullptr, "lineEditPassword widget must exist");

  QVERIFY2(!show->isChecked(), "Show password should start unchecked");
  QCOMPARE(pw->echoMode(), QLineEdit::Password);

  show->setChecked(true);
  QCOMPARE(pw->echoMode(), QLineEdit::Normal);

  show->setChecked(false);
  QCOMPARE(pw->echoMode(), QLineEdit::Password);
}

namespace {
QHash<QString, QStringList> twoTemplates() {
  return {{QStringLiteral("login"),
           {QStringLiteral("username"), QStringLiteral("url")}},
          {QStringLiteral("wifi"), {QStringLiteral("ssid")}}};
}
} // namespace

/**
 * @brief Stores without a .templates file must not grow an empty combo box.
 */
void tst_passworddialog::templateRowHiddenWithoutTemplates() {
  FakePass pass;
  PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("new.gpg"),
                   true);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  auto *box = d.findChild<QComboBox *>(QStringLiteral("templateBox"));
  auto *label = d.findChild<QLabel *>(QStringLiteral("label_template"));
  QVERIFY(box != nullptr && label != nullptr);
  QVERIFY2(!box->isVisible() && !label->isVisible(),
           "the template row must stay hidden without templates");
}

/**
 * @brief The active template used to be invisible: the box now names it, and
 *        picking another one rebuilds the field rows.
 */
void tst_passworddialog::templateBoxListsAndAppliesTemplates() {
  FakePass pass;
  PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("new.gpg"),
                   true);
  d.setAvailableTemplates(twoTemplates(), QStringLiteral("wifi"));
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));

  auto *box = d.findChild<QComboBox *>(QStringLiteral("templateBox"));
  QVERIFY(box != nullptr);
  QVERIFY2(box->isVisible(), "the template row must show once templates exist");
  QCOMPARE(box->count(), 2);
  QCOMPARE(box->currentText(), QStringLiteral("wifi"));
  QVERIFY2(d.findChild<QLineEdit *>(QStringLiteral("ssid")) != nullptr,
           "the default template's field must be present");
  QVERIFY(d.findChild<QLineEdit *>(QStringLiteral("username")) == nullptr);

  box->setCurrentText(QStringLiteral("login"));
  QVERIFY2(d.findChild<QLineEdit *>(QStringLiteral("username")) != nullptr,
           "choosing a template in the box must apply it");
  QVERIFY(d.findChild<QLineEdit *>(QStringLiteral("ssid")) == nullptr);
}

/**
 * @brief Ctrl+T is owned by the dialog now and keeps the box in sync.
 */
void tst_passworddialog::ctrlTCyclesTemplatesAndUpdatesBox() {
  FakePass pass;
  PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("new.gpg"),
                   true);
  d.setAvailableTemplates(twoTemplates(), QStringLiteral("login"));
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  d.activateWindow();

  auto *box = d.findChild<QComboBox *>(QStringLiteral("templateBox"));
  QVERIFY(box != nullptr);
  QCOMPARE(box->currentText(), QStringLiteral("login"));

  QTest::keyClick(&d, Qt::Key_T, Qt::ControlModifier);
  QTRY_COMPARE(box->currentText(), QStringLiteral("wifi"));
  QVERIFY(d.findChild<QLineEdit *>(QStringLiteral("ssid")) != nullptr);

  QTest::keyClick(&d, Qt::Key_T, Qt::ControlModifier);
  QTRY_COMPARE(box->currentText(), QStringLiteral("login"));
}

namespace {
/**
 * @brief Run @p drive on the QMenu that @p owner is about to exec(): the
 *        menu blocks the caller, so the choice has to come from the event
 *        loop the menu runs. @p drive must close the menu.
 */
void whenContextMenuOpens(QWidget *owner,
                          const std::function<void(QMenu *)> &drive) {
  auto *poll = new QTimer(owner);
  poll->setInterval(0);
  QObject::connect(poll, &QTimer::timeout, poll, [owner, drive, poll] {
    auto *menu = owner->findChild<QMenu *>();
    if (menu == nullptr || !menu->isVisible()) {
      return;
    }
    poll->stop();
    poll->deleteLater();
    drive(menu);
  });
  poll->start();
}

/**
 * @brief Deliver a mouse-triggered QContextMenuEvent at the centre of
 *        @p owner, the way a right click would.
 */
void openContextMenu(QWidget *owner) {
  const QPoint pos = owner->rect().center();
  QContextMenuEvent ev(QContextMenuEvent::Mouse, pos, owner->mapToGlobal(pos));
  QCoreApplication::sendEvent(owner, &ev);
}
} // namespace

/**
 * @brief A left double-click on the label opens the editor, a right one is
 *        left to QLabel; a second startEdit() reuses the editor instead of
 *        opening another.
 */
void tst_passworddialog::fieldLabelDoubleClickStartsTheEdit() {
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  pass.deliverShow(QStringLiteral("secret\nlogin: bob\n"));

  FieldLabel *label = fieldLabel(d, QStringLiteral("login"));
  QVERIFY(label != nullptr);
  QTest::mouseDClick(label, Qt::RightButton);
  QVERIFY2(d.findChild<QLineEdit *>(QStringLiteral("fieldNameEditor")) ==
               nullptr,
           "a right double-click must not start the edit");

  QTest::mouseDClick(label, Qt::LeftButton);
  QPointer<QLineEdit> editor =
      d.findChild<QLineEdit *>(QStringLiteral("fieldNameEditor"));
  QVERIFY2(!editor.isNull(), "a left double-click must open the editor");
  QCOMPARE(editor->text(), QStringLiteral("login"));

  label->startEdit();
  QVERIFY2(!editor.isNull(),
           "a second startEdit() must keep the editor already open");
  QCOMPARE(
      d.findChildren<QLineEdit *>(QStringLiteral("fieldNameEditor")).size(), 1);
  QVERIFY2(d.focusWidget() == editor,
           "a second startEdit() must only focus the existing editor");
}

/**
 * @brief The context menu offers Rename field and Remove field; choosing
 *        Rename opens the editor on that field, choosing Remove drops the
 *        row, with the label (the menu's parent, still inside exec()) and
 *        the line deleted only once control is back in the event loop.
 */
void tst_passworddialog::fieldLabelContextMenuRenamesAndRemoves() {
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  pass.deliverShow(QStringLiteral("secret\nlogin: bob\nurl: example.com\n"));

  FieldLabel *label = fieldLabel(d, QStringLiteral("login"));
  QVERIFY(label != nullptr);
  QStringList offered;
  whenContextMenuOpens(label, [&offered](QMenu *menu) {
    for (QAction *action : menu->actions()) {
      offered.append(action->text());
    }
    menu->setActiveAction(menu->actions().first());
    QTest::keyClick(menu, Qt::Key_Return);
  });
  openContextMenu(label);
  QCOMPARE(offered.size(), 2);
  QVERIFY2(offered.at(0).startsWith(QStringLiteral("Rename field")),
           qPrintable(offered.join(QStringLiteral(" | "))));
  QCOMPARE(offered.at(1), QStringLiteral("Remove field"));

  auto *editor = d.findChild<QLineEdit *>(QStringLiteral("fieldNameEditor"));
  QVERIFY2(editor != nullptr, "Rename field must open the editor");
  QCOMPARE(editor->text(), QStringLiteral("login"));
  editor->setText(QStringLiteral("user"));
  QTest::keyClick(editor, Qt::Key_Return);
  QCOMPARE(label->text(), QStringLiteral("user"));
  QVERIFY(d.getPassword().contains(QStringLiteral("user: bob\n")));
  QVERIFY2(!d.getPassword().contains(QStringLiteral("login")),
           "the field must be written under the new name only");

  // Remove field, from the menu: the row goes, nothing is written back, and
  // the widgets outlive the menu's exec() that asked for their removal.
  QPointer<FieldLabel> gone(label);
  QPointer<QLineEdit> line = d.findChild<QLineEdit *>(QStringLiteral("user"));
  QVERIFY(line != nullptr);
  whenContextMenuOpens(label, [](QMenu *menu) {
    menu->setActiveAction(menu->actions().at(1));
    QTest::keyClick(menu, Qt::Key_Return);
  });
  openContextMenu(label);
  QVERIFY2(!gone.isNull() && !line.isNull(),
           "the row's widgets must not be deleted from inside the menu");
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY2(gone.isNull() && line.isNull(),
           "the row's widgets must be deleted once the stack has unwound");
  const QString written = d.getPassword();
  QVERIFY2(!written.contains(QStringLiteral("user")),
           qPrintable("a removed field must not be written back:\n" + written));
  QVERIFY(written.contains(QStringLiteral("url: example.com\n")));
}

/**
 * @brief When the label sits directly in a QFormLayout, the editor takes its
 *        cell (so the label column widens for it) and the label gets the
 *        cell back once the edit ends; the rename is reported as a signal.
 */
void tst_passworddialog::fieldLabelEditorTakesTheFormCell() {
  QWidget w;
  auto *form = new QFormLayout(&w);
  auto *label = new FieldLabel(QStringLiteral("login"), &w);
  auto *value = new QLineEdit(&w);
  form->addRow(label, value);
  w.show();
  QVERIFY(QTest::qWaitForWindowExposed(&w));
  QSignalSpy renamed(label, &FieldLabel::renamed);

  label->startEdit();
  auto *editor = w.findChild<QLineEdit *>(QStringLiteral("fieldNameEditor"));
  QVERIFY(editor != nullptr);
  int row = -1;
  QFormLayout::ItemRole role{};
  form->getWidgetPosition(editor, &row, &role);
  QCOMPARE(row, 0);
  QCOMPARE(role, QFormLayout::LabelRole);
  QVERIFY2(label->isHidden(), "the label must give its cell to the editor");
  form->getWidgetPosition(label, &row, &role);
  QCOMPARE(row, -1);

  editor->setText(QStringLiteral("user"));
  QTest::keyClick(editor, Qt::Key_Return);
  QCOMPARE(renamed.size(), 1);
  QCOMPARE(renamed.first().at(0).toString(), QStringLiteral("login"));
  QCOMPARE(renamed.first().at(1).toString(), QStringLiteral("user"));
  form->getWidgetPosition(label, &row, &role);
  QCOMPARE(row, 0);
  QCOMPARE(role, QFormLayout::LabelRole);
  QVERIFY2(!label->isHidden(), "the label must be back in its cell");
  QCOMPARE(label->text(), QStringLiteral("login"));
}

/**
 * @brief The generate button fills the password field with a password of the
 *        configured length and leaves the editor enabled afterwards.
 */
void tst_passworddialog::generateButtonFillsThePasswordField() {
  FakePass pass;
  PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("new.gpg"),
                   true);
  d.setLength(12);
  d.setPasswordCharTemplate(0);
  auto *generate =
      d.findChild<QToolButton *>(QStringLiteral("createPasswordButton"));
  auto *pw = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  auto *editor = d.findChild<QWidget *>(QStringLiteral("widget"));
  QVERIFY(generate != nullptr && pw != nullptr && editor != nullptr);
  QVERIFY(pw->text().isEmpty());

  generate->click();
  QCOMPARE(pw->text().size(), 12);
  QVERIFY2(editor->isEnabled(), "the editor must be re-enabled afterwards");
  const QString first = pw->text();
  generate->click();
  QVERIFY2(pw->text() != first, "each click must generate a new password");
}

/**
 * @brief Without a valid character set selected there is nothing to
 *        generate from: the field is left alone and the editor unlocked.
 */
void tst_passworddialog::generateButtonIgnoresAnUnknownCharset() {
  FakePass pass;
  PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("new.gpg"),
                   true);
  d.setPasswordCharTemplate(-1);
  auto *generate =
      d.findChild<QToolButton *>(QStringLiteral("createPasswordButton"));
  auto *pw = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  auto *editor = d.findChild<QWidget *>(QStringLiteral("widget"));
  QVERIFY(generate != nullptr && pw != nullptr && editor != nullptr);
  pw->setText(QStringLiteral("keep"));

  generate->click();
  QCOMPARE(pw->text(), QStringLiteral("keep"));
  QVERIFY2(editor->isEnabled(),
           "the editor must not stay locked when nothing was generated");
}

/**
 * @brief Accepting an existing entry before its decrypt arrived must not
 *        write the empty fields over it.
 */
void tst_passworddialog::okBeforeTheContentLoadedWritesNothing() {
  FakePass pass;
  PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("entry.gpg"),
                   false);
  QSignalSpy accepted(&d, &QDialog::accepted);
  d.accept();
  QVERIFY2(accepted.isEmpty(), "nothing was saved, so the dialog stays");
  QVERIFY2(pass.inserted.isEmpty(),
           "nothing may be inserted before the content has loaded");
}

/**
 * @brief OK on a loaded entry hands Insert the joined fields as an overwrite,
 *        terminated by a newline even when the notes lack one.
 */
void tst_passworddialog::okWritesTheEntryBackWithATrailingNewline() {
  FakePass pass;
  PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("entry.gpg"),
                   false);
  pass.deliverShow(QStringLiteral("secret\nnote"));
  auto *notes = d.findChild<QPlainTextEdit *>();
  QVERIFY(notes != nullptr);
  QCOMPARE(notes->toPlainText(), QStringLiteral("note"));

  okButton(d)->click();
  QCOMPARE(pass.inserted, QStringLiteral("entry.gpg"));
  QVERIFY2(pass.insertedOverwrite, "an existing entry is overwritten");
  QCOMPARE(pass.insertedContent, QStringLiteral("secret\nnote\n"));
}

void tst_passworddialog::okKeepsNoBreakSpacesInUntouchedNotes() {
  // A no-break space (U+00A0) in multiline notes must survive an OK the user
  // did not use to change those lines: toPlainText() would save it as a plain
  // space, silently corrupting a passphrase or recovery code. The lines must
  // also come back separated by "\n", not the paragraph/line separators the
  // document uses internally.
  FakePass pass;
  PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("entry.gpg"),
                   false);
  const QChar nbsp(0x00A0);
  const QString body = QStringLiteral("orange") + nbsp +
                       QStringLiteral("bleu\nsecond") + nbsp +
                       QStringLiteral("line\nthird");
  pass.deliverShow(QStringLiteral("secret\n") + body);
  auto *notes = d.findChild<QPlainTextEdit *>();
  QVERIFY(notes != nullptr);

  okButton(d)->click();
  QCOMPARE(pass.insertedContent, QStringLiteral("secret\n") + body + "\n");
  QVERIFY2(pass.insertedContent.contains(nbsp),
           "the no-break spaces must be kept, not turned into plain spaces");
  QVERIFY2(!pass.insertedContent.contains(QChar(QChar::ParagraphSeparator)) &&
               !pass.insertedContent.contains(QChar(QChar::LineSeparator)),
           "the notes' lines must be separated by '\n', not U+2028/U+2029");
}

/**
 * @brief The "\r" of a CRLF line end is not part of the password. It stays
 *        out of the password field, so a character typed at the end is not
 *        saved behind it ("hunter2\r!"), and it is written back after the
 *        field, so an unedited save keeps the entry as it was.
 */
void tst_passworddialog::crlfLineEndStaysOutOfThePasswordField() {
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  const QString entry = QStringLiteral("hunter2\r\nlogin: alice\r\n");
  pass.deliverShow(entry);
  auto *password = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  QVERIFY(password != nullptr);
  QCOMPARE(password->text(), QStringLiteral("hunter2"));
  QCOMPARE(d.getPassword(), entry);

  password->setCursorPosition(static_cast<int>(password->text().size()));
  QTest::keyClicks(password, QStringLiteral("!"));
  QCOMPARE(password->text(), QStringLiteral("hunter2!"));
  QCOMPARE(d.getPassword(), QStringLiteral("hunter2!\r\nlogin: alice\r\n"));
}

void tst_passworddialog::okWritesUntouchedFieldLinesVerbatim() {
  // A field the user did not touch must be written back exactly as it was
  // read. Reserialising every row as "name: value" dropped a field with an
  // empty value, trimmed a value's own spacing, and turned "key:value" into
  // "key: value" — all silent edits to lines the user never opened.
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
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

namespace {
/// A new-entry dialog in @p store with "s3cret" typed under the name "mail".
void typeNewEntry(PasswordDialog &d, const QString &store) {
  d.setNewEntryLocation(store, {QString()}, QString());
  d.findChild<QLineEdit *>(QStringLiteral("nameEdit"))
      ->setText(QStringLiteral("mail"));
  d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"))
      ->setText(QStringLiteral("s3cret"));
}
} // namespace

/**
 * @brief #1944: when encrypting fails (a missing recipient key, say) the
 *        dialog stays open with what was typed and says why; OK then tries
 *        again. It used to close before gpg ran, and the entry was lost.
 */
void tst_passworddialog::failedInsertKeepsWhatWasTyped() {
  QTemporaryDir store;
  FakePass pass;
  pass.failWith = QStringLiteral("gpg: alice@example.org: No public key");
  PasswordDialog d(&pass, QtPassSettings::load(), QString(), true);
  typeNewEntry(d, store.path());
  QSignalSpy accepted(&d, &QDialog::accepted);
  auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));
  auto *password = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));

  okButton(d)->click();
  QTRY_VERIFY2(status->text().contains(QStringLiteral("No public key")),
               qPrintable("the reason must be shown: " + status->text()));
  QVERIFY2(accepted.isEmpty(), "a failed save must not close the dialog");
  QCOMPARE(password->text(), QStringLiteral("s3cret"));
  QVERIFY2(password->isEnabled() && okButton(d)->isEnabled(),
           "the fields and OK come back for another try");

  pass.failWith.clear();
  okButton(d)->click();
  QCOMPARE(accepted.size(), 1);
  QCOMPARE(pass.inserted, QStringLiteral("mail"));
}

/**
 * @brief A refusal before anything starts (the name was taken meanwhile, an
 *        unusable .gpg-id) keeps the dialog open the same way.
 */
void tst_passworddialog::refusedInsertKeepsWhatWasTyped() {
  QTemporaryDir store;
  FakePass pass;
  pass.refuseWith = QStringLiteral("Could not read encryption key to use");
  PasswordDialog d(&pass, QtPassSettings::load(), QString(), true);
  typeNewEntry(d, store.path());
  QSignalSpy accepted(&d, &QDialog::accepted);
  auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));

  okButton(d)->click();
  QVERIFY2(accepted.isEmpty(), "a refused save must not close the dialog");
  QVERIFY2(status->text().contains(QStringLiteral("encryption key")),
           qPrintable("the reason must be shown: " + status->text()));
  QCOMPARE(d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"))->text(),
           QStringLiteral("s3cret"));
  QVERIFY(okButton(d)->isEnabled());
}

/**
 * @brief While the insert runs the dialog is locked and says so; a second OK
 *        (Enter) starts nothing.
 */
void tst_passworddialog::savingLocksTheDialogUntilTheResult() {
  QTemporaryDir store;
  FakePass pass;
  pass.holdResult = true;
  PasswordDialog d(&pass, QtPassSettings::load(), QString(), true);
  typeNewEntry(d, store.path());
  QSignalSpy accepted(&d, &QDialog::accepted);

  okButton(d)->click();
  QVERIFY(accepted.isEmpty());
  QVERIFY(!okButton(d)->isEnabled());
  QVERIFY(!d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"))
               ->isEnabled());
  QVERIFY(
      !d.findChild<QLabel *>(QStringLiteral("statusLabel"))->text().isEmpty());
  pass.inserted.clear();
  d.accept();
  QVERIFY2(pass.inserted.isEmpty(), "no second insert while one runs");

  emit pass.finishedInsert(QString(), QString());
  QCOMPARE(accepted.size(), 1);
}

/**
 * @brief A hanging queue can let an earlier dialog close while its insert is
 *        still queued (#1965), so two inserts can be in flight. The earlier
 *        one's finishedInsert must not close this dialog, which would take its
 *        success for this entry's and lose what was typed if this insert then
 *        fails. Only this dialog's own report closes it.
 */
void tst_passworddialog::anEarlierInsertsResultIsNotTaken() {
  QTemporaryDir store;
  FakePass pass;
  pass.pretendInsertAhead(); // an earlier dialog's save is still queued
  pass.holdResult = true;    // our own insert does not report yet
  PasswordDialog d(&pass, QtPassSettings::load(), QString(), true);
  typeNewEntry(d, store.path());
  QSignalSpy accepted(&d, &QDialog::accepted);

  okButton(d)->click();
  QVERIFY(accepted.isEmpty());

  // The earlier insert reports first; it is not this dialog's.
  emit pass.finishedInsert(QString(), QString());
  QVERIFY2(accepted.isEmpty(),
           "an earlier insert's success must not close this dialog");
  QVERIFY2(!okButton(d)->isEnabled(), "this dialog is still saving");

  // This dialog's own insert then reports and closes it.
  emit pass.finishedInsert(QString(), QString());
  QCOMPARE(accepted.size(), 1);
}

/**
 * @brief Scan ANT-2026-J1OLDGTJ, the dialog: a failed save put all of git's
 *        stderr on the word-wrapped status label, and a pushed
 *        .gitattributes with thousands of bad lines made the dialog as tall
 *        as that. The label shows the start and the end, as the error boxes
 *        do, with the characters that turn text around shown as U+FFFD.
 */
void tst_passworddialog::aLongSaveErrorIsShortOnTheLabel() {
  QTemporaryDir store;
  FakePass pass;
  pass.holdResult = true;
  PasswordDialog d(&pass, QtPassSettings::load(), QString(), true);
  typeNewEntry(d, store.path());
  auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));
  QVERIFY(status != nullptr);
  okButton(d)->click();

  QStringList lines;
  for (int i = 0; i < 5000; ++i) {
    lines << QStringLiteral("warning: line %1 is not a valid attribute").arg(i);
  }
  lines << QStringLiteral("fatal: \u2028cannot add entry");
  emit pass.insertFailed(lines.join(QLatin1Char('\n')), false);

  const QString shown = status->text();
  QVERIFY2(shown.startsWith(QStringLiteral("Not saved: warning: line 0 ")),
           qPrintable(shown.left(200)));
  QVERIFY2(shown.endsWith(QStringLiteral("fatal: \uFFFDcannot add entry")),
           qPrintable(shown.right(200)));
  QVERIFY2(shown.contains(QStringLiteral("\n\u2026\n")), "the cut is marked");
  QVERIFY2(shown.count(QLatin1Char('\n')) <= 10, qPrintable(shown));
  QVERIFY2(shown.size() <= 900, qPrintable(QString::number(shown.size())));
  QVERIFY(okButton(d)->isEnabled());

  // A short error is shown whole.
  okButton(d)->click();
  emit pass.insertFailed(QStringLiteral("gpg: no public key"), false);
  QCOMPARE(status->text(), QStringLiteral("Not saved: gpg: no public key"));
}

/**
 * @brief The other direction: an earlier insert's failure must not be shown
 *        as this dialog's "Not saved" and must not unlock it; this dialog
 *        keeps waiting for its own report.
 */
void tst_passworddialog::anEarlierInsertsFailureIsNotTaken() {
  QTemporaryDir store;
  FakePass pass;
  pass.pretendInsertAhead();
  pass.holdResult = true;
  PasswordDialog d(&pass, QtPassSettings::load(), QString(), true);
  typeNewEntry(d, store.path());
  QSignalSpy accepted(&d, &QDialog::accepted);
  auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));

  okButton(d)->click();

  // The earlier insert fails; this dialog must not adopt the failure.
  emit pass.insertFailed(QStringLiteral("earlier failed"), false);
  QVERIFY2(!status->text().contains(QStringLiteral("Not saved")),
           qPrintable(status->text()));
  QVERIFY2(!okButton(d)->isEnabled(), "this dialog is still saving");
  QVERIFY(accepted.isEmpty());

  // This dialog's own insert succeeds and closes it.
  emit pass.finishedInsert(QString(), QString());
  QCOMPARE(accepted.size(), 1);
}

/**
 * @brief When the entry was written and only a later step failed (git add
 *        or commit), the dialog closes: the entry is saved, and the main
 *        window reports the git error.
 */
void tst_passworddialog::newEntryWrittenBeforeAFailedGitStepCloses() {
  QTemporaryDir store;
  FakePass pass;
  pass.failWith = QStringLiteral("fatal: unable to write new index file");
  pass.failWritten = true;
  PasswordDialog d(&pass, QtPassSettings::load(), QString(), true);
  typeNewEntry(d, store.path());
  QSignalSpy accepted(&d, &QDialog::accepted);

  okButton(d)->click();
  QTRY_COMPARE(accepted.size(), 1);
}

/**
 * @brief The same for an existing entry: it is saved, so "Not saved" would
 *        be wrong; the dialog closes and the backend reports the git error
 *        ("Saved, not committed").
 */
void tst_passworddialog::existingEntryWrittenBeforeAFailedGitStepCloses() {
  FakePass pass;
  pass.failWith = QStringLiteral("error: gpg failed to sign the data");
  pass.failWritten = true;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  pass.deliverShow(QStringLiteral("secret\nlogin: bob\n"));
  QSignalSpy accepted(&d, &QDialog::accepted);
  okButton(d)->click();
  QTRY_COMPARE(accepted.size(), 1);
  auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));
  QVERIFY2(status == nullptr ||
               !status->text().contains(QStringLiteral("Not saved")),
           qPrintable(status->text()));
}

/**
 * @brief Only the backend's word counts as written: another writer's entry
 *        that appeared under the same name while this insert failed is not
 *        this entry, and the dialog keeps what was typed.
 */
void tst_passworddialog::anotherWritersEntryIsNotThisOne() {
  QTemporaryDir store;
  FakePass pass;
  pass.failWith = QStringLiteral("mail.gpg already exists.");
  const QString theirs =
      QDir(store.path()).filePath(QStringLiteral("mail.gpg"));
  pass.beforeFailing = [theirs] {
    QFile f(theirs);
    QVERIFY(f.open(QIODevice::WriteOnly));
  };
  PasswordDialog d(&pass, QtPassSettings::load(), QString(), true);
  typeNewEntry(d, store.path());
  QSignalSpy accepted(&d, &QDialog::accepted);
  auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));

  okButton(d)->click();
  QTRY_VERIFY(status->text().contains(QStringLiteral("already exists")));
  QVERIFY2(accepted.isEmpty(), "the entry that is there is not ours");
  QCOMPARE(d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"))->text(),
           QStringLiteral("s3cret"));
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
 * @brief Saving over an entry whose folder's list now includes someone who
 *        cannot read it asks first: Cancel saves nothing, Save goes ahead,
 *        and a list that changed while the question was open is asked
 *        about again. A new entry is not asked about (scan finding
 *        ANT-2026-VO6BE4T0).
 */
void tst_passworddialog::savingOverAnEntryAsksWhenItWouldGainReaders() {
  FakePass pass;
  {
    PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("entry"),
                     false);
    d.show();
    QVERIFY(QTest::qWaitForWindowExposed(&d));
    pass.deliverShow(QStringLiteral("hunter2\n"));
    pass.wouldAdd = {{QStringLiteral("Mallory")}};
    answerNextQuestion(QMessageBox::Cancel);
    okButton(d)->click();
    QVERIFY2(pass.inserted.isEmpty(), "Cancel must save nothing");

    // Asked again for a list that gained Eve while the question was open.
    pass.wouldAdd = {{QStringLiteral("Mallory")},
                     {QStringLiteral("Eve"), QStringLiteral("Mallory")}};
    answerNextQuestion(QMessageBox::Save);
    QTimer::singleShot(300, [] { answerNextQuestion(QMessageBox::Cancel); });
    okButton(d)->click();
    QVERIFY2(pass.inserted.isEmpty(), "a changed list is asked about again");

    pass.wouldAdd = {{QStringLiteral("Mallory")}};
    answerNextQuestion(QMessageBox::Save);
    okButton(d)->click();
    QCOMPARE(pass.inserted, QStringLiteral("entry"));
  }
  pass.inserted.clear();
  pass.wouldAddAsked = 0;
  QTemporaryDir store;
  PasswordDialog d(&pass, QtPassSettings::load(), QString(), true);
  typeNewEntry(d, store.path());
  okButton(d)->click();
  QCOMPARE(pass.wouldAddAsked, 0);
  QVERIFY(!pass.inserted.isEmpty());
}

namespace {
/// What a question box showed, read while it was up.
struct SeenQuestion {
  int count = 0;                ///< Boxes seen.
  bool plain = false;           ///< Every box and its label were plain text.
  bool cancelIsDefault = false; ///< Enter presses Cancel in every box.
  QString text;                 ///< The last box's text.
};

/// Read the next modal question box into @p seen and cancel it.
void readNextQuestion(SeenQuestion *seen, int tries = 50) {
  QTimer::singleShot(10, [seen, tries] {
    auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
    if (box == nullptr) {
      if (tries > 0) {
        readNextQuestion(seen, tries - 1);
      }
      return;
    }
    const auto *label =
        box->findChild<QLabel *>(QStringLiteral("qt_msgbox_label"));
    const bool plain = box->textFormat() == Qt::PlainText && label != nullptr &&
                       label->textFormat() == Qt::PlainText &&
                       label->text() == box->text();
    seen->plain = seen->count == 0 ? plain : (seen->plain && plain);
    const bool cancels =
        box->defaultButton() == box->button(QMessageBox::Cancel);
    seen->cancelIsDefault =
        seen->count == 0 ? cancels : (seen->cancelIsDefault && cancels);
    seen->text = box->text();
    ++seen->count;
    box->button(QMessageBox::Cancel)->click();
  });
}
} // namespace

/**
 * @brief The question about new readers quotes the entry's path, which is
 *        whatever a co-writer named the folder. Shown as rich text, a tag
 *        in that name hid the readers the question is about, or replaced
 *        the question with words of the co-writer's own. It is plain text:
 *        the name shows as written and the readers stay in the box, for
 *        both wordings of an edit and for a new entry. Cancel is what Enter
 *        presses.
 */
void tst_passworddialog::theReadersQuestionShowsAMarkedUpNameAsText() {
  const QString folder = QStringLiteral("private<title>");
  const QString entry = folder + QStringLiteral("/bank");
  const QString mallory =
      QStringLiteral("Mallory <mallory@example.org> (35E6F3F99EA5AA63)");
  for (const bool notSavedHere : {false, true}) {
    FakePass pass;
    PasswordDialog d(&pass, QtPassSettings::load(), entry, false);
    d.show();
    QVERIFY(QTest::qWaitForWindowExposed(&d));
    pass.deliverShow(QStringLiteral("hunter2\n"));
    pass.wouldAdd = {{mallory}};
    pass.wouldAddNotSavedHere = notSavedHere;
    SeenQuestion seen;
    readNextQuestion(&seen);
    okButton(d)->click();
    QCOMPARE(seen.count, 1);
    QVERIFY2(seen.plain, "the question must be plain text");
    QVERIFY2(seen.cancelIsDefault, "Enter must not save");
    QVERIFY2(seen.text.contains(entry), qPrintable(seen.text));
    QVERIFY2(seen.text.contains(mallory), qPrintable(seen.text));
    QCOMPARE(seen.text.contains(QStringLiteral("from this device")),
             notSavedHere);
    QVERIFY2(pass.inserted.isEmpty(), "Cancel must save nothing");
  }

  // A new entry in such a folder.
  QTemporaryDir store;
  if (!QDir(store.path()).mkdir(folder)) {
    QSKIP("this file system takes no < or > in a name");
  }
  FakePass pass;
  PasswordDialog d(&pass, QtPassSettings::load(), QString(), true);
  d.setNewEntryLocation(store.path(), {QString(), folder}, folder);
  d.findChild<QLineEdit *>(QStringLiteral("nameEdit"))
      ->setText(QStringLiteral("bank"));
  d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"))
      ->setText(QStringLiteral("s3cret"));
  pass.newGets = {{mallory}};
  SeenQuestion seen;
  readNextQuestion(&seen);
  okButton(d)->click();
  QCOMPARE(seen.count, 1);
  QVERIFY2(seen.plain, "the question must be plain text");
  QVERIFY2(seen.cancelIsDefault, "Enter must not save");
  QVERIFY2(seen.text.contains(entry), qPrintable(seen.text));
  QVERIFY2(seen.text.contains(mallory), qPrintable(seen.text));
  QVERIFY2(pass.inserted.isEmpty(), "Cancel must save nothing");
}

/**
 * @brief A new entry in a folder that may have been renamed past its own
 *        signed list (the backend names who would read it) asks first:
 *        Cancel saves nothing, a list that changed while the question was
 *        open is asked about again, and Save goes ahead. Saving over an
 *        entry does not ask this (scan finding ANT-2026-VO6BE4T0).
 */
void tst_passworddialog::savingANewEntryAsksInAFolderNeverSeenHere() {
  QTemporaryDir store;
  FakePass pass;
  {
    PasswordDialog d(&pass, QtPassSettings::load(), QString(), true);
    typeNewEntry(d, store.path());
    pass.newGets = {{QStringLiteral("Mallory")}};
    answerNextQuestion(QMessageBox::Cancel);
    okButton(d)->click();
    QVERIFY2(pass.inserted.isEmpty(), "Cancel must save nothing");

    pass.newGets = {{QStringLiteral("Mallory")},
                    {QStringLiteral("Eve"), QStringLiteral("Mallory")}};
    answerNextQuestion(QMessageBox::Save);
    QTimer::singleShot(300, [] { answerNextQuestion(QMessageBox::Cancel); });
    okButton(d)->click();
    QVERIFY2(pass.inserted.isEmpty(), "a changed list is asked about again");

    pass.newGets = {{QStringLiteral("Mallory")}};
    answerNextQuestion(QMessageBox::Save);
    okButton(d)->click();
    QCOMPARE(pass.inserted, QStringLiteral("mail"));
  }
  pass.inserted.clear();
  pass.newGetsAsked = 0;
  PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("entry"),
                   false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  pass.deliverShow(QStringLiteral("hunter2\n"));
  okButton(d)->click();
  QCOMPARE(pass.newGetsAsked, 0);
  QCOMPARE(pass.inserted, QStringLiteral("entry"));
}

/**
 * @brief A save that never reports (an unanswered PIN prompt, a queue held
 *        up by a hanging pull) must not trap the user: Cancel stays on while
 *        saving, and Cancel, Esc or closing ask first. No keeps waiting; Yes
 *        closes, and a result arriving later no longer touches the dialog.
 */
void tst_passworddialog::savingCancelAsksBeforeClosing() {
  QTemporaryDir store;
  FakePass pass;
  pass.holdResult = true;
  PasswordDialog d(&pass, QtPassSettings::load(), QString(), true);
  typeNewEntry(d, store.path());
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  QSignalSpy rejected(&d, &QDialog::rejected);
  QSignalSpy accepted(&d, &QDialog::accepted);
  auto *box = d.findChild<QDialogButtonBox *>(QStringLiteral("buttonBox"));
  auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));

  okButton(d)->click();
  QVERIFY2(box->button(QDialogButtonBox::Cancel)->isEnabled(),
           "Cancel is the way out of a save that never reports");

  answerNextQuestion(QMessageBox::No);
  d.reject();
  QVERIFY2(rejected.isEmpty() && d.isVisible(), "No keeps waiting");
  QVERIFY(!status->text().isEmpty());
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
  QTemporaryDir store;
  FakePass pass;
  pass.holdResult = true;
  PasswordDialog d(&pass, QtPassSettings::load(), QString(), true);
  typeNewEntry(d, store.path());
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  d.activateWindow();
  QTRY_VERIFY(d.isActiveWindow());
  QSignalSpy rejected(&d, &QDialog::rejected);
  // Typed into the password, then a click on OK (which takes the focus
  // where buttons do, as on Linux and Windows).
  d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"))->setFocus();

  QPushButton *ok = okButton(d);
  QVERIFY(ok != nullptr);
  QTest::mouseClick(ok, Qt::LeftButton);
  QCOMPARE(pass.inserted, QStringLiteral("mail"));
  emit pass.insertFailed(QStringLiteral("gpg: no public key"), false);
  QVERIFY(ok->isEnabled());
  QVERIFY2(ok->isDefault(), "OK is the default again");
  auto *cancel = d.findChild<QDialogButtonBox *>(QStringLiteral("buttonBox"))
                     ->button(QDialogButtonBox::Cancel);
  QVERIFY(d.focusWidget() != nullptr);
  QVERIFY2(d.focusWidget() != cancel, "the focus is not left on Cancel");

  pass.inserted.clear();
  QTest::keyClick(d.focusWidget(), Qt::Key_Return);
  QVERIFY2(rejected.isEmpty() && d.isVisible(), "Enter did not cancel");
  QCOMPARE(pass.inserted, QStringLiteral("mail"));
  QCOMPARE(d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"))->text(),
           QStringLiteral("s3cret"));
}

/**
 * @brief Switching template while an insert is pending would rebuild the
 *        field rows under it: the template box is off and a switch is
 *        ignored until the result.
 */
void tst_passworddialog::savingLocksTheTemplate() {
  QTemporaryDir store;
  FakePass pass;
  pass.holdResult = true;
  PasswordDialog d(&pass, QtPassSettings::load(), QString(), true);
  typeNewEntry(d, store.path());
  QHash<QString, QStringList> templates;
  templates.insert(QStringLiteral("login"), {QStringLiteral("login")});
  templates.insert(QStringLiteral("card"), {QStringLiteral("number")});
  d.setAvailableTemplates(templates, QStringLiteral("login"));
  auto *login = d.findChild<QLineEdit *>(QStringLiteral("login"));
  QVERIFY(login != nullptr);
  login->setText(QStringLiteral("bob"));
  auto *box = d.findChild<QComboBox *>(QStringLiteral("templateBox"));
  QVERIFY(box != nullptr);

  okButton(d)->click();
  QVERIFY(!box->isEnabled());
  box->setCurrentText(QStringLiteral("card"));
  QVERIFY2(d.findChild<QLineEdit *>(QStringLiteral("login")) != nullptr,
           "the typed field must survive a template switch while saving");

  emit pass.insertFailed(QStringLiteral("gpg: no public key"), false);
  QCOMPARE(d.findChild<QLineEdit *>(QStringLiteral("login"))->text(),
           QStringLiteral("bob"));
  QVERIFY(box->isEnabled());
}

/**
 * @brief Cancel empties the dialog: the password and every field row go, so
 *        nothing lingers in a dialog that is reused or inspected later.
 */
void tst_passworddialog::cancelClearsTheFields() {
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  pass.deliverShow(QStringLiteral("secret\nlogin: bob\nnotes\n"));
  QVERIFY(d.findChild<QLineEdit *>(QStringLiteral("login")) != nullptr);

  d.reject();
  QCOMPARE(d.result(), int(QDialog::Rejected));
  QVERIFY(pass.inserted.isEmpty());
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY2(d.findChild<QLineEdit *>(QStringLiteral("login")) == nullptr,
           "the field rows must be gone");
  QCOMPARE(d.getPassword(), QStringLiteral("\n"));
}

/**
 * @brief A name ending in / names a folder, not an entry: OK stays off and
 *        the status line says why.
 */
void tst_passworddialog::newEntryNameCannotEndInASlash() {
  QTemporaryDir store;
  FakePass pass;
  PasswordDialog d(&pass, QtPassSettings::load(), QString(), true);
  d.setNewEntryLocation(store.path(), {QString()}, QString());
  auto *name = d.findChild<QLineEdit *>(QStringLiteral("nameEdit"));
  auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));
  QVERIFY(name != nullptr && status != nullptr);

  name->setText(QStringLiteral("work/"));
  QVERIFY2(!okButton(d)->isEnabled(), "a trailing slash is not a name");
  QVERIFY2(status->text().contains(QStringLiteral("end in /")),
           qPrintable("the status must explain: " + status->text()));
}

/**
 * @brief accept() re-checks the name itself (Enter can bypass the disabled
 *        OK) and refuses when the folder the name asks for cannot be made.
 */
void tst_passworddialog::acceptRefusesAnInvalidNameAndAnUncreatableFolder() {
  QTemporaryDir store;
  QFile blocker(QDir(store.path()).filePath(QStringLiteral("blocker")));
  QVERIFY(blocker.open(QIODevice::WriteOnly));
  blocker.close();

  FakePass pass;
  PasswordDialog d(&pass, QtPassSettings::load(), QString(), true);
  d.setNewEntryLocation(store.path(), {QString()}, QString());
  auto *name = d.findChild<QLineEdit *>(QStringLiteral("nameEdit"));
  auto *status = d.findChild<QLabel *>(QStringLiteral("statusLabel"));
  QVERIFY(name != nullptr && status != nullptr);
  QSignalSpy accepted(&d, &QDialog::accepted);

  name->setText(QStringLiteral("  "));
  d.accept();
  QVERIFY2(accepted.isEmpty(), "an empty name must not be accepted");
  QVERIFY(status->text().contains(QStringLiteral("name")));
  QVERIFY(pass.inserted.isEmpty());

  // "blocker" is a file, so the folder blocker/ can never be created.
  name->setText(QStringLiteral("blocker/vpn"));
  QVERIFY2(okButton(d)->isEnabled(), "nothing wrong with the name as typed");
  okButton(d)->click();
  QVERIFY2(accepted.isEmpty(), "an uncreatable folder must block accepting");
  QVERIFY2(status->text().contains(QStringLiteral("Could not create")),
           qPrintable("the status must name the failure: " + status->text()));
  QVERIFY(pass.inserted.isEmpty());
  QVERIFY(d.entryPath().isEmpty());
}

/**
 * @brief A default template that the .templates file no longer has falls
 *        back to the first name, so the dialog never shows no template.
 */
void tst_passworddialog::unknownDefaultTemplateFallsBackToTheFirst() {
  FakePass pass;
  PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("new.gpg"),
                   true);
  d.setAvailableTemplates(twoTemplates(), QStringLiteral("gone"));
  auto *box = d.findChild<QComboBox *>(QStringLiteral("templateBox"));
  QVERIFY(box != nullptr);
  QCOMPARE(box->currentText(), QStringLiteral("login"));
  QVERIFY2(d.findChild<QLineEdit *>(QStringLiteral("username")) != nullptr,
           "the fallback template must be applied");
}

/**
 * @brief Re-populating the dialog (setPassword() again) replaces the previous
 *        entry-defined rows, and switching template keeps each field once:
 *        no duplicates that would be written back twice, and no field lost.
 */
void tst_passworddialog::reloadAndTemplateChangeKeepEachFieldOnce() {
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  pass.deliverShow(QStringLiteral("secret\nlogin: bob\n"));
  d.setPassword(QStringLiteral("secret\nlogin: alice\n"));
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  const auto logins = d.findChildren<QLineEdit *>(QStringLiteral("login"));
  QCOMPARE(logins.size(), 1);
  QCOMPARE(logins.first()->text(), QStringLiteral("alice"));
  QCOMPARE(d.getPassword().count(QStringLiteral("login:")), 1);

  d.setAvailableTemplates(twoTemplates(), QStringLiteral("wifi"));
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  const auto kept = d.findChildren<QLineEdit *>(QStringLiteral("login"));
  QCOMPARE(kept.size(), 1);
  QCOMPARE(kept.first()->text(), QStringLiteral("alice"));
  QVERIFY(d.findChild<QLineEdit *>(QStringLiteral("ssid")) != nullptr);
  QCOMPARE(d.getPassword().count(QStringLiteral("login: alice\n")), 1);
}

/**
 * @brief In Add password, values typed into the field rows survive a switch
 *        of template: a field the new template has goes into its row, any
 *        other stays a field row, and switching back puts it back.
 */
/**
 * @brief A stored field with no value ("recovery:"), which an unedited save
 *        writes back verbatim, also survives a template switch in an edit:
 *        its row is empty, but it has a source line.
 */
void tst_passworddialog::emptyStoredFieldSurvivesATemplateSwitch() {
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  pass.deliverShow(QStringLiteral("secret\nlogin: bob\nrecovery:\n"));
  QVERIFY(d.getPassword().contains(QStringLiteral("\nrecovery:\n")));

  d.setAvailableTemplates(twoTemplates(), QStringLiteral("wifi"));
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  const QString written = d.getPassword();
  QCOMPARE(written.count(QStringLiteral("\nrecovery:\n")), 1);
  QCOMPARE(written.count(QStringLiteral("\nlogin: bob\n")), 1);
}

void tst_passworddialog::typedValuesSurviveATemplateSwitch() {
  FakePass pass;
  PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("new.gpg"),
                   true);
  d.setAvailableTemplates(twoTemplates(), QStringLiteral("login"));
  auto *username = d.findChild<QLineEdit *>(QStringLiteral("username"));
  auto *url = d.findChild<QLineEdit *>(QStringLiteral("url"));
  QVERIFY(username != nullptr && url != nullptr);
  username->setText(QStringLiteral("alice"));
  url->setText(QStringLiteral("https://example.org"));
  auto *box = d.findChild<QComboBox *>(QStringLiteral("templateBox"));
  QVERIFY(box != nullptr);

  box->setCurrentText(QStringLiteral("wifi"));
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY(d.findChild<QLineEdit *>(QStringLiteral("ssid")) != nullptr);
  QString written = d.getPassword();
  QCOMPARE(written.count(QStringLiteral("username: alice\n")), 1);
  QCOMPARE(written.count(QStringLiteral("url: https://example.org\n")), 1);

  box->setCurrentText(QStringLiteral("login"));
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QCOMPARE(d.findChildren<QLineEdit *>(QStringLiteral("username")).size(), 1);
  QCOMPARE(d.findChild<QLineEdit *>(QStringLiteral("username"))->text(),
           QStringLiteral("alice"));
  written = d.getPassword();
  QCOMPARE(written.count(QStringLiteral("username: alice\n")), 1);
  QCOMPARE(written.count(QStringLiteral("url: https://example.org\n")), 1);
}

/**
 * @brief With a single template Ctrl+T has nothing to switch to and leaves
 *        the rows alone; it used to rebuild them empty.
 */
/**
 * @brief A bare OTP secret typed into the OTP row, still focused, when the
 *        template switches to one without that field, lands in a field row
 *        that keeps the typed-in mark, so the save still writes it as an
 *        otpauth:// URI.
 */
void tst_passworddialog::typedOtpStaysMarkedAcrossATemplateSwitch() {
  FakePass pass;
  PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("github.com"),
                   true);
  d.setAvailableTemplates({{QStringLiteral("otp"), {QStringLiteral("OTP")}},
                           {QStringLiteral("web"), {QStringLiteral("login")}}},
                          QStringLiteral("otp"));
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  d.activateWindow();
  auto *otp = d.findChild<QLineEdit *>(QStringLiteral("OTP"));
  QVERIFY(otp != nullptr);
  otp->setFocus();
  // Typed, not set: textEdited is what marks the value as the user's. No
  // Return, which would turn it into a URI at once.
  QTest::keyClicks(otp, QStringLiteral("JBSWY3DPEHPK3PXP"));

  auto *box = d.findChild<QComboBox *>(QStringLiteral("templateBox"));
  QVERIFY(box != nullptr);
  box->setCurrentText(QStringLiteral("web"));
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  auto *moved = d.findChild<QLineEdit *>(QStringLiteral("OTP"));
  QVERIFY2(moved != nullptr, "the OTP value stays, in a field row");

  d.accept();
  QVERIFY2(pass.insertedContent.contains(
               QStringLiteral("OTP: otpauth://totp/github.com?")),
           qPrintable(pass.insertedContent));
  QVERIFY(
      pass.insertedContent.contains(QStringLiteral("secret=JBSWY3DPEHPK3PXP")));
}

void tst_passworddialog::ctrlTWithOneTemplateKeepsTheRows() {
  FakePass pass;
  PasswordDialog d(&pass, QtPassSettings::load(), QStringLiteral("new.gpg"),
                   true);
  d.setAvailableTemplates({{QStringLiteral("web"),
                            {QStringLiteral("login"), QStringLiteral("url")}}},
                          QStringLiteral("web"));
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  d.activateWindow();
  QPointer<QLineEdit> login = d.findChild<QLineEdit *>(QStringLiteral("login"));
  QVERIFY(login != nullptr);
  login->setText(QStringLiteral("alice"));

  QTest::keyClick(&d, Qt::Key_T, Qt::ControlModifier);
  QCoreApplication::processEvents();
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY2(login != nullptr, "the row must not be rebuilt");
  QCOMPARE(login->text(), QStringLiteral("alice"));
}

/**
 * @brief The OTP template field explains what it takes and flags a value
 *        that is not a usable secret with a trailing icon and tooltip, which
 *        both go away once the value is fixed or cleared.
 */
void tst_passworddialog::otpFieldFlagsAnInvalidSecret() {
  FakePass pass;
  AppSettings s = QtPassSettings::load();
  s.useTemplate = true;
  s.passTemplate = QStringLiteral("OTP");
  PasswordDialog d(&pass, s, QStringLiteral("new.gpg"), true);
  auto *otp = d.findChild<QLineEdit *>(QStringLiteral("OTP"));
  QVERIFY(otp != nullptr);
  QVERIFY2(!otp->placeholderText().isEmpty(),
           "the OTP field must say what it takes");
  const int plainActions = otp->actions().size();
  QVERIFY(otp->toolTip().isEmpty());

  otp->setText(QStringLiteral("otpauth://broken"));
  QCOMPARE(otp->actions().size(), plainActions + 1);
  QCOMPARE(otp->toolTip(),
           QStringLiteral("This otpauth:// link cannot be read."));

  otp->setText(QStringLiteral("otpauth://still broken"));
  QVERIFY2(otp->actions().size() == plainActions + 1,
           "a second bad value must not add a second icon");

  otp->setText(QStringLiteral("JBSWY3DPEHPK3PXP"));
  QCOMPARE(otp->actions().size(), plainActions);
  QVERIFY2(otp->toolTip().isEmpty(), "a valid secret clears the warning");

  otp->setText(QStringLiteral("otpauth://broken"));
  otp->clear();
  QCOMPARE(otp->actions().size(), plainActions);
  QVERIFY(otp->toolTip().isEmpty());
}

/**
 * @brief A template OTP widget survives setPassword(); its warning icon must
 *        be removed when the field is re-hooked, not stacked or leaked.
 */
void tst_passworddialog::otpWarningSurvivesAReloadOnlyOnce() {
  FakePass pass;
  AppSettings s = QtPassSettings::load();
  s.useTemplate = true;
  s.passTemplate = QStringLiteral("OTP");
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  auto *otp = d.findChild<QLineEdit *>(QStringLiteral("OTP"));
  QVERIFY(otp != nullptr);
  const int plainActions = otp->actions().size();

  otp->setText(QStringLiteral("otpauth://broken"));
  QCOMPARE(otp->actions().size(), plainActions + 1);
  // The warning has a picture without an icon theme too: asked from the
  // theme alone it was an action with nothing to draw.
  if (QImageReader::supportedImageFormats().contains("svg")) {
    QVERIFY(!otp->actions().constLast()->icon().pixmap(QSize(16, 16)).isNull());
  }

  pass.deliverShow(QStringLiteral("secret\nOTP: otpauth://also broken\n"));
  QCOMPARE(otp->text(), QStringLiteral("otpauth://also broken"));
  QCOMPARE(otp->actions().size(), plainActions + 1);
  QCOMPARE(otp->toolTip(),
           QStringLiteral("This otpauth:// link cannot be read."));

  d.setPassword(QStringLiteral("secret\n"));
  QVERIFY(otp->text().isEmpty());
  QCOMPARE(otp->actions().size(), plainActions);
  QVERIFY(otp->toolTip().isEmpty());
}

/**
 * @brief An otpauth:// URI entered in the field is canonicalised (label from
 *        the entry name, explicit digits and period) as soon as the field is
 *        left, so what is saved is what was shown; so is a bare base32 secret
 *        the user typed; a broken URI is left as typed for the user to fix.
 */
void tst_passworddialog::otpUriIsNormalisedOnLeavingTheField() {
  FakePass pass;
  AppSettings s = QtPassSettings::load();
  s.useTemplate = true;
  s.passTemplate = QStringLiteral("OTP");
  PasswordDialog d(&pass, s, QStringLiteral("github.com"), true);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  auto *otp = d.findChild<QLineEdit *>(QStringLiteral("OTP"));
  QVERIFY(otp != nullptr);

  QTest::keyClicks(otp,
                   QStringLiteral("otpauth://totp/?secret=JBSWY3DPEHPK3PXP"));
  QTest::keyClick(otp, Qt::Key_Return);
  QVERIFY2(
      otp->text().startsWith(QStringLiteral("otpauth://totp/github.com?")),
      qPrintable("the URI must be labelled with the entry: " + otp->text()));
  QVERIFY(otp->text().contains(QStringLiteral("secret=JBSWY3DPEHPK3PXP")));
  QVERIFY2(otp->text().contains(QStringLiteral("digits=6")),
           qPrintable("the URI must be made explicit: " + otp->text()));

  // A bare secret the user typed becomes a URI too; only a loaded one is
  // kept as it was (otpUntouchedValueIsWrittenBackVerbatim). A fresh dialog,
  // so the keystrokes here are what marks the field as typed in.
  {
    FakePass bare;
    PasswordDialog e(&bare, s, QStringLiteral("github.com"), true);
    e.show();
    QVERIFY(QTest::qWaitForWindowExposed(&e));
    auto *field = e.findChild<QLineEdit *>(QStringLiteral("OTP"));
    QVERIFY(field != nullptr);
    QTest::keyClicks(field, QStringLiteral("JBSWY3DPEHPK3PXP"));
    QTest::keyClick(field, Qt::Key_Return);
    QVERIFY2(
        field->text().startsWith(QStringLiteral("otpauth://totp/github.com?")),
        qPrintable("a typed bare secret must become a URI: " + field->text()));
    QVERIFY(field->text().contains(QStringLiteral("secret=JBSWY3DPEHPK3PXP")));
  }

  // The typed value is invalid: the field is left as typed for the user to fix.
  otp->clear();
  QTest::keyClicks(otp, QStringLiteral("otpauth://broken"));
  QTest::keyClick(otp, Qt::Key_Return);
  QCOMPARE(otp->text(), QStringLiteral("otpauth://broken"));

  // An empty field has nothing to normalise and stays empty.
  otp->clear();
  QTest::keyClick(otp, Qt::Key_Return);
  QVERIFY(otp->text().isEmpty());
}

/**
 * @brief A value that came from the entry and was not touched is written
 *        back byte-for-byte: a backup code like 12345678 (which looks like
 *        base32), and an otpauth:// URI too. Only a value typed or pasted
 *        into the field is canonicalised on save.
 */
void tst_passworddialog::otpUntouchedValueIsWrittenBackVerbatim() {
  FakePass pass;
  AppSettings s = QtPassSettings::load();
  s.useTemplate = true;
  s.passTemplate = QStringLiteral("OTP");
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  pass.deliverShow(QStringLiteral("secret\nOTP: 12345678\n"));
  okButton(d)->click();
  QVERIFY2(
      pass.insertedContent.contains(QStringLiteral("OTP: 12345678\n")),
      qPrintable("an untouched value must be kept:\n" + pass.insertedContent));

  FakePass uriPass;
  PasswordDialog e(&uriPass, s, QStringLiteral("entry.gpg"), false);
  uriPass.deliverShow(QStringLiteral(
      "secret\nOTP: otpauth://totp/x?secret=jbswy3dpehpk3pxp\n"));
  okButton(e)->click();
  QVERIFY2(uriPass.insertedContent.contains(QStringLiteral(
               "\nOTP: otpauth://totp/x?secret=jbswy3dpehpk3pxp\n")),
           qPrintable("an untouched URI must be kept as written:\n" +
                      uriPass.insertedContent));
}

/**
 * @brief OTP settings with capitalised parameter names survive a save. An
 *        untouched line is written back as it was read; one typed in is
 *        canonicalised and keeps its values: it used to come out as a
 *        6-digit, 30-second, SHA-1 account.
 */
void tst_passworddialog::otpCapitalisedParametersSurviveAnUneditedSave() {
  AppSettings s = QtPassSettings::load();
  s.useTemplate = true;
  s.passTemplate = QStringLiteral("OTP");
  const QString line =
      QStringLiteral("OTP: otpauth://totp/ACME:bob?secret=JBSWY3DPEHPK3PXP&"
                     "Issuer=ACME&Algorithm=SHA256&Digits=8&Period=60\n");

  FakePass untouched;
  PasswordDialog d(&untouched, s, QStringLiteral("entry.gpg"), false);
  untouched.deliverShow(QStringLiteral("secret\n") + line);
  okButton(d)->click();
  QVERIFY2(untouched.insertedContent.contains(line),
           qPrintable(untouched.insertedContent));

  FakePass typed;
  PasswordDialog e(&typed, s, QStringLiteral("entry.gpg"), false);
  typed.deliverShow(QStringLiteral("secret\n") + line);
  auto *otp = e.findChild<QLineEdit *>(QStringLiteral("OTP"));
  QVERIFY(otp != nullptr);
  otp->setCursorPosition(static_cast<int>(otp->text().size()));
  QTest::keyClicks(otp, QStringLiteral("x"));
  QTest::keyClick(otp, Qt::Key_Backspace);
  okButton(e)->click();
  const QString saved = typed.insertedContent;
  QVERIFY2(saved.contains(QStringLiteral("digits=8")), qPrintable(saved));
  for (const QString &kept :
       {QStringLiteral("period=60"), QStringLiteral("algorithm=SHA256"),
        QStringLiteral("issuer=ACME")}) {
    QVERIFY2(saved.contains(kept), qPrintable(saved));
  }
  QVERIFY2(!saved.contains(QStringLiteral("Digits=8")),
           qPrintable("a typed-in URI is canonicalised:\n" + saved));
}

/**
 * @brief Recovery codes noted after a `#` behind the OTP URI survive a save
 *        that changes another field: the canonicalised URI dropped them.
 */
void tst_passworddialog::otpTextAfterAHashSurvivesASave() {
  FakePass pass;
  AppSettings s = QtPassSettings::load();
  s.useTemplate = true;
  s.passTemplate = QStringLiteral("OTP");
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  pass.deliverShow(QStringLiteral(
      "old password\nOTP: otpauth://totp/Example:alice?secret="
      "JBSWY3DPEHPK3PXP&issuer=Example#7f3a9-1c2d4 8b6e0-5a9f1\n"));
  auto *password = d.findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  QVERIFY(password != nullptr);
  password->setText(QStringLiteral("new password"));
  okButton(d)->click();
  QVERIFY2(pass.insertedContent.contains(
               QStringLiteral("#7f3a9-1c2d4 8b6e0-5a9f1\n")),
           qPrintable(pass.insertedContent));

  // Typed in, the field is canonicalised, and the text after "#" still
  // comes along.
  FakePass typed;
  PasswordDialog e(&typed, s, QStringLiteral("entry.gpg"), false);
  typed.deliverShow(QStringLiteral(
      "old password\nOTP: otpauth://totp/Example:alice?secret="
      "JBSWY3DPEHPK3PXP&issuer=Example#7f3a9-1c2d4 8b6e0-5a9f1\n"));
  auto *otp = e.findChild<QLineEdit *>(QStringLiteral("OTP"));
  QVERIFY(otp != nullptr);
  otp->setCursorPosition(static_cast<int>(otp->text().size()));
  QTest::keyClicks(otp, QStringLiteral("x"));
  QTest::keyClick(otp, Qt::Key_Backspace);
  okButton(e)->click();
  QVERIFY2(
      typed.insertedContent.contains(QStringLiteral("digits=6")),
      qPrintable("a typed-in URI is canonicalised:\n" + typed.insertedContent));
  QVERIFY2(typed.insertedContent.contains(
               QStringLiteral("#7f3a9-1c2d4 8b6e0-5a9f1\n")),
           qPrintable(typed.insertedContent));
}

/**
 * @brief A URI naming a hash function QtPass does not have is kept as typed,
 *        with the field warning: it was canonicalised as SHA-1, so the saved
 *        line lost `algorithm=` and gave every client the wrong code. Another
 *        spelling of a supported one is canonicalised to that one.
 */
void tst_passworddialog::otpUnknownAlgorithmIsKeptAsTyped() {
  AppSettings s = QtPassSettings::load();
  s.useTemplate = true;
  s.passTemplate = QStringLiteral("OTP");
  const QString unknown =
      QStringLiteral("otpauth://totp/Example:alice?secret=JBSWY3DPEHPK3PXP&"
                     "issuer=Example&algorithm=SHA384&digits=6&period=30");

  FakePass pass;
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), true);
  pass.deliverShow(QString());
  auto *otp = d.findChild<QLineEdit *>(QStringLiteral("OTP"));
  QVERIFY(otp != nullptr);
  otp->setFocus();
  QTest::keyClicks(otp, unknown);
  QCOMPARE(
      otp->toolTip(),
      QStringLiteral("The algorithm in this otpauth:// link is not supported. "
                     "QtPass supports SHA1, SHA256 and SHA512."));
  okButton(d)->click();
  QVERIFY2(pass.insertedContent.contains(QStringLiteral("\nOTP: ") + unknown +
                                         QStringLiteral("\n")),
           qPrintable(pass.insertedContent));

  FakePass spelled;
  PasswordDialog e(&spelled, s, QStringLiteral("entry.gpg"), true);
  spelled.deliverShow(QString());
  auto *field = e.findChild<QLineEdit *>(QStringLiteral("OTP"));
  QVERIFY(field != nullptr);
  field->setFocus();
  QTest::keyClicks(field,
                   QStringLiteral("otpauth://totp/x?secret="
                                  "JBSWY3DPEHPK3PXP&algorithm=HmacSHA256"));
  QVERIFY(field->toolTip().isEmpty());
  okButton(e)->click();
  QVERIFY2(spelled.insertedContent.contains(QStringLiteral("algorithm=SHA256")),
           qPrintable(spelled.insertedContent));
  QVERIFY2(!spelled.insertedContent.contains(QStringLiteral("HmacSHA256")),
           qPrintable(spelled.insertedContent));
}

/**
 * @brief A pasted Google Authenticator export is kept as typed, with the
 *        field warning: it was saved as otpauth://totp/...?secret= made of
 *        the letters left over from its base64 payload.
 */
void tst_passworddialog::otpOtherUriSchemeIsKeptAsTyped() {
  AppSettings s = QtPassSettings::load();
  s.useTemplate = true;
  s.passTemplate = QStringLiteral("OTP");
  const QString exported = QStringLiteral(
      "otpauth-migration://offline?data=CjUKCkhlbGxvId6tvu8SGEV4YW1wbGU6YWxp"
      "Y2VAZ29vZ2xlLmNvbRoHRXhhbXBsZSABKAEwAhABGAEgAA%3D%3D");
  FakePass pass;
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), true);
  pass.deliverShow(QString());
  auto *otp = d.findChild<QLineEdit *>(QStringLiteral("OTP"));
  QVERIFY(otp != nullptr);
  otp->setFocus();
  QTest::keyClicks(otp, exported);
  QCOMPARE(
      otp->toolTip(),
      QStringLiteral("This is not a TOTP secret or an otpauth://totp/ link."));
  okButton(d)->click();
  QVERIFY2(pass.insertedContent.contains(QStringLiteral("\nOTP: ") + exported +
                                         QStringLiteral("\n")),
           qPrintable(pass.insertedContent));
}

/**
 * @brief An entry storing its secret under `totp:` leaves the template's
 *        `OTP` widget empty; validation must follow the populated field.
 */
void tst_passworddialog::otpPopulatedFieldWinsOverTheEmptyTemplateOne() {
  FakePass pass;
  AppSettings s = allFieldsSettings();
  s.passTemplate = QStringLiteral("OTP");
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  pass.deliverShow(QStringLiteral("secret\ntotp: otpauth://broken\n"));
  auto *templ = d.findChild<QLineEdit *>(QStringLiteral("OTP"));
  auto *stored = d.findChild<QLineEdit *>(QStringLiteral("totp"));
  QVERIFY(templ != nullptr && stored != nullptr);
  QVERIFY(templ->text().isEmpty());

  QVERIFY2(!stored->placeholderText().isEmpty(),
           "the populated field must be the hooked one");
  QCOMPARE(stored->toolTip(),
           QStringLiteral("This otpauth:// link cannot be read."));
  QVERIFY2(templ->toolTip().isEmpty(),
           "the empty template widget must not carry the warning");
}

/**
 * @brief Renaming the only OTP field to a plain name makes it an ordinary
 *        field: the warning icon goes with the OTP role, and editing the value
 *        afterwards (its textChanged hook is still wired) must neither flag it
 *        again nor crash for want of an OTP field.
 */
void tst_passworddialog::renamingTheOtpFieldAwayDropsItsValidation() {
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  pass.deliverShow(QStringLiteral("secret\ntotp: otpauth://broken\n"));
  auto *line = d.findChild<QLineEdit *>(QStringLiteral("totp"));
  QVERIFY(line != nullptr);
  QCOMPARE(line->toolTip(),
           QStringLiteral("This otpauth:// link cannot be read."));
  const int flagged = line->actions().size();

  FieldLabel *label = fieldLabel(d, QStringLiteral("totp"));
  QVERIFY(label != nullptr);
  label->startEdit();
  auto *editor = d.findChild<QLineEdit *>(QStringLiteral("fieldNameEditor"));
  QVERIFY(editor != nullptr);
  editor->setText(QStringLiteral("backup"));
  QTest::keyClick(editor, Qt::Key_Return);
  QCOMPARE(line->objectName(), QStringLiteral("backup"));
  QCOMPARE(line->actions().size(), flagged - 1);

  line->setText(QStringLiteral("otpauth://also broken"));
  QVERIFY2(line->actions().size() == flagged - 1,
           "a field that is no longer the OTP one must not be flagged");
  QVERIFY2(d.getPassword().contains(
               QStringLiteral("backup: otpauth://also broken\n")),
           qPrintable(d.getPassword()));
}

/**
 * @brief The "typed in" mark belongs to the field, not to the dialog: typing
 *        into a field that used to be the OTP one (renamed away) says nothing
 *        about the field that is the OTP one now, whose loaded value (a backup
 *        code that happens to look like base32) is written back as it was.
 */
void tst_passworddialog::
    typingInARenamedAwayOtpFieldLeavesTheCurrentOneAlone() {
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  pass.deliverShow(
      QStringLiteral("secret\ntotp: JBSWY3DPEHPK3PXP\notp: 12345678\n"));
  auto *totp = d.findChild<QLineEdit *>(QStringLiteral("totp"));
  auto *otp = d.findChild<QLineEdit *>(QStringLiteral("otp"));
  QVERIFY(totp != nullptr && otp != nullptr);

  d.activateWindow();
  QVERIFY(QTest::qWaitForWindowActive(&d));
  // The rows were added to the form after the dialog was shown; setFocus()
  // on a widget that is not visible yet does nothing.
  QTRY_VERIFY(totp->isVisible() && otp->isVisible());
  FieldLabel *label = fieldLabel(d, QStringLiteral("totp"));
  QVERIFY(label != nullptr);
  label->startEdit();
  auto *editor = d.findChild<QLineEdit *>(QStringLiteral("fieldNameEditor"));
  QVERIFY(editor != nullptr);
  QTRY_VERIFY(editor->hasFocus());
  // Typed, not setText(): a programmatic change leaves the editor
  // unedited, and an unedited line edit emits no editingFinished when it
  // loses the focus. Leaving it commits the name; Return would too, but it
  // also reaches the dialog's default button and accepts the whole dialog,
  // and the rest of this test needs a dialog the user is still working in.
  QTest::keyClicks(editor, QStringLiteral("seed"));
  otp->setFocus();
  QCOMPARE(totp->objectName(), QStringLiteral("seed"));
  QVERIFY(d.isVisible());

  // Type in the renamed field, then leave it: its editingFinished is the
  // stale hook, and it must not reach the field that is the OTP one now.
  QSignalSpy leftTheRenamedField(totp, &QLineEdit::editingFinished);
  totp->setFocus();
  QTRY_VERIFY(totp->hasFocus());
  QTest::keyClicks(totp, QStringLiteral("x"));
  otp->setFocus();
  QTRY_COMPARE(leftTheRenamedField.count(), 1);
  QCOMPARE(otp->text(), QStringLiteral("12345678"));
  // And leaving the OTP field itself keeps its loaded value.
  totp->setFocus();
  QCOMPARE(otp->text(), QStringLiteral("12345678"));
  okButton(d)->click();
  QVERIFY2(pass.insertedContent.contains(QStringLiteral("otp: 12345678\n")),
           qPrintable(pass.insertedContent));
  QVERIFY(pass.insertedContent.contains(
      QStringLiteral("seed: JBSWY3DPEHPK3PXPx\n")));
}

/**
 * @brief Removing the OTP field the user typed in, while it has the focus,
 *        must not rewrite the field that becomes the OTP one: hiding the
 *        removed line emits editingFinished(), which used to run the
 *        normalisation on whatever otpLineEdit() found next.
 */
void tst_passworddialog::removingTheFocusedOtpFieldRewritesNoOtherField() {
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  pass.deliverShow(
      QStringLiteral("secret\ntotp: JBSWY3DPEHPK3PXP\notp: 12345678\n"));
  QPointer<QLineEdit> totp = d.findChild<QLineEdit *>(QStringLiteral("totp"));
  auto *otp = d.findChild<QLineEdit *>(QStringLiteral("otp"));
  QVERIFY(totp != nullptr && otp != nullptr);
  d.activateWindow();
  QVERIFY(QTest::qWaitForWindowActive(&d));
  totp->setFocus();
  QTest::keyClicks(totp, QStringLiteral("A"));
  QTRY_VERIFY(totp->hasFocus());
  auto *remove =
      totp->findChild<QAction *>(QStringLiteral("removeFieldAction"));
  QVERIFY(remove != nullptr);
  remove->trigger();
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY(totp.isNull());
  QCOMPARE(otp->text(), QStringLiteral("12345678"));
  okButton(d)->click();
  QVERIFY2(pass.insertedContent.contains(QStringLiteral("otp: 12345678\n")),
           qPrintable(pass.insertedContent));
  QVERIFY(!pass.insertedContent.contains(QStringLiteral("totp")));
}

/**
 * @brief Removing a field while its name is being edited takes the editor
 *        with it: the editor is a sibling of the label, not a child, and
 *        stayed behind as a focused widget holding the old name.
 */
void tst_passworddialog::removingAFieldWhileRenamingItClosesTheEditor() {
  FakePass pass;
  PasswordDialog d(&pass, allFieldsSettings(), QStringLiteral("entry.gpg"),
                   false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  pass.deliverShow(QStringLiteral("secret\nlogin: bob\nurl: example.com\n"));
  FieldLabel *label = fieldLabel(d, QStringLiteral("login"));
  QVERIFY(label != nullptr);
  label->startEdit();
  QPointer<QLineEdit> editor =
      d.findChild<QLineEdit *>(QStringLiteral("fieldNameEditor"));
  QVERIFY(editor != nullptr);
  editor->setText(QStringLiteral("changed"));
  auto *line = d.findChild<QLineEdit *>(QStringLiteral("login"));
  QVERIFY(line != nullptr);
  line->findChild<QAction *>(QStringLiteral("removeFieldAction"))->trigger();
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY2(editor.isNull(), "the editor must go with its label");
  QVERIFY(d.findChild<QLineEdit *>(QStringLiteral("fieldNameEditor")) ==
          nullptr);
  QVERIFY(!d.getPassword().contains(QStringLiteral("login")));
}

/**
 * @brief A shown dialog whose focused OTP field was typed in can be destroyed:
 *        QDialog's destructor hides the window, the focus leaves the field,
 *        editingFinished() fires, and the slot it reached belonged to the
 *        PasswordDialog part that was already gone (a debug build asserted).
 */
void tst_passworddialog::destroyingAShownDialogWithATypedOtpFieldIsSafe() {
  FakePass pass;
  AppSettings s = QtPassSettings::load();
  s.useTemplate = true;
  s.passTemplate = QStringLiteral("OTP");
  auto *d = new PasswordDialog(&pass, s, QStringLiteral("entry.gpg"), false);
  d->show();
  QVERIFY(QTest::qWaitForWindowExposed(d));
  pass.deliverShow(QStringLiteral("secret\nOTP: JBSWY3DPEHPK3PXP\n"));
  auto *otp = d->findChild<QLineEdit *>(QStringLiteral("OTP"));
  QVERIFY(otp != nullptr);
  d->activateWindow();
  QVERIFY(QTest::qWaitForWindowActive(d));
  otp->setFocus();
  QTest::keyClicks(otp, QStringLiteral("A"));
  QTRY_VERIFY(otp->hasFocus());
  delete d;
  QVERIFY(pass.insertedContent.isEmpty());
}

/**
 * @brief A shown dialog whose field name is being edited can be destroyed:
 *        hiding it takes the focus from the editor, whose editingFinished()
 *        commits the rename into a slot of the dialog — which must still be
 *        whole when that runs.
 */
void tst_passworddialog::destroyingAShownDialogWithAnOpenRenameEditorIsSafe() {
  FakePass pass;
  auto *d = new PasswordDialog(&pass, allFieldsSettings(),
                               QStringLiteral("entry.gpg"), false);
  d->show();
  QVERIFY(QTest::qWaitForWindowExposed(d));
  d->activateWindow();
  QVERIFY(QTest::qWaitForWindowActive(d));
  pass.deliverShow(QStringLiteral("secret\nlogin: bob\nurl: example.com\n"));
  FieldLabel *label = fieldLabel(*d, QStringLiteral("login"));
  QVERIFY(label != nullptr);
  // The row was added to the form after the dialog was shown; startEdit()
  // on a label that is not visible yet focuses nothing.
  QTRY_VERIFY(label->isVisible());
  label->startEdit();
  auto *editor = d->findChild<QLineEdit *>(QStringLiteral("fieldNameEditor"));
  QVERIFY(editor != nullptr);
  QTRY_VERIFY(editor->hasFocus());
  QTest::keyClicks(editor, QStringLiteral("x"));
  delete d;
  QVERIFY(pass.insertedContent.isEmpty());
}

/**
 * @brief The fields are filled again (setPassword(); a second decrypt no
 *        longer does it once the entry is loaded): they hold the entry's
 *        values once more, so what the user typed before is forgotten and a
 *        loaded value that looks like base32 is not rewritten on save.
 */
void tst_passworddialog::reloadingTheEntryForgetsWhatTheUserTyped() {
  FakePass pass;
  AppSettings s = QtPassSettings::load();
  s.useTemplate = true;
  s.passTemplate = QStringLiteral("OTP");
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  d.activateWindow();
  QVERIFY(QTest::qWaitForWindowActive(&d));
  pass.deliverShow(QStringLiteral("secret\nOTP: 12345678\n"));
  auto *otp = d.findChild<QLineEdit *>(QStringLiteral("OTP"));
  QVERIFY(otp != nullptr);
  otp->setFocus();
  QTRY_VERIFY(otp->hasFocus());
  QTest::keyClicks(otp, QStringLiteral("A"));

  d.setPassword(QStringLiteral("secret\nOTP: 12345678\n"));
  QCOMPARE(otp->text(), QStringLiteral("12345678"));
  okButton(d)->click();
  QVERIFY2(pass.insertedContent.contains(QStringLiteral("OTP: 12345678\n")),
           qPrintable(pass.insertedContent));
}

/**
 * @brief Which field is the OTP one is settled when the fields change, not
 *        by what the user types: an entry keeping its secret under `totp`
 *        leaves the template's empty `OTP` widget an ordinary field, and
 *        typing a secret into it neither flags it nor rewrites it, while
 *        `totp` stays the field that is validated and canonicalised.
 */
void tst_passworddialog::theHookedFieldStaysTheOtpFieldWhileTheUserTypes() {
  FakePass pass;
  AppSettings s = QtPassSettings::load();
  s.useTemplate = true;
  s.passTemplate = QStringLiteral("OTP");
  s.templateAllFields = true;
  PasswordDialog d(&pass, s, QStringLiteral("entry.gpg"), false);
  d.show();
  QVERIFY(QTest::qWaitForWindowExposed(&d));
  d.activateWindow();
  QVERIFY(QTest::qWaitForWindowActive(&d));
  pass.deliverShow(QStringLiteral("secret\ntotp: JBSWY3DPEHPK3PXP\n"));
  auto *tmpl = d.findChild<QLineEdit *>(QStringLiteral("OTP"));
  auto *totp = d.findChild<QLineEdit *>(QStringLiteral("totp"));
  QVERIFY(tmpl != nullptr && totp != nullptr);
  QTRY_VERIFY(tmpl->isVisible() && totp->isVisible());
  QVERIFY2(tmpl->text().isEmpty(), qPrintable(tmpl->text()));

  // Something that is not a secret, typed into the field that is not the
  // OTP one: left alone, not flagged.
  tmpl->setFocus();
  QTRY_VERIFY(tmpl->hasFocus());
  QTest::keyClicks(tmpl, QStringLiteral("not a secret"));
  totp->setFocus();
  QCOMPARE(tmpl->text(), QStringLiteral("not a secret"));
  QVERIFY2(tmpl->actions().isEmpty(), "an ordinary field is not flagged");
  QVERIFY(tmpl->toolTip().isEmpty());

  // The hooked field is still the one that gets canonicalised.
  QTRY_VERIFY(totp->hasFocus());
  totp->clear();
  QTest::keyClicks(totp, QStringLiteral("JBSWY3DPEHPK3PXP"));
  tmpl->setFocus();
  QVERIFY2(totp->text().startsWith(QStringLiteral("otpauth://totp/entry.gpg?")),
           qPrintable(totp->text()));
}

QTEST_MAIN(tst_passworddialog)
#include "tst_passworddialog.moc"
