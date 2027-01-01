// SPDX-FileCopyrightText: 2015 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SRC_USERSDIALOG_H_
#define SRC_USERSDIALOG_H_

#include "appsettings.h"
#include "userinfo.h"

#include <QDialog>
#include <QList>
#include <QRegularExpression>

namespace Ui {
class UsersDialog;
}

class Pass;
class QCloseEvent;
class QKeyEvent;
class QListWidgetItem;

/**
 * @class UsersDialog
 * @brief Dialog for selecting GPG recipients for password encryption.
 *
 * UsersDialog allows users to select which GPG keys to encrypt passwords to.
 * It displays available keys, supports filtering, and shows key expiration
 * status.
 */
class UsersDialog : public QDialog {
  Q_OBJECT

public:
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
   * @brief Destructor.
   */
  ~UsersDialog() override;

  /**
   * @brief How the lines of a recipient list match the keys in the keyring.
   */
  struct RecipientMatch {
    QList<int> ticked;     ///< Rows of keys that one line names exactly.
    QStringList ambiguous; ///< Lines more than one key matches exactly.
    QStringList unmatched; ///< Lines no key matches exactly.
  };
  /**
   * @brief Match recipient lines to keys exactly, not as gpg's search does.
   *
   * OK saves what is ticked. gpg's key search also finds keys that only
   * resemble a recipient (a user ID containing the address, the recipient's
   * key bound to another key as a subkey), which whoever made the key
   * decides. So a key ID or fingerprint line ticks the key whose primary
   * key it names, and an address or name line the key one of whose user
   * IDs or addresses it equals; a line two keys match is not ticked at all.
   * @param lines The lines of the folder's recipient list.
   * @param keys The keys in the keyring, as the dialog lists them.
   * @return The rows to tick, and the lines to keep as written.
   */
  static auto matchRecipients(const QStringList &lines,
                              const QList<UserInfo> &keys) -> RecipientMatch;

public slots:
  /**
   * @brief Handle dialog acceptance.
   */
  void accept() override;

protected:
  /**
   * @brief Handle close event.
   * @param event Close event.
   */
  void closeEvent(QCloseEvent *event) override;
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

private:
  /**
   * @brief Say at the top which recipient list OK writes: the store's, or
   *        a folder's by its path in the store.
   *
   * The key list looks the same for the store and for a folder that uses
   * the store's list, and removing someone from one folder leaves them on
   * the store's list.
   */
  void showFolder();

  Ui::UsersDialog *ui;
  Pass *m_pass;                          /**< Active Pass backend */
  QString m_passStore;                   /**< Password store root path */
  QString m_gpgExe;                      /**< GPG executable path */
  QList<UserInfo> m_userList;            /**< List of available GPG users */
  QString m_dir;                         /**< Password store directory */
  QString m_lastFilter;                  /**< Last filter text for caching */
  QString m_cachedPatternString;         /**< Cached pattern string */
  QRegularExpression m_cachedNameFilter; /**< Cached regex filter */
  mutable QDateTime m_cachedCurrentDateTime; /**< Cached current date/time for
                                                     expiry checks */
  mutable bool m_cachedDateTimeValid =
      false; /**< Whether cached date/time is valid */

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
   * @brief Build display text for user.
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
