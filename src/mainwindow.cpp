// SPDX-FileCopyrightText: 2014 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements MainWindow; the backend signal wiring lives in
 *        connectBackends() and connectPassSignals(), the decrypted-entry
 *        rendering in passShowHandler().
 */
#include "mainwindow.h"
#include "signalcolor.h"
#include "themedicon.h"

#include "qtpasslogging.h"

#include "configdialog.h"
#include "enums.h"
#include "executor.h"
#include "exportpublickeydialog.h"
#include "filecontent.h"
#include "firstrunwizard.h"
#include "menubarpeek.h"
#include "nativegrep.h"
#include "passworddialog.h"
#include "passworddisplaypanel.h"
#include "pathvalidator.h"
#include "plainmessagebox.h"
#include "processinfo.h"
#include "processoutputpanel.h"
#include "qpushbuttonasqrcode.h"
#include "qpushbuttonshowpassword.h"
#include "qpushbuttonwithclipboard.h"
#include "qtpass.h"
#include "qtpasssettings.h"
#include "strayclickguard.h"
#include "templateio.h"
#include "totp.h"
#include "trayicon.h"
#include "ui_mainwindow.h"
#include "usersdialog.h"
#include "util.h"
#include "windowstatestore.h"
#include <QApplication>
#include <QCloseEvent>
#include <QDate>
#include <QDesktopServices>
#include <QDialog>
#include <QDockWidget>
#include <QFileInfo>
#include <QFileSystemModel>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollBar>
#include <QShortcut>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QTextStream>
#include <QTimer>
#include <QTreeWidget>
#include <QUrl>
#include <algorithm>
#include <utility>

/**
 * @brief What the Stop button calls a run.
 * @param pid The kind of command that runs.
 * @return Its command line label ("git pull", "pass init"); "a decrypt" for
 *         a decrypt, whose label the output panel leaves empty; "a command"
 *         when the kind is unknown.
 */
static auto runLabel(Enums::PROCESS pid) -> QString {
  if (pid == Enums::PASS_SHOW) {
    return QCoreApplication::translate("MainWindow", "a decrypt");
  }
  const QString label = Enums::processLabel(pid);
  return label.isEmpty()
             ? QCoreApplication::translate("MainWindow", "a command")
             : label;
}

MainWindow::MainWindow(const QString &searchText, QWidget *parent)
    : QMainWindow(parent), ui(new Ui::MainWindow) {
#ifdef __APPLE__
  // extra treatment for mac os
  // see https://doc.qt.io/qt-6/qkeysequence.html#qt_set_sequence_auto_mnemonic
  qt_set_sequence_auto_mnemonic(true);
#endif
  ui->setupUi(this);

  m_qtPass = new QtPass(this);
  restoreWindow();
  connectBackends();

  // Every Copy binding, not only the first (Ctrl+C): Ctrl+Insert and F16
  // otherwise reached the views' own copy, which put decrypted text on the
  // clipboard bare, without the secret hint or the autoclear.
  const QList<QKeySequence> copyKeys =
      QKeySequence::keyBindings(QKeySequence::StandardKey::Copy);
  for (const QKeySequence &keys : copyKeys) {
    new QShortcut(keys, this, this, &MainWindow::copySelectionOrPassword);
  }

  m_tree = new StoreTree(ui->treeView, this);
  // The tree and the search results take each other's place, and lists,
  // menus and dialogs lie over them: neither takes the rest of a
  // double-click that began on something else.
  m_treeClicks = new StrayClickGuard(ui->treeView);
  m_resultClicks = new StrayClickGuard(ui->grepResultsList);
  m_tree->setStore(QtPassSettings::getPassStore(Util::findPasswordStore()));
  m_tree->setPass(QtPassSettings::getPass());
  connect(m_tree, &StoreTree::searchRefreshed, this,
          &MainWindow::onSearchRefreshed);
  // A reload swaps a model in without rows coming in: a match it brings is
  // told by this alone.
  connect(m_tree, &StoreTree::directoryLoaded, this,
          &MainWindow::selectOwedFirstMatch);
  connect(ui->treeView->selectionModel(), &QItemSelectionModel::currentChanged,
          this, [this](const QModelIndex &current) {
            if (current.isValid()) {
              m_firstMatchOwed = false;
            }
          });
  connect(ui->treeView, &QWidget::customContextMenuRequested, this,
          &MainWindow::showContextMenu);
  connect(ui->treeView, &DeselectableTreeView::emptyClicked, this,
          &MainWindow::deselect);

  initTextBrowser();

  updateProfileBox();

  initDisplayPanel();

  QtPassSettings::getPass()->updateEnv();

  // Install the search-box key filter once, not on every setUiElementsEnabled
  // call.
  ui->lineEdit->installEventFilter(this);
  // Both live in Breeze's "tools area" and get its header palette; see the
  // PaletteChange branch in eventFilter().
  ui->toolBar->installEventFilter(this);
  menuBar()->installEventFilter(this);

  initTimers();

  initToolBarButtons();
  initStatusBar();
  initProcessOutput();

  ui->lineEdit->setClearButtonEnabled(true);
  updateGrepButtonVisibility();

  setUiElementsEnabled(true);

  // No QApplication::quit() here: before exec() it is a documented no-op.
  // main() checks initSucceeded() and exits before show() instead.
  m_qtPass->init();
  // OK is not gated on Util::configIsValid(): an accepted configuration can
  // still lack a .gpg-id, so ask again; only a cancel ends the loop.
  while (!Util::configIsValid(QtPassSettings::load())) {
    if (!config()) {
      return;
    }
  }
  // Set up, with or without the wizard (a fresh install can find a store
  // that already works): a later run of the wizard keeps the saved backend
  // and Git choices. A cancelled first run returned above and keeps it.
  QtPassSettings::getInstance()->remove(SettingsConstants::firstRunPending);
  m_freshStart = false;
  m_initSucceeded = true;

  // Searched as qtpass(1) promises, once the window and its tree are up:
  // filtered at once and an entry named exactly so opened. Setting the
  // text here left it to the search timer, which only highlights. Queued
  // only now: from before the configuration loop, a wizard's nested event
  // loop ran it while no store was set yet.
  if (!searchText.isEmpty()) {
    QTimer::singleShot(0, this,
                       [this, searchText] { applySearchText(searchText); });
  }

  // Initial focus is set in showEvent(): a 10 ms QTimer here could fire
  // before the window was realised (queued ActivationChange, nested exec() in
  // init()) and selectAll() segfaulted inside Qt (#1187, #1188).
}

void MainWindow::connectBackends() {
  connect(m_qtPass, &QtPass::outputReady, this,
          [this](const QString &html) { flashText(html, false, true); });
  connect(m_qtPass, &QtPass::operationFinished, this,
          [this]() { setUiElementsEnabled(true); });
  connect(m_qtPass, &QtPass::statusMessage, this,
          &MainWindow::showStatusMessage);
  connect(m_qtPass, &QtPass::pushRequested, this, &MainWindow::onAutoPush);
  // With automatic push, the push is queued first and the refresh would start
  // as soon as it ends, emptying the browser before a failed push's error was
  // painted. So the refresh waits for the push (see connectPassSignals()). It
  // claims the panel now, as its decrypt would: whatever drops a pending
  // decrypt (another entry, a search, Escape, Edit, an error) drops it too.
  connect(m_qtPass, &QtPass::entryInserted, this, [this]() {
    const QModelIndex index = getCurrentTreeViewIndex();
    const QString file = getFile(index, true);
    Pass *pass = QtPassSettings::getPass();
    // Only the entry the save wrote is shown again, when it is the selected
    // one. After Add, or a save that reports once another row is selected,
    // the selected row is another entry: showing it decrypted it once more
    // and, with "Always copy", put its password on the clipboard.
    if (const QString saved = pass->reportedInsert();
        !saved.isEmpty() &&
        QDir::cleanPath(saved) != QDir::cleanPath(getFile(index, false))) {
      return;
    }
    if (!file.isEmpty() && pass->isPushing()) {
      m_refreshAfterPush = file;
      m_refreshAfterPushOwner = pass;
      m_shownFile = file;
      return;
    }
    on_treeView_clicked(index);
  });
  connect(&m_qtPass->clipboard(), &ClipboardManager::statusMessage, this,
          [this](const QString &message) { showStatusMessage(message); });
  // Both backends: the active one can change through the configuration
  // dialog without a restart.
  connectPassSignals(QtPassSettings::getRealPass());
  connectPassSignals(QtPassSettings::getImitatePass());
  ImitatePass *ipass = QtPassSettings::getImitatePass();
  connect(ipass, &ImitatePass::startReencryptPath, this,
          &MainWindow::startReencryptPath);
  connect(ipass, &ImitatePass::reencryptProgress, this,
          &MainWindow::reencryptProgress);
  connect(ipass, &ImitatePass::endReencryptPath, this,
          &MainWindow::endReencryptPath);
  connect(ipass, &ImitatePass::unexpectedRecipients, this,
          &MainWindow::askReencryptUnexpected);
}

void MainWindow::initTextBrowser() {
  {
    const AppSettings s = QtPassSettings::load();
    if (s.useMonospace) {
      QFont monospace("Monospace");
      monospace.setStyleHint(QFont::Monospace);
      ui->textBrowser->setFont(monospace);
    }
    if (s.noLineWrapping) {
      ui->textBrowser->setLineWrapMode(QTextBrowser::NoWrap);
    }
    clearPanelTimer.setInterval(MS_PER_SECOND * s.autoclearPanelSeconds);
    clearResultsTimer.setInterval(clearPanelTimer.interval());
  }
  ui->textBrowser->setOpenExternalLinks(true);
  ui->textBrowser->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(ui->textBrowser, &QWidget::customContextMenuRequested, this,
          &MainWindow::showBrowserContextMenu);
}

void MainWindow::initDisplayPanel() {
  m_displayPanel = new PasswordDisplayPanel(
      ui->gridLayout, ui->verticalLayoutPassword, this, this);
  connect(m_displayPanel, &PasswordDisplayPanel::copyRequested,
          &m_qtPass->clipboard(), &ClipboardManager::copyText);
  connect(m_displayPanel, &PasswordDisplayPanel::textCopied,
          &m_qtPass->clipboard(), &ClipboardManager::trackCopied);
  connect(ui->textBrowser, &SecretTextBrowser::copied, &m_qtPass->clipboard(),
          &ClipboardManager::trackCopied);
  connect(ui->textBrowser, &SecretTextBrowser::linkCopyRequested,
          &m_qtPass->clipboard(), &ClipboardManager::copyText);
  connect(m_displayPanel, &PasswordDisplayPanel::qrRequested, m_qtPass,
          &QtPass::showTextAsQRCode);
  // Double-click on what is shown edits it, as in the tree.
  // The entry whose rows were double-clicked, not the tree's current row:
  // arrow keys and a right-click move that row without repainting the panel.
  connect(m_displayPanel, &PasswordDisplayPanel::editRequested, this, [this] {
    if (ui->actionEdit->isEnabled() && !m_panelEntry.isEmpty()) {
      editPassword(m_panelEntry);
    }
  });
}

void MainWindow::initTimers() {
  clearPanelTimer.setSingleShot(true);
  connect(&clearPanelTimer, &QTimer::timeout, this,
          [this]() { clearShownEntry(true); });
  clearResultsTimer.setSingleShot(true);
  connect(&clearResultsTimer, &QTimer::timeout, this,
          &MainWindow::clearContentResults);

  searchTimer.setInterval(350);
  searchTimer.setSingleShot(true);

  connect(&searchTimer, &QTimer::timeout, this, &MainWindow::onTimeoutSearch);

  // Safety net: if a backend operation disables the UI but never signals
  // completion, re-enable after a timeout so the window can't get stuck.
  m_uiWatchdog.setSingleShot(true);
  m_uiWatchdog.setInterval(UiWatchdogMs);
  connect(&m_uiWatchdog, &QTimer::timeout, this, [this]() {
    showStatusMessage(tr("Operation timed out; re-enabling interface."));
    // What still runs can be stopped: a store entry built to keep gpg busy
    // holds up everything queued behind it. No timer stops it by itself, as
    // a decrypt may be waiting for a passphrase.
    if (Pass *pass = QtPassSettings::getPass();
        pass != nullptr && !pass->isIdle()) {
      m_stopButton->setToolTip(tr("Stop %1, which is still running")
                                   .arg(runLabel(pass->runningProcess())));
      m_stopButton->show();
    }
    // Drop any in-flight OTP request so a late finishedShow cannot be mistaken
    // for the answer to it.
    cancelOtpRequest();
    setUiElementsEnabled(true);
  });
}

void MainWindow::initProcessOutput() {
  m_processOutput = new ProcessOutputPanel(this);
  addDockWidget(Qt::BottomDockWidgetArea, m_processOutput);
  // After addDockWidget so our preference wins over any cached state
  // QMainWindow applies; restoreWindow() already processed the saved layout.
  m_processOutput->setVisible(QtPassSettings::isShowProcessOutput());
  // From the setting, not isVisible(): the window is not shown yet, so no
  // child of it reports visible.
  ui->actionShowProcessOutput->setChecked(
      QtPassSettings::isShowProcessOutput());
  connect(ui->actionShowProcessOutput, &QAction::toggled, this,
          [this](bool show) {
            m_processOutput->setVisible(show);
            AppSettings s = QtPassSettings::load();
            if (s.showProcessOutput != show) {
              s.showProcessOutput = show;
              QtPassSettings::save(s);
            }
          });

  connect(QtPassSettings::getPass(), &Pass::finishedAnyWithPid, this,
          [this](const QString &out, const QString &err, Enums::PROCESS pid) {
            // Never route potentially-secret output through the panel:
            // PASS_SHOW goes to the text browser (cleared on a timer when
            // "Autoclear panel" is set),
            // PASS_GREP would return password-file lines (#252; it is no
            // longer started, the check stays), and PASS_INSERT
            // is excluded defensively in case a future path uses --echo.
            if (ProcessOutputPanel::isSensitiveProcess(pid)) {
              return;
            }
            if (!out.isEmpty()) {
              onProcessOutput(out, false, pid);
            }
            if (!err.isEmpty()) {
              onProcessOutput(err, true, pid);
            }
          });
}

