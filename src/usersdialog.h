// SPDX-FileCopyrightText: 2015 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief UsersDialog, the recipient picker for a folder's `.gpg-id`.
 */
#ifndef SRC_USERSDIALOG_H_
#define SRC_USERSDIALOG_H_

#include "appsettings.h"
#include "userinfo.h"

#include <QDialog>
#include <QHash>
#include <QList>
#include <QRegularExpression>
#include <QScopedPointer>
#include <QSet>
#include <optional>

namespace Ui {
class UsersDialog;
}

class Pass;
class QKeyEvent;
class QListWidgetItem;

/**
 * @class UsersDialog
 * @ingroup keys
 * @brief Dialog for selecting GPG recipients for password encryption.
 *
 * UsersDialog allows users to select which GPG keys to encrypt passwords to.
 * It displays available keys, supports filtering, and shows key expiration
 * status.
 */
class UsersDialog : public QDialog {
  Q_OBJECT

public:
  /** @brief Whether the recipients on disk are ticked when it opens. */
  enum class Preselect {
    FromList, ///< The folder's recipient list, as the backend reads it.
    Nothing,  ///< None: for a store that had no list when it was chosen.
  };

  /**
   * @brief Construct users dialog.
   * @param pass Active Pass backend.
   * @param s Application settings snapshot.
   * @param dir Password store directory path.
   * @param parent Parent widget.
   */
  explicit UsersDialog(Pass *pass, const AppSettings &s, QString dir,
                       QWidget *parent = nullptr);
  /**
   * @brief Construct users dialog, saying what to preselect.
   * @param pass Active Pass backend.
   * @param s Application settings snapshot.
   * @param dir Password store directory path.
   * @param preselect What is ticked when it opens.
   * @param parent Parent widget.
   */
  UsersDialog(Pass *pass, const AppSettings &s, QString dir,
              Preselect preselect, QWidget *parent = nullptr);
  /**
   * @brief Destroys the dialog and its generated form.
   */
  ~UsersDialog() override;

  /**
   * @brief Choose whether OK runs Pass::Init on the folder.
   *
   * On by default. Off, the dialog only collects the selection; the caller
   * reads selectedUsers() and initialises the folder itself (new profiles,
   * which must not go through the backend of the active store).
   * @param initOnAccept false to skip Pass::Init.
   */
  void setInitOnAccept(bool initOnAccept) { m_initOnAccept = initOnAccept; }

  /**
   * @brief The key list with the user's choice in each entry's enabled flag.
   *
   * What OK writes: the key_id of each enabled entry. A ticked key that a
   * line named by one exact subkey (`...!`) is given with that line as its
   * key_id, so that saving does not widen the line to the whole key.
   * @return All listed users; the selected ones have enabled == true.
   */
  [[nodiscard]] auto selectedUsers() const -> QList<UserInfo>;

