// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QLoggingCategory>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QtTest>
#ifdef Q_OS_UNIX
#include <csignal>
#endif

#include "../../../src/appsettings.h"
#include "../../../src/gpgidgeneration.h"
#include "../../../src/imitatepass.h"
#include "../../../src/qtpasssettings.h"
#include "../../../src/realpass.h"
#include "../../../src/userinfo.h"
#include "../../../src/util.h"
#include "../testpass.h"
#include "../testsettings.h"

#ifndef Q_OS_WIN
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {
/**
 * @brief Runs the real git in @p dir.
 * @param dir The working directory.
 * @param args git's arguments.
 * @return Whether git ran and exited 0.
 */
auto runGit(const QString &dir, const QStringList &args) -> bool {
  QProcess git;
  git.setWorkingDirectory(dir);
  git.start(QStringLiteral("git"), args);
  return git.waitForFinished(30000) &&
         git.exitStatus() == QProcess::NormalExit && git.exitCode() == 0;
}

/**
 * @brief Writes @p data to @p path, creating its folders.
 * @param path The file to write.
 * @param data Its contents.
 * @return Whether it was written.
 */
auto writeFile(const QString &path, const QByteArray &data = "x\n") -> bool {
  QFile f(path);
  return QDir().mkpath(QFileInfo(path).path()) &&
         f.open(QIODevice::WriteOnly) && f.write(data) == data.size();
}

/**
 * @brief Makes @p dir a Git repository with an identity and no signing, so
 *        commits work whatever the user's own configuration.
 * @param dir The folder.
 * @return Whether every git call succeeded.
 */
auto initRepository(const QString &dir) -> bool {
  return QDir().mkpath(dir) &&
         runGit(dir, {QStringLiteral("init"), QStringLiteral("-q")}) &&
         runGit(dir, {QStringLiteral("config"), QStringLiteral("user.name"),
                      QStringLiteral("t")}) &&
         runGit(dir, {QStringLiteral("config"), QStringLiteral("user.email"),
                      QStringLiteral("t@example.org")}) &&
         runGit(dir,
                {QStringLiteral("config"), QStringLiteral("commit.gpgsign"),
                 QStringLiteral("false")});
}

/**
 * @brief Stages and commits everything in @p dir.
 * @param dir A repository.
 * @return Whether both git calls succeeded.
 */
auto commitAll(const QString &dir) -> bool {
  return runGit(dir, {QStringLiteral("add"), QStringLiteral("-A")}) &&
         runGit(dir, {QStringLiteral("commit"), QStringLiteral("-q"),
                      QStringLiteral("-m"), QStringLiteral("setup")});
}

/// A RealPass whose executor the test can reach, to drop a queued command.
class ExposedRealPass : public RealPass {
public:
  /// @return The backend's executor.
  auto executor() -> Executor & { return exec; }
};
} // namespace

/**
 * @brief The argv RealPass hands to `pass`, checked against a stand-in pass
 *        script that records its arguments, stdin, working directory and
 *        PASSWORD_STORE_DIR. These are the destructive backend commands for
 *        every pass user and had no assertions at all.
 */
class tst_realpass : public QObject {
  Q_OBJECT

private slots:
  void initTestCase();
  void init();
  void gitCommands();
  void showAndGrep();
  void grepDecryptsRealEntriesOnlyNeverThroughALink();
  void insertPipesTheValue();
  void insertRefusesALineBreakInTheName();
  void insertWhoseCommitFailsSaysWhetherTheEntryWasWritten();
  void insertThatCannotStartIsNotCreditedWithTheNextWrite();
  void insertsPendingCountsTheInsertsYetToReport();
  void eachInsertReportNamesItsEntry();
  void refusesToInsertDuringAnUnfinishedMerge();
  void refusesToInsertWhileAPullIsInFlight();
  void signedListIsCheckedAsTheNativeBackendDoes();
  void aColonNameIsCheckedInTheStore();
  void folderWithAnUnreadableNameIsRefusedBeforePassRuns();
  void aListNeverUsedHereIsMissedOnceRemoved();
  void removeFileAndFolder();
  void initIfUnchangedRefusesAChangedListOrABusyQueue();
  void initWritesEnabledKeysRelativeToTheStore();
  void loggedArgvRedactsSecretShapedValues();
  void genericOutputSignalIsAnAllowList();
  void moveAndCopyUseStoreRelativeNamesWithoutGpg();
  void moveBetweenExistingFilesNeedsForce();
  void moveAndCopyJudgeWherePassWrites();
  void copyOfAFolderWithALinkIsRefused();
  void reencryptFailedJudgesTheStatusLines_data();
  void reencryptFailedJudgesTheStatusLines();
  void largeReencryptionIsJudgedByEveryStatusLine();
  void failedReencryptionHoldsAutomaticPushes();
  void reencryptFailureIsReportedNotFinished();
  void linkedEntriesAndFoldersAreRefusedBeforePassRuns();
  void aLinkedListIsRefusedWithoutASigningKey();
  void entryThatIsNoRegularFileIsRefusedBeforePassRuns();
  void passReadsDifferently_data();
  void passReadsDifferently();
  void aListPassReadsDifferentlyIsRefused();
  void gitPullBlockingReturnsAfterPassRanWhateverItsExitCode();
  void gitPullBlockingStopsAtItsDeadline();
  void linkedFolderThatCannotBeUnlinkedReportsDeleteFailed();
  void linkedFolderKnownToGitIsForgottenByGitAlone();
  void linkedFolderRemovalSaysWhenTheCommitFails();
  void linkedFolderGitFailureIsReported();
  void insertRefusesAFingerprintHeldByTwoKeys();
  void initRefusesAChildListHeldByTwoKeys();
  void passRunsAreCheckedForEntriesThatWouldGainReaders();
  void theProbeHandsAddressesAsTheBackendEncrypts();
  void theProbeReadsTheKeysGpgNames();
  void moveIsRefusedOverChangesGitHasNotRecorded();
  void anUnfinishedGitStatusRefusesTheInsert();
  void unfinishedIgnoredListingsAreNotTakenAsNone();
  void unrecordedChangesNameTheGitignoreOfTheirOwnRepository();
  void insertSaysWhenGitIgnoresTheNewEntry();
  void moveRefusesIgnoredFilesThatWouldBeCommittedWhereTheyLand();
  void initWithGitIsRefusedOverUnrecordedChangesAndReportsIgnoredEntries();
  void removeSaysWhenGitDidNotRecordIt();
  void aRejectedPushIsAFailure();
  void aPushThatLeftCommitsIsAFailure();
  void aPullThatLeftChangesOutIsAFailure();

private:
  struct Call {
    QStringList args;
    QString stdinData;
    QString cwd;
    QString storeEnv;
  };
  auto waitForCall() -> Call;
  auto makePass() -> RealPass *;
  auto makeGitStore(const QString &root, AppSettings *settings, QString *log)
      -> bool;

  QTemporaryDir m_dir;
  QString m_store;
  QString m_log;
  AppSettings m_settings;
};

void tst_realpass::initTestCase() {
  isolateTestSettings();
  // None of the user's own git config: an ignore file, hooks or a template
  // would change what the real-Git tests see. Git reads
  // $XDG_CONFIG_HOME/git/ignore even without any config, hence the
  // excludesFile.
  qputenv("GIT_CONFIG_NOSYSTEM", "1");
  qputenv("GIT_CONFIG_GLOBAL", "/dev/null");
  qunsetenv("GIT_CONFIG_PARAMETERS");
  // Nor a repository or template named from outside (as in a Git hook):
  // the fixture's git commands must stay in the temporary store.
  for (const char *name :
       {"GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_OBJECT_DIRECTORY",
        "GIT_COMMON_DIR", "GIT_TEMPLATE_DIR"}) {
    qunsetenv(name);
  }
  qputenv("GIT_CONFIG_COUNT", "1");
  qputenv("GIT_CONFIG_KEY_0", "core.excludesFile");
  qputenv("GIT_CONFIG_VALUE_0", "/dev/null");
#ifdef Q_OS_WIN
  QSKIP("the stand-in pass is a shell script");
#endif
  QVERIFY(m_dir.isValid());
  m_store =
      QDir(m_dir.path()).filePath(QStringLiteral("store")) + QLatin1Char('/');
  QVERIFY(QDir().mkpath(m_store + QStringLiteral("folder")));
  m_log = QDir(m_dir.path()).filePath(QStringLiteral("call.log"));

  const QString script = QDir(m_dir.path()).filePath(QStringLiteral("pass"));
  QFile f(script);
  QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
  // One record per invocation; written to a temp name and renamed so the
  // test never reads a half-written log.
  f.write("#!/bin/sh\n");
  f.write(QStringLiteral("LOG='%1'\n").arg(m_log).toUtf8());
  f.write("{\n  printf 'ARGS\\n'; for a in \"$@\"; do printf '%s\\n' \"$a\"; "
          "done\n");
  f.write("  printf 'STDIN\\n'; cat\n  printf '\\nCWD\\n'; pwd\n");
  f.write(
      "  printf 'STORE\\n%s\\n' \"$PASSWORD_STORE_DIR\"\n} > \"$LOG.tmp\"\n");
  f.write("mv \"$LOG.tmp\" \"$LOG\"\nexit 0\n");
  f.close();
  QVERIFY(
      f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));

  m_settings = QtPassSettings::load();
  m_settings.passExecutable = script;
  m_settings.passStore = m_store;
  m_settings.usePass = true;
  QtPassSettings::save(m_settings);
}

void tst_realpass::init() { QFile::remove(m_log); }

auto tst_realpass::makePass() -> RealPass * {
  auto *pass = new RealPass;
  pass->init(m_settings);
  pass->updateEnv();
  return pass;
}

/**
 * @brief A store at @p root that is a real Git repository, and a stand-in
 *        pass for it: `pass git` runs the real git in the store, as pass
 *        does; every other call is appended to @p log, and an insert also
 *        writes the entry and commits it as pass would (an ignored one
 *        stays uncommitted).
 */
auto tst_realpass::makeGitStore(const QString &root, AppSettings *settings,
                                QString *log) -> bool {
  const QString store = QDir(root).filePath(QStringLiteral("store"));
  *log = QDir(root).filePath(QStringLiteral("pass.log"));
  const QString script = QDir(root).filePath(QStringLiteral("pass"));
  QFile f(script);
  if (!initRepository(store) ||
      !f.open(QIODevice::WriteOnly | QIODevice::Text)) {
    return false;
  }
  f.write(
      QStringLiteral("#!/bin/sh\n"
                     "cd \"$PASSWORD_STORE_DIR\" || exit 1\n"
                     "if [ \"$1\" = git ]; then shift; exec git \"$@\"; fi\n"
                     "printf '%s\\n' \"$*\" >> '%1'\n"
                     "if [ \"$1\" = insert ]; then\n"
                     "  for a in \"$@\"; do name=$a; done\n"
                     "  cat > \"$name.gpg\"\n"
                     "  git add -- \"$name.gpg\" 2>/dev/null &&\n"
                     "    git commit -q -m \"Add $name\" 2>/dev/null\n"
                     "  exit 0\n"
                     "fi\n"
                     "if [ \"$1\" = rm ]; then\n"
                     "  for a in \"$@\"; do name=$a; done\n"
                     "  rm -rf -- \"$name.gpg\" \"$name\"\n"
                     "  if [ ! -e ../rm-without-git ]; then\n"
                     "    git rm -qr --cached --ignore-unmatch -- "
                     "\"$name.gpg\" \"$name\" 2>/dev/null &&\n"
                     "      git commit -q -m \"Remove $name\" 2>/dev/null\n"
                     "  fi\n"
                     "  exit 0\n"
                     "fi\n"
                     "cat > /dev/null\n"
                     "exit 0\n")
          .arg(*log)
          .toUtf8());
  f.close();
  if (!f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                        QFile::ExeOwner)) {
    return false;
  }
  *settings = m_settings;
  settings->passExecutable = script;
  settings->passStore = store + QLatin1Char('/');
  settings->useGit = true;
  return true;
}

// QTRY_* macros return from a void function; this variant returns a value.
auto tst_realpass::waitForCall() -> Call {
  Call call;
  QTRY_VERIFY_WITH_TIMEOUT_RETURN(QFile::exists(m_log), 5000, call);
  QFile f(m_log);
  if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
    return call;
  }
  const QString text = QString::fromUtf8(f.readAll());
  const QString args = text.section(QStringLiteral("ARGS\n"), 1)
                           .section(QStringLiteral("STDIN\n"), 0, 0);
  call.args = args.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
  call.stdinData = text.section(QStringLiteral("STDIN\n"), 1)
                       .section(QStringLiteral("\nCWD\n"), 0, 0);
  call.cwd = text.section(QStringLiteral("CWD\n"), 1)
                 .section(QStringLiteral("STORE\n"), 0, 0)
                 .trimmed();
  call.storeEnv = text.section(QStringLiteral("STORE\n"), 1).trimmed();
  return call;
}

void tst_realpass::gitCommands() {
  QScopedPointer<RealPass> pass(makePass());
  pass->GitInit();
  Call call = waitForCall();
  QCOMPARE(call.args,
           (QStringList{QStringLiteral("git"), QStringLiteral("init")}));
  QCOMPARE(QDir(call.cwd).canonicalPath(), QDir(m_store).canonicalPath());
  QCOMPARE(QDir(call.storeEnv).canonicalPath(), QDir(m_store).canonicalPath());

  QFile::remove(m_log);
  pass->GitPull();
  QCOMPARE(waitForCall().args,
           (QStringList{QStringLiteral("git"), QStringLiteral("pull")}));
  QFile::remove(m_log);
  pass->GitPush();
  QCOMPARE(waitForCall().args,
           (QStringList{QStringLiteral("git"), QStringLiteral("push")}));
}

void tst_realpass::showAndGrep() {
  QScopedPointer<RealPass> pass(makePass());
  pass->Show(QStringLiteral("folder/entry"));
  QCOMPARE(waitForCall().args,
           (QStringList{QStringLiteral("show"), QStringLiteral("--"),
                        QStringLiteral("folder/entry")}));
  QFile::remove(m_log);
  // Search does not go through pass any more (its `find -L` follows links);
  // with no GPG executable it answers empty instead.
  AppSettings noGpg = m_settings;
  noGpg.gpgExecutable.clear();
  pass->init(noGpg);
  QSignalSpy grepSpy(pass.data(), &Pass::finishedGrep);
  pass->Grep(QStringLiteral("-needle"), true);
  QCOMPARE(grepSpy.count(), 1);
  QTest::qWait(200);
  QVERIFY2(!QFile::exists(m_log), "pass grep must not run");
  pass->init(m_settings);
}

/**
 * @brief The pass backend's search decrypts the store's real .gpg files with
 *        gpg and nothing behind a link: `pass grep` runs `find -L`, which
 *        would have followed Bank.gpg -> outside and searched a file that is
 *        not the store's.
 */
void tst_realpass::grepDecryptsRealEntriesOnlyNeverThroughALink() {
  QTemporaryDir outsideDir;
  QVERIFY(outsideDir.isValid());
  const QString outsideSecret =
      QDir(outsideDir.path()).filePath(QStringLiteral("secret.gpg"));
  for (const QString &path :
       {m_store + QStringLiteral("folder/real.gpg"), outsideSecret}) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("ciphertext");
  }
  const QString bank = m_store + QStringLiteral("Bank.gpg");
  QVERIFY(QFile::link(outsideSecret, bank));
  // A gpg that "decrypts" by echoing which file it was given.
  const QString gpgLog = QDir(m_dir.path()).filePath(QStringLiteral("gpg.log"));
  const QString fakeGpg = QDir(m_dir.path()).filePath(QStringLiteral("gpg"));
  {
    QFile f(fakeGpg);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\n");
    f.write(QStringLiteral("for a in \"$@\"; do last=\"$a\"; done\n"
                           "printf '%s\\n' \"$last\" >> '%1'\n"
                           "printf 'needle in %s\\n' \"$last\"\n")
                .arg(gpgLog)
                .toUtf8());
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const auto cleanup = qScopeGuard([&] {
    QFile::remove(bank);
    QFile::remove(m_store + QStringLiteral("folder/real.gpg"));
    QFile::remove(gpgLog);
    QFile::remove(fakeGpg);
  });
  AppSettings withGpg = m_settings;
  withGpg.gpgExecutable = fakeGpg;
  QScopedPointer<RealPass> pass(makePass());
  pass->init(withGpg);
  QSignalSpy grepSpy(pass.data(), &Pass::finishedGrep);
  pass->Grep(QStringLiteral("needle"), false);
  QVERIFY(grepSpy.count() > 0 || grepSpy.wait(10000));
  const auto results =
      grepSpy.takeFirst().at(0).value<QList<QPair<QString, QStringList>>>();
  QStringList entries;
  for (const auto &r : results) {
    entries << r.first;
  }
  QCOMPARE(entries, QStringList{QStringLiteral("folder/real")});
  QFile log(gpgLog);
  QVERIFY(log.open(QIODevice::ReadOnly));
  const QString decrypted = QString::fromUtf8(log.readAll());
  QVERIFY2(!decrypted.contains(QStringLiteral("Bank.gpg")) &&
               !decrypted.contains(outsideSecret),
           qPrintable("gpg was handed: " + decrypted));
  QVERIFY2(!QFile::exists(m_log), "pass itself is not involved in a search");
}

/**
 * @brief An entry or folder name starting with ':' is a name in the store:
 *        Qt takes it for a resource path, and the checks then looked at the
 *        store root's list while pass writes under `<store>/:team`. Its own
 *        list (here one pass reads differently: a dash line) is the one
 *        judged, so the insert is refused before pass runs (scan finding
 *        ANT-2026-70DZK0Q9).
 */
void tst_realpass::aColonNameIsCheckedInTheStore() {
  const QString folder = m_store + QStringLiteral(":team");
  const auto cleanup = qScopeGuard([&] { QDir(folder).removeRecursively(); });
  QVERIFY(QDir().mkpath(folder));
  {
    QFile list(folder + QStringLiteral("/.gpg-id"));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QVERIFY(list.write("-oops\n") > 0);
  }
  QScopedPointer<RealPass> pass(makePass());
  QSignalSpy critical(pass.data(), &Pass::critical);
  pass->Insert(QStringLiteral(":team/db"), QStringLiteral("v"), false);
  QTest::qWait(300);
  QCOMPARE(critical.count(), 1);
  QVERIFY2(!QFile::exists(m_log), "the stand-in pass must not have run");
}

void tst_realpass::insertPipesTheValue() {
  QScopedPointer<RealPass> pass(makePass());
  pass->Insert(QStringLiteral("folder/new"),
               QStringLiteral("hunter2\nuser: me\n"), false);
  Call call = waitForCall();
  QCOMPARE(call.args,
           (QStringList{QStringLiteral("insert"), QStringLiteral("-m"),
                        QStringLiteral("--"), QStringLiteral("folder/new")}));
  QCOMPARE(call.stdinData, QStringLiteral("hunter2\nuser: me\n"));

  QFile::remove(m_log);
  pass->Insert(QStringLiteral("folder/new"), QStringLiteral("x"), true);
  QCOMPARE(waitForCall().args,
           (QStringList{QStringLiteral("insert"), QStringLiteral("-m"),
                        QStringLiteral("-f"), QStringLiteral("--"),
                        QStringLiteral("folder/new")}));

  // An absolute name inside the store goes to pass relative to it: pass
  // would save <store>/<the whole path> for the root's recipients.
  QFile::remove(m_log);
  pass->Insert(m_store + QStringLiteral("folder/abs"), QStringLiteral("x"),
               false);
  QCOMPARE(waitForCall().args,
           (QStringList{QStringLiteral("insert"), QStringLiteral("-m"),
                        QStringLiteral("--"), QStringLiteral("folder/abs")}));

  // A name that starts with a dash stays the entry, not pass's -f.
  QFile::remove(m_log);
  pass->Insert(QStringLiteral("./-f"), QStringLiteral("x"), false);
  QCOMPARE(waitForCall().args,
           (QStringList{QStringLiteral("insert"), QStringLiteral("-m"),
                        QStringLiteral("--"), QStringLiteral("-f")}));
}

/**
 * @brief pass finds an entry's folder with $(dirname -- "$path"), which
 *        drops a trailing line feed: for "Finance\n/payroll" it encrypts to
 *        Finance/.gpg-id, not the list QtPass checked. Such a name is
 *        refused before pass runs (ANT-2026-8GVC0RW0).
 */
void tst_realpass::insertRefusesALineBreakInTheName() {
  QScopedPointer<RealPass> pass(makePass());
  QSignalSpy critical(pass.data(), &Pass::critical);
  QFile::remove(m_log);
  for (const QString &name :
       {QStringLiteral("Finance\n/payroll"), QStringLiteral("a\rb"),
        QStringLiteral("entry\n")}) {
    critical.clear();
    pass->Insert(name, QStringLiteral("x"), false);
    QCOMPARE(critical.count(), 1);
  }
  QTest::qWait(300); // nothing is queued; give a stray pass a chance
  QVERIFY2(!QFile::exists(m_log), "pass must not run on such a name");
}

/**
 * @brief pass writes the entry, then its git commit fails (one that cannot
 *        be signed, say) and pass exits non-zero: the entry is saved, for a
 *        new entry and for an edited one alike. When pass fails before it
 *        writes, or gpg breaks off part-way ("Password encryption
 *        aborted."), nothing was saved. Two saves of one entry queued back
 *        to back: the second compares against what the first left, not
 *        against the entry before either ran.
 */
void tst_realpass::insertWhoseCommitFailsSaysWhetherTheEntryWasWritten() {
  const QString entry = m_store + QStringLiteral("folder/edited.gpg");
  const auto writeEntry = [&entry](const QByteArray &bytes) {
    QFile f(entry);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
  };
  // The value piped in says what this stand-in does: "ok" writes and
  // succeeds, "commit" writes and then fails as git does, "abort" leaves a
  // partial file as gpg breaking off does, anything else fails first.
  const QString script =
      QDir(m_dir.path()).filePath(QStringLiteral("pass-commit-fails"));
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\nmode=$(cat)\n"
            "for last; do :; done\n"
            "out=\"$PASSWORD_STORE_DIR/$last.gpg\"\n"
            "case \"$mode\" in\n"
            "ok) printf 'new %s\\n' \"$$\" > \"$out\"; exit 0 ;;\n"
            "commit) printf 'new %s\\n' \"$$\" > \"$out\"\n"
            "  echo 'error: gpg failed to sign the data' >&2 ;;\n"
            "abort) printf 'part' > \"$out\"\n"
            "  echo 'Password encryption aborted.' >&2 ;;\n"
            "*) echo 'gpg: no public key' >&2 ;;\n"
            "esac\nexit 1\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  AppSettings settings = m_settings;
  settings.passExecutable = script;
  // Runs the inserts in turn on one backend; what the (single) failure
  // said: whether the entry was written, and the box's title if any.
  const auto run =
      [&settings](const QString &name, bool overwrite,
                  const QStringList &modes) -> std::pair<bool, QString> {
    RealPass pass;
    pass.init(settings);
    pass.updateEnv();
    QSignalSpy failed(&pass, &Pass::insertFailed);
    QSignalSpy critical(&pass, &Pass::critical);
    for (const QString &mode : modes) {
      pass.Insert(name, mode, overwrite);
    }
    if (!failed.wait(5000) && failed.isEmpty()) {
      return {false, QStringLiteral("no insertFailed")};
    }
    const bool written = failed.first().at(1).toBool();
    const QString title =
        critical.isEmpty() ? QString() : critical.first().at(0).toString();
    return {written, title};
  };
  const QString edited = QStringLiteral("folder/edited");

  // An existing entry, rewritten before the commit fails.
  QVERIFY(writeEntry("old"));
  auto [written, title] = run(edited, true, {QStringLiteral("commit")});
  QVERIFY2(written, "the edited entry was written");
  QCOMPARE(title, QStringLiteral("Saved, not committed"));

  // An existing entry pass never got to: not written, no box.
  QVERIFY(writeEntry("old"));
  std::tie(written, title) = run(edited, true, {QStringLiteral("fail")});
  QVERIFY(!written);
  QVERIFY2(title.isEmpty(), qPrintable(title));

  // gpg broke off and left a partial file: changed, but no entry.
  QVERIFY(writeEntry("old"));
  std::tie(written, title) = run(edited, true, {QStringLiteral("abort")});
  QVERIFY2(!written, "a broken-off encryption is not a saved entry");
  QVERIFY2(title.isEmpty(), qPrintable(title));

  // Two saves queued: the first writes and succeeds, the second fails
  // before it writes. The second did not write, whatever the first did.
  QVERIFY(writeEntry("old"));
  std::tie(written, title) =
      run(edited, true, {QStringLiteral("ok"), QStringLiteral("fail")});
  QVERIFY2(!written, "the second save wrote nothing");
  QVERIFY2(title.isEmpty(), qPrintable(title));

  // A new entry, written before the commit fails.
  QFile::remove(m_store + QStringLiteral("folder/fresh.gpg"));
  std::tie(written, title) =
      run(QStringLiteral("folder/fresh"), false, {QStringLiteral("commit")});
  QVERIFY(written);
  QCOMPARE(title, QStringLiteral("Saved, not committed"));

  // An entry a co-writer padded to gigabytes (sparse here) is told apart at
  // once: hashing all of it stalled the window before every save (scan
  // finding ANT-2026-XZKCLIWH).
  {
    QFile huge(entry);
    QVERIFY(huge.open(QIODevice::WriteOnly));
    QVERIFY(huge.write("old") == 3);
    if (!huge.resize(qint64(8) * 1024 * 1024 * 1024)) {
      QSKIP("this file system cannot hold a sparse 8 GiB file");
    }
  }
  QElapsedTimer timer;
  timer.start();
  std::tie(written, title) = run(edited, true, {QStringLiteral("commit")});
  QVERIFY2(timer.elapsed() < 3000,
           qPrintable(QString::number(timer.elapsed())));
  QVERIFY2(written, "the padded entry was rewritten");
  QFile::remove(entry);
}

