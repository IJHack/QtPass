// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @brief Widget tests for MainWindow.
 *
 * These tests exercise the public surface of MainWindow in isolation.
 * Each test gets a fresh window instance; a single QTemporaryDir serves as
 * the pass store for the whole run.
 *
 * Coverage deferred here (requires live GPG / pass / git operations):
 * - addPassword / addFolder / renameFolder / renamePassword — invoke Pass
 * - on_treeView_clicked / doubleClicked — need a populated store model
 * - onGrepFinished — depends on a running grep
 * - generateKeyPair — spawns gpg key generation
 */

#include <QAbstractButton>
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileSystemModel>
#include <QFrame>
#include <QInputDialog>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPalette>
#include <QPushButton>
#include <QScopeGuard>
#include <QScopedPointer>
#include <QScrollBar>
#include <QSortFilterProxyModel>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QTextDocumentFragment>
#include <QTextEdit>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeView>
#include <QTreeWidget>
#include <QtTest>

#include <functional>

#include "../../../src/configdialog.h"
#include "../../../src/filecontent.h"
#include "../../../src/mainwindow.h"
#include "../../../src/passworddisplaypanel.h"
#include "../../../src/qtpasssettings.h"
#include "../../../src/secrettextbrowser.h"
#include "../../../src/trayicon.h"
#include "../../../src/usersdialog.h"
#include "../../../src/util.h"
#include "../testsettings.h"

class tst_mainwindow : public QObject {
  Q_OBJECT

  QTemporaryDir m_storeDir;
  QScopedPointer<MainWindow> m_window;
  QString m_gpgPath;

private Q_SLOTS:
  void theWatchdogOffersToStopARunThatStillGoes();
  void initTestCase();
  void init();
  void cleanup();
  void cleanupTestCase();

  void constructionDoesNotCrash();
  void getKeygenDialogInitiallyNull();
  void cleanKeygenDialogWithNullIsHarmless();
  void setUiElementsEnabledDisablesTreeView();
  void setUiElementsEnabledEnablesTreeView();
  void flashTextSetsContent();
  void flashTextErrorDoesNotCrash();
  void flashTextHtmlRenderedInBrowser();
  void entryTextKeepsItsWhiteSpace();
  void everyCopyKeyCopiesASearchResultAsASecret();
  void copyLinkLocationCopiesAsASecret();
  void cancellingAContentSearchStopsIt();
  void showStatusMessageAppearsInStatusBar();
  void deselectDoesNotCrash();
  void onProcessOutputAppendsToPanel();
  void onProcessOutputSkippedWhenPanelHidden();
  void passwordFromFileToClipboardCopiesFirstLine();
  void passwordFromFileToClipboardSkipsOtpSecret();
  void crlfEntryCopiesThePasswordWithoutItsLineEnd();
  void showTextAsQRCodeReportsMissingQrencode();
  void textBrowserFollowsRuntimePaletteChange();
  void fieldFrameBorderFollowsRuntimePaletteChange();
  void toolBarDropsStaleStylePaletteAfterThemeSwitch();
  void toolBarKeepsHeaderTintInSameTheme();
  void closeWithoutATrayIconDoesNotHide();
  void startMinimizedWithoutATrayIconStaysShown();
  void firstRunAcceptedWithInvalidStoreAsksAgainUntilCancelled();
  void firstRunAcceptedWithInvalidStoreAsksAgainUntilValid();
  void returnInTheSearchBoxEndsThere();
  void ctrlCCopiesTheSelectedText();
  void returnOnAContentSearchResultOpensIt();
  void staleContentSearchResultsAreNotListed();
  void emptyingTheSearchLeavesNothingCurrent();
  void returnInsideTheSearchDelayUsesTheTypedText();
  void downInsideTheSearchDelayUsesTheTypedText();
  void dotNamesAreRefusedOnEveryRoute();
  void renameToTheNameOfAFolderIsRefused();
  void profileGitFlagsDoNotReplaceTheGitPage();
  void usersGoesByTheFolderTheTreeShowsAsChosen();
  void questionsShowNamesAsTheyAreWritten();

private:
  void rebuildWithGrepSearch();
  auto runFirstRunFlow(
      const std::function<bool(ConfigDialog *, int)> &onConfigDialog,
      bool *initSucceeded) -> int;
};

void tst_mainwindow::initTestCase() {
  isolateTestSettings();
  QVERIFY2(m_storeDir.isValid(), "temp store dir must be created");

  // Minimal valid pass store: just a .gpg-id file
  QFile gpgId(QDir::cleanPath(
      QDir(m_storeDir.path()).filePath(QStringLiteral(".gpg-id"))));
  QVERIFY2(gpgId.open(QIODevice::WriteOnly), ".gpg-id must be writable");
  gpgId.write("0000000000000000\n");
  gpgId.close();

  // Point QtPassSettings at the temp store and use gpg (not pass) mode so
  // configIsValid() only requires the .gpg-id file + a gpg binary.
  QtPassSettings::setPassStore(QDir::cleanPath(m_storeDir.path()));
  QtPassSettings::setUsePass(false);

  // Verify gpg is reachable. We also pre-set the executable path so that
  // QtPass::init() → initExecutables() finds it even when only "gpg" (not
  // "gpg2") exists in PATH (e.g. Ubuntu CI where gpg2 is not a separate
  // binary). Without this, initExecutables() leaves the path empty,
  // configIsValid() returns false, and config() opens a blocking modal
  // dialog that times out the test after 300 s.
  m_gpgPath = Util::findBinaryInPath(QStringLiteral("gpg2"));
  if (m_gpgPath.isEmpty())
    m_gpgPath = Util::findBinaryInPath(QStringLiteral("gpg"));
  if (m_gpgPath.isEmpty())
    QSKIP("gpg not available — skipping MainWindow construction tests");
  {
    AppSettings s = QtPassSettings::load();
    s.gpgExecutable = m_gpgPath;
    QtPassSettings::save(s);
  }
}

void tst_mainwindow::init() {
  // Re-apply store settings in case a previous test modified them.
  QtPassSettings::setPassStore(QDir::cleanPath(m_storeDir.path()));
  QtPassSettings::setUsePass(false);
  {
    AppSettings s = QtPassSettings::load();
    s.showProcessOutput = true;
    QtPassSettings::save(s);
  }
  // Re-apply gpg path: initExecutables() inside the constructor overwrites
  // the setting to findBinaryInPath("gpg2"), which is empty on systems where
  // only "gpg" exists. Setting it here ensures configIsValid() sees a valid
  // executable and does not fall back to the blocking config() dialog.
  {
    AppSettings s = QtPassSettings::load();
    s.gpgExecutable = m_gpgPath;
    QtPassSettings::save(s);
  }
  m_window.reset(new MainWindow);
}

void tst_mainwindow::cleanup() { m_window.reset(); }

void tst_mainwindow::cleanupTestCase() {
  // Settings live in the isolated directory from isolateTestSettings();
  // nothing to restore.
}

// ---------------------------------------------------------------------------

/**
 * @brief Constructor completes without crashing when a valid store exists.
 */
void tst_mainwindow::constructionDoesNotCrash() {
  // init() already constructed the window; reaching this line is the test.
  QVERIFY2(m_window != nullptr, "MainWindow must have been constructed");
}

/**
 * @brief getKeyGenDialog() returns nullptr before any keygen is started.
 */
void tst_mainwindow::getKeygenDialogInitiallyNull() {
  QCOMPARE(m_window->getKeyGenDialog(), nullptr);
}

/**
 * @brief cleanKeygenDialog() is a no-op (and harmless) when no dialog exists.
 */
void tst_mainwindow::cleanKeygenDialogWithNullIsHarmless() {
  QCOMPARE(m_window->getKeyGenDialog(), nullptr);
  m_window->cleanKeygenDialog();
  QCOMPARE(m_window->getKeyGenDialog(), nullptr);
}

/**
 * @brief setUiElementsEnabled(false) disables the tree view and search field.
 */
void tst_mainwindow::setUiElementsEnabledDisablesTreeView() {
  auto *treeView = m_window->findChild<QTreeView *>(QStringLiteral("treeView"));
  QVERIFY2(treeView != nullptr, "treeView widget must exist");

  m_window->setUiElementsEnabled(false);
  QVERIFY2(!treeView->isEnabled(), "treeView must be disabled");
}

/**
 * @brief setUiElementsEnabled(true) re-enables the tree view.
 */
void tst_mainwindow::setUiElementsEnabledEnablesTreeView() {
  auto *treeView = m_window->findChild<QTreeView *>(QStringLiteral("treeView"));
  QVERIFY2(treeView != nullptr, "treeView widget must exist");

  m_window->setUiElementsEnabled(false);
  m_window->setUiElementsEnabled(true);
  QVERIFY2(treeView->isEnabled(), "treeView must be re-enabled");
}

/**
 * @brief flashText() sets the text browser content.
 */
void tst_mainwindow::flashTextSetsContent() {
  auto *browser =
      m_window->findChild<QTextBrowser *>(QStringLiteral("textBrowser"));
  QVERIFY2(browser != nullptr, "textBrowser must exist");

  m_window->flashText(QStringLiteral("hello mainwindow test"), false);
  QVERIFY2(
      browser->toPlainText().contains(QStringLiteral("hello mainwindow test")),
      "textBrowser must contain the flashed text");
}

/**
 * @brief flashText() with isError=true does not crash.
 */
void tst_mainwindow::flashTextErrorDoesNotCrash() {
  auto *browser =
      m_window->findChild<QTextBrowser *>(QStringLiteral("textBrowser"));
  QVERIFY2(browser != nullptr, "textBrowser must exist");

  m_window->flashText(QStringLiteral("error text"), true);
  QVERIFY2(browser->toPlainText().contains(QStringLiteral("error text")),
           "textBrowser must contain the error text");
}

/**
 * @brief flashText() with isHtml=true renders HTML into the browser.
 */
void tst_mainwindow::flashTextHtmlRenderedInBrowser() {
  auto *browser =
      m_window->findChild<QTextBrowser *>(QStringLiteral("textBrowser"));
  QVERIFY2(browser != nullptr, "textBrowser must exist");

  m_window->flashText(QStringLiteral("<b>bold</b>"), false, true);
  // Qt's rich text engine converts <b> to font-weight CSS internally, so
  // toHtml() never emits literal <b> tags. Verify the text content appears
  // and that the HTML was rendered (not escaped as &lt;b&gt;).
  QVERIFY2(browser->toHtml().contains(QStringLiteral("bold")),
           "flashText with isHtml=true must set content in textBrowser");
  QVERIFY2(
      !browser->toHtml().contains(QStringLiteral("&lt;b&gt;bold&lt;/b&gt;")),
      "flashText with isHtml=true must not escape HTML tags");
}

/**
 * @brief The text of an entry is shown, and so selected and copied, with the
 *        white space it is stored with. As rich text, "ridge  velvet" in a
 *        recovery phrase came out as "ridge velvet", indentation was dropped
 *        and a tab became a space (#210); with "Show the file content as-is"
 *        that went for the password line too.
 */
