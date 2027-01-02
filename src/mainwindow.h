// SPDX-FileCopyrightText: 2014 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief MainWindow: the main application window (tree, toolbar, search,
 *        status bar, process output dock) and the glue between the password
 *        store backends and the widgets.
 */
#ifndef SRC_MAINWINDOW_H_
#define SRC_MAINWINDOW_H_

#include "appsettings.h"
#include "enums.h"
#include "grepsearchcontroller.h"
#include "storetree.h"

#include <QDialog>
#include <QMainWindow>
#include <QPointer>
#include <QProcess>
#include <QTimer>

#ifdef __APPLE__
/**
 * @brief Qt-internal switch, declared here because Qt does not export it in
 *        a header: enables the automatic `&` mnemonics in menu titles that
 *        are off by default on macOS. Called once in the constructor.
 * @param b true to enable auto-mnemonics.
 * @see https://doc.qt.io/qt-6/qkeysequence.html#qt_set_sequence_auto_mnemonic
 */
void qt_set_sequence_auto_mnemonic(bool b);
#endif

namespace Ui {
class MainWindow;
} // namespace Ui

class Pass;
class ProcessOutputPanel;
class QPushButton;
class QProgressDialog;
class QTreeWidgetItem;
class StrayClickGuard;
class QtPass;
class PasswordDisplayPanel;
class TrayIcon;

/**
 * @class MainWindow
 * @ingroup ui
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
  /// Drives exportPublicKey(), which only a context menu reaches.
  friend class tst_mainwindow;

public:
  /**
   * @brief Construct the main window.
   * @param searchText Initial search text to populate the search field.
   * @param parent Optional parent widget.
   */
  explicit MainWindow(const QString &searchText = QString(),
                      QWidget *parent = nullptr);
  /**
   * @brief Save the window state (a quit from the tray menu or a SIGTERM
   *        never delivers closeEvent()) and delete the QtPass glue.
   */
  ~MainWindow() override;

  /**
   * @brief Restore window geometry and state from saved settings.
   */
  void restoreWindow();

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
   *
   * HTML is appended to what the panel shows (command output, one message
   * after another). What was shown before is then trimmed from the front,
   * at a paragraph, until the panel holds at most kMaxFlashCharacters, so a
   * long session of Git and gpg output cannot grow it, and the re-parse
   * each message costs, without bound (scan ANT-2026-VQGRD45V). The new
   * message is never cut: an entry shown this way stays whole.
   * @param text Message text to display.
   * @param isError true to style the message as an error.
   * @param isHtml true if text contains HTML markup.
   */
  void flashText(const QString &text, const bool isError,
                 const bool isHtml = false);
  /** @brief Most characters the text panel keeps of appended output. */
  static constexpr int kMaxFlashCharacters = 64 * 1024;

  /**
   * @brief Return the currently selected index in the tree view.
   * @return Current QModelIndex.
   */
  auto getCurrentTreeViewIndex() -> QModelIndex;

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
   * @brief Notice an application palette change, the theme switch that
   *        makes a style-imposed bar palette suspect; see
   *        dropStaleToolsAreaPalettes().
   * @param event The event.
   * @return true if the event was consumed.
   */
  auto event(QEvent *event) -> bool override;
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
   * @brief Render a decrypted entry: fields into the display panel, the rest
   *        into the text browser, and the password onto the clipboard when
   *        "Always copy" is set. Decrypts of any entry but the one the panel
   *        last asked to show (m_shownFile) are dropped.
   * @param output Decrypted password file content.
   * @param file Entry the content belongs to; empty for legacy callers that
   *        do not name it, which always repaints.
   */
  void passShowHandler(const QString &output, const QString &file = QString());

  /**
   * @brief Generate a one-time password from decrypted content and copy it.
   *        Ignores decrypts of anything but the entry onOtp() asked for.
   * @param output Decrypted entry content.
   * @param file Entry the content belongs to.
   */
  void otpFromFileToClipboard(const QString &output, const QString &file);

  /**
   * @brief Copy the first line of a decrypted entry (Ctrl+C). Ignores
   *        decrypts of anything but the entry copyPasswordFromTreeview()
   *        asked for; an otpauth:// first line is refused.
   * @param text Decrypted entry content.
   * @param file Entry the content belongs to.
   */
  void passwordFromFileToClipboard(const QString &text, const QString &file);

  /**
   * @brief Forget the pending OTP and copy requests.
   *
   * A failed decrypt never emits Pass::finishedShow; without this a later
   * decrypt of the same entry (the user retrying) would be taken as the
   * answer to a request the user has long given up on.
   */
  void cancelOtpRequest();
  /**
   * @brief An operation ended in an error before or instead of a result:
   * forget the pending requests and what the panel was about to show.
   *
   * Connected to Pass::processErrorExit. A Show that never ran (a linked
   * entry refused at the store boundary) leaves the previous entry's fields
   * on the panel under the new name otherwise, and onOtp()'s fast path would
   * take that entry's code for the refused one.
   */
  void onOperationError();

  /**
   * @brief Drop a style-imposed menu bar or toolbar palette that belongs to
   * the other theme (Breeze header palette after a light/dark switch).
   */
  void dropStaleToolsAreaPalettes();

  /**
   * @brief Hand the display panel what a template marks secret, in the
   * settings or the store's .templates, when "Hide password" is on. Read
   * each time, so an edit there counts at once.
   * @param s The settings in use.
   */
  void refreshMarkedSecrets(const AppSettings &s);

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
   * @brief Trigger the automatic git push after a change
   *        (QtPass::pushRequested()); see Pass::GitPushAutomatic().
   */
  void onAutoPush();

  /**
   * @brief Handle a click on an item in the tree view.
   * @param index The model index that was clicked.
   */
  void on_treeView_clicked(const QModelIndex &index);

  /**
   * @brief Begin a re-encryption pass on the current path.
   *
   * Disables the UI, shows a cancellable progress dialog and keeps both in
   * place until endReencryptPath(): while the worker runs, unrelated
   * completions must not re-enable the interface (see setUiElementsEnabled).
   */
  void startReencryptPath();

  /**
   * @brief Update the re-encryption progress dialog.
   * @param current Files checked so far.
   * @param total Files found under the re-encrypted folder.
   */
  void reencryptProgress(int current, int total);

  /**
   * @brief Finish a re-encryption pass on the current path.
   */
  void endReencryptPath();

  /**
   * @brief Ask whether entries a re-encryption left alone, being encrypted
   * to other keys than their folder had, are to be re-encrypted after all
   * (ImitatePass::unexpectedRecipients()). They may have been copied in
   * from a folder this folder's recipients cannot read.
   * @param dir The folder of the run.
   * @param files The entries, absolute.
   * @param details For each, who would gain it.
   */
  void askReencryptUnexpected(const QString &dir, const QStringList &files,
                              const QStringList &details);

