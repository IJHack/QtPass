// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @brief Integration tests for ImitatePass and RealPass backends.
 *
 * These tests spin up a real GPG homedir, generate a temporary key, and drive
 * the password-store operations end-to-end without mocking gpg.
 *
 * Prerequisites (all available on standard CI):
 *   - gpg (GnuPG 2.x)
 *   - pass (optional – RealPass tests are skipped when absent)
 *   - pass otp extension (optional – OTP tests skipped when absent)
 */

#include <algorithm>
#include <atomic>
#include <functional>
#include <thread>
#include <utility>

#include <QAbstractItemModel>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QThread>
#include <QTimer>
#include <QTreeView>
#include <QtTest>

#include "../../../src/entryrecord.h"
#include "../../../src/enums.h"
#include "../../../src/executor.h"
#include "../../../src/gpgidsigner.h"
#include "../../../src/imitatepass.h"
#include "../../../src/mainwindow.h"
#include "../../../src/pass.h"
#include "../../../src/passbackendfactory.h"
#include "../../../src/passworddialog.h"
#include "../../../src/qtpasssettings.h"
#include "../../../src/realpass.h"
#include "../../../src/userinfo.h"
#include "../../../src/usersdialog.h"
#include "../testsettings.h"

// After the Qt headers: Q_OS_WIN comes from them.
#ifndef Q_OS_WIN
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

using GrepResults = QList<QPair<QString, QStringList>>;
Q_DECLARE_METATYPE(GrepResults)

#define INIT_IMITATE_STORE_OR_FAIL(storeDir, pass)                             \
  do {                                                                         \
    /* Note: storeDir and pass must be lvalues (not parenthesized) because     \
       initImitateStore takes non-const references. */                         \
    QString _initImitateStoreErr = initImitateStore(storeDir, pass);           \
    if (!_initImitateStoreErr.isEmpty())                                       \
      QFAIL(qPrintable(_initImitateStoreErr));                                 \
  } while (0)

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

static QString findGpg() {
  for (const auto &c : {"/usr/bin/gpg2", "/usr/bin/gpg", "/usr/local/bin/gpg2",
                        "/usr/local/bin/gpg"}) {
    if (QFile::exists(c))
      return c;
  }
  return QStandardPaths::findExecutable("gpg");
}

static QString findGpgconf() {
  for (const auto &c : {"/usr/bin/gpgconf", "/usr/local/bin/gpgconf"}) {
    if (QFile::exists(c))
      return c;
  }
  return QStandardPaths::findExecutable("gpgconf");
}

static QString findPass() { return QStandardPaths::findExecutable("pass"); }

// Read a whole file; empty when it cannot be opened.
static QByteArray readFileBytes(const QString &path) {
  QFile f(path);
  if (!f.open(QIODevice::ReadOnly))
    return {};
  return f.readAll();
}

// Encrypt @p bytes as they are (not through QString) to @p recipients into
// @p gpgFile, as another tool (pass insert -m from a Latin-1 terminal, a
// key file) would have stored them. Returns gpg's exit code.
static int encryptBytesTo(const QString &gnupgHome, const QByteArray &bytes,
                          const QStringList &recipients,
                          const QString &gpgFile) {
  QStringList args = {"--batch", "--yes", "--trust-model", "always",
                      "-e",      "-o",    gpgFile};
  for (const QString &r : recipients) {
    args << "-r" << r;
  }
  QProcess p;
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert("GNUPGHOME", gnupgHome);
  p.setProcessEnvironment(env);
  p.start(findGpg(), args);
  p.write(bytes);
  p.closeWriteChannel();
  p.waitForFinished(30000);
  return p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
}

// Decrypt @p gpgFile to its exact bytes; empty on failure.
static QByteArray decryptBytes(const QString &gnupgHome,
                               const QString &gpgFile) {
  QProcess p;
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert("GNUPGHOME", gnupgHome);
  p.setProcessEnvironment(env);
  p.start(findGpg(), {"--batch", "--quiet", "-d", gpgFile});
  p.waitForFinished(30000);
  return p.exitCode() == 0 ? p.readAllStandardOutput() : QByteArray();
}

// Run gpg synchronously with the given GNUPGHOME, return exit code.
static int runGpg(const QString &gnupgHome, const QStringList &args,
                  const QString &input = QString(), QString *out = nullptr,
                  QString *err = nullptr) {
  QProcess p;
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert("GNUPGHOME", gnupgHome);
  p.setProcessEnvironment(env);
  p.start(findGpg(), args);
  if (!input.isEmpty()) {
    p.write(input.toUtf8());
    p.closeWriteChannel();
  }
  p.waitForFinished(30000);
  if (out)
    *out = QString::fromUtf8(p.readAllStandardOutput());
  if (err)
    *err = QString::fromUtf8(p.readAllStandardError());
  return p.exitCode();
}

// Generate a test GPG key with the given identity in GNUPGHOME; returns its
// fingerprint.
static QString generateNamedTestKey(const QString &gnupgHome,
                                    const QString &name, const QString &email) {
  const QString batch = QStringLiteral("%no-protection\n"
                                       "Key-Type: RSA\n"
                                       "Key-Length: 2048\n"
                                       "Subkey-Type: RSA\n"
                                       "Subkey-Length: 2048\n"
                                       "Name-Real: %1\n"
                                       "Name-Email: %2\n"
                                       "Expire-Date: 0\n"
                                       "%commit\n")
                            .arg(name, email);

  int rc = runGpg(gnupgHome, {"--batch", "--gen-key"}, batch);
  if (rc != 0)
    return {};

  QString out;
  runGpg(gnupgHome, {"--with-colons", "--fingerprint", email}, QString(), &out);

  QString fingerprint;
  for (const auto &line : out.split('\n')) {
    if (line.startsWith("fpr:")) {
      const auto parts = line.split(':');
      if (parts.size() >= 10) {
        fingerprint = parts[9].trimmed();
        break;
      }
    }
  }
  if (fingerprint.isEmpty())
    return {};

  // Explicitly set ultimate trust — some GPG versions don't auto-assign it
  // from --gen-key --batch, which causes encryption to refuse the key.
  if (runGpg(gnupgHome, {"--batch", "--import-ownertrust"},
             fingerprint + ":6:\n") != 0) {
    qWarning() << "Failed to import ownertrust for key:" << fingerprint;
    return {};
  }

  return fingerprint;
}

// Generate the default integration test key.
static QString generateTestKey(const QString &gnupgHome) {
  return generateNamedTestKey(gnupgHome, "QtPass Integration Test",
                              "qtpass-test@localhost");
}

// Return the 16-char encryption-subkey key IDs a .gpg file is encrypted to,
// parsed from `gpg --list-packets` (works without the secret key).
static QStringList recipientKeyIds(const QString &gnupgHome,
                                   const QString &gpgFile) {
  QString out;
  QString err;
  runGpg(gnupgHome, {"--list-packets", gpgFile}, QString(), &out, &err);
  const QString combined = out + err;
  QStringList ids;
  static const QRegularExpression re(QStringLiteral("keyid ([0-9A-Fa-f]{16})"));
  auto it = re.globalMatch(combined);
  while (it.hasNext()) {
    ids << it.next().captured(1).toUpper();
  }
  return ids;
}

// Return the 16-char key ID of a primary key's encryption subkey.
static QString encryptionSubkeyId(const QString &gnupgHome,
                                  const QString &fingerprint) {
  QString out;
  runGpg(gnupgHome, {"--with-colons", "--list-keys", fingerprint}, QString(),
         &out);
  for (const auto &line : out.split('\n')) {
    if (line.startsWith("sub:")) {
      const auto f = line.split(':');
      // field 12 = capabilities (contains 'e' for an encryption key),
      // field 5 = key ID.
      if (f.size() >= 12 && f.at(11).contains('e')) {
        return f.at(4).trimmed().toUpper();
      }
    }
  }
  return {};
}

// ---------------------------------------------------------------------------
// Test class
// ---------------------------------------------------------------------------

/// The body the revoked-key test signs; any recipient list would do.
static const QByteArray kSignedListBody = QByteArrayLiteral("ALICE\n");

class tst_integration : public QObject {
  Q_OBJECT

  QString m_gpgExe;
  QTemporaryDir m_gnupgHome;
  QString m_keyFingerprint;
  QString m_keyFingerprint2;

  // Wait for a signal spy to receive at least one signal (up to timeoutMs).
  static bool waitForSignal(QSignalSpy &spy, int timeoutMs = 15000) {
    if (spy.count() > 0)
      return true;
    return spy.wait(timeoutMs);
  }

  // Initialize a Pass object with the test keyring and store.
  static void setupPass(Pass &pass) {
    AppSettings s = QtPassSettings::load();
    pass.init(s);
    pass.updateEnv();
  }

  // Initialize a temporary pass store with an .gpg-id file and ImitatePass.
  // Returns empty QString on success, or an error message on failure.
  auto initImitateStore(QTemporaryDir &storeDir, ImitatePass &pass) -> QString {
    if (!storeDir.isValid())
      return QStringLiteral("temp dir invalid");
    QtPassSettings::setPassStore(storeDir.path());
    {
      QFile gpgId(QDir::cleanPath(storeDir.path() + "/.gpg-id"));
      if (!gpgId.open(QIODevice::WriteOnly | QIODevice::Text))
        return QStringLiteral("failed to open .gpg-id");
      QByteArray payload = (m_keyFingerprint + "\n").toUtf8();
      qint64 bytesWritten = gpgId.write(payload);
      if (bytesWritten != payload.size())
        return QStringLiteral("failed to write .gpg-id");
    }
    AppSettings s = QtPassSettings::load();
    pass.init(s);
    pass.updateEnv();
    return QString();
  }

  static auto gpgInsertErrorMsg(const QSignalSpy &errorSpy) -> QByteArray {
    if (errorSpy.count() > 0)
      return QString("GPG Insert error (rc=%1): %2")
          .arg(errorSpy[0][0].toInt())
          .arg(errorSpy[0][1].toString())
          .toUtf8();
    return "finishedInsert not emitted (GPG may have hung or failed to start)";
  }

  // Run a git config command and verify it succeeds.
  static auto runGitConfig(QProcess &proc, const QString &gitExe,
                           const QStringList &args) -> bool {
    proc.start(gitExe, args);
    if (!proc.waitForStarted()) {
      return false;
    }
    if (!proc.waitForFinished()) {
      return false;
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
      return false;
    }
    return true;
  }

  // Initialize a git repo with local identity and disabled commit signing so
  // ImitatePass git operations succeed in tests. Returns true on success.
  static auto initGitRepo(const QString &storePath, const QString &gitExe)
      -> bool {
    QProcess gitInit;
    gitInit.setWorkingDirectory(storePath);
    gitInit.start(gitExe, {"init"});
    if (!gitInit.waitForFinished() || gitInit.exitCode() != 0) {
      return false;
    }
    QProcess cfgName;
    cfgName.setWorkingDirectory(storePath);
    if (!runGitConfig(cfgName, gitExe, {"config", "user.name", "Test User"})) {
      return false;
    }
    QProcess cfgEmail;
    cfgEmail.setWorkingDirectory(storePath);
    if (!runGitConfig(cfgEmail, gitExe,
                      {"config", "user.email", "test@example.com"})) {
      return false;
    }
    QProcess cfgSign;
    cfgSign.setWorkingDirectory(storePath);
    return runGitConfig(cfgSign, gitExe, {"config", "commit.gpgsign", "false"});
  }

  // A store made by `pass init`, under Git with every file committed, and
  // the settings pointing at it with the pass backend and Git on. Empty on
  // success, else what failed.
  auto initRealPassGitStore(const QString &store, const QString &passExe,
                            const QString &gitExe) -> QString {
    QtPassSettings::setPassStore(store);
    {
      AppSettings s = QtPassSettings::load();
      s.passExecutable = passExe;
      s.gpgExecutable = m_gpgExe;
      s.gitExecutable = gitExe;
      s.useGit = true;
      QtPassSettings::save(s);
    }
    QtPassSettings::setUsePass(true);
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("GNUPGHOME", m_gnupgHome.path());
    env.insert("PASSWORD_STORE_DIR", store);
    QProcess init;
    init.setProcessEnvironment(env);
    init.start(passExe, {"init", m_keyFingerprint});
    if (!init.waitForFinished(15000) || init.exitCode() != 0)
      return QStringLiteral("pass init failed");
    if (!initGitRepo(store, gitExe))
      return QStringLiteral("git init failed");
    if (!runGit(store, gitExe, {"add", "-A"}) ||
        !runGit(store, gitExe, {"commit", "-q", "-m", "store"}))
      return QStringLiteral("first commit failed");
    return {};
  }

  // Run git in @p dir; true when it exits 0. @p out receives stdout.
  static auto runGit(const QString &dir, const QString &gitExe,
                     const QStringList &args, QString *out = nullptr) -> bool {
    QProcess git;
    git.setWorkingDirectory(dir);
    git.start(gitExe, args);
    if (!git.waitForFinished(15000) || git.exitCode() != 0)
      return false;
    if (out != nullptr)
      *out = QString::fromUtf8(git.readAllStandardOutput());
    return true;
  }

  /**
   * @brief Makes a bare remote of the store, which pulls from it by merging,
   *        and a clone of that remote for someone else to push from.
   * @param store The store, a Git repository with a commit.
   * @param dir Where the remote and the clone go.
   * @param gitExe The git executable.
   * @param clone Set to the path of the clone.
   * @return Whether every Git command succeeded.
   */
  static auto cloneBesideRemote(const QString &store, const QString &dir,
                                const QString &gitExe, QString *clone) -> bool {
    const QString bare = dir + QStringLiteral("/remote.git");
    *clone = dir + QStringLiteral("/clone");
    QProcess head;
    head.setWorkingDirectory(store);
    head.start(gitExe, {"symbolic-ref", "--short", "HEAD"});
    if (!head.waitForFinished() || head.exitCode() != 0) {
      return false;
    }
    const QString branch =
        QString::fromUtf8(head.readAllStandardOutput()).trimmed();
    return runGit(dir, gitExe, {"clone", "-q", "--bare", store, bare}) &&
           runGit(store, gitExe, {"remote", "add", "origin", bare}) &&
           runGit(store, gitExe, {"fetch", "-q", "origin"}) &&
           runGit(store, gitExe,
                  {"branch", "-q", "--set-upstream-to=origin/" + branch}) &&
           runGit(store, gitExe, {"config", "pull.rebase", "false"}) &&
           runGit(dir, gitExe, {"clone", "-q", bare, *clone}) &&
           runGit(*clone, gitExe, {"config", "user.name", "Other"}) &&
           runGit(*clone, gitExe, {"config", "user.email", "o@example.org"}) &&
           runGit(*clone, gitExe, {"config", "commit.gpgsign", "false"});
  }

  /**
   * @brief The pull swaps the entry a move (or copy) just made; see its two
   *        tests.
   * @param move Whether the entry is moved; copied otherwise.
   */
  void pulledSubstitution(bool move);

private Q_SLOTS:
  void imitatePass_entryPulledWhileAddingAUserIsHeld();
  void imitatePass_subfolderWhoseListThePullRemovesIsHeld_data();
  void imitatePass_subfolderWhoseListThePullRemovesIsHeld();
  void imitatePass_agreedEntryChangedByThePullIsHeld();
  void imitatePass_heldMovedEntryKeepsThePushWaiting_data();
  void imitatePass_heldMovedEntryKeepsThePushWaiting();
  void imitatePass_readerThePullAddsWhereItLandsIsAskedAbout_data();
  void imitatePass_readerThePullAddsWhereItLandsIsAskedAbout();
  void imitatePass_savingAfterACancelledRunAsksOnlyWhatIsNew();
  void imitatePass_whoALaterSaveRemovesKeepsThePushWaiting();
  void initTestCase();
  void cleanupTestCase();

  // ImitatePass backend
  void imitatePass_insertAndShow();
  void imitatePass_addressLineMatchesOnlyThatAddress();
  void imitatePass_usersDialogTicksNoLookAlike();
  void imitatePass_insertAndGrep();
  void imitatePass_grepSkipsUndecryptableFiles();
  void imitatePass_insertMoveAndShow();
  void imitatePass_colonNameIsAnEntryInTheStore();
  void imitatePass_insertCopyAndShow();
  void imitatePass_copyOntoFolderAndShow();
  void imitatePass_copyOntoExistingEntryClash();
  void imitatePass_copyIntoFolderReencryptsToFolderKey();
  void imitatePass_reencryptLeavesAForeignEntryForTheUser();
  void imitatePass_moveIntoFolderReencryptsToFolderKey();
  void imitatePass_gitMoveReencryptsOnceItRan();
  void imitatePass_moveOntoANameAFolderHasHandsNothingOver();
  void imitatePass_movedFolderHoldsAPlantedEntry();
  void imitatePass_movedEntryChangedByThePullIsHeld();
  void imitatePass_copiedEntryChangedByThePullIsNotHandedOver();
  void imitatePass_entryPulledIntoAMovedFolderIsHeld();
  void imitatePass_noMessageBoxInsideATransaction();
  void imitatePass_insertAndRemove();
  void imitatePass_generateGpgKeysEmptyExecutable();
  void imitatePass_nestedDirectoryInsertAndShow();
  void imitatePass_editExistingEntry();
  void imitatePass_grepCaseInsensitive();
  void imitatePass_specialCharactersInPassword();
  void imitatePass_emptyPassword();
  void imitatePass_gitInitAndCommit();
  void imitatePass_gitCopyAndShow();
  void imitatePass_insertCompletesWhenGitNotConfigured();
  void imitatePass_removeFallsBackWhenGitNotConfigured();
  void imitatePass_moveFallsBackWhenGitNotConfigured();
  void imitatePass_usersDialogListsAndFilters();
  void imitatePass_multiRecipientReencryptChangesRecipients();
  void imitatePass_editNamesWhoWouldGainTheEntry();
  void imitatePass_editAsksForARenamedFolderWhateverItsIdsSay();
  void imitatePass_aListThereAtFirstOpenIsMissedOnceRemoved();
  void mainWindow_asksBeforeTakingAnotherStoresId();
  void imitatePass_reencryptKeyListingWritesNoFile();
  void imitatePass_gitAttributesPinnedForStore();
  void gitAttributesPinnedForWorktreeAndNestedStores();
  void imitatePass_gitInitPinsAttributes();
  void gitAttributesPinFollowsNoLink();
  void theProbeNamesTheKeysGpgLooksAtForALine();
  void imitatePass_ignoredEntryIsStillCommitted();
  void imitatePass_insertIgnoresGpgConfEncryptTo();
  void imitatePass_reencryptIgnoresGpgConfEncryptTo();
  void imitatePass_reencryptPreservesPerFolderRecipients();
  void imitatePass_reencryptIncludesDotNamedEntries();
  void imitatePass_signedGpgIdInitAndReencrypt();
  void imitatePass_tamperedGpgIdSignatureAbortsReencrypt();
  void imitatePass_reencryptMixedFailuresReportedOnce();
  void mainWindow_selectingEntryShowsDecryptedContent();
  void mainWindow_editEntryThroughModalDialogUpdatesContent();

  // UTF-8 and unicode handling
  void imitatePass_utf8Characters();
  void imitatePass_showFlagsAnEntryThatIsNotUtf8();
  void imitatePass_reencryptKeepsBytesThatAreNotUtf8();

  // Edge cases
  void imitatePass_longPassword();
  void imitatePass_multilineContent();

  // RealPass backend (skipped if `pass` not installed)
  void realPass_insertAndShow();
  void realPass_initThatCannotReencryptIsReported();
  void realPass_insertAndGrep();
  void realPass_unrecordedEntryIsReported();
  void realPass_initRefusesUnrecordedFiles();
  void realPass_fileManagerFilesGetAHint();
  void realPass_refusesStagedAndUnignoredFiles();
  void realPass_checksTheRepositoryPassCommitsIn();
  void realPass_dashNameDoesNotEscapeStore();
  void realPass_pushedBareRepoDoesNotRunCommand();
  void gpgIdSigner_revokedExpiredKeyRefusedUnderTrustModelAlways();

  // pass-otp (skipped if extension not installed)
};

// ---------------------------------------------------------------------------

void tst_integration::initTestCase() {
  isolateTestSettings();
  m_gpgExe = findGpg();
  if (m_gpgExe.isEmpty())
    QSKIP("gpg not found – skipping integration tests");

  QVERIFY2(m_gnupgHome.isValid(), "Failed to create temp GNUPGHOME");
  // Restrict permissions so gpg2 doesn't complain about unsafe homedir.
  QFile::setPermissions(m_gnupgHome.path(),
                        QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);

  // Configure gpg-agent for headless/CI: allow loopback pinentry so GPG
  // never blocks waiting for a PIN dialog on systems without a pinentry GUI.
  {
    QByteArray agentPayload =
        "allow-loopback-pinentry\ndefault-cache-ttl 300\n";
#ifdef Q_OS_LINUX
    agentPayload += "pinentry-program /usr/bin/pinentry-tty\n";
#endif
    QFile agentConf(QDir::cleanPath(m_gnupgHome.path() + "/gpg-agent.conf"));
    QVERIFY2(
        agentConf.open(QIODevice::WriteOnly | QIODevice::Text),
        qPrintable("Cannot open gpg-agent.conf: " + agentConf.errorString()));
    QVERIFY2(
        agentConf.write(agentPayload) == agentPayload.size(),
        qPrintable("Cannot write gpg-agent.conf: " + agentConf.errorString()));
    // auto-key-locate local: a recipient the keyring lacks is not looked up
    // on the network (WKD, keyservers), which offline takes tens of seconds.
    const QByteArray gpgPayload =
        "pinentry-mode loopback\nbatch\nno-tty\nauto-key-locate local\n";
    QFile gpgConf(QDir::cleanPath(m_gnupgHome.path() + "/gpg.conf"));
    QVERIFY2(gpgConf.open(QIODevice::WriteOnly | QIODevice::Text),
             qPrintable("Cannot open gpg.conf: " + gpgConf.errorString()));
    QVERIFY2(gpgConf.write(gpgPayload) == gpgPayload.size(),
             qPrintable("Cannot write gpg.conf: " + gpgConf.errorString()));
  }

  // Pre-start the agent so GPG subprocesses don't hang waiting for it.
  {
    QString gpgconfExe = findGpgconf();
    if (gpgconfExe.isEmpty()) {
      QSKIP("gpgconf not found - skipping GPG integration tests");
    }
    QProcess agentLaunch;
    QProcessEnvironment agentEnv = QProcessEnvironment::systemEnvironment();
    agentEnv.insert("GNUPGHOME", m_gnupgHome.path());
    agentLaunch.setProcessEnvironment(agentEnv);
    agentLaunch.start(
        gpgconfExe, {"--homedir", m_gnupgHome.path(), "--launch", "gpg-agent"});
    QVERIFY2(agentLaunch.waitForStarted(5000), "gpgconf failed to start");
    QVERIFY2(agentLaunch.waitForFinished(10000),
             "gpgconf --launch gpg-agent timed out");
    QVERIFY2(agentLaunch.exitStatus() == QProcess::NormalExit &&
                 agentLaunch.exitCode() == 0,
             qPrintable("gpgconf --launch gpg-agent failed (rc=" +
                        QString::number(agentLaunch.exitCode()) +
                        "): " + agentLaunch.readAllStandardError()));
  }

  m_keyFingerprint = generateTestKey(m_gnupgHome.path());
  QVERIFY2(!m_keyFingerprint.isEmpty(),
           "Failed to generate GPG key for integration tests");

  // A second, independent key used by multi-recipient / re-encryption tests.
  m_keyFingerprint2 = generateNamedTestKey(
      m_gnupgHome.path(), "QtPass Second Key", "qtpass-test2@localhost");
  QVERIFY2(!m_keyFingerprint2.isEmpty(),
           "Failed to generate second GPG key for integration tests");

  // Redirect GNUPGHOME process-wide so all child processes inherit the test
  // keyring. Also set it in QtPassSettings so Pass::init() propagates it
  // to the Executor environment via updateEnv().
  qputenv("GNUPGHOME", m_gnupgHome.path().toLocal8Bit());
  QtPassSettings::getInstance()->setValue(SettingsConstants::gpgHome,
                                          m_gnupgHome.path());
  {
    AppSettings s = QtPassSettings::load();
    s.gpgExecutable = m_gpgExe;
    QtPassSettings::save(s);
  }
  {
    AppSettings s = QtPassSettings::load();
    s.passSigningKey = QString();
    QtPassSettings::save(s);
  }
}

void tst_integration::cleanupTestCase() {
  // Kill any gpg-agent started in our temporary homedir so it doesn't linger.
  QProcess killer;
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert("GNUPGHOME", m_gnupgHome.path());
  killer.setProcessEnvironment(env);
  killer.start("gpgconf", {"--kill", "gpg-agent"});
  killer.waitForFinished(5000);
}

// ---------------------------------------------------------------------------
// ImitatePass tests
// ---------------------------------------------------------------------------

void tst_integration::imitatePass_generateGpgKeysEmptyExecutable() {
  // Regression test for #1598: with no gpg executable configured,
  // GenerateGPGKeys must surface an error rather than silently dropping the
  // command (which would leave the keygen dialog spinning forever with no
  // feedback). No gpg is run.
  ImitatePass pass;
  AppSettings s = QtPassSettings::load();
  s.gpgExecutable = QString(); // unconfigured
  pass.init(s);

  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  QSignalSpy successSpy(&pass, &Pass::finishedGenerateGPGKeys);
  QVERIFY(errorSpy.isValid());
  QVERIFY(successSpy.isValid());

  pass.GenerateGPGKeys(QStringLiteral("Key-Type: RSA\n%commit\n"));

  QTRY_COMPARE_WITH_TIMEOUT(errorSpy.count(), 1, 5000);
  QCOMPARE(successSpy.count(), 0);
  QVERIFY2(errorSpy.first().at(0).toInt() != 0,
           "an unconfigured gpg executable must report a non-zero exit code");
}

void tst_integration::imitatePass_insertAndShow() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  const QString entryName = QStringLiteral("test/password");
  const QString entryContent = QStringLiteral("hunter2\nuser: testuser\n");

  // ImitatePass::Insert does not create parent directories; the UI does.
  QVERIFY(QDir(storeDir.path()).mkpath("test"));

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  // The report names the entry it wrote (scan ANT-2026-1299KSWS).
  QString reported;
  connect(&pass, &Pass::finishedInsert, this,
          [&pass, &reported] { reported = pass.reportedInsert(); });
  pass.Insert(entryName, entryContent, false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  // Verify the .gpg file was created.
  const QString expectedFile = storeDir.path() + "/" + entryName + ".gpg";
  QVERIFY2(QFile::exists(expectedFile), "encrypted file should exist");
  QCOMPARE(reported, QDir::cleanPath(expectedFile));
  QVERIFY(pass.reportedInsert().isEmpty());

  // Now show it.
  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(entryName);
  QVERIFY2(waitForSignal(showSpy), "finishedShow not emitted");

  const QString decrypted = showSpy[0][0].toString();
  QVERIFY2(decrypted.contains("hunter2"),
           "decrypted output should contain password");
  QVERIFY2(decrypted.contains("testuser"),
           "decrypted output should contain user");
}

/**
 * @brief With real gpg: an address line encrypts only to a key with exactly
 *        that address. "test2@localhost" used to match the key of
 *        "qtpass-test2@localhost" as a substring and encrypt to it; now
 *        nothing is encrypted, while the full address still works (scan
 *        finding ANT-2026-989BJN2S).
 */
void tst_integration::imitatePass_addressLineMatchesOnlyThatAddress() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);
  const auto writeList = [&storeDir](const QByteArray &line) {
    QFile list(QDir(storeDir.path()).filePath(QStringLiteral(".gpg-id")));
    return list.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           list.write(line + '\n') > 0;
  };

  QVERIFY(writeList("test2@localhost"));
  QSignalSpy failed(&pass, &Pass::insertFailed);
  QSignalSpy done(&pass, &Pass::finishedInsert);
  pass.Insert(QStringLiteral("lookalike"), QStringLiteral("secret\n"), false);
  QVERIFY2(waitForSignal(failed), "a look-alike address must not encrypt");
  QCOMPARE(done.count(), 0);
  QVERIFY(!QFile::exists(
      QDir(storeDir.path()).filePath(QStringLiteral("lookalike.gpg"))));

  QVERIFY(writeList("qtpass-test2@localhost"));
  pass.Insert(QStringLiteral("exact"), QStringLiteral("secret\n"), false);
  QVERIFY2(waitForSignal(done), "the full address still encrypts");
  const QStringList ids = recipientKeyIds(
      m_gnupgHome.path(),
      QDir(storeDir.path()).filePath(QStringLiteral("exact.gpg")));
  QCOMPARE(ids, QStringList{
                    encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2)});
}

/**
 * @brief With real gpg: the Users dialog ticks no key for an address line
 *        that only a look-alike's user ID contains. "test2@localhost" used
 *        to reach the key of "qtpass-test2@localhost" through the probe and
 *        tick it, and OK wrote that key into the list (Henk on #2401, scan
 *        finding ANT-2026-989BJN2S).
 */
void tst_integration::imitatePass_usersDialogTicksNoLookAlike() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);
  {
    QFile list(QDir(storeDir.path()).filePath(QStringLiteral(".gpg-id")));
    QVERIFY(list.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QVERIFY(list.write("test2@localhost\n") > 0);
  }
  const AppSettings s = QtPassSettings::load();
  UsersDialog dialog(&pass, s, storeDir.path());
  auto *list = dialog.findChild<QListWidget *>(QStringLiteral("listWidget"));
  QVERIFY(list != nullptr);
  bool seen = false;
  for (int i = 0; i < list->count(); ++i) {
    QListWidgetItem *item = list->item(i);
    if (item->text().contains(QStringLiteral("qtpass-test2@localhost"))) {
      seen = true;
      QVERIFY2(item->checkState() == Qt::Unchecked,
               "a look-alike's key must not be ticked");
    }
  }
  QVERIFY2(seen, "the second test key is listed");
}

