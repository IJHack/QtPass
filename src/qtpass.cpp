// SPDX-FileCopyrightText: 2018 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include "qtpass.h"
#include "executor.h"
#include "mainwindow.h"
#include "qtpasssettings.h"
#include "settingsconstants.h"
#include "util.h"
#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QLabel>
#include <QPixmap>
#include <QVBoxLayout>

#ifndef Q_OS_WIN
#include <QInputDialog>
#include <QLineEdit>
#include <QMimeData>
#include <utility>
#else
#define WIN32_LEAN_AND_MEAN /*_KILLING_MACHINE*/
#define WIN32_EXTRA_LEAN
#include <windows.h>
#include <winnetwk.h>
#undef DELETE
#include <QMimeData>
#endif

#ifdef QT_DEBUG
#include "debughelper.h"
#endif

/**
 * @brief Constructs a QtPass instance.
 * @param mainWindow The main window reference
 */
QtPass::QtPass(MainWindow *mainWindow) : m_mainWindow(mainWindow) {
  setClipboardTimer();
  clearClipboardTimer.setSingleShot(true);
  connect(&clearClipboardTimer, &QTimer::timeout, this,
          &QtPass::clearClipboard);

  QObject::connect(QApplication::instance(), &QApplication::aboutToQuit, this,
                   &QtPass::clearClipboard);

  setMainWindow();
}

/**
 * @brief QtPass::~QtPass destroy!
 */
QtPass::~QtPass() {
#ifdef Q_OS_WIN
  const AppSettings s = QtPassSettings::load();
  if (s.useWebDav)
    WNetCancelConnection2A(s.passStore.toUtf8().constData(), 0, 1);
#else
  if (fusedav.state() == QProcess::Running) {
    fusedav.terminate();
    fusedav.waitForFinished(2000);
  }
#endif
}

/**
 * @brief QtPass::init make sure we are ready to go as soon as
 * possible
 */
auto QtPass::init() -> bool {
  QString passStore = QtPassSettings::getPassStore(Util::findPasswordStore());
  QtPassSettings::setPassStore(passStore);

  QtPassSettings::initExecutables();

  QString version = QtPassSettings::getVersion();

  // Config updates
  if (version.isEmpty()) {
#ifdef QT_DEBUG
    dbg() << "assuming fresh install";
#endif
    AppSettings s = QtPassSettings::load();
    if (s.autoclearSeconds < 5)
      s.autoclearSeconds = 10;
    if (s.autoclearPanelSeconds < 5)
      s.autoclearPanelSeconds = 10;
    s.usePwgen = !s.pwgenExecutable.isEmpty();
    s.passTemplate = QStringLiteral("login\nurl\nOTP");
    QtPassSettings::save(s);
    // A fresh profile already has the new useOtp default, so record the
    // migration as done. Without this, turning OTP off during the first session
    // would be undone by the migration branch on the next launch.
    QtPassSettings::getInstance()->setValue(
        SettingsConstants::otpMigratedToNative, true);
  } else {
    AppSettings s = QtPassSettings::load();
    bool changed = false;
    if (s.passTemplate.isEmpty()) {
      s.passTemplate = QStringLiteral("login\nurl\nOTP");
      changed = true;
    }
    // `useOtp` used to gate the Unix-only pass-otp extension and now gates
    // built-in TOTP, so an existing profile's stored false is stale rather than
    // a preference. The new default of true never reaches these users: the
    // fresh-install branch above already persisted the key, and the serializer
    // writes it unconditionally. Enable it once, remembered by its own key so a
    // deliberate opt-out is not overridden on the next launch.
    if (!QtPassSettings::getInstance()
             ->value(SettingsConstants::otpMigratedToNative, false)
             .toBool()) {
      s.useOtp = true;
      QtPassSettings::getInstance()->setValue(
          SettingsConstants::otpMigratedToNative, true);
      changed = true;
    }
    if (changed) {
      QtPassSettings::save(s);
    }
  }

  QtPassSettings::setVersion(VERSION);

  // Ask again until the configuration is usable or the user gives up. The
  // dialog's OK button is not gated on Util::configIsValid(), so an accepted
  // first-run configuration can still point at a store without a .gpg-id
  // (the user declined to create it); only a cancel ends the loop, which
  // main() turns into an exit before the window is shown.
  while (!Util::configIsValid(QtPassSettings::load())) {
    if (!m_mainWindow->config()) {
      return false;
    }
  }

  // Note: WebDAV mount needs to happen before accessing the store,
  // but ideally should be done after Window is shown to avoid long delay.
  if (QtPassSettings::isUseWebDav()) {
    mountWebDav();
  }

  freshStart = false;
  return true;
}

