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

#include <QAbstractItemModel>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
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

#include "../../../src/enums.h"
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

private Q_SLOTS:
  void imitatePass_entryPulledWhileAddingAUserIsHeld();
  void imitatePass_subfolderWhoseListThePullRemovesIsHeld();
  void imitatePass_agreedEntryChangedByThePullIsHeld();
  void imitatePass_listChangedByThePullAddsNobody();
  void imitatePass_readerThePullAddsLaterIsAskedAbout_data();
  void imitatePass_readerThePullAddsLaterIsAskedAbout();
  void imitatePass_linkToADeviceDoesNotStopTheUsersDialog();
  void imitatePass_entryTooLargeToHashIsReported();
  void imitatePass_linkedListThePullChangesIsAskedAbout();
  void imitatePass_yesDoesNotCoverAKeyThatCameLater();
  void initTestCase();
  void cleanupTestCase();

  // ImitatePass backend
  void imitatePass_insertAndShow();
  void imitatePass_addressLineMatchesOnlyThatAddress();
  void imitatePass_insertAndGrep();
  void imitatePass_grepSkipsUndecryptableFiles();
  void imitatePass_insertMoveAndShow();
  void imitatePass_insertCopyAndShow();
  void imitatePass_copyOntoFolderAndShow();
  void imitatePass_copyOntoExistingEntryClash();
  void imitatePass_copyIntoFolderReencryptsToFolderKey();
  void imitatePass_reencryptAsksBeforeGivingAnEntryNewReaders();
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
  void imitatePass_insertIgnoresGpgConfEncryptTo();
  void imitatePass_reencryptIgnoresGpgConfEncryptTo();
  void imitatePass_reencryptPreservesPerFolderRecipients();
  void imitatePass_reencryptIncludesDotNamedEntries();
  void imitatePass_reencryptKeyListingWritesNoFile();
  void imitatePass_removeLinkedFolderKeepsTarget();
  void imitatePass_ignoredEntryIsStillCommitted();
  void imitatePass_gitAttributesPinnedForStore();
  void gitAttributesPinnedForWorktreeAndNestedStores();
  void gitAttributesPinFollowsNoLink();
  void mainWindow_selectingEntryShowsDecryptedContent();
  void mainWindow_editEntryThroughModalDialogUpdatesContent();
  void mainWindow_failedAutoPushAfterSaveStaysOnScreen();

  // UTF-8 and unicode handling
  void imitatePass_utf8Characters();

  // Edge cases
  void imitatePass_longPassword();
  void imitatePass_multilineContent();

  // RealPass backend (skipped if `pass` not installed)
  void realPass_insertAndShow();
  void realPass_insertAndGrep();
  void realPass_removeLinkedFolderRefusedKeepsTarget();
  void realPass_copyThroughLinkRefused();
  void realPass_dashNameDoesNotEscapeStore();
  void realPass_misreadListRefused();
  void realPass_pushedBareRepoDoesNotRunCommand();
  void realPass_moveJudgedWherePassWrites();
  void realPass_copyOfAFolderWithALinkRefused();

  // pass-otp (skipped if extension not installed)
  void imitatePass_otpGenerate();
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
  qRegisterMetaType<GrepResults>("GrepResults");
  qRegisterMetaType<GrepResults>(
      "QList<QPair<QString,QStringList>>"); // Qt5 fallback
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
  pass.Insert(entryName, entryContent, false);
  QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(insertErrorSpy));

  // Verify the .gpg file was created.
  const QString expectedFile = storeDir.path() + "/" + entryName + ".gpg";
  QVERIFY2(QFile::exists(expectedFile), "encrypted file should exist");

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
// ImitatePass::grepMatchFile(): when gpg returns non-zero on a corrupt /
// foreign .gpg file inside the store, grepScanStore must drop that file's
// results and keep walking — not abort the whole scan or surface garbage.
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
  // non-zero exit on the garbage payload, grepMatchFile must throw away
  // the would-be plaintext (including the embedded "token" substring)
  // and grepScanStore must continue past the failure.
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
  // bytes — gpg failed to decrypt them, so grepMatchFile returned empty.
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
  // Regression for #1682: a drag-and-drop copy hands the *folder* to the
  // backend (the pass CLI needs it that way). ImitatePass::Copy used to pass
  // that folder straight to QFile::copy, which cannot write a directory, so
  // every copy onto a folder failed. It must land as <folder>/<entry>.gpg.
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
  // Without git, Copy is synchronous — no finishedCopy signal emitted.
  pass.Copy(src, folder, false);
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

  // Copying onto the folder again without force must refuse: the folder
  // itself is a valid destination, so only the resolved file reveals the
  // clash, and the existing entry must stay byte-for-byte as it was.
  const QByteArray before = readFileBytes(dst);
  pass.Copy(src, folder, false);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy[0][0].toString(), QStringLiteral("Copy failed"));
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

  // With force the existing entry is overwritten by the copy. On this branch
  // Copy re-encrypts the folder synchronously afterwards, which rewrites the
  // source's ciphertext too, so check that it survives rather than its bytes.
  pass.Copy(src, dst, true);
  QCOMPARE(criticalSpy.count(), 1);
  QVERIFY2(QFile::exists(src), "source must survive a forced copy");
  QVERIFY2(readFileBytes(dst) != dstBytes,
           "force copy should overwrite the target");

  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(QStringLiteral("taken"));
  QVERIFY2(waitForSignal(showSpy), "finishedShow not emitted after copy");
  QVERIFY2(showSpy[0][0].toString().contains("copyme"),
           "overwritten entry should now hold the copied content");

  // Copying an entry onto its own folder resolves to the entry itself; with
  // force that must not delete the only copy.
  const QByteArray copied = readFileBytes(dst);
  pass.Copy(dst, storeDir.path(), true);
  QCOMPARE(criticalSpy.count(), 2);
  QCOMPARE(criticalSpy[1][0].toString(), QStringLiteral("Copy failed"));
  QVERIFY2(QFile::exists(dst),
           "source must survive a copy onto its own folder");
  QCOMPARE(readFileBytes(dst), copied);
}

/**
 * @brief Re-encrypting a folder leaves an entry that would become readable
 *        by someone on its list who cannot read it now (a copy planted from
 *        a folder they are not on), names it, and re-encrypts it only once
 *        the user agrees. Whom the change adds still gains every entry (scan
 *        finding ANT-2026-SEN4VBBB).
 */
