// SPDX-FileCopyrightText: 2015 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief UserInfo, one GPG key as listed by gpg, with the selection flag the
 * recipient dialogs use.
 */
#ifndef SRC_USERINFO_H_
#define SRC_USERINFO_H_

#include <QDateTime>
#include <QString>
#include <QStringList>

/**
 * @struct UserInfo
 * @ingroup keys
 * @brief Stores GPG key info including validity, creation date, and more.
 */
struct UserInfo {
  /**
   * @brief Construct a UserInfo with default (invalid/disabled) state.
   */
  UserInfo() = default;

  /**
   * @brief Check full validity per GnuPG validity codes.
   * @return true when validity is 'f' or 'u'.
   * http://git.gnupg.org/cgi-bin/gitweb.cgi?p=gnupg.git;a=blob_plain;f=doc/DETAILS
   */
  auto fullyValid() const -> bool {
    return (validity == 'f') || (validity == 'u');
  }
  /**
   * @brief Check marginal validity per GnuPG validity codes.
   * @return true when validity is 'm'.
   * http://git.gnupg.org/cgi-bin/gitweb.cgi?p=gnupg.git;a=blob_plain;f=doc/DETAILS
   */
  auto marginallyValid() const -> bool { return validity == 'm'; }
  /**
   * @brief Check whether the key has any usable validity level.
   * @return true when fullyValid() or marginallyValid() is true.
   */
  auto isValid() const -> bool { return fullyValid() || marginallyValid(); }

  /**
   * @brief GPG user ID / full name.
   */
  QString name;
  /**
   * @brief Hexadecimal representation of the GnuPG key identifier.
   */
  QString key_id;
  /**
   * @brief Every user ID on the key, revoked ones included, with gpg's colon
   * escapes (such as `\x3a`) decoded: the names a recipient list may use.
   */
  QStringList uids;
  /**
   * @brief Key IDs and fingerprints of the key's subkeys, by which a
   * recipient list may name the key as well.
   */
  QStringList subkeys;
  /**
   * @brief GnuPG representation of validity.
   * http://git.gnupg.org/cgi-bin/gitweb.cgi?p=gnupg.git;a=blob_plain;f=doc/DETAILS
   */
  char validity{'-'};
  /**
   * @brief Whether secret key is available (can decrypt with this key).
   */
  bool have_secret{false};
  /**
   * @brief Whether this user/key is enabled for normal use.
   */
  bool enabled{false};
  /**
   * @brief Date/time when key expires.
   */
  QDateTime expiry;
  /**
   * @brief Date/time when key was created.
   */
  QDateTime created;
};

#endif // SRC_USERINFO_H_