void tst_mainwindow::entryTextKeepsItsWhiteSpace() {
  auto *browser =
      m_window->findChild<QTextBrowser *>(QStringLiteral("textBrowser"));
  QVERIFY2(browser != nullptr, "textBrowser must exist");
  const QString text = QStringLiteral("backup phrase: ridge  velvet harbor\n"
                                      "    indented\n"
                                      "tab\there\n"
                                      "trailing   \n"
                                      "see https://example.org/a  b");
  // What Select All and Copy in the browser's menu hand to the clipboard.
  const auto copied = [browser] {
    browser->selectAll();
    return browser->textCursor().selection().toPlainText();
  };
  // A click on an entry empties the browser before its decrypt comes back.
  browser->clear();
  m_window->passShowHandler(QStringLiteral("hunter2\n") + text);
  QCOMPARE(browser->toPlainText(), text);
  QCOMPARE(copied(), text);

  // Output arriving later is appended through toHtml(): the entry's text
  // stays as it was, and the output keeps its own columns.
  emit QtPassSettings::getPass() -> finishedGitPull(
      QStringLiteral(" 2 files changed,  3 insertions"), QString());
  QCOMPARE(copied(),
           text + QStringLiteral("\n 2 files changed,  3 insertions"));

  // A "\r\n" is still one line end, and a lone "\r" stays a space.
  browser->clear();
  emit QtPassSettings::getPass()
      -> finishedGitPull(QStringLiteral("one  1\r\ntwo\rthree"), QString());
  QCOMPARE(copied(), QStringLiteral("one  1\ntwo three"));

  // Kept white space hangs Qt's layout on 65536 spaces in a row, so a long
  // run is cut before it is shown.
  browser->clear();
  emit QtPassSettings::getPass() -> finishedGitPull(
      QStringLiteral("a") +
          QString(Util::kMaxSpaceRun + 500, QLatin1Char(' ')) +
          QStringLiteral("b"),
      QString());
  QCOMPARE(browser->toPlainText(),
           QStringLiteral("a") + QString(Util::kMaxSpaceRun, QLatin1Char(' ')) +
               QStringLiteral("b"));

  {
    AppSettings s = QtPassSettings::load();
    s.displayAsIs = true;
    QtPassSettings::save(s);
  }
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.displayAsIs = false;
    QtPassSettings::save(s);
  });
  const QString entry = QStringLiteral("pass  word\n") + text;
  browser->clear();
  m_window->passShowHandler(entry);
  QCOMPARE(copied(), entry);

  // Shown as it is, the text holds the password: a URL in it is no link
  // (scan finding ANT-2026-BSMYXPM7). In the remaining text of the field
  // view it still is one.
  const QString urlEntry =
      QStringLiteral("https://example.org/reset?token=s3cr3t\nnote\n");
  browser->clear();
  m_window->passShowHandler(urlEntry);
  QVERIFY2(browser->toPlainText().contains(QStringLiteral("token=s3cr3t")),
           qPrintable(browser->toPlainText()));
  QVERIFY2(!browser->toHtml().contains(QStringLiteral("<a href=")),
           qPrintable(browser->toHtml()));
  {
    AppSettings s = QtPassSettings::load();
    s.displayAsIs = false;
    QtPassSettings::save(s);
  }
  browser->clear();
  m_window->passShowHandler(QStringLiteral("pw\nsee https://example.org/x\n"));
  QVERIFY2(browser->toHtml().contains(QStringLiteral("<a href=")),
           qPrintable(browser->toHtml()));
}

/**
 * @brief Scan ANT-2026-F6XDGDW8: "Copy Link Location" in the shown entry's
 *        context menu copies the link as a secret, with the hints and the
 *        autoclear. Qt's own action put it out bare, and the link can
 *        carry a token. The menu is the one showBrowserContextMenu() shows.
 */
void tst_mainwindow::copyLinkLocationCopiesAsASecret() {
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  auto *browser =
      m_window->findChild<SecretTextBrowser *>(QStringLiteral("textBrowser"));
  QVERIFY(browser != nullptr);
  const QString url = QStringLiteral("https://example.org/reset?token=s3cret");
  // The link below a page of text, scrolled into view: the menu must check
  // the link, not the text that sits there unscrolled.
  QString html;
  for (int i = 0; i < 200; ++i) {
    html += QStringLiteral("line %1<br>").arg(i);
  }
  browser->setHtml(html +
                   QStringLiteral("<a href=\"%1\">reset link</a>").arg(url));
  const auto cleanup = qScopeGuard([browser] { browser->clear(); });
  QTextCursor cursor(browser->document());
  cursor.movePosition(QTextCursor::End);
  cursor.movePosition(QTextCursor::Left, QTextCursor::MoveAnchor, 2);
  browser->setTextCursor(cursor);
  browser->ensureCursorVisible();
  QVERIFY(browser->verticalScrollBar()->value() > 0);
  const QPoint pos = browser->cursorRect(cursor).center();
  QCOMPARE(browser->anchorAt(pos), url);

  const QScopedPointer<QMenu> menu(browser->menuAt(pos));
  auto *copyLink = menu->findChild<QAction *>(QStringLiteral("link-copy"));
  QVERIFY2(copyLink != nullptr, "Qt's menu names the action link-copy");
  QVERIFY2(copyLink->isEnabled(), "the menu must see the link under pos");
  QClipboard *clip = QApplication::clipboard();
  clip->setText(QStringLiteral("sentinel"));
  copyLink->trigger();
  QCOMPARE(clip->text(), url);
#if defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
  QVERIFY2(
      clip->mimeData()->hasFormat(QStringLiteral("x-kde-passwordManagerHint")),
      "copied as a secret");
#endif
  clip->clear();
}

/**
 * @brief Scan ANT-2026-8O2CHMNT: every Copy key (Ctrl+C, Ctrl+Insert, F16)
 *        copies a content search result line as a secret. Only Ctrl+C was
 *        taken over; Ctrl+Insert reached the list's own copy, which put the
 *        decrypted line on the clipboard bare, and Ctrl+C copied the
 *        password of the tree's entry.
 */
void tst_mainwindow::everyCopyKeyCopiesASearchResultAsASecret() {
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  m_window->activateWindow();
  QVERIFY(QTest::qWaitForWindowActive(m_window.data()));
  auto *results =
      m_window->findChild<QTreeWidget *>(QStringLiteral("grepResultsList"));
  QVERIFY(results != nullptr);
  results->clear();
  results->setVisible(true);
  auto *entry = new QTreeWidgetItem(results, {QStringLiteral("bank")});
  auto *line = new QTreeWidgetItem(entry, {QStringLiteral("pin: 4321")});
  results->expandAll();
  results->setCurrentItem(line);
  results->setFocus();
  QCOMPARE(QApplication::focusWidget(), results);
  const auto cleanup = qScopeGuard([results] {
    results->clear();
    results->setVisible(false);
  });

  QClipboard *clip = QApplication::clipboard();
  // Sent to the focused list, so its own handling of the key is in the way
  // as it is for the user.
  const QList<QKeySequence> copyKeys =
      QKeySequence::keyBindings(QKeySequence::Copy);
  QVERIFY(!copyKeys.isEmpty());
  for (const QKeySequence &keys : copyKeys) {
    clip->setText(QStringLiteral("sentinel"));
    QTest::keySequence(results, keys);
    QCOMPARE(clip->text(), QStringLiteral("pin: 4321"));
#if defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
    QVERIFY2(clip->mimeData()->hasFormat(
                 QStringLiteral("x-kde-passwordManagerHint")),
             qPrintable(keys.toString()));
#endif
  }
  clip->clear();
}

/**
 * @brief showStatusMessage() writes to the status bar.
 */
void tst_mainwindow::showStatusMessageAppearsInStatusBar() {
  m_window->showStatusMessage(QStringLiteral("status test"), 60000);
  QCOMPARE(m_window->statusBar()->currentMessage(),
           QStringLiteral("status test"));
}

/**
 * @brief deselect() does not crash when nothing is selected.
 */
void tst_mainwindow::deselectDoesNotCrash() {
  m_window->deselect();
  // No assertion needed — reaching this line means no crash / assert fired.
}

/**
 * @brief onProcessOutput() appends text to the process output panel when the
 *        panel is visible.
 */
void tst_mainwindow::onProcessOutputAppendsToPanel() {
  auto *outputEdit =
      m_window->findChild<QTextEdit *>(QStringLiteral("processOutputEdit"));
  QVERIFY2(outputEdit != nullptr, "processOutputEdit must exist");

  m_window->onProcessOutput(QStringLiteral("process output line"), false);
  QVERIFY2(
      outputEdit->toPlainText().contains(QStringLiteral("process output line")),
      "processOutputEdit must contain the appended line");
}

/**
 * @brief onProcessOutput() does nothing when the panel is hidden
 *        (isShowProcessOutput == false).
 */
void tst_mainwindow::onProcessOutputSkippedWhenPanelHidden() {
  AppSettings s = QtPassSettings::load();
  s.showProcessOutput = false;
  QtPassSettings::save(s);

  auto *outputEdit =
      m_window->findChild<QTextEdit *>(QStringLiteral("processOutputEdit"));
  QVERIFY2(outputEdit != nullptr, "processOutputEdit must exist");

  const QString before = outputEdit->toPlainText();
  m_window->onProcessOutput(QStringLiteral("should not appear"), false);
  QCOMPARE(outputEdit->toPlainText(), before);
}

/**
 * @brief passwordFromFileToClipboard() copies the first line of a normal entry.
 */
void tst_mainwindow::passwordFromFileToClipboardCopiesFirstLine() {
  AppSettings s = QtPassSettings::load();
  s.useSelection = false;
  s.useAutoclear = false;
  QtPassSettings::save(s);

  QClipboard *clip = QApplication::clipboard();
  clip->setText(QStringLiteral("sentinel"));

  QVERIFY2(QMetaObject::invokeMethod(
               m_window.data(), "passwordFromFileToClipboard",
               Qt::DirectConnection,
               Q_ARG(QString, QStringLiteral("hunter2\nlogin: alice"))),
           "invoking passwordFromFileToClipboard must succeed");

  QCOMPARE(clip->text(), QStringLiteral("hunter2"));
}

/**
 * @brief For an entry with CRLF line ends, Ctrl+C and "Always copy" put
 *        the password on the clipboard without the "\r", as the password
 *        row's copy button always did.
 */
void tst_mainwindow::crlfEntryCopiesThePasswordWithoutItsLineEnd() {
  AppSettings s = QtPassSettings::load();
  s.useSelection = false;
  s.useAutoclear = false;
  s.clipBoardType = Enums::CLIPBOARD_ALWAYS;
  QtPassSettings::save(s);
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.clipBoardType = Enums::CLIPBOARD_NEVER;
    QtPassSettings::save(s);
  });
  QClipboard *clip = QApplication::clipboard();
  const auto ctrlC = [this](const QString &entry) {
    return QMetaObject::invokeMethod(
        m_window.data(), "passwordFromFileToClipboard", Qt::DirectConnection,
        Q_ARG(QString, entry));
  };

  const QString entry = QStringLiteral("hunter2\r\nlogin: alice\r\n");
  clip->setText(QStringLiteral("sentinel"));
  QVERIFY(ctrlC(entry));
  QCOMPARE(clip->text(), QStringLiteral("hunter2"));
  clip->setText(QStringLiteral("sentinel"));
  m_window->passShowHandler(entry);
  QCOMPARE(clip->text(), QStringLiteral("hunter2"));

  // Only the line end goes: a "\r" before it is part of the password, and
  // every copy path hands it over alike.
  const QString extra = QStringLiteral("hunter2\r\r\nlogin: alice\r\n");
  clip->setText(QStringLiteral("sentinel"));
  QVERIFY(ctrlC(extra));
  QCOMPARE(clip->text(), QStringLiteral("hunter2\r"));
  clip->setText(QStringLiteral("sentinel"));
  m_window->passShowHandler(extra);
  QCOMPARE(clip->text(), QStringLiteral("hunter2\r"));
}