void tst_integration::imitatePass_reencryptAsksBeforeGivingAnEntryNewReaders() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  auto writeGpgId = [](const QString &dir, const QStringList &fprs) -> bool {
    QDir().mkpath(dir);
    QFile f(QDir::cleanPath(dir + "/.gpg-id"));
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
      return false;
    const QByteArray payload = (fprs.join('\n') + "\n").toUtf8();
    return f.write(payload) == payload.size();
  };
  const QString own = QDir::cleanPath(storeDir.path() + "/own");
  const QString team = QDir::cleanPath(storeDir.path() + "/team");
  QVERIFY(writeGpgId(storeDir.path(), {m_keyFingerprint}));
  QVERIFY(writeGpgId(own, {m_keyFingerprint}));
  QVERIFY(writeGpgId(team, {m_keyFingerprint, m_keyFingerprint2}));

  ImitatePass pass;
  {
    AppSettings s = QtPassSettings::load();
    pass.init(s);
    pass.updateEnv();
  }
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(QStringLiteral("own/secret"), QStringLiteral("s\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  const QString sub1 = encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint);
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(!sub1.isEmpty() && !sub2.isEmpty());

  // A copy pushed into team/: readable by the first key only.
  const QString planted = QDir::cleanPath(team + "/planted.gpg");
  QVERIFY(QFile::copy(QDir::cleanPath(own + "/secret.gpg"), planted));
  UserInfo first;
  first.key_id = m_keyFingerprint;
  first.enabled = true;
  UserInfo second;
  second.key_id = m_keyFingerprint2;
  second.enabled = true;
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.Init(team + QLatin1Char('/'), {first, second});
    QVERIFY(waitForSignal(endSpy, 60000));
  }
  QCOMPARE(unexpected.count(), 1);
  QCOMPARE(unexpected.first().at(1).toStringList(), QStringList{planted});
  QStringList ids = recipientKeyIds(m_gnupgHome.path(), planted);
  QVERIFY2(!ids.contains(sub2),
           qPrintable(QStringLiteral("the planted copy must not be handed to "
                                     "the second key unasked, got: %1")
                          .arg(ids.join(','))));

  // The user agrees.
  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.reencryptAlso(team, {planted});
    QVERIFY(waitForSignal(endSpy, 60000));
  }
  ids = recipientKeyIds(m_gnupgHome.path(), planted);
  QVERIFY2(ids.contains(sub2), qPrintable(ids.join(',')));

  // Adding someone in Users gives them every entry, unasked.
  const QString solo = QDir::cleanPath(storeDir.path() + "/solo");
  QVERIFY(writeGpgId(solo, {m_keyFingerprint}));
  {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(QStringLiteral("solo/entry"), QStringLiteral("e\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  unexpected.clear();
  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.Init(solo + QLatin1Char('/'), {first, second});
    QVERIFY(waitForSignal(endSpy, 60000));
  }
  QCOMPARE(unexpected.count(), 0);
  ids =
      recipientKeyIds(m_gnupgHome.path(), QDir::cleanPath(solo + "/entry.gpg"));
  QVERIFY2(ids.contains(sub1) && ids.contains(sub2), qPrintable(ids.join(',')));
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
    pass.Copy(src, subDir, false);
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

// A symbolic link inside the store that points to a directory outside it (such
// a link can arrive with a `git pull` from a shared store) must not be followed
// when the "folder" is deleted: only the link goes, its target stays whole.
void tst_integration::imitatePass_removeLinkedFolderKeepsTarget() {
#ifdef Q_OS_WIN
  QSKIP("POSIX symlink semantics; Windows junction handling differs");
#else
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);

  // A directory outside the store, with a file in it, standing in for the
  // victim's own data (for example ~/Documents).
  QTemporaryDir outsideDir;
  QVERIFY(outsideDir.isValid());
  const QString outsideFile = outsideDir.path() + "/important.txt";
  {
    QFile f(outsideFile);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    QVERIFY(f.write("keep me\n") > 0);
  }

  // The pulled link: a "folder" in the store that is really the outside dir.
  // Deleted as a folder the way the UI asks for it, with a trailing
  // separator (Util::getDir()), through which lstat() follows the link, and
  // without one.
  const QString linkInStore = storeDir.path() + "/Shared";
  for (const QString &name :
       {QStringLiteral("Shared/"), QStringLiteral("Shared")}) {
    QVERIFY2(QFile::link(outsideDir.path(), linkInStore),
             "failed to create the symbolic link for the test");
    QVERIFY(QFileInfo(linkInStore).isSymLink());

    pass.Remove(name, true);

    QVERIFY2(QFile::exists(outsideFile),
             qPrintable(name + ": the link's target outside the store must "
                               "not be emptied"));
    QVERIFY2(!QFileInfo(linkInStore).isSymLink(),
             qPrintable(name + ": the link itself should be removed"));
  }

  // What the tree shows under the link lies outside the store as well: a
  // folder and an entry there are refused, not deleted in the target.
  QVERIFY(QDir(outsideDir.path()).mkpath(QStringLiteral("sub")));
  const QString outsideSubFile = outsideDir.path() + "/sub/inner.gpg";
  const QString outsideEntry = outsideDir.path() + "/x.gpg";
  for (const QString &f : {outsideSubFile, outsideEntry}) {
    QFile file(f);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QVERIFY(file.write("ciphertext") > 0);
  }
  QVERIFY(QFile::link(outsideDir.path(), linkInStore));
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  pass.Remove(QStringLiteral("Shared/sub/"), true);
  pass.Remove(QStringLiteral("Shared/x"), false);
  QCOMPARE(criticalSpy.count(), 2);
  QVERIFY2(QFile::exists(outsideSubFile),
           "a folder under the link must not be emptied in the target");
  QVERIFY2(QFile::exists(outsideEntry),
           "an entry under the link must not be deleted in the target");
  QVERIFY(QFileInfo(linkInStore).isSymLink());
#endif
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
  RestoreUseGit() : orig(QtPassSettings::isUseGit()) {}
  ~RestoreUseGit() {
    AppSettings s = QtPassSettings::load();
    s.useGit = orig;
    QtPassSettings::save(s);
  }
};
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

// A co-writer can push a .gitattributes (e.g. "*.gpg text" or a
// working-tree-encoding) that makes Git rewrite the ciphertext QtPass commits
// so it no longer decrypts. QtPass pins byte-for-byte attributes for its own
// files in the repo-private info/attributes, which outranks the in-tree file.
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

  // A plain repository folder gets the pin, as a regular file.
  QVERIFY(plant());
  pass.updateEnv();
  QVERIFY2(bytesOf(attributes).contains(pinned), bytesOf(attributes));
  QVERIFY(!QFileInfo(attributes).isSymLink());
  // The user's own lines stay, and a pin with Windows line ends counts.
  const QByteArray block = bytesOf(attributes);
  QByteArray windows = "*.txt text\n" + block;
  windows.replace("\n", "\r\n");
  QVERIFY(put(attributes, windows));
  pass.updateEnv();
  QCOMPARE(bytesOf(attributes), windows);
  QVERIFY(put(attributes, "*.txt text\n"));
  pass.updateEnv();
  QCOMPARE(bytesOf(attributes), "*.txt text\n" + block);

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

// Scan finding ANT-2026-JWPWADT4 on 1.8: the pin was written only when the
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
  const auto pin = [](const QString &store, bool useGit = true) {
    AppSettings s;
    s.passStore = store;
    s.useGit = useGit;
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

  // With Git off in QtPass, or above a GIT_CEILING_DIRECTORIES entry (where
  // Git stops looking too), a larger repository is left alone: a store
  // without a repository of its own under a dotfiles repository in $HOME.
  QVERIFY(QDir().mkpath(outer + QStringLiteral("/plain")));
  QVERIFY(QDir().mkpath(outer + QStringLiteral("/ceiled")));
  pin(outer + QStringLiteral("/plain"), false);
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
  // to disk — a git command run in the wrong directory would leave it
  // untracked. (The copy's re-encryption commit is synchronous, so by now the
  // file is in the repo; the async "Copied" commit message may not have landed
  // yet, hence checking tracked state rather than a specific commit subject.)
  QProcess gitLs;
  gitLs.setWorkingDirectory(storeDir.path());
  gitLs.start(gitExe, {"ls-files"});
  QVERIFY2(gitLs.waitForFinished(), "git ls-files should complete");
  const QString tracked = QString::fromUtf8(gitLs.readAll());
  QVERIFY2(
      tracked.contains("copy.gpg"),
      qPrintable(
          QString("copied entry should be tracked in git: %1").arg(tracked)));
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

  pass.reencryptPath(storeDir.path()); // synchronous (executeBlocking)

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
 * @brief Asking gpg which keys an entry is encrypted to writes no file.
 * A file in the store that is OpenPGP data but not encrypted must not be
 * saved under its name without ".gpg", nor through a link next to it, and an
 * entry that is already encrypted to the right key is left as it is.
 */
void tst_integration::imitatePass_reencryptKeyListingWritesNoFile() {
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(outsideDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  // The list names the encryption subkey by its long ID, which is what gpg
  // reports for an entry: so an entry that is right is seen as right, and
  // left alone, only if the listing still works.
  const QString subkey =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint);
  QVERIFY2(!subkey.isEmpty(), "the test key must have an encryption subkey");
  {
    QFile f(QDir::cleanPath(storeDir.path() + "/.gpg-id"));
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write((subkey + "\n").toUtf8());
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
  const QByteArray keepBefore = readFileBytes(keepFile);
  QVERIFY(!keepBefore.isEmpty());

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
  QCOMPARE(readFileBytes(keepFile), keepBefore);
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

/**
 * @brief Scan ANT-2026-4DLI3Z4U on 1.8 (main: #2267): an entry whose name
 *        starts with a dot (.env) is re-encrypted with the rest, as
 *        `pass init` does; it was left encrypted to the previous
 *        recipients. So is an entry in a hidden folder (.stash); only .git
 *        (and .extensions) stay closed, as pass prunes them.
 */
void tst_integration::imitatePass_reencryptIncludesDotNamedEntries() {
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

  // The recipients change from the first key to the second: Users, OK.
  UserInfo second;
  second.key_id = m_keyFingerprint2;
  second.enabled = true;
  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.Init(storeDir.path() + QLatin1Char('/'), {second});
    QVERIFY2(waitForSignal(endSpy, 60000), "endReencryptPath not emitted");
  }

  const QString sub1 = encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint);
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(!sub1.isEmpty() && !sub2.isEmpty());
  for (const QString &name :
       {QStringLiteral("plain.gpg"), QStringLiteral(".env.gpg"),
        QStringLiteral("team/.secret.gpg")}) {
    const QStringList ids =
        recipientKeyIds(m_gnupgHome.path(), store.filePath(name));
    QVERIFY2(ids.contains(sub2) && !ids.contains(sub1),
             qPrintable(name + ": " + ids.join(',')));
  }
  const QStringList stashed =
      recipientKeyIds(m_gnupgHome.path(), store.filePath(".stash/kept.gpg"));
  QVERIFY2(stashed.contains(sub2) && !stashed.contains(sub1),
           qPrintable(stashed.join(',')));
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
  pass.reencryptPath(storeDir.path()); // synchronous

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

void tst_integration::mainWindow_failedAutoPushAfterSaveStaysOnScreen() {
  // With "Automatically push", a save starts the push and then shows the
  // entry again. Queued behind the push, that decrypt started the moment the
  // push failed and emptied the browser before git's error was painted, so
  // the save looked pushed. The refresh now waits for the push: a failed push
  // leaves its error on screen, one that goes through shows the entry again.
  QTemporaryDir storeDir;
  ImitatePass pass;
  INIT_IMITATE_STORE_OR_FAIL(storeDir, pass);
  {
    QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
    QSignalSpy errSpy(&pass, &Pass::processErrorExit);
    pass.Insert(QStringLiteral("pushme"),
                QStringLiteral("topsecret\nurl: push.example.com\n"), false);
    QVERIFY2(waitForSignal(insertSpy), gpgInsertErrorMsg(errSpy));
  }

  // A git stand-in that rejects every push, or accepts them and fails a pull,
  // as on a conflict.
  QTemporaryDir binDir;
  QVERIFY(binDir.isValid());
  const QString fakeGit = binDir.filePath(QStringLiteral("git"));
  const auto writeFakeGit = [&fakeGit](bool acceptPush) -> bool {
    QFile script(fakeGit);
    if (!script.open(QIODevice::WriteOnly | QIODevice::Truncate))
      return false;
    script.write(acceptPush
                     ? "#!/bin/sh\ncase \"$*\" in *push*) exit 0 ;; esac\n"
                       "echo 'fake pull conflict' >&2\nexit 1\n"
                     : "#!/bin/sh\necho 'fake push rejected' >&2\nexit 1\n");
    script.close();
    return QFile::setPermissions(fakeGit, QFile::ReadOwner | QFile::WriteOwner |
                                              QFile::ExeOwner);
  };
  QVERIFY(writeFakeGit(false));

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
    s.useGit = true;
    s.autoPush = true;
    s.gitExecutable = fakeGit;
    QtPassSettings::save(s);
  }
  PassBackendFactory::invalidate();
  // The backend outlives each test: let a decrypt an earlier one left queued
  // finish first.
  QTRY_VERIFY_WITH_TIMEOUT(QtPassSettings::getPass()->isIdle(), 15000);

  MainWindow w;
  w.show();
  QVERIFY2(QTest::qWaitForWindowExposed(&w), "MainWindow should be exposed");

  auto *tree = w.findChild<QTreeView *>(QStringLiteral("treeView"));
  auto *browser = w.findChild<QTextBrowser *>(QStringLiteral("textBrowser"));
  auto *heading = w.findChild<QLabel *>(QStringLiteral("passwordName"));
  QVERIFY(tree != nullptr && browser != nullptr && heading != nullptr);

  QModelIndex entryIdx;
  auto findEntry = [&]() -> bool {
    QAbstractItemModel *m = tree->model();
    const QModelIndex root = tree->rootIndex();
    for (int r = 0; r < m->rowCount(root); ++r) {
      const QModelIndex idx = m->index(r, 0, root);
      if (m->data(idx).toString() == QStringLiteral("pushme")) {
        entryIdx = idx;
        return true;
      }
    }
    return false;
  };
  QTRY_VERIFY_WITH_TIMEOUT(findEntry(), 10000);
  tree->setCurrentIndex(entryIdx);

  // What a save ends with (QtPass::finishedInsert()): the push, then the
  // refresh of the entry.
  Pass *backend = QtPassSettings::getPass();
  QSignalSpy shown(backend, &Pass::finishedShow);
  QSignalSpy failed(backend, &Pass::processErrorExit);
  emit backend->finishedInsert(QString(), QString());
  QVERIFY2(backend->isPushing(), "the save should have queued a push");
  // An earlier push ending meanwhile does not start the refresh: the save's
  // own push is still running.
  emit backend->finishedGitPush(QString(), QString());
  QVERIFY2(waitForSignal(failed), "the push should fail");
  QTRY_VERIFY_WITH_TIMEOUT(backend->isIdle(), 15000);
  QTest::qWait(200);
  QCOMPARE(shown.count(), 0);
  QVERIFY2(
      browser->toPlainText().contains(QStringLiteral("fake push rejected")),
      qPrintable(browser->toPlainText()));

  // The failure dropped the refresh: a later push that goes through (the
  // Push button) does not bring it back.
  QVERIFY(writeFakeGit(true));
  backend->GitPush();
  QTRY_VERIFY_WITH_TIMEOUT(backend->isIdle(), 15000);
  QTest::qWait(200);
  QCOMPARE(shown.count(), 0);

  // Saves whose push goes through: the decrypts that follow, once all is
  // done.
  const auto saveThen = [&](const std::function<void()> &meanwhile) {
    QSignalSpy after(backend, &Pass::finishedShow);
    emit backend->finishedInsert(QString(), QString());
    meanwhile(); // the push is still running
    QTest::qWait(100);
    if (!QTest::qWaitFor([backend]() { return backend->isIdle(); }, 15000))
      return QStringList{QStringLiteral("(timed out)")};
    QTest::qWait(200);
    QStringList decrypted;
    for (const QList<QVariant> &answer : std::as_const(after))
      decrypted << answer.at(0).toString();
    return decrypted;
  };
  // The entry is shown again after the last push queued: a second one behind
  // it does not lose the refresh.
  QStringList decrypted = saveThen([backend]() { backend->GitPush(); });
  QCOMPARE(decrypted.size(), 1);
  QVERIFY(decrypted.at(0).contains(QStringLiteral("topsecret")));
  QCOMPARE(heading->text(), QStringLiteral("pushme"));
  // Deselected meanwhile: nothing is shown.
  QCOMPARE(saveThen([&w]() {
             QVERIFY(QMetaObject::invokeMethod(&w, "deselect",
                                               Qt::DirectConnection));
           }),
           QStringList());
  // Look the row up again: the tree may have reloaded since.
  QTRY_VERIFY_WITH_TIMEOUT(findEntry(), 10000);
  tree->setCurrentIndex(entryIdx);
  // Other work queued behind the push runs first; the refresh would wipe its
  // outcome, here the pull's error, so it is dropped.
  QCOMPARE(saveThen([backend]() { backend->GitPull(); }), QStringList());
  QVERIFY2(
      browser->toPlainText().contains(QStringLiteral("fake pull conflict")),
      qPrintable(browser->toPlainText()));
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

// With the pass backend, `pass rm -rf <folder>/` follows a symbolic link and
// empties its target outside the store. A link can arrive with a `git pull`
// from a shared store, so deleting such a "folder" must be refused, not queued.
void tst_integration::realPass_removeLinkedFolderRefusedKeepsTarget() {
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

  QProcess initProc;
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert("GNUPGHOME", m_gnupgHome.path());
  env.insert("PASSWORD_STORE_DIR", storeDir.path());
  initProc.setProcessEnvironment(env);
  initProc.start(passExe, {"init", m_keyFingerprint});
  QVERIFY2(initProc.waitForFinished(15000), "pass init timed out");
  QVERIFY2(initProc.exitCode() == 0, "pass init should succeed");

  // A directory outside the store standing in for the victim's own data.
  QTemporaryDir outsideDir;
  QVERIFY(outsideDir.isValid());
  const QString outsideFile = outsideDir.path() + "/important.txt";
  {
    QFile f(outsideFile);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    QVERIFY(f.write("keep me\n") > 0);
  }

  // The pulled link: a "folder" in the store that is really the outside dir.
  const QString linkInStore = storeDir.path() + "/Shared";
  QVERIFY2(QFile::link(outsideDir.path(), linkInStore),
           "failed to create the symbolic link for the test");

  RealPass pass;
  setupPass(pass);

  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy removeSpy(&pass, &Pass::finishedRemove);
  // With a trailing separator, as the UI asks (Util::getDir()), and without.
  for (const QString &name :
       {QStringLiteral("Shared/"), QStringLiteral("Shared")}) {
    criticalSpy.clear();
    pass.Remove(name, true);

    QVERIFY2(criticalSpy.count() == 1,
             qPrintable(name + ": deleting a linked folder should raise a "
                               "refusal, not run pass"));
    QVERIFY2(QFile::exists(outsideFile),
             qPrintable(name + ": the link's target outside the store must "
                               "not be emptied"));
    QVERIFY2(QFileInfo(linkInStore).isSymLink(),
             qPrintable(name + ": the refused link should be left in place "
                               "for the user to remove"));
  }

  // What the tree shows under the link lies outside the store as well: pass
  // rm would delete in the target, so a folder and an entry there are
  // refused.
  QVERIFY(QDir(outsideDir.path()).mkpath(QStringLiteral("sub")));
  const QString outsideSubFile = outsideDir.path() + "/sub/inner.gpg";
  const QString outsideEntry = outsideDir.path() + "/x.gpg";
  for (const QString &f : {outsideSubFile, outsideEntry}) {
    QFile file(f);
    QVERIFY(file.open(QIODevice::WriteOnly));
    QVERIFY(file.write("ciphertext") > 0);
  }
  criticalSpy.clear();
  pass.Remove(QStringLiteral("Shared/sub/"), true);
  pass.Remove(QStringLiteral("Shared/x"), false);
  QCOMPARE(criticalSpy.count(), 2);
  QTest::qWait(500); // nothing should be queued; give a stray pass a chance
  QVERIFY2(QFile::exists(outsideSubFile),
           "a folder under the link must not be emptied in the target");
  QVERIFY2(QFile::exists(outsideEntry),
           "an entry under the link must not be deleted in the target");

  QtPassSettings::setUsePass(false);
#endif
}

// Move/copy checks must be made on what pass will actually operate on. A
// co-writer can push an entry that is a symbolic link to a file outside the
// store; copying or renaming it would make pass follow the link and carry
// ciphertext out of the store. Such an operation must be refused.
void tst_integration::realPass_copyThroughLinkRefused() {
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
  {
    QFile gpgId(storeDir.path() + "/.gpg-id");
    QVERIFY(gpgId.open(QIODevice::WriteOnly | QIODevice::Text));
    QVERIFY(gpgId.write((m_keyFingerprint + "\n").toUtf8()) > 0);
  }

  // A secret outside the store, and an entry inside the store that is really a
  // link to it (as a git pull could introduce).
  QTemporaryDir outsideDir;
  QVERIFY(outsideDir.isValid());
  const QString outsideSecret = outsideDir.path() + "/bank.gpg";
  {
    QFile f(outsideSecret);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write("ciphertext") > 0);
  }
  QVERIFY(QFile::link(outsideSecret, storeDir.path() + "/escape.gpg"));

  RealPass pass;
  setupPass(pass);

  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy copySpy(&pass, &Pass::finishedCopy);
  pass.Copy(storeDir.path() + "/escape.gpg", storeDir.path() + "/stolen", true);

  QVERIFY2(criticalSpy.count() == 1,
           "copying a link that resolves outside the store must be refused");
  QVERIFY2(
      !QFile::exists(storeDir.path() + "/stolen.gpg"),
      "the refused copy must not create a new entry from the outside file");

  // The other way round: a real entry copied onto a name that is a link to a
  // file outside. pass writes to "<dest>.gpg", or into "<dest>/" when that is
  // a folder, and cp follows a link found there.
  const QString realEntry = storeDir.path() + "/real.gpg";
  {
    QFile f(realEntry);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write("store ciphertext") > 0);
  }
  const QString outsideFile = outsideDir.path() + "/precious.gpg";
  {
    QFile f(outsideFile);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write("precious") > 0);
  }
  QVERIFY(QFile::link(outsideFile, storeDir.path() + "/target.gpg"));
  QVERIFY(QDir(storeDir.path()).mkpath(QStringLiteral("folder")));
  QVERIFY(QFile::link(outsideFile, storeDir.path() + "/folder/real.gpg"));
  for (const QString &dest : {QString(storeDir.path() + "/target"),
                              QString(storeDir.path() + "/folder")}) {
    criticalSpy.clear();
    pass.Copy(realEntry, dest, true);
    QVERIFY2(criticalSpy.count() == 1,
             qPrintable(dest + ": copying onto a link must be refused"));
    QTest::qWait(500); // nothing should be queued; give a stray pass a chance
    QCOMPARE(readFileBytes(outsideFile), QByteArray("precious"));
  }

  QtPassSettings::setUsePass(false);
#endif
}