/**
 * @brief An insert whose pass cannot start reports that (the error is posted)
 *        before the next queued insert starts, as every other failure is:
 *        when the error is handled the next entry is not written yet, so the
 *        failed insert cannot be credited with it, and the next insert then
 *        runs and reports on its own.
 */
void tst_realpass::insertThatCannotStartIsNotCreditedWithTheNextWrite() {
  const QString script =
      QDir(m_dir.path()).filePath(QStringLiteral("pass-late-start"));
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    // stdin is not read: QProcess writes it from the event loop, which
    // this test holds off on purpose.
    f.write("#!/bin/sh\nfor last; do :; done\n"
            "printf 'new %s\\n' \"$$\" > \"$PASSWORD_STORE_DIR/$last.gpg\"\n"
            "exit 0\n");
    f.close();
    // Not executable yet: the first insert cannot start.
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner));
  }
  const QString first = m_store + QStringLiteral("folder/never.gpg");
  const QString second = m_store + QStringLiteral("folder/later.gpg");
  QFile::remove(first);
  QFile::remove(second);
  AppSettings settings = m_settings;
  settings.passExecutable = script;
  RealPass pass;
  pass.init(settings);
  pass.updateEnv();
  QSignalSpy failed(&pass, &Pass::insertFailed);
  QSignalSpy critical(&pass, &Pass::critical);
  QSignalSpy inserted(&pass, &Pass::finishedInsert);

  pass.Insert(QStringLiteral("folder/never"), QStringLiteral("v"), false);
  QVERIFY(QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                            QFile::ExeOwner));
  bool secondWrittenAtError = true;
  connect(&pass, &Pass::insertFailed, &pass,
          [&] { secondWrittenAtError = QFile::exists(second); });
  pass.Insert(QStringLiteral("folder/later"), QStringLiteral("v"), false);
  // Held off without the event loop: the second must not start before the
  // first insert's error is out.
  QThread::msleep(300);
  QVERIFY2(!QFile::exists(second),
           "nothing starts while a failed start's error is on its way");

  QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 5000);
  QVERIFY2(!failed.first().at(1).toBool(),
           "the insert that never started wrote nothing");
  QVERIFY2(!secondWrittenAtError,
           "the error was handled before the next insert ran");
  QCOMPARE(critical.count(), 0);
  QVERIFY(!QFile::exists(first));
  QTRY_COMPARE_WITH_TIMEOUT(inserted.count(), 1, 5000);
  QVERIFY(QFile::exists(second));
}

/**
 * @brief insertsPending() counts every queued insert until it reports, so a
 *        PasswordDialog can tell an earlier insert's report from its own.
 */
void tst_realpass::insertsPendingCountsTheInsertsYetToReport() {
  RealPass pass;
  pass.init(m_settings);
  pass.updateEnv();
  QSignalSpy inserted(&pass, &Pass::finishedInsert);
  QCOMPARE(pass.insertsPending(), 0);
  // Queued synchronously, so neither has reported yet.
  pass.Insert(QStringLiteral("folder/one"), QStringLiteral("v"), false);
  pass.Insert(QStringLiteral("folder/two"), QStringLiteral("v"), false);
  QCOMPARE(pass.insertsPending(), 2);
  QTRY_COMPARE(inserted.count(), 2);
  QCOMPARE(pass.insertsPending(), 0);
}

/**
 * @brief Scan ANT-2026-1299KSWS: while an insert's report goes out,
 *        reportedInsert() names the entry that insert wrote, in queue
 *        order, so the window shows only that entry again. Outside a report
 *        it is empty.
 */
void tst_realpass::eachInsertReportNamesItsEntry() {
  RealPass pass;
  pass.init(m_settings);
  pass.updateEnv();
  QStringList reported;
  connect(&pass, &Pass::finishedInsert, this,
          [&pass, &reported] { reported << pass.reportedInsert(); });
  pass.Insert(QStringLiteral("folder/one"), QStringLiteral("v"), false);
  pass.Insert(QStringLiteral("folder/two"), QStringLiteral("v"), false);
  QTRY_COMPARE(reported.size(), 2);
  const QDir store(m_store);
  QCOMPARE(reported,
           QStringList({QDir::cleanPath(store.filePath("folder/one.gpg")),
                        QDir::cleanPath(store.filePath("folder/two.gpg"))}));
  QVERIFY(pass.reportedInsert().isEmpty());
}

/**
 * @brief An insert while git is mid-merge is refused before `pass` runs. The
 *        stand-in `pass git rev-parse --git-path` reports a MERGE_HEAD that
 *        exists in the store, as real git would during a stopped merge.
 */
void tst_realpass::refusesToInsertDuringAnUnfinishedMerge() {
  QVERIFY(QDir().mkpath(m_store + QStringLiteral(".git")));
  {
    QFile marker(m_store + QStringLiteral(".git/MERGE_HEAD"));
    QVERIFY(marker.open(QIODevice::WriteOnly | QIODevice::Text));
    marker.write("x\n");
  }
  const QString calls =
      QDir(m_dir.path()).filePath(QStringLiteral("merge-calls.log"));
  const auto cleanup = qScopeGuard([&] {
    QFile::remove(m_store + QStringLiteral(".git/MERGE_HEAD"));
    QDir(m_store).rmdir(QStringLiteral(".git"));
    QFile::remove(calls);
  });
  const QString script =
      QDir(m_dir.path()).filePath(QStringLiteral("merge-pass"));
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    // For the rebase/merge probe, name the markers relative to the store;
    // MERGE_HEAD exists. Any other pass call is logged, to show none ran.
    f.write(QStringLiteral(
                "#!/bin/sh\n"
                "if [ \"$1\" = git ] && [ \"$2\" = rev-parse ]; then\n"
                "  printf '%s\\n' .git/rebase-merge .git/rebase-apply "
                ".git/MERGE_HEAD .git/CHERRY_PICK_HEAD .git/REVERT_HEAD\n"
                "  exit 0\n"
                "fi\n"
                "printf 'CALL\\n' >> '%1'\n"
                "exit 0\n")
                .arg(calls)
                .toUtf8());
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  AppSettings s = m_settings;
  s.useGit = true;
  s.passExecutable = script;
  RealPass pass;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy inserted(&pass, &Pass::finishedInsert);
  pass.Insert(QStringLiteral("newsite"), QStringLiteral("v"), false);
  QTest::qWait(200);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Unfinished Git operation"));
  QVERIFY2(
      criticalSpy.first().at(1).toString().contains(QStringLiteral("merge")),
      qPrintable(criticalSpy.first().at(1).toString()));
  QCOMPARE(inserted.count(), 0);
  QVERIFY2(!QFile::exists(calls),
           "pass insert must not run during the unfinished merge");
}

/**
 * @brief `pass insert` commits by itself, so there is no point to re-check
 *        after a queued pull; an insert is refused while a pull is still in
 *        flight, so its conflict cannot swallow the entry.
 */
void tst_realpass::refusesToInsertWhileAPullIsInFlight() {
  const QString script =
      QDir(m_dir.path()).filePath(QStringLiteral("sleeping-pull-pass"));
  const QString calls =
      QDir(m_dir.path()).filePath(QStringLiteral("pull-calls.log"));
  const auto cleanup = qScopeGuard([&] {
    QFile::remove(script);
    QFile::remove(calls);
  });
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    // `git pull` sleeps so it is still in flight; `git rev-parse` answers with
    // paths that do not exist (no unfinished operation). Anything else is
    // logged, to show no insert ran.
    f.write(QStringLiteral(
                "#!/bin/sh\n"
                "if [ \"$1\" = git ] && [ \"$2\" = pull ]; then sleep 5; "
                "exit 0; fi\n"
                "if [ \"$1\" = git ] && [ \"$2\" = rev-parse ]; then\n"
                "  printf '%s\\n' .git/rebase-merge .git/rebase-apply "
                ".git/MERGE_HEAD .git/CHERRY_PICK_HEAD .git/REVERT_HEAD\n"
                "  exit 0\n"
                "fi\n"
                "printf 'CALL\\n' >> '%1'\n"
                "exit 0\n")
                .arg(calls)
                .toUtf8());
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  AppSettings s = m_settings;
  s.useGit = true;
  s.passExecutable = script;
  RealPass pass;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy inserted(&pass, &Pass::finishedInsert);
  pass.GitPull();
  pass.Insert(QStringLiteral("folder/new"), QStringLiteral("v"), false);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Update in progress"));
  QCOMPARE(inserted.count(), 0);
  QVERIFY2(!QFile::exists(calls),
           "pass insert must not run while a pull is in flight");
}

/**
 * @brief With a signing key, a folder's own list that this device never
 *        used is missed once it is removed, and pass is not started: one
 *        that was there when the store was first opened, and one above a
 *        folder this device saved in. pass would take the parent's list.
 */
void tst_realpass::aListNeverUsedHereIsMissedOnceRemoved() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  const QString signer =
      QStringLiteral("0123456789ABCDEF0123456789ABCDEF01234567");
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QString store = QDir::cleanPath(storeDir.path());
  const QDir root(store);
  // A gpg that verifies anything as signed by `signer`.
  const QString gpg = QDir(m_dir.path()).filePath(QStringLiteral("seen-gpg"));
  {
    QFile f(gpg);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(QStringLiteral(
                "#!/bin/sh\ncat >/dev/null\n"
                "printf '[GNUPG:] VALIDSIG %1 2026-09-19 1758200000 0 4 0 1 "
                "10 00 %1\\n'\n"
                "printf 'pub:u:4096:1:X:1:::u:::scSC:\\n'\nexit 0\n")
                .arg(signer)
                .toUtf8());
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const auto write = [&root](const QString &name, const QByteArray &bytes) {
    QFile f(root.filePath(name));
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
  };
  const auto list = [&write](const QString &folder) {
    return write(folder + QStringLiteral(".gpg-id"), "ALICE\n") &&
           write(folder + QStringLiteral(".gpg-id.sig"), "sig");
  };
  const auto unlist = [&root](const QString &folder) {
    return QFile::remove(root.filePath(folder + QStringLiteral(".gpg-id"))) &&
           QFile::remove(root.filePath(folder + QStringLiteral(".gpg-id.sig")));
  };
  // There when this device opens the store for the first time.
  QVERIFY(root.mkpath(QStringLiteral("secret")));
  QVERIFY(root.mkpath(QStringLiteral("plain")));
  QVERIFY(list(QString()));
  QVERIFY(list(QStringLiteral("secret/")));
  QVERIFY(write(QStringLiteral("secret/entry.gpg"), "x"));
  AppSettings settings = m_settings;
  settings.passStore = store;
  settings.gpgExecutable = gpg;
  settings.passSigningKey = signer;
  RealPass pass;
  pass.init(settings);
  pass.updateEnv();
  QSignalSpy critical(&pass, &Pass::critical);
  const auto refused = [&](const QString &name, bool overwrite,
                           const QString &missing) {
    QFile::remove(m_log);
    critical.clear();
    pass.Insert(name, QStringLiteral("v"), overwrite);
    QTest::qWait(300);
    return !QFile::exists(m_log) && critical.count() == 1 &&
           critical.first().value(0).toString() ==
               QStringLiteral("Recipient list missing") &&
           critical.first().value(1).toString().contains(
               QDir::toNativeSeparators(root.filePath(missing)));
  };
  const auto passRan = [&](const QString &name) {
    QFile::remove(m_log);
    critical.clear();
    pass.Insert(name, QStringLiteral("v"), false);
    return QTest::qWaitFor([this] { return QFile::exists(m_log); }, 5000) &&
           critical.isEmpty();
  };

  QVERIFY(unlist(QStringLiteral("secret/")));
  QVERIFY2(refused(QStringLiteral("secret/entry"), true,
                   QStringLiteral("secret/.gpg-id")),
           "a save over an entry that was there at the first open");
  QVERIFY2(refused(QStringLiteral("secret/new"), false,
                   QStringLiteral("secret/.gpg-id")),
           "a new entry in that folder");
  QVERIFY2(passRan(QStringLiteral("plain/x")),
           "a folder that never had a list takes the root's");

  // A pull brings two folders, each with a list of its own.
  QVERIFY(root.mkpath(QStringLiteral("admins/ci")));
  QVERIFY(list(QStringLiteral("admins/")));
  QVERIFY(list(QStringLiteral("admins/ci/")));
  QVERIFY(passRan(QStringLiteral("admins/ci/deploy")));
  QVERIFY(unlist(QStringLiteral("admins/")));
  QVERIFY2(refused(QStringLiteral("admins/attack"), false,
                   QStringLiteral("admins/.gpg-id")),
           "a new entry beside the folder saved in");

  // A list Users wrote: the fake pass writes none, so it is there already,
  // and Init() leaves the list it is to write out of its checks.
  QVERIFY(root.mkpath(QStringLiteral("hr")));
  QVERIFY(list(QStringLiteral("hr/")));
  QCOMPARE(GpgIdGeneration::seen(root.filePath(QStringLiteral("hr/.gpg-id"))),
           std::optional<bool>(false));
  UserInfo alice;
  alice.key_id = QStringLiteral("ALICE");
  alice.enabled = true;
  critical.clear();
  pass.Init(root.filePath(QStringLiteral("hr")), {alice});
  QTRY_COMPARE(
      GpgIdGeneration::seen(root.filePath(QStringLiteral("hr/.gpg-id"))),
      std::optional<bool>(true));
  QCOMPARE(critical.count(), 0);
  QVERIFY(unlist(QStringLiteral("hr/")));
  QVERIFY2(
      refused(QStringLiteral("hr/new"), false, QStringLiteral("hr/.gpg-id")),
      "a list written through Users");

  // A folder pass renames takes its list along; renamed here in pass's
  // place, while the fake one runs.
  QVERIFY(root.mkpath(QStringLiteral("team")));
  QVERIFY(list(QStringLiteral("team/")));
  QVERIFY(write(QStringLiteral("team/e.gpg"), "x"));
  critical.clear();
  pass.Move(root.filePath(QStringLiteral("team")),
            root.filePath(QStringLiteral("crew")), false);
  QCOMPARE(critical.count(), 0);
  QVERIFY(QDir().rename(root.filePath(QStringLiteral("team")),
                        root.filePath(QStringLiteral("crew"))));
  QTRY_COMPARE(
      GpgIdGeneration::seen(root.filePath(QStringLiteral("crew/.gpg-id"))),
      std::optional<bool>(true));
  QVERIFY(unlist(QStringLiteral("crew/")));
  QVERIFY2(refused(QStringLiteral("crew/new"), false,
                   QStringLiteral("crew/.gpg-id")),
           "the list of a folder renamed here");

  // Without a signing key nothing is noted.
  QVERIFY(root.mkpath(QStringLiteral("unsigned")));
  QVERIFY(list(QStringLiteral("unsigned/")));
  settings.passSigningKey.clear();
  pass.init(settings);
  QVERIFY(passRan(QStringLiteral("unsigned/x")));
  QCOMPARE(
      GpgIdGeneration::seen(root.filePath(QStringLiteral("unsigned/.gpg-id"))),
      std::optional<bool>(false));
#endif
}

/**
 * @brief With a signing key, a move or copy of a folder holding a name that
 *        is not valid UTF-8 is refused before pass runs. Qt leaves such a
 *        name out of its listing, so a folder behind it, with a list of its
 *        own, would go unchecked while pass's find still re-encrypts it.
 */
void tst_realpass::folderWithAnUnreadableNameIsRefusedBeforePassRuns() {
#ifdef Q_OS_WIN
  QSKIP("Windows file names are UTF-16 and always readable");
#else
  const QString signer =
      QStringLiteral("0123456789ABCDEF0123456789ABCDEF01234567");
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QString store = QDir::cleanPath(storeDir.path());
  // A gpg that verifies anything as signed by `signer`.
  const QString gpg = QDir(m_dir.path()).filePath(QStringLiteral("utf8-gpg"));
  {
    QFile f(gpg);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(QStringLiteral(
                "#!/bin/sh\ncat >/dev/null\n"
                "printf '[GNUPG:] VALIDSIG %1 2026-09-19 1758200000 0 4 0 1 "
                "10 00 %1\\n'\n"
                // and, for the key listing, the one block holding it
                "printf 'pub:u:4096:1:X:1:::u:::scSC:\\n'\nexit 0\n")
                .arg(signer)
                .toUtf8());
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  {
    const QString list = QDir(store).filePath(QStringLiteral(".gpg-id"));
    QFile f(list);
    QFile sig(list + QStringLiteral(".sig"));
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write(GpgIdGeneration::withHeader(1, QStringLiteral("."),
                                                "ALICE\n")) > 0);
    QVERIFY(sig.open(QIODevice::WriteOnly));
    QCOMPARE(sig.write("sig"), 3);
  }
  QVERIFY(QDir(store).mkpath(QStringLiteral("team")));
  QVERIFY(QDir(store).mkpath(QStringLiteral("dest")));
  const QString team = QDir(store).filePath(QStringLiteral("team"));
  // The path the folder is to have: inside dest, under its own name.
  const QString dest = QDir(store).filePath(QStringLiteral("dest/team"));
  {
    QFile e(QDir(team).filePath(QStringLiteral("a.gpg")));
    QVERIFY(e.open(QIODevice::WriteOnly));
    e.write("x");
  }
  AppSettings settings = m_settings;
  settings.passStore = store;
  settings.gpgExecutable = gpg;
  settings.passSigningKey = signer;
  RealPass pass;
  pass.init(settings);
  pass.updateEnv();
  QSignalSpy critical(&pass, &Pass::critical);
  const auto passRan = [this]() {
    QTest::qWait(300);
    return QFile::exists(m_log);
  };

  QFile::remove(m_log);
  pass.Copy(team, dest, false);
  // A folder Qt can list completely goes through.
  QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(m_log), 5000);
  QCOMPARE(critical.count(), 0);

  // A folder named in Latin-1, as an old tool or another system may have
  // left it: Qt does not list it, pass would re-encrypt what is in it.
  const QByteArray bad = QFile::encodeName(team) + "/old\xff";
  if (::mkdir(bad.constData(), 0700) != 0) {
    QSKIP("this file system refuses names that are not UTF-8");
  }
  const auto cleanup = qScopeGuard([&bad] { ::rmdir(bad.constData()); });
  QFile::remove(m_log);
  pass.Move(team, dest, false);
  QVERIFY2(!passRan(), "pass never runs over what QtPass could not check");
  QCOMPARE(critical.count(), 1);
  QCOMPARE(critical.first().value(0).toString(),
           QStringLiteral("Cannot check the recipient lists"));
  QVERIFY2(critical.first().value(1).toString().contains(
               QDir::toNativeSeparators(team)),
           qPrintable(critical.first().value(1).toString()));
#endif
}

/**
 * @brief With a signing key set, pass is only asked to encrypt to a signed
 *        list QtPass accepts, as the native backend does (#2077): pass
 *        checks the signature but not the generation or folder lines, so an
 *        older authentic list put back, one signed for another folder, or a
 *        folder whose own list was replaced by a link is refused before pass
 *        runs. A current list goes through. A move or copy is checked at the
 *        path the item is to have: pass re-encrypts what lands there and
 *        nothing beside it, and a folder named as the destination is
 *        refused, not entered or merged into.
 */