  /**
   * @brief Whether at least one key is ticked.
   * @return true if Init would get a recipient.
   */
  [[nodiscard]] auto hasSelection() const -> bool;

public slots:
  /**
   * @brief Handle dialog acceptance.
   */
  void accept() override;

protected:
  /**
   * @brief Handle key press.
   * @param event Key event.
   */
  void keyPressEvent(QKeyEvent *event) override;

private slots:
  /**
   * @brief Handle user selection change.
   * @param item Changed list item.
   */
  void itemChange(QListWidgetItem *item);
  /**
   * @brief Filter user list.
   * @param filter Filter text.
   */
  void on_lineEdit_textChanged(const QString &filter);
  /**
   * @brief Handle select all checkbox.
   */
  void on_checkBox_clicked();
  /**
   * @brief Import a GPG key and refresh the list.
   */
  void on_importKeyButton_clicked();
  /**
   * @brief Make the key gpg just imported the current row. gpg reports a
   * 16-character long ID (IMPORTED) or a 40-character fingerprint
   * (IMPORT_OK), so the two are compared both ways, by suffix.
   * @param importedKey What gpg reported.
   */
  void selectImportedKey(const QString &importedKey);

private:
  /// The widgets from usersdialog.ui.
  QScopedPointer<Ui::UsersDialog> ui;
  Pass *m_pass;               /**< Active Pass backend */
  QString m_passStore;        /**< Password store root path */
  QString m_gpgExe;           /**< GPG executable path */
  QList<UserInfo> m_userList; /**< List of available GPG users */
  /**
   * @brief How many rows at the start of m_userList are keys of the
   * keyring. The rows after them are `.gpg-id` lines kept as written or
   * not found, whose key_id is the line and no key ID.
   */
  qsizetype m_keyringRows{0};
  /**
   * @brief Per key, by the key ID of its keyring row, what the lines that
   * ticked it wrote: that key ID for a line that named the key, the line
   * itself for one that named one exact subkey (`...!`). By key ID and not
   * by row: an import reloads the keyring, and the rows move. Filled only
   * where each line was given its row (tickReached() with a subkey two keys
   * hold); a key without an entry is written as its key ID.
   */
  QHash<QString, QStringList> m_writtenAs;
  bool m_initOnAccept{true}; /**< Whether accept() runs Pass::Init. */
  /// Enable OK only while at least one key is ticked (hasSelection()).
  void updateOkButton();
  QString m_dir;                               /**< Password store directory */
  Preselect m_preselect = Preselect::FromList; /**< What opens ticked */
  /// Whether loadRecipients() read the folder's list, so accept() has
  /// something to compare the list on disk with.
  bool m_listRead = false;
  /// How the list stood up when the dialog read it: a
  /// Pass::RecipientsForEditing::State, kept as its value since Pass is only
  /// declared here.
  int m_readState = 0;
  /// The recipients the list named when the dialog read it.
  QStringList m_readRecipients;
  QString m_lastFilter; /**< Last filter text for caching */
  /**
   * @brief `.gpg-id` lines selectRecipients() listed unticked without asking
   * gpg. They are shown without "Show unusable keys", so OK does not drop
   * them unseen.
   */
  QSet<QString> m_notLookedUp;
  QString m_cachedPatternString;             /**< Cached pattern string */
  QRegularExpression m_cachedNameFilter;     /**< Cached regex filter */
  mutable QDateTime m_cachedCurrentDateTime; /**< Cached current date/time for
                                                     expiry checks */
  mutable bool m_cachedDateTimeValid =
      false; /**< Whether cached date/time is valid */

  /// Attach WindowStateStore, which restores the dialog's saved geometry
  /// now and saves it under "usersDialog" when the dialog closes.
  void restoreDialogState();

  /**
   * @brief Connect dialog signals.
   */
  void connectSignals();

  /**
   * @brief Load GPG keys and determine secret key status.
   * @return true if successful, false if keys could not be loaded.
   */
  auto loadGpgKeys() -> bool;

  /**
   * @brief Mark which keys have secret counterparts.
   * @param users List of users to mark.
   */
  void markSecretKeys(QList<UserInfo> &users);

  /**
   * @brief Load recipients and handle missing keys.
   */
  void loadRecipients();