// pass resolves the names it is given by its own rules: it moves an entry
// into a folder (or a link to one) of the destination's name, appends .gpg
// to a new name, takes an entry beside a folder of the same name unless the
// name ends in a slash, and cp -r merges a folder into one of its name. Each
// is judged where pass writes (scan finding ANT-2026-3KTRAFFH). The source
// itself is no clash.
void tst_integration::realPass_moveJudgedWherePassWrites() {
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
  const QDir store(storeDir.path());
  {
    QFile gpgId(store.filePath(".gpg-id"));
    QVERIFY(gpgId.open(QIODevice::WriteOnly | QIODevice::Text));
    QVERIFY(gpgId.write((m_keyFingerprint + "\n").toUtf8()) > 0);
  }
  QVERIFY(store.mkpath("team/sub"));
  QVERIFY(store.mkpath("drop/sub/sub"));
  // Pushed by a co-writer too: a folder beside the entry z, and a folder
  // named like an entry's file.
  QVERIFY(store.mkpath("z"));
  QVERIFY(store.mkpath("w.gpg"));
  for (const char *name : {"team/sub/e.gpg", "team.gpg", "x.gpg", "y.gpg",
                           "z.gpg", "keep.gpg", "drop/x.gpg"}) {
    QFile f(store.filePath(QString::fromLatin1(name)));
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write("ciphertext") > 0);
  }
  QTemporaryDir outsideDir;
  QVERIFY(outsideDir.isValid());
  const QString outsideFile = outsideDir.path() + "/precious.gpg";
  {
    QFile f(outsideFile);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write("precious") > 0);
  }
  // Pushed by a co-writer: a folder link beside y.gpg, and a link inside a
  // folder a copy would merge into.
  QVERIFY(QFile::link(outsideDir.path(), store.filePath("y")));
  QVERIFY(QFile::link(outsideFile, store.filePath("drop/sub/e.gpg")));
  QVERIFY(QFile::link(outsideFile, store.filePath("drop/sub/sub/e.gpg")));

  RealPass pass;
  setupPass(pass);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy copySpy(&pass, &Pass::finishedCopy);
  // A confirmed drop onto y.gpg: pass would move the entry into y/.
  pass.Move(store.filePath("x.gpg"), store.filePath("y.gpg"), true);
  // A folder copied into one holding a folder of its name, as the drop
  // spells it (drop/sub) and as Copy() also takes it (drop).
  pass.Copy(store.filePath("team/sub"), store.filePath("drop/sub"), false);
  pass.Copy(store.filePath("team/sub"), store.filePath("drop"), false);
  // A drop onto a folder holding an entry of that name.
  pass.Move(store.filePath("x.gpg"), store.filePath("drop"), false);
  // A rename to "keep": pass writes keep.gpg.
  pass.Move(store.filePath("x.gpg"), store.filePath("keep"), false);
  // The source itself: renamed to its own name, or dropped on its own
  // folder. Nothing to do, and nothing to report.
  pass.Move(store.filePath("x.gpg"), store.filePath("x"), false);
  pass.Copy(store.filePath("x.gpg"), storeDir.path(), false);
  QCOMPARE(criticalSpy.count(), 5);
  // A confirmed drop onto z.gpg with a folder z beside it, and a rename to
  // "w" with a folder w.gpg: pass would put the entry inside, and encrypt
  // it for that folder's readers.
  pass.Move(store.filePath("x.gpg"), store.filePath("z.gpg"), true);
  pass.Copy(store.filePath("x.gpg"), store.filePath("z.gpg"), true);
  pass.Move(store.filePath("x.gpg"), store.filePath("w"), false);
  QCOMPARE(criticalSpy.count(), 8);
  for (int i = 5; i < 8; ++i) {
    QVERIFY2(criticalSpy.at(i).at(1).toString().startsWith(
                 QStringLiteral("A folder named ")),
             qPrintable(criticalSpy.at(i).at(1).toString()));
  }
  QTest::qWait(500); // nothing should be queued; give a stray pass a chance
  QVERIFY(QDir(store.filePath("z")).isEmpty());
  QVERIFY(QDir(store.filePath("w.gpg")).isEmpty());
  QCOMPARE(readFileBytes(store.filePath("z.gpg")), QByteArray("ciphertext"));
  QVERIFY(QFile::exists(store.filePath("x.gpg")));
  QVERIFY(!QFile::exists(outsideDir.path() + "/x.gpg"));
  QCOMPARE(readFileBytes(outsideFile), QByteArray("precious"));
  QCOMPARE(readFileBytes(store.filePath("keep.gpg")), QByteArray("ciphertext"));

  // A folder with an entry of its name beside it: the folder is copied.
  copySpy.clear();
  pass.Copy(store.filePath("team"), store.filePath("copy"), false);
  QVERIFY2(waitForSignal(copySpy, 30000), "pass cp did not finish");
  QCOMPARE(criticalSpy.count(), 8);
  QVERIFY(QFile::exists(store.filePath("copy/sub/e.gpg")));
  QVERIFY(!QFile::exists(store.filePath("copy.gpg")));

  // The source respelled, as a case-only rename on a case-insensitive file
  // system is; a hard link under another name stands in for that here (a
  // case-insensitive one already has X.gpg). It is no clash: pass gets it
  // (and GNU mv, seeing one file, declines).
  QVERIFY(::link(QFile::encodeName(store.filePath("x.gpg")).constData(),
                 QFile::encodeName(store.filePath("alias.gpg")).constData()) ==
          0);
  QSignalSpy moveSpy(&pass, &Pass::finishedMove);
  QSignalSpy exitSpy(&pass, &Pass::processErrorExit);
  pass.Move(store.filePath("x.gpg"), store.filePath("alias"), false);
  QVERIFY(QTest::qWaitFor([&] { return moveSpy.count() + exitSpy.count() > 0; },
                          30000));
  QCOMPARE(criticalSpy.count(), 8);

  // An entry dropped on a folder that has nothing of its name: pass gets
  // it, and puts it in there.
  moveSpy.clear();
  exitSpy.clear();
  pass.Move(store.filePath("keep.gpg"), store.filePath("z"), false);
  QVERIFY(QTest::qWaitFor([&] { return moveSpy.count() + exitSpy.count() > 0; },
                          30000));
  QCOMPARE(criticalSpy.count(), 8);
  QVERIFY(QFile::exists(store.filePath("z/keep.gpg")));

  QtPassSettings::setUsePass(false);
