// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @brief Tests for the commands RealPass hands to `pass`.
 *
 * No real pass is needed: a stand-in pass script records its arguments and
 * the PASSWORD_STORE_DIR it was started with. pass picks its store from that
 * variable alone, so a call without it works on ~/.password-store instead of
 * the configured store.
 */

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QScopeGuard>
#include <QScopedPointer>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>
#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

#include "../../../src/imitatepass.h"
#include "../../../src/realpass.h"
#include "../testsettings.h"

class tst_realpass : public QObject {
  Q_OBJECT

private Q_SLOTS:
  void initTestCase();
  void gitPullBlockingRunsInTheConfiguredStore();
  void gitPullBlockingSaysWhenItFails();
  void passRunsAreCheckedForEntriesThatWouldGainReaders();
  void theProbeHandsAddressesAsTheBackendEncrypts();
  void removeIsRefusedWhileAPullIsInFlight();
  void aListThatIsALinkToNothingIsRefused();
  void anInsertGitDidNotRecordIsReported();
  void aRemoveMoveOrCopyGitDidNotRecordIsReported();
  void aFolderNamedOutsideUtf8IsRefused();
  void aRejectedPushIsAFailure();
  void aPushThatLeftCommitsIsAFailure();
  void aPullThatLeftChangesOutIsAFailure();

private:
  QTemporaryDir m_dir;
  QString m_store;
  QString m_log;
  QString m_script;
};

