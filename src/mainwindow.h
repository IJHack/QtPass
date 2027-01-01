// SPDX-FileCopyrightText: 2014 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SRC_MAINWINDOW_H_
#define SRC_MAINWINDOW_H_

#include "enums.h"
#include "grepsearchcontroller.h"
#include "storemodel.h"

#include <QDialog>
#include <QFileSystemModel>
#include <QItemSelectionModel>
#include <QMainWindow>
#include <QPointer>
#include <QProcess>
#include <QTimer>

#if SINGLE_APP
class SingleApplication;
#else
#define SingleApplication QApplication
#endif

#ifdef __APPLE__
// http://doc.qt.io/qt-5/qkeysequence.html#qt_set_sequence_auto_mnemonic
void qt_set_sequence_auto_mnemonic(bool b);
#endif

namespace Ui {
class MainWindow;
}

class QDockWidget;
class QPushButton;
class QTextEdit;
class QToolButton;
class QTreeWidgetItem;
class QtPass;
class Pass;
class PasswordDisplayPanel;
class TrayIcon;

/**
 * @class MainWindow
 * @brief Main application window orchestrating UI, user interactions, and
 * external process handlers.
 *
 * Provides the central interface for managing items, folders, passwords, and
 * OTPs; coordinates UI components (toolbars, panels, dialogs, status/tray),
 * selection and navigation in the underlying file/store models, and lifecycle
 * interactions with external handlers (e.g., pass, Git, GPG key generation,
 * OTP).
 */
class MainWindow : public QMainWindow {
  Q_OBJECT

  friend class tst_mainwindow;

public:
  /**
   * @brief Construct the main window.
   * @param searchText Initial search text to populate the search field.
   * @param parent Optional parent widget.
   */
  explicit MainWindow(const QString &searchText = QString(),
                      QWidget *parent = nullptr);
  ~MainWindow() override;

  /**
   * @brief Restore window geometry and state from saved settings.
   */
  void restoreWindow();

  /**
   * @brief Open the GPG key generation dialog.
   * @param batch GPG batch parameter string.
   * @param dialog Dialog to store as the active keygen dialog; it is kept as
   *        activeKeygenDialog and represents the UI used during generation.
   */
  void generateKeyPair(const QString &batch, QDialog *dialog);

  /**
   * @brief Open the user/recipient management dialog.
   * @param dir Directory for which to manage recipients; empty for the
   *            folder the tree shows as chosen, as onUsers() takes it.
   */
  void userDialog(const QString &dir = "");

  /**
   * @brief Open the configuration dialog.
   *
   * On a fresh start the first-run wizard runs before the dialog is shown.
   * Accepting the dialog does not guarantee a usable configuration: the OK
   * button is not gated on Util::configIsValid(), so QtPass::init() uses the
   * return value to decide whether to ask again or to give up.
   * @return true when the dialog was accepted, false when it was cancelled.
   */
  auto config() -> bool;

  /**
   * @brief Enable or disable the main UI elements.
   * @param state true to enable, false to disable.
   */
  void setUiElementsEnabled(bool state);

  /**
   * @brief Display a transient message in the text panel.
   * @param text Message text to display.
   * @param isError true to style the message as an error.
   * @param isHtml true if text contains HTML markup.
   */
  void flashText(const QString &text, const bool isError,
                 const bool isHtml = false);

  /**
   * @brief Return the currently selected index in the tree view.
   * @return Current QModelIndex.
   */
  auto getCurrentTreeViewIndex() -> QModelIndex;

  /**
   * @brief Show the current entry again after a save.
   *
   * With a Git push queued by the save (automatic push), the refresh waits
   * for that push (see gitPushFinished()): started behind it, it emptied the
   * browser before a failed push's error was painted.
   */
  void refreshAfterInsert();

  /**
   * @brief Run the refresh a save left waiting, once the last push of
   *        @p pass went through and nothing else is queued.
   * @param pass The backend whose push finished.
   */
  void gitPushFinished(Pass *pass);

  /**
   * @brief Drop the refresh a save left waiting for its push: after an error
   *        it would clear that error from the browser.
   */
  void dropRefreshAfterPush();

