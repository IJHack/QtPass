// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @brief Tests for the gpg argv ImitatePass builds when it encrypts.
 *
 * No real gpg is needed: a recording fake gpg logs every argv it receives and
 * behaves just enough like gpg for Insert() and reencryptSingleFile() to
 * succeed. Every encrypt call must carry --no-encrypt-to (and
 * --compress-algo=none, as pass(1) does) so a user's gpg.conf cannot add a
 * recipient that the .gpg-id does not list.
 */

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTextStream>
#include <QtTest>
#ifndef Q_OS_WIN
#include <unistd.h>
#endif

#include "../../../src/imitatepass.h"
#include "../testsettings.h"

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

class tst_imitatepass : public QObject {
  Q_OBJECT

  /// Create @p count dummy `.gpg` files plus a `.gpg-id` in @p storeDir.
  static bool populateStore(const QString &storeDir, int count) {
    QFile gpgId(QDir(storeDir).filePath(QStringLiteral(".gpg-id")));
    if (!gpgId.open(QIODevice::WriteOnly | QIODevice::Text))
      return false;
    if (gpgId.write("0123456789ABCDEF\n") <= 0)
      return false;
    gpgId.close();
    for (int i = 0; i < count; ++i) {
      QFile f(QDir(storeDir).filePath(QStringLiteral("entry%1.gpg").arg(i)));
      if (!f.open(QIODevice::WriteOnly))
        return false;
      if (f.write("not really encrypted") <= 0)
        return false;
    }
    return true;
  }

  static AppSettings settingsFor(const QString &storeDir, const QString &gpg) {
    AppSettings s;
    s.passStore = QDir::cleanPath(storeDir) + QLatin1Char('/');
    s.gpgExecutable = gpg;
    s.useGit = false;
    s.addGPGId = false;
    return s;
  }

  /// Write a fake gpg that appends every argv it receives (one call per line,
  /// arguments space-separated) to @p logPath and then behaves just enough
  /// like gpg for Insert() and reencryptSingleFile() to succeed: decrypts
  /// (-d) print a fixed plaintext, encrypts (-eq) write a dummy ciphertext to
  /// the --output path, and a --list-only names one fixed key, so every
  /// ciphertext reads as encrypted to the same reader. Returns the script
  /// path, or an empty string.
  static QString writeRecordingGpg(const QString &dir, const QString &logPath) {
    const QString script = QDir(dir).filePath(QStringLiteral("record-gpg.sh"));
    QFile f(script);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
      return {};
    QTextStream out(&f);
    out << "#!/bin/sh\n"
        << "printf '%s\\n' \"$*\" >> '" << logPath << "'\n"
        << "mode=''; outfile=''; prev=''\n"
        << "for a in \"$@\"; do\n"
        << "  case \"$a\" in -d) mode=decrypt;; -eq) mode=encrypt;;\n"
        << "    --list-only) mode=list;; esac\n"
        << "  [ \"$prev\" = '--output' ] && outfile=\"$a\"\n"
        << "  prev=\"$a\"\n"
        << "done\n"
        << "case \"$mode\" in\n"
        << "  list) echo '[GNUPG:] ENC_TO AAAAAAAAAAAAAAAA 1 0';;\n"
        << "  decrypt) printf 'plaintext\\n';;\n"
        << "  encrypt) cat >/dev/null; printf 'ciphertext\\n' > "
           "\"$outfile\";;\n"
        << "esac\n"
        << "exit 0\n";
    out.flush();
    f.close();
    if (!QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                           QFile::ExeOwner))
      return {};
    return script;
  }

  /// Every logged gpg call, one QStringList of arguments per call.
  static QList<QStringList> loggedCalls(const QString &logPath) {
    QList<QStringList> calls;
    QFile f(logPath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
      return calls;
    for (const QString &line :
         QString::fromUtf8(f.readAll()).split(QLatin1Char('\n')))
      if (!line.isEmpty())
        calls << line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    return calls;
  }

  /// The bytes of @p path, or an empty array when it cannot be read.
  static QByteArray contentsOf(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
      return {};
    return f.readAll();
  }

  /// Only the encrypt (-eq) calls out of @p calls.
  static QList<QStringList> encryptCalls(const QList<QStringList> &calls) {
    QList<QStringList> out;
    for (const QStringList &c : calls)
      if (c.contains(QStringLiteral("-eq")))
        out << c;
    return out;
  }

private Q_SLOTS:
  void initTestCase();
  void insertEncryptArgvCarriesNoEncryptTo();
  void reencryptEncryptArgvCarriesNoEncryptTo();
  void everyDecryptionCapsItsOutput();
  void removeWithoutGitReportsWhatItCannotRemove();
  void removeFolderGitDoesNotKnowWithGitOn();
  void removeIsRefusedWhileAPullIsInFlight();
  void moveWithoutGitReportsAFailedMove();
  void aFailedForcedMoveWithoutGitKeepsTheDestination();
  void moveAndCopyCleanDotDotBeforeTheyLook();
  void verifyChecksBoundedCopiesWithBatch();
  void verifyRefusesACommitOrTagObject();
  void aFingerprintHeldByTwoKeysIsNotEncryptedTo();
  void aKeyringThatCannotBeListedRefusesTheSave();
  void theSaveChecksTheKeyringItEncryptsWith();
  void reencryptChecksReadersInAnyLanguage();
  void reencryptTakesARotatedSubkeyForTheSameReader();
  void editNamesWhomTheListWouldAdd();
  void editQuestionAsksTheKeyringTheSaveUses();
  void editQuestionFindsAnEntryNamedWithAColon();
  void blockingGitRunsRefuseAPushedBareRepository();
  void aBareAddressIsMatchedExactly();
  void aRevokedOrTwiceHeldSigningKeyVouchesForNothing();
};

void tst_imitatepass::initTestCase() { isolateTestSettings(); }

/**
 * @brief Insert() must encrypt with --no-encrypt-to (and --compress-algo=none,
 * as pass does): without it a `encrypt-to` line in gpg.conf silently adds a
 * recipient the .gpg-id never listed. Negative check: the flag is present on
 * the encrypt argv; positive check: the recipient from .gpg-id is still
 * passed and the insert completes.
 */
void tst_imitatepass::insertEncryptArgvCarriesNoEncryptTo() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a recording fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY2(!fakeGpg.isEmpty(), "failed to write the recording fake gpg");

  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);

  pass.Insert(QDir(storeDir.path()).filePath("entry"),
              QStringLiteral("secret\n"), false);
  QVERIFY2(insertSpy.count() > 0 || insertSpy.wait(15000),
           "finishedInsert must be emitted when gpg exits 0");
  QCOMPARE(errorSpy.count(), 0);

  const QList<QStringList> enc = encryptCalls(loggedCalls(logPath));
  QCOMPARE(enc.size(), 1);
  const QStringList &argv = enc.first();
  QVERIFY2(argv.contains(QStringLiteral("--no-encrypt-to")),
           qPrintable(QStringLiteral("encrypt argv lacks --no-encrypt-to: %1")
                          .arg(argv.join(' '))));
  QVERIFY2(argv.contains(QStringLiteral("--compress-algo=none")),
           qPrintable(QStringLiteral("encrypt argv lacks --compress-algo=none: "
                                     "%1")
                          .arg(argv.join(' '))));
  // The .gpg-id recipient is still the one (and only) -r.
  QCOMPARE(argv.count(QStringLiteral("-r")), 1);
  const int r = argv.indexOf(QStringLiteral("-r"));
  QCOMPARE(argv.value(r + 1), QStringLiteral("0123456789ABCDEF"));
  // --no-encrypt-to must be an option, i.e. precede the "-" stdin marker.
  QVERIFY(argv.indexOf(QStringLiteral("--no-encrypt-to")) <
          argv.lastIndexOf(QStringLiteral("-")));