void tst_realpass::initTestCase() {
  isolateTestSettings();
#ifdef Q_OS_WIN
  QSKIP("the stand-in pass is a shell script");
#else
  QVERIFY(m_dir.isValid());
  m_store =
      QDir(m_dir.path()).filePath(QStringLiteral("store")) + QLatin1Char('/');
  QVERIFY(QDir().mkpath(m_store));
  m_log = QDir(m_dir.path()).filePath(QStringLiteral("call.log"));
  m_script = QDir(m_dir.path()).filePath(QStringLiteral("pass"));

  QFile f(m_script);
  QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
  f.write("#!/bin/sh\n");
  f.write(QStringLiteral("LOG='%1'\n").arg(m_log).toUtf8());
  f.write("{\n  printf 'ARGS\\n'; for a in \"$@\"; do printf '%s\\n' \"$a\"; "
          "done\n");
  f.write("  printf 'STORE\\n%s\\n' \"$PASSWORD_STORE_DIR\"\n} > \"$LOG\"\n");
  f.write("exit 0\n");
  f.close();
  QVERIFY(
      f.setPermissions(QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
#endif
}

/**
 * @brief GitPull_b, the pull before an edit with "Automatically pull" on,
 *        runs pass in the store's environment: it used a fresh process in
 *        QtPass's own environment, so pass pulled ~/.password-store (or
 *        whatever store the launching shell named) instead of the configured
 *        store, and the edit dialog opened on the old copy of the entry.
 */
void tst_realpass::gitPullBlockingRunsInTheConfiguredStore() {
#ifdef Q_OS_WIN
  QSKIP("the stand-in pass is a shell script");
#else
  // QtPass started from a shell that points pass at another store.
  const QString otherStore =
      QDir(m_dir.path()).filePath(QStringLiteral("other-store"));
  QVERIFY(QDir().mkpath(otherStore));
  const QByteArray launchStore = qgetenv("PASSWORD_STORE_DIR");
  qputenv("PASSWORD_STORE_DIR", QFile::encodeName(otherStore));
  auto restore = qScopeGuard([&launchStore] {
    if (launchStore.isNull())
      qunsetenv("PASSWORD_STORE_DIR");
    else
      qputenv("PASSWORD_STORE_DIR", launchStore);
  });

  AppSettings s;
  s.passExecutable = m_script;
  s.passStore = m_store;
  s.usePass = true;
  QScopedPointer<RealPass> pass(new RealPass);
  pass->init(s);
  pass->updateEnv();

  QFile::remove(m_log);
  pass->GitPull_b();
  QVERIFY2(QFile::exists(m_log),
           "GitPull_b must not return before the stand-in pass finished");

  QFile f(m_log);
  QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
  const QString text = QString::fromUtf8(f.readAll());
  const QStringList args = text.section(QStringLiteral("ARGS\n"), 1)
                               .section(QStringLiteral("STORE\n"), 0, 0)
                               .split(QLatin1Char('\n'), Qt::SkipEmptyParts);
  const QString storeEnv = text.section(QStringLiteral("STORE\n"), 1).trimmed();
  QCOMPARE(args, (QStringList{QStringLiteral("git"), QStringLiteral("pull")}));
  QVERIFY2(!storeEnv.isEmpty(), "pass ran without PASSWORD_STORE_DIR");
  QCOMPARE(QDir(storeEnv).canonicalPath(), QDir(m_store).canonicalPath());
#endif
}

/**
 * @brief A pull before an edit that fails is said in the status bar, as the
 *        native backend says it: the entry about to be edited is not up to
 *        date with the remote. It went to the debug log only.
 */
void tst_realpass::gitPullBlockingSaysWhenItFails() {
#ifdef Q_OS_WIN
  QSKIP("the stand-in pass is a shell script");
#else
  const QString failing = QDir(m_dir.path()).filePath(QStringLiteral("fail"));
  {
    QFile f(failing);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\necho 'fatal: unable to access the remote' >&2\n"
            "exit 1\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  AppSettings s;
  s.passExecutable = failing;
  s.passStore = m_store;
  s.usePass = true;
  QScopedPointer<RealPass> pass(new RealPass);
  pass->init(s);
  pass->updateEnv();
  QSignalSpy status(pass.data(), &Pass::statusMsg);
  pass->GitPull_b();
  QCOMPARE(status.count(), 1);
  const QString message = status.first().first().toString();
  QVERIFY2(message.contains(QStringLiteral("Git pull failed")) &&
               message.contains(QStringLiteral("unable to access")),
           qPrintable(message));
#endif
}

/**
 * @brief pass init, mv and cp re-encrypt entries themselves: the entries
 *        that would become readable by someone on their list who cannot
 *        read them now are named before pass runs (scan finding
 *        ANT-2026-SEN4VBBB).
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
  // the -r arguments, a --list-only reads them back as ENC_TO lines. Each
  // call logs the GNUPGHOME it ran with.
  const QString gpg = QDir(tmp.path()).filePath(QStringLiteral("gpg"));
  const QString homeLog = QDir(tmp.path()).filePath(QStringLiteral("homes"));
  const QString home = QDir(tmp.path()).filePath(QStringLiteral("gnupg"));
  QVERIFY(QDir().mkpath(home));
  {
    QFile f(gpg);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(QByteArray("#!/bin/sh\n"
                       "echo \"$GNUPGHOME\" >> '") +
            homeLog.toUtf8() +
            "'\n"
            "out=''; recips=''; prev=''; last=''\n"
            "for x in \"$@\"; do\n"
            "  [ \"$prev\" = '--output' ] && out=\"$x\"\n"
            "  [ \"$prev\" = '-r' ] && recips=\"$recips $x\"\n"
            "  prev=\"$x\"; last=\"$x\"\n"
            "done\n"
            "case \"$*\" in\n"
            "  *--list-only*) for id in $(cat \"$last\"); do "
            "echo \"[GNUPG:] ENC_TO $id 1 0\"; done;;\n"
            "  *-eq*) cat >/dev/null; echo \"$recips\" > \"$out\";;\n"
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

  AppSettings settings;
  settings.gpgExecutable = gpg;
  settings.passStore = store + QLatin1Char('/');
  settings.usePass = true;
  RealPass pass;
  pass.init(settings);
  UserInfo ua;
  ua.key_id = a;
  ua.enabled = true;
  UserInfo ub;
  ub.key_id = b;
  ub.enabled = true;
  const QString planted =
      QDir(store).filePath(QStringLiteral("team/planted.gpg"));

  // Saving team/'s recipients unchanged: the planted copy would gain B.
  QCOMPARE(pass.entriesInitWouldWiden(QStringLiteral("team"), {ua, ub}),
           QStringList{planted});
  // Adding B at the top gives own.gpg to B, as adding someone means; team/
  // keeps its own list, under which the planted copy still gains B.
  QCOMPARE(pass.entriesInitWouldWiden(QString(), {ua, ub}),
           QStringList{planted});
  // Moving an entry into team/: pass re-encrypts the folder, the planted
  // copy with it.
  QCOMPARE(pass.entriesMoveWouldWiden(QDir(store).filePath("own.gpg"),
                                      QDir(store).filePath("team")),
           QStringList{planted});
  // Renaming team/ re-encrypts the folder itself: the planted copy in it
  // would gain B under team/'s own list, which moves along.
  QCOMPARE(pass.entriesMoveWouldWiden(QDir(store).filePath("team"),
                                      QDir(store).filePath("team2")),
           QStringList{planted});
  // An entry whose recipients gpg cannot list is asked about.
  QVERIFY(QDir().mkpath(store + QStringLiteral("/odd")));
  QVERIFY(write(QStringLiteral("odd/.gpg-id"), a));
  QVERIFY(write(QStringLiteral("odd/blank.gpg"), QString()));
  QCOMPARE(pass.entriesInitWouldWiden(QStringLiteral("odd"), {ua}),
           QStringList{QDir(store).filePath(QStringLiteral("odd/blank.gpg"))});
  // A folder without a list of its own, inside one with a list, renamed:
  // pass re-encrypts it to that parent's list (A and B), not the store's
  // (A), so the copy only A reads would gain B.
  QVERIFY(QDir().mkpath(store + QStringLiteral("/group/sub")));
  QVERIFY(write(QStringLiteral("group/.gpg-id"), a + QLatin1Char('\n') + b));
  QVERIFY(write(QStringLiteral("group/sub/copy.gpg"), a));
  QCOMPARE(
      pass.entriesMoveWouldWiden(QDir(store).filePath("group/sub"),
                                 QDir(store).filePath("group/sub2")),
      QStringList{QDir(store).filePath(QStringLiteral("group/sub/copy.gpg"))});
  // Renaming an entry in place re-encrypts no folder.
  QVERIFY(pass.entriesMoveWouldWiden(QDir(store).filePath("own.gpg"),
                                     QDir(store).filePath("renamed"))
              .isEmpty());

  // pass runs gpg with the configured GnuPG home: the probe asks that
  // keyring too.
  QFile::remove(homeLog);
  settings.gpgHome = home;
  pass.init(settings);
  pass.updateEnv();
  pass.entriesInitWouldWiden(QStringLiteral("team"), {ua, ub});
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
  AppSettings settings;
  settings.gpgExecutable = gpg;
  settings.passStore = tmp.path();
  ImitatePass native;
  native.init(settings);
  RealPass pass;
  pass.init(settings);
  QCOMPARE(native.recipientArgument(QStringLiteral("bob@example.com")),
           QStringLiteral("<bob@example.com>"));
  QCOMPARE(pass.recipientArgument(QStringLiteral("bob@example.com")),
           QStringLiteral("bob@example.com"));
  // The pass backend's check probes as pass encrypts.
  const QString store = QDir(tmp.path()).filePath(QStringLiteral("store"));
  QVERIFY(QDir().mkpath(store + QStringLiteral("/team")));
  {
    QFile list(store + QStringLiteral("/team/.gpg-id"));
    QVERIFY(list.open(QIODevice::WriteOnly));
    list.write("bob@example.com\n");
    QFile entry(store + QStringLiteral("/team/e.gpg"));
    QVERIFY(entry.open(QIODevice::WriteOnly));
  }
  settings.passStore = store + QLatin1Char('/');
  settings.usePass = true;
  pass.init(settings);
  UserInfo bob;
  bob.key_id = QStringLiteral("bob@example.com");
  bob.enabled = true;
  QFile::remove(log);
  pass.entriesInitWouldWiden(QStringLiteral("team"), {bob});
  QFile f(log);
  QVERIFY(f.open(QIODevice::ReadOnly));
  const QStringList argv =
      QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
  const int r = argv.indexOf(QStringLiteral("-r"));
  QVERIFY(r >= 0);
  QCOMPARE(argv.value(r + 1), QStringLiteral("bob@example.com"));
#endif
}

/**
 * @brief A delete asked for while a Git pull is queued or running is
 *        refused: its link checks saw the store before the pull, which can
 *        turn the folder into a link that `pass rm -rf` then follows (scan
 *        finding ANT-2026-PME28PZX). After the pull it runs.
 */
void tst_realpass::removeIsRefusedWhileAPullIsInFlight() {
#ifdef Q_OS_WIN
  QSKIP("the stand-in pass is a shell script");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString store =
      tmp.filePath(QStringLiteral("store")) + QLatin1Char('/');
  QVERIFY(QDir().mkpath(store + QStringLiteral("team")));
  const QString log = tmp.filePath(QStringLiteral("argv.log"));
  const QString script = tmp.filePath(QStringLiteral("pass"));
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    // A pull that takes a while; every call's arguments on one line.
    f.write(QByteArray("#!/bin/sh\nprintf '%s\\n' \"$*\" >> '") + log.toUtf8() +
            "'\nif [ \"$1 $2\" = 'git pull' ]; then sleep 1; fi\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const auto logged = [&log]() -> QStringList {
    QFile f(log);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
      return {};
    }
    // Without the lookups after a pull (did it merge?) and after a
    // removal (did Git record it?).
    QStringList calls;
    for (const QString &line :
         QString::fromUtf8(f.readAll())
             .split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
      if (!line.startsWith(QLatin1String("git ls-files --unmerged")) &&
          !line.startsWith(QLatin1String("git rev-list --count")) &&
          !line.startsWith(QLatin1String("git status --porcelain"))) {
        calls << line;
      }
    }
    return calls;
  };

  AppSettings s;
  s.passExecutable = script;
  s.passStore = store;
  s.usePass = true;
  s.useGit = true;
  RealPass pass;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy removeSpy(&pass, &Pass::finishedRemove);

  pass.GitPull();
  pass.Remove(QStringLiteral("team/"), true);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Update in progress"));
  QCOMPARE(removeSpy.count(), 1);
  QTRY_VERIFY_WITH_TIMEOUT(pass.isIdle(), 10000);
  QCOMPARE(logged(), QStringList{QStringLiteral("git pull")});

  pass.Remove(QStringLiteral("team/"), true);
  QTRY_VERIFY_WITH_TIMEOUT(logged().size() == 2, 10000);
  QCOMPARE(logged().at(1), QStringLiteral("rm -rf -- team/"));
  QCOMPARE(criticalSpy.count(), 1);
#endif
}

/**
 * @brief A .gpg-id that is a symbolic link to a file that is not there is
 *        refused, for an entry below it and for a folder that holds it.
 *        pass and QtPass both pass over such a list, so the check agreed
 *        with pass; a rename then gives the link its target, and pass reads
 *        lines nobody checked (scan finding ANT-2026-MYROPA32, the "behind
 *        a link" case).
 */
void tst_realpass::aListThatIsALinkToNothingIsRefused() {
#ifdef Q_OS_WIN
  QSKIP("the stand-in pass is a shell script");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString store =
      tmp.filePath(QStringLiteral("store")) + QLatin1Char('/');
  QVERIFY(QDir().mkpath(store + QStringLiteral("team/deep")));
  QVERIFY(QDir().mkpath(store + QStringLiteral("plain")));
  const auto write = [](const QString &path, const QByteArray &bytes) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
  };
  QVERIFY(write(store + QStringLiteral(".gpg-id"), "0123456789ABCDEF\n"));
  QVERIFY(write(store + QStringLiteral("plain/a.gpg"), "x"));
  QVERIFY(write(store + QStringLiteral("team/deep/b.gpg"), "x"));
  // The link's target is to come from a rename of wifi.gpg.
  QVERIFY(write(store + QStringLiteral("team/wifi.gpg"), "--some-option\n"));
  QVERIFY(QFile::link(QStringLiteral("wlan.gpg"),
                      store + QStringLiteral("team/.gpg-id")));
  QVERIFY(!QFileInfo::exists(store + QStringLiteral("team/.gpg-id")));

  const QString log = tmp.filePath(QStringLiteral("argv.log"));
  const QString script = tmp.filePath(QStringLiteral("pass"));
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(QByteArray("#!/bin/sh\nprintf '%s\\n' \"$*\" >> '") + log.toUtf8() +
            "'\ncat > /dev/null\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  AppSettings s;
  s.passExecutable = script;
  s.passStore = store;
  s.usePass = true;
  RealPass pass;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy failedSpy(&pass, &Pass::insertFailed);

  // An entry below the link, two folders down.
  pass.Insert(QStringLiteral("team/deep/new"), QStringLiteral("secret\n"),
              false);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Recipient list reads differently"));
  QVERIFY2(criticalSpy.first().at(1).toString().contains(
               QStringLiteral("a link to a file that is not there")),
           qPrintable(criticalSpy.first().at(1).toString()));
  QCOMPARE(failedSpy.count(), 1);

  // Below folders the insert would make: the walk up must not stop at one
  // that is not there yet.
  pass.Insert(QStringLiteral("team/not/yet/new"), QStringLiteral("secret\n"),
              false);
  QCOMPARE(criticalSpy.count(), 2);
  QCOMPARE(failedSpy.count(), 2);

  // The rename that would give the link its target.
  pass.Move(store + QStringLiteral("team/wifi.gpg"),
            store + QStringLiteral("team/wlan.gpg"), false);
  QCOMPARE(criticalSpy.count(), 3);

  // A folder that holds the link.
  pass.Move(store + QStringLiteral("team"), store + QStringLiteral("moved"),
            false);
  QCOMPARE(criticalSpy.count(), 4);

  QTest::qWait(200);
  QVERIFY2(!QFile::exists(log), "pass must not run");

  // Away from the link nothing is refused.
  pass.Insert(QStringLiteral("plain/new"), QStringLiteral("secret\n"), false);
  QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(log), 10000);
  QCOMPARE(criticalSpy.count(), 4);
#endif
}

/**
 * @brief Scan finding ANT-2026-L2LXMCPM on 1.8: pass stages a new entry with
 *        a plain `git add`, which a pushed `*.gpg` rule turns into nothing,
 *        and exits 0. The save is reported as not committed when the status
 *        lists the entry, and not when it does not.
 */
void tst_realpass::anInsertGitDidNotRecordIsReported() {
#ifdef Q_OS_WIN
  QSKIP("the stand-in pass is a shell script");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString store =
      tmp.filePath(QStringLiteral("store")) + QLatin1Char('/');
  QVERIFY(QDir().mkpath(store + QStringLiteral("team")));
  {
    QFile list(store + QStringLiteral(".gpg-id"));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QVERIFY(list.write("0123456789ABCDEF\n") > 0);
  }
  // Answers git status with STATUS (a file next to it), and logs the rest.
  const QString status = tmp.filePath(QStringLiteral("STATUS"));
  const QString log = tmp.filePath(QStringLiteral("argv.log"));
  const QString script = tmp.filePath(QStringLiteral("pass"));
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(QByteArray("#!/bin/sh\nprintf '%s\\n' \"$*\" >> '") + log.toUtf8() +
            "'\nif [ \"$1 $2\" = 'git status' ]; then cat '" + status.toUtf8() +
            "' 2>/dev/null; exit 0; fi\n"
            "cat > /dev/null\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const auto answer = [&status](const QByteArray &bytes) {
    QFile f(status);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
  };
  AppSettings s;
  s.passExecutable = script;
  s.passStore = store;
  s.usePass = true;
  s.useGit = true;
  RealPass pass;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy insertedSpy(&pass, &Pass::finishedInsert);

  QVERIFY(answer(QByteArray("!! team/new.gpg") + '\0'));
  pass.Insert(QStringLiteral("team/new"), QStringLiteral("secret\n"), false);
  QVERIFY(insertedSpy.count() == 1 || insertedSpy.wait(5000));
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Saved, not committed"));
  QVERIFY2(criticalSpy.first().at(1).toString().contains(
               QStringLiteral("!! team/new.gpg")),
           qPrintable(criticalSpy.first().at(1).toString()));
  {
    QFile f(log);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QVERIFY2(f.readAll().contains("git status --porcelain -z "
                                  "--untracked-files=all --ignored -- "
                                  "team/new.gpg"),
             "the status is asked for the entry");
  }

  // Committed: the status says nothing, and so does QtPass.
  QVERIFY(answer(QByteArray()));
  pass.Insert(QStringLiteral("team/other"), QStringLiteral("secret\n"), false);
  QVERIFY(insertedSpy.count() == 2 || insertedSpy.wait(5000));
  QCOMPARE(criticalSpy.count(), 1);
#endif
}

/**
 * @brief Scan finding ANT-2026-V9DS85ER on 1.8, the rest: as an insert
 *        (#2539), a `pass rm`, `mv` or `cp` that exits 0 is checked with
 *        `git status`; a removal Git did not commit, or an entry it did not
 *        record where pass wrote it, is reported. Other files in a folder
 *        are left out.
 */
void tst_realpass::aRemoveMoveOrCopyGitDidNotRecordIsReported() {
#ifdef Q_OS_WIN
  QSKIP("the stand-in pass is a shell script");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString store =
      tmp.filePath(QStringLiteral("store")) + QLatin1Char('/');
  QVERIFY(QDir().mkpath(store + QStringLiteral("team")));
  for (const QString &name :
       {QStringLiteral(".gpg-id"), QStringLiteral("team/wifi.gpg")}) {
    QFile f(store + name);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write("0123456789ABCDEF\n") > 0);
  }
  // Answers git status with STATUS (a file next to it), and logs the rest.
  const QString status = tmp.filePath(QStringLiteral("STATUS"));
  const QString log = tmp.filePath(QStringLiteral("argv.log"));
  const QString script = tmp.filePath(QStringLiteral("pass"));
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(QByteArray("#!/bin/sh\nprintf '%s\\n' \"$*\" >> '") + log.toUtf8() +
            "'\nif [ \"$1 $2\" = 'git status' ]; then cat '" + status.toUtf8() +
            "' 2>/dev/null; exit 0; fi\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const auto answer = [&status](const QByteArray &bytes) {
    QFile f(status);
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
  };
  const auto asked = [&log](const QByteArray &tail) {
    QFile f(log);
    return f.open(QIODevice::ReadOnly) &&
           f.readAll().contains("git status --porcelain -z "
                                "--untracked-files=all --ignored -- " +
                                tail + "\n");
  };
  AppSettings s;
  s.passExecutable = script;
  s.passStore = store;
  s.usePass = true;
  s.useGit = true;
  RealPass pass;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy removedSpy(&pass, &Pass::finishedRemove);
  QSignalSpy movedSpy(&pass, &Pass::finishedMove);
  QSignalSpy copiedSpy(&pass, &Pass::finishedCopy);

  // An entry removed and the removal not committed.
  QVERIFY(answer(QByteArray(" D team/wifi.gpg") + '\0'));
  pass.Remove(QStringLiteral("team/wifi"), false);
  QVERIFY(removedSpy.count() == 1 || removedSpy.wait(5000));
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.last().at(0).toString(),
           QStringLiteral("Deleted, not committed"));
  QVERIFY(criticalSpy.last().at(1).toString().contains(
      QStringLiteral(" D team/wifi.gpg")));
  QVERIFY2(asked("team/wifi.gpg"), "the status is asked for the entry");

  // A folder: only a removal of what pass writes counts.
  QVERIFY(answer(QByteArray("!! team/.DS_Store") + '\0'));
  pass.Remove(QStringLiteral("team/"), true);
  QVERIFY(removedSpy.count() == 2 || removedSpy.wait(5000));
  QCOMPARE(criticalSpy.count(), 1);
  QVERIFY2(asked("team"), "the status is asked for the folder");
  QVERIFY(answer(QByteArray("D  team/a.gpg") + '\0'));
  pass.Remove(QStringLiteral("team/"), true);
  QVERIFY(removedSpy.count() == 3 || removedSpy.wait(5000));
  QCOMPARE(criticalSpy.count(), 2);

  // A move whose entry Git did not record where pass wrote it.
  QVERIFY(answer(QByteArray("?? renamed.gpg") + '\0'));
  pass.Move(store + QStringLiteral("team/wifi.gpg"),
            store + QStringLiteral("renamed"), false);
  QVERIFY(movedSpy.count() == 1 || movedSpy.wait(5000));
  QCOMPARE(criticalSpy.count(), 3);
  QCOMPARE(criticalSpy.last().at(0).toString(),
           QStringLiteral("Saved, not committed"));
  QVERIFY2(asked("renamed.gpg"), "the status is asked where pass writes");

  // A copy Git recorded: nothing to say.
  QVERIFY(answer(QByteArray()));
  pass.Copy(store + QStringLiteral("team/wifi.gpg"),
            store + QStringLiteral("copied"), false);
  QVERIFY(copiedSpy.count() == 1 || copiedSpy.wait(5000));
  QCOMPARE(criticalSpy.count(), 3);