void tst_integration::imitatePass_insertAndGrep() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  QVERIFY(QDir(storeDir.path()).mkpath("work"));

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("work/github"),
              QStringLiteral("s3cr3t\ntoken: abc123\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  insertSpy.clear();
  insertErrorSpy.clear();
  pass.Insert(QStringLiteral("work/gitlab"),
              QStringLiteral("another\ntoken: xyz789\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  QSignalSpy grepSpy(&pass, &Pass::finishedGrep);
  pass.Grep(QStringLiteral("token"), false);
  QVERIFY2(waitForSignal(grepSpy, 20000), "finishedGrep not emitted");

  const auto results = grepSpy[0][0].value<GrepResults>();
  QVERIFY2(results.size() == 2, "grep should find both entries");
}

// Verifies the env-aware Executor failure path used by
// NativeGrep::matchFile(): when gpg returns non-zero on a corrupt /
// foreign .gpg file inside the store, NativeGrep::scanStore must drop that
// file's results and keep walking — not abort the whole scan or surface
// garbage.
//
// Plants two legitimate entries, then drops two non-gpg payloads with a
// .gpg extension into the store (one with the "token" substring and one
// without, both undecryptable). Grep for "token" must come back with
// exactly the two legitimate matches.
void tst_integration::imitatePass_grepSkipsUndecryptableFiles() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  QVERIFY2(QDir(storeDir.path()).mkpath("work"),
           ("failed to create work directory at " + storeDir.path()).toUtf8());

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("work/github"),
              QStringLiteral("s3cr3t\ntoken: abc123\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  insertSpy.clear();
  insertErrorSpy.clear();
  pass.Insert(QStringLiteral("work/gitlab"),
              QStringLiteral("another\ntoken: xyz789\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  // Plant two .gpg files that aren't valid gpg ciphertext at all. Their
  // file name contains "token" — but since gpg --decrypt will fail with
  // non-zero exit on the garbage payload, matchFile must throw away
  // the would-be plaintext (including the embedded "token" substring)
  // and NativeGrep::scanStore must continue past the failure.
  const QString corrupt1 = storeDir.path() + "/work/garbage-token.gpg";
  const QString corrupt2 = storeDir.path() + "/corrupt.gpg";
  QFile c1(corrupt1);
  QVERIFY2(c1.open(QIODevice::WriteOnly), "should create garbage-token.gpg");
  const char *payload1 = "not a real gpg payload but contains the token word\n";
  qint64 bytesWritten1 = c1.write(payload1);
  QVERIFY2(bytesWritten1 == static_cast<qint64>(strlen(payload1)),
           "failed to write test payload to c1");
  c1.close();
  QFile c2(corrupt2);
  QVERIFY2(c2.open(QIODevice::WriteOnly), "should create corrupt.gpg");
  QByteArray corruptData("\xFF\xFE\x00\x01 binary junk\n", 17);
  qint64 bytesWritten2 = c2.write(corruptData);
  QVERIFY2(bytesWritten2 == corruptData.size(),
           "failed to write test payload to c2");
  c2.close();

  QSignalSpy grepSpy(&pass, &Pass::finishedGrep);
  pass.Grep(QStringLiteral("token"), false);
  QVERIFY2(waitForSignal(grepSpy, 20000), "finishedGrep not emitted");

  const auto results = grepSpy[0][0].value<GrepResults>();
  // The two real entries must be present; neither of the corrupt files
  // may contribute a match even though one contains "token" in its raw
  // bytes — gpg failed to decrypt them, so matchFile returned empty.
  QVERIFY2(
      results.size() == 2,
      qPrintable(
          QStringLiteral("expected 2 matches, got %1").arg(results.size())));
  QStringList paths;
  for (const auto &pair : results)
    paths << pair.first;
  std::sort(paths.begin(), paths.end());
  QCOMPARE(paths, (QStringList{QStringLiteral("work/github"),
                               QStringLiteral("work/gitlab")}));
}

// A name starting with ':' is an entry in the store: Qt takes it for a
// resource path, and the save went to QtPass's working directory while the
// store kept the old entry (scan finding ANT-2026-70DZK0Q9).
void tst_integration::imitatePass_colonNameIsAnEntryInTheStore() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral(":top"), QStringLiteral("secret\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(errorSpy));
  QVERIFY(QFileInfo(storeDir.path() + "/:top.gpg").isFile());
  // Joined by hand: QDir::filePath() would hand ":top.gpg" back as a
  // resource path, and the check would look at nothing.
  QVERIFY(!QFileInfo::exists(QDir::currentPath() + "/:top.gpg"));
}

void tst_integration::imitatePass_insertMoveAndShow() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("original"), QStringLiteral("moveme\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  const QString src = storeDir.path() + "/original.gpg";
  const QString dst = storeDir.path() + "/moved.gpg";
  QVERIFY2(QFile::exists(src), "source .gpg must exist before move");

  // Without git, Move is synchronous — no signal emitted.
  pass.Move(src, dst, false);
  QVERIFY2(!QFile::exists(src), "source should be gone after move");
  QVERIFY2(QFile::exists(dst), "destination should exist after move");

  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(QStringLiteral("moved"));
  QVERIFY2(waitForSignal(showSpy), "finishedShow not emitted after move");
  QVERIFY2(showSpy[0][0].toString().contains("moveme"),
           "decrypted moved entry should contain original content");
}

void tst_integration::imitatePass_insertCopyAndShow() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("original"), QStringLiteral("copyme\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  const QString src = storeDir.path() + "/original.gpg";
  const QString dst = storeDir.path() + "/copy.gpg";

  // Without git, Copy is synchronous — no finishedCopy signal emitted.
  pass.Copy(src, dst, false);
  QVERIFY2(QFile::exists(src), "source should still exist after copy");
  QVERIFY2(QFile::exists(dst), "destination should exist after copy");

  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(QStringLiteral("copy"));
  QVERIFY2(waitForSignal(showSpy), "finishedShow not emitted after copy");
  QVERIFY2(showSpy[0][0].toString().contains("copyme"),
           "decrypted copy should contain original content");
}

void tst_integration::imitatePass_copyOntoFolderAndShow() {
  // Regression for #1682: a copy dropped on a folder failed every time. The
  // backend is handed the path the copy is to have, <folder>/<entry>.gpg,
  // never the folder alone, and the copy must land there.
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  QVERIFY(QDir(storeDir.path()).mkpath("folder"));

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("original"), QStringLiteral("copyme\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  const QString src = storeDir.path() + "/original.gpg";
  const QString folder = storeDir.path() + "/folder";
  const QString dst = folder + "/original.gpg";

  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  // Without git, Copy is synchronous — no finishedCopy signal emitted.
  pass.Copy(src, dst, false);
  QVERIFY2(criticalSpy.isEmpty(), "copy onto a folder must not fail");
  QVERIFY2(QFile::exists(src), "source should still exist after copy");
  QVERIFY2(QFile::exists(dst),
           "copy onto a folder should create <folder>/<entry>.gpg");
  QVERIFY2(!QFile::exists(dst + ".gpg"), "must not double the .gpg suffix");

  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(QStringLiteral("folder/original"));
  QVERIFY2(waitForSignal(showSpy), "finishedShow not emitted after copy");
  QVERIFY2(showSpy[0][0].toString().contains("copyme"),
           "decrypted copy should contain original content");

  // Copying onto the folder again without force must refuse: an entry of
  // that name is there now, and it must stay byte-for-byte as it was. The
  // first copy re-encrypts the folder on a worker thread; let that land
  // before taking the reference bytes.
  QVERIFY2(waitForSignal(endSpy, 60000), "endReencryptPath not emitted");
  const QByteArray before = readFileBytes(dst);
  pass.Copy(src, dst, false);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy[0][0].toString(), QStringLiteral("Copy failed"));
  QVERIFY2(criticalSpy[0][1].toString().contains("already exists"),
           qPrintable(criticalSpy[0][1].toString()));
  QCOMPARE(readFileBytes(dst), before);
}

void tst_integration::imitatePass_copyOntoExistingEntryClash() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("original"), QStringLiteral("copyme\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));
  insertSpy.clear();
  pass.Insert(QStringLiteral("taken"), QStringLiteral("keepme\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  const QString src = storeDir.path() + "/original.gpg";
  const QString dst = storeDir.path() + "/taken.gpg";
  const QByteArray srcBytes = readFileBytes(src);
  const QByteArray dstBytes = readFileBytes(dst);
  QVERIFY2(!srcBytes.isEmpty() && !dstBytes.isEmpty(),
           "both entries must exist before the clash");

  // Without force the clash must be reported, not silently ignored, and
  // neither file may change.
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  pass.Copy(src, dst, false);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy[0][0].toString(), QStringLiteral("Copy failed"));
  QCOMPARE(readFileBytes(src), srcBytes);
  QCOMPARE(readFileBytes(dst), dstBytes);

  // With force the existing entry is overwritten by the copy.
  pass.Copy(src, dst, true);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(readFileBytes(src), srcBytes);
  QVERIFY2(readFileBytes(dst) != dstBytes,
           "force copy should overwrite the target");

  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(QStringLiteral("taken"));
  QVERIFY2(waitForSignal(showSpy), "finishedShow not emitted after copy");
  QVERIFY2(showSpy[0][0].toString().contains("copyme"),
           "overwritten entry should now hold the copied content");

  // A forced copy onto a folder is refused: force is a yes to replacing an
  // entry, and the folder is not entered either.
  const QByteArray copied = readFileBytes(dst);
  pass.Copy(dst, storeDir.path(), true);
  QCOMPARE(criticalSpy.count(), 2);
  QCOMPARE(criticalSpy[1][0].toString(), QStringLiteral("Copy failed"));
  QVERIFY2(QFile::exists(dst),
           "source must survive a copy onto its own folder");
  QCOMPARE(readFileBytes(dst), copied);

  // An entry dropped on its own folder is handed over as its own path. With
  // force that must not replace the only copy with itself, and without it
  // the refusal is the same.
  for (const bool force : {true, false}) {
    criticalSpy.clear();
    pass.Copy(dst, dst, force);
    QCOMPARE(criticalSpy.count(), 1);
    QCOMPARE(criticalSpy[0][0].toString(), QStringLiteral("Copy failed"));
    QVERIFY2(criticalSpy[0][1].toString().contains("Could not copy"),
             qPrintable(criticalSpy[0][1].toString()));
    QVERIFY2(QFile::exists(dst), "source must survive a copy onto itself");
    QCOMPARE(readFileBytes(dst), copied);
  }
}

void tst_integration::imitatePass_copyIntoFolderReencryptsToFolderKey() {
  // A copy into a folder with its own .gpg-id must be re-encrypted for that
  // folder's recipients. Copy() decides whether to re-encrypt from a QFileInfo
  // it created before the file existed; QFileInfo caches, so a stale "not a
  // file" answer would silently leave the copy readable only by the source
  // folder's key.
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());

  auto writeGpgId = [](const QString &dir, const QString &fpr) -> bool {
    QDir().mkpath(dir);
    QFile f(QDir::cleanPath(dir + "/.gpg-id"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
      return false;
    const QByteArray payload = (fpr + "\n").toUtf8();
    return f.write(payload) == payload.size();
  };
  QVERIFY(writeGpgId(storeDir.path(), m_keyFingerprint));
  const QString subDir = QDir::cleanPath(storeDir.path() + "/team");
  QVERIFY(writeGpgId(subDir, m_keyFingerprint2));

  ImitatePass pass;
  {
    AppSettings s = QtPassSettings::load();
    pass.init(s);
    pass.updateEnv();
  }

  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(QStringLiteral("rootentry"), QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }

  const QString src = QDir::cleanPath(storeDir.path() + "/rootentry.gpg");
  const QString dst = QDir::cleanPath(subDir + "/rootentry.gpg");
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.Copy(src, dst, false);
    QVERIFY2(criticalSpy.isEmpty(), "copy into a folder must not fail");
    QVERIFY2(QFile::exists(dst), "copy must land as <folder>/<entry>.gpg");
    QVERIFY2(waitForSignal(endSpy, 60000),
             "copy into a folder must re-encrypt it (endReencryptPath)");
  }

  const QString sub1 = encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint);
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(!sub1.isEmpty() && !sub2.isEmpty());
  const QStringList ids = recipientKeyIds(m_gnupgHome.path(), dst);
  QVERIFY2(ids.contains(sub2) && !ids.contains(sub1),
           qPrintable(QStringLiteral("copied entry must target the folder's "
                                     "key only, got: %1")
                          .arg(ids.join(','))));
  // The source stays as it was.
  const QStringList srcIds = recipientKeyIds(m_gnupgHome.path(), src);
  QVERIFY2(srcIds.contains(sub1) && !srcIds.contains(sub2),
           qPrintable(QStringLiteral("source must still target key1 only, "
                                     "got: %1")
                          .arg(srcIds.join(','))));
}

// Re-encrypting a folder hands its entries to the folder's recipients. One
// encrypted to other keys than the folder had (a byte copy of an entry from a
// folder only key1 can read, pushed into team/, whose list is key1 and key2)
// is left alone and named, and re-encrypted only once the user agrees. An
// entry encrypted to the folder's previous list is re-encrypted to the new
// one without a question (scan finding ANT-2026-SEN4VBBB).
void tst_integration::imitatePass_reencryptLeavesAForeignEntryForTheUser() {
  const auto keyUser = [](const QString &keyId) {
    UserInfo u;
    u.key_id = keyId;
    u.enabled = true;
    return u;
  };
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  const auto writeGpgId = [](const QString &dir, const QStringList &fprs) {
    QDir().mkpath(dir);
    QFile f(QDir::cleanPath(dir + "/.gpg-id"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
      return false;
    const QByteArray payload = (fprs.join('\n') + "\n").toUtf8();
    return f.write(payload) == payload.size();
  };
  const QString root = storeDir.path();
  const QString team = root + "/team";
  const QString grow = root + "/grow";
  const QString drop = root + "/drop";
  const QString k2only = root + "/k2only";
  const QString shrink = root + "/shrink";
  QVERIFY(writeGpgId(root, {m_keyFingerprint}));
  QVERIFY(writeGpgId(team, {m_keyFingerprint, m_keyFingerprint2}));
  QVERIFY(writeGpgId(grow, {m_keyFingerprint}));
  // A list naming a key this keyring does not have, besides key1 and key2.
  QVERIFY(writeGpgId(
      drop, {m_keyFingerprint, m_keyFingerprint2,
             QStringLiteral("0123456789ABCDEF0123456789ABCDEF01234567")}));
  QVERIFY(writeGpgId(k2only, {m_keyFingerprint2}));
  QVERIFY(writeGpgId(shrink, {m_keyFingerprint, m_keyFingerprint2}));

  ImitatePass pass;
  {
    AppSettings s = QtPassSettings::load();
    pass.init(s);
    pass.updateEnv();
  }
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  for (const QString &name :
       {QStringLiteral("bank"), QStringLiteral("bank2"),
        QStringLiteral("team/own"), QStringLiteral("grow/old"),
        QStringLiteral("k2only/x")}) {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(name, QStringLiteral("secret\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  // Pushed by someone on these lists: bytes of entries only key1 reads.
  const QString planted = team + "/notes.gpg";
  const QString plantedInDrop = drop + "/notes.gpg";
  QVERIFY(QFile::copy(root + "/bank.gpg", planted));
  QVERIFY(QFile::copy(root + "/bank.gpg", plantedInDrop));
  // One only key2 reads, in a folder about to lose key2.
  const QString k2entry = shrink + "/x.gpg";
  QVERIFY(QFile::copy(k2only + "/x.gpg", k2entry));

  const QString sub1 = encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint);
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(!sub1.isEmpty() && !sub2.isEmpty());
  const auto readers = [&](const QString &file) {
    return recipientKeyIds(m_gnupgHome.path(), file);
  };
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  const auto runInit = [&](const QString &dir, const QList<UserInfo> &users) {
    unexpected.clear();
    endSpy.clear();
    pass.Init(dir, users);
    return waitForSignal(endSpy, 60000);
  };

  // Users > OK on team/ without a change: the planted entry is named and
  // left alone, the folder's own one is re-encrypted.
  QVERIFY(
      runInit(team, {keyUser(m_keyFingerprint), keyUser(m_keyFingerprint2)}));
  QCOMPARE(unexpected.count(), 1);
  QCOMPARE(unexpected.first().at(1).toStringList(), QStringList{planted});
  QVERIFY(!unexpected.first().at(2).toStringList().value(0).isEmpty());
  QVERIFY2(!readers(planted).contains(sub2),
           "the planted entry must not be re-encrypted without a question");
  QVERIFY(readers(team + "/own.gpg").contains(sub2));
  // The user agrees: now it is re-encrypted, and only it.
  unexpected.clear();
  endSpy.clear();
  pass.reencryptAlso(team, {planted}, QtPassSettings::load());
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  QCOMPARE(unexpected.count(), 0);
  const QStringList after = readers(planted);
  QVERIFY2(after.contains(sub1) && after.contains(sub2),
           qPrintable(after.join(',')));

  // Users > OK on grow/ adding key2: its entry was encrypted to the list it
  // had, so it follows the new one without a question.
  QVERIFY(
      runInit(grow, {keyUser(m_keyFingerprint), keyUser(m_keyFingerprint2)}));
  QCOMPARE(unexpected.count(), 0);
  QVERIFY(readers(grow + "/old.gpg").contains(sub2));

  // Users > OK on drop/ removing only the unknown key: the list it had
  // cannot be encrypted to, so nobody counts as added and key2 would still
  // gain the planted entry: asked.
  QVERIFY(
      runInit(drop, {keyUser(m_keyFingerprint), keyUser(m_keyFingerprint2)}));
  QCOMPARE(unexpected.count(), 1);
  QCOMPARE(unexpected.first().at(1).toStringList(), QStringList{plantedInDrop});
  // Its bytes change before the user answers: the yes was for the bytes
  // shown, so it is named again, not taken.
  QVERIFY(QFile::remove(plantedInDrop));
  QVERIFY(QFile::copy(root + "/bank2.gpg", plantedInDrop));
  unexpected.clear();
  endSpy.clear();
  pass.reencryptAlso(drop, {plantedInDrop}, QtPassSettings::load());
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  QCOMPARE(unexpected.count(), 1);
  QVERIFY(!readers(plantedInDrop).contains(sub2));

  // Users > OK on shrink/ removing key2: an entry only key2 reads would
  // gain key1, so it is left, and key2 still reads it: the automatic push
  // waits, and the question says so.
  QVERIFY(!pass.autoPushHeld());
  QVERIFY(runInit(shrink, {keyUser(m_keyFingerprint)}));
  QCOMPARE(unexpected.count(), 1);
  QCOMPARE(unexpected.first().at(1).toStringList(), QStringList{k2entry});
  QVERIFY2(unexpected.first().at(2).toStringList().value(0).contains(
               QStringLiteral("removed")),
           qPrintable(unexpected.first().at(2).toStringList().join('|')));
  QVERIFY2(pass.autoPushHeld(), "a removed recipient still reads an entry");
  // A later "Re-encrypt all" there, with no list change to go by, still
  // knows key2 reads it: the push keeps waiting.
  unexpected.clear();
  endSpy.clear();
  pass.reencryptPath(shrink);
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  QCOMPARE(unexpected.count(), 1);
  QVERIFY2(pass.autoPushHeld(), "the removed recipient still reads it");
  // The user agrees: it is re-encrypted for key1 only. That run took only
  // the entry, so it releases nothing of the folder; a full run does.
  endSpy.clear();
  pass.reencryptAlso(shrink, {k2entry}, QtPassSettings::load());
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  QVERIFY(!readers(k2entry).contains(sub2));
  QVERIFY(pass.autoPushHeld());
  endSpy.clear();
  pass.reencryptPath(shrink);
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  QVERIFY2(!pass.autoPushHeld(), "nothing is left for the removed recipient");
}

void tst_integration::imitatePass_moveIntoFolderReencryptsToFolderKey() {
  // A move into a folder with another .gpg-id re-encrypts what moved for
  // that folder's recipients, as `pass mv` does: the source folder's
  // recipients must not keep reading it. A rename, or a folder that takes
  // its own list along, needs no re-encryption.
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());

  auto writeGpgId = [](const QString &dir, const QString &fpr) -> bool {
    QDir().mkpath(dir);
    QFile f(QDir::cleanPath(dir + "/.gpg-id"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
      return false;
    const QByteArray payload = (fpr + "\n").toUtf8();
    return f.write(payload) == payload.size();
  };
  const QDir store(storeDir.path());
  QVERIFY(writeGpgId(storeDir.path(), m_keyFingerprint));
  const QString team = QDir::cleanPath(store.filePath("team"));
  QVERIFY(writeGpgId(team, m_keyFingerprint2));
  QVERIFY(writeGpgId(store.filePath("own"), m_keyFingerprint));
  QVERIFY(store.mkpath("plain"));

  ImitatePass pass;
  {
    AppSettings s = QtPassSettings::load();
    pass.init(s);
    pass.updateEnv();
  }

  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  for (const QString &name :
       {QStringLiteral("rootentry"), QStringLiteral("other"),
        QStringLiteral("own/kept"), QStringLiteral("plain/carried")}) {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(name, QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }

  const QString sub1 = encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint);
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(!sub1.isEmpty() && !sub2.isEmpty());
  const auto targetsOnly = [&](const QString &file, const QString &key,
                               const QString &other) {
    const QStringList ids = recipientKeyIds(m_gnupgHome.path(), file);
    return ids.contains(key) && !ids.contains(other);
  };

  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy startSpy(&pass, &ImitatePass::startReencryptPath);
  // A neighbour still encrypted to the root's key: the move re-encrypts
  // what moved, not the folder it lands in.
  const QString neighbour = team + "/neighbour.gpg";
  QVERIFY(QFile::copy(store.filePath("other.gpg"), neighbour));
  // An entry dropped onto a folder with another list.
  const QString moved = QDir::cleanPath(team + "/rootentry.gpg");
  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.Move(store.filePath("rootentry.gpg"), moved, false);
    QVERIFY2(criticalSpy.isEmpty(), "the move must not fail");
    QVERIFY(QFile::exists(moved));
    QVERIFY2(waitForSignal(endSpy, 60000),
             "a move into a folder with another list must re-encrypt it");
  }
  QVERIFY2(targetsOnly(moved, sub2, sub1),
           qPrintable(recipientKeyIds(m_gnupgHome.path(), moved).join(',')));
  QVERIFY2(targetsOnly(neighbour, sub1, sub2), "the neighbour was left alone");

  // A rename in the same folder keeps the list: nothing to re-encrypt.
  startSpy.clear();
  pass.Move(moved, team + "/renamed", false);
  QVERIFY(QFile::exists(team + "/renamed.gpg"));
  QCOMPARE(startSpy.size(), 0);

  // A folder with its own list takes it along.
  pass.Move(store.filePath("own"), team + "/own", false);
  QVERIFY(QFile::exists(team + "/own/kept.gpg"));
  QCOMPARE(startSpy.size(), 0);
  QVERIFY(targetsOnly(team + "/own/kept.gpg", sub1, sub2));

  // A folder without one does not.
  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.Move(store.filePath("plain"), team + "/plain", false);
    QVERIFY(QFile::exists(team + "/plain/carried.gpg"));
    QVERIFY2(waitForSignal(endSpy, 60000),
             "a folder moved under another list must be re-encrypted");
  }
  QVERIFY(targetsOnly(team + "/plain/carried.gpg", sub2, sub1));
  QVERIFY2(criticalSpy.isEmpty(),
           qPrintable(criticalSpy.isEmpty()
                          ? QString()
                          : criticalSpy.first().at(1).toString()));
}

void tst_integration::imitatePass_noMessageBoxInsideATransaction() {
  // A message box spins an event loop; whatever the user does meanwhile can
  // queue a process. Opened inside a move's, copy's or removal's
  // transaction, that process was booked as a step of it: an entry opened
  // then came back as the output of `pass mv`, which is not secret, and
  // never reached finishedShow. Here the box is a slot that opens the entry.
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);
  const QDir store(storeDir.path());
  QVERIFY(store.mkpath("locked"));

  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  for (const QString &name : {QStringLiteral("mail"), QStringLiteral("bank"),
                              QStringLiteral("locked/entry")}) {
    QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
    pass.Insert(name, name + QStringLiteral("-secret\n"), false);
    QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));
  }
  QVERIFY(QFile::link(store.filePath("bank.gpg"), store.filePath("work.gpg")));

  bool open = false;
  QStringList titles;
  connect(&pass, &Pass::critical, this, [&](const QString &title) {
    titles << title;
    if (open) {
      open = false;
      pass.Show(QStringLiteral("bank"));
    }
  });
  const auto showsWhileTheBoxIsOpen = [&](const std::function<void()> &op) {
    QSignalSpy showSpy(&pass, &Pass::finishedShow);
    titles.clear();
    open = true;
    op();
    return !open && waitForSignal(showSpy) &&
           showSpy.first().at(0).toString().contains("bank-secret");
  };

  // A rename onto a name whose .gpg is a link.
  QVERIFY2(showsWhileTheBoxIsOpen([&] {
             pass.Move(store.filePath("mail.gpg"), store.filePath("work"),
                       false);
           }),
           qPrintable(titles.join(',')));
  QVERIFY(QFile::exists(store.filePath("mail.gpg")));
  // A copy onto it.
  QVERIFY2(showsWhileTheBoxIsOpen([&] {
             pass.Copy(store.filePath("mail.gpg"), store.filePath("work"),
                       false);
           }),
           qPrintable(titles.join(',')));

  // A removal that fails.
  const QString locked = store.filePath("locked");
  QVERIFY(QFile::setPermissions(locked, QFile::ReadOwner | QFile::ExeOwner));
  QFile probe(locked + "/probe");
  if (probe.open(QIODevice::WriteOnly)) {
    probe.close();
    probe.remove();
    QFile::setPermissions(locked, QFile::ReadOwner | QFile::WriteOwner |
                                      QFile::ExeOwner);
    QSKIP("a read-only folder does not stop this user (root?)");
  }
  const bool shown = showsWhileTheBoxIsOpen(
      [&] { pass.Remove(QStringLiteral("locked/entry"), false); });
  QFile::setPermissions(locked,
                        QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
  QVERIFY2(shown, qPrintable(titles.join(',')));
  QVERIFY(QFile::exists(locked + "/entry.gpg"));
}

void tst_integration::imitatePass_insertAndRemove() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("deleteme"), QStringLiteral("gone\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  const QString gpgFile = storeDir.path() + "/deleteme.gpg";
  QVERIFY2(QFile::exists(gpgFile), "file must exist before remove");

  // Without git, ImitatePass::Remove removes the file synchronously; no signal.
  pass.Remove(QStringLiteral("deleteme"), false);
  QVERIFY2(!QFile::exists(gpgFile), "file should be gone after remove");
}

void tst_integration::imitatePass_nestedDirectoryInsertAndShow() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  QVERIFY(QDir(storeDir.path()).mkpath("level1/level2/level3"));

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("level1/level2/level3/deep"),
              QStringLiteral("deepvalue\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  const QString gpgFile = storeDir.path() + "/level1/level2/level3/deep.gpg";
  QVERIFY2(QFile::exists(gpgFile), "nested .gpg file should be created");

  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(QStringLiteral("level1/level2/level3/deep"));
  QVERIFY2(waitForSignal(showSpy), "finishedShow not emitted for nested entry");
  QVERIFY2(showSpy[0][0].toString().contains("deepvalue"),
           "decrypted nested entry should contain the content");
}

namespace {
// RAII guard to ensure useGit is restored on any exit path
struct RestoreUseGit {
  bool orig;
  QString origGit;
  RestoreUseGit()
      : orig(QtPassSettings::isUseGit()),
        origGit(QtPassSettings::load().gitExecutable) {}
  ~RestoreUseGit() {
    AppSettings s = QtPassSettings::load();
    s.useGit = orig;
    s.gitExecutable = origGit;
    QtPassSettings::save(s);
  }
};

// RAII guard for the signing key setting; the rest of the suite expects the
// store to be unsigned (verifyGpgIdFile is fail-open without a signing key).
struct RestorePassSigningKey {
  QString orig;
  RestorePassSigningKey() : orig(QtPassSettings::load().passSigningKey) {}
  ~RestorePassSigningKey() {
    AppSettings s = QtPassSettings::load();
    s.passSigningKey = orig;
    QtPassSettings::save(s);
  }
};

// A UserInfo representing key @p keyId enabled for use; used to drive
// Pass::Init (what UsersDialog::accept() calls).
static UserInfo enabledUser(const QString &keyId) {
  UserInfo u;
  u.enabled = true;
  u.have_secret = true;
  u.key_id = keyId;
  return u;
}
} // namespace

void tst_integration::imitatePass_editExistingEntry() {
  RestoreUseGit restoreUseGit;
  {
    AppSettings s = QtPassSettings::load();
    s.useGit = false; // Ensure git is off for this test
    QtPassSettings::save(s);
  }

  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  // Insert initial entry
  const QString entryName = QStringLiteral("editme");
  const QString originalContent = QStringLiteral("original\n");
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(entryName, originalContent, false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  // Verify file exists
  const QString gpgFile =
      QDir::cleanPath(storeDir.path() + "/" + entryName + ".gpg");
  QVERIFY2(QFile::exists(gpgFile), "encrypted file should exist");

  // Edit (overwrite) the entry
  const QString newContent = QStringLiteral("updated\npassword: newpass\n");
  QSignalSpy editSpy(&pass, &Pass::finishedInsert);
  pass.Insert(entryName, newContent, true);
  QVERIFY2(waitForSignal(editSpy), gpgInsertErrorMsg(insertErrorSpy));

  // Show the edited entry and verify content changed
  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(entryName);
  QVERIFY2(waitForSignal(showSpy), "finishedShow not emitted");

  const QString decrypted = showSpy[0][0].toString();
  QVERIFY2(decrypted.contains("updated"),
           "decrypted should contain new content");
  QVERIFY2(decrypted.contains("newpass"),
           "decrypted should contain new password");
  QVERIFY2(!decrypted.contains("original"),
           "decrypted should NOT contain original content");
}

void tst_integration::imitatePass_gitInitAndCommit() {
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (gitExe.isEmpty())
    QSKIP("git not installed – skipping Git integration test");

  RestoreUseGit restoreUseGit;

  {
    AppSettings s = QtPassSettings::load();
    s.gitExecutable = gitExe;
    s.useGit = true;
    QtPassSettings::save(s);
  }

  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  QVERIFY2(initGitRepo(storeDir.path(), gitExe),
           "git repo setup (init + identity/signing config) should succeed");

  const QString entryName = QStringLiteral("gitentry");
  const QString entryContent = QStringLiteral("secret\nurl: example.com\n");

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(entryName, entryContent, false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  QProcess gitLog;
  gitLog.setWorkingDirectory(storeDir.path());
  gitLog.start(gitExe, {"log", "--format=%s", "-1"});
  QVERIFY2(gitLog.waitForFinished(), "git log should complete");
  QVERIFY2(gitLog.exitCode() == 0, "git log should succeed");

  const QString commitMsg = QString::fromUtf8(gitLog.readAll()).trimmed();
  QVERIFY2(commitMsg.contains("gitentry"),
           qPrintable(QString("commit message should mention gitentry: %1")
                          .arg(commitMsg)));
}

/**
 * @brief A folder moved to where another list applies is re-encrypted for that
 *        list. Whom the move adds gains every entry, as a move means; but a
 *        byte copy of an entry neither folder's other recipient could read,
 *        planted in a hidden folder below it, is held and named, as the pass
 *        backend does.
 */
void tst_integration::imitatePass_movedFolderHoldsAPlantedEntry() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  const QDir store(storeDir.path());
  const auto writeGpgId = [&store](const QString &dir,
                                   const QStringList &fprs) {
    if (!store.mkpath(dir)) {
      return false;
    }
    QFile f(store.filePath(dir + "/.gpg-id"));
    const QByteArray payload = (fprs.join('\n') + "\n").toUtf8();
    return f.open(QIODevice::WriteOnly) && f.write(payload) == payload.size();
  };
  QVERIFY(writeGpgId(QStringLiteral("."), {m_keyFingerprint}));
  QVERIFY(writeGpgId(QStringLiteral("team_a"),
                     {m_keyFingerprint, m_keyFingerprint2}));
  QVERIFY(writeGpgId(QStringLiteral("team_b"),
                     {m_keyFingerprint2, m_keyFingerprint}));
  QVERIFY(writeGpgId(QStringLiteral("mine"), {m_keyFingerprint}));
  QVERIFY(store.mkpath(QStringLiteral("team_a/sub/.hidden")));
  QVERIFY(store.mkpath(QStringLiteral("mine/sub")));

  ImitatePass pass;
  {
    AppSettings s = QtPassSettings::load();
    pass.init(s);
    pass.updateEnv();
  }
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  for (const QString &name :
       {QStringLiteral("secret"), QStringLiteral("team_a/sub/own"),
        QStringLiteral("mine/sub/own")}) {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(name, QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  QVERIFY(QFile::copy(store.filePath("secret.gpg"),
                      store.filePath("team_a/sub/.hidden/secret.gpg")));
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(!sub2.isEmpty());
  const auto key2Reads = [&](const QString &name) {
    return recipientKeyIds(m_gnupgHome.path(), store.filePath(name))
        .contains(sub2);
  };

  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.Move(store.filePath("team_a/sub"), store.filePath("team_b/sub"), false);
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  const QString planted = QStringLiteral("team_b/sub/.hidden/secret.gpg");
  QVERIFY(QFile::exists(store.filePath(planted)));
  QVERIFY2(!key2Reads(planted), "handed to key2 without a question");
  QCOMPARE(unexpected.count(), 1);
  QCOMPARE(unexpected.first().at(1).toStringList(),
           QStringList{store.filePath(planted)});
  QVERIFY(key2Reads(QStringLiteral("team_b/sub/own.gpg")));

  // From a folder key2 is not on: the move adds key2, without a question.
  unexpected.clear();
  endSpy.clear();
  pass.Move(store.filePath("mine/sub"), store.filePath("team_b/sub2"), false);
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  QCOMPARE(unexpected.count(), 0);
  QVERIFY(key2Reads(QStringLiteral("team_b/sub2/own.gpg")));
}

/**
 * @brief The run after a move or copy pulls first. Git follows the local
 *        rename, so what someone pushed to the entry's old path lands in the
 *        moved one: no longer the bytes the user moved, so it is held.
 */
void tst_integration::imitatePass_movedEntryChangedByThePullIsHeld() {
  pulledSubstitution(true);
}

/**
 * @brief The same for a copy, whose own commit adds the path. Whatever Git
 *        makes of two versions of it, key2 is not handed the pushed one.
 */
void tst_integration::imitatePass_copiedEntryChangedByThePullIsNotHandedOver() {
  pulledSubstitution(false);
}

/**
 * @brief With Git, a move to a name a folder already has put the entry
 *        inside that folder (git mv does, and reports success), and the
 *        whole folder then passed for what the user moved: a byte copy of
 *        an entry someone planted there was re-encrypted for the
 *        destination's recipients, unasked. The move is refused. And when
 *        the folder appears only after Move() looked, before its git mv
 *        runs, what is at the name is not taken for what moved: no run,
 *        nothing recorded as saved here, and the automatic push waits.
 */
void tst_integration::imitatePass_moveOntoANameAFolderHasHandsNothingOver() {
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (gitExe.isEmpty())
    QSKIP("git not installed");
  // A git that, once told to, makes a folder at the name a `git mv` is
  // about to give an entry, with a copy of another entry in it: what a
  // process beside QtPass can do between Move()'s look and the git mv.
  QTemporaryDir tools;
  QVERIFY(tools.isValid());
  // For a path between single quotes in the script below.
  const auto quoted = [](const QString &path) {
    return QString(path)
        .replace(QLatin1Char('\''), QStringLiteral("'\\''"))
        .toUtf8();
  };
  const QString plantNow = tools.filePath("plant-now");
  // And one that, once told to, first deletes an entry: a delete the user
  // asked for that was still waiting when the move was asked for.
  const QString dropNow = tools.filePath("drop-now");
  // The name the planted copy gets, when not copy.gpg.
  const QString plantAs = tools.filePath("plant-as");
  const QString wrapper = tools.filePath("git");
  {
    QFile f(wrapper);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("#!/bin/sh\nfor a; do last=$a; done\n"
            "if [ \"$1\" = mv ] && [ -f '" +
            quoted(plantNow) +
            "' ]; then\n"
            "  as=copy.gpg\n"
            "  [ -f '" +
            quoted(plantAs) + "' ] && as=$(cat '" + quoted(plantAs) +
            "')\n"
            "  mkdir -p \"$last\" && cp \"$(cat '" +
            quoted(plantNow) +
            "')\" \"$last/$as\"\n"
            "fi\n"
            "if [ \"$1\" = mv ] && [ -f '" +
            quoted(dropNow) +
            "' ]; then\n"
            "  while read -r gone; do\n"
            "    '" +
            quoted(gitExe) +
            "' rm -qf -- \"$gone\" || exit 1\n"
            "  done < '" +
            quoted(dropNow) +
            "'\n"
            "fi\nexec '" +
            quoted(gitExe) + "' \"$@\"\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  RestoreUseGit restoreUseGit;
  {
    AppSettings s = QtPassSettings::load();
    s.gitExecutable = wrapper;
    s.useGit = true;
    QtPassSettings::save(s);
  }
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);
  QVERIFY(initGitRepo(storeDir.path(), gitExe));
  const QDir store(storeDir.path());
  // team/ is for the second key only; the root for the first.
  QVERIFY(store.mkpath("team"));
  QFile list(store.filePath("team/.gpg-id"));
  QVERIFY(list.open(QIODevice::WriteOnly));
  list.write((m_keyFingerprint2 + "\n").toUtf8());
  list.close();
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  for (const QString &name : {QStringLiteral("wifi"), QStringLiteral("vpn"),
                              QStringLiteral("secret")}) {
    QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
    pass.Insert(name, QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));
  }
  const QString sub1 = encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint);
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(!sub1.isEmpty() && !sub2.isEmpty());
  const auto keyOf = [&](const QString &name) {
    return recipientKeyIds(m_gnupgHome.path(), store.filePath(name));
  };
  // What someone on team/ pushes: a folder named like the file the moved
  // entry gets, holding a byte copy of an entry they cannot read.
  const auto plant = [&](const QString &folder) {
    return store.mkpath(folder) &&
           QFile::copy(store.filePath("secret.gpg"),
                       store.filePath(folder + "/copy.gpg"));
  };
  QVERIFY(plant("team/wifi.gpg"));
  QVERIFY(runGit(storeDir.path(), gitExe, {"add", "-A"}));
  QVERIFY(runGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "planted"}));
  QString before;
  QVERIFY(runGit(storeDir.path(), gitExe, {"rev-parse", "HEAD"}, &before));

  QSignalSpy critical(&pass, &Pass::critical);
  QSignalSpy started(&pass, &ImitatePass::startReencryptPath);
  QSignalSpy movedSpy(&pass, &Pass::finishedMove);
  pass.Move(store.filePath("wifi.gpg"), store.filePath("team/wifi.gpg"), false);
  QCOMPARE(critical.size(), 1);
  QCOMPARE(critical.first().at(0).toString(), QStringLiteral("Move failed"));
  QVERIFY2(critical.first().at(1).toString().contains("already exists"),
           qPrintable(critical.first().at(1).toString()));
  QTest::qWait(500);
  QCOMPARE(started.size(), 0);
  QVERIFY2(QFile::exists(store.filePath("wifi.gpg")), "nothing moved");
  QStringList ids = keyOf("team/wifi.gpg/copy.gpg");
  QVERIFY2(ids.contains(sub1) && !ids.contains(sub2),
           qPrintable(ids.join(',')));
  QVERIFY2(!EntryRecord::known(store.filePath("team/wifi.gpg/copy.gpg")),
           "the planted copy is not an entry saved here");
  QString after;
  QVERIFY(runGit(storeDir.path(), gitExe, {"rev-parse", "HEAD"}, &after));
  QCOMPARE(after, before);

  // The folder appears after Move() looked, before its git mv runs.
  critical.clear();
  QVERIFY(!pass.autoPushHeld());
  {
    QFile f(plantNow);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(store.filePath("secret.gpg").toUtf8());
  }
  pass.Move(store.filePath("vpn.gpg"), store.filePath("team/vpn.gpg"), false);
  QVERIFY2(critical.isEmpty(), "the name was free when Move() looked");
  QVERIFY(waitForSignal(movedSpy, 30000));
  QTRY_COMPARE_WITH_TIMEOUT(critical.size(), 1, 10000);
  QVERIFY2(critical.first().at(1).toString().contains("took the name"),
           qPrintable(critical.first().at(1).toString()));
  QTest::qWait(500);
  QCOMPARE(started.size(), 0);
  QVERIFY2(QFile::exists(store.filePath("team/vpn.gpg/vpn.gpg")),
           "git mv put the entry inside the folder of its name");
  ids = keyOf("team/vpn.gpg/copy.gpg");
  QVERIFY2(ids.contains(sub1) && !ids.contains(sub2),
           qPrintable(ids.join(',')));
  ids = keyOf("team/vpn.gpg/vpn.gpg");
  QVERIFY2(ids.contains(sub1) && !ids.contains(sub2),
           qPrintable(ids.join(',')));
  QVERIFY2(!EntryRecord::known(store.filePath("team/vpn.gpg/copy.gpg")),
           "the planted copy is not an entry saved here");
  QVERIFY2(!QFile::exists(store.filePath("vpn.gpg")) &&
               !EntryRecord::known(store.filePath("vpn.gpg")),
           "nothing is left of it under its old name");
  QVERIFY2(pass.autoPushHeld(), "the automatic push waits");

  // The same for a folder: git mv puts it inside the folder that took its
  // name, and a folder is there as expected. It does not hold what the
  // moved one held, so it is not taken for it either.
  QVERIFY(QFile::remove(plantNow));
  QVERIFY(store.mkpath("mine"));
  {
    QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
    pass.Insert(QStringLiteral("mine/own"), QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));
  }
  {
    QFile f(plantNow);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(store.filePath("secret.gpg").toUtf8());
  }
  critical.clear();
  started.clear();
  movedSpy.clear();
  pass.Move(store.filePath("mine"), store.filePath("team/mine"), false);
  QVERIFY2(critical.isEmpty(), "the name was free when Move() looked");
  QVERIFY(waitForSignal(movedSpy, 30000));
  QTRY_COMPARE_WITH_TIMEOUT(critical.size(), 1, 10000);
  QVERIFY2(critical.first().at(1).toString().contains("took the name"),
           qPrintable(critical.first().at(1).toString()));
  QTest::qWait(500);
  QCOMPARE(started.size(), 0);
  QVERIFY(QFile::exists(store.filePath("team/mine/mine/own.gpg")));
  ids = keyOf("team/mine/copy.gpg");
  QVERIFY2(ids.contains(sub1) && !ids.contains(sub2),
           qPrintable(ids.join(',')));
  QVERIFY2(!EntryRecord::known(store.filePath("team/mine/copy.gpg")),
           "the planted copy is not an entry saved here");

  // A folder that lost an entry on the way is the folder still: a delete
  // asked for before the move ran first. What is left is what moved, and
  // is re-encrypted for where it went.
  QVERIFY(QFile::remove(plantNow));
  QVERIFY(store.mkpath("ours"));
  for (const QString &name :
       {QStringLiteral("ours/old"), QStringLiteral("ours/keep")}) {
    QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
    pass.Insert(name, QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));
  }
  {
    QFile f(dropNow);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(QByteArrayLiteral("ours/old.gpg\n"));
  }
  critical.clear();
  started.clear();
  movedSpy.clear();
  QSignalSpy finished(&pass, &ImitatePass::endReencryptPath);
  pass.Move(store.filePath("ours"), store.filePath("team/ours"), false);
  QVERIFY(waitForSignal(movedSpy, 30000));
  QVERIFY2(finished.count() == 1 || finished.wait(60000),
           "what is left of the folder must be re-encrypted");
  QVERIFY2(critical.isEmpty(),
           qPrintable(critical.value(0).value(1).toString()));
  QCOMPARE(started.size(), 1);
  QVERIFY(!QFile::exists(store.filePath("team/ours/old.gpg")));
  ids = keyOf("team/ours/keep.gpg");
  QVERIFY2(ids.contains(sub2) && !ids.contains(sub1),
           qPrintable(ids.join(',')));
  QVERIFY(EntryRecord::known(store.filePath("team/ours/keep.gpg")));

  // Names alone do not tell the folder: one with a subfolder of its own
  // name that lands inside a late folder has its entries one level deeper,
  // under names that were in it before. With the deeper ones deleted on the
  // way, every name at the destination is one the folder had, the planted
  // entry's too. Its bytes are not.
  QVERIFY(QFile::remove(dropNow));
  QVERIFY(store.mkpath("twice/twice"));
  for (const QString &name :
       {QStringLiteral("twice/a"), QStringLiteral("twice/old"),
        QStringLiteral("twice/twice/a")}) {
    QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
    pass.Insert(name, QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));
  }
  {
    QFile f(dropNow);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(QByteArrayLiteral("twice/twice/a.gpg\ntwice/old.gpg\n"));
  }
  {
    QFile f(plantNow);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(store.filePath("secret.gpg").toUtf8());
  }
  {
    QFile f(plantAs);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(QByteArrayLiteral("a.gpg"));
  }
  critical.clear();
  started.clear();
  movedSpy.clear();
  pass.Move(store.filePath("twice"), store.filePath("team/twice"), false);
  QVERIFY2(critical.isEmpty(), "the name was free when Move() looked");
  QVERIFY(waitForSignal(movedSpy, 30000));
  QTRY_COMPARE_WITH_TIMEOUT(critical.size(), 1, 10000);
  QVERIFY2(critical.first().at(1).toString().contains("took the name"),
           qPrintable(critical.first().at(1).toString()));
  QTest::qWait(500);
  QCOMPARE(started.size(), 0);
  // Where git put them: every name is one the folder had.
  QVERIFY(QFile::exists(store.filePath("team/twice/twice/a.gpg")));
  QVERIFY(!QFile::exists(store.filePath("team/twice/twice/twice/a.gpg")));
  QVERIFY(!QFile::exists(store.filePath("team/twice/twice/old.gpg")));
  ids = keyOf("team/twice/a.gpg");
  QVERIFY2(ids.contains(sub1) && !ids.contains(sub2),
           qPrintable(ids.join(',')));
  QVERIFY2(!EntryRecord::known(store.filePath("team/twice/a.gpg")),
           "the planted copy is not an entry saved here");
}

/**
 * @brief A folder only key1 reads moves to where key2 is added: key2 gains
 *        what moved. What the run's own pull changes in it was not moved by
 *        the user, and is held.
 */
void tst_integration::imitatePass_entryPulledIntoAMovedFolderIsHeld() {
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (gitExe.isEmpty())
    QSKIP("git not installed");
  RestoreUseGit restoreUseGit;
  QTemporaryDir storeDir;
  QTemporaryDir other;
  QVERIFY(storeDir.isValid() && other.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  const QDir store(storeDir.path());
  const auto writeGpgId = [&store](const QString &dir,
                                   const QStringList &fprs) {
    if (!store.mkpath(dir)) {
      return false;
    }
    QFile f(store.filePath(dir + "/.gpg-id"));
    const QByteArray payload = (fprs.join('\n') + "\n").toUtf8();
    return f.open(QIODevice::WriteOnly) && f.write(payload) == payload.size();
  };
  QVERIFY(writeGpgId(QStringLiteral("."), {m_keyFingerprint}));
  QVERIFY(writeGpgId(QStringLiteral("team"),
                     {m_keyFingerprint, m_keyFingerprint2}));
  QVERIFY(store.mkpath(QStringLiteral("mine")));

  ImitatePass pass;
  AppSettings s = QtPassSettings::load();
  s.useGit = false;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  for (const QString &name :
       {QStringLiteral("secret"), QStringLiteral("mine/a"),
        QStringLiteral("mine/b")}) {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(name, QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  QVERIFY(initGitRepo(storeDir.path(), gitExe));
  QVERIFY(runGit(storeDir.path(), gitExe, {"add", "-A"}));
  QVERIFY(runGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "store"}));
  QString clone;
  QVERIFY(cloneBesideRemote(storeDir.path(), other.path(), gitExe, &clone));
  QVERIFY(QFile::remove(clone + "/mine/b.gpg"));
  QVERIFY(QFile::copy(clone + "/secret.gpg", clone + "/mine/b.gpg"));
  QVERIFY(runGit(clone, gitExe, {"commit", "-q", "-a", "-m", "swap"}));
  QVERIFY(runGit(clone, gitExe, {"push", "-q"}));

  s.gitExecutable = gitExe;
  s.useGit = true;
  s.autoPull = true;
  s.autoPush = false;
  pass.init(s);
  pass.updateEnv();
  const QByteArray secret = readFileBytes(store.filePath("secret.gpg"));
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.Move(store.filePath("mine"), store.filePath("team/mine"), false);
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  const QString swapped = store.filePath("team/mine/b.gpg");
  QVERIFY2(readFileBytes(swapped) == secret,
           "the pushed entry was re-encrypted without a question");
  QCOMPARE(unexpected.count(), 1);
  QCOMPARE(unexpected.first().at(1).toStringList(), QStringList{swapped});
  QVERIFY(
      recipientKeyIds(m_gnupgHome.path(), store.filePath("team/mine/a.gpg"))
          .contains(encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2)));
}

void tst_integration::pulledSubstitution(bool move) {
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (gitExe.isEmpty())
    QSKIP("git not installed");
  RestoreUseGit restoreUseGit;
  QTemporaryDir storeDir;
  QTemporaryDir other;
  QVERIFY(storeDir.isValid() && other.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  const QDir store(storeDir.path());
  const auto writeGpgId = [&store](const QString &dir,
                                   const QStringList &fprs) {
    if (!store.mkpath(dir)) {
      return false;
    }
    QFile f(store.filePath(dir + "/.gpg-id"));
    const QByteArray payload = (fprs.join('\n') + "\n").toUtf8();
    return f.open(QIODevice::WriteOnly) && f.write(payload) == payload.size();
  };
  QVERIFY(writeGpgId(QStringLiteral("."), {m_keyFingerprint}));
  QVERIFY(writeGpgId(QStringLiteral("team_a"),
                     {m_keyFingerprint, m_keyFingerprint2}));
  QVERIFY(writeGpgId(QStringLiteral("team_b"),
                     {m_keyFingerprint2, m_keyFingerprint}));

  ImitatePass pass;
  AppSettings s = QtPassSettings::load();
  s.useGit = false;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  for (const QString &name :
       {QStringLiteral("secret"), QStringLiteral("team_a/x")}) {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(name, QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  // The store, its remote, and the co-writer's clone, who puts the entry only
  // key1 reads where the user's was, or is about to be.
  QVERIFY(initGitRepo(storeDir.path(), gitExe));
  QVERIFY(runGit(storeDir.path(), gitExe, {"add", "-A"}));
  QVERIFY(runGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "store"}));
  QString clone;
  QVERIFY(cloneBesideRemote(storeDir.path(), other.path(), gitExe, &clone));
  const QString target = clone + (move ? QStringLiteral("/team_a/x.gpg")
                                       : QStringLiteral("/team_b/x.gpg"));
  QFile::remove(target);
  QVERIFY(QFile::copy(clone + "/secret.gpg", target));
  QVERIFY(runGit(clone, gitExe, {"add", "-A"}));
  QVERIFY(runGit(clone, gitExe, {"commit", "-q", "-m", "swap"}));
  QVERIFY(runGit(clone, gitExe, {"push", "-q"}));

  s.gitExecutable = gitExe;
  s.useGit = true;
  s.autoPull = true;
  s.autoPush = false;
  pass.init(s);
  pass.updateEnv();
  const QByteArray secret = readFileBytes(store.filePath("secret.gpg"));
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  QSignalSpy critical(&pass, &Pass::critical);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  const QString landed = store.filePath("team_b/x.gpg");
  if (move) {
    pass.Move(store.filePath("team_a/x.gpg"), landed, false);
  } else {
    pass.Copy(store.filePath("team_a/x.gpg"), landed, false);
  }
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  if (move) {
    QVERIFY2(critical.isEmpty(),
             qPrintable(critical.isEmpty()
                            ? QString()
                            : critical.first().at(1).toString()));
    QVERIFY2(readFileBytes(landed) == secret,
             "the pushed entry was re-encrypted without a question");
    QCOMPARE(unexpected.count(), 1);
    QCOMPARE(unexpected.first().at(1).toStringList(), QStringList{landed});
  } else {
    // Refused at the pull, and nothing was re-encrypted.
    QCOMPARE(critical.size(), 1);
    QCOMPARE(critical.first().at(0).toString(),
             QStringLiteral("Git pull failed"));
  }
}

void tst_integration::imitatePass_gitMoveReencryptsOnceItRan() {
  // With Git the move is queued: whether it happened, and which list
  // applies where it lands, is known only once git mv has run. A folder
  // move queued before can create the destination folder, and a git mv
  // that fails leaves the destination as it was, not to be rewritten.
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (gitExe.isEmpty())
    QSKIP("git not installed");
  RestoreUseGit restoreUseGit;
  {
    AppSettings s = QtPassSettings::load();
    s.gitExecutable = gitExe;
    s.useGit = true;
    QtPassSettings::save(s);
  }
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);
  QVERIFY(initGitRepo(storeDir.path(), gitExe));
  const QDir store(storeDir.path());
  QVERIFY(store.mkpath("own"));
  QFile list(store.filePath("own/.gpg-id"));
  QVERIFY(list.open(QIODevice::WriteOnly));
  list.write((m_keyFingerprint2 + "\n").toUtf8());
  list.close();
  QVERIFY(runGit(storeDir.path(), gitExe, {"add", "own/.gpg-id"}));
  QVERIFY(runGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "own"}));

  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  for (const QString &name :
       {QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c"),
        QStringLiteral("d"), QStringLiteral("f"), QStringLiteral("g"),
        QStringLiteral("h"), QStringLiteral("i"), QStringLiteral("j"),
        QStringLiteral("k"), QStringLiteral("l"), QStringLiteral("own/kept")}) {
    QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
    pass.Insert(name, QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));
  }
  const QString sub1 = encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint);
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(!sub1.isEmpty() && !sub2.isEmpty());

  QSignalSpy critical(&pass, &Pass::critical);
  QSignalSpy started(&pass, &ImitatePass::startReencryptPath);
  QSignalSpy ended(&pass, &ImitatePass::endReencryptPath);
  QSignalSpy movedSpy(&pass, &Pass::finishedMove);
  // A move into what a queued move creates: refused while that move has
  // not settled, as which list applies there is not known yet. Once that
  // has run it goes. The refusal is the same whether git mv has made the
  // folder by now or not: what is on its way is busy, not missing.
  pass.Move(store.filePath("own"), store.filePath("team"), false);
  QCOMPARE(movedSpy.size(), 0);
  pass.Move(store.filePath("a.gpg"), store.filePath("team/a.gpg"), false);
  QCOMPARE(critical.size(), 1);
  QVERIFY2(critical.first().at(1).toString().contains("still being moved"),
           qPrintable(critical.first().at(1).toString()));
  QVERIFY(QFile::exists(store.filePath("a.gpg")));
  QVERIFY(waitForSignal(movedSpy, 30000));
  QCOMPARE(started.size(), 0);
  critical.clear();
  pass.Move(store.filePath("a.gpg"), store.filePath("team/a.gpg"), false);
  QVERIFY2(waitForSignal(ended, 60000), "the entry was re-encrypted");
  QCOMPARE(started.size(), 1);
  const QStringList ids =
      recipientKeyIds(m_gnupgHome.path(), store.filePath("team/a.gpg"));
  QVERIFY2(ids.contains(sub2) && !ids.contains(sub1),
           qPrintable(ids.join(',')));
  QVERIFY2(critical.isEmpty(),
           qPrintable(critical.isEmpty() ? QString()
                                         : critical.first().at(1).toString()));

  // Moving the folder an entry's run is still waiting for: refused, or the
  // run would look for the entry where it no longer is. While the entry's
  // move is queued, while its run is in flight, and while it waits behind
  // another run.
  const auto keyOf = [&](const QString &name) {
    return recipientKeyIds(m_gnupgHome.path(), store.filePath(name));
  };
  const auto moveTeamAway = [&] {
    pass.Move(store.filePath("team"), store.filePath("archive"), false);
  };
  started.clear();
  ended.clear();
  pass.Move(store.filePath("f.gpg"), store.filePath("team/f.gpg"), false);
  moveTeamAway();
  QCOMPARE(critical.size(), 1);
  QVERIFY2(waitForSignal(ended, 60000), "the entry was re-encrypted");

  bool armed = true;
  auto hook = connect(&pass, &ImitatePass::startReencryptPath, this, [&] {
    if (std::exchange(armed, false)) {
      moveTeamAway();
    }
  });
  ended.clear();
  pass.Move(store.filePath("h.gpg"), store.filePath("team/h.gpg"), false);
  QVERIFY2(waitForSignal(ended, 60000), "the entry was re-encrypted");
  disconnect(hook);
  QCOMPARE(critical.size(), 2);

  armed = true;
  hook = connect(&pass, &ImitatePass::endReencryptPath, this, [&] {
    if (std::exchange(armed, false)) {
      moveTeamAway();
    }
  });
  ended.clear();
  pass.Move(store.filePath("i.gpg"), store.filePath("team/i.gpg"), false);
  pass.Move(store.filePath("j.gpg"), store.filePath("team/j.gpg"), false);
  QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 2, 60000);
  disconnect(hook);
  QCOMPARE(critical.size(), 3);
  QVERIFY(QFileInfo(store.filePath("team")).isDir());
  for (const QString &name :
       {QStringLiteral("team/f.gpg"), QStringLiteral("team/h.gpg"),
        QStringLiteral("team/i.gpg"), QStringLiteral("team/j.gpg")}) {
    const QStringList now = keyOf(name);
    QVERIFY2(now.contains(sub2) && !now.contains(sub1),
             qPrintable(name + ": " + now.join(',')));
  }
  critical.clear();

  // A git mv that fails moves nothing, even when an earlier step took its
  // source away: the entry under the destination name stays as it is. Git
  // through a wrapper that holds `rm` and `commit` back a second, so the
  // source is still there when the move is asked for.
  QTemporaryDir wrapDir;
  QVERIFY(wrapDir.isValid());
  const QString wrapper = wrapDir.filePath("git");
  {
    QFile script(wrapper);
    QVERIFY(script.open(QIODevice::WriteOnly));
    script.write("#!/bin/sh\ncase \" $* \" in *\" rm \"*|*\" commit \"*) sleep "
                 "1;; esac\n"
                 "exec \"" +
                 gitExe.toUtf8() + "\" \"$@\"\n");
    script.close();
    QVERIFY(script.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                                  QFile::ExeOwner));
  }
  {
    AppSettings s = QtPassSettings::load();
    s.gitExecutable = wrapper;
    pass.init(s);
    pass.updateEnv();
  }
  started.clear();
  QSignalSpy failedMove(&pass, &Pass::processErrorExit);
  pass.Remove(QStringLiteral("g"), false);
  QVERIFY(QFile::exists(store.filePath("g.gpg")));
  pass.Move(store.filePath("g.gpg"), store.filePath("team/kept.gpg"), true);
  QVERIFY2(waitForSignal(failedMove, 30000), "git mv failed");
  QTest::qWait(300);
  QCOMPARE(started.size(), 0);
  QVERIFY(!QFile::exists(store.filePath("g.gpg")));

  // Something written under the source name after git mv ran, before the
  // move settles (its commit is held back), does not stop the run.
  started.clear();
  ended.clear();
  pass.Move(store.filePath("k.gpg"), store.filePath("team/k.gpg"), false);
  QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(store.filePath("team/k.gpg")), 10000);
  QFile again(store.filePath("k.gpg"));
  QVERIFY(again.open(QIODevice::WriteOnly));
  again.write("written again\n");
  again.close();
  QVERIFY2(waitForSignal(ended, 60000), "the entry was re-encrypted");
  const QStringList kIds = keyOf("team/k.gpg");
  QVERIFY2(kIds.contains(sub2) && !kIds.contains(sub1),
           qPrintable(kIds.join(',')));
  QVERIFY(QFile::remove(store.filePath("k.gpg")));
  {
    AppSettings s = QtPassSettings::load();
    pass.init(s);
    pass.updateEnv();
  }

  // git mv refuses a file Git does not track: nothing moved, so the entry
  // under the destination name is not re-encrypted.
  QVERIFY(QFile::copy(store.filePath("team/a.gpg"),
                      store.filePath("untracked.gpg")));
  QSignalSpy failed(&pass, &Pass::processErrorExit);
  started.clear();
  pass.Move(store.filePath("untracked.gpg"), store.filePath("team/kept.gpg"),
            true);
  QVERIFY2(waitForSignal(failed, 30000), "git mv failed");
  QTest::qWait(300);
  QCOMPARE(started.size(), 0);
  QVERIFY(QFile::exists(store.filePath("untracked.gpg")));
  QVERIFY(QFile::remove(store.filePath("untracked.gpg")));

  // A remote: the push after a move waits for its re-encryption, so what
  // reaches it is the entry for team's recipients, not the one it moved as.
  QTemporaryDir remoteDir;
  QVERIFY(remoteDir.isValid());
  QVERIFY(runGit(remoteDir.path(), gitExe, {"init", "-q", "--bare"}));
  QVERIFY(runGit(storeDir.path(), gitExe,
                 {"remote", "add", "origin", remoteDir.path()}));
  QVERIFY(
      runGit(storeDir.path(), gitExe, {"push", "-q", "-u", "origin", "HEAD"}));
  QSignalSpy pushed(&pass, &Pass::finishedGitPush);

  // Two entries queued into team: the second settles while the first's
  // run is in flight, and is re-encrypted after it, not skipped. The push
  // waits for both runs.
  started.clear();
  ended.clear();
  pass.Move(store.filePath("b.gpg"), store.filePath("team/b.gpg"), false);
  pass.Move(store.filePath("c.gpg"), store.filePath("team/c.gpg"), false);
  pass.GitPushAutomatic();
  QVERIFY(waitForSignal(ended, 60000));
  QTRY_COMPARE_WITH_TIMEOUT(ended.size(), 2, 60000);
  QCOMPARE(started.size(), 2);
  for (const QString &name :
       {QStringLiteral("team/b.gpg"), QStringLiteral("team/c.gpg")}) {
    const QStringList now =
        recipientKeyIds(m_gnupgHome.path(), store.filePath(name));
    QVERIFY2(now.contains(sub2) && !now.contains(sub1),
             qPrintable(name + ": " + now.join(',')));
  }

  QVERIFY2(waitForSignal(pushed, 30000), "the push was made");
  QCOMPARE(pushed.size(), 1);
  const auto remoteIdsOf = [&](const QString &name) {
    QProcess show;
    show.setWorkingDirectory(remoteDir.path());
    show.setStandardOutputFile(store.filePath("remote.gpg"));
    show.start(gitExe, {"show", "HEAD:" + name});
    show.waitForFinished();
    const QStringList ids =
        recipientKeyIds(m_gnupgHome.path(), store.filePath("remote.gpg"));
    QFile::remove(store.filePath("remote.gpg"));
    return ids;
  };
  for (const QString &name :
       {QStringLiteral("team/b.gpg"), QStringLiteral("team/c.gpg")}) {
    const QStringList remote = remoteIdsOf(name);
    QVERIFY2(remote.contains(sub2) && !remote.contains(sub1),
             qPrintable("remote " + name + ": " + remote.join(',')));
  }

  // One entry, and the push asked for while its move is still queued.
  pushed.clear();
  pass.Move(store.filePath("d.gpg"), store.filePath("team/d.gpg"), false);
  pass.GitPushAutomatic();
  QVERIFY2(waitForSignal(pushed, 60000), "the push was made");
  const QStringList remoteIds = remoteIdsOf("team/d.gpg");
  QVERIFY2(remoteIds.contains(sub2) && !remoteIds.contains(sub1),
           qPrintable(remoteIds.join(',')));

  // A rename needs no re-encryption: its push goes once the move settled.
  pushed.clear();
  started.clear();
  pass.Move(store.filePath("team/d.gpg"), store.filePath("team/e"), false);
  pass.GitPushAutomatic();
  QVERIFY2(waitForSignal(pushed, 30000), "the push was made");
  QCOMPARE(started.size(), 0);
  QVERIFY(
      runGit(remoteDir.path(), gitExe, {"cat-file", "-e", "HEAD:team/e.gpg"}));

  // A run refused at its start (a rebase begun while the move was queued):
  // the entry is still for the recipients it came from, so automatic
  // pushes are held, as after a run that did not finish.
  pushed.clear();
  started.clear();
  critical.clear();
  QVERIFY(!pass.autoPushHeld());
  pass.Move(store.filePath("l.gpg"), store.filePath("team/l.gpg"), false);
  QVERIFY(store.mkpath(".git/rebase-merge"));
  pass.GitPushAutomatic();
  QTRY_VERIFY_WITH_TIMEOUT(!critical.isEmpty(), 30000);
  QCOMPARE(critical.first().at(0).toString(),
           QStringLiteral("Unfinished Git operation"));
  QTest::qWait(500);
  QCOMPARE(started.size(), 0);
  QCOMPARE(pushed.size(), 0);
  QVERIFY2(pass.autoPushHeld(), "the push waits for a clean run");
  QVERIFY(QDir(store.filePath(".git/rebase-merge")).removeRecursively());
}