#endif
}

/**
 * @brief Every gpg decryption ImitatePass runs carries --max-output: a small
 * compressed entry in a shared store cannot decompress into all of
 * QtPass's memory, whether shown or re-encrypted (decrypt, then the check
 * that the new ciphertext holds the same plaintext).
 */
void tst_imitatepass::everyDecryptionCapsItsOutput() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a recording fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY2(!fakeGpg.isEmpty(), "failed to write the recording fake gpg");

  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  pass.Show(QStringLiteral("/entry0"));
  QVERIFY(showSpy.count() > 0 || showSpy.wait(15000));
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(storeDir.path());
  QVERIFY(endSpy.count() > 0 || endSpy.wait(30000));

  const QString limit = QString::number(Pass::kMaxPlaintextBytes);
  int decryptions = 0;
  for (const QStringList &argv : loggedCalls(logPath)) {
    if (!argv.contains(QStringLiteral("-d"))) {
      continue;
    }
    ++decryptions;
    const int at = argv.indexOf(QStringLiteral("--max-output"));
    QVERIFY2(at >= 0 && argv.value(at + 1) == limit,
             qPrintable(QStringLiteral("decryption without --max-output %1: %2")
                            .arg(limit, argv.join(' '))));
  }
  // Show, the re-encryption's decrypt, and its check of the new file.
  QVERIFY2(decryptions >= 3, qPrintable(QString::number(decryptions)));
#endif
}

/**
 * @brief The per-file re-encryption in reencryptPath() is the second place
 * QtPass encrypts; it must carry the same flags. (The decrypt (-d) calls
 * around it carry --max-output; everyDecryptionCapsItsOutput checks those.)
 */
void tst_imitatepass::reencryptEncryptArgvCarriesNoEncryptTo() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a recording fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const int fileCount = 2;
  QVERIFY(populateStore(storeDir.path(), fileCount));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY2(!fakeGpg.isEmpty(), "failed to write the recording fake gpg");

  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy statusSpy(&pass, &Pass::statusMsg);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);

  pass.reencryptPath(storeDir.path()); // synchronous (executeBlocking)
  QVERIFY2(endSpy.count() > 0 || endSpy.wait(30000),
           "endReencryptPath must close the run");

  // Positive: with a cooperating gpg every file is re-encrypted, none fails.
  QStringList criticals;
  for (const QList<QVariant> &args : criticalSpy)
    criticals << args.value(1).toString();
  QVERIFY2(criticals.isEmpty(),
           qPrintable(criticals.join(QStringLiteral(" | "))));
  QVERIFY(!statusSpy.isEmpty());
  const QString lastStatus = statusSpy.last().value(0).toString();
  QVERIFY2(lastStatus.contains(
               QStringLiteral("%1 files re-encrypted").arg(fileCount)),
           qPrintable(lastStatus));

  // The entries' encryptions, not the throwaway probe of each list that
  // tells who would gain an entry.
  QList<QStringList> enc;
  for (const QStringList &call : encryptCalls(loggedCalls(logPath))) {
    if (!call.join(QLatin1Char(' ')).contains(QStringLiteral("probe.gpg"))) {
      enc << call;
    }
  }
  QCOMPARE(enc.size(), fileCount);
  for (const QStringList &argv : enc) {
    QVERIFY2(argv.contains(QStringLiteral("--no-encrypt-to")),
             qPrintable(QStringLiteral("encrypt argv lacks --no-encrypt-to: %1")
                            .arg(argv.join(' '))));
    QVERIFY2(argv.contains(QStringLiteral("--compress-algo=none")),
             qPrintable(QStringLiteral("encrypt argv lacks "
                                       "--compress-algo=none: %1")
                            .arg(argv.join(' '))));
    QCOMPARE(argv.count(QStringLiteral("-r")), 1);
    const int r = argv.indexOf(QStringLiteral("-r"));
    QCOMPARE(argv.value(r + 1), QStringLiteral("0123456789ABCDEF"));
  }
#endif
}

/**
 * @brief With Git on, a folder Git holds nothing of (new and empty, or with
 *        only files never committed) is removed all the same. `git rm -rf`
 *        fails on such a folder ("pathspec did not match any files") and
 *        left it in the tree (issue 181). A probe that fails (exit 128) is
 *        no answer: the folder stays on disk and git rm is asked.
 */
