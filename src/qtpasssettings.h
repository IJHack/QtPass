// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief QtPassSettings, the QSettings singleton behind every saved setting,
 * the profiles and the Pass backend accessors.
 */
#ifndef SRC_QTPASSSETTINGS_H_
#define SRC_QTPASSSETTINGS_H_

#include "appsettings.h"
#include "enums.h"
#include "imitatepass.h"
#include "passwordconfiguration.h"
#include "profile.h"
#include "realpass.h"
#include "settingsconstants.h"

#include <QByteArray>
#include <QHash>
#include <QPoint>
#include <QSettings>
#include <QSize>
#include <QVariant>

#include <optional>

/**
 * @class QtPassSettings
 * @ingroup settings
 * @brief Singleton that stores QtPass settings, handles persistence and
 * defaults.
 *
 * QtPassSettings manages all application configuration including:
 * - Window geometry (QWidget::saveGeometry blobs, main window and dialogs)
 * - Password store configuration (path, GPG settings)
 * - Executable paths (pass, git, gpg, pwgen)
 * - UI preferences (clipboard, autoclear, display options)
 * - gopass configuration
 *
 * Uses QSettings for persistence with a singleton pattern.
 * All getters accept a default value returned when setting is not yet saved.
 */
class QtPassSettings : public QSettings {
public:
  /**
   * @brief Deleted: QtPassSettings is used through its static functions and
   * never instantiated. Public, so that a call names the deletion rather
   * than the access.
   */
  explicit QtPassSettings() = delete;

private:
  /**
   * @brief Settings in an explicit file: the portable `qtpass.ini` next to
   * the executable, which getInstance() prefers when it exists.
   * @param organization The file's path (QSettings' file-name constructor).
   * @param format The file's format; IniFormat for the portable file.
   */
  QtPassSettings(const QString &organization, const QSettings::Format format)
      : QSettings(organization, format) {}
  /**
   * @brief Per-user settings in QSettings::defaultFormat().
   *
   * QSettings(organization, application) ignores setDefaultFormat() and
   * always uses NativeFormat; going through the explicit-format constructor
   * keeps the production default (NativeFormat) while letting the test
   * suites redirect settings to an ini file in a temporary directory.
   * @param organization The organisation the settings are filed under
   *        ("IJHack").
   * @param application The application name ("QtPass").
   */
  QtPassSettings(const QString &organization, const QString &application)
      : QSettings(QSettings::defaultFormat(), QSettings::UserScope,
                  organization, application) {}

  ~QtPassSettings() override = default;

  /// Whether getInstance() has chosen the store and built m_instance.
  static bool initialized;
  /// The one instance, built on the first getInstance() and kept for the
  /// life of the process.
  static QtPassSettings *m_instance;

  /**
   * @brief The active profile's own value of a Git flag.
   * @param flag Profile::useGit, autoPush or autoPull.
   * @return The flag; nullopt without an active profile or when it follows
   *         the Git page.
   */
  static auto activeProfileFlag(std::optional<bool> Profile::*flag)
      -> std::optional<bool>;

public:
  /**
   * @brief Get the singleton instance.
   * @return Pointer to the QtPassSettings instance.
   */
  static auto getInstance() -> QtPassSettings *;

  /**
   * @brief Load all flat settings into an AppSettings value object.
   *
   * Convenience facade over SettingsSerializer using the singleton store.
   * Note: nested/keyed settings (profiles, per-dialog geometry) are not part
   * of AppSettings and still use their dedicated accessors.
   * @return Current settings.
   */
  static auto load() -> AppSettings;
  /**
   * @brief load() with the active profile's own Git flags applied: what the
   *        backends and the Git actions run with.
   *
   * load() keeps the Git page's values, which every profile without flags
   * of its own falls back to. Never save() this: the profile's flags would
   * replace the Git page's for every other profile.
   * @return Current settings, Git flags resolved for the active profile.
   */
  static auto loadEffective() -> AppSettings;
  /**
   * @brief Make @p settings use the profile whose store it opens.
   *
   * A store folder typed in the first-run wizard or in Settings kept the
   * profile, and so the signing key, that was active before: a signed
   * profile's store typed under an unsigned profile was opened with every
   * `.gpg-id` check off. When @p settings.passStore is a profile's store,
   * that profile becomes active with its signing key (of several on one
   * folder: the active one, else one with a signing key, else the first by
   * name). A folder inside or above a signed profile's store is not
   * looked at: a signed list names the folder it was written for, so a
   * store opened inside another with that store's key would refuse its
   * lists.
   * @param settings The settings to adjust; passStore is read.
   * @param profiles The profiles to look in.
   */
  static void takeProfileOfStore(AppSettings &settings,
                                 const Profiles &profiles);
  /**
   * @brief Persist an AppSettings value object to the singleton store.
   *
   * Writes via SettingsSerializer and invalidates the cached Pass backend so a
   * changed "use pass" mode takes effect on the next getPass().
   * @param settings Values to save.
   */
  static void save(const AppSettings &settings);

  // Window settings
  /**
   * @brief Get saved application version.
   * @param defaultValue String returned if no version saved.
   * @return Application version string.
   */
  static auto getVersion(const QString &defaultValue = QVariant().toString())
      -> QString;
  /**
   * @brief Save application version.
   * @param version Version string to save.
   */
  static void setVersion(const QString &version);

  /**
   * @brief Get saved window geometry.
   * @param defaultValue Byte array returned if no geometry saved.
   * @return Window geometry as QByteArray.
   */
  static auto
  getGeometry(const QByteArray &defaultValue = QVariant().toByteArray())
      -> QByteArray;
  /**
   * @brief Save window geometry.
   * @param geometry Window geometry to save.
   */
  static void setGeometry(const QByteArray &geometry);