private slots:
  /**
   * @brief Fill the profile box from the settings, the active profile
   * selected, without switching profiles while doing so.
   */
  void updateProfileBox();
  /**
   * @brief Enable the profile box only when there is more than one profile,
   * the interface is enabled and the backend is idle.
   */
  void updateProfileBoxEnabled();
  /**
   * @brief The content-search toggle changed: switch the search box between
   *        name filtering and regex content search, clearing the query, the
   *        tree filter and any results; leaving while a search runs cancels
   *        it.
   * @param checked true when content search was switched on.
   */
  void on_grepButton_toggled(bool checked);
  /**
   * @brief A content-search result was clicked: select the entry in the
   *        tree, show it, and go back to the tree (clearing the results when
   *        content is hidden or the panel autoclears).
   * @param item The clicked entry or match line; its UserRole holds the
   *        entry name.
   * @param column Unused.
   */
  void on_grepResultsList_itemClicked(QTreeWidgetItem *item, int column);
  /** @brief Toolbar/context-menu "Add password": open PasswordDialog for a
   *         new entry in the current folder. */
  void addPassword();
  /**
   * @brief Toolbar/context-menu "Add folder": ask for a name, create the
   *        folder under the current one (refusing paths that escape the
   *        store) and seed its `.gpg-id` from the parent when configured.
   */
  void addFolder();
  /** @brief Toolbar "Edit" or a double-click: editPassword() on the current
   *         entry. */
  void onEdit();
  /**
   * @brief Toolbar "Delete" or the Delete key: confirm, then remove the
   *        current entry or folder. Nothing selected is a no-op (#556); a
   *        linked folder only loses its link, a folder behind a link is
   *        refused.
   */
  void onDelete();
  /**
   * @brief Toolbar "OTP": copy the current entry's one-time code. Uses the
   *        code the panel already shows for this entry; otherwise decrypts
   *        once and lets otpFromFileToClipboard() finish.
   */
  void onOtp();
  /**
   * @brief Toolbar "Update": git pull.
   * @param block true to pull synchronously (before opening an edit dialog
   *        with auto-pull on).
   */
  void onUpdate(bool block = false);
  /**
   * @brief Toolbar/context-menu "Users": open UsersDialog for the current
   *        folder, unless it lies behind a link.
   */
  void onUsers();
  /**
   * @brief Toolbar "Config": config(), ignoring its result; refused while
   *        a backend still runs or waits, as a profile switch is.
   */
  void onConfig();
  /**
   * @brief Show the About box: version, project link, licence.
   */
  void showAbout();
  /**
   * @brief A double-click on a tree entry opens it for editing; folders are
   *        left to the view.
   * @param index The double-clicked proxy index.
   */
  void on_treeView_doubleClicked(const QModelIndex &index);
  /**
   * @brief Empty the display panel and the text browser, and leave content
   *        search if its results were showing.
   * @param notify true to show "Password and content hidden" in the browser,
   *        false to leave it blank.
   */
  void clearPanel(bool notify = true);
  /**
   * @brief Empty the display panel and the text browser and close the QR
   *        code: the shown entry only. Runs on clearPanelTimer.
   * @param notify true to show "Password and content hidden" in the browser,
   *        false to leave it blank.
   */
  void clearShownEntry(bool notify);
  /**
   * @brief Empty the content search results and, if they were showing, put
   *        the tree back and leave content search. Runs on clearResultsTimer.
   */
  void clearContentResults();
  /**
   * @brief The search box changed (name filtering only): drop the pending
   *        decrypt and the panel, expand the tree and restart searchTimer.
   * @param arg1 The new text.
   */
  void on_lineEdit_textChanged(const QString &arg1);
  /**
   * @brief Enter in the search box: in content-search mode start (or, for an
   *        empty query, cancel) the grep; otherwise select and show the first
   *        matching entry.
   */
  void on_lineEdit_returnPressed();
  /**
   * @brief The user picked another profile: save its store, key and Git
   *        flags as the active settings, re-root the tree and clear the
   *        selection. Ignored during the fresh start and reverted while an
   *        operation runs.
   * @param name The chosen profile name.
   */
  void on_profileBox_currentTextChanged(const QString &name);
  /**
   * @brief Build and show the tree's context menu for the item under the
   *        cursor: folder actions (open, add, users, rename, Share) or entry
   *        actions (edit, rename), plus Delete.
   * @param pos Viewport position of the right-click.
   */
  void showContextMenu(const QPoint &pos);
  /**
   * @brief Make the entry a tree menu was opened on current again, for the
   *        action picked from it: the current index may have moved on while
   *        the menu was open.
   * @param openedOn Absolute path of that entry; empty for a menu opened
   *        beside the entries.
   * @return false when the entry is gone or no longer listed: the action
   *         must not run, and the status bar says why.
   */
  auto backOnMenuEntry(const QString &openedOn) -> bool;
  /**
   * @brief Add the Share submenu for the folder under the cursor: the
   * entries are enabled only where a recipient list and a usable gpg or
   * pass make them work.
   * @param contextMenu The menu being built, which owns the submenu.
   * @param s The settings the executables and the store come from.
   */
  void addShareMenu(QMenu &contextMenu, const AppSettings &s);
  /**
   * @brief Ask before deleting an entry or a folder, naming what goes and
   * warning when the folder holds anything but entries.
   * @param file Store-relative path being deleted.
   * @param isDir Whether it is a folder.
   * @return Whether the user said yes.
   */
  auto confirmDeletion(const QString &file, bool isDir) -> bool;
  /**
   * @brief Ask before removing a folder that is a link, which takes the link
   * and leaves what it points to.
   * @param file Store-relative path of the link.
   * @return Whether the user said yes.
   */
  auto confirmLinkRemoval(const QString &file) -> bool;
  /**
   * @brief Show the text browser's standard context menu, reparented to the
   *        window so the browser's stylesheet does not bleed into it.
   * @param pos Viewport position of the right-click.
   */
  void showBrowserContextMenu(const QPoint &pos);
  /**
   * @brief The text browser's standard context menu, with "Copy Link
   *        Location" copying through ClipboardManager.
   *
   * Qt's own action puts the link on the clipboard as bare text, without
   * the secret hint, the autoclear, or a copied() report; the link can be
   * the entry's URL with a token in it.
   * @param pos Viewport position of the right-click.
   * @return A new menu, parented to the window; the caller deletes it.
   */
  auto browserContextMenu(const QPoint &pos) -> QMenu *;
  /** @brief Context menu "Open folder with file manager" on the current
   *         folder. */
  void openFolder();
  /**
   * @brief Context menu "Rename folder": ask for a new name and Move the
   *        current folder, refusing a target outside the store.
   */
  void renameFolder();
  /**
   * @brief Open PasswordDialog on an existing entry, after a blocking pull
   *        when auto-pull is on. Releases the panel's claim on the next
   *        decrypt so the dialog's own Show does not repaint or copy.
   * @param file Store-relative entry name; empty is a no-op.
   */
  void editPassword(const QString &file);
  /**
   * @brief Context menu "Rename password": ask for a new name and Move the
   *        current entry within its folder, refusing a target outside the
   *        store.
   */
  void renamePassword();
  /**
   * @brief Select-all and focus the search box once the window is visible;
   *        sets m_firstShowCompleted only on success so showEvent() retries.
   *        Looks the widget up by name because setWindowFlags() can rebuild
   *        it under `ui->lineEdit` (Qt 6.11).
   */
  void focusInput();
  /**
   * @brief Ask whether the store just opened is the one this device knows by
   *        the same store ID (Pass::storeIdKnownForAnotherStore()): a store
   *        moved or copied by the user, or another store's signed lists
   *        copied in. Yes takes the ID for this store; No leaves the lists
   *        refused. Nothing for any other store.
   */
  void askAboutSharedStoreId();
  /**
   * @brief Ctrl+C on the tree: decrypt the current entry and let
   *        passwordFromFileToClipboard() copy its first line. The newest
   *        request wins (m_copyRequestFile). Does nothing while content
   *        search results hide the tree.
   */
  void copyPasswordFromTreeview();
  /**
   * @brief Ctrl+C anywhere in the window: the selected text when the focus
   *        is in a text view or a selectable label with a selection (the
   *        shown entry, its field values, the OTP code, the process output),
   *        otherwise the password (copyPasswordFromTreeview()).
   *
   * The shortcut is window-wide, and read-only text views and labels do not
   * take Ctrl+C for themselves (line edits, the hidden password included,
   * do), so a selected login or note was answered with the password.
   */
  void copySelectionOrPassword();
  /**
   * @brief Filter the tree now when the search delay is still running, so
   *        Return in the search box and Down out of it act on the tree as
   *        the typed text filters it.
   */
  void runPendingSearch();
  /**
   * @brief searchTimer fired: filter the tree on the typed words (matched
   *        literally, in order, case-insensitively) and select the first
   *        match; an empty query collapses the tree and deselects.
   */
  void onTimeoutSearch();
  /**
   * @brief The tree filtered again during a name search, as folders it had
   *        not listed came in: expand what shows now and, when the search
   *        found no entry to select before (m_firstMatchOwed), select the
   *        first match as onTimeoutSearch() does.
   */
  void onSearchRefreshed();
  /**
   * @brief Make the first match of a name search current when the search
   *        had no entry to select yet (m_firstMatchOwed) and one shows now.
   *        Expands only the folders that entry is in.
   */
  void selectOwedFirstMatch();