void tst_imitatepass::removeFolderGitDoesNotKnowWithGitOn() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("fresh")));
  QVERIFY(root.mkpath(QStringLiteral("drafts/deeper")));
  QVERIFY(root.mkpath(QStringLiteral("unsure")));
  {
    QFile f(root.filePath(QStringLiteral("drafts/deeper/never-added.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  const QString gitLog = root.filePath("git-argv.log");
  // Logs argv; ls-files exits with the code in the file "ls-files-code".
  const QString git = root.filePath(QStringLiteral("probe-git.sh"));
  {
    QFile f(git);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(QByteArray("#!/bin/sh\nprintf '%s\\n' \"$*\" >> '") +
            gitLog.toUtf8() +
            "'\ncase \"$*\" in\n  *' ls-files '*) exit \"$(cat '" +
            root.filePath(QStringLiteral("ls-files-code")).toUtf8() +
            "')\";;\nesac\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const auto setCode = [&root](const QByteArray &code) {
    QFile f(root.filePath(QStringLiteral("ls-files-code")));
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           f.write(code) == code.size();
  };
  AppSettings s =
      settingsFor(storeDir.path(), QStringLiteral("/nonexistent/gpg"));
  s.useGit = true;
  s.gitExecutable = git;
  ImitatePass pass;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);

  // Exit 1: Git tracks nothing there.
  QVERIFY(setCode("1"));
  pass.Remove(QStringLiteral("fresh/"), true);
  pass.Remove(QStringLiteral("drafts/"), true);
  QTest::qWait(200);
  QVERIFY2(!QFileInfo::exists(root.filePath(QStringLiteral("fresh"))),
           "the empty folder must be gone");
  QVERIFY2(!QFileInfo::exists(root.filePath(QStringLiteral("drafts"))),
           "the folder of uncommitted files must be gone");
  QCOMPARE(criticalSpy.count(), 0);
  QList<QStringList> calls = loggedCalls(gitLog);
  QCOMPARE(calls.size(), 2);
  for (const QStringList &call : std::as_const(calls)) {
    QVERIFY2(call.contains(QStringLiteral("ls-files")),
             qPrintable(call.join(' ')));
  }

  // Exit 128: no answer. Not removed from disk; git rm is asked.
  QVERIFY(setCode("128"));
  QFile::remove(gitLog);
  pass.Remove(QStringLiteral("unsure/"), true);
  QTRY_VERIFY_WITH_TIMEOUT(loggedCalls(gitLog).size() >= 3, 5000);
  QVERIFY2(QFileInfo::exists(root.filePath(QStringLiteral("unsure"))),
           "a failed probe must not remove the folder from disk");
  calls = loggedCalls(gitLog);
  QVERIFY2(calls.at(0).contains(QStringLiteral("ls-files")),
           qPrintable(calls.at(0).join(' ')));
  QVERIFY2(calls.at(1).contains(QStringLiteral("rm")) &&
               calls.at(1).contains(QStringLiteral("-rf")),
           qPrintable(calls.at(1).join(' ')));
#endif
}

/**
 * @brief The native backend refuses a delete while a Git pull is queued or
 *        running, as the pass backend does: the entry stays, and Git is
 *        asked for the pull alone.
 */
void tst_imitatepass::removeIsRefusedWhileAPullIsInFlight() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QDir root(storeDir.path());
  {
    QFile f(root.filePath(QStringLiteral("entry.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  const QString gitLog = root.filePath("git-argv.log");
  const QString git = root.filePath(QStringLiteral("slow-git.sh"));
  {
    QFile f(git);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(QByteArray("#!/bin/sh\nprintf '%s\\n' \"$*\" >> '") +
            gitLog.toUtf8() +
            "'\ncase \"$*\" in\n  *pull*) sleep 1;;\nesac\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  AppSettings s =
      settingsFor(storeDir.path(), QStringLiteral("/nonexistent/gpg"));
  s.useGit = true;
  s.gitExecutable = git;
  ImitatePass pass;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);

  pass.GitPull();
  pass.Remove(QStringLiteral("entry"), false);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Update in progress"));
  QTRY_VERIFY_WITH_TIMEOUT(pass.isIdle(), 10000);
  QVERIFY2(QFileInfo::exists(root.filePath(QStringLiteral("entry.gpg"))),
           "the entry must still be there");
  const QList<QStringList> calls = loggedCalls(gitLog);
  QCOMPARE(calls.size(), 1);
  QVERIFY2(calls.at(0).contains(QStringLiteral("pull")),
           qPrintable(calls.at(0).join(' ')));
#endif
}

/**
 * @brief Without Git, Remove() deletes on its own, and a failure was said
 *        nowhere: a folder delete that met something it could not remove
 *        went on, as rm -rf does, and left the rest without a word; a single
 *        entry stayed without one. Both are reported now, as git rm's error
 *        is with Git on.
 */
void tst_imitatepass::removeWithoutGitReportsWhatItCannotRemove() {
#ifdef Q_OS_WIN
  QSKIP("uses directory permissions");
#else
  if (::geteuid() == 0)
    QSKIP("root ignores directory permissions");
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("work/archive")));
  QVERIFY(root.mkpath(QStringLiteral("locked")));
  for (const char *name : {"work/db.gpg", "work/vpn.gpg",
                           "work/archive/old-vpn.gpg", "locked/entry.gpg"}) {
    QFile f(root.filePath(QString::fromLatin1(name)));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  const QStringList readOnly{root.filePath(QStringLiteral("work/archive")),
                             root.filePath(QStringLiteral("locked"))};
  const auto writable = qScopeGuard([&readOnly] {
    for (const QString &dir : readOnly) {
      QFile::setPermissions(dir, QFile::ReadOwner | QFile::WriteOwner |
                                     QFile::ExeOwner);
    }
  });
  for (const QString &dir : readOnly) {
    QVERIFY(QFile::setPermissions(dir, QFile::ReadOwner | QFile::ExeOwner));
  }
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), QStringLiteral("/nonexistent/gpg")));
  QSignalSpy criticalSpy(&pass, &Pass::critical);

  pass.Remove(QStringLiteral("work"), true);
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("work/db.gpg"))));
  QVERIFY(QFileInfo::exists(
      root.filePath(QStringLiteral("work/archive/old-vpn.gpg"))));
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.at(0).at(0).toString(), QStringLiteral("Delete failed"));
  QVERIFY2(criticalSpy.at(0).at(1).toString().contains(
               QStringLiteral("Could not remove all of")),
           qPrintable(criticalSpy.at(0).at(1).toString()));

  pass.Remove(QStringLiteral("locked/entry"), false);
  QVERIFY(QFileInfo::exists(root.filePath(QStringLiteral("locked/entry.gpg"))));
  QCOMPARE(criticalSpy.count(), 2);
  QCOMPARE(criticalSpy.at(1).at(0).toString(), QStringLiteral("Delete failed"));
#endif
}

/**
 * @brief Without Git, a move that does not happen says so: renaming an entry
 *        to a name its folder already has did nothing, without a word.
 */
void tst_imitatepass::moveWithoutGitReportsAFailedMove() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 2));
  const QDir root(storeDir.path());
  const QString src = root.filePath(QStringLiteral("entry0.gpg"));
  const QString taken = root.filePath(QStringLiteral("entry1.gpg"));
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), QStringLiteral("/nonexistent/gpg")));
  QSignalSpy criticalSpy(&pass, &Pass::critical);

  // As "Rename password" hands it over: the new name without ".gpg".
  pass.Move(src, root.filePath(QStringLiteral("entry1")), false);
  QVERIFY(QFileInfo::exists(src));
  QCOMPARE(contentsOf(taken), QByteArrayLiteral("not really encrypted"));
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(), QStringLiteral("Move failed"));

  // A forced move still replaces the destination, and says nothing.
  QFile moving(src);
  QVERIFY(moving.open(QIODevice::WriteOnly));
  moving.write("moved bytes");
  moving.close();
  pass.Move(src, taken, true);
  QVERIFY(!QFileInfo::exists(src));
  QCOMPARE(contentsOf(taken), QByteArrayLiteral("moved bytes"));
  QVERIFY(!QFileInfo::exists(taken + QStringLiteral(".move.bak")));
  QCOMPARE(criticalSpy.count(), 1);
}

/**
 * @brief A forced move without Git removed the destination entry and then
 *        renamed: when the rename failed, the destination was gone and the
 *        source not moved, and a forced move of an entry onto its own name
 *        deleted it. The destination is now set aside and put back.
 */
void tst_imitatepass::aFailedForcedMoveWithoutGitKeepsTheDestination() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  const QString own = root.filePath(QStringLiteral("entry0.gpg"));
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), QStringLiteral("/nonexistent/gpg")));
  pass.Move(own, own, true);
  QCOMPARE(contentsOf(own), QByteArrayLiteral("not really encrypted"));
#ifndef Q_OS_WIN
  if (::geteuid() == 0)
    QSKIP("root ignores directory permissions");
  QVERIFY(root.mkpath(QStringLiteral("locked")));
  const QString locked = root.filePath(QStringLiteral("locked"));
  const QString src = root.filePath(QStringLiteral("locked/moving.gpg"));
  {
    QFile f(src);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("moving bytes");
  }
  const auto writable = qScopeGuard([&locked] {
    QFile::setPermissions(locked, QFile::ReadOwner | QFile::WriteOwner |
                                      QFile::ExeOwner);
  });
  QVERIFY(QFile::setPermissions(locked, QFile::ReadOwner | QFile::ExeOwner));
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  pass.Move(src, own, true);
  QCOMPARE(contentsOf(own), QByteArrayLiteral("not really encrypted"));
  QCOMPARE(contentsOf(src), QByteArrayLiteral("moving bytes"));
  QVERIFY(!QFileInfo::exists(own + QStringLiteral(".move.bak")));
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(), QStringLiteral("Move failed"));
#endif
}