  /**
   * @brief Return the active key generation dialog, if any.
   *
   * The returned pointer is non-owning: the dialog's lifetime is managed
   * elsewhere (cleanKeygenDialog() closes and forgets it), so callers must
   * observe it only and never delete it. Backed by a QPointer, so it reads back
   * as nullptr once the dialog is destroyed.
   * @return Non-owning pointer to the keygen QDialog, or nullptr when none is
   * active.
   */
  auto getKeyGenDialog() -> QDialog * { return m_keyGenDialog; }

  /**
   * @brief Return whether startup configuration succeeded.
   *
   * Reflects the result of the initial configuration check performed in the
   * constructor (QtPass::init()). When it is false the application cannot be
   * used (e.g. the user cancelled the first-run wizard), and main() should
   * exit before ever showing the window.
   * @return true when QtPass::init() reported a working configuration.
   */
  auto initSucceeded() const -> bool { return m_initSucceeded; }

  /**
   * @brief Destroy and clear the key generation dialog.
   */
  void cleanKeygenDialog();

protected:
  /**
   * @brief Save window state and geometry on close.
   * @param event The close event.
   */
  void closeEvent(QCloseEvent *event) override;
  /**
   * @brief Handle keyboard shortcuts.
   * @param event The key press event.
   */
  void keyPressEvent(QKeyEvent *event) override;
  /**
   * @brief React to language or window state changes.
   * @param event The change event.
   */
  void changeEvent(QEvent *event) override;
  /**
   * @brief First-show hook used to focus the search input once the window
   *        is actually mapped (avoids races with timers fired before show).
   * @param event The show event.
   */
  void showEvent(QShowEvent *event) override;
  /**
   * @brief Filter events from watched objects.
   * @param obj The object that received the event.
   * @param event The event to filter.
   * @return true if the event was consumed.
   */
  auto eventFilter(QObject *obj, QEvent *event) -> bool override;

signals:
  /**
   * @brief Emitted when the pass show handler has finished decrypting.
   * @param output Decrypted password file content.
   * @param links Whether web addresses in it may become links: not when it
   * holds the password (the entry shown as it is).
   */
  void passShowHandlerFinished(const QString &output, bool links);
  /**
   * @brief Emitted when a Git init is required for the current store.
   */
  void passGitInitNeeded();
  /**
   * @brief Emitted to trigger GPG key pair generation.
   * @param batch GPG batch parameter string.
   */
  void generateGPGKeyPair(const QString &batch);

public slots:
  /**
   * @brief Clear the current tree view selection.
   */
  void deselect();

  /**
   * @brief Handle an incoming inter-process message (single-instance mode).
   * @param message Message string received from another instance.
   */
  void messageAvailable(const QString &message);

  /**
   * @brief Handle generic process output for display in output panel.
   * @param output Process output text.
   * @param isError true if output should be styled as error (red).
   * @param pid Identifier of the originating subprocess (for the label
   *            prefix); defaults to Enums::INVALID for unlabelled output.
   */
  void onProcessOutput(const QString &output, bool isError,
                       Enums::PROCESS pid = Enums::INVALID);

  /**
   * @brief Display a critical error dialog.
   * @param title Dialog title.
   * @param msg Error message body.
   */
  void critical(const QString &title, const QString &msg);

  /**
   * @brief Slot called when an external process wrapper has started.
   */
  void executeWrapperStarted();

  /**
   * @brief Show a message in the status bar for the given duration.
   * @param msg Message to display.
   * @param timeout Duration in milliseconds (default 2000).
   */
  void showStatusMessage(const QString &msg, int timeout = 2000);

  /**
   * @brief Handle output from the pass show command.
   * @param output Decrypted password file content.
   */
  void passShowHandler(const QString &output);

  /**
   * @brief Generate a one-time password from decrypted content and copy it.
   * @param output Decrypted entry content.
   */
  void otpFromFileToClipboard(const QString &output);

  /**
   * @brief Abandon an in-flight OTP request.
   *
   * A failed decrypt never emits Pass::finishedShow, so without this the
   * request would stay pending for the rest of the session.
   */
  void cancelOtpRequest();