#endif
}

// pass copies a folder with `cp -r`, which on BSD and macOS follows a link
// inside it. A folder copy holding a link, in a hidden folder too, is refused
// before pass runs; a move (a rename) still goes through.
void tst_integration::realPass_copyOfAFolderWithALinkRefused() {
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
  const QDir store(storeDir.path());
  {
    QFile gpgId(store.filePath(".gpg-id"));
    QVERIFY(gpgId.open(QIODevice::WriteOnly | QIODevice::Text));
    QVERIFY(gpgId.write((m_keyFingerprint + "\n").toUtf8()) > 0);
  }
  QTemporaryDir outsideDir;
  QVERIFY(outsideDir.isValid());
  const QString outside = outsideDir.path() + "/id_rsa";
  {
    QFile f(outside);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write("private key") > 0);
  }
  QVERIFY(store.mkpath("team"));
  QVERIFY(store.mkpath("deep/.hidden"));
  QVERIFY(QFile::link(outside, store.filePath("team/home.gpg")));
  QVERIFY(QFile::link(outside, store.filePath("deep/.hidden/home.gpg")));

  RealPass pass;
  setupPass(pass);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  pass.Copy(store.filePath("team"), store.filePath("copy"), false);
  pass.Copy(store.filePath("deep"), store.filePath("copy2"), false);
  QCOMPARE(criticalSpy.count(), 2);
  QTest::qWait(500); // nothing should be queued; give a stray pass a chance
  QVERIFY(!QFileInfo::exists(store.filePath("copy")));
  QVERIFY(!QFileInfo::exists(store.filePath("copy2")));

  // A move renames: the link stays a link.
  QSignalSpy moveSpy(&pass, &Pass::finishedMove);
  pass.Move(store.filePath("team"), store.filePath("moved"), false);
  QVERIFY2(waitForSignal(moveSpy, 30000), "pass mv did not finish");
  QCOMPARE(criticalSpy.count(), 2);
  QVERIFY(QFileInfo(store.filePath("moved/home.gpg")).isSymLink());

  QtPassSettings::setUsePass(false);