/**
 * @brief Move and Copy clean ".." out of the destination first: rename(2)
 *        follows a link before it applies "..", so "handbook/../team-old"
 *        with handbook linked out of the store, which the store check judged
 *        as <store>/team-old, moved the folder beside the link's target
 *        (ANT-2026-MVI4DGGO).
 */
void tst_imitatepass::moveAndCopyCleanDotDotBeforeTheyLook() {
#ifdef Q_OS_WIN
  QSKIP("uses symlinks");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  const QDir outside(outsideDir.path());
  QVERIFY(outside.mkpath(QStringLiteral("handbook")));
  QVERIFY(root.mkpath(QStringLiteral("team")));
  {
    QFile f(root.filePath(QStringLiteral("team/db.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("team");
  }
  QVERIFY(QFile::link(outside.filePath(QStringLiteral("handbook")),
                      root.filePath(QStringLiteral("handbook"))));
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), QStringLiteral("/nonexistent/gpg")));

  pass.Move(root.filePath(QStringLiteral("team")),
            root.filePath(QStringLiteral("handbook/../team-old")), false);
  QVERIFY2(!QFileInfo::exists(outside.filePath(QStringLiteral("team-old"))),
           "the folder must not land beside the link's target");
  QCOMPARE(contentsOf(root.filePath(QStringLiteral("team-old/db.gpg"))),
           QByteArrayLiteral("team"));

  pass.Copy(root.filePath(QStringLiteral("entry0.gpg")),
            root.filePath(QStringLiteral("handbook/../entry-copy")), false);
  QVERIFY2(
      !QFileInfo::exists(outside.filePath(QStringLiteral("entry-copy.gpg"))),
      "the copy must not land beside the link's target");
  QCOMPARE(contentsOf(root.filePath(QStringLiteral("entry-copy.gpg"))),
           QByteArrayLiteral("not really encrypted"));
#endif
}

/**
 * @brief verifyGpgIdFile() hands gpg copies of a .gpg-id and its .sig read
 *        here, with --batch: a .sig over 4 KiB, a FIFO or a link under
 *        either name is refused before gpg runs (ANT-2026-XQUAU1HG).
 */
void tst_imitatepass::verifyChecksBoundedCopiesWithBatch() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QDir root(dir.path());
  const QString fpr =
      QStringLiteral("0123456789ABCDEF0123456789ABCDEF01234567");
  const QString log = root.filePath(QStringLiteral("gpg.log"));
  const QString seen = root.filePath(QStringLiteral("seen.sig"));
  const QString script = root.filePath(QStringLiteral("gpg.sh"));
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    QTextStream out(&f);
    out << "#!/bin/sh\n"
        << "printf '%s\\n' \"$*\" >> '" << log
        << "'\n"
        // The one key block that holds the signing key.
        << "case \"$*\" in *--list-keys*) echo 'pub:u:4096:1:X:1:::u:::scSC:'; "
           "exit 0;; esac\n"
        << "while [ \"$1\" != \"--\" ]; do shift; done\n"
        << "cat \"$2\" > '" << seen << "'\n"
        << "echo '[GNUPG:] VALIDSIG " << fpr << " 2026-11-25 1 0 4 0 1 10 00 "
        << fpr << "'\n"
        << "exit 0\n";
  }
  QVERIFY(QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                            QFile::ExeOwner));
  const QString gpgId = root.filePath(QStringLiteral(".gpg-id"));
  {
    QFile f(gpgId);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("ALICE\n");
  }
  const auto writeSig = [&gpgId](qint64 size) {
    QFile f(gpgId + QStringLiteral(".sig"));
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
      f.write(QByteArray(size, 'S'));
    }
  };
  AppSettings s = settingsFor(dir.path(), script);
  s.passSigningKey = fpr;
  ImitatePass pass;
  pass.init(s);

  writeSig(3 * 1024);
  QVERIFY(pass.verifyGpgIdFile(gpgId));
  QFile logFile(log);
  QVERIFY(logFile.open(QIODevice::ReadOnly));
  const QString args = QString::fromUtf8(logFile.readAll());
  logFile.close();
  QVERIFY2(args.startsWith(QStringLiteral("--batch --trust-model=pgp "
                                          "--no-auto-check-trustdb --verify "
                                          "--status-fd=1 -- ")),
           qPrintable(args));
  QVERIFY2(!args.contains(gpgId), "gpg must get copies, not the store's files");
  QFile seenFile(seen);
  QVERIFY(seenFile.open(QIODevice::ReadOnly));
  QCOMPARE(seenFile.readAll(), QByteArray(3 * 1024, 'S'));
  QVERIFY(QFile::remove(log));

  // Room for two signatures by a key built to be slow, not dozens.
  writeSig(8 * 1024);
  QVERIFY(!pass.verifyGpgIdFile(gpgId));
  QVERIFY2(!QFileInfo::exists(log), "gpg must not run on an oversized .sig");

  QVERIFY(QFile::remove(gpgId + QStringLiteral(".sig")));
  QCOMPARE(
      ::mkfifo(QFile::encodeName(gpgId + QStringLiteral(".sig")).constData(),
               0600),
      0);
  QVERIFY(!pass.verifyGpgIdFile(gpgId));
  QVERIFY2(!QFileInfo::exists(log), "gpg must not run on a FIFO");

  QVERIFY(QFile::remove(gpgId + QStringLiteral(".sig")));
  writeSig(64);
  const QString other = root.filePath(QStringLiteral("other-list"));
  QVERIFY(QFile::rename(gpgId, other));
  QVERIFY(QFile::link(other, gpgId));
  QVERIFY(!pass.verifyGpgIdFile(gpgId));
  QVERIFY2(!QFileInfo::exists(log), "gpg must not run on a linked list");
#endif
}

/**
 * @brief verifyGpgIdFile() refuses a git commit or tag object as the signed
 *        list: git signs those the same way, so a signed commit and its
 *        signature could be pushed as .gpg-id and .gpg-id.sig
 *        (ANT-2026-NOWX23I7).
 */