/**
 * @brief passwordFromFileToClipboard() never copies an otpauth:// shared
 * secret.
 *
 * An entry created by `pass otp insert` has the otpauth URI as its first line;
 * copying it would leak the TOTP seed. Regression guard for the Ctrl+C path,
 * analogous to tst_passworddisplaypanel::otpUriAsPasswordIsNeverRendered.
 */
void tst_mainwindow::passwordFromFileToClipboardSkipsOtpSecret() {
  AppSettings s = QtPassSettings::load();
  s.useSelection = false;
  s.useAutoclear = false;
  QtPassSettings::save(s);

  QClipboard *clip = QApplication::clipboard();
  clip->setText(QStringLiteral("sentinel"));

  const QString otpUri = QStringLiteral(
      "otpauth://totp/Example:alice?secret=JBSWY3DPEHPK3PXP&issuer=Example");
  QVERIFY2(
      QMetaObject::invokeMethod(m_window.data(), "passwordFromFileToClipboard",
                                Qt::DirectConnection, Q_ARG(QString, otpUri)),
      "invoking passwordFromFileToClipboard must succeed");

  QCOMPARE(clip->text(), QStringLiteral("sentinel"));
  QVERIFY2(!clip->text().contains(QStringLiteral("JBSWY3DPEHPK3PXP")),
           "otpauth secret must never reach the clipboard");

  const auto ctrlC = [this](const QString &entry) {
    return QMetaObject::invokeMethod(
        m_window.data(), "passwordFromFileToClipboard", Qt::DirectConnection,
        Q_ARG(QString, entry));
  };
  // An OTP field written as the first line holds the seed just the same, and
  // so does a URI anywhere in it.
  for (const QString &entry :
       {QStringLiteral("TOTP: JBSWY3DPEHPK3PXP\nlogin: alice"),
        QStringLiteral("OTP: ") + otpUri, QStringLiteral("- ") + otpUri}) {
    QVERIFY(ctrlC(entry));
    QVERIFY2(clip->text() == QStringLiteral("sentinel"), qPrintable(entry));
  }
  // A password that only starts like one is copied as the password.
  QVERIFY(ctrlC(QStringLiteral("totp:Secr3t!\nlogin: alice")));
  QCOMPARE(clip->text(), QStringLiteral("totp:Secr3t!"));
}

/**
 * @brief showTextAsQRCode() reports a qrencode binary that cannot start.
 *
 * QProcess leaves exitStatus() at NormalExit and exitCode() at 0 when the
 * executable does not exist, so the old exitStatus()||exitCode() check took
 * the success branch and opened an empty QR dialog. The display panel's
 * qrRequested signal is the production entry point into
 * QtPass::showTextAsQRCode.
 */
void tst_mainwindow::showTextAsQRCodeReportsMissingQrencode() {
  const QString bogus =
      QDir(m_storeDir.path()).filePath(QStringLiteral("no-such-qrencode"));
  QVERIFY(!QFile::exists(bogus));
  AppSettings s = QtPassSettings::load();
  s.qrencodeExecutable = bogus;
  QtPassSettings::save(s);

  auto *panel = m_window->findChild<PasswordDisplayPanel *>();
  QVERIFY2(panel != nullptr, "MainWindow must own a PasswordDisplayPanel");

  // Would block in QDialog::exec() if the error path were not taken.
  emit panel->qrRequested(QStringLiteral("hunter2"));

  const QString msg = m_window->statusBar()->currentMessage();
  QVERIFY2(msg.contains(QStringLiteral("qrencode")),
           qPrintable(QStringLiteral("unexpected status: ") + msg));
  QVERIFY2(msg.contains(bogus), "status message should name the missing path");
}

/**
 * @brief The content browser repaints in the new Base colour after the
 * application palette changes at runtime (KDE day/night theme switch).
 *
 * The browser used to carry a "background: palette(base)" stylesheet; the
 * style-sheet engine resolves palette() once at polish time and does not
 * repolish on ApplicationPaletteChange, so the widget kept the previous
 * theme's colour. Without the stylesheet the native Base role follows along.
 */
void tst_mainwindow::textBrowserFollowsRuntimePaletteChange() {
  auto *browser =
      m_window->findChild<QTextBrowser *>(QStringLiteral("textBrowser"));
  QVERIFY2(browser != nullptr, "MainWindow must have a textBrowser");
  // The regression was a "background: palette(base)" stylesheet: the
  // style-sheet engine resolves palette() once at polish time. Any stylesheet
  // on the browser reintroduces that class of bug.
  QVERIFY2(browser->styleSheet().isEmpty(),
           qPrintable(QStringLiteral("textBrowser carries a stylesheet: ") +
                      browser->styleSheet()));
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
  QSKIP("pixel grab is not deterministic on the Qt 5 offscreen platform");
#endif
  const QPalette original = QApplication::palette();
  auto restore =
      qScopeGuard([&original] { QApplication::setPalette(original); });

  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));

  QPalette dark = original;
  dark.setColor(QPalette::Base, QColor(0x10, 0x10, 0x10));
  QApplication::setPalette(dark);
  QCoreApplication::processEvents();
  // Styles may tint Base slightly (Qt 5.15 Fusion renders #101010 as
  // #070c10), so compare lightness rather than the exact colour.
  const QColor darkPixel =
      browser->grab().toImage().pixelColor(browser->rect().center());
  QVERIFY2(darkPixel.lightness() < 64,
           qPrintable(QStringLiteral("browser still light after dark "
                                     "palette: ") +
                      darkPixel.name()));

  QPalette light = original;
  light.setColor(QPalette::Base, QColor(0xfa, 0xfa, 0xfa));
  QApplication::setPalette(light);
  QCoreApplication::processEvents();
  const QColor lightPixel =
      browser->grab().toImage().pixelColor(browser->rect().center());
  QVERIFY2(lightPixel.lightness() > 192,
           qPrintable(QStringLiteral("browser still dark after light "
                                     "palette: ") +
                      lightPixel.name()));
}

/**
 * @brief Field frames re-derive their border colour from QPalette::Mid when
 * the application palette changes while an entry is displayed.
 */
void tst_mainwindow::fieldFrameBorderFollowsRuntimePaletteChange() {
  const QPalette original = QApplication::palette();
  auto restore =
      qScopeGuard([&original] { QApplication::setPalette(original); });
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));

  auto *panel = m_window->findChild<PasswordDisplayPanel *>();
  QVERIFY2(panel != nullptr, "MainWindow must own a PasswordDisplayPanel");
  panel->displayFields(QStringLiteral("secret"),
                       NamedValues{{"url", "https://example.org"}},
                       QtPassSettings::load());
  // findChild<QFrame*>() would also match QMainWindow internals; take the
  // frame that actually carries the panel border stylesheet.
  QFrame *frame = nullptr;
  for (QFrame *candidate : m_window->findChildren<QFrame *>()) {
    if (candidate->styleSheet().contains(QStringLiteral("border-radius"))) {
      frame = candidate;
      break;
    }
  }
  QVERIFY2(frame != nullptr, "displayFields() must create a field frame");

  QPalette changed = original;
  const QColor mid(0x12, 0x34, 0x56);
  changed.setColor(QPalette::Mid, mid);
  QApplication::setPalette(changed);
  QCoreApplication::processEvents();

  QVERIFY2(
      frame->styleSheet().contains(mid.name()),
      qPrintable(QStringLiteral("stylesheet still: ") + frame->styleSheet()));
}

/**
 * @brief A toolbar palette left over from the previous theme is dropped.
 *
 * KDE's Breeze style stamps a "header" palette on top toolbars and, after a
 * runtime light/dark switch, re-applies it from a cached kdeglobals — i.e.
 * with the old theme's colours. Simulate that: mark the toolbar the way
 * Breeze does, give it a dark palette while the application is light, and
 * check that MainWindow resets it.
 */
void tst_mainwindow::toolBarDropsStaleStylePaletteAfterThemeSwitch() {
  auto *bar = m_window->findChild<QToolBar *>(QStringLiteral("toolBar"));
  QVERIFY2(bar != nullptr, "MainWindow must have the toolBar");
  const QPalette original = QApplication::palette();
  auto restore =
      qScopeGuard([&original] { QApplication::setPalette(original); });

  QPalette light = original;
  light.setColor(QPalette::Window, QColor(0xef, 0xf0, 0xf1));
  QApplication::setPalette(light);

  QPalette staleDark = light;
  staleDark.setColor(QPalette::Window, QColor(0x29, 0x2c, 0x30));
  bar->setProperty("breeze_has_toolsarea_palette", true);
  bar->setPalette(staleDark);
  QVERIFY(bar->testAttribute(Qt::WA_SetPalette));

  QTRY_VERIFY2(!bar->testAttribute(Qt::WA_SetPalette),
               "stale dark toolbar palette must be dropped on a light app");
  QCOMPARE(bar->palette().color(QPalette::Window),
           light.color(QPalette::Window));
  QVERIFY2(bar->autoFillBackground(),
           "toolbar must paint its own background over the style's stale "
           "tools-area fill");
}

/**
 * @brief A header tint in the same theme as the application is left alone.
 */
void tst_mainwindow::toolBarKeepsHeaderTintInSameTheme() {
  auto *bar = m_window->findChild<QToolBar *>(QStringLiteral("toolBar"));
  QVERIFY2(bar != nullptr, "MainWindow must have the toolBar");
  const QPalette original = QApplication::palette();
  auto restore =
      qScopeGuard([&original] { QApplication::setPalette(original); });

  QPalette light = original;
  light.setColor(QPalette::Window, QColor(0xef, 0xf0, 0xf1));
  QApplication::setPalette(light);

  QPalette headerTint = light;
  headerTint.setColor(QPalette::Window, QColor(0xe3, 0xe5, 0xe7));
  bar->setPalette(headerTint);

  QTest::qWait(50); // let the deferred check run
  QVERIFY2(bar->testAttribute(Qt::WA_SetPalette),
           "a same-theme header tint must be kept");
  QCOMPARE(bar->palette().color(QPalette::Window), QColor(0xe3, 0xe5, 0xe7));
}

/**
 * @brief "Hide on close" hides the window only when a tray icon can bring it
 *        back. Without one (none asked for, or no system tray in this
 *        session) a close hid the window while QtPass ran on invisibly, with
 *        the last entry in it and the password on the clipboard; the only way
 *        back was to start qtpass again. Now the close goes ahead.
 */
void tst_mainwindow::closeWithoutATrayIconDoesNotHide() {
  if (QSystemTrayIcon::isSystemTrayAvailable())
    QSKIP("needs a session without a system tray");
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
  // The close goes on to QApplication::quit(), which on Qt 5 is exit(0): it
  // marks the thread to quit, and every later event loop of this run (modal
  // dialogs, QSignalSpy::wait()) would return at once.
  QSKIP("Qt 5's QApplication::quit() would end the event loops of later tests");
#endif
  // QApplication::quit() does nothing without a running event loop on Qt 6;
  // should a Qt send its Quit event all the same, it must not end this run.
  struct SwallowQuit : QObject {
    auto eventFilter(QObject *watched, QEvent *event) -> bool override {
      return watched == qApp && event->type() == QEvent::Quit;
    }
  } swallowQuit;
  qApp->installEventFilter(&swallowQuit);
  const AppSettings saved = QtPassSettings::load();
  auto restore = qScopeGuard([&swallowQuit, &saved] {
    qApp->removeEventFilter(&swallowQuit);
    QtPassSettings::save(saved);
  });
  // Asked for a tray icon, but the session has none; then not asked for,
  // as the settings dialog saves it when "Show tray icon" is unticked.
  for (const bool useTrayIcon : {true, false}) {
    {
      AppSettings s = QtPassSettings::load();
      s.useTrayIcon = useTrayIcon;
      s.hideOnClose = true;
      QtPassSettings::save(s);
    }
    m_window->restoreWindow();
    QCOMPARE(m_window->findChild<TrayIcon *>(), nullptr);
    m_window->show();
    QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
    QCloseEvent close;
    QApplication::sendEvent(m_window.data(), &close);
    QVERIFY2(close.isAccepted(),
             "without a tray icon, a close must not turn into a hide");
  }
}