void tst_integration::imitatePass_gitCopyAndShow() {
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (gitExe.isEmpty())
    QSKIP("git not installed – skipping Git copy test");

  RestoreUseGit restoreUseGit;
  {
    AppSettings s = QtPassSettings::load();
    s.gitExecutable = gitExe;
    s.useGit = true;
    QtPassSettings::save(s);
  }

  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  QVERIFY2(initGitRepo(storeDir.path(), gitExe),
           "git repo setup should succeed");

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("original"), QStringLiteral("copyme\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  const QString src = QDir::cleanPath(storeDir.path() + "/original.gpg");
  const QString dst = QDir::cleanPath(storeDir.path() + "/copy.gpg");
  QVERIFY2(QFile::exists(src), "source must exist before copy");

  // Regression: git-mode Copy used a non-existent `git cp` subcommand, so the
  // destination was silently never created. It must now produce a decryptable
  // copy.
  pass.Copy(src, dst, false);
  QVERIFY2(QFile::exists(src), "source should still exist after copy");
  QVERIFY2(QFile::exists(dst), "destination should exist after git-mode copy");

  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(QStringLiteral("copy"));
  QVERIFY2(waitForSignal(showSpy), "finishedShow not emitted after copy");
  QVERIFY2(showSpy[0][0].toString().contains("copyme"),
           "decrypted git-mode copy should contain the original content");

  // Confirm the copy was staged/committed into the repository, not just written
  // to disk: a git command run in the wrong directory would leave it
  // untracked.
  QProcess gitLs;
  gitLs.setWorkingDirectory(storeDir.path());
  gitLs.start(gitExe, {"ls-files"});
  QVERIFY2(gitLs.waitForFinished(), "git ls-files should complete");
  const QString tracked = QString::fromUtf8(gitLs.readAll());
  QVERIFY2(
      tracked.contains("copy.gpg"),
      qPrintable(
          QString("copied entry should be tracked in git: %1").arg(tracked)));

  // The Show above was queued after the copy's commit, so it has landed. Its
  // message names the entries relative to the store, not by local path.
  QProcess gitLog;
  gitLog.setWorkingDirectory(storeDir.path());
  gitLog.start(gitExe, {"log", "--format=%s"});
  QVERIFY2(gitLog.waitForFinished(), "git log should complete");
  const QString subjects = QString::fromUtf8(gitLog.readAll());
  QVERIFY2(subjects.contains(
               QStringLiteral("Copied from original to copy using QtPass.")),
           qPrintable(subjects));
}

void tst_integration::imitatePass_insertCompletesWhenGitNotConfigured() {
  // Regression test for #1682: with useGit enabled but no git executable
  // configured, an insert used to silently drop the empty git command. No
  // completion signal was ever emitted, leaving a stale transaction head that
  // swallowed every later operation. The insert must now complete cleanly via
  // gpg (git is simply skipped).
  RestoreUseGit restoreUseGit;
  {
    AppSettings s = QtPassSettings::load();
    s.useGit = true;
    s.gitExecutable = QString(); // unconfigured
    QtPassSettings::save(s);
  }

  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  const QString entryName = QStringLiteral("nogit");
  const QString entryContent = QStringLiteral("secret\nurl: example.com\n");

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(entryName, entryContent, false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));
  QCOMPARE(insertErrorSpy.count(), 0);

  const QString gpgFile = QDir::cleanPath(storeDir.path() + "/" + entryName +
                                          QStringLiteral(".gpg"));
  QVERIFY2(QFile::exists(gpgFile), "encrypted file should still be written");

  // The queue must not be wedged: a subsequent operation completes too.
  QSignalSpy insertSpy2(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy2(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("nogit2"), QStringLiteral("more\n"), false);
  QVERIFY2(waitForSignal(insertSpy2), gpgInsertErrorMsg(insertErrorSpy2));
  QCOMPARE(insertErrorSpy2.count(), 0);
}

void tst_integration::imitatePass_removeFallsBackWhenGitNotConfigured() {
  // Regression test for #1682: with useGit enabled but no git executable,
  // Remove() took the git branch, executeGit() bailed out silently and the
  // filesystem fallback never ran, so the .gpg file stayed on disk with no
  // error shown. It must now delete the file, say why git was skipped, and
  // leave the command queue usable.
  RestoreUseGit restoreUseGit;
  {
    AppSettings s = QtPassSettings::load();
    s.useGit = true;
    s.gitExecutable = QString(); // unconfigured
    QtPassSettings::save(s);
  }

  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("nogit-rm"), QStringLiteral("gone\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  const QString gpgFile = storeDir.path() + "/nogit-rm.gpg";
  QVERIFY2(QFile::exists(gpgFile), "file must exist before remove");

  QSignalSpy statusSpy(&pass, &Pass::statusMsg);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  pass.Remove(QStringLiteral("nogit-rm"), false);
  QVERIFY2(!QFile::exists(gpgFile),
           "file must be removed on the filesystem when git is unconfigured");
  QCOMPARE(errorSpy.count(), 0);
  QVERIFY2(!statusSpy.isEmpty(), "user must be told that git was skipped");
  QVERIFY2(statusSpy.first().at(0).toString().contains(
               QStringLiteral("not configured")),
           qPrintable(statusSpy.first().at(0).toString()));

  // The queue must not be wedged: a subsequent operation completes too.
  QSignalSpy insertSpy2(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy2(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("nogit-after"), QStringLiteral("more\n"), false);
  QVERIFY2(waitForSignal(insertSpy2), gpgInsertErrorMsg(insertErrorSpy2));
}

void tst_integration::imitatePass_moveFallsBackWhenGitNotConfigured() {
  // Same defect as Remove(): with useGit on and no git executable, Move()
  // reached executeMoveGit() and nothing was renamed. The filesystem rename
  // must run instead.
  RestoreUseGit restoreUseGit;
  {
    AppSettings s = QtPassSettings::load();
    s.useGit = true;
    s.gitExecutable = QString(); // unconfigured
    QtPassSettings::save(s);
  }

  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("nogit-src"), QStringLiteral("moveme\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  const QString src = storeDir.path() + "/nogit-src.gpg";
  const QString dst = storeDir.path() + "/nogit-dst.gpg";
  QVERIFY2(QFile::exists(src), "source .gpg must exist before move");

  QSignalSpy statusSpy(&pass, &Pass::statusMsg);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  pass.Move(src, dst, false);
  QVERIFY2(!QFile::exists(src), "source must be gone after move");
  QVERIFY2(QFile::exists(dst), "destination must exist after move");
  QCOMPARE(errorSpy.count(), 0);
  QVERIFY2(!statusSpy.isEmpty(), "user must be told that git was skipped");

  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(QStringLiteral("nogit-dst"));
  QVERIFY2(waitForSignal(showSpy), "finishedShow not emitted after move");
  QVERIFY2(showSpy[0][0].toString().contains("moveme"),
           "decrypted moved entry should contain original content");
}

void tst_integration::imitatePass_usersDialogListsAndFilters() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  // UsersDialog loads the available GPG keys from the test keyring in its
  // constructor; with the generated test key present it must populate the
  // recipient list (no modal error dialog).
  const AppSettings s = QtPassSettings::load();
  UsersDialog dialog(&pass, s, storeDir.path());

  auto *list = dialog.findChild<QListWidget *>(QStringLiteral("listWidget"));
  QVERIFY2(list != nullptr, "listWidget must exist");
  QVERIFY2(list->count() >= 1,
           "the generated test key should populate the recipient list");

  bool found = false;
  for (int i = 0; i < list->count(); ++i) {
    if (list->item(i)->text().contains(QStringLiteral("QtPass Integration"))) {
      found = true;
      break;
    }
  }
  QVERIFY2(found,
           "the test key's identity should appear in the recipient list");

  auto *filter = dialog.findChild<QLineEdit *>(QStringLiteral("lineEdit"));
  QVERIFY2(filter != nullptr, "lineEdit must exist");

  // populateList() rebuilds the list on each filter change, so a non-matching
  // filter empties it and a matching one brings the key back.
  filter->setText(QStringLiteral("zzz-definitely-no-such-recipient-zzz"));
  QCOMPARE(list->count(), 0);

  filter->setText(QStringLiteral("QtPass"));
  QVERIFY2(list->count() >= 1, "a matching filter should show the key again");
}

/**
 * @brief Before saving over an entry, the backend names who its folder's
 *        list would add as a reader: nobody while the list is the one the
 *        entry was written for, the second key once the list names it too
 *        (scan finding ANT-2026-VO6BE4T0).
 */
void tst_integration::imitatePass_editNamesWhoWouldGainTheEntry() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  const auto writeList = [&storeDir](const QString &body) {
    QFile gpgId(QDir::cleanPath(storeDir.path() + "/.gpg-id"));
    return gpgId.open(QIODevice::WriteOnly | QIODevice::Truncate |
                      QIODevice::Text) &&
           gpgId.write(body.toUtf8()) == body.toUtf8().size();
  };
  QVERIFY(writeList(m_keyFingerprint + "\n"));
  ImitatePass pass;
  {
    AppSettings s = QtPassSettings::load();
    pass.init(s);
    pass.updateEnv();
  }
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("entry"), QStringLiteral("secret\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  QVERIFY2(pass.readersAnEditWouldAdd(QStringLiteral("entry")).names.isEmpty(),
           "the list the entry was written for adds nobody");
  QVERIFY(writeList(m_keyFingerprint + "\n" + m_keyFingerprint2 + "\n"));
  const QStringList gain =
      pass.readersAnEditWouldAdd(QStringLiteral("entry")).names;
  QCOMPARE(gain.size(), 1);
  QVERIFY2(gain.first().contains(QStringLiteral("QtPass Second Key")),
           qPrintable(gain.join(',')));
  QVERIFY2(
      pass.readersAnEditWouldAdd(QStringLiteral("new-one")).names.isEmpty(),
      "an entry not there yet is not judged");
}

/**
 * @brief With signed lists, an entry whose folder was renamed past its own
 *        signed list (which was deleted) falls back to the parent's list.
 *        Even when the entry was also given a recipient ID for someone on
 *        that list, as a pusher can write, the save is asked about: the path
 *        was never saved from this device (scan finding ANT-2026-VO6BE4T0,
 *        Henk's crafted case on #2382). A new entry in that folder is asked
 *        about too; one in a folder holding an entry saved here, or none,
 *        is not.
 */
void tst_integration::imitatePass_editAsksForARenamedFolderWhateverItsIdsSay() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  {
    AppSettings s = QtPassSettings::load();
    s.passSigningKey = m_keyFingerprint;
    QtPassSettings::save(s);
  }
  const auto unsign = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.passSigningKey.clear();
    QtPassSettings::save(s);
  });
  ImitatePass pass;
  {
    AppSettings s = QtPassSettings::load();
    s.useGit = false;
    pass.init(s);
    pass.updateEnv();
  }
  QSignalSpy errors(&pass, &Pass::processErrorExit);
  QSignalSpy critical(&pass, &Pass::critical);
  const auto initAndWait = [&](const QString &folder,
                               const QList<UserInfo> &users) {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.Init(folder + QLatin1Char('/'), users);
    return waitForSignal(endSpy, 60000) && critical.isEmpty();
  };
  QVERIFY2(initAndWait(storeDir.path(), {enabledUser(m_keyFingerprint),
                                         enabledUser(m_keyFingerprint2)}),
           qPrintable(critical.isEmpty() ? QStringLiteral("root list not saved")
                                         : critical.last().at(1).toString()));
  const QString admins =
      QDir(storeDir.path()).filePath(QStringLiteral("admins"));
  QVERIFY(QDir().mkpath(admins));
  QVERIFY2(initAndWait(admins, {enabledUser(m_keyFingerprint)}),
           qPrintable(critical.isEmpty()
                          ? QStringLiteral("admins list not saved")
                          : critical.last().at(1).toString()));
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  pass.Insert(QStringLiteral("admins/root-pw"), QStringLiteral("secret\n"),
              false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(errors));
  QVERIFY2(pass.readersAnEditWouldAdd(QStringLiteral("admins/root-pw"))
               .names.isEmpty(),
           "an entry saved here, under its own list, is not asked about");

  // The push: the folder's signed list removed, the folder renamed, and the
  // entry re-encrypted to both keys (it now names the second key, as an
  // added recipient ID would).
  QVERIFY(QFile::remove(QDir(admins).filePath(QStringLiteral(".gpg-id"))));
  QFile::remove(QDir(admins).filePath(QStringLiteral(".gpg-id.sig")));
  const QString renamed =
      QDir(storeDir.path()).filePath(QStringLiteral("admins.gpg"));
  QVERIFY(QDir().rename(admins, renamed));
  const QString entry = QDir(renamed).filePath(QStringLiteral("root-pw.gpg"));
  QString plain;
  QCOMPARE(runGpg(m_gnupgHome.path(),
                  {QStringLiteral("--batch"), QStringLiteral("-q"),
                   QStringLiteral("-d"), entry},
                  QString(), &plain),
           0);
  QCOMPARE(runGpg(m_gnupgHome.path(),
                  {QStringLiteral("--batch"), QStringLiteral("--yes"),
                   QStringLiteral("--trust-model"), QStringLiteral("always"),
                   QStringLiteral("-e"), QStringLiteral("-r"), m_keyFingerprint,
                   QStringLiteral("-r"), m_keyFingerprint2,
                   QStringLiteral("-o"), entry},
                  plain),
           0);

  const Pass::EditReaders gain =
      pass.readersAnEditWouldAdd(QStringLiteral("admins.gpg/root-pw"));
  QVERIFY2(gain.notSavedHere, qPrintable(gain.names.join(',')));
  QVERIFY2(std::any_of(gain.names.cbegin(), gain.names.cend(),
                       [](const QString &name) {
                         return name.contains(
                             QStringLiteral("QtPass Second Key"));
                       }),
           qPrintable(gain.names.join(',')));
  // A new entry there, or in a folder made below it, is asked about too:
  // the folder holds only entries this device never saw.
  for (const QString &fresh : {QStringLiteral("admins.gpg/new-pw"),
                               QStringLiteral("admins.gpg/sub/x")}) {
    QVERIFY(QDir(storeDir.path()).mkpath(QFileInfo(fresh).path()));
    const QStringList readers = pass.readersANewEntryWouldGet(fresh);
    QVERIFY2(std::any_of(readers.cbegin(), readers.cend(),
                         [](const QString &name) {
                           return name.contains(
                               QStringLiteral("QtPass Second Key"));
                         }),
             qPrintable(fresh + QStringLiteral(": ") + readers.join(',')));
  }
  QVERIFY2(pass.readersANewEntryWouldGet(QStringLiteral("admins.gpg/root-pw"))
               .isEmpty(),
           "an entry that exists is the edit question's");
  // A renamed folder of folders holds no entry directly, and one may hold
  // only dot-named entries: both are folders of entries never seen here.
  QVERIFY(QDir(storeDir.path()).mkpath(QStringLiteral("ops/aws")));
  QVERIFY(QFile::copy(entry, QDir(storeDir.path()).filePath("ops/aws/k.gpg")));
  QVERIFY(QDir(storeDir.path()).mkpath(QStringLiteral("dots")));
  QVERIFY(QFile::copy(entry, QDir(storeDir.path()).filePath("dots/.env.gpg")));
  for (const QString &fresh :
       {QStringLiteral("ops/new"), QStringLiteral("dots/new")}) {
    QVERIFY2(!pass.readersANewEntryWouldGet(fresh).isEmpty(),
             qPrintable(fresh));
  }

  // Moved, copied or re-encrypted from this device, it is still not one that
  // was saved here: both questions come.
  const auto stillAsked = [&](const QString &folder) {
    return pass.readersAnEditWouldAdd(folder + QStringLiteral("/root-pw"))
               .notSavedHere &&
           !pass.readersANewEntryWouldGet(folder + QStringLiteral("/new"))
                .isEmpty();
  };
  pass.Move(renamed, QDir(storeDir.path()).filePath("moved"), false);
  QVERIFY2(stillAsked(QStringLiteral("moved")), "after a move");
  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.Copy(QDir(storeDir.path()).filePath("moved/root-pw.gpg"),
              QDir(storeDir.path()).filePath("moved/copy.gpg"), false);
    QVERIFY(waitForSignal(endSpy, 60000));
  }
  QVERIFY2(stillAsked(QStringLiteral("moved")), "after a copy");
  QVERIFY(initAndWait(storeDir.path(), {enabledUser(m_keyFingerprint),
                                        enabledUser(m_keyFingerprint2)}));
  QVERIFY2(stillAsked(QStringLiteral("moved")), "after a re-encryption");
  pass.Move(QDir(storeDir.path()).filePath("moved"), renamed, false);
  QVERIFY(QFile::exists(entry));

  // Checked only after the rename above, as a user would: the first check
  // must not record what it finds. An entry saved from this device in a
  // folder that takes the top list is recorded when written, not asked.
  QVERIFY(QDir(storeDir.path()).mkpath(QStringLiteral("web")));
  insertSpy.clear();
  pass.Insert(QStringLiteral("web/site"), QStringLiteral("pw\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(errors));
  QVERIFY(QFile::exists(QDir(storeDir.path()).filePath("web/site.gpg")));
  QVERIFY2(
      pass.readersAnEditWouldAdd(QStringLiteral("web/site")).names.isEmpty(),
      "an entry saved from this device is not asked about");
  // Nor after a rename from this device and back. What is put back under
  // the name it had meanwhile is asked about.
  {
    const QString web = QDir(storeDir.path()).filePath(QStringLiteral("web"));
    const QString site = QDir(storeDir.path()).filePath(QStringLiteral("site"));
    pass.Move(web, site, false);
    QVERIFY(pass.readersAnEditWouldAdd(QStringLiteral("site/site"))
                .names.isEmpty());
    QVERIFY(QDir().mkpath(web));
    QVERIFY(QFile::copy(entry, QDir(web).filePath("site.gpg")));
    QVERIFY(
        pass.readersAnEditWouldAdd(QStringLiteral("web/site")).notSavedHere);
    QVERIFY(
        !pass.readersANewEntryWouldGet(QStringLiteral("web/new")).isEmpty());
    QVERIFY(QDir(web).removeRecursively());
    pass.Move(site, web, false);
    QVERIFY(
        pass.readersAnEditWouldAdd(QStringLiteral("web/site")).names.isEmpty());
  }
  // An entry this device never saw beside it (a colleague's, pulled in)
  // does not make the folder a stranger.
  QVERIFY(QFile::copy(entry, QDir(storeDir.path()).filePath("web/pulled.gpg")));
  QVERIFY2(pass.readersANewEntryWouldGet(QStringLiteral("web/other")).isEmpty(),
           "a folder holding an entry saved here is not asked about");
  QVERIFY(QDir(storeDir.path()).mkpath(QStringLiteral("empty")));
  QVERIFY2(
      pass.readersANewEntryWouldGet(QStringLiteral("empty/first")).isEmpty(),
      "a folder of no entries is not asked about");
  QVERIFY2(pass.readersANewEntryWouldGet(QStringLiteral("top")).isEmpty(),
           "an entry beside its own list is not asked about");

  // A device opening this store for the first time takes the entries it
  // holds then as saved: an entry already there, in a folder that takes
  // the top list, is not asked about. Opened as a copy at a path this run
  // has not tried (EntryRecord seeds a store once per run), with its
  // signed lists alongside, as a fresh clone would be.
  QTemporaryDir clone;
  QVERIFY(clone.isValid());
  QDirIterator files(storeDir.path(), QDir::Files | QDir::Hidden,
                     QDirIterator::Subdirectories);
  while (files.hasNext()) {
    const QString from = files.next();
    const QString to =
        QDir(clone.path())
            .filePath(QDir(storeDir.path()).relativeFilePath(from));
    QVERIFY(QDir().mkpath(QFileInfo(to).absolutePath()));
    QVERIFY2(QFile::copy(from, to), qPrintable(from));
  }
  const QString old =
      QDir(clone.path()).filePath(QStringLiteral("web/old.gpg"));
  QCOMPARE(runGpg(m_gnupgHome.path(),
                  {QStringLiteral("--batch"), QStringLiteral("--yes"),
                   QStringLiteral("--trust-model"), QStringLiteral("always"),
                   QStringLiteral("-e"), QStringLiteral("-r"), m_keyFingerprint,
                   QStringLiteral("-r"), m_keyFingerprint2,
                   QStringLiteral("-o"), old},
                  QStringLiteral("old\n")),
           0);
  QtPassSettings::setPassStore(clone.path());
  ImitatePass reopened;
  {
    AppSettings s = QtPassSettings::load();
    s.useGit = false;
    reopened.init(s);
    reopened.updateEnv();
  }
  // A copy carries the store ID this device knows the first store by: its
  // lists are refused until the user says it is the same store.
  const std::optional<QString> shared = reopened.storeIdKnownForAnotherStore();
  QVERIFY2(shared.has_value(), "the copy's store ID is the first store's");
  QCOMPARE(reopened.recipientsForEditing(QString(), clone.path()).state,
           Pass::RecipientsForEditing::State::Rejected);
  QVERIFY(reopened.adoptStoreId(*shared));
  QVERIFY(!reopened.storeIdKnownForAnotherStore().has_value());
  QCOMPARE(reopened.recipientsForEditing(QString(), clone.path()).state,
           Pass::RecipientsForEditing::State::Verified);
  QVERIFY2(
      reopened.readersAnEditWouldAdd(QStringLiteral("web/old")).names.isEmpty(),
      "an entry the store held when first opened is not asked about");
  // Not for want of a list it accepts: an entry that came in later asks.
  QVERIFY(QFile::copy(old, QDir(clone.path()).filePath("web/late.gpg")));
  QVERIFY(
      reopened.readersAnEditWouldAdd(QStringLiteral("web/late")).notSavedHere);
  QVERIFY2(
      reopened.readersANewEntryWouldGet(QStringLiteral("web/new")).isEmpty(),
      "a folder the store held when first opened is not asked about");
}

/**
 * @brief A device opens a signed store for the first time and saves
 *        nothing. Someone who can push, and is on the top list but not on
 *        a folder's own, removes that folder's signed list. A save over an
 *        entry there is refused and leaves its bytes as they were: the
 *        entry counts as saved here since the first open, so without the
 *        list on this device's record the save went to the top list's
 *        readers with no question. Saving Users for the folder writes a
 *        fresh list, and the save then goes to that list alone.
 */
void tst_integration::imitatePass_aListThereAtFirstOpenIsMissedOnceRemoved() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  {
    AppSettings s = QtPassSettings::load();
    s.passSigningKey = m_keyFingerprint;
    QtPassSettings::save(s);
  }
  const auto unsign = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.passSigningKey.clear();
    QtPassSettings::save(s);
  });
  // The store as a colleague made it: both keys at the top, the first
  // alone in admins/, and an entry there.
  {
    ImitatePass pass;
    {
      AppSettings s = QtPassSettings::load();
      s.useGit = false;
      pass.init(s);
      pass.updateEnv();
    }
    QSignalSpy errors(&pass, &Pass::processErrorExit);
    QSignalSpy critical(&pass, &Pass::critical);
    const auto initAndWait = [&](const QString &folder,
                                 const QList<UserInfo> &users) {
      QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
      pass.Init(folder + QLatin1Char('/'), users);
      return waitForSignal(endSpy, 60000) && critical.isEmpty();
    };
    QVERIFY(initAndWait(storeDir.path(), {enabledUser(m_keyFingerprint),
                                          enabledUser(m_keyFingerprint2)}));
    QVERIFY(QDir(storeDir.path()).mkpath(QStringLiteral("admins")));
    QVERIFY(initAndWait(QDir(storeDir.path()).filePath("admins"),
                        {enabledUser(m_keyFingerprint)}));
    QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
    pass.Insert(QStringLiteral("admins/root-pw"), QStringLiteral("secret\n"),
                false);
    QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(errors));
  }

  // This device's first sight of it: a copy at a path this run has not
  // opened, as a fresh clone is.
  QTemporaryDir clone;
  QVERIFY(clone.isValid());
  QDirIterator files(storeDir.path(), QDir::Files | QDir::Hidden,
                     QDirIterator::Subdirectories);
  while (files.hasNext()) {
    const QString from = files.next();
    const QString to =
        QDir(clone.path())
            .filePath(QDir(storeDir.path()).relativeFilePath(from));
    QVERIFY(QDir().mkpath(QFileInfo(to).absolutePath()));
    QVERIFY2(QFile::copy(from, to), qPrintable(from));
  }
  const QDir store(clone.path());
  const QString list = store.filePath(QStringLiteral("admins/.gpg-id"));
  const QString entry = store.filePath(QStringLiteral("admins/root-pw.gpg"));
  QtPassSettings::setPassStore(clone.path());
  ImitatePass pass;
  {
    AppSettings s = QtPassSettings::load();
    s.useGit = false;
    pass.init(s);
    pass.updateEnv();
  }
  const std::optional<QString> shared = pass.storeIdKnownForAnotherStore();
  QVERIFY(shared.has_value());
  QVERIFY(pass.adoptStoreId(*shared));
  QSignalSpy errors(&pass, &Pass::processErrorExit);
  QSignalSpy critical(&pass, &Pass::critical);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QVERIFY(EntryRecord::known(entry));
  QCOMPARE(GpgIdGeneration::seen(list), std::optional<bool>(true));

  // The push: the folder's signed list is gone. Nothing was saved here.
  const QByteArray before = readFileBytes(entry);
  QVERIFY(!before.isEmpty());
  QVERIFY(QFile::remove(list));
  QVERIFY(QFile::remove(list + QStringLiteral(".sig")));
  pass.Insert(QStringLiteral("admins/root-pw"), QStringLiteral("changed\n"),
              true);
  QTest::qWait(500);
  QVERIFY(insertSpy.isEmpty());
  QCOMPARE(critical.count(), 1);
  QCOMPARE(critical.first().at(0).toString(),
           QStringLiteral("Recipient list missing"));
  QVERIFY2(critical.first().at(1).toString().contains(
               QDir::toNativeSeparators(list)),
           qPrintable(critical.first().at(1).toString()));
  QCOMPARE(readFileBytes(entry), before);

  // Users, saved for the folder by a holder of the signing key.
  critical.clear();
  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.Init(store.filePath(QStringLiteral("admins")) + QLatin1Char('/'),
              {enabledUser(m_keyFingerprint)});
    QVERIFY(waitForSignal(endSpy, 60000));
  }
  QVERIFY2(critical.isEmpty(),
           qPrintable(critical.isEmpty() ? QString()
                                         : critical.last().at(1).toString()));
  pass.Insert(QStringLiteral("admins/root-pw"), QStringLiteral("changed\n"),
              true);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(errors));
  QCOMPARE(
      recipientKeyIds(m_gnupgHome.path(), entry),
      QStringList{encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint)});
}