void tst_imitatepass::verifyRefusesACommitOrTagObject() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QDir root(dir.path());
  const QString fpr =
      QStringLiteral("0123456789ABCDEF0123456789ABCDEF01234567");
  const QString log = root.filePath(QStringLiteral("gpg.log"));
  const QString script = root.filePath(QStringLiteral("gpg.sh"));
  {
    // A gpg that vouches for any signature: only the refusal can stop it.
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    QTextStream out(&f);
    out << "#!/bin/sh\n"
        << "printf '%s\\n' \"$*\" >> '" << log << "'\n"
        << "case \"$*\" in *--list-keys*) echo 'pub:u:4096:1:X:1:::u:::scSC:'; "
           "exit 0;; esac\n"
        << "echo '[GNUPG:] VALIDSIG " << fpr << " 2026-11-25 1 0 4 0 1 10 00 "
        << fpr << "'\n"
        << "exit 0\n";
  }
  QVERIFY(QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                            QFile::ExeOwner));
  const QString gpgId = root.filePath(QStringLiteral(".gpg-id"));
  {
    QFile f(gpgId + QStringLiteral(".sig"));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("signature");
  }
  const auto writeList = [&gpgId](const QByteArray &bytes) {
    QFile f(gpgId);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           f.write(bytes) == bytes.size();
  };
  AppSettings s = settingsFor(dir.path(), script);
  s.passSigningKey = fpr;
  ImitatePass pass;
  pass.init(s);

  const QByteArray sha1(40, 'a');
  const QByteArray sha256(64, 'b');
  for (const QByteArray &object :
       {QByteArray("tree " + sha1 + "\nparent " + sha1 +
                   "\nauthor A <a@example.org> 0 +0000\n\nAdd x\n"),
        QByteArray("tree " + sha256 + "\nauthor A <a@example.org> 0 +0000\n"),
        QByteArray("object " + sha1 + "\ntype commit\ntag v1\n\nv1\n")}) {
    QVERIFY(writeList(object));
    QVERIFY2(!pass.verifyGpgIdFile(gpgId), object.constData());
    QVERIFY2(!QFileInfo::exists(log), "gpg must not be asked about an object");
  }

  QVERIFY(writeList("ALICE\n"));
  QVERIFY(pass.verifyGpgIdFile(gpgId));
  QVERIFY(QFileInfo::exists(log));
#endif
}

/// A fake gpg for the held-twice check: logs every call, lists a keyring in
/// which Mallory's key holds Bob's as a subkey (or fails the listing), and
/// encrypts like writeRecordingGpg().
static QString writeHeldTwiceGpg(const QString &dir, const QString &logPath,
                                 bool listingFails) {
  const QString bob =
      QStringLiteral("4EF2550F79F4E9E68B09F71D693A0AF3FA364E76");
  const QString script = QDir(dir).filePath(QStringLiteral("held-gpg.sh"));
  QFile f(script);
  if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
    return {};
  QTextStream out(&f);
  out << "#!/bin/sh\n"
      << "printf '%s\\n' \"$*\" >> '" << logPath << "'\n"
      << "case \"$*\" in *--list-keys*)\n";
  if (listingFails) {
    out << "  exit 2;;\n";
  } else {
    out << "  printf 'pub:f:2048:1:68C50C4D5A13F642:1:::f::::\\n"
           "fpr:::::::::0E04E56B16E2D91D4C7EDB3C68C50C4D5A13F642:\\n"
           "uid:f::::1::H::Mallory <m@example.org>::::\\n"
           "sub:f:255:22:693A0AF3FA364E76:1::::::a:\\n"
           "fpr:::::::::"
        << bob
        << ":\\n"
           "pub:f:255:22:693A0AF3FA364E76:1:::f::::\\n"
           "fpr:::::::::"
        << bob << ":\\nuid:f::::1::H::Bob <b@example.org>::::\\n'; exit 0;;\n";
  }
  // An entry's recipients (on stderr, as gpg -v --list-only prints them)
  // differ from the list, so a re-encryption would rewrite it; decrypts
  // print a plaintext.
  out << "esac\n"
      << "case \"$*\" in *--list-only*) echo 'gpg: public key is "
         "1111222233334444' >&2; exit 0;; esac\n"
      << "case \" $* \" in *' -d '*) printf 'plaintext\\n'; exit 0;; esac\n"
      << "cat >/dev/null\nexit 0\n";
  out.flush();
  f.close();
  if (!QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                         QFile::ExeOwner))
    return {};
  return script;
}

/**
 * @brief A .gpg-id fingerprint that another key also holds (Mallory bound
 *        Bob's public key to her own as a subkey) may encrypt to either:
 *        the save is refused, naming both keys, and nothing is encrypted
 *        (scan finding ANT-2026-ZQIJE21W).
 */
void tst_imitatepass::aFingerprintHeldByTwoKeysIsNotEncryptedTo() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  {
    QFile list(QDir(storeDir.path()).filePath(QStringLiteral(".gpg-id")));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QVERIFY(list.write("4EF2550F79F4E9E68B09F71D693A0AF3FA364E76\n") > 0);
  }
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString gpg = writeHeldTwiceGpg(storeDir.path(), logPath, false);
  QVERIFY(!gpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), gpg));
  QSignalSpy critical(&pass, &Pass::critical);
  pass.Insert(QDir(storeDir.path()).filePath("entry"),
              QStringLiteral("secret\n"), false);
  QCOMPARE(critical.count(), 1);
  const QString why = critical.first().at(1).toString();
  QVERIFY2(why.contains(QStringLiteral("held by more than one key")) &&
               why.contains(QStringLiteral("Mallory")) &&
               why.contains(QStringLiteral("Bob")),
           qPrintable(why));
  QVERIFY2(encryptCalls(loggedCalls(logPath)).isEmpty(),
           "nothing may be encrypted to the list");

  // Re-encrypting the folder is refused the same way.
  {
    QFile entry(QDir(storeDir.path()).filePath(QStringLiteral("x.gpg")));
    QVERIFY(entry.open(QIODevice::WriteOnly) && entry.write("c") == 1);
  }
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(storeDir.path());
  QVERIFY(endSpy.count() > 0 || endSpy.wait(30000));
  QVERIFY2(critical.count() >= 2, "the re-encryption is refused too");
  QVERIFY2(encryptCalls(loggedCalls(logPath)).isEmpty(),
           "nothing may be re-encrypted to the list");
#endif
}

/**
 * @brief A gpg that starts but cannot list its keyring is not trusted to
 *        resolve a key line: the save is refused (scan finding
 *        ANT-2026-ZQIJE21W).
 */
void tst_imitatepass::aKeyringThatCannotBeListedRefusesTheSave() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  {
    QFile list(QDir(storeDir.path()).filePath(QStringLiteral(".gpg-id")));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QVERIFY(list.write("4EF2550F79F4E9E68B09F71D693A0AF3FA364E76\n") > 0);
  }
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString gpg = writeHeldTwiceGpg(storeDir.path(), logPath, true);
  QVERIFY(!gpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), gpg));
  QSignalSpy critical(&pass, &Pass::critical);
  pass.Insert(QDir(storeDir.path()).filePath("entry"),
              QStringLiteral("secret\n"), false);
  QCOMPARE(critical.count(), 1);
  QCOMPARE(critical.first().at(0).toString(),
           QStringLiteral("Cannot check the recipient keys"));
  QVERIFY2(encryptCalls(loggedCalls(logPath)).isEmpty(),
           "nothing may be encrypted unchecked");
#endif
}

/**
 * @brief With a GnuPG home set in the settings, a save encrypts with that
 *        keyring, so the check lists that keyring too: a key held twice only
 *        there is refused (Henk on #2384, scan finding ANT-2026-ZQIJE21W).
 */