/**
 * @brief Sets up the main window and connects signal handlers.
 */
void QtPass::setMainWindow() {
  m_mainWindow->restoreWindow();

  fusedav.setParent(m_mainWindow);

  // Signal handlers are connected for both pass implementations
  // Note: When pass binary changes, QtPass restart is required to reconnect
  // This is acceptable as pass binary change is infrequent
  connectPassSignalHandlers(QtPassSettings::getRealPass());
  connectPassSignalHandlers(QtPassSettings::getImitatePass());

  connect(m_mainWindow, &MainWindow::passShowHandlerFinished, this,
          &QtPass::passShowHandlerFinished);

  // only for ipass
  connect(QtPassSettings::getImitatePass(), &ImitatePass::startReencryptPath,
          m_mainWindow, &MainWindow::startReencryptPath);
  connect(QtPassSettings::getImitatePass(), &ImitatePass::endReencryptPath,
          m_mainWindow, &MainWindow::endReencryptPath);
  connect(QtPassSettings::getImitatePass(), &ImitatePass::unexpectedRecipients,
          m_mainWindow, &MainWindow::askReencryptUnexpected);

  connect(m_mainWindow, &MainWindow::passGitInitNeeded, []() {
#ifdef QT_DEBUG
    dbg() << "Pass git init called";
#endif
    QtPassSettings::getPass()->GitInit();
  });

  connect(m_mainWindow, &MainWindow::generateGPGKeyPair, m_mainWindow,
          [this](const QString &batch) {
            QtPassSettings::getPass()->GenerateGPGKeys(batch);
            m_mainWindow->showStatusMessage(tr("Generating GPG key pair"),
                                            60000);
          });
}

/**
 * @brief Connects pass signal handlers to QtPass slots.
 * @param pass The pass instance to connect
 */
void QtPass::connectPassSignalHandlers(Pass *pass) {
  connect(pass, &Pass::error, this, &QtPass::processError);
  connect(pass, &Pass::processErrorExit, this, &QtPass::processErrorExit);
  // A failed decrypt never emits finishedShow, so an OTP request would
  // otherwise stay pending for the rest of the session.
  connect(pass, &Pass::processErrorExit, m_mainWindow,
          &MainWindow::cancelOtpRequest);
  // A save's refresh waiting for its push would clear the push's error (or
  // whatever failed before it) from the browser.
  connect(pass, &Pass::processErrorExit, m_mainWindow,
          &MainWindow::dropRefreshAfterPush);
  connect(pass, &Pass::critical, m_mainWindow, &MainWindow::critical);
  connect(pass, &Pass::startingExecuteWrapper, m_mainWindow,
          &MainWindow::executeWrapperStarted);
  connect(pass, &Pass::statusMsg, m_mainWindow, &MainWindow::showStatusMessage);
  connect(pass, &Pass::finishedShow, m_mainWindow,
          &MainWindow::passShowHandler);
  // Pass::finishedOtpGenerate is deliberately not connected: OTP codes are
  // derived in-process by MainWindow::otpFromFileToClipboard, so the legacy
  // pass-otp passthrough must not be able to append a second OTP row.

  connect(pass, &Pass::finishedGitInit, this, &QtPass::passStoreChanged);
  connect(pass, &Pass::finishedGitPull, this, &QtPass::processFinished);
  connect(pass, &Pass::finishedGitPush, this, &QtPass::processFinished);
  // After processFinished(): a save's refresh left waiting for this push
  // runs now (MainWindow::refreshAfterInsert()).
  connect(pass, &Pass::finishedGitPush, m_mainWindow,
          [mainWindow = m_mainWindow, pass]() {
            mainWindow->gitPushFinished(pass);
          });
  connect(pass, &Pass::finishedInsert, this, &QtPass::finishedInsert);
  connect(pass, &Pass::finishedRemove, this, &QtPass::passStoreChanged);
  connect(pass, &Pass::finishedInit, this, &QtPass::passStoreChanged);
  connect(pass, &Pass::finishedMove, this, &QtPass::passStoreChanged);
  connect(pass, &Pass::finishedCopy, this, &QtPass::passStoreChanged);
  connect(pass, &Pass::finishedGenerateGPGKeys, this,
          &QtPass::onKeyGenerationComplete);
  connect(pass, &Pass::finishedGrep, m_mainWindow, &MainWindow::onGrepFinished);
}

