// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief AppSettings, the value object holding every flat QtPass setting.
 */
#ifndef SRC_APPSETTINGS_H_
#define SRC_APPSETTINGS_H_

#include "enums.h"
#include "passwordconfiguration.h"

#include <QByteArray>
#include <QPoint>
#include <QSize>
#include <QString>
#include <QStringList>

/**
 * @struct AppSettings
 * @ingroup settings
 * @brief Plain value-object holding all flat QtPass configuration.
 *
 * One field per persisted setting, with the same defaults the legacy
 * QtPassSettings getters apply. This is a pure data carrier: it has no
 * QSettings dependency and performs none of the side effects that the old
 * getters did (directory creation for the pass store, screen-centring of the
 * window position, `.git` auto-detection). Those remain application logic in
 * the consumers; SettingsSerializer maps this struct straight to and from
 * QSettings.
 *
 * Nested/keyed settings — profiles (a dedicated Profile type is tracked
 * separately), per-dialog geometry, and splitter positions — are intentionally
 * out of scope here and still go through QtPassSettings directly.
 */
struct AppSettings {
  /**
   * @brief The secret field names a new or emptied setting starts with:
   * what an entry commonly holds besides its password.
   * @return The names, lower case.
   */
  static auto defaultSecretFieldNames() -> QStringList {
    return {QStringLiteral("pin"),        QStringLiteral("pincode"),
            QStringLiteral("puk"),        QStringLiteral("cvv"),
            QStringLiteral("cvc"),        QStringLiteral("secret"),
            QStringLiteral("token"),      QStringLiteral("key"),
            QStringLiteral("passphrase"), QStringLiteral("password"),
            QStringLiteral("recovery"),   QStringLiteral("answer"),
            QStringLiteral("seed"),       QStringLiteral("mnemonic")};
  }

  // --- Window / session ---
  QString version;       ///< Last-run application version.
  QByteArray geometry;   ///< Main-window saved geometry.
  QByteArray savestate;  ///< Main-window saved dock/toolbar state.
  QString activeProfile; ///< Name of the active profile.

  // --- Backend selection / store ---
  bool usePass{false};    ///< Use the `pass` CLI (true) or native git/gpg.
  QString passStore;      ///< Password-store root path.
  QString passSigningKey; ///< GPG key used to sign `.gpg-id` files.

  // --- Executables ---
  QString passExecutable;      ///< Path to the `pass` executable.
  QString gitExecutable;       ///< Path to the `git` executable.
  QString gpgExecutable;       ///< Path to the `gpg`/`gpg2` executable.
  QString pwgenExecutable;     ///< Path to the `pwgen` executable.
  QString qrencodeExecutable;  ///< Path to the `qrencode` executable.
  QString gpgHome;             ///< GPG home directory (read-only externally).
  QString sshAuthSockOverride; ///< Manual SSH_AUTH_SOCK override path.

  // --- Clipboard / autoclear ---
  Enums::ClipBoardType clipBoardType{
      Enums::CLIPBOARD_NEVER}; ///< Clipboard copy behaviour.
  bool useSelection{false};    ///< Use the X11 primary selection.
  bool useAutoclear{false};    ///< Clear the clipboard after a delay.
  /// When autoclear runs: put back what was on the clipboard before, as
  /// `pass -c` does, unless something else was copied meanwhile.
  bool restoreClipboard{true};
  int autoclearSeconds{0};       ///< Clipboard autoclear delay (seconds).
  bool useAutoclearPanel{false}; ///< Clear the content panel after a delay.
  int autoclearPanelSeconds{0};  ///< Panel autoclear delay (seconds).

  // --- Content display ---
  bool hidePassword{false}; ///< Hide the password line in the panel.
  /// With hidePassword: hide the fields named in secretFieldNames too. Off,
  /// only the password is hidden, as in 1.8.
  bool hideSecretFields{true};
  /// The field names hideSecretFields hides, as whole words in any case
  /// ("key" hides "API key", not "keyboard"). May be empty.
  QStringList secretFieldNames{defaultSecretFieldNames()};
  /// With hidePassword: hide every field, not only the secrets (shared
  /// screens, presenting). The notes and the OTP code stay visible.
  bool hideAllFields{false};
  bool hideContent{false};    ///< Hide the entire content panel.
  bool useMonospace{false};   ///< Render content in a monospace font.
  bool displayAsIs{false};    ///< Show file content unmodified.
  bool noLineWrapping{false}; ///< Disable line wrapping in the panel.

  // --- Features ---
  bool addGPGId{true};       ///< Auto-add `.gpg-id` files to git.
  bool useGit{false};        ///< Enable git integration.
  bool useGrepSearch{false}; ///< Enable content (grep) search.
  bool useOtp{true};         ///< Enable native TOTP (OTP) support.
  bool useQrencode{false};   ///< Enable qrencode support.
  bool usePwgen{false};      ///< Use pwgen for password generation.
  /// `git pull` before an entry is edited and before a re-encryption.
  bool autoPull{false};
  bool autoPush{false}; ///< Automatically `git push` after changes.
  /// Let git use a repository in a folder above the store when the store
  /// has none of its own; off, git stops at the store's parent, as in pass.
  bool gitUseParentRepository{false};
  bool showProcessOutput{false}; ///< Show external process output.
  bool showMenuBar{false};       ///< Show the menu bar (Ctrl+M toggles it).

  // --- Templates ---
  QString passTemplate;          ///< Newline-separated template field names.
  bool useTemplate{false};       ///< Use the password template.
  bool templateAllFields{false}; ///< Treat every `key:` line as a field.

  // --- Password generation ---
  PasswordConfiguration passwordConfiguration; ///< Length/charset/custom chars.
  bool avoidCapitals{false};                   ///< Exclude uppercase letters.
  bool avoidNumbers{false};                    ///< Exclude digits.
  bool lessRandom{false}; ///< Generate memorable (less random) passwords.
  bool useSymbols{false}; ///< Include special symbols.

  // --- System / tray ---
  bool useTrayIcon{false};    ///< Show a system tray icon.
  bool hideOnClose{false};    ///< Hide to tray instead of quitting on close.
  bool startMinimized{false}; ///< Start the window minimised.
  bool alwaysOnTop{false};    ///< Keep the main window always on top.
};

#endif // SRC_APPSETTINGS_H_