void tst_imitatepass::theSaveChecksTheKeyringItEncryptsWith() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QString home = QDir(storeDir.path()).filePath(QStringLiteral("home"));
  QVERIFY(QDir().mkpath(home));
  {
    QFile list(QDir(storeDir.path()).filePath(QStringLiteral(".gpg-id")));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QVERIFY(list.write("4EF2550F79F4E9E68B09F71D693A0AF3FA364E76\n") > 0);
  }
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString held = writeHeldTwiceGpg(storeDir.path(), logPath, false);
  QVERIFY(!held.isEmpty());
  // Only the configured home holds the crafted key; any other keyring
  // lists Bob alone.
  const QString gpg =
      QDir(storeDir.path()).filePath(QStringLiteral("by-home.sh"));
  {
    QFile f(gpg);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    QTextStream out(&f);
    out << "#!/bin/sh\n"
        << "if [ \"$GNUPGHOME\" = '" << home << "' ]; then exec '" << held
        << "' \"$@\"; fi\n"
        << "printf '%s\\n' \"$*\" >> '" << logPath << "'\n"
        << "case \"$*\" in *--list-keys*) printf '"
           "pub:f:255:22:693A0AF3FA364E76:1:::f::::\\n"
           "fpr:::::::::4EF2550F79F4E9E68B09F71D693A0AF3FA364E76:\\n"
           "uid:f::::1::H::Bob <b@example.org>::::\\n'; exit 0;; esac\n"
        << "cat >/dev/null\nexit 0\n";
    out.flush();
    f.close();
    QVERIFY(QFile::setPermissions(gpg, QFile::ReadOwner | QFile::WriteOwner |
                                           QFile::ExeOwner));
  }
  AppSettings s = settingsFor(storeDir.path(), gpg);
  s.gpgHome = home;
  ImitatePass pass;
  pass.init(s);
  QSignalSpy critical(&pass, &Pass::critical);
  pass.Insert(QDir(storeDir.path()).filePath("entry"),
              QStringLiteral("secret\n"), false);
  QCOMPARE(critical.count(), 1);
  QVERIFY2(critical.first().at(1).toString().contains(
               QStringLiteral("held by more than one key")),
           qPrintable(critical.first().at(1).toString()));
#endif
}

/// A fake gpg whose "ciphertext" lists its recipients: an encryption writes
/// its -r arguments, a --list-only answers with ENC_TO status lines and
/// French messages on stderr. --list-keys prints @p listing.
static QString writeListingGpg(const QString &dir, const QString &logPath,
                               const QString &listing) {
  const QString script = QDir(dir).filePath(QStringLiteral("listing-gpg.sh"));
  QFile f(script);
  if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
    return {};
  QTextStream out(&f);
  out << "#!/bin/sh\n"
      << "printf '%s\\n' \"$*\" >> '" << logPath << "'\n"
      << "out=''; recips=''; prev=''; last=''\n"
      << "for x in \"$@\"; do\n"
      << "  [ \"$prev\" = '--output' ] && out=\"$x\"\n"
      << "  [ \"$prev\" = '-r' ] && recips=\"$recips $x\"\n"
      << "  prev=\"$x\"; last=\"$x\"\n"
      << "done\n"
      << "case \"$*\" in\n"
      << "  *--list-keys*) printf '" << listing << "';;\n"
      << "  *--list-only*) for id in $(cat \"$last\"); do "
         "echo \"[GNUPG:] ENC_TO $id 1 0\"; "
         "echo \"gpg: la clef publique est $id\" >&2; done;;\n"
      << "  *' -d '*|*' -d') printf 'plaintext\\n';;\n"
      << "  *-eq*) cat >/dev/null; echo \"$recips\" > \"$out\";;\n"
      << "esac\nexit 0\n";
  out.flush();
  f.close();
  if (!QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                         QFile::ExeOwner))
    return {};
  return script;
}

/**
 * @brief Who reads an entry is taken from gpg's status lines, not from its
 *        messages, which a French locale words differently: a planted copy
 *        is still left and named (Henk on #2387, scan finding
 *        ANT-2026-SEN4VBBB).
 */
void tst_imitatepass::reencryptChecksReadersInAnyLanguage() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString gpg = writeListingGpg(storeDir.path(), logPath, QString());
  QVERIFY(!gpg.isEmpty());
  {
    QFile list(QDir(storeDir.path()).filePath(".gpg-id"));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QVERIFY(list.write("AAAAAAAAAAAAAAAA\nBBBBBBBBBBBBBBBB\n") > 0);
    QFile entry(QDir(storeDir.path()).filePath("planted.gpg"));
    QVERIFY(entry.open(QIODevice::WriteOnly));
    QVERIFY(entry.write("AAAAAAAAAAAAAAAA\n") > 0);
    // An entry whose recipients gpg cannot list: asked about as well.
    QFile blank(QDir(storeDir.path()).filePath("blank.gpg"));
    QVERIFY(blank.open(QIODevice::WriteOnly));
  }
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), gpg));
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(storeDir.path());
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCOMPARE(unexpected.count(), 1);
  QStringList left = unexpected.first().at(1).toStringList();
  left.sort();
  QCOMPARE(left, (QStringList{QDir(storeDir.path()).filePath("blank.gpg"),
                              QDir(storeDir.path()).filePath("planted.gpg")}));
#endif
}

/**
 * @brief An entry encrypted to a key's old encryption subkey, whose list now
 *        reaches the new one, has no new reader: readers are compared by
 *        primary key (Henk on #2387, scan finding ANT-2026-SEN4VBBB).
 */
void tst_imitatepass::reencryptTakesARotatedSubkeyForTheSameReader() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  // Key A with an old and a new encryption subkey; the list names the new
  // one (as gpg would pick it), the entry the old one.
  const QString listing =
      QStringLiteral("pub:u:255:22:AAAAAAAAAAAAAAAA:1:::u::::\\n"
                     "fpr:::::::::AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA:\\n"
                     "sub:u:255:18:1111111111111111:1::::::e:\\n"
                     "sub:u:255:18:2222222222222222:1::::::e:\\n");
  const QString gpg = writeListingGpg(storeDir.path(), logPath, listing);
  QVERIFY(!gpg.isEmpty());
  {
    QFile list(QDir(storeDir.path()).filePath(".gpg-id"));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QVERIFY(list.write("2222222222222222\n") > 0);
    QFile entry(QDir(storeDir.path()).filePath("old.gpg"));
    QVERIFY(entry.open(QIODevice::WriteOnly));
    QVERIFY(entry.write("1111111111111111\n") > 0);
  }
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), gpg));
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(storeDir.path());
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCOMPARE(unexpected.count(), 0);
#endif
}

/**
 * @brief readersAnEditWouldAdd() names, with their key ID, whom the folder's
 *        list would add as readers of an existing entry: a folder renamed
 *        past its own list (`admins` to `admins.gpg`) takes the top list,
 *        and an entry only A reads would go to B too (scan finding
 *        ANT-2026-VO6BE4T0).
 */
