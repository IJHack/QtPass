// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements QtPassSettings; getInstance() picks the portable
 * `qtpass.ini` over the platform store, and getProfiles()/setProfiles()
 * read and write the `profile/<name>/` groups.
 */
#include "qtpasssettings.h"
#include "pass.h"
#include "passbackendfactory.h"
#include "settingsserializer.h"

#include "util.h"

#include <QCoreApplication>
#include <QCursor>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QScreen>
#include <utility>

bool QtPassSettings::initialized = false;

QtPassSettings *QtPassSettings::m_instance = nullptr;
// Portable mode: a qtpass.ini next to the executable wins over the platform
// settings store.
auto QtPassSettings::getInstance() -> QtPassSettings * {
  if (!QtPassSettings::initialized) {
    QString portable_ini = QCoreApplication::applicationDirPath() +
                           QDir::separator() + "qtpass.ini";
    if (QFile(portable_ini).exists()) {
      m_instance = new QtPassSettings(portable_ini, QSettings::IniFormat);
    } else {
      m_instance = new QtPassSettings("IJHack", "QtPass");
    }

    initialized = true;
  }

  return m_instance;
}

auto QtPassSettings::load() -> AppSettings {
  AppSettings s = SettingsSerializer::load(*getInstance());
  if (!s.passStore.isEmpty()) {
    s.passStore = QDir::cleanPath(QDir(s.passStore).absolutePath());
    if (!s.passStore.endsWith('/'))
      s.passStore += '/';
  }
  return s;
}

auto QtPassSettings::activeProfileFlag(std::optional<bool> Profile::*flag)
    -> std::optional<bool> {
  const QString name = getProfile();
  if (name.isEmpty()) {
    return std::nullopt;
  }
  const Profiles profiles = getProfiles();
  const auto active = profiles.constFind(name);
  return active == profiles.constEnd() ? std::nullopt : (*active).*flag;
}

#ifndef Q_OS_WIN
#include <sys/stat.h>
#endif

namespace {
/// Spellings compare without case where file systems usually ignore it
/// (Windows, macOS). On a macOS volume that tells case apart, two folders
/// differing only in case then count as one profile's store: the safe way
/// round here, a signing key applied rather than dropped.
#if defined(Q_OS_WIN) || defined(Q_OS_MACOS)
constexpr auto kStoreCase = Qt::CaseInsensitive;
#else
constexpr auto kStoreCase = Qt::CaseSensitive;
#endif

/**
 * @brief A folder as compared with a profile's store: resolved when it
 *        exists, cleaned otherwise.
 * @param path A folder.
 * @return The path to compare.
 */
auto comparableFolder(const QString &path) -> QString {
  const QString real = QFileInfo(path).canonicalFilePath();
  return real.isEmpty() ? QDir::cleanPath(QDir(path).absolutePath()) : real;
}

/**
 * @brief Whether @p a and @p b are one folder: decided by the file system
 *        when both exist (whatever case each is spelled in), else by
 *        comparing the spellings.
 * @param a One folder.
 * @param b The other.
 * @return true when they are the same folder.
 */
auto sameFolder(const QString &a, const QString &b) -> bool {
#ifndef Q_OS_WIN
  struct stat first{};
  struct stat second{};
  if (::stat(QFile::encodeName(a).constData(), &first) == 0 &&
      ::stat(QFile::encodeName(b).constData(), &second) == 0) {
    return first.st_dev == second.st_dev && first.st_ino == second.st_ino;
  }
#endif
  return comparableFolder(a).compare(comparableFolder(b), kStoreCase) == 0;
}

} // namespace

void QtPassSettings::takeProfileOfStore(AppSettings &settings,
                                        const Profiles &profiles) {
  if (settings.passStore.isEmpty()) {
    return;
  }
  const QString store = comparableFolder(settings.passStore);
  QString inside;
  int insideLength = -1;
  // Several profiles can share a folder. The active one wins when it is
  // among them (an OK that changed nothing changes nothing); else one with
  // a signing key wins over one without, so a typed folder never opens
  // unsigned while a signed profile claims it; else the first by name.
  QString exact;
  for (auto i = profiles.cbegin(); i != profiles.cend(); ++i) {
    if (i.key().isEmpty() || i.value().path.isEmpty()) {
      continue;
    }
    const QString root = comparableFolder(i.value().path);
    if (sameFolder(settings.passStore, i.value().path)) {
      if (i.key() == settings.activeProfile) {
        exact = i.key();
        break;
      }
      if (exact.isEmpty() || (profiles.value(exact).signingKey.isEmpty() &&
                              !i.value().signingKey.isEmpty())) {
        exact = i.key();
      }
      continue;
    }
    // Inside a signed profile's store: its lists are signed with that key.
    // The deepest such store wins.
    if (!i.value().signingKey.isEmpty() &&
        store.startsWith(root + QLatin1Char('/'), kStoreCase) &&
        root.size() > insideLength) {
      inside = i.value().signingKey;
      insideLength = static_cast<int>(root.size());
    }
  }
  if (!exact.isEmpty()) {
    settings.activeProfile = exact;
    settings.passSigningKey = profiles.value(exact).signingKey;
    return;
  }
  if (!inside.isEmpty()) {
    settings.passSigningKey = inside;
  }
}