MainWindow::~MainWindow() {
  // Quit from the tray menu or a SIGTERM never delivers closeEvent(); the
  // window still knows its last geometry here.
  saveWindowState();
  delete m_qtPass;
}

// The signals of one backend that the window answers itself.
void MainWindow::connectPassSignals(Pass *pass) {
  // A failed decrypt never emits finishedShow; drop the pending OTP/copy
  // request so a later decrypt of the same entry is not taken as its answer.
  connect(pass, &Pass::processErrorExit, this, &MainWindow::onOperationError);
  connect(pass, &Pass::critical, this, &MainWindow::critical);
  connect(pass, &Pass::startingExecuteWrapper, this,
          &MainWindow::executeWrapperStarted);
  // The profile box comes back when the queue is done, also after the
  // watchdog released the rest of the interface early.
  connect(pass, &Pass::idle, this, &MainWindow::updateProfileBoxEnabled);
  // The button names what it stops, also once the queue moved on.
  connect(pass, &Pass::startingExecuteWrapper, this, [this, pass]() {
    if (m_stopButton != nullptr && !m_stopButton->isHidden()) {
      m_stopButton->setToolTip(tr("Stop %1, which is still running")
                                   .arg(runLabel(pass->runningProcess())));
    }
  });
  // Nothing left to stop.
  connect(pass, &Pass::idle, this, [this]() {
    if (m_stopButton != nullptr) {
      m_stopButton->hide();
    }
  });
  connect(pass, &Pass::statusMsg, this, &MainWindow::showStatusMessage);
  connect(pass, &Pass::finishedShow, this, &MainWindow::passShowHandler);
  // Both check the file against their own pending request and ignore the
  // rest, so they can stay connected for good.
  connect(pass, &Pass::finishedShow, this, &MainWindow::otpFromFileToClipboard);
  connect(pass, &Pass::finishedShow, this,
          &MainWindow::passwordFromFileToClipboard);
  connect(pass, &Pass::finishedGrep, this, &MainWindow::onGrepFinished);
  // The refresh a save left waiting runs once the last push went through,
  // by name as it was queued before (the save's rewrite of the file may have
  // replaced its row in the tree), and only while the entry still holds the
  // panel and nothing else is queued: queued work would run first, and the
  // refresh would empty the browser of its error. A failed push dropped it
  // (onOperationError()).
  connect(pass, &Pass::finishedGitPush, this, [this, pass]() {
    if (m_refreshAfterPush.isEmpty() || m_refreshAfterPushOwner != pass ||
        pass->isPushing()) {
      return;
    }
    const QString file = std::exchange(m_refreshAfterPush, QString());
    m_refreshAfterPushOwner = nullptr;
    if (file == m_shownFile && pass->isIdle()) {
      ui->passwordName->setText(Util::shownName(file));
      pass->Show(file);
    }
  });
}

// Idempotent; called from closeEvent() and the destructor.
void MainWindow::saveWindowState() {
  QtPassSettings::setGeometry(saveGeometry());
  QtPassSettings::setSavestate(saveState());
}

void MainWindow::focusInput() {
  // findChild() rather than ui->lineEdit: on a fresh-config first launch
  // config() calls setWindowFlags(), which rebuilds the native window, and
  // under Qt 6.11 the QLineEdit was destroyed while ui->lineEdit kept its old
  // address (SIGSEGV in QWidget::testAttribute). findChild() returns null.
  if (!isVisible()) {
    return;
  }
  auto *lineEdit = findChild<QLineEdit *>(QStringLiteral("lineEdit"));
  if (lineEdit == nullptr || !lineEdit->isVisible()) {
    return;
  }
  lineEdit->selectAll();
  lineEdit->setFocus();
  // Only once focus has landed: set in showEvent(), an early return above
  // would consume the one-shot and never retry.
  m_firstShowCompleted = true;
  askAboutSharedStoreId();
}

void MainWindow::askAboutSharedStoreId() {
  // One question at a time: a store switch queued while it is open would
  // put a second one on top of it.
  if (m_askingAboutStoreId) {
    return;
  }
  m_askingAboutStoreId = true;
  const auto done = qScopeGuard([this] { m_askingAboutStoreId = false; });
  Pass *pass = QtPassSettings::getPass();
  const std::optional<QString> id = pass->storeIdKnownForAnotherStore();
  if (!id) {
    return;
  }
  const QString text =
      tr("The signed recipient lists of %1 carry the store ID of another "
         "password store this device knows (%2).\n\nThat is so when this is "
         "that store, moved or copied to this folder. It is also so when "
         "someone copied that store's signed lists into this one.\n\nIs this "
         "the same store, moved or copied by you? With No, those lists stay "
         "refused until a holder of the signing key saves the recipients "
         "again from Users.")
          .arg(QtPassSettings::getPassStore(), *id);
  // Plain text: the store path is in it, and a path that looks like markup
  // must not restyle a question about which store this is.
  QMessageBox box(QMessageBox::Question, tr("Same password store?"), QString(),
                  QMessageBox::Yes | QMessageBox::No, this);
  box.setTextFormat(Qt::PlainText);
  box.setText(text);
  box.setDefaultButton(QMessageBox::No);
  if (box.exec() == QMessageBox::Yes) {
    pass->adoptStoreId(*id);
  }
}

auto MainWindow::event(QEvent *event) -> bool {
  if (event->type() == QEvent::ApplicationPaletteChange) {
    m_themeSwitched = true;
    // Breeze may re-stamp the bars before this arrives (Plasma 6 does):
    // their PaletteChange then found no switch yet, so check them now too.
    QTimer::singleShot(0, this, &MainWindow::dropStaleToolsAreaPalettes);
  }
  return QMainWindow::event(event);
}

void MainWindow::changeEvent(QEvent *event) {
  QWidget::changeEvent(event);
  if (event->type() == QEvent::PaletteChange && m_displayPanel != nullptr) {
    // Desktop switched light/dark. Top-level widgets get PaletteChange
    // (ApplicationPaletteChange goes to QApplication); stylesheets with
    // baked-in palette colours must be re-derived by hand.
    m_displayPanel->refreshPalette();
  }
  if (event->type() == QEvent::ActivationChange && isActiveWindow() &&
      isVisible()) {
    // Defer a tick so the activation dispatch chain unwinds first: calling
    // focusInput() inline has segfaulted on half-rebuilt ui state.
    QMetaObject::invokeMethod(this, &MainWindow::focusInput,
                              Qt::QueuedConnection);
  }
}

void MainWindow::showEvent(QShowEvent *event) {
  QMainWindow::showEvent(event);
  if (m_firstShowCompleted) {
    return;
  }
  // Queued so the platform map and pending rebuilds (setWindowFlags on the
  // wizard path) settle first. focusInput() sets the latch only on success,
  // so a failed lookup retries on the next show.
  QMetaObject::invokeMethod(this, &MainWindow::focusInput,
                            Qt::QueuedConnection);
}

void MainWindow::initToolBarButtons() {
  connect(ui->actionAddPassword, &QAction::triggered, this,
          &MainWindow::addPassword);
  connect(ui->actionAddFolder, &QAction::triggered, this,
          &MainWindow::addFolder);
  connect(ui->actionEdit, &QAction::triggered, this, &MainWindow::onEdit);
  connect(ui->actionDelete, &QAction::triggered, this, &MainWindow::onDelete);
  connect(ui->actionPush, &QAction::triggered, this, &MainWindow::onPush);
  connect(ui->actionUpdate, &QAction::triggered, this, &MainWindow::onUpdate);
  connect(ui->actionUsers, &QAction::triggered, this, &MainWindow::onUsers);
  connect(ui->actionConfig, &QAction::triggered, this, &MainWindow::onConfig);
  connect(ui->actionOtp, &QAction::triggered, this, &MainWindow::onOtp);

  // Menu-only. Quit ends the application, tray icon or not, as in KeePassXC,
  // Telegram and the KDE, GNOME and macOS guidelines (#1788). Close is
  // close(), a hide when "hide on close" is set, like the X button and Alt+F4.
  connect(ui->actionQuit, &QAction::triggered, qApp, &QApplication::quit);
  connect(ui->actionClose, &QAction::triggered, this, &MainWindow::close);
#ifdef Q_OS_MACOS
  // The menu bar is the system's up there; nothing to hide.
  ui->actionShowMenuBar->setVisible(false);
#else
  // The action lives in the menu it hides, so it has to be on the window as
  // well for Ctrl+M to keep working while the bar is gone.
  addAction(ui->actionShowMenuBar);
  ui->actionShowMenuBar->setChecked(QtPassSettings::load().showMenuBar);
  menuBar()->setVisible(ui->actionShowMenuBar->isChecked());
  connect(ui->actionShowMenuBar, &QAction::toggled, this, [this](bool show) {
    menuBar()->setVisible(show);
    AppSettings s = QtPassSettings::load();
    s.showMenuBar = show;
    QtPassSettings::save(s);
  });
  new MenuBarPeek(this, ui->actionShowMenuBar);
#endif
  connect(ui->actionFaq, &QAction::triggered, this, [] {
    QDesktopServices::openUrl(QUrl(QStringLiteral("https://qtpass.org/faq")));
  });
  connect(ui->actionAbout, &QAction::triggered, this, &MainWindow::showAbout);
  connect(ui->actionAboutQt, &QAction::triggered, qApp, &QApplication::aboutQt);

  // The bundled icons take the palette's colour (ThemedIcon), so they
  // read on light and dark themes; only delete keeps a colour of its own.
  ui->actionAddPassword->setIcon(ThemedIcon::fromTheme(
      QStringLiteral("document-new"), QStringLiteral("document-new")));
  ui->actionAddFolder->setIcon(ThemedIcon::fromTheme(
      QStringLiteral("folder-new"), QStringLiteral("folder-new")));
  ui->actionEdit->setIcon(
      ThemedIcon::fromTheme(QStringLiteral("document-properties"),
                            QStringLiteral("document-properties")));
  ui->actionDelete->setIcon(ThemedIcon::fromTheme(QStringLiteral("edit-delete"),
                                                  QStringLiteral("edit-delete"),
                                                  ThemedIcon::Ink::Signal));
  ui->actionPush->setIcon(
      ThemedIcon::fromTheme(QStringLiteral("go-up"), QStringLiteral("go-top")));
  ui->actionUpdate->setIcon(ThemedIcon::fromTheme(QStringLiteral("go-down"),
                                                  QStringLiteral("go-bottom")));
  ui->actionUsers->setIcon(
      ThemedIcon::fromTheme(QStringLiteral("x-office-address-book"),
                            QStringLiteral("x-office-address-book")));
  ui->actionConfig->setIcon(
      ThemedIcon::fromTheme(QStringLiteral("applications-system"),
                            QStringLiteral("applications-system")));
}