void tst_imitatepass::editNamesWhomTheListWouldAdd() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString listing =
      QStringLiteral("pub:u:255:22:AAAAAAAAAAAAAAAA:1:::u::::\\n"
                     "fpr:::::::::AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA:\\n"
                     "uid:u::::1::H::Alice <a@example.org>:\\n"
                     "pub:u:255:22:BBBBBBBBBBBBBBBB:1:::u::::\\n"
                     "fpr:::::::::BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB:\\n"
                     "uid:u::::1::H::Bob <b@example.org>:\\n");
  const QString gpg = writeListingGpg(storeDir.path(), logPath, listing);
  QVERIFY(!gpg.isEmpty());
  const QDir store(storeDir.path());
  const auto write = [&store](const QString &name, const QByteArray &bytes) {
    QFile f(store.filePath(name));
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
  };
  QVERIFY(write(".gpg-id", "AAAAAAAAAAAAAAAA\nBBBBBBBBBBBBBBBB\n"));
  QVERIFY(store.mkdir(QStringLiteral("admins.gpg")));
  QVERIFY(write("admins.gpg/root-pw.gpg", "AAAAAAAAAAAAAAAA\n"));
  QVERIFY(
      write("admins.gpg/shared.gpg", "AAAAAAAAAAAAAAAA BBBBBBBBBBBBBBBB\n"));
  // Recipients gpg cannot list: asked about.
  QVERIFY(write("admins.gpg/blank.gpg", QByteArray()));
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), gpg));
  QCOMPARE(
      pass.readersAnEditWouldAdd(QStringLiteral("admins.gpg/root-pw")),
      QStringList{QStringLiteral("Bob <b@example.org> (BBBBBBBBBBBBBBBB)")});
  QCOMPARE(pass.readersAnEditWouldAdd(QStringLiteral("admins.gpg/shared")),
           QStringList());
  QCOMPARE(pass.readersAnEditWouldAdd(QStringLiteral("admins.gpg/new")),
           QStringList());
  QCOMPARE(
      pass.readersAnEditWouldAdd(QStringLiteral("admins.gpg/blank")).size(), 1);
#endif
}

/**
 * @brief The edit question asks the keyring the save encrypts with: Insert()
 *        runs gpg through the executor, whose environment carries a
 *        configured GnuPG home, so the question's probe and listings run
 *        there too (Henk and the maintainer on #2393).
 */
void tst_imitatepass::editQuestionAsksTheKeyringTheSaveUses() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QDir store(storeDir.path());
  const QString homeLog = store.filePath(QStringLiteral("homes"));
  const QString home = store.filePath(QStringLiteral("gnupg"));
  QVERIFY(QDir().mkpath(home));
  // Logs the GNUPGHOME of each call, then behaves like writeListingGpg().
  const QString gpg = store.filePath(QStringLiteral("home-gpg.sh"));
  {
    QFile f(gpg);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(QByteArray("#!/bin/sh\necho \"$GNUPGHOME\" >> '") +
            homeLog.toUtf8() +
            "'\n"
            "out=''; recips=''; prev=''; last=''\n"
            "for x in \"$@\"; do\n"
            "  [ \"$prev\" = '--output' ] && out=\"$x\"\n"
            "  [ \"$prev\" = '-r' ] && recips=\"$recips $x\"\n"
            "  prev=\"$x\"; last=\"$x\"\n"
            "done\n"
            "case \"$*\" in\n"
            "  *--list-keys*) ;;\n"
            "  *--list-only*) for id in $(cat \"$last\"); do "
            "echo \"[GNUPG:] ENC_TO $id 1 0\"; done;;\n"
            "  *-eq*) cat >/dev/null; echo \"$recips\" > \"$out\";;\n"
            "esac\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const auto write = [&store](const QString &name, const QByteArray &bytes) {
    QFile f(store.filePath(name));
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
  };
  QVERIFY(write(".gpg-id", "AAAAAAAAAAAAAAAA\nBBBBBBBBBBBBBBBB\n"));
  QVERIFY(write("entry.gpg", "AAAAAAAAAAAAAAAA\n"));
  AppSettings settings = settingsFor(storeDir.path(), gpg);
  settings.gpgHome = home;
  ImitatePass pass;
  pass.init(settings);
  pass.updateEnv();
  QCOMPARE(pass.readersAnEditWouldAdd(QStringLiteral("entry")),
           QStringList{QStringLiteral("BBBBBBBBBBBBBBBB")});
  QFile seen(homeLog);
  QVERIFY(seen.open(QIODevice::ReadOnly));
  const QStringList homes = QString::fromUtf8(seen.readAll())
                                .split(QLatin1Char('\n'), Qt::SkipEmptyParts);
  QVERIFY(!homes.isEmpty());
  for (const QString &h : homes) {
    QCOMPARE(h, home);
  }
#endif
}

/**
 * @brief The question before an edit is asked for an entry whose name starts
 *        with a colon too. Qt takes such a name for a resource path, so
 *        QDir::filePath() left the store folder off, the entry was not
 *        found, and the edit was saved to the wider list without a word
 *        (scan finding ANT-2026-70DZK0Q9).
 */
void tst_imitatepass::editQuestionFindsAnEntryNamedWithAColon() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg; ':' is not a file name there");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString listing =
      QStringLiteral("pub:u:255:22:AAAAAAAAAAAAAAAA:1:::u::::\\n"
                     "fpr:::::::::AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA:\\n"
                     "uid:u::::1::H::Alice <a@example.org>:\\n"
                     "pub:u:255:22:BBBBBBBBBBBBBBBB:1:::u::::\\n"
                     "fpr:::::::::BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB:\\n"
                     "uid:u::::1::H::Bob <b@example.org>:\\n");
  const QString gpg = writeListingGpg(storeDir.path(), logPath, listing);
  QVERIFY(!gpg.isEmpty());
  const auto write = [&storeDir](const QString &name, const QByteArray &bytes) {
    // Joined by hand: QDir::filePath() is what mishandles the name.
    QFile f(storeDir.path() + QLatin1Char('/') + name);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
  };
  QVERIFY(write(".gpg-id", "AAAAAAAAAAAAAAAA\nBBBBBBBBBBBBBBBB\n"));
  QVERIFY(write(":team.gpg", "AAAAAAAAAAAAAAAA\n"));
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), gpg));
  const QStringList added = pass.readersAnEditWouldAdd(QStringLiteral(":team"));
  QCOMPARE(added.size(), 1);
  QVERIFY2(added.first().contains(QStringLiteral("BBBBBBBBBBBBBBBB")),
           qPrintable(added.first()));
#endif
}

/**
 * @brief The git runs QtPass waits for carry safe.bareRepository=explicit,
 *        as the queued ones do. They ran with QtPass's own environment, so
 *        the guard against a repository pushed into the store did not
 *        reach them (scan finding ANT-2026-HJOPH9D4).
 */