auto QtPassSettings::loadEffective() -> AppSettings {
  AppSettings s = load();
  const Profiles profiles = getProfiles();
  const auto active = profiles.constFind(s.activeProfile);
  if (!s.activeProfile.isEmpty() && active != profiles.constEnd()) {
    s.useGit = active->useGit.value_or(s.useGit);
    s.autoPush = active->autoPush.value_or(s.autoPush);
    s.autoPull = active->autoPull.value_or(s.autoPull);
  }
  return s;
}

void QtPassSettings::save(const AppSettings &settings) {
  SettingsSerializer::save(*getInstance(), settings);
  // The "use pass" mode may have changed; rebuild the backend on next use.
  PassBackendFactory::invalidate();
}

auto QtPassSettings::getPasswordConfiguration() -> PasswordConfiguration {
  return SettingsSerializer::loadPasswordConfiguration(*getInstance());
}

auto QtPassSettings::getProfiles() -> Profiles {
  getInstance()->beginGroup(SettingsConstants::profile);
  Profiles profiles;

  // migration from version <= v1.3.2: profiles datastructure
  QStringList childKeys = getInstance()->childKeys();
  for (const auto &key : std::as_const(childKeys)) {
    Profile profile;
    profile.path = getInstance()->value(key).toString();
    profiles.insert(key, profile);
  }
  // /migration from version <= v1.3.2

  QStringList childGroups = getInstance()->childGroups();
  for (const auto &group : std::as_const(childGroups)) {
    Profile profile;
    profile.path = getInstance()->value(group + "/path").toString();
    profile.signingKey = getInstance()->value(group + "/signingKey").toString();
    profile.useGit = Profile::flagFromString(
        getInstance()->value(group + "/useGit").toString());
    profile.autoPush = Profile::flagFromString(
        getInstance()->value(group + "/autoPush").toString());
    profile.autoPull = Profile::flagFromString(
        getInstance()->value(group + "/autoPull").toString());
    profiles.insert(group, profile);
  }

  getInstance()->endGroup();

  return profiles;
}

void QtPassSettings::setProfiles(const Profiles &profiles) {
  // "profile" is both the active-profile scalar (getProfile()) and the
  // profile/<name>/ group; remove() wipes both, which would switch the active
  // store on every save, so preserve the active name across the rewrite.
  const QString activeProfile =
      getInstance()->value(SettingsConstants::profile).toString();
  getInstance()->remove(SettingsConstants::profile);
  if (!activeProfile.isEmpty()) {
    getInstance()->setValue(SettingsConstants::profile, activeProfile);
  }
  getInstance()->beginGroup(SettingsConstants::profile);

  for (auto i = profiles.cbegin(); i != profiles.cend(); ++i) {
    getInstance()->setValue(i.key() + "/path", i.value().path);
    getInstance()->setValue(i.key() + "/signingKey", i.value().signingKey);
    getInstance()->setValue(i.key() + "/useGit",
                            Profile::flagToString(i.value().useGit));
    getInstance()->setValue(i.key() + "/autoPush",
                            Profile::flagToString(i.value().autoPush));
    getInstance()->setValue(i.key() + "/autoPull",
                            Profile::flagToString(i.value().autoPull));
  }

  getInstance()->endGroup();
}

auto QtPassSettings::getPass() -> Pass * {
  return PassBackendFactory::getPass();
}

auto QtPassSettings::getVersion(const QString &defaultValue) -> QString {
  return getInstance()
      ->value(SettingsConstants::version, defaultValue)
      .toString();
}
void QtPassSettings::setVersion(const QString &version) {
  getInstance()->setValue(SettingsConstants::version, version);
}

auto QtPassSettings::getGeometry(const QByteArray &defaultValue) -> QByteArray {
  return getInstance()
      ->value(SettingsConstants::geometry, defaultValue)
      .toByteArray();
}
void QtPassSettings::setGeometry(const QByteArray &geometry) {
  getInstance()->setValue(SettingsConstants::geometry, geometry);
}

auto QtPassSettings::getSavestate(const QByteArray &defaultValue)
    -> QByteArray {
  return getInstance()
      ->value(SettingsConstants::savestate, defaultValue)
      .toByteArray();
}
void QtPassSettings::setSavestate(const QByteArray &saveState) {
  getInstance()->setValue(SettingsConstants::savestate, saveState);
}

auto QtPassSettings::getDialogGeometry(const QString &key,
                                       const QByteArray &defaultValue)
    -> QByteArray {
  return getInstance()
      ->value(SettingsConstants::dialogGeometry + "/" + key, defaultValue)
      .toByteArray();
}
void QtPassSettings::setDialogGeometry(const QString &key,
                                       const QByteArray &geometry) {
  getInstance()->setValue(SettingsConstants::dialogGeometry + "/" + key,
                          geometry);
}