void tst_realpass::signedListIsCheckedAsTheNativeBackendDoes() {
  const QString signer =
      QStringLiteral("0123456789ABCDEF0123456789ABCDEF01234567");
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QString store = QDir::cleanPath(storeDir.path());
  // A gpg that verifies anything as signed by `signer`.
  const QString gpg = QDir(m_dir.path()).filePath(QStringLiteral("sign-gpg"));
  {
    QFile f(gpg);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(QStringLiteral(
                "#!/bin/sh\ncat >/dev/null\n"
                "printf '[GNUPG:] VALIDSIG %1 2026-09-19 1758200000 0 4 0 1 "
                "10 00 %1\\n'\n"
                // and, for the key listing, the one block holding it
                "printf 'pub:u:4096:1:X:1:::u:::scSC:\\n'\nexit 0\n")
                .arg(signer)
                .toUtf8());
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const QString gpgIdFile = QDir(store).filePath(QStringLiteral(".gpg-id"));
  const auto writeList = [&gpgIdFile](qint64 generation, const QString &folder,
                                      const QByteArray &keys) {
    QFile list(gpgIdFile);
    QFile sig(gpgIdFile + QStringLiteral(".sig"));
    return list.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           list.write(GpgIdGeneration::withHeader(generation, folder, keys)) >
               0 &&
           sig.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           sig.write("sig") == 3;
  };
  AppSettings settings = m_settings;
  settings.passStore = store;
  settings.gpgExecutable = gpg;
  settings.passSigningKey = signer;
  RealPass pass;
  pass.init(settings);
  pass.updateEnv();
  QSignalSpy critical(&pass, &Pass::critical);
  const auto passRan = [this]() {
    QTest::qWait(300);
    return QFile::exists(m_log);
  };

  // Generation 2, for the root: pass is asked, and this device remembers 2.
  QVERIFY(writeList(2, QStringLiteral("."), "ALICE\n"));
  QFile::remove(m_log);
  pass.Insert(QStringLiteral("entry"), QStringLiteral("v"), false);
  QVERIFY2(passRan(), "a current, bound list goes through");
  QCOMPARE(critical.count(), 0);

  // Generation 1 put back, authentic and naming Mallory: refused.
  QVERIFY(writeList(1, QStringLiteral("."), "ALICE\nMALLORY\n"));
  QFile::remove(m_log);
  pass.Insert(QStringLiteral("entry"), QStringLiteral("v"), true);
  QVERIFY2(!passRan(), "pass never sees the secret for a rolled-back list");
  QCOMPARE(critical.count(), 1);

  // A newer list, but signed for another folder: refused.
  QVERIFY(writeList(3, QStringLiteral("team"), "MALLORY\n"));
  QFile::remove(m_log);
  pass.Insert(QStringLiteral("entry"), QStringLiteral("v"), true);
  QVERIFY2(!passRan(), "a list signed for another folder is refused");
  QCOMPARE(critical.count(), 2);

  // A folder whose own list is a link: a move into it is refused, not
  // encrypted to the root's list.
#ifndef Q_OS_WIN
  QVERIFY(writeList(4, QStringLiteral("."), "ALICE\n"));
  QVERIFY(QDir(store).mkpath(QStringLiteral("shared")));
  {
    QFile other(QDir(m_dir.path()).filePath(QStringLiteral("elsewhere")));
    QVERIFY(other.open(QIODevice::WriteOnly));
    other.write("MALLORY\n");
  }
  QVERIFY(QFile::link(QDir(m_dir.path()).filePath(QStringLiteral("elsewhere")),
                      QDir(store).filePath(QStringLiteral("shared/.gpg-id"))));
  {
    QFile e(QDir(store).filePath(QStringLiteral("entry.gpg")));
    QVERIFY(e.open(QIODevice::WriteOnly));
    e.write("x");
  }
  QFile::remove(m_log);
  pass.Move(QDir(store).filePath(QStringLiteral("entry.gpg")),
            QDir(store).filePath(QStringLiteral("shared/entry.gpg")), false);
  QVERIFY2(!passRan(), "no move under a list QtPass cannot vouch for");
  QCOMPARE(critical.count(), 3);
  QCOMPARE(critical.last().at(0).toString(),
           QStringLiteral("Recipient list is a link"));
  QFile::remove(QDir(store).filePath(QStringLiteral("shared/.gpg-id")));
#endif

  // A folder with its own list, moved: pass re-encrypts its entries to that
  // list, which goes along. Checked where it lies now: a current one lets
  // the move through, a rolled-back one does not.
  const QString team = QDir(store).filePath(QStringLiteral("team"));
  QVERIFY(QDir(store).mkpath(QStringLiteral("team")));
  QVERIFY(QDir(store).mkpath(QStringLiteral("dest")));
  {
    QFile e(QDir(team).filePath(QStringLiteral("a.gpg")));
    QVERIFY(e.open(QIODevice::WriteOnly));
    e.write("x");
  }
  const QString teamList = QDir(team).filePath(QStringLiteral(".gpg-id"));
  const auto writeTeamList = [&teamList](qint64 generation,
                                         const QByteArray &keys) {
    QFile list(teamList);
    QFile sig(teamList + QStringLiteral(".sig"));
    return list.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           list.write(GpgIdGeneration::withHeader(
               generation, QStringLiteral("team"), keys)) > 0 &&
           sig.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           sig.write("sig") == 3;
  };
  QVERIFY(writeList(5, QStringLiteral("."), "ALICE\n"));
  QVERIFY(writeTeamList(2, "ALICE\n"));
  const QString signatureTitle =
      QStringLiteral("Check .gpg-id file signature!");
  QFile::remove(m_log);
  pass.Copy(team, QDir(store).filePath(QStringLiteral("dest/team")), false);
  QVERIFY2(passRan(), "a folder whose own list is current goes through");
  const int before = static_cast<int>(critical.count());
  QVERIFY(writeTeamList(1, "ALICE\nMALLORY\n"));
  QFile::remove(m_log);
  pass.Move(team, QDir(store).filePath(QStringLiteral("dest/team")), false);
  QVERIFY2(!passRan(), "a rolled-back list inside the folder is refused");
  QCOMPARE(critical.count(), before + 1);
  QCOMPARE(critical.last().at(0).toString(), signatureTitle);

  // A list this device accepted at generation 2, then put back at 1.
  const auto rolledBack = [&store](const QString &folder) {
    const QString list =
        QDir(QDir(store).filePath(folder)).filePath(QStringLiteral(".gpg-id"));
    const QByteArray current =
        GpgIdGeneration::withHeader(2, folder, "ALICE\n");
    QFile f(list);
    QFile sig(list + QStringLiteral(".sig"));
    if (!QDir(store).mkpath(folder) ||
        !f.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
        f.write(current) <= 0 ||
        !sig.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
        sig.write("sig") != 3) {
      return false;
    }
    f.close();
    if (GpgIdGeneration::accept(list, current, store) !=
        GpgIdGeneration::Verdict::Accepted) {
      return false;
    }
    QFile old(list);
    return old.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           old.write(
               GpgIdGeneration::withHeader(1, folder, "ALICE\nMALLORY\n")) > 0;
  };

  // pass's walk takes hidden entries too: a folder holding only one, under
  // a rolled-back list, is refused.
  QVERIFY(rolledBack(QStringLiteral("hidden")));
  {
    QFile e(QDir(store).filePath(QStringLiteral("hidden/.secret.gpg")));
    QVERIFY(e.open(QIODevice::WriteOnly));
    e.write("x");
  }
  QFile::remove(m_log);
  pass.Move(QDir(store).filePath(QStringLiteral("hidden")),
            QDir(store).filePath(QStringLiteral("dest/hidden")), false);
  QVERIFY2(!passRan(), "a hidden entry's rolled-back list is refused");
  QCOMPARE(critical.count(), before + 2);
  QCOMPARE(critical.last().at(0).toString(), signatureTitle);

  // pass writing into an existing folder re-encrypts all of it, an entry
  // already there under a rolled-back list included. So a folder named as
  // the destination is refused as such, never entered: pass does not run.
  QVERIFY(rolledBack(QStringLiteral("dest/private")));
  {
    QFile e(QDir(store).filePath(QStringLiteral("dest/private/s.gpg")));
    QVERIFY(e.open(QIODevice::WriteOnly));
    e.write("x");
  }
  QFile::remove(m_log);
  pass.Move(QDir(store).filePath(QStringLiteral("entry.gpg")),
            QDir(store).filePath(QStringLiteral("dest")), false);
  QVERIFY2(!passRan(), "pass is not let into the folder and its entries");
  QCOMPARE(critical.count(), before + 3);
  QCOMPARE(critical.last().at(0).toString(), QStringLiteral("Not moved"));
  QVERIFY2(critical.last().at(1).toString().contains(
               QStringLiteral("A folder named %1 already exists")
                   .arg(QDir::toNativeSeparators(
                       QDir(store).filePath(QStringLiteral("dest"))))),
           qPrintable(critical.last().at(1).toString()));
  // Given its own path in that folder, the entry alone is re-encrypted, to
  // the list it lands under (the root's, which is current): the rolled-back
  // list beside it is not in play, and pass runs.
  QFile::remove(m_log);
  pass.Move(QDir(store).filePath(QStringLiteral("entry.gpg")),
            QDir(store).filePath(QStringLiteral("dest/entry.gpg")), false);
  QVERIFY2(passRan(), "an entry moved to its own path goes through");
  QCOMPARE(critical.count(), before + 3);

  // A copy never merges into a folder of the same name, where an incoming
  // entry would get a list already there that no entry uses yet, rolled
  // back here: the folder at the copy's path is refused as such.
  // The rolled-back dest/private from above is gone again first.
  QVERIFY(QDir(QDir(store).filePath(QStringLiteral("dest/private")))
              .removeRecursively());
  QVERIFY(QDir(store).mkpath(QStringLiteral("src/sub")));
  {
    QFile e(QDir(store).filePath(QStringLiteral("src/sub/secret.gpg")));
    QVERIFY(e.open(QIODevice::WriteOnly));
    e.write("x");
  }
  QVERIFY(rolledBack(QStringLiteral("dest/src/sub")));
  QFile::remove(m_log);
  pass.Copy(QDir(store).filePath(QStringLiteral("src")),
            QDir(store).filePath(QStringLiteral("dest/src")), false);
  QVERIFY2(!passRan(), "a list waiting in the destination is not reached");
  QCOMPARE(critical.count(), before + 4);
  QCOMPARE(critical.last().at(0).toString(), QStringLiteral("Not copied"));
  QVERIFY2(critical.last().at(1).toString().contains(
               QStringLiteral("A folder named %1 already exists")
                   .arg(QDir::toNativeSeparators(
                       QDir(store).filePath(QStringLiteral("dest/src"))))),
           qPrintable(critical.last().at(1).toString()));

  // The other way round: a source folder that holds only a rolled-back
  // list would replace the current one in a folder it merged into, whose
  // entry pass would then re-encrypt to it. Refused, as the folder it is.
  QVERIFY(QDir(QDir(store).filePath(QStringLiteral("dest/src")))
              .removeRecursively());
  QVERIFY(rolledBack(QStringLiteral("lists")));
  {
    const QString there = QStringLiteral("dest/lists");
    QVERIFY(QDir(store).mkpath(there));
    QFile list(QDir(QDir(store).filePath(there)).filePath(".gpg-id"));
    QVERIFY(list.open(QIODevice::WriteOnly));
    list.write(GpgIdGeneration::withHeader(7, there, "ALICE\n"));
    QFile sig(list.fileName() + QStringLiteral(".sig"));
    QVERIFY(sig.open(QIODevice::WriteOnly));
    sig.write("sig");
    QFile e(QDir(QDir(store).filePath(there)).filePath("kept.gpg"));
    QVERIFY(e.open(QIODevice::WriteOnly));
    e.write("x");
  }
  QFile::remove(m_log);
  pass.Copy(QDir(store).filePath(QStringLiteral("lists")),
            QDir(store).filePath(QStringLiteral("dest/lists")), false);
  QVERIFY2(!passRan(), "nothing is merged into a folder of the name");
  QCOMPARE(critical.count(), before + 5);
  QCOMPARE(critical.last().at(0).toString(), QStringLiteral("Not copied"));
  QVERIFY2(critical.last().at(1).toString().contains(
               QStringLiteral("A folder named %1 already exists")
                   .arg(QDir::toNativeSeparators(
                       QDir(store).filePath(QStringLiteral("dest/lists"))))),
           qPrintable(critical.last().at(1).toString()));
  // Under a name nothing has yet, the list that folder brings is checked,
  // though no entry in it uses that list.
  QFile::remove(m_log);
  pass.Copy(QDir(store).filePath(QStringLiteral("lists")),
            QDir(store).filePath(QStringLiteral("dest/fresh")), false);
  QVERIFY2(!passRan(), "a list the source brings counts, entries or not");
  QCOMPARE(critical.count(), before + 6);
  QCOMPARE(critical.last().at(0).toString(), signatureTitle);

  // Users (pass init) re-encrypts everything under its folder to each
  // entry's nearest list: a deeper rolled-back list is refused.
  UserInfo alice;
  alice.key_id = signer;
  alice.enabled = true;
  QVERIFY(rolledBack(QStringLiteral("outer/inner")));
  {
    QFile e(QDir(store).filePath(QStringLiteral("outer/inner/e.gpg")));
    QVERIFY(e.open(QIODevice::WriteOnly));
    e.write("x");
  }
  QFile::remove(m_log);
  pass.Init(QDir(store).filePath(QStringLiteral("outer")), {alice});
  QVERIFY2(!passRan(), "init does not re-encrypt under a rolled-back list");
  QCOMPARE(critical.count(), before + 7);
  // The same folder named relative to the store, as --path names it: the
  // walk looks in the store, not in the working directory.
  QFile::remove(m_log);
  pass.Init(QStringLiteral("outer"), {alice});
  QVERIFY2(!passRan(), "a relative folder is checked in the store");
  QCOMPARE(critical.count(), before + 8);
  // And spelled through the target of a store root reached by a link: the
  // walk is in the store's spelling, so the deeper list is still found.
  {
    QTemporaryDir links;
    QVERIFY(links.isValid());
    const QString linkedStore = QDir(links.path()).filePath("store");
    QVERIFY(QFile::link(QDir::cleanPath(store), linkedStore));
    AppSettings linked = settings;
    linked.passStore = linkedStore;
    RealPass viaLink;
    viaLink.init(linked);
    viaLink.updateEnv();
    QSignalSpy linkedCritical(&viaLink, &Pass::critical);
    QFile::remove(m_log);
    viaLink.Init(QDir(QFileInfo(store).canonicalFilePath())
                     .filePath(QStringLiteral("outer")),
                 {alice});
    QVERIFY2(!passRan(), "a folder spelled through the link target is "
                         "checked as the store names it");
    QCOMPARE(linkedCritical.count(), 1);
  }

  // Its own list is the one being written: a folder whose list was
  // removed is no refusal there, that is the way back.
  QVERIFY(rolledBack(QStringLiteral("gone")));
  QVERIFY(QFile::remove(QDir(store).filePath(QStringLiteral("gone/.gpg-id"))));
  {
    QFile e(QDir(store).filePath(QStringLiteral("gone/e.gpg")));
    QVERIFY(e.open(QIODevice::WriteOnly));
    e.write("x");
  }
  QFile::remove(m_log);
  pass.Init(QDir(store).filePath(QStringLiteral("gone")), {alice});
  QVERIFY2(passRan(), "re-initialising a folder whose list was removed");
  QCOMPARE(critical.count(), before + 8);

  // A target in a folder that does not exist is refused whatever the list
  // above it says: pass would make the folder.
  QVERIFY(rolledBack(QStringLiteral("a")));
  QFile::remove(m_log);
  pass.Move(QDir(store).filePath(QStringLiteral("entry.gpg")),
            QDir(store).filePath(QStringLiteral("a/new/renamed.gpg")), false);
  QVERIFY2(!passRan(), "no folder is made on the way");
  QCOMPARE(critical.count(), before + 9);
}

void tst_realpass::removeFileAndFolder() {
  QScopedPointer<RealPass> pass(makePass());
  pass->Remove(QStringLiteral("folder/entry"), false);
  QCOMPARE(waitForCall().args,
           (QStringList{QStringLiteral("rm"), QStringLiteral("-f"),
                        QStringLiteral("--"), QStringLiteral("folder/entry")}));
  QFile::remove(m_log);
  pass->Remove(QStringLiteral("folder"), true);
  QCOMPARE(waitForCall().args,
           (QStringList{QStringLiteral("rm"), QStringLiteral("-rf"),
                        QStringLiteral("--"), QStringLiteral("folder")}));
}

/**
 * @brief Under initIfUnchanged() pass init is not started when the folder's
 *        list changed since the users dialog read it, nor while another
 *        operation is queued (pass writes the list only when it runs). With
 *        the list as read and nothing queued, it starts. Scan
 *        ANT-2026-W7W7B1M9.
 */
void tst_realpass::initIfUnchangedRefusesAChangedListOrABusyQueue() {
  const QString gpgIdFile = m_store + QStringLiteral(".gpg-id");
  QFile original(gpgIdFile);
  const bool hadList = original.open(QIODevice::ReadOnly);
  const QByteArray before = hadList ? original.readAll() : QByteArray();
  original.close();
  const auto restore = qScopeGuard([&] {
    QFile f(gpgIdFile);
    if (hadList && f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      f.write(before);
    } else if (!hadList) {
      QFile::remove(gpgIdFile);
    }
  });
  const auto writeList = [&gpgIdFile](const QByteArray &list) {
    QFile f(gpgIdFile);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           f.write(list) == list.size();
  };
  QVERIFY(writeList("AAAA\n"));
  UserInfo alice;
  alice.key_id = QStringLiteral("AAAA");
  alice.enabled = true;
  QScopedPointer<RealPass> reader(makePass());
  const Pass::RecipientsForEditing read =
      reader->recipientsForEditing(m_store, m_store);
  QCOMPARE(read.recipients, QStringList{QStringLiteral("AAAA")});

  // As read, nothing queued: pass init runs.
  {
    QScopedPointer<RealPass> pass(makePass());
    QSignalSpy critical(pass.data(), &Pass::critical);
    QVERIFY(pass->initIfUnchanged(m_store, {alice}, m_store, m_store, read));
    QCOMPARE(waitForCall().args,
             (QStringList{QStringLiteral("init"), QStringLiteral("--path="),
                          QStringLiteral("AAAA")}));
    QCOMPARE(critical.count(), 0);
  }
  QTest::qWait(200);
  QFile::remove(m_log);

  // A pull lands after the dialog read the list.
  {
    QVERIFY(writeList("BBBB\n"));
    QScopedPointer<RealPass> pass(makePass());
    QSignalSpy critical(pass.data(), &Pass::critical);
    QVERIFY(!pass->initIfUnchanged(m_store, {alice}, m_store, m_store, read));
    QCOMPARE(critical.count(), 1);
    QCOMPARE(critical.first().at(0).toString(),
             QStringLiteral("Recipients not changed"));
    QVERIFY2(critical.first().at(1).toString().contains(
                 QStringLiteral("changed after the users dialog read it")),
             qPrintable(critical.first().at(1).toString()));
    QTest::qWait(300);
    QVERIFY2(!QFile::exists(m_log), "pass init must not have run");
  }

  // Something queued ahead: refused, as pass would run after it.
  {
    QVERIFY(writeList("AAAA\n"));
    QScopedPointer<RealPass> pass(makePass());
    QSignalSpy critical(pass.data(), &Pass::critical);
    pass->Init(m_store + QStringLiteral("folder/"), {alice});
    QVERIFY(!pass->initIfUnchanged(m_store, {alice}, m_store, m_store, read));
    QCOMPARE(critical.count(), 1);
    QVERIFY2(critical.first().at(1).toString().contains(
                 QStringLiteral("Another operation is still running")),
             qPrintable(critical.first().at(1).toString()));
    QCOMPARE(waitForCall().args.value(1), QStringLiteral("--path=folder"));
    QTest::qWait(200);
  }
}

void tst_realpass::initWritesEnabledKeysRelativeToTheStore() {
  QScopedPointer<RealPass> pass(makePass());
  UserInfo alice;
  alice.key_id = QStringLiteral("AAAA");
  alice.enabled = true;
  UserInfo bob;
  bob.key_id = QStringLiteral("BBBB");
  UserInfo carol;
  carol.key_id = QStringLiteral("CCCC");
  carol.enabled = true;
  pass->Init(m_store + QStringLiteral("folder/"), {alice, bob, carol});
  QCOMPARE(waitForCall().args,
           (QStringList{QStringLiteral("init"), QStringLiteral("--path=folder"),
                        QStringLiteral("AAAA"), QStringLiteral("CCCC")}));
  QFile::remove(m_log);
  pass->Init(m_store, {alice});
  QCOMPARE(waitForCall().args,
           (QStringList{QStringLiteral("init"), QStringLiteral("--path="),
                        QStringLiteral("AAAA")}));
  // A store root reached through a link, the folder spelled through the
  // link's target: --path is still the folder's place in the store (a
  // lexical relative path made it ../../target/folder, which pass refuses).
  QTemporaryDir links;
  QVERIFY(links.isValid());
  const QString linkedStore = QDir(links.path()).filePath("store");
  QVERIFY(QFile::link(QDir::cleanPath(m_store), linkedStore));
  {
    AppSettings linked = m_settings;
    linked.passStore = linkedStore + QLatin1Char('/');
    RealPass viaLink;
    viaLink.init(linked);
    viaLink.updateEnv();
    // Any other operation handed that spelling breaks the path rule and
    // says so; Init() places it itself, so it does not.
    const QRegularExpression offRule(QStringLiteral("link target"));
    QTest::ignoreMessage(QtWarningMsg, offRule);
    QFile::remove(m_log);
    viaLink.Show(QFileInfo(m_store).canonicalFilePath() +
                 QStringLiteral("/folder/entry"));
    QCOMPARE(waitForCall().args.value(0), QStringLiteral("show"));
    QTest::failOnWarning(offRule);
    QFile::remove(m_log);
    viaLink.Init(QFileInfo(m_store).canonicalFilePath() +
                     QStringLiteral("/folder"),
                 {alice});
    QCOMPARE(waitForCall().args, (QStringList{QStringLiteral("init"),
                                              QStringLiteral("--path=folder"),
                                              QStringLiteral("AAAA")}));
  }
  // A folder outside the store is refused, as pass refuses `..`: pass
  // would take --path=/abs as a folder under the store. A directory whose
  // name merely starts with the store's is not inside it (the old prefix
  // test turned /store-other into --path=-other); neither is one reached
  // through `..`.
  QSignalSpy critical(pass.data(), &Pass::critical);
  QSignalSpy errorExit(pass.data(), &Pass::processErrorExit);
  const QString sibling = QDir::cleanPath(m_store) + QStringLiteral("-other");
  QVERIFY(QDir().mkpath(sibling));
  for (const QString &outside :
       {sibling, QStringLiteral("../") + QFileInfo(sibling).fileName()}) {
    QFile::remove(m_log);
    pass->Init(outside, {alice});
    QTest::qWait(300);
    QVERIFY2(!QFile::exists(m_log), qPrintable(outside + " reached pass"));
  }
  QCOMPARE(critical.count(), 2);
  QCOMPARE(errorExit.count(), 2);
  QVERIFY2(critical.at(0).at(1).toString().contains(
               QStringLiteral("not inside the password store")),
           qPrintable(critical.at(0).at(1).toString()));
}

/**
 * @brief The debug log shows argv, minus anything shaped like a secret.
 */
void tst_realpass::loggedArgvRedactsSecretShapedValues() {
  QCOMPARE(Pass::loggableArgs({QStringLiteral("--batch"), QStringLiteral("-r"),
                               QStringLiteral("ABCD")}),
           (QStringList{QStringLiteral("--batch"), QStringLiteral("-r"),
                        QStringLiteral("ABCD")}));
  QCOMPARE(
      Pass::loggableArgs({QStringLiteral("--passphrase"),
                          QStringLiteral("hunter2"), QStringLiteral("-d")}),
      (QStringList{QStringLiteral("--passphrase"), QStringLiteral("<redacted>"),
                   QStringLiteral("-d")}));
  QCOMPARE(Pass::loggableArgs({QStringLiteral("--passphrase=hunter2")}),
           QStringList{QStringLiteral("--passphrase=<redacted>")});
  QCOMPARE(Pass::loggableArgs({QStringLiteral("otpauth://totp/x?secret=S")}),
           QStringList{QStringLiteral("<redacted>")});
}

/**
 * @brief Only process kinds whose output cannot hold a secret reach the
 *        generic finishedAnyWithPid listeners; the decrypt, grep and insert
 *        kinds never do, and a kind nobody has classified stays silent.
 */
void tst_realpass::genericOutputSignalIsAnAllowList() {
  QScopedPointer<RealPass> pass(makePass());
  QSignalSpy any(pass.data(), &Pass::finishedAnyWithPid);
  const auto deliver = [&](Enums::PROCESS pid) -> qsizetype {
    any.clear();
    if (!QMetaObject::invokeMethod(
            pass.data(), "finished", Qt::DirectConnection, Q_ARG(int, pid),
            Q_ARG(int, 0), Q_ARG(QString, QStringLiteral("secret")),
            Q_ARG(QString, QString()))) {
      return -1;
    }
    return any.count();
  };
  QCOMPARE(deliver(Enums::PASS_SHOW), 0);
  QCOMPARE(deliver(Enums::PASS_GREP), 0);
  QCOMPARE(deliver(Enums::PASS_INSERT), 0);
  QCOMPARE(deliver(Enums::INVALID), 0);
  QCOMPARE(deliver(Enums::PROCESS_COUNT), 0);
  QCOMPARE(deliver(Enums::GIT_PUSH), 1);
  QCOMPARE(deliver(Enums::PASS_REMOVE), 1);
  QCOMPARE(deliver(Enums::GPG_GENKEYS), 1);
}

/**
 * @brief Scan ANT-2026-4PDU903C, the pass backend: `pass git push` ends
 *        with exit 0 when git rejected the push, so it was reported as
 *        done and the refresh that waits for a push emptied git's error
 *        text. A rejected ref in git's output now makes it a failure.
 */
void tst_realpass::aRejectedPushIsAFailure() {
  // What git 2.x prints, as `pass git push` handed it on with exit 0.
  const QString rejected = QStringLiteral(
      "To example.org:store.git\n"
      " ! [rejected]        main -> main (fetch first)\n"
      "error: failed to push some refs to 'example.org:store.git'\n"
      "hint: Updates were rejected because the remote contains work that "
      "you do not\n");
  const QString pushed = QStringLiteral("To example.org:store.git\n"
                                        "   1a2b3c4..5d6e7f8  main -> main\n");
  QVERIFY(RealPass::pushRejected(rejected));
  QVERIFY(RealPass::pushRejected(QStringLiteral(
      " ! [remote rejected] main -> main (pre-receive hook declined)\n")));
  QVERIFY(!RealPass::pushRejected(pushed));
  QVERIFY(!RealPass::pushRejected(QStringLiteral("Everything up-to-date\n")));
  // Not a ref line: a message from the remote, or a "!" inside one.
  QVERIFY(!RealPass::pushRejected(
      QStringLiteral("remote: ! check the review rules\n")));
  QVERIFY(!RealPass::pushRejected(QStringLiteral("remote: Done!\n")));
  // A local hook's own lines on a push that went through.
  QVERIFY(!RealPass::pushRejected(QStringLiteral(" ! policy checks passed\n") +
                                  pushed));
  QVERIFY(!RealPass::pushRejected(
      QStringLiteral(" ! [OK] policy checks passed\n") + pushed));
  // A deletion the remote refused has no "source ->".
  QVERIFY(RealPass::pushRejected(
      QStringLiteral(" ! [remote rejected] gone (deletion prohibited)\n")));
  // What git prints for a forced push whose lease no longer holds.
  QVERIFY(RealPass::pushRejected(
      QStringLiteral(" ! [rejected]        main -> main (stale info)\n")));
  QVERIFY(!RealPass::pushRejected(QString()));

  QScopedPointer<RealPass> pass(makePass());
  QSignalSpy done(pass.data(), &Pass::finishedGitPush);
  QSignalSpy failed(pass.data(), &Pass::processErrorExit);
  const auto deliver = [&](const QString &err) {
    return QMetaObject::invokeMethod(
        pass.data(), "finished", Qt::DirectConnection,
        Q_ARG(int, Enums::GIT_PUSH), Q_ARG(int, 0), Q_ARG(QString, QString()),
        Q_ARG(QString, err));
  };
  QVERIFY(deliver(rejected));
  QCOMPARE(done.count(), 0);
  QCOMPARE(failed.count(), 1);
  QCOMPARE(failed.first().at(1).toString(), rejected);

  QVERIFY(deliver(pushed));
  QCOMPARE(done.count(), 1);
  QCOMPARE(failed.count(), 1);
}

/**
 * @brief Scan ANT-2026-4PDU903C, the rest for the pass backend: a push that
 *        failed before any ref line (the remote unreachable, a login
 *        refused) has no "[rejected]" to see, and pass exits 0. When HEAD
 *        is still ahead of where the branch pushes to, it is a failure.
 */
void tst_realpass::aPushThatLeftCommitsIsAFailure() {
  QTemporaryDir root;
  QVERIFY(root.isValid());
  AppSettings settings;
  QString log;
  QVERIFY(makeGitStore(root.path(), &settings, &log));
  const QString store = QDir::cleanPath(settings.passStore);
  const QString remote = root.filePath(QStringLiteral("remote.git"));
  QVERIFY(runGit(root.path(), {QStringLiteral("init"), QStringLiteral("-q"),
                               QStringLiteral("--bare"), remote}));
  {
    QFile entry(store + QStringLiteral("/a.gpg"));
    QVERIFY(entry.open(QIODevice::WriteOnly));
    QVERIFY(entry.write("cipher") > 0);
  }
  QVERIFY(commitAll(store));
  QVERIFY(runGit(store, {QStringLiteral("remote"), QStringLiteral("add"),
                         QStringLiteral("origin"), remote}));
  QVERIFY(runGit(store, {QStringLiteral("push"), QStringLiteral("-q"),
                         QStringLiteral("-u"), QStringLiteral("origin"),
                         QStringLiteral("HEAD")}));
  // A save after that, which the push did not bring over.
  {
    QFile entry(store + QStringLiteral("/b.gpg"));
    QVERIFY(entry.open(QIODevice::WriteOnly));
    QVERIFY(entry.write("cipher") > 0);
  }
  QVERIFY(commitAll(store));

  RealPass pass;
  pass.init(settings);
  pass.updateEnv();
  QSignalSpy done(&pass, &Pass::finishedGitPush);
  QSignalSpy failed(&pass, &Pass::processErrorExit);
  const auto deliver = [&](const QString &err) {
    return QMetaObject::invokeMethod(
        &pass, "finished", Qt::DirectConnection, Q_ARG(int, Enums::GIT_PUSH),
        Q_ARG(int, 0), Q_ARG(QString, QString()), Q_ARG(QString, err));
  };
  // git's words in the user's language, as pass handed them on with exit 0.
  const QString unreachable = QStringLiteral(
      "schwerwiegend: Konnte nicht vom Remote-Repository lesen.\n");
  QVERIFY(deliver(unreachable));
  QCOMPARE(done.count(), 0);
  QCOMPARE(failed.count(), 1);
  QCOMPARE(failed.first().at(1).toString(), unreachable);

  // Once the commit is there, the same exit 0 is a push that went through.
  QVERIFY(runGit(store, {QStringLiteral("push"), QStringLiteral("-q")}));
  QVERIFY(deliver(QString()));
  QCOMPARE(done.count(), 1);
  QCOMPARE(failed.count(), 1);

  // Without a place to push to, nothing to compare with: as before.
  QVERIFY(runGit(store, {QStringLiteral("branch"), QStringLiteral("-q"),
                         QStringLiteral("--unset-upstream")}));
  QVERIFY(deliver(QString()));
  QCOMPARE(done.count(), 2);
  QCOMPARE(failed.count(), 1);
}

/**
 * @brief Scan ANT-2026-4PDU903C, the pull for the pass backend: `pass git
 *        pull` exits 0 whatever git did, so a pull that stopped on a
 *        conflict, or would not merge at all, was taken for done. Files
 *        left unmerged, or upstream commits HEAD does not have, make it a
 *        failure, in the queued pull and in the one before an edit.
 */
void tst_realpass::aPullThatLeftChangesOutIsAFailure() {
#ifdef Q_OS_WIN
  QSKIP("the stand-in pass is a shell script");
#else
  QTemporaryDir root;
  QVERIFY(root.isValid());
  AppSettings settings;
  QString log;
  QVERIFY(makeGitStore(root.path(), &settings, &log));
  // As pass: git for `pass git`, and exit 0 whatever it did.
  {
    QFile f(settings.passExecutable);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\ncd \"$PASSWORD_STORE_DIR\" || exit 1\n"
            "if [ \"$1\" = git ]; then shift; git \"$@\"; fi\nexit 0\n");
  }
  const QString store = QDir::cleanPath(settings.passStore);
  const QString remote = root.filePath(QStringLiteral("remote.git"));
  const QString other = root.filePath(QStringLiteral("other"));
  const auto write = [](const QString &path, const QByteArray &bytes) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
  };
  QVERIFY(runGit(root.path(), {QStringLiteral("init"), QStringLiteral("-q"),
                               QStringLiteral("--bare"), remote}));
  QVERIFY(
      runGit(store, {QStringLiteral("config"), QStringLiteral("pull.rebase"),
                     QStringLiteral("false")}));
  QVERIFY(write(store + QStringLiteral("/a.gpg"), "one"));
  QVERIFY(commitAll(store));
  QVERIFY(runGit(store, {QStringLiteral("remote"), QStringLiteral("add"),
                         QStringLiteral("origin"), remote}));
  QVERIFY(runGit(store, {QStringLiteral("push"), QStringLiteral("-q"),
                         QStringLiteral("-u"), QStringLiteral("origin"),
                         QStringLiteral("HEAD")}));
  // Another device changes the same entry and pushes; this one too.
  QVERIFY(runGit(root.path(), {QStringLiteral("clone"), QStringLiteral("-q"),
                               remote, other}));
  QVERIFY(initRepository(other));
  QVERIFY(write(other + QStringLiteral("/a.gpg"), "theirs"));
  QVERIFY(commitAll(other));
  QVERIFY(runGit(other, {QStringLiteral("push"), QStringLiteral("-q")}));
  QVERIFY(write(store + QStringLiteral("/a.gpg"), "ours"));
  QVERIFY(commitAll(store));
  QVERIFY(runGit(store, {QStringLiteral("fetch"), QStringLiteral("-q")}));

  RealPass pass;
  pass.init(settings);
  pass.updateEnv();
  QSignalSpy done(&pass, &Pass::finishedGitPull);
  QSignalSpy failed(&pass, &Pass::processErrorExit);
  QSignalSpy status(&pass, &Pass::statusMsg);
  const auto deliver = [&](const QString &out) {
    return QMetaObject::invokeMethod(
        &pass, "finished", Qt::DirectConnection, Q_ARG(int, Enums::GIT_PULL),
        Q_ARG(int, 0), Q_ARG(QString, out), Q_ARG(QString, QString()));
  };

  // Upstream commits HEAD does not have (the pull did not merge them).
  const QString notMerged =
      QStringLiteral("Konflikt (Inhalt): Merge-Konflikt in a.gpg\n");
  QVERIFY(deliver(notMerged));
  QCOMPARE(done.count(), 0);
  QCOMPARE(failed.count(), 1);
  // git told it on stdout only: that is the error shown.
  QCOMPARE(failed.first().at(1).toString(), notMerged);
  // A pull that fetched first: progress on stderr, the conflict on stdout.
  // Both are shown.
  QVERIFY(QMetaObject::invokeMethod(
      &pass, "finished", Qt::DirectConnection, Q_ARG(int, Enums::GIT_PULL),
      Q_ARG(int, 0), Q_ARG(QString, notMerged),
      Q_ARG(QString, QStringLiteral("Von example.org:store\n   1a2b..3c4d  "
                                    "main -> origin/main\n"))));
  QCOMPARE(failed.count(), 2);
  QVERIFY2(failed.last().at(1).toString().contains(notMerged) &&
               failed.last().at(1).toString().contains(
                   QStringLiteral("origin/main")),
           qPrintable(failed.last().at(1).toString()));

  // The pull before an edit: it stops on the conflict and says so.
  pass.GitPull_b(30000);
  QVERIFY2(status.count() == 1 && status.first().at(0).toString().contains(
                                      QStringLiteral("a.gpg")),
           status.isEmpty() ? "no status message"
                            : qPrintable(status.first().at(0).toString()));
  // Files left unmerged.
  QVERIFY(deliver(QString()));
  QCOMPARE(failed.count(), 3);

  // Once the remote's commit is in, the same exit 0 is a pull that went
  // through.
  QVERIFY(runGit(store, {QStringLiteral("merge"), QStringLiteral("--abort")}));
  QVERIFY(runGit(store, {QStringLiteral("reset"), QStringLiteral("-q"),
                         QStringLiteral("--hard"), QStringLiteral("@{u}")}));
  QVERIFY(deliver(QString()));
  QCOMPARE(done.count(), 1);
  QCOMPARE(failed.count(), 3);

  // Without an upstream, nothing to compare with: as before.
  QVERIFY(runGit(store, {QStringLiteral("branch"), QStringLiteral("-q"),
                         QStringLiteral("--unset-upstream")}));
  QVERIFY(deliver(QString()));
  QCOMPARE(done.count(), 2);
  QCOMPARE(failed.count(), 3);

  // The pull before an edit, done in time, with a lookup after it that
  // runs out of what is left: no clean result, the timeout is said.
  {
    QFile f(settings.passExecutable);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\ncase \"$*\" in\n"
            "  'git ls-files --unmerged') exec sleep 5 ;;\n"
            "esac\nexit 0\n");
  }
  status.clear();
  QElapsedTimer timer;
  timer.start();
  pass.GitPull_b(1500);
  QVERIFY2(timer.elapsed() < 4500, "the lookup is held to the time limit");
  QCOMPARE(status.count(), 1);
  QVERIFY2(!status.first().at(0).toString().contains(
               QStringLiteral("Git pull failed")),
           qPrintable(status.first().at(0).toString()));