/**
 * @brief Scan finding ANT-2026-4AYR1AE5: opening a store whose signed top
 *        list carries the store ID of another store this device knows asks
 *        whether it is the same store. No leaves its lists refused; Yes
 *        takes the ID, and the store is not asked about again.
 */
void tst_integration::mainWindow_asksBeforeTakingAnotherStoresId() {
  QTemporaryDir first;
  QTemporaryDir copy;
  QVERIFY(first.isValid() && copy.isValid());
  const AppSettings savedSettings = QtPassSettings::load();
  struct SettingsRestorer {
    AppSettings s;
    ~SettingsRestorer() {
      QtPassSettings::save(s);
      PassBackendFactory::invalidate();
    }
  } restorer{savedSettings};
  QtPassSettings::setPassStore(first.path());
  QtPassSettings::setUsePass(false);
  {
    AppSettings s = QtPassSettings::load();
    s.gpgExecutable = m_gpgExe;
    s.passSigningKey = m_keyFingerprint;
    s.useGit = false;
    QtPassSettings::save(s);
  }
  {
    ImitatePass pass;
    pass.init(QtPassSettings::load());
    pass.updateEnv();
    QSignalSpy critical(&pass, &Pass::critical);
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.Init(first.path() + QLatin1Char('/'), {enabledUser(m_keyFingerprint)});
    QVERIFY(waitForSignal(endSpy, 60000));
    QVERIFY2(critical.isEmpty(),
             qPrintable(critical.isEmpty() ? QString()
                                           : critical.last().at(1).toString()));
    QVERIFY(!pass.storeIdKnownForAnotherStore().has_value());
    QVERIFY(QDir(first.path()).mkpath(QStringLiteral(".team")));
    QSignalSpy teamEnd(&pass, &ImitatePass::endReencryptPath);
    pass.Init(first.path() + QStringLiteral("/.team/"),
              {enabledUser(m_keyFingerprint)});
    QVERIFY(waitForSignal(teamEnd, 60000));
    QVERIFY2(critical.isEmpty(),
             qPrintable(critical.isEmpty() ? QString()
                                           : critical.last().at(1).toString()));
  }
  for (const QString &name :
       {QStringLiteral(".gpg-id"), QStringLiteral(".gpg-id.sig")}) {
    QVERIFY2(QFile::copy(QDir(first.path()).filePath(name),
                         QDir(copy.path()).filePath(name)),
             qPrintable(name));
  }
  // A store with lists in folders only (`pass init -p`) is asked about too,
  // a dot-named folder included:
  // its lists are refused just the same, and there is no top list to find
  // the ID in.
  {
    QTemporaryDir foldersOnly;
    QVERIFY(foldersOnly.isValid());
    QVERIFY(QDir(foldersOnly.path()).mkpath(QStringLiteral(".team")));
    for (const QString &name : {QStringLiteral(".team/.gpg-id"),
                                QStringLiteral(".team/.gpg-id.sig")}) {
      QVERIFY2(QFile::copy(QDir(first.path()).filePath(name),
                           QDir(foldersOnly.path()).filePath(name)),
               qPrintable(name));
    }
    QtPassSettings::setPassStore(foldersOnly.path());
    ImitatePass pass;
    pass.init(QtPassSettings::load());
    pass.updateEnv();
    QCOMPARE(
        pass.recipientsForEditing(QStringLiteral(".team"), foldersOnly.path())
            .state,
        Pass::RecipientsForEditing::State::Rejected);
    const std::optional<QString> id = pass.storeIdKnownForAnotherStore();
    QVERIFY(id.has_value());
    QVERIFY(pass.adoptStoreId(*id));
    QVERIFY(!pass.storeIdKnownForAnotherStore().has_value());
    QCOMPARE(
        pass.recipientsForEditing(QStringLiteral(".team"), foldersOnly.path())
            .state,
        Pass::RecipientsForEditing::State::Verified);
  }
  // A list carrying the ID without a signature that verifies is nothing to
  // ask about: only what the signing key vouches for is.
  {
    QTemporaryDir unsignedCopy;
    QVERIFY(unsignedCopy.isValid());
    QVERIFY(QFile::copy(QDir(first.path()).filePath(".gpg-id"),
                        QDir(unsignedCopy.path()).filePath(".gpg-id")));
    QtPassSettings::setPassStore(unsignedCopy.path());
    ImitatePass pass;
    pass.init(QtPassSettings::load());
    pass.updateEnv();
    QVERIFY(!pass.storeIdKnownForAnotherStore().has_value());
  }
  QtPassSettings::setPassStore(copy.path());
  PassBackendFactory::invalidate();

  // Answers the question once it is up, and counts how often it came.
  // The timers die with pokers, also when an assertion returns early, and
  // before what they write to.
  int asked = 0;
  bool plain = true;
  QObject pokers;
  const auto answer = [&asked, &plain,
                       &pokers](QMessageBox::StandardButton button) {
    auto *poker = new QTimer(&pokers);
    QObject::connect(
        poker, &QTimer::timeout, poker, [poker, button, &asked, &plain] {
          auto *box =
              qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
          if (box == nullptr ||
              !box->text().contains(QStringLiteral("store ID"))) {
            return;
          }
          ++asked;
          plain = plain && box->textFormat() == Qt::PlainText &&
                  box->defaultButton() == box->button(QMessageBox::No);
          poker->deleteLater();
          box->button(button)->click();
        });
    poker->start(20);
    return poker;
  };
  const auto verdict = [&copy] {
    return QtPassSettings::getPass()
        ->recipientsForEditing(QString(), copy.path())
        .state;
  };
  {
    const QPointer<QTimer> poker = answer(QMessageBox::No);
    MainWindow w;
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    QTRY_COMPARE_WITH_TIMEOUT(asked, 1, 10000);
    QCOMPARE(verdict(), Pass::RecipientsForEditing::State::Rejected);
    delete poker;
  }
  {
    const QPointer<QTimer> poker = answer(QMessageBox::Yes);
    MainWindow w;
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    QTRY_COMPARE_WITH_TIMEOUT(asked, 2, 10000);
    QTRY_COMPARE_WITH_TIMEOUT(
        verdict(), Pass::RecipientsForEditing::State::Verified, 10000);
    delete poker;
  }
  {
    const QPointer<QTimer> poker = answer(QMessageBox::No);
    MainWindow w;
    w.show();
    QVERIFY(QTest::qWaitForWindowExposed(&w));
    QTest::qWait(500);
    QCOMPARE(asked, 2);
    delete poker;
  }
  QVERIFY2(plain, "the question is plain text and defaults to No");
}

void tst_integration::imitatePass_multiRecipientReencryptChangesRecipients() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());

  // Store initially encrypts to BOTH keys.
  QtPassSettings::setPassStore(storeDir.path());
  {
    QFile gpgId(QDir::cleanPath(storeDir.path() + "/.gpg-id"));
    QVERIFY2(gpgId.open(QIODevice::WriteOnly | QIODevice::Text),
             "failed to open .gpg-id");
    const QByteArray payload =
        (m_keyFingerprint + "\n" + m_keyFingerprint2 + "\n").toUtf8();
    QVERIFY2(gpgId.write(payload) == payload.size(), "failed to write .gpg-id");
  }

  ImitatePass pass;
  {
    AppSettings s = QtPassSettings::load();
    pass.init(s);
    pass.updateEnv();
  }

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("multi"), QStringLiteral("secret\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  const QString gpgFile = QDir::cleanPath(storeDir.path() + "/multi.gpg");
  QVERIFY2(QFile::exists(gpgFile), "encrypted entry must exist after insert");

  const QString sub1 = encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint);
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY2(!sub1.isEmpty() && !sub2.isEmpty(),
           "both keys must have an encryption subkey");

  // Freshly inserted entry is encrypted to both recipients.
  const QStringList before = recipientKeyIds(m_gnupgHome.path(), gpgFile);
  QVERIFY2(before.contains(sub1) && before.contains(sub2),
           qPrintable(QStringLiteral("entry should target both keys, got: %1")
                          .arg(before.join(','))));

  // Drop the second recipient from the .gpg-id and re-encrypt the store. This
  // exercises reencryptPath()/verifyGpgIdForDir(): the entry must be rewritten
  // to the CURRENT recipient set, not the one it was originally encrypted to.
  {
    QFile gpgId(QDir::cleanPath(storeDir.path() + "/.gpg-id"));
    QVERIFY(gpgId.open(QIODevice::WriteOnly | QIODevice::Text));
    const QByteArray payload = (m_keyFingerprint + "\n").toUtf8();
    QVERIFY(gpgId.write(payload) == payload.size());
  }

  // reencryptPath runs on a worker thread; wait for it to finish.
  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.reencryptPath(storeDir.path());
    QVERIFY2(waitForSignal(endSpy, 60000), "endReencryptPath not emitted");
  }

  const QStringList after = recipientKeyIds(m_gnupgHome.path(), gpgFile);
  QVERIFY2(after.contains(sub1),
           qPrintable(QStringLiteral("re-encrypted entry must still target "
                                     "the kept key, got: %1")
                          .arg(after.join(','))));
  QVERIFY2(!after.contains(sub2),
           qPrintable(QStringLiteral("re-encrypted entry must drop the removed "
                                     "recipient, got: %1")
                          .arg(after.join(','))));
}

// getKeysFromFile() asks gpg for an entry's recipients. Run with --list-only
// but no command, gpg guesses one and saves OpenPGP data that is not encrypted
// under a name in the store (through a link, over a file outside it). With
// --decrypt --max-output such data goes to a capped stdout instead and no file
// is written.
void tst_integration::imitatePass_reencryptKeyListingWritesNoFile() {
#ifdef Q_OS_WIN
  QSKIP("POSIX symlink semantics; Windows junction handling differs");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(outsideDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  const QString subkey =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint);
  QVERIFY2(!subkey.isEmpty(), "the test key must have an encryption subkey");
  {
    // The key's own fingerprint: a line naming only its subkey is refused
    // since scan finding ANT-2026-ZQIJE21W, unless it ends in "!".
    QFile f(QDir::cleanPath(storeDir.path() + "/.gpg-id"));
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write((m_keyFingerprint + "\n").toUtf8());
  }

  ImitatePass pass;
  {
    AppSettings s = QtPassSettings::load();
    pass.init(s);
    pass.updateEnv();
  }

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("keep"), QStringLiteral("secret\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));
  const QString keepFile = QDir::cleanPath(storeDir.path() + "/keep.gpg");
  QVERIFY(!readFileBytes(keepFile).isEmpty());

  // OpenPGP data that is not encrypted: a bare literal data packet.
  const QString plain = QDir::cleanPath(outsideDir.path() + "/plain");
  {
    QFile f(plain);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("not a secret\n");
  }
  const QString literal = QDir::cleanPath(storeDir.path() + "/odd.gpg");
  QCOMPARE(runGpg(m_gnupgHome.path(),
                  {"--batch", "--yes", "--store", "--output", literal, plain}),
           0);
  // gpg writes "odd" by way of "odd.part": a file outside the store that a
  // link under that name points at must keep its content.
  const QString outside = QDir::cleanPath(outsideDir.path() + "/outside");
  {
    QFile f(outside);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("precious\n");
  }
  QVERIFY(QFile::link(outside, QDir::cleanPath(storeDir.path() + "/odd.part")));

  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.reencryptPath(storeDir.path());
    QVERIFY2(waitForSignal(endSpy, 60000), "endReencryptPath not emitted");
  }

  const QFileInfo written(QDir::cleanPath(storeDir.path() + "/odd"));
  QVERIFY2(!written.exists() && !written.isSymLink(),
           "gpg saved the unencrypted data next to the entry");
  QCOMPARE(readFileBytes(outside), QByteArray("precious\n"));
  // The real entry is still there and still for the key (re-encrypted to it
  // again: the list names the key, the file its subkey).
  QVERIFY(!readFileBytes(keepFile).isEmpty());
  const QStringList keepReaders = recipientKeyIds(m_gnupgHome.path(), keepFile);
  QVERIFY2(keepReaders == QStringList{subkey},
           qPrintable(keepReaders.join(',')));
#endif
}

/**
 * @brief Append @p line to the shared test gpg.conf for the lifetime of the
 * returned guard; the original file is restored when the guard goes out of
 * scope, so later tests see the plain configuration again.
 */
class GpgConfLine {
public:
  GpgConfLine(const QString &gnupgHome, const QString &line)
      : m_path(QDir::cleanPath(gnupgHome + "/gpg.conf")) {
    QFile f(m_path);
    if (!f.open(QIODevice::ReadOnly))
      return;
    m_original = f.readAll();
    f.close();
    // Atomic replacement: a short write must not leave gpg with a truncated
    // configuration, in this test or the ones after it.
    QSaveFile replacement(m_path);
    if (!replacement.open(QIODevice::WriteOnly))
      return;
    const QByteArray payload = m_original + line.toUtf8() + "\n";
    m_ok = replacement.write(payload) == payload.size() && replacement.commit();
  }
  ~GpgConfLine() {
    QSaveFile replacement(m_path);
    if (replacement.open(QIODevice::WriteOnly) &&
        replacement.write(m_original) == m_original.size()) {
      replacement.commit();
    }
  }
  GpgConfLine(const GpgConfLine &) = delete;
  auto operator=(const GpgConfLine &) -> GpgConfLine & = delete;
  auto ok() const -> bool { return m_ok; }

private:
  QString m_path;
  QByteArray m_original;
  bool m_ok = false;
};

/**
 * @brief A user's gpg.conf `encrypt-to` must not add a hidden recipient.
 *
 * With `encrypt-to <second key>` in gpg.conf, Insert() must still produce a
 * file encrypted only to the key listed in .gpg-id (negative), and that file
 * must still decrypt to the inserted content (positive). Without
 * --no-encrypt-to on the encrypt argv gpg would silently add the second key.
 */