/**
 * @brief QtPass::mountWebDav is some scary voodoo magic
 */
void QtPass::mountWebDav() {
  const AppSettings s = QtPassSettings::load();
#ifdef Q_OS_WIN
  char dst[20] = {0};
  NETRESOURCEA netres;
  memset(&netres, 0, sizeof(netres));
  netres.dwType = RESOURCETYPE_DISK;
  netres.lpLocalName = nullptr;
  // Store QByteArray in variables to ensure lifetime during WNetUseConnectionA
  // call
  QByteArray webDavUrlUtf8 = s.webDavUrl.toUtf8();
  QByteArray webDavPasswordUtf8 = s.webDavPassword.toUtf8();
  QByteArray webDavUserUtf8 = s.webDavUser.toUtf8();
  netres.lpRemoteName = const_cast<char *>(webDavUrlUtf8.constData());
  DWORD size = sizeof(dst);
  DWORD r = WNetUseConnectionA(
      reinterpret_cast<HWND>(m_mainWindow->effectiveWinId()), &netres,
      const_cast<char *>(webDavPasswordUtf8.constData()),
      const_cast<char *>(webDavUserUtf8.constData()),
      CONNECT_TEMPORARY | CONNECT_INTERACTIVE | CONNECT_REDIRECT, dst, &size,
      0);
  if (r == NO_ERROR) {
    QtPassSettings::setPassStore(dst);
  } else {
    char message[256] = {0};
    FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM, 0, r, 0, message,
                   sizeof(message), 0);
    m_mainWindow->flashText(tr("Failed to connect WebDAV:\n") + message +
                                " (0x" + QString::number(r, 16) + ")",
                            true);
  }
#else
  fusedav.start("fusedav", QStringList()
                               << "-o"
                               << "nonempty"
                               << "-u"
                               << "\"" + s.webDavUser + "\"" << s.webDavUrl
                               << "\"" + s.passStore + "\"");
  fusedav.waitForStarted();
  if (fusedav.state() == QProcess::Running) {
    QString pwd = s.webDavPassword;
    bool ok = true;
    if (pwd.isEmpty()) {
      pwd = QInputDialog::getText(m_mainWindow, tr("QtPass WebDAV password"),
                                  tr("Enter password to connect to WebDAV:"),
                                  QLineEdit::Password, "", &ok);
    }
    if (ok && !pwd.isEmpty()) {
      fusedav.write(pwd.toUtf8() + '\n');
      fusedav.closeWriteChannel();
      fusedav.waitForFinished(2000);
    } else {
      fusedav.terminate();
    }
  }
  QString error = fusedav.readAllStandardError();
  qsizetype prompt = error.indexOf("Password:");
  if (prompt >= 0) {
    error.remove(0, prompt + 10);
  }
  if (fusedav.state() != QProcess::Running) {
    error = tr("fusedav exited unexpectedly\n") + error;
  }
  if (error.size() > 0) {
    m_mainWindow->flashText(
        tr("Failed to start fusedav to connect WebDAV:\n") + error, true);
  }
#endif
}

/**
 * @brief QtPass::processError something went wrong
 * @param error
 */
void QtPass::processError(QProcess::ProcessError error) {
  QString errorString;
  switch (error) {
  case QProcess::FailedToStart:
    errorString = tr("QProcess::FailedToStart");
    break;
  case QProcess::Crashed:
    errorString = tr("QProcess::Crashed");
    break;
  case QProcess::Timedout:
    errorString = tr("QProcess::Timedout");
    break;
  case QProcess::ReadError:
    errorString = tr("QProcess::ReadError");
    break;
  case QProcess::WriteError:
    errorString = tr("QProcess::WriteError");
    break;
  case QProcess::UnknownError:
    errorString = tr("QProcess::UnknownError");
    break;
  }
  m_mainWindow->flashText(errorString, true);
  m_mainWindow->setUiElementsEnabled(true);
}