private:
  /**
   * @brief A content search match as the results list shows it, by the
   * display panel's rules: a one-time password secret never, the password
   * and a hidden field (PasswordDisplayPanel::hides()) without their value.
   * @param line A match from NativeGrep::matchFile().
   * @param s The settings in use.
   * @return The text to show.
   */
  [[nodiscard]] auto grepLineForDisplay(const QString &line,
                                        const AppSettings &s) const -> QString;

  /**
   * @brief The UI-neutral glue to the backends (output, status, clipboard,
   *        QR codes); created in the constructor, deleted in the destructor.
   */
  QtPass *m_qtPass;
  /** @brief The widgets generated from mainwindow.ui. */
  QScopedPointer<Ui::MainWindow> ui;
  /** @brief Mode/busy/cancelled state of the content search. */
  GrepSearchController m_grep;
  /**
   * @brief Renders decrypted fields into the grid; created in
   *        initDisplayPanel(), parented to this window.
   */
  PasswordDisplayPanel *m_displayPanel = nullptr;
  /**
   * @brief Set once focusInput() has actually focused the search box, so
   *        later show events leave the focus alone.
   */
  bool m_firstShowCompleted = false;
  /// Whether askAboutSharedStoreId() has its question open.
  bool m_askingAboutStoreId = false;
  /// Whether the application palette changed in this window's lifetime. A
  /// header palette a style stamps on the bars is only suspect after that:
  /// at startup the style's colours are fresh, however far from the window
  /// colour a scheme puts its header.
  bool m_themeSwitched = false;
  /// Entry the display panel is currently rendering. The tree's currentIndex
  /// can move without a repaint (arrow keys and right-click do not emit
  /// QTreeView::clicked), so onOtp() must not assume the visible code belongs
  /// to the selected entry.
  QString m_shownFile;
  /// Entry whose fields the display panel's rows show; empty while the panel
  /// is empty. Unlike m_shownFile it is not dropped when Edit opens, and only
  /// a rendered entry sets it, so a double-click on a row edits that entry.
  QString m_panelEntry;
  /// Entry a save's refresh will show once the push queued with it is done;
  /// empty when none waits. Started behind the push, the refresh would empty
  /// the browser before a failed push's error was painted.
  QString m_refreshAfterPush;
  /// The backend whose push m_refreshAfterPush waits for: only its pushes
  /// end the wait, and the refresh runs on it.
  QPointer<Pass> m_refreshAfterPushOwner;
  /// Entry the in-flight OTP request asked for; empty when none. finishedShow
  /// names its file, so otpFromFileToClipboard() simply ignores everything
  /// else and passShowHandler() skips the password copy for this one.
  QString m_otpRequestFile;
  /// Entry the in-flight Ctrl+C request asked for; empty when none. Each
  /// finishedShow is matched to it by file, so a second Ctrl+C on another
  /// entry just replaces the request instead of racing it.
  QString m_copyRequestFile;
  /// The process output console, a QDockWidget at the bottom dock area
  /// created in initProcessOutput(). It isn't part of the .ui because uic
  /// places its QMainWindow children in centralWidget / statusBar / menuBar /
  /// toolBars / dock-widget slots only — a sibling widget at the QMainWindow
  /// level isn't laid out and ends up obscuring the centralWidget. See #1192
  /// for the symptom.
  ProcessOutputPanel *m_processOutput = nullptr;
  /// The store as shown in the tree: models, view setup, path mapping.
  StoreTree *m_tree = nullptr;
  /// Keeps the tree from taking clicks meant for what lay in its place or
  /// over it: the search results, the store of another profile, a list, a
  /// menu or a dialog. Owned by the tree.
  StrayClickGuard *m_treeClicks = nullptr;
  /// The same for the search results, which take the tree's place when a
  /// search ends. Owned by the results list.
  StrayClickGuard *m_resultClicks = nullptr;
  /**
   * @brief What lay over the tree and the results went away at a moment
   *        the user did not pick with a click: a click on its way to it is
   *        not for the row that comes up under it.
   */
  void settleClicks();
  /// Single-shot timer that runs clearShownEntry() "Autoclear panel" seconds
  /// after an entry was shown.
  QTimer clearPanelTimer, searchTimer; ///< searchTimer: single-shot 350 ms
                                       ///< debounce between typing in the
                                       ///< search box and onTimeoutSearch().
  /// Single-shot timer that runs clearContentResults() "Autoclear panel"
  /// seconds after content search results were listed. Their own deadline:
  /// an operation that starts or an entry shown meanwhile does not move it.
  QTimer clearResultsTimer;
  /// Re-enables the UI if a backend operation disables it but never reports
  /// completion (see setUiElementsEnabled); armed whenever the UI is
  /// disabled, stopped when it is enabled again.
  QTimer m_uiWatchdog;
  /// Shown in the status bar once the watchdog fired while a run still
  /// goes: stops it (Pass::stopRunning()).
  QPushButton *m_stopButton = nullptr;
  /// Interval of m_uiWatchdog in milliseconds.
  static constexpr int UiWatchdogMs = 30000;
  /// Progress/cancel dialog shown between startReencryptPath() and
  /// endReencryptPath(); QPointer so a closed dialog reads back as null.
  QPointer<QProgressDialog> m_reencryptProgress;
  /// True while reencryptProgress() is inside the dialog's setValue(), which
  /// runs processEvents() on a modal dialog: endReencryptPath() then only
  /// hides the dialog and leaves the delete to reencryptProgress(). A
  /// nested event loop (the worker's error box) would otherwise delete it
  /// with setValue() still on the stack.
  bool m_inProgressUpdate = false;
  /// Set by endReencryptPath() during m_inProgressUpdate: the dialog to
  /// delete once setValue() has returned.
  QPointer<QProgressDialog> m_progressToDelete;
  /// The open applySearchText() waits to make until the tree has loaded the
  /// entry; QPointer so an ended or cancelled wait reads back as null.
  QPointer<QObject> m_pendingOpen;
  /// A name search had no entry to make current yet: the first match that
  /// comes to show is made current (selectOwedFirstMatch()). Ends with any
  /// entry made current and with deselect(), so a selection the user made
  /// or cleared is left alone.
  bool m_firstMatchOwed = false;
  /// True between startReencryptPath() and endReencryptPath(). While set,
  /// setUiElementsEnabled(true) is ignored so the git completions queued by
  /// Init/Move/Copy (or the UI watchdog) cannot re-enable the interface
  /// while the re-encryption worker is still rewriting files.
  bool m_reencryptRunning = false;
  /// What setUiElementsEnabled() last set: updateProfileBox() keeps the
  /// profile box disabled while an operation runs.
  bool m_uiEnabled = true;
  /// The system tray icon; null until initTrayIcon() creates it when the
  /// setting is on, deleted again by destroyTrayIcon() when it is turned off
  /// or no tray is available.
  TrayIcon *m_tray{};
  /// Whether the constructor ended with a usable configuration; main()
  /// consults it via initSucceeded() to decide whether the application should
  /// start at all.
  bool m_initSucceeded = false;
  /// No usable configuration has been accepted yet: config() runs the
  /// first-run wizard and defaults to pass when it is installed.
  bool m_freshStart = true;

  /// Wire the toolbar and menu actions to their slots, set their icons, and
  /// set up the "Show menu bar" toggle with its MenuBarPeek (not on macOS).
  void initToolBarButtons();
  /// Welcome message and the permanent logo in the status bar.
  void initStatusBar();
  /// Connect QtPass's and both backends' signals (the active backend can
  /// change through the configuration dialog without a restart).
  void connectBackends();
  /// Font, wrapping and link handling of the text browser, per the settings.
  void initTextBrowser();
  /// The grid of decrypted fields and what its buttons ask for.
  void initDisplayPanel();
  /// The panel-clear and search timers, and the watchdog that re-enables
  /// the UI when an operation never signals its end.
  void initTimers();
  /// The Process Output dock, its Settings-menu toggle, and the feed of
  /// non-secret process output into it.
  void initProcessOutput();
  /**
   * @brief Connect the signals of one backend that the window answers
   *        itself: errors, critical messages, wrapper start, idle, status,
   *        finishedShow (panel, OTP and Ctrl+C handlers) and finishedGrep.
   * @param pass The backend; both are connected, see connectBackends().
   */
  void connectPassSignals(Pass *pass);

  /// Make the entry named exactly as searched current, or else the first
  /// entry (depth first) under the store root.
  void selectFirstFile();

  /**
   * @brief Show the content search results in place of the tree, or the tree
   *        again.
   * @param shown True to show the results. Delete, Edit and OTP are off while
   *        they hide the tree; showing the tree enables them again only for
   *        a selected entry.
   */
  void showContentResults(bool shown);

  /// Stop a running content search on both backends (the active one may have
  /// changed since it started). It runs outside the process queue, so only
  /// this ends its walk and the gpg it is running; the result it still
  /// delivers is discarded by onGrepFinished().
  void cancelContentSearch();
  /**
   * @brief The entry whose name is exactly the search text, if the filtered
   * tree shows it: `team/bank` for "team/bank", not a folder of that name.
   * @return Its proxy index, or invalid when no entry is named so.
   */
  auto exactMatch() -> QModelIndex;
  /**
   * @brief The entry file named exactly as the search text, spaces around
   * the text included; failing that, named as the text without them.
   * @return Its path, or empty when no such file is in the store.
   */
  auto exactMatchPath() -> QString;
  /**
   * @brief Searches for @p text as qtpass(1) promises for the command line
   * and for text handed over by another qtpass: the tree is filtered to it
   * at once, and an entry named exactly so is opened.
   * @param text The search text.
   */
  void applySearchText(const QString &text);
  /**
   * @brief Makes @p index current and opens it, as a click on it would.
   * @param index Proxy index of the entry exactMatch() found.
   */
  void openExactMatch(const QModelIndex &index);
  /**
   * @brief Depth-first search for the first entry under a folder.
   * @param parentIndex Proxy index of the folder to search.
   * @return Proxy index of the first file, or invalid when there is none.
   */
  auto firstFile(QModelIndex parentIndex) -> QModelIndex;
  /**
   * @brief StoreTree::fileFor() on the tree.
   * @param index Proxy index.
   * @param forPass true for the store-relative entry name, false for the
   *        absolute .gpg path.
   * @return Entry name or path; empty for a folder or invalid index.
   */
  auto getFile(const QModelIndex &index, bool forPass) -> QString;
  /**
   * @brief Run PasswordDialog for a new or existing entry. For a new one the
   *        dialog gets the store's real folders (current one preselected) and
   *        the `.templates`, if any.
   * @param file Store-relative entry name; empty when creating.
   * @param isNew true to create, false to edit @p file.
   */
  void setPassword(const QString &file, bool isNew = true);
  /**
   * @brief Guard the input dialogs (create, move, rename) against names like
   *        `../../etc/passwd` or absolute paths escaping the store root; warns
   *        the user when refusing.
   * @param candidate Path the user asked for.
   * @return true when it resolves inside the store.
   */
  auto confirmPathInStore(const QString &candidate) -> bool;

  /**
   * @brief Create m_tray and add the menu bar toggle to its menu; gives up
   *        (m_tray stays null) when no system tray is available.
   */
  void initTrayIcon();
  /// Delete m_tray and reset it to null.
  void destroyTrayIcon();
  /**
   * @brief Share menu "Re-encrypt all passwords": confirm, lock the UI via
   *        startReencryptPath() and have ImitatePass rewrite every entry
   *        under @p dir for the recipients in its `.gpg-id`.
   * @param dir Absolute folder; refused when missing or behind a link.
   */
  void reencryptPath(const QString &dir);
  /**
   * @brief Share menu "Export my public key": run `gpg --armor --export` for
   *        the configured signing key and show the result in
   *        ExportPublicKeyDialog; explains what to do when no key is set.
   */
  void exportPublicKey();
  /**
   * @brief Share menu "Add recipient": open UsersDialog for @p dir (keys
   *        already in the keyring only).
   * @param dir Absolute folder; refused when behind a link.
   */
  void addRecipient(const QString &dir);
  /**
   * @brief Refuse, with a message, a tree-picked folder that is or lies
   *        behind a symlink or junction: what it points to is not part of the
   *        store. The store root itself may be a link.
   * @param dir Absolute folder path.
   * @return true when the folder was refused and the caller must stop.
   */
  auto refuseLinkedFolder(const QString &dir) -> bool;
  /// Share menu "What is this?": the explanation of sharing with GPG.
  void showShareHelp();

  /// Re-apply the monospace and line-wrapping settings to the text browser
  /// after the configuration dialog.
  void applyTextBrowserSettings();
  /// Toggle Qt::WindowStaysOnTopHint to match the "always on top" setting,
  /// skipping the native-window rebuild when nothing changes.
  void applyWindowFlagsSettings();
  /// Store geometry and dock/toolbar state in the settings; idempotent,
  /// called from closeEvent() and the destructor.
  void saveWindowState();

  /**
   * @brief Show Push and Pull only when Git is in use; enable them only while
   *        the interface is.
   * @param uiEnabled false while an operation runs
   */
  void updateGitButtonVisibility(bool uiEnabled = true);
  /**
   * @brief Refresh the OTP toolbar action from settings.
   * @param uiEnabled false while a backend operation is in flight, so the
   *        action is disabled along with the rest of the UI.
   */
  void updateOtpButtonVisibility(bool uiEnabled = true);
  /// Show the content-search buttons only when the setting is on; turning
  /// it off while in content-search mode leaves that mode.
  void updateGrepButtonVisibility();
  /**
   * @brief Enable or disable the Push and Pull actions together.
   * @param state true to enable.
   */
  void enableGitButtons(const bool &state);

  /// Sync the Process Output dock and its menu toggle with the setting
  /// after the configuration dialog.
  void updateProcessOutputVisibility();
};

#endif // SRC_MAINWINDOW_H_