void tst_integration::imitatePass_insertIgnoresGpgConfEncryptTo() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  GpgConfLine encryptTo(m_gnupgHome.path(),
                        QStringLiteral("encrypt-to ") + m_keyFingerprint2);
  QVERIFY2(encryptTo.ok(), "failed to add encrypt-to to gpg.conf");

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("hidden-recipient"), QStringLiteral("secret\n"),
              false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  const QString gpgFile =
      QDir::cleanPath(storeDir.path() + "/hidden-recipient.gpg");
  QVERIFY2(QFile::exists(gpgFile), "encrypted entry must exist after insert");

  const QString sub1 = encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint);
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY2(!sub1.isEmpty() && !sub2.isEmpty(),
           "both keys must have an encryption subkey");

  const QStringList ids = recipientKeyIds(m_gnupgHome.path(), gpgFile);
  QVERIFY2(ids.contains(sub1),
           qPrintable(QStringLiteral("entry must target the .gpg-id key, "
                                     "got: %1")
                          .arg(ids.join(','))));
  QVERIFY2(!ids.contains(sub2),
           qPrintable(QStringLiteral("gpg.conf encrypt-to must not add a "
                                     "recipient, got: %1")
                          .arg(ids.join(','))));

  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(QStringLiteral("hidden-recipient"));
  QVERIFY2(waitForSignal(showSpy), "finishedShow not emitted");
  QVERIFY2(showSpy[0][0].toString().contains(QStringLiteral("secret")),
           "entry must still decrypt to the inserted content");
}

/**
 * @brief Real `pass` exits 0 when gpg cannot re-encrypt an entry for the new
 *        recipients (here, one has no key in the keyring): QtPass reports a
 *        failure instead of finishedInit, which pushed the store as it was,
 *        also with gpg's messages in another language. A list it can encrypt
 *        to still finishes.
 */
void tst_integration::realPass_initThatCannotReencryptIsReported() {
  const QString passExe = findPass();
  if (passExe.isEmpty())
    QSKIP("pass not installed – skipping RealPass integration test");
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  {
    AppSettings s = QtPassSettings::load();
    s.passExecutable = passExe;
    s.gpgExecutable = m_gpgExe;
    QtPassSettings::save(s);
  }
  QtPassSettings::setUsePass(true);
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert("GNUPGHOME", m_gnupgHome.path());
  env.insert("PASSWORD_STORE_DIR", storeDir.path());
  {
    QProcess init;
    init.setProcessEnvironment(env);
    init.start(passExe, {"init", m_keyFingerprint, m_keyFingerprint2});
    QVERIFY(init.waitForFinished(15000) && init.exitCode() == 0);
    QProcess insert;
    insert.setProcessEnvironment(env);
    insert.start(passExe, {"insert", "-m", "entry"});
    QVERIFY(insert.waitForStarted());
    insert.write("secret\n");
    insert.closeWriteChannel();
    QVERIFY(insert.waitForFinished(15000) && insert.exitCode() == 0);
  }
  const QString gpgFile = QDir(storeDir.path()).filePath("entry.gpg");
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(recipientKeyIds(m_gnupgHome.path(), gpgFile).contains(sub2));

  RealPass pass;
  setupPass(pass);
  UserInfo kept;
  kept.key_id = m_keyFingerprint;
  kept.enabled = true;
  UserInfo absent;
  absent.key_id = QStringLiteral("0123456789ABCDEF0123456789ABCDEF01234567");
  absent.enabled = true;
  QSignalSpy inited(&pass, &Pass::finishedInit);
  QSignalSpy errors(&pass, &Pass::processErrorExit);
  QSignalSpy critical(&pass, &Pass::critical);
  pass.Init(storeDir.path(), {kept, absent});
  QVERIFY2(waitForSignal(errors, 30000), "the failure must be reported");
  QCOMPARE(inited.size(), 0);
  QCOMPARE(critical.size(), 1);
  // pass left the entry as it was: the removed key can still read it.
  QVERIFY(recipientKeyIds(m_gnupgHome.path(), gpgFile).contains(sub2));

  pass.Init(storeDir.path(), {kept});
  QVERIFY2(waitForSignal(inited, 30000), "a usable list still finishes");
  QCOMPARE(critical.size(), 1);
  QVERIFY(!recipientKeyIds(m_gnupgHome.path(), gpgFile).contains(sub2));

  // With a signing key pass verifies each .gpg-id with its own
  // --status-fd=1, after the --status-fd 2 QtPass adds: that must still
  // work, or every init would fail on a signed store.
  {
    AppSettings s = QtPassSettings::load();
    s.passSigningKey = m_keyFingerprint;
    QtPassSettings::save(s);
  }
  const auto unsign = qScopeGuard([] {
    AppSettings s = QtPassSettings::load();
    s.passSigningKey.clear();
    QtPassSettings::save(s);
  });
  RealPass signing;
  setupPass(signing);
  QSignalSpy signedInit(&signing, &Pass::finishedInit);
  QSignalSpy signedErrors(&signing, &Pass::processErrorExit);
  UserInfo both = kept;
  UserInfo second;
  second.key_id = m_keyFingerprint2;
  second.enabled = true;
  signing.Init(storeDir.path(), {both, second});
  QVERIFY2(waitForSignal(signedInit, 30000),
           qPrintable(signedErrors.isEmpty()
                          ? QStringLiteral("no finishedInit")
                          : signedErrors.first().at(1).toString()));
  QVERIFY(QFile::exists(QDir(storeDir.path()).filePath(".gpg-id.sig")));
  QVERIFY(recipientKeyIds(m_gnupgHome.path(), gpgFile).contains(sub2));
}

/**
 * @brief The same guarantee for the re-encryption path: rewriting a file for
 * the current .gpg-id must not pick up gpg.conf's `encrypt-to` recipient.
 */
void tst_integration::imitatePass_reencryptIgnoresGpgConfEncryptTo() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());

  // Start with both keys so the entry needs rewriting once key2 is dropped.
  auto writeGpgId = [&storeDir](const QStringList &fprs) -> bool {
    QFile f(QDir::cleanPath(storeDir.path() + "/.gpg-id"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
      return false;
    const QByteArray payload = (fprs.join('\n') + "\n").toUtf8();
    return f.write(payload) == payload.size();
  };
  QVERIFY(writeGpgId({m_keyFingerprint, m_keyFingerprint2}));

  ImitatePass pass;
  {
    AppSettings s = QtPassSettings::load();
    pass.init(s);
    pass.updateEnv();
  }

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("shrink"), QStringLiteral("secret\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));
  const QString gpgFile = QDir::cleanPath(storeDir.path() + "/shrink.gpg");
  QVERIFY(QFile::exists(gpgFile));

  const QString sub1 = encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint);
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY2(!sub1.isEmpty() && !sub2.isEmpty(),
           "both keys must have an encryption subkey");

  // Drop key2 from .gpg-id, but have gpg.conf try to sneak it back in.
  QVERIFY(writeGpgId({m_keyFingerprint}));
  GpgConfLine encryptTo(m_gnupgHome.path(),
                        QStringLiteral("encrypt-to ") + m_keyFingerprint2);
  QVERIFY2(encryptTo.ok(), "failed to add encrypt-to to gpg.conf");

  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.reencryptPath(storeDir.path());
    QVERIFY2(waitForSignal(endSpy, 60000), "endReencryptPath not emitted");
  }

  const QStringList after = recipientKeyIds(m_gnupgHome.path(), gpgFile);
  QVERIFY2(after.contains(sub1),
           qPrintable(QStringLiteral("re-encrypted entry must target the kept "
                                     "key, got: %1")
                          .arg(after.join(','))));
  QVERIFY2(!after.contains(sub2),
           qPrintable(QStringLiteral("gpg.conf encrypt-to must not re-add the "
                                     "removed recipient, got: %1")
                          .arg(after.join(','))));
}

void tst_integration::imitatePass_reencryptIncludesDotNamedEntries() {
  // An entry whose name starts with a dot (.env), or that sits in a hidden
  // folder (.stash), is re-encrypted with the rest, as `pass init` does; it
  // was left encrypted to the previous recipients. .git stays closed, as
  // pass prunes it.
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  const QDir store(storeDir.path());
  const auto writeGpgId = [&](const QString &fpr) {
    QFile f(store.filePath(".gpg-id"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
      return false;
    const QByteArray payload = (fpr + "\n").toUtf8();
    return f.write(payload) == payload.size();
  };
  QVERIFY(writeGpgId(m_keyFingerprint));
  QVERIFY(store.mkpath("team"));
  QVERIFY(store.mkpath(".stash"));
  QVERIFY(store.mkpath(".git"));

  ImitatePass pass;
  {
    AppSettings s = QtPassSettings::load();
    pass.init(s);
    pass.updateEnv();
  }
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  for (const QString &name : {QStringLiteral("plain"), QStringLiteral(".env"),
                              QStringLiteral("team/.secret")}) {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(name, QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  QVERIFY(QFile::copy(store.filePath("plain.gpg"),
                      store.filePath(".stash/kept.gpg")));
  QVERIFY(QFile::copy(store.filePath("plain.gpg"),
                      store.filePath(".git/kept.gpg")));

  QVERIFY(writeGpgId(m_keyFingerprint2));
  {
    // The list was edited by hand, so key2 would gain entries only key1
    // reads: the run names them and asks first (ANT-2026-SEN4VBBB), the
    // dot-named ones and the one in the hidden folder among them; .git is
    // not walked.
    QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.reencryptPath(storeDir.path());
    QVERIFY2(waitForSignal(endSpy, 60000), "endReencryptPath not emitted");
    QCOMPARE(unexpected.count(), 1);
    QStringList named = unexpected.first().at(1).toStringList();
    named.sort();
    QStringList expected{
        store.filePath(".env.gpg"), store.filePath("plain.gpg"),
        store.filePath(".stash/kept.gpg"), store.filePath("team/.secret.gpg")};
    expected.sort();
    QCOMPARE(named, expected);
    endSpy.clear();
    pass.reencryptAlso(storeDir.path(), named, QtPassSettings::load());
    QVERIFY2(waitForSignal(endSpy, 60000), "endReencryptPath not emitted");
  }

  const QString sub1 = encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint);
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(!sub1.isEmpty() && !sub2.isEmpty());
  for (const QString &name :
       {QStringLiteral("plain.gpg"), QStringLiteral(".env.gpg"),
        QStringLiteral("team/.secret.gpg"),
        QStringLiteral(".stash/kept.gpg")}) {
    const QStringList ids =
        recipientKeyIds(m_gnupgHome.path(), store.filePath(name));
    QVERIFY2(ids.contains(sub2) && !ids.contains(sub1),
             qPrintable(name + ": " + ids.join(',')));
  }
  const QStringList inGit =
      recipientKeyIds(m_gnupgHome.path(), store.filePath(".git/kept.gpg"));
  QVERIFY2(inGit.contains(sub1) && !inGit.contains(sub2),
           qPrintable(inGit.join(',')));
}

void tst_integration::imitatePass_reencryptPreservesPerFolderRecipients() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());

  // Root .gpg-id -> key1; a subfolder overrides it with key2.
  auto writeGpgId = [](const QString &dir, const QString &fpr) -> bool {
    QDir().mkpath(dir);
    QFile f(QDir::cleanPath(dir + "/.gpg-id"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
      return false;
    const QByteArray payload = (fpr + "\n").toUtf8();
    return f.write(payload) == payload.size();
  };
  QVERIFY(writeGpgId(storeDir.path(), m_keyFingerprint));
  const QString subDir = QDir::cleanPath(storeDir.path() + "/team");
  QVERIFY(writeGpgId(subDir, m_keyFingerprint2));

  ImitatePass pass;
  {
    AppSettings s = QtPassSettings::load();
    pass.init(s);
    pass.updateEnv();
  }

  // Insert one entry per folder; each is encrypted to its own .gpg-id.
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(QStringLiteral("rootentry"), QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(QStringLiteral("team/teamentry"), QStringLiteral("t\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }

  // Re-encrypt the whole tree. reencryptPath walks both folders; each file must
  // end up encrypted to ITS folder's recipients — a stale cached recipient list
  // would cross-encrypt one folder's entry to the other folder's key.
  // reencryptPath runs on a worker thread; wait for it to finish.
  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.reencryptPath(storeDir.path());
    QVERIFY2(waitForSignal(endSpy, 60000), "endReencryptPath not emitted");
  }

  const QString sub1 = encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint);
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(!sub1.isEmpty() && !sub2.isEmpty());

  const QStringList rootIds = recipientKeyIds(
      m_gnupgHome.path(), QDir::cleanPath(storeDir.path() + "/rootentry.gpg"));
  const QStringList teamIds = recipientKeyIds(
      m_gnupgHome.path(), QDir::cleanPath(subDir + "/teamentry.gpg"));

  QVERIFY2(
      rootIds.contains(sub1) && !rootIds.contains(sub2),
      qPrintable(QStringLiteral("root entry must target key1 only, got: %1")
                     .arg(rootIds.join(','))));
  QVERIFY2(
      teamIds.contains(sub2) && !teamIds.contains(sub1),
      qPrintable(QStringLiteral("team entry must target key2 only, got: %1")
                     .arg(teamIds.join(','))));
}

void tst_integration::imitatePass_signedGpgIdInitAndReencrypt() {
  // The `.gpg-id` signing feature has never run in CI because initTestCase()
  // clears passSigningKey. Exercise the happy path with a real signed store:
  // ImitatePass::Init writes and signs the recipients file, Insert() verifies
  // it, and re-encryption accepts the valid signature.
  RestorePassSigningKey restoreSigning;
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());

  ImitatePass pass;
  {
    AppSettings s = QtPassSettings::load();
    s.passSigningKey = m_keyFingerprint;
    s.useGit = false;
    pass.init(s);
    pass.updateEnv();
  }

  QSignalSpy criticalSpy(&pass, &Pass::critical);
  {
    // Init() writes and signs .gpg-id, then kicks off a re-encryption of the
    // (empty) store on the worker thread.
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.Init(storeDir.path() + QLatin1Char('/'),
              {enabledUser(m_keyFingerprint)});
    QVERIFY2(waitForSignal(endSpy, 60000), "Init re-encryption never finished");
  }
  QVERIFY2(QFile::exists(QDir::cleanPath(storeDir.path() + "/.gpg-id")),
           "Init must write .gpg-id");
  QVERIFY2(QFile::exists(QDir::cleanPath(storeDir.path() + "/.gpg-id.sig")),
           "Init must sign .gpg-id when a signing key is configured");
  QVERIFY2(criticalSpy.isEmpty(), "no critical expected on the signed path");

  // Insert verifies the signature before encrypting.
  {
    QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
    QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
    pass.Insert(QStringLiteral("signed"), QStringLiteral("secret\n"), false);
    QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));
  }
  QVERIFY2(criticalSpy.isEmpty(), "insert must not reject a valid signature");

  // Re-encrypt the entry; the still-valid signature must be accepted and the
  // content preserved.
  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.reencryptPath(storeDir.path());
    QVERIFY2(waitForSignal(endSpy, 60000), "re-encryption never finished");
  }
  QVERIFY2(criticalSpy.isEmpty(), "re-encryption must accept the signature");

  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(QStringLiteral("signed"));
  QVERIFY2(waitForSignal(showSpy), "finishedShow not emitted");
  QVERIFY2(showSpy[0][0].toString().contains("secret"),
           "content must survive the re-encryption");
}

void tst_integration::imitatePass_tamperedGpgIdSignatureAbortsReencrypt() {
  // Security regression: a store legitimately signed by key1 whose .gpg-id is
  // later rewritten to key2 WITHOUT re-signing must abort the re-encryption;
  // otherwise a tampered recipients file silently re-encrypts the whole store
  // to an attacker-chosen key.
  RestorePassSigningKey restoreSigning;
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());

  ImitatePass pass;
  {
    AppSettings s = QtPassSettings::load();
    s.passSigningKey = m_keyFingerprint;
    s.useGit = false;
    pass.init(s);
    pass.updateEnv();
  }

  // Legitimate setup: signed .gpg-id for key1 and one encrypted entry.
  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    QSignalSpy criticalSpy(&pass, &Pass::critical);
    pass.Init(storeDir.path() + QLatin1Char('/'),
              {enabledUser(m_keyFingerprint)});
    QVERIFY2(waitForSignal(endSpy, 60000), "Init re-encryption never finished");
    QVERIFY2(criticalSpy.isEmpty(), "clean setup must not complain");
  }
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("victim"), QStringLiteral("topsecret\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  const QString gpgFile = QDir::cleanPath(storeDir.path() + "/victim.gpg");
  const QString sub1 = encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint);
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(!sub1.isEmpty() && !sub2.isEmpty());
  QVERIFY2(recipientKeyIds(m_gnupgHome.path(), gpgFile).contains(sub1),
           "entry must be encrypted to key1 before the attack");

  // Attacker swaps the recipients to their own key, leaving the stale
  // signature in place.
  {
    QFile gpgId(QDir::cleanPath(storeDir.path() + "/.gpg-id"));
    QVERIFY(gpgId.open(QIODevice::WriteOnly | QIODevice::Text));
    const QByteArray payload = (m_keyFingerprint2 + "\n").toUtf8();
    QVERIFY(gpgId.write(payload) == payload.size());
  }

  QSignalSpy criticalSpy(&pass, &Pass::critical);
  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.reencryptPath(storeDir.path());
    QVERIFY2(waitForSignal(criticalSpy, 60000),
             "invalid signature must be surfaced");
    QVERIFY2(waitForSignal(endSpy, 60000), "run must still clean up");
  }
  // Any gpg hiccup emits critical and would also leave the entry on key1, so
  // pin the failure to the signature check itself.
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.at(0).at(0).toString(),
           QStringLiteral("Check .gpg-id file signature!"));
  const QString sigMsg = criticalSpy.at(0).at(1).toString();
  QVERIFY2(sigMsg.startsWith(QStringLiteral("Signature for ")) &&
               sigMsg.endsWith(QStringLiteral("/.gpg-id is invalid.")),
           qPrintable(
               QStringLiteral("unexpected critical message: %1").arg(sigMsg)));

  const QStringList ids = recipientKeyIds(m_gnupgHome.path(), gpgFile);
  QVERIFY2(ids.contains(sub1),
           qPrintable(QStringLiteral("victim entry must still target key1, "
                                     "got: %1")
                          .arg(ids.join(','))));
  QVERIFY2(!ids.contains(sub2),
           qPrintable(QStringLiteral("victim entry must NOT target the "
                                     "attacker key2, got: %1")
                          .arg(ids.join(','))));
}

void tst_integration::imitatePass_reencryptMixedFailuresReportedOnce() {
  // Failure-path coverage with real gpg: undecryptable files among valid ones
  // must not abort the run — the valid entries are still re-encrypted and ALL
  // failures are aggregated into ONE critical dialog.
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  {
    QFile gpgId(QDir::cleanPath(storeDir.path() + "/.gpg-id"));
    QVERIFY2(gpgId.open(QIODevice::WriteOnly | QIODevice::Text),
             "failed to open .gpg-id");
    const QByteArray payload = (m_keyFingerprint + "\n").toUtf8();
    QVERIFY2(gpgId.write(payload) == payload.size(), "failed to write .gpg-id");
  }

  ImitatePass pass;
  {
    AppSettings s = QtPassSettings::load();
    pass.init(s);
    pass.updateEnv();
  }

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("okentry"), QStringLiteral("secret\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  // Two undecryptable files, the second in a subfolder whose .gpg-id is
  // inherited from the store root.
  {
    QFile bogus(QDir::cleanPath(storeDir.path() + "/broken1.gpg"));
    QVERIFY(bogus.open(QIODevice::WriteOnly | QIODevice::Text));
    bogus.write("not a gpg ciphertext\n");
  }
  {
    QFile bogus(QDir::cleanPath(storeDir.path() + "/sub/broken2.gpg"));
    QVERIFY(QDir().mkpath(storeDir.path() + "/sub"));
    QVERIFY(bogus.open(QIODevice::WriteOnly | QIODevice::Text));
    bogus.write("also not encrypted\n");
  }

  QSignalSpy criticalSpy(&pass, &Pass::critical);
  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.reencryptPath(storeDir.path());
    QVERIFY2(waitForSignal(criticalSpy, 60000), "failures must be surfaced");
    QVERIFY2(waitForSignal(endSpy, 60000), "run must still finish");
  }

  QVERIFY2(criticalSpy.count() == 1,
           qPrintable(QStringLiteral("expected exactly 1 aggregated critical, "
                                     "got %1")
                          .arg(criticalSpy.count())));
  const QString msg = criticalSpy.at(0).at(1).toString();
  QVERIFY2(
      msg.contains(QStringLiteral("broken1.gpg")),
      qPrintable(QStringLiteral("dialog must name broken1.gpg: %1").arg(msg)));
  QVERIFY2(
      msg.contains(QStringLiteral("broken2.gpg")),
      qPrintable(QStringLiteral("dialog must name broken2.gpg: %1").arg(msg)));

  const QString sub1 = encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint);
  QVERIFY(!sub1.isEmpty());
  const QStringList okIds = recipientKeyIds(
      m_gnupgHome.path(), QDir::cleanPath(storeDir.path() + "/okentry.gpg"));
  QVERIFY2(okIds.contains(sub1),
           qPrintable(QStringLiteral("valid entry must still be re-encrypted "
                                     "to key1, got: %1")
                          .arg(okIds.join(','))));
}

void tst_integration::mainWindow_selectingEntryShowsDecryptedContent() {
  // Full GUI end-to-end: build a store with one real entry, construct the
  // MainWindow over it, click the entry in the tree, and verify the panel shows
  // the decrypted content — driving the real UI through real gpg.
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);
  {
    QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
    QSignalSpy errSpy(&pass, &Pass::processErrorExit);
    pass.Insert(QStringLiteral("guitest"),
                QStringLiteral("topsecret\nurl: gui.example.com\n"), false);
    QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(errSpy));
  }

  // Restore every globally-mutated setting on any exit path (including early
  // QVERIFY returns): this test changes passStore/usePass/gpgExecutable/
  // hideContent, all of which live in AppSettings.
  const AppSettings savedSettings = QtPassSettings::load();
  struct SettingsRestorer {
    AppSettings s;
    ~SettingsRestorer() {
      QtPassSettings::save(s);
      PassBackendFactory::invalidate();
    }
  } restorer{savedSettings};

  // Point QtPassSettings at the store in gpg mode and pre-set the gpg path so
  // the constructor does not open the blocking config dialog. hideContent (not
  // hidePassword) is what passShowHandler() checks before rendering the panel.
  QtPassSettings::setPassStore(storeDir.path());
  QtPassSettings::setUsePass(false);
  {
    AppSettings s = QtPassSettings::load();
    s.gpgExecutable = m_gpgExe;
    s.hideContent = false;
    s.hidePassword = false;
    QtPassSettings::save(s);
  }
  PassBackendFactory::invalidate();

  MainWindow w;
  w.show();
  QVERIFY2(QTest::qWaitForWindowExposed(&w),
           "MainWindow should become exposed");

  auto *tree = w.findChild<QTreeView *>(QStringLiteral("treeView"));
  QVERIFY2(tree != nullptr, "treeView must exist");

  // QFileSystemModel loads asynchronously; wait until our entry appears, then
  // capture its index.
  QModelIndex entryIdx;
  auto findEntry = [&]() -> bool {
    QAbstractItemModel *m = tree->model();
    const QModelIndex root = tree->rootIndex();
    for (int r = 0; r < m->rowCount(root); ++r) {
      const QModelIndex idx = m->index(r, 0, root);
      if (m->data(idx).toString() == QStringLiteral("guitest")) {
        entryIdx = idx;
        return true;
      }
    }
    return false;
  };
  QTRY_VERIFY_WITH_TIMEOUT(findEntry(), 10000);
  QVERIFY(entryIdx.isValid());

  // Click the entry in the tree.
  tree->scrollTo(entryIdx);
  const QRect rect = tree->visualRect(entryIdx);
  QVERIFY2(rect.isValid() && !rect.isEmpty(), "entry must have a visible rect");
  QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier,
                    rect.center());

  // The decrypted "url" field should render in the display panel (a
  // QTextBrowser); the show is asynchronous so poll for it.
  auto panelHasUrl = [&]() -> bool {
    const auto browsers = w.findChildren<QTextBrowser *>();
    for (auto *b : browsers) {
      if (b->toPlainText().contains(QStringLiteral("gui.example.com"))) {
        return true;
      }
    }
    return false;
  };
  QTRY_VERIFY_WITH_TIMEOUT(panelHasUrl(), 15000);
}

void tst_integration::mainWindow_editEntryThroughModalDialogUpdatesContent() {
  // GUI end-to-end for the modal edit flow: double-click an entry, let the
  // modal PasswordDialog load its decrypted content, change the password,
  // accept, and confirm the store entry was rewritten.
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);
  {
    QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
    QSignalSpy errSpy(&pass, &Pass::processErrorExit);
    pass.Insert(QStringLiteral("editme"),
                QStringLiteral("oldpass\nurl: keep.example.com\n"), false);
    QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(errSpy));
  }

  const AppSettings savedSettings = QtPassSettings::load();
  struct SettingsRestorer {
    AppSettings s;
    ~SettingsRestorer() {
      QtPassSettings::save(s);
      PassBackendFactory::invalidate();
    }
  } restorer{savedSettings};

  QtPassSettings::setPassStore(storeDir.path());
  QtPassSettings::setUsePass(false);
  {
    AppSettings s = QtPassSettings::load();
    s.gpgExecutable = m_gpgExe;
    s.hideContent = false;
    s.hidePassword = false;
    QtPassSettings::save(s);
  }
  PassBackendFactory::invalidate();

  MainWindow w;
  w.show();
  QVERIFY2(QTest::qWaitForWindowExposed(&w), "MainWindow should be exposed");

  auto *tree = w.findChild<QTreeView *>(QStringLiteral("treeView"));
  QVERIFY2(tree != nullptr, "treeView must exist");

  QModelIndex entryIdx;
  auto findEntry = [&]() -> bool {
    QAbstractItemModel *m = tree->model();
    const QModelIndex root = tree->rootIndex();
    for (int r = 0; r < m->rowCount(root); ++r) {
      const QModelIndex idx = m->index(r, 0, root);
      if (m->data(idx).toString() == QStringLiteral("editme")) {
        entryIdx = idx;
        return true;
      }
    }
    return false;
  };
  QTRY_VERIFY_WITH_TIMEOUT(findEntry(), 10000);
  QVERIFY(entryIdx.isValid());

  Pass *backend = QtPassSettings::getPass();
  QSignalSpy editInsertSpy(backend, &Pass::finishedInsert);
  QSignalSpy editErrSpy(backend, &Pass::processErrorExit);

  // Drive the modal PasswordDialog once its decrypted content has loaded: set a
  // new password and accept. The attempts guard rejects the dialog so the test
  // can never hang if the content never arrives.
  bool driven = false;
  int attempts = 0;
  QTimer poker;
  poker.setInterval(50);
  QObject::connect(&poker, &QTimer::timeout, [&]() {
    auto *dlg =
        qobject_cast<PasswordDialog *>(QApplication::activeModalWidget());
    if (dlg == nullptr)
      return;
    auto *pw = dlg->findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
    if (pw == nullptr)
      return;
    if (pw->text().isEmpty()) { // wait for the asynchronous Show to populate it
      if (++attempts > 200) {
        poker.stop();
        dlg->reject();
      }
      return;
    }
    pw->setText(QStringLiteral("newpass"));
    auto *box = dlg->findChild<QDialogButtonBox *>(QStringLiteral("buttonBox"));
    if (box != nullptr) {
      box->button(QDialogButtonBox::Ok)->click();
    } else {
      dlg->accept();
    }
    driven = true;
    poker.stop();
  });
  poker.start();

  // on_treeView_doubleClicked() checks the tree's *current* index before
  // editing, so select the entry first.
  tree->setCurrentIndex(entryIdx);

  // Double-click -> editPassword() -> modal exec(); the poker drives it. Direct
  // connection so this blocks in the modal loop until the dialog closes.
  QVERIFY(QMetaObject::invokeMethod(&w, "on_treeView_doubleClicked",
                                    Qt::DirectConnection,
                                    Q_ARG(QModelIndex, entryIdx)));
  QVERIFY2(driven,
           "the modal edit dialog should have been driven and accepted");

  // The accept triggers an overwrite Insert (asynchronous).
  QVERIFY2(waitForSignal(editInsertSpy), gpgInsertErrorMsg(editErrSpy));

  // Re-show and confirm the change stuck.
  QSignalSpy showSpy(backend, &Pass::finishedShow);
  backend->Show(QStringLiteral("editme"));
  QVERIFY2(waitForSignal(showSpy), "finishedShow after edit");
  const QString shown = showSpy[0][0].toString();
  QVERIFY2(shown.contains("newpass"),
           "edited entry must contain the new password");
  QVERIFY2(!shown.contains("oldpass"),
           "edited entry must not contain the old password");
}

// ---------------------------------------------------------------------------
// RealPass tests
// ---------------------------------------------------------------------------

void tst_integration::realPass_insertAndShow() {
  const QString passExe = findPass();
  if (passExe.isEmpty())
    QSKIP("pass not installed – skipping RealPass integration test");

  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());

  QtPassSettings::setPassStore(storeDir.path());
  {
    AppSettings s = QtPassSettings::load();
    s.passExecutable = passExe;
    s.gpgExecutable = m_gpgExe;
    QtPassSettings::save(s);
  }
  QtPassSettings::setUsePass(true);

  // Initialise the store via `pass init`.
  QProcess initProc;
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert("GNUPGHOME", m_gnupgHome.path());
  env.insert("PASSWORD_STORE_DIR", storeDir.path());
  initProc.setProcessEnvironment(env);
  initProc.start(passExe, {"init", m_keyFingerprint});
  QVERIFY2(initProc.waitForFinished(15000), "pass init timed out");
  QVERIFY2(initProc.exitCode() == 0, "pass init should succeed");

  RealPass pass;
  setupPass(pass);

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("realtest"),
              QStringLiteral("realpassword\nurl: example.com\n"), false);
  QVERIFY2(waitForSignal(insertSpy, 20000), gpgInsertErrorMsg(insertErrorSpy));

  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(QStringLiteral("realtest"));
  QVERIFY2(waitForSignal(showSpy, 20000), "RealPass finishedShow not emitted");
  QVERIFY2(showSpy[0][0].toString().contains("realpassword"),
           "RealPass show should return inserted content");

  QtPassSettings::setUsePass(false);
}

/**
 * @brief pass exits 0 whatever its `git add` did: an entry a pushed
 *        .gitignore matches is saved but never committed, so it is not
 *        pushed and a pull can overwrite it. QtPass says so; an entry Git
 *        records gets no such message.
 */
void tst_integration::realPass_unrecordedEntryIsReported() {
  const QString passExe = findPass();
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (passExe.isEmpty() || gitExe.isEmpty())
    QSKIP("pass or git not installed");
  RestoreUseGit restoreUseGit;
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QString setUp = initRealPassGitStore(storeDir.path(), passExe, gitExe);
  QVERIFY2(setUp.isEmpty(), qPrintable(setUp));
  QFile ignore(QDir(storeDir.path()).filePath(".gitignore"));
  QVERIFY(ignore.open(QIODevice::WriteOnly));
  ignore.write("ignored.gpg\n");
  ignore.close();
  QVERIFY(runGit(storeDir.path(), gitExe, {"add", ".gitignore"}));
  QVERIFY(runGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "ignore"}));

  RealPass pass;
  setupPass(pass);
  QSignalSpy inserted(&pass, &Pass::finishedInsert);
  QSignalSpy errors(&pass, &Pass::processErrorExit);
  QSignalSpy critical(&pass, &Pass::critical);
  pass.Insert(QStringLiteral("recorded"), QStringLiteral("one\n"), false);
  QVERIFY2(waitForSignal(inserted, 20000), gpgInsertErrorMsg(errors));
  QCOMPARE(critical.size(), 0);

  inserted.clear();
  pass.Insert(QStringLiteral("ignored"), QStringLiteral("two\n"), false);
  QVERIFY2(waitForSignal(inserted, 20000), gpgInsertErrorMsg(errors));
  QCOMPARE(critical.size(), 1);
  QVERIFY2(critical.first().at(0).toString().contains("not committed"),
           qPrintable(critical.first().at(0).toString()));
  QVERIFY2(critical.first().at(1).toString().contains("ignored.gpg"),
           qPrintable(critical.first().at(1).toString()));
  QtPassSettings::setUsePass(false);
}

/**
 * @brief pass init commits its whole folder with `git add`: a plaintext
 *        file lying in the store, which Git does not track, was committed
 *        and pushed with the new recipients. Init is refused while it is
 *        there, and goes ahead once Git ignores it.
 */
void tst_integration::realPass_initRefusesUnrecordedFiles() {
  const QString passExe = findPass();
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (passExe.isEmpty() || gitExe.isEmpty())
    QSKIP("pass or git not installed");
  RestoreUseGit restoreUseGit;
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QString setUp = initRealPassGitStore(storeDir.path(), passExe, gitExe);
  QVERIFY2(setUp.isEmpty(), qPrintable(setUp));
  QFile notes(QDir(storeDir.path()).filePath("notes.txt"));
  QVERIFY(notes.open(QIODevice::WriteOnly));
  notes.write("plaintext export\n");
  notes.close();

  RealPass pass;
  setupPass(pass);
  UserInfo user;
  user.key_id = m_keyFingerprint;
  user.enabled = true;
  QSignalSpy inited(&pass, &Pass::finishedInit);
  QSignalSpy errors(&pass, &Pass::processErrorExit);
  QSignalSpy critical(&pass, &Pass::critical);
  pass.Init(storeDir.path(), {user});
  QCOMPARE(errors.size(), 1);
  QCOMPARE(critical.size(), 1);
  QVERIFY2(critical.first().at(1).toString().contains("notes.txt"),
           qPrintable(critical.first().at(1).toString()));
  QVERIFY2(!critical.first().at(1).toString().contains("Finder"),
           "no file manager hint for a file of the user's own");
  QString tracked;
  QVERIFY(runGit(storeDir.path(), gitExe, {"ls-files"}, &tracked));
  QVERIFY2(!tracked.contains("notes.txt"), qPrintable(tracked));

  // A folder that moves brings what lies in it along: pass mv stages the
  // new path whole.
  const QDir store(storeDir.path());
  QVERIFY(store.mkpath("team"));
  QFile exported(store.filePath("team/export.csv"));
  QVERIFY(exported.open(QIODevice::WriteOnly));
  exported.write("plaintext\n");
  exported.close();
  critical.clear();
  pass.Move(store.filePath("team"), store.filePath("moved"), false);
  QCOMPARE(critical.size(), 1);
  QVERIFY2(critical.first().at(1).toString().contains("team/export.csv"),
           qPrintable(critical.first().at(1).toString()));
  QVERIFY2(store.exists("team/export.csv"), "nothing was moved");
  QVERIFY(QDir(store.filePath("team")).removeRecursively());

  // Ignored, it is not pass's to commit.
  QFile ignore(QDir(storeDir.path()).filePath(".gitignore"));
  QVERIFY(ignore.open(QIODevice::WriteOnly));
  ignore.write("notes.txt\n");
  ignore.close();
  QVERIFY(runGit(storeDir.path(), gitExe, {"add", ".gitignore"}));
  QVERIFY(runGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "ignore"}));
  critical.clear();
  pass.Init(storeDir.path(), {user});
  QVERIFY2(waitForSignal(inited, 30000), "init goes ahead once ignored");
  QCOMPARE(critical.size(), 0);
  QVERIFY(runGit(storeDir.path(), gitExe, {"ls-files"}, &tracked));
  QVERIFY2(!tracked.contains("notes.txt"), qPrintable(tracked));
  QtPassSettings::setUsePass(false);
}