#endif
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

// ---------------------------------------------------------------------------
// OTP test
// ---------------------------------------------------------------------------

void tst_integration::imitatePass_otpGenerate() {
  const QString passExe = findPass();
  if (passExe.isEmpty())
    QSKIP("pass not installed – skipping OTP integration test");

  const bool hasOtp =
      QFile::exists("/usr/lib/password-store/extensions/otp.bash");
  if (!hasOtp)
    QSKIP("pass-otp extension not found – skipping OTP integration test");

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

  QProcess initProc;
  initProc.setProcessEnvironment(env);
  initProc.start(passExe, {"init", m_keyFingerprint});
  QVERIFY2(initProc.waitForFinished(15000), "pass init timed out");
  QVERIFY2(initProc.exitCode() == 0, "pass init should succeed");

  // A known TOTP secret (RFC 6238 test vector, base32 encoded).
  const QString totpUri = QStringLiteral(
      "otpauth://totp/test@example.com?secret=JBSWY3DPEHPK3PXP"
      "&issuer=IntegrationTest&algorithm=SHA1&digits=6&period=30");

  // Insert OTP entry via `pass insert` (non-interactive: pipe URI via stdin).
  // `pass otp insert` reads the URI from stdin, so we write it there.
  QProcess otpInsert;
  otpInsert.setProcessEnvironment(env);
  otpInsert.start(passExe, {"insert", "--force", "otp/testaccount"});
  QVERIFY2(otpInsert.waitForStarted(10000), "pass insert failed to start");
  otpInsert.write((totpUri + "\n" + totpUri + "\n").toUtf8());
  otpInsert.closeWriteChannel();
  QVERIFY2(otpInsert.waitForFinished(20000), "pass insert timed out");
  if (otpInsert.exitCode() != 0)
    QSKIP("pass insert for OTP failed – skipping OTP generation test");

  // Use RealPass::OtpGenerate to generate the TOTP token.
  RealPass pass;
  setupPass(pass);

  QSignalSpy otpSpy(&pass, &Pass::finishedOtpGenerate);
  pass.OtpGenerate(QStringLiteral("otp/testaccount"));
  QVERIFY2(waitForSignal(otpSpy, 20000), "finishedOtpGenerate not emitted");

  const QString token = otpSpy[0][0].toString().trimmed();
  // TOTP token is a 6-digit number.
  QVERIFY2(QRegularExpression("^\\d{6}$").match(token).hasMatch(),
           qPrintable("OTP token should be 6 digits, got: " + token));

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

// A co-writer can push a folder laid out as a bare git repository (HEAD,
// objects/, refs/, and a config with core.worktree=. and a core.fsmonitor
// command). git started in it would run that command. updateEnv() sets
// safe.bareRepository=explicit for every git QtPass runs, so the pushed repo is
// refused and the command never runs.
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

// pass 1.7.4 re-encrypts with `gpg --list-keys` on the list's lines and no
// "--", so a pushed .gpg-id line that starts with a dash is a gpg option.
// QtPass refuses to run pass on a list it reads differently.
void tst_integration::realPass_misreadListRefused() {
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
  const QByteArray goodList = (m_keyFingerprint + "\n").toUtf8();
  const QByteArray dashList = "--no-such-gpg-option\n" + goodList;
  auto writeFile = [](const QString &path, const QByteArray &bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
  };
  const QString root = storeDir.path();
  QVERIFY(writeFile(root + "/.gpg-id", goodList));
  QVERIFY(writeFile(root + "/team/.gpg-id", dashList));
  QVERIFY(writeFile(root + "/real.gpg", "ciphertext"));
  QVERIFY(writeFile(root + "/sub/.gpg-id", dashList));
  QVERIFY(writeFile(root + "/sub/old.gpg", "ciphertext"));
  // A folder whose own list is fine, with a dash list deeper in it.
  QVERIFY(writeFile(root + "/drop/inner/.gpg-id", dashList));
  QVERIFY(writeFile(root + "/drop/inner/e.gpg", "ciphertext"));

  RealPass pass;
  setupPass(pass);
  QSignalSpy criticalSpy(&pass, &Pass::critical);

  QSignalSpy failedSpy(&pass, &Pass::insertFailed);
  pass.Insert(QStringLiteral("team/new"), QStringLiteral("secret\n"), false);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(failedSpy.count(), 1);

  criticalSpy.clear();
  pass.Move(root + "/real.gpg", root + "/team", true);
  QCOMPARE(criticalSpy.count(), 1);

  criticalSpy.clear();
  pass.Copy(root + "/sub", root + "/copied", true);
  QCOMPARE(criticalSpy.count(), 1);

  // Into an existing folder pass re-encrypts all of it, the dash list in
  // its subfolder included.
  criticalSpy.clear();
  pass.Move(root + "/real.gpg", root + "/drop", false);
  QCOMPARE(criticalSpy.count(), 1);

  criticalSpy.clear();
  UserInfo me;
  me.key_id = m_keyFingerprint;
  me.enabled = true;
  pass.Init(root, {me});
  QCOMPARE(criticalSpy.count(), 1);

  QTest::qWait(500); // nothing should be queued; give a stray pass a chance
  QVERIFY(!QFile::exists(root + "/team/new.gpg"));
  QVERIFY(QFile::exists(root + "/real.gpg"));
  QVERIFY(!QFile::exists(root + "/team/real.gpg"));
  QVERIFY(!QFile::exists(root + "/drop/real.gpg"));
  QVERIFY(!QFile::exists(root + "/copied"));
  QCOMPARE(readFileBytes(root + "/.gpg-id"), goodList);

  // The list pass init writes itself is exempt: saving in Users fixes it.
  criticalSpy.clear();
  QSignalSpy initSpy(&pass, &Pass::finishedInit);
  pass.Init(root + "/team", {me});
  QVERIFY2(waitForSignal(initSpy), "finishedInit not emitted");
  QCOMPARE(criticalSpy.count(), 0);
  QCOMPARE(readFileBytes(root + "/team/.gpg-id"), goodList);

  QtPassSettings::setUsePass(false);
}

// An entry whose name begins with "-" (for example "--") must be shown as a
// path, not read as a `pass show` option. A co-writer can push a regular
// "--.gpg" decoy next to a ".gpg" symlink pointing outside the store; without
// the "--" separator `pass show --` decrypts the link's target instead.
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

/// Runs git in @p dir; true when it succeeds.
static auto probeGit(const QString &dir, const QString &gitExe,
                     const QStringList &args) -> bool {
  QProcess git;
  git.setWorkingDirectory(dir);
  git.start(gitExe, args);
  return git.waitForFinished(15000) && git.exitCode() == 0;
}

/// A bare remote of the store and a co-writer's clone of it, both in dir.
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
  return probeGit(dir, gitExe, {"clone", "-q", "--bare", store, bare}) &&
         probeGit(store, gitExe, {"remote", "add", "origin", bare}) &&
         probeGit(store, gitExe, {"fetch", "-q", "origin"}) &&
         probeGit(store, gitExe,
                  {"branch", "-q", "--set-upstream-to=origin/" + branch}) &&
         probeGit(store, gitExe, {"config", "pull.rebase", "false"}) &&
         probeGit(dir, gitExe, {"clone", "-q", bare, *clone}) &&
         probeGit(*clone, gitExe, {"config", "user.name", "Other"}) &&
         probeGit(*clone, gitExe, {"config", "user.email", "o@example.org"}) &&
         probeGit(*clone, gitExe, {"config", "commit.gpgsign", "false"});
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
  QVERIFY(probeGit(storeDir.path(), gitExe, {"add", "-A"}));
  QVERIFY(probeGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "store"}));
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
  QVERIFY(probeGit(clone, gitExe, {"add", "-A"}));
  QVERIFY(probeGit(clone, gitExe, {"commit", "-q", "-m", "swap"}));
  QVERIFY(probeGit(clone, gitExe, {"push", "-q"}));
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
  QVERIFY(probeGit(storeDir.path(), gitExe, {"add", "-A"}));
  QVERIFY(probeGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "store"}));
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
  QVERIFY(probeGit(clone, gitExe, {"add", "-A"}));
  QVERIFY(probeGit(clone, gitExe, {"commit", "-q", "-m", "swap"}));
  QVERIFY(probeGit(clone, gitExe, {"push", "-q"}));
  unexpected.clear();
  endSpy.clear();
  pass.reencryptAlso(team, {target});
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
  QVERIFY(probeGit(clone, gitExe, {"commit", "-q", "-a", "-m", "list"}));
  QVERIFY(probeGit(clone, gitExe, {"push", "-q"}));
  unexpected.clear();
  endSpy.clear();
  pass.reencryptAlso(team, {target});
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  QVERIFY2(
      !readFileBytes(team + "/.gpg-id").contains(m_keyFingerprint.toUtf8()),
      "the pull did not change the list");
  QCOMPARE(readFileBytes(target), secret);
  QVERIFY(unexpected.count() == 1 &&
          unexpected.first().at(1).toStringList().contains(target));
}