/**
 * @brief Handles process error exit.
 * @param exitCode The exit code
 * @param p_error The error message
 */
void QtPass::processErrorExit(int exitCode, const QString &p_error) {
  if (nullptr != m_mainWindow->getKeyGenDialog()) {
    m_mainWindow->cleanKeygenDialog();
    if (exitCode != 0) {
      m_mainWindow->showStatusMessage(tr("GPG key pair generation failed"),
                                      10000);
    }
  }

  if (!p_error.isEmpty()) {
    QString output;
    // Escapes and links only launchable http(s) URLs; anything else stays
    // plain text (the text browser opens external links on click).
    const QString error = Util::linkifyUrls(p_error);
    if (exitCode == 0) {
      //  https://github.com/IJHack/qtpass/issues/111
      output = "<span style=\"color: darkgray;\">" + error + "</span><br />";
    } else {
      output = "<span style=\"color: red;\">" + error + "</span><br />";
    }

    output.replace(QStringLiteral("\n"), "<br />");

    m_mainWindow->flashText(output, false, true);
  }

  m_mainWindow->setUiElementsEnabled(true);
}

/**
 * @brief QtPass::processFinished background process has finished
 * @param exitCode
 * @param exitStatus
 * @param output    stdout from a process
 * @param errout    stderr from a process
 */
void QtPass::processFinished(const QString &p_output, const QString &p_errout) {
  showInTextBrowser(p_output);
  //    Sometimes there is error output even with 0 exit code, which is
  //    assumed in this function
  processErrorExit(0, p_errout);

  m_mainWindow->setUiElementsEnabled(true);
}

/**
 * @brief Called when pass store has changed.
 * @param p_out Output from the process
 * @param p_err Error output
 */
void QtPass::passStoreChanged(const QString &p_out, const QString &p_err) {
  processFinished(p_out, p_err);
  doGitPush();
}

/**
 * @brief Called when an insert operation has finished.
 * @param p_output Output from the process
 * @param p_errout Error output
 */
void QtPass::finishedInsert(const QString &p_output, const QString &p_errout) {
  processFinished(p_output, p_errout);
  doGitPush();
  m_mainWindow->refreshAfterInsert();
}

/**
 * @brief Called when GPG key generation is complete.
 * @param p_output Standard output from the key generation process
 * @param p_errout Standard error output from the key generation process
 */
void QtPass::onKeyGenerationComplete(const QString &p_output,
                                     const QString &p_errout) {
  if (nullptr != m_mainWindow->getKeyGenDialog()) {
#ifdef QT_DEBUG
    qDebug() << "Keygen Done";
#endif

    m_mainWindow->cleanKeygenDialog();
    m_mainWindow->showStatusMessage(tr("GPG key pair generated successfully"),
                                    10000);
  }

  processFinished(p_output, p_errout);
}

/**
 * @brief Called when the password show handler has finished.
 * @param output The password content to display
 * @param links Whether web addresses in it may become links
 */
void QtPass::passShowHandlerFinished(QString output, bool links) {
  showInTextBrowser(std::move(output), QString(), QString(), links);
}

/**
 * @brief Displays output text in the main window's text browser, with its
 * white space kept as it is (a lone carriage return becomes a space).
 * @param output The text to display
 * @param prefix Optional prefix to prepend to the output
 * @param postfix Optional postfix to append to the output
 * @param links Whether launchable web addresses become links; false for
 * text that holds the password
 */
void QtPass::showInTextBrowser(QString output, const QString &prefix,
                               const QString &postfix, bool links) {
  // White space is kept below, so a "\r\n" must be one line end, and a lone
  // "\r" stays a space inside its line, as before.
  output.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
  output.replace(QLatin1Char('\r'), QLatin1Char(' '));
  // Kept white space can hang Qt's layout on a run of 65536 spaces.
  output = Util::boundSpaceRuns(output);
  // Escapes and links only launchable http(s) URLs; anything else stays
  // plain text (the text browser opens external links on click). Without
  // links, for text that holds the password, it is escaped alone.
  output = links ? Util::linkifyUrls(output) : output.toHtmlEscaped();
  output.replace(QStringLiteral("\n"), "<br />");
  // As stored: rich text otherwise shows, and Select All + Copy hand back,
  // "a  b" as "a b", drops indentation and turns a tab into a space (#210).
  // Long lines still wrap.
  output = prefix + QStringLiteral("<span style=\"white-space: pre-wrap;\">") +
           output + QStringLiteral("</span>") + postfix;

  m_mainWindow->flashText(output, false, true);
}