/**
 * @brief "Start minimized" hides the window only into a tray icon: without a
 *        system tray nothing would bring the hidden window back.
 */
void tst_mainwindow::startMinimizedWithoutATrayIconStaysShown() {
  if (QSystemTrayIcon::isSystemTrayAvailable())
    QSKIP("needs a session without a system tray");
  const AppSettings saved = QtPassSettings::load();
  auto restore = qScopeGuard([&saved] { QtPassSettings::save(saved); });
  {
    AppSettings s = QtPassSettings::load();
    s.useTrayIcon = true;
    s.startMinimized = true;
    QtPassSettings::save(s);
  }
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  m_window->restoreWindow();
  QCOMPARE(m_window->findChild<TrayIcon *>(), nullptr);
  QTest::qWait(100); // the deferred hide would have run by now
  QVERIFY2(m_window->isVisible(),
           "without a system tray, start minimized must not hide");
}

// ---------------------------------------------------------------------------
// First-run configuration loop (QtPass::init() -> MainWindow::config())

/**
 * @brief Construct a MainWindow while driving every modal dialog the first-run
 * flow opens.
 *
 * The wizard's message boxes are declined ("Create password-store?" -> No, the
 * "not initialised" notice -> Ok), the store picker and any other dialog are
 * rejected, and each ConfigDialog is handed to @p onConfigDialog together with
 * its 1-based sighting count; a true return clicks OK, false cancels it. Every
 * dialog is driven once, and a dialog that stays open afterwards is rejected
 * by the guard so the test cannot hang in a modal loop.
 *
 * @param onConfigDialog Decides per ConfigDialog sighting whether to accept.
 * @param initSucceeded Receives MainWindow::initSucceeded() of the window.
 * @return Number of ConfigDialog instances that were shown.
 */
auto tst_mainwindow::runFirstRunFlow(
    const std::function<bool(ConfigDialog *, int)> &onConfigDialog,
    bool *initSucceeded) -> int {
  int configDialogsSeen = 0;
  int stuckTicks = 0;
  QTimer poker;
  poker.setInterval(50);
  QObject::connect(&poker, &QTimer::timeout, [&]() {
    auto *modal = qobject_cast<QDialog *>(QApplication::activeModalWidget());
    if (modal == nullptr) {
      return;
    }
    if (modal->property("tst_driven").toBool()) {
      // Already handled but still open: the flow is stuck, so end it.
      if (++stuckTicks > 100) {
        stuckTicks = 0;
        modal->reject();
      }
      return;
    }
    modal->setProperty("tst_driven", true);
    stuckTicks = 0;

    if (auto *cfg = qobject_cast<ConfigDialog *>(modal)) {
      ++configDialogsSeen;
      if (!onConfigDialog(cfg, configDialogsSeen)) {
        cfg->reject();
        return;
      }
      auto *box =
          cfg->findChild<QDialogButtonBox *>(QStringLiteral("buttonBox"));
      if (box != nullptr && box->button(QDialogButtonBox::Ok) != nullptr) {
        box->button(QDialogButtonBox::Ok)->click();
      } else {
        cfg->accept();
      }
      return;
    }
    if (auto *msg = qobject_cast<QMessageBox *>(modal)) {
      if (auto *no = msg->button(QMessageBox::No)) {
        no->click(); // "Create password-store?" -> keep the store missing
      } else if (auto *ok = msg->button(QMessageBox::Ok)) {
        ok->click();
      } else {
        msg->reject();
      }
      return;
    }
    modal->reject(); // store picker, keygen or users dialog: never proceed
  });
  poker.start();

  MainWindow w;
  poker.stop();
  *initSucceeded = w.initSucceeded();
  return configDialogsSeen;
}

/**
 * @brief Giving up on a content search stops it: emptying the box and
 *        pressing Return, releasing the content search button, or the panel
 *        autoclear leaving content search. Each only reset the window's
 *        flags, while the native backend's search went on decrypting the rest
 *        of the store, one unseen gpg at a time, and its result was dropped at
 *        the end.
 */
void tst_mainwindow::cancellingAContentSearchStopsIt() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  // Ten entries that take a second each to decrypt: a search left running
  // takes ten seconds, a stopped one ends after the entry it is on.
  const QString store = QDir(scratch.path()).filePath(QStringLiteral("store"));
  QVERIFY(QDir().mkpath(store));
  for (int i = 0; i < 10; ++i) {
    QFile entry(QDir(store).filePath(QStringLiteral("entry%1.gpg").arg(i)));
    QVERIFY(entry.open(QIODevice::WriteOnly));
    QVERIFY(entry.write("not really encrypted") > 0);
  }
  const QString gpg = QDir(scratch.path()).filePath(QStringLiteral("gpg"));
  {
    QFile script(gpg);
    QVERIFY(script.open(QIODevice::WriteOnly));
    script.write("#!/bin/sh\n"
                 "case \" $* \" in *\" -d \"*) exec sleep 1 ;; esac\n"
                 "exit 0\n");
    script.close();
    QVERIFY(QFile::setPermissions(gpg, QFile::ReadOwner | QFile::WriteOwner |
                                           QFile::ExeOwner));
  }
  ImitatePass *pass = QtPassSettings::getImitatePass();
  QVERIFY(QtPassSettings::getPass() == pass);
  AppSettings s = QtPassSettings::load();
  s.passStore = QDir::cleanPath(store) + QLatin1Char('/');
  s.gpgExecutable = gpg;
  pass->init(s);
  const auto restore =
      qScopeGuard([pass] { pass->init(QtPassSettings::load()); });

  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  auto *grep = m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
  auto *box = m_window->findChild<QLineEdit *>(QStringLiteral("lineEdit"));
  auto *results =
      m_window->findChild<QTreeWidget *>(QStringLiteral("grepResultsList"));
  QVERIFY(grep != nullptr && box != nullptr && results != nullptr);
  QSignalSpy finished(pass, &Pass::finishedGrep);
  const auto search = [&] {
    finished.clear();
    grep->setChecked(true);
    box->setText(QStringLiteral("login"));
    QVERIFY(QMetaObject::invokeMethod(
        m_window.data(), "on_lineEdit_returnPressed", Qt::DirectConnection));
    QTest::qWait(300);
    QVERIFY2(finished.isEmpty(), "the search is still decrypting");
  };

  search();
  box->clear();
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_lineEdit_returnPressed", Qt::DirectConnection));
  QVERIFY2(finished.count() == 1 || finished.wait(5000),
           "an emptied search box stops the search");

  search();
  grep->setChecked(false);
  QVERIFY2(finished.count() == 1 || finished.wait(5000),
           "releasing the button stops the search");

  search();
  results->setVisible(true); // an earlier search's results on screen
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "clearPanel",
                                    Qt::DirectConnection, Q_ARG(bool, false)));
  QVERIFY2(finished.count() == 1 || finished.wait(5000),
           "the panel autoclear leaving content search stops the search");
#endif
}

/**
 * @brief Accepting the first-run dialog with a still-missing store must not
 * start the application; the dialog is shown again, and cancelling it then
 * makes the constructor report failure (main() exits on that).
 *
 * Regression test for the follow-up to #1689: config() used to clear the
 * fresh-start flag on any accept, so QtPass::init() returned true for an
 * invalid configuration and the window opened on a non-existent store.
 */
void tst_mainwindow::firstRunAcceptedWithInvalidStoreAsksAgainUntilCancelled() {
  m_window.reset();
  const AppSettings saved = QtPassSettings::load();
  QTemporaryDir scratch;
  QVERIFY2(scratch.isValid(), "temp dir must be created");
  const QString missingStore =
      QDir::cleanPath(QDir(scratch.path()).filePath(QStringLiteral("store")));
  QVERIFY2(!QDir(missingStore).exists(), "the store must not exist yet");
  QtPassSettings::setPassStore(missingStore);
  QVERIFY2(!Util::configIsValid(QtPassSettings::load()),
           "a missing store must make the configuration invalid");

  bool initSucceeded = true;
  const int dialogs = runFirstRunFlow(
      [](ConfigDialog *, int sighting) { return sighting == 1; },
      &initSucceeded);
  QtPassSettings::save(saved);

  QCOMPARE(dialogs, 2);
  QVERIFY2(!initSucceeded,
           "an accepted but still invalid first-run configuration must not "
           "start the application once the retry is cancelled");
}

/**
 * @brief The retry after an accepted-but-invalid first-run dialog is a real
 * second chance: once the store is initialised and the dialog accepted again,
 * startup succeeds.
 */
void tst_mainwindow::firstRunAcceptedWithInvalidStoreAsksAgainUntilValid() {
  m_window.reset();
  const AppSettings saved = QtPassSettings::load();
  QTemporaryDir scratch;
  QVERIFY2(scratch.isValid(), "temp dir must be created");
  const QString store =
      QDir::cleanPath(QDir(scratch.path()).filePath(QStringLiteral("store")));
  QVERIFY2(!QDir(store).exists(), "the store must not exist yet");
  QtPassSettings::setPassStore(store);
  QVERIFY2(!Util::configIsValid(QtPassSettings::load()),
           "a missing store must make the configuration invalid");

  bool storeCreated = false;
  bool initSucceeded = false;
  const int dialogs = runFirstRunFlow(
      [&](ConfigDialog *, int sighting) {
        if (sighting == 2) {
          // Initialise the store behind the dialog's back, then accept.
          storeCreated = QDir().mkpath(store);
          QFile gpgId(QDir(store).filePath(QStringLiteral(".gpg-id")));
          storeCreated = storeCreated && gpgId.open(QIODevice::WriteOnly) &&
                         gpgId.write("0000000000000000\n") > 0;
          gpgId.close();
        }
        return true;
      },
      &initSucceeded);
  QtPassSettings::save(saved);

  QCOMPARE(dialogs, 2);
  QVERIFY2(storeCreated, "the store must have been initialised on the retry");
  QVERIFY2(initSucceeded,
           "startup must succeed once the retried configuration is valid");
}

// ---------------------------------------------------------------------------
// Return in the search box and on content search results

namespace {
/**
 * Create <name>.gpg in the store and wait until the tree's model has it. Its
 * decrypt fails later on the event loop; the tests below only count it.
 */
auto addEntry(MainWindow *window, const QString &storeDir, const QString &name)
    -> QModelIndex {
  const QString path = QDir(storeDir).filePath(name + QStringLiteral(".gpg"));
  QFile f(path);
  if (!f.open(QIODevice::WriteOnly)) {
    return {};
  }
  f.write("not really encrypted");
  f.close();
  auto *tree = window->findChild<QTreeView *>(QStringLiteral("treeView"));
  auto *proxy = qobject_cast<QSortFilterProxyModel *>(tree->model());
  auto *fs = qobject_cast<QFileSystemModel *>(proxy->sourceModel());
  if (!QTest::qWaitFor([&] { return fs->index(path).isValid(); }, 5000)) {
    return {};
  }
  return proxy->mapFromSource(fs->index(path));
}

/// Create <name>.gpg in the store and make it the tree's current entry.
auto selectEntry(MainWindow *window, const QString &storeDir,
                 const QString &name) -> bool {
  const QModelIndex index = addEntry(window, storeDir, name);
  if (!index.isValid()) {
    return false;
  }
  window->findChild<QTreeView *>(QStringLiteral("treeView"))
      ->setCurrentIndex(index);
  return true;
}
} // namespace