/**
 * @brief A recipient the pull adds to the list the user just saved is not
 *        one the user added: the entries they would gain are asked about.
 */
void tst_integration::imitatePass_listChangedByThePullAddsNobody() {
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
  for (const QString &name : {QStringLiteral("secret"), QStringLiteral("minor"),
                              QStringLiteral("team/own")}) {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(name, QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  const QString target = team + "/own.gpg";
  QVERIFY(initGitRepo(storeDir.path(), gitExe));
  QVERIFY(probeGit(storeDir.path(), gitExe, {"add", "-A"}));
  QVERIFY(probeGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "store"}));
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
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(!sub2.isEmpty());
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  QSignalSpy critical(&pass, &Pass::critical);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  // Pushed: the co-writer's own key on the list. The user saves it as it was.
  {
    QFile list(clone + "/team/.gpg-id");
    QVERIFY(list.open(QIODevice::WriteOnly));
    list.write((m_keyFingerprint + "\n" + m_keyFingerprint2 + "\n").toUtf8());
  }
  QVERIFY(probeGit(clone, gitExe, {"commit", "-q", "-a", "-m", "add me"}));
  QVERIFY(probeGit(clone, gitExe, {"push", "-q"}));
  pass.Init(team + QLatin1Char('/'), {user(m_keyFingerprint)});
  QVERIFY2(waitForSignal(endSpy, 60000), "the run did not end");
  QVERIFY2(
      readFileBytes(team + "/.gpg-id").contains(m_keyFingerprint2.toUtf8()),
      "the pull did not change the list");
  QVERIFY2(!recipientKeyIds(m_gnupgHome.path(), target).contains(sub2),
           "someone the user did not add was given the entry");
  QCOMPARE(unexpected.count(), 1);
}