/**
 * @brief pass commits the whole index, not only the folder it staged: a
 *        file staged anywhere stops an init of another folder, and an
 *        insert. A file Git ignores only at its old place
 *        (`/team/export.csv`) would be committed where a move or copy puts
 *        it: refused too.
 */
/**
 * @brief pass commits an entry in the repository nearest its folder, and a
 *        folder may hold one of its own: what is staged there is checked,
 *        not the store's index. A file renamed in the work tree (an
 *        intent-to-add file) is not taken for a staged change.
 */
void tst_integration::realPass_checksTheRepositoryPassCommitsIn() {
  const QString passExe = findPass();
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (passExe.isEmpty() || gitExe.isEmpty())
    QSKIP("pass or git not installed");
  RestoreUseGit restoreUseGit;
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QString setUp = initRealPassGitStore(storeDir.path(), passExe, gitExe);
  QVERIFY2(setUp.isEmpty(), qPrintable(setUp));
  QDir store(storeDir.path());

  // A tracked file whose name has a space third, renamed in the work tree:
  // status lists the old name after the new one.
  QFile notes(store.filePath("ab notes.txt"));
  QVERIFY(notes.open(QIODevice::WriteOnly));
  notes.write("tracked\n");
  notes.close();
  QVERIFY(runGit(storeDir.path(), gitExe, {"add", "ab notes.txt"}));
  QVERIFY(runGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "notes"}));
  // Whatever the user's own Git configuration says.
  QVERIFY(
      runGit(storeDir.path(), gitExe, {"config", "status.renames", "true"}));
  QVERIFY(store.rename("ab notes.txt", "renamed.txt"));
  QVERIFY(runGit(storeDir.path(), gitExe,
                 {"add", "--intent-to-add", "renamed.txt"}));
  QString status;
  QVERIFY(runGit(storeDir.path(), gitExe, {"status", "--porcelain"}, &status));
  QVERIFY2(status.startsWith(" R "), qPrintable(status));

  RealPass pass;
  setupPass(pass);
  QSignalSpy inserted(&pass, &Pass::finishedInsert);
  QSignalSpy errors(&pass, &Pass::processErrorExit);
  QSignalSpy critical(&pass, &Pass::critical);
  pass.Insert(QStringLiteral("entry"), QStringLiteral("one\n"), false);
  QVERIFY2(waitForSignal(inserted, 20000), gpgInsertErrorMsg(errors));
  QCOMPARE(critical.size(), 0);

  // A folder with a repository of its own, an entry committed there, then
  // something staged.
  QVERIFY(store.mkpath("team"));
  QVERIFY(initGitRepo(store.filePath("team"), gitExe));
  inserted.clear();
  pass.Insert(QStringLiteral("team/kept"), QStringLiteral("kept\n"), false);
  QVERIFY2(waitForSignal(inserted, 20000), gpgInsertErrorMsg(errors));
  QCOMPARE(critical.size(), 0);
  QFile secret(store.filePath("team/secret.txt"));
  QVERIFY(secret.open(QIODevice::WriteOnly));
  secret.write("plaintext\n");
  secret.close();
  QVERIFY(runGit(store.filePath("team"), gitExe, {"add", "secret.txt"}));
  pass.Insert(QStringLiteral("team/entry"), QStringLiteral("two\n"), false);
  QCOMPARE(critical.size(), 1);
  QVERIFY2(critical.first().at(1).toString().contains("team/secret.txt"),
           qPrintable(critical.first().at(1).toString()));
  QVERIFY2(!store.exists("team/entry.gpg"), "the insert did not run");

  // pass copies and commits where the copy lands: what is staged where the
  // original lies does not go along.
  QSignalSpy copied(&pass, &Pass::finishedCopy);
  critical.clear();
  pass.Copy(store.filePath("team/kept.gpg"), store.filePath("copied.gpg"),
            false);
  QVERIFY2(waitForSignal(copied, 20000), gpgInsertErrorMsg(errors));
  QCOMPARE(critical.size(), 0);
  QString committed;
  QVERIFY(runGit(storeDir.path(), gitExe,
                 {"ls-tree", "--name-only", "HEAD", "copied.gpg"}, &committed));
  QCOMPARE(committed.trimmed(), QStringLiteral("copied.gpg"));
  QString stagedThere;
  QVERIFY(runGit(store.filePath("team"), gitExe,
                 {"diff", "--cached", "--name-only"}, &stagedThere));
  QCOMPARE(stagedThere.trimmed(), QStringLiteral("secret.txt"));
  // A move commits the removal where the original was too, with whatever
  // is staged there.
  pass.Move(store.filePath("team/kept.gpg"), store.filePath("moved.gpg"),
            false);
  QCOMPARE(critical.size(), 1);
  QVERIFY2(critical.first().at(1).toString().contains("team/secret.txt"),
           qPrintable(critical.first().at(1).toString()));
  QVERIFY2(store.exists("team/kept.gpg"), "nothing was moved");

  // A folder whose name starts with two dots is a folder, not a step up.
  QVERIFY(store.mkpath("..team"));
  QVERIFY(initGitRepo(store.filePath("..team"), gitExe));
  QFile dotted(store.filePath("..team/secret.txt"));
  QVERIFY(dotted.open(QIODevice::WriteOnly));
  dotted.write("plaintext\n");
  dotted.close();
  QVERIFY(runGit(store.filePath("..team"), gitExe, {"add", "secret.txt"}));
  critical.clear();
  pass.Insert(QStringLiteral("..team/entry"), QStringLiteral("two\n"), false);
  QCOMPARE(critical.size(), 1);
  QVERIFY2(critical.first().at(1).toString().contains("..team/secret.txt"),
           qPrintable(critical.first().at(1).toString()));

  // The store's own repository has nothing staged: an entry there goes in.
  inserted.clear();
  critical.clear();
  pass.Insert(QStringLiteral("other"), QStringLiteral("three\n"), false);
  QVERIFY2(waitForSignal(inserted, 20000), gpgInsertErrorMsg(errors));
  QCOMPARE(critical.size(), 0);
  QtPassSettings::setUsePass(false);
}

/**
 * @brief Finder and Explorer leave .DS_Store and Thumbs.db in folders they
 *        open, and those refuse a move as any file Git has not recorded.
 *        The message says which .gitignore lines keep them out, and with
 *        those lines committed the move goes ahead.
 */
void tst_integration::realPass_fileManagerFilesGetAHint() {
  const QString passExe = findPass();
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (passExe.isEmpty() || gitExe.isEmpty())
    QSKIP("pass or git not installed");
  RestoreUseGit restoreUseGit;
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QString setUp = initRealPassGitStore(storeDir.path(), passExe, gitExe);
  QVERIFY2(setUp.isEmpty(), qPrintable(setUp));
  const QDir store(storeDir.path());
  // Whatever the user's own ignore rules say.
  QTemporaryDir noRules;
  QVERIFY(noRules.isValid());
  const QString noExcludes = noRules.filePath("none");
  QVERIFY(runGit(storeDir.path(), gitExe,
                 {"config", "core.excludesFile", noExcludes}));
  QVERIFY(store.mkpath("team/sub"));
  for (const QString &name :
       {QStringLiteral("team/sub/Thumbs.db"), QStringLiteral("team/.DS_Store"),
        QStringLiteral("team/sub/.DS_Store")}) {
    QFile file(store.filePath(name));
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("file manager\n");
    file.close();
  }

  RealPass pass;
  setupPass(pass);
  QSignalSpy moved(&pass, &Pass::finishedMove);
  QSignalSpy errors(&pass, &Pass::processErrorExit);
  QSignalSpy critical(&pass, &Pass::critical);
  pass.Move(store.filePath("team"), store.filePath("moved"), false);
  QCOMPARE(critical.size(), 1);
  const QString why = critical.first().at(1).toString();
  QVERIFY2(why.contains("Finder"), qPrintable(why));
  // The lines to add, in a fixed order, and only the ones found.
  QVERIFY2(why.endsWith(":\n\n.gitignore:\n.DS_Store\nThumbs.db"),
           qPrintable(why));
  QVERIFY2(store.exists("team/.DS_Store"), "nothing was moved");

  QFile ignore(store.filePath(".gitignore"));
  QVERIFY(ignore.open(QIODevice::WriteOnly));
  ignore.write(".DS_Store\nThumbs.db\n");
  ignore.close();
  QVERIFY(runGit(storeDir.path(), gitExe, {"add", ".gitignore"}));
  QVERIFY(runGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "ignore"}));
  critical.clear();
  pass.Move(store.filePath("team"), store.filePath("moved"), false);
  QVERIFY2(waitForSignal(moved, 20000), gpgInsertErrorMsg(errors));
  QCOMPARE(critical.size(), 0);
  QVERIFY(store.exists("moved/.DS_Store"));
  QString tracked;
  QVERIFY(runGit(storeDir.path(), gitExe, {"ls-files"}, &tracked));
  QVERIFY2(!tracked.contains(".DS_Store") && !tracked.contains("Thumbs.db"),
           qPrintable(tracked));

  // One Git already tracks: a rule does not untrack it, so no hint.
  QVERIFY(store.mkpath("tracked"));
  QFile kept(store.filePath("tracked/.DS_Store"));
  QVERIFY(kept.open(QIODevice::WriteOnly));
  kept.write("one\n");
  kept.close();
  QVERIFY(runGit(storeDir.path(), gitExe, {"add", "-f", "tracked/.DS_Store"}));
  QVERIFY(runGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "tracked"}));
  QVERIFY(kept.open(QIODevice::Append));
  kept.write("two\n");
  kept.close();
  critical.clear();
  pass.Move(store.filePath("tracked"), store.filePath("moved2"), false);
  QCOMPARE(critical.size(), 1);
  QVERIFY2(critical.first().at(1).toString().contains("tracked/.DS_Store"),
           qPrintable(critical.first().at(1).toString()));
  QVERIFY2(!critical.first().at(1).toString().contains("Finder"),
           qPrintable(critical.first().at(1).toString()));

  // A folder with a repository of its own reads its own .gitignore: the
  // hint names that one.
  QVERIFY(store.mkpath("other"));
  QVERIFY(initGitRepo(store.filePath("other"), gitExe));
  QVERIFY(runGit(store.filePath("other"), gitExe,
                 {"config", "core.excludesFile", noExcludes}));
  QFile otherFile(store.filePath("other/.DS_Store"));
  QVERIFY(otherFile.open(QIODevice::WriteOnly));
  otherFile.write("file manager\n");
  otherFile.close();
  critical.clear();
  pass.Move(store.filePath("other"), store.filePath("moved3"), false);
  QCOMPARE(critical.size(), 1);
  QVERIFY2(critical.first().at(1).toString().endsWith(
               ":\n\nother/.gitignore:\n.DS_Store"),
           qPrintable(critical.first().at(1).toString()));

  // A folder moved into one of another repository. The destination is the
  // path it is to have: the folder alone is refused, as pass would enter
  // it. With its own name added, pass stages that path alone, so the hint
  // is for what the moved folder holds, not for the file manager's file
  // beside where it lands.
  QVERIFY(store.mkpath("other/in"));
  QFile dolphin(store.filePath("other/in/.directory"));
  QVERIFY(dolphin.open(QIODevice::WriteOnly));
  dolphin.write("file manager\n");
  dolphin.close();
  QVERIFY(store.mkpath("fresh"));
  QFile finder(store.filePath("fresh/desktop.ini"));
  QVERIFY(finder.open(QIODevice::WriteOnly));
  finder.write("file manager\n");
  finder.close();
  critical.clear();
  pass.Move(store.filePath("fresh"), store.filePath("other/in"), false);
  QCOMPARE(critical.size(), 1);
  QCOMPARE(critical.first().at(0).toString(), QStringLiteral("Not moved"));
  QVERIFY2(critical.first().at(1).toString().contains(
               QDir::toNativeSeparators(store.filePath("other/in")) +
               " already exists, and pass would put this inside it"),
           qPrintable(critical.first().at(1).toString()));
  QVERIFY2(store.exists("fresh/desktop.ini") && !store.exists("other/in/fresh"),
           "nothing was moved");
  critical.clear();
  pass.Move(store.filePath("fresh"), store.filePath("other/in/fresh"), false);
  QCOMPARE(critical.size(), 1);
  QVERIFY2(critical.first().at(1).toString().endsWith(
               ":\n\n.gitignore:\ndesktop.ini"),
           qPrintable(critical.first().at(1).toString()));
  QVERIFY2(!critical.first().at(1).toString().contains(".directory"),
           qPrintable(critical.first().at(1).toString()));
  QVERIFY2(store.exists("fresh/desktop.ini") && !store.exists("other/in/fresh"),
           "nothing was moved");
  QtPassSettings::setUsePass(false);
}

void tst_integration::realPass_refusesStagedAndUnignoredFiles() {
  const QString passExe = findPass();
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (passExe.isEmpty() || gitExe.isEmpty())
    QSKIP("pass or git not installed");
  RestoreUseGit restoreUseGit;
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QString setUp = initRealPassGitStore(storeDir.path(), passExe, gitExe);
  QVERIFY2(setUp.isEmpty(), qPrintable(setUp));
  QDir store(storeDir.path());
  QVERIFY(store.mkpath("team"));
  QFile staged(store.filePath("staged.txt"));
  QVERIFY(staged.open(QIODevice::WriteOnly));
  staged.write("plaintext\n");
  staged.close();
  QVERIFY(runGit(storeDir.path(), gitExe, {"add", "staged.txt"}));

  RealPass pass;
  setupPass(pass);
  UserInfo user;
  user.key_id = m_keyFingerprint;
  user.enabled = true;
  QSignalSpy critical(&pass, &Pass::critical);
  pass.Init(store.filePath("team"), {user});
  QCOMPARE(critical.size(), 1);
  QVERIFY2(critical.first().at(1).toString().contains("staged.txt"),
           qPrintable(critical.first().at(1).toString()));
  critical.clear();
  pass.Insert(QStringLiteral("entry"), QStringLiteral("one\n"), false);
  QCOMPARE(critical.size(), 1);
  QVERIFY2(critical.first().at(1).toString().contains("staged.txt"),
           qPrintable(critical.first().at(1).toString()));
  QVERIFY2(!store.exists("entry.gpg"), "the insert did not run");
  QVERIFY(
      runGit(storeDir.path(), gitExe, {"rm", "-q", "--cached", "staged.txt"}));
  QVERIFY(store.remove("staged.txt"));

  QFile ignore(store.filePath(".gitignore"));
  QVERIFY(ignore.open(QIODevice::WriteOnly));
  ignore.write("/team/export.csv\n/other/export.csv\n");
  ignore.close();
  QVERIFY(runGit(storeDir.path(), gitExe, {"add", ".gitignore"}));
  QVERIFY(runGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "ignore"}));
  QFile exported(store.filePath("team/export.csv"));
  QVERIFY(exported.open(QIODevice::WriteOnly));
  exported.write("plaintext\n");
  exported.close();
  for (const bool copy : {false, true}) {
    critical.clear();
    if (copy)
      pass.Copy(store.filePath("team"), store.filePath("renamed"), false);
    else
      pass.Move(store.filePath("team"), store.filePath("renamed"), false);
    QCOMPARE(critical.size(), 1);
    QVERIFY2(critical.first().at(1).toString().contains("renamed/export.csv"),
             qPrintable(critical.first().at(1).toString()));
    QVERIFY2(!store.exists("renamed"), "nothing was moved or copied");
  }
  // Where a rule ignores it at the new place too, the copy goes ahead and
  // the copied export stays out of Git.
  QVERIFY(ignore.open(QIODevice::Append));
  ignore.write("/kept/export.csv\n");
  ignore.close();
  QVERIFY(runGit(storeDir.path(), gitExe, {"add", ".gitignore"}));
  QVERIFY(runGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "keep"}));
  QVERIFY(runGit(storeDir.path(), gitExe,
                 {"check-ignore", "-q", "kept/export.csv"}));
  QSignalSpy copied(&pass, &Pass::finishedCopy);
  QSignalSpy errors(&pass, &Pass::processErrorExit);
  critical.clear();
  pass.Copy(store.filePath("team"), store.filePath("kept"), false);
  QVERIFY2(waitForSignal(copied, 20000), gpgInsertErrorMsg(errors));
  QCOMPARE(critical.size(), 0);
  QVERIFY(store.exists("kept/export.csv"));
  QString tracked;
  QVERIFY(runGit(storeDir.path(), gitExe, {"ls-files"}, &tracked));
  QVERIFY2(!tracked.contains("export.csv"), qPrintable(tracked));
  // A name starting with ':' is a name: ":kept" is not "kept".
  critical.clear();
  // Joined by hand: QDir takes ":kept" for a resource path.
  pass.Copy(store.filePath("team"), storeDir.path() + "/:kept", false);
  QCOMPARE(critical.size(), 1);
  QVERIFY2(critical.first().at(1).toString().contains(":kept/export.csv"),
           qPrintable(critical.first().at(1).toString()));
  QVERIFY2(!QFileInfo::exists(storeDir.path() + "/:kept"),
           "nothing was copied");
  // So does one where the folder's own .gitignore ignores it: the rule
  // goes along.
  QVERIFY(store.mkpath("carry"));
  QFile carryIgnore(store.filePath("carry/.gitignore"));
  QVERIFY(carryIgnore.open(QIODevice::WriteOnly));
  carryIgnore.write("/export.csv\n");
  carryIgnore.close();
  QVERIFY(QFile::copy(store.filePath("team/export.csv"),
                      store.filePath("carry/export.csv")));
  QVERIFY(runGit(storeDir.path(), gitExe, {"add", "carry/.gitignore"}));
  QVERIFY(runGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "carry"}));
  critical.clear();
  copied.clear();
  pass.Copy(store.filePath("carry"), store.filePath("carried"), false);
  QVERIFY2(waitForSignal(copied, 20000), gpgInsertErrorMsg(errors));
  QCOMPARE(critical.size(), 0);
  QVERIFY(store.exists("carried/export.csv"));
  QVERIFY(runGit(storeDir.path(), gitExe, {"ls-files"}, &tracked));
  QVERIFY2(!tracked.contains("export.csv"), qPrintable(tracked));
  // Into a folder that already holds one of its name: cp -r would merge
  // the two, and a rule waiting deeper in it could undo the one that comes
  // along. Refused before that, as anything already where pass writes is:
  // the folder alone as the destination, which pass would enter, and the
  // path the copy is to have in it.
  QVERIFY(store.mkpath("into/carry"));
  QFile readme(store.filePath("into/carry/readme"));
  QVERIFY(readme.open(QIODevice::WriteOnly));
  readme.write("here\n");
  readme.close();
  QVERIFY(runGit(storeDir.path(), gitExe, {"add", "into"}));
  QVERIFY(runGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "into"}));
  pass.Copy(store.filePath("carry"), store.filePath("into"), false);
  QCOMPARE(critical.size(), 1);
  QCOMPARE(critical.first().at(0).toString(), QStringLiteral("Not copied"));
  QVERIFY2(critical.first().at(1).toString().contains(
               QDir::toNativeSeparators(store.filePath("into")) +
               " already exists, and pass would put this inside it"),
           qPrintable(critical.first().at(1).toString()));
  QVERIFY2(!store.exists("into/carry/export.csv"), "nothing was copied");
  critical.clear();
  pass.Copy(store.filePath("carry"), store.filePath("into/carry"), false);
  QCOMPARE(critical.size(), 1);
  QCOMPARE(critical.first().at(0).toString(), QStringLiteral("Not copied"));
  QVERIFY2(critical.first().at(1).toString().contains(
               QDir::toNativeSeparators(store.filePath("into/carry")) +
               " already exists"),
           qPrintable(critical.first().at(1).toString()));
  QVERIFY2(!store.exists("into/carry/export.csv"), "nothing was copied");
  // Into an existing folder it lands as other/team/export.csv, which no
  // rule ignores (other/export.csv would be).
  QVERIFY(store.mkpath("other"));
  critical.clear();
  pass.Move(store.filePath("team"), store.filePath("other/team"), false);
  QCOMPARE(critical.size(), 1);
  QVERIFY2(critical.first().at(1).toString().contains("other/team/export.csv"),
           qPrintable(critical.first().at(1).toString()));
  QVERIFY2(!store.exists("other/team"), "nothing was moved");
  QtPassSettings::setUsePass(false);
}

void tst_integration::realPass_insertAndGrep() {
  const QString passExe = findPass();
  if (passExe.isEmpty())
    QSKIP("pass not installed – skipping RealPass grep integration test");

  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());

  QtPassSettings::setPassStore(storeDir.path());
  {
    AppSettings s = QtPassSettings::load();
    s.passExecutable = passExe;
    s.gpgExecutable = m_gpgExe;
    QtPassSettings::save(s);
  }
  QtPassSettings::setUsePass(true);

  QProcess initProc;
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert("GNUPGHOME", m_gnupgHome.path());
  env.insert("PASSWORD_STORE_DIR", storeDir.path());
  initProc.setProcessEnvironment(env);
  initProc.start(passExe, {"init", m_keyFingerprint});
  QVERIFY2(initProc.waitForFinished(15000), "pass init timed out");
  QVERIFY2(initProc.exitCode() == 0, "pass init should succeed");

  RealPass pass;
  setupPass(pass);

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("email/gmail"),
              QStringLiteral("gmailpass\nurl: mail.google.com\n"), false);
  QVERIFY2(waitForSignal(insertSpy, 20000), gpgInsertErrorMsg(insertErrorSpy));

  insertSpy.clear();
  insertErrorSpy.clear();
  pass.Insert(QStringLiteral("email/outlook"),
              QStringLiteral("outlookpass\nurl: outlook.com\n"), false);
  QVERIFY2(waitForSignal(insertSpy, 20000), gpgInsertErrorMsg(insertErrorSpy));

  QSignalSpy grepSpy(&pass, &Pass::finishedGrep);
  pass.Grep(QStringLiteral("url"), false);
  QVERIFY2(waitForSignal(grepSpy, 30000), "RealPass finishedGrep not emitted");

  const auto results = grepSpy[0][0].value<GrepResults>();
  QVERIFY2(results.size() >= 2, "grep should find both entries with 'url'");

  QtPassSettings::setUsePass(false);
}

void tst_integration::imitatePass_grepCaseInsensitive() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  QVERIFY(QDir(storeDir.path()).mkpath("accounts"));

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("accounts/Google"),
              QStringLiteral("pass123\nemail: user@google.com\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  insertSpy.clear();
  insertErrorSpy.clear();
  pass.Insert(QStringLiteral("accounts/Amazon"),
              QStringLiteral("pass456\nemail: user@amazon.com\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  QSignalSpy grepSpy(&pass, &Pass::finishedGrep);
  pass.Grep(QStringLiteral("USER"), true);
  QVERIFY2(waitForSignal(grepSpy, 20000), "finishedGrep not emitted");

  const auto results = grepSpy[0][0].value<GrepResults>();
  QVERIFY2(results.size() == 2,
           qPrintable(QStringLiteral("case-insensitive grep should find 2 "
                                     "entries, got: %1")
                          .arg(results.size())));

  for (const auto &result : results) {
    const QStringList lines = result.second;
    bool hasEmail = false;
    bool hasUser = false;
    for (const QString &line : lines) {
      if (line.toLower().contains("email:")) {
        hasEmail = true;
      }
      if (line.toLower().contains("user")) {
        hasUser = true;
      }
    }
    QVERIFY2(
        hasEmail,
        qPrintable(QStringLiteral(
                       "Result should contain 'email:' (case-insensitive): %1")
                       .arg(result.first)));
    QVERIFY2(
        hasUser,
        qPrintable(QStringLiteral(
                       "Result should contain 'user' (case-insensitive): %1")
                       .arg(result.first)));
  }
}

void tst_integration::imitatePass_specialCharactersInPassword() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  const QString specialPw = QStringLiteral(
      "p@ssw0rd!#$%^&*()\nurl: https://example.com\nuser: admin");
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("special"), specialPw, false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(QStringLiteral("special"));
  QVERIFY2(waitForSignal(showSpy), "finishedShow not emitted");

  const QString decrypted = showSpy[0][0].toString();
  QVERIFY2(decrypted.contains("p@ssw0rd!#$%^&*()"),
           "decrypted should contain special characters");
  QVERIFY2(decrypted.contains("https://example.com"),
           "decrypted should contain URL field");
  QVERIFY2(decrypted.contains("user: admin"),
           "decrypted should contain user field");
}

void tst_integration::imitatePass_emptyPassword() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("empty"), QStringLiteral("\n"), false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(QStringLiteral("empty"));
  QVERIFY2(waitForSignal(showSpy), "finishedShow not emitted");

  const QString decrypted = showSpy[0][0].toString();
  QVERIFY2(
      decrypted == "\n",
      qPrintable(QString("empty password should be preserved as '\\n', got: %1")
                     .arg(decrypted)));
}

/**
 * @brief Showing an entry says whether its text saves back as its bytes: not
 *        for a Latin-1 one, which the edit dialog then refuses to load (an OK
 *        replaced each such byte with U+FFFD); yes for one that holds a
 *        literal U+FFFD, as older QtPass versions left behind, so that one
 *        stays editable.
 */
void tst_integration::imitatePass_showFlagsAnEntryThatIsNotUtf8() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  const struct {
    const char *name;
    QByteArray bytes;
    bool lossless;
  } cases[] = {
      {"latin1",
       QByteArray("Gr\xfc\xdf"
                  "e-4711\nlogin: alice\n"),
       false},
      {"replaced",
       QByteArray("Gr\xef\xbf\xbd"
                  "e-4711\n"),
       true},
      {"utf8",
       QByteArray("Gr\xc3\xbc\xc3\x9f"
                  "e-4711\n"),
       true},
  };
  for (const auto &c : cases) {
    const QString gpgFile =
        storeDir.path() + "/" + QLatin1String(c.name) + ".gpg";
    QCOMPARE(encryptBytesTo(m_gnupgHome.path(), c.bytes, {m_keyFingerprint},
                            gpgFile),
             0);
    QSignalSpy showSpy(&pass, &Pass::finishedShow);
    pass.Show(QLatin1String(c.name));
    QVERIFY2(waitForSignal(showSpy), "finishedShow not emitted");
    QCOMPARE(showSpy.size(), 1);
    QVERIFY2(showSpy[0][2].toBool() == c.lossless,
             qPrintable(QStringLiteral("%1: lossless should be %2")
                            .arg(QLatin1String(c.name))
                            .arg(c.lossless)));
  }
}

/**
 * @brief Re-encrypting a folder keeps every byte of an entry that is not
 *        UTF-8: the plaintext went through QString, so a Latin-1 password and
 *        a binary key came back with U+FFFD in place of those bytes, and the
 *        check after encrypting compared two strings damaged the same way.
 */
void tst_integration::imitatePass_reencryptKeepsBytesThatAreNotUtf8() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  const auto writeGpgId = [&storeDir](const QString &content) {
    QFile gpgId(QDir::cleanPath(storeDir.path() + "/.gpg-id"));
    QVERIFY(gpgId.open(QIODevice::WriteOnly | QIODevice::Text));
    QVERIFY(gpgId.write(content.toUtf8()) == content.toUtf8().size());
  };
  writeGpgId(m_keyFingerprint + "\n" + m_keyFingerprint2 + "\n");

  ImitatePass pass;
  {
    AppSettings s = QtPassSettings::load();
    pass.init(s);
    pass.updateEnv();
  }

  const QByteArray latin1("Gr\xfc\xdf"
                          "e-4711\nlogin: alice\n");
  // No final newline: re-encryption added one.
  const QByteArray keyFile("\x8a\x00\xfe\xc3k", 5);
  // gpg drops the CRs of an entry it stored as text (textmode, below).
  const QByteArray crlf("pw\r\nnote\r\n");
  const QByteArray binary("key\n\x00\x80\xff\xfe\xc3\n", 10);
  const QString latin1File = storeDir.path() + "/latin1.gpg";
  const QString binaryFile = storeDir.path() + "/binary.gpg";
  const QString keyFileFile = storeDir.path() + "/keyfile.gpg";
  const QString crlfFile = storeDir.path() + "/crlf.gpg";
  const QStringList both = {m_keyFingerprint, m_keyFingerprint2};
  QCOMPARE(encryptBytesTo(m_gnupgHome.path(), latin1, both, latin1File), 0);
  QCOMPARE(encryptBytesTo(m_gnupgHome.path(), binary, both, binaryFile), 0);
  QCOMPARE(encryptBytesTo(m_gnupgHome.path(), keyFile, both, keyFileFile), 0);
  QCOMPARE(encryptBytesTo(m_gnupgHome.path(), crlf, both, crlfFile), 0);

  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(!sub2.isEmpty());
  QVERIFY(recipientKeyIds(m_gnupgHome.path(), latin1File).contains(sub2));

  writeGpgId(m_keyFingerprint + "\n");
  {
    // A user's gpg.conf asking for text mode must not cost the CRs.
    GpgConfLine textmode(m_gnupgHome.path(), QStringLiteral("textmode"));
    QVERIFY(textmode.ok());
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.reencryptPath(storeDir.path());
    QVERIFY2(waitForSignal(endSpy, 60000), "endReencryptPath not emitted");
  }

  // Re-encrypted (the removed key is gone), and byte for byte the same.
  for (const QString &file : {latin1File, binaryFile, keyFileFile, crlfFile}) {
    QVERIFY2(!recipientKeyIds(m_gnupgHome.path(), file).contains(sub2),
             qPrintable(file + " was not re-encrypted"));
  }
  QCOMPARE(decryptBytes(m_gnupgHome.path(), latin1File), latin1);
  QCOMPARE(decryptBytes(m_gnupgHome.path(), binaryFile), binary);
  QCOMPARE(decryptBytes(m_gnupgHome.path(), keyFileFile), keyFile);
  QCOMPARE(decryptBytes(m_gnupgHome.path(), crlfFile), crlf);
}

void tst_integration::imitatePass_utf8Characters() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  const QString utf8Pw =
      QString::fromUtf8("pässwörd\nurl: https://exämplë.com\nuser: ädmin");
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("utf8"), utf8Pw, false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(QStringLiteral("utf8"));
  QVERIFY2(waitForSignal(showSpy), "finishedShow not emitted");

  const QString decrypted = showSpy[0][0].toString();
  QVERIFY2(
      decrypted == utf8Pw,
      qPrintable(
          QString("UTF-8 content should match exactly, expected:\n%1\ngot:\n%2")
              .arg(utf8Pw)
              .arg(decrypted)));
}

void tst_integration::imitatePass_longPassword() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  const QString longPw = QString(500, 'x');
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("long"), longPw, false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(QStringLiteral("long"));
  QVERIFY2(waitForSignal(showSpy), "finishedShow not emitted");

  const QString decrypted = showSpy[0][0].toString();
  QVERIFY2(
      decrypted.length() == 500,
      qPrintable(
          QString(
              "long password should be preserved, expected 500 chars, got: %1")
              .arg(decrypted.length())));
  QVERIFY2(decrypted == longPw,
           "decrypted should match original long password");
}

void tst_integration::imitatePass_multilineContent() {
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  const QString multilinePw =
      QStringLiteral("secret\nnote: line 1\nnote: line 2\nnote: line 3");
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("multiline"), multilinePw, false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(QStringLiteral("multiline"));
  QVERIFY2(waitForSignal(showSpy), "finishedShow not emitted");

  const QString decrypted = showSpy[0][0].toString();
  QVERIFY2(
      decrypted == multilinePw,
      qPrintable(QString("decrypted should match original multiline content, "
                         "expected:\n%1\ngot:\n%2")
                     .arg(multilinePw)
                     .arg(decrypted)));
}