  /**
   * @brief Drop a style-imposed toolbar palette that belongs to the other
   * theme (Breeze header palette after a light/dark switch).
   */
  void dropStaleToolBarPalette();

  /**
   * @brief Handle results from a completed grep search.
   * @param results List of file/match pairs from the grep operation.
   */
  void onGrepFinished(const QList<QPair<QString, QStringList>> &results);

  /**
   * @brief Trigger a git push operation.
   */
  void onPush();

  /**
   * @brief Handle a click on an item in the tree view.
   * @param index The model index that was clicked.
   */
  void on_treeView_clicked(const QModelIndex &index);

  /**
   * @brief Begin a re-encryption pass on the current path.
   */
  void startReencryptPath();

  /**
   * @brief Finish a re-encryption pass on the current path.
   */
  void endReencryptPath();

  /**
   * @brief Ask whether to re-encrypt entries a re-encryption left because
   *        they would gain readers, and re-encrypt them on a yes.
   * @param dir The folder walked.
   * @param files The entries left.
   */
  void askReencryptUnexpected(const QString &dir, const QStringList &files);

private slots:
  void on_grepButton_toggled(bool checked);
  void on_grepResultsList_itemClicked(QTreeWidgetItem *item, int column);
  void on_clearOutputButton_clicked();
  void addPassword();
  void addFolder();
  void onEdit();
  void onDelete();
  void onOtp();
  void onUpdate(bool block = false);
  void onUsers();
  void onConfig();
  void on_treeView_doubleClicked(const QModelIndex &index);
  void clearPanel(bool notify = true);
  void on_lineEdit_textChanged(const QString &arg1);
  void on_lineEdit_returnPressed();
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
  void on_profileBox_currentIndexChanged(const QString &);
#else
  void on_profileBox_currentTextChanged(const QString &);
#endif
  void showContextMenu(const QPoint &pos);
  void showBrowserContextMenu(const QPoint &pos);
  void openFolder();
  void renameFolder();
  void editPassword(const QString &);
  void renamePassword();
  void focusInput();
  void copyPasswordFromTreeview();
  void copySelectionOrPassword();
  void passwordFromFileToClipboard(const QString &text);
  void onTimeoutSearch();

private:
  QtPass *m_qtPass;
  QScopedPointer<Ui::MainWindow> ui;
  GrepSearchController m_grep;
  PasswordDisplayPanel *m_displayPanel = nullptr;
  bool m_firstShowCompleted = false;
  bool m_autoScroll = true;
  /// True between onOtp() starting a decrypt and otpFromFileToClipboard
  /// consuming it. Suppresses passShowHandler's password copy for that request,
  /// and makes a connection left armed by a failed decrypt inert.
  bool m_otpRequestPending = false;
  /// Entry the display panel is currently rendering. The tree's currentIndex
  /// can move without a repaint (arrow keys and right-click do not emit
  /// QTreeView::clicked), so onOtp() must not assume the visible code belongs
  /// to the selected entry.
  QString m_shownFile;
  /// Entry a save's refresh will show once the push queued with it is done;
  /// empty when none waits.
  QString m_refreshAfterPush;
  /// The backend whose push m_refreshAfterPush waits for: only its pushes
  /// end the wait, and the refresh runs on it.
  QPointer<Pass> m_refreshAfterPushOwner;
  /// Entry the in-flight OTP request asked for, so a decrypt triggered by
  /// something else cannot be mistaken for its answer.
  QString m_otpRequestFile;
  /// True between copyPasswordFromTreeview() arming a decrypt and
  /// passwordFromFileToClipboard() consuming it. finishedShow carries no
  /// request identity, so a second copy request while one is in flight would
  /// let the single-shot slot fire on the earlier decrypt's output (copying the
  /// wrong entry) and drop the later one. Serialising to one in-flight request
  /// keeps each Show(file) completion matched to the file it was asked for.
  /// Cleared on completion and, for a failed decrypt, by cancelOtpRequest().
  bool m_passwordCopyPending = false;
  int m_outputCounter = 0;
  static constexpr int MaxOutputLines = 1000;
  // The process output panel is a QDockWidget at the bottom dock area,
  // created programmatically in initProcessOutputPanel(). It isn't part
  // of the .ui because uic places its QMainWindow children in
  // centralWidget / statusBar / menuBar / toolBars / dock-widget slots
  // only — a sibling widget at the QMainWindow level isn't laid out and
  // ends up obscuring the centralWidget. See #1192 for the symptom.
  QDockWidget *m_processOutputDock = nullptr;
  QWidget *m_processOutputWidget = nullptr;
  QTextEdit *m_processOutputEdit = nullptr;
  QToolButton *m_clearOutputButton = nullptr;
  QFileSystemModel model;
  StoreModel proxyModel;
  QScopedPointer<QItemSelectionModel> selectionModel;
  QTimer clearPanelTimer, searchTimer;
  // Re-enables the UI if a backend operation disables it but never reports
  // completion (see setUiElementsEnabled).
  QTimer m_uiWatchdog;
  /// Shown in the status bar once the watchdog fired while a run still
  /// goes: stops it (Pass::stopRunning()).
  QPushButton *m_stopButton = nullptr;
  /// Hides m_stopButton once the backend is idle.
  QTimer m_stopPoll;
  static constexpr int UiWatchdogMs = 30000;
  // QPointer so it auto-clears if the keygen dialog is destroyed (e.g. the user
  // closes it) while an async gpg --gen-key is still running; a raw pointer
  // would dangle and cleanKeygenDialog()/onKeyGenerationComplete() would then
  // close freed memory.
  QPointer<QDialog> m_keyGenDialog;
  TrayIcon *m_tray{};
  /// Result of QtPass::init() from the constructor; main() consults it via
  /// initSucceeded() to decide whether the application should start at all.
  bool m_initSucceeded = false;