#endif
}

void tst_realpass::moveAndCopyUseStoreRelativeNamesWithoutGpg() {
  QScopedPointer<RealPass> pass(makePass());
  QFile src(m_store + QStringLiteral("folder/a.gpg"));
  QVERIFY(src.open(QIODevice::WriteOnly));
  src.close();
  pass->Move(m_store + QStringLiteral("folder/a.gpg"),
             m_store + QStringLiteral("b.gpg"), true);
  QCOMPARE(waitForCall().args,
           (QStringList{QStringLiteral("mv"), QStringLiteral("-f"),
                        QStringLiteral("--"), QStringLiteral("folder/a"),
                        QStringLiteral("b")}));
  QFile::remove(m_log);
  pass->Copy(m_store + QStringLiteral("folder"),
             m_store + QStringLiteral("copy"), false);
  QCOMPARE(waitForCall().args,
           (QStringList{QStringLiteral("cp"), QStringLiteral("--"),
                        QStringLiteral("folder/"), QStringLiteral("copy")}));
}

void tst_realpass::reencryptFailedJudgesTheStatusLines_data() {
  QTest::addColumn<QString>("out");
  QTest::addColumn<QString>("err");
  QTest::addColumn<bool>("failed");
  const QString two =
      QStringLiteral("a: reencrypting to AAAA\nb: reencrypting to AAAA\n");
  QTest::newRow("all encrypted")
      << two
      << QStringLiteral("[GNUPG:] END_ENCRYPTION\n[GNUPG:] END_ENCRYPTION\n")
      << false;
  QTest::newRow("unusable recipient")
      << two
      << QStringLiteral(
             "gpg: CCCC: Ungeeigneter öffentlicher Schlüssel\n"
             "[GNUPG:] INV_RECP 0 CCCC\n"
             "[GNUPG:] FAILURE encrypt 53\n[GNUPG:] END_ENCRYPTION\n")
      << true;
  QTest::newRow("decrypt failed, pinentry cancelled")
      << two
      << QStringLiteral("[GNUPG:] DECRYPTION_FAILED\n"
                        "[GNUPG:] FAILURE decrypt 33554531\n")
      << true;
  QTest::newRow("one of two encrypted")
      << two << QStringLiteral("[GNUPG:] END_ENCRYPTION\r\n") << true;
  QTest::newRow("expired key, still encrypted")
      << QStringLiteral("a: reencrypting to AAAA\n")
      << QStringLiteral("[GNUPG:] KEYEXPIRED 1700000000\n"
                        "[GNUPG:] NO_SECKEY 1234\n[GNUPG:] END_ENCRYPTION\n")
      << false;
  // A pass that does not hand PASSWORD_STORE_GPG_OPTS on: nothing to go by.
  QTest::newRow("no status lines")
      << two << QStringLiteral("gpg: oops\n") << false;
  QTest::newRow("nothing re-encrypted") << QString() << QString() << false;
  QTest::newRow("an entry named like the line")
      << QStringLiteral("a: reencrypting to b: reencrypting to AAAA\n")
      << QStringLiteral("[GNUPG:] END_ENCRYPTION\n") << false;
}

/**
 * @brief After pass init reported entries it could not re-encrypt, the
 *        recipients change is committed locally: automatic pushes of the
 *        store are held, so a later edit's push does not publish it, until a
 *        clean init covers that folder. A clean init of another folder
 *        (a neighbour with the same prefix included) and a clean copy do
 *        not release it; holds of two folders are kept apart; the hold is
 *        shared by both backends.
 */
void tst_realpass::failedReencryptionHoldsAutomaticPushes() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the fake pass");
#else
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString store = dir.path() + QStringLiteral("/store");
  for (const QString &folder :
       {QStringLiteral("a"), QStringLiteral("ab"), QStringLiteral("c")}) {
    QVERIFY(QDir().mkpath(QDir(store).filePath(folder)));
  }
  // Fails to re-encrypt in any folder named in FAIL (a file next to the
  // script, read at each run), exits 1 for one named with a "!" before it
  // (after re-encrypting) or a "?" (before), and reports a clean run
  // elsewhere. A copy is looked up by its destination, the last argument.
  const QString failList = dir.filePath(QStringLiteral("FAIL"));
  const QString script = dir.filePath(QStringLiteral("pass"));
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("#!/bin/sh\nfor a in \"$@\"; do case \"$a\" in --path=*) "
            "p=\"${a#--path=}\";; esac; last=\"$a\"; done\n"
            "if grep -qx \"?${p:-$last}\" \"");
    f.write(QFile::encodeName(failList));
    f.write("\" 2>/dev/null; then exit 1; fi\n"
            "echo \"x: reencrypting to AAAA\"\n"
            "if grep -qx \"=${p:-$last}\" \"");
    f.write(QFile::encodeName(failList));
    f.write("\" 2>/dev/null; then dd if=/dev/zero bs=1048576 count=70 "
            "2>/dev/null | tr '\\000' x; exit 0; fi\n"
            "if grep -qx \"!${p:-$last}\" \"");
    f.write(QFile::encodeName(failList));
    f.write("\" 2>/dev/null; then exit 1; fi\n"
            "if grep -qx \"${p:-$last}\" \"");
    f.write(QFile::encodeName(failList));
    f.write("\" 2>/dev/null; then\n"
            "  echo '[GNUPG:] INV_RECP 0 CCCC' >&2\n"
            "  echo '[GNUPG:] FAILURE encrypt 53' >&2\n"
            "else echo '[GNUPG:] END_ENCRYPTION' >&2; fi\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const auto failFolders = [&failList](const QStringList &folders) {
    QFile f(failList);
    return f.open(QIODevice::WriteOnly) &&
           f.write((folders.join('\n') + '\n').toUtf8()) > 0;
  };
  AppSettings s = m_settings;
  s.passExecutable = script;
  s.passStore = store + QStringLiteral("/");
  s.useGit = false;
  RealPass pass;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy done(&pass, &Pass::finishedInit);
  QSignalSpy copied(&pass, &Pass::finishedCopy);
  QSignalSpy errorExit(&pass, &Pass::processErrorExit);
  UserInfo alice;
  alice.key_id = QStringLiteral("AAAA");
  alice.enabled = true;
  // One init; true when it ran to an end, clean or reported failed.
  const auto init = [&](const QString &folder) {
    const qsizetype ends = done.count() + errorExit.count();
    pass.Init(folder, {alice});
    return QTest::qWaitFor(
        [&] { return done.count() + errorExit.count() > ends; }, 10000);
  };
  const auto release = qScopeGuard([&] {
    QVERIFY(failFolders({QStringLiteral("none")}));
    init(store);
  });

  QVERIFY(failFolders({QStringLiteral("a"), QStringLiteral("ab")}));
  QVERIFY(!pass.autoPushHeld());
  QVERIFY(init(QStringLiteral("a")));
  QVERIFY2(pass.autoPushHeld(), "a failed init holds the store");
  QVERIFY(init(QStringLiteral("ab")));
  QVERIFY(failFolders({QStringLiteral("none")}));
  QVERIFY(init(QStringLiteral("c")));
  QVERIFY2(pass.autoPushHeld(), "a clean init elsewhere releases nothing");
  QVERIFY(init(QStringLiteral("ab")));
  QVERIFY2(pass.autoPushHeld(), "folder a's failure is still outstanding");
  // Into folder a, the one still held, as a/c: a copy is not taken as
  // covering it.
  const qsizetype copies = copied.count();
  pass.Copy(QDir(store).filePath(QStringLiteral("c")),
            QDir(store).filePath(QStringLiteral("a/c")), false);
  QVERIFY(QTest::qWaitFor([&] { return copied.count() > copies; }, 10000));
  QVERIFY2(pass.autoPushHeld(), "a copy re-encrypts only its own entries");
  // Shared with the other backend: switching keeps the hold.
  {
    ImitatePass other;
    other.init(s);
    QVERIFY(other.autoPushHeld());
  }
  // Another store is not held.
  {
    AppSettings elsewhere = s;
    elsewhere.passStore = dir.filePath(QStringLiteral("other"));
    RealPass third;
    third.init(elsewhere);
    QVERIFY(!third.autoPushHeld());
  }
  // A clean init of a covers a, not its neighbour ab.
  QVERIFY(failFolders({QStringLiteral("ab")}));
  QVERIFY(init(QStringLiteral("ab")));
  QVERIFY(failFolders({QStringLiteral("none")}));
  QVERIFY(init(QStringLiteral("a")));
  QVERIFY2(pass.autoPushHeld(), "folder ab is not under folder a");
  QVERIFY(init(QStringLiteral("ab")));
  QVERIFY2(!pass.autoPushHeld(), "every failed folder covered again");
  // A copy that failed before re-encrypting anything (the destination
  // exists, a mistyped name) changed no recipients: not held. One that
  // failed while re-encrypting is.
  const auto copy = [&]() {
    const qsizetype ends = copied.count() + errorExit.count();
    pass.Copy(QDir(store).filePath(QStringLiteral("c")),
              QDir(store).filePath(QStringLiteral("a/c")), false);
    return QTest::qWaitFor(
        [&] { return copied.count() + errorExit.count() > ends; }, 10000);
  };
  QVERIFY(failFolders({QStringLiteral("?a/c")}));
  QVERIFY(copy());
  QVERIFY2(!pass.autoPushHeld(), "nothing was re-encrypted");
  QVERIFY(failFolders({QStringLiteral("!a/c")}));
  QVERIFY(copy());
  QVERIFY2(pass.autoPushHeld(), "it stopped while re-encrypting");
  QVERIFY(failFolders({QStringLiteral("none")}));
  // The same copy again, clean this time: the very path that is held, and
  // still no release.
  QVERIFY(copy());
  QVERIFY2(pass.autoPushHeld(), "a clean copy to the held path releases "
                                "nothing");
  QVERIFY(init(QStringLiteral("a")));
  QVERIFY(!pass.autoPushHeld());
  // A copy that printed more than the Executor takes in is stopped and its
  // output dropped, "reencrypting to" lines and all: what it re-encrypted
  // is not known, so it is held (scan ANT-2026-VQGRD45V).
  QVERIFY(failFolders({QStringLiteral("=a/c")}));
  {
    // A running event loop: qWaitFor's pauses would let QProcess read the
    // 70 MiB one pipe buffer at a time.
    const qsizetype ends = copied.count() + errorExit.count();
    QEventLoop loop;
    connect(&pass, &Pass::finishedCopy, &loop, &QEventLoop::quit);
    connect(&pass, &Pass::processErrorExit, &loop, &QEventLoop::quit);
    QTimer::singleShot(30000, &loop, &QEventLoop::quit);
    pass.Copy(QDir(store).filePath(QStringLiteral("c")),
              QDir(store).filePath(QStringLiteral("a/c")), false);
    loop.exec();
    QCOMPARE(copied.count() + errorExit.count(), ends + 1);
  }
  QVERIFY2(pass.autoPushHeld(), "its output was dropped");
  QVERIFY(failFolders({QStringLiteral("none")}));
  QVERIFY(init(QStringLiteral("a")));
  QVERIFY(!pass.autoPushHeld());
  // An init that exits non-zero may have stopped after its commit.
  QVERIFY(failFolders({QStringLiteral("!c")}));
  QVERIFY(init(QStringLiteral("c")));
  QVERIFY2(pass.autoPushHeld(), "a failed init holds its folder");
  QVERIFY(failFolders({QStringLiteral("none")}));
  QVERIFY(init(QStringLiteral("c")));
  QVERIFY(!pass.autoPushHeld());
  // Also before any re-encryption: the new list may already be written.
  QVERIFY(failFolders({QStringLiteral("?c")}));
  QVERIFY(init(QStringLiteral("c")));
  QVERIFY2(pass.autoPushHeld(), "an init that failed early holds too");
  QVERIFY(failFolders({QStringLiteral("none")}));
  QVERIFY(init(QStringLiteral("c")));
  QVERIFY(!pass.autoPushHeld());
  // A failure, then a clean init of the whole store.
  QVERIFY(failFolders({QStringLiteral("c")}));
  QVERIFY(init(QStringLiteral("c")));
  QVERIFY(pass.autoPushHeld());
  QVERIFY(failFolders({QStringLiteral("none")}));
  QVERIFY(init(store));
  QVERIFY2(!pass.autoPushHeld(), "the whole store covers every folder");

  // A queued init the executor drops takes its folder along: the next
  // completion is not paired with it. Here init a is dropped once init c
  // has finished; the failing init ab must hold ab, and its clean rerun
  // release it again.
  {
    ExposedRealPass dropping;
    dropping.init(s);
    dropping.updateEnv();
    QSignalSpy initDone(&dropping, &Pass::finishedInit);
    QSignalSpy initError(&dropping, &Pass::processErrorExit);
    bool dropOnce = true;
    QObject::connect(&dropping.executor(), &Executor::finished, &dropping, [&] {
      if (dropOnce) {
        dropOnce = false;
        QVERIFY(dropping.executor().cancelNext() >= 0);
      }
    });
    const auto ended = [&](qsizetype ends) {
      return QTest::qWaitFor(
          [&] { return initDone.count() + initError.count() > ends; }, 10000);
    };
    QVERIFY(failFolders({QStringLiteral("ab")}));
    dropping.Init(QStringLiteral("c"), {alice});
    dropping.Init(QStringLiteral("a"), {alice});
    QVERIFY(ended(0));
    QVERIFY(!dropOnce);
    dropping.Init(QStringLiteral("ab"), {alice});
    QVERIFY(ended(1));
    QVERIFY2(dropping.autoPushHeld(), "the failing init ab holds");
    QVERIFY(failFolders({QStringLiteral("none")}));
    dropping.Init(QStringLiteral("ab"), {alice});
    QVERIFY(ended(2));
    QVERIFY2(!dropping.autoPushHeld(),
             "the hold was on ab, not on the dropped init's a");
  }

  // A push asked for while an init is queued or running waits for its
  // outcome: queued behind it, it went out before the hold was set. After
  // a failure an automatic one is dropped and the status line says why;
  // one asked for by hand goes. After a clean run either goes.
  {
    QSignalSpy pushed(&pass, &Pass::finishedGitPush);
    QSignalSpy status(&pass, &Pass::statusMsg);
    const auto ended = [&](qsizetype ends) {
      return QTest::qWaitFor(
          [&] { return done.count() + errorExit.count() > ends; }, 10000);
    };
    QVERIFY(failFolders({QStringLiteral("a")}));
    qsizetype ends = done.count() + errorExit.count();
    pass.Init(QStringLiteral("a"), {alice});
    pass.GitPushAutomatic();
    QVERIFY(ended(ends));
    QTest::qWait(300);
    QVERIFY2(pushed.isEmpty(), "held: the waiting automatic push is dropped");
    QVERIFY(pass.autoPushHeld());
    bool said = false;
    for (const QList<QVariant> &args : std::as_const(status)) {
      said = said || args.at(0).toString().startsWith(
                         QStringLiteral("Not pushing: an earlier"));
    }
    QVERIFY2(said, "the status line says why");
    // By hand, waiting behind a failing init: it goes all the same.
    ends = done.count() + errorExit.count();
    pass.Init(QStringLiteral("a"), {alice});
    pass.GitPush();
    QVERIFY(pushed.isEmpty());
    QVERIFY(ended(ends));
    QVERIFY2(pushed.count() == 1 || pushed.wait(10000),
             "a push by hand goes despite the hold");
    // Behind two inits, it waits for the second: here the one that fails.
    QVERIFY(failFolders({QStringLiteral("c")}));
    ends = done.count() + errorExit.count();
    pass.Init(QStringLiteral("a"), {alice});
    pass.Init(QStringLiteral("c"), {alice});
    pass.GitPushAutomatic();
    QVERIFY(QTest::qWaitFor(
        [&] { return done.count() + errorExit.count() > ends + 1; }, 10000));
    QTest::qWait(300);
    QCOMPARE(pushed.count(), 1);
    QVERIFY(pass.autoPushHeld());
    // Clean: the waiting automatic push goes.
    QVERIFY(failFolders({QStringLiteral("none")}));
    ends = done.count() + errorExit.count();
    pass.Init(QStringLiteral("c"), {alice});
    pass.GitPushAutomatic();
    QCOMPARE(pushed.count(), 1);
    QVERIFY(ended(ends));
    QVERIFY2(pushed.count() == 2 || pushed.wait(10000),
             "after a clean run the waiting push goes");
    QVERIFY(!pass.autoPushHeld());
  }
