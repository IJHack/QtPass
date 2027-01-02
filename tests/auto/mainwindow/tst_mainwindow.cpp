// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @brief Widget tests for MainWindow.
 *
 * These tests exercise the public surface of MainWindow in isolation.
 * Each test gets a fresh window instance; a single QTemporaryDir serves as
 * the pass store for the whole run.
 *
 * Where a path needs the backend to answer (decrypts, grep, key listing, git),
 * the window is rebuilt over shell scripts standing in for gpg and git
 * (rebuildWithFakeGpg, writeFakeGit), so nothing reaches a keyring, an agent
 * or a remote. Modal dialogs and popup menus are driven by ModalDriver.
 *
 * Deliberately not covered here:
 * - the UI watchdog (a 30 s constant, no seam to shorten it)
 * - closeEvent's quit branch (QApplication::quit() would end the run)
 * - destroyTrayIcon() with a live icon (needs a real system tray)
 */

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDeadlineTimer>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileSystemModel>
#include <QFrame>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QScopedPointer>
#include <QScreen>
#include <QScrollBar>
#include <QShortcut>
#include <QSortFilterProxyModel>
#include <QStatusBar>
#include <QStyleHints>
#include <QSystemTrayIcon>
#include <QTemporaryDir>
#include <QTextBlock>
#include <QTextBrowser>
#include <QTextCharFormat>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QTextEdit>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QTreeView>
#include <QTreeWidget>
#include <QUrl>
#include <QtTest>

#include <functional>

#include "../../../src/clipboardmanager.h"
#include "../../../src/configdialog.h"
#include "../../../src/exportpublickeydialog.h"
#include "../../../src/filecontent.h"
#include "../../../src/firstrunwizard.h"
#include "../../../src/mainwindow.h"
#include "../../../src/pass.h"
#include "../../../src/passworddialog.h"
#include "../../../src/passworddisplaypanel.h"
#include "../../../src/plainmessagebox.h"
#include "../../../src/processoutputpanel.h"
#include "../../../src/qtpass.h"
#include "../../../src/qtpasssettings.h"
#include "../../../src/storetree.h"
#include "../../../src/trayicon.h"
#include "../../../src/usersdialog.h"
#include "../../../src/util.h"
#include "../testpass.h"
#include "../testsettings.h"
#ifndef Q_OS_WIN
#include <unistd.h>
#endif

// QMessageBox::setWindowTitle() is a no-op on macOS ("Message boxes on the
// mac do not have a title", qmessagebox.cpp), so the titles the driver
// records are empty there. The count of boxes still holds; each test also
// asserts on the box's text.
#ifdef Q_OS_MACOS
#define COMPARE_BOX_TITLES(actual, expected)                                   \
  QCOMPARE((actual).size(), (expected).size())
#else
#define COMPARE_BOX_TITLES(actual, expected) QCOMPARE(actual, expected)
#endif

namespace {

/**
 * @brief Collects the char format of every text fragment in @p document by
 * walking its blocks, so a test can assert on the formats the document
 * actually stores rather than on the widget's current insertion format.
 */
QList<QTextCharFormat> fragmentFormats(const QTextDocument *document) {
  QList<QTextCharFormat> formats;
  for (QTextBlock block = document->begin(); block.isValid();
       block = block.next()) {
    for (QTextBlock::iterator it = block.begin(); !it.atEnd(); ++it) {
      const QTextFragment fragment = it.fragment();
      if (fragment.isValid()) {
        formats.append(fragment.charFormat());
      }
    }
  }
  return formats;
}

/**
 * @brief Drives every modal dialog and popup menu that opens while it lives.
 *
 * The handler runs once per new modal or popup widget, from a timer, so a
 * blocking exec() started on the test's own stack still gets answered. A
 * handler may itself open a nested dialog (a menu action that asks a
 * question): the timer keeps ticking inside that nested loop and the driver
 * re-enters for the new widget. Anything still open after the handler ran is
 * closed from the stuck guard, so a test cannot hang in a modal loop.
 */
class ModalDriver {
public:
  using Handler = std::function<void(QWidget *)>;

  explicit ModalDriver(Handler handler) : m_handler(std::move(handler)) {
    schedule();
  }
  ~ModalDriver() = default;
  ModalDriver(const ModalDriver &) = delete;
  auto operator=(const ModalDriver &) -> ModalDriver & = delete;

  /// Widgets the handler was invoked for, in order of appearance.
  int seen = 0;
  /// Class names of those widgets, for a failure message.
  QStringList seenClasses;
  /// Window titles of the message boxes the handler saw, for asserting.
  QStringList boxTitles;
  /// Plain text of the message boxes the handler saw.
  QStringList boxTexts;
  /// Text formats of those message boxes.
  QList<Qt::TextFormat> boxFormats;
  /// "Show Details..." text of those message boxes (empty when none).
  QStringList boxDetails;

private:
  /// One fresh single-shot timer per tick: a repeating QTimer does not fire
  /// again while its own slot is still on the stack, which is exactly the
  /// case when the handler opens a nested dialog from inside a menu.
  void schedule() {
    QTimer::singleShot(20, &m_context, [this]() { tick(); });
  }

  void tick() {
    schedule();
    QWidget *widget = QApplication::activeModalWidget();
    if (widget == nullptr) {
      widget = QApplication::activePopupWidget();
    }
    if (widget == nullptr) {
      return;
    }
    if (widget->property("tst_driven").toBool()) {
      if (++m_stuckTicks > 150) { // 3 s: the handler did not close it
        m_stuckTicks = 0;
        widget->close();
      }
      return;
    }
    widget->setProperty("tst_driven", true);
    m_stuckTicks = 0;
    ++seen;
    seenClasses << QString::fromLatin1(widget->metaObject()->className());
    if (auto *box = qobject_cast<QMessageBox *>(widget)) {
      boxTitles << box->windowTitle();
      boxTexts << box->text();
      boxFormats << box->textFormat();
      boxDetails << box->detailedText();
    }
    m_handler(widget);
  }

  Handler m_handler;
  /// Owns the pending tick: destroying the driver cancels it.
  QObject m_context;
  int m_stuckTicks = 0;
};

/// Click the given standard button of a message box; anything else is closed.
auto answerBox(QMessageBox::StandardButton button) -> ModalDriver::Handler {
  return [button](QWidget *widget) {
    if (auto *box = qobject_cast<QMessageBox *>(widget)) {
      if (QAbstractButton *b = box->button(button)) {
        b->click();
        return;
      }
      box->accept();
      return;
    }
    if (qobject_cast<QProgressDialog *>(widget) != nullptr) {
      return; // a running operation's own dialog: not a question to answer
    }
    if (auto *dialog = qobject_cast<QDialog *>(widget)) {
      dialog->reject();
      return;
    }
    widget->close();
  };
}

/// Type @p text into a QInputDialog and accept it; message boxes are
/// acknowledged, any other dialog is rejected.
auto typeIntoInputDialog(const QString &text) -> ModalDriver::Handler {
  return [text](QWidget *widget) {
    if (auto *input = qobject_cast<QInputDialog *>(widget)) {
      input->setTextValue(text);
      input->accept();
      return;
    }
    answerBox(QMessageBox::Ok)(widget);
  };
}

/**
 * @brief Receives what the application asks the desktop to open, so a test
 * can assert the URL without a browser or file manager being launched.
 */
class UrlCatcher : public QObject {
  Q_OBJECT
public:
  QList<QUrl> urls;
public Q_SLOTS:
  void catchUrl(const QUrl &url) { urls << url; }
};

/**
 * @brief Write an executable shell script standing in for gpg: it lists one
 * public key, "exports" an armored block (or fails for the key NOKEY) and
 * "decrypts" a file by printing it as is (named last, or on stdin). Nothing
 * reaches a keyring or an agent.
 * @return The script path, or an empty string when it could not be written.
 */
auto writeFakeGpg(const QString &dir) -> QString {
  const QString gpg = QDir(dir).filePath(QStringLiteral("gpg"));
  QFile script(gpg);
  if (!script.open(QIODevice::WriteOnly)) {
    return {};
  }
  script.write(
      "#!/bin/sh\n"
      "for a in \"$@\"; do last=\"$a\"; done\n"
      "case \"$*\" in\n"
      "*--list-secret-keys*|*--list-keys*)\n"
      "printf '%s\\n' "
      "'pub:u:4096:1:31850CF72D9CDDE9:1774947438:::u:::escaESCA::::::23::0:' "
      "'fpr:::::::::13A47CCE2B3DA3AC340A274A31850CF72D9CDDE9:' "
      "'uid:u::::1774947438::CBF23008234AA5F88824CE76140F482FAE34923E::Test "
      "Key <test@example.org>::::::::::0:'\n"
      ";;\n"
      "*--export*NOKEY*)\n"
      "echo 'gpg: nothing exported' >&2\n"
      "exit 2\n"
      ";;\n"
      "*--export*)\n"
      "printf '%s\\n' '-----BEGIN PGP PUBLIC KEY BLOCK-----' 'mQINBFakeKey' "
      "'-----END PGP PUBLIC KEY BLOCK-----'\n"
      ";;\n"
      "-d\\ *|*\\ -d\\ *)\n"
      "if [ -f \"$last\" ]; then cat \"$last\"; else cat; fi\n"
      ";;\n"
      "esac\n"
      "exit 0\n");
  script.close();
  if (!QFile::setPermissions(gpg, QFile::ReadOwner | QFile::WriteOwner |
                                      QFile::ExeOwner)) {
    return {};
  }
  return gpg;
}

/**
 * @brief Write an executable shell script standing in for git: it appends
 * one line per call to @p log, the physical working directory first and
 * then the arguments (see fakeGitCalls), and exits with @p exitCode.
 * @return The script path, or an empty string when it could not be written.
 */
auto writeFakeGit(const QString &dir, const QString &log, int exitCode)
    -> QString {
  const QString git = QDir(dir).filePath(QStringLiteral("git"));
  QFile script(git);
  if (!script.open(QIODevice::WriteOnly)) {
    return {};
  }
  script.write(QStringLiteral("#!/bin/sh\n"
                              "echo \"$(pwd -P) $@\" >> '%1'\n"
                              "echo 'fake git says no' >&2\n"
                              "exit %2\n")
                   .arg(log)
                   .arg(exitCode)
                   .toUtf8());
  script.close();
  if (!QFile::setPermissions(git, QFile::ReadOwner | QFile::WriteOwner |
                                      QFile::ExeOwner)) {
    return {};
  }
  return git;
}

/**
 * @brief The calls a fake git logged, as (working directory, arguments)
 * pairs in the order they were made; the directory is canonical so it
 * compares with QFileInfo::canonicalFilePath() of the store.
 */
auto fakeGitCalls(const QString &log) -> QList<QPair<QString, QString>> {
  QList<QPair<QString, QString>> calls;
  QFile logFile(log);
  if (!logFile.open(QIODevice::ReadOnly)) {
    return calls;
  }
  const QStringList lines =
      QString::fromUtf8(logFile.readAll()).split(u'\n', Qt::SkipEmptyParts);
  for (const QString &line : lines) {
    const qsizetype space = line.indexOf(u' ');
    calls << qMakePair(line.left(space), line.mid(space + 1));
  }
  return calls;
}

/**
 * @brief Counts the decrypts the backend answers, with content or with a
 * failure, from the moment it is created.
 *
 * A test that starts a decrypt through the tree (a click, Return, Ctrl+G)
 * and answers it itself must still wait for the backend's own answer before
 * its window goes: the backend outlives the window, and a late answer would
 * otherwise land in the next test's window. The files are not encrypted, so
 * with the real gpg the answer is a failure.
 */
class ShowAnswers {
public:
  ShowAnswers()
      : m_shown(QtPassSettings::getPass(), &Pass::finishedShow),
        m_failed(QtPassSettings::getPass(), &Pass::processErrorExit) {}

  /// Spin until @p count answers arrived; false when they did not in time.
  auto waitFor(int count, int timeoutMs = 10000) -> bool {
    QElapsedTimer timer;
    timer.start();
    while (m_shown.count() + m_failed.count() < count &&
           timer.elapsed() < timeoutMs) {
      QTest::qWait(20);
    }
    return m_shown.count() + m_failed.count() >= count;
  }

private:
  QSignalSpy m_shown;
  QSignalSpy m_failed;
};

} // namespace

class tst_mainwindow : public QObject {
  Q_OBJECT

  QTemporaryDir m_storeDir;
  /// GNUPGHOME for every gpg this suite starts: the real gpg the tree clicks
  /// run (on files that are not encrypted) must never open the user's
  /// keyring, nor reach the user's agent.
  QTemporaryDir m_gnupgHome;
  QScopedPointer<MainWindow> m_window;
  QString m_gpgPath;

private Q_SLOTS:
  void initTestCase();
  void init();
  void cleanup();
  void cleanupTestCase();

  void constructionDoesNotCrash();
  void setUiElementsEnabledDisablesTreeView();
  void setUiElementsEnabledEnablesTreeView();
  void backendCompletionReachesTheWindowThroughQtPass();
  void reencryptKeepsUiDisabledUntilEnd();
  void reencryptProgressSurvivesQueuedEnd();
  void reencryptProgressSurvivesANestedLoopThatEndsTheRun();
  void flashTextSetsContent();
  void flashTextErrorDoesNotCrash();
  void flashTextHtmlRenderedInBrowser();
  void flashTextKeepsOnlyTheLatestOutput();
  void flashTextWrapsALongUnbrokenRunAnywhere();
  void flashTextNonErrorClearsErrorForeground();
  void flashTextIsNeverALink();
  void anEntryShownAsItIsHasNoLinks();
  void showStatusMessageAppearsInStatusBar();
  void deselectDoesNotCrash();
  void onProcessOutputAppendsToPanel();
  void onProcessOutputSkippedWhenPanelHidden();
  void passwordFromFileToClipboardCopiesFirstLine();
  void crlfEntryCopiesThePasswordWithoutItsLineEnd();
  void passwordFromFileToClipboardSkipsOtpSecret();
  void copyRequestAnswersOnlyItsOwnEntry();
  void templateMarkedSecretsAreHidden();
  void secretsAreHiddenWithTemplatesOff();
  void ctrlCCopiesTheSelectedText();
  void everyCopyKeyCopiesASearchResultAsASecret();
  void copyLinkLocationCopiesAsASecret();
  void copyLinkLocationFindsTheLinkRightToLeft();
  void otpRequestAnswersOnlyItsOwnEntry();
  void otpRequestKeepsThePasswordOffTheClipboard();
  void otpFastPathCopiesTheVisibleCodeWithoutDecrypting();
  void cancelOtpRequestForgetsBothPendingRequests();
  void refusedShowClearsThePreviousEntryAndReleasesTheInterface();
  void clipboardAutoclearSurvivesShowingAnotherEntry();
  void showTextAsQRCodeReportsMissingQrencode();
  void clearingThePanelClosesTheQRCode();
  void textBrowserFollowsRuntimePaletteChange();
  void fieldFrameBorderFollowsRuntimePaletteChange();
  void toolsAreaBarDropsStaleStylePaletteAfterThemeSwitch_data();
  void toolsAreaBarDropsStaleStylePaletteAfterThemeSwitch();
  void toolsAreaBarKeepsHeaderTintInSameTheme_data();
  void toolsAreaBarKeepsHeaderTintInSameTheme();
  void toolsAreaBarDropsAStampThatPrecedesTheSwitch_data();
  void toolsAreaBarDropsAStampThatPrecedesTheSwitch();
  void toolsAreaBarKeepsAnyHeaderBeforeAThemeSwitch_data();
  void toolsAreaBarKeepsAnyHeaderBeforeAThemeSwitch();
  void firstRunWizardCancelledStopsStartup();
  void firstRunWizardSetsUpTheStore();
  void windowFlagsAreOnlyRebuiltWhenAlwaysOnTopChanges();
  void restoreWindowAppliesSavedGeometry();
  void restoreWindowCentresWhenNothingSaved();
  void menuBarCarriesEveryToolbarActionAndTheMenuOnlyOnes();
  void menuBarCanBeHiddenAndComesBackWithCtrlM();
  void altTapShowsTheHiddenMenuBarUntilTappedAgain();
  void altPeekEndsOnEscapeAndAfterAShortcut();
  void altMnemonicOpensAMenuWhileTheBarIsHidden();
  void altLeavesAMenuBarShownByChoiceAlone();
  void processOutputIsToggledFromTheSettingsMenu();
  void gitButtonsOnlyExistWhenGitIsInUse();
  void searchMatchesWordsLiterallyAndInOrder();
  void quitIsAnActionNotAStrayShortcut();
  void quitIsWiredToTheApplication();
  void closeWindowHonoursHideOnClose();
  void closeWithoutATrayIconDoesNotHide();
  void closeEventSavesGeometryAlsoWhenHidingToTray();

  void constructorAppliesMonospaceAndNoWrap();
  void backendOutputReachesTheConsoleUnlessSensitive();
  void faqOpensTheWebsite();
  void clickingNothingClearsThePanel();
  void staleDecryptDoesNotRepaintThePanel();
  void entryTextKeepsItsWhiteSpace();
  void hiddenContentIsClearedFromThePanelOnTheTimer();
  void otpAnswerWithoutContentReportsTheFailedDecrypt();
  void otpAnswerWithoutACodeSaysSo();
  void otpNeedsASelectionAndTheSetting();
  void editRequestIsIgnoredWhileEditIsDisabled();
  void editRequestEditsTheShownEntry();
  void editPullsFirstWhenAutoPullIsOn();
  void failedPushAfterASaveStaysOnScreen();
  void refreshAfterPushGivesWayToTheUser();
  void doubleClickEditsAnEntryButNotAFolder();
  void aDoubleClickOnASearchResultOpensThatResultOnly();
  void aDoubleClickOnAProfileOpensNoEntry();
  void aCopyOutOfTheEditorIsAutocleared();
  void pullAndPushRunGitInTheStore();
  void grepModeChangesTheSearchBox();
  void grepFindsContentAndNavigatesToTheEntry();
  void deselectLeavesGrepModeWhenResultsAreShown();
  void entryActionsWaitWhileContentResultsHideTheTree();
  void grepResultsOfTheOtherBackendAreDropped();
  void grepResultsHideWhatThePanelHides();
  /// Results and the shown entry each keep their own autoclear deadline.
  void grepResultsKeepTheirOwnAutoclear();
  void settingsCancelARunningContentSearch();
  void emptyingTheSearchLeavesNothingCurrent();
  void searchForAFolderWithoutFilesSelectsNothing();
  void enterInTheSearchBoxOpensTheFirstMatch();
  void enterInTheSearchBoxPrefersTheEntryNamedAsTyped();
  void enterInsideTheSearchDelayUsesTheTypedText();
  void downThenEnterInsideTheSearchDelayUsesTheTypedText();
  void messageFromAnotherInstanceShowsAndSearches();
  void aSearchWordFromAnotherInstanceFindsUnopenedFolders();
  void messageFromAnotherInstanceOpensOnlyAnExactMatch();
  void anExactMatchKeepsSpacesInTheName();
  void messageFromAnotherInstanceLeavesContentSearch();
  void newSearchTextCancelsAWaitingOpen();
  void acceptedSettingsCancelAWaitingOpen();
  void backslashSearchFindsTheEntryOnWindows();
  void exactMatchFollowsACaseInsensitiveFileSystem();
  void configDialogAcceptedReappliesTheSettings();
  void configDialogCancelledChangesNothing();
  void aboutBoxNamesTheProgramAndLicence();
  void profilesFillTheBoxAndSwitchTheStore();
  void profileGitFlagsDoNotReplaceTheGitPage();
  void reencryptKeepsTheProfilesGitFlags();
  void profileBoxIsDisabledWhileAnOperationRuns();
  void theWatchdogOffersToStopARunThatStillGoes();
  void trayIconFollowsTheSetting();
  void keyPressesReachTheWindow();
  void downArrowInTheSearchBoxMovesToTheTree();
  void returnInTheSearchBoxEndsThere();
  void returnOnAContentSearchResultOpensIt();
  void cancellingAContentSearchStopsIt();
  void browserContextMenuBelongsToTheWindow();
  void contextMenuOnEmptySpaceOffersFolderActions();
  void contextMenuOnAPasswordOffersEditRenameDelete();
  void contextMenuOnAFolderOffersSharing();
  void aTreeMenuClosesWhenItsFolderIsGone();
  void aTreeMenuActsOnTheEntryItWasOpenedOn();
  void aTreeMenuDoesNothingOnceItsEntryIsGone();
  void shareMenuExportsThePublicKey();
  void shareMenuReencryptAsksFirst();
  void reencryptQuestionKeepsItsWarning();
  void addFolderCreatesItWithoutAGpgId();
  void addFolderRefusesEscapesAndDuplicates();
  void addFolderRefusesHiddenAndLinkedPlaces();
  void addFolderShowsAMarkedUpPlaceAsText();
  void renameFolderMovesIt();
  void renamePasswordMovesIt();
  void renameTakesTheNameAsANameOnly();
  void deleteNeedsASelection();
  void deletePasswordAsksFirst();
  void backendErrorsArePlainText();
  void deleteFolderWarnsAboutStrayFiles();
  void aFolderNameCannotTurnTheQuestionAround();
  void aMessageBoxShowsABoundedText();
  void deleteFolderWarnsAboutAFolderItCannotRead();
  void deleteLinkedFolderRemovesOnlyTheLink();
  void usersDialogOpensForTheStoreButNotForALink();
  void usersGoesByTheFolderTheTreeShowsAsChosen();
  void usersIsOffWhileContentSearchResultsHideTheTree();
  void addPasswordOffersTheStoreFolders();
  void aWorkingStoreEndsTheFirstRun();
  void savingANewEntryDoesNotShowTheSelectedOneAgain();
  void typingInSearchDropsAPendingDecrypt();
  void editDoesNotClobberClipboardWithAlwaysCopy();
  void addPasswordOnLinkedFolderRefused();
  void reencryptCancelIsReportedInTheStatusBar();
  void exportRefusesAKeyAnotherKeyHolds();

private:
  auto runFirstRunFlow(const std::function<bool(FirstRunWizard *)> &onWizard,
                       bool *initSucceeded) -> int;
  static void toolsAreaBars();
  auto toolsAreaBar(const QString &name) -> QWidget *;
  void rebuildWindow(const std::function<void(AppSettings &)> &tweak);
  auto rebuildWithFakeGpg(QTemporaryDir &scratch,
                          const std::function<void(AppSettings &)> &tweak = {})
      -> QString;
  auto selectPath(const QString &absolutePath) -> bool;
  auto waitForQuietTree() -> bool;
  auto treeView() -> QTreeView *;
  auto browser() -> QTextBrowser *;
  auto searchBox() -> QLineEdit *;
  auto passwordName() -> QLabel *;
};

void tst_mainwindow::initTestCase() {
  isolateTestSettings();
  QVERIFY2(m_storeDir.isValid(), "temp store dir must be created");
  QVERIFY2(m_gnupgHome.isValid(), "temp GNUPGHOME must be created");
  // Pass::init() hands the inherited GNUPGHOME to every gpg it starts, and
  // the blocking calls inherit the process environment: set it before the
  // first backend is built.
  QVERIFY(qputenv("GNUPGHOME", m_gnupgHome.path().toLocal8Bit()));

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
    s.showMenuBar = false;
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

void tst_mainwindow::cleanup() {
  // A test may leave a decrypt running: a tree click starts gpg asynchronously
  // and the test does not always wait for it to land. Destroying the window
  // then tears the running QProcess down mid-run, which prints "QProcess:
  // Destroyed while process is still running" and can corrupt the heap and
  // abort the whole suite. Let the backend go idle first (best effort, bounded)
  // so nothing is still running when the window is destroyed.
  QDeadlineTimer deadline(10000);
  while (!QtPassSettings::backendsIdle() && !deadline.hasExpired()) {
    QTest::qWait(20);
  }
  m_window.reset();
}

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
 * @brief A backend completion travels Pass -> QtPass -> MainWindow: the
 * output lands in the text browser, the grey stderr chatter too, the status
 * bar gets the key-generation message and the interface is enabled again.
 * This is the window's half of the QtPass signal contract; tst_qtpass only
 * sees the signals leave.
 */
void tst_mainwindow::backendCompletionReachesTheWindowThroughQtPass() {
  auto *treeView = m_window->findChild<QTreeView *>(QStringLiteral("treeView"));
  auto *browser =
      m_window->findChild<QTextBrowser *>(QStringLiteral("textBrowser"));
  QVERIFY(treeView != nullptr && browser != nullptr);

  m_window->setUiElementsEnabled(false);
  emit QtPassSettings::getPass()
      -> finishedGitPull(QStringLiteral("pulled via qtpass"),
                         QStringLiteral("already up to date"));
  QVERIFY2(treeView->isEnabled(), "operationFinished must re-enable the UI");
  const QString shown = browser->toPlainText();
  QVERIFY2(shown.contains(QStringLiteral("pulled via qtpass")),
           qPrintable(shown));
  QVERIFY2(shown.contains(QStringLiteral("already up to date")),
           qPrintable(shown));

  m_window->setUiElementsEnabled(false);
  emit QtPassSettings::getPass()
      -> processErrorExit(1, QStringLiteral("gpg died"));
  QVERIFY(treeView->isEnabled());
  QVERIFY(browser->toPlainText().contains(QStringLiteral("gpg died")));

  emit QtPassSettings::getPass()
      -> finishedGenerateGPGKeys(QString(), QString());
  QVERIFY2(m_window->statusBar()->currentMessage().contains(
               QStringLiteral("generated successfully")),
           qPrintable(m_window->statusBar()->currentMessage()));
}

/**
 * @brief Between startReencryptPath() and endReencryptPath() the interface
 * stays disabled and a cancellable progress dialog is shown.
 *
 * The re-encryption now runs on a worker thread, so the git commands queued by
 * Init/Move/Copy finish (and call setUiElementsEnabled(true)) while files are
 * still being rewritten; that call must be ignored until the run ends.
 */
void tst_mainwindow::reencryptKeepsUiDisabledUntilEnd() {
  auto *treeView = m_window->findChild<QTreeView *>(QStringLiteral("treeView"));
  QVERIFY2(treeView != nullptr, "treeView widget must exist");

  m_window->startReencryptPath();
  QVERIFY2(!treeView->isEnabled(), "treeView must be disabled during a run");
  auto *progress = m_window->findChild<QProgressDialog *>();
  QVERIFY2(progress != nullptr, "a progress dialog must be shown");
  QVERIFY2(progress->isVisible(), "the progress dialog must be visible");

  // Calling startReencryptPath twice (MainWindow::reencryptPath does so
  // preemptively, then the ImitatePass signal repeats it) is idempotent.
  m_window->startReencryptPath();
  QCOMPARE(m_window->findChildren<QProgressDialog *>().size(), 1);

  m_window->reencryptProgress(2, 5);
  QCOMPARE(progress->maximum(), 5);
  QCOMPARE(progress->value(), 2);

  // An unrelated completion must not release the UI while the worker runs.
  m_window->setUiElementsEnabled(true);
  QVERIFY2(!treeView->isEnabled(),
           "treeView must stay disabled until endReencryptPath");

  m_window->endReencryptPath();
  QVERIFY2(treeView->isEnabled(), "treeView must be re-enabled at the end");
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY2(m_window->findChild<QProgressDialog *>() == nullptr,
           "the progress dialog must be gone after the run");

  // The guard is released: the normal enable/disable cycle works again.
  m_window->setUiElementsEnabled(false);
  QVERIFY(!treeView->isEnabled());
  m_window->setUiElementsEnabled(true);
  QVERIFY(treeView->isEnabled());
}

/**
 * @brief The dialog is not deleted while its setValue() is on the stack.
 *
 * setValue() on the modal dialog runs processEvents(). When that delivers
 * the worker's error box, its nested event loop runs endReencryptPath() and
 * then processes the dialog's deleteLater(): the dialog went while setValue()
 * still ran on it. Here the queued call ends the run and flushes deferred
 * deletes, as that nested loop does.
 */
void tst_mainwindow::reencryptProgressSurvivesANestedLoopThatEndsTheRun() {
  m_window->startReencryptPath();
  QPointer<QProgressDialog> progress = m_window->findChild<QProgressDialog *>();
  QVERIFY2(progress != nullptr, "a progress dialog must be shown");
  m_window->reencryptProgress(0, 5);
  QTest::qWait(10);

  bool aliveInside = false;
  bool ran = false;
  QMetaObject::invokeMethod(
      m_window.data(),
      [this, &progress, &aliveInside, &ran]() {
        m_window->endReencryptPath();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        aliveInside = !progress.isNull();
        ran = true;
      },
      Qt::QueuedConnection);
  m_window->reencryptProgress(5, 5);
  QVERIFY2(ran, "the queued end must have run inside setValue()");
  QVERIFY2(aliveInside, "the dialog must outlive its own setValue()");
  QTRY_VERIFY2(progress.isNull(), "the dialog is deleted afterwards");
}

/**
 * @brief A completion queued behind the last progress event must not crash.
 *
 * The worker emits reencryptProgress(N, N) and immediately queues
 * finishReencrypt(), so both sit in the GUI thread's event queue together.
 * QProgressDialog::setValue() on a modal dialog calls processEvents(), which
 * delivers that completion (and thus endReencryptPath()) while
 * reencryptProgress() is still on the stack: the dialog is hidden and
 * m_reencryptProgress reset to null under its feet. Nothing may touch the
 * pointer after setValue() returns.
 */
void tst_mainwindow::reencryptProgressSurvivesQueuedEnd() {
  auto *treeView = m_window->findChild<QTreeView *>(QStringLiteral("treeView"));
  QVERIFY2(treeView != nullptr, "treeView widget must exist");

  m_window->startReencryptPath();
  auto *progress = m_window->findChild<QProgressDialog *>();
  QVERIFY2(progress != nullptr, "a progress dialog must be shown");
  QVERIFY2(progress->isVisible(), "the progress dialog must be visible");
  QVERIFY2(progress->isModal(),
           "the dialog must be modal for setValue() to process events");

  // Mirror the worker's first report. QProgressDialog only starts processing
  // events from setValue() once its minimum-duration timer (0 ms here) has
  // fired, so let it.
  m_window->reencryptProgress(0, 5);
  QTest::qWait(10);

  // Same ordering as the worker's last two posts: the completion is already
  // queued when the final progress event is handled.
  QMetaObject::invokeMethod(
      m_window.data(), [this]() { m_window->endReencryptPath(); },
      Qt::QueuedConnection);
  m_window->reencryptProgress(5, 5);

  QVERIFY2(treeView->isEnabled(),
           "the queued endReencryptPath must have run inside setValue()");
  QVERIFY2(!progress->isVisible(), "the dialog must be hidden by the end");
  QCOMPARE(progress->maximum(), 5);
  QCOMPARE(progress->value(), 5);

  // A late progress event after the run is a no-op, not a crash.
  m_window->reencryptProgress(6, 6);
  QCOMPARE(progress->value(), 5);

  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY2(m_window->findChild<QProgressDialog *>() == nullptr,
           "the progress dialog must be gone after the run");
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
 * @brief Output appended message after message is kept to the panel's cap:
 *        the oldest goes, from the front and at a paragraph, the latest
 *        stays (ANT-2026-VQGRD45V).
 */
void tst_mainwindow::flashTextKeepsOnlyTheLatestOutput() {
  auto *browser =
      m_window->findChild<QTextBrowser *>(QStringLiteral("textBrowser"));
  QVERIFY(browser != nullptr);
  m_window->flashText(QStringLiteral("first message"), false);
  const QString line(1000, QLatin1Char('x'));
  for (int i = 0; i < 200; ++i) {
    m_window->flashText(QStringLiteral("<p>message %1 %2</p>").arg(i).arg(line),
                        false, true);
  }
  const QString shown = browser->toPlainText();
  QVERIFY2(browser->document()->characterCount() <=
               MainWindow::kMaxFlashCharacters,
           qPrintable(QString::number(browser->document()->characterCount())));
  QVERIFY(!shown.contains(QStringLiteral("first message")));
  QVERIFY(!shown.contains(QStringLiteral("message 0 ")));
  QVERIFY(shown.contains(QStringLiteral("message 199 ")));
  // Cut at a paragraph: the panel starts with a whole message.
  QVERIFY2(shown.startsWith(QStringLiteral("message ")),
           qPrintable(shown.left(40)));

  // A paragraph boundary far past half the cap is still where it cuts: one
  // older paragraph longer than the cap, a new message after it.
  m_window->flashText(QStringLiteral("reset"), false);
  m_window->flashText(QStringLiteral("<p>old %1</p>").arg(QString(80000, 'o')),
                      false, true);
  m_window->flashText(QStringLiteral("<p>new %1</p>").arg(QString(10000, 'n')),
                      false, true);
  QVERIFY2(browser->toPlainText().startsWith(QStringLiteral("new ")),
           qPrintable(browser->toPlainText().left(20)));

  // A new message is never cut, however long: an entry shown this way, its
  // password on the first line, stays whole.
  const QString entry =
      QStringLiteral("s3cret-password\n") + QString(70000, QLatin1Char('a'));
  m_window->flashText(QtPass::formatOutput(entry, QString(), QString(), false),
                      false, true);
  QVERIFY(browser->toPlainText().contains(QStringLiteral("s3cret-password")));
  QVERIFY(browser->toPlainText().contains(QString(70000, QLatin1Char('a'))));
  QVERIFY(!browser->toPlainText().contains(QStringLiteral("new nnn")));
}

/**
 * @brief Text with hundreds of thousands of letters in a row wraps anywhere
 * in the main browser, which is linear; at word boundaries Qt took seconds
 * to minutes (scan finding ANT-2026-0RRSZ1YR). Text of words, shown after
 * it, gets word wrap back.
 */
void tst_mainwindow::flashTextWrapsALongUnbrokenRunAnywhere() {
  auto *browser =
      m_window->findChild<QTextBrowser *>(QStringLiteral("textBrowser"));
  QVERIFY(browser != nullptr);
  m_window->flashText(QString(400000, QLatin1Char('a')), false, false);
  QCOMPARE(browser->wordWrapMode(), QTextOption::WrapAnywhere);
  m_window->flashText(QStringLiteral("a few words"), false, false);
  QCOMPARE(browser->wordWrapMode(), QTextOption::WrapAtWordBoundaryOrAnywhere);
  m_window->flashText(QString(400000, QLatin1Char('b')), false, true);
  QCOMPARE(browser->wordWrapMode(), QTextOption::WrapAnywhere);
  browser->clear();

  // Links split the run in the source ("<a href" has a space), not on
  // screen: what is shown counts.
  const QString link = QStringLiteral("<a href=\"https://x.example\">") +
                       QString(4000, QLatin1Char('a')) + QStringLiteral("</a>");
  m_window->flashText(link.repeated(100), false, true);
  QCOMPARE(browser->wordWrapMode(), QTextOption::WrapAnywhere);
  browser->clear();

  // Qt does not wrap at a no-break space, which toPlainText() would show
  // as a plain one.
  m_window->flashText(
      (QString(4000, QLatin1Char('a')) + QChar(0x00A0)).repeated(100), false,
      false);
  QCOMPARE(browser->wordWrapMode(), QTextOption::WrapAnywhere);
  browser->clear();
}

/**
 * @brief Shown as it is, an entry holds the password and every secret field
 *        in its text: none of it becomes a link, or a click on a URL-shaped
 *        password handed it to the browser.
 */
void tst_mainwindow::anEntryShownAsItIsHasNoLinks() {
  const AppSettings before = QtPassSettings::load();
  const auto restore = qScopeGuard([&before] { QtPassSettings::save(before); });
  AppSettings s = before;
  s.displayAsIs = true;
  s.hideContent = false;
  QtPassSettings::save(s);
  auto *browser =
      m_window->findChild<QTextBrowser *>(QStringLiteral("textBrowser"));
  QVERIFY(browser != nullptr);
  browser->clear();
  m_window->passShowHandler(QStringLiteral(
      "https://example.org/?p=s3cret\nurl: https://example.org/login\n"));
  QVERIFY2(browser->toPlainText().contains(
               QStringLiteral("https://example.org/?p=s3cret")),
           qPrintable(browser->toPlainText()));
  QVERIFY2(!browser->toHtml().contains(QStringLiteral("href")),
           qPrintable(browser->toHtml()));
  browser->clear();
}

/**
 * @brief A message flashText() shows is never a link: with the cursor left
 *        on a linkified URL of the entry shown before, the message took over
 *        its anchor and a click opened that address.
 */
void tst_mainwindow::flashTextIsNeverALink() {
  auto *browser =
      m_window->findChild<QTextBrowser *>(QStringLiteral("textBrowser"));
  QVERIFY(browser != nullptr);
  for (const bool isError : {false, true}) {
    browser->setHtml(QStringLiteral(
        "<a href=\"https://example.org/x\">https://example.org/x</a>"));
    QTextCursor cursor(browser->document());
    cursor.setPosition(3);
    browser->setTextCursor(cursor);
    QVERIFY(browser->currentCharFormat().isAnchor());
    m_window->flashText(QStringLiteral("No OTP code found"), isError);
    QCOMPARE(browser->toPlainText(), QStringLiteral("No OTP code found"));
    QVERIFY2(!browser->toHtml().contains(QStringLiteral("href")),
             qPrintable(browser->toHtml()));
    QTextCursor at(browser->document());
    at.setPosition(3);
    QVERIFY(!at.charFormat().isAnchor());
  }
  browser->clear();
}

/**
 * @brief A plain-text non-error flashText() shown after an error must not
 * stay red, and must not pin an explicit foreground either.
 *
 * flashText(isError=true) merges Qt::red into the browser's current char
 * format and setPlainText() re-applies that format to the whole new document,
 * so without a reset the next plain-text message inherits the red. The reset
 * has to remove the ForegroundBrush property rather than set a palette colour:
 * an explicit foreground would stop the text from following a runtime
 * light/dark palette switch (#946).
 */
void tst_mainwindow::flashTextNonErrorClearsErrorForeground() {
  auto *browser =
      m_window->findChild<QTextBrowser *>(QStringLiteral("textBrowser"));
  QVERIFY2(browser != nullptr, "textBrowser must exist");

  m_window->flashText(QStringLiteral("something failed"), true);
  QCOMPARE(browser->toPlainText(), QStringLiteral("something failed"));
  const QList<QTextCharFormat> errorFormats =
      fragmentFormats(browser->document());
  QVERIFY2(!errorFormats.isEmpty(),
           "the error message must produce a fragment");
  for (const QTextCharFormat &format : errorFormats) {
    QVERIFY2(format.hasProperty(QTextFormat::ForegroundBrush),
             "an error message must carry an explicit foreground");
    QCOMPARE(format.foreground().color(), QColor(Qt::red));
  }

  m_window->flashText(QStringLiteral("all good"), false);
  QCOMPARE(browser->toPlainText(), QStringLiteral("all good"));
  const QList<QTextCharFormat> okFormats = fragmentFormats(browser->document());
  QVERIFY2(!okFormats.isEmpty(),
           "the non-error message must produce a fragment");
  for (const QTextCharFormat &format : okFormats) {
    QVERIFY2(!format.hasProperty(QTextFormat::ForegroundBrush),
             "a non-error message shown after an error must not carry an "
             "explicit foreground (neither the stale red nor a pinned "
             "palette colour)");
  }
  QVERIFY2(
      !browser->currentCharFormat().hasProperty(QTextFormat::ForegroundBrush),
      "the insertion format must not keep an explicit foreground for "
      "the next message");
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

namespace {
/**
 * Create <name>.gpg in the store, make it the tree's current entry and press
 * Ctrl+C on it, i.e. arm a copy request for it. The backend's decrypt of the
 * fake file fails later on the event loop; the tests below answer the
 * request synchronously first, the way a real finishedShow would.
 */
/// The file system model's row for @p path, in the model the tree shows
/// now. StoreTree::reload() puts a new QFileSystemModel under the proxy when
/// the store changes (a folder or entry a test just made), so a model
/// fetched before a wait may be the retired one, whose indexes the proxy no
/// longer maps.
auto sourceIndexFor(QTreeView *tree, const QString &path) -> QModelIndex {
  auto *proxy = qobject_cast<QSortFilterProxyModel *>(tree->model());
  return qobject_cast<QFileSystemModel *>(proxy->sourceModel())->index(path);
}

/// The tree's row for @p path, mapped through the model it shows now (see
/// sourceIndexFor()); invalid while the tree hides it.
auto shownIndexFor(QTreeView *tree, const QString &path) -> QModelIndex {
  auto *proxy = qobject_cast<QSortFilterProxyModel *>(tree->model());
  return proxy->mapFromSource(sourceIndexFor(tree, path));
}

auto selectEntry(MainWindow *window, const QString &storeDir,
                 const QString &name) -> bool {
  const QString path = QDir(storeDir).filePath(name + QStringLiteral(".gpg"));
  QFile f(path);
  if (!f.open(QIODevice::WriteOnly)) {
    return false;
  }
  f.write("not really encrypted");
  f.close();
  auto *tree = window->findChild<QTreeView *>(QStringLiteral("treeView"));
  QTRY_VERIFY_WITH_TIMEOUT_RETURN(sourceIndexFor(tree, path).isValid(), 10000,
                                  false);
  tree->setCurrentIndex(shownIndexFor(tree, path));
  return true;
}

/**
 * @brief Send one mouse event for the left button to a widget, as Qt
 *        delivers it, on the clock that QTest's own mouse events use. Qt
 *        hands the second press of a double-click on as a
 *        QEvent::MouseButtonDblClick when the first went to a widget of the
 *        same window, and as a plain press when it went to another window:
 *        a list, a menu, a dialog.
 * @param target The widget; for a view, its viewport.
 * @param type Press, double-click press, release or move.
 * @param global Position on the screen.
 * @param buttons The buttons held after the event.
 * @param after Time since the mouse event before it, by its time stamp,
 *        in ms.
 */
void sendMouse(QWidget *target, QEvent::Type type, const QPoint &global,
               Qt::MouseButtons buttons, int after) {
  QMouseEvent event(type, QPointF(target->mapFromGlobal(global)),
                    QPointF(global), Qt::LeftButton, buttons, Qt::NoModifier);
  QTest::lastMouseTimestamp += after;
  event.setTimestamp(static_cast<quint64>(QTest::lastMouseTimestamp));
  QApplication::sendEvent(target, &event);
}

/**
 * @brief A left click: a press and, 20 ms later, its release.
 * @param target The widget; for a view, its viewport.
 * @param global Position on the screen.
 * @param after As for sendMouse(), for the press.
 * @param press QEvent::MouseButtonDblClick for a click that Qt hands on as
 *        the second of a double-click.
 */
void sendClick(QWidget *target, const QPoint &global, int after,
               QEvent::Type press = QEvent::MouseButtonPress) {
  sendMouse(target, press, global, Qt::LeftButton, after);
  sendMouse(target, QEvent::MouseButtonRelease, global, Qt::NoButton, 20);
}

/// The double-click interval the tests with timed clicks run with, in ms,
/// whatever the platform has: their stamps and waits are made for it.
constexpr int kTestInterval = 400;

/**
 * @brief Whether two positions are further apart than a double-click
 *        allows.
 * @param a One position.
 * @param b The other.
 * @return true when a click at one is no double-click with one at the
 *         other.
 */
auto apart(const QPoint &a, const QPoint &b) -> bool {
  const int reach = QGuiApplication::styleHints()->mouseDoubleClickDistance();
  return qAbs(a.x() - b.x()) > reach || qAbs(a.y() - b.y()) > reach;
}

/// Create <name>.gpg (folders included) in the store and wait until the
/// tree's model has it; nothing is selected.
auto addEntry(MainWindow *window, const QString &storeDir, const QString &name)
    -> bool {
  const QString path = QDir(storeDir).filePath(name + QStringLiteral(".gpg"));
  if (!QDir().mkpath(QFileInfo(path).path())) {
    return false;
  }
  QFile f(path);
  if (!f.open(QIODevice::WriteOnly)) {
    return false;
  }
  f.write("not really encrypted");
  f.close();
  auto *tree = window->findChild<QTreeView *>(QStringLiteral("treeView"));
  QTRY_VERIFY_WITH_TIMEOUT_RETURN(sourceIndexFor(tree, path).isValid(), 10000,
                                  false);
  return true;
}

/// The proxy the tree shows, over its file system model.
auto storeProxy(MainWindow *window) -> QSortFilterProxyModel * {
  auto *tree = window->findChild<QTreeView *>(QStringLiteral("treeView"));
  return qobject_cast<QSortFilterProxyModel *>(tree->model());
}

/// Whether the tree lists @p path under the store root. The rows are
/// walked: QFileSystemModel::index(path) made a name-filtered entry visible
/// again on macOS.
auto inTree(QSortFilterProxyModel *proxy, const QString &storeDir,
            const QString &path) -> bool {
  auto *fs = qobject_cast<QFileSystemModel *>(proxy->sourceModel());
  const QModelIndex root = proxy->mapFromSource(fs->index(storeDir));
  const QString name = QFileInfo(path).fileName();
  for (int row = 0; row < proxy->rowCount(root); ++row) {
    if (fs->fileName(proxy->mapToSource(proxy->index(row, 0, root))) == name) {
      return true;
    }
  }
  return false;
}

/// Write the entry @p name (see selectEntry()) and make it current once the
/// tree lists it: made current while its folder still loads, it is no longer
/// current once the folder has.
auto selectListed(MainWindow *window, const QString &storeDir,
                  const QString &name) -> bool {
  const QString path = QDir(storeDir).filePath(name + QStringLiteral(".gpg"));
  if (!selectEntry(window, storeDir, name)) {
    return false;
  }
  auto *proxy = storeProxy(window);
  QTRY_VERIFY_WITH_TIMEOUT_RETURN(inTree(proxy, storeDir, path), 10000, false);
  auto *tree = window->findChild<QTreeView *>(QStringLiteral("treeView"));
  tree->setCurrentIndex(shownIndexFor(tree, path));
  return tree->currentIndex().isValid();
}

/// Hide every entry but @p keep from the tree, as a folder still loading
/// would: an open of @p path then has to wait.
auto hideAllBut(QSortFilterProxyModel *proxy, const QString &storeDir,
                const QString &path, const QString &keep) -> bool {
  qobject_cast<QFileSystemModel *>(proxy->sourceModel())
      ->setNameFilters({keep});
  QTRY_VERIFY_WITH_TIMEOUT_RETURN(!inTree(proxy, storeDir, path), 5000, false);
  return true;
}

/// Show every entry again and report the store folder loaded, as the model
/// does when a folder finishes loading.
auto showLoaded(QSortFilterProxyModel *proxy, const QString &storeDir,
                const QString &path) -> bool {
  auto *fs = qobject_cast<QFileSystemModel *>(proxy->sourceModel());
  fs->setNameFilters({QStringLiteral("*.gpg")});
  QTRY_VERIFY_WITH_TIMEOUT_RETURN(inTree(proxy, storeDir, path), 5000, false);
  emit fs->directoryLoaded(storeDir);
  return true;
}

/// Why a staged-wait test is skipped where the open did not wait.
constexpr const char *kCannotStage =
    "the model's own path lookup shows a name-filtered entry again here "
    "(macOS), so an open that waits for the tree cannot be staged";

auto armCopyRequest(MainWindow *window, const QString &storeDir,
                    const QString &name) -> bool {
  return selectEntry(window, storeDir, name) &&
         QMetaObject::invokeMethod(window, "copyPasswordFromTreeview",
                                   Qt::DirectConnection);
}

/// Ctrl+G on the selected entry: with no OTP row on screen this queues a
/// decrypt and remembers the entry as the pending OTP request.
auto armOtpRequest(MainWindow *window, const QString &storeDir,
                   const QString &name) -> bool {
  return selectEntry(window, storeDir, name) &&
         QMetaObject::invokeMethod(window, "onOtp", Qt::DirectConnection);
}

/// RFC 6238 appendix B seed; the code changes every 30 s, so tests only
/// check its shape.
const QString kOtpUri = QStringLiteral(
    "otpauth://totp/Example:alice?secret=GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ&"
    "issuer=Example");
/// The pass-otp layout: password first, the otpauth URI as a bare line.
const QString kOtpEntry =
    QStringLiteral("hunter2\n") + kOtpUri + QStringLiteral("\n");

auto looksLikeOtpCode(const QString &s) -> bool {
  static const QRegularExpression six(QStringLiteral("^[0-9]{6}$"));
  return six.match(s).hasMatch();
}
} // namespace

/**
 * @brief Ctrl+G on an entry with no code on screen decrypts it; only that
 *        entry's decrypt yields a code, and only once.
 */
/**
 * @brief Ctrl+C with text selected in the shown entry copies that text: the
 *        window-wide shortcut put the entry's password on the clipboard
 *        instead, with "Copied to clipboard", and cleared the selection.
 *        The copy is tracked, so the autoclear takes it off the clipboard.
 */
void tst_mainwindow::ctrlCCopiesTheSelectedText() {
  const AppSettings before = QtPassSettings::load();
  const auto restore = qScopeGuard([&before] { QtPassSettings::save(before); });
  AppSettings s = before;
  s.hidePassword = false;
  s.hideContent = false;
  s.displayAsIs = false;
  s.useTemplate = false;
  s.useSelection = false;
  s.useAutoclear = false;
  QtPassSettings::save(s);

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
  // Tracked for the autoclear like any copy QtPass makes: what the timer
  // runs takes it off the clipboard again.
  m_window->findChild<QtPass *>()->clipboard().clear();
  QVERIFY2(clip->text().isEmpty(), qPrintable(clip->text()));

  // A selectable label (the entry name, the OTP code) the same way, through
  // the clipboard manager, which tracks it for the autoclear.
  auto *label =
      new QLabel(QStringLiteral("code 123456"), browser->parentWidget());
  label->setTextInteractionFlags(Qt::TextSelectableByMouse);
  label->show();
  label->setFocus();
  label->setSelection(5, 6);
  QCOMPARE(QApplication::focusWidget(), label);
  QTest::keyClick(m_window.get(), Qt::Key_C, Qt::ControlModifier);
  QCOMPARE(clip->text(), QStringLiteral("123456"));
  QCOMPARE(m_window->findChild<QtPass *>()->clipboard().trackedText(),
           QStringLiteral("123456"));
  delete label;
}

/**
 * @brief Every Copy key (Ctrl+C, Ctrl+Insert) copies a content search result
 *        line through the clipboard manager: marked as a secret and tracked
 *        for the autoclear. Ctrl+Insert reached the view's own copy, which
 *        put the decrypted line on the clipboard bare.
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
  ClipboardManager &manager = m_window->findChild<QtPass *>()->clipboard();
  // Every Copy key this platform has (Ctrl+C, and Ctrl+Insert and F16 on
  // X11), sent to the focused list, so its own handling of the key is in
  // the way as it is for the user.
  const QList<QKeySequence> copyKeys =
      QKeySequence::keyBindings(QKeySequence::Copy);
  QVERIFY(!copyKeys.isEmpty());
  for (const QKeySequence &keys : copyKeys) {
    clip->setText(QStringLiteral("sentinel"));
    manager.clear();
    QTest::keySequence(results, keys);
    QCOMPARE(clip->text(), QStringLiteral("pin: 4321"));
    QCOMPARE(manager.trackedText(), QStringLiteral("pin: 4321"));
#if defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
    QVERIFY(clip->mimeData()->hasFormat(
        QStringLiteral("x-kde-passwordManagerHint")));
#endif
  }
}

/**
 * @brief "Copy Link Location" in the shown entry's context menu copies the
 *        link through the clipboard manager: marked as a secret and tracked
 *        for the autoclear. Qt's own action put it out bare, and the link
 *        can carry a token.
 */
void tst_mainwindow::copyLinkLocationCopiesAsASecret() {
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  auto *browser =
      m_window->findChild<QTextBrowser *>(QStringLiteral("textBrowser"));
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
  QTextCursor cursor(browser->document());
  cursor.movePosition(QTextCursor::End);
  cursor.movePosition(QTextCursor::Left, QTextCursor::MoveAnchor, 2);
  browser->setTextCursor(cursor);
  browser->ensureCursorVisible();
  QVERIFY(browser->verticalScrollBar()->value() > 0);
  const QPoint pos = browser->cursorRect(cursor).center();
  QCOMPARE(browser->anchorAt(pos), url);

  QMenu *menu = nullptr;
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "browserContextMenu", Qt::DirectConnection,
      Q_RETURN_ARG(QMenu *, menu), Q_ARG(QPoint, pos)));
  QVERIFY(menu != nullptr);
  const auto cleanup = qScopeGuard([menu, browser] {
    delete menu;
    browser->clear();
  });
  auto *copyLink = menu->findChild<QAction *>(QStringLiteral("link-copy"));
  QVERIFY2(copyLink != nullptr, "Qt's menu names the action link-copy");
  QVERIFY2(copyLink->isEnabled(), "the menu must see the link under pos");
  QClipboard *clip = QApplication::clipboard();
  clip->setText(QStringLiteral("sentinel"));
  ClipboardManager &manager = m_window->findChild<QtPass *>()->clipboard();
  manager.clear();
  copyLink->trigger();
  QCOMPARE(clip->text(), url);
  QCOMPARE(manager.trackedText(), url);
#if defined(Q_OS_UNIX) && !defined(Q_OS_DARWIN)
  QVERIFY(
      clip->mimeData()->hasFormat(QStringLiteral("x-kde-passwordManagerHint")));
#endif
}

/**
 * @brief Right to left, with line wrapping off (the "no line wrapping"
 *        setting) and a long line, the menu still sees the link: Qt counts
 *        the horizontal offset from the other end there.
 */
void tst_mainwindow::copyLinkLocationFindsTheLinkRightToLeft() {
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  auto *browser =
      m_window->findChild<QTextBrowser *>(QStringLiteral("textBrowser"));
  QVERIFY(browser != nullptr);
  const auto restore = qScopeGuard([browser, wrap = browser->lineWrapMode(),
                                    dir = browser->layoutDirection()] {
    browser->setLineWrapMode(wrap);
    browser->setLayoutDirection(dir);
    browser->clear();
  });
  browser->setLineWrapMode(QTextEdit::NoWrap);
  browser->setLayoutDirection(Qt::RightToLeft);
  const QString url = QStringLiteral("https://example.org/reset?token=s3cret");
  browser->setHtml(QStringLiteral("<a href=\"%1\">reset link</a> ").arg(url) +
                   QString(400, QLatin1Char('x')));
  QVERIFY(browser->horizontalScrollBar()->maximum() > 0);
  QTextCursor cursor(browser->document());
  cursor.setPosition(2);
  browser->setTextCursor(cursor);
  browser->ensureCursorVisible();
  const QPoint pos = browser->cursorRect(cursor).center();
  QCOMPARE(browser->anchorAt(pos), url);

  QMenu *menu = nullptr;
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "browserContextMenu", Qt::DirectConnection,
      Q_RETURN_ARG(QMenu *, menu), Q_ARG(QPoint, pos)));
  QVERIFY(menu != nullptr);
  const auto cleanup = qScopeGuard([menu] { delete menu; });
  auto *copyLink = menu->findChild<QAction *>(QStringLiteral("link-copy"));
  QVERIFY(copyLink != nullptr);
  QVERIFY2(copyLink->isEnabled(), "the menu must see the link under pos");
}

/**
 * @brief "Also hide other secrets" works in the default setup, templates
 *        off: a line named by the word list becomes a hidden row instead of
 *        staying in the text below the fields. 2.0-rc2 showed `PIN: 4821`
 *        and a recovery key there, the switch ticked and doing nothing.
 */
void tst_mainwindow::secretsAreHiddenWithTemplatesOff() {
  const AppSettings before = QtPassSettings::load();
  const auto restore = qScopeGuard([&before] { QtPassSettings::save(before); });
  AppSettings s = before;
  s.hidePassword = true;
  s.hideSecretFields = true;
  s.secretFieldNames = AppSettings::defaultSecretFieldNames();
  s.hideAllFields = false;
  s.hideContent = false;
  s.displayAsIs = false;
  s.useTemplate = false;
  QtPassSettings::save(s);

  m_window->passShowHandler(
      QStringLiteral("correct horse battery staple\nlogin: alice\nPIN: 4821\n"
                     "Recovery key: write-it-down\n"));
  auto *browser =
      m_window->findChild<QTextBrowser *>(QStringLiteral("textBrowser"));
  QVERIFY(browser != nullptr);
  const QString text = browser->toPlainText();
  QVERIFY2(!text.contains(QStringLiteral("4821")), qPrintable(text));
  QVERIFY2(!text.contains(QStringLiteral("write-it-down")), qPrintable(text));
  QVERIFY2(text.contains(QStringLiteral("alice")),
           "an ordinary line stays in the text");
  for (const QString &name :
       {QStringLiteral("PIN"), QStringLiteral("Recovery key")}) {
    const auto *row = m_window->findChild<QLineEdit *>(name);
    QVERIFY2(row != nullptr && row->echoMode() == QLineEdit::Password,
             qPrintable(name + " must be a hidden row"));
  }
}

/**
 * @brief The marks reach the panel: a field marked secret in the template in
 *        the settings or in the store's .templates is hidden like the
 *        password, with the name list switched off; the marker line is no
 *        field of the template; an unmarked field shows.
 */
void tst_mainwindow::templateMarkedSecretsAreHidden() {
  const AppSettings before = QtPassSettings::load();
  const QString templates =
      QDir(m_storeDir.path()).filePath(QStringLiteral(".templates"));
  const auto restore = qScopeGuard([&before, &templates] {
    QtPassSettings::save(before);
    QFile::remove(templates);
  });
  {
    QFile f(templates);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("[bank]\nlogin\ntan\n# secret: tan\n");
  }
  AppSettings s = before;
  s.hidePassword = true;
  s.hideSecretFields = false;
  s.hideAllFields = false;
  s.hideContent = false;
  s.displayAsIs = false;
  s.useTemplate = true;
  s.templateAllFields = true;
  s.passTemplate = QStringLiteral("login\n# secret: pin");
  QtPassSettings::save(s);

  m_window->passShowHandler(
      QStringLiteral("hunter2\nlogin: ajansen\npin: 1234\ntan: 987654\n"));
  const auto hidden = [this](const QString &name) {
    const auto *edit = m_window->findChild<QLineEdit *>(name);
    return edit != nullptr && edit->echoMode() == QLineEdit::Password;
  };
  QVERIFY(hidden(QStringLiteral("Password")));
  QVERIFY2(hidden(QStringLiteral("pin")), "marked in the settings");
  QVERIFY2(hidden(QStringLiteral("tan")), "marked in .templates");
  QVERIFY(!hidden(QStringLiteral("login")));
  QVERIFY2(m_window->findChild<QLabel *>() != nullptr, "the panel has rows");
  for (const QLabel *label : m_window->findChildren<QLabel *>()) {
    QVERIFY2(!label->text().contains(QLatin1Char('#')),
             "the marker line is no field");
  }

  // Not a field of the template (nor in its case): a marked line is still
  // taken out of the text below the fields, into a hidden row.
  s.templateAllFields = false;
  QtPassSettings::save(s);
  m_window->passShowHandler(
      QStringLiteral("hunter2\nlogin: ajansen\nPIN: 1234\ntan: 987654\n"));
  auto *browser =
      m_window->findChild<QTextBrowser *>(QStringLiteral("textBrowser"));
  QVERIFY(browser != nullptr);
  QVERIFY2(!browser->toPlainText().contains(QStringLiteral("1234")),
           "a marked line in another case stays out of the notes");
  QVERIFY2(!browser->toPlainText().contains(QStringLiteral("987654")),
           "a line marked in .templates stays out of the notes");
  QVERIFY(hidden(QStringLiteral("PIN")));
  QVERIFY(hidden(QStringLiteral("tan")));
}

void tst_mainwindow::otpRequestAnswersOnlyItsOwnEntry() {
  AppSettings s = QtPassSettings::load();
  s.useSelection = false;
  s.useAutoclear = false;
  s.useOtp = true;
  s.clipBoardType = Enums::CLIPBOARD_ON_DEMAND;
  QtPassSettings::save(s);
  QClipboard *clip = QApplication::clipboard();
  clip->setText(QStringLiteral("sentinel"));

  QVERIFY(armOtpRequest(m_window.data(), m_storeDir.path(),
                        QStringLiteral("otp-me")));
  m_window->otpFromFileToClipboard(kOtpEntry, QStringLiteral("someone-else"));
  QCOMPARE(clip->text(), QStringLiteral("sentinel"));

  m_window->otpFromFileToClipboard(kOtpEntry, QStringLiteral("otp-me"));
  QVERIFY2(looksLikeOtpCode(clip->text()),
           qPrintable("expected a six-digit code, got: " + clip->text()));

  clip->setText(QStringLiteral("sentinel"));
  m_window->otpFromFileToClipboard(kOtpEntry, QStringLiteral("otp-me"));
  QVERIFY2(clip->text() == QStringLiteral("sentinel"),
           "a consumed request must not answer twice");
}

/**
 * @brief In "always copy" mode a decrypt normally puts the password on the
 *        clipboard; the decrypt that answers an OTP request must not — the
 *        user asked for a code, and two clipboard writes in one turn can
 *        leave the Windows clipboard empty.
 */
void tst_mainwindow::otpRequestKeepsThePasswordOffTheClipboard() {
  AppSettings s = QtPassSettings::load();
  s.useSelection = false;
  s.useAutoclear = false;
  s.useOtp = true;
  s.clipBoardType = Enums::CLIPBOARD_ALWAYS;
  QtPassSettings::save(s);
  QClipboard *clip = QApplication::clipboard();
  clip->setText(QStringLiteral("sentinel"));

  QVERIFY(armOtpRequest(m_window.data(), m_storeDir.path(),
                        QStringLiteral("otp-always")));
  // passShowHandler runs first for the same finishedShow ...
  m_window->passShowHandler(kOtpEntry, QStringLiteral("otp-always"));
  QVERIFY2(clip->text() == QStringLiteral("sentinel"),
           "the password must not be copied for an OTP request");
  // ... then the OTP handler copies the code.
  m_window->otpFromFileToClipboard(kOtpEntry, QStringLiteral("otp-always"));
  QVERIFY(looksLikeOtpCode(clip->text()));
}

/**
 * @brief When the pane already shows a live code for the selected entry,
 *        Ctrl+G copies it without another decrypt (and without touching
 *        the pending-request state).
 */
void tst_mainwindow::otpFastPathCopiesTheVisibleCodeWithoutDecrypting() {
  AppSettings s = QtPassSettings::load();
  s.useSelection = false;
  s.useAutoclear = false;
  s.useOtp = true;
  s.hideContent = false;
  s.displayAsIs = false;
  s.clipBoardType = Enums::CLIPBOARD_ON_DEMAND;
  QtPassSettings::save(s);
  QClipboard *clip = QApplication::clipboard();
  clip->setText(QStringLiteral("sentinel"));

  QVERIFY(
      selectEntry(m_window.data(), m_storeDir.path(), QStringLiteral("shown")));
  // Simulate the tree click's decrypt landing: the pane renders the OTP row.
  // The click's own decrypt answers at the end, never after the window is
  // gone; nothing before that runs the event loop, so it cannot land early.
  ShowAnswers answers;
  QMetaObject::invokeMethod(
      m_window.data(), "on_treeView_clicked", Qt::DirectConnection,
      Q_ARG(QModelIndex,
            m_window->findChild<QTreeView *>(QStringLiteral("treeView"))
                ->currentIndex()));
  m_window->passShowHandler(kOtpEntry, QStringLiteral("shown"));

  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onOtp",
                                    Qt::DirectConnection));
  QVERIFY2(
      looksLikeOtpCode(clip->text()),
      qPrintable("fast path must copy the visible code, got: " + clip->text()));
  // No request is pending afterwards: a stray decrypt answer does nothing.
  clip->setText(QStringLiteral("sentinel"));
  m_window->otpFromFileToClipboard(kOtpEntry, QStringLiteral("shown"));
  QCOMPARE(clip->text(), QStringLiteral("sentinel"));
  QVERIFY2(answers.waitFor(1), "the click's own decrypt must come back");
}

/**
 * @brief Clicking a planted link entry starts no decrypt; the refusal must
 *        still behave like a failed operation: the previous entry's fields,
 *        text and OTP code leave the panel, the interface is enabled again
 *        at once, and onOtp() finds no code to copy for the refused name.
 */
void tst_mainwindow::
    refusedShowClearsThePreviousEntryAndReleasesTheInterface() {
#ifdef Q_OS_WIN
  QSKIP("uses a symlink");
#else
  AppSettings s = QtPassSettings::load();
  s.useSelection = false;
  s.useAutoclear = false;
  s.useOtp = true;
  s.hideContent = false;
  s.displayAsIs = false;
  s.clipBoardType = Enums::CLIPBOARD_ON_DEMAND;
  QtPassSettings::save(s);
  QClipboard *clip = QApplication::clipboard();
  clip->setText(QStringLiteral("sentinel"));

  // A real entry on screen, with an OTP code and a leftover line. Clicked
  // first, and its own decrypt (of a file that is not encrypted) drained:
  // its start, which empties the panel, and its failure are delivered
  // before the leftover goes up, so only the refusal below can take that
  // off again. The failure forgot the entry, so the stand-in for its
  // content is an untagged show.
  QVERIFY(
      selectEntry(m_window.data(), m_storeDir.path(), QStringLiteral("shown")));
  ShowAnswers answers;
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_treeView_clicked", Qt::DirectConnection,
      Q_ARG(QModelIndex, treeView()->currentIndex())));
  QVERIFY2(answers.waitFor(1), "the click's own decrypt must come back");
  m_window->passShowHandler(kOtpEntry + QStringLiteral("leftover line\n"));
  auto *browser =
      m_window->findChild<QTextBrowser *>(QStringLiteral("textBrowser"));
  QVERIFY(browser != nullptr);
  QVERIFY(browser->toPlainText().contains(QStringLiteral("leftover line")));

  // Then a planted link, clicked. The refusal's message box is dismissed
  // from a timer so the click can return.
  QTemporaryDir outside;
  QVERIFY(outside.isValid());
  {
    QFile f(outside.filePath(QStringLiteral("secret.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  const QString bank =
      QDir(m_storeDir.path()).filePath(QStringLiteral("Bank.gpg"));
  QVERIFY(QFile::link(outside.filePath(QStringLiteral("secret.gpg")), bank));
  const auto cleanup = qScopeGuard([&bank] { QFile::remove(bank); });
  auto *tree = m_window->findChild<QTreeView *>(QStringLiteral("treeView"));
  QTRY_VERIFY_WITH_TIMEOUT(sourceIndexFor(tree, bank).isValid(), 10000);
  tree->setCurrentIndex(shownIndexFor(tree, bank));
  int boxes = 0;
  QTimer poker;
  poker.setInterval(20);
  QObject::connect(&poker, &QTimer::timeout, [&boxes]() {
    if (auto *box =
            qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
      ++boxes;
      box->accept();
    }
  });
  poker.start();
  QMetaObject::invokeMethod(m_window.data(), "on_treeView_clicked",
                            Qt::DirectConnection,
                            Q_ARG(QModelIndex, tree->currentIndex()));
  QTRY_VERIFY_WITH_TIMEOUT(boxes == 1, 5000);
  poker.stop();

  QCOMPARE(
      m_window->findChild<QLabel *>(QStringLiteral("passwordName"))->text(),
      QStringLiteral("Bank"));
  QVERIFY2(!browser->toPlainText().contains(QStringLiteral("leftover line")),
           qPrintable(browser->toPlainText()));
  QVERIFY2(browser->toPlainText().contains(QStringLiteral("link")),
           "the reason is what the browser shows");
  QTRY_VERIFY_WITH_TIMEOUT(tree->isEnabled(), 3000);
  // No code on the panel and nothing pending: onOtp() decrypts, which is
  // refused again, and copies nothing.
  // QFileSystemModel re-resolves a fresh symlink node when the directory
  // changes under it, which can retire the index: select the row again, as a
  // user with the row highlighted has it.
  QTRY_VERIFY_WITH_TIMEOUT(sourceIndexFor(tree, bank).isValid(), 10000);
  tree->setCurrentIndex(shownIndexFor(tree, bank));
  poker.start();
  // Only critical() is counted: the window's start-up gpg calls (key listing
  // with the real gpg) can finish, and fail, inside these nested loops on a
  // slow runner, and they report through processErrorExit.
  QSignalSpy critSpy(QtPassSettings::getPass(), &Pass::critical);
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onOtp",
                                    Qt::DirectConnection));
  QCOMPARE(critSpy.count(), 1);
  QTRY_VERIFY_WITH_TIMEOUT(boxes == 2, 5000);
  poker.stop();
  QCOMPARE(clip->text(), QStringLiteral("sentinel"));
  QTRY_VERIFY_WITH_TIMEOUT(tree->isEnabled(), 3000);
#endif
}

/**
 * @brief A failed decrypt never emits finishedShow; cancelOtpRequest() (on
 *        processErrorExit and deselect) must forget both the OTP and the
 *        Ctrl+C request, or a later decrypt of that entry would answer them.
 */
void tst_mainwindow::cancelOtpRequestForgetsBothPendingRequests() {
  AppSettings s = QtPassSettings::load();
  s.useSelection = false;
  s.useAutoclear = false;
  s.useOtp = true;
  s.clipBoardType = Enums::CLIPBOARD_ON_DEMAND;
  QtPassSettings::save(s);
  QClipboard *clip = QApplication::clipboard();
  clip->setText(QStringLiteral("sentinel"));

  // Both requests pending at once, one cancel.
  QVERIFY(armCopyRequest(m_window.data(), m_storeDir.path(),
                         QStringLiteral("copy-cancel")));
  QVERIFY(armOtpRequest(m_window.data(), m_storeDir.path(),
                        QStringLiteral("otp-cancel")));
  m_window->cancelOtpRequest();

  m_window->passwordFromFileToClipboard(QStringLiteral("late"),
                                        QStringLiteral("copy-cancel"));
  QCOMPARE(clip->text(), QStringLiteral("sentinel"));
  m_window->otpFromFileToClipboard(kOtpEntry, QStringLiteral("otp-cancel"));
  QCOMPARE(clip->text(), QStringLiteral("sentinel"));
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

  QVERIFY(armCopyRequest(m_window.data(), m_storeDir.path(),
                         QStringLiteral("copyme")));
  m_window->passwordFromFileToClipboard(QStringLiteral("hunter2\nlogin: alice"),
                                        QStringLiteral("copyme"));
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
  const QString entry = QStringLiteral("hunter2\r\nlogin: alice\r\n");
  QClipboard *clip = QApplication::clipboard();

  clip->setText(QStringLiteral("sentinel"));
  QVERIFY(armCopyRequest(m_window.data(), m_storeDir.path(),
                         QStringLiteral("crlf")));
  m_window->passwordFromFileToClipboard(entry, QStringLiteral("crlf"));
  QCOMPARE(clip->text(), QStringLiteral("hunter2"));

  clip->setText(QStringLiteral("sentinel"));
  m_window->passShowHandler(entry);
  QCOMPARE(clip->text(), QStringLiteral("hunter2"));

  // Only the line end goes: a "\r" before it is part of the password, and
  // every copy path hands it over alike.
  const QString extra = QStringLiteral("hunter2\r\r\nlogin: alice\r\n");
  clip->setText(QStringLiteral("sentinel"));
  QVERIFY(armCopyRequest(m_window.data(), m_storeDir.path(),
                         QStringLiteral("crlf")));
  m_window->passwordFromFileToClipboard(extra, QStringLiteral("crlf"));
  QCOMPARE(clip->text(), QStringLiteral("hunter2\r"));
  clip->setText(QStringLiteral("sentinel"));
  m_window->passShowHandler(extra);
  QCOMPARE(clip->text(), QStringLiteral("hunter2\r"));
}

/**
 * @brief finishedShow names its file, so a decrypt of another entry — a tree
 *        click that finished first — must not be copied, and the request
 *        stays armed for its own answer.
 */
void tst_mainwindow::copyRequestAnswersOnlyItsOwnEntry() {
  AppSettings s = QtPassSettings::load();
  s.useSelection = false;
  s.useAutoclear = false;
  QtPassSettings::save(s);
  QClipboard *clip = QApplication::clipboard();
  clip->setText(QStringLiteral("sentinel"));

  QVERIFY(armCopyRequest(m_window.data(), m_storeDir.path(),
                         QStringLiteral("wanted")));
  m_window->passwordFromFileToClipboard(QStringLiteral("other-secret"),
                                        QStringLiteral("someone-else"));
  QCOMPARE(clip->text(), QStringLiteral("sentinel"));
  m_window->passwordFromFileToClipboard(QStringLiteral("the-one"),
                                        QStringLiteral("wanted"));
  QCOMPARE(clip->text(), QStringLiteral("the-one"));
  // Consumed: the same content arriving again is not copied twice.
  clip->setText(QStringLiteral("sentinel"));
  m_window->passwordFromFileToClipboard(QStringLiteral("the-one"),
                                        QStringLiteral("wanted"));
  QCOMPARE(clip->text(), QStringLiteral("sentinel"));
}

namespace {
/**
 * Arm a one-second autoclear on the window's ClipboardManager and return it.
 * The interval is read from settings when setAutoclearTimer() runs, so save
 * first.
 */
auto armAutoclear(MainWindow *window) -> ClipboardManager * {
  AppSettings s = QtPassSettings::load();
  s.useSelection = false;
  s.useAutoclear = true;
  s.autoclearSeconds = 1;
  QtPassSettings::save(s);
  auto *clipboard = window->findChild<ClipboardManager *>();
  if (clipboard != nullptr) {
    clipboard->setAutoclearTimer();
  }
  return clipboard;
}
} // namespace

/**
 * @brief Regression for #1607: showing another entry while a copied
 *        password is waiting for autoclear used to overwrite the tracker, so
 *        the timer no longer recognised the clipboard and left the password
 *        there indefinitely.
 */
void tst_mainwindow::clipboardAutoclearSurvivesShowingAnotherEntry() {
  ClipboardManager *clipboard = armAutoclear(m_window.data());
  QVERIFY2(clipboard != nullptr, "MainWindow must own a ClipboardManager");
  {
    AppSettings s = QtPassSettings::load();
    s.clipBoardType = Enums::CLIPBOARD_ON_DEMAND;
    QtPassSettings::save(s);
  }
  QClipboard *clip = QApplication::clipboard();

  clipboard->copyText(QStringLiteral("hunter2"));
  m_window->passShowHandler(QStringLiteral("otherpass\nlogin: bob"));
  QCOMPARE(clip->text(), QStringLiteral("hunter2"));
  // Gone when autoclear runs: cleared, or what was there before put back.
  QTRY_VERIFY_WITH_TIMEOUT(clip->text() != QStringLiteral("hunter2"), 3000);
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
  QVERIFY(armCopyRequest(m_window.data(), m_storeDir.path(),
                         QStringLiteral("otpentry")));
  m_window->passwordFromFileToClipboard(otpUri, QStringLiteral("otpentry"));

  QCOMPARE(clip->text(), QStringLiteral("sentinel"));
  QVERIFY2(!clip->text().contains(QStringLiteral("JBSWY3DPEHPK3PXP")),
           "otpauth secret must never reach the clipboard");

  // An OTP field written as the first line holds the seed just the same.
  for (const QString &entry :
       {QStringLiteral("TOTP: JBSWY3DPEHPK3PXP\nlogin: alice"),
        QStringLiteral("OTP: ") + otpUri}) {
    QVERIFY(armCopyRequest(m_window.data(), m_storeDir.path(),
                           QStringLiteral("otpentry")));
    m_window->passwordFromFileToClipboard(entry, QStringLiteral("otpentry"));
    QVERIFY2(clip->text() == QStringLiteral("sentinel"), qPrintable(entry));
  }
  // A password that only starts like one is copied as the password.
  QVERIFY(armCopyRequest(m_window.data(), m_storeDir.path(),
                         QStringLiteral("otpentry")));
  m_window->passwordFromFileToClipboard(
      QStringLiteral("totp:Secr3t!\nlogin: alice"), QStringLiteral("otpentry"));
  QCOMPARE(clip->text(), QStringLiteral("totp:Secr3t!"));
}

/**
 * @brief Clearing the panel (what the autoclear runs) also closes the QR code
 *        popup showing the password: it is a window of its own, and stayed
 *        on screen.
 */
void tst_mainwindow::clearingThePanelClosesTheQRCode() {
#ifdef Q_OS_WIN
  QSKIP("the stand-in qrencode is a shell script");
#else
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString png = QDir(dir.path()).filePath(QStringLiteral("qr.png"));
  QImage qr(21, 21, QImage::Format_RGB32);
  qr.fill(Qt::black);
  QVERIFY(qr.save(png, "PNG"));
  const QString exe = QDir(dir.path()).filePath(QStringLiteral("qrencode"));
  {
    QFile f(exe);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("#!/bin/sh\ncat >/dev/null\ncat \"" + png.toUtf8() + "\"\n");
  }
  QVERIFY(QFile::setPermissions(exe, QFile::ReadOwner | QFile::WriteOwner |
                                         QFile::ExeOwner));
  const AppSettings before = QtPassSettings::load();
  const auto restore = qScopeGuard([&before] { QtPassSettings::save(before); });
  AppSettings s = before;
  s.qrencodeExecutable = exe;
  QtPassSettings::save(s);

  bool shown = false;
  bool byGuard = false;
  QTimer poker;
  poker.setInterval(20);
  connect(&poker, &QTimer::timeout, [&]() {
    for (QWidget *w : QApplication::topLevelWidgets()) {
      auto *dialog = qobject_cast<QDialog *>(w);
      if (dialog != nullptr && dialog->windowType() == Qt::Popup &&
          dialog->isVisible()) {
        shown = true;
        poker.stop();
        QVERIFY(QMetaObject::invokeMethod(m_window.data(), "clearPanel",
                                          Qt::DirectConnection,
                                          Q_ARG(bool, false)));
        return;
      }
    }
  });
  poker.start();
  QTimer::singleShot(10000, &poker, [&]() {
    for (QWidget *w : QApplication::topLevelWidgets()) {
      if (auto *dialog = qobject_cast<QDialog *>(w);
          dialog != nullptr && dialog->isVisible()) {
        byGuard = true;
        dialog->close();
      }
    }
  });
  m_window->findChild<QtPass *>()->showTextAsQRCode(QStringLiteral("hunter2"));
  poker.stop();
  QVERIFY2(shown, "the popup must have been shown");
  QVERIFY2(!byGuard, "clearing the panel must have closed the popup");
#endif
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
  const QPalette original = QApplication::palette();
  auto restore =
      qScopeGuard([&original] { QApplication::setPalette(original); });

  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));

  QPalette dark = original;
  dark.setColor(QPalette::Base, QColor(0x10, 0x10, 0x10));
  QApplication::setPalette(dark);
  QCoreApplication::processEvents();
  // Styles may tint Base slightly (Fusion has rendered #101010 as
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
  const auto restore =
      qScopeGuard([&original] { QApplication::setPalette(original); });
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));

  auto *panel = m_window->findChild<PasswordDisplayPanel *>();
  QVERIFY2(panel != nullptr, "MainWindow must own a PasswordDisplayPanel");
  panel->displayFields(QStringLiteral("secret"),
                       NamedValues{{"url", "https://example.org"}},
                       QtPassSettings::load());
  // The field frames: those carrying the panel's border stylesheet.
  const auto fieldFrames = [this] {
    QList<QFrame *> frames;
    for (QFrame *candidate : m_window->findChildren<QFrame *>()) {
      if (candidate->styleSheet().contains(QStringLiteral("border-radius"))) {
        frames << candidate;
      }
    }
    return frames;
  };
  const QList<QFrame *> before = fieldFrames();
  QVERIFY2(before.size() >= 2, "a password and a url frame");
  // QPointer: the panel deletes its frames when it is cleared.
  QList<QPointer<QFrame>> frames;
  for (QFrame *candidate : before) {
    frames << candidate;
  }
  // Every frame on screen before the change is still there (restyled, not
  // replaced or dropped) and carries @p mid; otherwise the reason.
  const auto problem = [&frames](const QColor &mid) -> QString {
    QStringList wrong;
    for (qsizetype i = 0; i < frames.size(); ++i) {
      if (frames.at(i).isNull()) {
        wrong << QStringLiteral("frame %1 deleted").arg(i);
      } else if (!frames.at(i)->styleSheet().contains(mid.name())) {
        wrong << QStringLiteral("frame %1: \"%2\"")
                     .arg(i)
                     .arg(frames.at(i)->styleSheet());
      }
    }
    return wrong.isEmpty()
               ? QString()
               : QStringLiteral("not every field frame took %1: %2")
                     .arg(mid.name(), wrong.join(QStringLiteral("; ")));
  };

  // A desktop theme switch: the application palette. Qt applies it to the
  // child widgets at once but posts the top-level window's
  // ApplicationPaletteChange; delivering just those posted events, rather
  // than spinning the event loop, gets the window its PaletteChange with
  // nothing else run meanwhile. Waiting on the event loop left time for
  // something to clear the panel, and the test failed on Windows CI now and
  // then (#1866, #1869, #2119) with the frame gone.
  QPalette changed = original;
  const QColor appMid(0x12, 0x34, 0x56);
  changed.setColor(QPalette::Mid, appMid);
  QApplication::setPalette(changed);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::ApplicationPaletteChange);
  QString why = problem(appMid);
  QVERIFY2(why.isEmpty(), qPrintable(why));

  // A palette set on the window itself, delivered before setPalette()
  // returns.
  QPalette own = m_window->palette();
  const QColor windowMid(0x65, 0x43, 0x21);
  own.setColor(QPalette::Mid, windowMid);
  m_window->setPalette(own);
  why = problem(windowMid);
  QVERIFY2(why.isEmpty(), qPrintable(why));
}

/**
 * @brief The menu bar and the toolbar, the two bars Breeze paints as its
 * "tools area", each as a test row.
 */
void tst_mainwindow::toolsAreaBars() {
  QTest::addColumn<QString>("bar");
  QTest::newRow("toolBar") << QStringLiteral("toolBar");
  QTest::newRow("menuBar") << QStringLiteral("menuBar");
}

auto tst_mainwindow::toolsAreaBar(const QString &name) -> QWidget * {
  if (name == QLatin1String("menuBar")) {
    return m_window->menuBar();
  }
  return m_window->findChild<QToolBar *>(name);
}

/**
 * @brief A bar palette left over from the previous theme is dropped.
 *
 * KDE's Breeze style stamps a "header" palette on the menu bar and top
 * toolbars and, after a runtime light/dark switch, re-applies it from a
 * cached kdeglobals — i.e. with the old theme's colours (#1669 for the
 * toolbar, #1868 for the menu bar). Simulate that: switch the application
 * palette and let that settle, then mark the bar the way Breeze does, give
 * it a dark palette while the application is light, and check that
 * MainWindow resets it on the bar's own PaletteChange. The menu bar is
 * hidden by default and must be reset all the same, so that showing it
 * later shows the right theme.
 */
void tst_mainwindow::toolsAreaBarDropsStaleStylePaletteAfterThemeSwitch_data() {
  toolsAreaBars();
}

void tst_mainwindow::toolsAreaBarDropsStaleStylePaletteAfterThemeSwitch() {
  QFETCH(QString, bar);
  QWidget *widget = toolsAreaBar(bar);
  QVERIFY2(widget != nullptr, "MainWindow must have the bar");
#ifndef Q_OS_MACOS
  QCOMPARE(widget->isHidden(), bar == QLatin1String("menuBar"));
#endif
  const QPalette original = QApplication::palette();
  auto restore =
      qScopeGuard([&original] { QApplication::setPalette(original); });

  QPalette light = original;
  light.setColor(QPalette::Window, QColor(0xef, 0xf0, 0xf1));
  QApplication::setPalette(light);
  // Let the switch reach the window and its bars before the stale stamp:
  // what follows must be caught by the bar's own PaletteChange, not by the
  // toolbar's from the switch itself.
  QTest::qWait(50);

  QPalette staleDark = light;
  staleDark.setColor(QPalette::Window, QColor(0x29, 0x2c, 0x30));
  widget->setProperty("breeze_has_toolsarea_palette", true);
  widget->setPalette(staleDark);
  QVERIFY2(widget->testAttribute(Qt::WA_SetPalette),
           "the stale stamp must have taken before the reset is judged");

  QTRY_VERIFY2(!widget->testAttribute(Qt::WA_SetPalette),
               "stale dark bar palette must be dropped on a light app");
  QCOMPARE(widget->palette().color(QPalette::Window),
           light.color(QPalette::Window));
  QVERIFY2(widget->autoFillBackground(),
           "bar must paint its own background over the style's stale "
           "tools-area fill");
  QVERIFY2(widget->backgroundRole() == QPalette::Window,
           "that background is the window colour, not the bar's default "
           "Button role");
}

/**
 * @brief A header tint in the same theme as the application is left alone.
 */
void tst_mainwindow::toolsAreaBarKeepsHeaderTintInSameTheme_data() {
  toolsAreaBars();
}

void tst_mainwindow::toolsAreaBarKeepsHeaderTintInSameTheme() {
  QFETCH(QString, bar);
  QWidget *widget = toolsAreaBar(bar);
  QVERIFY2(widget != nullptr, "MainWindow must have the bar");
  const QPalette original = QApplication::palette();
  auto restore =
      qScopeGuard([&original] { QApplication::setPalette(original); });

  QPalette light = original;
  light.setColor(QPalette::Window, QColor(0xef, 0xf0, 0xf1));
  QApplication::setPalette(light);
  QTest::qWait(50);

  QPalette headerTint = light;
  headerTint.setColor(QPalette::Window, QColor(0xe3, 0xe5, 0xe7));
  widget->setPalette(headerTint);

  QTest::qWait(50); // let the deferred check run
  QVERIFY2(widget->testAttribute(Qt::WA_SetPalette),
           "a same-theme header tint must be kept");
  QCOMPARE(widget->palette().color(QPalette::Window), QColor(0xe3, 0xe5, 0xe7));
}

/**
 * @brief The other order: the old theme's header is stamped on the bars
 *        and checked before the window hears of the switch, and the switch
 *        brings the bars no PaletteChange of its own. Plasma 6 delivers it
 *        this way; the switch itself must look at the bars again, or they
 *        keep the old theme.
 */
void tst_mainwindow::toolsAreaBarDropsAStampThatPrecedesTheSwitch_data() {
  toolsAreaBars();
}

void tst_mainwindow::toolsAreaBarDropsAStampThatPrecedesTheSwitch() {
  QFETCH(QString, bar);
  const QPalette original = QApplication::palette();
  auto restore =
      qScopeGuard([&original] { QApplication::setPalette(original); });

  // A window that already has the dark palette, as under Plasma by the
  // time the switch reaches it: the switch changes nothing for it, so no
  // PaletteChange reaches its bars afterwards.
  QPalette dark = original;
  dark.setColor(QPalette::Window, QColor(0x20, 0x23, 0x26));
  QApplication::setPalette(dark);
  QTest::qWait(50);
  m_window.reset(new MainWindow);
  QWidget *widget = toolsAreaBar(bar);
  QVERIFY2(widget != nullptr, "MainWindow must have the bar");

  QPalette lightHeader = dark;
  lightHeader.setColor(QPalette::Window, QColor(0xde, 0xe0, 0xe2));
  widget->setProperty("breeze_has_toolsarea_palette", true);
  widget->setPalette(lightHeader);
  QTest::qWait(50); // the bar's own check: no switch seen yet, kept
  QVERIFY(widget->testAttribute(Qt::WA_SetPalette));

  QEvent switched(QEvent::ApplicationPaletteChange);
  QCoreApplication::sendEvent(m_window.data(), &switched);

  QTRY_VERIFY2(!widget->testAttribute(Qt::WA_SetPalette),
               "the light header stamped before the switch to dark must go");
  QCOMPARE(widget->palette().color(QPalette::Window),
           dark.color(QPalette::Window));
}

/**
 * @brief Before any application palette change, a header palette is the
 *        theme's own however far it sits from the window colour: a scheme
 *        with a dark header on a light body is stamped at startup by the
 *        same Breeze code, and QtPass must not undo the scheme.
 */
void tst_mainwindow::toolsAreaBarKeepsAnyHeaderBeforeAThemeSwitch_data() {
  toolsAreaBars();
}

void tst_mainwindow::toolsAreaBarKeepsAnyHeaderBeforeAThemeSwitch() {
  QFETCH(QString, bar);
  QWidget *widget = toolsAreaBar(bar);
  QVERIFY2(widget != nullptr, "MainWindow must have the bar");
  QVERIFY2(!widget->testAttribute(Qt::WA_SetPalette),
           "a fresh window has no bar palette of its own");

  QPalette darkHeader = QApplication::palette();
  darkHeader.setColor(QPalette::Window, QColor(0x31, 0x36, 0x3b));
  widget->setProperty("breeze_has_toolsarea_palette", true);
  widget->setPalette(darkHeader);

  QTest::qWait(50); // let the deferred check run
  QVERIFY2(widget->testAttribute(Qt::WA_SetPalette),
           "no theme switch happened, so the header is the scheme's");
  QCOMPARE(widget->palette().color(QPalette::Window), QColor(0x31, 0x36, 0x3b));
  QVERIFY2(!widget->autoFillBackground(),
           "a kept header is painted by the style, not by the bar itself");
}

/**
 * @brief setWindowFlags() on a top-level widget destroys and recreates the
 *        native window. That used to happen on every Settings OK because the
 *        "always on top: off" branch reset the flags unconditionally; the
 *        rebuild is what left ui->lineEdit dangling. Re-applying an unchanged
 *        setting must keep the same native window; changing it must toggle
 *        exactly the one hint.
 */
/**
 * @brief A saved geometry is what the window comes back with. Before, the
 *        stored pos/size were applied on top of restoreGeometry() and main()
 *        re-centred the window unconditionally, so the saved position was
 *        always discarded.
 */
void tst_mainwindow::restoreWindowAppliesSavedGeometry() {
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  // The window's minimum size depends on the platform fonts (463 wide on
  // the Linux runner, 613 on FreeBSD), so ask for sizes well above it and
  // record what the widget actually took rather than assuming. Keep the
  // frame inside the offscreen screen (800x600): restoreGeometry() clamps to
  // the available screen, which is a feature, not what is tested.
  const QRect avail = QGuiApplication::primaryScreen()->availableGeometry();
  const QSize big(avail.width() * 85 / 100, avail.height() * 80 / 100);
  const QSize small(avail.width() * 75 / 100, avail.height() * 70 / 100);
  if (small.width() <= m_window->minimumSizeHint().width() + 20) {
    QSKIP("screen too small to resize the main window twice");
  }
  m_window->move(avail.left() + 37, avail.top() + 41);
  m_window->resize(big);
  QTRY_VERIFY(m_window->size().width() > small.width());
  const QSize savedSize = m_window->size();
  const QPoint savedPos = m_window->pos();
  QtPassSettings::setGeometry(m_window->saveGeometry());

  m_window->move(avail.left() + 10, avail.top() + 10);
  m_window->resize(small);
  QTRY_VERIFY(m_window->size() != savedSize);

  m_window->restoreWindow();
  QTRY_COMPARE(m_window->size(), savedSize);
  QTRY_COMPARE(m_window->pos(), savedPos);
}

namespace {
auto menuActionNames(QMenuBar *bar, const QString &menuName) -> QStringList {
  QStringList names;
  for (QAction *top : bar->actions()) {
    QMenu *menu = top->menu();
    if (menu == nullptr || menu->objectName() != menuName) {
      continue;
    }
    for (QAction *action : menu->actions()) {
      if (!action->isSeparator()) {
        names << action->objectName();
      }
    }
  }
  return names;
}
} // namespace

/**
 * @brief Settings > Show process output shows and hides the console dock,
 *        remembers the choice, and follows a change made elsewhere.
 */
void tst_mainwindow::processOutputIsToggledFromTheSettingsMenu() {
  auto *toggle =
      m_window->findChild<QAction *>(QStringLiteral("actionShowProcessOutput"));
  QVERIFY(toggle != nullptr);
  QVERIFY(toggle->isCheckable());
  auto *dock = m_window->findChild<ProcessOutputPanel *>();
  QVERIFY(dock != nullptr);
  const bool initial = toggle->isChecked();
  QCOMPARE(dock->isVisibleTo(m_window.get()), initial);

  toggle->trigger();
  QCOMPARE(dock->isVisibleTo(m_window.get()), !initial);
  QCOMPARE(QtPassSettings::load().showProcessOutput, !initial);
  toggle->trigger();
  QCOMPARE(dock->isVisibleTo(m_window.get()), initial);
  QCOMPARE(QtPassSettings::load().showProcessOutput, initial);
}

/**
 * @brief Settings > Show menu bar (Ctrl+M) hides the bar for those who liked
 *        the bare window, remembers the choice, and still answers Ctrl+M
 *        while the bar - and with it the menu the action sits in - is gone.
 */
void tst_mainwindow::menuBarCanBeHiddenAndComesBackWithCtrlM() {
#ifdef Q_OS_MACOS
  QSKIP("the menu bar is the system's on macOS");
#else
  auto *toggle =
      m_window->findChild<QAction *>(QStringLiteral("actionShowMenuBar"));
  QVERIFY(toggle != nullptr);
  QVERIFY(toggle->isCheckable());
  QVERIFY2(!toggle->isChecked() &&
               !m_window->menuBar()->isVisibleTo(m_window.get()),
           "the window starts bare; the menu bar is opt-in");
  QCOMPARE(toggle->shortcut(), QKeySequence(QStringLiteral("Ctrl+M")));

  toggle->trigger();
  QVERIFY2(m_window->menuBar()->isVisibleTo(m_window.get()),
           "the bar shows on the first toggle");
  QVERIFY2(QtPassSettings::load().showMenuBar, "and the choice is saved");
  toggle->trigger();
  QVERIFY2(!m_window->menuBar()->isVisibleTo(m_window.get()),
           "and hides again");
  QVERIFY(!QtPassSettings::load().showMenuBar);

  // The action is on the window itself, so the shortcut survives its menu.
  QVERIFY(m_window->actions().contains(toggle));
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  m_window->activateWindow();
  QVERIFY(QTest::qWaitForWindowActive(m_window.data()));
  QTest::keyClick(m_window.get(), Qt::Key_M, Qt::ControlModifier);
  QVERIFY2(m_window->menuBar()->isVisibleTo(m_window.get()),
           "Ctrl+M brings the bar back");
  QVERIFY(QtPassSettings::load().showMenuBar);
#endif
}

namespace {
/** @brief A fresh, active main window with the menu bar hidden by choice. */
auto bareActiveWindow(QScopedPointer<MainWindow> &window) -> bool {
  AppSettings s = QtPassSettings::load();
  s.showMenuBar = false;
  QtPassSettings::save(s);
  window.reset(new MainWindow);
  window->show();
  if (!QTest::qWaitForWindowExposed(window.data())) {
    return false;
  }
  window->activateWindow();
  return QTest::qWaitForWindowActive(window.data()) &&
         !window->menuBar()->isVisible();
}
} // namespace

/**
 * @brief A lone Alt tap shows the hidden menu bar, a second one hides it, and
 *        the stored choice stays "hidden" throughout.
 */
void tst_mainwindow::altTapShowsTheHiddenMenuBarUntilTappedAgain() {
#ifdef Q_OS_MACOS
  QSKIP("the menu bar is the system's on macOS");
#else
  QVERIFY(bareActiveWindow(m_window));
  QMenuBar *bar = m_window->menuBar();

  QTest::keyPress(m_window.get(), Qt::Key_Alt);
  QVERIFY2(bar->isVisible(), "Alt shows the bar at once, for mnemonics");
  QTest::keyRelease(m_window.get(), Qt::Key_Alt);
  QTest::qWait(50);
  QVERIFY2(bar->isVisible(), "and a lone tap leaves it up");
  QVERIFY(!QtPassSettings::load().showMenuBar);

  QTest::keyClick(m_window.get(), Qt::Key_Alt);
  QTRY_VERIFY2(!bar->isVisible(), "the second tap hides it again");
  QVERIFY(!QtPassSettings::load().showMenuBar);
#endif
}

/**
 * @brief Escape ends a peek, and so does an Alt shortcut that was not a menu,
 *        such as Alt+Left in the tree.
 */
void tst_mainwindow::altPeekEndsOnEscapeAndAfterAShortcut() {
#ifdef Q_OS_MACOS
  QSKIP("the menu bar is the system's on macOS");
#else
  QVERIFY(bareActiveWindow(m_window));
  QMenuBar *bar = m_window->menuBar();

  QTest::keyClick(m_window.get(), Qt::Key_Alt);
  QVERIFY(bar->isVisible());
  QTest::keyClick(m_window.get(), Qt::Key_Escape);
  QTRY_VERIFY2(!bar->isVisible(), "Escape hides the peeking bar");

  QTest::keyPress(m_window.get(), Qt::Key_Alt);
  QVERIFY(bar->isVisible());
  QTest::keyClick(m_window.get(), Qt::Key_Left, Qt::AltModifier);
  QTest::keyRelease(m_window.get(), Qt::Key_Alt);
  QTRY_VERIFY2(!bar->isVisible(),
               "an Alt shortcut that opened no menu does not leave it up");
#endif
}

/**
 * @brief Alt+F opens the File menu although the bar was hidden, and the bar
 *        goes again once the menu closes.
 */
void tst_mainwindow::altMnemonicOpensAMenuWhileTheBarIsHidden() {
#ifdef Q_OS_MACOS
  QSKIP("the menu bar is the system's on macOS");
#else
  QVERIFY(bareActiveWindow(m_window));
  QMenuBar *bar = m_window->menuBar();
  auto *fileMenu = m_window->findChild<QMenu *>(QStringLiteral("menuFile"));
  QVERIFY(fileMenu != nullptr);

  QTest::keyPress(m_window.get(), Qt::Key_Alt);
  QTest::keyClick(m_window.get(), Qt::Key_F, Qt::AltModifier);
  QTRY_VERIFY2(fileMenu->isVisible(), "Alt+F opens File");
  QTest::keyRelease(fileMenu, Qt::Key_Alt);
  QVERIFY2(bar->isVisible(), "the bar stays while its menu is open");

  fileMenu->close();
  QTRY_VERIFY2(!bar->isVisible(), "and goes when the menu closes");
  QVERIFY(!QtPassSettings::load().showMenuBar);
#endif
}

/**
 * @brief With the bar shown by choice Alt taps change nothing: they must not
 *        hide what the user asked for.
 */
void tst_mainwindow::altLeavesAMenuBarShownByChoiceAlone() {
#ifdef Q_OS_MACOS
  QSKIP("the menu bar is the system's on macOS");
#else
  QVERIFY(bareActiveWindow(m_window));
  auto *toggle =
      m_window->findChild<QAction *>(QStringLiteral("actionShowMenuBar"));
  QVERIFY(toggle != nullptr);

  // Checking "Show menu bar" during a peek keeps the bar for good.
  QTest::keyClick(m_window.get(), Qt::Key_Alt);
  toggle->trigger();
  QVERIFY(QtPassSettings::load().showMenuBar);

  QTest::keyClick(m_window.get(), Qt::Key_Alt);
  QTest::keyClick(m_window.get(), Qt::Key_Alt);
  QTest::keyClick(m_window.get(), Qt::Key_Escape);
  QTest::qWait(50);
  QVERIFY2(m_window->menuBar()->isVisible(), "Alt and Escape leave it alone");
#endif
}

/**
 * @brief The search box matches its words literally, in order, with anything
 *        between them; a bracket used to be regex syntax that made the
 *        filter silently stop applying.
 */
void tst_mainwindow::searchMatchesWordsLiterallyAndInOrder() {
  QVERIFY(QDir(m_storeDir.path()).mkpath(QStringLiteral("work/acme")));
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("work/acme/vpn")));
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("notes [draft]")));
  auto *tree = m_window->findChild<QTreeView *>(QStringLiteral("treeView"));
  auto *search = m_window->findChild<QLineEdit *>(QStringLiteral("lineEdit"));
  QVERIFY(tree != nullptr && search != nullptr);
  // The checks that something is not shown only mean something on a tree
  // that is not between two models: wait for the reload the new entries
  // set off, and check at the end that no other came.
  QVERIFY(waitForQuietTree());
  const QAbstractItemModel *listed =
      qobject_cast<QSortFilterProxyModel *>(tree->model())->sourceModel();
  const QString vpn =
      QDir(m_storeDir.path()).filePath(QStringLiteral("work/acme/vpn.gpg"));
  const QString notes =
      QDir(m_storeDir.path()).filePath(QStringLiteral("notes [draft].gpg"));
  // Looked up afresh each time: a reload the new entries set off may swap
  // the tree's model in between, and then lists them again.
  const auto shown = [tree](const QString &path) {
    return shownIndexFor(tree, path).isValid();
  };
  const auto filter = [&](const QString &text) {
    search->setText(text);
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onTimeoutSearch",
                                      Qt::DirectConnection));
  };

  filter(QStringLiteral("work vpn"));
  QTRY_VERIFY2_WITH_TIMEOUT(
      shown(vpn), "words in order with anything between them match", 10000);
  QVERIFY(!shown(notes));

  filter(QStringLiteral("[draft"));
  QTRY_VERIFY2_WITH_TIMEOUT(
      shown(notes), "a bracket is a character to find, not regex syntax",
      10000);
  QVERIFY(!shown(vpn));

  filter(QStringLiteral("("));
  QVERIFY2(!shown(vpn) && !shown(notes),
           "an unmatched parenthesis filters everything out instead of "
           "leaving the previous filter in place");
  QVERIFY2(
      qobject_cast<QSortFilterProxyModel *>(tree->model())->sourceModel() ==
          listed,
      "no reload swapped the model while the filters were checked");
}

/**
 * @brief Push and Pull are for Git; without it they are not greyed out but
 *        gone, from the toolbar and the menu alike, and come back when Git
 *        is switched on again.
 */
void tst_mainwindow::gitButtonsOnlyExistWhenGitIsInUse() {
  auto *push = m_window->findChild<QAction *>(QStringLiteral("actionPush"));
  auto *pull = m_window->findChild<QAction *>(QStringLiteral("actionUpdate"));
  QVERIFY(push != nullptr && pull != nullptr);
  {
    AppSettings s = QtPassSettings::load();
    s.useGit = false;
    QtPassSettings::save(s);
  }
  m_window->setUiElementsEnabled(true);
  QVERIFY2(!push->isVisible() && !pull->isVisible(),
           "no Git, no push and pull buttons");
  {
    AppSettings s = QtPassSettings::load();
    s.useGit = true;
    s.gitExecutable = QStringLiteral("/usr/bin/git");
    QtPassSettings::save(s);
  }
  m_window->setUiElementsEnabled(true);
  QVERIFY2(push->isVisible() && pull->isVisible() && push->isEnabled(),
           "with Git they are back and usable");
  m_window->setUiElementsEnabled(false);
  QVERIFY2(push->isVisible() && !push->isEnabled(),
           "while an operation runs they stay but are disabled");
}

/**
 * @brief The icon-only toolbar was the only way to reach Push, Pull, Users
 *        and Config, and there was no About or FAQ at all. Every toolbar
 *        action now also sits in a menu, and the menu-only ones exist, with
 *        the roles macOS needs to build its application menu.
 */
void tst_mainwindow::menuBarCarriesEveryToolbarActionAndTheMenuOnlyOnes() {
  QMenuBar *bar = m_window->menuBar();
  QVERIFY(bar != nullptr);
  QStringList menus;
  for (QAction *top : bar->actions()) {
    menus << top->menu()->objectName();
  }
  QCOMPARE(menus,
           (QStringList{QStringLiteral("menuFile"), QStringLiteral("menuStore"),
                        QStringLiteral("menuSettings"),
                        QStringLiteral("menuHelp")}));

  QCOMPARE(menuActionNames(bar, QStringLiteral("menuFile")),
           (QStringList{
               QStringLiteral("actionAddPassword"),
               QStringLiteral("actionAddFolder"), QStringLiteral("actionEdit"),
               QStringLiteral("actionDelete"), QStringLiteral("actionClose"),
               QStringLiteral("actionQuit")}));
  QCOMPARE(menuActionNames(bar, QStringLiteral("menuStore")),
           (QStringList{
               QStringLiteral("actionUsers"), QStringLiteral("actionUpdate"),
               QStringLiteral("actionPush"), QStringLiteral("actionOtp")}));
  QCOMPARE(menuActionNames(bar, QStringLiteral("menuSettings")),
           (QStringList{QStringLiteral("actionConfig"),
                        QStringLiteral("actionShowMenuBar"),
                        QStringLiteral("actionShowProcessOutput")}));
  QCOMPARE(
      menuActionNames(bar, QStringLiteral("menuHelp")),
      (QStringList{QStringLiteral("actionFaq"), QStringLiteral("actionAbout"),
                   QStringLiteral("actionAboutQt")}));

  // The toolbar and the menus share the QAction objects, so enabled state
  // stays in step without extra bookkeeping.
  auto *toolBar = m_window->findChild<QToolBar *>(QStringLiteral("toolBar"));
  QVERIFY(toolBar != nullptr);
  for (QAction *action : toolBar->actions()) {
    if (action->isSeparator()) {
      continue;
    }
    bool inAMenu = false;
    for (QAction *top : bar->actions()) {
      inAMenu = inAMenu || top->menu()->actions().contains(action);
    }
    QVERIFY2(inAMenu, qPrintable(action->objectName() + " must be in a menu"));
  }

  auto *config = m_window->findChild<QAction *>(QStringLiteral("actionConfig"));
  auto *about = m_window->findChild<QAction *>(QStringLiteral("actionAbout"));
  auto *quit = m_window->findChild<QAction *>(QStringLiteral("actionQuit"));
  QVERIFY(config != nullptr && about != nullptr && quit != nullptr);
  QCOMPARE(config->menuRole(), QAction::PreferencesRole);
  QCOMPARE(about->menuRole(), QAction::AboutRole);
  QCOMPARE(quit->menuRole(), QAction::QuitRole);
}

/**
 * @brief Ctrl+Q used to be a bare QShortcut; it is the Quit action now and
 *        nothing else claims the sequence.
 */
void tst_mainwindow::quitIsAnActionNotAStrayShortcut() {
  auto *quit = m_window->findChild<QAction *>(QStringLiteral("actionQuit"));
  QVERIFY(quit != nullptr);
  QCOMPARE(quit->shortcut(), QKeySequence(Qt::CTRL | Qt::Key_Q));
  for (QShortcut *shortcut : m_window->findChildren<QShortcut *>()) {
    QVERIFY2(shortcut->key() != QKeySequence(Qt::CTRL | Qt::Key_Q),
             "no QShortcut may compete with the Quit action");
  }
}

/**
 * @brief Quit ends the application (#1788). QApplication::quit() cannot be
 *        fired inside the suite, so the connection is probed:
 *        disconnect() reports whether one existed, and the window is
 *        rebuilt for the next test anyway.
 */
void tst_mainwindow::quitIsWiredToTheApplication() {
  auto *quit = m_window->findChild<QAction *>(QStringLiteral("actionQuit"));
  QVERIFY(quit != nullptr);
  QVERIFY2(QObject::disconnect(quit, &QAction::triggered, nullptr, nullptr),
           "Quit must be connected");
}

/**
 * @brief File > Close window is what the old bare Ctrl+Q did: close(),
 *        which the configurable "hide on close" turns into a hide when a
 *        tray icon can bring the window back (offscreen there is none, so
 *        here the window closes; closeWithoutATrayIconDoesNotHide).
 */
void tst_mainwindow::closeWindowHonoursHideOnClose() {
  auto *closeAction =
      m_window->findChild<QAction *>(QStringLiteral("actionClose"));
  QVERIFY(closeAction != nullptr);
  QCOMPARE(closeAction->shortcut(), QKeySequence(Qt::CTRL | Qt::Key_W));
  {
    AppSettings s = QtPassSettings::load();
    s.hideOnClose = true;
    QtPassSettings::save(s);
  }
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  closeAction->trigger();
  QVERIFY2(!m_window->isVisible(), "Close window must close the window");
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
  // QApplication::quit() does nothing without a running event loop; should
  // a Qt send its Quit event all the same, it must not end this run.
  struct SwallowQuit : QObject {
    auto eventFilter(QObject *watched, QEvent *event) -> bool override {
      return watched == qApp && event->type() == QEvent::Quit;
    }
  } swallowQuit;
  qApp->installEventFilter(&swallowQuit);
  const auto restore = qScopeGuard([&swallowQuit] {
    qApp->removeEventFilter(&swallowQuit);
    AppSettings s = QtPassSettings::load();
    s.useTrayIcon = false;
    s.hideOnClose = false;
    QtPassSettings::save(s);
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
 * @brief With nothing saved the window is centred on the screen under the
 *        pointer (the primary one here), not left at 0,0 and not moved so
 *        that its top-left sits on the screen centre, which is what the old
 *        getPos() fallback did.
 */
void tst_mainwindow::restoreWindowCentresWhenNothingSaved() {
  if (QGuiApplication::platformName().startsWith(QLatin1String("wayland")))
    QSKIP("Wayland lets the compositor place windows; centring is a no-op");
  QtPassSettings::setGeometry(QByteArray());
  m_window->resize(600, 400);
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  m_window->restoreWindow();

  const QRect screen = QGuiApplication::primaryScreen()->availableGeometry();
  const QPoint centre = m_window->frameGeometry().center();
  // Allow for frame decoration rounding.
  QVERIFY2(qAbs(centre.x() - screen.center().x()) <= 2 &&
               qAbs(centre.y() - screen.center().y()) <= 2,
           qPrintable(QStringLiteral("window centre %1,%2 vs screen %3,%4")
                          .arg(centre.x())
                          .arg(centre.y())
                          .arg(screen.center().x())
                          .arg(screen.center().y())));
}

/**
 * @brief A tray user closes the window only ever to hide it; that path used
 *        to save nothing, so their geometry was lost on every quit. The
 *        geometry is saved before either branch; offscreen, without a tray
 *        icon, it is the closing one that runs here.
 */
void tst_mainwindow::closeEventSavesGeometryAlsoWhenHidingToTray() {
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  const QRect avail = QGuiApplication::primaryScreen()->availableGeometry();
  m_window->move(avail.left() + 22, avail.top() + 11);
  m_window->resize(avail.width() * 85 / 100, avail.height() * 80 / 100);
  QtPassSettings::setGeometry(QByteArray());
  {
    AppSettings s = QtPassSettings::load();
    s.hideOnClose = true;
    QtPassSettings::save(s);
  }

  m_window->close();
  QTRY_VERIFY(!m_window->isVisible());
  const QByteArray saved = QtPassSettings::getGeometry();
  QVERIFY2(!saved.isEmpty(), "hide-on-close must still save the geometry");

  {
    AppSettings s = QtPassSettings::load();
    s.hideOnClose = false;
    QtPassSettings::save(s);
  }
}

void tst_mainwindow::windowFlagsAreOnlyRebuiltWhenAlwaysOnTopChanges() {
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  QVERIFY(!m_window->windowFlags().testFlag(Qt::WindowStaysOnTopHint));
  const WId before = m_window->winId();

  // Same setting, applied again (what a Settings OK does): no rebuild.
  {
    AppSettings s = QtPassSettings::load();
    s.alwaysOnTop = false;
    QtPassSettings::save(s);
  }
  m_window->restoreWindow();
  m_window->restoreWindow();
  QCOMPARE(m_window->winId(), before);
  QVERIFY(m_window->isVisible());
  QVERIFY(!m_window->windowFlags().testFlag(Qt::WindowStaysOnTopHint));

  // Turning it on adds the hint and keeps the window shown.
  {
    AppSettings s = QtPassSettings::load();
    s.alwaysOnTop = true;
    QtPassSettings::save(s);
  }
  m_window->restoreWindow();
  QVERIFY(m_window->windowFlags().testFlag(Qt::WindowStaysOnTopHint));
  QVERIFY(m_window->windowFlags().testFlag(Qt::Window));
  QVERIFY(m_window->isVisible());
  const WId afterEnable = m_window->winId();

  // Applying "on" again: still no rebuild.
  m_window->restoreWindow();
  QCOMPARE(m_window->winId(), afterEnable);

  // Turning it off removes only that hint.
  {
    AppSettings s = QtPassSettings::load();
    s.alwaysOnTop = false;
    QtPassSettings::save(s);
  }
  m_window->restoreWindow();
  QVERIFY(!m_window->windowFlags().testFlag(Qt::WindowStaysOnTopHint));
  QVERIFY(m_window->windowFlags().testFlag(Qt::Window));
  QVERIFY(m_window->isVisible());
}

// ---------------------------------------------------------------------------
// First-run configuration loop (MainWindow constructor -> config() -> wizard)

/**
 * @brief Construct a MainWindow while driving every modal dialog the first-run
 * flow opens.
 *
 * Each FirstRunWizard is handed to @p onWizard, which either walks it to
 * Finish (returns true) or leaves it to be rejected; any other dialog is
 * rejected. Every dialog is driven once, and a dialog that stays open
 * afterwards is rejected by the guard so the test cannot hang in a modal
 * loop.
 *
 * @param onWizard Drives one wizard sighting; true means it was accepted.
 * @param initSucceeded Receives MainWindow::initSucceeded() of the window.
 * @return Number of wizards that were shown.
 */
auto tst_mainwindow::runFirstRunFlow(
    const std::function<bool(FirstRunWizard *)> &onWizard, bool *initSucceeded)
    -> int {
  int wizardsSeen = 0;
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

    if (auto *wizard = qobject_cast<FirstRunWizard *>(modal)) {
      ++wizardsSeen;
      if (!onWizard(wizard)) {
        wizard->reject();
      }
      return;
    }
    modal->reject(); // message box, keygen or file dialog: never proceed
  });
  poker.start();

  MainWindow w;
  poker.stop();
  *initSucceeded = w.initSucceeded();
  return wizardsSeen;
}

/**
 * @brief Cancelling the first-run wizard must not start the application: the
 * constructor reports failure (main() exits on that) and asks no second
 * time.
 */
void tst_mainwindow::firstRunWizardCancelledStopsStartup() {
  m_window.reset();
  const AppSettings saved = QtPassSettings::load();
  QTemporaryDir scratch;
  QVERIFY2(scratch.isValid(), "temp dir must be created");
  const QString missingStore =
      QDir::cleanPath(QDir(scratch.path()).filePath(QStringLiteral("store")));
  QtPassSettings::setPassStore(missingStore);
  QVERIFY2(!Util::configIsValid(QtPassSettings::load()),
           "a missing store must make the configuration invalid");

  // A first run: cancelled, it stays one (scan ANT-2026-N5FC0OF0).
  QtPassSettings::getInstance()->setValue(SettingsConstants::firstRunPending,
                                          true);
  bool initSucceeded = true;
  const int wizards =
      runFirstRunFlow([](FirstRunWizard *) { return false; }, &initSucceeded);
  QtPassSettings::save(saved);
  const bool stillPending = QtPassSettings::getInstance()->contains(
      SettingsConstants::firstRunPending);
  QtPassSettings::getInstance()->remove(SettingsConstants::firstRunPending);

  QCOMPARE(wizards, 1);
  QVERIFY2(!initSucceeded, "a cancelled wizard must not start the application");
  QVERIFY2(stillPending, "the next start still suggests the backend and Git");
  // The backend creates the folder on construction; the wizard must not
  // have initialised it.
  QVERIFY2(
      !QFile::exists(QDir(missingStore).filePath(QStringLiteral(".gpg-id"))),
      "cancel initialises nothing");
}

/**
 * @brief Walking the wizard to Finish with a store that does not exist yet
 * creates and initialises it for the listed secret key, and startup
 * succeeds on that configuration.
 */
void tst_mainwindow::firstRunWizardSetsUpTheStore() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  m_window.reset();
  const AppSettings saved = QtPassSettings::load();
  QTemporaryDir scratch;
  QVERIFY2(scratch.isValid(), "temp dir must be created");
  const QString store =
      QDir::cleanPath(QDir(scratch.path()).filePath(QStringLiteral("store")));
  // A gpg that knows exactly one secret key and succeeds at everything else.
  const QString gpg = scratch.filePath(QStringLiteral("gpg"));
  {
    QFile script(gpg);
    QVERIFY(script.open(QIODevice::WriteOnly));
    script.write(
        "#!/bin/sh\n"
        "case \"$*\" in\n"
        "*--list-secret-keys*)\n"
        "printf '%s\\n' "
        "'sec:u:4096:1:31850CF72D9CDDE9:1774947438:::u:::escarESCA:::+:::23::0:"
        "' "
        "'fpr:::::::::13A47CCE2B3DA3AC340A274A31850CF72D9CDDE9:' "
        "'uid:u::::1774947438::CBF23008234AA5F88824CE76140F482FAE34923E::Test "
        "Key <test@example.org>::::::::::0:'\n"
        ";;\n"
        "esac\n"
        "exit 0\n");
    script.close();
    QVERIFY(QFile::setPermissions(gpg, QFile::ReadOwner | QFile::WriteOwner |
                                           QFile::ExeOwner));
  }
  {
    AppSettings s = QtPassSettings::load();
    s.passStore = store;
    s.gpgExecutable = gpg;
    s.gitExecutable.clear();
    s.useGit = false;
    s.usePass = false;
    QtPassSettings::save(s);
  }
  QVERIFY2(!Util::configIsValid(QtPassSettings::load()),
           "a missing store must make the configuration invalid");

  bool initSucceeded = false;
  const int wizards = runFirstRunFlow(
      [](FirstRunWizard *wizard) {
        for (int i = 0; i < 4; ++i) {
          if (!wizard->currentPage()->isComplete()) {
            return false;
          }
          if (wizard->currentId() == FirstRunWizard::StorePage) {
            // The machine's git may be found; a commit needs a configured
            // identity, so keep the new store out of Git here.
            if (auto *git = wizard->currentPage()->findChild<QCheckBox *>()) {
              git->setChecked(false);
            }
          }
          wizard->next();
        }
        wizard->accept();
        return wizard->result() == QDialog::Accepted;
      },
      &initSucceeded);
  const AppSettings after = QtPassSettings::load();
  QtPassSettings::save(saved);

  QCOMPARE(wizards, 1);
  QVERIFY2(initSucceeded, "startup must succeed on the wizard's store");
  QVERIFY(QFile::exists(QDir(store).filePath(QStringLiteral(".gpg-id"))));
  QCOMPARE(QDir::cleanPath(after.passStore), store);
  QCOMPARE(after.gpgExecutable, gpg);
#endif
}

// ---------------------------------------------------------------------------
// Helpers for the tests below

/**
 * @brief Tear the window down, change the settings it will be built on, and
 * build it again. save() also drops the cached backend, so the new window's
 * Pass takes the changed settings too.
 */
void tst_mainwindow::rebuildWindow(
    const std::function<void(AppSettings &)> &tweak) {
  m_window.reset();
  AppSettings s = QtPassSettings::load();
  tweak(s);
  QtPassSettings::save(s);
  m_window.reset(new MainWindow);
}

/**
 * @brief Rebuild the window over a fake gpg written into @p scratch, so
 * every decrypt the window asks for succeeds with the file's own bytes and
 * no keyring or agent is touched.
 * @return The fake gpg's path; empty when it could not be written.
 */
auto tst_mainwindow::rebuildWithFakeGpg(
    QTemporaryDir &scratch, const std::function<void(AppSettings &)> &tweak)
    -> QString {
  const QString gpg = writeFakeGpg(scratch.path());
  if (gpg.isEmpty()) {
    return {};
  }
  rebuildWindow([&](AppSettings &s) {
    s.gpgExecutable = gpg;
    s.useGit = false;
    s.hideContent = false;
    s.displayAsIs = false;
    s.useAutoclearPanel = false;
    s.useSelection = false;
    s.useAutoclear = false;
    s.clipBoardType = Enums::CLIPBOARD_NEVER;
    if (tweak) {
      tweak(s);
    }
  });
  return gpg;
}

/// Make the entry or folder at @p absolutePath the tree's current index.
auto tst_mainwindow::selectPath(const QString &absolutePath) -> bool {
  auto *tree = treeView();
  QTRY_VERIFY_WITH_TIMEOUT_RETURN(sourceIndexFor(tree, absolutePath).isValid(),
                                  10000, false);
  tree->setCurrentIndex(shownIndexFor(tree, absolutePath));
  return tree->currentIndex().isValid();
}

/// Wait until the store tree has been quiet for a second: no reload queued
/// (a change the watcher saw), no fresh model being built, and no listing
/// still under way after a swap. A test that stages the tree's model (name
/// filters) or checks what it does not show needs the model it looks at to
/// stay the one the tree shows.
auto tst_mainwindow::waitForQuietTree() -> bool {
  const StoreTree *tree = m_window->m_tree;
  QElapsedTimer quiet;
  quiet.start();
  QElapsedTimer total;
  total.start();
  while (total.elapsed() < 20000) {
    QTest::qWait(20);
    if (tree->m_reloadTimer.isActive() || tree->m_fresh != nullptr ||
        !tree->m_stillListing.isEmpty()) {
      quiet.restart();
    } else if (quiet.elapsed() >= 1000) {
      return true;
    }
  }
  return false;
}

auto tst_mainwindow::treeView() -> QTreeView * {
  return m_window->findChild<QTreeView *>(QStringLiteral("treeView"));
}

auto tst_mainwindow::browser() -> QTextBrowser * {
  return m_window->findChild<QTextBrowser *>(QStringLiteral("textBrowser"));
}

auto tst_mainwindow::searchBox() -> QLineEdit * {
  return m_window->findChild<QLineEdit *>(QStringLiteral("lineEdit"));
}

auto tst_mainwindow::passwordName() -> QLabel * {
  return m_window->findChild<QLabel *>(QStringLiteral("passwordName"));
}

// ---------------------------------------------------------------------------

/**
 * @brief The constructor honours the monospace and no-line-wrapping
 *        preferences straight away, not only after a Settings round trip.
 */
void tst_mainwindow::constructorAppliesMonospaceAndNoWrap() {
  rebuildWindow([](AppSettings &s) {
    s.useMonospace = true;
    s.noLineWrapping = true;
  });
  QCOMPARE(browser()->font().styleHint(), QFont::Monospace);
  QCOMPARE(browser()->lineWrapMode(), QTextBrowser::NoWrap);

  rebuildWindow([](AppSettings &s) {
    s.useMonospace = false;
    s.noLineWrapping = false;
  });
  QVERIFY2(browser()->font().styleHint() != QFont::Monospace,
           "the default font comes back when the preference is off");
  QCOMPARE(browser()->lineWrapMode(), QTextBrowser::WidgetWidth);
}

/**
 * @brief Backend chatter lands in the console panel, stdout and stderr
 *        alike, except for the processes whose output may hold secrets:
 *        a decrypt's plaintext must never end up in a long-lived panel.
 */
void tst_mainwindow::backendOutputReachesTheConsoleUnlessSensitive() {
  auto *console =
      m_window->findChild<QTextEdit *>(QStringLiteral("processOutputEdit"));
  QVERIFY2(console != nullptr, "processOutputEdit must exist");

  emit QtPassSettings::getPass() -> finishedAnyWithPid(
      QStringLiteral("pull-stdout-line"), QStringLiteral("pull-stderr-line"),
      Enums::GIT_PULL);
  const QString shown = console->toPlainText();
  QVERIFY2(shown.contains(QStringLiteral("pull-stdout-line")),
           qPrintable(shown));
  QVERIFY2(shown.contains(QStringLiteral("pull-stderr-line")),
           qPrintable(shown));

  emit QtPassSettings::getPass()
      -> finishedAnyWithPid(QStringLiteral("hunter2-plaintext"),
                            QStringLiteral("gpg: decrypted"), Enums::PASS_SHOW);
  QVERIFY2(!console->toPlainText().contains(QStringLiteral("hunter2")),
           "a decrypt's output must not reach the console");
  QVERIFY2(!console->toPlainText().contains(QStringLiteral("decrypted")),
           "not even its stderr");
}

/**
 * @brief Help > FAQ opens the FAQ page of the website. The desktop's URL
 *        handler is replaced for the test so no browser starts.
 */
void tst_mainwindow::faqOpensTheWebsite() {
  UrlCatcher catcher;
  QDesktopServices::setUrlHandler(QStringLiteral("https"), &catcher,
                                  "catchUrl");
  const auto restore = qScopeGuard(
      [] { QDesktopServices::unsetUrlHandler(QStringLiteral("https")); });

  auto *faq = m_window->findChild<QAction *>(QStringLiteral("actionFaq"));
  QVERIFY(faq != nullptr);
  faq->trigger();
  QCOMPARE(catcher.urls.size(), 1);
  QCOMPARE(catcher.urls.first(),
           QUrl(QStringLiteral("https://qtpass.org/faq")));
}

/**
 * @brief A click that lands on nothing (the tree's current index invalid)
 *        empties the panel and the name and leaves Edit disabled; Delete
 *        stays enabled as before.
 */
void tst_mainwindow::clickingNothingClearsThePanel() {
  m_window->passShowHandler(QStringLiteral("secret\nleftover line"));
  QVERIFY(browser()->toPlainText().contains(QStringLiteral("leftover line")));
  passwordName()->setText(QStringLiteral("stale name"));

  treeView()->setCurrentIndex(QModelIndex());
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "on_treeView_clicked",
                                    Qt::DirectConnection,
                                    Q_ARG(QModelIndex, QModelIndex())));
  QVERIFY2(passwordName()->text().isEmpty(),
           qPrintable(passwordName()->text()));
  QVERIFY2(browser()->toPlainText().isEmpty(),
           qPrintable(browser()->toPlainText()));
  auto *edit = m_window->findChild<QAction *>(QStringLiteral("actionEdit"));
  auto *del = m_window->findChild<QAction *>(QStringLiteral("actionDelete"));
  QVERIFY(edit != nullptr && del != nullptr);
  QVERIFY(!edit->isEnabled());
  QVERIFY(del->isEnabled());
}

/**
 * @brief A slower decrypt of an entry the user has since left must not
 *        repaint the panel: only the entry most recently asked for may.
 */
void tst_mainwindow::staleDecryptDoesNotRepaintThePanel() {
  ShowAnswers answers;
  QVERIFY(
      selectEntry(m_window.data(), m_storeDir.path(), QStringLiteral("fresh")));
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_treeView_clicked", Qt::DirectConnection,
      Q_ARG(QModelIndex, treeView()->currentIndex())));
  QCOMPARE(passwordName()->text(), QStringLiteral("fresh"));

  m_window->passShowHandler(QStringLiteral("old-secret\nstale leftover"),
                            QStringLiteral("stale"));
  QVERIFY2(!browser()->toPlainText().contains(QStringLiteral("stale leftover")),
           qPrintable(browser()->toPlainText()));

  m_window->passShowHandler(QStringLiteral("new-secret\nfresh leftover"),
                            QStringLiteral("fresh"));
  QVERIFY2(browser()->toPlainText().contains(QStringLiteral("fresh leftover")),
           qPrintable(browser()->toPlainText()));

  // Deselected (or a profile switch): nothing is asked to show any more,
  // so even the same entry's decrypt arriving late stays out of the panel.
  // The interface was locked for that decrypt; with nothing else pending,
  // dropping it releases the interface rather than leave it to the watchdog.
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "deselect",
                                    Qt::DirectConnection));
  treeView()->setEnabled(false);
  m_window->passShowHandler(QStringLiteral("late-secret\nlate leftover"),
                            QStringLiteral("fresh"));
  QVERIFY2(!browser()->toPlainText().contains(QStringLiteral("late leftover")),
           qPrintable(browser()->toPlainText()));
  QVERIFY2(treeView()->isEnabled(), "a dropped decrypt releases the interface");
  QVERIFY2(answers.waitFor(1), "the click's own decrypt must come back");
}

/**
 * @brief The text of an entry is shown, and so selected and copied, with the
 *        white space it is stored with. As rich text, "ridge  velvet" in a
 *        recovery phrase came out as "ridge velvet", indentation was dropped
 *        and a tab became a space (#210); with "Show the file content as-is"
 *        that went for the password line too.
 */
void tst_mainwindow::entryTextKeepsItsWhiteSpace() {
  const QString text = QStringLiteral("backup phrase: ridge  velvet harbor\n"
                                      "    indented\n"
                                      "tab\there\n"
                                      "trailing   \n"
                                      "see https://example.org/a  b");
  // What Select All and Copy in the browser's menu hand to the clipboard.
  const auto copied = [this] {
    browser()->selectAll();
    return browser()->textCursor().selection().toPlainText();
  };
  // A click on an entry empties the browser before its decrypt comes back.
  browser()->clear();
  m_window->passShowHandler(QStringLiteral("hunter2\n") + text);
  QCOMPARE(browser()->toPlainText(), text);
  QCOMPARE(copied(), text);

  // Output arriving later is appended through toHtml(): the entry's text
  // stays as it was, and the output keeps its own columns.
  emit QtPassSettings::getPass() -> finishedGitPull(
      QStringLiteral(" 2 files changed,  3 insertions"), QString());
  QCOMPARE(copied(),
           text + QStringLiteral("\n 2 files changed,  3 insertions"));

  rebuildWindow([](AppSettings &s) { s.displayAsIs = true; });
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.displayAsIs = false;
    QtPassSettings::save(s);
  });
  const QString entry = QStringLiteral("pass  word\n") + text;
  browser()->clear();
  m_window->passShowHandler(entry);
  QCOMPARE(copied(), entry);
}

/**
 * @brief With "hide content" on, the panel shows a placeholder instead of the
 *        entry, and with the panel autoclear on, the placeholder gives way
 *        to the "hidden" notice when the timer fires.
 */
void tst_mainwindow::hiddenContentIsClearedFromThePanelOnTheTimer() {
  rebuildWindow([](AppSettings &s) {
    s.hideContent = true;
    s.useAutoclearPanel = true;
    s.autoclearPanelSeconds = 1;
    s.clipBoardType = Enums::CLIPBOARD_NEVER;
  });
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.hideContent = false;
    s.useAutoclearPanel = false;
    QtPassSettings::save(s);
  });

  m_window->passShowHandler(QStringLiteral("secret\nurl: example.org"));
  QString shown = browser()->toPlainText();
  QVERIFY2(shown.contains(QStringLiteral("Content hidden")), qPrintable(shown));
  QVERIFY2(!shown.contains(QStringLiteral("example.org")), qPrintable(shown));

  QTRY_VERIFY_WITH_TIMEOUT(browser()->toPlainText().contains(
                               QStringLiteral("Password and content hidden")),
                           3000);
}

/**
 * @brief An OTP request answered with empty content is a failed decrypt,
 *        which is said as such, and the interface is released again.
 */
void tst_mainwindow::otpAnswerWithoutContentReportsTheFailedDecrypt() {
  AppSettings s = QtPassSettings::load();
  s.useOtp = true;
  QtPassSettings::save(s);
  ShowAnswers answers;
  QVERIFY(armOtpRequest(m_window.data(), m_storeDir.path(),
                        QStringLiteral("otp-empty")));
  QVERIFY(!treeView()->isEnabled());

  m_window->otpFromFileToClipboard(QString(), QStringLiteral("otp-empty"));
  QVERIFY2(browser()->toPlainText().contains(
               QStringLiteral("Could not decrypt this password entry")),
           qPrintable(browser()->toPlainText()));
  QVERIFY(treeView()->isEnabled());
  QVERIFY2(answers.waitFor(1), "Ctrl+G's own decrypt must come back");
}

/**
 * @brief When the panel shows no code (content hidden) the answer is parsed
 *        afresh; an entry without an otpauth line yields a clear message, one
 *        whose OTP line gives no code says why, and both leave the clipboard
 *        alone.
 */
void tst_mainwindow::otpAnswerWithoutACodeSaysSo() {
  rebuildWindow([](AppSettings &s) {
    s.useOtp = true;
    s.hideContent = true;
    s.useSelection = false;
    s.useAutoclear = false;
    s.clipBoardType = Enums::CLIPBOARD_ON_DEMAND;
  });
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.hideContent = false;
    QtPassSettings::save(s);
  });
  QClipboard *clip = QApplication::clipboard();
  clip->setText(QStringLiteral("sentinel"));

  ShowAnswers answers;
  QVERIFY(armOtpRequest(m_window.data(), m_storeDir.path(),
                        QStringLiteral("otp-none")));
  m_window->passShowHandler(QStringLiteral("hunter2\nlogin: alice\n"),
                            QStringLiteral("otp-none"));
  m_window->otpFromFileToClipboard(QStringLiteral("hunter2\nlogin: alice\n"),
                                   QStringLiteral("otp-none"));
  QVERIFY2(browser()->toPlainText().contains(
               QStringLiteral("No OTP code found in this password entry")),
           qPrintable(browser()->toPlainText()));
  QCOMPARE(clip->text(), QStringLiteral("sentinel"));

  // An OTP line that gives no code says why.
  const QString hotp = QStringLiteral(
      "hunter2\notpauth://hotp/X?secret=JBSWY3DPEHPK3PXP&counter=1\n");
  QVERIFY(armOtpRequest(m_window.data(), m_storeDir.path(),
                        QStringLiteral("otp-hotp")));
  m_window->otpFromFileToClipboard(hotp, QStringLiteral("otp-hotp"));
  QVERIFY2(
      browser()->toPlainText().contains(QStringLiteral("counter-based (HOTP)")),
      qPrintable(browser()->toPlainText()));
  QCOMPARE(clip->text(), QStringLiteral("sentinel"));

  // The same, with an otpauth line: parsed and copied without a visible row.
  QVERIFY(armOtpRequest(m_window.data(), m_storeDir.path(),
                        QStringLiteral("otp-hidden")));
  m_window->otpFromFileToClipboard(kOtpEntry, QStringLiteral("otp-hidden"));
  QVERIFY2(looksLikeOtpCode(clip->text()),
           qPrintable("expected a six-digit code, got: " + clip->text()));
  QVERIFY2(answers.waitFor(3), "every Ctrl+G decrypt must come back");
}

/**
 * @brief Ctrl+G without a selected entry, or with OTP switched off, says so
 *        in the panel instead of failing silently.
 */
void tst_mainwindow::otpNeedsASelectionAndTheSetting() {
  m_window->deselect();
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onOtp",
                                    Qt::DirectConnection));
  QVERIFY2(browser()->toPlainText().contains(
               QStringLiteral("No password selected for OTP generation")),
           qPrintable(browser()->toPlainText()));

  {
    AppSettings s = QtPassSettings::load();
    s.useOtp = false;
    QtPassSettings::save(s);
  }
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.useOtp = true;
    QtPassSettings::save(s);
  });
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("otp-off")));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onOtp",
                                    Qt::DirectConnection));
  QVERIFY2(browser()->toPlainText().contains(
               QStringLiteral("No OTP code found in this password entry")),
           qPrintable(browser()->toPlainText()));
  QVERIFY2(treeView()->isEnabled(), "nothing was started, nothing to wait for");
}

/**
 * @brief A double-click on the panel edits the shown entry only while Edit
 *        is available; with nothing selected it must not open a dialog.
 */
void tst_mainwindow::editRequestIsIgnoredWhileEditIsDisabled() {
  auto *panel = m_window->findChild<PasswordDisplayPanel *>();
  QVERIFY(panel != nullptr);
  auto *edit = m_window->findChild<QAction *>(QStringLiteral("actionEdit"));
  QVERIFY(edit != nullptr);
  m_window->deselect();
  QVERIFY(!edit->isEnabled());

  int dialogs = 0;
  ModalDriver driver([&dialogs](QWidget *w) {
    ++dialogs;
    answerBox(QMessageBox::Ok)(w);
  });
  emit panel->editRequested();
  QTest::qWait(100);
  QCOMPARE(dialogs, 0);
}

/**
 * @brief A double-click on the panel edits the entry the panel shows, not the
 *        tree's current row: arrow keys and a right-click move that row
 *        without repainting the panel (scan ANT-2026-GVHYU5T1).
 */
void tst_mainwindow::editRequestEditsTheShownEntry() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch, [](AppSettings &s) {
             s.useOtp = false;
           }).isEmpty());
  QVERIFY(
      selectEntry(m_window.data(), m_storeDir.path(), QStringLiteral("shown")));
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_treeView_clicked", Qt::DirectConnection,
      Q_ARG(QModelIndex, treeView()->currentIndex())));
  QTRY_VERIFY_WITH_TIMEOUT(QtPassSettings::backendsIdle(), 20000);
  QCOMPARE(passwordName()->text(), QStringLiteral("shown"));

  // The highlight moves on, as with the Down key; nothing else is shown.
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("highlighted")));
  m_window->setUiElementsEnabled(true);
  QCOMPARE(passwordName()->text(), QStringLiteral("shown"));

  QString dialogTitle;
  ModalDriver driver([&dialogTitle](QWidget *w) {
    if (auto *dialog = qobject_cast<PasswordDialog *>(w)) {
      dialogTitle = dialog->windowTitle();
      dialog->reject();
      return;
    }
    answerBox(QMessageBox::Ok)(w);
  });
  auto *panel = m_window->findChild<PasswordDisplayPanel *>();
  QVERIFY(panel != nullptr);
  emit panel->editRequested();
  QTRY_VERIFY_WITH_TIMEOUT(QtPassSettings::backendsIdle(), 20000);

  QVERIFY2(dialogTitle.contains(QStringLiteral("shown")),
           qPrintable(QStringLiteral("dialog title: ") + dialogTitle));
  QVERIFY2(!dialogTitle.contains(QStringLiteral("highlighted")),
           qPrintable(QStringLiteral("dialog title: ") + dialogTitle));
#endif
}

/**
 * @brief Editing an entry with Git and auto-pull on first pulls, blocking,
 *        and a failed pull is reported in the status bar; the edit dialog
 *        then opens for the entry and asks the backend to decrypt it.
 */
void tst_mainwindow::editPullsFirstWhenAutoPullIsOn() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as the gpg and git stand-ins");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  const QString log = scratch.filePath(QStringLiteral("git.log"));
  const QString git = writeFakeGit(scratch.path(), log, 1);
  QVERIFY(!git.isEmpty());
  QVERIFY(!rebuildWithFakeGpg(scratch, [&git](AppSettings &s) {
             s.useGit = true;
             s.autoPull = true;
             s.gitExecutable = git;
           }).isEmpty());
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.useGit = false;
    s.autoPull = false;
    QtPassSettings::save(s);
  });
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("edit-me")));
  // The panel's double-click edits the entry the panel shows: show it.
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_treeView_clicked", Qt::DirectConnection,
      Q_ARG(QModelIndex, treeView()->currentIndex())));
  QTRY_VERIFY_WITH_TIMEOUT(QtPassSettings::backendsIdle(), 20000);
  // Showing re-resolves the file-system node and leaves the current index
  // stale; select the entry again, as the user's click would have.
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("edit-me")));
  m_window->setUiElementsEnabled(true);
  auto *edit = m_window->findChild<QAction *>(QStringLiteral("actionEdit"));
  QVERIFY(edit != nullptr && edit->isEnabled());

  QString dialogTitle;
  ModalDriver driver([&dialogTitle](QWidget *w) {
    if (auto *dialog = qobject_cast<PasswordDialog *>(w)) {
      dialogTitle = dialog->windowTitle();
      dialog->reject();
      return;
    }
    answerBox(QMessageBox::Ok)(w);
  });
  QSignalSpy shown(QtPassSettings::getPass(), &Pass::finishedShow);
  auto *panel = m_window->findChild<PasswordDisplayPanel *>();
  QVERIFY(panel != nullptr);
  emit panel->editRequested();

  QVERIFY2(dialogTitle.contains(QStringLiteral("edit-me")),
           qPrintable(QStringLiteral("dialog title: ") + dialogTitle));
  const auto calls = fakeGitCalls(log);
  QVERIFY2(calls.size() == 1,
           qPrintable(QStringLiteral("one blocking pull expected, git ran %1 "
                                     "times")
                          .arg(calls.size())));
  // The blocking pull names the store with -C: Executor::executeBlocking
  // sets no working directory.
  const QStringList args = calls.first().second.split(u' ');
  QCOMPARE(args.size(), 3);
  QCOMPARE(args.at(0), QStringLiteral("-C"));
  QCOMPARE(QDir::cleanPath(args.at(1)), QDir::cleanPath(m_storeDir.path()));
  QCOMPARE(args.at(2), QStringLiteral("pull"));
  const QString status = m_window->statusBar()->currentMessage();
  QVERIFY2(status.contains(QStringLiteral("Git pull failed")),
           qPrintable(status));
  QVERIFY2(status.contains(QStringLiteral("fake git says no")),
           qPrintable(status));
  QVERIFY2(shown.count() == 1 || shown.wait(3000),
           "the dialog's decrypt must have been asked for");
#endif
}

/**
 * @brief With automatic push, a save's refresh of the shown entry waits for
 *        the push. Queued behind it, the refresh started the moment a push
 *        failed and emptied the browser before git's error was painted, so
 *        the save looked pushed. After a push that goes through, the entry
 *        is shown again as before.
 */
void tst_mainwindow::failedPushAfterASaveStaysOnScreen() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as the gpg and git stand-ins");
#else
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.useGit = false;
    s.autoPush = false;
    QtPassSettings::save(s);
  });
  const auto saveWithPushExitingWith = [this](QTemporaryDir &scratch,
                                              int exitCode) {
    const QString git = writeFakeGit(
        scratch.path(), scratch.filePath(QStringLiteral("git.log")), exitCode);
    return !git.isEmpty() &&
           !rebuildWithFakeGpg(scratch, [&git](AppSettings &s) {
              s.useGit = true;
              s.autoPush = true;
              s.gitExecutable = git;
            }).isEmpty();
  };

  QTemporaryDir rejecting;
  QVERIFY(rejecting.isValid() && saveWithPushExitingWith(rejecting, 1));
  QVERIFY(
      selectListed(m_window.data(), m_storeDir.path(), QStringLiteral("bank")));
  QSignalSpy shown(QtPassSettings::getPass(), &Pass::finishedShow);
  QSignalSpy failed(QtPassSettings::getPass(), &Pass::processErrorExit);
  emit QtPassSettings::getPass() -> finishedInsert(QString(), QString());
  // An earlier push ending meanwhile does not start the refresh: the save's
  // own push is still queued. Nor does a push of the other backend.
  emit QtPassSettings::getPass() -> finishedGitPush(QString(), QString());
  Pass *other = QtPassSettings::getRealPass();
  QSignalSpy otherShown(other, &Pass::finishedShow);
  QSignalSpy otherFailed(other, &Pass::processErrorExit);
  emit other->finishedGitPush(QString(), QString());
  QTRY_VERIFY_WITH_TIMEOUT(QtPassSettings::getPass()->isIdle(), 10000);
  QTRY_VERIFY_WITH_TIMEOUT(other->isIdle(), 10000);
  QCOMPARE(otherShown.count() + otherFailed.count(), 0);
  QCOMPARE(failed.count(), 1);
  QCOMPARE(shown.count(), 0);
  QVERIFY2(
      browser()->toPlainText().contains(QStringLiteral("fake git says no")),
      qPrintable(browser()->toPlainText()));
  // The failure dropped the refresh: once the user opens the entry, a later
  // push does not bring it back for another decrypt.
  QVERIFY(
      selectListed(m_window.data(), m_storeDir.path(), QStringLiteral("bank")));
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_treeView_clicked", Qt::DirectConnection,
      Q_ARG(QModelIndex, treeView()->currentIndex())));
  QVERIFY2(shown.count() == 1 || shown.wait(10000), "the click's decrypt");
  emit QtPassSettings::getPass() -> finishedGitPush(QString(), QString());
  QTest::qWait(100);
  QCOMPARE(shown.count(), 1);

  QTemporaryDir accepting;
  QVERIFY(accepting.isValid() && saveWithPushExitingWith(accepting, 0));
  QVERIFY(
      selectListed(m_window.data(), m_storeDir.path(), QStringLiteral("bank")));
  QSignalSpy shownAgain(QtPassSettings::getPass(), &Pass::finishedShow);
  emit QtPassSettings::getPass() -> finishedInsert(QString(), QString());
  QVERIFY2(shownAgain.count() == 1 || shownAgain.wait(10000),
           "after the push, the entry is shown again");
  QCOMPARE(passwordName()->text(), QStringLiteral("bank"));
#endif
}

/**
 * @brief The refresh a save leaves waiting for its push is dropped when the
 *        user moves on meanwhile, as a pending decrypt is: a search typed or
 *        Escape left it to decrypt, and with "Always copy" copy, whatever
 *        entry was current when the push ended. It is dropped too when other
 *        work was queued behind the push, whose error it would wipe.
 */
void tst_mainwindow::refreshAfterPushGivesWayToTheUser() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as the gpg and git stand-ins");
#else
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.useGit = false;
    s.autoPush = false;
    QtPassSettings::save(s);
  });
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  // Pushes go through; a pull fails, as on a conflict.
  const QString git = scratch.filePath(QStringLiteral("git"));
  {
    QFile script(git);
    QVERIFY(script.open(QIODevice::WriteOnly));
    script.write("#!/bin/sh\n"
                 "case \"$*\" in *push*) exit 0 ;; esac\n"
                 "echo 'fake pull conflict' >&2\n"
                 "exit 1\n");
    script.close();
    QVERIFY(QFile::setPermissions(git, QFile::ReadOwner | QFile::WriteOwner |
                                           QFile::ExeOwner));
  }
  QVERIFY(!rebuildWithFakeGpg(scratch, [&git](AppSettings &s) {
             s.useGit = true;
             s.autoPush = true;
             s.gitExecutable = git;
           }).isEmpty());
  Pass *pass = QtPassSettings::getPass();
  const auto saveThen = [&](const std::function<void()> &meanwhile) {
    // The entries decrypted after the save, by name.
    QStringList decrypted;
    if (!selectListed(m_window.data(), m_storeDir.path(),
                      QStringLiteral("bank"))) {
      return QStringList{QStringLiteral("(not selected)")};
    }
    QSignalSpy shown(pass, &Pass::finishedShow);
    emit pass->finishedInsert(QString(), QString());
    meanwhile(); // the push is still running
    QElapsedTimer timer;
    timer.start();
    while (!pass->isIdle() && timer.elapsed() < 10000) {
      QTest::qWait(20);
    }
    QTest::qWait(100);
    for (const QList<QVariant> &answer : std::as_const(shown)) {
      decrypted << answer.at(1).toString();
    }
    return decrypted;
  };
  const QStringList bank{QStringLiteral("bank")};

  QCOMPARE(saveThen([] {}), bank);
  // A second push queued behind it: the refresh follows the last one.
  QCOMPARE(saveThen([pass] { pass->GitPush(); }), bank);
  QCOMPARE(saveThen([pass] { pass->GitPull(); }), QStringList());
  QVERIFY2(
      browser()->toPlainText().contains(QStringLiteral("fake pull conflict")),
      qPrintable(browser()->toPlainText()));
  QCOMPARE(saveThen([this] { searchBox()->setText(QStringLiteral("zz")); }),
           QStringList());
  searchBox()->clear();
  QCOMPARE(saveThen([this] {
             QVERIFY(QMetaObject::invokeMethod(m_window.data(), "deselect",
                                               Qt::DirectConnection));
           }),
           QStringList());
  // The arrow keys move the current entry without opening it: the saved
  // entry is still the one shown again.
  QCOMPARE(saveThen([this] {
             QVERIFY(selectListed(m_window.data(), m_storeDir.path(),
                                  QStringLiteral("mail")));
           }),
           bank);
#endif
}

/**
 * @brief A click on a content search result shows the tree where the
 *        results were. The second click of a double-click, and a third,
 *        land on the tree row now under the pointer: another entry, which
 *        was shown (and copied with "Always copy") or opened for editing.
 *        The same the other way round: the results appear where the tree
 *        was when a search ends between two clicks on the tree, and other
 *        results when a second search ends.
 */
void tst_mainwindow::aDoubleClickOnASearchResultOpensThatResultOnly() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch, [](AppSettings &s) {
             s.useGrepSearch = true;
           }).isEmpty());
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  const QDir store(m_storeDir.path());
  const QString otherPath = store.filePath(QStringLiteral("dc-a-other.gpg"));
  const QString resultPath = store.filePath(QStringLiteral("dc-b-result.gpg"));
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("dc-a-other")));
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("dc-b-result")));
  // The tree lists again after the writes; rows are looked up after it.
  QVERIFY(waitForQuietTree());
  Pass *pass = QtPassSettings::getPass();
  QSignalSpy shown(pass, &Pass::finishedShow);
  // The clicks below are fast or slow by their time stamps, and the waits
  // are for what goes by the clock.
  QStyleHints *hints = QGuiApplication::styleHints();
  const auto restoreInterval =
      qScopeGuard([hints, was = hints->mouseDoubleClickInterval()] {
        hints->setMouseDoubleClickInterval(was);
      });
  hints->setMouseDoubleClickInterval(kTestInterval);
  const int interval = kTestInterval;
  QWidget *rows = treeView()->viewport();
  const auto otherSpot = [&] {
    return rows->mapToGlobal(
        treeView()->visualRect(shownIndexFor(treeView(), otherPath)).center());
  };

  // The user once clicked the other entry in the tree: the row QTreeView
  // takes a double-click or a lone release for.
  treeView()->scrollTo(shownIndexFor(treeView(), otherPath));
  sendClick(rows, otherSpot(), 1000);
  QCOMPARE(treeView()->currentIndex(), shownIndexFor(treeView(), otherPath));
  QVERIFY2(shown.count() == 1 || shown.wait(5000), "the click decrypts it");
  QTRY_VERIFY(treeView()->isEnabled());

  auto *grep = m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
  auto *results =
      m_window->findChild<QTreeWidget *>(QStringLiteral("grepResultsList"));
  QVERIFY(grep != nullptr && results != nullptr);
  QWidget *lines = results->viewport();
  grep->setChecked(true);
  QSignalSpy finished(pass, &Pass::finishedGrep);
  const auto search = [&]() -> QTreeWidgetItem * {
    finished.clear();
    searchBox()->setText(QStringLiteral("really encrypted"));
    if (!QMetaObject::invokeMethod(m_window.data(), "on_lineEdit_returnPressed",
                                   Qt::DirectConnection) ||
        !(finished.count() == 1 || finished.wait(10000))) {
      return nullptr;
    }
    for (int i = 0; i < results->topLevelItemCount(); ++i) {
      QTreeWidgetItem *entry = results->topLevelItem(i);
      if (entry->text(0) == QLatin1String("dc-b-result") &&
          entry->childCount() == 1) {
        return entry->child(0);
      }
    }
    return nullptr;
  };
  const auto onLine = [&](QTreeWidgetItem *item) {
    return lines->mapToGlobal(results->visualItemRect(item).center());
  };
  QTreeWidgetItem *line = search();
  QVERIFY2(line != nullptr, "the search must find the result's line");
  QTRY_VERIFY(results->isVisible());
  // The results have been there for a while when the user clicks one.
  QTest::qWait(interval + 100);

  int dialogs = 0;
  ModalDriver driver([&dialogs](QWidget *w) {
    ++dialogs;
    if (auto *dialog = qobject_cast<PasswordDialog *>(w)) {
      dialog->reject();
      return;
    }
    answerBox(QMessageBox::Ok)(w);
  });

  // First click: on the result. The tree is back, on the result's entry.
  shown.clear();
  const QPoint first = onLine(line);
  QVERIFY(lines->rect().contains(lines->mapFromGlobal(first)));
  sendClick(lines, first, 1000);
  QVERIFY(treeView()->isVisible());
  QCOMPARE(passwordName()->text(), QStringLiteral("dc-b-result"));
  QVERIFY2(shown.count() == 1 || shown.wait(5000), "the result is decrypted");
  QTRY_VERIFY(treeView()->isEnabled());
  QCOMPARE(treeView()->currentIndex(), shownIndexFor(treeView(), resultPath));
  // All that took longer than an interval, as on a slow machine. The
  // second click was made 150 ms after the first all the same, and lands
  // on the tree row now under the pointer. Not at the spot of the first
  // one here: only the change of rows in between says whose click it is.
  QTest::qWait(interval + 100);
  QPoint second = otherSpot();
  if (!apart(second, first)) {
    second += QPoint(12, 0);
  }
  QVERIFY(rows->rect().contains(rows->mapFromGlobal(second)));
  QCOMPARE(treeView()->indexAt(rows->mapFromGlobal(second)),
           shownIndexFor(treeView(), otherPath));
  shown.clear();
  sendClick(rows, second, 130);
  // A third at that spot, and a fourth as Qt hands a double-click on.
  sendClick(rows, second, 130);
  sendClick(rows, second, 130, QEvent::MouseButtonDblClick);
  QTest::qWait(200);
  QVERIFY2(dialogs == 0, "the other entry was opened for editing");
  QVERIFY2(shown.isEmpty(), "the other entry was decrypted");
  QCOMPARE(treeView()->currentIndex(), shownIndexFor(treeView(), resultPath));
  QCOMPARE(passwordName()->text(), QStringLiteral("dc-b-result"));

  // After a pause, a double-click made on the tree itself edits its row.
  sendClick(rows, second, 1000);
  QVERIFY2(shown.count() == 1 || shown.wait(5000), "the click decrypts it");
  QTRY_VERIFY(treeView()->isEnabled());
  sendClick(rows, second, 100, QEvent::MouseButtonDblClick);
  QCOMPARE(dialogs, 1);
  QTRY_VERIFY(treeView()->isEnabled());

  // The other way round: a search ends between the two clicks of a
  // double-click on the tree, and the results lie where the tree was.
  shown.clear();
  second = rows->mapToGlobal(
      treeView()->visualRect(shownIndexFor(treeView(), resultPath)).center());
  sendClick(rows, second, 1000);
  QVERIFY2(shown.count() == 1 || shown.wait(5000), "the click decrypts it");
  QTRY_VERIFY(treeView()->isEnabled());
  line = search();
  QVERIFY2(line != nullptr, "the second search must find the line too");
  QTRY_VERIFY(results->isVisible());
  QVERIFY(!treeView()->isVisible());
  QTest::qWait(interval + 100);
  shown.clear();
  QPoint onResult = onLine(line);
  if (!apart(onResult, second)) {
    onResult += QPoint(12, 0);
  }
  QCOMPARE(results->itemAt(lines->mapFromGlobal(onResult)), line);
  sendClick(lines, onResult, 130);
  sendClick(lines, onResult, 130, QEvent::MouseButtonDblClick);
  QTest::qWait(200);
  QVERIFY2(shown.isEmpty(), "the result under the pointer was opened");
  QVERIFY2(results->isVisible(), "the results must still be there");

  // A second search ends while the results of the first are shown: other
  // lines under the pointer, in the same list. The click before it was on
  // the search box.
  const QPoint beside = searchBox()->mapToGlobal(searchBox()->rect().center());
  sendClick(searchBox(), beside, 1000);
  QVERIFY(results->isVisible());
  line = search();
  QVERIFY2(line != nullptr, "the third search must find the line too");
  QVERIFY(results->isVisible());
  QTest::qWait(interval + 100);
  onResult = onLine(line);
  QVERIFY(apart(onResult, beside));
  sendClick(lines, onResult, 130);
  QTest::qWait(200);
  QVERIFY2(shown.isEmpty(), "a line of the new results was opened");
  QVERIFY2(results->isVisible(), "the results must still be there");

  // The progress of a re-encryption lay over the results and went away by
  // itself: a click on its way to it, with none before it, opens no line.
  QTest::qWait(interval + 100);
  m_window->startReencryptPath();
  m_window->endReencryptPath();
  sendClick(lines, onLine(line), 1000);
  QTest::qWait(200);
  QVERIFY2(shown.isEmpty(), "a line was opened as the progress went away");
  QVERIFY2(results->isVisible(), "the results must still be there");

  // After a pause a click on the result opens it.
  QTest::qWait(interval + 100);
  sendClick(lines, onLine(line), 1000);
  QVERIFY2(shown.count() == 1 || shown.wait(5000), "the result is decrypted");
  QCOMPARE(passwordName()->text(), QStringLiteral("dc-b-result"));
  QVERIFY(treeView()->isVisible());
  QTRY_VERIFY(treeView()->isEnabled());

  // The second click as Qt hands it on when the first was on the list:
  // the second press of a double-click. Taken, it opens a row of the tree
  // for editing or shows it.
  QTest::qWait(interval + 100);
  shown.clear();
  const int dialogsBefore = dialogs;
  sendClick(rows, otherSpot(), 130, QEvent::MouseButtonDblClick);
  QTest::qWait(200);
  QCOMPARE(dialogs, dialogsBefore);
  QVERIFY2(shown.isEmpty(), "the other entry was decrypted");
  QCOMPARE(passwordName()->text(), QStringLiteral("dc-b-result"));

  // A search that finds nothing leaves the tree where it is: nothing has
  // changed under the pointer, and a click right after it is taken.
  QTest::qWait(interval + 100);
  finished.clear();
  searchBox()->setText(QStringLiteral("no entry holds these words"));
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_lineEdit_returnPressed", Qt::DirectConnection));
  QVERIFY(finished.count() == 1 || finished.wait(10000));
  QVERIFY(treeView()->isVisible());
  QTRY_VERIFY(treeView()->isEnabled());
  shown.clear();
  sendClick(rows, otherSpot(), 1000);
  QVERIFY2(shown.count() == 1 || shown.wait(5000),
           "a click after a search without matches was not taken");
  QTRY_VERIFY(treeView()->isEnabled());

  // The store is listed again between the two clicks of a double-click on
  // the tree: an entry was added, and the row above moved down under the
  // pointer. Nothing tells the guard but the row itself.
  QTest::qWait(interval + 100);
  const QPoint spot = rows->mapToGlobal(
      treeView()->visualRect(shownIndexFor(treeView(), resultPath)).center());
  sendClick(rows, spot, 1000);
  QTRY_VERIFY(treeView()->isEnabled());
  QCOMPARE(passwordName()->text(), QStringLiteral("dc-b-result"));
  {
    QFile added(store.filePath(QStringLiteral("aaa-added.gpg")));
    QVERIFY(added.open(QIODevice::WriteOnly));
    QVERIFY(added.write("not really encrypted") > 0);
  }
  const QString addedPath = store.filePath(QStringLiteral("aaa-added.gpg"));
  QTRY_VERIFY(shownIndexFor(treeView(), addedPath).isValid());
  QTRY_VERIFY(treeView()->indexAt(rows->mapFromGlobal(spot)) !=
              shownIndexFor(treeView(), resultPath));
  QVERIFY(treeView()->indexAt(rows->mapFromGlobal(spot)).isValid());
  shown.clear();
  const int dialogsThen = dialogs;
  sendClick(rows, spot, 150, QEvent::MouseButtonDblClick);
  QTest::qWait(200);
  QCOMPARE(dialogs, dialogsThen);
  QVERIFY2(shown.isEmpty(), "the row that moved under the pointer was opened");
  QCOMPARE(passwordName()->text(), QStringLiteral("dc-b-result"));
  QCOMPARE(treeView()->currentIndex(), shownIndexFor(treeView(), resultPath));

  // A click on the selected row deselects it an interval later, which
  // clears a search. Not one that ended in that interval: the tree is
  // hidden by then, and what it had pending went with it. With an
  // interval that the search ends well within on any machine.
  const int longInterval = 3000;
  QTest::qWait(interval + 100);
  QVERIFY(treeView()->currentIndex().isValid());
  const QPoint onCurrent = rows->mapToGlobal(
      treeView()->visualRect(treeView()->currentIndex()).center());
  hints->setMouseDoubleClickInterval(longInterval);
  sendClick(rows, onCurrent, 1000);
  line = search();
  hints->setMouseDoubleClickInterval(interval);
  QVERIFY2(line != nullptr, "the last search must find the line too");
  QTRY_VERIFY(results->isVisible());
  QTest::qWait(longInterval + 200);
  QVERIFY2(results->isVisible() && results->topLevelItemCount() > 0,
           "the results were lost to the pending deselect");
  grep->setChecked(false);
#endif
}

/**
 * @brief The profile selector's list hangs over the tree. A double-click
 *        on a profile switches with the first click; the second landed on
 *        an entry of the store just opened, which was shown and, with
 *        "Always copy", copied. On the profile that is active already
 *        nothing switches, and the second click landed on an entry all the
 *        same. So it did after OK in Settings, which lies over the tree
 *        too.
 */
void tst_mainwindow::aDoubleClickOnAProfileOpensNoEntry() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir other;
  QTemporaryDir scratch;
  QVERIFY(other.isValid() && scratch.isValid());
  Profiles profiles;
  Profile mainProfile;
  mainProfile.path = QDir::cleanPath(m_storeDir.path());
  Profile otherProfile;
  otherProfile.path = QDir::cleanPath(other.path());
  profiles.insert(QStringLiteral("main"), mainProfile);
  profiles.insert(QStringLiteral("other"), otherProfile);
  QtPassSettings::setProfiles(profiles);
  const auto restore = qScopeGuard([this] {
    m_window.reset();
    QtPassSettings::setProfiles({});
    AppSettings s = QtPassSettings::load();
    s.activeProfile.clear();
    s.passStore = QDir::cleanPath(m_storeDir.path());
    QtPassSettings::save(s);
  });
  QVERIFY(!rebuildWithFakeGpg(scratch, [](AppSettings &s) {
             s.activeProfile = QStringLiteral("main");
           }).isEmpty());
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  const QString entryPath =
      QDir(m_storeDir.path()).filePath(QStringLiteral("ps-entry.gpg"));
  {
    QFile f(entryPath);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("not really encrypted");
  }
  auto *box = m_window->findChild<QComboBox *>(QStringLiteral("profileBox"));
  QVERIFY(box != nullptr);
  QCOMPARE(box->currentText(), QStringLiteral("main"));
  box->setCurrentText(QStringLiteral("other"));
  QCOMPARE(QtPassSettings::load().activeProfile, QStringLiteral("other"));
  QSignalSpy shown(QtPassSettings::getPass(), &Pass::finishedShow);
  QStyleHints *hints = QGuiApplication::styleHints();
  const auto restoreInterval =
      qScopeGuard([hints, was = hints->mouseDoubleClickInterval()] {
        hints->setMouseDoubleClickInterval(was);
      });
  hints->setMouseDoubleClickInterval(kTestInterval);
  const int interval = kTestInterval;
  QWidget *rows = treeView()->viewport();
  // The selector's list, which gets the clicks on a profile. Not shown
  // here: the clicks are sent to it, and the switch is made by hand. It
  // lies over the window, as far as the guard can tell.
  box->view()->window()->setGeometry(m_window->geometry());
  box->view()->setGeometry(box->view()->window()->rect());
  QWidget *list = box->view()->viewport();
  list->setGeometry(box->view()->rect());
  const auto onEntry = [&] {
    return rows->mapToGlobal(
        treeView()->visualRect(shownIndexFor(treeView(), entryPath)).center());
  };
  const auto nothingOpened = [&](const char *what) {
    QTest::qWait(200);
    const bool ok = shown.isEmpty() && !treeView()->currentIndex().isValid();
    if (!ok) {
      qWarning("%s: an entry was opened", what);
    }
    return ok;
  };

  // First click: on "main" in the list, above the tree. Listing the store
  // takes longer than an interval, as a large store does; the second click
  // was made 150 ms after the first, and lands on an entry.
  const QPoint onProfile = box->mapToGlobal(box->rect().center());
  sendClick(list, onProfile, 1000);
  box->setCurrentText(QStringLiteral("main"));
  QCOMPARE(QtPassSettings::load().activeProfile, QStringLiteral("main"));
  QTRY_VERIFY_WITH_TIMEOUT(shownIndexFor(treeView(), entryPath).isValid(),
                           10000);
  treeView()->scrollTo(shownIndexFor(treeView(), entryPath));
  QVERIFY(rows->rect().contains(rows->mapFromGlobal(onEntry())));
  QVERIFY(apart(onEntry(), onProfile));
  QTest::qWait(interval + 100);
  sendClick(rows, onEntry(), 130);
  QVERIFY(nothingOpened("after a switch"));

  // The profile that is active already: nothing changes, the list goes
  // away, and the second click lands on the entry that lay under it.
  QVERIFY(list->rect().contains(list->mapFromGlobal(onEntry())));
  sendClick(list, onEntry(), 1000);
  sendClick(rows, onEntry(), 130);
  QVERIFY(nothingOpened("on the active profile"));

  // OK in Settings: the dialog lay over the tree. The second click of a
  // double-click on the button, handled after the store was set again.
  {
    ModalDriver driver([](QWidget *w) {
      if (auto *dialog = qobject_cast<ConfigDialog *>(w)) {
        dialog->accept();
        return;
      }
      answerBox(QMessageBox::Ok)(w);
    });
    sendClick(list, onProfile, 1000);
    QVERIFY(m_window->config());
  }
  QTRY_VERIFY_WITH_TIMEOUT(shownIndexFor(treeView(), entryPath).isValid(),
                           10000);
  treeView()->scrollTo(shownIndexFor(treeView(), entryPath));
  QVERIFY(apart(onEntry(), onProfile));
  QTest::qWait(interval + 100);
  sendClick(rows, onEntry(), 130);
  QVERIFY(nothingOpened("after Settings"));

  // A click there that is no second click is for the entry.
  sendClick(rows, onEntry(), 1000);
  QVERIFY2(shown.count() == 1 || shown.wait(5000), "the click decrypts it");
  QCOMPARE(treeView()->currentIndex(), shownIndexFor(treeView(), entryPath));
  QTRY_VERIFY(treeView()->isEnabled());

  // What lies over the tree and goes away by itself, not at a click: the
  // progress of a re-encryption, and the dialog of an entry once it is
  // saved. A click on its way to either, with none before it, is not for
  // the row that comes up under it.
  const auto lone = [&](const char *what) {
    treeView()->setCurrentIndex(QModelIndex());
    QTest::qWait(interval + 100);
    shown.clear();
    return what;
  };
  const char *what = lone("after a re-encryption");
  m_window->startReencryptPath();
  m_window->endReencryptPath();
  sendClick(rows, onEntry(), 1000);
  QVERIFY(nothingOpened(what));
  // Nothing went away when no progress was shown: the click is for a row.
  what = lone("no progress to go away");
  m_window->endReencryptPath();
  sendClick(rows, onEntry(), 1000);
  QVERIFY2(shown.count() == 1 || shown.wait(5000), what);
  QTRY_VERIFY(treeView()->isEnabled());
  what = lone("after an entry was saved");
  {
    ModalDriver driver([](QWidget *w) {
      if (auto *dialog = qobject_cast<PasswordDialog *>(w)) {
        // As when the save ended; nothing is written here.
        dialog->done(QDialog::Accepted);
        return;
      }
      answerBox(QMessageBox::Ok)(w);
    });
    m_window->addPassword();
  }
  sendClick(rows, onEntry(), 1000);
  QVERIFY(nothingOpened(what));
  // A dialog the user closed with Cancel went away at a click: the next
  // one, somewhere else, is for a row.
  what = lone("after Cancel");
  {
    ModalDriver driver([](QWidget *w) {
      if (auto *dialog = qobject_cast<PasswordDialog *>(w)) {
        dialog->reject();
        return;
      }
      answerBox(QMessageBox::Ok)(w);
    });
    m_window->addPassword();
  }
  sendClick(rows, onEntry(), 1000);
  QVERIFY2(shown.count() == 1 || shown.wait(5000), what);
  QTRY_VERIFY(treeView()->isEnabled());
#endif
}

/**
 * @brief A double-click on an entry opens the edit dialog for it and asks
 *        the backend to decrypt it; a double-click on a folder opens nothing.
 */
void tst_mainwindow::doubleClickEditsAnEntryButNotAFolder() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch).isEmpty());
  const QDir store(m_storeDir.path());
  QVERIFY(store.mkpath(QStringLiteral("dbl-folder")));
  QVERIFY(selectPath(store.filePath(QStringLiteral("dbl-folder"))));

  int dialogs = 0;
  QString dialogTitle;
  ModalDriver driver([&](QWidget *w) {
    ++dialogs;
    if (auto *dialog = qobject_cast<PasswordDialog *>(w)) {
      dialogTitle = dialog->windowTitle();
      dialog->reject();
      return;
    }
    answerBox(QMessageBox::Ok)(w);
  });
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_treeView_doubleClicked", Qt::DirectConnection,
      Q_ARG(QModelIndex, treeView()->currentIndex())));
  QTest::qWait(100);
  QCOMPARE(dialogs, 0);

  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("dbl-entry")));
  QSignalSpy shown(QtPassSettings::getPass(), &Pass::finishedShow);
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_treeView_doubleClicked", Qt::DirectConnection,
      Q_ARG(QModelIndex, treeView()->currentIndex())));
  QCOMPARE(dialogs, 1);
  QVERIFY2(dialogTitle.contains(QStringLiteral("dbl-entry")),
           qPrintable(QStringLiteral("dialog title: ") + dialogTitle));
  QVERIFY2(shown.count() == 1 || shown.wait(5000),
           "the dialog's decrypt must have been asked for");
  QCOMPARE(shown.first().at(1).toString(), QStringLiteral("dbl-entry"));
#endif
}

/**
 * @brief A copy made in the edit dialog is tracked like one from the
 *        display: autoclear clears it after the dialog has closed.
 */
void tst_mainwindow::aCopyOutOfTheEditorIsAutocleared() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch).isEmpty());
  ClipboardManager *clipboard = armAutoclear(m_window.data());
  QVERIFY(clipboard != nullptr);
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("copy-entry")));
  QClipboard *clip = QApplication::clipboard();
  bool seen = false;
  ModalDriver driver([&](QWidget *w) {
    if (auto *dialog = qobject_cast<PasswordDialog *>(w)) {
      seen = true;
      clip->setText(QStringLiteral("pin: 1234"));
      emit dialog->copied(QStringLiteral("pin: 1234"));
      dialog->reject();
      return;
    }
    answerBox(QMessageBox::Ok)(w);
  });
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_treeView_doubleClicked", Qt::DirectConnection,
      Q_ARG(QModelIndex, treeView()->currentIndex())));
  QVERIFY(seen);
  QCOMPARE(clip->text(), QStringLiteral("pin: 1234"));
  QTRY_VERIFY_WITH_TIMEOUT(clip->text() != QStringLiteral("pin: 1234"), 3000);
#endif
}

/**
 * @brief The Pull and Push actions run `git pull` and `git push` in the
 *        store through the backend, with the status bar saying so.
 */
void tst_mainwindow::pullAndPushRunGitInTheStore() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the git stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  const QString log = scratch.filePath(QStringLiteral("git.log"));
  const QString git = writeFakeGit(scratch.path(), log, 0);
  QVERIFY(!git.isEmpty());
  rebuildWindow([&git](AppSettings &s) {
    s.useGit = true;
    s.gitExecutable = git;
  });
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.useGit = false;
    QtPassSettings::save(s);
  });
  auto *pull = m_window->findChild<QAction *>(QStringLiteral("actionUpdate"));
  auto *push = m_window->findChild<QAction *>(QStringLiteral("actionPush"));
  QVERIFY(pull != nullptr && push != nullptr);

  QSignalSpy pulled(QtPassSettings::getPass(), &Pass::finishedGitPull);
  pull->trigger();
  QCOMPARE(m_window->statusBar()->currentMessage(),
           QStringLiteral("Updating password-store"));
  QVERIFY2(pulled.count() == 1 || pulled.wait(5000), "git pull must finish");

  QSignalSpy pushed(QtPassSettings::getPass(), &Pass::finishedGitPush);
  push->trigger();
  QVERIFY2(pushed.count() == 1 || pushed.wait(5000), "git push must finish");

  // Both ran in the store (the executor's working directory), as bare
  // `git pull` and `git push`.
  const auto calls = fakeGitCalls(log);
  QCOMPARE(calls.size(), 2);
  QCOMPARE(calls.at(0).second, QStringLiteral("pull"));
  QCOMPARE(calls.at(1).second, QStringLiteral("push"));
  const QString store = QFileInfo(m_storeDir.path()).canonicalFilePath();
  QCOMPARE(calls.at(0).first, store);
  QCOMPARE(calls.at(1).first, store);
#endif
}

/**
 * @brief Toggling content search re-labels the search box, tells which regex
 *        dialect applies (PCRE natively, POSIX BRE through pass), and
 *        toggling it off restores the file filter's box.
 */
void tst_mainwindow::grepModeChangesTheSearchBox() {
  auto *grep = m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
  QVERIFY(grep != nullptr && grep->isCheckable());
  auto *search = searchBox();
  search->setText(QStringLiteral("leftover filter"));

  grep->setChecked(true);
  QCOMPARE(search->placeholderText(), QStringLiteral("Search content (regex)"));
  QVERIFY2(search->toolTip().contains(QStringLiteral("Perl-compatible")),
           qPrintable(search->toolTip()));
  QVERIFY2(search->text().isEmpty(), "entering grep mode clears the filter");

  grep->setChecked(false);
  QCOMPARE(search->placeholderText(), QStringLiteral("Search password"));
  QVERIFY(search->toolTip().isEmpty());
  QVERIFY(treeView()->isVisibleTo(m_window.data()));

  // The pass backend searches in-process too (NativeGrep): the same PCRE,
  // not the POSIX basic expressions of `pass grep` it once claimed.
  QtPassSettings::setUsePass(true);
  const auto restore = qScopeGuard([] { QtPassSettings::setUsePass(false); });
  grep->setChecked(true);
  QVERIFY2(search->toolTip().contains(QStringLiteral("Perl-compatible")),
           qPrintable(search->toolTip()));
  QVERIFY2(!search->toolTip().contains(QStringLiteral("POSIX")),
           qPrintable(search->toolTip()));
  grep->setChecked(false);
}

/**
 * @brief Enter in content-search mode greps the store through the backend;
 *        the matches are listed per entry, clicking a match opens that entry
 *        in the tree, and Enter on an empty query drops the results.
 */
void tst_mainwindow::grepFindsContentAndNavigatesToTheEntry() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch, [](AppSettings &s) {
             s.useGrepSearch = true;
           }).isEmpty());
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("grep-target")));
  auto *grep = m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
  auto *results =
      m_window->findChild<QTreeWidget *>(QStringLiteral("grepResultsList"));
  QVERIFY(grep != nullptr && results != nullptr);
  grep->setChecked(true);

  QSignalSpy finished(QtPassSettings::getPass(), &Pass::finishedGrep);
  searchBox()->setText(QStringLiteral("really encrypted"));
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_lineEdit_returnPressed", Qt::DirectConnection));
  QCOMPARE(m_window->statusBar()->currentMessage(),
           QStringLiteral("Searching…"));
  QVERIFY2(finished.count() == 1 || finished.wait(10000),
           "the grep must finish");
  QTRY_VERIFY(results->isVisible());
  QVERIFY(!treeView()->isVisible());
  QVERIFY2(results->topLevelItemCount() >= 1, "every fake entry matches");
  QVERIFY2(
      m_window->statusBar()->currentMessage().contains(QStringLiteral("match")),
      qPrintable(m_window->statusBar()->currentMessage()));
  QTreeWidgetItem *entry = nullptr;
  for (int i = 0; i < results->topLevelItemCount(); ++i) {
    if (results->topLevelItem(i)->text(0) == QLatin1String("grep-target")) {
      entry = results->topLevelItem(i);
    }
  }
  QVERIFY2(entry != nullptr, "the entry written for this test is listed");
  QCOMPARE(entry->childCount(), 1);
  QCOMPARE(entry->child(0)->text(0), QStringLiteral("not really encrypted"));

  // Clicking the match line opens the entry: the tree is back, current on
  // it, and the fake decrypt lands in the panel. With the panel autoclear on
  // the matches (which are content) are dropped from the list as well.
  {
    AppSettings s = QtPassSettings::load();
    s.useAutoclearPanel = true;
    QtPassSettings::save(s);
  }
  QSignalSpy shown(QtPassSettings::getPass(), &Pass::finishedShow);
  emit results->itemClicked(entry->child(0), 0);
  QCOMPARE(passwordName()->text(), QStringLiteral("grep-target"));
  QVERIFY(treeView()->isVisible());
  QVERIFY(!results->isVisible());
  QCOMPARE(results->topLevelItemCount(), 0);
  QVERIFY2(shown.count() == 1 || shown.wait(5000), "the entry is decrypted");
  QCOMPARE(shown.first().at(1).toString(), QStringLiteral("grep-target"));
  {
    AppSettings s = QtPassSettings::load();
    s.useAutoclearPanel = false;
    QtPassSettings::save(s);
  }

  // Enter on an empty query while a search runs cancels it: the wait cursor
  // goes, and the results arriving later are discarded.
  finished.clear();
  searchBox()->setText(QStringLiteral("really"));
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_lineEdit_returnPressed", Qt::DirectConnection));
  QVERIFY2(QApplication::overrideCursor() != nullptr,
           "a running search shows the wait cursor");
  searchBox()->clear();
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_lineEdit_returnPressed", Qt::DirectConnection));
  QVERIFY2(QApplication::overrideCursor() == nullptr,
           "the cancel restores the cursor");
  QVERIFY(!results->isVisible());
  QVERIFY2(finished.count() == 1 || finished.wait(10000),
           "the cancelled grep still finishes");
  QVERIFY2(!results->isVisible() && results->topLevelItemCount() == 0,
           "results of a cancelled search are not shown");
  QVERIFY(treeView()->isEnabled());

  // Leaving grep mode while a search runs restores the cursor too.
  finished.clear();
  searchBox()->setText(QStringLiteral("really"));
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_lineEdit_returnPressed", Qt::DirectConnection));
  QVERIFY(QApplication::overrideCursor() != nullptr);
  grep->setChecked(false);
  QVERIFY2(QApplication::overrideCursor() == nullptr,
           "leaving grep mode restores the cursor");
  QVERIFY2(finished.count() == 1 || finished.wait(10000),
           "the abandoned grep still finishes");
  QVERIFY2(!results->isVisible() && results->topLevelItemCount() == 0,
           "and shows nothing outside grep mode");
#endif
}

/**
 * @brief Both backends stay connected, each with its own search: matches the
 *        other backend reports (a search it was running when Settings
 *        switched backends) searched another store and are not listed.
 */
void tst_mainwindow::grepResultsOfTheOtherBackendAreDropped() {
  rebuildWindow([](AppSettings &s) { s.useGrepSearch = true; });
  m_window->show();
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
  emit current->finishedGrep(
      {{QStringLiteral("work/vpn"), {QStringLiteral("login: alice")}}});
  QTRY_VERIFY(results->isVisible());
  QCOMPARE(results->topLevelItem(0)->text(0), QStringLiteral("work/vpn"));
  grep->setChecked(false);
}

/**
 * @brief A content search still running when Settings is accepted searched
 *        the old store: it is cancelled, and its matches are never listed
 *        for the store now open.
 */
void tst_mainwindow::settingsCancelARunningContentSearch() {
  rebuildWindow([](AppSettings &s) { s.useGrepSearch = true; });
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  auto *grep = m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
  auto *results =
      m_window->findChild<QTreeWidget *>(QStringLiteral("grepResultsList"));
  QVERIFY(grep != nullptr && results != nullptr);
  // A first search under way: content-search mode, nothing listed yet.
  grep->setChecked(true);
  QVERIFY(!results->isVisible());
  ModalDriver driver([](QWidget *w) {
    if (auto *dialog = qobject_cast<ConfigDialog *>(w)) {
      dialog->accept();
      return;
    }
    answerBox(QMessageBox::Ok)(w);
  });
  QVERIFY(m_window->config());
  // Its matches, from the store open before, arrive after the switch.
  emit QtPassSettings::getPass() -> finishedGrep(
      {{QStringLiteral("old-store/bank"), {QStringLiteral("login: mallory")}}});
  QCoreApplication::processEvents();
  QVERIFY(!results->isVisible());
  QCOMPARE(results->topLevelItemCount(), 0);
  grep->setChecked(false);
}

/**
 * @brief Scan ANT-2026-OI3FLBKH: the content search results show a match
 *        by the display panel's rules. With "Hide password" the password,
 *        a secret field and a field the template marks keep their value out
 *        of the list; a one-time password secret is never shown; other
 *        lines are. With it off, only the secret stays out.
 */
void tst_mainwindow::grepResultsHideWhatThePanelHides() {
  const QStringList matches = {
      QStringLiteral("\nhunter2"),        QStringLiteral("\n"),
      QStringLiteral("pin: 1234"),        QStringLiteral("door: 42"),
      QStringLiteral("url: example.com"), QStringLiteral("plain note")};
  const auto shown = [this, &matches](bool hidePassword) {
    rebuildWindow([hidePassword](AppSettings &s) {
      s.useGrepSearch = true;
      s.useAutoclearPanel = false;
      s.hidePassword = hidePassword;
      s.hideSecretFields = true;
      s.passTemplate = QStringLiteral("login\n# secret: door");
    });
    auto *grep =
        m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
    auto *results =
        m_window->findChild<QTreeWidget *>(QStringLiteral("grepResultsList"));
    QStringList texts;
    if (grep == nullptr || results == nullptr) {
      return texts;
    }
    grep->setChecked(true);
    m_window->onGrepFinished({{QStringLiteral("work/acme/vpn"), matches}});
    if (results->topLevelItemCount() != 1) {
      return texts;
    }
    for (int i = 0; i < results->topLevelItem(0)->childCount(); ++i) {
      texts << results->topLevelItem(0)->child(i)->text(0);
    }
    grep->setChecked(false);
    return texts;
  };

  QCOMPARE(
      shown(true),
      QStringList({QStringLiteral("Password: ***hidden***"),
                   QStringLiteral("One-time password secret: ***hidden***"),
                   QStringLiteral("pin: ***hidden***"),
                   QStringLiteral("door: ***hidden***"),
                   QStringLiteral("url: example.com"),
                   QStringLiteral("plain note")}));
  QCOMPARE(
      shown(false),
      QStringList({QStringLiteral("hunter2"),
                   QStringLiteral("One-time password secret: ***hidden***"),
                   QStringLiteral("pin: 1234"), QStringLiteral("door: 42"),
                   QStringLiteral("url: example.com"),
                   QStringLiteral("plain note")}));
}

/**
 * @brief Clearing the panel while grep results are on screen (the deselect
 *        of an empty click) puts the tree back and leaves grep mode, with
 *        the search box relabelled and the grep button released.
 */
void tst_mainwindow::deselectLeavesGrepModeWhenResultsAreShown() {
  rebuildWindow([](AppSettings &s) {
    s.useGrepSearch = true;
    s.useAutoclearPanel = false;
    s.autoclearPanelSeconds = 1;
  });
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  auto *grep = m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
  auto *results =
      m_window->findChild<QTreeWidget *>(QStringLiteral("grepResultsList"));
  QVERIFY(grep != nullptr && results != nullptr);
  grep->setChecked(true);

  m_window->onGrepFinished(
      {{QStringLiteral("work/acme/vpn"), {QStringLiteral("login: alice")}}});
  QTRY_VERIFY(results->isVisible());
  QCOMPARE(results->topLevelItemCount(), 1);
  QCOMPARE(results->topLevelItem(0)->child(0)->text(0),
           QStringLiteral("login: alice"));

  m_window->deselect();
  QVERIFY(!results->isVisible());
  QVERIFY(treeView()->isVisible());
  QVERIFY2(!grep->isChecked(), "grep mode is left");
  QCOMPARE(searchBox()->placeholderText(), QStringLiteral("Search password"));

  // No matches: the tree stays and the status bar says so.
  grep->setChecked(true);
  m_window->onGrepFinished({});
  QCOMPARE(m_window->statusBar()->currentMessage(),
           QStringLiteral("No matches found."));
  QVERIFY(!results->isVisible());

  // With the panel autoclear on, matches (content) are cleared by its timer.
  {
    AppSettings s = QtPassSettings::load();
    s.useAutoclearPanel = true;
    QtPassSettings::save(s);
  }
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.useAutoclearPanel = false;
    QtPassSettings::save(s);
  });
  m_window->onGrepFinished(
      {{QStringLiteral("work/acme/vpn"), {QStringLiteral("login: alice")}}});
  QVERIFY(results->isVisible());
  QTRY_VERIFY_WITH_TIMEOUT(!results->isVisible(), 3000);
  QCOMPARE(results->topLevelItemCount(), 0);
  QVERIFY2(!grep->isChecked(), "the timer's clear leaves grep mode too");
}

/**
 * @brief Content search results and a shown entry each keep their own
 *        autoclear deadline. An operation that starts (Pull, Push) stops the
 *        entry's timer but not the results', and results listed while an
 *        entry is up neither give that entry a second period nor go with it.
 *        Scan ANT-2026-1F53Q7VX.
 */
void tst_mainwindow::grepResultsKeepTheirOwnAutoclear() {
  rebuildWindow([](AppSettings &s) {
    s.useGrepSearch = true;
    s.useAutoclearPanel = true;
    s.autoclearPanelSeconds = 1;
    s.hideContent = false;
    s.displayAsIs = false;
    s.useTemplate = false;
  });
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  auto *grep = m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
  auto *results =
      m_window->findChild<QTreeWidget *>(QStringLiteral("grepResultsList"));
  QVERIFY(grep != nullptr && results != nullptr);
  const QList<QPair<QString, QStringList>> found = {
      {QStringLiteral("card"), {QStringLiteral("pin: 4711")}}};

  // An operation starts while the results are listed and ends again.
  grep->setChecked(true);
  m_window->onGrepFinished(found);
  QVERIFY(results->isVisible());
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "executeWrapperStarted",
                                    Qt::DirectConnection));
  m_window->setUiElementsEnabled(true);
  QTRY_VERIFY_WITH_TIMEOUT(!results->isVisible(), 3000);
  QCOMPARE(results->topLevelItemCount(), 0);
  QVERIFY2(!grep->isChecked(), "the results' clear leaves grep mode");

  // An entry is shown, then results come in before its time is up.
  rebuildWindow([](AppSettings &s) {
    s.useGrepSearch = true;
    s.useAutoclearPanel = true;
    s.autoclearPanelSeconds = 3;
    s.hideContent = false;
    s.displayAsIs = false;
    s.useTemplate = false;
  });
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  grep = m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
  results =
      m_window->findChild<QTreeWidget *>(QStringLiteral("grepResultsList"));
  QVERIFY(grep != nullptr && results != nullptr);
  QElapsedTimer clock;
  clock.start();
  m_window->passShowHandler(QStringLiteral("hunter2\nlogin: alice\n"));
  QVERIFY(browser()->toPlainText().contains(QStringLiteral("alice")));
  QTest::qWait(1500);
  grep->setChecked(true);
  m_window->onGrepFinished(found);
  QVERIFY(results->isVisible());
  QTRY_VERIFY_WITH_TIMEOUT(
      !browser()->toPlainText().contains(QStringLiteral("alice")), 3000);
  QVERIFY2(clock.elapsed() < 4000,
           qPrintable(
               QStringLiteral("the entry stayed %1 ms").arg(clock.elapsed())));
  QVERIFY2(results->isVisible(), "the entry's clear leaves the results");
  QCOMPARE(results->topLevelItem(0)->child(0)->text(0),
           QStringLiteral("pin: 4711"));
  QTRY_VERIFY_WITH_TIMEOUT(!results->isVisible(), 4000);
}

/**
 * @brief While content search results hide the tree, its current entry is
 *        not what the user looks at. Delete (key and button), Edit and OTP
 *        stay off and do nothing until the tree is back, and Ctrl+C copies
 *        nothing. Down in the search box goes into the results.
 */
void tst_mainwindow::entryActionsWaitWhileContentResultsHideTheTree() {
  rebuildWindow([](AppSettings &s) {
    s.useGrepSearch = true;
    s.useOtp = true;
    s.useAutoclearPanel = false;
  });
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  const QString file =
      QDir(m_storeDir.path()).filePath(QStringLiteral("out-of-sight.gpg"));
  // Listed by the file system model first (rows walked, no index() call):
  // on macOS, selectEntry()'s QFileSystemModel::index() makes a node ahead
  // of the directory listing, and the listing arriving later can replace it
  // and take the selection with it, at a random point further down.
  {
    QFile entry(file);
    QVERIFY(entry.open(QIODevice::WriteOnly));
    entry.write("not really encrypted");
  }
  QTRY_VERIFY_WITH_TIMEOUT(
      inTree(storeProxy(m_window.data()), m_storeDir.path(), file), 5000);
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("out-of-sight")));
  m_window->setUiElementsEnabled(true);
  auto *edit = m_window->findChild<QAction *>(QStringLiteral("actionEdit"));
  auto *del = m_window->findChild<QAction *>(QStringLiteral("actionDelete"));
  auto *otp = m_window->findChild<QAction *>(QStringLiteral("actionOtp"));
  auto *grep = m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
  auto *results =
      m_window->findChild<QTreeWidget *>(QStringLiteral("grepResultsList"));
  QVERIFY(edit != nullptr && del != nullptr && otp != nullptr);
  QVERIFY(grep != nullptr && results != nullptr);
  QVERIFY2(edit->isEnabled() && del->isEnabled() && otp->isEnabled(),
           "a selected entry in the tree enables them");

  grep->setChecked(true);
  m_window->onGrepFinished(
      {{QStringLiteral("work/acme/vpn"), {QStringLiteral("login: alice")}}});
  QTRY_VERIFY(results->isVisible());
  QVERIFY(treeView()->isHidden());
  QVERIFY2(treeView()->currentIndex().isValid(),
           "the tree still has its current entry, out of sight");
  QVERIFY2(!edit->isEnabled() && !del->isEnabled() && !otp->isEnabled(),
           "off while the results hide the tree");
  // An operation ending re-enables the window: still off.
  m_window->setUiElementsEnabled(true);
  QVERIFY(!edit->isEnabled() && !del->isEnabled() && !otp->isEnabled());

  // The Delete key and the handlers themselves do nothing: no confirm, no
  // edit dialog, no decrypt (which would disable the window).
  QSignalSpy started(QtPassSettings::getPass(), &Pass::startingExecuteWrapper);
  {
    ModalDriver driver([](QWidget *widget) { widget->close(); });
    QKeyEvent press(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
    QApplication::sendEvent(m_window.data(), &press);
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onDelete",
                                      Qt::DirectConnection));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onEdit",
                                      Qt::DirectConnection));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onOtp",
                                      Qt::DirectConnection));
    QTest::qWait(200);
    QVERIFY2(driver.seen == 0, qPrintable(driver.seenClasses.join(", ")));
  }
  QVERIFY(QFile::exists(file));
  QVERIFY2(started.isEmpty() && treeView()->isEnabled(),
           "nothing was decrypted");

  // Down in the search box goes into the results, on their first item.
  searchBox()->setFocus();
  QTRY_VERIFY(searchBox()->hasFocus());
  QKeyEvent down(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
  QApplication::sendEvent(searchBox(), &down);
  QTRY_VERIFY(results->hasFocus());
  QCOMPARE(results->currentItem(), results->topLevelItem(0));

  // Ctrl+C there does not decrypt the hidden tree's entry either. The
  // shortcut's slot is called directly: activating the window (on macOS)
  // queues focusInput(), which moves the focus to the search box.
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "copySelectionOrPassword",
                                    Qt::DirectConnection));
  QVERIFY(results->hasFocus());
  QTest::qWait(100);
  QVERIFY2(started.isEmpty() && treeView()->isEnabled(),
           "Ctrl+C decrypted the out-of-sight entry");

  // With the tree back, they act on its entry again.
  grep->setChecked(false);
  QVERIFY(!treeView()->isHidden());
  QVERIFY2(edit->isEnabled() && del->isEnabled() && otp->isEnabled(),
           qPrintable(QStringLiteral("back with the tree and its selection "
                                     "(selected: %1, current: %2)")
                          .arg(treeView()->selectionModel()->hasSelection())
                          .arg(treeView()->currentIndex().isValid())));

  // Deselecting while results show brings the tree back with nothing
  // selected and nothing current: they stay off.
  grep->setChecked(true);
  m_window->onGrepFinished(
      {{QStringLiteral("work/acme/vpn"), {QStringLiteral("login: alice")}}});
  QTRY_VERIFY(results->isVisible());
  m_window->deselect();
  QVERIFY(!treeView()->isHidden());
  QVERIFY(!treeView()->currentIndex().isValid());
  QVERIFY2(!edit->isEnabled() && !del->isEnabled() && !otp->isEnabled(),
           "nothing selected after deselect()");
}

/**
 * @brief Emptying the search box leaves no hidden current entry behind. The
 *        search made its first hit current; deselect() cleared only the
 *        selection, so the Users dialog (and Add password, Add folder) still
 *        took that hit's folder: removing a colleague "from the store" changed
 *        a subfolder's .gpg-id and left them on the root list.
 */
void tst_mainwindow::emptyingTheSearchLeavesNothingCurrent() {
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(),
                   QStringLiteral("team/colleague")));
  searchBox()->setText(QStringLiteral("colleague"));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onTimeoutSearch",
                                    Qt::DirectConnection));
  QTRY_VERIFY2(treeView()->currentIndex().isValid(),
               "the search makes its first hit current");

  searchBox()->clear();
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onTimeoutSearch",
                                    Qt::DirectConnection));
  QVERIFY2(!treeView()->currentIndex().isValid(),
           "no hidden entry left for Users, Add password or Add folder");
  QVERIFY(!treeView()->selectionModel()->hasSelection());
}

/**
 * @brief A filter that matches only a folder without any entry selects
 *        nothing: the first-file search comes back empty-handed rather than
 *        selecting the folder, and Edit and Delete stay disabled.
 */
void tst_mainwindow::searchForAFolderWithoutFilesSelectsNothing() {
  QVERIFY(QDir(m_storeDir.path()).mkpath(QStringLiteral("hollow-folder")));
  QVERIFY(selectPath(
      QDir(m_storeDir.path()).filePath(QStringLiteral("hollow-folder"))));
  searchBox()->setText(QStringLiteral("hollow-folder"));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onTimeoutSearch",
                                    Qt::DirectConnection));
  auto *tree = treeView();
  QVERIFY2(tree->model()->rowCount(tree->rootIndex()) >= 1,
           "the folder itself matches the filter");
  QVERIFY2(!tree->currentIndex().isValid(),
           "no file to select in a folder without files");
  auto *edit = m_window->findChild<QAction *>(QStringLiteral("actionEdit"));
  auto *del = m_window->findChild<QAction *>(QStringLiteral("actionDelete"));
  QVERIFY(!edit->isEnabled() && !del->isEnabled());

  // Emptying the box collapses the tree and deselects.
  passwordName()->setText(QStringLiteral("stale"));
  searchBox()->clear();
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onTimeoutSearch",
                                    Qt::DirectConnection));
  QVERIFY(passwordName()->text().isEmpty());
  QVERIFY(!tree->isExpanded(tree->model()->index(0, 0, tree->rootIndex())));
}

/**
 * @brief Enter in the search box opens the first entry the filter left: it
 *        becomes current and is decrypted into the panel.
 */
void tst_mainwindow::enterInTheSearchBoxOpensTheFirstMatch() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch).isEmpty());
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("enter-me")));
  treeView()->setCurrentIndex(QModelIndex());

  searchBox()->setText(QStringLiteral("enter-me"));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onTimeoutSearch",
                                    Qt::DirectConnection));
  QSignalSpy shown(QtPassSettings::getPass(), &Pass::finishedShow);
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_lineEdit_returnPressed", Qt::DirectConnection));
  QCOMPARE(passwordName()->text(), QStringLiteral("enter-me"));
  QVERIFY2(shown.count() == 1 || shown.wait(5000), "the entry is decrypted");
  QCOMPARE(shown.first().at(1).toString(), QStringLiteral("enter-me"));
#endif
}

/**
 * @brief Enter opens the entry named exactly as typed, not the first one the
 *        filter leaves: with folders sorted first, "bank" used to open
 *        team/bank.
 */
void tst_mainwindow::enterInTheSearchBoxPrefersTheEntryNamedAsTyped() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch).isEmpty());
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(), QStringLiteral("bank")));
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(),
                   QStringLiteral("team/bank")));
  treeView()->setCurrentIndex(QModelIndex());

  searchBox()->setText(QStringLiteral("bank"));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onTimeoutSearch",
                                    Qt::DirectConnection));
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_lineEdit_returnPressed", Qt::DirectConnection));
  QCOMPARE(passwordName()->text(), QStringLiteral("bank"));

  // A name below a folder is matched as a whole, too.
  searchBox()->setText(QStringLiteral("team/bank"));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onTimeoutSearch",
                                    Qt::DirectConnection));
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_lineEdit_returnPressed", Qt::DirectConnection));
  QCOMPARE(passwordName()->text(), QStringLiteral("team/bank"));
#endif
}

/**
 * @brief Enter pressed before the search delay ran acts on the typed text:
 *        it used to open the first entry of the tree as the previous text
 *        (here: none) had filtered it.
 */
void tst_mainwindow::enterInsideTheSearchDelayUsesTheTypedText() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch).isEmpty());
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(), QStringLiteral("aaa")));
  QVERIFY(
      addEntry(m_window.data(), m_storeDir.path(), QStringLiteral("delayed")));
  treeView()->setCurrentIndex(QModelIndex());

  // No onTimeoutSearch(): the search timer has not run yet. A partial
  // name, so the exact-match rule cannot cover for the stale filter.
  searchBox()->setText(QStringLiteral("delay"));
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_lineEdit_returnPressed", Qt::DirectConnection));
  QCOMPARE(passwordName()->text(), QStringLiteral("delayed"));
#endif
}

/**
 * @brief Scan ANT-2026-ROR8PEWK, the third way: Down in the search box
 *        moves the focus to the tree, and Return there opens the tree's
 *        current entry. Within the search delay the tree was still as the
 *        previous text had filtered it, so the first entry of that tree
 *        was opened. Down now runs the pending search first.
 */
void tst_mainwindow::downThenEnterInsideTheSearchDelayUsesTheTypedText() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch).isEmpty());
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(), QStringLiteral("aaa")));
  QVERIFY(
      addEntry(m_window.data(), m_storeDir.path(), QStringLiteral("delayed")));
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  m_window->activateWindow();
  QVERIFY(QTest::qWaitForWindowActive(m_window.data()));
  treeView()->setCurrentIndex(QModelIndex());

  // The model lists the store from another thread; Down relies on the
  // rows the view has, where Return in the search box asks by path.
  QTRY_VERIFY(treeView()->model()->rowCount(treeView()->rootIndex()) >= 2);

  // No onTimeoutSearch(): the search timer has not run yet.
  searchBox()->setFocus();
  searchBox()->setText(QStringLiteral("delay"));
  QTest::keyClick(searchBox(), Qt::Key_Down);
  QCOMPARE(QApplication::focusWidget(), treeView());
  QTest::keyClick(treeView(), Qt::Key_Return);
  QCOMPARE(passwordName()->text(), QStringLiteral("delayed"));
#endif
}

/**
 * @brief Text from a second instance opens an entry only when one is named
 *        exactly so; otherwise the tree is filtered and the first match is
 *        selected, not opened.
 */
void tst_mainwindow::messageFromAnotherInstanceOpensOnlyAnExactMatch() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch).isEmpty());
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(),
                   QStringLiteral("partial-name")));
  treeView()->setCurrentIndex(QModelIndex());
  passwordName()->clear();

  m_window->messageAvailable(QStringLiteral("partial"));
  QVERIFY2(passwordName()->text().isEmpty(), "no exact match: nothing opened");
  QVERIFY2(treeView()->currentIndex().isValid(), "but the match is selected");

  m_window->messageAvailable(QStringLiteral("partial-name"));
  QCOMPARE(passwordName()->text(), QStringLiteral("partial-name"));
#endif
}

/**
 * @brief An entry whose name begins with a space is matched as named: " bank"
 *        opened bank, since the text was trimmed. Spaces typed around a name
 *        that has none still find it.
 */
void tst_mainwindow::anExactMatchKeepsSpacesInTheName() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch).isEmpty());
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(), QStringLiteral("bank")));
  QVERIFY(
      addEntry(m_window.data(), m_storeDir.path(), QStringLiteral(" bank")));
  treeView()->setCurrentIndex(QModelIndex());

  m_window->messageAvailable(QStringLiteral(" bank"));
  QCOMPARE(passwordName()->text(), QStringLiteral(" bank"));

  m_window->messageAvailable(QStringLiteral("bank "));
  QCOMPARE(passwordName()->text(), QStringLiteral("bank"));
#endif
}

/**
 * @brief Text from a second instance is a name search: content search is
 *        left, so its results no longer cover the tree and further typing
 *        filters names.
 */
void tst_mainwindow::messageFromAnotherInstanceLeavesContentSearch() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch, [](AppSettings &s) {
             s.useGrepSearch = true;
           }).isEmpty());
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(),
                   QStringLiteral("named-search")));
  auto *grep = m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
  QVERIFY(grep != nullptr);
  grep->setChecked(true);

  m_window->messageAvailable(QStringLiteral("named-search"));
  QVERIFY2(!grep->isChecked(), "content search is left");
  QCOMPARE(searchBox()->text(), QStringLiteral("named-search"));
  QCOMPARE(passwordName()->text(), QStringLiteral("named-search"));
#endif
}

/**
 * @brief An open still waiting for the tree to load is cancelled by any new
 *        search text, also when the text is typed back to the same name:
 *        that search only highlights, it never asked to open.
 */
void tst_mainwindow::newSearchTextCancelsAWaitingOpen() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch).isEmpty());
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(), QStringLiteral("aaa")));
  QVERIFY(
      addEntry(m_window.data(), m_storeDir.path(), QStringLiteral("waited")));
  const QString path = QDir(m_storeDir.path()).filePath("waited.gpg");
  // A reload the new entries set off would swap in a model without the
  // name filter staged below, and the open would land at once.
  QVERIFY(waitForQuietTree());
  QSortFilterProxyModel *tree = storeProxy(m_window.data());

  QVERIFY(hideAllBut(tree, m_storeDir.path(), path, QStringLiteral("aaa.gpg")));
  passwordName()->clear();
  m_window->messageAvailable(QStringLiteral("waited"));
  if (!passwordName()->text().isEmpty()) {
    qobject_cast<QFileSystemModel *>(tree->sourceModel())
        ->setNameFilters({QStringLiteral("*.gpg")});
    QSKIP(kCannotStage);
  }
  searchBox()->setText(QStringLiteral("other"));
  searchBox()->setText(QStringLiteral("waited"));
  QVERIFY(showLoaded(tree, m_storeDir.path(), path));
  QVERIFY2(passwordName()->text().isEmpty(),
           qPrintable(QStringLiteral("typing only highlights, opened: ") +
                      passwordName()->text()));

  // Control: unchallenged, the waiting open does land.
  QVERIFY(hideAllBut(tree, m_storeDir.path(), path, QStringLiteral("aaa.gpg")));
  m_window->messageAvailable(QStringLiteral("waited"));
  QVERIFY2(passwordName()->text().isEmpty(), "hidden again: the open waits");
  QVERIFY(showLoaded(tree, m_storeDir.path(), path));
  QCOMPARE(passwordName()->text(), QStringLiteral("waited"));
#endif
}

/**
 * @brief Settings accepted while an open waits for the tree end that wait:
 *        the tree is re-rooted, and the name could be found in another store.
 */
void tst_mainwindow::acceptedSettingsCancelAWaitingOpen() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch).isEmpty());
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(), QStringLiteral("aaa")));
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(),
                   QStringLiteral("re-rooted")));
  const QString path = QDir(m_storeDir.path()).filePath("re-rooted.gpg");
  // As in newSearchTextCancelsAWaitingOpen(): no swap may undo the stage.
  QVERIFY(waitForQuietTree());
  QSortFilterProxyModel *tree = storeProxy(m_window.data());

  QVERIFY(hideAllBut(tree, m_storeDir.path(), path, QStringLiteral("aaa.gpg")));
  passwordName()->clear();
  m_window->messageAvailable(QStringLiteral("re-rooted"));
  if (!passwordName()->text().isEmpty()) {
    qobject_cast<QFileSystemModel *>(tree->sourceModel())
        ->setNameFilters({QStringLiteral("*.gpg")});
    QSKIP(kCannotStage);
  }
  ModalDriver driver([](QWidget *w) {
    if (auto *dialog = qobject_cast<ConfigDialog *>(w)) {
      dialog->accept();
      return;
    }
    answerBox(QMessageBox::Ok)(w);
  });
  QVERIFY(m_window->config());
  QVERIFY(showLoaded(tree, m_storeDir.path(), path));
  QVERIFY2(passwordName()->text().isEmpty(),
           qPrintable(QStringLiteral("nothing opened, opened: ") +
                      passwordName()->text()));
#endif
}

/**
 * @brief On Windows a backslash typed in the search box is a folder separator
 *        for the filter as well: team\bank finds team/bank, where the filter
 *        used to hide it.
 */
void tst_mainwindow::backslashSearchFindsTheEntryOnWindows() {
#ifndef Q_OS_WIN
  QSKIP("a backslash separates folders only on Windows");
#else
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(), QStringLiteral("aaa")));
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(),
                   QStringLiteral("team/bank")));
  treeView()->setCurrentIndex(QModelIndex());

  searchBox()->setText(QStringLiteral("team\\bank"));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onTimeoutSearch",
                                    Qt::DirectConnection));
  auto *proxy = qobject_cast<QSortFilterProxyModel *>(treeView()->model());
  auto *fs = qobject_cast<QFileSystemModel *>(proxy->sourceModel());
  const QString current =
      fs->filePath(proxy->mapToSource(treeView()->currentIndex()));
  QVERIFY2(current.endsWith(QStringLiteral("team/bank.gpg")),
           qPrintable(current));
#endif
}

/**
 * @brief Where the file system ignores case, "Bank" names bank.gpg, and the
 *        exact match finds it in the tree: it used to miss and fall back to
 *        the first match, team/bank.
 */
void tst_mainwindow::exactMatchFollowsACaseInsensitiveFileSystem() {
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(), QStringLiteral("bank")));
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(),
                   QStringLiteral("team/bank")));
  if (!QFileInfo::exists(
          QDir(m_storeDir.path()).filePath(QStringLiteral("BANK.gpg")))) {
    QSKIP("the file system tells Bank from bank: they are two names");
  }
  treeView()->setCurrentIndex(QModelIndex());

  searchBox()->setText(QStringLiteral("Bank"));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onTimeoutSearch",
                                    Qt::DirectConnection));
  QSortFilterProxyModel *tree = storeProxy(m_window.data());
  auto *fs = qobject_cast<QFileSystemModel *>(tree->sourceModel());
  const QString current =
      fs->filePath(tree->mapToSource(treeView()->currentIndex()));
  QVERIFY2(current.endsWith(QStringLiteral("/bank.gpg")) &&
               !current.endsWith(QStringLiteral("team/bank.gpg")),
           qPrintable(current));
}

/**
 * @brief A message from a second instance brings the window up: empty, it
 *        focuses the search box; with text, it types that into the search
 *        box, filters the tree at once and opens the entry named exactly
 *        so, as qtpass(1) says, and decrypts it.
 */
void tst_mainwindow::messageFromAnotherInstanceShowsAndSearches() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch).isEmpty());
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("from-afar")));
  m_window->hide();

  m_window->messageAvailable(QString());
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  QVERIFY2(m_window->isVisible(), "an empty message still shows the window");
  QCOMPARE(m_window->focusWidget(), searchBox());

  QSignalSpy shown(QtPassSettings::getPass(), &Pass::finishedShow);
  m_window->messageAvailable(QStringLiteral("from-afar"));
  QCOMPARE(searchBox()->text(), QStringLiteral("from-afar"));
  QVERIFY2(m_window->statusBar()->currentMessage().contains(
               QStringLiteral("Looking for: from-afar")),
           qPrintable(m_window->statusBar()->currentMessage()));
  // The tree reloads after the window is shown: the entry opens once its
  // folder has loaded.
  QTRY_COMPARE(passwordName()->text(), QStringLiteral("from-afar"));
  QVERIFY2(treeView()->currentIndex().isValid(), "the opened entry is current");
  QVERIFY2(shown.count() >= 1 || shown.wait(5000), "and decrypted it");
  QCOMPARE(shown.first().at(1).toString(), passwordName()->text());
#endif
}

/**
 * @brief A search word from a second instance (`qtpass needle`) finds an
 *        entry in folders nobody opened in this window: the tree lists
 *        them for the search, expands what matches and selects the first
 *        match without opening it. It showed an empty tree, as a folder
 *        not listed yet was judged by its name alone.
 */
void tst_mainwindow::aSearchWordFromAnotherInstanceFindsUnopenedFolders() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  const QString deep =
      QDir(m_storeDir.path())
          .filePath(QStringLiteral("team/web/needle-site.gpg"));
  QVERIFY(QDir().mkpath(QFileInfo(deep).path()));
  QFile entry(deep);
  QVERIFY(entry.open(QIODevice::WriteOnly));
  entry.write("not really encrypted");
  entry.close();
  // A window that starts with the store as it is: only its root is listed.
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch).isEmpty());
  QVERIFY(waitForQuietTree());
  passwordName()->clear();

  m_window->messageAvailable(QStringLiteral("needle"));
  QTRY_COMPARE_WITH_TIMEOUT(m_window->m_tree->currentFile(true),
                            QStringLiteral("team/web/needle-site"), 5000);
  QVERIFY2(treeView()->isExpanded(treeView()->currentIndex().parent()),
           "the folders of the match are expanded");
  QVERIFY2(passwordName()->text().isEmpty(), "no exact match: nothing opened");

  // What the user does next is left alone when the tree changes again: a
  // folder collapsed stays so over a reload, and a selection cleared by a
  // click on the empty part is not made again.
  const QString web = QFileInfo(deep).path();
  QVERIFY(waitForQuietTree());
  treeView()->collapse(shownIndexFor(treeView(), web));
  m_window->deselect();
  QVERIFY(!treeView()->currentIndex().isValid());
  const QFileSystemModel *before = &m_window->m_tree->fileSystem();
  // Written behind the tree's back, as a pull does: looking the new entry
  // up in the model would add its row there.
  QFile second(QDir(web).filePath(QStringLiteral("needle-two.gpg")));
  QVERIFY(second.open(QIODevice::WriteOnly));
  second.write("not really encrypted");
  second.close();
  QTRY_VERIFY_WITH_TIMEOUT(&m_window->m_tree->fileSystem() != before, 10000);
  QVERIFY(waitForQuietTree());
  QVERIFY(shownIndexFor(treeView(), web).isValid());
  QVERIFY2(!treeView()->isExpanded(shownIndexFor(treeView(), web)),
           "the collapsed folder is not expanded again");
  QVERIFY2(!treeView()->currentIndex().isValid(),
           "the cleared selection is not made again");

  // A search without a match is still owed its first one: an entry a pull
  // brings into a folder already listed comes with a reload, not as rows.
  m_window->messageAvailable(QStringLiteral("zebra"));
  QVERIFY(waitForQuietTree());
  QVERIFY(!treeView()->currentIndex().isValid());
  const QFileSystemModel *noMatch = &m_window->m_tree->fileSystem();
  QFile third(QDir(web).filePath(QStringLiteral("zebra-crossing.gpg")));
  QVERIFY(third.open(QIODevice::WriteOnly));
  third.write("not really encrypted");
  third.close();
  QTRY_VERIFY_WITH_TIMEOUT(&m_window->m_tree->fileSystem() != noMatch, 10000);
  QTRY_COMPARE_WITH_TIMEOUT(m_window->m_tree->currentFile(true),
                            QStringLiteral("team/web/zebra-crossing"), 5000);
  QVERIFY2(passwordName()->text().isEmpty(), "and is not opened");
#endif
}

/**
 * @brief Settings OK re-applies what the dialog changed without a restart:
 *        the browser font and wrapping, the menu bar, the tray icon, and a
 *        grep mode that is left when content search is switched off.
 */
void tst_mainwindow::configDialogAcceptedReappliesTheSettings() {
#ifdef Q_OS_MACOS
  QSKIP("the menu bar is the system's on macOS");
#else
  rebuildWindow([](AppSettings &s) {
    s.useGrepSearch = true;
    s.useMonospace = false;
    s.noLineWrapping = false;
    s.showMenuBar = false;
  });
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.useMonospace = false;
    s.noLineWrapping = false;
    s.showMenuBar = false;
    s.useGrepSearch = false;
    s.useTrayIcon = false;
    QtPassSettings::save(s);
  });
  auto *grep = m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
  QVERIFY(grep != nullptr);
  grep->setChecked(true);
  QCOMPARE(searchBox()->placeholderText(),
           QStringLiteral("Search content (regex)"));
  {
    // What the user ticks in the dialog: it reads these when it opens.
    AppSettings s = QtPassSettings::load();
    s.useMonospace = true;
    s.noLineWrapping = true;
    s.showMenuBar = true;
    s.useGrepSearch = false;
    s.useTrayIcon = true;
    QtPassSettings::save(s);
  }

  ModalDriver driver([](QWidget *w) {
    if (auto *dialog = qobject_cast<ConfigDialog *>(w)) {
      dialog->accept();
      return;
    }
    answerBox(QMessageBox::Ok)(w);
  });
  auto *config = m_window->findChild<QAction *>(QStringLiteral("actionConfig"));
  QVERIFY(config != nullptr);
  config->trigger();

  QCOMPARE(driver.seen, 1);
  QCOMPARE(browser()->font().styleHint(), QFont::Monospace);
  QCOMPARE(browser()->lineWrapMode(), QTextBrowser::NoWrap);
  QVERIFY2(m_window->menuBar()->isVisibleTo(m_window.data()),
           "the menu bar follows the accepted setting");
  QVERIFY2(!grep->isChecked(), "content search off leaves grep mode");
  QCOMPARE(searchBox()->placeholderText(), QStringLiteral("Search password"));
  QVERIFY2(!grep->isVisibleTo(m_window.data()), "and hides the button");
  // The tray icon is created on the spot, where the desktop offers a tray.
  QCOMPARE(m_window->findChild<TrayIcon *>() != nullptr,
           QSystemTrayIcon::isSystemTrayAvailable());
#endif
}

/**
 * @brief A cancelled Settings dialog reports the cancel and changes nothing
 *        about the window.
 */
void tst_mainwindow::configDialogCancelledChangesNothing() {
  const QTextBrowser::LineWrapMode wrap = browser()->lineWrapMode();
  ModalDriver driver(answerBox(QMessageBox::Cancel));
  QVERIFY2(!m_window->config(), "a rejected dialog is a cancel");
  QCOMPARE(driver.seen, 1);
  QCOMPARE(browser()->lineWrapMode(), wrap);
}

/**
 * @brief Help > About shows the standard box with the program name, the
 *        project link and the licence.
 */
void tst_mainwindow::aboutBoxNamesTheProgramAndLicence() {
  ModalDriver driver(answerBox(QMessageBox::Ok));
  auto *about = m_window->findChild<QAction *>(QStringLiteral("actionAbout"));
  QVERIFY(about != nullptr);
  about->trigger();
#ifdef Q_OS_MACOS
  // QMessageBox::about() show()s its box on macOS instead of exec()ing it, so
  // it is never the active modal widget the driver watches for.
  QPointer<QMessageBox> box;
  QTRY_VERIFY([&box]() {
    for (QWidget *top : QApplication::topLevelWidgets()) {
      auto *candidate = qobject_cast<QMessageBox *>(top);
      if (candidate != nullptr && candidate->isVisible()) {
        box = candidate;
        return true;
      }
    }
    return false;
  }());
  const QString text = box->text();
  box->close();
#else
  QCOMPARE(driver.seen, 1);
  QCOMPARE(driver.boxTitles, QStringList{QStringLiteral("About QtPass")});
  const QString text = driver.boxTexts.value(0);
#endif
  QVERIFY2(text.contains(QStringLiteral("QtPass ")), qPrintable(text));
  QVERIFY2(text.contains(QStringLiteral("qtpass.org")), qPrintable(text));
  QVERIFY2(text.contains(QStringLiteral("GNU GPL")), qPrintable(text));
  QVERIFY2(text.contains(QString::number(QDate::currentDate().year())),
           qPrintable(text));
}

/**
 * @brief With profiles configured the profile box lists them, the active
 *        one selected, and picking another switches the store the tree
 *        shows and the settings point at.
 */
void tst_mainwindow::profilesFillTheBoxAndSwitchTheStore() {
  QTemporaryDir other;
  QVERIFY(other.isValid());
  const QString otherStore = QDir::cleanPath(other.path());
  {
    QFile gpgId(QDir(otherStore).filePath(QStringLiteral(".gpg-id")));
    QVERIFY(gpgId.open(QIODevice::WriteOnly));
    gpgId.write("0000000000000000\n");
  }
  const QString mainStore = QDir::cleanPath(m_storeDir.path());
  Profiles profiles;
  Profile mainProfile;
  mainProfile.path = mainStore;
  Profile otherProfile;
  otherProfile.path = otherStore;
  otherProfile.useGit = false;
  profiles.insert(QStringLiteral("main"), mainProfile);
  profiles.insert(QStringLiteral("other"), otherProfile);
  QtPassSettings::setProfiles(profiles);
  rebuildWindow(
      [](AppSettings &s) { s.activeProfile = QStringLiteral("main"); });
  const auto restore = qScopeGuard([this] {
    m_window.reset();
    QtPassSettings::setProfiles({});
    AppSettings s = QtPassSettings::load();
    s.activeProfile.clear();
    s.passStore = QDir::cleanPath(m_storeDir.path());
    QtPassSettings::save(s);
  });

  auto *box = m_window->findChild<QComboBox *>(QStringLiteral("profileBox"));
  auto *widget =
      m_window->findChild<QWidget *>(QStringLiteral("profileWidget"));
  QVERIFY(box != nullptr && widget != nullptr);
  QVERIFY2(widget->isVisibleTo(m_window.data()),
           "the profile row shows once profiles exist");
  QVERIFY(box->isEnabled());
  QCOMPARE(box->count(), 2);
  QCOMPARE(box->itemText(0), QStringLiteral("main"));
  QCOMPARE(box->itemText(1), QStringLiteral("other"));
  QCOMPARE(box->currentText(), QStringLiteral("main"));

  passwordName()->setText(QStringLiteral("stale"));
  box->setCurrentText(QStringLiteral("other"));
  QCOMPARE(m_window->statusBar()->currentMessage(),
           QStringLiteral("Profile changed to other"));
  const AppSettings after = QtPassSettings::load();
  QCOMPARE(QDir::cleanPath(after.passStore), otherStore);
  QCOMPARE(after.activeProfile, QStringLiteral("other"));
  QVERIFY2(!QtPassSettings::loadEffective().useGit,
           "the profile's own Git flag applies while it is active");
  QVERIFY2(passwordName()->text().isEmpty(), "the switch deselects");
  auto *proxy = qobject_cast<QSortFilterProxyModel *>(treeView()->model());
  auto *fs = qobject_cast<QFileSystemModel *>(proxy->sourceModel());
  QCOMPARE(QDir::cleanPath(fs->rootPath()), otherStore);

  // The handler ignores the profile that is already active (the box does
  // not even emit for it, so call the slot as the box would).
  m_window->statusBar()->clearMessage();
  passwordName()->setText(QStringLiteral("kept"));
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_profileBox_currentTextChanged", Qt::DirectConnection,
      Q_ARG(QString, QStringLiteral("other"))));
  QVERIFY(m_window->statusBar()->currentMessage().isEmpty());
  QCOMPARE(passwordName()->text(), QStringLiteral("kept"));
}

/**
 * @brief A profile's own Git flags apply while it is active and are not
 *        written over the Git page's values, which every profile without
 *        flags of its own falls back to (scan finding ANT-2026-VB865RAT).
 */
void tst_mainwindow::profileGitFlagsDoNotReplaceTheGitPage() {
  QTemporaryDir other;
  QVERIFY(other.isValid());
  const QString otherStore = QDir::cleanPath(other.path());
  const QString mainStore = QDir::cleanPath(m_storeDir.path());
  Profiles profiles;
  Profile privateProfile;
  privateProfile.path = mainStore;
  Profile team;
  team.path = otherStore;
  team.useGit = true;
  team.autoPush = true;
  team.autoPull = true;
  profiles.insert(QStringLiteral("private"), privateProfile);
  profiles.insert(QStringLiteral("team"), team);
  QtPassSettings::setProfiles(profiles);
  rebuildWindow([](AppSettings &s) {
    s.activeProfile = QStringLiteral("private");
    s.useGit = false;
    s.autoPush = false;
    s.autoPull = false;
  });
  const auto restore = qScopeGuard([this] {
    m_window.reset();
    QtPassSettings::setProfiles({});
    AppSettings s = QtPassSettings::load();
    s.activeProfile.clear();
    s.useGit = false;
    s.autoPush = false;
    s.autoPull = false;
    s.passStore = QDir::cleanPath(m_storeDir.path());
    QtPassSettings::save(s);
  });
  auto *box = m_window->findChild<QComboBox *>(QStringLiteral("profileBox"));
  QVERIFY(box != nullptr);

  box->setCurrentText(QStringLiteral("team"));
  QCOMPARE(QtPassSettings::load().activeProfile, QStringLiteral("team"));
  const AppSettings inTeam = QtPassSettings::loadEffective();
  QVERIFY(inTeam.useGit && inTeam.autoPush && inTeam.autoPull);
  QVERIFY(QtPassSettings::isAutoPush());
  const AppSettings page = QtPassSettings::load();
  QVERIFY2(!page.useGit && !page.autoPush && !page.autoPull,
           "the Git page keeps its own values while team is active");

  box->setCurrentText(QStringLiteral("private"));
  const AppSettings back = QtPassSettings::loadEffective();
  QVERIFY2(!back.useGit && !back.autoPush && !back.autoPull,
           "private falls back to the Git page, untouched by team");
  QVERIFY(!QtPassSettings::isAutoPush());
}

/**
 * @brief Re-encrypt hands the backend the active profile's own Git flags,
 *        not the Git page's. The backend keeps the settings it is handed:
 *        with the Git page's (Git off) it committed and pushed nothing for
 *        the rest of the session, so a recipient removed afterwards stayed
 *        on the shared list.
 */
void tst_mainwindow::reencryptKeepsTheProfilesGitFlags() {
  QTemporaryDir other;
  QVERIFY(other.isValid());
  const QString otherStore = QDir::cleanPath(other.path());
  QVERIFY(QDir(otherStore).mkpath(QStringLiteral("folder")));
  Profiles profiles;
  Profile privateProfile;
  privateProfile.path = QDir::cleanPath(m_storeDir.path());
  Profile team;
  team.path = otherStore;
  team.useGit = true;
  team.autoPush = true;
  team.autoPull = false;
  profiles.insert(QStringLiteral("private"), privateProfile);
  profiles.insert(QStringLiteral("team"), team);
  QtPassSettings::setProfiles(profiles);
  const QString gitBefore = QtPassSettings::load().gitExecutable;
  rebuildWindow([](AppSettings &s) {
    s.usePass = false;
    s.activeProfile = QStringLiteral("private");
    s.useGit = false;
    s.autoPush = false;
    s.autoPull = false;
    if (s.gitExecutable.isEmpty()) {
      s.gitExecutable = QStringLiteral("git");
    }
  });
  const auto restore = qScopeGuard([this, gitBefore] {
    m_window.reset();
    QtPassSettings::setProfiles({});
    AppSettings s = QtPassSettings::load();
    s.activeProfile.clear();
    s.useGit = false;
    s.autoPush = false;
    s.autoPull = false;
    s.gitExecutable = gitBefore;
    s.passStore = QDir::cleanPath(m_storeDir.path());
    QtPassSettings::save(s);
  });
  // Switched to by hand: a window does not start on a store without a
  // recipient list.
  auto *box = m_window->findChild<QComboBox *>(QStringLiteral("profileBox"));
  QVERIFY(box != nullptr);
  box->setCurrentText(QStringLiteral("team"));
  QCOMPARE(QDir::cleanPath(QtPassSettings::load().passStore), otherStore);
  ImitatePass *backend = QtPassSettings::getImitatePass();
  QVERIFY(QtPassSettings::getPass() == backend);
  QVERIFY2(backend->gitConfigured(),
           "the backend starts with the profile's own Git flag");

  // A folder without a recipient list: the run ends at once, after the
  // backend took the settings.
  QSignalSpy ended(backend, &ImitatePass::endReencryptPath);
  {
    ModalDriver driver(answerBox(QMessageBox::Yes));
    m_window->reencryptPath(otherStore + QStringLiteral("/folder"));
    QTRY_VERIFY_WITH_TIMEOUT(!ended.isEmpty(), 20000);
  }
  QTRY_VERIFY_WITH_TIMEOUT(backend->isIdle(), 20000);
  QVERIFY2(backend->gitConfigured(),
           "Re-encrypt left the backend on the Git page's flags");
  QVERIFY2(!QtPassSettings::load().useGit, "the Git page keeps its own value");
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
  {
    ModalDriver driver(answerBox(QMessageBox::No));
    QTimer::singleShot(0, stop, &QPushButton::click);
    QTRY_COMPARE_WITH_TIMEOUT(driver.seen, 1, 5000);
    QVERIFY2(driver.boxTexts.value(0).contains(QStringLiteral("git pull")),
             qPrintable(driver.boxTexts.value(0)));
  }
  QTest::qWait(300);
  QVERIFY2(!backend->isIdle(), "No stops nothing");
  QVERIFY(stop->isVisibleTo(m_window.data()));
  QElapsedTimer timer;
  timer.start();
  {
    ModalDriver driver(answerBox(QMessageBox::Yes));
    QTimer::singleShot(0, stop, &QPushButton::click);
    QTRY_COMPARE_WITH_TIMEOUT(driver.seen, 1, 5000);
  }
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
  {
    ModalDriver driver(answerBox(QMessageBox::No));
    stop->click();
    QTRY_VERIFY_WITH_TIMEOUT(backend->isIdle(), 10000);
    QCOMPARE(driver.seen, 0);
  }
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
  {
    ModalDriver driver([](QWidget *w) {
      if (auto *box = qobject_cast<QMessageBox *>(w)) {
        QTimer::singleShot(2000, box,
                           [box]() { box->button(QMessageBox::Yes)->click(); });
      }
    });
    QTimer::singleShot(0, stop, &QPushButton::click);
    QTRY_COMPARE_WITH_TIMEOUT(driver.seen, 1, 5000);
    QTRY_VERIFY_WITH_TIMEOUT(QApplication::activeModalWidget() == nullptr,
                             5000);
  }
  QVERIFY(backend->runningSerial() != first);
  QTest::qWait(300);
  QVERIFY2(!backend->isIdle(), "the second pull was not asked about");
  QCOMPARE(backend->runningProcess(), Enums::GIT_PULL);
  QVERIFY(stop->isVisibleTo(m_window.data()));
  {
    ModalDriver driver(answerBox(QMessageBox::Yes));
    QTimer::singleShot(0, stop, &QPushButton::click);
    QTRY_COMPARE_WITH_TIMEOUT(driver.seen, 1, 5000);
  }
  QTRY_VERIFY_WITH_TIMEOUT(backend->isIdle(), 10000);
  m_window->m_uiWatchdog.setInterval(MainWindow::UiWatchdogMs);
#endif
}

/**
 * @brief The profile box is disabled with the rest of the interface while
 *        an operation runs, so no switch can change the store under queued
 *        work (#2071), and enabled again with it, if there is more than one
 *        profile to pick.
 */
void tst_mainwindow::profileBoxIsDisabledWhileAnOperationRuns() {
  QTemporaryDir other;
  QVERIFY(other.isValid());
  Profiles profiles;
  Profile mainProfile;
  mainProfile.path = QDir::cleanPath(m_storeDir.path());
  Profile otherProfile;
  otherProfile.path = QDir::cleanPath(other.path());
  profiles.insert(QStringLiteral("main"), mainProfile);
  profiles.insert(QStringLiteral("other"), otherProfile);
  QtPassSettings::setProfiles(profiles);
  rebuildWindow(
      [](AppSettings &s) { s.activeProfile = QStringLiteral("main"); });
  const auto restore = qScopeGuard([this] {
    m_window.reset();
    QtPassSettings::setProfiles({});
    AppSettings s = QtPassSettings::load();
    s.activeProfile.clear();
    s.passStore = QDir::cleanPath(m_storeDir.path());
    QtPassSettings::save(s);
  });
  auto *box = m_window->findChild<QComboBox *>(QStringLiteral("profileBox"));
  QVERIFY(box != nullptr);
  QVERIFY(box->isEnabled());

  // An operation starts: the box goes with the rest.
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "executeWrapperStarted",
                                    Qt::DirectConnection));
  QVERIFY2(!box->isEnabled(), "no profile switch while an operation runs");
  QVERIFY(!treeView()->isEnabled());

  m_window->setUiElementsEnabled(true);
  QVERIFY2(box->isEnabled(), "back once the operation is done");

  // Refilling the box (after Settings) is no switch, even when the first
  // item added is another profile than the active one.
  {
    AppSettings s = QtPassSettings::load();
    s.activeProfile = QStringLiteral("other");
    QtPassSettings::save(s);
  }
  m_window->statusBar()->clearMessage();
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "updateProfileBox",
                                    Qt::DirectConnection));
  QCOMPARE(box->currentText(), QStringLiteral("other"));
  QCOMPARE(QtPassSettings::load().activeProfile, QStringLiteral("other"));
  QCOMPARE(m_window->statusBar()->currentMessage(), QString());
  {
    AppSettings s = QtPassSettings::load();
    s.activeProfile = QStringLiteral("main");
    QtPassSettings::save(s);
  }
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "updateProfileBox",
                                    Qt::DirectConnection));
  QCOMPARE(box->currentText(), QStringLiteral("main"));

  // Settings removed the active profile (it clears activeProfile and leaves
  // the store as it was): the refill switches to the profile the box then
  // shows, settings and store included, not just the box.
  {
    Profiles left;
    left.insert(QStringLiteral("other"), otherProfile);
    QtPassSettings::setProfiles(left);
    AppSettings s = QtPassSettings::load();
    s.activeProfile.clear();
    QtPassSettings::save(s);
  }
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "updateProfileBox",
                                    Qt::DirectConnection));
  QCOMPARE(box->currentText(), QStringLiteral("other"));
  QCOMPARE(QtPassSettings::load().activeProfile, QStringLiteral("other"));
  QCOMPARE(QDir::cleanPath(QtPassSettings::load().passStore),
           QDir::cleanPath(otherProfile.path));
  // Back to both, main active, for what follows.
  QtPassSettings::setProfiles(profiles);
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "updateProfileBox",
                                    Qt::DirectConnection));
  box->setCurrentText(QStringLiteral("main"));
  QCOMPARE(QtPassSettings::load().activeProfile, QStringLiteral("main"));

  // The watchdog releases the interface while a slow git still runs: the
  // box waits for the backend, and comes back when its queue is done.
#ifndef Q_OS_WIN
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  const QString slowGit =
      QDir(scratch.path()).filePath(QStringLiteral("slow-git"));
  {
    QFile f(slowGit);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\nsleep 1\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  Pass *backend = QtPassSettings::getPass();
  AppSettings busy = QtPassSettings::load();
  busy.useGit = true;
  busy.gitExecutable = slowGit;
  backend->init(busy);
  const auto reinit =
      qScopeGuard([backend] { backend->init(QtPassSettings::load()); });
  backend->GitPull();
  QVERIFY(!backend->isIdle());
  QTRY_VERIFY_WITH_TIMEOUT(!box->isEnabled(), 5000);
  m_window->setUiElementsEnabled(true); // as the watchdog does
  QVERIFY(treeView()->isEnabled());
  QVERIFY2(!box->isEnabled(), "no switch while git still runs");
  QTRY_VERIFY_WITH_TIMEOUT(backend->isIdle(), 10000);
  QTRY_VERIFY_WITH_TIMEOUT(box->isEnabled(), 5000);

  // Settings switch stores too: refused the same way while git runs, so
  // nothing still queued runs in the store picked there.
  backend->init(busy);
  backend->GitPull();
  QVERIFY(!QtPassSettings::backendsIdle());
  m_window->setUiElementsEnabled(true); // as the watchdog does
  auto *settings =
      m_window->findChild<QAction *>(QStringLiteral("actionConfig"));
  QVERIFY(settings != nullptr && settings->isEnabled());
  {
    ModalDriver driver(
        [](QWidget *w) { QMetaObject::invokeMethod(w, "close"); });
    settings->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(driver.seen, 1, 5000);
    // The text, not the title: macOS ignores a message box's title.
    QVERIFY2(driver.boxTexts.value(0).contains(
                 QStringLiteral("still running or waiting")),
             qPrintable(driver.seenClasses.join(',')));
  }
  QTRY_VERIFY_WITH_TIMEOUT(backend->isIdle(), 10000);
  backend->init(QtPassSettings::load());
  {
    // Idle again: Settings open as before.
    ModalDriver driver(
        [](QWidget *w) { QMetaObject::invokeMethod(w, "close"); });
    settings->trigger();
    QTRY_COMPARE_WITH_TIMEOUT(driver.seen, 1, 5000);
    QCOMPARE(driver.seenClasses.value(0), QStringLiteral("ConfigDialog"));
  }
#endif

  // A content search runs outside the queue: switching leaves grep mode,
  // which cancels it, so no results of the old store are shown.
  auto *grep = m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
  QVERIFY(grep != nullptr);
  grep->setChecked(true);
  box->setCurrentText(QStringLiteral("other"));
  QCOMPARE(QtPassSettings::load().activeProfile, QStringLiteral("other"));
  QVERIFY2(!grep->isChecked(), "the switch left grep mode");
  box->setCurrentText(QStringLiteral("main"));
  QCOMPARE(QtPassSettings::load().activeProfile, QStringLiteral("main"));

  // With a single profile there is nothing to pick, enabled or not.
  profiles.remove(QStringLiteral("other"));
  QtPassSettings::setProfiles(profiles);
  rebuildWindow(
      [](AppSettings &s) { s.activeProfile = QStringLiteral("main"); });
  box = m_window->findChild<QComboBox *>(QStringLiteral("profileBox"));
  QVERIFY(box != nullptr);
  m_window->setUiElementsEnabled(false);
  m_window->setUiElementsEnabled(true);
  QVERIFY(!box->isEnabled());
}

/**
 * @brief restoreWindow() creates the tray icon when the setting asks for
 *        one and drops it again when it does not; where no system tray is
 *        available the icon is released straight away. "Start minimized"
 *        hides the window a moment later, but only into a tray icon.
 */
void tst_mainwindow::trayIconFollowsTheSetting() {
  const bool trayAvailable = QSystemTrayIcon::isSystemTrayAvailable();
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  {
    AppSettings s = QtPassSettings::load();
    s.useTrayIcon = true;
    s.startMinimized = true;
    QtPassSettings::save(s);
  }
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.useTrayIcon = false;
    s.startMinimized = false;
    QtPassSettings::save(s);
  });

  m_window->restoreWindow();
  auto *tray = m_window->findChild<TrayIcon *>();
  QCOMPARE(tray != nullptr, trayAvailable);
  if (trayAvailable) {
    QTRY_VERIFY2_WITH_TIMEOUT(!m_window->isVisible(), "start minimized hides",
                              2000);
  } else {
    // Nothing would bring a hidden window back.
    QTest::qWait(100);
    QVERIFY2(m_window->isVisible(),
             "without a system tray, start minimized must not hide");
  }

  {
    AppSettings s = QtPassSettings::load();
    s.useTrayIcon = false;
    QtPassSettings::save(s);
  }
  m_window->restoreWindow();
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY2(m_window->findChild<TrayIcon *>() == nullptr,
           "the tray icon goes when the setting is switched off");
}

/**
 * @brief Keys the window handles itself: Escape empties the search box,
 *        Return opens the current entry, Delete with nothing selected asks
 *        nothing (it used to be able to delete the whole store, #556).
 */
void tst_mainwindow::keyPressesReachTheWindow() {
  ShowAnswers answers;
  searchBox()->setText(QStringLiteral("typed"));
  QKeyEvent escape(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
  QApplication::sendEvent(m_window.data(), &escape);
  QVERIFY2(searchBox()->text().isEmpty(), "Escape clears the search box");

  treeView()->setCurrentIndex(QModelIndex());
  int dialogs = 0;
  ModalDriver driver([&dialogs](QWidget *w) {
    ++dialogs;
    answerBox(QMessageBox::No)(w);
  });
  QKeyEvent del(QEvent::KeyPress, Qt::Key_Delete, Qt::NoModifier);
  QApplication::sendEvent(m_window.data(), &del);
  QTest::qWait(100);
  QCOMPARE(dialogs, 0);

  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("return-me")));
  QKeyEvent ret(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
  QApplication::sendEvent(m_window.data(), &ret);
  QCOMPARE(passwordName()->text(), QStringLiteral("return-me"));
  QVERIFY2(answers.waitFor(1), "Return's own decrypt must come back");
}

/**
 * @brief Arrow down in the search box hands the focus to the tree, so the
 *        keyboard goes on to the filtered entries.
 */
void tst_mainwindow::downArrowInTheSearchBoxMovesToTheTree() {
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  searchBox()->setFocus();
  QCOMPARE(m_window->focusWidget(), searchBox());

  QKeyEvent down(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
  QApplication::sendEvent(searchBox(), &down);
  QCOMPARE(m_window->focusWidget(), treeView());
}

/**
 * @brief Return in the search box ends there. QLineEdit leaves the key
 *        unaccepted, so the window's own Return opened the tree's current
 *        entry as well: in content search an entry nobody asked for (back in
 *        clear after the panel autoclear), on an empty box too, and by name
 *        the first hit a second time.
 */
void tst_mainwindow::returnInTheSearchBoxEndsThere() {
  rebuildWindow([](AppSettings &s) { s.useGrepSearch = true; });
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.useGrepSearch = false;
    QtPassSettings::save(s);
  });
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  QVERIFY(
      selectEntry(m_window.data(), m_storeDir.path(), QStringLiteral("bank")));
  // The label as nothing opened it; no Return below may change it.
  const QString unopened = passwordName()->text();
  QVERIFY(unopened != QStringLiteral("bank"));
  auto *grep = m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
  QVERIFY(grep != nullptr);
  grep->setChecked(true);
  const auto pressReturn = [this] {
    QKeyEvent ret(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(searchBox(), &ret);
  };

  QSignalSpy searched(QtPassSettings::getPass(), &Pass::finishedGrep);
  searchBox()->setText(QStringLiteral("ssid"));
  pressReturn();
  QVERIFY2(searched.count() == 1 || searched.wait(10000),
           "Return runs the content search");
  QCOMPARE(passwordName()->text(), unopened);

  // An empty box ends the content search, and opens nothing either.
  searchBox()->clear();
  pressReturn();
  QCOMPARE(passwordName()->text(), unopened);

  // By name, Return opens the first hit, and decrypts it once.
  grep->setChecked(false);
  QSignalSpy shown(QtPassSettings::getPass(), &Pass::finishedShow);
  QSignalSpy failed(QtPassSettings::getPass(), &Pass::processErrorExit);
  searchBox()->setText(QStringLiteral("bank"));
  pressReturn();
  QCOMPARE(passwordName()->text(), QStringLiteral("bank"));
  QTRY_VERIFY_WITH_TIMEOUT(shown.count() + failed.count() >= 1, 10000);
  QTest::qWait(300);
  QCOMPARE(shown.count() + failed.count(), 1);
}

/**
 * @brief While content search results hide the tree, Return on a result
 *        opens that result. It opened the hidden tree's current entry.
 */
void tst_mainwindow::returnOnAContentSearchResultOpensIt() {
  rebuildWindow([](AppSettings &s) { s.useGrepSearch = true; });
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.useGrepSearch = false;
    QtPassSettings::save(s);
  });
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  m_window->activateWindow();
  QVERIFY(QTest::qWaitForWindowActive(m_window.data()));
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(),
                   QStringLiteral("guest-wifi")));
  QVERIFY(
      selectEntry(m_window.data(), m_storeDir.path(), QStringLiteral("bank")));
  auto *grep = m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
  auto *results =
      m_window->findChild<QTreeWidget *>(QStringLiteral("grepResultsList"));
  QVERIFY(grep != nullptr && results != nullptr);
  grep->setChecked(true);
  // What a finished content search leaves: the results list over the tree.
  auto *result = new QTreeWidgetItem(results);
  result->setText(0, QStringLiteral("guest-wifi"));
  result->setData(0, Qt::UserRole, QStringLiteral("guest-wifi"));
  results->setVisible(true);
  treeView()->setVisible(false);
  results->setCurrentItem(result);
  results->setFocus();
  QTRY_VERIFY(results->hasFocus());

  QKeyEvent ret(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
  QApplication::sendEvent(results, &ret);
  QCOMPARE(passwordName()->text(), QStringLiteral("guest-wifi"));
  QVERIFY(!treeView()->isHidden());
}

/**
 * @brief Giving up on a content search stops it: emptying the box and
 *        pressing Return, releasing the content search button, or the panel
 *        autoclear leaving content search. Each only reset the window's
 *        flags, while the search went on decrypting the rest of the store,
 *        one unseen gpg at a time, and its result was dropped at the end.
 */
void tst_mainwindow::cancellingAContentSearchStopsIt() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  // The first decrypt of a search matches at once; every later one takes
  // half a minute, as a slow entry can.
  const QString gpg = scratch.filePath(QStringLiteral("gpg"));
  const QString answered = scratch.filePath(QStringLiteral("answered"));
  {
    QFile script(gpg);
    QVERIFY(script.open(QIODevice::WriteOnly));
    script.write(QStringLiteral("#!/bin/sh\n"
                                "case \" $* \" in *\" -d \"*)\n"
                                "  [ -e '%1' ] && exec sleep 30\n"
                                "  : > '%1'; echo 'login: yes' ;;\n"
                                "esac\n"
                                "exit 0\n")
                     .arg(answered)
                     .toUtf8());
    script.close();
    QVERIFY(QFile::setPermissions(gpg, QFile::ReadOwner | QFile::WriteOwner |
                                           QFile::ExeOwner));
  }
  rebuildWindow([&gpg](AppSettings &s) {
    s.gpgExecutable = gpg;
    s.useGit = false;
    s.useGrepSearch = true;
  });
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.useGrepSearch = false;
    QtPassSettings::save(s);
  });
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  // Two entries at least: one answered at once, one the search waits on.
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(), QStringLiteral("slow")));
  QVERIFY(
      addEntry(m_window.data(), m_storeDir.path(), QStringLiteral("quick")));
  auto *grep = m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
  auto *results =
      m_window->findChild<QTreeWidget *>(QStringLiteral("grepResultsList"));
  QVERIFY(grep != nullptr && results != nullptr);
  QSignalSpy finished(QtPassSettings::getPass(), &Pass::finishedGrep);
  const auto search = [&] {
    QFile::remove(answered);
    finished.clear();
    grep->setChecked(true);
    searchBox()->setText(QStringLiteral("login"));
    QVERIFY(QMetaObject::invokeMethod(
        m_window.data(), "on_lineEdit_returnPressed", Qt::DirectConnection));
    QTest::qWait(300);
    QVERIFY2(finished.isEmpty(), "the search is still decrypting");
  };

  search();
  searchBox()->clear();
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

  // Content search entered again before the stopped search reports: its
  // partial match must not appear under the empty search box.
  search();
  results->setVisible(true);
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "clearPanel",
                                    Qt::DirectConnection, Q_ARG(bool, false)));
  grep->setChecked(true);
  QVERIFY2(finished.count() == 1 || finished.wait(5000),
           "the search was stopped");
  QTest::qWait(50);
  QCOMPARE(results->topLevelItemCount(), 0);
  QVERIFY(!results->isVisible());

  // Settings accepted while the search runs: it searched the store open
  // before, so it is stopped and its partial match is not listed.
  search();
  {
    ModalDriver driver([](QWidget *w) {
      if (auto *dialog = qobject_cast<ConfigDialog *>(w)) {
        dialog->accept();
        return;
      }
      answerBox(QMessageBox::Ok)(w);
    });
    QVERIFY(m_window->config());
  }
  QVERIFY2(finished.count() == 1 || finished.wait(5000),
           "accepting Settings stops the search");
  QTest::qWait(50);
  QCOMPARE(results->topLevelItemCount(), 0);
  QVERIFY(!results->isVisible());
#endif
}

/**
 * @brief The browser's context menu is reparented to the main window, so a
 *        stylesheet on the browser cannot leak into it.
 */
void tst_mainwindow::browserContextMenuBelongsToTheWindow() {
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  QWidget *menuParent = nullptr;
  bool wasMenu = false;
  ModalDriver driver([&](QWidget *w) {
    wasMenu = qobject_cast<QMenu *>(w) != nullptr;
    menuParent = w->parentWidget();
    w->close();
  });
  emit browser() -> customContextMenuRequested(QPoint(5, 5));
  QCOMPARE(driver.seen, 1);
  QVERIFY(wasMenu);
  QCOMPARE(menuParent, m_window.data());
}

namespace {
/// The texts of a menu's actions, separators as "-".
auto actionTexts(QMenu *menu) -> QStringList {
  QStringList texts;
  for (QAction *action : menu->actions()) {
    texts << (action->isSeparator() ? QStringLiteral("-") : action->text());
  }
  return texts;
}

auto actionByText(QMenu *menu, const QString &text) -> QAction * {
  for (QAction *action : menu->actions()) {
    if (action->text() == text) {
      return action;
    }
  }
  return nullptr;
}
} // namespace

/**
 * @brief Right-clicking empty space in the tree offers the folder actions
 *        for the store root and no entry actions; "Open folder" hands the
 *        store to the file manager.
 */
void tst_mainwindow::contextMenuOnEmptySpaceOffersFolderActions() {
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  // An impossible filter empties the tree, so any point is empty space.
  searchBox()->setText(QStringLiteral("no-such-entry-anywhere"));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onTimeoutSearch",
                                    Qt::DirectConnection));
  auto *del = m_window->findChild<QAction *>(QStringLiteral("actionDelete"));
  del->setEnabled(true);

  UrlCatcher catcher;
  QDesktopServices::setUrlHandler(QStringLiteral("file"), &catcher, "catchUrl");
  const auto restore = qScopeGuard(
      [] { QDesktopServices::unsetUrlHandler(QStringLiteral("file")); });

  QStringList texts;
  ModalDriver driver([&texts](QWidget *w) {
    auto *menu = qobject_cast<QMenu *>(w);
    if (menu == nullptr) {
      w->close();
      return;
    }
    texts = actionTexts(menu);
    if (QAction *open = actionByText(
            menu, QStringLiteral("Open folder with file manager"))) {
      open->trigger();
    }
    menu->close();
  });
  emit treeView() -> customContextMenuRequested(QPoint(10, 10));
  QCOMPARE(driver.seen, 1);
  QCOMPARE(texts, (QStringList{QStringLiteral("Open folder with file manager"),
                               QStringLiteral("Add folder"),
                               QStringLiteral("Add password"),
                               QStringLiteral("Users")}));
  QVERIFY2(!del->isEnabled(), "nothing is selected, nothing to delete");
  QCOMPARE(catcher.urls.size(), 1);
  QCOMPARE(QDir::cleanPath(catcher.urls.first().toLocalFile()),
           QDir::cleanPath(m_storeDir.path()));
}

/**
 * @brief Right-clicking an entry offers Edit, Rename password and Delete,
 *        and nothing meant for folders.
 */
void tst_mainwindow::contextMenuOnAPasswordOffersEditRenameDelete() {
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("menu-entry")));
  searchBox()->setText(QStringLiteral("menu-entry"));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onTimeoutSearch",
                                    Qt::DirectConnection));
  auto *tree = treeView();
  QTRY_VERIFY(tree->currentIndex().isValid());
  const QPoint pos = tree->visualRect(tree->currentIndex()).center();
  QVERIFY(tree->indexAt(pos) == tree->currentIndex());

  QStringList texts;
  ModalDriver driver([&texts](QWidget *w) {
    if (auto *menu = qobject_cast<QMenu *>(w)) {
      texts = actionTexts(menu);
    }
    w->close();
  });
  emit tree->customContextMenuRequested(pos);
  QCOMPARE(driver.seen, 1);
  QCOMPARE(texts, (QStringList{QStringLiteral("Edit"), QStringLiteral("-"),
                               QStringLiteral("Rename password"),
                               QStringLiteral("Delete")}));
}

/**
 * @brief Right-clicking a folder offers the folder actions, Rename folder,
 *        Delete and a Share submenu whose entries are enabled when a .gpg-id
 *        and gpg are at hand; "What is this?" explains sharing.
 */
void tst_mainwindow::contextMenuOnAFolderOffersSharing() {
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  QVERIFY(QDir(m_storeDir.path()).mkpath(QStringLiteral("shared-folder")));
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("shared-folder/inside")));
  QVERIFY(selectPath(
      QDir(m_storeDir.path()).filePath(QStringLiteral("shared-folder"))));
  searchBox()->setText(QStringLiteral("shared-folder"));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onTimeoutSearch",
                                    Qt::DirectConnection));
  QVERIFY(selectPath(
      QDir(m_storeDir.path()).filePath(QStringLiteral("shared-folder"))));
  auto *tree = treeView();
  const QPoint pos = tree->visualRect(tree->currentIndex()).center();
  QVERIFY(tree->indexAt(pos) == tree->currentIndex());

  QStringList texts;
  QStringList shareTexts;
  QList<bool> shareEnabled;
  ModalDriver driver([&](QWidget *w) {
    auto *menu = qobject_cast<QMenu *>(w);
    if (menu == nullptr) {
      answerBox(QMessageBox::Ok)(w);
      return;
    }
    texts = actionTexts(menu);
    QPointer<QMenu> keep(menu);
    if (QAction *share = actionByText(menu, QStringLiteral("Share"))) {
      QMenu *sub = share->menu();
      shareTexts = actionTexts(sub);
      for (QAction *action : sub->actions()) {
        shareEnabled << action->isEnabled();
      }
      if (QAction *help = actionByText(sub, QStringLiteral("What is this?"))) {
        help->trigger(); // opens a box; the driver answers it from a tick
      }
    }
    if (keep) {
      keep->close();
    }
  });
  emit tree->customContextMenuRequested(pos);
  QCOMPARE(texts,
           (QStringList{QStringLiteral("Open folder with file manager"),
                        QStringLiteral("Add folder"),
                        QStringLiteral("Add password"), QStringLiteral("Users"),
                        QStringLiteral("-"), QStringLiteral("Rename folder"),
                        QStringLiteral("Delete"), QStringLiteral("Share")}));
  QCOMPARE(shareTexts, (QStringList{QStringLiteral("Re-encrypt all passwords"),
                                    QStringLiteral("Export my public key..."),
                                    QStringLiteral("Add recipient..."),
                                    QStringLiteral("What is this?")}));
  QCOMPARE(shareEnabled, (QList<bool>{true, true, true, true}));
  QCOMPARE(driver.seen, 2);
  COMPARE_BOX_TITLES(driver.boxTitles,
                     QStringList{QStringLiteral("Sharing passwords with GPG")});
  QVERIFY2(driver.boxTexts.value(0).contains(
               QStringLiteral("Export your public key")),
           qPrintable(driver.boxTexts.value(0)));
}

/**
 * @brief A tree menu opened on a folder that is then removed on disk closes
 *        once the tree has listed the store again: nothing is current any
 *        more, and Add password, Add folder, Users and Rename folder would
 *        act on the store root instead (Henk's review of #2409). It waits
 *        for that close rather than timing it: a slow runner may take
 *        seconds to list the store. On macOS the file system model may
 *        remove the row itself and make a neighbour current: then the menu
 *        stays open, its actions refuse (see
 *        aTreeMenuDoesNothingOnceItsEntryIsGone()), and the wait ends there.
 */
void tst_mainwindow::aTreeMenuClosesWhenItsFolderIsGone() {
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  QVERIFY(QDir(m_storeDir.path()).mkpath(QStringLiteral("going-folder")));
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("going-folder/inside")));
  const QString folder =
      QDir(m_storeDir.path()).filePath(QStringLiteral("going-folder"));
  QVERIFY(selectPath(folder));
  auto *tree = treeView();
  const QPoint pos = tree->visualRect(tree->currentIndex()).center();
  QVERIFY(tree->indexAt(pos) == tree->currentIndex());
  // Let the listings settle, so only the removal below asks for a reload:
  // one still building when the folder goes swaps in a list that has it.
  QVERIFY(waitForQuietTree());

  // Not ModalDriver: it closes a menu left open after 3 s, and a slow
  // runner may take that long to list the store again. Only a menu still
  // open after 30 s is closed here, and that fails the test.
  QPointer<QMenu> menu;
  bool forced = false;
  bool handedOn = false;
  QElapsedTimer open;
  QTimer poll;
  poll.setInterval(20);
  connect(&poll, &QTimer::timeout, this, [&]() {
    if (menu.isNull()) {
      menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
      if (!menu.isNull()) {
        open.start();
        QDir(folder).removeRecursively();
      }
    } else if (const QModelIndex now = tree->currentIndex();
               now.isValid() &&
               m_window->m_tree->fileInfo(now).absoluteFilePath() != folder) {
      // Another entry is current: nothing will close the menu, and its
      // actions go by the folder it was opened on.
      handedOn = true;
      menu->close();
    } else if (open.elapsed() > 30000) {
      forced = true;
      menu->close();
    }
  });
  // What the tree was doing when the menu had to be closed: a macOS
  // runner failed this once, and the state tells which step stalled.
  QString stalled;
  connect(&poll, &QTimer::timeout, this, [&]() {
    if (forced && stalled.isEmpty()) {
      const StoreTree *store = m_window->m_tree;
      stalled =
          QStringLiteral("reload queued %1, fresh model %2, still listing "
                         "[%3], current %4, folder exists %5, watched [%6]")
              .arg(store->m_reloadTimer.isActive())
              .arg(store->m_fresh != nullptr)
              .arg(QStringList(store->m_stillListing.values()).join(u','))
              .arg(store->currentFile(false))
              .arg(QFileInfo::exists(folder))
              .arg(store->m_watcher.directories().join(u','));
    }
  });
  poll.start();
  emit tree->customContextMenuRequested(pos);
  poll.stop();
  QVERIFY2(open.isValid(), "the menu opened");
  QVERIFY2(!forced,
           qPrintable(QStringLiteral("the menu closed by itself; ") + stalled));
  if (handedOn) {
    qInfo("another entry became current; the menu was left open");
  }
}

namespace {
/**
 * Open the tree's context menu on the current entry and pick Delete from it
 * after @p meanwhile ran with the menu open. Every question is answered No.
 * Returns the texts of the message boxes seen, or a single "no menu" /
 * "no Delete" when the menu or the action was not there.
 */
auto deleteFromMenuAfter(QTreeView *tree,
                         const std::function<void()> &meanwhile)
    -> QStringList {
  const QPoint pos = tree->visualRect(tree->currentIndex()).center();
  if (tree->indexAt(pos) != tree->currentIndex()) {
    return {QStringLiteral("no menu")};
  }
  bool picked = false;
  const ModalDriver::Handler answerNo = answerBox(QMessageBox::No);
  ModalDriver driver([&](QWidget *w) {
    auto *menu = qobject_cast<QMenu *>(w);
    if (menu == nullptr) {
      answerNo(w);
      return;
    }
    meanwhile();
    if (QAction *del = actionByText(menu, QStringLiteral("Delete"))) {
      picked = true;
      del->trigger();
    }
    menu->close();
  });
  emit tree->customContextMenuRequested(pos);
  if (!picked) {
    return {QStringLiteral("no Delete")};
  }
  return driver.boxTexts;
}
} // namespace

/**
 * @brief An action picked from a tree menu runs on the entry the menu was
 *        opened on, also when another entry became current meanwhile. On
 *        macOS the file system model hands the current index to a neighbour
 *        when it removes a row itself, and Delete would remove that one.
 */
void tst_mainwindow::aTreeMenuActsOnTheEntryItWasOpenedOn() {
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(),
                   QStringLiteral("menu-folder/inside")));
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(),
                   QStringLiteral("menu-neighbour")));
  const QString folder =
      QDir(m_storeDir.path()).filePath(QStringLiteral("menu-folder"));
  const QString neighbour =
      QDir(m_storeDir.path()).filePath(QStringLiteral("menu-neighbour.gpg"));
  QVERIFY(waitForQuietTree());
  QVERIFY(selectPath(folder));
  auto *tree = treeView();

  const QStringList asked = deleteFromMenuAfter(
      tree, [&]() { tree->setCurrentIndex(shownIndexFor(tree, neighbour)); });
  QCOMPARE(asked.size(), 1);
  QVERIFY2(asked.first().contains(QStringLiteral("menu-folder")),
           qPrintable(asked.first()));
  QVERIFY2(!asked.first().contains(QStringLiteral("menu-neighbour")),
           qPrintable(asked.first()));
  QVERIFY(QFileInfo::exists(folder));
  QVERIFY(QFileInfo::exists(neighbour));
}

/**
 * @brief An action picked from a tree menu does nothing when the entry the
 *        menu was opened on is gone and another one is current: no question
 *        about that other entry, and a line in the status bar.
 */
void tst_mainwindow::aTreeMenuDoesNothingOnceItsEntryIsGone() {
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(),
                   QStringLiteral("menu-gone/inside")));
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(),
                   QStringLiteral("menu-stays")));
  const QString folder =
      QDir(m_storeDir.path()).filePath(QStringLiteral("menu-gone"));
  const QString neighbour =
      QDir(m_storeDir.path()).filePath(QStringLiteral("menu-stays.gpg"));
  QVERIFY(waitForQuietTree());
  QVERIFY(selectPath(folder));
  auto *tree = treeView();

  bool removed = false;
  const QStringList asked = deleteFromMenuAfter(tree, [&]() {
    removed = QDir(folder).removeRecursively();
    tree->setCurrentIndex(shownIndexFor(tree, neighbour));
  });
  QVERIFY(removed);
  QVERIFY2(asked.isEmpty(), qPrintable(asked.join(QLatin1Char('|'))));
  QVERIFY(QFileInfo::exists(neighbour));
  QVERIFY2(m_window->statusBar()->currentMessage().contains(
               QStringLiteral("no longer in the list")),
           qPrintable(m_window->statusBar()->currentMessage()));

  // The same while the tree still has the removed folder current: the
  // reload that drops it comes later.
  QVERIFY(addEntry(m_window.data(), m_storeDir.path(),
                   QStringLiteral("menu-gone-current/inside")));
  const QString stillCurrent =
      QDir(m_storeDir.path()).filePath(QStringLiteral("menu-gone-current"));
  QVERIFY(waitForQuietTree());
  QVERIFY(selectPath(stillCurrent));
  m_window->statusBar()->clearMessage();
  removed = false;
  const QStringList askedAgain = deleteFromMenuAfter(
      tree, [&]() { removed = QDir(stillCurrent).removeRecursively(); });
  QVERIFY(removed);
  QVERIFY2(askedAgain.isEmpty(), qPrintable(askedAgain.join(QLatin1Char('|'))));
  QVERIFY2(m_window->statusBar()->currentMessage().contains(
               QStringLiteral("no longer in the list")),
           qPrintable(m_window->statusBar()->currentMessage()));
}

namespace {
/**
 * Open the tree's context menu on @p folder (the tree filtered to it) and
 * trigger the Share submenu action @p actionText; everything it opens is
 * handed to @p onDialog. Returns false when the menu or the action was not
 * found.
 */
auto triggerShareAction(MainWindow *window, const QString &storeDir,
                        const QString &folder, const QString &actionText,
                        const ModalDriver::Handler &onDialog,
                        QStringList *boxTitles = nullptr,
                        QStringList *boxTexts = nullptr,
                        const std::function<void()> &beforeTrigger = {})
    -> bool {
  auto *tree = window->findChild<QTreeView *>(QStringLiteral("treeView"));
  auto *search = window->findChild<QLineEdit *>(QStringLiteral("lineEdit"));
  const QString path = QDir(storeDir).filePath(folder);
  QTRY_VERIFY_WITH_TIMEOUT_RETURN(sourceIndexFor(tree, path).isValid(), 10000,
                                  false);
  search->setText(folder);
  QMetaObject::invokeMethod(window, "onTimeoutSearch", Qt::DirectConnection);
  // Until the filtered tree shows the folder where a click lands: a reload
  // the new folder set off may still swap the model in meanwhile.
  QPoint pos;
  QTRY_VERIFY_WITH_TIMEOUT_RETURN(
      [&]() {
        const QModelIndex shown = shownIndexFor(tree, path);
        if (!shown.isValid()) {
          return false;
        }
        tree->setCurrentIndex(shown);
        pos = tree->visualRect(shown).center();
        return tree->indexAt(pos) == shown;
      }(),
      10000, false);
  bool found = false;
  bool menuSeen = false;
  ModalDriver driver([&](QWidget *w) {
    auto *menu = qobject_cast<QMenu *>(w);
    if (menu == nullptr) {
      onDialog(w);
      return;
    }
    menuSeen = true;
    QPointer<QMenu> keep(menu);
    if (QAction *share = actionByText(menu, QStringLiteral("Share"))) {
      if (QAction *action = actionByText(share->menu(), actionText)) {
        found = true;
        if (beforeTrigger) {
          beforeTrigger();
        }
        action->trigger();
      }
    }
    if (keep) {
      keep->close();
    }
  });
  emit tree->customContextMenuRequested(pos);
  if (boxTitles != nullptr) {
    *boxTitles = driver.boxTitles;
  }
  if (boxTexts != nullptr) {
    *boxTexts = driver.boxTexts;
  }
  if (!found) {
    // Closed before the driver saw it, or without the action: which one
    // tells a timing problem from a menu that changed.
    qWarning().noquote() << (menuSeen ? QStringLiteral("menu without Share > ")
                                      : QStringLiteral("no menu seen for "))
                         << actionText << "on" << folder;
  }
  return found;
}
} // namespace

/**
 * @brief Share > Export my public key explains itself when no signing key
 *        is configured, and with one runs gpg --export and shows the armored
 *        key in the export dialog.
 */
void tst_mainwindow::shareMenuExportsThePublicKey() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  const QString gpg = rebuildWithFakeGpg(
      scratch, [](AppSettings &s) { s.passSigningKey.clear(); });
  QVERIFY(!gpg.isEmpty());
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  QVERIFY(QDir(m_storeDir.path()).mkpath(QStringLiteral("export-folder")));

  QStringList titles;
  QStringList texts;
  QVERIFY(waitForQuietTree());
  QVERIFY(triggerShareAction(m_window.data(), m_storeDir.path(),
                             QStringLiteral("export-folder"),
                             QStringLiteral("Export my public key..."),
                             answerBox(QMessageBox::Ok), &titles, &texts));
  COMPARE_BOX_TITLES(titles, QStringList{QStringLiteral("Export public key")});
  QVERIFY2(texts.value(0).contains(QStringLiteral("No signing key")),
           qPrintable(texts.value(0)));

  {
    AppSettings s = QtPassSettings::load();
    s.passSigningKey = QStringLiteral("31850CF72D9CDDE9");
    QtPassSettings::save(s);
  }
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.passSigningKey.clear();
    QtPassSettings::save(s);
  });
  QString exported;
  QVERIFY(triggerShareAction(
      m_window.data(), m_storeDir.path(), QStringLiteral("export-folder"),
      QStringLiteral("Export my public key..."), [&exported](QWidget *w) {
        if (auto *dialog = qobject_cast<ExportPublicKeyDialog *>(w)) {
          if (auto *text = dialog->findChild<QPlainTextEdit *>()) {
            exported = text->toPlainText();
          } else if (auto *edit = dialog->findChild<QTextEdit *>()) {
            exported = edit->toPlainText();
          }
          dialog->reject();
          return;
        }
        answerBox(QMessageBox::Ok)(w);
      }));
  QVERIFY2(exported.contains(QStringLiteral("BEGIN PGP PUBLIC KEY BLOCK")),
           qPrintable(QStringLiteral("export dialog showed: ") + exported));
  QVERIFY2(exported.contains(QStringLiteral("mQINBFakeKey")),
           qPrintable(exported));

  // gpg refusing the export: reported with gpg's own words.
  {
    AppSettings s = QtPassSettings::load();
    s.passSigningKey = QStringLiteral("NOKEY");
    QtPassSettings::save(s);
  }
  QVERIFY(triggerShareAction(m_window.data(), m_storeDir.path(),
                             QStringLiteral("export-folder"),
                             QStringLiteral("Export my public key..."),
                             answerBox(QMessageBox::Ok), &titles, &texts));
  COMPARE_BOX_TITLES(titles, QStringList{QStringLiteral("Export public key")});
  QVERIFY2(texts.value(0).contains(
               QStringLiteral("Could not export public key for NOKEY")),
           qPrintable(texts.value(0)));
  QVERIFY2(texts.value(0).contains(QStringLiteral("nothing exported")),
           qPrintable(texts.value(0)));
#endif
}

/**
 * @brief The re-encrypt question names the folder on one line: a name with
 *        line feeds pushed the "cannot be undone" warning out of the box,
 *        which shows 40 lines at most, and Yes still started the run.
 */
void tst_mainwindow::reencryptQuestionKeepsItsWarning() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch).isEmpty());
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  const QString folder = QStringLiteral("many") +
                         QString(45, QLatin1Char('\n')) +
                         QStringLiteral("lines");
  QVERIFY(QDir(m_storeDir.path()).mkpath(folder));
  const auto cleanup = qScopeGuard([this, &folder] {
    QDir(QDir(m_storeDir.path()).filePath(folder)).removeRecursively();
  });
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      folder + QStringLiteral("/inside")));
  QStringList titles;
  QStringList texts;
  QVERIFY(waitForQuietTree());
  QVERIFY(triggerShareAction(m_window.data(), m_storeDir.path(), folder,
                             QStringLiteral("Re-encrypt all passwords"),
                             answerBox(QMessageBox::No), &titles, &texts));
  COMPARE_BOX_TITLES(titles,
                     QStringList{QStringLiteral("Re-encrypt passwords")});
  QVERIFY2(texts.value(0).contains(QStringLiteral("cannot be undone")),
           qPrintable(texts.value(0)));
#endif
}

/**
 * @brief Share > Re-encrypt asks before rewriting anything and does nothing
 *        on No; a folder that vanished since the menu opened is reported
 *        instead of asked about. Add recipient opens the users dialog.
 */
void tst_mainwindow::shareMenuReencryptAsksFirst() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch).isEmpty());
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  const QString folder = QStringLiteral("reenc-folder");
  QVERIFY(QDir(m_storeDir.path()).mkpath(folder));
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      folder + QStringLiteral("/inside")));

  QStringList titles;
  QStringList texts;
  QVERIFY(waitForQuietTree());
  QVERIFY(triggerShareAction(m_window.data(), m_storeDir.path(), folder,
                             QStringLiteral("Re-encrypt all passwords"),
                             answerBox(QMessageBox::No), &titles, &texts));
  COMPARE_BOX_TITLES(titles,
                     QStringList{QStringLiteral("Re-encrypt passwords")});
  QVERIFY2(texts.value(0).contains(folder), qPrintable(texts.value(0)));
  QVERIFY2(m_window->findChild<QProgressDialog *>() == nullptr,
           "No starts nothing");
  QVERIFY(treeView()->isEnabled());

  // Add recipient: the users dialog for that folder.
  bool usersSeen = false;
  QVERIFY(triggerShareAction(
      m_window.data(), m_storeDir.path(), folder,
      QStringLiteral("Add recipient..."), [&usersSeen](QWidget *w) {
        if (auto *dialog = qobject_cast<UsersDialog *>(w)) {
          usersSeen = true;
          dialog->reject();
          return;
        }
        answerBox(QMessageBox::Ok)(w);
      }));
  QVERIFY2(usersSeen, "Add recipient opens the users dialog");

  // The folder goes away between the menu opening and the click.
  const QString doomed = QStringLiteral("gone-folder");
  const QString doomedPath = QDir(m_storeDir.path()).filePath(doomed);
  QVERIFY(QDir(m_storeDir.path()).mkpath(doomed));
  // A new folder sets off a reload of the tree. Swapped in while the menu
  // is open, before the fresh model lists the folder, it closes the menu
  // (StoreTree::currentEntryLost) before the action is found: wait for it.
  QVERIFY(waitForQuietTree());
  QVERIFY(triggerShareAction(m_window.data(), m_storeDir.path(), doomed,
                             QStringLiteral("Re-encrypt all passwords"),
                             answerBox(QMessageBox::Ok), &titles, &texts,
                             [doomedPath] { QDir().rmdir(doomedPath); }));
  COMPARE_BOX_TITLES(titles, QStringList{QStringLiteral("Error")});
  QVERIFY2(texts.value(0).contains(QStringLiteral("Directory does not exist")),
           qPrintable(texts.value(0)));
  QVERIFY2(texts.value(0).contains(doomed), qPrintable(texts.value(0)));

  // Yes on a folder without entries: the run starts, holds the interface
  // with its progress dialog, and ends with nothing to rewrite.
  const QString empty = QStringLiteral("reenc-empty");
  QVERIFY(QDir(m_storeDir.path()).mkpath(empty));
  QVERIFY(waitForQuietTree());
  QVERIFY(triggerShareAction(
      m_window.data(), m_storeDir.path(), empty,
      QStringLiteral("Re-encrypt all passwords"),
      [](QWidget *w) {
        if (qobject_cast<QProgressDialog *>(w) != nullptr) {
          return; // the run's own dialog; it goes when the run ends
        }
        answerBox(QMessageBox::Yes)(w);
      },
      &titles, &texts));
  COMPARE_BOX_TITLES(titles,
                     QStringList{QStringLiteral("Re-encrypt passwords")});
  QTRY_VERIFY_WITH_TIMEOUT(treeView()->isEnabled(), 10000);
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY(m_window->findChild<QProgressDialog *>() == nullptr);
  QVERIFY2(m_window->statusBar()->currentMessage().contains(
               QStringLiteral("Re-encryption completed")),
           qPrintable(m_window->statusBar()->currentMessage()));

  // Add recipient on a folder behind a link is refused.
  QTemporaryDir outside;
  QVERIFY(outside.isValid());
  const QString link =
      QDir(m_storeDir.path()).filePath(QStringLiteral("share-link"));
  QVERIFY(QFile::link(outside.path(), link));
  const auto cleanup = qScopeGuard([&link] { QFile::remove(link); });
  usersSeen = false;
  QVERIFY(waitForQuietTree());
  QVERIFY(triggerShareAction(
      m_window.data(), m_storeDir.path(), QStringLiteral("share-link"),
      QStringLiteral("Add recipient..."),
      [&usersSeen](QWidget *w) {
        usersSeen = usersSeen || qobject_cast<UsersDialog *>(w) != nullptr;
        answerBox(QMessageBox::Ok)(w);
      },
      &titles, &texts));
  QVERIFY(!usersSeen);
  COMPARE_BOX_TITLES(titles,
                     QStringList{QStringLiteral("Not a folder of the store")});
  QVERIFY2(texts.value(0).contains(QStringLiteral("share-link")),
           qPrintable(texts.value(0)));
#endif
}

/**
 * @brief "Add folder" asks for a name and creates the folder in the current
 *        one, without a .gpg-id of its own: it uses its parent's
 *        recipients, so removing someone there reaches it too. A copy of
 *        the parent's list (#1688) kept every recipient removed later. A
 *        cancelled prompt creates nothing.
 */
void tst_mainwindow::addFolderCreatesItWithoutAGpgId() {
  {
    AppSettings s = QtPassSettings::load();
    s.addGPGId = true;
    s.passSigningKey.clear();
    QtPassSettings::save(s);
  }
  treeView()->setCurrentIndex(QModelIndex());
  const QDir store(m_storeDir.path());
  {
    ModalDriver driver(typeIntoInputDialog(QStringLiteral("brand-new")));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "addFolder",
                                      Qt::DirectConnection));
    QCOMPARE(driver.seen, 1);
  }
  QVERIFY2(QFileInfo(store.filePath(QStringLiteral("brand-new"))).isDir(),
           "the folder is created in the store root");
  QVERIFY2(
      !QFileInfo::exists(store.filePath(QStringLiteral("brand-new/.gpg-id"))),
      "the folder must not get a copy of its parent's list");
  QCOMPARE(Pass::getRecipientList(
               store.filePath(QStringLiteral("brand-new/x.gpg")), store.path()),
           QStringList{QStringLiteral("0000000000000000")});

  {
    ModalDriver driver(answerBox(QMessageBox::Cancel));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "addFolder",
                                      Qt::DirectConnection));
    QCOMPARE(driver.seen, 1);
  }
  QCOMPARE(store.entryList(QStringList{QStringLiteral("brand-*")}, QDir::Dirs),
           QStringList{QStringLiteral("brand-new")});
}

/**
 * @brief "New folder" names the folder the new one goes into, whatever a
 *        co-writer called it. The label is plain text: a tag in that name
 *        shows as written, where as rich text it hid the rest of the label
 *        or had Qt read a file the name pointed at.
 */
void tst_mainwindow::addFolderShowsAMarkedUpPlaceAsText() {
  const QDir store(m_storeDir.path());
  const QString name = QStringLiteral("team<title>");
  if (!store.mkdir(name)) {
    QSKIP("this file system takes no < or > in a name");
  }
  const auto cleanup = qScopeGuard(
      [&store, &name] { QDir(store.filePath(name)).removeRecursively(); });
  QVERIFY(waitForQuietTree());
  QModelIndex folder;
  QTRY_VERIFY2(
      (folder = shownIndexFor(treeView(), store.filePath(name))).isValid(),
      "the folder must be in the tree");
  treeView()->setCurrentIndex(folder);

  bool plain = false;
  QString shown;
  {
    ModalDriver driver([&plain, &shown](QWidget *widget) {
      if (auto *input = qobject_cast<QInputDialog *>(widget)) {
        if (const auto *label = input->findChild<QLabel *>()) {
          plain = label->textFormat() == Qt::PlainText;
          shown = label->text();
        }
        input->reject();
        return;
      }
      widget->close();
    });
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "addFolder",
                                      Qt::DirectConnection));
    QCOMPARE(driver.seen, 1);
  }
  QVERIFY2(plain, "the label must be plain text");
  QVERIFY2(shown.contains(name), qPrintable(shown));
  QVERIFY2(shown.startsWith(QStringLiteral("New folder")), qPrintable(shown));
  QCOMPARE(QDir(store.filePath(name))
               .entryList(QDir::AllEntries | QDir::NoDotAndDotDot),
           QStringList());
}

/**
 * @brief A folder the tree would hide (a name starting with a dot) and one
 *        behind a link (made in the link's target, not the store) are
 *        refused, and nothing is created.
 */
void tst_mainwindow::addFolderRefusesHiddenAndLinkedPlaces() {
  treeView()->setCurrentIndex(QModelIndex());
  const QDir store(m_storeDir.path());
  {
    ModalDriver driver(typeIntoInputDialog(QStringLiteral(".hidden")));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "addFolder",
                                      Qt::DirectConnection));
    QCOMPARE(driver.seen, 2);
    COMPARE_BOX_TITLES(driver.boxTitles,
                       QStringList{QStringLiteral("Hidden folder")});
  }
  QVERIFY2(!QFileInfo::exists(store.filePath(QStringLiteral(".hidden"))),
           "no hidden folder is created");

#ifndef Q_OS_WIN
  // A link to another folder of the store passes the store-boundary check;
  // only the link check stops a folder from being made in its target.
  QVERIFY(store.mkpath(QStringLiteral("target")));
  const QString link = store.filePath(QStringLiteral("inlink"));
  QVERIFY(QFile::link(store.filePath(QStringLiteral("target")), link));
  const auto removeLink = qScopeGuard([&link, &store] {
    QFile::remove(link);
    QDir(store.filePath(QStringLiteral("target"))).removeRecursively();
  });
  {
    ModalDriver driver(typeIntoInputDialog(QStringLiteral("inlink/made")));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "addFolder",
                                      Qt::DirectConnection));
    QCOMPARE(driver.seen, 2);
    COMPARE_BOX_TITLES(driver.boxTitles, QStringList{QStringLiteral(
                                             "Not a folder of the store")});
  }
  QVERIFY2(!QFileInfo::exists(store.filePath(QStringLiteral("target/made"))),
           "nothing is created behind the link");
#endif
}

/**
 * @brief A folder name that resolves outside the store is refused with a
 *        warning, and a name already taken is reported as a failed create.
 */
void tst_mainwindow::addFolderRefusesEscapesAndDuplicates() {
  treeView()->setCurrentIndex(QModelIndex());
  const QDir store(m_storeDir.path());
  const QString escaped =
      QDir::cleanPath(store.filePath(QStringLiteral("../escaped-folder")));
  QVERIFY(!QFileInfo::exists(escaped));
  {
    ModalDriver driver(
        typeIntoInputDialog(QStringLiteral("../escaped-folder")));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "addFolder",
                                      Qt::DirectConnection));
    QCOMPARE(driver.seen, 2);
    COMPARE_BOX_TITLES(driver.boxTitles,
                       QStringList{QStringLiteral("Invalid name")});
    QVERIFY2(driver.boxTexts.value(0).contains(
                 QStringLiteral("outside the password store")),
             qPrintable(driver.boxTexts.value(0)));
  }
  QVERIFY2(!QFileInfo::exists(escaped), "nothing is created outside");

  // "link/../x": the check resolved ".." lexically (the store's x), the
  // system after following the link (beside its target, outside). Now
  // both are the store's x.
  QTemporaryDir outside;
  QVERIFY(outside.isValid());
  const QString target = QDir(outside.path()).filePath(QStringLiteral("t"));
  QVERIFY(QDir().mkpath(target));
  // Unix only: on Windows QFile::link() makes a .lnk shortcut, which the
  // system does not follow, so there would be nothing to test.
#ifndef Q_OS_WIN
  const QString link = store.filePath(QStringLiteral("out"));
  if (QFile::link(target, link)) {
    ModalDriver driver(
        typeIntoInputDialog(QStringLiteral("out/../through-link")));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "addFolder",
                                      Qt::DirectConnection));
    QVERIFY2(!QFileInfo::exists(
                 QDir(outside.path()).filePath(QStringLiteral("through-link"))),
             "nothing is created beside the link's target");
    QVERIFY(QFile::remove(link));
    QDir(store.filePath(QStringLiteral("through-link"))).removeRecursively();
  }
#endif

  QVERIFY(store.mkpath(QStringLiteral("taken")));
  {
    ModalDriver driver(typeIntoInputDialog(QStringLiteral("taken")));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "addFolder",
                                      Qt::DirectConnection));
    QCOMPARE(driver.seen, 2);
    COMPARE_BOX_TITLES(driver.boxTitles, QStringList{QStringLiteral("Error")});
    QVERIFY2(driver.boxTexts.value(0).contains(
                 QStringLiteral("Failed to create folder")),
             qPrintable(driver.boxTexts.value(0)));
  }
}

/**
 * @brief "Rename folder" moves the current folder to the typed name inside
 *        its parent; a name escaping the store is refused; cancel keeps it.
 */
void tst_mainwindow::renameFolderMovesIt() {
  {
    AppSettings s = QtPassSettings::load();
    s.useGit = false;
    QtPassSettings::save(s);
  }
  const QDir store(m_storeDir.path());
  QVERIFY(store.mkpath(QStringLiteral("ren-src")));
  QVERIFY(selectPath(store.filePath(QStringLiteral("ren-src"))));
  {
    ModalDriver driver(answerBox(QMessageBox::Cancel));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "renameFolder",
                                      Qt::DirectConnection));
    QCOMPARE(driver.seen, 1);
  }
  QVERIFY(QFileInfo(store.filePath(QStringLiteral("ren-src"))).isDir());
  // The file system model settles the new folder's node while a dialog runs,
  // which can retire the current index: select again before each action.
  QVERIFY(selectPath(store.filePath(QStringLiteral("ren-src"))));
  {
    ModalDriver driver(typeIntoInputDialog(QStringLiteral("../ren-escape")));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "renameFolder",
                                      Qt::DirectConnection));
    COMPARE_BOX_TITLES(driver.boxTitles,
                       QStringList{QStringLiteral("Invalid name")});
  }
  QVERIFY(QFileInfo(store.filePath(QStringLiteral("ren-src"))).isDir());
  QVERIFY(!QFileInfo::exists(
      QDir::cleanPath(store.filePath(QStringLiteral("../ren-escape")))));

  // A name that starts with a dot would take the folder and its entries
  // out of the tree, as "New folder" refuses it (ANT-2026-6JZX4S27).
  for (const QString &hidden :
       {QStringLiteral(".ren-hidden"), QStringLiteral("sub/.ren-hidden")}) {
    QVERIFY(selectPath(store.filePath(QStringLiteral("ren-src"))));
    ModalDriver driver(typeIntoInputDialog(hidden));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "renameFolder",
                                      Qt::DirectConnection));
    COMPARE_BOX_TITLES(driver.boxTitles,
                       QStringList{QStringLiteral("Hidden folder")});
    QVERIFY(QFileInfo(store.filePath(QStringLiteral("ren-src"))).isDir());
    QVERIFY(!QFileInfo::exists(store.filePath(hidden)));
  }

  QVERIFY(selectPath(store.filePath(QStringLiteral("ren-src"))));
  {
    ModalDriver driver(typeIntoInputDialog(QStringLiteral("ren-dst")));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "renameFolder",
                                      Qt::DirectConnection));
    QVERIFY2(driver.seen == 1,
             qPrintable(driver.seenClasses.join(QStringLiteral(", ")) +
                        driver.boxTexts.join(QStringLiteral(" | "))));
  }
  QTRY_VERIFY(QFileInfo(store.filePath(QStringLiteral("ren-dst"))).isDir());
  QVERIFY(!QFileInfo::exists(store.filePath(QStringLiteral("ren-src"))));

#ifndef Q_OS_WIN
  // ".." after a link: rename(2) follows the link first, so the uncleaned
  // name moved the folder beside the link's target (ANT-2026-MVI4DGGO).
  QTemporaryDir outsideDir;
  QVERIFY(outsideDir.isValid());
  const QDir outside(outsideDir.path());
  QVERIFY(outside.mkpath(QStringLiteral("handbook")));
  QVERIFY(QFile::link(outside.filePath(QStringLiteral("handbook")),
                      store.filePath(QStringLiteral("ren-link"))));
  QVERIFY(selectPath(store.filePath(QStringLiteral("ren-dst"))));
  ModalDriver linked(
      typeIntoInputDialog(QStringLiteral("ren-link/../ren-back")));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "renameFolder",
                                    Qt::DirectConnection));
  QCOMPARE(linked.boxTitles, QStringList());
  QTRY_VERIFY(QFileInfo(store.filePath(QStringLiteral("ren-back"))).isDir());
  QVERIFY(!QFileInfo::exists(outside.filePath(QStringLiteral("ren-back"))));
  QVERIFY(QFile::remove(store.filePath(QStringLiteral("ren-link"))));
#endif
}

/**
 * @brief The name typed in "Rename" is the name the item gets, never a
 *        folder to move it into: an entry renamed to the name of a folder
 *        beside it becomes an entry of that name next to the folder, and a
 *        folder renamed to the name of a folder is refused. OK on the name
 *        it has does nothing. When what was to be renamed is of the other
 *        kind by the time the name is given, nothing is renamed.
 */
void tst_mainwindow::renameTakesTheNameAsANameOnly() {
  {
    AppSettings s = QtPassSettings::load();
    s.useGit = false;
    QtPassSettings::save(s);
  }
  const QDir store(m_storeDir.path());
  const auto cleanup = qScopeGuard([&store] {
    QFile::remove(store.filePath(QStringLiteral("rn-link")));
    QFile::remove(QDir::cleanPath(store.path()) + QStringLiteral(".gpg"));
    for (const char *name :
         {"rn-team", "rn-other", "rn-new", "rn-flip.gpg", "rn-deep"}) {
      QDir(store.filePath(QLatin1String(name))).removeRecursively();
    }
    for (const char *name : {"rn-a.gpg", "rn-team.gpg", "rn-other",
                             "rn-flip.gpg", "rn-flipped.gpg"}) {
      QFile::remove(store.filePath(QLatin1String(name)));
    }
  });
  QVERIFY(store.mkpath(QStringLiteral("rn-team")));
  QVERIFY(store.mkpath(QStringLiteral("rn-other")));
  QVERIFY(store.mkpath(QStringLiteral("rn-deep")));
  for (const char *name : {"rn-a.gpg", "rn-flip.gpg", "rn-deep/in.gpg"}) {
    QFile f(store.filePath(QLatin1String(name)));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("not really encrypted");
  }
  QVERIFY(waitForQuietTree());

  // OK on the name it has: the input dialog and nothing else.
  QVERIFY(selectPath(store.filePath(QStringLiteral("rn-a.gpg"))));
  {
    ModalDriver driver(typeIntoInputDialog(QStringLiteral("rn-a")));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "renamePassword",
                                      Qt::DirectConnection));
    QCOMPARE(driver.seen, 1);
  }
  QVERIFY(selectPath(store.filePath(QStringLiteral("rn-other"))));
  {
    ModalDriver driver(typeIntoInputDialog(QStringLiteral("rn-other")));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "renameFolder",
                                      Qt::DirectConnection));
    QCOMPARE(driver.seen, 1);
  }
  QVERIFY(QFileInfo(store.filePath(QStringLiteral("rn-a.gpg"))).isFile());
  QVERIFY(QFileInfo(store.filePath(QStringLiteral("rn-other"))).isDir());

  // An entry to the name of the folder beside it: an entry of that name,
  // next to the folder and not in it.
  QVERIFY(selectPath(store.filePath(QStringLiteral("rn-a.gpg"))));
  {
    ModalDriver driver(typeIntoInputDialog(QStringLiteral("rn-team")));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "renamePassword",
                                      Qt::DirectConnection));
    QVERIFY2(driver.seen == 1,
             qPrintable(driver.boxTexts.join(QStringLiteral(" | "))));
  }
  QTRY_VERIFY(
      QFileInfo(store.filePath(QStringLiteral("rn-team.gpg"))).isFile());
  QVERIFY(!QFileInfo::exists(store.filePath(QStringLiteral("rn-a.gpg"))));
  QCOMPARE(QDir(store.filePath(QStringLiteral("rn-team")))
               .entryList(QDir::AllEntries | QDir::NoDotAndDotDot),
           QStringList());

  // A folder to the name of a folder: refused, neither put inside the
  // other nor merged with it.
  QVERIFY(selectPath(store.filePath(QStringLiteral("rn-other"))));
  {
    ModalDriver driver(typeIntoInputDialog(QStringLiteral("rn-team")));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "renameFolder",
                                      Qt::DirectConnection));
    COMPARE_BOX_TITLES(driver.boxTitles,
                       QStringList{QStringLiteral("Move failed")});
    QVERIFY2(driver.boxTexts.join(QChar(u' '))
                 .contains(QStringLiteral("A folder named")),
             qPrintable(driver.boxTexts.join(QStringLiteral(" | "))));
  }
  QVERIFY(QFileInfo(store.filePath(QStringLiteral("rn-other"))).isDir());
  QCOMPARE(QDir(store.filePath(QStringLiteral("rn-team")))
               .entryList(QDir::AllEntries | QDir::NoDotAndDotDot),
           QStringList());

  // An entry to the name an entry has: said, where it was silence.
  QVERIFY(selectPath(store.filePath(QStringLiteral("rn-flip.gpg"))));
  {
    ModalDriver driver(typeIntoInputDialog(QStringLiteral("rn-team")));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "renamePassword",
                                      Qt::DirectConnection));
    COMPARE_BOX_TITLES(driver.boxTitles,
                       QStringList{QStringLiteral("Move failed")});
    QVERIFY2(driver.boxTexts.join(QChar(u' '))
                 .contains(QStringLiteral("already exists")),
             qPrintable(driver.boxTexts.join(QStringLiteral(" | "))));
  }
  QVERIFY(QFileInfo(store.filePath(QStringLiteral("rn-flip.gpg"))).isFile());

  // ".." names the store itself here, and the entry's path would lie
  // beside the store: refused, the entry stays where it is.
  QVERIFY(selectPath(store.filePath(QStringLiteral("rn-deep/in.gpg"))));
  {
    ModalDriver driver(typeIntoInputDialog(QStringLiteral("..")));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "renamePassword",
                                      Qt::DirectConnection));
    COMPARE_BOX_TITLES(driver.boxTitles,
                       QStringList{QStringLiteral("Move failed")});
    QVERIFY2(driver.boxTexts.join(QChar(u' '))
                 .contains(QStringLiteral("is not inside the password store")),
             qPrintable(driver.boxTexts.join(QStringLiteral(" | "))));
  }
  QVERIFY(QFileInfo(store.filePath(QStringLiteral("rn-deep/in.gpg"))).isFile());
  QVERIFY(!QFileInfo::exists(QDir::cleanPath(store.path()) +
                             QStringLiteral(".gpg")));

#ifndef Q_OS_WIN
  // A link is told it is a link, not that it changed in the meantime.
  QVERIFY(QFile::link(store.filePath(QStringLiteral("rn-team")),
                      store.filePath(QStringLiteral("rn-link"))));
  QVERIFY(waitForQuietTree());
  // Whether the tree lists a link is the platform's file system model's
  // business; where it does, the link is told it is one.
  const bool linkListed = selectPath(store.filePath(QStringLiteral("rn-link")));
#ifdef Q_OS_LINUX
  QVERIFY(linkListed);
#endif
  if (linkListed) {
    ModalDriver driver(typeIntoInputDialog(QStringLiteral("rn-linked")));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "renameFolder",
                                      Qt::DirectConnection));
    const QString said = driver.boxTexts.join(QStringLiteral(" | "));
    QVERIFY2(said.contains(QStringLiteral("symbolic link")) &&
                 !said.contains(QStringLiteral("changed in the meantime")),
             qPrintable(said));
  }
  QVERIFY(QFile::remove(store.filePath(QStringLiteral("rn-link"))));
  QVERIFY(!QFileInfo::exists(store.filePath(QStringLiteral("rn-linked"))));
#endif

  // While the name is asked for, a folder takes the entry's place, and an
  // entry the folder's: nothing is renamed.
  const auto flip = [](const std::function<void()> &change,
                       const QString &text) {
    return [change, text](QWidget *widget) {
      if (auto *input = qobject_cast<QInputDialog *>(widget)) {
        change();
        input->setTextValue(text);
        input->accept();
        return;
      }
      answerBox(QMessageBox::Ok)(widget);
    };
  };
  QVERIFY(selectPath(store.filePath(QStringLiteral("rn-flip.gpg"))));
  {
    ModalDriver driver(flip(
        [&store] {
          QFile::remove(store.filePath(QStringLiteral("rn-flip.gpg")));
          store.mkpath(QStringLiteral("rn-flip.gpg"));
        },
        QStringLiteral("rn-flipped")));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "renamePassword",
                                      Qt::DirectConnection));
    COMPARE_BOX_TITLES(driver.boxTitles,
                       QStringList{QStringLiteral("Rename file")});
    QVERIFY2(driver.boxTexts.join(QChar(u' '))
                 .contains(QStringLiteral("changed in the meantime")),
             qPrintable(driver.boxTexts.join(QStringLiteral(" | "))));
  }
  QVERIFY(QFileInfo(store.filePath(QStringLiteral("rn-flip.gpg"))).isDir());
  QVERIFY(!QFileInfo::exists(store.filePath(QStringLiteral("rn-flipped.gpg"))));
  QVERIFY(!QFileInfo::exists(store.filePath(QStringLiteral("rn-flipped"))));

  QVERIFY(selectPath(store.filePath(QStringLiteral("rn-other"))));
  {
    ModalDriver driver(flip(
        [&store] {
          QDir(store.filePath(QStringLiteral("rn-other"))).removeRecursively();
          QFile f(store.filePath(QStringLiteral("rn-other")));
          if (!f.open(QIODevice::WriteOnly)) {
            qWarning("could not put a file in the folder's place");
          }
        },
        QStringLiteral("rn-new")));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "renameFolder",
                                      Qt::DirectConnection));
    COMPARE_BOX_TITLES(driver.boxTitles,
                       QStringList{QStringLiteral("Rename folder")});
    QVERIFY2(driver.boxTexts.join(QChar(u' '))
                 .contains(QStringLiteral("changed in the meantime")),
             qPrintable(driver.boxTexts.join(QStringLiteral(" | "))));
  }
  QVERIFY(QFileInfo(store.filePath(QStringLiteral("rn-other"))).isFile());
  QVERIFY(!QFileInfo::exists(store.filePath(QStringLiteral("rn-new"))));
  QVERIFY(!QFileInfo::exists(store.filePath(QStringLiteral("rn-new.gpg"))));
}

/**
 * @brief "Rename password" offers the entry's name without .gpg, moves the
 *        file to the typed name next to it, and refuses a name that would
 *        leave the store.
 */
void tst_mainwindow::renamePasswordMovesIt() {
  {
    AppSettings s = QtPassSettings::load();
    s.useGit = false;
    QtPassSettings::save(s);
  }
  const QDir store(m_storeDir.path());
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("ren-file")));
  QString offered;
  {
    ModalDriver driver([&offered](QWidget *w) {
      if (auto *input = qobject_cast<QInputDialog *>(w)) {
        offered = input->textValue();
        input->setTextValue(QStringLiteral("../ren-file-escape"));
        input->accept();
        return;
      }
      answerBox(QMessageBox::Ok)(w);
    });
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "renamePassword",
                                      Qt::DirectConnection));
    QCOMPARE(offered, QStringLiteral("ren-file"));
    COMPARE_BOX_TITLES(driver.boxTitles,
                       QStringList{QStringLiteral("Invalid name")});
  }
  QVERIFY(QFileInfo::exists(store.filePath(QStringLiteral("ren-file.gpg"))));

  // A name that starts with a dot would hide the entry from the tree, as
  // the password dialog refuses it for a new one (ANT-2026-6JZX4S27).
  {
    QVERIFY(selectPath(store.filePath(QStringLiteral("ren-file.gpg"))));
    ModalDriver hiddenName(typeIntoInputDialog(QStringLiteral(".ren-file")));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "renamePassword",
                                      Qt::DirectConnection));
    COMPARE_BOX_TITLES(hiddenName.boxTitles,
                       QStringList{QStringLiteral("Rename file")});
    QVERIFY(hiddenName.boxTexts.join(QChar(u' '))
                .contains(QStringLiteral("starts with a dot")));
    QVERIFY(QFileInfo::exists(store.filePath(QStringLiteral("ren-file.gpg"))));
    QVERIFY(
        !QFileInfo::exists(store.filePath(QStringLiteral(".ren-file.gpg"))));
  }

  QVERIFY(selectPath(store.filePath(QStringLiteral("ren-file.gpg"))));
  ModalDriver driver(typeIntoInputDialog(QStringLiteral("ren-file-2")));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "renamePassword",
                                    Qt::DirectConnection));
  QVERIFY2(driver.seen == 1,
           qPrintable(driver.seenClasses.join(QStringLiteral(", ")) +
                      driver.boxTexts.join(QStringLiteral(" | "))));
  QTRY_VERIFY(
      QFileInfo::exists(store.filePath(QStringLiteral("ren-file-2.gpg"))));
  QVERIFY(!QFileInfo::exists(store.filePath(QStringLiteral("ren-file.gpg"))));
}

/**
 * @brief Delete with nothing selected does nothing at all: no question, no
 *        removal (#556: it used to offer to delete the whole store).
 */
void tst_mainwindow::deleteNeedsASelection() {
  treeView()->setCurrentIndex(QModelIndex());
  const int before =
      QDir(m_storeDir.path())
          .entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden)
          .size();
  ModalDriver driver(answerBox(QMessageBox::Yes));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onDelete",
                                    Qt::DirectConnection));
  QTest::qWait(50);
  QCOMPARE(driver.seen, 0);
  QCOMPARE(
      QDir(m_storeDir.path())
          .entryList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden)
          .size(),
      before);
}

/**
 * @brief Deleting an entry asks first, naming it; No keeps the file, Yes
 *        removes it through the backend.
 */
void tst_mainwindow::deletePasswordAsksFirst() {
  {
    AppSettings s = QtPassSettings::load();
    s.useGit = false;
    QtPassSettings::save(s);
  }
  const QString file =
      QDir(m_storeDir.path()).filePath(QStringLiteral("doomed-file.gpg"));
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("doomed-file")));
  {
    ModalDriver driver(answerBox(QMessageBox::No));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onDelete",
                                      Qt::DirectConnection));
    COMPARE_BOX_TITLES(driver.boxTitles,
                       QStringList{QStringLiteral("Delete password?")});
    QVERIFY2(driver.boxTexts.value(0).contains(QStringLiteral("doomed-file")),
             qPrintable(driver.boxTexts.value(0)));
    // A name from the store, which other writers control: as rich text,
    // <img src="/dev/zero"> in it would have Qt read that file without end.
    QCOMPARE(driver.boxFormats.value(0), Qt::PlainText);
  }
  QVERIFY2(QFileInfo::exists(file), "No keeps the entry");

  QVERIFY(selectPath(file));
  ModalDriver driver(answerBox(QMessageBox::Yes));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onDelete",
                                    Qt::DirectConnection));
  QCOMPARE(driver.seen, 1);
  QTRY_VERIFY2(!QFileInfo::exists(file), "Yes removes the entry");
}

/**
 * @brief A folder inside that cannot be read hides what is in it, so the
 *        question names it as unknown: the walk took it for empty and asked
 *        plainly, though the user could not know what would go.
 */
void tst_mainwindow::deleteFolderWarnsAboutAFolderItCannotRead() {
#ifdef Q_OS_WIN
  QSKIP("POSIX permission bits");
#else
  if (::geteuid() == 0) {
    QSKIP("root reads any folder");
  }
  {
    AppSettings s = QtPassSettings::load();
    s.useGit = false;
    QtPassSettings::save(s);
  }
  const QDir store(m_storeDir.path());
  QVERIFY(store.mkpath(QStringLiteral("doomed-dir/locked")));
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("doomed-dir/entry")));
  const QString locked = store.filePath(QStringLiteral("doomed-dir/locked"));
  QVERIFY(QFile::setPermissions(locked, QFile::WriteOwner | QFile::ExeOwner));
  const auto unlock = qScopeGuard([&locked] {
    QFile::setPermissions(locked, QFile::ReadOwner | QFile::WriteOwner |
                                      QFile::ExeOwner);
  });
  QVERIFY(selectPath(store.filePath(QStringLiteral("doomed-dir"))));
  ModalDriver driver(answerBox(QMessageBox::No));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onDelete",
                                    Qt::DirectConnection));
  COMPARE_BOX_TITLES(driver.boxTitles,
                     QStringList{QStringLiteral("Delete folder?")});
  const QString text = driver.boxTexts.value(0);
  // Named, and not sent looking for stray files there are none of.
  QVERIFY2(text.contains(QDir::separator() +
                         QStringLiteral("doomed-dir/locked") +
                         QStringLiteral(" could not be read")),
           qPrintable(text));
  QVERIFY2(!text.contains(QStringLiteral("unexpected files")),
           qPrintable(text));
  QVERIFY(QFileInfo(store.filePath(QStringLiteral("doomed-dir"))).isDir());

  // Two of them: counted, not listed.
  QVERIFY(store.mkpath(QStringLiteral("doomed-dir/locked-too")));
  const QString lockedToo =
      store.filePath(QStringLiteral("doomed-dir/locked-too"));
  QVERIFY(
      QFile::setPermissions(lockedToo, QFile::WriteOwner | QFile::ExeOwner));
  const auto unlockToo = qScopeGuard([&lockedToo] {
    QFile::setPermissions(lockedToo, QFile::ReadOwner | QFile::WriteOwner |
                                         QFile::ExeOwner);
  });
  QVERIFY(selectPath(store.filePath(QStringLiteral("doomed-dir"))));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onDelete",
                                    Qt::DirectConnection));
  QVERIFY2(driver.boxTexts.value(1).contains(
               QStringLiteral("2 folder(s) in it could not be read")),
           qPrintable(driver.boxTexts.value(1)));
#endif
}

/**
 * @brief Pass's errors quote store paths, which other writers of a shared
 * store control; the box shows them as the text they are.
 */
void tst_mainwindow::backendErrorsArePlainText() {
  const QString message = QStringLiteral("<img src=\"/nonexistent\"> is odd");
  ModalDriver driver(answerBox(QMessageBox::Ok));
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "critical", Qt::DirectConnection,
      Q_ARG(QString, QStringLiteral("Title")), Q_ARG(QString, message)));
  QCOMPARE(driver.seen, 1);
  QCOMPARE(driver.boxTexts.value(0), message);
  QCOMPARE(driver.boxFormats.value(0), Qt::PlainText);
}

/**
 * @brief A message box quoting tool output longer than 40 lines or 4000
 *        characters shows its start and its end with an ellipsis between,
 *        and all of it under "Show Details..." (past 256 KB its start and
 *        end): a pushed .gitattributes decided how much git printed, a box
 *        laid out whole froze the window, and git puts "fatal: ..." last.
 */
void tst_mainwindow::aMessageBoxShowsABoundedText() {
  const QString ellipsis =
      QStringLiteral("\n") + QChar(0x2026) + QStringLiteral("\n");
  const auto show = [this](const QString &text) {
    ModalDriver driver(answerBox(QMessageBox::Ok));
    PlainMessageBox::warning(m_window.data(), QStringLiteral("Git"), text);
    return qMakePair(driver.boxTexts.value(0), driver.boxDetails.value(0));
  };
  QStringList many;
  for (int i = 0; i < 5000; ++i) {
    many << QStringLiteral("warning: line %1").arg(i);
  }
  many << QStringLiteral("fatal: the real cause");
  const QString lines = many.join(QLatin1Char('\n'));
  auto [text, details] = show(lines);
  QVERIFY(text.startsWith(QStringLiteral("warning: line 0\n")));
  QVERIFY(text.contains(ellipsis));
  QVERIFY(text.endsWith(QStringLiteral("fatal: the real cause")));
  QCOMPARE(text.count(QLatin1Char('\n')), 40);
  QCOMPARE(details, lines);

  // One long line: its start and end, 2000 characters each.
  const QString wide = QString(10000, QLatin1Char('x'));
  std::tie(text, details) = show(wide);
  QCOMPARE(text.size(), 4003);
  QCOMPARE(details, wide);
  // Just past the limit: cut, and the details still hold it all. At 4003
  // characters the shown text is exactly as long as the input, so only a
  // cut flag, not a length comparison, knows it was cut.
  for (const int size : {4002, 4003}) {
    const QString justOver = QString(size, QLatin1Char('y'));
    std::tie(text, details) = show(justOver);
    QVERIFY(text.contains(ellipsis));
    QCOMPARE(details, justOver);
  }
  // Past 256 KB the details keep the start and the end too.
  const QString huge = QString(300 * 1024, QLatin1Char('z')) +
                       QStringLiteral("\nfatal: at the end");
  std::tie(text, details) = show(huge);
  QVERIFY(text.endsWith(QStringLiteral("fatal: at the end")));
  QVERIFY(details.endsWith(QStringLiteral("fatal: at the end")));
  QVERIFY(details.size() <= 256 * 1024 + 3);
  // A cut never splits a surrogate pair, in the box or in the details:
  // half a pair at the start's end, then at the end's start.
  const QString pair = QString::fromUcs4(U"\U0001F511");
  const QString a = QStringLiteral("a");
  const QString b = QStringLiteral("b");
  for (const QString &input :
       {a.repeated(1999) + pair + b.repeated(2000),
        a.repeated(2000) + pair + b.repeated(1999),
        a.repeated(131071) + pair + b.repeated(140000),
        a.repeated(140000) + pair + b.repeated(131071)}) {
    std::tie(text, details) = show(input);
    QVERIFY(text.isValidUtf16());
    QVERIFY(details.isValidUtf16());
  }
  // A short message is left as it is, with no details.
  std::tie(text, details) = show(QStringLiteral("one\ntwo"));
  QCOMPARE(text, QStringLiteral("one\ntwo"));
  QVERIFY(details.isEmpty());
}

/**
 * @brief A message box quoting a name from the store shows a bidi override
 *        in it as U+FFFD: it mirrored the rest of the question, so "delete
 *        X and the whole content" could read as something else.
 */
void tst_mainwindow::aFolderNameCannotTurnTheQuestionAround() {
  {
    AppSettings s = QtPassSettings::load();
    s.useGit = false;
    QtPassSettings::save(s);
  }
  const QDir store(m_storeDir.path());
  const QString name =
      QStringLiteral("keep") + QChar(0x202E) + QStringLiteral("ton");
  QVERIFY(store.mkpath(name));
  const auto cleanup = qScopeGuard(
      [&store, &name] { QDir(store.filePath(name)).removeRecursively(); });
  QVERIFY(selectPath(store.filePath(name)));
  {
    ModalDriver driver(answerBox(QMessageBox::No));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onDelete",
                                      Qt::DirectConnection));
    QCOMPARE(driver.seen, 1);
    const QString text = driver.boxTexts.value(0);
    QVERIFY2(!text.contains(QChar(0x202E)), qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("keep") +
                           QChar(QChar::ReplacementCharacter) +
                           QStringLiteral("ton")),
             qPrintable(text));
  }
  QVERIFY(QFileInfo(store.filePath(name)).isDir());

  // A line feed in a name (Unix allows one) does not add a line of its own.
#ifndef Q_OS_WIN
  const QString twoLines = QStringLiteral("first\nsecond");
  QVERIFY(store.mkpath(twoLines));
  const auto cleanupLines = qScopeGuard([&store, &twoLines] {
    QDir(store.filePath(twoLines)).removeRecursively();
  });
  QVERIFY(selectPath(store.filePath(twoLines)));
  ModalDriver lines(answerBox(QMessageBox::No));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onDelete",
                                    Qt::DirectConnection));
  const QString question = lines.boxTexts.value(0);
  QVERIFY2(question.contains(QStringLiteral("first") +
                             QChar(QChar::ReplacementCharacter) +
                             QStringLiteral("second")),
           qPrintable(question));
#endif
}

/**
 * @brief Deleting a folder says the whole content goes, and points out
 *        files in it that are not encrypted entries before asking.
 */
void tst_mainwindow::deleteFolderWarnsAboutStrayFiles() {
  {
    AppSettings s = QtPassSettings::load();
    s.useGit = false;
    QtPassSettings::save(s);
  }
  const QDir store(m_storeDir.path());
  QVERIFY(store.mkpath(QStringLiteral("doomed-dir")));
  {
    QFile stray(store.filePath(QStringLiteral("doomed-dir/notes.txt")));
    QVERIFY(stray.open(QIODevice::WriteOnly));
    stray.write("plain text");
  }
  QVERIFY(selectPath(store.filePath(QStringLiteral("doomed-dir"))));
  {
    ModalDriver driver(answerBox(QMessageBox::No));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onDelete",
                                      Qt::DirectConnection));
    COMPARE_BOX_TITLES(driver.boxTitles,
                       QStringList{QStringLiteral("Delete folder?")});
    const QString text = driver.boxTexts.value(0);
    QVERIFY2(text.contains(QStringLiteral("whole content")), qPrintable(text));
    QVERIFY2(text.contains(QStringLiteral("unexpected files")),
             qPrintable(text));
    // Plain, as every box quoting the store ("a  b" stays two spaces).
    QCOMPARE(driver.boxFormats.value(0), Qt::PlainText);
  }
  QVERIFY(QFileInfo(store.filePath(QStringLiteral("doomed-dir"))).isDir());

  // Only entries inside: no warning about the content.
  QVERIFY(
      QFile::remove(store.filePath(QStringLiteral("doomed-dir/notes.txt"))));
  QVERIFY(selectEntry(m_window.data(), m_storeDir.path(),
                      QStringLiteral("doomed-dir/entry")));
  QVERIFY(selectPath(store.filePath(QStringLiteral("doomed-dir"))));
  ModalDriver driver(answerBox(QMessageBox::Yes));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onDelete",
                                    Qt::DirectConnection));
  QCOMPARE(driver.seen, 1);
  QVERIFY2(!driver.boxTexts.value(0).contains(QStringLiteral("unexpected")),
           qPrintable(driver.boxTexts.value(0)));
  QTRY_VERIFY2(!QFileInfo::exists(store.filePath(QStringLiteral("doomed-dir"))),
               "Yes removes the folder and its entries");
}

/**
 * @brief A linked folder in the tree is deleted as a link: the question
 *        says so, and what it points to stays. What is behind the link is
 *        not listed, so nothing seen through it can be deleted.
 */
void tst_mainwindow::deleteLinkedFolderRemovesOnlyTheLink() {
#ifdef Q_OS_WIN
  QSKIP("uses a symlink");
#else
  {
    AppSettings s = QtPassSettings::load();
    s.useGit = false;
    QtPassSettings::save(s);
  }
  QTemporaryDir outside;
  QVERIFY(outside.isValid());
  {
    QFile f(outside.filePath(QStringLiteral("behind.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  const QDir store(m_storeDir.path());
  const QString link = store.filePath(QStringLiteral("linked-dir"));
  QVERIFY(QFile::link(outside.path(), link));
  const auto cleanup = qScopeGuard([&link] { QFile::remove(link); });

  // The entry behind the link is not listed at all: a link is never
  // entered (the backends still refuse such a path, should one get there).
  QVERIFY2(!selectPath(link + QStringLiteral("/behind.gpg")),
           "an entry behind a link must not be in the tree");
  QVERIFY(QFileInfo::exists(outside.filePath(QStringLiteral("behind.gpg"))));

  // The link itself: asked as a link, removed as a link.
  QVERIFY(selectPath(link));
  ModalDriver driver(answerBox(QMessageBox::Yes));
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onDelete",
                                    Qt::DirectConnection));
  COMPARE_BOX_TITLES(driver.boxTitles,
                     QStringList{QStringLiteral("Delete link?")});
  QVERIFY2(driver.boxTexts.value(0).contains(QStringLiteral("left alone")),
           qPrintable(driver.boxTexts.value(0)));
  QTRY_VERIFY(!QFileInfo(link).isSymLink() && !QFileInfo::exists(link));
  QVERIFY2(QFileInfo::exists(outside.filePath(QStringLiteral("behind.gpg"))),
           "what the link pointed to is untouched");
#endif
}

/**
 * @brief Users opens the recipients dialog for the current folder; for a
 *        folder behind a link it refuses with a message instead.
 */
void tst_mainwindow::usersDialogOpensForTheStoreButNotForALink() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in and a symlink");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch).isEmpty());
  treeView()->setCurrentIndex(QModelIndex());
  bool usersSeen = false;
  {
    ModalDriver driver([&usersSeen](QWidget *w) {
      if (auto *dialog = qobject_cast<UsersDialog *>(w)) {
        usersSeen = true;
        dialog->reject();
        return;
      }
      answerBox(QMessageBox::Ok)(w);
    });
    auto *users = m_window->findChild<QAction *>(QStringLiteral("actionUsers"));
    QVERIFY(users != nullptr);
    users->trigger();
    QVERIFY2(usersSeen, "the users dialog opens for the store root");
    QVERIFY2(driver.boxTitles.isEmpty(),
             qPrintable(driver.boxTitles.join(QStringLiteral(", "))));
  }

  QTemporaryDir outside;
  QVERIFY(outside.isValid());
  const QString link =
      QDir(m_storeDir.path()).filePath(QStringLiteral("users-link"));
  QVERIFY(QFile::link(outside.path(), link));
  const auto cleanup = qScopeGuard([&link] { QFile::remove(link); });
  QVERIFY(selectPath(link));
  usersSeen = false;
  ModalDriver driver([&usersSeen](QWidget *w) {
    usersSeen = usersSeen || qobject_cast<UsersDialog *>(w) != nullptr;
    answerBox(QMessageBox::Ok)(w);
  });
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onUsers",
                                    Qt::DirectConnection));
  QVERIFY2(!usersSeen, "no dialog for a folder behind a link");
  COMPARE_BOX_TITLES(driver.boxTitles,
                     QStringList{QStringLiteral("Not a folder of the store")});
  QVERIFY2(driver.boxTexts.value(0).contains(QStringLiteral("users-link")),
           qPrintable(driver.boxTexts.value(0)));
#endif
}

/**
 * @brief Users is for the folder the tree shows as chosen, else for the
 *        store, and the dialog says which. A row that is only current (the
 *        focus a closed dialog hands back makes the first row current
 *        without selecting it) and a row selected inside a folder that was
 *        collapsed again both look like nothing chosen. A list written for
 *        such a folder left the store's own list as it was, and whoever was
 *        unticked kept reading the rest of the store. Delete still means
 *        the current row, never the store.
 */
void tst_mainwindow::usersGoesByTheFolderTheTreeShowsAsChosen() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch).isEmpty());
  const QDir store(m_storeDir.path());
  const QString folder = store.filePath(QStringLiteral("chosen"));
  const QString inner = store.filePath(QStringLiteral("chosen/inner"));
  QVERIFY(store.mkpath(QStringLiteral("chosen/inner")));
  const auto cleanup =
      qScopeGuard([&folder] { QDir(folder).removeRecursively(); });
  QVERIFY(selectPath(folder));
  QVERIFY(waitForQuietTree());
  auto *tree = treeView();
  auto *users = m_window->findChild<QAction *>(QStringLiteral("actionUsers"));
  QVERIFY(users != nullptr);
  // The line at the top of the dialog Users opens; empty when none opened.
  const auto usersIsFor = [users]() {
    QString where;
    ModalDriver driver([&where](QWidget *w) {
      if (auto *dialog = qobject_cast<UsersDialog *>(w)) {
        if (const auto *label =
                dialog->findChild<QLabel *>(QStringLiteral("folderLabel"))) {
          where = label->text();
        }
        dialog->reject();
        return;
      }
      answerBox(QMessageBox::Ok)(w);
    });
    users->trigger();
    return where;
  };
  const QString wholeStore = QStringLiteral("For the whole password store");

  // Current without being selected: nothing shows it as chosen.
  tree->setCurrentIndex(QModelIndex());
  tree->selectionModel()->setCurrentIndex(shownIndexFor(tree, folder),
                                          QItemSelectionModel::NoUpdate);
  QVERIFY(tree->currentIndex().isValid());
  QVERIFY(!tree->selectionModel()->hasSelection());
  QCOMPARE(usersIsFor(), wholeStore);
  {
    ModalDriver driver(answerBox(QMessageBox::No));
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onDelete",
                                      Qt::DirectConnection));
    COMPARE_BOX_TITLES(driver.boxTitles,
                       QStringList{QStringLiteral("Delete folder?")});
    QVERIFY2(driver.boxTexts.value(0).contains(QStringLiteral("chosen")),
             qPrintable(driver.boxTexts.value(0)));
  }
  QVERIFY2(QFileInfo(folder).isDir() && QFileInfo(m_storeDir.path()).isDir(),
           "nothing was deleted");

  // A menu action goes back to the entry its menu was opened on, selected:
  // also when that entry is still current and only lost its selection.
  QVERIFY(m_window->backOnMenuEntry(folder));
  QVERIFY(tree->selectionModel()->isSelected(shownIndexFor(tree, folder)));
  QCOMPARE(usersIsFor(), QStringLiteral("For the folder chosen"));

  // Selected: that folder.
  tree->setCurrentIndex(QModelIndex());
  QVERIFY(selectPath(folder));
  QCOMPARE(usersIsFor(), QStringLiteral("For the folder chosen"));

  // Selected inside a folder, then that folder collapsed again.
  tree->expand(shownIndexFor(tree, folder));
  QVERIFY(selectPath(inner));
  QCOMPARE(usersIsFor(),
           QStringLiteral("For the folder ") +
               QDir::toNativeSeparators(QStringLiteral("chosen/inner")));
  tree->collapse(shownIndexFor(tree, folder));
  QVERIFY2(tree->selectionModel()->isSelected(shownIndexFor(tree, inner)),
           "the hidden row stays selected");
  QCOMPARE(usersIsFor(), wholeStore);
#endif
}

/**
 * @brief While content search results cover the tree, Users is off, as
 *        Delete and Edit are: it would be for the folder of the tree's
 *        hidden row, which no result names. It is back with the tree.
 */
void tst_mainwindow::usersIsOffWhileContentSearchResultsHideTheTree() {
  rebuildWindow([](AppSettings &s) {
    s.useGrepSearch = true;
    s.useAutoclearPanel = false;
  });
  m_window->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_window.data()));
  auto *grep = m_window->findChild<QToolButton *>(QStringLiteral("grepButton"));
  auto *results =
      m_window->findChild<QTreeWidget *>(QStringLiteral("grepResultsList"));
  auto *users = m_window->findChild<QAction *>(QStringLiteral("actionUsers"));
  QVERIFY(grep != nullptr && results != nullptr && users != nullptr);
  m_window->setUiElementsEnabled(true);
  QVERIFY(users->isEnabled());

  grep->setChecked(true);
  m_window->onGrepFinished(
      {{QStringLiteral("work/acme/vpn"), {QStringLiteral("login: alice")}}});
  QTRY_VERIFY(results->isVisible());
  QVERIFY2(!users->isEnabled(), "Users is greyed out over the results");
  // An operation that ends meanwhile does not switch it back on.
  m_window->setUiElementsEnabled(true);
  QVERIFY(!users->isEnabled());
  // The slot itself, as a queued call reaches it.
  bool usersSeen = false;
  {
    ModalDriver driver([&usersSeen](QWidget *w) {
      if (auto *dialog = qobject_cast<UsersDialog *>(w)) {
        usersSeen = true;
        dialog->reject();
        return;
      }
      answerBox(QMessageBox::Ok)(w);
    });
    QVERIFY(QMetaObject::invokeMethod(m_window.data(), "onUsers",
                                      Qt::DirectConnection));
    QVERIFY2(driver.boxTitles.isEmpty(),
             qPrintable(driver.boxTitles.join(QStringLiteral(", "))));
  }
  QVERIFY2(!usersSeen, "no dialog for a folder out of sight");

  m_window->deselect();
  QVERIFY(treeView()->isVisible());
  QVERIFY2(users->isEnabled(), "Users is back with the tree");
}

/**
 * @brief Scan ANT-2026-1299KSWS: a save shows only the entry it wrote
 *        again, when that entry is selected. With "bank" selected, saving
 *        another entry (Add password, or an earlier save reporting late)
 *        used to decrypt "bank" once more and, with "Always copy", put its
 *        password on the clipboard. Saving "bank" itself still shows it.
 */
void tst_mainwindow::savingANewEntryDoesNotShowTheSelectedOneAgain() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the pass stand-in");
#else
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  const QString script = scratch.filePath(QStringLiteral("pass"));
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("#!/bin/sh\ncase \"$1\" in show) echo secret ;; "
            "*) cat >/dev/null ;; esac\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  rebuildWindow([&script](AppSettings &s) {
    s.usePass = true;
    s.passExecutable = script;
    s.useGit = false;
    s.useAutoclearPanel = false;
    s.clipBoardType = Enums::CLIPBOARD_NEVER;
  });
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.usePass = false;
    QtPassSettings::save(s);
  });
  Pass *pass = QtPassSettings::getPass();
  // Whatever the rebuilt window still has queued settles first; then "bank"
  // is the selected row.
  QTest::qWait(200);
  const auto selectBank = [this] {
    return selectListed(m_window.data(), m_storeDir.path(),
                        QStringLiteral("bank")) &&
           treeView()->currentIndex().isValid();
  };
  QSignalSpy shown(pass, &Pass::finishedShow);
  QSignalSpy inserted(pass, &Pass::finishedInsert);

  QVERIFY(selectBank());
  pass->Insert(QStringLiteral("fresh"), QStringLiteral("v\n"), false);
  QTRY_COMPARE_WITH_TIMEOUT(inserted.count(), 1, 10000);
  QTRY_VERIFY_WITH_TIMEOUT(pass->isIdle(), 10000);
  QTest::qWait(100);
  QCOMPARE(shown.count(), 0);

  QVERIFY(selectBank());
  pass->Insert(QStringLiteral("bank"), QStringLiteral("v\n"), true);
  QTRY_COMPARE_WITH_TIMEOUT(inserted.count(), 2, 10000);
  QVERIFY2(shown.count() == 1 || shown.wait(10000),
           "a save of the selected entry shows it again");
  QCOMPARE(shown.first().at(1).toString(), QStringLiteral("bank"));
#endif
}

/**
 * @brief Scan ANT-2026-N5FC0OF0: a fresh install that finds a store that
 *        already works opens without the first-run wizard. The first run
 *        ends there too, or the wizard, opened later for a store that lost
 *        its recipient list, would tick "Use pass" and "Use Git" from what
 *        it detects over the choices saved meanwhile.
 */
void tst_mainwindow::aWorkingStoreEndsTheFirstRun() {
  QtPassSettings::getInstance()->setValue(SettingsConstants::firstRunPending,
                                          true);
  rebuildWindow([](AppSettings &) {});
  QVERIFY(m_window->initSucceeded());
  QVERIFY2(!QtPassSettings::getInstance()->contains(
               SettingsConstants::firstRunPending),
           "set up without the wizard: the first run is over");
}

/**
 * @brief "Add password" opens the entry dialog with every real folder of
 *        the store to choose from, the tree's current folder preselected,
 *        and the store's templates with the folder's default chosen.
 */
void tst_mainwindow::addPasswordOffersTheStoreFolders() {
  const QDir store(m_storeDir.path());
  QVERIFY(store.mkpath(QStringLiteral("offered/deeper")));
  QVERIFY(store.mkpath(QStringLiteral(".hidden-offered/inside")));
  // Store templates, with the deeper folder's own default.
  const QString templatesFile = store.filePath(QStringLiteral(".templates"));
  {
    QFile f(templatesFile);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("[work]\nlogin\nurl\n\n[home]\nlogin\n");
    QFile d(store.filePath(QStringLiteral("offered/deeper/.default_template")));
    QVERIFY(d.open(QIODevice::WriteOnly));
    d.write("home\n");
  }
  const auto cleanup =
      qScopeGuard([&templatesFile] { QFile::remove(templatesFile); });
  QVERIFY(selectPath(store.filePath(QStringLiteral("offered/deeper"))));
  QStringList folders;
  QString current;
  QStringList templates;
  QString chosenTemplate;
  bool escaped = false;
  ModalDriver driver([&](QWidget *w) {
    if (auto *dialog = qobject_cast<PasswordDialog *>(w)) {
      if (auto *box =
              dialog->findChild<QComboBox *>(QStringLiteral("folderBox"))) {
        for (int i = 0; i < box->count(); ++i) {
          folders << box->itemData(i).toString();
        }
        current = box->currentData().toString();
      }
      if (auto *box =
              dialog->findChild<QComboBox *>(QStringLiteral("templateBox"))) {
        for (int i = 0; i < box->count(); ++i) {
          templates << box->itemText(i);
        }
        chosenTemplate = box->currentText();
      }
      dialog->reject();
      return;
    }
    escaped = true;
    answerBox(QMessageBox::Ok)(w);
  });
  auto *add =
      m_window->findChild<QAction *>(QStringLiteral("actionAddPassword"));
  QVERIFY(add != nullptr);
  add->trigger();
  QCOMPARE(driver.seen, 1);
  QVERIFY(!escaped);
  QVERIFY2(folders.contains(QString()), "the store root is offered");
  QVERIFY2(folders.contains(QStringLiteral("offered")),
           qPrintable(folders.join(QStringLiteral(", "))));
  QVERIFY2(folders.contains(QStringLiteral("offered/deeper")),
           qPrintable(folders.join(QStringLiteral(", "))));
  QVERIFY2(!folders.contains(QStringLiteral(".hidden-offered")) &&
               !folders.contains(QStringLiteral(".hidden-offered/inside")),
           qPrintable(QStringLiteral("hidden folders are not offered: ") +
                      folders.join(QStringLiteral(", "))));
  QCOMPARE(current, QStringLiteral("offered/deeper"));
  QCOMPARE(templates,
           (QStringList{QStringLiteral("home"), QStringLiteral("work")}));
  QCOMPARE(chosenTemplate, QStringLiteral("home"));
  QCOMPARE(m_window->focusWidget(), treeView());
}

// A decrypt still pending for the entry that was shown must be dropped when the
// user types in the search box. Otherwise it lands late and paints that entry's
// password under the new heading, and with "Always copy" puts it on the
// clipboard.
void tst_mainwindow::typingInSearchDropsAPendingDecrypt() {
  AppSettings s = QtPassSettings::load();
  s.useSelection = false;
  s.useAutoclear = false;
  s.useOtp = false;
  s.hideContent = false;
  s.displayAsIs = false;
  s.clipBoardType = Enums::CLIPBOARD_ALWAYS;
  QtPassSettings::save(s);

  QClipboard *clip = QApplication::clipboard();
  clip->setText(QStringLiteral("sentinel"));

  // Select an entry: on_treeView_clicked records it as the one being shown and
  // asks for its decrypt (not delivered yet here).
  QVERIFY(
      selectEntry(m_window.data(), m_storeDir.path(), QStringLiteral("forum")));
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_treeView_clicked", Qt::DirectConnection,
      Q_ARG(QModelIndex, treeView()->currentIndex())));

  // The user types another name into the search box before that decrypt lands.
  QVERIFY(QMetaObject::invokeMethod(m_window.data(), "on_lineEdit_textChanged",
                                    Qt::DirectConnection,
                                    Q_ARG(QString, QStringLiteral("d"))));

  // The pending decrypt of "forum" finally arrives: it must be dropped.
  m_window->passShowHandler(QStringLiteral("forum-secret\n"),
                            QStringLiteral("forum"));

  QVERIFY2(browser()->toPlainText().isEmpty(),
           qPrintable("the late decrypt must not paint: " +
                      browser()->toPlainText()));
  QCOMPARE(clip->text(), QStringLiteral("sentinel"));
}

// Adding a password while a symbolic-link folder is selected must be refused,
// not fall back to the store root. A co-writer who planted the link, on the
// root's .gpg-id but not the real folder's, could otherwise read the new entry
// (it would be encrypted to the root recipients). The dialog must never open.
void tst_mainwindow::addPasswordOnLinkedFolderRefused() {
#ifdef Q_OS_WIN
  QSKIP("POSIX symlink semantics; Windows junction handling differs");
#else
  const QDir store(m_storeDir.path());
  QVERIFY(store.mkpath(QStringLiteral(".realfinance")));
  const QString link = store.filePath(QStringLiteral("finance"));
  QVERIFY(QFile::link(store.filePath(QStringLiteral(".realfinance")), link));
  const auto cleanup = qScopeGuard([&link] { QFile::remove(link); });

  QVERIFY(selectPath(link));

  bool dialogOpened = false;
  bool refused = false;
  ModalDriver driver([&](QWidget *w) {
    if (qobject_cast<PasswordDialog *>(w)) {
      dialogOpened = true;
      qobject_cast<QDialog *>(w)->reject();
      return;
    }
    refused = true;
    answerBox(QMessageBox::Ok)(w);
  });
  auto *add =
      m_window->findChild<QAction *>(QStringLiteral("actionAddPassword"));
  QVERIFY(add != nullptr);
  add->trigger();

  QCOMPARE(driver.seen, 1);
  QVERIFY2(refused, "a linked folder must raise the refusal message box");
  QVERIFY2(!dialogOpened,
           "the new-entry dialog must not open for a linked folder");
#endif
}

/**
 * @brief Cancel on the re-encryption progress dialog says so in the status
 *        bar (the backend's cancel flag is not observable from here), and
 *        the end of the run releases the interface.
 */
void tst_mainwindow::reencryptCancelIsReportedInTheStatusBar() {
  m_window->startReencryptPath();
  auto *progress = m_window->findChild<QProgressDialog *>();
  QVERIFY2(progress != nullptr, "a progress dialog must be shown");
  auto *cancel = progress->findChild<QPushButton *>();
  QVERIFY2(cancel != nullptr, "the dialog has its Cancel button");
  cancel->click();
  QCOMPARE(m_window->statusBar()->currentMessage(),
           QStringLiteral("Cancelling re-encryption"));
  m_window->endReencryptPath();
  QVERIFY(treeView()->isEnabled());
}

// With "Always copy to clipboard", opening Edit decrypts the entry to fill the
// dialog; that decrypt must not reach the clipboard - it would replace what the
// user copied to paste into the dialog with the entry's old password.
void tst_mainwindow::editDoesNotClobberClipboardWithAlwaysCopy() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the gpg stand-in");
#else
  // A gpg stand-in that "decrypts" an entry to its own bytes, so showing and
  // editing succeed deterministically, with "Always copy" on.
  QTemporaryDir scratch;
  QVERIFY(scratch.isValid());
  QVERIFY(!rebuildWithFakeGpg(scratch, [](AppSettings &s) {
             s.clipBoardType = Enums::CLIPBOARD_ALWAYS;
             s.useOtp = false;
           }).isEmpty());
  const auto restore = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.clipBoardType = Enums::CLIPBOARD_NEVER;
    QtPassSettings::save(s);
  });

  QVERIFY(
      selectEntry(m_window.data(), m_storeDir.path(), QStringLiteral("bank")));
  // Show the entry: with "Always copy" this copies its password and records it
  // as the shown entry.
  QVERIFY(QMetaObject::invokeMethod(
      m_window.data(), "on_treeView_clicked", Qt::DirectConnection,
      Q_ARG(QModelIndex, treeView()->currentIndex())));
  QTRY_VERIFY_WITH_TIMEOUT(QtPassSettings::backendsIdle(), 20000);

  // The user copies a new password elsewhere, to paste into the edit dialog.
  QClipboard *clip = QApplication::clipboard();
  clip->setText(QStringLiteral("NEW-password"));

  // Re-select the entry (showing it re-resolves the file-system node, which
  // leaves the tree's current index stale) without showing it again, then open
  // Edit and close it; the dialog's decrypt must not touch the clipboard.
  QVERIFY(
      selectEntry(m_window.data(), m_storeDir.path(), QStringLiteral("bank")));
  m_window->setUiElementsEnabled(true);
  auto *panel = m_window->findChild<PasswordDisplayPanel *>();
  QVERIFY(panel != nullptr);
  ModalDriver driver([](QWidget *w) {
    if (auto *dialog = qobject_cast<PasswordDialog *>(w)) {
      dialog->reject();
      return;
    }
    answerBox(QMessageBox::Ok)(w);
  });
  emit panel->editRequested();
  QCOMPARE(driver.seen, 1);

  // Let the dialog's own decrypt land (it is dropped, not copied).
  QTRY_VERIFY_WITH_TIMEOUT(QtPassSettings::backendsIdle(), 20000);
  QCOMPARE(clip->text(), QStringLiteral("NEW-password"));
#endif
}

/**
 * @brief "Export my public key" refuses when another key block holds the
 *        signing key's fingerprint (bound to it as a subkey): gpg --export
 *        would send that key out as the user's (scan finding
 *        ANT-2026-ZQIJE21W).
 */
void tst_mainwindow::exportRefusesAKeyAnotherKeyHolds() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString bob =
      QStringLiteral("4EF2550F79F4E9E68B09F71D693A0AF3FA364E76");
  const QString logPath = QDir(tmp.path()).filePath(QStringLiteral("log"));
  const QString gpg = QDir(tmp.path()).filePath(QStringLiteral("gpg"));
  {
    QFile f(gpg);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(("#!/bin/sh\nprintf '%s\\n' \"$*\" >> '" + logPath +
             "'\ncase \"$*\" in *--list-keys*) printf '"
             "pub:f:2048:1:68C50C4D5A13F642:1:::f::::\\n"
             "fpr:::::::::0E04E56B16E2D91D4C7EDB3C68C50C4D5A13F642:\\n"
             "uid:f::::1::H::Mallory <m@example.org>::::\\n"
             "sub:f:255:22:693A0AF3FA364E76:1::::::a:\\n"
             "fpr:::::::::" +
             bob +
             ":\\n"
             "pub:f:255:22:693A0AF3FA364E76:1:::f::::\\n"
             "fpr:::::::::" +
             bob + ":\\n';; esac\nexit 0\n")
                .toUtf8());
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const auto restore = qScopeGuard([this] {
    AppSettings s = QtPassSettings::load();
    s.passSigningKey.clear();
    s.gpgExecutable = m_gpgPath;
    QtPassSettings::save(s);
    QtPassSettings::getPass()->init(s);
  });
  {
    AppSettings s = QtPassSettings::load();
    s.passSigningKey = bob;
    s.gpgExecutable = gpg;
    QtPassSettings::save(s);
    QtPassSettings::getPass()->init(s);
  }
  int boxes = 0;
  QString text;
  QTimer poker;
  poker.setInterval(20);
  QObject::connect(&poker, &QTimer::timeout, [&boxes, &text]() {
    if (auto *box =
            qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
      ++boxes;
      text = box->text();
      box->accept();
    }
  });
  poker.start();
  m_window->exportPublicKey();
  QFile seen(logPath);
  QTRY_VERIFY2_WITH_TIMEOUT(boxes == 1,
                            qPrintable(seen.open(QIODevice::ReadOnly)
                                           ? QString::fromUtf8(seen.readAll())
                                           : QStringLiteral("no gpg call")),
                            5000);
  poker.stop();
  QVERIFY2(text.contains(QStringLiteral("held by more than one key")),
           qPrintable(text));
  QFile log(logPath);
  QVERIFY(log.open(QIODevice::ReadOnly));
  QVERIFY2(!log.readAll().contains("--export"), "gpg --export must not run");
#endif
}

QTEST_MAIN(tst_mainwindow)
#include "tst_mainwindow.moc"