  void initToolBarButtons();
  void initStatusBar();
  void initProcessOutputPanel();

  void updateText();
  void selectFirstFile();
  /// Stop a running content search of the native backend. It runs outside
  /// the process queue, so only this ends its walk; the result it still
  /// delivers is discarded by onGrepFinished().
  void cancelContentSearch();
  auto firstFile(QModelIndex parentIndex) -> QModelIndex;
  auto getFile(const QModelIndex &, bool) -> QString;
  /**
   * @brief The row the tree shows as chosen: current, selected and in sight.
   * @return That row, or an invalid index when the tree shows none.
   */
  [[nodiscard]] auto chosenIndex() const -> QModelIndex;
  /**
   * @brief Open the Users dialog for a folder.
   * @param dir Absolute path of the folder.
   */
  void openUsers(const QString &dir);
  void setPassword(const QString &, bool isNew = true);
  auto confirmPathInStore(const QString &candidate) -> bool;

  void updateProfileBox();
  void initTrayIcon();
  void destroyTrayIcon();
  void reencryptPath(const QString &dir);
  void exportPublicKey();
  void addRecipient(const QString &dir);
  void showShareHelp();

  void applyTextBrowserSettings();
  void applyWindowFlagsSettings();

  void updateGitButtonVisibility();
  /**
   * @brief Refresh the OTP toolbar action from settings.
   * @param uiEnabled false while a backend operation is in flight, so the
   *        action is disabled along with the rest of the UI.
   */
  void updateOtpButtonVisibility(bool uiEnabled = true);
  void updateGrepButtonVisibility();
  void enableGitButtons(const bool &);

  void appendProcessOutput(const QString &output, bool isError,
                           const QString &linePrefix = QString());
  void updateProcessOutputVisibility();
  void limitOutputLines();

  static auto getProcessName(Enums::PROCESS pid) -> QString;
  static auto isSensitiveProcess(Enums::PROCESS pid) -> bool;
  /**
   * @brief What the Stop button calls a run.
   * @param pid The kind of command that runs.
   * @return Its command line label ("git pull", "pass init"); "a decrypt" for
   *         a decrypt and "pass otp" for a code; "a command" when the kind
   *         is unknown.
   */
  static auto runLabel(Enums::PROCESS pid) -> QString;
};

#endif // SRC_MAINWINDOW_H_