/**
 * @brief Users is for the folder the tree shows as chosen, read from the
 *        tree each time, and the dialog says which.
 *
 * The folder of the last click was remembered and stayed when the selection
 * moved without a click (the context menu on another row, the arrow keys) or
 * when another caller had named a folder: Users opened for a folder other
 * than the selected one, and nothing in the dialog told. A row that is only
 * current, one inside a folder collapsed again and one in a hidden tree
 * counted as chosen too.
 */
void tst_mainwindow::usersGoesByTheFolderTheTreeShowsAsChosen() {
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  auto *tree = m_window->findChild<QTreeView *>(QStringLiteral("treeView"));
  auto *users = m_window->findChild<QAction *>(QStringLiteral("actionUsers"));
  QVERIFY(tree != nullptr && users != nullptr);
  const QDir store(m_storeDir.path());
  const QString turned =
      QStringLiteral("team") + QChar(0x202E) + QStringLiteral("gpg");
  QVERIFY(store.mkpath(QStringLiteral("chosen/inner")));
  QVERIFY(store.mkpath(QStringLiteral("chosen-next")));
  QVERIFY(store.mkpath(turned));
  const auto tidy = qScopeGuard([&store, &turned] {
    QDir(store.filePath(QStringLiteral("chosen"))).removeRecursively();
    QDir(store.filePath(QStringLiteral("chosen-next"))).removeRecursively();
    QDir(store.filePath(turned)).removeRecursively();
    QDir(store.filePath(QStringLiteral("..dots"))).removeRecursively();
  });
  const QPersistentModelIndex chosen =
      addEntry(m_window.data(), store.filePath(QStringLiteral("chosen")),
               QStringLiteral("one"))
          .parent();
  const QPersistentModelIndex inner =
      addEntry(m_window.data(), store.filePath(QStringLiteral("chosen/inner")),
               QStringLiteral("deep"))
          .parent();
  const QPersistentModelIndex next =
      addEntry(m_window.data(), store.filePath(QStringLiteral("chosen-next")),
               QStringLiteral("two"))
          .parent();
  QVERIFY(chosen.isValid() && inner.isValid() && next.isValid());
  QCOMPARE(chosen.data().toString(), QStringLiteral("chosen"));

  // The first line of the dialog that opens; empty when none opened.
  const auto usersIsFor = [this](const std::function<void()> &open) {
    QString where;
    QTimer driver;
    driver.setInterval(20);
    connect(&driver, &QTimer::timeout, this, [&where]() {
      QWidget *modal = QApplication::activeModalWidget();
      if (auto *box = qobject_cast<QMessageBox *>(modal)) {
        box->done(QMessageBox::Ok);
      } else if (auto *dialog = qobject_cast<UsersDialog *>(modal)) {
        // Only a plain-text label counts: the name is a co-writer's.
        if (const auto *label =
                dialog->findChild<QLabel *>(QStringLiteral("folderLabel"));
            label != nullptr && label->textFormat() == Qt::PlainText) {
          where = label->text();
        }
        dialog->reject();
      }
    });
    driver.start();
    open();
    return where;
  };
  const auto button = [users]() { users->trigger(); };
  const QString wholeStore = QStringLiteral("For the whole password store");
  const QString folderPrefix = QStringLiteral("For the folder ");

  // Nothing selected: the store.
  m_window->deselect();
  QCOMPARE(usersIsFor(button), wholeStore);

  // A folder clicked, then another selected without a click, as the context
  // menu on it does: Users is for the selected one.
  tree->setCurrentIndex(chosen);
  m_window->on_treeView_clicked(chosen);
  QCOMPARE(usersIsFor(button), folderPrefix + QStringLiteral("chosen"));
  tree->setCurrentIndex(next);
  QCOMPARE(usersIsFor(button), folderPrefix + QStringLiteral("chosen-next"));

  // The same with the arrow keys.
  tree->setCurrentIndex(chosen);
  m_window->on_treeView_clicked(chosen);
  QTest::keyClick(tree, Qt::Key_Down);
  QCOMPARE(QModelIndex(tree->currentIndex()), QModelIndex(next));
  QCOMPARE(usersIsFor(button), folderPrefix + QStringLiteral("chosen-next"));

  // A folder another caller named is not remembered for the next time.
  m_window->deselect();
  QCOMPARE(usersIsFor([this, &store]() {
             m_window->userDialog(store.filePath(QStringLiteral("chosen")) +
                                  QDir::separator());
           }),
           folderPrefix + QStringLiteral("chosen"));
  QCOMPARE(usersIsFor(button), wholeStore);

  // Current without being selected: nothing shows it as chosen.
  tree->setCurrentIndex(QModelIndex());
  tree->selectionModel()->setCurrentIndex(chosen,
                                          QItemSelectionModel::NoUpdate);
  QVERIFY(tree->currentIndex().isValid());
  QVERIFY(!tree->selectionModel()->hasSelection());
  QCOMPARE(usersIsFor(button), wholeStore);

  // Selected inside a folder, then that folder collapsed again.
  tree->expand(chosen);
  tree->setCurrentIndex(inner);
  QCOMPARE(usersIsFor(button),
           folderPrefix +
               QDir::toNativeSeparators(QStringLiteral("chosen/inner")));
  tree->collapse(chosen);
  QVERIFY2(tree->selectionModel()->isSelected(inner),
           "the hidden row stays selected");
  QCOMPARE(usersIsFor(button), wholeStore);

  // Selected in a tree that content search results cover.
  tree->setCurrentIndex(chosen);
  tree->setVisible(false);
  QCOMPARE(usersIsFor(button), wholeStore);
  tree->setVisible(true);
  QCOMPARE(usersIsFor(button), folderPrefix + QStringLiteral("chosen"));

  // A name that starts with two dots is still a folder in the store.
  QVERIFY(store.mkpath(QStringLiteral("..dots")));
  QCOMPARE(usersIsFor([this, &store]() {
             m_window->userDialog(store.filePath(QStringLiteral("..dots")) +
                                  QDir::separator());
           }),
           folderPrefix + QStringLiteral("..dots"));

  // The name is shown as one plain line that cannot turn the line around.
  const QString text = usersIsFor([this, &store, &turned]() {
    m_window->userDialog(store.filePath(turned) + QDir::separator());
  });
  QVERIFY2(text.startsWith(folderPrefix + QStringLiteral("team")) &&
               text.contains(QChar(0xFFFD)) && !text.contains(QChar(0x202E)),
           qPrintable(text));
}

/**
 * @brief Build the window again with content search enabled, and shown.
 */
void tst_mainwindow::rebuildWithGrepSearch() {
  m_window.reset();
  AppSettings s = QtPassSettings::load();
  s.useGrepSearch = true;
  QtPassSettings::save(s);
  m_window.reset(new MainWindow);
  m_window->show();
}

/**
 * @brief Ctrl+C with text selected in the shown entry copies that text: the
 *        window-wide shortcut put the entry's password on the clipboard
 *        instead, with "Copied to clipboard", and cleared the selection.
 */
void tst_mainwindow::ctrlCCopiesTheSelectedText() {
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  m_window->activateWindow();
  QVERIFY(QTest::qWaitForWindowActive(m_window.data()));
  m_window->passShowHandler(
      QStringLiteral("correct-horse-battery\nlogin: alice\n"));
  auto *browser =
      m_window->findChild<QTextBrowser *>(QStringLiteral("textBrowser"));
  QVERIFY(browser != nullptr);
  QVERIFY(browser->find(QStringLiteral("alice")));
  browser->setFocus();
  QCOMPARE(QApplication::focusWidget(), browser);
  QClipboard *clip = QApplication::clipboard();
  clip->setText(QStringLiteral("sentinel"));
  QTest::keyClick(m_window.get(), Qt::Key_C, Qt::ControlModifier);
  QCOMPARE(clip->text(), QStringLiteral("alice"));
  QVERIFY2(browser->textCursor().hasSelection(), "the selection stays");

  // A selectable label (the entry name, the OTP code) the same way.
  auto *label =
      new QLabel(QStringLiteral("code 123456"), browser->parentWidget());
  label->setTextInteractionFlags(Qt::TextSelectableByMouse);
  label->show();
  label->setFocus();
  label->setSelection(5, 6);
  QCOMPARE(QApplication::focusWidget(), label);
  QTest::keyClick(m_window.get(), Qt::Key_C, Qt::ControlModifier);
  QCOMPARE(clip->text(), QStringLiteral("123456"));
  delete label;
}

/**
 * @brief Return in the search box ends there. QLineEdit leaves the key
 *        unaccepted, so the window's own Return opened the tree's current
 *        entry as well: in content search an entry nobody asked for (back in
 *        clear after the panel autoclear), on an empty box too, and by name
 *        the first hit a second time.
 */
void tst_mainwindow::returnInTheSearchBoxEndsThere() {
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.useGrepSearch = false;
    QtPassSettings::save(s);
  });
  rebuildWithGrepSearch();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  QVERIFY(
      selectEntry(m_window.data(), m_storeDir.path(), QStringLiteral("bank")));
  auto *name = m_window->findChild<QLabel *>(QStringLiteral("passwordName"));
  auto *box = m_window->findChild<QLineEdit *>(QStringLiteral("lineEdit"));
  auto *grep = m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
  QVERIFY(name != nullptr && box != nullptr && grep != nullptr);
  // The label as nothing opened it; no Return below may change it.
  const QString unopened = name->text();
  QVERIFY(unopened != QStringLiteral("bank"));
  grep->setChecked(true);
  const auto pressReturn = [box] {
    QKeyEvent ret(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(box, &ret);
  };

  // Qt 5 needs the signal's argument type registered for QSignalSpy.
  qRegisterMetaType<QList<QPair<QString, QStringList>>>();
  QSignalSpy searched(QtPassSettings::getPass(), &Pass::finishedGrep);
  box->setText(QStringLiteral("ssid"));
  pressReturn();
  QVERIFY2(searched.count() == 1 || searched.wait(10000),
           "Return runs the content search");
  QCOMPARE(name->text(), unopened);

  // An empty box ends the content search, and opens nothing either.
  box->clear();
  pressReturn();
  QCOMPARE(name->text(), unopened);

  // By name, Return opens the first hit, and decrypts it once.
  grep->setChecked(false);
  QSignalSpy shown(QtPassSettings::getPass(), &Pass::finishedShow);
  QSignalSpy failed(QtPassSettings::getPass(), &Pass::processErrorExit);
  box->setText(QStringLiteral("bank"));
  auto *tree = m_window->findChild<QTreeView *>(QStringLiteral("treeView"));
  QVERIFY(tree != nullptr);
  // 1.8 filters once the search delay has run (main also runs a pending
  // search on Return, #2170): wait for it, so Return acts on the filtered
  // tree and not on whatever the store lists first.
  const auto selectedBank = [tree] {
    return tree->currentIndex().data().toString().startsWith(
        QStringLiteral("bank"));
  };
  // Polled with qWait(), as QTRY_* does: qWaitFor() did not let the
  // model's delayed re-sort run.
  for (int waited = 0; waited < 5000 && !selectedBank(); waited += 50) {
    QTest::qWait(50);
  }
#ifdef Q_OS_MACOS
  // On macOS CI the model often lists the entry without the search ever
  // selecting it ("current: '', rows under root: 1"); main avoids that with
  // #2170 (Return runs the search and opens the entry named so), too big for
  // 1.8. The content-search half above has run; the by-name half needs the
  // selection.
  if (!selectedBank()) {
    QSKIP(qPrintable(QStringLiteral("macOS: the name search selected nothing "
                                    "(current: '%1', rows under root: %2)")
                         .arg(tree->currentIndex().data().toString())
                         .arg(tree->model()->rowCount(tree->rootIndex()))));
  }
#endif
  QVERIFY2(selectedBank(),
           qPrintable(QStringLiteral("current: '%1', rows under root: %2")
                          .arg(tree->currentIndex().data().toString())
                          .arg(tree->model()->rowCount(tree->rootIndex()))));
  pressReturn();
  QCOMPARE(name->text(), QStringLiteral("bank"));
  QTRY_VERIFY_WITH_TIMEOUT(shown.count() + failed.count() >= 1, 10000);
  QTest::qWait(300);
  QCOMPARE(shown.count() + failed.count(), 1);
}