#endif
}

/**
 * @brief Scan finding ANT-2026-MYROPA32 on 1.8, the unreadable-name case: a
 *        folder whose name is not valid UTF-8 hides from Qt's walk what
 *        lies behind it (a recipient list that gives gpg an option), while
 *        pass's find walks into it and re-encrypts there. Init and Move of
 *        a tree that holds such a name are refused before pass runs.
 */
void tst_realpass::aFolderNamedOutsideUtf8IsRefused() {
#ifndef Q_OS_UNIX
  QSKIP("names are UTF-16 there");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString store =
      tmp.filePath(QStringLiteral("store")) + QLatin1Char('/');
  QVERIFY(QDir().mkpath(store + QStringLiteral("team")));
  const QByteArray hidden =
      QFile::encodeName(store + QStringLiteral("team/")) + "bad\xff";
  if (::mkdir(hidden.constData(), 0700) != 0) {
    QSKIP("the file system takes only valid UTF-8 names");
  }
  {
    // Written by bytes: the decoded name is not the folder's.
    FILE *f = ::fopen((hidden + "/.gpg-id").constData(), "w");
    QVERIFY(f != nullptr);
    ::fputs("--some-option\n", f);
    ::fclose(f);
  }
  const QString log = tmp.filePath(QStringLiteral("argv.log"));
  const QString script = tmp.filePath(QStringLiteral("pass"));
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(QByteArray("#!/bin/sh\nprintf '%s\\n' \"$*\" >> '") + log.toUtf8() +
            "'\ncat > /dev/null\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  AppSettings s;
  s.passExecutable = script;
  s.passStore = store;
  s.usePass = true;
  RealPass pass;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy criticalSpy(&pass, &Pass::critical);

  UserInfo alice;
  alice.key_id = QStringLiteral("0123456789ABCDEF");
  alice.enabled = true;
  pass.Init(store + QStringLiteral("team"), {alice});
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Cannot check the recipient lists"));

  pass.Move(store + QStringLiteral("team"), store + QStringLiteral("moved"),
            false);
  QCOMPARE(criticalSpy.count(), 2);
  QCOMPARE(criticalSpy.at(1).at(0).toString(),
           QStringLiteral("Cannot check the recipient lists"));
  QTest::qWait(200);
  QVERIFY2(!QFileInfo::exists(log), "pass must not have run");
#endif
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

  RealPass pass;
  QSignalSpy done(&pass, &Pass::finishedGitPush);
  QSignalSpy failed(&pass, &Pass::processErrorExit);
  const auto deliver = [&pass](const QString &err) {
    return QMetaObject::invokeMethod(
        &pass, "finished", Qt::DirectConnection, Q_ARG(int, Enums::GIT_PUSH),
        Q_ARG(int, 0), Q_ARG(QString, QString()), Q_ARG(QString, err));
  };
  QVERIFY(deliver(rejected));
  QCOMPARE(done.count(), 0);
  QCOMPARE(failed.count(), 1);
  QCOMPARE(failed.first().at(1).toString(), rejected);

  QVERIFY(deliver(pushed));
  QCOMPARE(done.count(), 1);
  QCOMPARE(failed.count(), 1);
}

QTEST_MAIN(tst_realpass)
/**
 * @brief Scan ANT-2026-4PDU903C, the rest for the pass backend on 1.8: a
 *        push that failed before any ref line (the remote unreachable, a
 *        login refused) has no "[rejected]" to see, and pass exits 0. When
 *        HEAD is still ahead of where the branch pushes to, it is a failure.
 */
void tst_realpass::aPushThatLeftCommitsIsAFailure() {
#ifdef Q_OS_WIN
  QSKIP("the stand-in pass is a shell script");
#else
  const QString gitExe = QStandardPaths::findExecutable(QStringLiteral("git"));
  if (gitExe.isEmpty()) {
    QSKIP("git not installed");
  }
  QTemporaryDir root;
  QVERIFY(root.isValid());
  const auto git = [&gitExe](const QString &dir, const QStringList &args) {
    QProcess p;
    p.setWorkingDirectory(dir);
    p.start(gitExe, args);
    return p.waitForFinished() && p.exitStatus() == QProcess::NormalExit &&
           p.exitCode() == 0;
  };
  const QString store = root.filePath(QStringLiteral("store"));
  const QString remote = root.filePath(QStringLiteral("remote.git"));
  QVERIFY(QDir().mkpath(store));
  QVERIFY(git(store, {"init", "-q"}));
  QVERIFY(git(store, {"config", "user.name", "t"}));
  QVERIFY(git(store, {"config", "user.email", "t@example.org"}));
  QVERIFY(git(store, {"config", "commit.gpgsign", "false"}));
  QVERIFY(git(root.path(), {"init", "-q", "--bare", remote}));
  const auto commit = [&](const QString &name) {
    QFile entry(store + QLatin1Char('/') + name);
    return entry.open(QIODevice::WriteOnly) && entry.write("cipher") > 0 &&
           (entry.close(), true) && git(store, {"add", "-A"}) &&
           git(store, {"commit", "-q", "-m", name});
  };
  QVERIFY(commit(QStringLiteral("a.gpg")));
  QVERIFY(git(store, {"remote", "add", "origin", remote}));
  QVERIFY(git(store, {"push", "-q", "-u", "origin", "HEAD"}));
  // A save after that, which the push did not bring over.
  QVERIFY(commit(QStringLiteral("b.gpg")));

  // pass runs git in the store for `pass git`, and exits 0 whatever it did.
  const QString script = root.filePath(QStringLiteral("pass"));
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\ncd \"$PASSWORD_STORE_DIR\" || exit 1\n"
            "if [ \"$1\" = git ]; then shift; git \"$@\"; fi\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  AppSettings s;
  s.passExecutable = script;
  s.passStore = store + QLatin1Char('/');
  s.usePass = true;
  s.useGit = true;
  RealPass pass;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy done(&pass, &Pass::finishedGitPush);
  QSignalSpy failed(&pass, &Pass::processErrorExit);
  const auto deliver = [&pass](const QString &err) {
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
  QVERIFY(git(store, {"push", "-q"}));
  QVERIFY(deliver(QString()));
  QCOMPARE(done.count(), 1);
  QCOMPARE(failed.count(), 1);

  // Without a place to push to, nothing to compare with: as before.
  QVERIFY(git(store, {"branch", "-q", "--unset-upstream"}));
  QVERIFY(deliver(QString()));
  QCOMPARE(done.count(), 2);
  QCOMPARE(failed.count(), 1);
#endif
}

/**
 * @brief Scan ANT-2026-4PDU903C, the pull for the pass backend on 1.8:
 *        `pass git pull` exits 0 whatever git did, so a pull that stopped
 *        on a conflict, or would not merge at all, was taken for done.
 *        Files left unmerged, or upstream commits HEAD does not have, make
 *        it a failure, in the queued pull and in the one before an edit.
 */
void tst_realpass::aPullThatLeftChangesOutIsAFailure() {
#ifdef Q_OS_WIN
  QSKIP("the stand-in pass is a shell script");
#else
  const QString gitExe = QStandardPaths::findExecutable(QStringLiteral("git"));
  if (gitExe.isEmpty()) {
    QSKIP("git not installed");
  }
  QTemporaryDir root;
  QVERIFY(root.isValid());
  const auto git = [&gitExe](const QString &dir, const QStringList &args) {
    QProcess p;
    p.setWorkingDirectory(dir);
    p.start(gitExe, args);
    return p.waitForFinished() && p.exitStatus() == QProcess::NormalExit &&
           p.exitCode() == 0;
  };
  const auto identity = [&git](const QString &dir) {
    return git(dir, {"config", "user.name", "t"}) &&
           git(dir, {"config", "user.email", "t@example.org"}) &&
           git(dir, {"config", "commit.gpgsign", "false"});
  };
  const auto commit = [&git](const QString &dir, const QByteArray &bytes) {
    QFile entry(dir + QStringLiteral("/a.gpg"));
    return entry.open(QIODevice::WriteOnly) &&
           entry.write(bytes) == bytes.size() && (entry.close(), true) &&
           git(dir, {"add", "-A"}) && git(dir, {"commit", "-q", "-m", "c"});
  };
  const QString store = root.filePath(QStringLiteral("store"));
  const QString remote = root.filePath(QStringLiteral("remote.git"));
  const QString other = root.filePath(QStringLiteral("other"));
  QVERIFY(QDir().mkpath(store));
  QVERIFY(git(store, {"init", "-q"}) && identity(store));
  QVERIFY(git(store, {"config", "pull.rebase", "false"}));
  QVERIFY(git(root.path(), {"init", "-q", "--bare", remote}));
  QVERIFY(commit(store, "one"));
  QVERIFY(git(store, {"remote", "add", "origin", remote}));
  QVERIFY(git(store, {"push", "-q", "-u", "origin", "HEAD"}));
  // Another device changes the same entry and pushes; this one too.
  QVERIFY(git(root.path(), {"clone", "-q", remote, other}) && identity(other));
  QVERIFY(commit(other, "theirs"));
  QVERIFY(git(other, {"push", "-q"}));
  QVERIFY(commit(store, "ours"));
  QVERIFY(git(store, {"fetch", "-q"}));

  // As pass: git for `pass git`, and exit 0 whatever it did.
  const QString script = root.filePath(QStringLiteral("pass"));
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\ncd \"$PASSWORD_STORE_DIR\" || exit 1\n"
            "if [ \"$1\" = git ]; then shift; git \"$@\"; fi\nexit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  AppSettings s;
  s.passExecutable = script;
  s.passStore = store + QLatin1Char('/');
  s.usePass = true;
  s.useGit = true;
  RealPass pass;
  pass.init(s);
  pass.updateEnv();
  QSignalSpy done(&pass, &Pass::finishedGitPull);
  QSignalSpy failed(&pass, &Pass::processErrorExit);
  QSignalSpy status(&pass, &Pass::statusMsg);
  const auto deliver = [&pass](const QString &out) {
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
  pass.GitPull_b();
  QVERIFY2(status.count() == 1 && status.first().at(0).toString().contains(
                                      QStringLiteral("a.gpg")),
           status.isEmpty() ? "no status message"
                            : qPrintable(status.first().at(0).toString()));
  // Files left unmerged.
  QVERIFY(deliver(QString()));
  QCOMPARE(failed.count(), 3);

  // Once the remote's commit is in, the same exit 0 is a pull that went
  // through.
  QVERIFY(git(store, {"merge", "--abort"}));
  QVERIFY(git(store, {"reset", "-q", "--hard", "@{u}"}));
  QVERIFY(deliver(QString()));
  QCOMPARE(done.count(), 1);
  QCOMPARE(failed.count(), 3);

  // Without an upstream, nothing to compare with: as before.
  QVERIFY(git(store, {"branch", "-q", "--unset-upstream"}));
  QVERIFY(deliver(QString()));
  QCOMPARE(done.count(), 2);
  QCOMPARE(failed.count(), 3);
#endif
}

#include "tst_realpass.moc"