  /**
   * @brief Whether the folder's recipient list reads differently now from
   *        when loadRecipients() read it: a pull, a sync or another program
   *        changed it while the dialog was open.
   * @return True when the state or the recipients differ.
   */
  [[nodiscard]] auto listChangedSinceRead() const -> bool;
  /**
   * @brief Say at the top which recipient list OK writes: the store's, or
   *        a folder's by its path in the store.
   *
   * The key list looks the same for the store and for a folder that uses
   * the store's list, and removing someone from one folder leaves them on
   * the store's list.
   */
  void showFolder();
  /**
   * @brief Show @p text above the key list in bold red, for a recipient list
   * that could not be verified.
   * @param text The warning, plain text.
   * @param name The banner's object name.
   */
  void showRecipientWarning(
      const QString &text,
      const QString &name = QStringLiteral("recipientWarning"));
  /**
   * @brief Name the folders below this one that have a recipient list of
   * their own: saving here does not change theirs, so someone removed here
   * can still read what is in them. Folders below that cannot be read are
   * named too, since whether they have one is unknown.
   */
  void showNestedLists();
  /**
   * @brief Tick the keys the folder is encrypted to, and list recipients no
   * key in the keyring answers to, so saving does not drop them silently.
   * A line that names a key by a subkey or a secondary user ID ticks that
   * key, so unticking it removes the line too.
   * @param listed The folder's recipients, as listed in its `.gpg-id`.
   */
  void selectRecipients(const QStringList &listed);
  /**
   * @brief List @p line as a ticked row of its own, named by @p why, so
   * OK writes it back as it was.
   * @param line The `.gpg-id` line.
   * @param why Why it is kept as written, shown after " ?? ".
   */
  void keepAsWritten(const QString &line, const QString &why);
  /**
   * @brief Tick the rows of the keys @p ids, which a probe of @p lines
   * reached. Only keys of the keyring are looked at, not the lines kept as
   * written. With a key on more than one row (a shared subkey) each line
   * ticks the one row it names (rowNamedBy()); a line that names no single
   * row is kept as written, its row named after the keys gpg looked at for
   * it (namesOf()). A line that is no key ID costs a gpg call there, so at
   * most ten are asked; a later one is kept as written.
   * @param ids The key IDs the probe reached.
   * @param lines The lines that were probed.
   * @return false, ticking nothing, when one of @p ids has no row.
   */
  auto tickReached(const QStringList &ids, const QStringList &lines) -> bool;
  /**
   * @brief The keyring rows that hold @p id as their own key or a subkey.
   * @param id A key ID or fingerprint.
   * @return The rows, in list order.
   */
  auto keyringRowsHolding(const QString &id) const -> QList<int>;
  /**
   * @brief The one keyring row @p line names, where a reached key is on
   * more than one row. A key ID or fingerprint names the reached row whose
   * primary key it is, or else the one row that holds it as a subkey. Any
   * other line (an address, a name, a keygrip) names a row when gpg looked
   * at that one key for it and no other.
   * @param line The `.gpg-id` line.
   * @param reachedRows The rows the probe of the whole list reached.
   * @param considered The primary keys gpg looked at for @p line alone
   *        (Pass::encryptionConsiders()); not read for a key ID line.
   * @return The row, or nothing when @p line names none or several, or a
   *         key the probe of the list did not reach.
   */
  auto rowNamedBy(const QString &line, const QSet<int> &reachedRows,
                  const QStringList &considered) const -> std::optional<int>;
  /**
   * @brief The names of the keys with @p fingerprints, for the row of a
   * line kept as written: who the line may stand for.
   * @param fingerprints Fingerprints of primary keys.
   * @return The user IDs of the first few, each cut short, with commas
   *         between; a fingerprint stands for a key the keyring rows do
   *         not have, and "…" for the keys left out.
   */
  auto namesOf(const QStringList &fingerprints) const -> QString;
  /**
   * @brief Keep as written, and warn about, the lines a key ID or
   * fingerprint names that two key blocks hold, or every line when the
   * keyring cannot be listed; those lines leave @p recipients.
   * @param recipients The lines still to settle; updated.
   * @return Whether any line is left to settle.
   */
  auto setAsideHeldTwice(QStringList *recipients) -> bool;
  /**
   * @brief After gpg refused the list as a whole, probe each line on its
   * own (address and name lines first, at most ten), tick what each
   * reaches, and keep the lines gpg cannot encrypt to as written.
   * @param recipients The lines still to settle; left holding the ones a
   *        probe could not settle.
   * @return Whether any line is left for the keyring search.
   */
  auto probeEachLine(QStringList *recipients) -> bool;
  /**
   * @brief Tick the keys a keyring search resolves @p recipients to, and
   * list the lines no key answers to, or that were not looked up, as rows
   * of their own.
   * @param recipients The lines a probe could not settle.
   */
  void searchKeyring(const QStringList &recipients);

  /**
   * @brief Populate user list.
   * @param filter Optional filter text.
   */
  void populateList(const QString &filter = QString());
  /**
   * @brief Check if user passes filter.
   * @param user User to check.
   * @param filter Text filter.
   * @param nameFilter Regex filter.
   * @return true if user passes.
   */
  bool passesFilter(const UserInfo &user, const QString &filter,
                    const QRegularExpression &nameFilter) const;
  /**
   * @brief Check if GPG key is expired.
   * @param user User to check.
   * @return true if key is expired.
   */
  auto isUserExpired(const UserInfo &user) const -> bool;
  /**
   * @brief Build display text for user: the user ID and key ID on a line
   *        each, each cut to 256 characters (the row only shows them).
   * @param user User info.
   * @return Formatted text.
   */
  QString buildUserText(const UserInfo &user) const;
  /**
   * @brief Apply visual styling to user item.
   * @param item List item.
   * @param user User info.
   */
  void applyUserStyling(QListWidgetItem *item, const UserInfo &user) const;
};

#endif // SRC_USERSDIALOG_H_