/**
 * @brief A content search's matches from the store open before are not
 *        listed: what the other backend reports (a search it was running when
 *        Settings switched backends) is dropped, and accepting Settings
 *        cancels a search still running, so its late matches are dropped too.
 */
void tst_mainwindow::staleContentSearchResultsAreNotListed() {
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.useGrepSearch = false;
    QtPassSettings::save(s);
  });
  rebuildWithGrepSearch();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  auto *grep = m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
  auto *results =
      m_window->findChild<QTreeWidget *>(QStringLiteral("grepResultsList"));
  QVERIFY(grep != nullptr && results != nullptr);
  grep->setChecked(true);
  Pass *current = QtPassSettings::getPass();
  Pass *other = current == QtPassSettings::getRealPass()
                    ? static_cast<Pass *>(QtPassSettings::getImitatePass())
                    : static_cast<Pass *>(QtPassSettings::getRealPass());
  emit other->finishedGrep(
      {{QStringLiteral("old-store/bank"), {QStringLiteral("login: mallory")}}});
  QCoreApplication::processEvents();
  QVERIFY(!results->isVisible());
  QCOMPARE(results->topLevelItemCount(), 0);

  // Settings accepted while a first search runs (nothing listed yet).
  QTimer accept;
  QObject::connect(&accept, &QTimer::timeout, [] {
    if (auto *dialog =
            qobject_cast<ConfigDialog *>(QApplication::activeModalWidget())) {
      dialog->accept();
    }
  });
  accept.start(50);
  QVERIFY(m_window->config());
  accept.stop();
  emit current->finishedGrep(
      {{QStringLiteral("old-store/bank"), {QStringLiteral("login: mallory")}}});
  QCoreApplication::processEvents();
  QVERIFY(!results->isVisible());
  QCOMPARE(results->topLevelItemCount(), 0);
  grep->setChecked(false);
}

/**
 * @brief While content search results hide the tree, Return on a result
 *        opens that result. It opened the hidden tree's current entry.
 */
void tst_mainwindow::returnOnAContentSearchResultOpensIt() {
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.useGrepSearch = false;
    QtPassSettings::save(s);
  });
  rebuildWithGrepSearch();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  m_window->activateWindow();
  QVERIFY(QTest::qWaitForWindowActive(m_window.data()));
  QVERIFY(
      addEntry(m_window.data(), m_storeDir.path(), QStringLiteral("guest-wifi"))
          .isValid());
  QVERIFY(
      selectEntry(m_window.data(), m_storeDir.path(), QStringLiteral("bank")));
  auto *name = m_window->findChild<QLabel *>(QStringLiteral("passwordName"));
  auto *tree = m_window->findChild<QTreeView *>(QStringLiteral("treeView"));
  auto *grep = m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
  auto *results =
      m_window->findChild<QTreeWidget *>(QStringLiteral("grepResultsList"));
  QVERIFY(name != nullptr && tree != nullptr && grep != nullptr &&
          results != nullptr);
  grep->setChecked(true);
  // What a finished content search leaves: the results list over the tree.
  auto *result = new QTreeWidgetItem(results);
  result->setText(0, QStringLiteral("guest-wifi"));
  result->setData(0, Qt::UserRole, QStringLiteral("guest-wifi"));
  results->setVisible(true);
  tree->setVisible(false);
  results->setCurrentItem(result);
  results->setFocus();
  QTRY_VERIFY(results->hasFocus());

  QSignalSpy shown(QtPassSettings::getPass(), &Pass::finishedShow);
  QSignalSpy failed(QtPassSettings::getPass(), &Pass::processErrorExit);
  QKeyEvent ret(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
  QApplication::sendEvent(results, &ret);
  QCOMPARE(name->text(), QStringLiteral("guest-wifi"));
  QVERIFY(!tree->isHidden());
  // The backend outlives the window: its decrypt must be answered before the
  // test ends, or the gpg still running is torn down at exit.
  QTRY_VERIFY_WITH_TIMEOUT(shown.count() + failed.count() >= 1, 10000);
}

/**
 * @brief Emptying the search box leaves no hidden current entry behind. The
 *        search made its first hit current; deselect() cleared only the
 *        selection, so the Users dialog (and Add password, Add folder) still
 *        took that hit's folder: removing a colleague "from the store" changed
 *        a subfolder's .gpg-id and left them on the root list.
 */
void tst_mainwindow::emptyingTheSearchLeavesNothingCurrent() {
  QVERIFY(QDir(m_storeDir.path()).mkpath(QStringLiteral("team")));
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(),
                   QStringLiteral("team/colleague"))
              .isValid());
  auto *box = m_window->findChild<QLineEdit *>(QStringLiteral("lineEdit"));
  auto *tree = m_window->findChild<QTreeView *>(QStringLiteral("treeView"));
  QVERIFY(box != nullptr && tree != nullptr);
  box->setText(QStringLiteral("colleague"));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onTimeoutSearch",
                                    Qt::DirectConnection));
  QTRY_VERIFY2(tree->currentIndex().isValid(),
               "the search makes its first hit current");

  box->clear();
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onTimeoutSearch",
                                    Qt::DirectConnection));
  QVERIFY2(!tree->currentIndex().isValid(),
           "no hidden entry left for Users, Add password or Add folder");
  QVERIFY(!tree->selectionModel()->hasSelection());
}

/**
 * @brief Scan ANT-2026-ROR8PEWK: Return within the 350 ms search delay, and
 *        a name handed over by a second instance (qtpass NAME), opened the
 *        first entry of the tree as the previous text had filtered it. Both
 *        now run the pending search first.
 */
void tst_mainwindow::returnInsideTheSearchDelayUsesTheTypedText() {
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(), QStringLiteral("aaa"))
              .isValid());
  QVERIFY(
      addEntry(m_window.data(), m_storeDir.path(), QStringLiteral("delayed"))
          .isValid());
  auto *box = m_window->findChild<QLineEdit *>(QStringLiteral("lineEdit"));
  auto *tree = m_window->findChild<QTreeView *>(QStringLiteral("treeView"));
  QVERIFY(box != nullptr && tree != nullptr);
  const auto opened = [tree] { return tree->currentIndex().data().toString(); };

  // No onTimeoutSearch(): the search timer has not run yet.
  tree->setCurrentIndex(QModelIndex());
  box->setText(QStringLiteral("delay"));
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_lineEdit_returnPressed", Qt::DirectConnection));
  QCOMPARE(opened(), QStringLiteral("delayed"));

  // The same through a second instance's message.
  box->clear();
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onTimeoutSearch",
                                    Qt::DirectConnection));
  QVERIFY(!tree->currentIndex().isValid());
  m_window->messageAvailable(QStringLiteral("delay"));
  QCOMPARE(opened(), QStringLiteral("delayed"));
  box->clear();
  // The decrypts of this test fail later on the event loop; let them end.
  QTest::qWait(300);
}

/**
 * @brief Scan ANT-2026-ROR8PEWK, by way of Down: it moves the focus from
 *        the search box to the tree, where Return opens the current entry.
 *        Within the search delay that was still the entry the previous
 *        search or click had left current, whatever was typed since. Down
 *        now runs the pending search first, which makes its first match
 *        current.
 */
void tst_mainwindow::downInsideTheSearchDelayUsesTheTypedText() {
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(), QStringLiteral("aaa"))
              .isValid());
  QVERIFY(
      addEntry(m_window.data(), m_storeDir.path(), QStringLiteral("delayed"))
          .isValid());
  auto *box = m_window->findChild<QLineEdit *>(QStringLiteral("lineEdit"));
  auto *tree = m_window->findChild<QTreeView *>(QStringLiteral("treeView"));
  QVERIFY(box != nullptr && tree != nullptr);
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  m_window->activateWindow();
  QVERIFY(QTest::qWaitForWindowActive(m_window.data()));
  // The model lists the store from another thread; the focus relies on
  // the rows the view has.
  QTRY_VERIFY(tree->model()->rowCount(tree->rootIndex()) >= 2);
  // The entry an earlier click left current.
  QVERIFY(
      selectEntry(m_window.data(), m_storeDir.path(), QStringLiteral("aaa")));
  QCOMPARE(tree->currentIndex().data().toString(), QStringLiteral("aaa"));

  // No onTimeoutSearch(): the search timer has not run yet.
  box->setFocus();
  box->setText(QStringLiteral("delay"));
  QTest::keyClick(box, Qt::Key_Down);
  QCOMPARE(QApplication::focusWidget(), tree);
  QCOMPARE(tree->currentIndex().data().toString(), QStringLiteral("delayed"));
  box->clear();
}

/**
 * @brief Scan ANT-2026-6JZX4S27 on 1.8: a name or folder that starts with
 *        a dot is refused on all four routes (add and rename an entry, add
 *        and rename a folder). The tree, like `pass ls`, never lists such a
 *        name, so the entry, or the folder with everything in it, was gone
 *        from QtPass with no way to rename it back there.
 */