#endif
}

/**
 * @brief pass exits 0 when it could not re-encrypt an entry; gpg's status
 *        lines say so in every locale.
 */
void tst_realpass::reencryptFailedJudgesTheStatusLines() {
  QFETCH(QString, out);
  QFETCH(QString, err);
  QFETCH(bool, failed);
  QCOMPARE(RealPass::reencryptFailed(out, err), failed);
}

/**
 * @brief A re-encryption of thousands of entries writes more status lines
 *        than the Executor keeps of stderr; it is judged by the count of
 *        all of them, not by the capped text, so a clean run of a large
 *        store is not reported as failed (ANT-2026-VQGRD45V review).
 */
void tst_realpass::largeReencryptionIsJudgedByEveryStatusLine() {
  const QString script =
      QDir(m_dir.path()).filePath(QStringLiteral("pass-large-reencrypt"));
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\n"
            "awk 'BEGIN { for (i = 0; i < 4000; i++) {\n"
            "  print \"folder/e\" i \": reencrypting to AAAA\"\n"
            "  print \"[GNUPG:] KEY_CONSIDERED "
            "0123456789ABCDEF0123456789ABCDEF01234567 0\" > \"/dev/stderr\"\n"
            "  print \"[GNUPG:] END_ENCRYPTION\" > \"/dev/stderr\" } }'\n"
            "exit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  AppSettings s = m_settings;
  s.passExecutable = script;
  RealPass pass;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy inited(&pass, &Pass::finishedInit);
  QSignalSpy critical(&pass, &Pass::critical);
  QSignalSpy errors(&pass, &Pass::processErrorExit);
  UserInfo alice;
  alice.key_id = QStringLiteral("AAAA");
  alice.enabled = true;
  pass.Init(m_store + QStringLiteral("folder/"), {alice});
  QTRY_COMPARE_WITH_TIMEOUT(inited.size() + errors.size(), 1, 10000);
  QVERIFY2(critical.isEmpty(),
           qPrintable(critical.isEmpty() ? QString()
                                         : critical.first().at(1).toString()));
  QCOMPARE(inited.size(), 1);
}

/**
 * @brief A `pass init` (Users ▸ OK), `mv` or `cp` that exits 0 having left
 *        an entry encrypted to the previous recipients is a failure: a
 *        critical message and processErrorExit, not finishedInit/Move, which
 *        pushed the store as it was. Only those commands get `--status-fd 2`.
 */
void tst_realpass::reencryptFailureIsReportedNotFinished() {
  const QString mode = QDir(m_dir.path()).filePath(QStringLiteral("mode"));
  const QString opts = QDir(m_dir.path()).filePath(QStringLiteral("opts"));
  const QString script =
      QDir(m_dir.path()).filePath(QStringLiteral("pass-reencrypt"));
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(
        QStringLiteral(
            "#!/bin/sh\n"
            "printf '%s %s\\n' \"$1\" \"$PASSWORD_STORE_GPG_OPTS\" >> '%1'\n"
            "echo 'folder/a: reencrypting to AAAA'\n"
            "case \"$(cat '%2')\" in\n"
            "fail) echo 'gpg: CCCC: unusable public key' >&2\n"
            "  echo '[GNUPG:] INV_RECP 0 CCCC' >&2\n"
            "  echo '[GNUPG:] FAILURE encrypt 53' >&2 ;;\n"
            "*) echo '[GNUPG:] END_ENCRYPTION' >&2 ;;\n"
            "esac\nexit 0\n")
            .arg(opts, mode)
            .toUtf8());
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const auto setMode = [&mode](const char *value) {
    QFile f(mode);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(value);
  };
  AppSettings s = m_settings;
  s.passExecutable = script;
  RealPass pass;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy inited(&pass, &Pass::finishedInit);
  QSignalSpy moved(&pass, &Pass::finishedMove);
  QSignalSpy critical(&pass, &Pass::critical);
  QSignalSpy errors(&pass, &Pass::processErrorExit);
  QSignalSpy output(&pass, &Pass::finishedAnyWithPid);
  UserInfo alice;
  alice.key_id = QStringLiteral("AAAA");
  alice.enabled = true;

  setMode("fail");
  pass.Init(m_store + QStringLiteral("folder/"), {alice});
  QTRY_COMPARE_WITH_TIMEOUT(errors.size(), 1, 5000);
  QCOMPARE(inited.size(), 0);
  QCOMPARE(critical.size(), 1);
  QVERIFY2(critical.first().at(1).toString().contains(
               QStringLiteral("still encrypted to the previous recipients")),
           qPrintable(critical.first().at(1).toString()));
  QVERIFY(!output.isEmpty());
  QVERIFY2(!output.last().at(1).toString().contains(QStringLiteral("[GNUPG:]")),
           qPrintable(output.last().at(1).toString()));

  QFile a(m_store + QStringLiteral("folder/a.gpg"));
  QVERIFY(a.open(QIODevice::WriteOnly));
  a.close();
  pass.Move(m_store + QStringLiteral("folder/a.gpg"),
            m_store + QStringLiteral("b.gpg"), true);
  QTRY_COMPARE_WITH_TIMEOUT(errors.size(), 2, 5000);
  QCOMPARE(moved.size(), 0);

  setMode("ok");
  pass.Init(m_store + QStringLiteral("folder/"), {alice});
  QTRY_COMPARE_WITH_TIMEOUT(inited.size(), 1, 5000);
  QCOMPARE(critical.size(), 2);
  QVERIFY2(!output.last().at(1).toString().contains(QStringLiteral("[GNUPG:]")),
           "status lines stay out of the output panel");
  QSignalSpy shown(&pass, &Pass::finishedShow);
  pass.Show(m_store + QStringLiteral("folder/a"));
  QTRY_COMPARE_WITH_TIMEOUT(shown.size(), 1, 5000);

  QFile log(opts);
  QVERIFY(log.open(QIODevice::ReadOnly | QIODevice::Text));
  const QStringList calls =
      QString::fromUtf8(log.readAll()).split('\n', Qt::SkipEmptyParts);
  QVERIFY2(calls.size() >= 4, qPrintable(calls.join(" | ")));
  for (const QString &call : calls) {
    const bool reencrypts = call.startsWith(QStringLiteral("init ")) ||
                            call.startsWith(QStringLiteral("mv "));
    QVERIFY2(call.endsWith(QStringLiteral("--status-fd 2")) == reencrypts,
             qPrintable(call));
  }
}

void tst_realpass::moveBetweenExistingFilesNeedsForce() {
  QScopedPointer<RealPass> pass(makePass());
  for (const char *name : {"folder/x.gpg", "folder/y.gpg"}) {
    QFile f(m_store + QString::fromLatin1(name));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.close();
  }
  QSignalSpy criticalSpy(pass.data(), &Pass::critical);
  pass->Move(m_store + QStringLiteral("folder/x.gpg"),
             m_store + QStringLiteral("folder/y.gpg"), false);
  QTest::qWait(300);
  QVERIFY2(!QFile::exists(m_log),
           "moving onto an existing file without force must not call pass");
  // And it says so: a rename to a name an entry has used to do nothing,
  // without a word.
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(), QStringLiteral("Not moved"));
  QVERIFY2(criticalSpy.first().at(1).toString().contains(
               QStringLiteral("already exists, and pass would replace it")),
           qPrintable(criticalSpy.first().at(1).toString()));
  pass->Move(m_store + QStringLiteral("folder/x.gpg"),
             m_store + QStringLiteral("folder/y.gpg"), true);
  QCOMPARE(waitForCall().args,
           (QStringList{QStringLiteral("mv"), QStringLiteral("-f"),
                        QStringLiteral("--"), QStringLiteral("folder/x"),
                        QStringLiteral("folder/y")}));
}

/**
 * @brief Move and copy are judged where pass 1.7.4 puts the source, not at
 *        the destination as QtPass spells it: pass would move an entry or
 *        folder into a folder (or a link to one) of the destination's name,
 *        so such a name is refused, not entered. pass appends .gpg to an
 *        entry's new name, and takes an entry beside a folder of the same
 *        name unless that name ends in a slash. A folder keeps the name it
 *        is given: one renamed to `name.gpg` is handed over as `name.gpg`.
 */
void tst_realpass::moveAndCopyJudgeWherePassWrites() {
#ifdef Q_OS_WIN
  QSKIP("POSIX symbolic and hard links");
#else
  QTemporaryDir outsideDir;
  QVERIFY(outsideDir.isValid());
  const QString outsideFile =
      QDir(outsideDir.path()).filePath(QStringLiteral("precious.gpg"));
  const QString base = m_store + QStringLiteral("resolve/");
  const auto cleanup = qScopeGuard([&] {
    for (const char *link :
         {"out", "y", "drop/sub/e.gpg", "drop/sub/sub/e.gpg"}) {
      QFile::remove(base + QString::fromLatin1(link));
    }
    QDir(base).removeRecursively();
  });
  QVERIFY(QDir(base).mkpath(QStringLiteral("team/sub")));
  QVERIFY(QDir(base).mkpath(QStringLiteral("drop/sub/sub")));
  QVERIFY(QDir(base).mkpath(QStringLiteral("named.gpg")));
  for (const char *name : {"team/sub/e.gpg", "team.gpg", "x.gpg", "y.gpg",
                           "keep.gpg", "drop/x.gpg"}) {
    QFile f(base + QString::fromLatin1(name));
    QVERIFY(f.open(QIODevice::WriteOnly));
  }
  {
    QFile f(outsideFile);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write("precious") > 0);
  }
  // Pushed by a co-writer: links to a folder and a file outside the store.
  QVERIFY(QFile::link(outsideDir.path(), base + QStringLiteral("out")));
  QVERIFY(QFile::link(outsideDir.path(), base + QStringLiteral("y")));
  QVERIFY(QFile::link(outsideFile, base + QStringLiteral("drop/sub/e.gpg")));
  QVERIFY(
      QFile::link(outsideFile, base + QStringLiteral("drop/sub/sub/e.gpg")));

  QScopedPointer<RealPass> pass(makePass());
  QSignalSpy criticalSpy(pass.data(), &Pass::critical);
  const auto shown = [](const QString &path) {
    return QDir::toNativeSeparators(QDir::cleanPath(path));
  };
  const QString linked = QStringLiteral("symbolic link");
  const QString folderThere =
      QStringLiteral("A folder named %1 already exists");
  const QString entryThere =
      QStringLiteral("%1 already exists, and pass would replace it");
  const QString missing = QStringLiteral("The folder %1 does not exist");
  QStringList expected;
  // Rename folder to "out.gpg": a folder keeps the name it is given, and
  // pass takes a folder of such a name for an entry from then on. Not
  // "out" either, the linked folder it would move the folder into.
  pass->Move(base + QStringLiteral("team"), base + QStringLiteral("out.gpg"),
             false);
  expected << QStringLiteral("whose name ends in .gpg");
  pass->Copy(base + QStringLiteral("team/sub"),
             base + QStringLiteral("drop/new.GPG"), false);
  expected << QStringLiteral("whose name ends in .gpg");
  // A folder that is not there: pass would make it (mkdir -p), without
  // the recipients list the folder dropped on had.
  pass->Move(base + QStringLiteral("x.gpg"),
             base + QStringLiteral("gone/x.gpg"), false);
  expected << missing.arg(shown(base + QStringLiteral("gone")));
  pass->Copy(base + QStringLiteral("team/sub"),
             base + QStringLiteral("gone/deeper/sub"), false);
  expected << missing.arg(shown(base + QStringLiteral("gone/deeper")));
  // An entry dropped on a folder that holds a folder of the entry's name:
  // pass would put it inside that one.
  pass->Move(base + QStringLiteral("x.gpg"),
             base + QStringLiteral("drop/sub.gpg"), false);
  expected << folderThere.arg(shown(base + QStringLiteral("drop/sub")));
  // Rename folder to "out": pass moves it into the linked folder "out".
  pass->Move(base + QStringLiteral("team"), base + QStringLiteral("out"),
             false);
  expected << linked;
  // A confirmed drop onto y.gpg: pass moves the entry into the folder link y.
  pass->Move(base + QStringLiteral("x.gpg"), base + QStringLiteral("y.gpg"),
             true);
  expected << linked;
  // A drop onto a folder that holds an entry of that name, handed over as
  // the path in that folder: pass would replace the entry there.
  pass->Move(base + QStringLiteral("x.gpg"),
             base + QStringLiteral("drop/x.gpg"), false);
  expected << entryThere.arg(shown(base + QStringLiteral("drop/x.gpg")));
  // The folder itself as the name: pass would move the entry into it.
  pass->Move(base + QStringLiteral("x.gpg"), base + QStringLiteral("drop"),
             false);
  expected << folderThere.arg(shown(base + QStringLiteral("drop")));
  // A Yes to replacing an entry, and a folder has that very name by now:
  // the Yes was about an entry.
  pass->Move(base + QStringLiteral("x.gpg"), base + QStringLiteral("named.gpg"),
             true);
  expected << folderThere.arg(shown(base + QStringLiteral("named.gpg")));
  // A folder dropped on one that holds a folder of its name, handed over as
  // the path in that folder (drop/sub): pass would nest it at drop/sub/sub,
  // and cp -r would merge into what is there and write through the link
  // inside. Named by the folder it was dropped on (drop), pass would merge
  // it into drop/sub. Neither folder is entered.
  pass->Copy(base + QStringLiteral("team/sub"),
             base + QStringLiteral("drop/sub"), false);
  expected << folderThere.arg(shown(base + QStringLiteral("drop/sub")));
  pass->Copy(base + QStringLiteral("team/sub"), base + QStringLiteral("drop"),
             false);
  expected << folderThere.arg(shown(base + QStringLiteral("drop")));
  // Rename to "keep": pass writes keep.gpg, which exists.
  pass->Move(base + QStringLiteral("x.gpg"), base + QStringLiteral("keep"),
             false);
  expected << entryThere.arg(shown(base + QStringLiteral("keep.gpg")));
  // The source itself: renamed to its own name, or dropped on its own
  // folder, which hands over its own path. Nothing to do, and nothing to
  // report.
  pass->Move(base + QStringLiteral("x.gpg"), base + QStringLiteral("x"), false);
  pass->Copy(base + QStringLiteral("x.gpg"), base + QStringLiteral("x.gpg"),
             false);
  QTest::qWait(300);
  QCOMPARE(criticalSpy.count(), expected.size());
  for (qsizetype i = 0; i < expected.size(); ++i) {
    const QString text = criticalSpy.at(i).at(1).toString();
    QVERIFY2(text.contains(expected.at(i)),
             qPrintable(QStringLiteral("refusal %1: %2").arg(i).arg(text)));
  }
  QVERIFY2(!QFile::exists(m_log), "the stand-in pass must not have run");

  // The source respelled, as a case-only rename on a case-insensitive file
  // system is; a hard link under another name stands in for that here (a
  // case-insensitive one already has X.gpg). pass renames it.
  QVERIFY(::link(QFile::encodeName(base + QStringLiteral("x.gpg")).constData(),
                 QFile::encodeName(base + QStringLiteral("alias.gpg"))
                     .constData()) == 0);
  pass->Move(base + QStringLiteral("x.gpg"), base + QStringLiteral("alias"),
             false);
  QCOMPARE(waitForCall().args,
           (QStringList{QStringLiteral("mv"), QStringLiteral("--"),
                        QStringLiteral("resolve/x"),
                        QStringLiteral("resolve/alias")}));
  QFile::remove(m_log);

  // A folder with an entry of its name beside it: the trailing slash makes
  // pass take the folder.
  pass->Copy(base + QStringLiteral("team"), base + QStringLiteral("copy"),
             false);
  QCOMPARE(waitForCall().args,
           (QStringList{QStringLiteral("cp"), QStringLiteral("--"),
                        QStringLiteral("resolve/team/"),
                        QStringLiteral("resolve/copy")}));
  QCOMPARE(criticalSpy.count(), expected.size());
#endif
}

/**
 * @brief pass copies a folder with `cp -r`, which on BSD and macOS follows a
 *        link inside it: what a pushed link points to would be copied into
 *        the store. A folder copy holding a link, in a hidden folder too, is
 *        refused before pass runs; a move (a rename) is not.
 */
void tst_realpass::copyOfAFolderWithALinkIsRefused() {
#ifdef Q_OS_WIN
  QSKIP("POSIX symbolic links");
#else
  QTemporaryDir outsideDir;
  QVERIFY(outsideDir.isValid());
  const QString base = m_store + QStringLiteral("copylink/");
  const auto cleanup = qScopeGuard([&] {
    QFile::remove(base + QStringLiteral("team/home.gpg"));
    QFile::remove(base + QStringLiteral("deep/.hidden/home.gpg"));
    QDir(base).removeRecursively();
  });
  QVERIFY(QDir(base).mkpath(QStringLiteral("team")));
  QVERIFY(QDir(base).mkpath(QStringLiteral("deep/.hidden")));
  const QString outside =
      QDir(outsideDir.path()).filePath(QStringLiteral("id_rsa"));
  {
    QFile f(outside);
    QVERIFY(f.open(QIODevice::WriteOnly));
  }
  QVERIFY(QFile::link(outside, base + QStringLiteral("team/home.gpg")));
  QVERIFY(QFile::link(outside, base + QStringLiteral("deep/.hidden/home.gpg")));

  QScopedPointer<RealPass> pass(makePass());
  QSignalSpy criticalSpy(pass.data(), &Pass::critical);
  pass->Copy(base + QStringLiteral("team"), base + QStringLiteral("copy"),
             false);
  pass->Copy(base + QStringLiteral("deep"), base + QStringLiteral("copy"),
             false);
  QTest::qWait(300);
  QCOMPARE(criticalSpy.count(), 2);
  QVERIFY2(!QFile::exists(m_log), "the stand-in pass must not have run");

  // A move renames: the link stays a link, nothing is followed.
  pass->Move(base + QStringLiteral("team"), base + QStringLiteral("moved"),
             false);
  QCOMPARE(waitForCall().args,
           (QStringList{QStringLiteral("mv"), QStringLiteral("--"),
                        QStringLiteral("copylink/team/"),
                        QStringLiteral("copylink/moved")}));
  QCOMPARE(criticalSpy.count(), 2);
#endif
}

/**
 * @brief Lists pass (`while read -r`) and parseRecipients() read alike pass;
 *        each way they part is named: bytes UTF-8 decoding changes, white
 *        space trimmed() strips and read keeps, a dash line QtPass skips,
 *        and a last line without a line feed, which pass drops (scan
 *        finding ANT-2026-HLUF95NP).
 */
void tst_realpass::passReadsDifferently_data() {
  QTest::addColumn<QByteArray>("contents");
  QTest::addColumn<QString>("says");

  QTest::newRow("plain") << QByteArray("ALICE\nBOB\n") << QString();
  QTest::newRow("comments and blank lines")
      << QByteArray("# generation 3\n\nALICE # me\n  \n") << QString();
  QTest::newRow("a user ID with blanks")
      << QByteArray("Alice Smith <alice@example.org>\n") << QString();
  QTest::newRow("tab before a key") << QByteArray("\tALICE\n") << QString();
  QTest::newRow("no-break space in a comment")
      << QByteArray("ALICE # \xC2\xA0 IT\n") << QString();
  QTest::newRow("a last comment without a line feed")
      << QByteArray("ALICE\n# end") << QString();
  QTest::newRow("empty") << QByteArray() << QString();
  QTest::newRow("byte-order mark") << QByteArray("\xEF\xBB\xBF"
                                                 "ALICE\n")
                                   << QStringLiteral("byte-order");
  QTest::newRow("NUL") << QByteArray("ALICE\nBOB\0x\n", 12)
                       << QStringLiteral("NUL");
  QTest::newRow("CRLF") << QByteArray("ALICE\r\n")
                        << QStringLiteral("carriage return");
  QTest::newRow("a line of one no-break space")
      << QByteArray("ALICE\n\xC2\xA0\n") << QStringLiteral("line 2");
  QTest::newRow("line separator after a key")
      << QByteArray("ALICE\xE2\x80\xA8\n") << QStringLiteral("line 1");
  QTest::newRow("dash") << QByteArray("ALICE\n-Jones\n")
                        << QStringLiteral("line 2 starts with a dash");
  QTest::newRow("no final line feed")
      << QByteArray("ALICE\nBOB") << QStringLiteral("last line");
  QTest::newRow("not UTF-8")
      << QByteArray("ALICE\n\xFF\n") << QStringLiteral("UTF-8");
}

void tst_realpass::passReadsDifferently() {
  QFETCH(QByteArray, contents);
  QFETCH(QString, says);
  const QString why = Pass::passReadsDifferently(contents);
  if (says.isEmpty()) {
    QVERIFY2(why.isEmpty(), qPrintable(why));
  } else {
    QVERIFY2(why.contains(says), qPrintable(why));
  }
}

/**
 * @brief pass is not run, signing key or not, where the list it would use
 *        reads differently to pass than to the Users dialog: a line of one
 *        no-break space is blank to QtPass and a user ID search to pass.
 *        An insert, a move into the folder and a move of the folder are
 *        refused, and the dialog says so; pass init, which writes the list
 *        anew, goes through. A list too large to read is refused as well,
 *        and an insert goes through once the list is clean.
 */