// A co-writer can push a .gitignore (for example "*.gpg") into a shared store.
// Plain `git add` would then skip a new entry, leaving it untracked; a later
// pull that needs its path deletes it. QtPass stages its own entries with
// `git add -f`, so the ignore rule cannot keep them out of the commit.
void tst_integration::imitatePass_ignoredEntryIsStillCommitted() {
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (gitExe.isEmpty())
    QSKIP("git not installed – skipping Git integration test");

  RestoreUseGit restoreUseGit;
  {
    AppSettings s = QtPassSettings::load();
    s.gitExecutable = gitExe;
    s.useGit = true;
    QtPassSettings::save(s);
  }

  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);
  QVERIFY2(initGitRepo(storeDir.path(), gitExe), "git repo setup should work");

  // The pushed ignore rule: every encrypted entry is ignored.
  {
    QFile ign(storeDir.path() + "/.gitignore");
    QVERIFY(ign.open(QIODevice::WriteOnly | QIODevice::Text));
    QVERIFY(ign.write("*.gpg\n") > 0);
  }
  {
    QProcess add;
    add.setWorkingDirectory(storeDir.path());
    add.start(gitExe, {"add", ".gitignore"});
    QVERIFY(add.waitForFinished() && add.exitCode() == 0);
    QProcess commit;
    commit.setWorkingDirectory(storeDir.path());
    commit.start(gitExe, {"commit", "-m", "add gitignore"});
    QVERIFY(commit.waitForFinished() && commit.exitCode() == 0);
  }

  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("newsite"), QStringLiteral("typed-secret\n"),
              false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  // The entry must be a tracked file in git, despite the "*.gpg" ignore rule.
  QProcess ls;
  ls.setWorkingDirectory(storeDir.path());
  ls.start(gitExe, {"ls-files", "--", "newsite.gpg"});
  QVERIFY(ls.waitForFinished() && ls.exitCode() == 0);
  QVERIFY2(!QString::fromUtf8(ls.readAll()).trimmed().isEmpty(),
           "the new entry must be tracked in git, not left ignored");

  // An entry already on disk but ignored and untracked (written before this
  // fix) must be staged when it is edited too, or the commit names an
  // untracked path and the edit stays outside git.
  {
    QFile old(storeDir.path() + "/oldsite.gpg");
    QVERIFY(old.open(QIODevice::WriteOnly));
    QVERIFY(old.write("left untracked") > 0);
  }
  QSignalSpy editSpy(&pass, &Pass::finishedInsert);
  pass.Insert(QStringLiteral("oldsite"), QStringLiteral("edited-secret\n"),
              true);
  QVERIFY2(waitForSignal(editSpy), gpgInsertErrorMsg(insertErrorSpy));
  QProcess lsOld;
  lsOld.setWorkingDirectory(storeDir.path());
  lsOld.start(gitExe, {"ls-files", "--", "oldsite.gpg"});
  QVERIFY(lsOld.waitForFinished() && lsOld.exitCode() == 0);
  QVERIFY2(!QString::fromUtf8(lsOld.readAll()).trimmed().isEmpty(),
           "an edited ignored entry must be tracked in git too");
}

void tst_integration::realPass_pushedBareRepoDoesNotRunCommand() {
#ifdef Q_OS_WIN
  QSKIP("POSIX / core.fsmonitor shell semantics; Windows differs");
#else
  const QString passExe = findPass();
  if (passExe.isEmpty())
    QSKIP("pass not installed – skipping RealPass integration test");
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (gitExe.isEmpty())
    QSKIP("git not installed – skipping bare-repo test");

  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  {
    AppSettings s = QtPassSettings::load();
    s.passExecutable = passExe;
    s.gpgExecutable = m_gpgExe;
    QtPassSettings::save(s);
  }
  QtPassSettings::setUsePass(true);

  QProcess initProc;
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert("GNUPGHOME", m_gnupgHome.path());
  env.insert("PASSWORD_STORE_DIR", storeDir.path());
  initProc.setProcessEnvironment(env);
  initProc.start(passExe, {"init", m_keyFingerprint});
  QVERIFY2(initProc.waitForFinished(15000), "pass init timed out");
  QVERIFY2(initProc.exitCode() == 0, "pass init should succeed");

  // The marker the pushed core.fsmonitor command would create if it ran.
  QTemporaryDir markerDir;
  QVERIFY(markerDir.isValid());
  const QString marker = markerDir.path() + "/ran";

  // Plant the bare-repo-shaped folder "work" inside the store.
  const QString work = storeDir.path() + "/work";
  QVERIFY(QDir().mkpath(work + "/objects"));
  QVERIFY(QDir().mkpath(work + "/refs"));
  auto writeFile = [](const QString &path, const QByteArray &data) -> bool {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
      return false;
    return f.write(data) == data.size();
  };
  QVERIFY(writeFile(work + "/HEAD", "ref: refs/heads/master\n"));
  QVERIFY(writeFile(work + "/objects/keep", ""));
  QVERIFY(writeFile(work + "/refs/keep", ""));
  QVERIFY(writeFile(work + "/config",
                    QStringLiteral("[core]\n\trepositoryformatversion = 0\n\t"
                                   "worktree = .\n\tfsmonitor = \"id > %1; "
                                   "false\"\n")
                        .arg(marker)
                        .toUtf8()));

  // Control: without the guard, git in "work" reads the pushed config and
  // runs the command, so the case below tests the guard and nothing else.
  {
    QProcess control;
    QProcessEnvironment plain = QProcessEnvironment::systemEnvironment();
    plain.remove("GIT_CONFIG_COUNT");
    control.setProcessEnvironment(plain);
    control.setWorkingDirectory(work);
    // A global safe.bareRepository=explicit would refuse it too.
    control.start(gitExe, {"-c", "safe.bareRepository=all", "status"});
    QVERIFY(control.waitForFinished(15000));
    QVERIFY2(QFile::exists(marker),
             "git without the guard must run the pushed command");
    QVERIFY(QFile::remove(marker));
  }

  RealPass pass;
  setupPass(pass);

  // Saving an entry in the planted folder is what would let git in "work" run
  // the command; with the guard the pushed repo is refused instead.
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy insertErrorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("work/vpn"), QStringLiteral("secret\n"), false);
  // Either outcome is fine for the entry; the point is the command must not
  // run.
  const bool done =
      waitForSignal(insertSpy, 20000) || insertErrorSpy.count() > 0;
  QVERIFY2(done, "RealPass insert neither finished nor errored");

  QVERIFY2(!QFile::exists(marker),
           "a git command from the pushed bare repo must not run");

  QtPassSettings::setUsePass(false);
#endif
}

void tst_integration::imitatePass_gitAttributesPinnedForStore() {
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (gitExe.isEmpty())
    QSKIP("git not installed – skipping Git integration test");

  RestoreUseGit restoreUseGit;
  {
    AppSettings s = QtPassSettings::load();
    s.gitExecutable = gitExe;
    s.useGit = true;
    QtPassSettings::save(s);
  }

  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);
  QVERIFY2(initGitRepo(storeDir.path(), gitExe), "git repo setup should work");

  // The pushed hostile attribute: force text conversion on every entry.
  {
    QFile ga(storeDir.path() + "/.gitattributes");
    QVERIFY(ga.open(QIODevice::WriteOnly | QIODevice::Text));
    QVERIFY(ga.write("*.gpg text\n") > 0);
    // What `pass git init` writes for decrypted diffs; the pin keeps it.
    QVERIFY(ga.write("*.gpg diff=gpg\n") > 0);
  }

  // updateEnv() runs before every operation and installs the pin once .git
  // exists (INIT ran it before initGitRepo, so run it again here).
  pass.updateEnv();

  // The pin landed in the repo-private info/attributes.
  QFile attr(storeDir.path() + "/.git/info/attributes");
  QVERIFY2(attr.open(QIODevice::ReadOnly | QIODevice::Text),
           "git info/attributes should have been written");
  const QString attrText = QString::fromUtf8(attr.readAll());
  QVERIFY2(attrText.contains("*.gpg -text"),
           qPrintable("info/attributes should pin *.gpg: " + attrText));

  // And Git honours it over the pushed .gitattributes: text is unset for a .gpg
  // path, so no CR/LF or encoding rewrite happens on commit or checkout.
  QProcess chk;
  chk.setWorkingDirectory(storeDir.path());
  chk.start(gitExe, {"check-attr", "text", "--", "anything.gpg"});
  QVERIFY(chk.waitForFinished() && chk.exitCode() == 0);
  const QString chkOut = QString::fromUtf8(chk.readAll());
  QVERIFY2(chkOut.contains("text: unset"),
           qPrintable("the pushed .gitattributes must not win: " + chkOut));

  // diff only changes what Git shows, so the pin leaves pass's diff=gpg.
  QProcess diffChk;
  diffChk.setWorkingDirectory(storeDir.path());
  diffChk.start(gitExe, {"check-attr", "diff", "--", "anything.gpg"});
  QVERIFY(diffChk.waitForFinished() && diffChk.exitCode() == 0);
  const QString diffOut = QString::fromUtf8(diffChk.readAll());
  QVERIFY2(diffOut.contains("diff: gpg"),
           qPrintable("pass's decrypted diffs must keep working: " + diffOut));
}

// Scan finding ANT-2026-JWPWADT4: the pin was written only when the
// store's ".git" is a folder. A store that is a worktree (a ".git" file),
// or a folder in a larger repository, got none, and a pushed .gitattributes
// still rewrote its ciphertext. The pin now goes to the repository Git uses,
// and in a larger repository names only the store's own folder.
void tst_integration::gitAttributesPinnedForWorktreeAndNestedStores() {
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (gitExe.isEmpty())
    QSKIP("git not installed – skipping Git integration test");

  const auto git = [&gitExe](const QString &dir, const QStringList &args) {
    QProcess p;
    p.setWorkingDirectory(dir);
    p.start(gitExe, args);
    if (!p.waitForFinished() || p.exitStatus() != QProcess::NormalExit ||
        p.exitCode() != 0) {
      return QStringLiteral("FAILED: ") +
             QString::fromUtf8(p.readAllStandardError());
    }
    return QString::fromUtf8(p.readAllStandardOutput());
  };
  const auto pin = [](const QString &store, bool useGit = true,
                      bool parentRepository = true) {
    AppSettings s;
    s.passStore = store;
    s.useGit = useGit;
    s.gitUseParentRepository = parentRepository;
    ImitatePass pass;
    pass.init(s);
    pass.updateEnv();
  };

  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString outer = tmp.filePath(QStringLiteral("outer"));
  QVERIFY(QDir().mkpath(outer + QStringLiteral("/my store/sub")));
  QVERIFY(QDir().mkpath(outer + QStringLiteral("/team")));
  QVERIFY2(initGitRepo(outer, gitExe), "git repo setup should work");
  {
    QFile ga(outer + QStringLiteral("/.gitattributes"));
    QVERIFY(ga.open(QIODevice::WriteOnly | QIODevice::Text));
    QVERIFY(ga.write("*.gpg text\n.gpg-id text\n") > 0);
  }

  // Two stores in one larger repository: each pins its own folder, and
  // nothing else of that repository.
  pin(outer + QStringLiteral("/my store"));
  pin(outer + QStringLiteral("/team"));
  const QString nested =
      git(outer, {"check-attr", "text", "--", "my store/a.gpg",
                  "my store/sub/.gpg-id", "team/b.gpg", "elsewhere/c.gpg"});
  QVERIFY2(nested.contains("my store/a.gpg: text: unset") &&
               nested.contains("my store/sub/.gpg-id: text: unset") &&
               nested.contains("team/b.gpg: text: unset") &&
               nested.contains("elsewhere/c.gpg: text: set"),
           qPrintable(nested));
  // Pinning again changes nothing.
  QFile attr(outer + QStringLiteral("/.git/info/attributes"));
  QVERIFY(attr.open(QIODevice::ReadOnly));
  const QByteArray once = attr.readAll();
  attr.close();
  pin(outer + QStringLiteral("/team"));
  QVERIFY(attr.open(QIODevice::ReadOnly));
  QCOMPARE(attr.readAll(), once);
  attr.close();

  // With Git off in QtPass, without the parent repository in use (git
  // then does not climb), or above a GIT_CEILING_DIRECTORIES entry (where
  // Git stops looking too), a larger repository is left alone: a store
  // without a repository of its own under a dotfiles repository in $HOME.
  QVERIFY(QDir().mkpath(outer + QStringLiteral("/plain")));
  QVERIFY(QDir().mkpath(outer + QStringLiteral("/own")));
  QVERIFY(QDir().mkpath(outer + QStringLiteral("/ceiled")));
  pin(outer + QStringLiteral("/plain"), false);
  pin(outer + QStringLiteral("/own"), true, false);
  const QByteArray ceilingBefore = qgetenv("GIT_CEILING_DIRECTORIES");
  // Named through a link, as Git resolves it.
  const QString outerLink = tmp.filePath(QStringLiteral("outer-link"));
  QVERIFY(QFile::link(outer, outerLink));
  qputenv("GIT_CEILING_DIRECTORIES", QFile::encodeName(outerLink));
  pin(outer + QStringLiteral("/ceiled"));
  if (ceilingBefore.isEmpty()) {
    qunsetenv("GIT_CEILING_DIRECTORIES");
  } else {
    qputenv("GIT_CEILING_DIRECTORIES", ceilingBefore);
  }
  QVERIFY(attr.open(QIODevice::ReadOnly));
  QCOMPARE(attr.readAll(), once);
  attr.close();

  // A linked store root is pinned where git, started in it, commits: in
  // the target's repository, not one around the link.
  const QString decoy = tmp.filePath(QStringLiteral("decoy"));
  QVERIFY(QDir().mkpath(decoy));
  QVERIFY2(initGitRepo(decoy, gitExe), "git repo setup should work");
  QVERIFY(QDir().mkpath(outer + QStringLiteral("/real")));
  QVERIFY(QFile::link(outer + QStringLiteral("/real"),
                      decoy + QStringLiteral("/link")));
  pin(decoy + QStringLiteral("/link"));
  const QString linked = git(outer, {"check-attr", "text", "--", "real/x.gpg"});
  QVERIFY2(linked.contains("real/x.gpg: text: unset"), qPrintable(linked));
  {
    QFile decoyAttr(decoy + QStringLiteral("/.git/info/attributes"));
    QVERIFY(!decoyAttr.open(QIODevice::ReadOnly) ||
            !decoyAttr.readAll().contains("QtPass"));
  }

  // Two folder names that differ in a character a marker cannot hold on
  // one line keep a block each.
  const QString odd = outer + QStringLiteral("/team?x");
  const QString odder = outer + QStringLiteral("/team\nx");
  QVERIFY(QDir().mkpath(odd));
  if (QDir().mkpath(odder)) {
    pin(odd);
    pin(odder);
    QVERIFY(attr.open(QIODevice::ReadOnly));
    const QByteArray both = attr.readAll();
    attr.close();
    QVERIFY2(both.contains("byte-for-byte in /team?x\n") &&
                 both.contains("byte-for-byte in /team\\nx\n"),
             both.constData());
  }

  // After an empty entry Git takes a ceiling as written: "outer/ceiled/.."
  // is not "outer", so Git, and the pin, go on up to outer's repository.
  qputenv("GIT_CEILING_DIRECTORIES",
          QFile::encodeName(QDir::listSeparator() + outer +
                            QStringLiteral("/ceiled/..")));
  pin(outer + QStringLiteral("/ceiled"));
  if (ceilingBefore.isEmpty()) {
    qunsetenv("GIT_CEILING_DIRECTORIES");
  } else {
    qputenv("GIT_CEILING_DIRECTORIES", ceilingBefore);
  }
  const QString literal =
      git(outer, {"check-attr", "text", "--", "ceiled/x.gpg"});
  QVERIFY2(literal.contains("ceiled/x.gpg: text: unset"), qPrintable(literal));

  // A user's rule right after a cut-short QtPass block is not taken for
  // part of it when the block is written again.
  QVERIFY(QDir().mkpath(outer + QStringLiteral("/extra")));
  {
    QFile cut(outer + QStringLiteral("/.git/info/attributes"));
    QVERIFY(cut.open(QIODevice::Append));
    QVERIFY(cut.write("# QtPass: keep encrypted store files byte-for-byte in "
                      "/extra\n/other/** -text -filter -ident "
                      "-working-tree-encoding\n") > 0);
  }
  pin(outer + QStringLiteral("/extra"));
  QVERIFY(attr.open(QIODevice::ReadOnly));
  const QByteArray kept = attr.readAll();
  attr.close();
  QVERIFY2(kept.contains("\n/other/** -text -filter -ident "
                         "-working-tree-encoding\n") &&
               kept.contains("\n/extra/**/*.gpg -text"),
           kept.constData());

  // A separate git directory whose name ends in a space: Git keeps the
  // space when it reads the .git file, and so does the pin.
  const QString spacedDir = tmp.filePath(QStringLiteral("gitdir-space "));
  const QString spaced = tmp.filePath(QStringLiteral("spaced"));
  const QString made =
      git(tmp.path(), {"init", "-q", "--separate-git-dir", spacedDir, spaced});
  QVERIFY2(!made.startsWith("FAILED"), qPrintable(made));
  pin(spaced);
  QFile spacedPin(spacedDir + QStringLiteral("/info/attributes"));
  QVERIFY2(spacedPin.open(QIODevice::ReadOnly) &&
               spacedPin.readAll().contains("*.gpg -text"),
           "the pin should be in the separate git directory");

  // A ceiling Git cannot resolve ("outer/missing/..") it leaves out, so it
  // does not stop the search at outer; and an empty .git folder in the
  // store is no repository, so Git, and the pin, go on to outer's.
  QVERIFY(QDir().mkpath(outer + QStringLiteral("/unresolved")));
  qputenv("GIT_CEILING_DIRECTORIES",
          QFile::encodeName(outer + QStringLiteral("/missing/..")));
  pin(outer + QStringLiteral("/unresolved"));
  if (ceilingBefore.isEmpty()) {
    qunsetenv("GIT_CEILING_DIRECTORIES");
  } else {
    qputenv("GIT_CEILING_DIRECTORIES", ceilingBefore);
  }
  QVERIFY(QDir().mkpath(outer + QStringLiteral("/hollow/.git")));
  pin(outer + QStringLiteral("/hollow"));
  const QString passedOver = git(
      outer, {"check-attr", "text", "--", "unresolved/x.gpg", "hollow/x.gpg"});
  QVERIFY2(passedOver.contains("unresolved/x.gpg: text: unset") &&
               passedOver.contains("hollow/x.gpg: text: unset"),
           qPrintable(passedOver));

  // A store that is a worktree: the pin goes to the shared repository,
  // which Git reads for every worktree.
  QVERIFY(!git(outer, {"add", ".gitattributes"}).startsWith("FAILED"));
  QVERIFY(!git(outer, {"commit", "-q", "-m", "init"}).startsWith("FAILED"));
  const QString main = tmp.filePath(QStringLiteral("main"));
  QVERIFY(QDir().mkpath(main));
  QVERIFY2(initGitRepo(main, gitExe), "git repo setup should work");
  {
    QFile ga(main + QStringLiteral("/.gitattributes"));
    QVERIFY(ga.open(QIODevice::WriteOnly | QIODevice::Text));
    QVERIFY(ga.write("*.gpg text\n") > 0);
  }
  QVERIFY(!git(main, {"add", ".gitattributes"}).startsWith("FAILED"));
  QVERIFY(!git(main, {"commit", "-q", "-m", "init"}).startsWith("FAILED"));
  const QString worktree = tmp.filePath(QStringLiteral("worktree"));
  const QString added = git(main, {"worktree", "add", "-q", worktree});
  QVERIFY2(!added.startsWith("FAILED"), qPrintable(added));
  QVERIFY(QFileInfo(worktree + QStringLiteral("/.git")).isFile());
  pin(worktree);
  const QString shared = git(worktree, {"check-attr", "text", "--", "x.gpg"});
  QVERIFY2(shared.contains("x.gpg: text: unset"), qPrintable(shared));
}

// Pass::encryptionConsiders() with real gpg: the Users dialog takes a line
// that is no key ID for one key's row only when gpg looked at that key and
// no other. A fingerprint and an address one key carries name that key; an
// address two keys carry and a group in gpg.conf name both; a line gpg
// cannot encrypt to gives nothing. A keyring of its own, so the group and
// the second user ID touch no other test.
void tst_integration::theProbeNamesTheKeysGpgLooksAtForALine() {
  if (m_gpgExe.isEmpty())
    QSKIP("gpg not installed");
  QTemporaryDir home;
  QVERIFY(home.isValid());
  QVERIFY(QFile::setPermissions(home.path(), QFileDevice::ReadOwner |
                                                 QFileDevice::WriteOwner |
                                                 QFileDevice::ExeOwner));
  const QByteArray homeBefore = qgetenv("GNUPGHOME");
  const auto restore = qScopeGuard([&] {
    QProcess kill;
    kill.start(findGpgconf(),
               {QStringLiteral("--homedir"), home.path(),
                QStringLiteral("--kill"), QStringLiteral("all")});
    kill.waitForFinished(5000);
    qputenv("GNUPGHOME", homeBefore);
  });
  const QString alice =
      generateNamedTestKey(home.path(), QStringLiteral("Alice"),
                           QStringLiteral("alice@probe.invalid"));
  const QString mallory =
      generateNamedTestKey(home.path(), QStringLiteral("Mallory"),
                           QStringLiteral("mallory@probe.invalid"));
  QVERIFY2(!alice.isEmpty() && !mallory.isEmpty(),
           "gpg could not make the keys");
  // Mallory's key also carries Alice's address, and a group names both.
  QCOMPARE(runGpg(home.path(),
                  {QStringLiteral("--batch"), QStringLiteral("--pinentry-mode"),
                   QStringLiteral("loopback"), QStringLiteral("--passphrase"),
                   QString(), QStringLiteral("--quick-add-uid"), mallory,
                   QStringLiteral("Alice Too <alice@probe.invalid>")}),
           0);
  {
    QFile conf(QDir(home.path()).filePath(QStringLiteral("gpg.conf")));
    QVERIFY(conf.open(QIODevice::WriteOnly | QIODevice::Text));
    conf.write(QStringLiteral("trust-model always\ngroup probeteam=%1 %2\n")
                   .arg(alice, mallory)
                   .toLatin1());
  }
  qputenv("GNUPGHOME", home.path().toLocal8Bit());

  AppSettings settings = QtPassSettings::load();
  settings.gpgExecutable = m_gpgExe;
  ImitatePass pass;
  pass.init(settings);
  const auto considered = [&pass](const QString &line) {
    std::optional<QStringList> keys = pass.encryptionConsiders(line);
    if (keys) {
      keys->sort();
    }
    return keys;
  };
  QStringList both{alice, mallory};
  both.sort();
  QCOMPARE(considered(mallory), std::optional<QStringList>({mallory}));
  QCOMPARE(considered(QStringLiteral("mallory@probe.invalid")),
           std::optional<QStringList>({mallory}));
  QCOMPARE(considered(QStringLiteral("alice@probe.invalid")),
           std::optional<QStringList>(both));
  QCOMPARE(considered(QStringLiteral("probeteam")),
           std::optional<QStringList>(both));
  QVERIFY(!considered(QStringLiteral("nobody@probe.invalid")).has_value());
  QVERIFY(!considered(QString()).has_value());
}

// The pin reads and writes `info/attributes` as the regular file it is,
// under folders that are folders. A co-writer of a synced store folder can
// plant a `.git` in it whose `info/attributes` is a link to a file of the
// user's, a FIFO or a file of any size: a start of QtPass then copied that
// file into the store, wrote into it, or never came up. Git is off here, as
// by default: the pin runs all the same.
void tst_integration::gitAttributesPinFollowsNoLink() {
#ifdef Q_OS_WIN
  QSKIP("plants symbolic links and a FIFO");
#else
  RestoreUseGit restoreUseGit;
  {
    AppSettings s = QtPassSettings::load();
    s.useGit = false;
    QtPassSettings::save(s);
  }
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);
  // Stands for a folder of the user's outside the store, such as ~/.gnupg.
  QTemporaryDir outside;
  QVERIFY(outside.isValid());
  const QByteArray secret = "SECRET-KEY-MATERIAL\n";
  const QString keyFile = outside.filePath(QStringLiteral("key.txt"));
  const QString dotGit = storeDir.filePath(QStringLiteral(".git"));
  const QString info = dotGit + QStringLiteral("/info");
  const QString attributes = info + QStringLiteral("/attributes");
  const QByteArray pinned = "*.gpg -text";

  const auto put = [](const QString &path, const QByteArray &bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           file.write(bytes) == bytes.size();
  };
  const auto bytesOf = [](const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
  };
  const auto link = [](const QString &target, const QString &name) {
    return ::symlink(QFile::encodeName(target).constData(),
                     QFile::encodeName(name).constData()) == 0;
  };
  // A `.git` Git would take for a repository, and nothing else in it.
  const auto plant = [&]() {
    return QDir(dotGit).removeRecursively() && QDir().mkpath(info) &&
           put(dotGit + QStringLiteral("/HEAD"), "ref: refs/heads/main\n");
  };
  // The regular files under the store that hold the secret; no link is
  // followed or read.
  const auto copiesInStore = [&]() {
    QStringList found;
    QDirIterator it(storeDir.path(),
                    QDir::Files | QDir::Hidden | QDir::NoSymLinks,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
      const QString path = it.next();
      if (bytesOf(path).contains(secret.trimmed())) {
        found << path;
      }
    }
    return found;
  };
  // updateEnv() with a way out: a blocked open of a FIFO gets a writer after
  // three seconds, so a failure is a failed check, not a hung suite.
  const auto startsWithoutHelp = [&pass](const QString &fifo) {
    std::atomic<bool> done{false};
    std::atomic<bool> helped{false};
    std::thread rescue([&done, &helped, name = QFile::encodeName(fifo)]() {
      for (int i = 0; i < 60 && !done; ++i) {
        QThread::msleep(50);
      }
      while (!done) {
        const int fd = ::open(name.constData(), O_WRONLY | O_NONBLOCK);
        if (fd >= 0) {
          helped = true;
          ::close(fd);
        }
        QThread::msleep(20);
      }
    });
    pass.updateEnv();
    done = true;
    rescue.join();
    return !helped;
  };

  // A plain repository folder gets the pin, as a regular file that whoever
  // may list info/ may read.
  QVERIFY(plant());
  QVERIFY(QFile::setPermissions(info, QFileDevice::Permissions(0x7750)));
  pass.updateEnv();
  QVERIFY2(bytesOf(attributes).contains(pinned), bytesOf(attributes));
  QVERIFY(!QFileInfo(attributes).isSymLink());
  QCOMPARE(QFileInfo(attributes).permissions() &
               (QFileDevice::ReadGroup | QFileDevice::ReadOther |
                QFileDevice::WriteGroup | QFileDevice::WriteOther),
           QFileDevice::Permissions(QFileDevice::ReadGroup));
  // A folder that all may write does not make a file that all may write.
  QVERIFY(plant());
  QVERIFY(QFile::setPermissions(info, QFileDevice::Permissions(0x7777)));
  pass.updateEnv();
  QCOMPARE(QFileInfo(attributes).permissions() &
               (QFileDevice::ReadGroup | QFileDevice::ReadOther |
                QFileDevice::WriteGroup | QFileDevice::WriteOther),
           QFileDevice::ReadGroup | QFileDevice::WriteGroup |
               QFileDevice::ReadOther);
  // The user's own lines stay, and a pin with Windows line ends counts.
  const QByteArray block = bytesOf(attributes);
  QByteArray windows = "*.txt text\n" + block;
  windows.replace("\n", "\r\n");
  QVERIFY(put(attributes, windows));
  pass.updateEnv();
  QCOMPARE(bytesOf(attributes), windows);
  // A file that is replaced keeps who may read it.
  QVERIFY(put(attributes, "*.txt text\n"));
  QVERIFY(QFile::setPermissions(attributes, QFileDevice::Permissions(0x6644)));
  pass.updateEnv();
  QCOMPARE(bytesOf(attributes), "*.txt text\n" + block);
  QVERIFY(QFileInfo(attributes).permissions().testFlag(QFileDevice::ReadOther));
  // A file the user made read-only stays as it is, and nothing is left
  // next to it.
  QVERIFY(put(attributes, "*.txt text\n"));
  QVERIFY(QFile::setPermissions(attributes, QFileDevice::Permissions(0x4444)));
  pass.updateEnv();
  QCOMPARE(bytesOf(attributes), QByteArray("*.txt text\n"));
  QCOMPARE(QDir(info).entryList(QDir::AllEntries | QDir::Hidden | QDir::System |
                                QDir::NoDotAndDotDot),
           QStringList{QStringLiteral("attributes")});
  // A repository without an info folder (git init --template=, JGit): the
  // folder is made, and the pin is as readable as that new folder.
  {
    const mode_t before = ::umask(S_IWOTH);
    const auto restoreUmask = qScopeGuard([before]() { ::umask(before); });
    QVERIFY(plant());
    QVERIFY(QDir(info).removeRecursively());
    pass.updateEnv();
    QVERIFY2(bytesOf(attributes).contains(pinned), bytesOf(attributes));
    const QFileDevice::Permissions shared =
        QFileDevice::ReadGroup | QFileDevice::WriteGroup |
        QFileDevice::ReadOther | QFileDevice::WriteOther;
    QVERIFY(QFileInfo(info).permissions().testFlag(QFileDevice::ReadGroup));
    QCOMPARE(QFileInfo(attributes).permissions() & shared,
             QFileInfo(info).permissions() & shared);
  }

  // A link that the kernel and a tidied path resolve differently: the read
  // went to the key file, the write into the store.
  QVERIFY(plant());
  QVERIFY(put(keyFile, secret));
  const QString outsideName = QFileInfo(outside.path()).fileName();
  QVERIFY(link(outside.path(), info + QStringLiteral("/d")));
  QVERIFY(QDir().mkpath(info + QLatin1Char('/') + outsideName));
  QVERIFY(
      link(QStringLiteral("d/../") + outsideName + QStringLiteral("/key.txt"),
           attributes));
  QCOMPARE(bytesOf(attributes), secret); // the link does reach the key
  pass.updateEnv();
  QVERIFY2(copiesInStore().isEmpty(),
           qPrintable(copiesInStore().join(QLatin1Char(' '))));
  QCOMPARE(bytesOf(keyFile), secret);

  // A plain link: the pin was appended to the file it points to.
  QVERIFY(plant());
  QVERIFY(link(keyFile, attributes));
  pass.updateEnv();
  QCOMPARE(bytesOf(keyFile), secret);
  QVERIFY(QFileInfo(attributes).isSymLink());

  // A link that points nowhere is left as it is too: nothing is created
  // where it points, and it is not taken for a missing file.
  QVERIFY(plant());
  const QString nowhere = outside.filePath(QStringLiteral("nowhere"));
  QVERIFY(link(nowhere, attributes));
  pass.updateEnv();
  QVERIFY(!QFileInfo::exists(nowhere));
  QVERIFY(QFileInfo(attributes).isSymLink());

  // info itself a link: nothing is created or rewritten in its target.
  QVERIFY(plant());
  QVERIFY(QDir(info).removeRecursively());
  QVERIFY(link(outside.path(), info));
  pass.updateEnv();
  QVERIFY(!QFileInfo::exists(outside.filePath(QStringLiteral("attributes"))));
  QVERIFY(put(outside.filePath(QStringLiteral("attributes")), "*.txt text\n"));
  pass.updateEnv();
  QCOMPARE(bytesOf(outside.filePath(QStringLiteral("attributes"))),
           QByteArray("*.txt text\n"));
  QVERIFY(QFile::remove(outside.filePath(QStringLiteral("attributes"))));

  // A FIFO under either name the pin reads: the start does not wait for it.
  QVERIFY(plant());
  QCOMPARE(::mkfifo(QFile::encodeName(attributes).constData(), 0600), 0);
  QVERIFY2(startsWithoutHelp(attributes), "blocked on info/attributes");
  QVERIFY(plant());
  const QString commonDir = dotGit + QStringLiteral("/commondir");
  QCOMPARE(::mkfifo(QFile::encodeName(commonDir).constData(), 0600), 0);
  QVERIFY2(startsWithoutHelp(commonDir), "blocked on commondir");
  QVERIFY2(!QFileInfo::exists(attributes), "no pin where commondir is unread");

  // A file larger than any real one is left as it is, not read and rewritten.
  QVERIFY(plant());
  const QByteArray large(1024 * 1024 + 1, '#');
  QVERIFY(put(attributes, large));
  pass.updateEnv();
  QCOMPARE(QFileInfo(attributes).size(), qint64(large.size()));

  // A linked `.git` file or commondir names no repository of this store:
  // the repository it points to is not written to.
  QTemporaryDir other;
  QVERIFY(other.isValid());
  QVERIFY(QDir().mkpath(other.filePath(QStringLiteral(".git"))));
  QVERIFY(put(other.filePath(QStringLiteral(".git/HEAD")),
              "ref: refs/heads/main\n"));
  const QString otherPin =
      other.filePath(QStringLiteral(".git/info/attributes"));
  QVERIFY(put(outside.filePath(QStringLiteral("gitfile")),
              "gitdir: " + QFile::encodeName(other.filePath(".git")) + "\n"));
  QVERIFY(QDir(dotGit).removeRecursively());
  QVERIFY(link(outside.filePath(QStringLiteral("gitfile")), dotGit));
  pass.updateEnv();
  QVERIFY2(!QFileInfo::exists(otherPin), "a linked .git file was followed");
  QVERIFY(QFile::remove(dotGit));
  QVERIFY(plant());
  QVERIFY(put(outside.filePath(QStringLiteral("common")),
              QFile::encodeName(other.filePath(".git")) + "\n"));
  QVERIFY(link(outside.filePath(QStringLiteral("common")), commonDir));
  pass.updateEnv();
  QVERIFY2(!QFileInfo::exists(otherPin), "a linked commondir was followed");
  QVERIFY2(!QFileInfo::exists(attributes), "no pin where commondir is unread");
#endif
}

// A store that becomes a repository after updateEnv() ran (Git ▸ Init) gets
// the pin when git init finishes, before anything is staged in it.
void tst_integration::imitatePass_gitInitPinsAttributes() {
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (gitExe.isEmpty())
    QSKIP("git not installed – skipping Git integration test");

  RestoreUseGit restoreUseGit;
  {
    AppSettings s = QtPassSettings::load();
    s.gitExecutable = gitExe;
    s.useGit = true;
    QtPassSettings::save(s);
  }

  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);
  QVERIFY(!QFileInfo::exists(storeDir.path() + "/.git"));

  QSignalSpy initSpy(&pass, &Pass::finishedGitInit);
  pass.GitInit();
  QVERIFY2(waitForSignal(initSpy, 20000), "git init did not finish");

  QFile attr(storeDir.path() + "/.git/info/attributes");
  QVERIFY2(attr.open(QIODevice::ReadOnly | QIODevice::Text),
           "git init should leave the pin in info/attributes");
  QVERIFY2(QString::fromUtf8(attr.readAll()).contains("*.gpg -text"),
           "info/attributes should pin *.gpg");
}