/**
 * @brief What the user chose before the pull: a copy, or a yes about a list
 *        gpg could not encrypt to.
 */
void tst_integration::imitatePass_readerThePullAddsLaterIsAskedAbout_data() {
  QTest::addColumn<bool>("copy");
  QTest::newRow("copied") << true;
  QTest::newRow("agreed") << false;
}

/**
 * @brief A copy, and a yes, are for whom the folder's list named then.
 *        Someone the run's own pull adds to it is asked about.
 */
void tst_integration::imitatePass_readerThePullAddsLaterIsAskedAbout() {
  QFETCH(bool, copy);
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
  QStringList before{m_keyFingerprint};
  if (!copy) {
    // Not in this keyring: the probe of the list fails, so it names nobody.
    before << QStringLiteral("0123456789ABCDEF0123456789ABCDEF01234567");
  }
  QVERIFY(writeGpgId(storeDir.path(), {m_keyFingerprint}));
  QVERIFY(writeGpgId(store.filePath("team"), before));
  ImitatePass pass;
  AppSettings s = QtPassSettings::load();
  s.useGit = false;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(QStringLiteral("x"), QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  const QString file = store.filePath("team/x.gpg");
  if (!copy) {
    QVERIFY(QFile::copy(store.filePath("x.gpg"), file));
  }
  QVERIFY(initGitRepo(storeDir.path(), gitExe));
  QVERIFY(probeGit(storeDir.path(), gitExe, {"add", "-A"}));
  QVERIFY(probeGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "store"}));
  QString clone;
  QVERIFY(cloneBesideRemote(storeDir.path(), other.path(), gitExe, &clone));
  s.gitExecutable = gitExe;
  s.useGit = true;
  s.autoPull = true;
  s.autoPush = false;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  if (!copy) {
    pass.reencryptPath(store.filePath("team"));
    QCOMPARE(unexpected.count(), 1);
    unexpected.clear();
  }
  QVERIFY(writeGpgId(clone + "/team", {m_keyFingerprint, m_keyFingerprint2}));
  QVERIFY(probeGit(clone, gitExe, {"commit", "-q", "-a", "-m", "list"}));
  QVERIFY(probeGit(clone, gitExe, {"push", "-q"}));

  if (copy) {
    pass.Copy(store.filePath("x.gpg"), store.filePath("team"), false);
  } else {
    pass.reencryptAlso(store.filePath("team"), {file});
  }
  QVERIFY2(readFileBytes(store.filePath("team/.gpg-id"))
               .contains(m_keyFingerprint2.toUtf8()),
           "the pull did not bring the list");
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(!sub2.isEmpty());
  QVERIFY2(!recipientKeyIds(m_gnupgHome.path(), file).contains(sub2),
           "handed to whom the pull added, without a question");
  QCOMPARE(unexpected.count(), 1);
  QCOMPARE(unexpected.first().at(1).toStringList(), QStringList{file});

  // Asked with that list shown, a yes holds.
  pass.reencryptAlso(store.filePath("team"), {file});
  QCOMPARE(unexpected.count(), 1);
  QVERIFY(recipientKeyIds(m_gnupgHome.path(), file).contains(sub2));
}

/**
 * @brief Saving a folder's recipients hashes its entries first: a link to a
 *        device that never ends, which someone could push, must not hang it.
 */
void tst_integration::imitatePass_linkToADeviceDoesNotStopTheUsersDialog() {
#ifdef Q_OS_WIN
  QSKIP("no device files");
#else
  RestoreUseGit restoreUseGit;
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  QFile list(storeDir.path() + "/.gpg-id");
  QVERIFY(list.open(QIODevice::WriteOnly));
  list.write((m_keyFingerprint + "\n").toUtf8());
  list.close();
  QVERIFY(QFile::link(QStringLiteral("/dev/zero"),
                      storeDir.path() + "/endless.gpg"));
  ImitatePass pass;
  AppSettings s = QtPassSettings::load();
  s.useGit = false;
  pass.init(s);
  pass.updateEnv();
  UserInfo user;
  user.key_id = m_keyFingerprint;
  user.have_secret = true;
  user.enabled = true;
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.Init(storeDir.path() + QLatin1Char('/'), {user});
  QCOMPARE(endSpy.count(), 1);
#endif
}

/**
 * @brief The user adds key2 to a folder, not to a sub-folder that has a list
 *        of its own. When the run's pull removes that list, the folder's
 *        applies there too; key2 gains the entry only once the user agrees.
 */
