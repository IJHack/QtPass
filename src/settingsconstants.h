// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Names of the keys %QtPass stores its settings under.
 */
#ifndef SRC_SETTINGSCONSTANTS_H_
#define SRC_SETTINGSCONSTANTS_H_

#include <QString>

/**
 * @class SettingsConstants
 * @ingroup settings
 * @brief The names of the keys in the settings file, one constant per key.
 *
 * SettingsSerializer and QtPassSettings read and write QSettings with these
 * names. The text of a key is what is already in the users' settings files,
 * so a constant can get a better name but its text cannot change without a
 * migration. AppSettings holds the values, with the same defaults as given
 * here. The keys inside a profile group are not in this table: see
 * QtPassSettings::getProfiles().
 */
class SettingsConstants {
public:
  /**
   * @brief Version of %QtPass that last wrote the settings. Text.
   */
  static const QString version;
  /**
   * @brief Name of the group that holds the main window keys; not a setting
   * itself.
   */
  static const QString groupMainwindow;
  /**
   * @brief Saved geometry of the main window (`mainwindow/geometry`). Bytes
   * from QWidget::saveGeometry().
   */
  static const QString geometry;
  /**
   * @brief Saved dock and toolbar state of the main window
   * (`mainwindow/savestate`). Bytes from QMainWindow::saveState().
   */
  static const QString savestate;

  /**
   * @brief Prefix of the saved geometry of each dialog: the key is
   * `dialog/geometry/<dialog name>`. Bytes.
   */
  static const QString dialogGeometry;