void MainWindow::initStatusBar() {
  ui->statusBar->showMessage(tr("Welcome to QtPass %1").arg(VERSION), 2000);

  QPixmap logo = QPixmap::fromImage(QImage(":/artwork/icon.svg"))
                     .scaledToHeight(statusBar()->height());
  auto *logoApp = new QLabel(statusBar());
  logoApp->setPixmap(logo);
  m_stopButton = new QPushButton(tr("Stop"), statusBar());
  m_stopButton->setObjectName(QStringLiteral("stopButton"));
  m_stopButton->setToolTip(
      tr("Stop the gpg, git or pass run that is still going"));
  m_stopButton->hide();
  connect(m_stopButton, &QPushButton::clicked, this, [this]() {
    Pass *pass = QtPassSettings::getPass();
    if (pass == nullptr || pass->isIdle()) {
      m_stopButton->hide();
      return;
    }
    const Enums::PROCESS pid = pass->runningProcess();
    const quint64 run = pass->runningSerial();
    const QString label = runLabel(pid);
    // A decrypt or a search changes nothing. Anything else may be half done
    // when stopped: some entries re-encrypted and others not, a Git step cut
    // off with its lock left behind.
    const bool writes = pid != Enums::PASS_SHOW && pid != Enums::PASS_GREP;
    if (writes) {
      const auto answer = QMessageBox::question(
          this, tr("Stop %1?").arg(label),
          tr("%1 has not finished. Stopping it can leave its change half "
             "done: some entries re-encrypted and others not, or a Git step "
             "cut off, after which Git may refuse to run until "
             ".git/index.lock is removed.\n\nStop it anyway?")
              .arg(label),
          QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
      // The queue may have moved on while the question was open: stop
      // nothing but what was asked about.
      if (answer != QMessageBox::Yes || pass->runningSerial() != run) {
        return;
      }
    }
    m_stopButton->hide();
    if (pass->stopRunning()) {
      showStatusMessage(
          writes ? tr("Stopped %1 before it finished; the store may be "
                      "partly changed.")
                       .arg(label)
                 : tr("Stopped %1.").arg(label));
    }
  });
  statusBar()->addPermanentWidget(m_stopButton);
  statusBar()->addPermanentWidget(logoApp);
}

auto MainWindow::getCurrentTreeViewIndex() -> QModelIndex {
  return ui->treeView->currentIndex();
}

void MainWindow::flashText(const QString &text, const bool isError,
                           const bool isHtml) {
  // setText() applies the current char format to the whole message. Start
  // from an empty one: inherited from a cursor on a linkified URL it carried
  // the anchor, and the message became a link to that address. No colour
  // but red for an error, so text follows runtime light/dark switches (#946).
  QTextCursor cursor = ui->textBrowser->textCursor();
  cursor.clearSelection();
  ui->textBrowser->setTextCursor(cursor);
  QTextCharFormat format;
  if (isError) {
    format.setForeground(SignalColor::signal());
  }
  ui->textBrowser->setCurrentCharFormat(format);

  // Wrapped at word boundaries, a run of hundreds of thousands of letters
  // took Qt seconds to minutes; anywhere, it is linear. Anywhere while the
  // text goes in, then word wrap back unless what is shown has such a run:
  // markup (a link's "<a href") splits a run in the source, not on screen.
  ui->textBrowser->setWordWrapMode(QTextOption::WrapAnywhere);
  if (isHtml) {
    QString _text = text;
    // What was shown before this message: the part the cap may remove.
    // The message itself is never cut, so an entry shown through here
    // (passShowHandler()) stays whole however long it is.
    int older = 0;
    if (!ui->textBrowser->toPlainText().isEmpty()) {
      older = ui->textBrowser->document()->characterCount() - 1;
      _text = ui->textBrowser->toHtml() + _text;
    }
    ui->textBrowser->setHtml(_text);
    // Only the latest output: from the front, up to the start of the first
    // paragraph that ends the excess, within what was shown before (a
    // message that starts a paragraph starts one past it, after the
    // separator).
    QTextDocument *doc = ui->textBrowser->document();
    int cut = qMin(doc->characterCount() - kMaxFlashCharacters, older);
    if (cut > 0) {
      const QTextBlock block = doc->findBlock(cut);
      if (block.isValid() && cut > block.position() && block.next().isValid() &&
          block.next().position() <= older + 1) {
        cut = block.next().position();
      }
      QTextCursor trim(doc);
      trim.setPosition(cut, QTextCursor::KeepAnchor);
      trim.removeSelectedText();
    }
  } else {
    ui->textBrowser->setText(text);
  }
  // The raw text: toPlainText() turns a no-break space into a plain one.
  if (!Util::hasLongUnbrokenRun(ui->textBrowser->document()->toRawText())) {
    ui->textBrowser->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
  }
}

void MainWindow::applyTextBrowserSettings() {
  const AppSettings s = QtPassSettings::load();
  if (s.useMonospace) {
    QFont monospace("Monospace");
    monospace.setStyleHint(QFont::Monospace);
    ui->textBrowser->setFont(monospace);
  } else {
    ui->textBrowser->setFont(QFont());
  }

  if (s.noLineWrapping) {
    ui->textBrowser->setLineWrapMode(QTextBrowser::NoWrap);
  } else {
    ui->textBrowser->setLineWrapMode(QTextBrowser::WidgetWidth);
  }
}

void MainWindow::applyWindowFlagsSettings() {
  const bool wantOnTop = QtPassSettings::isAlwaysOnTop();
  const Qt::WindowFlags flags = windowFlags();
  if (flags.testFlag(Qt::WindowStaysOnTopHint) == wantOnTop) {
    // setWindowFlags() rebuilds the native window, the teardown that left
    // ui->lineEdit dangling (see focusInput()); skip it when nothing changes.
    return;
  }
  // Toggle just this hint; resetting to Qt::Window discarded every other flag.
  const bool wasVisible = isVisible();
  setWindowFlags(wantOnTop ? (flags | Qt::WindowStaysOnTopHint)
                           : (flags & ~Qt::WindowStaysOnTopHint));
  // setWindowFlags() hides a shown window; a window that was not shown yet
  // (first-run wizard from the constructor) is left to its normal show.
  if (wasVisible) {
    show();
  }
}

auto MainWindow::config() -> bool {
  if (m_freshStart) {
    // No usable configuration yet: the wizard finds the programs, the key
    // and the store, and creates the store when it has to.
    FirstRunWizard wizard(this);
    if (wizard.exec() != QDialog::Accepted) {
      return false;
    }
  } else {
    ConfigDialog d(this);
    d.setModal(true);
    if (d.exec() != QDialog::Accepted) {
      return false;
    }
  }

  applyTextBrowserSettings();
  applyWindowFlagsSettings();

  updateProfileBox();
  const AppSettings s = QtPassSettings::load();
  // An open still waiting for the tree was asked of the old view; once
  // re-rooted, it would find that name in the new store. A profile switch
  // ends it by clearing the search text.
  delete m_pendingOpen;
  // A content search still running searched the old store, and its matches
  // would be listed for this one: onGrepFinished() cannot tell. Cancelled,
  // and content-search results on screen go with it (clearPanel()).
  cancelContentSearch();
  if (m_grep.cancelSearch()) {
    QApplication::restoreOverrideCursor();
  }
  clearPanel(false);
  m_tree->setStore(s.passStore);
  // The dialog lay over the tree, and the tree may show another store now.
  m_treeClicks->settle();
  deselect();
  ui->treeView->setCurrentIndex(QModelIndex());

  Pass *activePass = QtPassSettings::getPass();
  activePass->updateEnv();
  m_tree->setPass(activePass);
  // The store or its signing key may be another now. Not before the first
  // show: focusInput() asks then.
  if (m_firstShowCompleted) {
    QMetaObject::invokeMethod(this, &MainWindow::askAboutSharedStoreId,
                              Qt::QueuedConnection);
  }
  clearPanelTimer.setInterval(MS_PER_SECOND * s.autoclearPanelSeconds);
  clearResultsTimer.setInterval(clearPanelTimer.interval());
  m_qtPass->clipboard().setAutoclearTimer();

  updateGitButtonVisibility();
  updateOtpButtonVisibility();
  updateGrepButtonVisibility();
  updateProcessOutputVisibility();
#ifndef Q_OS_MACOS
  // The action's toggled handler shows or hides the bar (and saves again).
  ui->actionShowMenuBar->setChecked(s.showMenuBar);
#endif
  if (s.useTrayIcon && m_tray == nullptr) {
    initTrayIcon();
  } else if (!s.useTrayIcon && m_tray != nullptr) {
    destroyTrayIcon();
  }

  // Stay fresh-start while the configuration is unusable, so the
  // constructor's loop re-runs the wizard. The re-prompt lives there:
  // recursing here never reported a cancel back to the caller.
  if (Util::configIsValid(s)) {
    m_freshStart = false;
  }
  return true;
}

void MainWindow::onUpdate(bool block) {
  ui->statusBar->showMessage(tr("Updating password-store"), 2000);
  if (block) {
    QtPassSettings::getPass()->GitPull_b(Pass::kBlockingPullMs);
  } else {
    QtPassSettings::getPass()->GitPull();
  }
}

void MainWindow::onPush() {
  if (QtPassSettings::isUseGit()) {
    ui->statusBar->showMessage(tr("Updating password-store"), 2000);
    QtPassSettings::getPass()->GitPush();
  }
}

void MainWindow::onAutoPush() {
  if (QtPassSettings::isUseGit()) {
    ui->statusBar->showMessage(tr("Updating password-store"), 2000);
    QtPassSettings::getPass()->GitPushAutomatic();
  }
}

auto MainWindow::getFile(const QModelIndex &index, bool forPass) -> QString {
  return m_tree->fileFor(index, forPass);
}

void MainWindow::on_treeView_clicked(const QModelIndex &index) {
  bool cleared = ui->treeView->currentIndex().flags() == Qt::NoItemFlags;
  QString file = getFile(index, true);
  ui->passwordName->setText(Util::shownName(file));
  if (!file.isEmpty() && !cleared) {
    // Remember what the panel is about to show, so onOtp() can tell whether the
    // code it can see belongs to the entry that is currently selected.
    m_shownFile = file;
    QtPassSettings::getPass()->Show(std::move(file));
  } else {
    m_shownFile.clear();
    clearPanel(false);
    ui->actionEdit->setEnabled(false);
    ui->actionDelete->setEnabled(true);
  }
}

void MainWindow::on_treeView_doubleClicked(const QModelIndex &index) {
  QFileInfo fileOrFolder = m_tree->fileInfo(ui->treeView->currentIndex());

  if (fileOrFolder.isFile()) {
    editPassword(getFile(index, true));
  }
}

void MainWindow::deselect() {
  m_firstMatchOwed = false;
  m_shownFile.clear();
  cancelOtpRequest();
  m_qtPass->clipboard().clear();
  ui->treeView->clearSelection();
  // The current index too: clearSelection() keeps it, and whatever asks for
  // the "current" folder (Users, Add password, Add folder) took the hidden
  // entry it was left on, such as the first hit of a search just emptied.
  ui->treeView->setCurrentIndex(QModelIndex());
  ui->actionEdit->setEnabled(false);
  ui->actionDelete->setEnabled(false);
  ui->passwordName->setText("");
  clearPanel(false);
}

void MainWindow::executeWrapperStarted() {
  m_displayPanel->clear();
  m_panelEntry.clear();
  ui->textBrowser->clear();
  setUiElementsEnabled(false);
  clearPanelTimer.stop();
  if (QtPassSettings::isShowProcessOutput()) {
    m_processOutput->setVisible(true);
  }
}

void MainWindow::passShowHandler(const QString &p_output, const QString &file) {
  // Only the entry we most recently asked to show may repaint the panel; a
  // slower decrypt of an entry the user has since left is dropped, and so is
  // one that arrives after the selection was cleared (deselect, a profile
  // switch): nothing is asked to be shown then.
  if (!file.isEmpty() && file != m_shownFile) {
    // A newer show is pending and releases the interface when it lands;
    // with none (the selection was cleared) nothing else would until the
    // watchdog. setUiElementsEnabled() keeps a re-encryption's lock.
    if (m_shownFile.isEmpty()) {
      setUiElementsEnabled(true);
    }
    return;
  }
  const AppSettings s = QtPassSettings::load();
  refreshMarkedSecrets(s);
  QStringList templ =
      s.useTemplate ? TemplateIO::fieldsIn(s.passTemplate) : QStringList();
  bool allFields = s.useTemplate && s.templateAllFields;
  // A secret the panel hides is a field even when the template doesn't list
  // it: left in the text below the fields, it would show in plain view.
  FileContent fileContent = FileContent::parse(
      p_output, templ, allFields, [this, &s](const QString &name) {
        return m_displayPanel->isSecret(name, s);
      });
  QString output = p_output;
  // Display variant: empty when the password line is itself an otpauth URI, so
  // the shared secret is neither rendered nor copied to the clipboard.
  QString password = fileContent.getPasswordForDisplay();

  // Skipped for an OTP request: the user asked for a code, and two
  // OleSetClipboard calls in one turn can leave the Windows clipboard empty.
  if (m_otpRequestFile.isEmpty() || m_otpRequestFile != file) {
    m_qtPass->clipboard().copyIfAlways(password, p_output);
  }

  m_displayPanel->clear();
  m_panelEntry.clear();

  if (s.hideContent) {
    output = "***" + tr("Content hidden") + "***";
  } else if (s.displayAsIs) {
    // As it is, but not a block per line of millions.
    output = FileContent::boundedForDisplay(p_output);
  } else {
    m_panelEntry = file;
    m_displayPanel->displayFields(password, fileContent.getNamedValues(), s,
                                  s.useOtp ? fileContent.getOtpUri()
                                           : QString());
    output = fileContent.getRemainingDataForDisplay();
  }

  if (s.useAutoclearPanel) {
    clearPanelTimer.start();
  }

  // Shown as it is, the text holds the password and every secret field: no
  // links in it, or a click on a URL-shaped one handed it to the browser.
  flashText(QtPass::formatOutput(std::move(output), QString(), QString(),
                                 !s.displayAsIs || s.hideContent),
            false, true);
  setUiElementsEnabled(true);
}

void MainWindow::otpFromFileToClipboard(const QString &p_output,
                                        const QString &file) {
  // Permanently connected: only the decrypt of the entry onOtp() asked for
  // is ours, everything else belongs to a tree click or a Ctrl+C.
  if (m_otpRequestFile.isEmpty() || file != m_otpRequestFile) {
    return;
  }
  m_otpRequestFile.clear();

  if (p_output.isEmpty()) {
    // Distinguish "could not read the entry" from "entry has no OTP".
    flashText(tr("Could not decrypt this password entry"), true);
    setUiElementsEnabled(true);
    return;
  }

  // passShowHandler ran first for this finishedShow; if it rendered the OTP
  // row, reuse its code (as onOtp()'s fast path does). Otherwise parse:
  // hideContent, displayAsIs or no OTP field.
  const QString shown = m_displayPanel->currentOtpCode();
  if (!shown.isEmpty()) {
    m_qtPass->clipboard().copyText(shown);
    showStatusMessage(tr("OTP code copied to clipboard"));
    setUiElementsEnabled(true);
    return;
  }

  const AppSettings s = QtPassSettings::load();
  // Parse with the same template settings passShowHandler uses, so an OTP
  // field is recognised identically in both paths.
  const QStringList templ =
      s.useTemplate ? TemplateIO::fieldsIn(s.passTemplate) : QStringList();
  const bool allFields = s.useTemplate && s.templateAllFields;
  const FileContent fileContent =
      FileContent::parse(p_output, templ, allFields);

  Totp::Refusal why = Totp::Refusal::None;
  const std::optional<Totp::Settings> settings =
      Totp::parse(fileContent.getOtpUri(), &why);
  if (settings.has_value()) {
    m_qtPass->clipboard().copyText(Totp::generateNow(*settings));
    showStatusMessage(tr("OTP code copied to clipboard"));
  } else {
    // Why, when there is a configuration that gives no code.
    const QString reason = Totp::describe(why);
    flashText(reason.isEmpty() ? tr("No OTP code found in this password entry")
                               : reason,
              true);
  }
  setUiElementsEnabled(true);
}

void MainWindow::clearPanel(bool notify) {
  clearShownEntry(notify);
  clearContentResults();
}

void MainWindow::clearShownEntry(bool notify) {
  m_displayPanel->clear();
  m_panelEntry.clear();
  // A QR code of the password is the password on screen as much as the
  // panel is; it is a popup of its own, not part of the panel.
  m_qtPass->closeQRCode();
  if (notify) {
    QString output = "***" + tr("Password and content hidden") + "***";
    ui->textBrowser->setHtml(output);
  } else {
    ui->textBrowser->setHtml("");
  }
}

void MainWindow::clearContentResults() {
  clearResultsTimer.stop();
  const bool grepWasVisible = ui->grepResultsList->isVisible();
  ui->grepResultsList->clear();
  if (grepWasVisible) {
    showContentResults(false);
    if (m_grep.inGrepMode()) {
      // Left as the button leaves it: a search still running would otherwise
      // hand its partial matches to a content search entered meanwhile.
      cancelContentSearch();
      if (m_grep.leaveGrepMode()) {
        QApplication::restoreOverrideCursor();
      }
      ui->grepButton->blockSignals(true);
      ui->grepButton->setChecked(false);
      ui->grepButton->blockSignals(false);
      ui->lineEdit->blockSignals(true);
      ui->lineEdit->clear();
      ui->lineEdit->blockSignals(false);
      ui->lineEdit->setPlaceholderText(tr("Search password"));
    }
  }
}

void MainWindow::setUiElementsEnabled(bool state) {
  // A running re-encryption owns the UI state: the progress dialog's Cancel is
  // the user's escape hatch and endReencryptPath() releases the interface, so
  // neither an unrelated completion nor the watchdog may re-enable it early.
  if (state && m_reencryptRunning) {
    m_uiWatchdog.stop();
    return;
  }
  // Arm the watchdog while the UI is disabled; disarm once re-enabled.
  if (state) {
    m_uiWatchdog.stop();
  } else {
    m_uiWatchdog.start();
  }
  ui->treeView->setEnabled(state);
  ui->lineEdit->setEnabled(state);
  ui->actionAddPassword->setEnabled(state);
  ui->actionAddFolder->setEnabled(state);
  // Not over content search results: they hide the folder it would be for.
  ui->actionUsers->setEnabled(state && !ui->treeView->isHidden());
  ui->actionConfig->setEnabled(state);
  m_uiEnabled = state;
  updateProfileBoxEnabled();
  const bool uiEnabled = state;
  // is a file selected, and in sight (content search results hide the tree)?
  state &= ui->treeView->currentIndex().isValid() && !ui->treeView->isHidden();
  ui->actionDelete->setEnabled(state);
  ui->actionEdit->setEnabled(state);
  updateGitButtonVisibility(uiEnabled);
  // `state` is now "UI enabled AND a file is selected", which is exactly when
  // generating an OTP makes sense.
  updateOtpButtonVisibility(state);
}

void MainWindow::restoreWindow() {
  // saveGeometry() covers position, size, maximized state and screen;
  // anything applied on top discards it. Centre only when nothing was saved.
  const QByteArray geometry = QtPassSettings::getGeometry();
  if (geometry.isEmpty() || !restoreGeometry(geometry)) {
    WindowStateStore::centreOnCursorScreen(*this);
  }
  restoreState(QtPassSettings::getSavestate(saveState()));
  const AppSettings s = QtPassSettings::load();

  applyWindowFlagsSettings();

  if (s.useTrayIcon && m_tray == nullptr) {
    initTrayIcon();
    // Minimized to the tray only when there is one: without a system tray
    // initTrayIcon() gave up, and a hidden window could not be brought back.
    if (s.startMinimized && m_tray != nullptr) {
      // since we are still in constructor, can't directly hide
      QTimer::singleShot(10, this, &MainWindow::hide);
    }
  } else if (!s.useTrayIcon && m_tray != nullptr) {
    destroyTrayIcon();
  }
}

void MainWindow::onConfig() {
  // No Settings while anything of the store runs or waits, as with the
  // profile box (#2071): the store, backend and programs chosen there apply
  // to what is still queued, so a pending `pass init` re-encrypted the store
  // just picked for the recipients chosen for the other. Asked of the
  // backends: the watchdog releases the interface while a slow gpg or git
  // still runs.
  if (!QtPassSettings::backendsIdle()) {
    critical(tr("Settings not opened"),
             tr("A gpg, Git or pass command is still running or waiting. "
                "Open the settings again once it has finished. If it does "
                "not finish, answer or cancel the PIN or password prompt it "
                "waits for, or restart QtPass. A restart forgets which "
                "folders still need re-encrypting: re-encrypt any folder "
                "whose re-encryption did not finish, or that you moved "
                "entries into, before anything is pushed."));
    return;
  }
  config();
}

void MainWindow::showAbout() {
  QMessageBox::about(
      this, tr("About QtPass"),
      tr("<h3>QtPass %1</h3>"
         "<p>A multi-platform GUI for <a "
         "href=\"https://www.passwordstore.org/\">"
         "pass</a>, the standard Unix password manager.</p>"
         "<p><a href=\"https://qtpass.org/\">qtpass.org</a> &middot; "
         "<a href=\"https://github.com/IJHack/QtPass\">Source and "
         "issues</a></p>"
         "<p>Copyright &copy; 2014&ndash;%2 IJhack. Licensed under the "
         "<a href=\"https://www.gnu.org/licenses/gpl-3.0.html\">GNU GPL "
         "version 3</a> or later.</p>")
          .arg(QStringLiteral(VERSION),
               QString::number(QDate::currentDate().year())));
}

void MainWindow::on_lineEdit_textChanged(const QString &arg1) {
  if (m_grep.inGrepMode())
    return;
  ui->statusBar->showMessage(tr("Looking for: %1").arg(arg1), 1000);
  ui->treeView->expandAll();
  // Drop any decrypt still pending for the entry that was shown: otherwise it
  // keeps its right to the panel and, with "Always copy", the clipboard, and
  // when it lands late it shows that entry's password under the new heading.
  m_shownFile.clear();
  cancelOtpRequest();
  clearPanel(false);
  ui->passwordName->setText("");
  ui->actionEdit->setEnabled(false);
  ui->actionDelete->setEnabled(false);
  searchTimer.start();
}

void MainWindow::onTimeoutSearch() {
  // The tree matches slash-separated paths: on Windows, team\bank typed is
  // team/bank, as exactMatchPath() reads it too.
  QString query = QDir::fromNativeSeparators(ui->lineEdit->text());

  if (query.isEmpty()) {
    ui->treeView->collapseAll();
    deselect();
  }

  // The words are matched literally, in order, with anything in between:
  // "work vpn" finds work/acme/vpn.
  m_tree->setFilter(StoreModel::wordsFilter(query));

  if (m_tree->proxy().rowCount() > 0 && !query.isEmpty()) {
    selectFirstFile();
  } else {
    ui->actionEdit->setEnabled(false);
    ui->actionDelete->setEnabled(false);
  }
  // Folders not listed yet may hold the first match.
  m_firstMatchOwed =
      !query.isEmpty() && !ui->treeView->currentIndex().isValid();
}

void MainWindow::onSearchRefreshed() {
  if (m_grep.inGrepMode() || ui->lineEdit->text().isEmpty()) {
    return;
  }
  // Rows the filter hid before their folder was listed show collapsed.
  ui->treeView->expandAll();
  selectOwedFirstMatch();
}

void MainWindow::selectOwedFirstMatch() {
  if (m_firstMatchOwed && !m_grep.inGrepMode() &&
      !ui->lineEdit->text().isEmpty() && m_tree->proxy().rowCount() > 0) {
    // Making an entry current expands the folders it is in.
    selectFirstFile();
  }
}

void MainWindow::on_lineEdit_returnPressed() {
  qCDebug(lcQtPass) << "on_lineEdit_returnPressed"
                    << m_tree->proxy().rowCount();

  if (m_grep.inGrepMode()) {
    const QString query = ui->lineEdit->text();
    if (!query.isEmpty()) {
      ui->grepResultsList->clear();
      ui->statusBar->showMessage(tr("Searching…"));
      if (m_grep.beginSearch()) {
        QApplication::setOverrideCursor(Qt::WaitCursor);
      }
      QtPassSettings::getPass()->Grep(query, ui->grepCaseButton->isChecked());
    } else {
      cancelContentSearch();
      if (m_grep.cancelSearch()) {
        QApplication::restoreOverrideCursor();
      }
      ui->grepResultsList->clear();
      showContentResults(false);
    }
    return;
  }

  // Return within the search delay acts on the text as typed, not on the
  // tree as the previous text filtered it.
  runPendingSearch();
  if (m_tree->proxy().rowCount() > 0) {
    selectFirstFile();
    on_treeView_clicked(ui->treeView->currentIndex());
  }
}

void MainWindow::runPendingSearch() {
  if (searchTimer.isActive()) {
    searchTimer.stop();
    onTimeoutSearch();
  }
}

void MainWindow::on_grepButton_toggled(bool checked) {
  const AppSettings s = QtPassSettings::load();
  if (checked) {
    m_grep.enterGrepMode();
    ui->lineEdit->setPlaceholderText(tr("Search content (regex)"));
    // Both backends search through NativeGrep (QRegularExpression), so one
    // dialect: PCRE.
    ui->lineEdit->setToolTip(
        tr("Content search uses Perl-compatible regular expressions (PCRE)."));
    ui->lineEdit->clear();
    searchTimer.stop();
    m_tree->setFilter(QRegularExpression());
    ui->grepResultsList->setVisible(false);
    // Keep treeView visible until results arrive
  } else {
    cancelContentSearch();
    if (m_grep.leaveGrepMode()) {
      QApplication::restoreOverrideCursor();
    }
    searchTimer.stop();
    ui->lineEdit->blockSignals(true);
    ui->lineEdit->clear();
    ui->lineEdit->blockSignals(false);
    ui->lineEdit->setPlaceholderText(tr("Search password"));
    ui->lineEdit->setToolTip(QString());
    ui->grepResultsList->clear();
    showContentResults(false);
    m_tree->setFilter(QRegularExpression());
  }
}

void MainWindow::refreshMarkedSecrets(const AppSettings &s) {
  if (s.hidePassword) {
    m_displayPanel->setMarkedSecrets(
        TemplateIO::secretFieldsIn(s.passTemplate) +
        TemplateIO::readSecretFields(s.passStore));
  }
}

auto MainWindow::grepLineForDisplay(const QString &line,
                                    const AppSettings &s) const -> QString {
  const QString hidden =
      QStringLiteral("***") + tr("hidden") + QStringLiteral("***");
  if (NativeGrep::isOtpMarker(line)) {
    return tr("One-time password secret: %1").arg(hidden);
  }
  // The panel's own rules: the password and a field it would put behind
  // the eye button keep their value out of the list too.
  if (NativeGrep::isPasswordMatch(line)) {
    return m_displayPanel->hides(QObject::tr("Password"), s)
               ? tr("Password: %1").arg(hidden)
               : NativeGrep::passwordMatchText(line);
  }
  if (const qsizetype colon = line.indexOf(QLatin1Char(':')); colon > 0) {
    if (m_displayPanel->hides(line.left(colon).trimmed(), s)) {
      return line.left(colon + 1) + QLatin1Char(' ') + hidden;
    }
  }
  return line;
}

void MainWindow::onGrepFinished(
    const QList<QPair<QString, QStringList>> &results) {
  // Both backends stay connected, each with its own search: a search the
  // other backend was still running when Settings switched backends is not
  // this one, whatever the controller's state, and searched another store.
  // Dropped before it can end (or be taken for) the current search.
  if (const QObject *from = sender();
      from != nullptr && from != QtPassSettings::getPass()) {
    return;
  }
  const GrepSearchController::FinishOutcome outcome = m_grep.finishSearch();
  if (outcome.restoreCursor) {
    QApplication::restoreOverrideCursor();
  }
  // Re-enable the UI before the discard check so a cancelled search can never
  // leave controls disabled.
  setUiElementsEnabled(true);
  if (outcome.discard) {
    return;
  }
  if (!m_grep.inGrepMode())
    return;
  ui->grepResultsList->clear();
  // Other rows from here on, also when the list was shown already.
  m_resultClicks->settle();
  if (results.isEmpty()) {
    ui->statusBar->showMessage(tr("No matches found."), 3000);
    showContentResults(false);
    return;
  }
  const AppSettings s = QtPassSettings::load();
  const bool hideContent = s.hideContent;
  refreshMarkedSecrets(s);
  int totalLines = 0;
  int entries = 0;
  bool stopped = false;
  for (const auto &pair : results) {
    if (NativeGrep::isStoppedMarker(pair)) {
      stopped = true;
      continue;
    }
    ++entries;
    auto *entryItem = new QTreeWidgetItem(ui->grepResultsList);
    entryItem->setText(0, pair.first);
    entryItem->setData(0, Qt::UserRole, pair.first);
    for (const QString &line : pair.second) {
      auto *lineItem = new QTreeWidgetItem(entryItem);
      // The marker is no content: shown as it is with hidden content too,
      // and not counted as a match.
      if (NativeGrep::isMoreMarker(line)) {
        lineItem->setText(0, tr("… more matches in this entry"));
      } else {
        lineItem->setText(0, hideContent ? "***" + tr("Content hidden") + "***"
                                         : grepLineForDisplay(line, s));
        ++totalLines;
      }
      lineItem->setData(0, Qt::UserRole, pair.first);
    }
  }
  ui->grepResultsList->expandAll();
  showContentResults(true);
  if (stopped) {
    // The search stopped there; more entries may match.
    ui->statusBar->showMessage(
        tr("Showing the first %n match(es); search for something narrower "
           "to see the rest.",
           nullptr, totalLines),
        10000);
  } else {
    ui->statusBar->showMessage(tr("Found %n match(es)", nullptr, totalLines) +
                                   " " +
                                   tr("in %n entr(ies).", nullptr, entries),
                               3000);
  }
  // The results' own deadline: restarting the entry's timer here gave an
  // entry still on the panel a second period, and an operation that stops
  // the entry's timer left the results up with none.
  if (s.useAutoclearPanel)
    clearResultsTimer.start();
}

void MainWindow::on_grepResultsList_itemClicked(QTreeWidgetItem *item,
                                                int /*column*/) {
  const AppSettings s = QtPassSettings::load();
  const QString entry = item->data(0, Qt::UserRole).toString();
  if (entry.isEmpty())
    return;
  const QString fullPath =
      QDir::cleanPath(Util::joinPath(s.passStore, entry + ".gpg"));
  // Persistent: setCurrentIndex() runs the selection handlers, which can
  // change the model before the click is handled.
  const QPersistentModelIndex proxyIndex(m_tree->indexFor(fullPath));
  if (!proxyIndex.isValid())
    return;
  ui->treeView->setCurrentIndex(proxyIndex);
  if (!proxyIndex.isValid())
    return;
  on_treeView_clicked(proxyIndex);
  if (s.hideContent || s.useAutoclearPanel)
    ui->grepResultsList->clear();
  showContentResults(false);
  ui->treeView->scrollTo(proxyIndex);
  ui->treeView->setFocus();
}

void MainWindow::showContentResults(bool shown) {
  // One takes the other's place under the pointer: the rest of a
  // double-click that made it so is not for the rows now there.
  if (ui->treeView->isHidden() != shown) {
    (shown ? m_resultClicks : m_treeClicks)->settle();
  }
  ui->grepResultsList->setVisible(shown);
  ui->treeView->setVisible(!shown);
  if (shown) {
    // The tree's current entry is out of sight: Delete, Edit and OTP would
    // act on it, not on a result. Opening a result shows the tree again.
    ui->actionDelete->setEnabled(false);
    ui->actionEdit->setEnabled(false);
    // Users would be for the tree's folder, which no result names.
    ui->actionUsers->setEnabled(false);
    updateOtpButtonVisibility(false);
  } else {
    // Users needs no entry: with nothing selected it is for the store.
    ui->actionUsers->setEnabled(m_uiEnabled);
    if (ui->treeView->selectionModel()->hasSelection()) {
      // Only for an entry still selected: with nothing selected there is
      // no entry for Edit and Delete to act on.
      setUiElementsEnabled(m_uiEnabled);
    }
  }
}

void MainWindow::cancelContentSearch() {
  QtPassSettings::getRealPass()->CancelGrep();
  QtPassSettings::getImitatePass()->CancelGrep();
}

void MainWindow::selectFirstFile() {
  // The entry named exactly as typed wins: with folders sorted first, the
  // depth-first walk found team/bank before bank.
  QModelIndex index = exactMatch();
  if (!index.isValid()) {
    index = firstFile(m_tree->rootIndex());
  }
  ui->treeView->setCurrentIndex(index);
}

namespace {
/// The most folders Add password's folder picker lists from the store.
constexpr qsizetype kMaxNewEntryFolders = 10000;
/// The most characters of folder path Add password's folder picker lists.
constexpr qsizetype kMaxNewEntryFolderChars = qsizetype{1} << 20;

/**
 * @brief @p path with each part below @p store spelled as stored on disk.
 *
 * Where the file system ignores case, "Bank.gpg" exists while the file is
 * bank.gpg, and the tree knows the entry only by that spelling.
 * @param store The store folder.
 * @param path An existing file in the store.
 * @return @p path itself when every part is spelled as stored, otherwise
 *         the path with the stored spelling.
 */
auto spelledAsStored(const QString &store, const QString &path) -> QString {
  const QStringList parts = QDir(store).relativeFilePath(path).split(
      QLatin1Char('/'), Qt::SkipEmptyParts);
  QDir dir(store);
  bool respelled = false;
  for (int i = 0; i < parts.size(); ++i) {
    const bool leaf = i == parts.size() - 1;
    const QStringList names =
        dir.entryList((leaf ? QDir::Files : QDir::Dirs) | QDir::Hidden |
                      QDir::NoDotAndDotDot);
    QString name = parts.at(i);
    if (!names.contains(name)) {
      const auto stored = std::find_if(
          names.cbegin(), names.cend(), [&name](const QString &candidate) {
            return candidate.compare(name, Qt::CaseInsensitive) == 0;
          });
      if (stored == names.cend()) {
        return path;
      }
      name = *stored;
      respelled = true;
    }
    if (leaf) {
      return respelled ? QDir::cleanPath(Util::joinPath(dir.path(), name))
                       : path;
    }
    if (!dir.cd(name)) {
      return path;
    }
  }
  return path;
}
} // namespace

auto MainWindow::exactMatchPath() -> QString {
  const QString text = QDir::fromNativeSeparators(ui->lineEdit->text());
  const QString store = QtPassSettings::getPassStore();
  // A name may begin or end with a space: " bank" is that entry, not bank.
  // Only when no entry is named so are spaces around the text dropped.
  for (const QString &typed : {text, text.trimmed()}) {
    if (typed.isEmpty()) {
      continue;
    }
    const QString path =
        QDir::cleanPath(Util::joinPath(store, typed + QStringLiteral(".gpg")));
    if (PathValidator::isPathInStore(store, path) && QFileInfo(path).isFile()) {
      return spelledAsStored(store, path);
    }
  }
  return {};
}

auto MainWindow::exactMatch() -> QModelIndex {
  const QString path = exactMatchPath();
  if (path.isEmpty()) {
    return {};
  }
  // indexFor() maps through the filter: a row the filter hides is no match.
  const QModelIndex index = m_tree->indexFor(path);
  if (!index.isValid() || !m_tree->fileInfo(index).isFile()) {
    return {};
  }
  return index;
}

void MainWindow::applySearchText(const QString &text) {
  // A name search: content search, left on, kept its results over the tree
  // and ignored the text.
  if (ui->grepButton->isChecked()) {
    ui->grepButton->setChecked(false);
  }
  delete m_pendingOpen;
  ui->lineEdit->setText(text);
  // Filter now, not after the search delay: the timer would leave the tree
  // as the previous text filtered it.
  searchTimer.stop();
  onTimeoutSearch();
  if (const QModelIndex exact = exactMatch(); exact.isValid()) {
    openExactMatch(exact);
    return;
  }
  // The tree loads folders in the background: at start, or right after the
  // window is shown again, an entry that exists may not be in it yet. Try
  // again as folders finish loading, for a few seconds, unless the search
  // text changes meanwhile: any change ends the wait, even one typed back to
  // this text, which is a new search that has not asked to open anything.
  if (exactMatchPath().isEmpty()) {
    return;
  }
  auto *pending = new QObject(this);
  m_pendingOpen = pending;
  QTimer::singleShot(5000, pending, &QObject::deleteLater);
  // Disconnected at once: with deleteLater() alone, a folder that finished
  // loading before the deletion still ran the open, or ran it twice.
  const auto stop = [this, pending] {
    disconnect(m_tree, nullptr, pending, nullptr);
    disconnect(ui->lineEdit, nullptr, pending, nullptr);
    pending->deleteLater();
  };
  connect(ui->lineEdit, &QLineEdit::textChanged, pending, stop);
  connect(m_tree, &StoreTree::directoryLoaded, pending,
          [this, stop](const QString &) {
            searchTimer.stop();
            onTimeoutSearch();
            if (const QModelIndex exact = exactMatch(); exact.isValid()) {
              stop();
              openExactMatch(exact);
            }
          });
}

void MainWindow::openExactMatch(const QModelIndex &index) {
  // Made current here, not left to the filter pass before: the tree may have
  // moved its current row since, and with none on_treeView_clicked() only
  // names the entry without decrypting it.
  ui->treeView->setCurrentIndex(index);
  on_treeView_clicked(index);
}

auto MainWindow::firstFile(QModelIndex parentIndex) -> QModelIndex {
  StoreModel &proxy = m_tree->proxy();
  int numRows = proxy.rowCount(parentIndex);
  for (int row = 0; row < numRows; ++row) {
    QModelIndex index = proxy.index(row, 0, parentIndex);
    if (m_tree->fileInfo(index).isFile()) {
      return index;
    }
    if (proxy.hasChildren(index)) {
      QModelIndex childFile = firstFile(index);
      if (childFile.isValid())
        return childFile;
    }
  }
  return {};
}

// Guards the input dialogs (create, move, rename) against names like
// "../../etc/passwd" or absolute paths escaping the store root.
auto MainWindow::confirmPathInStore(const QString &candidate) -> bool {
  if (PathValidator::isPathInStore(QtPassSettings::getPassStore(), candidate)) {
    return true;
  }
  QMessageBox::warning(this, tr("Invalid name"),
                       tr("That name would resolve outside the password "
                          "store. Please choose a different name."));
  return false;
}

void MainWindow::setPassword(const QString &file, bool isNew) {
  const AppSettings s = QtPassSettings::load();
  PasswordDialog d(QtPassSettings::getPass(), s, file, isNew, this);
  // A copy out of the editor is autocleared like one from the display.
  connect(&d, &PasswordDialog::copied, &m_qtPass->clipboard(),
          &ClipboardManager::trackCopied);

  if (isNew) {
    const QString storePath = s.passStore;
    QString folder = m_tree->currentDir(false);
    if (folder.isEmpty()) {
      folder = storePath;
    }
    // A tree folder that is, or lies behind, a symbolic link is not part of the
    // store (Users and re-encryption refuse it the same way). Adding here would
    // silently fall back to the store root and encrypt the new entry to the
    // root's recipients - which a co-writer who planted the link, and is on the
    // root list but not the real folder's, can then read. Refuse instead.
    if (refuseLinkedFolder(folder)) {
      return;
    }
    // Folders to pick from, the tree's current one preselected. Real folders
    // only: a linked or junctioned one would write the entry outside the store.
    // Bounded, as a co-writer decides how many there are and how long their
    // paths get.
    const QString current = QDir(storePath).relativeFilePath(folder);
    d.setNewEntryLocation(storePath,
                          Util::newEntryFolders(storePath, current,
                                                kMaxNewEntryFolders,
                                                kMaxNewEntryFolderChars),
                          current);
    QHash<QString, QStringList> templates =
        TemplateIO::readTemplates(storePath);
    if (!templates.isEmpty()) {
      QString defaultTemplate =
          TemplateIO::getFolderTemplate(folder, storePath);
      d.setAvailableTemplates(templates, defaultTemplate);
    }
  }

  if (!d.exec()) {
    ui->treeView->setFocus();
    return;
  }
  // The dialog went away when the entry was saved, not at a click.
  settleClicks();
}

void MainWindow::settleClicks() {
  m_treeClicks->settle();
  m_resultClicks->settle();
}

void MainWindow::addPassword() { setPassword(QString()); }

auto MainWindow::confirmDeletion(const QString &file, bool isDir) -> bool {
  const QString path = QDir::separator() + file;
  // As the platform writes paths: backslashes only on Windows, never a mix.
  // On one line: a name from the store may hold a line feed (Unix allows
  // one), which drew lines of its own into the question.
  const QString shown =
      Util::displayable(QDir::toNativeSeparators(path), false);
  if (!isDir) {
    return PlainMessageBox::askYes(
        this, tr("Delete password?"),
        tr("Are you sure you want to delete %1?").arg(shown));
  }
  // Whole sentences, not a question stitched from pieces: a verb-final
  // language cannot put the rest of the question after the path.
  // Plain text, as every box quoting the store: the path is a name other
  // writers control, and as rich text "a  b" would also show as "a b".
  QString question =
      tr("Are you sure you want to delete %1 and the whole content?")
          .arg(shown);
  // A link, junction or special file inside is as unexpected as a stray
  // plain file: the walker leaves them out of content and reports them.
  QStringList skipped;
  QStringList unlisted;
  const QString root = m_tree->fileSystem().rootPath();
  const QStringList content =
      Util::regularFilesUnder(root + path, {QStringLiteral("*")}, &skipped,
                              Util::HiddenEntries::Skip, &unlisted);
  const bool unexpected =
      !skipped.isEmpty() ||
      std::any_of(content.cbegin(), content.cend(), [](const QString &entry) {
        return QFileInfo(entry).suffix() != QLatin1String("gpg");
      });
  if (unexpected) {
    question += QStringLiteral("\n\n") +
                tr("Attention: there are unexpected files in the given "
                   "folder, check them before continuing.");
  }
  // A folder the walk cannot read is not empty but unknown: whatever it
  // holds goes too, or stays behind when the removal cannot list it.
  if (unlisted.size() == 1) {
    //: %1 is a folder in the password store, such as /Work/bank.
    const QString one =
        tr("%1 could not be read, so what it holds is unknown.")
            .arg(Util::displayable(
                QDir::toNativeSeparators(
                    QDir::separator() +
                    QDir(root).relativeFilePath(unlisted.first())),
                false));
    question += QStringLiteral("\n\n") + one;
  } else if (unlisted.size() > 1) {
    //: Only shown for two or more folders; one folder is named instead.
    const QString many =
        tr("%n folder(s) in it could not be read, so what they hold "
           "is unknown.",
           nullptr, static_cast<int>(unlisted.size()));
    question += QStringLiteral("\n\n") + many;
  }
  return PlainMessageBox::askYes(this, tr("Delete folder?"), question);
}

auto MainWindow::confirmLinkRemoval(const QString &file) -> bool {
  // Only the link goes (ImitatePass::Remove unlinks it); nothing behind it
  // is looked at or mentioned.
  return PlainMessageBox::askYes(
      this, tr("Delete link?"),
      tr("%1 is a symbolic link or junction. Remove the link? What it "
         "points to is left alone.")
          .arg(Util::displayable(QDir::separator() + file, false)));
}

void MainWindow::onDelete() {
  const QModelIndex currentIndex = ui->treeView->currentIndex();
  // While content search results hide the tree, its current entry is not
  // what the user looks at (the Delete key comes here directly).
  if (!currentIndex.isValid() || ui->treeView->isHidden()) {
    // Otherwise the whole password directory would be deleted (#556).
    return;
  }

  const bool isDir = !m_tree->fileInfo(currentIndex).isFile();
  // The current row itself, as the check above: currentDir() is the store
  // for a row that is current without being selected.
  const QString file =
      isDir ? m_tree->dirFor(currentIndex, true) : getFile(currentIndex, true);
  const QString folder =
      m_tree->fileSystem().rootPath() + QDir::separator() + file;
  const bool linkedFolder = isDir && Util::isLinkedFolder(folder);

  if (!linkedFolder && refuseLinkedFolder(folder)) {
    // Behind a link: deleting would reach outside the store.
    return;
  }
  const bool confirmed =
      linkedFolder ? confirmLinkRemoval(file) : confirmDeletion(file, isDir);
  if (!confirmed) {
    return;
  }
  QtPassSettings::getPass()->Remove(file, isDir);
}

void MainWindow::cancelOtpRequest() {
  m_otpRequestFile.clear();
  m_copyRequestFile.clear();
}

void MainWindow::onOperationError() {
  cancelOtpRequest();
  // executeWrapperStarted() emptied the panel and the browser when the
  // operation started (a refusal says so too); what is left to forget is
  // which entry the panel was about to show.
  m_shownFile.clear();
  // A save's refresh waiting for its push is dropped: it would clear the
  // push's error (or whatever failed before it) from the browser.
  m_refreshAfterPush.clear();
  m_refreshAfterPushOwner = nullptr;
}

// Derives the code in-process from one decrypt, so it works with either
// backend on every platform; otpFromFileToClipboard() finishes the job.
void MainWindow::onOtp() {
  if (ui->treeView->isHidden()) {
    return;
  }
  QString file = getFile(ui->treeView->currentIndex(), true);
  if (file.isEmpty()) {
    flashText(tr("No password selected for OTP generation"), true);
    return;
  }
  if (!QtPassSettings::isUseOtp()) {
    // Normally unreachable (the action is hidden), but never fail silently.
    flashText(tr("No OTP code found in this password entry"), true);
    return;
  }

  // Fast path: the panel shows a live code, so no decrypt, and one clipboard
  // write (two setMimeData calls in one turn can empty the Windows
  // clipboard). Only for *this* entry: arrow keys and right-click move
  // currentIndex without QTreeView::clicked, so the code may be another's.
  const QString shown =
      (m_shownFile == file) ? m_displayPanel->currentOtpCode() : QString();
  if (!shown.isEmpty()) {
    m_qtPass->clipboard().copyText(shown);
    showStatusMessage(tr("OTP code copied to clipboard"));
    return;
  }

  // Fallback: decrypt once. The request file keeps passShowHandler from
  // copying the password and tells otpFromFileToClipboard its answer.
  m_otpRequestFile = file;
  setUiElementsEnabled(false);
  // Keep the marker in step so a second request takes the fast path; safe as
  // executeWrapperStarted() clears the panel, so a failed decrypt shows none.
  m_shownFile = file;
  QtPassSettings::getPass()->Show(std::move(file));
}

void MainWindow::onEdit() {
  if (ui->treeView->isHidden()) {
    return;
  }
  QString file = getFile(ui->treeView->currentIndex(), true);
  editPassword(file);
}

void MainWindow::onUsers() {
  // Content search results hide the tree (a shortcut comes here directly):
  // the folder would be one the user does not see.
  if (ui->treeView->isHidden()) {
    return;
  }
  // The folder the tree shows as chosen, else the store: not a row that is
  // only current (the focus a closed dialog handed back made the first row
  // current), and not one selected inside a folder collapsed again. The
  // list written for such a folder left the store's own list as it was, so
  // someone removed "from the store" kept reading everything outside it.
  const QModelIndex picked = m_tree->selectedIndex();
  const QString dir =
      m_tree->dirFor(m_tree->isShown(picked) ? picked : QModelIndex(), false);
  if (refuseLinkedFolder(dir)) {
    return;
  }

  UsersDialog d(QtPassSettings::getPass(), QtPassSettings::load(), dir, this);
  if (!d.exec()) {
    ui->treeView->setFocus();
  }
}

void MainWindow::messageAvailable(const QString &message) {
  show();
  raise();
  if (message.isEmpty()) {
    focusInput();
  } else {
    ui->treeView->expandAll();
    applySearchText(message);
  }
}

void MainWindow::updateProfileBox() {
  const Profiles profiles = QtPassSettings::getProfiles();
  bool activeGone = false;

  if (profiles.isEmpty()) {
    ui->profileWidget->hide();
  } else {
    ui->profileWidget->show();
    // A refill is no choice of the user's: clearing and adding items moves
    // the current text, which would otherwise switch profiles.
    const QSignalBlocker quiet(ui->profileBox);
    ui->profileBox->clear();
    for (auto i = profiles.cbegin(); i != profiles.cend(); ++i) {
      if (!i.key().isEmpty()) {
        ui->profileBox->addItem(i.key());
      }
    }
    ui->profileBox->model()->sort(0);
    int index = ui->profileBox->findText(QtPassSettings::getProfile());
    if (index != -1) { //  -1 for not found
      ui->profileBox->setCurrentIndex(index);
    } else if (ui->profileBox->count() > 0) {
      // The active profile is gone (removed in Settings): the box shows the
      // first one, and the settings and backend must follow it, or the
      // removed profile's store stays in use behind it.
      ui->profileBox->setCurrentIndex(0);
      activeGone = true;
    }
  }
  if (activeGone) {
    on_profileBox_currentTextChanged(ui->profileBox->currentText());
  }
  updateProfileBoxEnabled();
}

void MainWindow::updateProfileBoxEnabled() {
  // No profile switch while anything of the store runs or waits: the
  // backend's store and environment would change under it, and what is
  // still queued (a push after a save, say) would finish for the other
  // profile (#2071). Asked of the backend, not only of the interface: the
  // watchdog releases the interface while a slow gpg or git still runs.
  // Every backend: one kept from before a switch of backend may still
  // run what was queued on it.
  ui->profileBox->setEnabled(m_uiEnabled && ui->profileBox->count() > 1 &&
                             QtPassSettings::backendsIdle());
}

void MainWindow::on_profileBox_currentTextChanged(const QString &name) {
  if (m_freshStart || name == QtPassSettings::getProfile()) {
    return;
  }
  // The box is disabled while anything runs; should a change come through
  // anyway, the active profile stays and the box says so again.
  if (!m_uiEnabled || !QtPassSettings::backendsIdle()) {
    const QSignalBlocker quiet(ui->profileBox);
    ui->profileBox->setCurrentText(QtPassSettings::getProfile());
    return;
  }
  // A content search runs outside the queue: leaving grep mode cancels it,
  // so its results for the old store are dropped, not shown for the new.
  if (m_grep.inGrepMode()) {
    ui->grepButton->setChecked(false);
  }

  ui->lineEdit->clear();

  const Profile prof = QtPassSettings::getProfiles().value(name);
  AppSettings s = QtPassSettings::load();
  s.activeProfile = name;
  s.passStore = prof.path;
  s.passSigningKey = prof.signingKey;
  // The profile's own Git flags are not written over the Git page's: every
  // profile without flags of its own falls back to those.
  // QtPassSettings::loadEffective() applies them while the profile is active.
  QtPassSettings::save(s);
  ui->statusBar->showMessage(tr("Profile changed to %1").arg(name), 2000);

  QtPassSettings::getPass()->updateEnv();

  m_tree->setStore(QtPassSettings::getPassStore());
  // The tree shows another store: a click on its way, such as the second
  // of a double-click on the profile, is not for an entry of that store.
  m_treeClicks->settle();
  deselect();
  ui->treeView->setCurrentIndex(QModelIndex());
  // Queued: the selector's popup closes first.
  QMetaObject::invokeMethod(this, &MainWindow::askAboutSharedStoreId,
                            Qt::QueuedConnection);
}

void MainWindow::initTrayIcon() {
  m_tray = new TrayIcon(this);
  if (!m_tray->getIsAllocated()) {
    destroyTrayIcon();
    return;
  }
#ifndef Q_OS_MACOS
  m_tray->addToggle(ui->actionShowMenuBar);
#endif
}

void MainWindow::destroyTrayIcon() {
  delete m_tray;
  m_tray = nullptr;
}

void MainWindow::closeEvent(QCloseEvent *event) {
  // Save in both branches: a tray user only ever hides the window, and
  // used to quit through the tray menu with nothing ever written.
  saveWindowState();
  // Only with a tray icon to come back from: without one (none asked for, or
  // no system tray in this session) a hidden QtPass ran on invisibly, with the
  // last entry in its window and the password on the clipboard.
  if (QtPassSettings::isHideOnClose() && m_tray != nullptr) {
    this->hide();
    event->ignore();
  } else {
    m_qtPass->clipboard().clear();
    event->accept();
    // A visible QSystemTrayIcon keeps the application alive, so
    // quitOnLastWindowClosed never fires; quit explicitly.
    QApplication::quit();
  }
}

auto MainWindow::eventFilter(QObject *obj, QEvent *event) -> bool {
  if ((obj == ui->toolBar || obj == menuBar()) &&
      event->type() == QEvent::PaletteChange) {
    // Breeze gives these bars a "header" palette and, after a runtime
    // light/dark switch, stamps the previous theme's colours back from a
    // cached kdeglobals, hiding the toolbar icons. Deferred so we never
    // re-enter the style while it is still applying its palette.
    QTimer::singleShot(0, this, &MainWindow::dropStaleToolsAreaPalettes);
  }
  if (obj == ui->lineEdit && event->type() == QEvent::KeyPress) {
    auto *key = dynamic_cast<QKeyEvent *>(event);
    if (key != nullptr && key->key() == Qt::Key_Down) {
      // Into whichever list is in sight: the tree, or content search results.
      // Focus makes the list's first item current.
      if (ui->treeView->isHidden()) {
        ui->grepResultsList->setFocus();
      } else {
        // Down within the search delay: filter first, or the focus makes
        // the first entry of the tree as the previous text left it current
        // and Return opens that one.
        runPendingSearch();
        ui->treeView->setFocus();
      }
    }
    // Return ends at the search box: QLineEdit emits returnPressed() and
    // leaves the key unaccepted, so keyPressEvent() would open the tree's
    // current entry as well. In content search that is an entry nobody
    // asked for; by name, the first hit a second time.
    if (key != nullptr &&
        (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)) {
      ui->lineEdit->event(event);
      event->accept();
      return true;
    }
  }
  return QObject::eventFilter(obj, event);
}

// Only once the application palette changed (see m_themeSwitched): a bar
// whose active Window lightness is far from the application's shows the
// other theme.
void MainWindow::dropStaleToolsAreaPalettes() {
  if (!m_themeSwitched) {
    return;
  }
  constexpr int kStaleToolsAreaLightness = 64;
  // The active group on both sides: a bar's palette() reads the inactive
  // group while another window has focus (the settings app, during a theme
  // switch), and Breeze gives the header set different inactive colours.
  const int appLightness = QApplication::palette()
                               .color(QPalette::Active, QPalette::Window)
                               .lightness();
  for (QWidget *bar : {static_cast<QWidget *>(ui->toolBar),
                       static_cast<QWidget *>(menuBar())}) {
    if (!bar->testAttribute(Qt::WA_SetPalette)) {
      continue;
    }
    const int barLightness =
        bar->palette().color(QPalette::Active, QPalette::Window).lightness();
    if (qAbs(barLightness - appLightness) <= kStaleToolsAreaLightness) {
      continue;
    }
    bar->setPalette(QPalette());
    // Both bars are transparent and the style paints the tools area from the
    // stale palette, so fill our own. Window, not their Button role, which is
    // not the window colour in either theme.
    bar->setBackgroundRole(QPalette::Window);
    bar->setAutoFillBackground(true);
  }
}

void MainWindow::keyPressEvent(QKeyEvent *event) {
  switch (event->key()) {
  case Qt::Key_Delete:
    onDelete();
    break;
  case Qt::Key_Return:
  case Qt::Key_Enter:
    // While content search results hide the tree, its current entry is not
    // what the user looks at: Return on a result opens that result.
    if (ui->treeView->isHidden()) {
      QTreeWidgetItem *result = ui->grepResultsList->currentItem();
      if (result != nullptr && ui->grepResultsList->hasFocus()) {
        on_grepResultsList_itemClicked(result, 0);
      }
      break;
    }
    // No runPendingSearch() here: an entry chosen in the tree after the
    // box changed (Escape, then a click) is the one to open, and the
    // pending search of an emptied box would deselect it.
    if (m_tree->proxy().rowCount() > 0) {
      on_treeView_clicked(ui->treeView->currentIndex());
    }
    break;
  case Qt::Key_Escape:
    ui->lineEdit->clear();
    break;
  default:
    break;
  }
}

void MainWindow::addShareMenu(QMenu &contextMenu, const AppSettings &s) {
  const QString dirPath = QDir::cleanPath(m_tree->currentDir(false));
  auto *shareMenu = new QMenu(tr("Share"), &contextMenu);
  contextMenu.addMenu(shareMenu);

  const QString gpgIdPath = Pass::getGpgIdPath(dirPath, s.passStore);
  const bool gpgIdExists = !gpgIdPath.isEmpty() && QFile(gpgIdPath).exists();
  const QString exePath = s.usePass ? s.passExecutable : s.gpgExecutable;
  const bool gpgAvailable =
      !exePath.isEmpty() &&
      (Executor::parseWslCommand(exePath) || QFile(exePath).exists());

  QAction *reencrypt = shareMenu->addAction(tr("Re-encrypt all passwords"));
  reencrypt->setEnabled(gpgIdExists && gpgAvailable);
  connect(reencrypt, &QAction::triggered, this,
          [this, dirPath]() { reencryptPath(dirPath); });

  QAction *exportKey = shareMenu->addAction(tr("Export my public key..."));
  exportKey->setEnabled(gpgAvailable);
  connect(exportKey, &QAction::triggered, this, &MainWindow::exportPublicKey);

  QAction *addRecipientAction = shareMenu->addAction(tr("Add recipient..."));
  addRecipientAction->setEnabled(gpgIdExists && gpgAvailable);
  connect(addRecipientAction, &QAction::triggered, this,
          [this, dirPath]() { addRecipient(dirPath); });

  QAction *shareHelp = shareMenu->addAction(tr("What is this?"));
  connect(shareHelp, &QAction::triggered, this, &MainWindow::showShareHelp);
}

auto MainWindow::backOnMenuEntry(const QString &openedOn) -> bool {
  if (openedOn.isEmpty()) {
    // Opened beside the entries: for the store itself.
    if (ui->treeView->currentIndex().isValid()) {
      ui->treeView->setCurrentIndex(QModelIndex());
    }
    return true;
  }
  // Selected too: the folder actions go by the selected row.
  const QModelIndex current = m_tree->selectedIndex();
  // Gone, also while the tree still lists it: the reload comes later. A
  // link that leads nowhere is still an entry.
  const QFileInfo entry(openedOn);
  const bool there = entry.exists() || entry.isSymLink();
  if (there && current.isValid() &&
      m_tree->fileInfo(current).absoluteFilePath() == openedOn) {
    return true;
  }
  // Asked only about a path that exists: the file system model on macOS
  // lists a path again once it is asked for one that is gone.
  const QModelIndex shown = there ? m_tree->indexFor(openedOn) : QModelIndex();
  if (!shown.isValid()) {
    showStatusMessage(
        tr("%1 is no longer in the list.").arg(Util::shownName(openedOn)));
    return false;
  }
  ui->treeView->setCurrentIndex(shown);
  return true;
}

void MainWindow::showContextMenu(const QPoint &pos) {
  const AppSettings s = QtPassSettings::load();
  const QModelIndex index = ui->treeView->indexAt(pos);
  const bool selected = index.isValid();
  if (!selected) {
    ui->treeView->clearSelection();
    ui->actionDelete->setEnabled(false);
    ui->actionEdit->setEnabled(false);
  }
  ui->treeView->setCurrentIndex(index);
  const QPoint globalPos = ui->treeView->viewport()->mapToGlobal(pos);
  const QFileInfo fileOrFolder = m_tree->fileInfo(ui->treeView->currentIndex());
  const bool isDir = fileOrFolder.isDir();

  QMenu contextMenu;
  // The actions read the current entry when picked, and that may be another
  // one by then: a row removed in place by the file system model (its own
  // watcher, on macOS) hands the current index to a neighbour, and the
  // reload after it finds that one again. Delete would then remove the
  // neighbour. So each action first goes back to the entry the menu was
  // opened on, and does nothing when that is gone.
  const QString openedOn =
      selected ? fileOrFolder.absoluteFilePath() : QString();
  const auto add = [this, &contextMenu, openedOn](const QString &text,
                                                  void (MainWindow::*slot)()) {
    connect(contextMenu.addAction(text), &QAction::triggered, this,
            [this, openedOn, slot]() {
              if (backOnMenuEntry(openedOn)) {
                (this->*slot)();
              }
            });
  };
  if (!selected || isDir) {
    add(tr("Open folder with file manager"), &MainWindow::openFolder);
    add(tr("Add folder"), &MainWindow::addFolder);
    add(tr("Add password"), &MainWindow::addPassword);
    add(tr("Users"), &MainWindow::onUsers);
  } else if (fileOrFolder.isFile()) {
    add(tr("Edit"), &MainWindow::onEdit);
  }
  if (selected) {
    contextMenu.addSeparator();
    if (isDir) {
      add(tr("Rename folder"), &MainWindow::renameFolder);
    } else if (fileOrFolder.isFile()) {
      add(tr("Rename password"), &MainWindow::renamePassword);
    }
    add(tr("Delete"), &MainWindow::onDelete);
    if (isDir) {
      addShareMenu(contextMenu, s);
    }
  }
  // With the current entry gone and nothing else current, the menu has
  // nothing left to act on.
  connect(m_tree, &StoreTree::currentEntryLost, &contextMenu, &QMenu::close);
  contextMenu.exec(globalPos);
}

auto MainWindow::browserContextMenu(const QPoint &pos) -> QMenu * {
  // "Copy Link Location" asks through linkCopyRequested(), wired to the
  // clipboard manager in the constructor.
  QMenu *contextMenu = ui->textBrowser->menuAt(pos);
  // Reparent from textBrowser: a browser stylesheet cascades to the child
  // QMenu and breaks its opaque native background.
  contextMenu->setParent(this, contextMenu->windowFlags());
  return contextMenu;
}

void MainWindow::showBrowserContextMenu(const QPoint &pos) {
  QMenu *contextMenu = browserContextMenu(pos);
  contextMenu->exec(ui->textBrowser->viewport()->mapToGlobal(pos));
  delete contextMenu;
}

void MainWindow::openFolder() {
  QString dir = m_tree->currentDir(false);

  QString path = QDir::toNativeSeparators(dir);
  QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

namespace {
/**
 * @brief Whether a path has a part below the store that starts with a dot:
 *        the tree, like `pass ls`, hides such a name.
 * @param store The store folder.
 * @param path A path in the store; cleaned here.
 * @return True when a folder or the name itself would be hidden.
 */
auto hasHiddenPart(const QString &store, const QString &path) -> bool {
  const QStringList parts =
      QDir(store).relativeFilePath(QDir::cleanPath(path)).split(u'/');
  return std::any_of(parts.cbegin(), parts.cend(), [](const QString &part) {
    return part != u'.' && part.startsWith(u'.');
  });
}
} // namespace

void MainWindow::addFolder() {
  const AppSettings s = QtPassSettings::load();
  bool ok;
  QString dir = m_tree->currentDir(false);
  // The label names the folder, whatever a co-writer called it: as plain
  // text.
  QString newdir = PlainMessageBox::getText(
      this, tr("New folder"),
      tr("New folder: \n(Will be placed in %1 )")
          .arg(Util::shownName(s.passStore + m_tree->currentDir(true))),
      QString(), &ok);
  if (!ok || newdir.isEmpty()) {
    return;
  }
  // Checked and created as one and the same path: the check resolves ".."
  // lexically, the system after following links, so "link/../x" would pass
  // as the store's x and be made beside the link's target.
  newdir = QDir::cleanPath(newdir.prepend(dir));
  if (!confirmPathInStore(newdir)) {
    return;
  }
  // Behind a link the folder would be made outside the store, as Users,
  // Re-encrypt and Delete already refuse.
  if (refuseLinkedFolder(newdir)) {
    return;
  }
  // The tree, like `pass ls`, hides names that start with a dot.
  if (hasHiddenPart(s.passStore, newdir)) {
    PlainMessageBox::warning(this, tr("Hidden folder"),
                             tr("A folder that starts with a dot would be "
                                "hidden from the list: %1")
                                 .arg(newdir));
    return;
  }
  // Exists already: an error, as QDir::mkdir() made it before.
  if (QFileInfo::exists(newdir) || !Util::mkpathForStore(newdir)) {
    PlainMessageBox::warning(this, tr("Error"),
                             tr("Failed to create folder: %1").arg(newdir));
    return;
  }
  // No .gpg-id of its own: the folder uses its parent's recipients, as with
  // pass, until Users gives it a list. A copy of the parent's list (#1688)
  // kept every recipient later removed above it, and its entries stayed
  // readable by them.
}

namespace {
/**
 * @brief What to tell the user when the item to rename is no longer what
 * the new name was made for: a folder where an entry was, or the reverse.
 * @param path The item, absolute.
 * @return The message.
 */
auto sourceChangedText(const QString &path) -> QString {
  return StoreModel::tr(
             "%1 changed in the meantime. Nothing was changed; try again.")
      .arg(Util::displayable(path, false));
}
} // namespace

void MainWindow::renameFolder() {
  bool ok;
  QString srcDir = QDir::cleanPath(m_tree->currentDir(false));
  QString srcDirName = QDir(srcDir).dirName();
  QString newName =
      QInputDialog::getText(this, tr("Rename folder"), tr("Rename folder to: "),
                            QLineEdit::Normal, srcDirName, &ok);
  // The name it has: nothing to rename.
  if (!ok || newName.isEmpty() || newName == srcDirName) {
    return;
  }
  QString destDir = srcDir;
  destDir.replace(srcDir.lastIndexOf(srcDirName), srcDirName.length(), newName);
  if (!confirmPathInStore(destDir)) {
    return;
  }
  // As "New folder" refuses it: renamed so, the folder and every entry in
  // it would leave the tree, with no way to rename it back from here.
  if (hasHiddenPart(QtPassSettings::getPassStore(), destDir)) {
    PlainMessageBox::warning(this, tr("Hidden folder"),
                             tr("A folder that starts with a dot would be "
                                "hidden from the list: %1")
                                 .arg(QDir::cleanPath(destDir)));
    return;
  }
  if (!PlainMessageBox::confirmPassRun(
          this, QtPassSettings::getPassStore(), [&srcDir, &destDir] {
            return QtPassSettings::getPass()->entriesMoveWouldWiden(srcDir,
                                                                    destDir);
          })) {
    return;
  }
  // The new name was made for a folder, and questions stood open since.
  const QFileInfo renamed(srcDir);
  if (renamed.isSymLink() || !renamed.isDir()) {
    PlainMessageBox::warning(this, tr("Rename folder"),
                             sourceChangedText(srcDir));
    return;
  }
  QtPassSettings::getPass()->Move(std::move(srcDir), std::move(destDir), false);
}

void MainWindow::editPassword(const QString &file) {
  if (!file.isEmpty()) {
    const AppSettings s = QtPassSettings::loadEffective();
    if (s.useGit && s.autoPull) {
      onUpdate(true);
    }
    // The dialog decrypts the entry itself to fill its fields. That decrypt
    // lands on the same finishedShow the panel uses, so drop the panel's claim
    // to it: otherwise passShowHandler() repaints and, with "Always copy",
    // puts the entry's old password on the clipboard - replacing whatever the
    // user copied to paste into the dialog.
    m_shownFile.clear();
    setPassword(file, false);
  }
}

void MainWindow::renamePassword() {
  bool ok;
  QString file = getFile(ui->treeView->currentIndex(), false);
  QString filePath = QFileInfo(file).path();
  QString fileName = QFileInfo(file).fileName();
  if (fileName.endsWith(".gpg", Qt::CaseInsensitive)) {
    fileName.chop(4);
  }

  QString newName =
      QInputDialog::getText(this, tr("Rename file"), tr("Rename file to: "),
                            QLineEdit::Normal, fileName, &ok);
  // The name it has: nothing to rename.
  if (!ok || newName.isEmpty() || newName == fileName) {
    return;
  }
  QString newFile = Util::joinPath(filePath, newName);
  if (!confirmPathInStore(newFile)) {
    return;
  }
  // As the password dialog refuses it for a new entry, in its words.
  if (hasHiddenPart(QtPassSettings::getPassStore(), newFile)) {
    PlainMessageBox::warning(
        this, tr("Rename file"),
        PasswordDialog::tr("A name or folder that starts with a dot would "
                           "be hidden from the list."));
    return;
  }
  if (!PlainMessageBox::confirmPassRun(
          this, QtPassSettings::getPassStore(), [&file, &newFile] {
            return QtPassSettings::getPass()->entriesMoveWouldWiden(file,
                                                                    newFile);
          })) {
    return;
  }
  // The new name was made for an entry, and questions stood open since.
  const QFileInfo renamed(file);
  if (renamed.isSymLink() || !renamed.isFile()) {
    PlainMessageBox::warning(this, tr("Rename file"), sourceChangedText(file));
    return;
  }
  QtPassSettings::getPass()->Move(std::move(file), std::move(newFile), false);
}

void MainWindow::copySelectionOrPassword() {
  QWidget *focus = QApplication::focusWidget();
  // The widget's own copy: a SecretTextBrowser marks what it copies as
  // secret for clipboard managers, as the context menu's Copy does.
  if (auto *text = qobject_cast<QTextEdit *>(focus);
      text != nullptr && text->textCursor().hasSelection()) {
    text->copy();
    return;
  }
  // Through the clipboard manager, as a copy button would: the label may be
  // the OTP code, which gets the secret hint and the autoclear.
  if (auto *label = qobject_cast<QLabel *>(focus);
      label != nullptr && label->hasSelectedText()) {
    m_qtPass->clipboard().copyText(label->selectedText());
    return;
  }
  // A line of the content search results is decrypted text: through the
  // clipboard manager too, for the secret hint and the autoclear.
  if (focus == ui->grepResultsList) {
    if (const QTreeWidgetItem *item = ui->grepResultsList->currentItem();
        item != nullptr && !item->text(0).isEmpty()) {
      m_qtPass->clipboard().copyText(item->text(0));
    }
    return;
  }
  copyPasswordFromTreeview();
}

void MainWindow::copyPasswordFromTreeview() {
  // While content search results hide the tree, its current entry is not
  // what the user looks at: no decrypt, as for Edit and OTP.
  if (ui->treeView->isHidden()) {
    return;
  }
  QFileInfo fileOrFolder = m_tree->fileInfo(ui->treeView->currentIndex());

  if (fileOrFolder.isFile()) {
    QString file = getFile(ui->treeView->currentIndex(), true);
    // The newest Ctrl+C wins: finishedShow names its file, so the decrypt of
    // an earlier request is simply not this one's.
    m_copyRequestFile = file;
    // This Show repaints the panel as well; see onOtp().
    m_shownFile = file;
    QtPassSettings::getPass()->Show(std::move(file));
  }
}

void MainWindow::passwordFromFileToClipboard(const QString &text,
                                             const QString &file) {
  if (m_copyRequestFile.isEmpty() || file != m_copyRequestFile) {
    return;
  }
  m_copyRequestFile.clear();
  // The first line, without a list of every line (an entry can expand into
  // millions of them), and without the "\r" of a CRLF line end, as the
  // password row and "Always copy" have it.
  const QString first = FileContent::passwordLine(text);
  // A `pass otp insert` entry's first line is the otpauth:// URI carrying the
  // TOTP seed, and an OTP field holding a seed there is the same; copying it
  // would leak 2FA material. Matches the display path
  // (FileContent::getPasswordForDisplay / PasswordDisplayPanel).
  if (FileContent::isOtpPasswordLine(first)) {
    flashText(tr("This entry holds an OTP secret, not a password"), true);
    return;
  }
  m_qtPass->clipboard().copyText(first);
}

void MainWindow::showStatusMessage(const QString &msg, int timeout) {
  ui->statusBar->showMessage(msg, timeout);
}

void MainWindow::reencryptPath(const QString &dir) {
  QDir checkDir(dir);
  if (!checkDir.exists()) {
    PlainMessageBox::critical(this, tr("Error"),
                              tr("Directory does not exist: %1").arg(dir));
    return;
  }
  if (refuseLinkedFolder(dir)) {
    return;
  }

  const bool yes = PlainMessageBox::askYes(
      this, tr("Re-encrypt passwords"),
      tr("Re-encrypt all passwords in %1?\n\n"
         "This will re-encrypt ALL password files in this folder "
         "using the current recipients defined in .gpg-id.\n\n"
         "This may rewrite many files and cannot be undone easily.\n\n"
         "Continue?")
          // On one line: a name with line feeds pushed the warning out of
          // the box, which shows 40 lines at most.
          .arg(Util::displayable(QDir(dir).dirName(), false)));

  if (!yes)
    return;

  // Disable now; the asynchronous startReencryptPath signal re-runs this
  // harmlessly.
  startReencryptPath();

  // Under the current profile's settings: with the pass backend active, the
  // native one is not re-initialised on a profile switch. With the profile's
  // own Git flags (loadEffective()): the backend keeps what it is handed, so
  // the Git page's would stay for every commit and push after this run.
  QtPassSettings::getImitatePass()->reencryptPath(
      QDir::cleanPath(QDir(dir).absolutePath()),
      QtPassSettings::loadEffective());
}

// Idempotent: reencryptPath() calls it before ImitatePass emits the signal.
void MainWindow::startReencryptPath() {
  m_reencryptRunning = true;
  setUiElementsEnabled(false);
  // The worker always ends with endReencryptPath(), and Cancel is available
  // throughout, so the generic watchdog is not needed for this operation.
  m_uiWatchdog.stop();
  ui->treeView->setDisabled(true);
  if (m_reencryptProgress)
    return;
  auto *progress = new QProgressDialog(tr("Re-encrypting passwords..."),
                                       tr("Cancel"), 0, 0, this);
  progress->setWindowTitle(tr("Re-encrypt passwords"));
  progress->setWindowModality(Qt::WindowModal);
  progress->setAutoClose(false);
  progress->setAutoReset(false);
  progress->setMinimumDuration(0);
  connect(progress, &QProgressDialog::canceled, this, [this]() {
    QtPassSettings::getImitatePass()->cancelReencryptPath();
    showStatusMessage(tr("Cancelling re-encryption"), 5000);
  });
  m_reencryptProgress = progress;
  progress->show();
}

void MainWindow::reencryptProgress(int current, int total) {
  if (!m_reencryptProgress || m_inProgressUpdate)
    return;
  QProgressDialog *progress = m_reencryptProgress;
  progress->setMaximum(total);
  progress->setLabelText(
      tr("Re-encrypting passwords: %1 of %2").arg(current).arg(total));
  // On a modal dialog setValue() runs processEvents(), which can deliver
  // endReencryptPath(), even inside a nested event loop that would delete a
  // deleteLater()ed dialog under setValue()'s feet: keep this last, and
  // delete the dialog only after it returns.
  m_inProgressUpdate = true;
  progress->setValue(current);
  m_inProgressUpdate = false;
  if (m_progressToDelete) {
    m_progressToDelete->deleteLater();
    m_progressToDelete = nullptr;
  }
}

void MainWindow::endReencryptPath() {
  m_reencryptRunning = false;
  if (m_reencryptProgress) {
    m_reencryptProgress->hide();
    if (m_inProgressUpdate) {
      m_progressToDelete = m_reencryptProgress;
    } else {
      m_reencryptProgress->deleteLater();
    }
    m_reencryptProgress = nullptr;
    // The progress dialog went away by itself.
    settleClicks();
  }
  setUiElementsEnabled(true);
}

void MainWindow::askReencryptUnexpected(const QString &dir,
                                        const QStringList &files,
                                        const QStringList &details) {
  // The backend keeps these: with the active profile's own Git flags.
  const AppSettings s = QtPassSettings::loadEffective();
  const QDir store(s.passStore);
  // Sorted by name, so each folder's entries stand together; who would gain
  // each one beside it, as the names alone are the writer's choosing.
  QList<std::pair<QString, QString>> rows;
  for (qsizetype i = 0; i < files.size(); ++i) {
    rows.append({Util::displayable(store.relativeFilePath(files.at(i)), false),
                 details.value(i)});
  }
  std::sort(rows.begin(), rows.end());
  constexpr int kListed = 15;
  QStringList lines;
  for (qsizetype i = 0; i < rows.size() && i < kListed; ++i) {
    lines << rows.at(i).first + QStringLiteral(": ") + rows.at(i).second;
  }
  if (rows.size() > kListed) {
    lines << tr("... and %n more", nullptr,
                static_cast<int>(rows.size() - kListed));
  }
  const int n = static_cast<int>(files.size());
  const bool yes = PlainMessageBox::askYes(
      this, tr("Re-encrypt these too?"),
      tr("%n entry(s) here would become readable by people on this "
         "folder's list who cannot read them now, and whom you did not just "
         "add, so they were left as they are. Someone who can read this "
         "folder may have copied them in from a folder they cannot read.",
         nullptr, n) +
          QStringLiteral("\n\n") + lines.join(QLatin1Char('\n')) +
          QStringLiteral("\n\n") +
          tr("Re-encrypt them for this folder's recipients? If not, they "
             "stay readable only by whoever they are encrypted to now."));
  if (!yes) {
    return;
  }
  startReencryptPath();
  QtPassSettings::getImitatePass()->reencryptAlso(dir, files, s);
}

void MainWindow::exportPublicKey() {
  const AppSettings s = QtPassSettings::load();
  const QString identity = s.passSigningKey;
  if (identity.isEmpty()) {
    QMessageBox::information(
        this, tr("Export public key"),
        tr("<h3>Export your public key</h3>"
           "<p>No signing key is configured. Set one in QtPass Settings "
           "&gt; GPG keys, or run this in a terminal:</p>"
           "<pre>gpg --armor --export --output my_key.asc &lt;your-key-id"
           "&gt;</pre>"
           "<p>Then send the file to your teammates.</p>"));
    return;
  }
  QString gpgExe = s.gpgExecutable;
  if (gpgExe.isEmpty()) {
    gpgExe = QStringLiteral("gpg");
  }
  const QStringList keys = identity.split(' ', Qt::SkipEmptyParts);
  // gpg --export takes every key block that holds the ID: another key that
  // holds yours as a subkey would go out to your teammates as yours.
  if (Pass *pass = QtPassSettings::getPass(); pass != nullptr) {
    if (const std::optional<QHash<QString, QStringList>> held =
            pass->keyLinesHeldTwice(keys);
        !held || !held->isEmpty()) {
      PlainMessageBox::warning(
          this, tr("Export public key"),
          tr("Your key cannot be exported on its own:\n\n%1")
              .arg(Pass::describeKeyLinesHeldTwice(held)));
      return;
    }
  }
  QString stdOut;
  QString stdErr;
  // In the store's environment, the keyring the check above read.
  Pass *pass = QtPassSettings::getPass();
  int exitCode =
      pass != nullptr
          ? pass->exportPublicKeys(gpgExe, keys, &stdOut, &stdErr)
          : Executor::executeBlocking(gpgExe,
                                      QStringList{QStringLiteral("--armor"),
                                                  QStringLiteral("--export")} +
                                          keys,
                                      &stdOut, &stdErr);
  if (exitCode != 0 || stdOut.isEmpty()) {
    PlainMessageBox::warning(this, tr("Export public key"),
                             tr("Could not export public key for %1.\n\n%2")
                                 .arg(identity, stdErr.isEmpty()
                                                    ? tr("No output from gpg.")
                                                    : stdErr));
    return;
  }
  ExportPublicKeyDialog dialog(identity, stdOut, this);
  dialog.exec();
}

// UsersDialog only ticks keys already in the keyring; importing a foreign
// key still has to happen via gpg (or QtPass settings) first.
void MainWindow::addRecipient(const QString &dir) {
  if (refuseLinkedFolder(dir)) {
    return;
  }
  UsersDialog d(QtPassSettings::getPass(), QtPassSettings::load(), dir, this);
  d.exec();
}

// A tree-picked folder that is, or lies behind, a symlink or junction is not
// a folder of the store. The store root itself may be a link (a synced
// folder); that is configuration, not a tree pick.
auto MainWindow::refuseLinkedFolder(const QString &dir) -> bool {
  if (!Util::isUnderLink(dir, QtPassSettings::load().passStore)) {
    return false;
  }
  PlainMessageBox::critical(
      this, tr("Not a folder of the store"),
      tr("%1 is, or lies behind, a symbolic link or junction. What that "
         "points to is not part of the password store and is left alone.")
          .arg(QDir::toNativeSeparators(QDir::cleanPath(dir))));
  return true;
}

void MainWindow::showShareHelp() {
  QMessageBox::information(
      this, tr("Sharing passwords with GPG"),
      tr("<h3>Sharing passwords with GPG</h3>"
         "<p>To share passwords with other users:</p>"
         "<ol>"
         "<li><b>Export your public key</b> and send it to teammates</li>"
         "<li><b>Import teammates' public keys</b> into your GPG keyring</li>"
         "<li><b>Re-encrypt passwords</b> so all recipients can decrypt "
         "them</li>"
         "</ol>"
         "<p>Only people who have a matching secret key can decrypt the "
         "passwords.</p>"
         "<p><b>Tip:</b> Use the same GPG key for all shared folders.</p>"
         "<p>See the FAQ for more details.</p>"));
}

void MainWindow::updateGitButtonVisibility(bool uiEnabled) {
  const AppSettings s = QtPassSettings::loadEffective();
  // Without Git there is nothing to push or pull, ever: the buttons go, not
  // grey out. While an operation runs they stay and are disabled.
  const bool usable =
      s.useGit && !(s.gitExecutable.isEmpty() && s.passExecutable.isEmpty());
  ui->actionPush->setVisible(usable);
  ui->actionUpdate->setVisible(usable);
  // The separator in front of them would otherwise sit next to the next one.
  const QList<QAction *> actions = ui->toolBar->actions();
  const qsizetype at = actions.indexOf(ui->actionPush);
  if (at > 0 && actions.at(at - 1)->isSeparator()) {
    actions.at(at - 1)->setVisible(usable);
  }
  enableGitButtons(usable && uiEnabled);
}

void MainWindow::updateOtpButtonVisibility(bool uiEnabled) {
  // No platform gating: codes are generated in-process. Visible but disabled
  // when OTP is off: the panel never shows an OTP field (a secret), so hiding
  // this too would leave no trace of the feature. Honour uiEnabled, or the
  // user can stack Show calls while a decrypt is in flight.
  ui->actionOtp->setVisible(true);
  ui->actionOtp->setEnabled(QtPassSettings::isUseOtp() && uiEnabled);
}

void MainWindow::updateGrepButtonVisibility() {
  const bool enabled = QtPassSettings::isUseGrepSearch();
  ui->grepButton->setVisible(enabled);
  ui->grepCaseButton->setVisible(enabled);
  if (!enabled && m_grep.inGrepMode()) {
    ui->grepButton->setChecked(false);
  }
}

void MainWindow::enableGitButtons(const bool &state) {
  ui->actionPush->setEnabled(state);
  ui->actionUpdate->setEnabled(state);
}

void MainWindow::critical(const QString &title, const QString &msg) {
  // Pass's messages quote store paths; see PlainMessageBox.
  PlainMessageBox::critical(this, title, msg);
}

void MainWindow::onProcessOutput(const QString &output, bool isError,
                                 Enums::PROCESS pid) {
  if (!QtPassSettings::isShowProcessOutput()) {
    return;
  }
  m_processOutput->append(output, isError,
                          ProcessOutputPanel::processName(pid));
}

void MainWindow::updateProcessOutputVisibility() {
  // The action's toggled handler shows or hides the dock.
  ui->actionShowProcessOutput->setChecked(
      QtPassSettings::isShowProcessOutput());
  m_processOutput->setVisible(QtPassSettings::isShowProcessOutput());
}