void tst_integration::imitatePass_subfolderWhoseListThePullRemovesIsHeld() {
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (gitExe.isEmpty())
    QSKIP("git not installed");
  RestoreUseGit restoreUseGit;
  QTemporaryDir storeDir;
  QTemporaryDir other;
  QVERIFY(storeDir.isValid() && other.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  const QString team = storeDir.path() + "/team";
  for (const QString &dir : {storeDir.path(), team, team + "/sub"}) {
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
       {QStringLiteral("team/own"), QStringLiteral("team/sub/x")}) {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(name, QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  QVERIFY(initGitRepo(storeDir.path(), gitExe));
  QVERIFY(probeGit(storeDir.path(), gitExe, {"add", "-A"}));
  QVERIFY(probeGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "store"}));
  QString clone;
  QVERIFY(cloneBesideRemote(storeDir.path(), other.path(), gitExe, &clone));
  QVERIFY(QFile::remove(clone + "/team/sub/.gpg-id"));
  QVERIFY(probeGit(clone, gitExe, {"commit", "-q", "-a", "-m", "list"}));
  QVERIFY(probeGit(clone, gitExe, {"push", "-q"}));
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
  QVERIFY2(!QFile::exists(team + "/sub/.gpg-id"),
           "the pull did not remove the list");
  // Control: the folder's own entry did follow the list.
  QVERIFY(
      recipientKeyIds(m_gnupgHome.path(), team + "/own.gpg").contains(sub2));
  const QString file = team + "/sub/x.gpg";
  QVERIFY2(!recipientKeyIds(m_gnupgHome.path(), file).contains(sub2),
           "handed to key2 without a question");
  QCOMPARE(unexpected.count(), 1);
  QCOMPARE(unexpected.first().at(1).toStringList(), QStringList{file});
}

/**
 * @brief An entry too large to hash cannot be held to a yes: it is reported,
 *        not asked about, or the question would come back every time.
 */
void tst_integration::imitatePass_entryTooLargeToHashIsReported() {
  RestoreUseGit restoreUseGit;
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  QFile list(storeDir.path() + "/.gpg-id");
  QVERIFY(list.open(QIODevice::WriteOnly));
  list.write((m_keyFingerprint + "\n").toUtf8());
  list.close();
  QFile large(storeDir.path() + "/large.gpg");
  QVERIFY(large.open(QIODevice::WriteOnly) && large.resize(66LL * 1024 * 1024));
  large.close();
  ImitatePass pass;
  AppSettings s = QtPassSettings::load();
  s.useGit = false;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy critical(&pass, &Pass::critical);
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  pass.reencryptPath(storeDir.path());
  QCOMPARE(unexpected.count(), 0);
  QCOMPARE(critical.count(), 1);
  QVERIFY(
      critical.first().at(1).toString().contains(QStringLiteral("large.gpg")));
}

/**
 * @brief The folder's list is a link, which has no bytes to compare: whom the
 *        pull adds by pointing it elsewhere is not taken for the user's.
 */
void tst_integration::imitatePass_linkedListThePullChangesIsAskedAbout() {
  const QString gitExe = QStandardPaths::findExecutable("git");
  if (gitExe.isEmpty())
    QSKIP("git not installed");
#ifdef Q_OS_WIN
  QSKIP("needs symbolic links");
#endif
  RestoreUseGit restoreUseGit;
  QTemporaryDir storeDir;
  QTemporaryDir other;
  QVERIFY(storeDir.isValid() && other.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  const QDir store(storeDir.path());
  QVERIFY(store.mkpath(QStringLiteral("team")));
  const auto write = [&store](const QString &name, const QStringList &lines) {
    QFile f(store.filePath(name));
    const QByteArray payload = (lines.join('\n') + "\n").toUtf8();
    return f.open(QIODevice::WriteOnly) && f.write(payload) == payload.size();
  };
  QVERIFY(write(QStringLiteral(".gpg-id"), {m_keyFingerprint}));
  QVERIFY(write(QStringLiteral("one"), {m_keyFingerprint}));
  QVERIFY(write(QStringLiteral("two"), {m_keyFingerprint, m_keyFingerprint2}));
  QVERIFY(QFile::link(QStringLiteral("../one"),
                      store.filePath(QStringLiteral("team/.gpg-id"))));
  ImitatePass pass;
  AppSettings s = QtPassSettings::load();
  s.useGit = false;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(QStringLiteral("team/x"), QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  QVERIFY(initGitRepo(storeDir.path(), gitExe));
  QVERIFY(probeGit(storeDir.path(), gitExe, {"add", "-A"}));
  QVERIFY(probeGit(storeDir.path(), gitExe, {"commit", "-q", "-m", "store"}));
  QString clone;
  QVERIFY(cloneBesideRemote(storeDir.path(), other.path(), gitExe, &clone));
  QVERIFY(QFile::remove(clone + "/team/.gpg-id"));
  QVERIFY(QFile::link(QStringLiteral("../two"), clone + "/team/.gpg-id"));
  QVERIFY(probeGit(clone, gitExe, {"commit", "-q", "-a", "-m", "list"}));
  QVERIFY(probeGit(clone, gitExe, {"push", "-q"}));
  s.gitExecutable = gitExe;
  s.useGit = true;
  s.addGPGId = true;
  s.autoPull = true;
  s.autoPush = false;
  pass.init(s);
  pass.updateEnv();
  QtPassSettings::save(s);
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  UserInfo user;
  user.key_id = m_keyFingerprint;
  user.have_secret = true;
  user.enabled = true;
  pass.Init(store.filePath("team") + QLatin1Char('/'), {user});
  QCOMPARE(QFile(store.filePath("team/.gpg-id")).symLinkTarget(),
           store.filePath("two"));
  const QString sub2 =
      encryptionSubkeyId(m_gnupgHome.path(), m_keyFingerprint2);
  QVERIFY(!sub2.isEmpty());
  const QString file = store.filePath("team/x.gpg");
  QVERIFY2(!recipientKeyIds(m_gnupgHome.path(), file).contains(sub2),
           "handed to whom the pull added, without a question");
  QCOMPARE(unexpected.count(), 1);
}

/**
 * @brief A yes to a list gpg could not encrypt to names no keys. Once the
 *        missing key is there, the user is asked again, now with that key.
 */
void tst_integration::imitatePass_yesDoesNotCoverAKeyThatCameLater() {
  RestoreUseGit restoreUseGit;
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QtPassSettings::setPassStore(storeDir.path());
  const QDir store(storeDir.path());
  const QString late = generateNamedTestKey(
      m_gnupgHome.path(), "QtPass Late Key", "qtpass-late@localhost");
  QVERIFY(!late.isEmpty());
  const QString lateSub = encryptionSubkeyId(m_gnupgHome.path(), late);
  QVERIFY(!lateSub.isEmpty());
  QTemporaryDir exported;
  const QString keyFile = exported.filePath(QStringLiteral("key"));
  QCOMPARE(
      runGpg(m_gnupgHome.path(), {"--batch", "-o", keyFile, "--export", late}),
      0);
  const QStringList drop{"--batch", "--yes", "--delete-secret-and-public-key",
                         late};
  QCOMPARE(runGpg(m_gnupgHome.path(), drop), 0);
  const auto write = [&store](const QStringList &lines) {
    QFile f(store.filePath(QStringLiteral(".gpg-id")));
    const QByteArray payload = (lines.join('\n') + "\n").toUtf8();
    return f.open(QIODevice::WriteOnly) && f.write(payload) == payload.size();
  };
  QVERIFY(write({m_keyFingerprint}));
  ImitatePass pass;
  AppSettings s = QtPassSettings::load();
  s.useGit = false;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  {
    QSignalSpy spy(&pass, &Pass::finishedInsert);
    pass.Insert(QStringLiteral("x"), QStringLiteral("r\n"), false);
    QVERIFY2(waitForSignal(spy), gpgInsertErrorMsg(errorSpy));
  }
  QVERIFY(write({m_keyFingerprint, late}));
  const QString file = store.filePath("x.gpg");
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  pass.reencryptPath(storeDir.path());
  QCOMPARE(unexpected.count(), 1);
  QCOMPARE(runGpg(m_gnupgHome.path(), {"--batch", "--import", keyFile}), 0);
  QCOMPARE(runGpg(m_gnupgHome.path(), {"--batch", "--import-ownertrust"},
                  late + ":6:\n"),
           0);
  pass.reencryptAlso(storeDir.path(), {file});
  QVERIFY2(!recipientKeyIds(m_gnupgHome.path(), file).contains(lateSub),
           "handed to a key the question did not cover");
  QCOMPARE(unexpected.count(), 2);
  pass.reencryptAlso(storeDir.path(), {file});
  QCOMPARE(unexpected.count(), 2);
  QVERIFY(recipientKeyIds(m_gnupgHome.path(), file).contains(lateSub));
  QCOMPARE(
      runGpg(m_gnupgHome.path(), {"--batch", "--yes", "--delete-key", late}),
      0);
}

QTEST_MAIN(tst_integration)
#include "tst_integration.moc"