  /**
   * @brief Run the `pass` program (true) or call gpg and Git directly
   * (false). Boolean, default false.
   */
  static const QString usePass;
  /**
   * @brief Clear the clipboard some time after a copy. Boolean, default
   * false.
   */
  static const QString useAutoclear;
  /**
   * @brief When autoclear runs, put back what was on the clipboard before the
   * copy. Boolean, default true.
   */
  static const QString restoreClipboard;
  /**
   * @brief Copy to the X11 primary selection instead of the clipboard, where
   * the platform has one. Boolean, default false.
   */
  static const QString useSelection;
  /** @brief Seconds until the clipboard is cleared. Integer, default 0. */
  static const QString autoclearSeconds;
  /**
   * @brief Clear the content panel some time after an entry is shown.
   * Boolean, default false.
   */
  static const QString useAutoclearPanel;
  /** @brief Seconds until the content panel is cleared. Integer, default 0. */
  static const QString autoclearPanelSeconds;
  /**
   * @brief Mask the password line in the content panel. Boolean, default
   * false.
   */
  static const QString hidePassword;
  /**
   * @brief Field names that hideSecretFields masks. List of text; absent
   * means AppSettings::defaultSecretFieldNames(), and a saved empty list
   * stays empty.
   */
  static const QString secretFieldNames;
  /**
   * @brief With hidePassword: mask the fields named in secretFieldNames too.
   * Boolean, default true.
   */
  static const QString hideSecretFields;
  /**
   * @brief With hidePassword: mask every field, not only the secret ones.
   * Boolean, default false.
   */
  static const QString hideAllFields;
  /** @brief Show no content of an entry at all. Boolean, default false. */
  static const QString hideContent;
  /** @brief Show the content in a monospace font. Boolean, default false. */
  static const QString useMonospace;
  /**
   * @brief Show the file content as it is, without splitting it into fields.
   * Boolean, default false.
   */
  static const QString displayAsIs;
  /**
   * @brief Do not wrap long lines in the content panel. Boolean, default
   * false.
   */
  static const QString noLineWrapping;
  /**
   * @brief With Git in use: add a changed `.gpg-id` file to Git. Boolean,
   * default true.
   */
  static const QString addGPGId;
  /** @brief Root folder of the password store. Path as text. */
  static const QString passStore;
  /**
   * @brief Keys that sign and check the `.gpg-id` files, separated by
   * spaces. Text. Empty means the exported PASSWORD_STORE_SIGNING_KEY, and
   * no signing when that is empty too.
   */
  static const QString passSigningKey;
  /** @brief Path of the `pass` program. Text. */
  static const QString passExecutable;
  /**
   * @brief Value for SSH_AUTH_SOCK that replaces the one found. Path as text,
   * empty for none.
   */
  static const QString sshAuthSockOverride;
  /** @brief Path of the `git` program. Text. */
  static const QString gitExecutable;
  /** @brief Path of the `gpg` or `gpg2` program. Text. */
  static const QString gpgExecutable;
  /** @brief Path of the `pwgen` program. Text. */
  static const QString pwgenExecutable;
  /**
   * @brief GnuPG home folder that takes the place of GNUPGHOME when it
   * exists. Path as text, empty for none.
   */
  static const QString gpgHome;
  /**
   * @brief Name of the active profile, and also the group `profile/<name>/`
   * that holds each profile (path, signingKey, useGit, autoPush, autoPull).
   * Text.
   */
  static const QString profile;
  /**
   * @brief Use Git in the store. Boolean, default false; a profile can set
   * its own value.
   */
  static const QString useGit;
  /**
   * @brief Offer the search in the content of entries. Boolean, default
   * false.
   */
  static const QString useGrepSearch;
  /**
   * @brief Show one-time codes for entries that hold an `otpauth://` line.
   * Boolean, default true.
   */
  static const QString useOtp;
  /**
   * @brief Marker that the one-time `useOtp` migration has run.
   *
   * `useOtp` used to gate the pass-otp extension and now gates built-in TOTP,
   * so it is enabled once for profiles created before the change. Recorded
   * separately so a deliberate opt-out survives the next launch.
   */
  static const QString otpMigratedToNative;
  /**
   * @brief Set on a fresh install until QtPass is first set up: the
   * first-run wizard finished, or a store that already works was found.
   *
   * Only then does the wizard turn "Use pass" and "Use Git" on from what it
   * detects. It also runs again later, when the store lost its recipient
   * list, and then shows the choices saved before.
   */
  static const QString firstRunPending;
  /**
   * @brief Offer QR codes made with the `qrencode` program. Boolean, default
   * false.
   */
  static const QString useQrencode;
  /** @brief Path of the `qrencode` program. Text. */
  static const QString qrencodeExecutable;
  /**
   * @brief Generate passwords with the `pwgen` program, not with the built-in
   * generator. Boolean, default false.
   */
  static const QString usePwgen;
  /**
   * @brief pwgen: no capital letters (`--no-capitalize`). Boolean, default
   * false.
   */
  static const QString avoidCapitals;
  /** @brief pwgen: no digits (`--no-numerals`). Boolean, default false. */
  static const QString avoidNumbers;
  /**
   * @brief pwgen: passwords that are easier to remember; off adds `--secure`.
   * Boolean, default false.
   */
  static const QString lessRandom;
  /** @brief pwgen: include symbols (`--symbols`). Boolean, default false. */
  static const QString useSymbols;
  /**
   * @brief Length of a generated password. Integer, default 16; a value of 0
   * or less is read as 16.
   */
  static const QString passwordLength;
  /**
   * @brief Character set of the built-in generator, as a
   * PasswordConfiguration::CharacterSet number. Integer, default 0
   * (ALLCHARS). The stored key is `passwordCharsselection`, with a lower-case
   * s.
   */
  static const QString passwordCharsSelection;
  /** @brief The user's own alphabet for the CUSTOM character set. Text. */
  static const QString passwordChars;
  /** @brief Show an icon in the system tray. Boolean, default false. */
  static const QString useTrayIcon;
  /**
   * @brief With a tray icon: closing the window hides it to the tray and
   * %QtPass keeps running. Boolean, default false.
   */
  static const QString hideOnClose;
  /**
   * @brief With useTrayIcon and a system tray present: start with the window
   * hidden in the tray. Boolean, default false.
   */
  static const QString startMinimized;
  /**
   * @brief Keep the main window above other windows. Boolean, default false.
   */
  static const QString alwaysOnTop;
  /**
   * @brief With Git in use: run `git pull` before an entry is edited and
   * before entries are re-encrypted. Boolean, default false; a profile can
   * set its own value.
   */
  static const QString autoPull;
  /**
   * @brief Run `git push` after each change. Boolean, default false; a
   * profile can set its own value.
   */
  static const QString autoPush;
  /**
   * @brief Let Git use a repository in a folder above the store when the
   * store has none of its own. Boolean, default false.
   */
  static const QString gitUseParentRepository;
  /** @brief Field names of the entry template, one per line. Text. */
  static const QString passTemplate;
  /**
   * @brief Offer the template fields in the entry dialog. Boolean, default
   * false.
   */
  static const QString useTemplate;
  /**
   * @brief With useTemplate: show every `key: value` line as a field, not
   * only the template's. Boolean, default false.
   */
  static const QString templateAllFields;
  /** @brief Show the Process Output panel. Boolean, default false. */
  static const QString showProcessOutput;
  /** @brief Show the menu bar. Boolean, default false. */
  static const QString showMenuBar;
  /**
   * @brief When a password goes to the clipboard, as an Enums::ClipBoardType
   * number. Integer, default 0 (never).
   */
  static const QString clipBoardType;

  /** @brief Not for instantiation: the class only holds constants. */
  SettingsConstants() = delete;
};

#endif // SRC_SETTINGSCONSTANTS_H_