void QtPassSettings::setUsePass(const bool &usePass) {
  getInstance()->setValue(SettingsConstants::usePass, usePass);
  // Backend selection changed: force re-selection on next getPass().
  PassBackendFactory::invalidate();
}

auto QtPassSettings::getAutoclearSeconds(const int &defaultValue) -> int {
  return getInstance()
      ->value(SettingsConstants::autoclearSeconds, defaultValue)
      .toInt();
}
// Creates the directory if missing; the result always ends in a separator.
auto QtPassSettings::getPassStore(const QString &defaultValue) -> QString {
  QString returnValue = getInstance()
                            ->value(SettingsConstants::passStore, defaultValue)
                            .toString();

  returnValue = QDir(returnValue).absolutePath();

  // ensure directory exists if never used pass or misconfigured.
  // otherwise process->setWorkingDirectory(passStore); will fail on execution.
  if (!QDir(returnValue).exists()) {
    if (!Util::mkpathForStore(returnValue)) {
      qWarning() << "Failed to create password store directory:" << returnValue;
    }
  }

  if (!returnValue.endsWith("/") && !returnValue.endsWith(QDir::separator())) {
    returnValue += QDir::separator();
  }

  return returnValue;
}
void QtPassSettings::setPassStore(const QString &passStore) {
  getInstance()->setValue(SettingsConstants::passStore, passStore);
}
void QtPassSettings::initExecutables() {
  AppSettings s = QtPassSettings::load();
  if (s.passExecutable.isEmpty())
    s.passExecutable = Util::findBinaryInPath("pass");
  if (s.gitExecutable.isEmpty())
    s.gitExecutable = Util::findBinaryInPath("git");
  if (s.gpgExecutable.isEmpty()) {
    s.gpgExecutable = Util::findBinaryInPath("gpg2");
    if (s.gpgExecutable.isEmpty())
      s.gpgExecutable = Util::findBinaryInPath("gpg");
  }
  if (s.pwgenExecutable.isEmpty())
    s.pwgenExecutable = Util::findBinaryInPath("pwgen");
  QtPassSettings::save(s);
}
auto QtPassSettings::getPassExecutable(const QString &defaultValue) -> QString {
  return getInstance()
      ->value(SettingsConstants::passExecutable, defaultValue)
      .toString();
}

auto QtPassSettings::getProfile(const QString &defaultValue) -> QString {
  return getInstance()
      ->value(SettingsConstants::profile, defaultValue)
      .toString();
}
// With a true default and nothing stored, a store with a .git dir means Git.
auto QtPassSettings::isUseGit(const bool &defaultValue) -> bool {
  // The active profile's own flag, else the Git page's.
  if (const std::optional<bool> own = activeProfileFlag(&Profile::useGit)) {
    return *own;
  }
  bool storedValue =
      getInstance()->value(SettingsConstants::useGit, defaultValue).toBool();
  if (storedValue == defaultValue && defaultValue) {
    QString passStore = getPassStore();
    if (QFileInfo(passStore).isDir() &&
        QFileInfo(passStore + QDir::separator() + ".git").isDir()) {
      return true;
    }
  }
  return storedValue;
}
auto QtPassSettings::isUseGrepSearch(const bool &defaultValue) -> bool {
  return getInstance()
      ->value(SettingsConstants::useGrepSearch, defaultValue)
      .toBool();
}

auto QtPassSettings::isUseOtp(const bool &defaultValue) -> bool {
  return getInstance()->value(SettingsConstants::useOtp, defaultValue).toBool();
}

void QtPassSettings::setQrencodeExecutable(const QString &qrencodeExecutable) {
  getInstance()->setValue(SettingsConstants::qrencodeExecutable,
                          qrencodeExecutable);
}

auto QtPassSettings::isHideOnClose(const bool &defaultValue) -> bool {
  return getInstance()
      ->value(SettingsConstants::hideOnClose, defaultValue)
      .toBool();
}
auto QtPassSettings::isAlwaysOnTop(const bool &defaultValue) -> bool {
  return getInstance()
      ->value(SettingsConstants::alwaysOnTop, defaultValue)
      .toBool();
}

auto QtPassSettings::isAutoPush(const bool &defaultValue) -> bool {
  if (const std::optional<bool> own = activeProfileFlag(&Profile::autoPush)) {
    return *own;
  }
  return getInstance()
      ->value(SettingsConstants::autoPush, defaultValue)
      .toBool();
}

auto QtPassSettings::isShowProcessOutput(const bool &defaultValue) -> bool {
  return getInstance()
      ->value(SettingsConstants::showProcessOutput, defaultValue)
      .toBool();
}
auto QtPassSettings::getRealPass() -> RealPass * {
  return PassBackendFactory::getRealPass();
}
auto QtPassSettings::getImitatePass() -> ImitatePass * {
  return PassBackendFactory::getImitatePass();
}

auto QtPassSettings::backendsIdle() -> bool {
  return PassBackendFactory::isIdle();
}