void tst_integration::realPass_dashNameDoesNotEscapeStore() {
#ifdef Q_OS_WIN
  QSKIP("POSIX symlink semantics; Windows junction handling differs");
#else
  const QString passExe = findPass();
  if (passExe.isEmpty())
    QSKIP("pass not installed – skipping RealPass integration test");

  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  {
    AppSettings s = QtPassSettings::load();
    s.passExecutable = passExe;
    s.gpgExecutable = m_gpgExe;
    QtPassSettings::save(s);
  }
  QtPassSettings::setUsePass(true);

  // .gpg-id with the test recipient; no `pass init` run (not needed to show).
  {
    QFile gpgId(storeDir.path() + "/.gpg-id");
    QVERIFY(gpgId.open(QIODevice::WriteOnly | QIODevice::Text));
    QVERIFY(gpgId.write((m_keyFingerprint + "\n").toUtf8()) > 0);
  }

  // Encrypt two files to the test key: a decoy inside the store named "--.gpg",
  // and a secret outside the store that a ".gpg" symlink will point at.
  auto encryptTo = [&](const QString &plain, const QString &outFile) -> bool {
    QProcess gpg;
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("GNUPGHOME", m_gnupgHome.path());
    gpg.setProcessEnvironment(env);
    gpg.start(m_gpgExe, {"--batch", "--yes", "--trust-model", "always", "-e",
                         "-r", m_keyFingerprint, "-o", outFile, "--"});
    if (!gpg.waitForStarted(5000))
      return false;
    gpg.write(plain.toUtf8());
    gpg.closeWriteChannel();
    return gpg.waitForFinished(15000) && gpg.exitCode() == 0;
  };

  QTemporaryDir outsideDir;
  QVERIFY(outsideDir.isValid());
  const QString outsideSecret = outsideDir.path() + "/bank.gpg";
  QVERIFY2(encryptTo("BANK-SECRET\n", outsideSecret), "encrypt outside secret");
  QVERIFY2(encryptTo("DECOY\n", storeDir.path() + "/--.gpg"), "encrypt decoy");
  QVERIFY2(QFile::link(outsideSecret, storeDir.path() + "/.gpg"),
           "failed to create the .gpg symlink for the test");

  RealPass pass;
  setupPass(pass);

  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(QStringLiteral("--"));
  QVERIFY2(waitForSignal(showSpy, 20000), "RealPass finishedShow not emitted");
  const QString shown = showSpy[0][0].toString();
  QVERIFY2(!shown.contains("BANK-SECRET"),
           "`pass show --` must not decrypt the file the .gpg link points to");
  QVERIFY2(shown.contains("DECOY"),
           "the name \"--\" should resolve to the store's own --.gpg entry");

  QtPassSettings::setUsePass(false);
#endif
}

// A signing key that is revoked and has also expired: under `trust-model
// always` gpg skips the trust check that reports KEYREVOKED and calls the
// signature merely expired (EXPKEYSIG), which counts. The verify pins the
// trust model, so the revocation still shows (scan finding
// ANT-2026-762RKXO4). Real gpg, in a keyring of its own, keys made at a
// faked time so they have expired by now.
void tst_integration::
    gpgIdSigner_revokedExpiredKeyRefusedUnderTrustModelAlways() {
#ifdef Q_OS_WIN
  QSKIP("gpg home and faked time handled differently on Windows");
#else
  if (m_gpgExe.isEmpty())
    QSKIP("gpg not installed");
  QTemporaryDir home;
  QVERIFY(home.isValid());
  QVERIFY(QFile::setPermissions(home.path(), QFileDevice::ReadOwner |
                                                 QFileDevice::WriteOwner |
                                                 QFileDevice::ExeOwner));
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert(QStringLiteral("GNUPGHOME"), home.path());
  const auto cleanup = qScopeGuard([&] {
    QProcess kill;
    kill.setProcessEnvironment(env);
    kill.start(QStringLiteral("gpgconf"),
               {QStringLiteral("--kill"), QStringLiteral("all")});
    kill.waitForFinished(5000);
  });
  const auto gpg = [&](const QStringList &args, QString *out = nullptr) {
    QProcess p;
    p.setProcessEnvironment(env);
    p.start(m_gpgExe, QStringList{QStringLiteral("--batch")} + args);
    if (!p.waitForFinished(60000)) {
      return -1;
    }
    if (out != nullptr) {
      *out = QString::fromUtf8(p.readAllStandardOutput());
    }
    return p.exitCode();
  };
  const QString start = QStringLiteral("--faked-system-time=20260101T000000");
  const QString later = QStringLiteral("--faked-system-time=20260101T010000");
  const auto makeKey = [&](const QString &name) {
    if (gpg({start, QStringLiteral("--passphrase="),
             QStringLiteral("--quick-gen-key"), name, QStringLiteral("ed25519"),
             QStringLiteral("sign"), QStringLiteral("1d")}) != 0) {
      return QString();
    }
    QString out;
    gpg({QStringLiteral("--with-colons"), QStringLiteral("--list-keys"),
         QStringLiteral("--"), name},
        &out);
    static const QRegularExpression fpr(QStringLiteral("^fpr:+([0-9A-F]+):"),
                                        QRegularExpression::MultilineOption);
    return fpr.match(out).captured(1);
  };
  const QString list = home.filePath(QStringLiteral("list"));
  {
    QFile f(list);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write(kSignedListBody) > 0);
  }
  const auto signAs = [&](const QString &fpr, const QString &sig) {
    return gpg({later, QStringLiteral("--yes"), QStringLiteral("--local-user"),
                fpr, QStringLiteral("--detach-sign"), QStringLiteral("-o"), sig,
                QStringLiteral("--"), list}) == 0;
  };
  const QString kept = makeKey(QStringLiteral("Kept <kept@example.invalid>"));
  const QString lost = makeKey(QStringLiteral("Lost <lost@example.invalid>"));
  QVERIFY2(!kept.isEmpty() && !lost.isEmpty(), "gpg could not make the keys");
  const QString keptSig = home.filePath(QStringLiteral("kept.sig"));
  const QString lostSig = home.filePath(QStringLiteral("lost.sig"));
  QVERIFY(signAs(kept, keptSig));
  QVERIFY(signAs(lost, lostSig));
  // Revoke the lost key with the certificate gpg made for it.
  {
    QFile rev(
        home.filePath(QStringLiteral("openpgp-revocs.d/%1.rev").arg(lost)));
    QVERIFY(rev.open(QIODevice::ReadOnly));
    QByteArray cert = rev.readAll();
    cert.replace("\n:-----BEGIN", "\n-----BEGIN");
    QFile out(home.filePath(QStringLiteral("rev.asc")));
    QVERIFY(out.open(QIODevice::WriteOnly) && out.write(cert) == cert.size());
  }
  QCOMPARE(gpg({QStringLiteral("--import"),
                home.filePath(QStringLiteral("rev.asc"))}),
           0);
  {
    QFile conf(home.filePath(QStringLiteral("gpg.conf")));
    QVERIFY(conf.open(QIODevice::WriteOnly));
    QVERIFY(conf.write("trust-model always\n") > 0);
  }

  const GpgIdSigner::Exec exec =
      [&env](const QString &app, const QStringList &args, const QString &input,
             QString *out, QString *err) {
        QProcess p;
        p.setProcessEnvironment(env);
        return Executor::executeBlocking(p, app, args, input, out, err);
      };
  // Control: an expired key that is not revoked still vouches, as gpg calls
  // its signature good.
  QVERIFY2(GpgIdSigner(m_gpgExe, {kept}, exec).verify(kSignedListBody, keptSig),
           "an expired, unrevoked signing key still counts");
  QVERIFY2(
      !GpgIdSigner(m_gpgExe, {lost}, exec).verify(kSignedListBody, lostSig),
      "a revoked key that has also expired must not vouch for a list");
#endif
}

/**
 * @brief Whom the user adds gets the entries the folder had when they saved
 *        the list, not one the pull before the re-encryption brought in or
 *        put in place of another.
 */
void tst_integration::imitatePass_entryPulledWhileAddingAUserIsHeld() {
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (gitExe.isEmpty())
    QSKIP("git not installed");
  RestoreUseGit restoreUseGit;
  QTemporaryDir storeDir;
  QTemporaryDir other;
  QVERIFY(storeDir.isValid() && other.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  const QDir store(storeDir.path());
  const QString team = store.filePath("team");
  const auto writeGpgId = [](const QString &dir, const QStringList &fprs) {
    if (!QDir().mkpath(dir)) {
      return false;
    }
    QFile f(dir + "/.gpg-id");
    const QByteArray payload = (fprs.join('\n') + "\n").toUtf8();
    return f.open(QIODevice::WriteOnly) && f.write(payload) == payload.size();
  };
  const auto user = [](const QString &key) {
    UserInfo u;
    u.key_id = key;
    u.have_secret = true;
    u.enabled = true;
    return u;
  };
  QVERIFY(writeGpgId(storeDir.path(), {m_keyFingerprint}));
  QVERIFY(writeGpgId(team, {m_keyFingerprint}));
  ImitatePass pass;
  AppSettings s = QtPassSettings::load();
  s.useGit = false;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  for (const QString &name :
       {QStringLiteral("secret"), QStringLiteral("minor"),
        QStringLiteral("team/own"), QStringLiteral("team/swapped")}) {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(name, QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  const QString target = team + "/planted.gpg";
  QVERIFY(initGitRepo(storeDir.path(), gitExe));
  QVERIFY(runGit(storeDir.path(), gitExe, {"add", "-A"}));
  QVERIFY(runGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "store"}));
  QString clone;
  QVERIFY(cloneBesideRemote(storeDir.path(), other.path(), gitExe, &clone));
  s.gitExecutable = gitExe;
  s.useGit = true;
  s.addGPGId = true;
  s.autoPull = true;
  s.autoPush = false;
  pass.init(s);
  pass.updateEnv();
  QtPassSettings::save(s);
  const QByteArray secret = readFileBytes(store.filePath("secret.gpg"));
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(!sub2.isEmpty());
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  QSignalSpy critical(&pass, &Pass::critical);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  // One entry brought in, one put in place of the folder's own.
  for (const QString &name : {QStringLiteral("/team/planted.gpg"),
                              QStringLiteral("/team/swapped.gpg")}) {
    QFile::remove(clone + name);
    QVERIFY(QFile::copy(clone + "/secret.gpg", clone + name));
  }
  QVERIFY(runGit(clone, gitExe, {"add", "-A"}));
  QVERIFY(runGit(clone, gitExe, {"commit", "-q", "-m", "swap"}));
  QVERIFY(runGit(clone, gitExe, {"push", "-q"}));
  pass.Init(team + QLatin1Char('/'),
            {user(m_keyFingerprint), user(m_keyFingerprint2)});
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  QVERIFY2(critical.isEmpty(),
           qPrintable(critical.isEmpty() ? QString()
                                         : critical.first().at(1).toString()));
  QVERIFY2(QFile::exists(target), "the pull did not bring the entry");
  // Control: the folder's own entry did follow the list.
  QVERIFY(
      recipientKeyIds(m_gnupgHome.path(), team + "/own.gpg").contains(sub2));
  const QString swapped = team + "/swapped.gpg";
  for (const QString &file : {target, swapped}) {
    QVERIFY2(!recipientKeyIds(m_gnupgHome.path(), file).contains(sub2),
             "the pulled entry was re-encrypted without a question");
    QCOMPARE(readFileBytes(file), secret);
  }
  QCOMPARE(unexpected.count(), 1);
  QStringList left = unexpected.first().at(1).toStringList();
  left.sort();
  QCOMPARE(left, QStringList({target, swapped}));
}

/**
 * @brief Agreeing to re-encrypt an entry holds for the bytes the user was
 *        shown: other bytes the pull puts there are asked about again.
 */
void tst_integration::imitatePass_agreedEntryChangedByThePullIsHeld() {
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (gitExe.isEmpty())
    QSKIP("git not installed");
  RestoreUseGit restoreUseGit;
  QTemporaryDir storeDir;
  QTemporaryDir other;
  QVERIFY(storeDir.isValid() && other.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  const QDir store(storeDir.path());
  const QString team = store.filePath("team");
  const auto writeGpgId = [](const QString &dir, const QStringList &fprs) {
    if (!QDir().mkpath(dir)) {
      return false;
    }
    QFile f(dir + "/.gpg-id");
    const QByteArray payload = (fprs.join('\n') + "\n").toUtf8();
    return f.open(QIODevice::WriteOnly) && f.write(payload) == payload.size();
  };
  const auto user = [](const QString &key) {
    UserInfo u;
    u.key_id = key;
    u.have_secret = true;
    u.enabled = true;
    return u;
  };
  QVERIFY(writeGpgId(storeDir.path(), {m_keyFingerprint}));
  QVERIFY(writeGpgId(team, {m_keyFingerprint, m_keyFingerprint2}));
  ImitatePass pass;
  AppSettings s = QtPassSettings::load();
  s.useGit = false;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  for (const QString &name : {QStringLiteral("secret"), QStringLiteral("minor"),
                              QStringLiteral("team/own")}) {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(name, QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  const QString target = team + "/planted.gpg";
  QVERIFY(QFile::copy(store.filePath("minor.gpg"), target));
  QVERIFY(initGitRepo(storeDir.path(), gitExe));
  QVERIFY(runGit(storeDir.path(), gitExe, {"add", "-A"}));
  QVERIFY(runGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "store"}));
  QString clone;
  QVERIFY(cloneBesideRemote(storeDir.path(), other.path(), gitExe, &clone));
  s.gitExecutable = gitExe;
  s.useGit = true;
  s.addGPGId = true;
  s.autoPull = true;
  s.autoPush = false;
  pass.init(s);
  pass.updateEnv();
  QtPassSettings::save(s);
  const QByteArray secret = readFileBytes(store.filePath("secret.gpg"));
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(!sub2.isEmpty());
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  QSignalSpy critical(&pass, &Pass::critical);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.Init(team + QLatin1Char('/'),
            {user(m_keyFingerprint), user(m_keyFingerprint2)});
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  QCOMPARE(unexpected.count(), 1);
  QCOMPARE(unexpected.first().at(1).toStringList(), QStringList{target});
  QFile::remove(clone + "/team/planted.gpg");
  QVERIFY(QFile::copy(clone + "/secret.gpg", clone + "/team/planted.gpg"));
  QVERIFY(runGit(clone, gitExe, {"add", "-A"}));
  QVERIFY(runGit(clone, gitExe, {"commit", "-q", "-m", "swap"}));
  QVERIFY(runGit(clone, gitExe, {"push", "-q"}));
  unexpected.clear();
  endSpy.clear();
  pass.reencryptAlso(team, {target}, QtPassSettings::load());
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  QVERIFY2(critical.isEmpty(),
           qPrintable(critical.isEmpty() ? QString()
                                         : critical.first().at(1).toString()));
  QVERIFY2(QFile::exists(target), "the pull did not bring the entry");
  // Control: the folder's own entry did follow the list.
  QVERIFY(
      recipientKeyIds(m_gnupgHome.path(), team + "/own.gpg").contains(sub2));
  QVERIFY2(!recipientKeyIds(m_gnupgHome.path(), target).contains(sub2),
           "the pulled entry was re-encrypted without a question");
  QCOMPARE(readFileBytes(target), secret);
  QCOMPARE(unexpected.count(), 1);

  // Nor does the answer hold for another list than the one they were asked
  // about.
  {
    QFile list(clone + "/team/.gpg-id");
    QVERIFY(list.open(QIODevice::WriteOnly));
    list.write((m_keyFingerprint2 + "\n").toUtf8());
  }
  QVERIFY(runGit(clone, gitExe, {"commit", "-q", "-a", "-m", "list"}));
  QVERIFY(runGit(clone, gitExe, {"push", "-q"}));
  unexpected.clear();
  endSpy.clear();
  pass.reencryptAlso(team, {target}, QtPassSettings::load());
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  QVERIFY2(
      !readFileBytes(team + "/.gpg-id").contains(m_keyFingerprint.toUtf8()),
      "the pull did not change the list");
  QCOMPARE(readFileBytes(target), secret);
  QVERIFY(unexpected.count() == 1 &&
          unexpected.first().at(1).toStringList().contains(target));
}

/**
 * @brief Whether the pull also takes the list away where the entry landed, so
 *        that the one above applies.
 */
void tst_integration::imitatePass_heldMovedEntryKeepsThePushWaiting_data() {
  QTest::addColumn<bool>("listGone");
  QTest::newRow("list stays") << false;
  QTest::newRow("list gone") << true;
}

/**
 * @brief A moved entry the pull changed is held, and whoever was only on the
 *        list it came from still reads it: the automatic push waits for the
 *        answer, and goes once the user agreed to what is there then.
 */
void tst_integration::imitatePass_heldMovedEntryKeepsThePushWaiting() {
  QFETCH(bool, listGone);
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (gitExe.isEmpty())
    QSKIP("git not installed");
  RestoreUseGit restoreUseGit;
  QTemporaryDir storeDir;
  QTemporaryDir other;
  QVERIFY(storeDir.isValid() && other.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  const QDir store(storeDir.path());
  const auto writeGpgId = [&store](const QString &dir, const QString &fpr) {
    if (!store.mkpath(dir)) {
      return false;
    }
    QFile f(store.filePath(dir + "/.gpg-id"));
    const QByteArray payload = (fpr + "\n").toUtf8();
    return f.open(QIODevice::WriteOnly) && f.write(payload) == payload.size();
  };
  QVERIFY(writeGpgId(QStringLiteral("."), m_keyFingerprint));
  QVERIFY(writeGpgId(QStringLiteral("theirs"), m_keyFingerprint2));
  QVERIFY(writeGpgId(QStringLiteral("mine"), m_keyFingerprint));

  ImitatePass pass;
  AppSettings s = QtPassSettings::load();
  s.useGit = false;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  for (const QString &name :
       {QStringLiteral("theirs/x"), QStringLiteral("theirs/other")}) {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(name, name + QLatin1Char('\n'), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  QVERIFY(initGitRepo(storeDir.path(), gitExe));
  QVERIFY(runGit(storeDir.path(), gitExe, {"add", "-A"}));
  QVERIFY(runGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "store"}));
  QString clone;
  QVERIFY(cloneBesideRemote(storeDir.path(), other.path(), gitExe, &clone));
  // Another entry key2 reads, in place of the one the user moves.
  QVERIFY(QFile::remove(clone + "/theirs/x.gpg"));
  QVERIFY(QFile::copy(clone + "/theirs/other.gpg", clone + "/theirs/x.gpg"));
  if (listGone) {
    QVERIFY(QFile::remove(clone + "/mine/.gpg-id"));
  }
  QVERIFY(runGit(clone, gitExe, {"commit", "-q", "-a", "-m", "swap"}));
  QVERIFY(runGit(clone, gitExe, {"push", "-q"}));

  s.gitExecutable = gitExe;
  s.useGit = true;
  s.autoPull = true;
  s.autoPush = true;
  pass.init(s);
  pass.updateEnv();
  const auto pushed = [&]() {
    QString files;
    return runGit(other.path() + "/remote.git", gitExe,
                  {"ls-tree", "-r", "--name-only", "HEAD"}, &files) &&
           files.contains(QStringLiteral("mine/x.gpg"));
  };
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  const QString landed = store.filePath("mine/x.gpg");
  pass.Move(store.filePath("theirs/x.gpg"), landed, false);
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  QCOMPARE(unexpected.count(), 1);
  QCOMPARE(unexpected.first().at(1).toStringList(), QStringList{landed});
  QVERIFY2(pass.autoPushHeld(), "key2, not on this list, still reads it");
  QTest::qWait(1000);
  QVERIFY2(!pushed(), "pushed before the user answered");

  if (!listGone) {
    // The run after the answer pulls yet another one, which only someone on
    // neither list reads: not what the user agreed to, so it is asked about
    // again and the push still waits.
    const QString key4 = generateNamedTestKey(
        m_gnupgHome.path(), "QtPass Fourth Key", "qtpass-test4@localhost");
    QVERIFY(!key4.isEmpty());
    QCOMPARE(runGpg(m_gnupgHome.path(),
                    {"--batch", "--yes", "--trust-model", "always", "-r", key4,
                     "-o", clone + "/theirs/x.gpg", "-e"},
                    QStringLiteral("other\n")),
             0);
    QVERIFY(runGit(clone, gitExe, {"commit", "-q", "-a", "-m", "again"}));
    QVERIFY(runGit(clone, gitExe, {"push", "-q"}));
    const QByteArray replacement = readFileBytes(clone + "/theirs/x.gpg");
    endSpy.clear();
    pass.reencryptAlso(unexpected.first().at(0).toString(), {landed}, s);
    QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
    QCOMPARE(readFileBytes(landed), replacement);
    QCOMPARE(unexpected.count(), 2);
    QVERIFY2(pass.autoPushHeld(), "the entry still waits for an answer");
    QTest::qWait(1000);
    QVERIFY2(!pushed(), "pushed before the user answered");
  }

  endSpy.clear();
  pass.reencryptAlso(unexpected.first().at(0).toString(), {landed}, s);
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  QVERIFY(!recipientKeyIds(m_gnupgHome.path(), landed)
               .contains(
                   encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2)));
  QVERIFY2(!pass.autoPushHeld(), "nothing of the move is left to do");
  QTRY_VERIFY_WITH_TIMEOUT(pushed(), 15000);
}

/**
 * @brief The user saves a folder's list again after cancelling the run of an
 *        earlier save: whom either save added gains the entries that save
 *        found, rewritten by the first run or not. An entry that came in
 *        between is new to whom the first one added, and is held.
 */
void tst_integration::imitatePass_savingAfterACancelledRunAsksOnlyWhatIsNew() {
  RestoreUseGit restoreUseGit;
  const QString key3 = generateNamedTestKey(
      m_gnupgHome.path(), "QtPass Third Key", "qtpass-test3@localhost");
  QVERIFY(!key3.isEmpty());
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  const QString team = storeDir.path() + "/team";
  for (const QString &dir : {storeDir.path(), team}) {
    QVERIFY(QDir().mkpath(dir));
    QFile f(dir + "/.gpg-id");
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write((m_keyFingerprint + "\n").toUtf8());
  }
  const auto user = [](const QString &key) {
    UserInfo u;
    u.key_id = key;
    u.have_secret = true;
    u.enabled = true;
    return u;
  };
  ImitatePass pass;
  AppSettings s = QtPassSettings::load();
  s.useGit = false;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  for (const QString &name :
       {QStringLiteral("secret"), QStringLiteral("team/a"),
        QStringLiteral("team/b"), QStringLiteral("team/c")}) {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(name, QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  const QString sub3 = encryptionSubkeyId(m_gnupgHome.path(), key3);
  QVERIFY(!sub2.isEmpty() && !sub3.isEmpty());
  const QStringList own{team + "/a.gpg", team + "/b.gpg", team + "/c.gpg"};
  const auto howManyRead = [&](const QString &sub) {
    return std::count_if(own.cbegin(), own.cend(), [&](const QString &file) {
      return recipientKeyIds(m_gnupgHome.path(), file).contains(sub);
    });
  };

  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  // In the worker, so the run stops after its first entry.
  const auto stop = connect(
      &pass, &ImitatePass::reencryptProgress, &pass,
      [&pass](int current) {
        if (current == 1) {
          pass.cancelReencryptPath();
        }
      },
      Qt::DirectConnection);
  pass.Init(team + QLatin1Char('/'),
            {user(m_keyFingerprint), user(m_keyFingerprint2)});
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  disconnect(stop);
  QCOMPARE(howManyRead(sub2), 1);

  // As if that run's pull had brought it in.
  const QString planted = team + "/planted.gpg";
  QVERIFY(QFile::copy(storeDir.path() + "/secret.gpg", planted));
  unexpected.clear();
  endSpy.clear();
  pass.Init(team + QLatin1Char('/'),
            {user(m_keyFingerprint), user(m_keyFingerprint2), user(key3)});
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  QCOMPARE(unexpected.count(), 1);
  QCOMPARE(unexpected.first().at(1).toStringList(), QStringList{planted});
  QCOMPARE(howManyRead(sub2), 3);
  QCOMPARE(howManyRead(sub3), 3);
  QVERIFY(!recipientKeyIds(m_gnupgHome.path(), planted).contains(sub2));
}

/**
 * @brief What the user moves or copies: an entry, or a folder, with the path
 *        it is to have and the entry to look at afterwards.
 */
void tst_integration::
    imitatePass_readerThePullAddsWhereItLandsIsAskedAbout_data() {
  QTest::addColumn<bool>("move");
  QTest::addColumn<QString>("source");
  QTest::addColumn<QString>("dest");
  QTest::addColumn<QString>("landed");
  QTest::newRow("entry moved")
      << true << QStringLiteral("mine/x.gpg") << QStringLiteral("team/x.gpg")
      << QStringLiteral("team/x.gpg");
  QTest::newRow("folder moved")
      << true << QStringLiteral("mine") << QStringLiteral("team/mine")
      << QStringLiteral("team/mine/x.gpg");
  QTest::newRow("entry copied")
      << false << QStringLiteral("mine/x.gpg") << QStringLiteral("team/x.gpg")
      << QStringLiteral("team/x.gpg");
}

/**
 * @brief The user moves or copies something to a folder for whom its list
 *        named then. Someone the run's own pull adds to that list gains it
 *        only once the user agrees.
 */
void tst_integration::imitatePass_readerThePullAddsWhereItLandsIsAskedAbout() {
  QFETCH(bool, move);
  QFETCH(QString, source);
  QFETCH(QString, dest);
  QFETCH(QString, landed);
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (gitExe.isEmpty())
    QSKIP("git not installed");
  RestoreUseGit restoreUseGit;
  QTemporaryDir storeDir;
  QTemporaryDir other;
  QVERIFY(storeDir.isValid() && other.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  const QDir store(storeDir.path());
  const auto writeGpgId = [](const QString &dir, const QStringList &lines) {
    if (!QDir().mkpath(dir)) {
      return false;
    }
    QFile f(dir + "/.gpg-id");
    const QByteArray payload = (lines.join('\n') + "\n").toUtf8();
    return f.open(QIODevice::WriteOnly) && f.write(payload) == payload.size();
  };
  QVERIFY(writeGpgId(storeDir.path(), {m_keyFingerprint}));
  QVERIFY(writeGpgId(store.filePath("team"), {m_keyFingerprint}));
  QVERIFY(store.mkpath(QStringLiteral("mine")));
  ImitatePass pass;
  AppSettings s = QtPassSettings::load();
  s.useGit = false;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(QStringLiteral("mine/x"), QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  QVERIFY(initGitRepo(storeDir.path(), gitExe));
  QVERIFY(runGit(storeDir.path(), gitExe, {"add", "-A"}));
  QVERIFY(runGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "store"}));
  QString clone;
  QVERIFY(cloneBesideRemote(storeDir.path(), other.path(), gitExe, &clone));
  QVERIFY(writeGpgId(clone + "/team", {m_keyFingerprint, m_keyFingerprint2}));
  QVERIFY(runGit(clone, gitExe, {"commit", "-q", "-a", "-m", "list"}));
  QVERIFY(runGit(clone, gitExe, {"push", "-q"}));

  s.gitExecutable = gitExe;
  s.useGit = true;
  s.autoPull = true;
  s.autoPush = false;
  pass.init(s);
  pass.updateEnv();
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(!sub2.isEmpty());
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  QSignalSpy critical(&pass, &Pass::critical);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  if (move) {
    pass.Move(store.filePath(source), store.filePath(dest), false);
  } else {
    pass.Copy(store.filePath(source), store.filePath(dest), false);
  }
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  QVERIFY2(critical.isEmpty(),
           qPrintable(critical.isEmpty() ? QString()
                                         : critical.first().at(1).toString()));
  QVERIFY2(readFileBytes(store.filePath("team/.gpg-id"))
               .contains(m_keyFingerprint2.toUtf8()),
           "the pull did not bring the list");
  const QString file = store.filePath(landed);
  QVERIFY2(!recipientKeyIds(m_gnupgHome.path(), file).contains(sub2),
           "handed to whom the pull added, without a question");
  QCOMPARE(unexpected.count(), 1);
  QCOMPARE(unexpected.first().at(1).toStringList(), QStringList{file});

  endSpy.clear();
  pass.reencryptAlso(unexpected.first().at(0).toString(), {file}, s);
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  QCOMPARE(unexpected.count(), 1);
  QVERIFY(recipientKeyIds(m_gnupgHome.path(), file).contains(sub2));
}

/**
 * @brief Adding key2 is cancelled half-way and undone by a second save. An
 *        entry that save leaves for the user, and key2 still reads, keeps the
 *        automatic push waiting: key2 was on the list in between.
 */
void tst_integration::imitatePass_whoALaterSaveRemovesKeepsThePushWaiting() {
  RestoreUseGit restoreUseGit;
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  const QString team = storeDir.path() + "/team";
  const QString theirs = storeDir.path() + "/theirs";
  const auto writeGpgId = [](const QString &dir, const QString &fpr) {
    if (!QDir().mkpath(dir)) {
      return false;
    }
    QFile f(dir + "/.gpg-id");
    const QByteArray payload = (fpr + "\n").toUtf8();
    return f.open(QIODevice::WriteOnly) && f.write(payload) == payload.size();
  };
  QVERIFY(writeGpgId(storeDir.path(), m_keyFingerprint));
  QVERIFY(writeGpgId(team, m_keyFingerprint));
  QVERIFY(writeGpgId(theirs, m_keyFingerprint2));
  const auto user = [](const QString &key) {
    UserInfo u;
    u.key_id = key;
    u.have_secret = true;
    u.enabled = true;
    return u;
  };
  ImitatePass pass;
  AppSettings s = QtPassSettings::load();
  s.useGit = false;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  for (const QString &name :
       {QStringLiteral("team/a"), QStringLiteral("team/b"),
        QStringLiteral("theirs/x")}) {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(name, QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  // In the worker, so the run stops after its first entry.
  const auto stop = connect(
      &pass, &ImitatePass::reencryptProgress, &pass,
      [&pass](int current) {
        if (current == 1) {
          pass.cancelReencryptPath();
        }
      },
      Qt::DirectConnection);
  pass.Init(team + QLatin1Char('/'),
            {user(m_keyFingerprint), user(m_keyFingerprint2)});
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  disconnect(stop);

  // Only key2 reads it: it would gain key1, so it is left.
  const QString left = team + "/x.gpg";
  QVERIFY(QFile::copy(theirs + "/x.gpg", left));
  unexpected.clear();
  endSpy.clear();
  pass.Init(team + QLatin1Char('/'), {user(m_keyFingerprint)});
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  QCOMPARE(unexpected.count(), 1);
  QCOMPARE(unexpected.first().at(1).toStringList(), QStringList{left});
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  for (const QString &name :
       {QStringLiteral("/a.gpg"), QStringLiteral("/b.gpg")}) {
    QVERIFY(!recipientKeyIds(m_gnupgHome.path(), team + name).contains(sub2));
  }
  QVERIFY2(pass.autoPushHeld(), "key2, removed again, still reads it");
}

/**
 * @brief Names of the sub-folder, one that looks like an entry included.
 */
void tst_integration::
    imitatePass_subfolderWhoseListThePullRemovesIsHeld_data() {
  QTest::addColumn<QString>("sub");
  QTest::newRow("plain name") << QStringLiteral("/sub");
  QTest::newRow("named like an entry") << QStringLiteral("/x.gpg");
}

/**
 * @brief The user adds key2 to a folder, not to a sub-folder that has a list
 *        of its own. When the run's pull removes that list, the folder's
 *        applies there too; key2 gains the entry only once the user agrees.
 */
void tst_integration::imitatePass_subfolderWhoseListThePullRemovesIsHeld() {
  QFETCH(QString, sub);
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (gitExe.isEmpty())
    QSKIP("git not installed");
  RestoreUseGit restoreUseGit;
  QTemporaryDir storeDir;
  QTemporaryDir other;
  QVERIFY(storeDir.isValid() && other.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  const QString team = storeDir.path() + "/team";
  for (const QString &dir : {storeDir.path(), team, team + sub}) {
    QVERIFY(QDir().mkpath(dir));
    QFile f(dir + "/.gpg-id");
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write((m_keyFingerprint + "\n").toUtf8());
  }
  const auto user = [](const QString &key) {
    UserInfo u;
    u.key_id = key;
    u.have_secret = true;
    u.enabled = true;
    return u;
  };
  ImitatePass pass;
  AppSettings s = QtPassSettings::load();
  s.useGit = false;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  for (const QString &name :
       {QStringLiteral("team/own"),
        QStringLiteral("team") + sub + QStringLiteral("/x")}) {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(name, QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  QVERIFY(initGitRepo(storeDir.path(), gitExe));
  QVERIFY(runGit(storeDir.path(), gitExe, {"add", "-A"}));
  QVERIFY(runGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "store"}));
  QString clone;
  QVERIFY(cloneBesideRemote(storeDir.path(), other.path(), gitExe, &clone));
  QVERIFY(QFile::remove(clone + "/team" + sub + "/.gpg-id"));
  QVERIFY(runGit(clone, gitExe, {"commit", "-q", "-a", "-m", "list"}));
  QVERIFY(runGit(clone, gitExe, {"push", "-q"}));
  s.gitExecutable = gitExe;
  s.useGit = true;
  s.addGPGId = true;
  s.autoPull = true;
  s.autoPush = false;
  pass.init(s);
  pass.updateEnv();
  QtPassSettings::save(s);
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(!sub2.isEmpty());
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.Init(team + QLatin1Char('/'),
            {user(m_keyFingerprint), user(m_keyFingerprint2)});
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  QVERIFY2(!QFile::exists(team + sub + "/.gpg-id"),
           "the pull did not remove the list");
  // Control: the folder's own entry did follow the list.
  QVERIFY(
      recipientKeyIds(m_gnupgHome.path(), team + "/own.gpg").contains(sub2));
  const QString file = team + sub + "/x.gpg";
  QVERIFY2(!recipientKeyIds(m_gnupgHome.path(), file).contains(sub2),
           "handed to key2 without a question");
  QCOMPARE(unexpected.count(), 1);
  QCOMPARE(unexpected.first().at(1).toStringList(), QStringList{file});
}

QTEST_MAIN(tst_integration)
#include "tst_integration.moc"