void tst_realpass::aListPassReadsDifferentlyIsRefused() {
  QVERIFY(QDir(m_store).mkpath(QStringLiteral("team")));
  const QString list = m_store + QStringLiteral("team/.gpg-id");
  const auto writeList = [&list](const QByteArray &bytes) {
    QFile f(list);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           f.write(bytes) == bytes.size();
  };
  QVERIFY(writeList("ALICE\n\xC2\xA0\n"));
  const QString entry = m_store + QStringLiteral("folder/entry.gpg");
  {
    QFile f(entry);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  const auto cleanup = qScopeGuard([&] {
    QDir(m_store + QStringLiteral("team")).removeRecursively();
    QDir(m_store + QStringLiteral("moved")).removeRecursively();
    QFile::remove(entry);
  });
  AppSettings settings = m_settings;
  settings.passSigningKey.clear();
  QScopedPointer<RealPass> pass(makePass());
  pass->init(settings);
  QSignalSpy criticalSpy(pass.data(), &Pass::critical);

  pass->Insert(QStringLiteral("team/fresh"), QStringLiteral("v"), false);
  pass->Move(entry, m_store + QStringLiteral("team/moved.gpg"), false);
  pass->Move(m_store + QStringLiteral("team"),
             m_store + QStringLiteral("moved"), false);
  QTest::qWait(300);
  QVERIFY2(!QFile::exists(m_log), "pass must not run with a misread list");
  QCOMPARE(criticalSpy.count(), 3);
  for (const QList<QVariant> &args : std::as_const(criticalSpy)) {
    const QString text = args.at(1).toString();
    QVERIFY2(text.contains(QDir::toNativeSeparators(QDir::cleanPath(list))) &&
                 text.contains(QStringLiteral("line 2")),
             qPrintable(text));
  }

  const Pass::RecipientsForEditing shown =
      pass->recipientsForEditing(QStringLiteral("team"), m_store);
  QCOMPARE(shown.recipients, QStringList{QStringLiteral("ALICE")});
  QVERIFY2(shown.warning.contains(QStringLiteral("line 2")),
           qPrintable(shown.warning));

  // pass init writes the folder's list itself: the misread one is replaced.
  UserInfo alice;
  alice.key_id = QStringLiteral("ALICE");
  alice.enabled = true;
  pass->Init(m_store + QStringLiteral("team/"), {alice});
  QVERIFY2(waitForCall().args.contains(QStringLiteral("init")),
           "pass init must run over a misread list");
  QCOMPARE(criticalSpy.count(), 3);

  // Too large to read is not "nothing to judge": pass reads it all, while
  // the dialog shows none of it.
  QFile::remove(m_log);
  QVERIFY(writeList("ALICE\n" + QByteArray(Util::kMaxGpgIdBytes, '#') +
                    "\nMALLORY\n"));
  pass->Insert(QStringLiteral("team/fresh"), QStringLiteral("v"), false);
  QTest::qWait(300);
  QVERIFY2(!QFile::exists(m_log), "pass must not run with an unread list");
  QCOMPARE(criticalSpy.count(), 4);
  QVERIFY2(criticalSpy.last().at(1).toString().contains(
               QDir::toNativeSeparators(QDir::cleanPath(list))),
           qPrintable(criticalSpy.last().at(1).toString()));

  QFile::remove(m_log);
  QVERIFY(writeList("ALICE\n"));
  pass->Insert(QStringLiteral("team/fresh"), QStringLiteral("v"), false);
  QVERIFY2(!waitForCall().args.isEmpty(), "pass runs with a clean list");
  QCOMPARE(criticalSpy.count(), 4);
}

/**
 * @brief pass re-encrypts every "*.gpg" its find lists, and gpg waits
 *        forever to open a FIFO nobody writes to, with every later command
 *        queued behind it. Users (pass init), a move of the folder and a
 *        copy of the FIFO itself are refused before pass runs, with or
 *        without a signing key; hidden names and any case count, as for
 *        find -iname. An entry moved onto the folder's name, where pass
 *        would enter the folder and re-encrypt all of it, is refused as
 *        every move onto a folder is. Moved to a path of its own in the
 *        folder, pass re-encrypts that entry alone and is run. The folder
 *        once the FIFO is gone is not refused.
 */
void tst_realpass::entryThatIsNoRegularFileIsRefusedBeforePassRuns() {
#ifdef Q_OS_WIN
  QSKIP("no FIFOs on Windows");
#else
  QVERIFY(QDir(m_store).mkpath(QStringLiteral("team/.old")));
  const QString fifo = m_store + QStringLiteral("team/.old/.Stale.GPG");
  QCOMPARE(::mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);
  const QString entry = m_store + QStringLiteral("folder/entry.gpg");
  {
    QFile f(entry);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  const auto cleanup = qScopeGuard([&] {
    QDir(m_store + QStringLiteral("team")).removeRecursively();
    QDir(m_store + QStringLiteral("moved")).removeRecursively();
    QFile::remove(entry);
  });
  AppSettings settings = m_settings;
  settings.passSigningKey.clear();
  QScopedPointer<RealPass> pass(makePass());
  pass->init(settings);
  QSignalSpy criticalSpy(pass.data(), &Pass::critical);
  UserInfo alice;
  alice.key_id = QStringLiteral("ALICE");
  alice.enabled = true;

  pass->Init(m_store + QStringLiteral("team"), {alice});
  pass->Move(m_store + QStringLiteral("team"),
             m_store + QStringLiteral("moved"), false);
  pass->Copy(fifo, m_store + QStringLiteral("folder/.Stale.GPG"), false);
  QTest::qWait(300);
  QVERIFY2(!QFile::exists(m_log), "pass must not be handed a FIFO");
  QCOMPARE(criticalSpy.count(), 3);
  for (const QList<QVariant> &args : std::as_const(criticalSpy)) {
    QCOMPARE(args.at(0).toString(), QStringLiteral("Not a password file"));
    QVERIFY2(args.at(1).toString().contains(QDir::toNativeSeparators(fifo)),
             qPrintable(args.at(1).toString()));
  }

  // An entry moved onto the folder's name: pass would put it inside and
  // re-encrypt the whole folder, the FIFO with it. Refused as a move onto
  // a folder, whatever the folder holds.
  pass->Move(entry, m_store + QStringLiteral("team"), false);
  QTest::qWait(300);
  QVERIFY2(!QFile::exists(m_log), "pass must not be let into the folder");
  QCOMPARE(criticalSpy.count(), 4);
  QCOMPARE(criticalSpy.last().at(0).toString(), QStringLiteral("Not moved"));
  QVERIFY2(criticalSpy.last().at(1).toString().contains(
               QStringLiteral("A folder named %1 already exists")
                   .arg(QDir::toNativeSeparators(
                       QDir::cleanPath(m_store + QStringLiteral("team"))))),
           qPrintable(criticalSpy.last().at(1).toString()));
  // Moved to a path of its own in that folder, pass re-encrypts the entry
  // alone: the FIFO beside it is not in its way.
  pass->Move(entry, m_store + QStringLiteral("team/entry.gpg"), false);
  QCOMPARE(waitForCall().args,
           (QStringList{QStringLiteral("mv"), QStringLiteral("--"),
                        QStringLiteral("folder/entry"),
                        QStringLiteral("team/entry")}));
  QCOMPARE(criticalSpy.count(), 4);
  QFile::remove(m_log);

  // The FIFO gone, the same folder goes to pass.
  QVERIFY(QFile::remove(fifo));
  pass->Init(m_store + QStringLiteral("team"), {alice});
  QVERIFY(!waitForCall().args.isEmpty());
  QCOMPARE(criticalSpy.count(), 4);
#endif
}

/**
 * @brief Without a signing key too, pass is not run where the walk to a
 *        folder's list meets a `.gpg-id` that is a link: pass would follow
 *        it and encrypt to the recipients it points to, while QtPass shows
 *        the parent's list. An insert, a move or copy to a path in the
 *        folder and a move of the folder itself are refused; a folder below
 *        it with its own list, and the folder once the link is gone, are not.
 */
void tst_realpass::aLinkedListIsRefusedWithoutASigningKey() {
  QTemporaryDir outsideDir;
  QVERIFY(outsideDir.isValid());
  const QString elsewhere =
      QDir(outsideDir.path()).filePath(QStringLiteral("recipients"));
  {
    QFile f(elsewhere);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("MALLORY\n");
  }
  QVERIFY(QDir(m_store).mkpath(QStringLiteral("team/sub")));
  const QString linkedList = m_store + QStringLiteral("team/.gpg-id");
  const QString subList = m_store + QStringLiteral("team/sub/.gpg-id");
  QVERIFY(QFile::link(elsewhere, linkedList));
  {
    QFile f(subList);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("ALICE\n");
  }
  const QString entry = m_store + QStringLiteral("folder/entry.gpg");
  {
    QFile f(entry);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  const auto cleanup = qScopeGuard([&] {
    QFile::remove(linkedList);
    QDir(m_store + QStringLiteral("team")).removeRecursively();
    QDir(m_store + QStringLiteral("moved")).removeRecursively();
    QFile::remove(entry);
  });
  AppSettings settings = m_settings;
  settings.passSigningKey.clear();
  QScopedPointer<RealPass> pass(makePass());
  pass->init(settings);
  QSignalSpy criticalSpy(pass.data(), &Pass::critical);

  pass->Insert(QStringLiteral("team/fresh"), QStringLiteral("v"), false);
  pass->Move(entry, m_store + QStringLiteral("team/moved.gpg"), false);
  pass->Copy(entry, m_store + QStringLiteral("team/entry.gpg"), false);
  pass->Move(m_store + QStringLiteral("team"),
             m_store + QStringLiteral("moved"), false);
  QTest::qWait(300);
  QVERIFY2(!QFile::exists(m_log), "pass must not run under a linked list");
  QCOMPARE(criticalSpy.count(), 4);
  for (const QList<QVariant> &args : std::as_const(criticalSpy)) {
    QVERIFY2(args.at(1).toString().contains(
                 QDir::toNativeSeparators(QDir::cleanPath(linkedList))),
             qPrintable(args.at(1).toString()));
  }

  // The folder below has its own list: the link above it is not met.
  pass->Insert(QStringLiteral("team/sub/fresh"), QStringLiteral("v"), false);
  QVERIFY2(!waitForCall().args.isEmpty(), "pass runs under the own list");
  QCOMPARE(criticalSpy.count(), 4);

  // The link gone, the folder falls back to the store's list, as for pass.
  QFile::remove(m_log);
  QVERIFY(QFile::remove(linkedList));
  pass->Insert(QStringLiteral("team/fresh"), QStringLiteral("v"), false);
  QVERIFY(!waitForCall().args.isEmpty());
  QCOMPARE(criticalSpy.count(), 4);

  // A folder under the name .gpg-id is no list, for pass (test -f) as for
  // QtPass: the walk goes on, and meets the store's own list as a link.
  QFile::remove(m_log);
  const QString rootList = m_store + QStringLiteral(".gpg-id");
  QVERIFY(QDir(m_store).mkpath(QStringLiteral("team/.gpg-id")));
  QVERIFY(QFile::link(elsewhere, rootList));
  const auto removeRootList = qScopeGuard([&] { QFile::remove(rootList); });
  pass->Insert(QStringLiteral("team/fresh"), QStringLiteral("v"), false);
  QTest::qWait(300);
  QVERIFY2(!QFile::exists(m_log), "a folder named .gpg-id stops nothing");
  QCOMPARE(criticalSpy.count(), 5);
  QVERIFY2(criticalSpy.last().at(1).toString().contains(
               QDir::toNativeSeparators(QDir::cleanPath(rootList))),
           qPrintable(criticalSpy.last().at(1).toString()));
  QVERIFY(QDir(m_store + QStringLiteral("team/.gpg-id")).removeRecursively());

  // pass init writes the folder's own list, so a linked list above it no
  // longer applies there: init goes through.
  QFile::remove(m_log);
  UserInfo alice;
  alice.key_id = QStringLiteral("AAAA");
  alice.enabled = true;
  pass->Init(m_store + QStringLiteral("team/"), {alice});
  const QStringList initArgs = waitForCall().args;
  QVERIFY2(initArgs.contains(QStringLiteral("init")),
           qPrintable(initArgs.join(QLatin1Char(' '))));
  QCOMPARE(criticalSpy.count(), 5);
  QFile::remove(m_store + QStringLiteral("team/.gpg-id"));
  QVERIFY(QFile::remove(rootList));

#ifndef Q_OS_WIN
  // A name Qt cannot read hides what is behind it, a linked list included:
  // a folder move stops there without a signing key too.
  const QByteArray bad =
      QFile::encodeName(m_store + QStringLiteral("team")) + "/old\xff";
  if (::mkdir(bad.constData(), 0700) != 0) {
    QSKIP("this file system refuses names that are not UTF-8");
  }
  const auto removeBad = qScopeGuard([&bad] { ::rmdir(bad.constData()); });
  QFile::remove(m_log);
  pass->Move(m_store + QStringLiteral("team"),
             m_store + QStringLiteral("moved"), false);
  QTest::qWait(300);
  QVERIFY2(!QFile::exists(m_log), "pass never runs over an unread name");
  QCOMPARE(criticalSpy.count(), 6);
#endif
}

/**
 * @brief pass follows links as readily as gpg does, so the guard sits in
 *        front of it: show, insert, mv, cp and init on a linked entry or a
 *        folder behind a link never reach the stand-in; rm of the link itself
 *        does, rm of something behind one does not.
 */
void tst_realpass::linkedEntriesAndFoldersAreRefusedBeforePassRuns() {
  QTemporaryDir outsideDir;
  QVERIFY(outsideDir.isValid());
  QVERIFY(QDir(outsideDir.path()).mkpath(QStringLiteral("sub")));
  {
    QFile f(QDir(outsideDir.path()).filePath(QStringLiteral("secret.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  const QString bank = m_store + QStringLiteral("Bank.gpg");
  const QString shared = m_store + QStringLiteral("shared");
  QVERIFY(QFile::link(
      QDir(outsideDir.path()).filePath(QStringLiteral("secret.gpg")), bank));
  QVERIFY(QFile::link(outsideDir.path(), shared));
  const auto cleanup = qScopeGuard([&] {
    QFile::remove(bank);
    QFile::remove(shared);
  });
  QScopedPointer<RealPass> pass(makePass());
  QSignalSpy criticalSpy(pass.data(), &Pass::critical);
  pass->Show(QStringLiteral("Bank"));
  pass->Show(QStringLiteral("shared/sub/deep"));
  pass->Insert(QStringLiteral("Bank"), QStringLiteral("v"), true);
  pass->Insert(QStringLiteral("shared/fresh"), QStringLiteral("v"), false);
  pass->Move(bank, m_store + QStringLiteral("Moved.gpg"), false);
  pass->Move(m_store + QStringLiteral("folder/entry.gpg"),
             shared + QStringLiteral("/entry.gpg"), false);
  pass->Copy(bank, m_store + QStringLiteral("Copied.gpg"), false);
  pass->Remove(QStringLiteral("shared/sub/deep"), false);
  UserInfo alice;
  alice.key_id = QStringLiteral("AAAA");
  alice.enabled = true;
  pass->Init(shared + QLatin1Char('/'), {alice});
  // A real folder with a link under the .gpg-id name: pass init would write
  // through it.
  QVERIFY(QDir(m_store).mkpath(QStringLiteral("team")));
  const QString plantedId = m_store + QStringLiteral("team/.gpg-id");
  QVERIFY(QFile::link(
      QDir(outsideDir.path()).filePath(QStringLiteral("secret.gpg")),
      plantedId));
  pass->Init(m_store + QStringLiteral("team/"), {alice});
  // A drop on the folder hands over <folder>/<name>; a link planted there
  // is what pass cp would write through.
  const QString plantedEntry = m_store + QStringLiteral("team/entry.gpg");
  QVERIFY(QFile::link(
      QDir(outsideDir.path()).filePath(QStringLiteral("secret.gpg")),
      plantedEntry));
  pass->Copy(m_store + QStringLiteral("folder/entry.gpg"), plantedEntry, false);
  QTest::qWait(300);
  QCOMPARE(criticalSpy.count(), 11);
  QVERIFY2(!QFile::exists(m_log), "the stand-in pass must not have run");
  QVERIFY(QFile::remove(plantedId) && QFile::remove(plantedEntry));
  QVERIFY(QDir(m_store).rmdir(QStringLiteral("team")));
  // A linked folder is unlinked here, never handed to pass rm (which would
  // rm -rf "<link>/" and empty the target). With git on, pass is asked
  // whether git knew the link; the stand-in prints nothing, so it did not,
  // and no rm --cached or commit follows.
  AppSettings withGit = m_settings;
  withGit.useGit = true;
  pass->init(withGit);
  QSignalSpy removedSpy(pass.data(), &Pass::finishedRemove);
  pass->Remove(QStringLiteral("shared/"), true);
  QCOMPARE(waitForCall().args,
           (QStringList{QStringLiteral("git"), QStringLiteral("ls-files"),
                        QStringLiteral("--"), QStringLiteral("shared")}));
  QTest::qWait(300);
  QVERIFY(!QFileInfo(shared).isSymLink());
  QVERIFY2(removedSpy.count() == 1,
           "a removal done locally still finishes like one pass did");
  QVERIFY(QFile::exists(
      QDir(outsideDir.path()).filePath(QStringLiteral("secret.gpg"))));
  QCOMPARE(criticalSpy.count(), 11);
  pass->init(m_settings);
  QFile::remove(m_log);
  // Unlinking the link itself is a store operation.
  pass->Remove(QStringLiteral("Bank"), false);
  QCOMPARE(waitForCall().args,
           (QStringList{QStringLiteral("rm"), QStringLiteral("-f"),
                        QStringLiteral("--"), QStringLiteral("Bank")}));
  QCOMPARE(criticalSpy.count(), 11);
}

/**
 * @brief The pull before an edit stops at its deadline: a remote that never
 *        answers froze the window, autoclear included (scan finding
 *        ANT-2026-OVSRX5SC). The status bar says it did not finish.
 */
void tst_realpass::gitPullBlockingStopsAtItsDeadline() {
  const QString silent =
      QDir(m_dir.path()).filePath(QStringLiteral("pass-silent"));
  {
    QFile f(silent);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    // As pass runs git: a child that would go on pulling.
    f.write(QStringLiteral("#!/bin/sh\nsleep 30 &\necho $! > '%1'\nwait\n")
                .arg(QDir(m_dir.path()).filePath(QStringLiteral("child.pid")))
                .toUtf8());
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  AppSettings settings = m_settings;
  settings.passExecutable = silent;
  RealPass pass;
  pass.init(settings);
  QSignalSpy statusSpy(&pass, &Pass::statusMsg);
  QElapsedTimer timer;
  timer.start();
  pass.GitPull_b(300);
  QVERIFY2(timer.elapsed() < 5000,
           qPrintable(QString::number(timer.elapsed())));
  QCOMPARE(statusSpy.count(), 1);
  const QString msg = statusSpy.first().at(0).toString();
  QVERIFY2(msg.contains(QStringLiteral("did not finish")), qPrintable(msg));
#ifdef Q_OS_UNIX
  // The pull's own child is stopped too, not left pulling into the store.
  QFile pidFile(QDir(m_dir.path()).filePath(QStringLiteral("child.pid")));
  QVERIFY(pidFile.open(QIODevice::ReadOnly));
  const auto child = static_cast<pid_t>(pidFile.readAll().trimmed().toInt());
  QVERIFY(child > 0);
  QTRY_VERIFY_WITH_TIMEOUT(::kill(child, 0) != 0, 3000);
#endif
}

/**
 * @brief GitPull_b blocks: when it returns, the stand-in has already run
 *        `git pull` (the log exists without waiting), in the store's
 *        environment: without PASSWORD_STORE_DIR, pass pulled
 *        ~/.password-store instead of the configured store. A non-zero exit
 *        is said in the status bar and the debug log, never turned into an
 *        error signal or a second attempt.
 */
void tst_realpass::gitPullBlockingReturnsAfterPassRanWhateverItsExitCode() {
  QScopedPointer<RealPass> pass(makePass());
  QSignalSpy criticalSpy(pass.data(), &Pass::critical);
  QSignalSpy errorSpy(pass.data(), &Pass::processErrorExit);
  QSignalSpy statusSpy(pass.data(), &Pass::statusMsg);
  pass->GitPull_b(Pass::kBlockingPullMs);
  QVERIFY2(QFile::exists(m_log),
           "GitPull_b must not return before the stand-in pass finished");
  Call call = waitForCall();
  QCOMPARE(call.args,
           (QStringList{QStringLiteral("git"), QStringLiteral("pull")}));
  QCOMPARE(QDir(call.storeEnv).canonicalPath(), QDir(m_store).canonicalPath());
  QCOMPARE(statusSpy.count(), 0);

  // A pass that fails: counts its run, then the same stand-in, then exit 3.
  QFile::remove(m_log);
  const QString attempts =
      QDir(m_dir.path()).filePath(QStringLiteral("attempts.log"));
  const QString failing =
      QDir(m_dir.path()).filePath(QStringLiteral("pass-fail"));
  {
    QFile f(failing);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\n");
    f.write(QStringLiteral("printf 'run\\n' >> '%1'\n'%2' \"$@\"\nexit 3\n")
                .arg(attempts, m_settings.passExecutable)
                .toUtf8());
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const auto cleanup = qScopeGuard([&] {
    QLoggingCategory::setFilterRules(QStringLiteral("qtpass.debug=false"));
    QFile::remove(failing);
    QFile::remove(attempts);
  });
  AppSettings failingPass = m_settings;
  failingPass.passExecutable = failing;
  pass->init(failingPass);
  // The exit code goes to the debug log; enable the category so the message
  // is emitted and checked (the guard restores the default, info and up).
  QLoggingCategory::setFilterRules(QStringLiteral("qtpass.debug=true"));
  QTest::ignoreMessage(QtDebugMsg, "Git pull failed with code: 3");
  pass->GitPull_b(Pass::kBlockingPullMs);
  QLoggingCategory::setFilterRules(QStringLiteral("qtpass.debug=false"));
  QVERIFY2(QFile::exists(m_log), "the failing pass must still have run");
  call = waitForCall();
  QCOMPARE(call.args,
           (QStringList{QStringLiteral("git"), QStringLiteral("pull")}));
  QCOMPARE(QDir(call.storeEnv).canonicalPath(), QDir(m_store).canonicalPath());
  QCOMPARE(statusSpy.count(), 1);
  QVERIFY2(statusSpy.first().first().toString().contains(
               QStringLiteral("Git pull failed")),
           qPrintable(statusSpy.first().first().toString()));
  QFile runs(attempts);
  QVERIFY2(runs.open(QIODevice::ReadOnly | QIODevice::Text),
           "the failing pass must have counted its run");
  QCOMPARE(QString::fromUtf8(runs.readAll()), QStringLiteral("run\n"));
  QTest::qWait(100);
  QCOMPARE(criticalSpy.count(), 0);
  QCOMPARE(errorSpy.count(), 0);
  pass->init(m_settings);
}

/**
 * @brief A linked folder is unlinked here rather than handed to pass rm; when
 *        that unlink fails (the parent is read-only) the failure is reported
 *        as a delete error naming the link, nothing finishes as removed and
 *        pass is never asked anything.
 */
void tst_realpass::linkedFolderThatCannotBeUnlinkedReportsDeleteFailed() {
  QTemporaryDir outsideDir;
  QVERIFY(outsideDir.isValid());
  const QString locked = m_store + QStringLiteral("locked");
  QVERIFY(QDir().mkpath(locked));
  const QString shared = locked + QStringLiteral("/shared");
  QVERIFY(QFile::link(outsideDir.path(), shared));
  const QFile::Permissions writable = QFile::permissions(locked);
  QVERIFY(QFile::setPermissions(locked, QFile::ReadOwner | QFile::ExeOwner));
  const auto cleanup = qScopeGuard([&] {
    QFile::setPermissions(locked, writable);
    QFile::remove(shared);
    QDir(m_store).rmdir(QStringLiteral("locked"));
  });
  // Unlinking needs write access to the parent, as creating does: where a
  // probe can still be created (root, a file system without permission bits)
  // the failure under test cannot happen.
  {
    QFile probe(locked + QStringLiteral("/probe"));
    if (probe.open(QIODevice::WriteOnly)) {
      probe.close();
      QFile::remove(probe.fileName());
      QSKIP("the read-only directory is still writable here");
    }
  }
  AppSettings withGit = m_settings;
  withGit.useGit = true;
  QScopedPointer<RealPass> pass(makePass());
  pass->init(withGit);
  QSignalSpy criticalSpy(pass.data(), &Pass::critical);
  QSignalSpy errorSpy(pass.data(), &Pass::processErrorExit);
  QSignalSpy removedSpy(pass.data(), &Pass::finishedRemove);
  pass->Remove(QStringLiteral("locked/shared"), true);
  QTest::qWait(300);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Delete failed"));
  QVERIFY2(
      criticalSpy.first().at(1).toString().contains(QDir::cleanPath(shared)),
      qPrintable("message does not name the link: " +
                 criticalSpy.first().at(1).toString()));
  QCOMPARE(errorSpy.count(), 1);
  QCOMPARE(errorSpy.first().at(0).toInt(), 1);
  QCOMPARE(errorSpy.first().at(1).toString(),
           criticalSpy.first().at(1).toString());
  QCOMPARE(removedSpy.count(), 0);
  QVERIFY2(QFileInfo(shared).isSymLink(), "the link must still be there");
  // The read-only rebase/merge probe (pass git rev-parse) may run; pass must
  // not be asked to change the store (rm or commit) for a failed unlink.
  if (QFile::exists(m_log)) {
    QFile log(m_log);
    QVERIFY(log.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString text = QString::fromUtf8(log.readAll());
    QVERIFY2(!text.contains(QLatin1String("\nrm\n")) &&
                 !text.contains(QLatin1String("\ncommit\n")),
             qPrintable("pass was asked to change the store: " + text));
  }
}

/**
 * @brief The link is removed first; when git then cannot forget it (here
 *        `git rm --cached` fails) the removal is not reported as clean: the
 *        user is told git still tracks it, and no commit of nothing runs.
 */
void tst_realpass::linkedFolderGitFailureIsReported() {
  QTemporaryDir outsideDir;
  QVERIFY(outsideDir.isValid());
  const QString shared = m_store + QStringLiteral("shared");
  QVERIFY(QFile::link(outsideDir.path(), shared));
  const QString calls =
      QDir(m_dir.path()).filePath(QStringLiteral("calls-fail.log"));
  const QString gitPass =
      QDir(m_dir.path()).filePath(QStringLiteral("pass-git-fail"));
  {
    QFile f(gitPass);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\n");
    f.write(
        QStringLiteral("printf '%s\\n' \"$*\" >> '%1'\n").arg(calls).toUtf8());
    f.write("cat > /dev/null\n");
    f.write("if [ \"$2\" = ls-files ]; then printf 'shared\\n'; exit 0; fi\n");
    f.write("if [ \"$2\" = rm ]; then echo 'fatal: index.lock exists' >&2; "
            "exit 128; fi\n");
    f.write("exit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const auto cleanup = qScopeGuard([&] {
    QFile::remove(shared);
    QFile::remove(gitPass);
    QFile::remove(calls);
  });
  AppSettings withGit = m_settings;
  withGit.useGit = true;
  withGit.passExecutable = gitPass;
  QScopedPointer<RealPass> pass(makePass());
  pass->init(withGit);
  pass->updateEnv();
  QSignalSpy criticalSpy(pass.data(), &Pass::critical);
  QSignalSpy removedSpy(pass.data(), &Pass::finishedRemove);
  pass->Remove(QStringLiteral("shared/"), true);
  QVERIFY(removedSpy.count() == 1 || removedSpy.wait(5000));
  QCOMPARE(criticalSpy.count(), 1);
  QVERIFY2(criticalSpy.first().at(1).toString().contains(
               QStringLiteral("index.lock")),
           qPrintable(criticalSpy.first().at(1).toString()));
  QVERIFY2(!QFileInfo(shared).isSymLink(), "the link is gone either way");
  QFile log(calls);
  QVERIFY(log.open(QIODevice::ReadOnly));
  QVERIFY2(!log.readAll().contains("commit"), "nothing may be committed");
}

/**
 * @brief When git knew the linked folder, unlinking it locally is followed
 *        by `git rm --cached` and one `git commit` for it through pass, each
 *        run with the store's PASSWORD_STORE_DIR, and that commit is the
 *        PASS_REMOVE that finishes (finishedRemove carries its output, not
 *        the empty local one); the link's target is untouched.
 */
void tst_realpass::linkedFolderKnownToGitIsForgottenByGitAlone() {
  QTemporaryDir outsideDir;
  QVERIFY(outsideDir.isValid());
  const QString marker =
      QDir(outsideDir.path()).filePath(QStringLiteral("keep.gpg"));
  {
    QFile f(marker);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  const QString shared = m_store + QStringLiteral("shared");
  QVERIFY(QFile::link(outsideDir.path(), shared));
  // A stand-in that appends every invocation (its PASSWORD_STORE_DIR first,
  // then argv), answers ls-files with the path so git "tracks" it, and says
  // so on stdout when it commits.
  const QString calls =
      QDir(m_dir.path()).filePath(QStringLiteral("calls.log"));
  const QString gitPass =
      QDir(m_dir.path()).filePath(QStringLiteral("pass-git"));
  {
    QFile f(gitPass);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\n");
    f.write(QStringLiteral("{ printf 'CALL\\nSTORE=%s\\n' "
                           "\"$PASSWORD_STORE_DIR\"; for a in \"$@\"; do "
                           "printf '%s\\n' \"$a\"; done; } >> '%1'\n")
                .arg(calls)
                .toUtf8());
    f.write("cat > /dev/null\n");
    f.write("if [ \"$2\" = ls-files ]; then printf 'shared\\n'; fi\n");
    f.write("if [ \"$2\" = commit ]; then printf 'committed\\n'; fi\n");
    f.write("exit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const auto cleanup = qScopeGuard([&] {
    QFile::remove(shared);
    QFile::remove(gitPass);
    QFile::remove(calls);
  });
  AppSettings withGit = m_settings;
  withGit.useGit = true;
  withGit.passExecutable = gitPass;
  QScopedPointer<RealPass> pass(makePass());
  pass->init(withGit);
  pass->updateEnv();
  QSignalSpy criticalSpy(pass.data(), &Pass::critical);
  QSignalSpy removedSpy(pass.data(), &Pass::finishedRemove);
  pass->Remove(QStringLiteral("shared/"), true);
  QVERIFY2(removedSpy.count() == 1 || removedSpy.wait(5000),
           "the git commit must finish as the one PASS_REMOVE");
  QCOMPARE(removedSpy.count(), 1);
  QVERIFY2(removedSpy.first().at(0).toString().trimmed() ==
               QStringLiteral("committed"),
           qPrintable("finishedRemove did not come from the commit: " +
                      removedSpy.first().at(0).toString()));
  QCOMPARE(criticalSpy.count(), 0);
  QVERIFY2(!QFileInfo(shared).isSymLink() && !QFile::exists(shared),
           "the link must be gone");
  QVERIFY2(QFile::exists(marker), "the link's target must be untouched");
  QFile f(calls);
  QVERIFY2(f.open(QIODevice::ReadOnly | QIODevice::Text),
           "the stand-in must have logged its invocations");
  const QStringList invocations =
      QString::fromUtf8(f.readAll())
          .split(QStringLiteral("CALL\n"), Qt::SkipEmptyParts);
  QList<QStringList> argv;
  for (const QString &record : invocations) {
    const QStringList lines =
        record.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    const QString store = lines.value(0);
    QVERIFY2(store.startsWith(QStringLiteral("STORE=")),
             qPrintable("record without the store first: " + record));
    QCOMPARE(QDir(store.mid(6)).canonicalPath(), QDir(m_store).canonicalPath());
    const QStringList call = lines.mid(1);
    // Skip the read-only rebase/merge probe Remove() runs first.
    if (call.contains(QStringLiteral("rev-parse"))) {
      continue;
    }
    argv << call;
  }
  // ls-files, rm --cached, the pass.signcommits query (as pass's own
  // git_commit() asks; the stand-in answers nothing, so no -S), commit, and
  // the check that nothing is left staged.
  QCOMPARE(argv.size(), 5);
  QCOMPARE(argv.at(0),
           (QStringList{QStringLiteral("git"), QStringLiteral("ls-files"),
                        QStringLiteral("--"), QStringLiteral("shared")}));
  QCOMPARE(argv.at(1),
           (QStringList{QStringLiteral("git"), QStringLiteral("rm"),
                        QStringLiteral("-q"), QStringLiteral("--cached"),
                        QStringLiteral("--"), QStringLiteral("shared")}));
  QCOMPARE(argv.at(2),
           (QStringList{QStringLiteral("git"), QStringLiteral("config"),
                        QStringLiteral("--bool"), QStringLiteral("--get"),
                        QStringLiteral("pass.signcommits")}));
  QCOMPARE(argv.at(3),
           (QStringList{QStringLiteral("git"), QStringLiteral("commit"),
                        QStringLiteral("-q"), QStringLiteral("-m"),
                        QStringLiteral("Remove for shared using QtPass."),
                        QStringLiteral("--"), QStringLiteral("shared")}));
  QCOMPARE(
      argv.at(4),
      (QStringList{QStringLiteral("git"), QStringLiteral("diff"),
                   QStringLiteral("--cached"), QStringLiteral("--name-only"),
                   QStringLiteral("--"), QStringLiteral("shared")}));
}

/**
 * @brief `pass git` exits 0 whatever git did. A commit that failed (here a
 * signer that would not sign) leaves the removal staged, and that is how
 * it is told: reported, not taken for a clean removal.
 */
void tst_realpass::linkedFolderRemovalSaysWhenTheCommitFails() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the pass stand-in");
#else
  QTemporaryDir outsideDir;
  QVERIFY(outsideDir.isValid());
  const QString shared = m_store + QStringLiteral("shared");
  QVERIFY(QFile::link(outsideDir.path(), shared));
  const QString gitPass =
      QDir(m_dir.path()).filePath(QStringLiteral("pass-git-failing"));
  const QString stagedMark =
      QDir(m_dir.path()).filePath(QStringLiteral("still-staged"));
  {
    QFile f(gitPass);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    // The store asks for signed commits; a commit with -S fails to sign
    // (and leaves the removal staged), one without would go through: so
    // the test also fails when the -S goes missing.
    f.write("#!/bin/sh\ncat > /dev/null\n"
            "if [ \"$2\" = ls-files ]; then printf 'shared\\n'; fi\n"
            "if [ \"$2\" = config ]; then printf 'true\\n'; fi\n"
            "if [ \"$2\" = commit ]; then\n"
            "  case \" $* \" in *\" -S \"*)\n"
            "    echo 'error: gpg failed to sign the data' >&2\n"
            "    : > '%STAGED%' ;;\n"
            "  esac\n"
            "fi\n"
            "if [ \"$2\" = diff ] && [ -e '%STAGED%' ]; then "
            "printf 'shared\\n'; fi\n"
            "exit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  // The script names the mark by a placeholder, filled in here.
  {
    QFile f(gitPass);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QByteArray script = f.readAll();
    f.close();
    script.replace("%STAGED%", QFile::encodeName(stagedMark));
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(script);
  }
  const auto cleanup = qScopeGuard([&] {
    QFile::remove(shared);
    QFile::remove(gitPass);
    QFile::remove(stagedMark);
  });
  AppSettings withGit = m_settings;
  withGit.useGit = true;
  withGit.passExecutable = gitPass;
  QScopedPointer<RealPass> pass(makePass());
  pass->init(withGit);
  pass->updateEnv();
  QSignalSpy criticalSpy(pass.data(), &Pass::critical);
  QSignalSpy errorSpy(pass.data(), &Pass::processErrorExit);
  pass->Remove(QStringLiteral("shared/"), true);
  // Another profile while the commit runs: its pass says nothing is
  // staged, and must not be the one asked.
  const QString otherPass =
      QDir(m_dir.path()).filePath(QStringLiteral("pass-other-profile"));
  {
    QFile f(otherPass);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\ncat > /dev/null\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const auto removeOther = qScopeGuard([&] { QFile::remove(otherPass); });
  AppSettings other = withGit;
  other.passExecutable = otherPass;
  pass->init(other);
  pass->updateEnv();
  // The commit is queued: wait for its verdict.
  QVERIFY(criticalSpy.count() == 1 || criticalSpy.wait(5000));
  QCOMPARE(criticalSpy.count(), 1);
  QVERIFY2(criticalSpy.first().at(1).toString().contains(
               QStringLiteral("gpg failed to sign")),
           qPrintable(criticalSpy.first().at(1).toString()));
  QCOMPARE(errorSpy.count(), 1);
  QVERIFY2(!QFileInfo(shared).isSymLink(), "the link is gone all the same");
#endif
}

/**
 * @brief The pass backend refuses to insert into a folder whose list names a
 *        fingerprint that two key blocks hold, before pass runs: pass would
 *        hand the line to gpg -r, which may pick either key (scan finding
 *        ANT-2026-ZQIJE21W).
 */
void tst_realpass::insertRefusesAFingerprintHeldByTwoKeys() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake pass and gpg");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString bob =
      QStringLiteral("4EF2550F79F4E9E68B09F71D693A0AF3FA364E76");
  const QString ran = QDir(tmp.path()).filePath(QStringLiteral("pass-ran"));
  const QString passScript = QDir(tmp.path()).filePath(QStringLiteral("pass"));
  const QString gpgScript = QDir(tmp.path()).filePath(QStringLiteral("gpg"));
  {
    QFile f(passScript);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(
        ("#!/bin/sh\ncat >/dev/null\ntouch '" + ran + "'\nexit 0\n").toUtf8());
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  {
    QFile f(gpgScript);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(("#!/bin/sh\ncase \"$*\" in *--list-keys*) printf '"
             "pub:f:2048:1:68C50C4D5A13F642:1:::f::::\\n"
             "fpr:::::::::0E04E56B16E2D91D4C7EDB3C68C50C4D5A13F642:\\n"
             "uid:f::::1::H::Mallory <m@example.org>::::\\n"
             "sub:f:255:22:693A0AF3FA364E76:1::::::a:\\n"
             "fpr:::::::::" +
             bob +
             ":\\n"
             "pub:f:255:22:693A0AF3FA364E76:1:::f::::\\n"
             "fpr:::::::::" +
             bob + ":\\n';; esac\nexit 0\n")
                .toUtf8());
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const QString store = QDir(tmp.path()).filePath(QStringLiteral("store"));
  QVERIFY(QDir().mkpath(store));
  {
    QFile list(QDir(store).filePath(QStringLiteral(".gpg-id")));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QVERIFY(list.write(bob.toLatin1() + '\n') > 0);
  }
  AppSettings settings = m_settings;
  settings.passExecutable = passScript;
  settings.gpgExecutable = gpgScript;
  settings.passStore = store + QLatin1Char('/');
  RealPass pass;
  pass.init(settings);
  pass.updateEnv();
  QSignalSpy critical(&pass, &Pass::critical);
  pass.Insert(QStringLiteral("entry"), QStringLiteral("secret\n"), false);
  QCOMPARE(critical.count(), 1);
  QVERIFY2(critical.first().at(1).toString().contains(
               QStringLiteral("held by more than one key")),
           qPrintable(critical.first().at(1).toString()));
  QTest::qWait(200);
  QVERIFY2(!QFile::exists(ran), "pass must not run");
#endif
}

/**
 * @brief pass init re-encrypts the folders below to their own lists: one of
 *        them naming a fingerprint two key blocks hold is refused before
 *        pass runs (scan finding ANT-2026-ZQIJE21W).
 */
void tst_realpass::initRefusesAChildListHeldByTwoKeys() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake pass and gpg");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString bob =
      QStringLiteral("4EF2550F79F4E9E68B09F71D693A0AF3FA364E76");
  const QString ran = QDir(tmp.path()).filePath(QStringLiteral("pass-ran"));
  const QString passScript = QDir(tmp.path()).filePath(QStringLiteral("pass"));
  const QString gpgScript = QDir(tmp.path()).filePath(QStringLiteral("gpg"));
  {
    QFile f(passScript);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(
        ("#!/bin/sh\ncat >/dev/null\ntouch '" + ran + "'\nexit 0\n").toUtf8());
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  {
    QFile f(gpgScript);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(("#!/bin/sh\ncase \"$*\" in *--list-keys*) printf '"
             "pub:f:2048:1:68C50C4D5A13F642:1:::f::::\\n"
             "fpr:::::::::0E04E56B16E2D91D4C7EDB3C68C50C4D5A13F642:\\n"
             "uid:f::::1::H::Mallory <m@example.org>::::\\n"
             "sub:f:255:22:693A0AF3FA364E76:1::::::a:\\n"
             "fpr:::::::::" +
             bob +
             ":\\n"
             "pub:f:255:22:693A0AF3FA364E76:1:::f::::\\n"
             "fpr:::::::::" +
             bob + ":\\n';; esac\nexit 0\n")
                .toUtf8());
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const QString store = QDir(tmp.path()).filePath(QStringLiteral("store"));
  QVERIFY(QDir().mkpath(store));
  // The folder's new list is fine; a list below it names Bob, whose key
  // Mallory's also holds, and pass init re-encrypts that folder to it.
  QVERIFY(QDir().mkpath(QDir(store).filePath(QStringLiteral("team"))));
  {
    QFile list(QDir(store).filePath(QStringLiteral("team/.gpg-id")));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QVERIFY(list.write(bob.toLatin1() + '\n') > 0);
  }
  // A folder named like an entry beside that list, with a clean list of
  // its own, must not stand in for it.
  QVERIFY(QDir().mkpath(QDir(store).filePath(QStringLiteral("team/x.gpg"))));
  {
    QFile list(QDir(store).filePath(QStringLiteral("team/x.gpg/.gpg-id")));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QVERIFY(list.write("0E04E56B16E2D91D4C7EDB3C68C50C4D5A13F642\n") > 0);
  }
  AppSettings settings = m_settings;
  settings.passExecutable = passScript;
  settings.gpgExecutable = gpgScript;
  settings.passStore = store + QLatin1Char('/');
  RealPass pass;
  pass.init(settings);
  pass.updateEnv();
  QSignalSpy critical(&pass, &Pass::critical);
  UserInfo mallory;
  mallory.key_id = QStringLiteral("0E04E56B16E2D91D4C7EDB3C68C50C4D5A13F642");
  mallory.enabled = true;
  pass.Init(store, {mallory});
  QCOMPARE(critical.count(), 1);
  QVERIFY2(critical.first().at(1).toString().contains(
               QStringLiteral("held by more than one key")),
           qPrintable(critical.first().at(1).toString()));
  QTest::qWait(200);
  QVERIFY2(!QFile::exists(ran), "pass must not run");
#endif
}

/**
 * @brief pass re-encrypts every entry itself, so the pass backend names, before
 *        it runs, the entries a `pass init` or a move of a folder would hand
 *        to someone who cannot read them now: a copy planted from elsewhere,
 *        not an entry the change merely adds someone to. A move onto the
 *        name of an existing folder is refused, so it names nothing; an
 *        entry moved to a path in a folder re-encrypts no other entry.
 */
void tst_realpass::passRunsAreCheckedForEntriesThatWouldGainReaders() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString a = QStringLiteral("AAAAAAAAAAAAAAAA");
  const QString b = QStringLiteral("BBBBBBBBBBBBBBBB");
  // A fake gpg whose "ciphertext" lists its recipients: an encryption writes
  // the -r arguments, a --list-only reads them back as ENC_TO lines.
  const QString gpg = QDir(tmp.path()).filePath(QStringLiteral("gpg"));
  {
    QFile f(gpg);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\n"
            "out=''; recips=''; prev=''; last=''\n"
            "for x in \"$@\"; do\n"
            "  [ \"$prev\" = '--output' ] && out=\"$x\"\n"
            "  [ \"$prev\" = '-r' ] && recips=\"$recips $x\"\n"
            "  prev=\"$x\"; last=\"$x\"\n"
            "done\n"
            "case \"$*\" in\n"
            "  *--encrypt*) cat >/dev/null; echo \"$recips\" > \"$out\";;\n"
            "  *--list-only*) for id in $(cat \"$last\"); do "
            "echo \"[GNUPG:] ENC_TO $id 1 0\"; done;;\n"
            "esac\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const QString store = QDir(tmp.path()).filePath(QStringLiteral("store"));
  QVERIFY(QDir().mkpath(store + QStringLiteral("/team")));
  const auto write = [&store](const QString &name, const QString &text) {
    QFile f(QDir(store).filePath(name));
    return f.open(QIODevice::WriteOnly) && f.write(text.toUtf8() + '\n') > 0;
  };
  QVERIFY(write(QStringLiteral(".gpg-id"), a));
  QVERIFY(write(QStringLiteral("own.gpg"), a));
  QVERIFY(write(QStringLiteral("team/.gpg-id"), a + QLatin1Char('\n') + b));
  QVERIFY(write(QStringLiteral("team/shared.gpg"), a + QLatin1Char(' ') + b));
  QVERIFY(write(QStringLiteral("team/planted.gpg"), a));

  AppSettings settings = m_settings;
  settings.gpgExecutable = gpg;
  settings.passStore = store + QLatin1Char('/');
  RealPass pass;
  pass.init(settings);
  pass.updateEnv();
  UserInfo ua;
  ua.key_id = a;
  ua.enabled = true;
  UserInfo ub;
  ub.key_id = b;
  ub.enabled = true;

  // Saving team/'s recipients unchanged: the planted copy would gain B.
  QCOMPARE(
      pass.entriesInitWouldWiden(QStringLiteral("team"), {ua, ub}),
      QStringList{QDir(store).filePath(QStringLiteral("team/planted.gpg"))});
  // Adding B at the top gives own.gpg to B, as adding someone means; team/
  // keeps its own list, under which the planted copy still gains B.
  QCOMPARE(
      pass.entriesInitWouldWiden(QString(), {ua, ub}),
      QStringList{QDir(store).filePath(QStringLiteral("team/planted.gpg"))});
  // Moving an entry onto the name team/ has: pass would enter the folder
  // and re-encrypt it, the planted copy with it. That move is refused, so
  // there is nothing to ask about.
  QVERIFY(pass.entriesMoveWouldWiden(QDir(store).filePath("own.gpg"),
                                     QDir(store).filePath("team"))
              .isEmpty());
  // Moved to a path of its own in team/, pass re-encrypts that entry alone:
  // the planted copy beside it gains nobody.
  QVERIFY(pass.entriesMoveWouldWiden(QDir(store).filePath("own.gpg"),
                                     QDir(store).filePath("team/own.gpg"))
              .isEmpty());
  // Renaming team/ re-encrypts the folder itself: the planted copy in it
  // would gain B under team/'s own list, which moves along.
  QCOMPARE(
      pass.entriesMoveWouldWiden(QDir(store).filePath("team"),
                                 QDir(store).filePath("team2")),
      QStringList{QDir(store).filePath(QStringLiteral("team/planted.gpg"))});
  // Where a folder of that name exists, pass would merge the moved folder
  // into it. That move is refused, named by the folder it goes into or by
  // the path in it, so there is nothing to ask about.
  QVERIFY(QDir().mkpath(store + QStringLiteral("/from/f")));
  QVERIFY(QDir().mkpath(store + QStringLiteral("/to/f/x.gpg")));
  QVERIFY(write(QStringLiteral("from/.gpg-id"), a + QLatin1Char('\n') + b));
  QVERIFY(write(QStringLiteral("from/f/planted.gpg"), a));
  QVERIFY(write(QStringLiteral("to/.gpg-id"), a + QLatin1Char('\n') + b));
  QVERIFY(write(QStringLiteral("to/f/x.gpg/.gpg-id"), a));
  QVERIFY(pass.entriesMoveWouldWiden(QDir(store).filePath("from/f"),
                                     QDir(store).filePath("to"))
              .isEmpty());
  QVERIFY(pass.entriesMoveWouldWiden(QDir(store).filePath("from/f"),
                                     QDir(store).filePath("to/f"))
              .isEmpty());
  // Under a name nothing has there, the folder's entries get the list they
  // land under, to/'s: the planted copy would gain B.
  QCOMPARE(
      pass.entriesMoveWouldWiden(QDir(store).filePath("from/f"),
                                 QDir(store).filePath("to/g")),
      QStringList{QDir(store).filePath(QStringLiteral("from/f/planted.gpg"))});
  // An entry whose recipients gpg cannot list is asked about.
  QVERIFY(QDir().mkpath(store + QStringLiteral("/odd")));
  QVERIFY(write(QStringLiteral("odd/.gpg-id"), a));
  QVERIFY(write(QStringLiteral("odd/blank.gpg"), QString()));
  QCOMPARE(pass.entriesInitWouldWiden(QStringLiteral("odd"), {ua}),
           QStringList{QDir(store).filePath(QStringLiteral("odd/blank.gpg"))});
  // Renaming an entry in place re-encrypts no folder.
  QVERIFY(pass.entriesMoveWouldWiden(QDir(store).filePath("own.gpg"),
                                     QDir(store).filePath("renamed"))
              .isEmpty());
#endif
}

/**
 * @brief The recipient probe hands an address to gpg as the backend's
 *        encryption will: exactly (`<address>`) for the native backend, as
 *        written for pass, which passes the lines itself (Henk on #2401,
 *        scan finding ANT-2026-989BJN2S).
 */
void tst_realpass::theProbeHandsAddressesAsTheBackendEncrypts() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString log = QDir(tmp.path()).filePath(QStringLiteral("argv"));
  const QString gpg = QDir(tmp.path()).filePath(QStringLiteral("gpg"));
  {
    QFile f(gpg);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(
        QByteArray("#!/bin/sh\nfor a in \"$@\"; do echo \"$a\"; done >> '") +
        log.toUtf8() + "'\nexit 1\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  AppSettings settings = m_settings;
  settings.gpgExecutable = gpg;
  const auto probedAs = [&log](Pass &pass) {
    QFile::remove(log);
    pass.encryptionReaches({QStringLiteral("bob@example.com")});
    QFile f(log);
    if (!f.open(QIODevice::ReadOnly)) {
      return QString();
    }
    const QStringList argv =
        QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
    const int r = argv.indexOf(QStringLiteral("-r"));
    return r < 0 ? QString() : argv.value(r + 1);
  };
  ImitatePass native;
  native.init(settings);
  QCOMPARE(probedAs(native), QStringLiteral("<bob@example.com>"));
  RealPass pass;
  pass.init(settings);
  QCOMPARE(probedAs(pass), QStringLiteral("bob@example.com"));
#endif
}

/**
 * @brief Pass::encryptionConsiders() reads gpg's KEY_CONSIDERED status
 *        lines: fingerprints of 40 and of 64 digits, whatever flags follow,
 *        each key once, in upper case; nothing else on stdout counts. A gpg
 *        that fails gives nothing, one that names no key an empty list.
 */
void tst_realpass::theProbeReadsTheKeysGpgNames() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString v4 = QStringLiteral("13A47CCE2B3DA3AC340A274A31850CF72D9CDDE9");
  const QString v5 = QStringLiteral("ab12").repeated(16);
  const QString unusable =
      QStringLiteral("4EF2550F79F4E9E68B09F71D693A0AF3FA364E76");
  const auto fakeGpg = [&tmp](const QString &name, const QByteArray &body) {
    const QString path = QDir(tmp.path()).filePath(name);
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
      return QString();
    }
    f.write("#!/bin/sh\ncat >/dev/null\n" + body);
    f.close();
    f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner);
    return path;
  };
  AppSettings settings = m_settings;
  ImitatePass pass;

  settings.gpgExecutable =
      fakeGpg(QStringLiteral("gpg-names"),
              "printf '[GNUPG:] KEY_CONSIDERED " + v5.toLatin1() +
                  " 0\\n'\n"
                  "printf '[GNUPG:] KEY_CONSIDERED " +
                  v4.toLatin1() +
                  " 2\\r\\n'\n"
                  "printf '[GNUPG:] KEY_CONSIDERED " +
                  v4.toLatin1() +
                  " 0\\n'\n"
                  "printf 'gpg: [GNUPG:] KEY_CONSIDERED " +
                  QByteArray(40, 'C') +
                  " 0\\n'\n"
                  "printf '[GNUPG:] KEY_CONSIDERED 31850CF72D9CDDE9 0\\n'\n"
                  "printf '[GNUPG:] KEY_CONSIDERED " +
                  QByteArray(41, 'D') +
                  " 0\\n'\n"
                  "printf '[GNUPG:] KEY_CONSIDERED " +
                  unusable.toLatin1() +
                  " 3\\n'\n"
                  "printf '[GNUPG:] BEGIN_ENCRYPTION 0 9 2\\n'\n"
                  "exit 0\n");
  QVERIFY(!settings.gpgExecutable.isEmpty());
  pass.init(settings);
  QCOMPARE(pass.encryptionConsiders(QStringLiteral("someone")),
           std::optional<QStringList>({v5.toUpper(), v4, unusable}));

  settings.gpgExecutable =
      fakeGpg(QStringLiteral("gpg-silent"),
              "printf '[GNUPG:] BEGIN_ENCRYPTION 0 9 2\\n'\nexit 0\n");
  pass.init(settings);
  QCOMPARE(pass.encryptionConsiders(QStringLiteral("someone")),
           std::optional<QStringList>(QStringList{}));

  settings.gpgExecutable = fakeGpg(QStringLiteral("gpg-refusing"),
                                   "printf '[GNUPG:] KEY_CONSIDERED " +
                                       v4.toLatin1() + " 0\\n'\nexit 2\n");
  pass.init(settings);
  QVERIFY(!pass.encryptionConsiders(QStringLiteral("someone")).has_value());
#endif
}

/**
 * @brief A git status that does not finish (here: one that prints more than
 *        the Executor takes in, which stops it with no output) is not taken
 *        as a clean index: the insert is refused, and pass never runs. Read
 *        as "nothing staged", pass would have committed whatever was staged
 *        (scan ANT-2026-VQGRD45V).
 */
void tst_realpass::anUnfinishedGitStatusRefusesTheInsert() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the pass stand-in");
#else
  const QString calls =
      QDir(m_dir.path()).filePath(QStringLiteral("calls-status.log"));
  const QString gitPass =
      QDir(m_dir.path()).filePath(QStringLiteral("pass-git-status"));
  {
    QFile f(gitPass);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\n");
    f.write(
        QStringLiteral("printf '%s\\n' \"$*\" >> '%1'\n").arg(calls).toUtf8());
    f.write("case \" $* \" in *\" status \"*) dd if=/dev/zero bs=1048576 "
            "count=70 2>/dev/null | tr '\\000' x; exit 0;; esac\n");
    f.write("cat > /dev/null\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const auto cleanup = qScopeGuard([&] {
    QFile::remove(gitPass);
    QFile::remove(calls);
  });
  AppSettings withGit = m_settings;
  withGit.useGit = true;
  withGit.passExecutable = gitPass;
  RealPass pass;
  pass.init(withGit);
  pass.updateEnv();
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  pass.Insert(QStringLiteral("entry"), QStringLiteral("v"), false);
  QVERIFY(criticalSpy.count() == 1 || criticalSpy.wait(10000));
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Changes Git has not recorded"));
  QCOMPARE(errorSpy.count(), 1);
  QTest::qWait(200);
  QFile log(calls);
  QVERIFY(log.open(QIODevice::ReadOnly));
  const QByteArray ran = log.readAll();
  QVERIFY2(ran.contains("status"), ran.constData());
  QVERIFY2(!ran.contains("insert"), "pass must not have run the insert");
#endif
}

/**
 * @brief The other git listings the pass backend reads, when they do not
 *        finish (here: more than the Executor takes in): the ignored files
 *        a move takes along refuse the move, and the status after an insert
 *        is reported as unknown instead of "all recorded" (scan
 *        ANT-2026-VQGRD45V).
 */
void tst_realpass::unfinishedIgnoredListingsAreNotTakenAsNone() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the pass stand-in");
#else
  const QString calls =
      QDir(m_dir.path()).filePath(QStringLiteral("calls-ignored.log"));
  const QString gitPass =
      QDir(m_dir.path()).filePath(QStringLiteral("pass-git-ignored"));
  {
    QFile f(gitPass);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\n");
    f.write(
        QStringLiteral("printf '%s\\n' \"$*\" >> '%1'\n").arg(calls).toUtf8());
    f.write("flood() { dd if=/dev/zero bs=1048576 count=70 2>/dev/null | "
            "tr '\\000' x; exit 0; }\n"
            "case \" $* \" in *\" ls-files \"*) flood;; "
            "*\" status \"*\" --ignored \"*) flood;; esac\n");
    f.write("cat > /dev/null\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const QString folder = m_store + QStringLiteral("moving");
  QVERIFY(QDir().mkpath(folder));
  const auto cleanup = qScopeGuard([&] {
    QFile::remove(gitPass);
    QFile::remove(calls);
    QDir(folder).removeRecursively();
  });
  AppSettings withGit = m_settings;
  withGit.useGit = true;
  withGit.passExecutable = gitPass;
  RealPass pass;
  pass.init(withGit);
  pass.updateEnv();
  QSignalSpy criticalSpy(&pass, &Pass::critical);

  pass.Move(folder, m_store + QStringLiteral("moved"), false);
  QVERIFY(criticalSpy.count() == 1 || criticalSpy.wait(10000));
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Ignored files would be committed"));
  {
    QFile log(calls);
    QVERIFY(log.open(QIODevice::ReadOnly));
    const QByteArray ran = log.readAll();
    QVERIFY2(ran.contains("ls-files"), ran.constData());
    QVERIFY2(!ran.contains("\nmv "), "pass must not have run the move");
  }

  criticalSpy.clear();
  QSignalSpy inserted(&pass, &Pass::finishedInsert);
  pass.Insert(QStringLiteral("entry"), QStringLiteral("v"), false);
  QVERIFY(criticalSpy.count() == 1 || criticalSpy.wait(10000));
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Changes Git has not recorded"));
  QVERIFY2(criticalSpy.first().at(1).toString().contains(
               QStringLiteral("git status")),
           qPrintable(criticalSpy.first().at(1).toString()));
#endif
}

/**
 * @brief pass commits and pushes whatever lies in the folder it moves, and
 *        the whole index besides: a move is refused while Git has not
 *        recorded changes there (untracked files) or anywhere staged (a
 *        modification, a rename). Changes only in the work tree elsewhere do
 *        not go along and are not named; a rename's old name is not taken
 *        for a change of its own; past ten lines the rest are counted; and
 *        the files a file manager writes by itself get the .gitignore lines
 *        that keep them out.
 */
void tst_realpass::moveIsRefusedOverChangesGitHasNotRecorded() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the pass stand-in");
#else
  if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty()) {
    QSKIP("git is not installed");
  }
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  AppSettings settings;
  QString log;
  QVERIFY(makeGitStore(tmp.path(), &settings, &log));
  const QString store = settings.passStore;
  for (const char *name :
       {"team/a.gpg", "other.gpg", "gone.gpg", "loose.gpg"}) {
    QVERIFY(writeFile(store + QString::fromLatin1(name)));
  }
  QVERIFY(commitAll(store));
  // Untracked in the folder that moves: two a file manager writes, and
  // eleven more.
  QVERIFY(writeFile(store + QStringLiteral("team/.DS_Store")));
  QVERIFY(writeFile(store + QStringLiteral("team/Thumbs.db")));
  for (int i = 0; i < 11; ++i) {
    QVERIFY(writeFile(
        store + QStringLiteral("team/note%1.txt").arg(i, 2, 10, QChar('0'))));
  }
  // Staged elsewhere: a modification and a rename. Only in the work tree:
  // a modification that a commit leaves behind.
  QVERIFY(writeFile(store + QStringLiteral("other.gpg"), "changed\n"));
  QVERIFY(runGit(store, {QStringLiteral("add"), QStringLiteral("other.gpg")}));
  QVERIFY(runGit(store, {QStringLiteral("mv"), QStringLiteral("gone.gpg"),
                         QStringLiteral("renamed.gpg")}));
  QVERIFY(writeFile(store + QStringLiteral("loose.gpg"), "changed\n"));

  RealPass pass;
  pass.init(settings);
  pass.updateEnv();
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  pass.Move(store + QStringLiteral("team"), store + QStringLiteral("moved"),
            false);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(errorSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Changes Git has not recorded"));
  const QString why = criticalSpy.first().at(1).toString();
  for (const QString &named :
       {QStringLiteral("?? team/.DS_Store"),
        QStringLiteral("?? team/Thumbs.db"), QStringLiteral("and 5 more"),
        QStringLiteral(".gitignore:\n.DS_Store\nThumbs.db")}) {
    QVERIFY2(why.contains(named),
             qPrintable(named + QStringLiteral(" in: ") + why));
  }
  // The staged lines come after the folder's thirteen, among the counted
  // ones; neither the work-tree change nor the rename's old name is one.
  QVERIFY2(!why.contains(QStringLiteral("loose.gpg")), qPrintable(why));
  QVERIFY2(!why.contains(QStringLiteral("gone.gpg")), qPrintable(why));
  QVERIFY2(!QFile::exists(log), "pass must not run");

  // Recorded, the folder moves; the work-tree change elsewhere does not
  // stop it.
  QVERIFY(runGit(store, {QStringLiteral("add"), QStringLiteral("team"),
                         QStringLiteral("other.gpg")}));
  QVERIFY(runGit(store, {QStringLiteral("commit"), QStringLiteral("-q"),
                         QStringLiteral("-m"), QStringLiteral("record")}));
  pass.Move(store + QStringLiteral("team"), store + QStringLiteral("moved"),
            false);
  QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(log), 15000);
  QCOMPARE(criticalSpy.count(), 1);
#endif
}

/**
 * @brief A folder may hold a Git repository of its own, which pass commits
 *        in and the store's status does not look into: its changes are
 *        asked of that repository, named from the store, and the lines
 *        that keep a file manager's files out go into that repository's
 *        own .gitignore.
 */
void tst_realpass::unrecordedChangesNameTheGitignoreOfTheirOwnRepository() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the pass stand-in");
#else
  if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty()) {
    QSKIP("git is not installed");
  }
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  AppSettings settings;
  QString log;
  QVERIFY(makeGitStore(tmp.path(), &settings, &log));
  const QString store = settings.passStore;
  QVERIFY(writeFile(store + QStringLiteral(".gitignore"), "team/sub/\n"));
  QVERIFY(writeFile(store + QStringLiteral("team/a.gpg")));
  QVERIFY(commitAll(store));
  const QString sub = store + QStringLiteral("team/sub");
  QVERIFY(initRepository(sub));
  QVERIFY(writeFile(sub + QStringLiteral("/inner/x.gpg")));
  QVERIFY(commitAll(sub));
  QVERIFY(writeFile(sub + QStringLiteral("/inner/.directory")));
  QVERIFY(writeFile(sub + QStringLiteral("/inner/desktop.ini")));

  RealPass pass;
  pass.init(settings);
  pass.updateEnv();
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  pass.Move(sub + QStringLiteral("/inner"), sub + QStringLiteral("/moved"),
            false);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Changes Git has not recorded"));
  const QString why = criticalSpy.first().at(1).toString();
  for (const QString &named :
       {QStringLiteral("?? team/sub/inner/.directory"),
        QStringLiteral("?? team/sub/inner/desktop.ini"),
        QStringLiteral("team/sub/.gitignore:\ndesktop.ini\n.directory")}) {
    QVERIFY2(why.contains(named),
             qPrintable(named + QStringLiteral(" in: ") + why));
  }
  QVERIFY2(!QFile::exists(log), "pass must not run");
#endif
}

/**
 * @brief pass saves an entry that Git ignores but cannot commit it: the
 *        insert says so (it is not pushed, and a pull may overwrite it),
 *        while an entry Git committed is not reported.
 */
void tst_realpass::insertSaysWhenGitIgnoresTheNewEntry() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the pass stand-in");
#else
  if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty()) {
    QSKIP("git is not installed");
  }
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  AppSettings settings;
  QString log;
  QVERIFY(makeGitStore(tmp.path(), &settings, &log));
  const QString store = settings.passStore;
  QVERIFY(writeFile(store + QStringLiteral(".gitignore"), "secret.gpg\n"));
  QVERIFY(commitAll(store));

  RealPass pass;
  pass.init(settings);
  pass.updateEnv();
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy insertedSpy(&pass, &Pass::finishedInsert);
  pass.Insert(QStringLiteral("plain"), QStringLiteral("v"), false);
  QTRY_COMPARE_WITH_TIMEOUT(insertedSpy.count(), 1, 15000);
  QCOMPARE(criticalSpy.count(), 0);
  QVERIFY(QFile::exists(store + QStringLiteral("plain.gpg")));

  pass.Insert(QStringLiteral("secret"), QStringLiteral("v"), false);
  QTRY_COMPARE_WITH_TIMEOUT(insertedSpy.count(), 2, 15000);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Saved, not committed"));
  QVERIFY2(criticalSpy.first().at(1).toString().contains(
               QStringLiteral("!! secret.gpg")),
           qPrintable(criticalSpy.first().at(1).toString()));
#endif
}

/**
 * @brief A rule that ignores a file in a folder by its place does not
 *        follow the folder when it moves, and pass would commit and push
 *        the file where it lands: refused, naming old and new place. Not
 *        refused are the files pass writes itself (entries, lists), files a
 *        rule inside the folder ignores (it goes along), and files Git also
 *        ignores where they land.
 */
void tst_realpass::moveRefusesIgnoredFilesThatWouldBeCommittedWhereTheyLand() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the pass stand-in");
#else
  if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty()) {
    QSKIP("git is not installed");
  }
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  AppSettings settings;
  QString log;
  QVERIFY(makeGitStore(tmp.path(), &settings, &log));
  const QString store = settings.passStore;
  QVERIFY(writeFile(store + QStringLiteral(".gitignore"),
                    "team/cache.txt\nteam/old.gpg\nkept/cache.txt\n"));
  QVERIFY(writeFile(store + QStringLiteral("team/a.gpg")));
  QVERIFY(writeFile(store + QStringLiteral("team2/a.gpg")));
  QVERIFY(writeFile(store + QStringLiteral("team2/.gitignore"), "*.log\n"));
  QVERIFY(commitAll(store));
  QVERIFY(writeFile(store + QStringLiteral("team/cache.txt")));
  QVERIFY(writeFile(store + QStringLiteral("team/old.gpg")));
  QVERIFY(writeFile(store + QStringLiteral("team2/debug.log")));

  RealPass pass;
  pass.init(settings);
  pass.updateEnv();
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  pass.Move(store + QStringLiteral("team"), store + QStringLiteral("moved"),
            false);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(errorSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Ignored files would be committed"));
  const QString why = criticalSpy.first().at(1).toString();
  QVERIFY2(why.contains(QStringLiteral("team/cache.txt > moved/cache.txt")),
           qPrintable(why));
  QVERIFY2(!why.contains(QStringLiteral("old.gpg")), qPrintable(why));
  QVERIFY2(!QFile::exists(log), "pass must not run");

  // Ignored where it lands too: moved.
  pass.Move(store + QStringLiteral("team"), store + QStringLiteral("kept"),
            false);
  // The rule inside team2 goes along with it: moved.
  pass.Move(store + QStringLiteral("team2"), store + QStringLiteral("moved2"),
            false);
  const auto calls = [&log] {
    QFile f(log);
    return f.open(QIODevice::ReadOnly | QIODevice::Text)
               ? QString::fromUtf8(f.readAll())
               : QString();
  };
  QTRY_COMPARE_WITH_TIMEOUT(calls(),
                            QStringLiteral("mv -- team/ kept\n"
                                           "mv -- team2/ moved2\n"),
                            15000);
  QCOMPARE(criticalSpy.count(), 1);
#endif
}

/**
 * @brief A `pass rm` that exits 0 while Git recorded nothing (pass exits 0
 *        whatever its `git rm` and commit did) is reported: the entry is
 *        gone here, and a pull or a teammate's copy still has it (scan
 *        finding ANT-2026-V9DS85ER). A removal Git did record says nothing.
 */
void tst_realpass::removeSaysWhenGitDidNotRecordIt() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the pass stand-in");
#else
  if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty()) {
    QSKIP("git is not installed");
  }
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  AppSettings settings;
  QString log;
  QVERIFY(makeGitStore(tmp.path(), &settings, &log));
  const QString store = settings.passStore;
  QVERIFY(writeFile(store + QStringLiteral("team/a.gpg")));
  QVERIFY(writeFile(store + QStringLiteral("team/b.gpg")));
  QVERIFY(writeFile(store + QStringLiteral("old/c.gpg")));
  QVERIFY(commitAll(store));

  RealPass pass;
  pass.init(settings);
  pass.updateEnv();
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy removeSpy(&pass, &Pass::finishedRemove);

  // Recorded: nothing to say.
  pass.Remove(QStringLiteral("team/a"), false);
  QTRY_COMPARE_WITH_TIMEOUT(removeSpy.count(), 1, 15000);
  QVERIFY(!QFile::exists(store + QStringLiteral("team/a.gpg")));
  QCOMPARE(criticalSpy.count(), 0);

  // From here the stand-in removes the files and leaves Git out.
  QVERIFY(writeFile(QDir(tmp.path()).filePath("rm-without-git")));
  pass.Remove(QStringLiteral("team/b"), false);
  QTRY_COMPARE_WITH_TIMEOUT(removeSpy.count(), 2, 15000);
  QVERIFY(!QFile::exists(store + QStringLiteral("team/b.gpg")));
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.last().at(0).toString(),
           QStringLiteral("Deleted, not committed"));
  QVERIFY2(criticalSpy.last().at(1).toString().contains(
               QStringLiteral(" D team/b.gpg")),
           qPrintable(criticalSpy.last().at(1).toString()));

  // A folder: each entry it held is named.
  pass.Remove(QStringLiteral("old/"), true);
  QTRY_COMPARE_WITH_TIMEOUT(removeSpy.count(), 3, 15000);
  QCOMPARE(criticalSpy.count(), 2);
  QVERIFY2(criticalSpy.last().at(1).toString().contains(
               QStringLiteral(" D old/c.gpg")),
           qPrintable(criticalSpy.last().at(1).toString()));
#endif
}

/**
 * @brief pass init commits and pushes what lies in the folder it writes the
 *        list for: refused while Git has not recorded a file there. Once it
 *        has, pass runs; an entry there that Git ignores is re-encrypted
 *        but not committed, and the finished init says so. Files Git
 *        ignores do not stop the init.
 */
void tst_realpass::
    initWithGitIsRefusedOverUnrecordedChangesAndReportsIgnoredEntries() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as the pass stand-in");
#else
  if (QStandardPaths::findExecutable(QStringLiteral("git")).isEmpty()) {
    QSKIP("git is not installed");
  }
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  AppSettings settings;
  QString log;
  QVERIFY(makeGitStore(tmp.path(), &settings, &log));
  const QString store = settings.passStore;
  QVERIFY(writeFile(store + QStringLiteral(".gitignore"), "team/stale.gpg\n"));
  QVERIFY(writeFile(store + QStringLiteral("team/a.gpg")));
  QVERIFY(commitAll(store));
  QVERIFY(writeFile(store + QStringLiteral("team/stale.gpg")));
  QVERIFY(writeFile(store + QStringLiteral("team/notes.txt")));

  RealPass pass;
  pass.init(settings);
  pass.updateEnv();
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy initSpy(&pass, &Pass::finishedInit);
  pass.Init(QStringLiteral("team"), {});
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Changes Git has not recorded"));
  const QString why = criticalSpy.first().at(1).toString();
  QVERIFY2(why.contains(QStringLiteral("?? team/notes.txt")), qPrintable(why));
  QVERIFY2(!why.contains(QStringLiteral("stale.gpg")), qPrintable(why));
  QVERIFY2(!QFile::exists(log), "pass must not run");

  QVERIFY(commitAll(store));
  pass.Init(QStringLiteral("team"), {});
  QTRY_COMPARE_WITH_TIMEOUT(initSpy.count(), 1, 15000);
  QCOMPARE(criticalSpy.count(), 2);
  QCOMPARE(criticalSpy.last().at(0).toString(),
           QStringLiteral("Saved, not committed"));
  QVERIFY2(criticalSpy.last().at(1).toString().contains(
               QStringLiteral("!! team/stale.gpg")),
           qPrintable(criticalSpy.last().at(1).toString()));
  QFile f(log);
  QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
  QCOMPARE(QString::fromUtf8(f.readAll()),
           QStringLiteral("init --path=team\n"));
#endif
}

QTEST_MAIN(tst_realpass)
#include "tst_realpass.moc"