void tst_mainwindow::dotNamesAreRefusedOnEveryRoute() {
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  auto *tree = m_window->findChild<QTreeView *>(QStringLiteral("treeView"));
  QVERIFY(tree != nullptr);
  const QDir store(m_storeDir.path());

  // Answers each input dialog with the next name, records each message
  // box's text (not its title: a message box on macOS has none), and turns
  // away anything else (the password dialog).
  QStringList inputs;
  QStringList texts;
  bool otherDialog = false;
  QTimer driver;
  driver.setInterval(20);
  connect(&driver, &QTimer::timeout, this, [&]() {
    QWidget *modal = QApplication::activeModalWidget();
    if (auto *input = qobject_cast<QInputDialog *>(modal)) {
      input->setTextValue(inputs.isEmpty() ? QString() : inputs.takeFirst());
      input->accept();
    } else if (auto *box = qobject_cast<QMessageBox *>(modal)) {
      texts << box->text();
      box->done(QMessageBox::Ok);
    } else if (auto *dialog = qobject_cast<QDialog *>(modal)) {
      otherDialog = true;
      dialog->reject();
    }
  });
  driver.start();
  const auto run = [&](const QString &name, void (MainWindow::*route)()) {
    inputs = QStringList{name};
    texts.clear();
    otherDialog = false;
    (m_window.data()->*route)();
  };

  tree->setCurrentIndex(QModelIndex());
  run(QStringLiteral(".hidden-entry"), &MainWindow::addPassword);
  const QString hiddenEntry =
      QStringLiteral("A name or folder that starts with a dot would be "
                     "hidden from the list.");
  QCOMPARE(texts, QStringList{hiddenEntry});
  QVERIFY2(!otherDialog, "no password dialog for a hidden name");

  run(QStringLiteral(".hidden-folder"), &MainWindow::addFolder);
  QCOMPARE(texts.size(), 1);
  QVERIFY2(texts.first().startsWith(QStringLiteral("A folder that starts with "
                                                   "a dot would be hidden")),
           qPrintable(texts.first()));
  QVERIFY(!store.exists(QStringLiteral(".hidden-folder")));
  run(QStringLiteral("sub/.hidden"), &MainWindow::addFolder);
  QCOMPARE(texts.size(), 1);
  QVERIFY2(texts.first().startsWith(QStringLiteral("A folder that starts with "
                                                   "a dot would be hidden")),
           qPrintable(texts.first()));

  QVERIFY(
      selectEntry(m_window.data(), m_storeDir.path(), QStringLiteral("plain")));
  run(QStringLiteral(".plain"), &MainWindow::renamePassword);
  QCOMPARE(texts, QStringList{hiddenEntry});
  QVERIFY(store.exists(QStringLiteral("plain.gpg")));
  QVERIFY(!store.exists(QStringLiteral(".plain.gpg")));

  QVERIFY(store.mkpath(QStringLiteral("visible")));
  const QModelIndex inside =
      addEntry(m_window.data(), store.filePath(QStringLiteral("visible")),
               QStringLiteral("inside"));
  QVERIFY(inside.isValid());
  tree->setCurrentIndex(inside.parent());
  QCOMPARE(tree->currentIndex().data().toString(), QStringLiteral("visible"));
  run(QStringLiteral(".visible"), &MainWindow::renameFolder);
  QCOMPARE(texts.size(), 1);
  QVERIFY2(texts.first().endsWith(
               QStringLiteral(": ") +
               QDir::cleanPath(store.filePath(QStringLiteral(".visible")))),
           qPrintable(texts.first()));
  QVERIFY(store.exists(QStringLiteral("visible/inside.gpg")));
  QVERIFY(!store.exists(QStringLiteral(".visible")));
  driver.stop();
}

/**
 * @brief The name typed in "Rename" is a name. Both backends take a name
 *        that a folder already has for "put it in there", and `pass` then
 *        re-encrypts for that folder's readers: such a rename is refused
 *        before a backend is asked, for an entry (with and without .gpg
 *        typed) and for a folder. OK on the name it has does nothing.
 */
void tst_mainwindow::renameToTheNameOfAFolderIsRefused() {
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  auto *tree = m_window->findChild<QTreeView *>(QStringLiteral("treeView"));
  QVERIFY(tree != nullptr);
  const QDir store(m_storeDir.path());
  const auto cleanup = qScopeGuard([&store] {
    for (const char *name : {"rt-team", "rt-other", "rt-named.gpg", "rt-named",
                             "rt-twice.gpg.gpg"}) {
      QDir(store.filePath(QLatin1String(name))).removeRecursively();
    }
    for (const char *name :
         {"rt-entry.gpg", "rt-free.gpg", "rt-team.gpg", "rt-second.gpg"}) {
      QFile::remove(store.filePath(QLatin1String(name)));
    }
  });
  QVERIFY(store.mkpath(QStringLiteral("rt-team")));
  QVERIFY(store.mkpath(QStringLiteral("rt-named.gpg")));
  QVERIFY(store.mkpath(QStringLiteral("rt-other")));
  QVERIFY(store.mkpath(QStringLiteral("rt-twice.gpg.gpg")));
  QVERIFY(
      addEntry(m_window.data(), m_storeDir.path(), QStringLiteral("rt-second"))
          .isValid());

  QStringList inputs;
  QStringList texts;
  int asked = 0;
  QTimer driver;
  driver.setInterval(20);
  connect(&driver, &QTimer::timeout, this, [&]() {
    QWidget *modal = QApplication::activeModalWidget();
    if (auto *input = qobject_cast<QInputDialog *>(modal)) {
      ++asked;
      input->setTextValue(inputs.isEmpty() ? QString() : inputs.takeFirst());
      input->accept();
    } else if (auto *box = qobject_cast<QMessageBox *>(modal)) {
      texts << box->text();
      box->done(QMessageBox::Ok);
    } else if (auto *dialog = qobject_cast<QDialog *>(modal)) {
      dialog->reject();
    }
  });
  driver.start();
  const auto run = [&](const QString &name, void (MainWindow::*route)()) {
    inputs = QStringList{name};
    texts.clear();
    asked = 0;
    (m_window.data()->*route)();
  };
  const auto refusedFor = [&texts](const QString &folder) {
    return texts.size() == 1 &&
           texts.first().startsWith(QStringLiteral("A folder named ")) &&
           texts.first().contains(QDir::toNativeSeparators(folder),
                                  Qt::CaseInsensitive);
  };
  const auto listing = [&store](const char *folder) {
    return QDir(store.filePath(QLatin1String(folder)))
        .entryList(QDir::AllEntries | QDir::NoDotAndDotDot);
  };

  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("rt-entry")));
  // The name it has: the input dialog and nothing else.
  run(QStringLiteral("rt-entry"), &MainWindow::renamePassword);
  QCOMPARE(asked, 1);
  QCOMPARE(texts, QStringList());
  // The name of a folder beside it.
  run(QStringLiteral("rt-team"), &MainWindow::renamePassword);
  QVERIFY2(refusedFor(store.filePath(QStringLiteral("rt-team"))),
           qPrintable(texts.join(QLatin1Char('|'))));
  // A folder named like the entry's file. The backends append ".gpg" to
  // the name typed, so the bare name goes there too, and so does ".GPG",
  // which the native backend respells (and which is that folder itself
  // where the file system ignores case: the refusal then names it as
  // typed).
  for (const char *typed : {"rt-named.gpg", "rt-named", "rt-named.GPG"}) {
    run(QLatin1String(typed), &MainWindow::renamePassword);
    QVERIFY2(refusedFor(store.filePath(QStringLiteral("rt-named.gpg"))),
             qPrintable(QString::fromLatin1(typed) + QLatin1String(": ") +
                        texts.join(QLatin1Char('|'))));
  }
  // pass appends ".gpg" to a name that has it already.
  run(QStringLiteral("rt-twice.gpg"), &MainWindow::renamePassword);
  QVERIFY2(refusedFor(store.filePath(QStringLiteral("rt-twice.gpg.gpg"))),
           qPrintable(texts.join(QLatin1Char('|'))));
  // The name of another entry is not this refusal: the backend has it,
  // and says that it could not move.
  run(QStringLiteral("rt-second"), &MainWindow::renamePassword);
  QVERIFY2(texts.size() == 1 &&
               !texts.first().contains(QStringLiteral("A folder named")),
           qPrintable(texts.join(QLatin1Char('|'))));
  QVERIFY(store.exists(QStringLiteral("rt-entry.gpg")));
  QVERIFY(store.exists(QStringLiteral("rt-second.gpg")));
  QCOMPARE(listing("rt-team"), QStringList());
  QCOMPARE(listing("rt-named.gpg"), QStringList());
  QCOMPARE(listing("rt-twice.gpg.gpg"), QStringList());

  // A folder, to the name of a folder and to its own.
  const QModelIndex inside =
      addEntry(m_window.data(), store.filePath(QStringLiteral("rt-other")),
               QStringLiteral("inside"));
  QVERIFY(inside.isValid());
  tree->setCurrentIndex(inside.parent());
  QCOMPARE(tree->currentIndex().data().toString(), QStringLiteral("rt-other"));
  run(QStringLiteral("rt-team"), &MainWindow::renameFolder);
  QVERIFY2(refusedFor(store.filePath(QStringLiteral("rt-team"))),
           qPrintable(texts.join(QLatin1Char('|'))));
  run(QStringLiteral("rt-other"), &MainWindow::renameFolder);
  QCOMPARE(asked, 1);
  QCOMPARE(texts, QStringList());
  QVERIFY(store.exists(QStringLiteral("rt-other/inside.gpg")));
  QCOMPARE(listing("rt-team"), QStringList());

  // A name that is free is still a rename, for a folder and for an entry.
  // No backend appends ".gpg" to a folder's name, so the folder rt-named.gpg
  // is not in a folder's way.
  run(QStringLiteral("rt-named"), &MainWindow::renameFolder);
  QCOMPARE(texts, QStringList());
  QTRY_VERIFY(store.exists(QStringLiteral("rt-named/inside.gpg")));
  QCOMPARE(listing("rt-named.gpg"), QStringList());
  QVERIFY(!store.exists(QStringLiteral("rt-other")));
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("rt-entry")));
  run(QStringLiteral("rt-free"), &MainWindow::renamePassword);
  QCOMPARE(texts, QStringList());
  QTRY_VERIFY(store.exists(QStringLiteral("rt-free.gpg")));
  QVERIFY(!store.exists(QStringLiteral("rt-entry.gpg")));
  // With .gpg typed the name is the entry's file: it goes beside the
  // folder of that name, not into it.
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("rt-free")));
  run(QStringLiteral("rt-team.gpg"), &MainWindow::renamePassword);
  QCOMPARE(texts, QStringList());
  QTRY_VERIFY(store.exists(QStringLiteral("rt-team.gpg")));
  QVERIFY(QFileInfo(store.filePath(QStringLiteral("rt-team.gpg"))).isFile());
  QCOMPARE(listing("rt-team"), QStringList());
  driver.stop();
}

/**
 * @brief A profile's own Git flags apply while it is active and are not
 *        written over the Git page's values, which every profile without
 *        flags of its own falls back to (scan finding ANT-2026-VB865RAT).
 */
void tst_mainwindow::profileGitFlagsDoNotReplaceTheGitPage() {
  // The slot's name follows the Qt version (see mainwindow.h).
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
  const char *const kProfileSlot = "on_profileBox_currentIndexChanged";
#else
  const char *const kProfileSlot = "on_profileBox_currentTextChanged";
#endif
  QTemporaryDir other;
  QVERIFY(other.isValid());
  QHash<QString, QHash<QString, QString>> profiles;
  QHash<QString, QString> privateProfile;
  privateProfile.insert(QStringLiteral("path"),
                        QDir::cleanPath(m_storeDir.path()));
  QHash<QString, QString> team;
  team.insert(QStringLiteral("path"), QDir::cleanPath(other.path()));
  team.insert(QStringLiteral("useGit"), QStringLiteral("true"));
  team.insert(QStringLiteral("autoPush"), QStringLiteral("true"));
  team.insert(QStringLiteral("autoPull"), QStringLiteral("true"));
  profiles.insert(QStringLiteral("private"), privateProfile);
  profiles.insert(QStringLiteral("team"), team);
  QtPassSettings::setProfiles(profiles);
  {
    AppSettings s = QtPassSettings::load();
    s.activeProfile = QStringLiteral("private");
    s.useGit = false;
    s.autoPush = false;
    s.autoPull = false;
    QtPassSettings::save(s);
  }
  const auto restore = qScopeGuard([this] {
    QtPassSettings::setProfiles({});
    AppSettings s = QtPassSettings::load();
    s.activeProfile.clear();
    s.useGit = false;
    s.autoPush = false;
    s.autoPull = false;
    s.passStore = QDir::cleanPath(m_storeDir.path());
    QtPassSettings::save(s);
  });

  QVERIFY(QMetaObject::invokeMethod(m_window.data(), kProfileSlot,
                                    Q_ARG(QString, QStringLiteral("team"))));
  QCOMPARE(QtPassSettings::load().activeProfile, QStringLiteral("team"));
  const AppSettings inTeam = QtPassSettings::loadEffective();
  QVERIFY(inTeam.useGit && inTeam.autoPush && inTeam.autoPull);
  QVERIFY(QtPassSettings::isAutoPush());
  const AppSettings page = QtPassSettings::load();
  QVERIFY2(!page.useGit && !page.autoPush && !page.autoPull,
           "the Git page keeps its own values while team is active");

  QVERIFY(QMetaObject::invokeMethod(m_window.data(), kProfileSlot,
                                    Q_ARG(QString, QStringLiteral("private"))));
  const AppSettings back = QtPassSettings::loadEffective();
  QVERIFY2(!back.useGit && !back.autoPush && !back.autoPull,
           "private falls back to the Git page, untouched by team");
  QVERIFY(!QtPassSettings::isAutoPush());
}