/**
 * @brief Performs automatic git push if enabled in settings.
 */
void QtPass::doGitPush() {
  if (QtPassSettings::isAutoPush()) {
    m_mainWindow->onPush();
  }
}

/**
 * @brief Sets the text to be stored in clipboard and handles clipboard
 * operations.
 * @param password The password or text to store
 * @param p_output Additional output text
 */
void QtPass::setClippedText(const QString &password, const QString &p_output) {
  const AppSettings s = QtPassSettings::load();
  // Only "always copy" mode actually places text on the clipboard here; in
  // on-demand mode the copy happens later from the field's copy button.
  // Crucially, do not touch clippedText otherwise — it tracks what is currently
  // on the clipboard so the autoclear timer knows what to clear. Overwriting it
  // when merely showing another entry left a previously copied password on the
  // clipboard past its autoclear window (copyTextToClipboard sets it).
  if (s.clipBoardType == Enums::CLIPBOARD_ALWAYS && !p_output.isEmpty()) {
    copyTextToClipboard(password);
  }
}

/**
 * @brief Sets the clipboard clear timer based on autoclear settings.
 */
void QtPass::setClipboardTimer() {
  clearClipboardTimer.setInterval(MS_PER_SECOND *
                                  QtPassSettings::getAutoclearSeconds());
}

/**
 * @brief MainWindow::clearClipboard remove clipboard contents.
 */
void QtPass::clearClipboard() {
  QClipboard *clipboard = QApplication::clipboard();
  bool cleared = false;
  const auto ours = [this](const QString &text) {
    return isOurs(text, clippedText, copiedTexts);
  };
  if (ours(clipboard->text(QClipboard::Selection))) {
    clipboard->clear(QClipboard::Selection);
    clipboard->setText(QString(""), QClipboard::Selection);
    cleared = true;
  }
  if (ours(clipboard->text(QClipboard::Clipboard))) {
    clipboard->clear(QClipboard::Clipboard);
    cleared = true;
  }
  if (cleared) {
    m_mainWindow->showStatusMessage(tr("Clipboard cleared"));
  } else {
    m_mainWindow->showStatusMessage(tr("Clipboard not cleared"));
  }

  clippedText.clear();
  copiedTexts.clear();
}

auto QtPass::isOurs(const QString &text, const QString &clippedText,
                    const CopiedTexts &copied) -> bool {
  // What QtPass copied, or a tracked copy out of a view of a secret.
  return !text.isEmpty() && (text == clippedText || copied.contains(text));
}

void QtPass::trackCopied(const QString &text) {
  QClipboard *clipboard = QApplication::clipboard();
  copiedTexts.add(text, clipboard->text(QClipboard::Clipboard),
                  clipboard->text(QClipboard::Selection));
  if (!text.isEmpty() && QtPassSettings::load().useAutoclear) {
    clearClipboardTimer.start();
  }
}

void CopiedTexts::add(const QString &text, const QString &onClipboard,
                      const QString &inSelection) {
  if (text.isEmpty() || m_texts.contains(text)) {
    return;
  }
  // A mouse selection reports itself on every change; a new text that
  // contains, or is contained in, the last one replaces it, unless that one
  // is still on the clipboard proper (Ctrl+C'd) or still the selection: a
  // PIN dragged over stays in the selection when Select All and Copy follow
  // by keyboard, and forgotten here it outlived the autoclear.
  const QString last = m_texts.isEmpty() ? QString() : m_texts.last();
  if (!last.isEmpty() && (text.contains(last) || last.contains(text)) &&
      onClipboard != last && inSelection != last) {
    m_texts.last() = text;
    return;
  }
  constexpr qsizetype kMaxTexts = 16;
  if (m_texts.size() >= kMaxTexts) {
    // Never forget a text still on the clipboard or in the selection: it
    // would outlive autoclear. At most two are, so another can always go.
    for (qsizetype i = 0; i < m_texts.size(); ++i) {
      if (m_texts.at(i) != onClipboard && m_texts.at(i) != inSelection) {
        m_texts.removeAt(i);
        break;
      }
    }
  }
  m_texts.append(text);
}