  /**
   * @brief Get saved window state.
   * @param defaultValue Byte array returned if no state saved.
   * @return Window state as QByteArray.
   */
  static auto
  getSavestate(const QByteArray &defaultValue = QVariant().toByteArray())
      -> QByteArray;
  /**
   * @brief Save window state.
   * @param saveState Window state to save.
   */
  static void setSavestate(const QByteArray &saveState);

  // Dialog-specific settings
  /**
   * @brief Get saved dialog geometry.
   * @param key Dialog identifier (e.g., "usersDialog").
   * @param defaultValue Byte array returned if not saved.
   * @return Dialog geometry as QByteArray.
   */
  static auto
  getDialogGeometry(const QString &key,
                    const QByteArray &defaultValue = QVariant().toByteArray())
      -> QByteArray;
  /**
   * @brief Save dialog geometry.
   * @param key Dialog identifier.
   * @param geometry Dialog geometry to save.
   */
  static void setDialogGeometry(const QString &key, const QByteArray &geometry);

  // Password store settings
  /**
   * @brief Save use pass setting.
   * @param usePass true to use pass, false for GPG.
   */
  static void setUsePass(const bool &usePass);

  // UI settings

  /**
   * @brief Get autoclear delay in seconds.
   * @param defaultValue Integer returned if not saved.
   * @return Seconds before clipboard is cleared.
   */
  static auto getAutoclearSeconds(const int &defaultValue = QVariant().toInt())
      -> int;
  // Pass store path
  /**
   * @brief Get password store directory path.
   * @param defaultValue String returned if not saved.
   * @return Path to password store.
   */
  static auto getPassStore(const QString &defaultValue = QVariant().toString())
      -> QString;
  /**
   * @brief Save password store path.
   * @param passStore Path to password store.
   */
  static void setPassStore(const QString &passStore);

  // Executable paths
  /**
   * @brief Initialize executable paths by auto-detecting them.
   */
  static void initExecutables();
  /**
   * @brief Get pass executable path.
   * @param defaultValue String returned if not saved.
   * @return Path to pass executable.
   */
  static auto
  getPassExecutable(const QString &defaultValue = QVariant().toString())
      -> QString;
  /**
   * @brief Get active profile name.
   * @param defaultValue String returned if not saved.
   * @return Active profile name.
   */
  static auto getProfile(const QString &defaultValue = QVariant().toString())
      -> QString;

  /**
   * @brief Check whether Git integration is enabled.
   * @param defaultValue Value returned if not saved.
   * @return True if Git integration is enabled.
   */
  static auto isUseGit(const bool &defaultValue = QVariant().toBool()) -> bool;
  /**
   * @brief Check whether content search is enabled.
   * @param defaultValue Value returned if not saved (defaults to false).
   * @return True if grep search is enabled.
   */
  static auto isUseGrepSearch(const bool &defaultValue = false) -> bool;
  /**
   * @brief Check whether OTP support is enabled.
   * @param defaultValue Value returned if not saved (defaults to true).
   * @return True if OTP support is enabled.
   */
  static auto isUseOtp(const bool &defaultValue = true) -> bool;
  /**
   * @brief Save qrencode executable path.
   * @param qrencodeExecutable Path to qrencode executable.
   */
  static void setQrencodeExecutable(const QString &qrencodeExecutable);

  /**
   * @brief Get complete password generation configuration.
   * @return Password generation configuration.
   */
  static auto getPasswordConfiguration() -> PasswordConfiguration;
  /**
   * @brief Check whether closing the window hides the application.
   * @param defaultValue Value returned if not saved.
   * @return True if close action hides the application.
   */
  static auto isHideOnClose(const bool &defaultValue = QVariant().toBool())
      -> bool;
  /**
   * @brief Check whether main window should stay always on top.
   * @param defaultValue Value returned if not saved.
   * @return True if always-on-top is enabled.
   */
  static auto isAlwaysOnTop(const bool &defaultValue = QVariant().toBool())
      -> bool;
  /**
   * @brief Check whether automatic push is enabled.
   * @param defaultValue Value returned if not saved.
   * @return True if automatic push is enabled.
   */
  static auto isAutoPush(const bool &defaultValue = QVariant().toBool())
      -> bool;
  /**
   * @brief Get showProcessOutput setting.
   * @param defaultValue Default value if not set.
   * @return Whether process output should be displayed.
   */
  static auto isShowProcessOutput(const bool &defaultValue = false) -> bool;
  /**
   * @brief Get all configured profiles.
   * @return Profile map keyed by profile name.
   */
  static auto getProfiles() -> Profiles;
  /**
   * @brief Save all configured profiles.
   * @param profiles Profile map keyed by profile name.
   */
  static void setProfiles(const Profiles &profiles);

  /**
   * @brief Get currently active pass backend instance.
   * @return Pointer to pass backend.
   */
  static auto getPass() -> Pass *;
  /**
   * @brief Get real pass backend instance.
   * @return Pointer to real pass backend.
   */
  static auto getRealPass() -> RealPass *;
  /**
   * @brief Get imitate pass backend instance.
   * @return Pointer to imitate pass backend.
   */
  static auto getImitatePass() -> ImitatePass *;
  /**
   * @brief Whether no backend, the active one or one kept from before a
   * switch, runs or waits for anything (PassBackendFactory::isIdle()).
   * @return true when all are idle.
   */
  static auto backendsIdle() -> bool;
};

#endif // SRC_QTPASSSETTINGS_H_