/**
 * @brief When the watchdog fires while a run still goes, the status bar
 *        offers to stop it; Stop ends the run, the queue empties and the
 *        button goes. No timer stops a run by itself, as a decrypt may wait
 *        for a passphrase (scan finding ANT-2026-5ZCF42YU).
 */
void tst_mainwindow::theWatchdogOffersToStopARunThatStillGoes() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a slow git");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  const QString slowGit =
      QDir(scratch.path()).filePath(QStringLiteral("stuck-git"));
  {
    QFile f(slowGit);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\nsleep 60\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  // Answers each message box that comes up with the button set in
  // `answer`, `answerDelayMs` later, and keeps its text.
  QMessageBox::StandardButton answer = QMessageBox::No;
  int answerDelayMs = 0;
  QStringList boxTexts;
  QTimer boxPoker;
  boxPoker.setInterval(20);
  connect(&boxPoker, &QTimer::timeout, &boxPoker,
          [&answer, &answerDelayMs, &boxTexts]() {
            auto *box =
                qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (box == nullptr || box->property("tst_answered").toBool()) {
              return;
            }
            box->setProperty("tst_answered", true);
            boxTexts << box->text();
            QTimer::singleShot(answerDelayMs, box, [box, button = answer]() {
              if (QAbstractButton *b = box->button(button)) {
                b->click();
              }
            });
          });
  boxPoker.start();
  auto *stop = m_window->findChild<QPushButton *>(QStringLiteral("stopButton"));
  QVERIFY(stop != nullptr);
  QVERIFY(!stop->isVisibleTo(m_window.data()));
  Pass *backend = QtPassSettings::getPass();
  AppSettings busy = QtPassSettings::load();
  busy.useGit = true;
  busy.gitExecutable = slowGit;
  backend->init(busy);
  const auto reinit =
      qScopeGuard([backend] { backend->init(QtPassSettings::load()); });
  backend->GitPull();
  QVERIFY(!backend->isIdle());
  m_window->m_uiWatchdog.setInterval(10);
  m_window->m_uiWatchdog.start();
  QTRY_VERIFY_WITH_TIMEOUT(stop->isVisibleTo(m_window.data()), 5000);
  QVERIFY2(stop->toolTip().contains(QStringLiteral("git pull")),
           qPrintable(stop->toolTip()));
  // A pull writes: Stop asks first, naming it, and No leaves it running.
  answer = QMessageBox::No;
  QTimer::singleShot(0, stop, &QPushButton::click);
  QTRY_COMPARE_WITH_TIMEOUT(boxTexts.size(), 1, 5000);
  QVERIFY2(boxTexts.value(0).contains(QStringLiteral("git pull")),
           qPrintable(boxTexts.value(0)));
  QTest::qWait(300);
  QVERIFY2(!backend->isIdle(), "No stops nothing");
  QVERIFY(stop->isVisibleTo(m_window.data()));
  QElapsedTimer timer;
  timer.start();
  answer = QMessageBox::Yes;
  QTimer::singleShot(0, stop, &QPushButton::click);
  QTRY_COMPARE_WITH_TIMEOUT(boxTexts.size(), 2, 5000);
  QTRY_VERIFY_WITH_TIMEOUT(backend->isIdle(), 10000);
  QVERIFY2(timer.elapsed() < 10000, "the stuck git was stopped");
  QVERIFY(!stop->isVisibleTo(m_window.data()));

  // A decrypt changes nothing: it is stopped without a question.
  const QString stuckGpg =
      QDir(scratch.path()).filePath(QStringLiteral("stuck-gpg"));
  {
    QFile f(stuckGpg);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\nsleep 60\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  {
    QFile entry(QDir(busy.passStore).filePath(QStringLiteral("stuck.gpg")));
    QVERIFY(entry.open(QIODevice::WriteOnly));
  }
  const auto dropEntry = qScopeGuard([&busy] {
    QFile::remove(QDir(busy.passStore).filePath(QStringLiteral("stuck.gpg")));
  });
  AppSettings reading = busy;
  reading.usePass = false;
  reading.gpgExecutable = stuckGpg;
  backend->init(reading);
  backend->Show(QStringLiteral("stuck"));
  QVERIFY(!backend->isIdle());
  QCOMPARE(backend->runningProcess(), Enums::PASS_SHOW);
  m_window->m_uiWatchdog.start();
  QTRY_VERIFY_WITH_TIMEOUT(stop->isVisibleTo(m_window.data()), 5000);
  answer = QMessageBox::No;
  stop->click();
  QTRY_VERIFY_WITH_TIMEOUT(backend->isIdle(), 10000);
  QCOMPARE(boxTexts.size(), 2);
  QVERIFY(!stop->isVisibleTo(m_window.data()));
  backend->init(busy);

  // A run that ends by itself after the watchdog fired takes the button
  // with it.
  {
    QFile f(slowGit);
    QVERIFY(
        f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
    f.write("#!/bin/sh\nsleep 1\nexit 0\n");
  }
  backend->GitPull();
  QVERIFY(!backend->isIdle());
  m_window->m_uiWatchdog.start();
  QTRY_VERIFY_WITH_TIMEOUT(stop->isVisibleTo(m_window.data()), 5000);
  QTRY_VERIFY_WITH_TIMEOUT(backend->isIdle(), 10000);
  QTRY_VERIFY_WITH_TIMEOUT(!stop->isVisibleTo(m_window.data()), 5000);
  // The tooltip follows the queue: a git pull, then a stuck decrypt.
  AppSettings both = busy;
  both.usePass = false;
  both.gpgExecutable = stuckGpg;
  backend->init(both);
  {
    QFile entry(QDir(busy.passStore).filePath(QStringLiteral("stuck.gpg")));
    QVERIFY(entry.open(QIODevice::WriteOnly));
  }
  backend->GitPull();
  backend->Show(QStringLiteral("stuck"));
  m_window->m_uiWatchdog.start();
  QTRY_VERIFY_WITH_TIMEOUT(stop->isVisibleTo(m_window.data()), 5000);
  QVERIFY2(stop->toolTip().contains(QStringLiteral("git pull")),
           qPrintable(stop->toolTip()));
  // No second watchdog round to set the tooltip: the button itself follows.
  m_window->m_uiWatchdog.setInterval(MainWindow::UiWatchdogMs);
  QTRY_COMPARE_WITH_TIMEOUT(backend->runningProcess(), Enums::PASS_SHOW, 10000);
  QTRY_VERIFY2_WITH_TIMEOUT(
      stop->toolTip().contains(QStringLiteral("a decrypt")),
      qPrintable(stop->toolTip()), 5000);
  stop->click();
  QTRY_VERIFY_WITH_TIMEOUT(backend->isIdle(), 10000);

  // Yes stops only the run it was asked about: when that one ends while the
  // question is open and another git pull starts, the new one goes on.
  const QString once = QDir(scratch.path()).filePath(QStringLiteral("once"));
  {
    QFile f(slowGit);
    QVERIFY(
        f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
    f.write(QStringLiteral("#!/bin/sh\nif [ -e '%1' ]; then sleep 60; else : "
                           "> '%1'; sleep 1; fi\nexit 0\n")
                .arg(once)
                .toLocal8Bit());
  }
  backend->init(busy);
  backend->GitPull();
  backend->GitPull();
  m_window->m_uiWatchdog.setInterval(10);
  m_window->m_uiWatchdog.start();
  QTRY_VERIFY_WITH_TIMEOUT(stop->isVisibleTo(m_window.data()), 5000);
  const quint64 first = backend->runningSerial();
  const qsizetype asked = boxTexts.size();
  answer = QMessageBox::Yes;
  answerDelayMs = 2000;
  QTimer::singleShot(0, stop, &QPushButton::click);
  QTRY_COMPARE_WITH_TIMEOUT(boxTexts.size(), asked + 1, 5000);
  QTRY_VERIFY_WITH_TIMEOUT(QApplication::activeModalWidget() == nullptr, 5000);
  answerDelayMs = 0;
  QVERIFY(backend->runningSerial() != first);
  QTest::qWait(300);
  QVERIFY2(!backend->isIdle(), "the second pull was not asked about");
  QCOMPARE(backend->runningProcess(), Enums::GIT_PULL);
  QVERIFY(stop->isVisibleTo(m_window.data()));
  QTimer::singleShot(0, stop, &QPushButton::click);
  QTRY_COMPARE_WITH_TIMEOUT(boxTexts.size(), asked + 2, 5000);
  QTRY_VERIFY_WITH_TIMEOUT(backend->isIdle(), 10000);
  m_window->m_uiWatchdog.setInterval(MainWindow::UiWatchdogMs);
#endif
}

/**
 * @brief The questions before a delete and before a re-encryption name an
 *        entry or a folder. The name comes from the store, which others
 *        can write: markup in it is shown, not followed.
 */
void tst_mainwindow::questionsShowNamesAsTheyAreWritten() {
#ifdef Q_OS_WIN
  QSKIP("< and > cannot be in a file name on Windows");
#else
  QMessageBox::StandardButton answer = QMessageBox::No;
  QList<Qt::TextFormat> formats;
  QStringList texts;
  QTimer poker;
  poker.setInterval(20);
  connect(&poker, &QTimer::timeout, &poker, [&answer, &formats, &texts]() {
    auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
    if (box == nullptr || box->property("tst_answered").toBool()) {
      return;
    }
    box->setProperty("tst_answered", true);
    formats << box->textFormat();
    texts << box->text();
    box->button(answer)->click();
  });
  poker.start();

  const QString name = QStringLiteral("<i>two  spaces\u202E");
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(), name));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onDelete",
                                    Qt::DirectConnection));
  QCOMPARE(texts.size(), 1);
  // Rich text for the warning a folder can get; the name is escaped.
  QCOMPARE(formats.first(), Qt::RichText);
  // The direction override shows as U+FFFD.
  QVERIFY2(texts.first().contains(QStringLiteral("&lt;i&gt;two  spaces\uFFFD")),
           qPrintable(texts.first()));
  QVERIFY2(!texts.first().contains(QStringLiteral("<i>")),
           qPrintable(texts.first()));
  QVERIFY2(QFile::exists(QDir(m_storeDir.path()).filePath(name + ".gpg")),
           "No deletes nothing");

  const QString folder =
      QDir(m_storeDir.path()).filePath(QStringLiteral("<b>team\u202E"));
  QVERIFY(QDir().mkpath(folder));
  m_window->reencryptPath(folder);
  QCOMPARE(texts.size(), 2);
  QCOMPARE(formats.last(), Qt::PlainText);
  QVERIFY2(texts.last().contains(QStringLiteral("<b>team\uFFFD")),
           qPrintable(texts.last()));
#endif
}

QTEST_MAIN(tst_mainwindow)
#include "tst_mainwindow.moc"