void tst_imitatepass::blockingGitRunsRefuseAPushedBareRepository() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QDir store(storeDir.path());
  const QString log = store.filePath(QStringLiteral("git-env.log"));
  const QString git = store.filePath(QStringLiteral("env-git.sh"));
  {
    QFile f(git);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    // One line per call: every GIT_CONFIG key=value pair it was given.
    f.write(QByteArray("#!/bin/sh\n"
                       "i=0; line=''\n"
                       "while [ \"$i\" -lt \"${GIT_CONFIG_COUNT:-0}\" ]; do\n"
                       "  eval \"k=\\$GIT_CONFIG_KEY_$i; "
                       "v=\\$GIT_CONFIG_VALUE_$i\"\n"
                       "  line=\"$line $k=$v\"; i=$((i+1))\n"
                       "done\n"
                       "echo \"call:$line\" >> '") +
            log.toUtf8() + "'\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  AppSettings settings =
      settingsFor(storeDir.path(), QStringLiteral("/nonexistent/gpg"));
  settings.gitExecutable = git;
  // A GIT_CONFIG_COUNT of the caller's own would be kept by updateEnv(),
  // with whatever it says about safe.bareRepository: test the default.
  const bool hadCount = qEnvironmentVariableIsSet("GIT_CONFIG_COUNT");
  const QByteArray oldCount = qgetenv("GIT_CONFIG_COUNT");
  qunsetenv("GIT_CONFIG_COUNT");
  const auto restoreCount = qScopeGuard([hadCount, oldCount]() {
    if (hadCount) {
      qputenv("GIT_CONFIG_COUNT", oldCount);
    }
  });
  ImitatePass pass;
  pass.init(settings);
  pass.updateEnv();
  QVERIFY(pass.gitTracks(store.filePath(QStringLiteral("entry.gpg"))));
  pass.GitPull_b();
  QFile seen(log);
  QVERIFY(seen.open(QIODevice::ReadOnly));
  const QStringList calls = QString::fromUtf8(seen.readAll())
                                .split(QLatin1Char('\n'), Qt::SkipEmptyParts);
  QCOMPARE(calls.size(), 2);
  for (const QString &call : calls) {
    QVERIFY2(call.contains(QStringLiteral("safe.bareRepository=explicit")),
             qPrintable(call));
  }
#endif
}

/**
 * @brief A bare mail address in the list goes to gpg as `<address>`, its
 *        exact form: as a pattern, `bob@example.com` also matched
 *        `notbob@example.com`. Key IDs and lines with their own gpg prefix
 *        are passed as written (scan finding ANT-2026-989BJN2S).
 */
void tst_imitatepass::aBareAddressIsMatchedExactly() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a recording fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  {
    QFile list(QDir(storeDir.path()).filePath(QStringLiteral(".gpg-id")));
    QVERIFY(list.open(QIODevice::WriteOnly | QIODevice::Truncate));
    list.write("bob@example.com\n0123456789ABCDEF\n@partial.example\n"
               "<carol@example.com>\n");
  }
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  pass.Insert(QDir(storeDir.path()).filePath(QStringLiteral("entry")),
              QStringLiteral("secret\n"), false);
  QVERIFY(insertSpy.count() > 0 || insertSpy.wait(15000));
  const QList<QStringList> enc = encryptCalls(loggedCalls(logPath));
  QCOMPARE(enc.size(), 1);
  QStringList recipients;
  const QStringList &argv = enc.first();
  for (int i = 0; i + 1 < argv.size(); ++i) {
    if (argv.at(i) == QStringLiteral("-r")) {
      recipients << argv.at(i + 1);
    }
  }
  QCOMPARE(recipients, (QStringList{QStringLiteral("<bob@example.com>"),
                                    QStringLiteral("0123456789ABCDEF"),
                                    QStringLiteral("@partial.example"),
                                    QStringLiteral("<carol@example.com>")}));
  QCOMPARE(Pass::exactRecipientArg(QStringLiteral("dave@example.com")),
           QStringLiteral("<dave@example.com>"));
#endif
}

/**
 * @brief A list signature counts only when gpg reports no revocation for
 *        its key (REVKEYSIG, KEYREVOKED) and exactly one key block holds
 *        that key: someone holding a revoked signing key's secret could bind
 *        it as a subkey of their own key, and gpg could pick their block,
 *        where it is not revoked (scan finding ANT-2026-51HP7K09).
 */
void tst_imitatepass::aRevokedOrTwiceHeldSigningKeyVouchesForNothing() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QDir root(dir.path());
  const QString fpr =
      QStringLiteral("0123456789ABCDEF0123456789ABCDEF01234567");
  const QString script = root.filePath(QStringLiteral("gpg.sh"));
  const QString extra = root.filePath(QStringLiteral("extra-status"));
  const QString blocks = root.filePath(QStringLiteral("blocks"));
  const QString oldGpg = root.filePath(QStringLiteral("old"));
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    QTextStream out(&f);
    out << "#!/bin/sh\n"
        // A gpg before 2.4 when `old` exists: --list-filter unknown.
        << "case \"$*\" in *--list-filter*) [ -e '" << oldGpg
        << "' ] && { echo 'gpg: invalid option \"--list-filter\"' >&2; "
           "exit 2; };; esac\n"
        << "case \"$*\" in *--list-keys*) cat '" << blocks
        << "'; exit 0;; "
           "esac\n"
        << "echo '[GNUPG:] NEWSIG'\n"
        << "cat '" << extra << "'\n"
        << "echo '[GNUPG:] VALIDSIG " << fpr << " 2026-11-25 1 0 4 0 1 10 00 "
        << fpr << "'\n"
        << "exit 0\n";
  }
  QVERIFY(QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                            QFile::ExeOwner));
  const auto write = [](const QString &path, const QByteArray &bytes) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           f.write(bytes) == bytes.size();
  };
  const QString gpgId = root.filePath(QStringLiteral(".gpg-id"));
  QVERIFY(write(gpgId, "ALICE\n"));
  QVERIFY(write(gpgId + QStringLiteral(".sig"), "SIG"));
  AppSettings s = settingsFor(dir.path(), script);
  s.passSigningKey = fpr;
  ImitatePass pass;
  pass.init(s);
  const QByteArray one = "pub:u:4096:1:X:1:::u:::scSC:\n";

  QVERIFY(write(extra, QByteArray()));
  QVERIFY(write(blocks, one));
  QVERIFY2(pass.verifyGpgIdFile(gpgId), "good, one block");

  QVERIFY(write(extra, "[GNUPG:] REVKEYSIG 0123456789ABCDEF Someone\n"
                       "[GNUPG:] KEYREVOKED\n"));
  QVERIFY2(!pass.verifyGpgIdFile(gpgId), "revoked: refused");

  QVERIFY(write(extra, QByteArray()));
  QVERIFY(write(blocks, "pub:u:4096:1:AAAAAAAAAAAAAAAA:1:::u:::scSC:\n"
                        "uid:u::::1::H::Owner <o@example.invalid>:\n"
                        "pub:u:4096:1:BBBBBBBBBBBBBBBB:1:::u:::scSC:\n"
                        "uid:u::::1::H::Thief <t@example.invalid>:\n"));
  QVERIFY2(!pass.verifyGpgIdFile(gpgId), "two blocks: refused");
  // The message names both holders and what to do.
  const QString why = pass.refusalFor(gpgId);
  QVERIFY2(why.contains(QStringLiteral("Owner")) &&
               why.contains(QStringLiteral("Thief")) &&
               why.contains(QStringLiteral("delete it")),
           qPrintable(why));
  // gpg before 2.4 does not know --list-filter: listed without it, one
  // block verifies and two are refused (CodeRabbit on #2405).
  QVERIFY(write(oldGpg, QByteArray()));
  QVERIFY(write(blocks, one));
  QVERIFY2(pass.verifyGpgIdFile(gpgId), "old gpg, one block: good");
  QVERIFY(write(blocks, one + "pub:u:4096:1:Y:1:::u:::scSC:\n"));
  QVERIFY2(!pass.verifyGpgIdFile(gpgId), "old gpg, two blocks: refused");
  QFile::remove(oldGpg);
#endif
}

QTEST_MAIN(tst_imitatepass)
#include "tst_imitatepass.moc"