auto CopiedTexts::contains(const QString &text) const -> bool {
  return !text.isEmpty() && m_texts.contains(text);
}

/**
 * @brief Build clipboard MIME data with platform-specific security hints.
 * @param text - Plain text to copy
 * @return QMimeData with text and security hints
 */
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

/**
 * @brief MainWindow::copyTextToClipboard copies text to your clipboard
 * @param text
 */
void QtPass::copyTextToClipboard(const QString &text) {
  const AppSettings s = QtPassSettings::load();
  QClipboard *clip = QApplication::clipboard();

  QClipboard::Mode mode = QClipboard::Clipboard;
  if (s.useSelection && clip->supportsSelection()) {
    mode = QClipboard::Selection;
  }

  auto *mimeData = buildClipboardMimeData(text);
  clip->setMimeData(mimeData, mode);

  clippedText = text;
  m_mainWindow->showStatusMessage(tr("Copied to clipboard"));
  if (s.useAutoclear) {
    clearClipboardTimer.start();
  }
}

/**
 * @brief displays the text as qrcode
 * @param text
 */
void QtPass::showTextAsQRCode(const QString &text) {
  const AppSettings s = QtPassSettings::load();
  const QString qrExe = s.qrencodeExecutable.isEmpty()
                            ? QStringLiteral("/usr/bin/qrencode")
                            : s.qrencodeExecutable;
  QProcess qrencode;
  Executor::detachFromTerminal(qrencode);
  qrencode.start(qrExe, QStringList() << "-o-"
                                      << "-tPNG");
  // A missing or non-executable binary never "finishes": exitStatus() stays
  // NormalExit and exitCode() 0, which used to fall through to an empty popup.
  if (!qrencode.waitForStarted()) {
    m_mainWindow->showStatusMessage(
        tr("Could not start qrencode: %1").arg(qrExe));
    return;
  }
  qrencode.write(text.toUtf8());
  qrencode.closeWriteChannel();
  // A hung qrencode also leaves exitStatus()/exitCode() at their defaults.
  if (!qrencode.waitForFinished()) {
    qrencode.kill();
    m_mainWindow->showStatusMessage(tr("qrencode did not finish in time"));
    return;
  }
  QByteArray output(qrencode.readAllStandardOutput());

  const bool crashed = qrencode.exitStatus() != QProcess::NormalExit;
  // exitCode() is meaningless after a crash, so only consult it otherwise.
  const bool failed = !crashed && qrencode.exitCode() != 0;
  if (crashed || failed) {
    QString error(qrencode.readAllStandardError());
    if (error.trimmed().isEmpty()) {
      error = crashed
                  ? tr("qrencode crashed")
                  : tr("qrencode exited with code %1").arg(qrencode.exitCode());
    }
    m_mainWindow->showStatusMessage(error);
  } else {
    QPixmap image;
    image.loadFromData(output, "PNG");
    QDialog *popup = createQRCodePopup(image);
    popup->exec();
  }
}

/**
 * @brief QtPass::createQRCodePopup creates a popup dialog with the given QR
 * code image. This is extracted for testability. The caller is responsible
 * for showing and managing the popup lifecycle.
 * @param image The QR code pixmap to display
 * @return The created popup dialog
 */
QDialog *QtPass::createQRCodePopup(const QPixmap &image) {
  auto *popup = new QDialog(nullptr, Qt::Popup | Qt::FramelessWindowHint);
  popup->setAttribute(Qt::WA_DeleteOnClose);
  auto *layout = new QVBoxLayout;
  auto *popupLabel = new QLabel();
  layout->addWidget(popupLabel);
  popupLabel->setPixmap(image);
  popupLabel->setScaledContents(true);
  popupLabel->show();
  popup->setLayout(layout);
  popup->move(QCursor::pos());
  return popup;
}
