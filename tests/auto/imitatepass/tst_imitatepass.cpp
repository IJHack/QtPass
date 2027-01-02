// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @brief Tests for ImitatePass::reencryptPath() running on a worker thread.
 *
 * No real gpg is needed: the gpg executable points at a path that cannot be
 * started (or, on Unix, at a shell script that sleeps and fails), so every
 * file "fails" to re-encrypt in a controlled way. That is enough to check the
 * threading contract: startReencryptPath() is emitted synchronously, the loop
 * runs off the calling thread, progress is reported per file, per-file
 * failures are aggregated into a single critical(), a cancel stops between
 * files, and endReencryptPath() always closes the run.
 *
 * A third pair uses a fake gpg that blocks (sleeps) to check that a cancel,
 * and destroying the ImitatePass, make the worker end the process in
 * progress instead of waiting for it: the cancel only sets a flag, the
 * worker's wait loop terminates and, if need be, kills its own child.
 *
 * A second group swaps in a recording fake gpg to check the argv QtPass hands
 * to gpg on encryption: every encrypt call must carry --no-encrypt-to (and
 * --compress-algo=none, as pass(1) does) so a user's gpg.conf cannot add a
 * recipient that the .gpg-id does not list.
 *
 * A third group swaps in a recording fake git as well, with autoPush on, to
 * check that a run in which every file re-encrypted is pushed while a run with
 * a failed file is not: pushing the partial store would publish recipient
 * metadata that does not match all encrypted files.
 */

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QMap>
#include <QProcess>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextStream>
#include <QtTest>
#ifndef Q_OS_WIN
#include <csignal>
#endif
#include <algorithm>
#ifndef Q_OS_WIN
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "../../../src/entryrecord.h"
#include "../../../src/gpgidgeneration.h"
#include "../../../src/imitatepass.h"
#include "../../../src/passbackendfactory.h"
#include "../../../src/realpass.h"
#include "../../../src/util.h"
#include "../testsettings.h"

namespace {
/// Exposes queueInsert() so a test can simulate an insert whose report never
/// arrives (the "No such transaction" path), to check it heals when the queue
/// drains.
class LeakyImitatePass : public ImitatePass {
public:
  void leakOneInsertReport() { queueInsert(); }
};
} // namespace

class tst_imitatepass : public QObject {
  Q_OBJECT

  /// A gpg path that can never be started, so every gpg call fails fast.
  static QString unstartableGpg() {
    return QStringLiteral("/nonexistent/qtpass-test-no-such-gpg");
  }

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

  /// Write a fake gpg that touches @p marker and then blocks for @p seconds.
  /// `exec` so the SIGTERM the worker's terminate() sends lands on the sleep
  /// itself rather than on a shell that would leave it behind. Returns the
  /// script path, or an empty string on failure.
  static QString writeBlockingGpg(const QString &dir, const QString &marker,
                                  int seconds, bool ignoreTerm = false) {
    const QString script = QDir(dir).filePath("blocking-gpg.sh");
    QFile f(script);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
      return {};
    QTextStream out(&f);
    out << "#!/bin/sh\n"
        << ": > '" << marker << "'\n";
    if (ignoreTerm) {
      // Stay in the shell (no exec) so the trap applies to the process the
      // worker terminate()s; sleep runs as a child and is left to exit on its
      // own.
      out << "trap '' TERM\n"
          << "sleep " << seconds << "\n";
    } else {
      out << "exec sleep " << seconds << "\n";
    }
    out.flush();
    f.close();
    if (!QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                           QFile::ExeOwner))
      return {};
    return script;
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
  /// the --output path. Returns the script path, or an empty string.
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
        << "  case \"$a\" in -d) mode=decrypt;; -eq) mode=encrypt;; esac\n"
        << "  [ \"$prev\" = '--output' ] && outfile=\"$a\"\n"
        << "  prev=\"$a\"\n"
        << "done\n"
        << "case \"$mode\" in\n"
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

  /// Write a fake git that appends every argv it receives to @p logPath and
  /// succeeds silently, so `status --porcelain` reports a clean tree and no
  /// backup commit is attempted. Returns the script path, or an empty string.
  static QString writeRecordingGit(const QString &dir, const QString &logPath) {
    const QString script = QDir(dir).filePath(QStringLiteral("record-git.sh"));
    QFile f(script);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
      return {};
    QTextStream out(&f);
    out << "#!/bin/sh\n"
        << "printf '%s\\n' \"$*\" >> '" << logPath << "'\n"
        << "exit 0\n";
    out.flush();
    f.close();
    if (!QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                           QFile::ExeOwner))
      return {};
    return script;
  }

  static const inline QString kSigner =
      QStringLiteral("0123456789ABCDEF0123456789ABCDEF01234567");

  /// A fake gpg like writeRecordingGpg() that also answers `--verify` with a
  /// VALIDSIG by kSigner and, if @p swapGpgIdTo is not empty, overwrites the
  /// store's .gpg-id with that recipient while "verifying": the attacker who
  /// wins the race between the signature check and the read.
  static QString writeSigningGpg(const QString &dir, const QString &logPath,
                                 const QString &swapGpgIdTo = QString()) {
    const QString script = QDir(dir).filePath(QStringLiteral("sign-gpg.sh"));
    QFile f(script);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
      return {};
    QTextStream out(&f);
    out << "#!/bin/sh\n"
        << "printf '%s\\n' \"$*\" >> '" << logPath << "'\n"
        << "mode=''; outfile=''; prev=''\n"
        << "for a in \"$@\"; do\n"
        << "  case \"$a\" in -d) mode=decrypt;; -eq) mode=encrypt;; "
           "--verify) mode=verify;; --detach-sign) mode=sign;; "
           "--list-secret-keys) mode=seckeys;; --list-keys) mode=listkeys;; "
           "esac\n"
        << "  [ \"$prev\" = '--output' ] && outfile=\"$a\"\n"
        << "  prev=\"$a\"\n"
        << "done\n"
        << "case \"$mode\" in\n"
        << "  decrypt) printf 'plaintext\\n';;\n"
        << "  encrypt) cat >/dev/null; printf 'ciphertext\\n' > "
           "\"$outfile\";;\n"
        << "  sign) cat >/dev/null; printf 'sig' > \"$outfile\";;\n"
        << "  seckeys) printf 'sec:u:4096:1:X:1::::::scSC:::+:\\nfpr:::::::::"
        << kSigner
        << ":\\n';;\n"
        // The one key block that holds the signing key (GpgIdSigner checks).
        << "  listkeys) printf 'pub:u:4096:1:X:1:::u:::scSC:\\n';;\n"
        << "  verify) cat >/dev/null\n";
    if (!swapGpgIdTo.isEmpty()) {
      out << "    printf '" << swapGpgIdTo << "\\n' > '"
          << QDir(dir).filePath(".gpg-id") << "'\n";
    }
    out << "    printf '[GNUPG:] VALIDSIG " << kSigner
        << " 2026-09-19 1758200000 0 4 0 1 10 00 " << kSigner << "\\n';;\n"
        << "esac\n"
        << "exit 0\n";
    out.flush();
    f.close();
    if (!QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                           QFile::ExeOwner))
      return {};
    return script;
  }

  /// A fake git that logs argv and exits with @p code when the subcommand
  /// is @p failOn, 0 otherwise; `diff --cached --quiet` reports "there is
  /// something to commit" (exit 1) so the commit path is taken. 128 is
  /// git's fatal error; 1 is what `ls-files --error-unmatch` says for a
  /// path it does not track.
  static QString writeGitFailingOn(const QString &dir, const QString &logPath,
                                   const QString &failOn, int code = 128) {
    const QString script = QDir(dir).filePath(QStringLiteral("fail-git.sh"));
    QFile f(script);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
      return {};
    QTextStream out(&f);
    out << "#!/bin/sh\n"
        << "printf '%s\\n' \"$*\" >> '" << logPath << "'\n"
        << "case \"$*\" in\n"
        << "  *' diff --cached --quiet'*) exit 1;;\n";
    if (!failOn.isEmpty())
      out << "  *' " << failOn << " '*|*' " << failOn << "') exit " << code
          << ";;\n";
    out << "esac\n"
        << "exit 0\n";
    out.flush();
    f.close();
    if (!QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                           QFile::ExeOwner))
      return {};
    return script;
  }

  /// A fake gpg like writeSigningGpg() whose behaviour for one or more of the
  /// modes decrypt, encrypt, verify, sign and seckeys is replaced by the
  /// shell in @p overrides (the rest keep the cooperating default). The
  /// shell sees $outfile (the --output argument) and $last (the last
  /// argument: the file being decrypted, say). Returns the script path, or
  /// an empty string on failure.
  static QString writeCustomGpg(const QString &dir, const QString &logPath,
                                const QMap<QString, QString> &overrides) {
    const QString script = QDir(dir).filePath(QStringLiteral("custom-gpg.sh"));
    QFile f(script);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
      return {};
    QMap<QString, QString> body{
        {QStringLiteral("decrypt"), QStringLiteral("printf 'plaintext\\n'")},
        {QStringLiteral("encrypt"),
         QStringLiteral(
             "cat >/dev/null; printf 'ciphertext\\n' > \"$outfile\"")},
        {QStringLiteral("sign"),
         QStringLiteral("cat >/dev/null; printf 'sig' > \"$outfile\"")},
        {QStringLiteral("seckeys"),
         QStringLiteral(
             "printf 'sec:u:4096:1:X:1::::::scSC:::+:\\nfpr:::::::::%1:\\n'")
             .arg(kSigner)},
        // The one key block that holds the signing key (GpgIdSigner checks).
        {QStringLiteral("listkeys"),
         QStringLiteral("printf 'pub:u:4096:1:X:1:::u:::scSC:\\n'")},
        {QStringLiteral("verify"),
         QStringLiteral("cat >/dev/null; printf '[GNUPG:] VALIDSIG %1 "
                        "2026-09-19 1758200000 0 4 0 1 10 00 %1\\n'")
             .arg(kSigner)}};
    for (auto it = overrides.cbegin(); it != overrides.cend(); ++it)
      body[it.key()] = it.value();
    QTextStream out(&f);
    out << "#!/bin/sh\n"
        << "printf '%s\\n' \"$*\" >> '" << logPath << "'\n"
        << "mode=''; outfile=''; prev=''; last=''\n"
        << "for a in \"$@\"; do\n"
        << "  case \"$a\" in -d) mode=decrypt;; -eq) mode=encrypt;; "
           "--verify) mode=verify;; --detach-sign) mode=sign;; "
           "--list-secret-keys) mode=seckeys;; --list-keys) mode=listkeys;; "
           "esac\n"
        << "  [ \"$prev\" = '--output' ] && outfile=\"$a\"\n"
        << "  prev=\"$a\"; last=\"$a\"\n"
        << "done\n"
        << "case \"$mode\" in\n";
    for (auto it = body.cbegin(); it != body.cend(); ++it)
      out << "  " << it.key() << ") " << it.value() << ";;\n";
    out << "esac\n"
        << "exit 0\n";
    out.flush();
    f.close();
    if (!QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                           QFile::ExeOwner))
      return {};
    return script;
  }

  /// A fake git that logs argv, runs the shell `case` arms in @p arms against
  /// "$*" (each arm may print or `exit`) and otherwise exits 0. Returns the
  /// script path, or an empty string on failure.
  static QString writeScriptedGit(const QString &dir, const QString &logPath,
                                  const QString &arms) {
    const QString script =
        QDir(dir).filePath(QStringLiteral("scripted-git.sh"));
    QFile f(script);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
      return {};
    QTextStream out(&f);
    out << "#!/bin/sh\n"
        << "printf '%s\\n' \"$*\" >> '" << logPath << "'\n"
        << "case \"$*\" in\n"
        << arms << "\n"
        << "esac\n"
        << "exit 0\n";
    out.flush();
    f.close();
    if (!QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                           QFile::ExeOwner))
      return {};
    return script;
  }

  /// An enabled recipient with the given key, with or without a secret key.
  static UserInfo user(const QString &keyId, bool haveSecret = true) {
    UserInfo u;
    u.key_id = keyId;
    u.enabled = true;
    u.have_secret = haveSecret;
    return u;
  }

  /// Read a whole file; empty when it cannot be opened.
  static QByteArray contentsOf(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
      return {};
    return f.readAll();
  }

  /// Every logged gpg call, one QStringList of arguments per call.
  /// The git calls the fake logged, without the `config --get
  /// pass.signcommits` query before each commit: these tests are about
  /// what git is asked to change (signing has its own test in tst_util).
  static QList<QStringList> loggedCalls(const QString &logPath) {
    QList<QStringList> calls;
    QFile f(logPath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
      return calls;
    for (const QString &line :
         QString::fromUtf8(f.readAll()).split(QLatin1Char('\n')))
      // The read-only "is a rebase/merge in progress?" probe
      // (refuseUnfinishedGitOperation()) runs before every store-changing op;
      // it is not part of what these tests count. The dedicated guard tests
      // check it through its refusal, not the git log.
      if (!line.isEmpty() &&
          !line.contains(QLatin1String("pass.signcommits")) &&
          !line.contains(QLatin1String("--git-path")))
        calls << line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
    return calls;
  }

  /// Whether any of @p calls is a `git push`.
  static bool hasPush(const QList<QStringList> &calls) {
    for (const QStringList &c : calls)
      if (c.contains(QStringLiteral("push")))
        return true;
    return false;
  }

  /// Every value that follows a -r in @p argv, in order.
  static QStringList recipientsOf(const QStringList &argv) {
    QStringList out;
    for (int i = 0; i + 1 < argv.size(); ++i)
      if (argv.at(i) == QStringLiteral("-r"))
        out << argv.at(i + 1);
    return out;
  }

  /// Only the encrypt (-eq) calls out of @p calls.
  static QList<QStringList> encryptCalls(const QList<QStringList> &calls) {
    QList<QStringList> out;
    for (const QStringList &c : calls)
      if (c.contains(QStringLiteral("-eq")))
        out << c;
    return out;
  }

  /// Signals emitted from the worker are recorded through queued connections
  /// on the test thread, so the lists are only touched from one thread.
  struct Recorder {
    QList<QPair<int, int>> progress;
    QStringList criticals;
    QStringList statusMessages;
  };
  static void record(ImitatePass &pass, QObject &ctx, Recorder &rec) {
    connect(
        &pass, &ImitatePass::reencryptProgress, &ctx,
        [&rec](int cur, int total) { rec.progress.append({cur, total}); },
        Qt::QueuedConnection);
    connect(
        &pass, &Pass::critical, &ctx,
        [&rec](const QString &, const QString &msg) { rec.criticals << msg; },
        Qt::QueuedConnection);
    connect(
        &pass, &Pass::statusMsg, &ctx,
        [&rec](const QString &msg, int) { rec.statusMessages << msg; },
        Qt::QueuedConnection);
  }

  /// Run reencryptPath() on @p storeDir with the recording fake gpg and
  /// collect what it reported.
  /// Returns false when the run did not finish in time.
  static bool runReencrypt(const QString &storeDir, Recorder &rec,
                           int *encrypts, bool *aborted) {
    const QString logPath = QDir(storeDir).filePath("gpg-argv.log");
    const QString fakeGpg = writeRecordingGpg(storeDir, logPath);
    ImitatePass pass;
    pass.init(settingsFor(storeDir, fakeGpg));
    QObject ctx;
    record(pass, ctx, rec);
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.reencryptPath(storeDir);
    const bool finished = endSpy.count() > 0 || endSpy.wait(15000);
    QCoreApplication::processEvents();
    *encrypts = encryptCalls(loggedCalls(logPath)).size();
    *aborted = !rec.criticals.isEmpty();
    return finished;
  }

  /**
   * @brief Run reencryptPath() on a one-entry store with the fake gpg at
   * @p fakeGpg and check the failure contract: the entry is reported as failed
   * in the aggregated dialog, the summary counts one failure, and no temporary
   * or backup is left. The recorded signals and gpg calls are handed back.
   */
  static void expectSingleFailureLeavesEntryIntact(const QString &storeDir,
                                                   const QString &fakeGpg,
                                                   QStringList *criticals,
                                                   QStringList *statusMessages,
                                                   QList<QStringList> *gpgCalls,
                                                   const QString &logPath) {
    ImitatePass pass;
    pass.init(settingsFor(storeDir, fakeGpg));
    QObject ctx;
    Recorder rec;
    record(pass, ctx, rec);
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.reencryptPath(storeDir);
    QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
    QCoreApplication::processEvents();
    *criticals = rec.criticals;
    *statusMessages = rec.statusMessages;
    *gpgCalls = loggedCalls(logPath);
    const QStringList leftovers = QDir(storeDir).entryList(
        {QStringLiteral("*.tmp"), QStringLiteral("*.bak")},
        QDir::Files | QDir::System | QDir::Hidden);
    QVERIFY2(leftovers.isEmpty(), qPrintable(leftovers.join(' ')));
    QVERIFY2(std::any_of(criticals->cbegin(), criticals->cend(),
                         [](const QString &m) {
                           return m.contains("could not be re-encrypted") &&
                                  m.contains("entry0.gpg");
                         }),
             qPrintable(criticals->join(" | ")));
    QVERIFY2(!statusMessages->isEmpty() &&
                 statusMessages->last().contains(QStringLiteral("1 failed")),
             qPrintable(statusMessages->join(" | ")));
  }

  /// Re-encrypt @p storeDir with the recording fake gpg and the fake git at
  /// @p fakeGit, autoPush on (and autoPull as given), and hand back what was
  /// recorded: the signals, every git call and the number of encrypt calls.
  /// With @p expectPush the push that closes a clean run is waited for too,
  /// so it is among the git calls; without it a push that must not happen
  /// gets a grace period to show up. Returns false when the run (or the
  /// expected push) did not finish in time.
  static bool runReencryptWithGit(const QString &storeDir,
                                  const QString &fakeGit, Recorder &rec,
                                  QList<QStringList> *gitCalls, int *encrypts,
                                  bool autoPull = false,
                                  bool expectPush = false) {
    const QString gpgLog = QDir(storeDir).filePath("gpg-argv.log");
    const QString gitLog = QDir(storeDir).filePath("git-argv.log");
    const QString fakeGpg = writeRecordingGpg(storeDir, gpgLog);
    if (fakeGpg.isEmpty())
      return false;
    ImitatePass pass;
    AppSettings s = settingsFor(storeDir, fakeGpg);
    s.useGit = true;
    s.gitExecutable = fakeGit;
    s.autoPush = true;
    s.autoPull = autoPull;
    pass.init(s);
    QObject ctx;
    record(pass, ctx, rec);
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    QSignalSpy pushSpy(&pass, &Pass::finishedGitPush);
    pass.reencryptPath(storeDir);
    bool finished = endSpy.count() > 0 || endSpy.wait(15000);
    if (expectPush) {
      // GitPush() is queued on the executor just before the run ends and
      // reaches the fake git a little later.
      finished = finished && (pushSpy.count() > 0 || pushSpy.wait(5000));
    } else {
      // A push that must not happen gets the time it would need to show up.
      QTest::qWait(300);
    }
    QCoreApplication::processEvents();
    *gitCalls = loggedCalls(gitLog);
    *encrypts = encryptCalls(loggedCalls(gpgLog)).size();
    return finished;
  }

  /// Run the real @p git with @p args in @p repo; stdout into @p out.
  /// Returns the exit code, or -1 when git did not start or finish.
  static int runRealGit(const QString &git, const QString &repo,
                        const QStringList &args, QString *out = nullptr) {
    QProcess proc;
    proc.start(git, QStringList{QStringLiteral("-C"), repo} + args);
    if (!proc.waitForFinished(30000) ||
        proc.exitStatus() != QProcess::NormalExit)
      return -1;
    if (out != nullptr)
      *out = QString::fromUtf8(proc.readAllStandardOutput());
    return proc.exitCode();
  }

  /// Make @p storeDir a real Git repository with everything in it committed
  /// once: a local identity, no commit signing and no hooks, whatever the
  /// user's global configuration says. Returns false when a step fails.
  static bool commitStoreToRealGit(const QString &git,
                                   const QString &storeDir) {
    const QString noHooks =
        QDir(storeDir).filePath(QStringLiteral(".no-hooks"));
    const QList<QStringList> steps{
        {QStringLiteral("init"), QStringLiteral("-q")},
        {QStringLiteral("config"), QStringLiteral("user.name"),
         QStringLiteral("Test User")},
        {QStringLiteral("config"), QStringLiteral("user.email"),
         QStringLiteral("test@example.com")},
        {QStringLiteral("config"), QStringLiteral("commit.gpgsign"),
         QStringLiteral("false")},
        {QStringLiteral("config"), QStringLiteral("core.hooksPath"), noHooks},
        {QStringLiteral("add"), QStringLiteral("-A")},
        {QStringLiteral("commit"), QStringLiteral("-q"), QStringLiteral("-m"),
         QStringLiteral("initial")}};
    for (const QStringList &step : steps)
      if (runRealGit(git, storeDir, step) != 0)
        return false;
    return true;
  }

  /// Number of commits on HEAD in @p repo, or -1 when git fails.
  static int commitCount(const QString &git, const QString &repo) {
    QString out;
    if (runRealGit(git, repo,
                   {QStringLiteral("rev-list"), QStringLiteral("--count"),
                    QStringLiteral("HEAD")},
                   &out) != 0)
      return -1;
    bool ok = false;
    const int n = out.trimmed().toInt(&ok);
    return ok ? n : -1;
  }

  /// A store of two entries encrypted to two recipients, committed to a real
  /// Git repository, with a fake gpg (logging to @p gpgLog in @p toolsDir)
  /// that signs and verifies as kSigner. Returns the ImitatePass settings,
  /// with Git, add-.gpg-id, auto pull and auto push on; an empty passStore
  /// when a step fails.
  static AppSettings realGitStore(const QString &storeDir,
                                  const QString &toolsDir,
                                  const QString &gpgLog, const QString &git) {
    if (!populateStore(storeDir, 2))
      return {};
    QFile gpgId(QDir(storeDir).filePath(QStringLiteral(".gpg-id")));
    if (!gpgId.open(QIODevice::WriteOnly | QIODevice::Text) ||
        gpgId.write("0123456789ABCDEF\nFEDCBA9876543210\n") <= 0)
      return {};
    gpgId.close();
    const QString fakeGpg = writeSigningGpg(toolsDir, gpgLog);
    if (fakeGpg.isEmpty() || !commitStoreToRealGit(git, storeDir))
      return {};
    AppSettings s = settingsFor(storeDir, fakeGpg);
    s.passSigningKey = kSigner;
    s.useGit = true;
    s.addGPGId = true;
    s.autoPull = true;
    s.autoPush = true;
    s.gitExecutable = git;
    return s;
  }

  /// A fake gpg for readersAnEditWouldAdd(): the recipients an entry lists
  /// come from @p stateDir/entry-ids, those of the throwaway encryption
  /// (probe.gpg) from probe-ids, the key listing from keys; the probe's
  /// encryption fails while probe-fails exists, the listing while
  /// keys-fail does. Returns the script path, or
  /// an empty string on failure.
  static QString writeReadersGpg(const QString &stateDir) {
    const QString script = QDir(stateDir).filePath(QStringLiteral("rd-gpg.sh"));
    QFile f(script);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text))
      return {};
    QTextStream out(&f);
    out << "#!/bin/sh\n"
        << "d='" << stateDir << "'\n"
        << "out=''; prev=''\n"
        << "for a in \"$@\"; do [ \"$prev\" = '--output' ] && out=\"$a\"; "
           "prev=\"$a\"; done\n"
        << "case \"$*\" in\n"
        << "  *--list-only*probe.gpg*) cat \"$d/probe-ids\";;\n"
        << "  *--list-only*) cat \"$d/entry-ids\";;\n"
        << "  *--list-keys) [ -e \"$d/keys-fail\" ] && exit 2; cat "
           "\"$d/keys\";;\n"
        << "  *-eq*) cat >/dev/null; [ -e \"$d/probe-fails\" ] && exit 2; "
           "printf 'c' > \"$out\";;\n"
        << "esac\n"
        << "exit 0\n";
    out.flush();
    f.close();
    if (!QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                           QFile::ExeOwner))
      return {};
    return script;
  }

  /// Write @p ids to @p path as gpg's ENC_TO status lines, one per ID.
  static bool writeEncTo(const QString &path, const QStringList &ids) {
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
      return false;
    for (const QString &id : ids) {
      if (f.write(
              QStringLiteral("[GNUPG:] ENC_TO %1 18 0\n").arg(id).toUtf8()) <=
          0)
        return false;
    }
    return true;
  }

private Q_SLOTS:
  void initTestCase();
  void reencryptPathEmitsStartSynchronouslyAndEndLater();
  void reencryptPathAggregatesFailuresIntoOneCritical();
  void reencryptFailsForAFolderItCannotRead();
  void reencryptPathCancelStopsBetweenFiles();
  void reencryptAsksWhenAGroupWouldGainAnEntry();
  void reencryptAsksAgainWhenTheListChangedSinceTheQuestion();
  void reencryptAlsoOfNothingNamedReleasesTheInterface();
  void reencryptReportsAGainingEntryItCannotHoldToAYes();
  void oldListProbeLooksNoKeysUp();
  void aFingerprintHeldByTwoKeysIsNotEncryptedTo();
  void aKeyringThatCannotBeListedRefusesTheSave();
  void anUnknownOldListKeepsAReaderNoLongerListed();
  void reencryptPathCancelInterruptsActiveProcess();
  void reencryptPathCancelKillsProcessIgnoringTerminate();
  void destructorInterruptsActiveReencryptProcess();
  void insertEncryptArgvCarriesNoEncryptTo();
  void reencryptEncryptArgvCarriesNoEncryptTo();
  void everyDecryptionCapsItsOutput();
  void reencryptPathPushesWhenAllFilesSucceed();
  void reencryptPathDoesNotPushAfterFailures();
  void pushAskedForDuringAReencryptionWaitsForIt();
  void failedReencryptionWithoutGitHoldsToo();
  void insertRunsNoGitWhenGitIsDisabled();
  void insertEncryptsToTheRecipientsWhoseSignatureWasChecked();
  void insertEncryptsIntoATemporaryAndMovesItIntoPlace();
  void insertDoesNotWriteThroughALinkPlantedAfterTheCheck();
  void insertDoesNotReplaceAnEntryThatAppearedWhileAdding();
  void insertRemovesTheTemporaryWhenGpgFails();
  void insertReportsTheEntryWrittenWhenGitFails();
  void copyWritesTheBytesThroughAStagedFileAndKeepsAnUnforcedTarget();
  void anOlderSignedGpgIdIsRefusedUntilSavedAgain();
  void aDifferentListOfTheSameGenerationIsAConflict();
  void aListOfAnotherStoreIsRefused();
  void aRefusedListLendsNoStoreId();
  void aSignedGpgIdCopiedIntoAnotherFolderIsRefused();
  void aPlantedGenerationDoesNotMoveTheCounter();
  void reencryptUsesTheRecipientsWhoseSignatureWasChecked();
  void initCommitsGpgIdAndSignatureTogether();
  void initReencryptsWithoutGitWhenTheGpgIdCommitFails();
  void initStopsWhenThePullChangesTheChosenRecipients();
  void initSaysTheEntriesKeepTheOldRecipientsWhenReencryptionFailsToo();
  void initWithALockedGitIndexStillReencryptsAndCommitsNothing();
  void initWithAWorkingGitCommitsTheListAndTheEntries();
  void initReencryptsAnIgnoredHiddenCopyWithoutCommittingIt();
  void initRefusesWhileAReencryptionRuns();
  void initTakesARelativePathInTheStore();
  void initRefusesAFolderOutsideTheStore();
  void backupCommitTakesTheStoreOnly();
  void moveCommitsTheMoveOnly();
  void initWritesWhereItChecksPastALinkAndDotDot();
  void initThroughALinkedStoreEncryptsToTheNewList();
  void initRemovesTheOldSignatureWhenSigningIsOff();
  void reencryptWritesThroughItsOwnTemporaryFileOnly();
  void reencryptRestoresABackupWhoseOriginalIsMissing();
  void reencryptRestoresABackupInAHiddenFolder();
  void restoreBackupDoesNotWriteThroughADanglingLink();
  void reencryptStopsWhenBackupAndOriginalBothExist();
  void reencryptRemovesStaleTemporaries();
  void recoveryDoesNotPromoteASymlinkToAnEntry();
  void recoveryDoesNotPromoteASpecialFileToAnEntry();
  void recoveryReportsManyLeftoversInOneBox();
  void reencryptWaitsForTheOtherBackend();
  void reencryptRefusesAnEntryThatBecameALink();
  void decryptEntryReadsUnderTheStoreOnly();
  void reencryptReportsALinkWhoseTargetHasTheRecipients();
  void reencryptReportsAFolderThatBecameALink();
  void reencryptSkipsSymlinkedEntries();
  void removeFolderWithoutGitLeavesLinkTargetsAlone();
  void reencryptRefusesAFolderBehindALink();
  void operationsRefuseLinkedEntriesAndFoldersButRemoveUnlinks();
  void moveAndCopyCleanDotDotBeforeTheyLook();
  void linkedGpgIdIsNotARecipientList();
  void linkedGpgIdAsksEachFolderOnceInATreeCheck();
  void skippedGpgIdNamesOnlyAListThatWasPassedOver();
  void skippedGpgIdAsksAFolderRemovedWithItsList();
  void skippedGpgIdAsksEachFolderOnceInATreeCheck();
  void skippedGpgIdFailsClosedWhenTheRecordIsUnreadable();
  void aRemovedOrLinkedFolderListIsRefusedWhenSigning();
  void aListNeverUsedHereIsMissedOnceRemoved();
  void whatIsMovedOrRunOverIsNotSavedHere_data();
  void whatIsMovedOrRunOverIsNotSavedHere();
  void aFolderWithoutItsListIsNotMovedOrCopied();
  void aRemovedFolderListFallsBackToTheParentWithoutSigning();
  void removeLinkedFolderWithGitUnlinksAndForgets();
  void gitInitAndPullRunThroughTheExecutor();
  void gitPullBlockingReportsAFailedPull();
  void gitPullBlockingStopsAtItsDeadline();
  void insertRefusesWhenTheStoreHasNoRecipientList();
  void insertReportsAnUnusableTemporaryLocation();
  void removeEntryWithGitAsksGitToRemoveAndCommit();
  void removeFolderGitDoesNotKnowWithGitOn();
  void removeReportsALinkItCannotUnlink();
  void initRefusesAFolderOutsideTheStoreWhenSigning();
  void initReportsAFailedSignature();
  void initRefusesASignatureThatDoesNotVerify();
  void initRefusesWhenTheSigningKeyHasNoSecret();
  void initRefusesAListOrSignatureThatIsNotAFile();
  void initCommitsTheRemovalOfATrackedOldSignature();
  void initWithGitButWithoutAddGpgIdStillFinishes();
  void recoveryRemovesALinkUnderATemporaryName();
  void reencryptStopsWhenTheFolderHasNoRecipients();
  void reencryptRemovesItsTemporaryWhenEncryptionFails();
  void reencryptDiscardsACiphertextThatDoesNotDecrypt();
  void reencryptDiscardsACiphertextWhoseContentDiffers();
  void commitMessagesNameFilesRelativeToTheStore();
  void reencryptComparesTheBytesNotTheirText();
  void reencryptFailsWhenTheOriginalVanishesBeforeTheSwap();
  void reencryptLeavesTheOriginalWhenTheCiphertextVanishes();
  void reencryptFailsWhenNoTemporaryCanBeMadeNextToTheEntry();
  void reencryptLeavesTheEntryWhenTheSwapFails();
  void reencryptReportsSystematicFailuresInOneDialog();
  void reencryptNamesTheEntryWhenTheReasonNamesTheScratchFile();
  void reencryptCountsAFailedGitAddAsAFailure();
  void reencryptCountsAFailedGitCommitAsAFailure();
  void reencryptAbortsWhenGitStatusFails();
  void reencryptAbortsWhenTheBackupCommitFails();
  void reencryptCancelledBeforeTheWorkerStartsEndsAtOnce();
  void reencryptPullsFirstWhenAutoPullIsOn();
  void reencryptGoesOnWhenThePullFailsCleanly();
  void reencryptAbortsWhenThePullLeavesConflicts();
  void reencryptAbortsWhenThePullStoppedBehindItsUpstream();
  void reencryptAbortsWhenTheWorkerPullLeavesARebase();
  void failureDialogListsAtMostFifteenFiles();
  void moveFolderResolvesItsDestination();
  void recipientListingReadsEveryEncToLine();
  void moveWithForceReplacesTheDestinationWithoutGit();
  void removeWithoutGitReportsWhatItCannotRemove();
  void moveWithoutGitReportsAFailedMove();
  void moveOntoANameAFolderHasIsRefused();
  void aNameThatLeavesTheStoreIsRefused();
  void aFailedForcedMoveWithoutGitKeepsTheDestination();
  void moveWithGitUsesGitMvAndCommits();
  void copyFailsWhenTheDestinationFolderDoesNotExist();
  void insertFailsWhenGpgWritesNoCiphertext();
  void insertFailsWhenTheEntryFolderVanishes();
  void refusesToInsertDuringAnUnfinishedMerge();
  void refusesToReencryptDuringAnUnfinishedRebase();
  void reencryptRefusesToCommitAStashPopConflict();
  void refusesToInsertDuringASequencerState();
  void refusesASaveWhenAConflictAppearsWhileEncrypting();
  void refusesToRemoveWhileAPullIsInFlight();
  void refusesToChangeRecipientsWhileAPullIsInFlight();
  void initIfUnchangedLeavesAChangedListAlone();
  void queuedInsertGpgFailureReportsNotWritten();
  void insertsPendingCountsTheInsertsYetToReport();
  void aLostInsertReportIsHealedWhenTheQueueDrains();
  void aBareAddressIsMatchedExactly();
  void aSigningKeyTwoKeysHoldIsNamedWhenRefused();
  void backupCommitRefusesEveryUnmergedStatus_data();
  void backupCommitRefusesEveryUnmergedStatus();
  void reencryptAbortsWhenTheStoreStatusFails();
  void reencryptAbortsWhenTheBackupCannotBeStaged();
  void signedCommitsSettingSignsEveryCommitOfARun();
  void reencryptAbortsWhenTheUnmergedCheckAfterAPullFails();
  void aFailedPullWithoutAnUpstreamStillReencrypts();
  void aYesReencryptsOnlyTheEntriesAgreedTo();
  void moveIntoAnotherListReencryptsWhatMovedOnly();
  void aFolderMovedWithItsOwnListIsNotReencrypted();
  void aMoveIntoTheFolderBeingReencryptedIsRefused();
  void aMoveOfAPathStillBeingMovedIsRefused();
  void aPushAskedForDuringAMoveWaitsForTheMove();
  void editReadersNameOnlyWhoWouldGainTheEntry();
  void editReadersAskNothingWhenTheyCannotBeTold();
  void insertRefusesARecipientListTooLargeToRead();
  void initCommitsNothingWhenTheListIsAlreadyCommitted();
  void initNamesGitsExitCodeWhenTheStagedCheckFails();
  void aFolderAPullTurnsIntoALinkIsLeftAlone();
  void aStoreThatSignsCommitsGetsASignedInsertCommit();
  void gitStaysQuietWhenItIsOff();
  void reencryptOfOnePathTakesOnlyAnEntry();
  void reencryptFailsWhenADecryptionGivesNothing();
  void initWritesOnlyTheEnabledUsers();
  void aSecondRunWaitsWhileOneIsActive();
  void refusesToMoveOrCopyWhileAPullIsInFlight();
  void copyFromOutsideTheStoreCommitsOnlyTheName();
  void recoveryGoesOnPastTemporariesItCannotRemove();
  void initSignsTheListCommitWhenTheStoreAsks();
  void moveAndCopyOfAMissingSourceChangeNothing();
};

void tst_imitatepass::initTestCase() { isolateTestSettings(); }

/**
 * @brief The loop runs off the calling thread: startReencryptPath() fires
 * before reencryptPath() returns, endReencryptPath() only afterwards.
 */
void tst_imitatepass::reencryptPathEmitsStartSynchronouslyAndEndLater() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));

  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), unstartableGpg()));
  QSignalSpy startSpy(&pass, &ImitatePass::startReencryptPath);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);

  pass.reencryptPath(storeDir.path());
  QCOMPARE(startSpy.count(), 1);
  QVERIFY2(endSpy.isEmpty(),
           "endReencryptPath must not be emitted synchronously: the run "
           "belongs on a worker thread");

  QVERIFY2(endSpy.wait(15000), "endReencryptPath must arrive when the worker "
                               "has finished");
  QCOMPARE(endSpy.count(), 1);
}

/**
 * @brief Every file fails (gpg cannot start): the failures are reported once,
 * listing all files, with one progress step per file, and the run ends.
 */
void tst_imitatepass::reencryptPathAggregatesFailuresIntoOneCritical() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const int fileCount = 3;
  QVERIFY(populateStore(storeDir.path(), fileCount));

  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), unstartableGpg()));
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);

  pass.reencryptPath(storeDir.path());
  QVERIFY(endSpy.wait(15000));
  // Queued signals emitted before the completion are already delivered, but
  // flush once more so nothing posted later is missed.
  QCoreApplication::processEvents();

  QCOMPARE(rec.criticals.size(), 1);
  for (int i = 0; i < fileCount; ++i) {
    const QString name = QStringLiteral("entry%1.gpg").arg(i);
    QVERIFY2(rec.criticals.first().contains(name),
             qPrintable(QStringLiteral("aggregated failure dialog must list "
                                       "%1, got: %2")
                            .arg(name, rec.criticals.first())));
  }

  QVERIFY2(!rec.progress.isEmpty(), "progress must be reported");
  QCOMPARE(rec.progress.first(), qMakePair(0, fileCount));
  QCOMPARE(rec.progress.last(), qMakePair(fileCount, fileCount));
  // One initial (0, total) plus one step per file.
  QCOMPARE(rec.progress.size(), fileCount + 1);

  QVERIFY2(!rec.statusMessages.isEmpty(), "a summary status must be shown");
  QVERIFY2(rec.statusMessages.last().contains(QStringLiteral("3 failed")),
           qPrintable(rec.statusMessages.last()));
}

/**
 * @brief A folder the run cannot read fails the run: it looked empty, and the
 *        run reported "Re-encryption completed" with its entries still
 *        encrypted to the old recipients, a key just removed among them.
 */
void tst_imitatepass::reencryptFailsForAFolderItCannotRead() {
#ifdef Q_OS_WIN
  QSKIP("relies on Unix directory permissions");
#else
  if (::geteuid() == 0)
    QSKIP("root reads anywhere");
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir store(storeDir.path());
  QVERIFY(store.mkpath(QStringLiteral("finance")));
  {
    QFile f(store.filePath(QStringLiteral("finance/bank.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("not really encrypted");
  }
  const QString finance = store.filePath(QStringLiteral("finance"));
  QVERIFY(QFile::setPermissions(finance, QFile::WriteOwner | QFile::ExeOwner));
  const auto restore = qScopeGuard([&finance] {
    QFile::setPermissions(finance, QFile::ReadOwner | QFile::WriteOwner |
                                       QFile::ExeOwner);
  });
  Recorder rec;
  int encrypts = 0;
  bool aborted = false;
  QVERIFY(runReencrypt(storeDir.path(), rec, &encrypts, &aborted));
  QCOMPARE(rec.criticals.size(), 1);
  QVERIFY2(
      rec.criticals.first().contains(QStringLiteral("finance")) &&
          rec.criticals.first().contains(QStringLiteral("could not be read")),
      qPrintable(rec.criticals.first()));
  QVERIFY2(!rec.statusMessages.isEmpty() &&
               rec.statusMessages.last().contains(QStringLiteral("1 failed")),
           qPrintable(rec.statusMessages.join(" | ")));
  // The readable entry is re-encrypted all the same.
  QCOMPARE(encrypts, 1);

  // With Git and automatic pushing on, nothing is pushed: the remote would
  // get a store still readable by the key just removed.
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGit = writeRecordingGit(storeDir.path(), gitLog);
  QVERIFY(!fakeGit.isEmpty());
  Recorder withGit;
  QList<QStringList> gitCalls;
  QVERIFY(runReencryptWithGit(storeDir.path(), fakeGit, withGit, &gitCalls,
                              &encrypts));
  QVERIFY2(!withGit.criticals.isEmpty(), "the run must fail");
  QVERIFY2(!hasPush(gitCalls), "a failed run must not push");
#endif
}

/**
 * @brief Cancelling stops the run: fewer files are checked than exist, the
 * ones that were checked before the cancel are still reported (and the one
 * the cancel interrupted is not), and a second reencryptPath() during the run
 * is ignored.
 */
/**
 * @brief A `.gpg-id` that names a gpg group: GnuPG before 2.3 lists nothing
 *        for the name, so the group's members come from `--list-config`.
 *        An entry only key A reads, in a folder whose group is A and B, is
 *        left for the user rather than handed to B (scan finding
 *        ANT-2026-SEN4VBBB).
 */
void tst_imitatepass::reencryptAsksWhenAGroupWouldGainAnEntry() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString store = tmp.path();
  const QString fa = QStringLiteral("AAAA") + QString(36, QLatin1Char('1'));
  const QString fb = QStringLiteral("BBBB") + QString(36, QLatin1Char('2'));
  const QString logPath = QDir(store).filePath("gpg-argv.log");
  const QString script = QDir(store).filePath("group-gpg.sh");
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    QTextStream out(&f);
    // An entry only A reads; gpg makes the group `grp` A and B, which the
    // throwaway encryption (probe.gpg) shows.
    out << "#!/bin/sh\n"
        << "printf '%s\\n' \"$*\" >> '" << logPath << "'\n"
        << "last=''; for a in \"$@\"; do last=\"$a\"; done\n"
        << "case \"$*\" in\n"
        << "  *--list-only*probe.gpg*) if [ -e '" << store
        << "/grp-probe' ]; then echo '[GNUPG:] ENC_TO AAAAAAAAAAAAAAAA 18 0'; "
           "echo '[GNUPG:] ENC_TO BBBBBBBBBBBBBBBB 18 0'; else echo '[GNUPG:] "
           "ENC_TO AAAAAAAAAAAAAAAA 18 0'; fi;;\n"
        << "  *--list-only*) echo '[GNUPG:] ENC_TO AAAAAAAAAAAAAAAA 18 0';;\n"
        << "  *--list-keys) printf 'pub:u:255:22:AAAAAAAAAAAAAAAA:::::::::\\n"
           "fpr:::::::::"
        << fa << ":\\nuid:u::::::::Alice <a@example.org>:\\n"
        << "pub:u:255:22:BBBBBBBBBBBBBBBB:::::::::\\nfpr:::::::::" << fb
        << ":\\nuid:u::::::::Bob <b@example.org>:\\n';;\n"
        << "  *' -d '*|*' -d') printf 'plaintext\\n';;\n"
        // The group's members only for an encryption to the group.
        << "  *-eq*) cat >/dev/null; case \" $* \" in *' -r grp '*) touch '"
        << store << "/grp-probe';; esac;;\n"
        << "esac\n"
        << "exit 0\n";
    out.flush();
    f.close();
    QVERIFY(QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                              QFile::ExeOwner));
  }
  {
    QFile list(QDir(store).filePath(".gpg-id"));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QVERIFY(list.write("grp\n") > 0);
    QFile entry(QDir(store).filePath("entry.gpg"));
    QVERIFY(entry.open(QIODevice::WriteOnly));
    QVERIFY(entry.write("ciphertext") > 0);
  }
  ImitatePass pass;
  pass.init(settingsFor(store, script));
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(store);
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCoreApplication::processEvents();
  QCOMPARE(unexpected.count(), 1);
  QCOMPARE(unexpected.first().at(1).toStringList(),
           QStringList{QDir(store).filePath("entry.gpg")});
  QVERIFY2(unexpected.first().at(2).toStringList().value(0).contains(
               QStringLiteral("Bob")),
           "the question names who would gain the entry");
  // The one encryption is the throwaway one, not the entry.
  const QList<QStringList> encrypts = encryptCalls(loggedCalls(logPath));
  QCOMPARE(encrypts.size(), 1);
  QVERIFY2(encrypts.first().join(' ').contains(QStringLiteral("probe.gpg")),
           "the entry must not be re-encrypted to the group unasked");
#endif
}

/**
 * @brief A yes holds for what the question showed: the entry's bytes and
 *        the keys its list encrypts to. A probe whose key IDs are hidden
 *        (throw-keyids) still counts its keys as gaining, and when the list
 *        has gained a key since the question, the entry is named again
 *        rather than re-encrypted (scan finding ANT-2026-SEN4VBBB).
 */
void tst_imitatepass::reencryptAsksAgainWhenTheListChangedSinceTheQuestion() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString store = tmp.path();
  const QString logPath = QDir(store).filePath("gpg-argv.log");
  const QString probeIds = QDir(store).filePath("probe-ids");
  const QString script = QDir(store).filePath("state-gpg.sh");
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    QTextStream out(&f);
    // The probe's ENC_TO lines come from probe-ids, so the test can change
    // what the list encrypts to between the question and the yes. As with
    // throw-keyids in gpg.conf, the IDs are hidden unless the encryption
    // asks for them (--no-throw-keyids).
    out << "#!/bin/sh\n"
        << "printf '%s\\n' \"$*\" >> '" << logPath << "'\n"
        << "ids='" << probeIds << "'\n"
        << "case \"$*\" in\n"
        << "  *--list-only*probe.gpg*) cat \"$ids.out\";;\n"
        << "  *--list-only*) echo '[GNUPG:] ENC_TO AAAAAAAAAAAAAAAA 18 0';;\n"
        << "  *--list-keys) printf 'pub:u:255:22:AAAAAAAAAAAAAAAA:::::::::\\n"
           "fpr:::::::::AAAA111111111111111111111111111111111111:\\n"
           "uid:u::::::::Alice <a@example.org>:\\n"
           "pub:u:255:22:BBBBBBBBBBBBBBBB:::::::::\\n"
           "fpr:::::::::BBBB222222222222222222222222222222222222:\\n"
           "uid:u::::::::Bob <b@example.org>:\\n';;\n"
        << "  *' -d '*|*' -d') printf 'plaintext\\n';;\n"
        << "  *-eq*) cat >/dev/null\n"
        << "    case \"$*\" in\n"
        << "      *--no-throw-keyids*) sed 's/^/[GNUPG:] ENC_TO /; s/$/ 18 0/' "
           "\"$ids\" > \"$ids.out\";;\n"
        << "      *) sed 's/^.*$/[GNUPG:] ENC_TO 0000000000000000 18 0/' "
           "\"$ids\" > \"$ids.out\";;\n"
        << "    esac;;\n"
        << "esac\n"
        << "exit 0\n";
    out.flush();
    f.close();
    QVERIFY(QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                              QFile::ExeOwner));
  }
  const auto writeProbe = [&](const QByteArray &ids) {
    QFile f(probeIds);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           f.write(ids) == ids.size();
  };
  // The list encrypts to A and B; the entry only A reads.
  QVERIFY(writeProbe("AAAAAAAAAAAAAAAA\nBBBBBBBBBBBBBBBB\n"));
  {
    QFile list(QDir(store).filePath(".gpg-id"));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QVERIFY(list.write("team\n") > 0);
    QFile entry(QDir(store).filePath("entry.gpg"));
    QVERIFY(entry.open(QIODevice::WriteOnly));
    QVERIFY(entry.write("ciphertext") > 0);
  }
  const QString entry = QDir(store).filePath("entry.gpg");
  ImitatePass pass;
  pass.init(settingsFor(store, script));
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(store);
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCoreApplication::processEvents();
  QCOMPARE(unexpected.count(), 1);
  QCOMPARE(unexpected.first().at(1).toStringList(), QStringList{entry});
  // B by name: the probe asked gpg to show the IDs throw-keyids hides.
  QVERIFY2(unexpected.first().at(2).toStringList().value(0).contains(
               QStringLiteral("Bob")),
           qPrintable(unexpected.first().at(2).toStringList().join('|')));

  // The list now encrypts to another key too: the yes was for the keys shown.
  QVERIFY(writeProbe("AAAAAAAAAAAAAAAA\nBBBBBBBBBBBBBBBB\nCCCCCCCCCCCCCCCC\n"));
  unexpected.clear();
  endSpy.clear();
  pass.reencryptAlso(store, {entry}, settingsFor(store, script));
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCoreApplication::processEvents();
  QCOMPARE(unexpected.count(), 1);
  const QList<QStringList> encrypts = encryptCalls(loggedCalls(logPath));
  QVERIFY2(
      std::all_of(encrypts.cbegin(), encrypts.cend(),
                  [](const QStringList &call) {
                    return call.join(' ').contains(QStringLiteral("probe.gpg"));
                  }),
      "the entry must not be re-encrypted for keys the user was not shown");
#endif
}

/**
 * @brief An entry that would gain a reader but whose bytes cannot be read to
 *        hold a yes to (over the read cap) is reported as left, not asked
 *        about: a yes could never take it, so the question would come back
 *        after every yes (follow-up to scan finding ANT-2026-SEN4VBBB).
 */
void tst_imitatepass::reencryptReportsAGainingEntryItCannotHoldToAYes() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString store = tmp.path();
  const QString fa = QStringLiteral("AAAA") + QString(36, QLatin1Char('1'));
  const QString fb = QStringLiteral("BBBB") + QString(36, QLatin1Char('2'));
  const QString logPath = QDir(store).filePath("gpg-argv.log");
  const QString script = QDir(store).filePath("group-gpg.sh");
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    QTextStream out(&f);
    // An entry only A reads; gpg makes the group `grp` A and B, which the
    // throwaway encryption (probe.gpg) shows.
    out << "#!/bin/sh\n"
        << "printf '%s\\n' \"$*\" >> '" << logPath << "'\n"
        << "last=''; for a in \"$@\"; do last=\"$a\"; done\n"
        << "case \"$*\" in\n"
        << "  *--list-only*probe.gpg*) if [ -e '" << store
        << "/grp-probe' ]; then echo '[GNUPG:] ENC_TO AAAAAAAAAAAAAAAA 18 0'; "
           "echo '[GNUPG:] ENC_TO BBBBBBBBBBBBBBBB 18 0'; else echo '[GNUPG:] "
           "ENC_TO AAAAAAAAAAAAAAAA 18 0'; fi;;\n"
        << "  *--list-only*) echo '[GNUPG:] ENC_TO AAAAAAAAAAAAAAAA 18 0';;\n"
        << "  *--list-keys) printf 'pub:u:255:22:AAAAAAAAAAAAAAAA:::::::::\\n"
           "fpr:::::::::"
        << fa << ":\\nuid:u::::::::Alice <a@example.org>:\\n"
        << "pub:u:255:22:BBBBBBBBBBBBBBBB:::::::::\\nfpr:::::::::" << fb
        << ":\\nuid:u::::::::Bob <b@example.org>:\\n';;\n"
        << "  *' -d '*|*' -d') printf 'plaintext\\n';;\n"
        // The group's members only for an encryption to the group.
        << "  *-eq*) cat >/dev/null; case \" $* \" in *' -r grp '*) touch '"
        << store << "/grp-probe';; esac;;\n"
        << "esac\n"
        << "exit 0\n";
    out.flush();
    f.close();
    QVERIFY(QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                              QFile::ExeOwner));
  }
  {
    QFile list(QDir(store).filePath(".gpg-id"));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QVERIFY(list.write("grp\n") > 0);
    QFile entry(QDir(store).filePath("entry.gpg"));
    QVERIFY(entry.open(QIODevice::WriteOnly));
    QVERIFY(entry.write("ciphertext") > 0);
    // Past what entryHash() reads; sparse, so it costs no memory.
    QVERIFY(entry.resize(Pass::kMaxPlaintextBytes + 2LL * 1024 * 1024));
  }
  ImitatePass pass;
  pass.init(settingsFor(store, script));
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  QSignalSpy critical(&pass, &Pass::critical);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(store);
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCoreApplication::processEvents();
  QCOMPARE(unexpected.count(), 0);
  QCOMPARE(critical.count(), 1);
  QVERIFY2(critical.first().at(1).toString().contains(
               QStringLiteral("cannot be read to ask")),
           qPrintable(critical.first().at(1).toString()));
  const QList<QStringList> encrypts = encryptCalls(loggedCalls(logPath));
  QCOMPARE(encrypts.size(), 1);
  QVERIFY(encrypts.first().join(' ').contains(QStringLiteral("probe.gpg")));
#endif
}

/**
 * @brief The probe of a list being replaced does not look keys up: its
 *        removed recipients are not fetched over WKD or a keyserver. The
 *        probe of the current list does, as a real encryption would
 *        (follow-up to scan finding ANT-2026-SEN4VBBB).
 */
void tst_imitatepass::oldListProbeLooksNoKeysUp() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString logPath = QDir(tmp.path()).filePath("gpg-argv.log");
  const QString script = QDir(tmp.path()).filePath("probe-gpg.sh");
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    QTextStream out(&f);
    out << "#!/bin/sh\nprintf '%s\\n' \"$*\" >> '" << logPath
        << "'\ncat >/dev/null\nexit 2\n";
    out.flush();
    f.close();
    QVERIFY(QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                              QFile::ExeOwner));
  }
  ImitatePass pass;
  pass.init(settingsFor(tmp.path(), script));
  QHash<QString, QString> primaries;
  QHash<QString, QString> names;
  QVERIFY(!pass.keysEncryptedTo({QStringLiteral("old@example.org")}, primaries,
                                names, false));
  QVERIFY(!pass.keysEncryptedTo({QStringLiteral("now@example.org")}, primaries,
                                names));
  const QList<QStringList> encrypts = encryptCalls(loggedCalls(logPath));
  QCOMPARE(encrypts.size(), 2);
  QVERIFY(encrypts.at(0).contains(QStringLiteral("--no-auto-key-locate")));
  QVERIFY(!encrypts.at(1).contains(QStringLiteral("--no-auto-key-locate")));
#endif
}

/**
 * @brief When the list a change replaced cannot be probed, whom it removed
 *        is unknown: an entry read by someone no longer on the list keeps
 *        that reader recorded, so the automatic push stays held (Carol here,
 *        on the old list and off the new one). The intersection with the
 *        unknown marker used to drop it (follow-up to scan finding
 *        ANT-2026-SEN4VBBB).
 */
void tst_imitatepass::anUnknownOldListKeepsAReaderNoLongerListed() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString store = tmp.path();
  const QString fa = QStringLiteral("AAAA") + QString(36, QLatin1Char('1'));
  const QString fb = QStringLiteral("BBBB") + QString(36, QLatin1Char('2'));
  const QString fc = QStringLiteral("CCCC") + QString(36, QLatin1Char('3'));
  const QString logPath = QDir(store).filePath("gpg-argv.log");
  const QString script = QDir(store).filePath("group-gpg.sh");
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    QTextStream out(&f);
    // An entry only A reads; gpg makes the group `grp` A and B, which the
    // throwaway encryption (probe.gpg) shows.
    out << "#!/bin/sh\n"
        << "printf '%s\\n' \"$*\" >> '" << logPath << "'\n"
        << "last=''; for a in \"$@\"; do last=\"$a\"; done\n"
        << "case \"$*\" in\n"
        << "  *--list-only*probe.gpg*) if [ -e '" << store
        << "/grp-probe' ]; then echo '[GNUPG:] ENC_TO AAAAAAAAAAAAAAAA 18 0'; "
           "echo '[GNUPG:] ENC_TO BBBBBBBBBBBBBBBB 18 0'; else echo '[GNUPG:] "
           "ENC_TO AAAAAAAAAAAAAAAA 18 0'; fi;;\n"
        << "  *--list-only*) echo '[GNUPG:] ENC_TO AAAAAAAAAAAAAAAA 18 0'; "
           "echo '[GNUPG:] ENC_TO CCCCCCCCCCCCCCCC 18 0';;\n"
        << "  *--list-keys) printf 'pub:u:255:22:AAAAAAAAAAAAAAAA:::::::::\\n"
           "fpr:::::::::"
        << fa << ":\\nuid:u::::::::Alice <a@example.org>:\\n"
        << "pub:u:255:22:BBBBBBBBBBBBBBBB:::::::::\\nfpr:::::::::" << fb
        << ":\\nuid:u::::::::Bob <b@example.org>:\\n"
        << "pub:u:255:22:CCCCCCCCCCCCCCCC:::::::::\\nfpr:::::::::" << fc
        << ":\\nuid:u::::::::Carol <c@example.org>:\\n';;\n"
        << "  *' -d '*|*' -d') printf 'plaintext\\n';;\n"
        // The group's members only for an encryption to the group.
        // The old list's probe fails (a key only WKD would find).
        << "  *-eq*' -r old '*) cat >/dev/null; exit 2;;\n"
        << "  *-eq*) cat >/dev/null; case \" $* \" in *' -r grp '*) touch '"
        << store << "/grp-probe';; esac;;\n"
        << "esac\n"
        << "exit 0\n";
    out.flush();
    f.close();
    QVERIFY(QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                              QFile::ExeOwner));
  }
  {
    QFile list(QDir(store).filePath(".gpg-id"));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QVERIFY(list.write("grp\n") > 0);
    QFile entry(QDir(store).filePath("entry.gpg"));
    QVERIFY(entry.open(QIODevice::WriteOnly));
    QVERIFY(entry.write("ciphertext") > 0);
  }
  ImitatePass pass;
  pass.init(settingsFor(store, script));
  pass.m_previousList = ImitatePass::PreviousList{
      Pass::getGpgIdPath(QDir(store).filePath("entry.gpg"), store),
      {QStringLiteral("old")}};
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(store);
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCoreApplication::processEvents();
  QCOMPARE(unexpected.count(), 1);
  const QString detail = unexpected.first().at(2).toStringList().value(0);
  QVERIFY2(detail.contains(QStringLiteral("Carol")), qPrintable(detail));
  QVERIFY2(!pass.m_removedReaders.isEmpty(),
           "Carol must stay recorded as a removed reader");
#endif
}

/**
 * @brief A `.gpg-id` fingerprint that another key also holds (Mallory bound
 *        Bob's public key to her own as a subkey) may encrypt to either:
 *        saving an entry and re-encrypting the folder are refused, naming
 *        both keys, and nothing is encrypted (scan finding
 *        ANT-2026-ZQIJE21W).
 */
void tst_imitatepass::aFingerprintHeldByTwoKeysIsNotEncryptedTo() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString store = tmp.path();
  const QString bob =
      QStringLiteral("4EF2550F79F4E9E68B09F71D693A0AF3FA364E76");
  const QString logPath = QDir(store).filePath("gpg-argv.log");
  const QString script = QDir(store).filePath("held-gpg.sh");
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    QTextStream out(&f);
    out << "#!/bin/sh\n"
        << "printf '%s\\n' \"$*\" >> '" << logPath << "'\n"
        << "case \"$*\" in\n"
        << "  *--list-keys*) printf '"
           "pub:f:2048:1:68C50C4D5A13F642:1:::f::::\\n"
           "fpr:::::::::0E04E56B16E2D91D4C7EDB3C68C50C4D5A13F642:\\n"
           "uid:f::::1::H::Mallory <m@example.org>::::\\n"
           "sub:f:255:22:693A0AF3FA364E76:1::::::a:\\n"
           "fpr:::::::::"
        << bob
        << ":\\n"
           "pub:f:255:22:693A0AF3FA364E76:1:::f::::\\n"
           "fpr:::::::::"
        << bob
        << ":\\n"
           "uid:f::::1::H::Bob <b@example.org>::::\\n';;\n"
        << "  *--list-only*) echo '[GNUPG:] ENC_TO 693A0AF3FA364E76 18 0';;\n"
        << "  *' -d '*|*' -d') printf 'plaintext\\n';;\n"
        << "  *-eq*) cat >/dev/null;;\n"
        << "esac\n"
        << "exit 0\n";
    out.flush();
    f.close();
    QVERIFY(QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                              QFile::ExeOwner));
  }
  {
    QFile list(QDir(store).filePath(".gpg-id"));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QVERIFY(list.write(bob.toLatin1() + '\n') > 0);
    QFile entry(QDir(store).filePath("entry.gpg"));
    QVERIFY(entry.open(QIODevice::WriteOnly));
    QVERIFY(entry.write("ciphertext") > 0);
  }
  ImitatePass pass;
  pass.init(settingsFor(store, script));
  QSignalSpy critical(&pass, &Pass::critical);
  pass.Insert(QStringLiteral("new"), QStringLiteral("secret\n"), false);
  QCOMPARE(critical.count(), 1);
  const QString why = critical.first().at(1).toString();
  QVERIFY2(why.contains(QStringLiteral("held by more than one key")) &&
               why.contains(QStringLiteral("Mallory")) &&
               why.contains(QStringLiteral("Bob")),
           qPrintable(why));
  QVERIFY(!QFile::exists(QDir(store).filePath("new.gpg")));

  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(store);
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCoreApplication::processEvents();
  QVERIFY2(critical.count() >= 2, "the re-encryption is refused too");
  QVERIFY2(encryptCalls(loggedCalls(logPath)).isEmpty(),
           "nothing may be encrypted to the list");
#endif
}

/**
 * @brief A gpg that starts but cannot list its keyring is not trusted to
 *        resolve a key line: the save is refused rather than encrypted
 *        unchecked (scan finding ANT-2026-ZQIJE21W).
 */
void tst_imitatepass::aKeyringThatCannotBeListedRefusesTheSave() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString store = tmp.path();
  const QString logPath = QDir(store).filePath("gpg-argv.log");
  const QString script = QDir(store).filePath("nolist-gpg.sh");
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(QStringLiteral("#!/bin/sh\nprintf '%s\\n' \"$*\" >> '%1'\n"
                           "case \"$*\" in *--list-keys*) exit 2;; esac\n"
                           "cat >/dev/null\nexit 0\n")
                .arg(logPath)
                .toUtf8());
    f.close();
    QVERIFY(QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                              QFile::ExeOwner));
  }
  {
    QFile list(QDir(store).filePath(".gpg-id"));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QVERIFY(list.write("4EF2550F79F4E9E68B09F71D693A0AF3FA364E76\n") > 0);
  }
  ImitatePass pass;
  pass.init(settingsFor(store, script));
  QSignalSpy critical(&pass, &Pass::critical);
  pass.Insert(QStringLiteral("new"), QStringLiteral("secret\n"), false);
  QCOMPARE(critical.count(), 1);
  QCOMPARE(critical.first().at(0).toString(),
           QStringLiteral("Cannot check the recipient keys"));
  QVERIFY2(encryptCalls(loggedCalls(logPath)).isEmpty(),
           "nothing may be encrypted unchecked");
#endif
}

/**
 * @brief A yes for entries the last run did not name starts no run; the
 *        interface MainWindow locked for it is released all the same
 *        (follow-up to scan finding ANT-2026-SEN4VBBB).
 */
void tst_imitatepass::reencryptAlsoOfNothingNamedReleasesTheInterface() {
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  ImitatePass pass;
  const AppSettings settings = settingsFor(tmp.path(), QStringLiteral("gpg"));
  pass.init(settings);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  QSignalSpy startSpy(&pass, &ImitatePass::startReencryptPath);
  pass.reencryptAlso(tmp.path(), {QDir(tmp.path()).filePath("x.gpg")},
                     settings);
  QCOMPARE(endSpy.count(), 1);
  QCOMPARE(startSpy.count(), 0);
}

void tst_imitatepass::reencryptPathCancelStopsBetweenFiles() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a slow fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const int fileCount = 6;
  QVERIFY(populateStore(storeDir.path(), fileCount));

  // A gpg stand-in that takes a noticeable time per call and always fails, so
  // each file costs a few hundred milliseconds and ends up in the failure
  // list. The delay is what lets the cancel land while files remain.
  const QString fakeGpg = QDir(storeDir.path()).filePath("slow-gpg.sh");
  {
    QFile script(fakeGpg);
    QVERIFY(script.open(QIODevice::WriteOnly | QIODevice::Text));
    // The keyring lists (empty) for the recipient-key check; every other
    // call is slow and fails.
    QVERIFY(script.write("#!/bin/sh\ncase \"$*\" in *--list-keys*) exit 0;; "
                         "esac\nsleep 0.3\nexit 2\n") > 0);
    script.close();
    QVERIFY(QFile::setPermissions(
        fakeGpg, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
  }

  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy startSpy(&pass, &ImitatePass::startReencryptPath);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);

  // Cancel as soon as the first file has been checked.
  bool cancelled = false;
  connect(
      &pass, &ImitatePass::reencryptProgress, &ctx,
      [&pass, &cancelled](int cur, int) {
        if (cur >= 1 && !cancelled) {
          cancelled = true;
          pass.reencryptPath(QStringLiteral("/ignored")); // must be a no-op
          pass.cancelReencryptPath();
        }
      },
      Qt::QueuedConnection);

  pass.reencryptPath(storeDir.path());
  QVERIFY(endSpy.wait(30000));
  QCoreApplication::processEvents();

  QVERIFY(cancelled);
  QCOMPARE(startSpy.count(), 1); // the nested call did not start a second run
  QCOMPARE(endSpy.count(), 1);

  const int checked = rec.progress.last().first;
  QVERIFY2(checked >= 1, "at least the file in progress must be finished");
  QVERIFY2(checked < fileCount,
           qPrintable(QStringLiteral("cancel must stop before all %1 files "
                                     "are checked, got %2")
                          .arg(fileCount)
                          .arg(checked)));

  // Exactly the checked files failed and are reported once.
  QCOMPARE(rec.criticals.size(), 1);
  int listed = 0;
  for (int i = 0; i < fileCount; ++i) {
    if (rec.criticals.first().contains(QStringLiteral("entry%1.gpg").arg(i)))
      ++listed;
  }
  QCOMPARE(listed, checked);

  QVERIFY2(!rec.statusMessages.isEmpty(), "a summary status must be shown");
  QVERIFY2(rec.statusMessages.last().contains(QStringLiteral("cancelled")),
           qPrintable(rec.statusMessages.last()));
#endif
}

/**
 * @brief cancelReencryptPath() must interrupt the gpg in progress rather than
 * wait for it (the worker used to poll the flag only between files, so a gpg
 * stuck on pinentry pinned the run). The fake gpg blocks for far longer than
 * the bound; the run must end promptly, with no file counted or reported and
 * no failure dialog for the interrupted call.
 */
void tst_imitatepass::reencryptPathCancelInterruptsActiveProcess() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a blocking fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 3));
  const QString marker = QDir(storeDir.path()).filePath("gpg-started");
  const QString fakeGpg = writeBlockingGpg(storeDir.path(), marker, 60);
  QVERIFY2(!fakeGpg.isEmpty(), "failed to write the blocking fake gpg");

  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);

  pass.reencryptPath(storeDir.path());
  // Only cancel once the first gpg is really blocked in its sleep.
  QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(marker), 10000);
  QElapsedTimer elapsed;
  elapsed.start();
  pass.cancelReencryptPath();
  QVERIFY2(endSpy.count() == 1 || endSpy.wait(5000),
           "cancel must end the run within seconds, not after the 60 s gpg");
  QVERIFY2(
      elapsed.elapsed() < 5000,
      qPrintable(QStringLiteral("cancel took %1 ms").arg(elapsed.elapsed())));
  QCoreApplication::processEvents();

  QCOMPARE(endSpy.count(), 1);
  QVERIFY2(rec.criticals.isEmpty(),
           qPrintable(QStringLiteral("no failure dialog expected, got: %1")
                          .arg(rec.criticals.join(QStringLiteral(" | ")))));
  QVERIFY(!rec.progress.isEmpty());
  QCOMPARE(rec.progress.last().first, 0); // the interrupted file is not counted
  QVERIFY2(!rec.statusMessages.isEmpty(), "a summary status must be shown");
  QVERIFY2(rec.statusMessages.last().contains(QStringLiteral("cancelled")),
           qPrintable(rec.statusMessages.last()));
  // The store is untouched: no temp or backup file was left behind.
  const QStringList leftovers =
      QDir(storeDir.path())
          .entryList({QStringLiteral("*.reencrypt.*"),
                      QStringLiteral(".qtpass-*.tmp")},
                     QDir::Files | QDir::Hidden);
  QVERIFY2(leftovers.isEmpty(), qPrintable(leftovers.join(' ')));
#endif
}

/**
 * @brief A process that ignores the polite terminate() must still be ended by
 * the kill() fallback of the worker's wait loop once the grace period is
 * over. The fake gpg traps SIGTERM, so only SIGKILL can end it; the run must
 * finish well before the 60 s sleep.
 */
void tst_imitatepass::reencryptPathCancelKillsProcessIgnoringTerminate() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a blocking fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 2));
  const QString marker = QDir(storeDir.path()).filePath("gpg-started");
  const QString fakeGpg = writeBlockingGpg(storeDir.path(), marker, 60, true);
  QVERIFY2(!fakeGpg.isEmpty(), "failed to write the blocking fake gpg");

  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);

  pass.reencryptPath(storeDir.path());
  QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(marker), 10000);
  QElapsedTimer elapsed;
  elapsed.start();
  pass.cancelReencryptPath();
  QVERIFY2(endSpy.count() == 1 || endSpy.wait(10000),
           "the forced kill must end the run, not the 60 s gpg");
  QVERIFY2(
      elapsed.elapsed() < 10000,
      qPrintable(QStringLiteral("cancel took %1 ms").arg(elapsed.elapsed())));
  QCoreApplication::processEvents();

  QCOMPARE(endSpy.count(), 1);
  QVERIFY2(rec.criticals.isEmpty(),
           qPrintable(QStringLiteral("no failure dialog expected, got: %1")
                          .arg(rec.criticals.join(QStringLiteral(" | ")))));
  QVERIFY(!rec.progress.isEmpty());
  QCOMPARE(rec.progress.last().first, 0);
  QVERIFY2(!rec.statusMessages.isEmpty(), "a summary status must be shown");
  QVERIFY2(rec.statusMessages.last().contains(QStringLiteral("cancelled")),
           qPrintable(rec.statusMessages.last()));
#endif
}

/**
 * @brief Destroying the ImitatePass while its worker is blocked in gpg must
 * not hang: the destructor cannot just time out the join (the worker touches
 * the object's members), so it sets the cancel flag, on which the worker ends
 * its own gpg, and then joins.
 */
void tst_imitatepass::destructorInterruptsActiveReencryptProcess() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a blocking fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 3));
  const QString marker = QDir(storeDir.path()).filePath("gpg-started");
  const QString fakeGpg = writeBlockingGpg(storeDir.path(), marker, 60);
  QVERIFY2(!fakeGpg.isEmpty(), "failed to write the blocking fake gpg");

  auto *pass = new ImitatePass;
  pass->init(settingsFor(storeDir.path(), fakeGpg));
  pass->reencryptPath(storeDir.path());
  QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(marker), 10000);

  QElapsedTimer elapsed;
  elapsed.start();
  delete pass; // joins the worker; must not wait for the 60 s gpg
  QVERIFY2(
      elapsed.elapsed() < 5000,
      qPrintable(
          QStringLiteral("destruction took %1 ms").arg(elapsed.elapsed())));
  // Let the worker thread's deleteLater and the queued completion (which must
  // notice the object is gone) run without touching freed memory.
  QCoreApplication::processEvents();
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QCoreApplication::processEvents();
#endif
}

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
  QSignalSpy showSpy(&pass, &ImitatePass::finishedShow);
  pass.Show(QStringLiteral("/entry0"));
  QVERIFY(showSpy.wait(30000));
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(storeDir.path());
  QVERIFY(endSpy.wait(30000));
  QCoreApplication::processEvents();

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
 * @brief The per-file re-encryption in the worker is the second place QtPass
 * encrypts; it must carry the same flags. (The decrypt (-d) calls around it
 * carry --max-output; everyDecryptionCapsItsOutput checks those.)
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
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);

  pass.reencryptPath(storeDir.path());
  QVERIFY(endSpy.wait(30000));
  QCoreApplication::processEvents();

  // Positive: with a cooperating gpg every file is re-encrypted, none fails.
  QVERIFY2(rec.criticals.isEmpty(),
           qPrintable(rec.criticals.join(QStringLiteral(" | "))));
  QVERIFY(!rec.statusMessages.isEmpty());
  QVERIFY2(rec.statusMessages.last().contains(
               QStringLiteral("%1 files re-encrypted").arg(fileCount)),
           qPrintable(rec.statusMessages.last()));

  const QList<QStringList> enc = encryptCalls(loggedCalls(logPath));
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
 * @brief Positive control for the auto-push gate: with git configured,
 * autoPush on and a cooperating gpg, the run ends with a `git push`.
 */
void tst_imitatepass::reencryptPathPushesWhenAllFilesSucceed() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as recording fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 2));
  const QString gpgLog = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), gpgLog);
  const QString fakeGit = writeRecordingGit(storeDir.path(), gitLog);
  QVERIFY2(!fakeGpg.isEmpty(), "failed to write the recording fake gpg");
  QVERIFY2(!fakeGit.isEmpty(), "failed to write the recording fake git");

  AppSettings settings = settingsFor(storeDir.path(), fakeGpg);
  settings.useGit = true;
  settings.gitExecutable = fakeGit;
  settings.autoPush = true;
  ImitatePass pass;
  pass.init(settings);
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);

  pass.reencryptPath(storeDir.path());
  QVERIFY(endSpy.wait(30000));
  QCoreApplication::processEvents();

  QVERIFY2(rec.criticals.isEmpty(),
           qPrintable(rec.criticals.join(QStringLiteral(" | "))));
  // The push goes through the asynchronous Executor queue, so it may land a
  // little after endReencryptPath().
  QTRY_VERIFY_WITH_TIMEOUT(hasPush(loggedCalls(gitLog)), 15000);
#endif
}

/**
 * @brief With Git disabled, Insert() must touch git at all: gitReady() returns
 * m_settings.useGit, so nothing may be staged or committed even when a git
 * executable is configured.
 */
void tst_imitatepass::insertRunsNoGitWhenGitIsDisabled() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as recording fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QString gpgLog = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), gpgLog);
  const QString fakeGit = writeRecordingGit(storeDir.path(), gitLog);
  QVERIFY2(!fakeGpg.isEmpty(), "failed to write the recording fake gpg");
  QVERIFY2(!fakeGit.isEmpty(), "failed to write the recording fake git");

  AppSettings settings = settingsFor(storeDir.path(), fakeGpg);
  settings.useGit = false;
  settings.gitExecutable = fakeGit;
  ImitatePass pass;
  pass.init(settings);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);

  pass.Insert(QDir(storeDir.path()).filePath("entry"),
              QStringLiteral("secret\n"), false);
  QVERIFY2(insertSpy.count() > 0 || insertSpy.wait(15000),
           "finishedInsert must be emitted when gpg exits 0");

  // Insert() queues its git calls right after the gpg one, and the Executor
  // runs a single FIFO queue, so a second Insert finishing proves that
  // everything queued by the first has already run. No sleeping involved.
  pass.Insert(QDir(storeDir.path()).filePath("second"),
              QStringLiteral("secret\n"), false);
  QTRY_COMPARE_WITH_TIMEOUT(insertSpy.count(), 2, 15000);

  QVERIFY2(!QFile::exists(gitLog),
           "Insert must not run git when Use Git is off");
#endif
}

/**
 * @brief A push asked for while a re-encryption runs (Users ▸ OK and a copy
 *        ask for it right after their commit, before the worker is done) is
 *        made once the run ends with every file re-encrypted, and not after a
 *        failed run: the new .gpg-id reached the remote with entries still on
 *        the previous recipients, and a clean run was pushed twice.
 */
void tst_imitatepass::pushAskedForDuringAReencryptionWaitsForIt() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  for (const bool fails : {false, true}) {
    QTemporaryDir storeDir;
    QVERIFY(storeDir.isValid());
    QVERIFY(populateStore(storeDir.path(), 1));
    const QString gpgLog = QDir(storeDir.path()).filePath("gpg-argv.log");
    const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
    const QString fakeGpg =
        fails ? writeCustomGpg(storeDir.path(), gpgLog,
                               {{QStringLiteral("encrypt"),
                                 QStringLiteral("cat >/dev/null; exit 2")}})
              : writeRecordingGpg(storeDir.path(), gpgLog);
    const QString fakeGit = writeRecordingGit(storeDir.path(), gitLog);
    QVERIFY(!fakeGpg.isEmpty() && !fakeGit.isEmpty());
    ImitatePass pass;
    AppSettings s = settingsFor(storeDir.path(), fakeGpg);
    s.useGit = true;
    s.gitExecutable = fakeGit;
    s.autoPush = false;
    pass.init(s);
    QObject ctx;
    Recorder rec;
    record(pass, ctx, rec);
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    QSignalSpy pushSpy(&pass, &Pass::finishedGitPush);
    pass.reencryptPath(storeDir.path());
    // As QtPass::passStoreChanged() would, before the worker is done.
    pass.GitPush();
    QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
    if (fails) {
      QTest::qWait(300);
      QCoreApplication::processEvents();
      QVERIFY2(!hasPush(loggedCalls(gitLog)), "a failed run pushes nothing");
      // Nor does the next automatic push, after any later edit: the
      // recipients change is committed already.
      QVERIFY2(pass.autoPushHeld(), "a failed run holds automatic pushes");
      // A clean run of another folder releases nothing, and its own
      // automatic push waits too: it would publish the store as it is.
      s.gpgExecutable = writeRecordingGpg(storeDir.path(), gpgLog);
      s.autoPush = true;
      pass.init(s);
      QVERIFY(pass.autoPushHeld());
      const QString other = QDir(storeDir.path()).filePath("other");
      QVERIFY(QDir().mkpath(other));
      endSpy.clear();
      pass.reencryptPath(other);
      QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
      QTest::qWait(300);
      QCoreApplication::processEvents();
      QVERIFY2(pass.autoPushHeld(), "a clean run elsewhere releases nothing");
      QVERIFY2(!hasPush(loggedCalls(gitLog)),
               "nor does its own automatic push go");
      // A clean run of the store releases the hold.
      endSpy.clear();
      pass.reencryptPath(storeDir.path());
      QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
      QVERIFY2(!pass.autoPushHeld(), "a clean run releases the hold");
    } else {
      QVERIFY(!pass.autoPushHeld());
      QVERIFY(pushSpy.count() > 0 || pushSpy.wait(5000));
      int pushes = 0;
      for (const QStringList &call : loggedCalls(gitLog)) {
        pushes += call.contains(QStringLiteral("push")) ? 1 : 0;
      }
      QCOMPARE(pushes, 1);
    }
  }
#endif
}

/**
 * @brief A re-encryption that failed with Git off holds automatic pushes as
 *        well: its recipients change is not committed now, but a later
 *        commit (the next run's backup commit once Git is on) sweeps it up
 *        and pushes it. A clean run releases the hold.
 */
void tst_imitatepass::failedReencryptionWithoutGitHoldsToo() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gpgLog = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString failing = writeCustomGpg(
      storeDir.path(), gpgLog,
      {{QStringLiteral("encrypt"), QStringLiteral("cat >/dev/null; exit 2")}});
  QVERIFY(!failing.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), failing);
  s.useGit = false;
  pass.init(s);
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(storeDir.path());
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QVERIFY2(pass.autoPushHeld(), "a failed run holds, Git or not");
  s.gpgExecutable = writeRecordingGpg(storeDir.path(), gpgLog);
  pass.init(s);
  endSpy.clear();
  pass.reencryptPath(storeDir.path());
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QVERIFY2(!pass.autoPushHeld(), "a clean run releases the hold");
#endif
}

/**
 * @brief When a file failed to re-encrypt the store is not pushed even with
 * autoPush on: the remote must not receive recipient metadata that does not
 * match every encrypted file. The user is told why the push was skipped.
 */
void tst_imitatepass::reencryptPathDoesNotPushAfterFailures() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a recording fake git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 2));
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGit = writeRecordingGit(storeDir.path(), gitLog);
  QVERIFY2(!fakeGit.isEmpty(), "failed to write the recording fake git");

  AppSettings settings = settingsFor(storeDir.path(), unstartableGpg());
  settings.useGit = true;
  settings.gitExecutable = fakeGit;
  settings.autoPush = true;
  ImitatePass pass;
  pass.init(settings);
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);

  pass.reencryptPath(storeDir.path());
  QVERIFY(endSpy.wait(30000));
  // Give a wrongly queued push time to reach the fake git before checking.
  QTest::qWait(500);

  QCOMPARE(rec.criticals.size(), 1);
  const QList<QStringList> gitCalls = loggedCalls(gitLog);
  QVERIFY2(!gitCalls.isEmpty(),
           "the fake git must have been used for the backup status check");
  QVERIFY2(!hasPush(gitCalls),
           "a run with failed files must not be pushed to the remote");
  QVERIFY(!rec.statusMessages.isEmpty());
  QVERIFY2(rec.statusMessages.last().contains(QStringLiteral("Not pushing")),
           qPrintable(rec.statusMessages.last()));
#endif
}

/**
 * @brief #1842: a signed .gpg-id used to be verified by path and then read
 *        again; whoever could write the store in between chose the
 *        recipients. The bytes that pass verification are the bytes that are
 *        parsed, so the swap changes nothing.
 */
void tst_imitatepass::insertEncryptsToTheRecipientsWhoseSignatureWasChecked() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  // verify() reads only a regular .gpg-id.sig; the fake gpg ignores what
  // is in it.
  {
    QFile sig(QDir(storeDir.path()).filePath(QStringLiteral(".gpg-id.sig")));
    QVERIFY(sig.open(QIODevice::WriteOnly));
    sig.write("sig");
  }
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeSigningGpg(storeDir.path(), logPath,
                                          QStringLiteral("MALLORY0MALLORY0"));
  QVERIFY(!fakeGpg.isEmpty());

  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.passSigningKey = kSigner;
  pass.init(s);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  pass.Insert(QDir(storeDir.path()).filePath("entry"),
              QStringLiteral("secret\n"), false);
  QVERIFY2(insertSpy.count() > 0 || insertSpy.wait(15000),
           "the signature is valid, so the insert must go through");
  QCOMPARE(criticalSpy.count(), 0);

  const QList<QStringList> calls = loggedCalls(logPath);
  QVERIFY2(std::any_of(calls.cbegin(), calls.cend(),
                       [](const QStringList &c) {
                         return c.contains(QStringLiteral("--verify")) &&
                                c.last() == QStringLiteral("-");
                       }),
           "the signature must be checked against stdin, not a path");
  const QList<QStringList> enc = encryptCalls(calls);
  QCOMPARE(enc.size(), 1);
  QCOMPARE(recipientsOf(enc.first()),
           QStringList{QStringLiteral("0123456789ABCDEF")});
#endif
}

/**
 * @brief gpg never opens a path in the store for output: it writes into a
 *        directory of QtPass's own outside the store, from where the bytes
 *        go into the store through a temporary next to the entry and a
 *        rename; the scratch is gone afterwards, the entry holds the
 *        ciphertext, no temporary is left, and an overwrite replaces an
 *        existing entry the same way. The dialog names a new entry relative
 *        to the store, and that lands in the store, not in the working
 *        directory.
 */
void tst_imitatepass::insertEncryptsIntoATemporaryAndMovesItIntoPlace() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy criticalSpy(&pass, &Pass::critical);

  const QString entry = QDir(storeDir.path()).filePath("new.gpg");
  pass.Insert(QStringLiteral("new"), QStringLiteral("s\n"), false);
  QVERIFY(insertSpy.count() > 0 || insertSpy.wait(15000));
  QCOMPARE(criticalSpy.count(), 0);
  QVERIFY2(!QFileInfo::exists(QDir::current().filePath("new.gpg")),
           "a store-relative name is not resolved against the working "
           "directory");
  const QList<QStringList> enc = encryptCalls(loggedCalls(logPath));
  QCOMPARE(enc.size(), 1);
  const QString output = enc.first().at(enc.first().indexOf("--output") + 1);
  QVERIFY2(output != entry, qPrintable(output));
  QVERIFY2(!output.startsWith(storeDir.path()),
           qPrintable("gpg must not write into the store: " + output));
  QVERIFY2(!QFileInfo::exists(QFileInfo(output).path()),
           "the scratch directory is gone once the entry is in place");
  QFile written(entry);
  QVERIFY(written.open(QIODevice::ReadOnly));
  QCOMPARE(written.readAll(), QByteArray("ciphertext\n"));
  QVERIFY(!QFileInfo(entry).isSymLink());
  QVERIFY(!QFile::exists(entry + QStringLiteral(".insert.bak")));

  // Adding over an existing entry is refused before gpg runs; editing it
  // replaces its bytes.
  QFile::remove(logPath);
  pass.Insert(QDir(storeDir.path()).filePath("entry0"), QStringLiteral("s\n"),
              false);
  QTest::qWait(200);
  QCOMPARE(criticalSpy.count(), 1);
  QVERIFY(criticalSpy.takeFirst().at(1).toString().contains("already exists"));
  QVERIFY(loggedCalls(logPath).isEmpty());
  insertSpy.clear();
  pass.Insert(QDir(storeDir.path()).filePath("entry0"), QStringLiteral("s\n"),
              true);
  QVERIFY(insertSpy.count() > 0 || insertSpy.wait(15000));
  QCOMPARE(criticalSpy.count(), 0);
  QFile edited(QDir(storeDir.path()).filePath("entry0.gpg"));
  QVERIFY(edited.open(QIODevice::ReadOnly));
  QCOMPARE(edited.readAll(), QByteArray("ciphertext\n"));
  QVERIFY(
      !QFile::exists(QDir(storeDir.path()).filePath("entry0.gpg.insert.bak")));
  QCOMPARE(
      QDir(storeDir.path())
          .entryList({QStringLiteral(".*.tmp")}, QDir::Files | QDir::Hidden)
          .size(),
      0);
#endif
}

/**
 * @brief The race #1864 could not close: the entry becomes a link to a file
 *        outside the store between the check and gpg's open. gpg now writes
 *        elsewhere, and the link goes aside as an entry when the ciphertext
 *        moves in; the file it pointed at is untouched.
 */
void tst_imitatepass::insertDoesNotWriteThroughALinkPlantedAfterTheCheck() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString victim = QDir(outsideDir.path()).filePath("important");
  {
    QFile f(victim);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("do not touch");
  }
  const QString entry = QDir(storeDir.path()).filePath("entry0.gpg");
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  // A fake gpg that, when asked to encrypt, first makes the entry a link to
  // the victim (the attacker winning the race), then writes its output
  // where told.
  const QString script = QDir(storeDir.path()).filePath("racing-gpg.sh");
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    QTextStream out(&f);
    out << "#!/bin/sh\n"
        << "printf '%s\\n' \"$*\" >> '" << logPath << "'\n"
        << "mode=''; outfile=''; prev=''\n"
        << "for a in \"$@\"; do\n"
        << "  case \"$a\" in -d) mode=decrypt;; -eq) mode=encrypt;; esac\n"
        << "  [ \"$prev\" = '--output' ] && outfile=\"$a\"\n"
        << "  prev=\"$a\"\n"
        << "done\n"
        << "case \"$mode\" in\n"
        << "  decrypt) printf 'plaintext\\n';;\n"
        << "  encrypt) cat >/dev/null; rm -f '" << entry << "'; ln -s '"
        << victim << "' '" << entry
        << "'; printf 'ciphertext\\n' > "
           "\"$outfile\";;\n"
        << "esac\n"
        << "exit 0\n";
    out.flush();
    f.close();
    QVERIFY(QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                              QFile::ExeOwner));
  }
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), script));
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  pass.Insert(QDir(storeDir.path()).filePath("entry0"), QStringLiteral("s\n"),
              true);
  QVERIFY(insertSpy.count() > 0 || insertSpy.wait(15000));
  QCOMPARE(criticalSpy.count(), 0);
  QFile v(victim);
  QVERIFY(v.open(QIODevice::ReadOnly));
  QCOMPARE(v.readAll(), QByteArray("do not touch"));
  QVERIFY2(!QFileInfo(entry).isSymLink(), "the planted link went aside");
  QFile written(entry);
  QVERIFY(written.open(QIODevice::ReadOnly));
  QCOMPARE(written.readAll(), QByteArray("ciphertext\n"));
  QVERIFY(!QFile::exists(entry + QStringLiteral(".insert.bak")));
#endif
}

/**
 * @brief Adding (not editing) an entry whose name gains a regular file
 *        while gpg runs: the rename refuses to replace it, the add fails
 *        through the ordinary failed-operation path, the file that
 *        appeared is kept, and the git steps queued behind gpg do not run.
 */
void tst_imitatepass::insertDoesNotReplaceAnEntryThatAppearedWhileAdding() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  QVERIFY(QDir(storeDir.path()).mkpath(QStringLiteral(".git")));
  const QString entry = QDir(storeDir.path()).filePath("new.gpg");
  const QString logPath = QDir(storeDir.path()).filePath("argv.log");
  const QString script = QDir(storeDir.path()).filePath("appearing-gpg.sh");
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    QTextStream out(&f);
    out << "#!/bin/sh\n"
        << "printf 'gpg %s\\n' \"$*\" >> '" << logPath << "'\n"
        << "mode=''; outfile=''; prev=''\n"
        << "for a in \"$@\"; do\n"
        << "  case \"$a\" in -d) mode=decrypt;; -eq) mode=encrypt;; esac\n"
        << "  [ \"$prev\" = '--output' ] && outfile=\"$a\"\n"
        << "  prev=\"$a\"\n"
        << "done\n"
        << "case \"$mode\" in\n"
        << "  decrypt) printf 'plaintext\\n';;\n"
        << "  encrypt) cat >/dev/null; printf 'theirs' > '" << entry
        << "'; printf 'ciphertext\\n' > \"$outfile\";;\n"
        << "esac\n"
        << "exit 0\n";
    out.flush();
    f.close();
    QVERIFY(QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                              QFile::ExeOwner));
  }
  const QString fakeGit = writeRecordingGit(storeDir.path(), logPath);
  QVERIFY(!fakeGit.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), script);
  s.useGit = true;
  s.gitExecutable = fakeGit;
  pass.init(s);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy failedSpy(&pass, &Pass::insertFailed);
  pass.Insert(QStringLiteral("new"), QStringLiteral("s\n"), false);
  QVERIFY(errorSpy.count() > 0 || errorSpy.wait(15000));
  QCOMPARE(insertSpy.count(), 0);
  QVERIFY2(errorSpy.first().at(1).toString().contains("already exists"),
           qPrintable(errorSpy.first().at(1).toString()));
  QCOMPARE(failedSpy.count(), 1);
  QVERIFY2(!failedSpy.first().at(1).toBool(),
           "the entry there is another writer's, not this insert's (#1944)");
  QFile kept(entry);
  QVERIFY(kept.open(QIODevice::ReadOnly));
  QCOMPARE(kept.readAll(), QByteArray("theirs"));
  QTest::qWait(300);
  const QList<QStringList> calls = loggedCalls(logPath);
  QVERIFY2(std::none_of(calls.cbegin(), calls.cend(),
                        [](const QStringList &c) {
                          return c.first() == QStringLiteral("git") &&
                                 (c.contains(QStringLiteral("add")) ||
                                  c.contains(QStringLiteral("commit")));
                        }),
           "no git step of a failed add may run");
  QCOMPARE(
      QDir(storeDir.path())
          .entryList({QStringLiteral(".*.tmp")}, QDir::Files | QDir::Hidden)
          .size(),
      0);
#endif
}

/**
 * @brief The entry is placed and then git fails: insertFailed says the entry
 *        was written, so the password dialog does not offer to add it again
 *        under a name it now has (#1944).
 */
void tst_imitatepass::insertReportsTheEntryWrittenWhenGitFails() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  QVERIFY(QDir(storeDir.path()).mkpath(QStringLiteral(".git")));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  const QString failingGit = QDir(storeDir.path()).filePath("failing-git.sh");
  {
    QFile f(failingGit);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\necho 'fatal: unable to write index' >&2\nexit 128\n");
    f.close();
    QVERIFY(QFile::setPermissions(
        failingGit, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
  }
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.useGit = true;
  s.gitExecutable = failingGit;
  pass.init(s);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy failedSpy(&pass, &Pass::insertFailed);
  pass.Insert(QStringLiteral("new"), QStringLiteral("s\n"), false);
  QVERIFY(failedSpy.count() > 0 || failedSpy.wait(15000));
  QCOMPARE(insertSpy.count(), 0);
  QVERIFY2(failedSpy.first().at(1).toBool(),
           "the entry was placed before git failed");
  QVERIFY(QFileInfo::exists(QDir(storeDir.path()).filePath("new.gpg")));
#endif
}

/**
 * @brief A save while git is mid-merge (a pull stopped in a conflict) is
 *        refused before gpg runs, so nothing is committed into the unfinished
 *        operation and the dialog keeps what was typed.
 */
void tst_imitatepass::refusesToInsertDuringAnUnfinishedMerge() {
#ifdef Q_OS_WIN
  QSKIP("uses a real git and a shell-script fake gpg");
#else
  const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
  if (git.isEmpty()) {
    QSKIP("needs a real git");
  }
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  QCOMPARE(runRealGit(git, storeDir.path(),
                      {QStringLiteral("init"), QStringLiteral("-q")}),
           0);
  // A MERGE_HEAD marks a merge the pull left half-done.
  {
    QFile marker(QDir(storeDir.path())
                     .filePath(QStringLiteral(".git/"
                                              "MERGE_HEAD")));
    QVERIFY(marker.open(QIODevice::WriteOnly | QIODevice::Text));
    marker.write("0000000000000000000000000000000000000000\n");
  }
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.useGit = true;
  s.gitExecutable = git;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  pass.Insert(QStringLiteral("newsite"), QStringLiteral("v\n"), false);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Unfinished Git operation"));
  QVERIFY2(
      criticalSpy.first().at(1).toString().contains(QStringLiteral("merge")),
      qPrintable(criticalSpy.first().at(1).toString()));
  QCOMPARE(insertSpy.count(), 0);
  QVERIFY2(!QFileInfo::exists(QDir(storeDir.path()).filePath("newsite.gpg")),
           "nothing is written during the unfinished merge");
  QVERIFY2(!QFile::exists(logPath), "gpg must not run");
#endif
}

/**
 * @brief A re-encryption while git is mid-rebase is refused before the worker
 *        starts, so its backup commit cannot conclude the stopped operation.
 */
void tst_imitatepass::refusesToReencryptDuringAnUnfinishedRebase() {
#ifdef Q_OS_WIN
  QSKIP("uses a real git and a shell-script fake gpg");
#else
  const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
  if (git.isEmpty()) {
    QSKIP("needs a real git");
  }
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  QCOMPARE(runRealGit(git, storeDir.path(),
                      {QStringLiteral("init"), QStringLiteral("-q")}),
           0);
  // A rebase-merge directory marks a stopped rebase.
  QVERIFY(QDir(storeDir.path()).mkpath(QStringLiteral(".git/rebase-merge")));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.useGit = true;
  s.gitExecutable = git;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(storeDir.path());
  QVERIFY(endSpy.count() > 0 || endSpy.wait(5000));
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Unfinished Git operation"));
  QVERIFY2(
      criticalSpy.first().at(1).toString().contains(QStringLiteral("rebase")),
      qPrintable(criticalSpy.first().at(1).toString()));
  QVERIFY2(!QFile::exists(logPath), "no re-encryption gpg must run");
#endif
}

/**
 * @brief A `git stash pop` that conflicts leaves unmerged files but no
 *        MERGE_HEAD or rebase directory. Re-encryption must refuse instead of
 *        committing the conflict markers as its backup.
 */
void tst_imitatepass::reencryptRefusesToCommitAStashPopConflict() {
#ifdef Q_OS_WIN
  QSKIP("uses a real git and a shell-script fake gpg");
#else
  const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
  if (git.isEmpty()) {
    QSKIP("needs a real git");
  }
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString notes = QDir(storeDir.path()).filePath(QStringLiteral("notes"));
  const auto writeNotes = [&notes](const QByteArray &text) {
    QFile f(notes);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           f.write(text) == text.size();
  };
  QVERIFY(writeNotes("base\n"));
  QVERIFY(commitStoreToRealGit(git, storeDir.path()));
  // Stash one change, commit another to the same line, then pop the stash.
  QVERIFY(writeNotes("stashed\n"));
  QCOMPARE(runRealGit(git, storeDir.path(),
                      {QStringLiteral("stash"), QStringLiteral("-q")}),
           0);
  QVERIFY(writeNotes("committed\n"));
  QCOMPARE(runRealGit(git, storeDir.path(),
                      {QStringLiteral("commit"), QStringLiteral("-qam"),
                       QStringLiteral("other")}),
           0);
  QVERIFY(runRealGit(git, storeDir.path(),
                     {QStringLiteral("stash"), QStringLiteral("pop")}) != 0);
  QString status;
  QCOMPARE(runRealGit(git, storeDir.path(),
                      {QStringLiteral("status"), QStringLiteral("--porcelain")},
                      &status),
           0);
  QVERIFY2(status.contains(QStringLiteral("UU notes")), qPrintable(status));
  // None of the markers the entry-time check looks for.
  QVERIFY(!QFile::exists(
      QDir(storeDir.path()).filePath(QStringLiteral(".git/MERGE_HEAD"))));
  const int commitsBefore = commitCount(git, storeDir.path());
  QVERIFY(commitsBefore > 0);

  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.useGit = true;
  s.gitExecutable = git;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(storeDir.path());
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCoreApplication::processEvents();

  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Unfinished Git operation"));
  QVERIFY2(
      criticalSpy.first().at(1).toString().contains(QStringLiteral("unmerged")),
      qPrintable(criticalSpy.first().at(1).toString()));
  QCOMPARE(commitCount(git, storeDir.path()), commitsBefore);
  QCOMPARE(runRealGit(git, storeDir.path(),
                      {QStringLiteral("status"), QStringLiteral("--porcelain")},
                      &status),
           0);
  QVERIFY2(status.contains(QStringLiteral("UU notes")), qPrintable(status));
  QVERIFY(encryptCalls(loggedCalls(logPath)).isEmpty());
#endif
}

/**
 * @brief The backup commit before a re-encryption takes the store only: in
 *        a repository above the store, a modified tracked file outside it
 *        stays uncommitted (autoPush would have published it).
 */
void tst_imitatepass::backupCommitTakesTheStoreOnly() {
#ifdef Q_OS_WIN
  QSKIP("uses a real git and a shell-script fake gpg");
#else
  const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
  if (git.isEmpty()) {
    QSKIP("needs a real git");
  }
  QTemporaryDir top;
  QTemporaryDir tools;
  QVERIFY(top.isValid() && tools.isValid());
  const QString store = QDir(top.path()).filePath(QStringLiteral("store"));
  QVERIFY(QDir().mkpath(store));
  QVERIFY(populateStore(store, 1));
  const QString outside =
      QDir(top.path()).filePath(QStringLiteral("outside.txt"));
  const auto write = [](const QString &path, const QByteArray &bytes) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           f.write(bytes) == bytes.size();
  };
  QVERIFY(write(outside, "before\n"));
  QVERIFY(commitStoreToRealGit(git, top.path()));
  QVERIFY(write(outside, "changed outside the store\n"));
  QVERIFY(write(QDir(store).filePath(QStringLiteral("entry0.gpg")),
                "changed in the store"));

  const QString gpgLog = QDir(tools.path()).filePath(QStringLiteral("gpg.log"));
  const QString fakeGpg = writeRecordingGpg(tools.path(), gpgLog);
  QVERIFY(!fakeGpg.isEmpty());
  AppSettings s = settingsFor(store, fakeGpg);
  s.useGit = true;
  s.gitExecutable = git;
  s.autoPull = false;
  s.autoPush = false;
  // A store kept inside a larger repository on purpose.
  s.gitUseParentRepository = true;
  ImitatePass pass;
  pass.init(s);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  QSignalSpy critical(&pass, &Pass::critical);
  pass.reencryptPath(store);
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  // It ran: a run stopped before the backup commit would pass vacuously.
  QVERIFY2(critical.isEmpty(),
           qPrintable(critical.isEmpty() ? QString()
                                         : critical.first().at(1).toString()));

  QString status;
  QCOMPARE(runRealGit(git, top.path(),
                      {QStringLiteral("status"), QStringLiteral("--porcelain"),
                       QStringLiteral("--"), QStringLiteral("outside.txt")},
                      &status),
           0);
  QVERIFY2(status.startsWith(QStringLiteral(" M outside.txt")),
           qPrintable(status));
  QString logged;
  QCOMPARE(runRealGit(git, top.path(),
                      {QStringLiteral("log"), QStringLiteral("--name-only"),
                       QStringLiteral("--format=")},
                      &logged),
           0);
  QVERIFY2(logged.count(QStringLiteral("outside.txt")) == 1,
           qPrintable(logged));
#endif
}

/**
 * @brief A move commits the move and nothing else: a change someone staged
 *        meanwhile stays staged, out of the commit autoPush sends.
 */
void tst_imitatepass::moveCommitsTheMoveOnly() {
#ifdef Q_OS_WIN
  QSKIP("uses a real git");
#else
  const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
  if (git.isEmpty()) {
    QSKIP("needs a real git");
  }
  QTemporaryDir storeDir;
  QTemporaryDir tools;
  QVERIFY(storeDir.isValid() && tools.isValid());
  const QString store = storeDir.path();
  QVERIFY(populateStore(store, 2));
  QVERIFY(commitStoreToRealGit(git, store));
  {
    QFile f(QDir(store).filePath(QStringLiteral("entry1.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write("staged by someone else");
  }
  QCOMPARE(runRealGit(git, store,
                      {QStringLiteral("add"), QStringLiteral("entry1.gpg")}),
           0);
  const QString fakeGpg = writeRecordingGpg(
      tools.path(), QDir(tools.path()).filePath(QStringLiteral("gpg.log")));
  QVERIFY(!fakeGpg.isEmpty());
  AppSettings s = settingsFor(store, fakeGpg);
  s.useGit = true;
  s.gitExecutable = git;
  s.autoPull = false;
  s.autoPush = false;
  ImitatePass pass;
  pass.init(s);
  pass.Move(QDir(store).filePath(QStringLiteral("entry0.gpg")),
            QDir(store).filePath(QStringLiteral("moved.gpg")), false);
  QTRY_COMPARE_WITH_TIMEOUT(commitCount(git, store), 2, 15000);

  QString status;
  QCOMPARE(runRealGit(git, store,
                      {QStringLiteral("status"), QStringLiteral("--porcelain"),
                       QStringLiteral("--"), QStringLiteral("entry1.gpg")},
                      &status),
           0);
  QVERIFY2(status.startsWith(QStringLiteral("M  entry1.gpg")),
           qPrintable(status));
  QString moved;
  QCOMPARE(runRealGit(git, store,
                      {QStringLiteral("show"), QStringLiteral("--name-only"),
                       QStringLiteral("--no-renames"),
                       QStringLiteral("--format="), QStringLiteral("HEAD")},
                      &moved),
           0);
  QVERIFY2(moved.contains(QStringLiteral("moved.gpg")) &&
               moved.contains(QStringLiteral("entry0.gpg")) &&
               !moved.contains(QStringLiteral("entry1.gpg")),
           qPrintable(moved));
#endif
}

/**
 * @brief A multi-commit cherry-pick or revert keeps its sequencer state after
 *        a conflict resolution is committed, with no CHERRY_PICK_HEAD/
 *        REVERT_HEAD left; a save during it must still be refused.
 */
void tst_imitatepass::refusesToInsertDuringASequencerState() {
#ifdef Q_OS_WIN
  QSKIP("uses a real git and a shell-script fake gpg");
#else
  const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
  if (git.isEmpty()) {
    QSKIP("needs a real git");
  }
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  QCOMPARE(runRealGit(git, storeDir.path(),
                      {QStringLiteral("init"), QStringLiteral("-q")}),
           0);
  // A sequencer directory, with no per-commit head: a stopped multi-commit
  // cherry-pick or revert mid-sequence.
  QVERIFY(QDir(storeDir.path()).mkpath(QStringLiteral(".git/sequencer")));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.useGit = true;
  s.gitExecutable = git;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  pass.Insert(QStringLiteral("newsite"), QStringLiteral("v\n"), false);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Unfinished Git operation"));
  QVERIFY2(criticalSpy.first().at(1).toString().contains(
               QStringLiteral("cherry-pick or revert")),
           qPrintable(criticalSpy.first().at(1).toString()));
  QCOMPARE(insertSpy.count(), 0);
  QVERIFY2(!QFile::exists(logPath), "gpg must not run");
#endif
}

/**
 * @brief The call-time check cannot see a pull queued before the save (the
 *        asynchronous Update) that finishes in a conflict while the save's gpg
 *        step runs. The entry is then re-checked when gpg finishes and not
 *        placed or committed into the unfinished operation; the save fails with
 *        the fields kept, rather than closing as saved.
 */
void tst_imitatepass::refusesASaveWhenAConflictAppearsWhileEncrypting() {
#ifdef Q_OS_WIN
  QSKIP("uses a real git and a shell-script fake gpg");
#else
  const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
  if (git.isEmpty()) {
    QSKIP("needs a real git");
  }
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  QCOMPARE(runRealGit(git, storeDir.path(),
                      {QStringLiteral("init"), QStringLiteral("-q")}),
           0);
  // A fake gpg that writes the ciphertext and, while doing so, drops a
  // MERGE_HEAD: a pull queued before the save finished in a conflict while
  // this gpg ran. The call-time check passed; the re-check at gpg completion
  // must catch it.
  const QString script =
      QDir(storeDir.path()).filePath(QStringLiteral("conflicting-gpg.sh"));
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(QStringLiteral(
                "#!/bin/sh\n"
                "outfile=''; prev=''; mode=''\n"
                "for a in \"$@\"; do\n"
                "  case \"$a\" in -eq) mode=encrypt;; esac\n"
                "  [ \"$prev\" = '--output' ] && outfile=\"$a\"\n"
                "  prev=\"$a\"\n"
                "done\n"
                "[ \"$mode\" = encrypt ] || exit 0\n"
                "cat >/dev/null\n"
                "printf 'ciphertext\\n' > \"$outfile\"\n"
                "printf '%s\\n' 0000000000000000000000000000000000000000 > "
                "'%1/.git/MERGE_HEAD'\n"
                "exit 0\n")
                .arg(storeDir.path())
                .toUtf8());
    f.close();
    QVERIFY(QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                              QFile::ExeOwner));
  }
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), script);
  s.useGit = true;
  s.gitExecutable = git;
  pass.init(s);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy failedSpy(&pass, &Pass::insertFailed);
  pass.Insert(QStringLiteral("newsite"), QStringLiteral("v\n"), false);
  QVERIFY(failedSpy.count() > 0 || failedSpy.wait(15000));
  QCOMPARE(insertSpy.count(), 0);
  QVERIFY2(!failedSpy.first().at(1).toBool(),
           "nothing was placed into the unfinished merge");
  QVERIFY2(failedSpy.first().at(0).toString().contains(QStringLiteral("merge")),
           qPrintable(failedSpy.first().at(0).toString()));
  QVERIFY2(!QFileInfo::exists(QDir(storeDir.path()).filePath("newsite.gpg")),
           "the entry must not be placed into the unfinished merge");
  QString log;
  runRealGit(git, storeDir.path(),
             {QStringLiteral("log"), QStringLiteral("--oneline"),
              QStringLiteral("--all")},
             &log);
  QVERIFY2(!log.contains(QStringLiteral("newsite")),
           qPrintable("the save must not have been committed: " + log));
#endif
}

/**
 * @brief Delete, move and copy have no point to re-check after a queued pull,
 *        so they are refused while a pull is still in flight: its conflict,
 *        which a call-time check cannot see yet, cannot swallow the change.
 */
void tst_imitatepass::refusesToRemoveWhileAPullIsInFlight() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  // The pull sleeps, so it is still in flight (its completion is not delivered)
  // when Remove runs synchronously right after.
  const QString fakeGit = writeScriptedGit(
      storeDir.path(), gitLog, QStringLiteral("  *' pull') sleep 5;;"));
  QVERIFY(!fakeGit.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), unstartableGpg());
  s.useGit = true;
  s.gitExecutable = fakeGit;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy removedSpy(&pass, &Pass::finishedRemove);
  pass.GitPull();
  pass.Remove(QStringLiteral("entry0"), false);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Update in progress"));
  QCOMPARE(removedSpy.count(), 0);
  QVERIFY2(QFileInfo::exists(QDir(storeDir.path()).filePath("entry0.gpg")),
           "the entry must not be removed while a pull is in flight");
#endif
}

/**
 * @brief Saving recipients is refused while a pull is still in flight, as
 *        pass does: the pull lands after the new list is written, and a
 *        newer list it brings was overwritten by the old one plus the
 *        change. Scan ANT-2026-W7W7B1M9.
 */
void tst_imitatepass::refusesToChangeRecipientsWhileAPullIsInFlight() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gpgId = QDir(storeDir.path()).filePath(".gpg-id");
  QFile before(gpgId);
  const QByteArray listed =
      before.open(QIODevice::ReadOnly) ? before.readAll() : QByteArray();
  before.close();
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGit = writeScriptedGit(
      storeDir.path(), gitLog, QStringLiteral("  *' pull') sleep 5;;"));
  QVERIFY(!fakeGit.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), unstartableGpg());
  s.useGit = true;
  s.gitExecutable = fakeGit;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  UserInfo carol;
  carol.key_id = QStringLiteral("693A0AF3FA364E76");
  carol.enabled = true;
  pass.GitPull();
  pass.Init(storeDir.path() + QLatin1Char('/'), {carol});
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Update in progress"));
  QFile after(gpgId);
  QVERIFY(after.open(QIODevice::ReadOnly) || listed.isEmpty());
  QCOMPARE(after.readAll(), listed);
#endif
}

/**
 * @brief Under initIfUnchanged() the list is compared again right before it
 *        is written: one that changed since the users dialog read it (a pull
 *        in a terminal) is left as it is. As read, it is written. Scan
 *        ANT-2026-W7W7B1M9.
 */
void tst_imitatepass::initIfUnchangedLeavesAChangedListAlone() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString store = storeDir.path() + QLatin1Char('/');
  const QString gpgId = QDir(storeDir.path()).filePath(".gpg-id");
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), unstartableGpg()));
  const Pass::RecipientsForEditing read =
      pass.recipientsForEditing(store, store);
  QCOMPARE(read.recipients, QStringList{QStringLiteral("0123456789ABCDEF")});
  UserInfo carol;
  carol.key_id = QStringLiteral("693A0AF3FA364E76");
  carol.enabled = true;

  {
    QFile f(gpgId);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write("FEDCBA9876543210\n");
  }
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QVERIFY(!pass.initIfUnchanged(store, {carol}, store, store, read));
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Recipients not changed"));
  QFile after(gpgId);
  QVERIFY(after.open(QIODevice::ReadOnly));
  QCOMPARE(after.readAll(), QByteArray("FEDCBA9876543210\n"));
  after.close();

  // As read: written (the re-encryption then fails on the missing gpg).
  {
    QFile f(gpgId);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write("0123456789ABCDEF\n");
  }
  criticalSpy.clear();
  QVERIFY(pass.initIfUnchanged(store, {carol}, store, store, read));
  for (const QList<QVariant> &call : std::as_const(criticalSpy)) {
    QVERIFY2(call.at(0).toString() != QStringLiteral("Recipients not changed"),
             qPrintable(call.at(1).toString()));
  }
  QVERIFY(after.open(QIODevice::ReadOnly));
  QVERIFY2(after.readAll().contains("693A0AF3FA364E76"),
           "the list as read is replaced");
}

/**
 * @brief With two inserts queued, a gpg failure of the second must report
 *        written=false even though the first was placed. The "placed" flag is
 *        the answer of the insert whose gpg step just ended, not of whichever
 *        Insert() was called last.
 */
void tst_imitatepass::queuedInsertGpgFailureReportsNotWritten() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QString counter = QDir(storeDir.path()).filePath("gpg-calls");
  const QString script = QDir(storeDir.path()).filePath("first-ok-gpg.sh");
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    // Encrypt: the first call writes the ciphertext and exits 0, the second
    // fails in gpg (exit 2). Decrypt is not used here.
    f.write(
        QStringLiteral("#!/bin/sh\n"
                       "outfile=''; prev=''; mode=''\n"
                       "for a in \"$@\"; do\n"
                       "  case \"$a\" in -eq) mode=encrypt;; esac\n"
                       "  [ \"$prev\" = '--output' ] && outfile=\"$a\"\n"
                       "  prev=\"$a\"\n"
                       "done\n"
                       "[ \"$mode\" = encrypt ] || exit 0\n"
                       "cat >/dev/null\n"
                       "n=$(cat '%1' 2>/dev/null || echo 0); n=$((n+1)); "
                       "echo $n > '%1'\n"
                       "if [ \"$n\" = 1 ]; then printf 'ciphertext\\n' > "
                       "\"$outfile\"; exit 0; fi\n"
                       "echo 'gpg: Bob: skipped: No public key' >&2\nexit 2\n")
            .arg(counter)
            .toUtf8());
    f.close();
    QVERIFY(QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                              QFile::ExeOwner));
  }
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), script);
  s.useGit = false;
  pass.init(s);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy failedSpy(&pass, &Pass::insertFailed);
  // Both queued before either gpg runs: the executor holds the second behind
  // the first.
  pass.Insert(QStringLiteral("first"), QStringLiteral("a\n"), false);
  pass.Insert(QStringLiteral("second"), QStringLiteral("b\n"), false);
  QTRY_COMPARE(insertSpy.count(), 1);
  QTRY_COMPARE(failedSpy.count(), 1);
  QVERIFY2(!failedSpy.first().at(1).toBool(),
           "the second insert's gpg failed: nothing of it was written");
  QVERIFY(QFileInfo::exists(QDir(storeDir.path()).filePath("first.gpg")));
  QVERIFY2(!QFileInfo::exists(QDir(storeDir.path()).filePath("second.gpg")),
           "the failed second insert placed no entry");
#endif
}

/**
 * @brief insertsPending() counts every queued insert until it reports, so a
 *        dialog can tell an earlier insert's report from its own.
 */
void tst_imitatepass::insertsPendingCountsTheInsertsYetToReport() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.useGit = false;
  pass.init(s);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QCOMPARE(pass.insertsPending(), 0);
  // Queued synchronously, so neither has reported yet.
  pass.Insert(QStringLiteral("one"), QStringLiteral("a\n"), false);
  pass.Insert(QStringLiteral("two"), QStringLiteral("b\n"), false);
  QCOMPARE(pass.insertsPending(), 2);
  QTRY_COMPARE(insertSpy.count(), 2);
  QCOMPARE(pass.insertsPending(), 0);
#endif
}

/**
 * @brief A report that never arrives would leave insertsPending() one too
 *        high for the session, trapping every later dialog. When the queue
 *        drains (nothing runs, nothing waits) the count returns to zero.
 */
void tst_imitatepass::aLostInsertReportIsHealedWhenTheQueueDrains() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  LeakyImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.useGit = false;
  pass.init(s);
  // An insert whose report never comes back leaves the count stuck.
  pass.leakOneInsertReport();
  QCOMPARE(pass.insertsPending(), 1);

  // Any run that drains the queue clears it: a normal insert, which reports
  // and then leaves the executor idle.
  QSignalSpy idleSpy(&pass, &Pass::idle);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  pass.Insert(QStringLiteral("entry"), QStringLiteral("v\n"), false);
  QTRY_COMPARE(insertSpy.count(), 1);
  QTRY_VERIFY(idleSpy.count() > 0);
  QCOMPARE(pass.insertsPending(), 0);
#endif
}

/**
 * @brief When gpg fails, the temporary it was to write is removed, the
 *        entry is left as it was, and the failure is reported.
 */
void tst_imitatepass::insertRemovesTheTemporaryWhenGpgFails() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString script = QDir(storeDir.path()).filePath("failing-gpg.sh");
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    // The keyring lists (empty) for the recipient-key check, unlogged;
    // every other call fails.
    f.write(QStringLiteral("#!/bin/sh\ncase \"$*\" in *--list-keys*) exit 0;; "
                           "esac\nprintf '%s\\n' \"$*\" >> '%1'\ncat "
                           ">/dev/null\nexit 2\n")
                .arg(logPath)
                .toUtf8());
    f.close();
    QVERIFY(QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                              QFile::ExeOwner));
  }
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), script));
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  QSignalSpy failedSpy(&pass, &Pass::insertFailed);
  pass.Insert(QDir(storeDir.path()).filePath("entry0"), QStringLiteral("s\n"),
              true);
  QVERIFY(errorSpy.count() > 0 || errorSpy.wait(15000));
  QCOMPARE(insertSpy.count(), 0);
  QCOMPARE(failedSpy.count(), 1);
  QVERIFY2(!failedSpy.first().at(1).toBool(), "gpg failed: nothing written");
  QFile kept(QDir(storeDir.path()).filePath("entry0.gpg"));
  QVERIFY(kept.open(QIODevice::ReadOnly));
  QCOMPARE(kept.readAll(), QByteArray("not really encrypted"));
  const QList<QStringList> enc = encryptCalls(loggedCalls(logPath));
  QCOMPARE(enc.size(), 1);
  const QString output = enc.first().at(enc.first().indexOf("--output") + 1);
  QVERIFY2(!QFileInfo::exists(QFileInfo(output).path()),
           "the scratch directory goes with the failed insert");
  QCOMPARE(
      QDir(storeDir.path())
          .entryList({QStringLiteral(".*.tmp")}, QDir::Files | QDir::Hidden)
          .size(),
      0);
#endif
}

/**
 * @brief Copy reads the source pinned as a regular file and writes the
 *        copy through a staged sibling and a rename: the destination holds
 *        the source's bytes, no temporary is left, an existing destination
 *        survives an unforced copy and is replaced by a forced one.
 */
void tst_imitatepass::
    copyWritesTheBytesThroughAStagedFileAndKeepsAnUnforcedTarget() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  const QString logPath = root.filePath(QStringLiteral("gpg-argv.log"));
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  const QString src = root.filePath(QStringLiteral("entry0.gpg"));
  const QString dst = root.filePath(QStringLiteral("copy.gpg"));
  pass.Copy(src, dst, false);
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  endSpy.clear();
  QVERIFY2(criticalSpy.isEmpty(),
           qPrintable(criticalSpy.isEmpty()
                          ? QString()
                          : criticalSpy.first().at(1).toString()));
  QFile copied(dst);
  QVERIFY(copied.open(QIODevice::ReadOnly));
  {
    const QByteArray bytes = copied.readAll();
    QVERIFY2(bytes == QByteArray("not really encrypted") ||
                 bytes == QByteArray("ciphertext\n"),
             bytes.constData());
  }
  QCOMPARE(
      root.entryList({QStringLiteral(".*.tmp")}, QDir::Files | QDir::Hidden)
          .size(),
      0);
  // Unforced onto an existing entry: refused, the entry as it was.
  {
    QFile f(dst);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write("other");
  }
  pass.Copy(src, dst, false);
  QTest::qWait(300);
  QCOMPARE(criticalSpy.count(), 1);
  QFile kept(dst);
  QVERIFY(kept.open(QIODevice::ReadOnly));
  QCOMPARE(kept.readAll(), QByteArray("other"));
  kept.close();
  pass.Copy(src, dst, true);
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCOMPARE(criticalSpy.count(), 1);
  QFile replaced(dst);
  QVERIFY(replaced.open(QIODevice::ReadOnly));
  // The re-encryption pass rewrites entries whose recipients differ; the
  // fake gpg turns every one into "ciphertext", so the copy read from the
  // source is one of the two.
  const QByteArray bytes = replaced.readAll();
  QVERIFY2(bytes == QByteArray("not really encrypted") ||
               bytes == QByteArray("ciphertext\n"),
           bytes.constData());
  QVERIFY(!QFileInfo(dst).isSymLink());
#endif
}

/**
 * @brief Rollback: a genuinely signed recipient list that names a member
 *        since removed is put back into the store. The signature is valid,
 *        so before generations it was accepted and the next entry encrypted
 *        to the removed member. Now: Init writes generation 1 and then 2;
 *        the generation-1 pair restored is refused with a message naming
 *        both numbers, nothing is encrypted; saving the list again writes 3
 *        and the store works again.
 */
void tst_imitatepass::anOlderSignedGpgIdIsRefusedUntilSavedAgain() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QString gpgIdFile = QDir(storeDir.path()).filePath(".gpg-id");
  const QString sigFile = gpgIdFile + ".sig";
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeSigningGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.passSigningKey = kSigner;
  pass.init(s);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  UserInfo alice;
  alice.key_id = kSigner;
  alice.enabled = true;
  alice.have_secret = true;
  UserInfo bob;
  bob.key_id = QStringLiteral("89ABCDEF0123456789ABCDEF0123456789ABCDEF");
  bob.enabled = true;
  const QString store = QDir(storeDir.path()).path() + QLatin1Char('/');

  // Generation 1: Alice and Bob.
  pass.Init(store, {alice, bob});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  endSpy.clear();
  QFile g1(gpgIdFile);
  QVERIFY(g1.open(QIODevice::ReadOnly));
  const QByteArray gen1 = g1.readAll();
  g1.close();
  QVERIFY2(gen1.startsWith(
               "# QtPass-GpgId-Generation: 1\n# QtPass-GpgId-Folder: .\n"),
           gen1.constData());
  QVERIFY(gen1.contains(bob.key_id.toUtf8()));
  QFile s1(sigFile);
  QVERIFY(s1.open(QIODevice::ReadOnly));
  const QByteArray sig1 = s1.readAll();
  s1.close();

  // Generation 2: Bob is out.
  pass.Init(store, {alice});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  endSpy.clear();
  {
    QFile g2(gpgIdFile);
    QVERIFY(g2.open(QIODevice::ReadOnly));
    const QByteArray gen2 = g2.readAll();
    QVERIFY2(gen2.startsWith("# QtPass-GpgId-Generation: 2\n"),
             gen2.constData());
    QVERIFY(!gen2.contains(bob.key_id.toUtf8()));
  }
  QCOMPARE(criticalSpy.count(), 0);

  // The attacker puts the generation-1 pair back. Its signature is genuine.
  {
    QFile g(gpgIdFile);
    QVERIFY(g.open(QIODevice::WriteOnly | QIODevice::Truncate));
    g.write(gen1);
    QFile sg(sigFile);
    QVERIFY(sg.open(QIODevice::WriteOnly | QIODevice::Truncate));
    sg.write(sig1);
  }
  QFile::remove(logPath);
  pass.Insert(QDir(storeDir.path()).filePath("entry"),
              QStringLiteral("secret\n"), false);
  QTest::qWait(500);
  QCOMPARE(insertSpy.count(), 0);
  QCOMPARE(criticalSpy.count(), 1);
  const QString why = criticalSpy.takeFirst().at(1).toString();
  QVERIFY2(why.contains(QStringLiteral("generation 1")) &&
               why.contains(QStringLiteral("generation 2")) &&
               why.contains(QStringLiteral("Users")),
           qPrintable(why));
  QVERIFY2(encryptCalls(loggedCalls(logPath)).isEmpty(),
           "nothing may be encrypted to the rolled-back list");

  // The way through: save the list again, which writes generation 3.
  pass.Init(store, {alice});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QFile g3(gpgIdFile);
  QVERIFY(g3.open(QIODevice::ReadOnly));
  QVERIFY(g3.readAll().startsWith("# QtPass-GpgId-Generation: 3\n"));
  g3.close();
  QFile::remove(logPath);
  pass.Insert(QDir(storeDir.path()).filePath("entry"),
              QStringLiteral("secret\n"), false);
  QVERIFY(insertSpy.count() > 0 || insertSpy.wait(15000));
  QCOMPARE(criticalSpy.count(), 0);
  QCOMPARE(recipientsOf(encryptCalls(loggedCalls(logPath)).first()),
           QStringList{kSigner});
#endif
}

/**
 * @brief Two devices both write generation 2 from 1 (Git's conflict); the
 *        device that wrote one of them meets the other, genuinely signed,
 *        with its own generation number: not a rollback, a conflict. Nothing
 *        is encrypted to it until a holder of the signing key saves again,
 *        which writes generation 3.
 */
/**
 * @brief #2050 end to end: saving the recipients of a store whose lists
 *        carry a store id takes that id over and writes it; a list of
 *        another store, signed with the same key and copied over the root,
 *        is then refused and nothing is encrypted to it, even with a higher
 *        generation.
 */
void tst_imitatepass::aListOfAnotherStoreIsRefused() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QString gpgIdFile = QDir(storeDir.path()).filePath(".gpg-id");
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeSigningGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  const QString ours = QStringLiteral("0123456789abcdef0123456789abcdef");
  const QString theirs = QStringLiteral("fedcba9876543210fedcba9876543210");
  // Another device's list of this store, already on disk with its id.
  {
    QFile g(gpgIdFile);
    QVERIFY(g.open(QIODevice::WriteOnly | QIODevice::Truncate));
    g.write(GpgIdGeneration::withHeader(1, QStringLiteral("."),
                                        (kSigner + "\n").toUtf8(), ours));
    QFile sig(gpgIdFile + QStringLiteral(".sig"));
    QVERIFY(sig.open(QIODevice::WriteOnly));
    sig.write("sig");
  }
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.passSigningKey = kSigner;
  pass.init(s);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  UserInfo alice;
  alice.key_id = kSigner;
  alice.enabled = true;
  alice.have_secret = true;
  const QString store = QDir(storeDir.path()).path() + QLatin1Char('/');

  pass.Init(store, {alice});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCOMPARE(criticalSpy.count(), 0);
  {
    QFile g(gpgIdFile);
    QVERIFY(g.open(QIODevice::ReadOnly));
    const QByteArray saved = g.readAll();
    QVERIFY2(
        saved.contains("\n# QtPass-GpgId-Store: " + ours.toLatin1() + "\n"),
        saved.constData());
  }

  // Store A's list, same key and folder, generation 9, Bob included.
  const QString bob =
      QStringLiteral("89ABCDEF0123456789ABCDEF0123456789ABCDEF");
  {
    QFile g(gpgIdFile);
    QVERIFY(g.open(QIODevice::WriteOnly | QIODevice::Truncate));
    g.write(GpgIdGeneration::withHeader(9, QStringLiteral("."),
                                        (kSigner + "\n" + bob + "\n").toUtf8(),
                                        theirs));
  }
  QFile::remove(logPath);
  pass.Insert(QDir(storeDir.path()).filePath("entry"),
              QStringLiteral("secret\n"), false);
  QTest::qWait(500);
  QCOMPARE(insertSpy.count(), 0);
  QCOMPARE(criticalSpy.count(), 1);
  const QString why = criticalSpy.takeFirst().at(1).toString();
  QVERIFY2(why.contains(QStringLiteral("another password store")) &&
               why.contains(theirs),
           qPrintable(why));
  QVERIFY2(encryptCalls(loggedCalls(logPath)).isEmpty(),
           "nothing may be encrypted to another store's list");
#endif
}

/**
 * @brief A signed list that this store refuses lends the list saved next
 *        no store id. Another store's list, signed with the same key and
 *        copied over the root of a store this device knows by no id yet
 *        (its lists were written before store lines), is refused as a
 *        rollback or a conflict. Saving the recipients then gives the store
 *        an id of its own, not the copied list's: with that id, the new list
 *        would be accepted as a newer list of the other store.
 */
void tst_imitatepass::aRefusedListLendsNoStoreId() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  const QString theirs = QStringLiteral("fedcba9876543210fedcba9876543210");
  const QString bob =
      QStringLiteral("89ABCDEF0123456789ABCDEF0123456789ABCDEF");
  // A rollback (generation 1 below the accepted 3) and a conflict (the
  // accepted generation 3, other bytes).
  for (const qint64 copied : {qint64(1), qint64(3)}) {
    QTemporaryDir storeDir;
    QVERIFY(storeDir.isValid());
    QVERIFY(populateStore(storeDir.path(), 0));
    const QString gpgIdFile = QDir(storeDir.path()).filePath(".gpg-id");
    const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
    const QString fakeGpg = writeSigningGpg(storeDir.path(), logPath);
    QVERIFY(!fakeGpg.isEmpty());
    const QString store = QDir(storeDir.path()).path() + QLatin1Char('/');
    // This store's generation 3, written before store lines, accepted here.
    const QByteArray own = GpgIdGeneration::withHeader(
        3, QStringLiteral("."), (kSigner + "\n").toUtf8(), QString());
    QCOMPARE(GpgIdGeneration::accept(gpgIdFile, own, store),
             GpgIdGeneration::Verdict::Accepted);
    // Another store's list, same key and folder, copied over it.
    {
      QFile g(gpgIdFile);
      QVERIFY(g.open(QIODevice::WriteOnly | QIODevice::Truncate));
      g.write(GpgIdGeneration::withHeader(
          copied, QStringLiteral("."), (kSigner + "\n" + bob + "\n").toUtf8(),
          theirs));
      QFile sig(gpgIdFile + QStringLiteral(".sig"));
      QVERIFY(sig.open(QIODevice::WriteOnly));
      sig.write("sig");
    }
    QVERIFY(GpgIdGeneration::accept(
                gpgIdFile,
                [&] {
                  QFile g(gpgIdFile);
                  return g.open(QIODevice::ReadOnly) ? g.readAll()
                                                     : QByteArray();
                }(),
                store) != GpgIdGeneration::Verdict::Accepted);

    ImitatePass pass;
    AppSettings s = settingsFor(storeDir.path(), fakeGpg);
    s.passSigningKey = kSigner;
    pass.init(s);
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    UserInfo alice;
    alice.key_id = kSigner;
    alice.enabled = true;
    alice.have_secret = true;
    pass.Init(store, {alice});
    QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));

    QFile g(gpgIdFile);
    QVERIFY(g.open(QIODevice::ReadOnly));
    const QByteArray saved = g.readAll();
    const std::optional<GpgIdGeneration::Header> header =
        GpgIdGeneration::parse(saved);
    QVERIFY2(header.has_value(), saved.constData());
    QCOMPARE(header->generation, qint64(4));
    QVERIFY2(header->store.has_value(), saved.constData());
    QVERIFY2(*header->store != theirs,
             "the refused list's store id must not be taken over");
    QCOMPARE(GpgIdGeneration::storeIdFor(store, std::nullopt), header->store);
  }
#endif
}

void tst_imitatepass::aDifferentListOfTheSameGenerationIsAConflict() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QString gpgIdFile = QDir(storeDir.path()).filePath(".gpg-id");
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeSigningGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.passSigningKey = kSigner;
  pass.init(s);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  UserInfo alice;
  alice.key_id = kSigner;
  alice.enabled = true;
  alice.have_secret = true;
  const QString bob =
      QStringLiteral("89ABCDEF0123456789ABCDEF0123456789ABCDEF");
  const QString store = QDir(storeDir.path()).path() + QLatin1Char('/');

  // Generations 1 and 2, this device's.
  pass.Init(store, {alice});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  endSpy.clear();
  pass.Init(store, {alice});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  endSpy.clear();
  {
    QFile g2(gpgIdFile);
    QVERIFY(g2.open(QIODevice::ReadOnly));
    QVERIFY(g2.readAll().startsWith("# QtPass-GpgId-Generation: 2\n"));
  }
  QCOMPARE(criticalSpy.count(), 0);

  // The other device's generation 2, Bob included, arrives with the pull
  // (the fake gpg verifies it, as the real one would: it is signed). It is
  // this store's, so it carries the store's id.
  const std::optional<QString> storeId =
      GpgIdGeneration::storeIdFor(storeDir.path(), std::nullopt);
  QVERIFY(storeId.has_value());
  {
    QFile g(gpgIdFile);
    QVERIFY(g.open(QIODevice::WriteOnly | QIODevice::Truncate));
    g.write(GpgIdGeneration::withHeader(2, QStringLiteral("."),
                                        (kSigner + "\n" + bob + "\n").toUtf8(),
                                        *storeId));
  }
  QFile::remove(logPath);
  pass.Insert(QDir(storeDir.path()).filePath("entry"),
              QStringLiteral("secret\n"), false);
  QTest::qWait(500);
  QCOMPARE(insertSpy.count(), 0);
  QCOMPARE(criticalSpy.count(), 1);
  const QString why = criticalSpy.takeFirst().at(1).toString();
  QVERIFY2(why.contains(QStringLiteral("generation 2")) &&
               why.contains(QStringLiteral("same generation")) &&
               why.contains(QStringLiteral("Users")),
           qPrintable(why));
  QVERIFY2(encryptCalls(loggedCalls(logPath)).isEmpty(),
           "nothing may be encrypted to a list this device did not accept");

  // The way through: a save, which writes generation 3 over the conflict.
  pass.Init(store, {alice});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  {
    QFile g3(gpgIdFile);
    QVERIFY(g3.open(QIODevice::ReadOnly));
    QVERIFY(g3.readAll().startsWith("# QtPass-GpgId-Generation: 3\n"));
  }
  QFile::remove(logPath);
  pass.Insert(QDir(storeDir.path()).filePath("entry"),
              QStringLiteral("secret\n"), false);
  QVERIFY(insertSpy.count() > 0 || insertSpy.wait(15000));
  QCOMPARE(criticalSpy.count(), 0);
  QCOMPARE(recipientsOf(encryptCalls(loggedCalls(logPath)).first()),
           QStringList{kSigner});
#endif
}

/**
 * @brief Relocation: the root's signed pair (still naming Bob) copied into
 *        a folder that never had a list of its own. The folder's record is
 *        empty, so first sight would accept it; the folder line says it was
 *        written for ".", and nothing is encrypted to it.
 */
void tst_imitatepass::aSignedGpgIdCopiedIntoAnotherFolderIsRefused() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  const QString logPath = root.filePath("gpg-argv.log");
  const QString fakeGpg = writeSigningGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.passSigningKey = kSigner;
  pass.init(s);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  UserInfo alice;
  alice.key_id = kSigner;
  alice.enabled = true;
  alice.have_secret = true;
  UserInfo bob;
  bob.key_id = QStringLiteral("89ABCDEF0123456789ABCDEF0123456789ABCDEF");
  bob.enabled = true;
  const QString store = root.path() + QLatin1Char('/');
  pass.Init(store, {alice, bob});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  endSpy.clear();
  pass.Init(store, {alice});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCOMPARE(criticalSpy.count(), 0);
  // The attacker kept the generation-1 pair and plants it in a new folder.
  QVERIFY(root.mkpath(QStringLiteral("team")));
  QVERIFY(QFile::copy(root.filePath(".gpg-id"), root.filePath("team/.gpg-id")));
  QVERIFY(QFile::copy(root.filePath(".gpg-id.sig"),
                      root.filePath("team/.gpg-id.sig")));
  {
    // ... the old one, with Bob: rewrite team/.gpg-id from the gen-1 shape.
    QFile f(root.filePath("team/.gpg-id"));
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write(GpgIdGeneration::withHeader(
        1, QStringLiteral("."),
        (alice.key_id + "\n" + bob.key_id + "\n").toUtf8()));
  }
  QFile::remove(logPath);
  pass.Insert(root.filePath("team/entry"), QStringLiteral("secret\n"), false);
  QTest::qWait(500);
  QCOMPARE(insertSpy.count(), 0);
  QCOMPARE(criticalSpy.count(), 1);
  const QString why = criticalSpy.takeFirst().at(1).toString();
  QVERIFY2(why.contains(QStringLiteral("\".\"")) &&
               why.contains(QStringLiteral("\"team\"")),
           qPrintable(why));
  QVERIFY2(encryptCalls(loggedCalls(logPath)).isEmpty(),
           "nothing may be encrypted to a relocated list");
#endif
}

/**
 * @brief A planted, unsigned header at the top of the grammar must not
 *        drive the counter: the save after it still writes a small number
 *        (the list on disk did not verify, so its number is not taken), and
 *        the store keeps working.
 */
void tst_imitatepass::aPlantedGenerationDoesNotMoveTheCounter() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  const QString gpgIdFile = root.filePath(".gpg-id");
  const QString logPath = root.filePath("gpg-argv.log");
  // This fake reports VALIDSIG for anything, so make the planted list fail
  // the read some other way: the folder line names another folder.
  const QString fakeGpg = writeSigningGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.passSigningKey = kSigner;
  pass.init(s);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  UserInfo alice;
  alice.key_id = kSigner;
  alice.enabled = true;
  alice.have_secret = true;
  const QString store = root.path() + QLatin1Char('/');
  pass.Init(store, {alice});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  endSpy.clear();
  {
    QFile f(gpgIdFile);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write("# QtPass-GpgId-Generation: 999999999999999999\n"
            "# QtPass-GpgId-Folder: elsewhere\n" +
            alice.key_id.toUtf8() + "\n");
  }
  // Insert is refused (the list is not this folder's) ...
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  pass.Insert(root.filePath("entry"), QStringLiteral("secret\n"), false);
  QTest::qWait(500);
  QCOMPARE(insertSpy.count(), 0);
  QVERIFY(criticalSpy.count() >= 1);
  criticalSpy.clear();
  // ... and the save that follows writes generation 2, not 10^18.
  pass.Init(store, {alice});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCOMPARE(criticalSpy.count(), 0);
  QFile g(gpgIdFile);
  QVERIFY(g.open(QIODevice::ReadOnly));
  const QByteArray written = g.readAll();
  QVERIFY2(written.startsWith("# QtPass-GpgId-Generation: 2\n"),
           written.constData());
  QVERIFY(GpgIdGeneration::parse(written).has_value());
  QFile::remove(logPath);
  pass.Insert(root.filePath("entry"), QStringLiteral("secret\n"), false);
  QVERIFY(insertSpy.count() > 0 || insertSpy.wait(15000));
#endif
}

void tst_imitatepass::reencryptUsesTheRecipientsWhoseSignatureWasChecked() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 2));
  // verify() reads only a regular .gpg-id.sig; the fake gpg ignores what
  // is in it.
  {
    QFile sig(QDir(storeDir.path()).filePath(QStringLiteral(".gpg-id.sig")));
    QVERIFY(sig.open(QIODevice::WriteOnly));
    sig.write("sig");
  }
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeSigningGpg(storeDir.path(), logPath,
                                          QStringLiteral("MALLORY0MALLORY0"));
  QVERIFY(!fakeGpg.isEmpty());

  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.passSigningKey = kSigner;
  pass.init(s);
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(storeDir.path());
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCoreApplication::processEvents();
  QVERIFY2(rec.criticals.isEmpty(), qPrintable(rec.criticals.join("; ")));

  const QList<QStringList> enc = encryptCalls(loggedCalls(logPath));
  QCOMPARE(enc.size(), 2);
  for (const QStringList &argv : enc) {
    QCOMPARE(recipientsOf(argv),
             QStringList{QStringLiteral("0123456789ABCDEF")});
  }
#endif
}

/**
 * @brief The recipient list and its signature go into one commit; two
 *        commits left the repository with a new list under the old signature
 *        in between, for good when the second one failed.
 */
void tst_imitatepass::initCommitsGpgIdAndSignatureTogether() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gpgLog = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGpg = writeSigningGpg(storeDir.path(), gpgLog);
  const QString fakeGit = writeGitFailingOn(storeDir.path(), gitLog, QString());
  QVERIFY(!fakeGpg.isEmpty() && !fakeGit.isEmpty());

  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.passSigningKey = kSigner;
  s.useGit = true;
  s.addGPGId = true;
  s.gitExecutable = fakeGit;
  pass.init(s);
  QSignalSpy initSpy(&pass, &Pass::finishedInit);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  UserInfo alice;
  alice.key_id = QStringLiteral("0123456789ABCDEF");
  alice.enabled = true;
  pass.Init(QDir(storeDir.path()).path() + QLatin1Char('/'), {alice});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QVERIFY2(initSpy.count() > 0 || initSpy.wait(5000),
           "finishedInit must follow a successful commit");

  const QList<QStringList> git = loggedCalls(gitLog);
  QList<QStringList> commits;
  for (const QStringList &c : git)
    if (c.contains(QStringLiteral("commit")))
      commits << c;
  QVERIFY2(!commits.isEmpty(), "the .gpg-id must be committed");
  const QStringList &first = commits.first();
  const QStringList paths =
      first.mid(first.lastIndexOf(QStringLiteral("--")) + 1);
  QVERIFY2(paths.size() == 2 && paths.first().endsWith(".gpg-id") &&
               paths.last().endsWith(".gpg-id.sig"),
           qPrintable("one commit with both files, got: " + first.join(' ')));
  // The re-encryption's own commits come after, never before, that commit.
  const QList<QStringList> enc = encryptCalls(loggedCalls(gpgLog));
  QCOMPARE(enc.size(), 1);
#endif
}

/**
 * @brief Init() writes and commits the recipients the user ticked, and the
 *        run then pulls. A pull that merges another change to the same list
 *        cleanly would have the entries encrypted to a key nobody chose in
 *        the dialog; without a signing key nothing else notices. The run
 *        stops before any entry is touched and says why. Without such a
 *        change the run goes through to the chosen recipients.
 */
void tst_imitatepass::initStopsWhenThePullChangesTheChosenRecipients() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gpgLog = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), gpgLog);
  QVERIFY(!fakeGpg.isEmpty());
  // A git whose pull, once the marker exists, merges in one more recipient
  // line, as a clean merge of a remote addition would.
  const QString marker = QDir(storeDir.path()).filePath("merge-in-mallory");
  const QString gpgIdFile = QDir(storeDir.path()).filePath(".gpg-id");
  const QString fakeGit = QDir(storeDir.path()).filePath("merge-git.sh");
  {
    QFile f(fakeGit);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    QTextStream out(&f);
    out << "#!/bin/sh\n"
        << "printf '%s\\n' \"$*\" >> '" << gitLog << "'\n"
        << "case \"$*\" in\n"
        << "  *' diff --cached --quiet'*) exit 1;;\n"
        << "  *' pull'*) [ -e '" << marker << "' ] && printf "
        << "'4D414C4C4F525921\\n' >> '" << gpgIdFile << "';;\n"
        << "esac\n"
        << "exit 0\n";
    out.flush();
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }

  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.useGit = true;
  s.addGPGId = true;
  s.autoPull = true;
  s.gitExecutable = fakeGit;
  pass.init(s);
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  const QString chosen = QStringLiteral("FEDCBA9876543210");
  const QString store = QDir(storeDir.path()).path() + QLatin1Char('/');

  // The pull changes nothing: encrypted to the chosen recipient.
  pass.Init(store, {user(chosen)});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QList<QStringList> enc = encryptCalls(loggedCalls(gpgLog));
  QCOMPARE(enc.size(), 1);
  QCOMPARE(recipientsOf(enc.first()), QStringList{chosen});
  QVERIFY2(rec.criticals.isEmpty(), qPrintable(rec.criticals.join('\n')));

  // The pull merges in another recipient: nothing is re-encrypted.
  {
    QFile m(marker);
    QVERIFY(m.open(QIODevice::WriteOnly));
  }
  QFile::remove(gpgLog);
  QFile::remove(gitLog);
  endSpy.clear();
  const QString other = QStringLiteral("0011223344556677");
  pass.Init(store, {user(other)});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QTest::qWait(100);
  QCoreApplication::processEvents();
  QVERIFY2(encryptCalls(loggedCalls(gpgLog)).isEmpty(),
           "no entry may be encrypted to recipients nobody chose");
  QCOMPARE(rec.criticals.size(), 1);
  QVERIFY2(
      rec.criticals.first().contains(
          QStringLiteral("changed the recipients")) &&
          rec.criticals.first().contains(QStringLiteral("previous recipients")),
      qPrintable(rec.criticals.first()));
  bool pulled = false;
  for (const QStringList &c : loggedCalls(gitLog)) {
    pulled = pulled || c.contains(QStringLiteral("pull"));
  }
  QVERIFY(pulled);

  // A later re-encryption the user asks for is not Init()'s: it takes the
  // lists as they are now, with no check left over from the refused run.
  QVERIFY(QFile::remove(marker));
  QFile::remove(gpgLog);
  endSpy.clear();
  pass.reencryptPath(store);
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QTest::qWait(100);
  QCoreApplication::processEvents();
  QCOMPARE(rec.criticals.size(), 1);
  QCOMPARE(encryptCalls(loggedCalls(gpgLog)).size(), 1);
#endif
}

/**
 * @brief A failed .gpg-id commit used to stop Init before re-encrypting: the
 *        list on disk named the new recipients while every entry stayed
 *        readable by whoever had just been removed. Now the entries are
 *        re-encrypted anyway, Git is not asked for anything more (no pull,
 *        backup commit, per-entry commit or push, which would fail the same
 *        way or publish an uncommitted state), and a critical() says the
 *        change is not committed.
 */
void tst_imitatepass::initReencryptsWithoutGitWhenTheGpgIdCommitFails() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gpgLog = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGpg = writeSigningGpg(storeDir.path(), gpgLog);
  const QString fakeGit =
      writeGitFailingOn(storeDir.path(), gitLog, QStringLiteral("commit"));
  QVERIFY(!fakeGpg.isEmpty() && !fakeGit.isEmpty());

  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.passSigningKey = kSigner;
  s.useGit = true;
  s.addGPGId = true;
  s.autoPull = true;
  s.autoPush = true;
  s.gitExecutable = fakeGit;
  pass.init(s);
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy initSpy(&pass, &Pass::finishedInit);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  const QString newRecipient = QStringLiteral("FEDCBA9876543210");
  pass.Init(QDir(storeDir.path()).path() + QLatin1Char('/'),
            {user(newRecipient)});
  QVERIFY2(errorSpy.count() > 0, "git's error must reach the output panel");
  QVERIFY2(endSpy.count() > 0 || endSpy.wait(15000),
           "the folder must be re-encrypted although the commit failed");
  QTest::qWait(300);
  QCoreApplication::processEvents();
  QCOMPARE(initSpy.count(), 0);

  const QList<QStringList> enc = encryptCalls(loggedCalls(gpgLog));
  QCOMPARE(enc.size(), 1);
  QCOMPARE(recipientsOf(enc.first()), QStringList{newRecipient});

  QCOMPARE(rec.criticals.size(), 1);
  const QString &msg = rec.criticals.first();
  QVERIFY2(msg.contains(QStringLiteral("Git commit failed")) &&
               msg.contains(QStringLiteral("re-encrypted to them")) &&
               msg.contains(QStringLiteral("not committed or pushed")),
           qPrintable(msg));

  const QList<QStringList> git = loggedCalls(gitLog);
  QVERIFY(!git.isEmpty());
  QVERIFY2(git.last().contains(QStringLiteral("commit")),
           qPrintable("no git after the failed commit, got: " +
                      git.last().join(' ')));
  int commits = 0;
  for (const QStringList &c : git) {
    QVERIFY2(!c.contains(QStringLiteral("pull")) &&
                 !c.contains(QStringLiteral("push")) &&
                 !c.contains(QStringLiteral("status")),
             qPrintable(c.join(' ')));
    if (c.contains(QStringLiteral("commit")))
      ++commits;
  }
  QCOMPARE(commits, 1);
#endif
}

/**
 * @brief Commit failed and re-encryption failed as well: the message must
 *        not claim the entries were re-encrypted, but say they are still
 *        encrypted to the previous recipients.
 */
void tst_imitatepass::
    initSaysTheEntriesKeepTheOldRecipientsWhenReencryptionFailsToo() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gpgLog = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGpg = writeCustomGpg(
      storeDir.path(), gpgLog,
      {{QStringLiteral("encrypt"), QStringLiteral("cat >/dev/null; exit 2")}});
  const QString fakeGit =
      writeGitFailingOn(storeDir.path(), gitLog, QStringLiteral("commit"));
  QVERIFY(!fakeGpg.isEmpty() && !fakeGit.isEmpty());

  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.passSigningKey = kSigner;
  s.useGit = true;
  s.addGPGId = true;
  s.gitExecutable = fakeGit;
  pass.init(s);
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.Init(QDir(storeDir.path()).path() + QLatin1Char('/'),
            {user(QStringLiteral("FEDCBA9876543210"))});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCoreApplication::processEvents();

  QVERIFY2(
      std::any_of(rec.criticals.cbegin(), rec.criticals.cend(),
                  [](const QString &m) {
                    return m.contains(QStringLiteral("Git commit failed")) &&
                           m.contains(
                               QStringLiteral("still encrypted to the previous "
                                              "recipients")) &&
                           !m.contains(QStringLiteral("re-encrypted to them"));
                  }),
      qPrintable(rec.criticals.join(" | ")));
#endif
}

/**
 * @brief The reported case end to end, with a real Git repository whose
 *        index is locked by a stale `.git/index.lock`: `git add` of the new
 *        `.gpg-id` fails. The entries must still end up encrypted to the new
 *        recipients only, the critical() must name the failed commit and
 *        Git's own error, and nothing may be committed.
 */
void tst_imitatepass::
    initWithALockedGitIndexStillReencryptsAndCommitsNothing() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
  if (git.isEmpty())
    QSKIP("git not installed");
  QTemporaryDir storeDir;
  QTemporaryDir toolsDir;
  QVERIFY(storeDir.isValid() && toolsDir.isValid());
  const QString gpgLog = QDir(toolsDir.path()).filePath("gpg-argv.log");
  const AppSettings s =
      realGitStore(storeDir.path(), toolsDir.path(), gpgLog, git);
  QVERIFY2(!s.passStore.isEmpty(), "setting up the Git store failed");
  QCOMPARE(commitCount(git, storeDir.path()), 1);
  {
    QFile lock(QDir(storeDir.path()).filePath(".git/index.lock"));
    QVERIFY(lock.open(QIODevice::WriteOnly));
  }

  ImitatePass pass;
  pass.init(s);
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy initSpy(&pass, &Pass::finishedInit);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  const QString kept = QStringLiteral("0123456789ABCDEF");
  pass.Init(QDir(storeDir.path()).path() + QLatin1Char('/'), {user(kept)});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QTest::qWait(300);
  QCoreApplication::processEvents();
  QCOMPARE(initSpy.count(), 0);

  // The signed list carries its generation header before the keys.
  const QByteArray list = contentsOf(QDir(storeDir.path()).filePath(".gpg-id"));
  QVERIFY2(list.endsWith(kept.toUtf8() + '\n') &&
               !list.contains("FEDCBA9876543210"),
           list.constData());
  const QList<QStringList> enc = encryptCalls(loggedCalls(gpgLog));
  QCOMPARE(enc.size(), 2);
  for (const QStringList &argv : enc)
    QCOMPARE(recipientsOf(argv), QStringList{kept});
  for (int i = 0; i < 2; ++i)
    QCOMPARE(contentsOf(QDir(storeDir.path())
                            .filePath(QStringLiteral("entry%1.gpg").arg(i))),
             QByteArrayLiteral("ciphertext\n"));

  QCOMPARE(rec.criticals.size(), 1);
  const QString &msg = rec.criticals.first();
  QVERIFY2(msg.contains(QStringLiteral("Git commit failed")) &&
               msg.contains(QStringLiteral("index.lock")) &&
               msg.contains(QStringLiteral("re-encrypted to them")),
           qPrintable(msg));

  QCOMPARE(commitCount(git, storeDir.path()), 1);
  QVERIFY(QFile::remove(QDir(storeDir.path()).filePath(".git/index.lock")));
  QString status;
  QCOMPARE(runRealGit(git, storeDir.path(),
                      {QStringLiteral("status"), QStringLiteral("--porcelain"),
                       QStringLiteral("--untracked-files=no")},
                      &status),
           0);
  for (const QString &file :
       {QStringLiteral(".gpg-id"), QStringLiteral("entry0.gpg"),
        QStringLiteral("entry1.gpg")})
    QVERIFY2(status.contains(file),
             qPrintable(file + " must be left modified: " + status));
#endif
}

/**
 * @brief While a re-encryption runs, Init writes nothing and says so: the
 *        new list would otherwise stand over entries still encrypted to the
 *        old recipients.
 */
void tst_imitatepass::initRefusesWhileAReencryptionRuns() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gpgIdFile = QDir(storeDir.path()).filePath(".gpg-id");
  QFile before(gpgIdFile);
  QVERIFY(before.open(QIODevice::ReadOnly));
  const QByteArray original = before.readAll();
  before.close();

  ImitatePass pass;
  pass.init(
      settingsFor(storeDir.path(), QDir(storeDir.path()).filePath("no-gpg")));
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  pass.m_reencryptActive = true;
  pass.Init(storeDir.path(), {user(QStringLiteral("NEWKEY0NEWKEY000"))});
  pass.m_reencryptActive = false;

  QCOMPARE(criticalSpy.count(), 1);
  QVERIFY2(criticalSpy.at(0).at(1).toString().contains(
               QStringLiteral("re-encryption is still running")),
           qPrintable(criticalSpy.at(0).at(1).toString()));
  QFile after(gpgIdFile);
  QVERIFY(after.open(QIODevice::ReadOnly));
  QCOMPARE(after.readAll(), original);
}

/**
 * @brief A relative folder is one in the store, as it is for pass: its list
 *        is written there, not in the working directory.
 */
void tst_imitatepass::initTakesARelativePathInTheStore() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as fake gpg");
#else
  QTemporaryDir storeDir;
  QTemporaryDir workDir;
  QVERIFY(storeDir.isValid() && workDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir store(storeDir.path());
  QVERIFY(store.mkpath(QStringLiteral("team")));
  QVERIFY(QDir(workDir.path()).mkpath(QStringLiteral("team")));
  const QString fakeGpg =
      writeSigningGpg(storeDir.path(), store.filePath("gpg-argv.log"));
  QVERIFY(!fakeGpg.isEmpty());

  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  const QString previous = QDir::currentPath();
  QVERIFY(QDir::setCurrent(workDir.path()));
  pass.Init(QStringLiteral("team/"),
            {user(QStringLiteral("0123456789ABCDEF"))});
  QVERIFY(QDir::setCurrent(previous));
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));

  QCOMPARE(criticalSpy.count(), 0);
  QFile list(store.filePath(QStringLiteral("team/.gpg-id")));
  QVERIFY2(list.open(QIODevice::ReadOnly), "the list lands in the store");
  QVERIFY(list.readAll().contains("0123456789ABCDEF"));
  QVERIFY2(!QFileInfo::exists(
               QDir(workDir.path()).filePath(QStringLiteral("team/.gpg-id"))),
           "nothing is written in the working directory");
#endif
}

/**
 * @brief A folder outside the store gets no list, absolute or reached
 *        through `..`, as pass refuses such a path; signing off, nothing
 *        else would stop the write.
 */
void tst_imitatepass::initRefusesAFolderOutsideTheStore() {
  QTemporaryDir parent;
  QVERIFY(parent.isValid());
  const QDir root(parent.path());
  QVERIFY(root.mkpath(QStringLiteral("store")));
  QVERIFY(root.mkpath(QStringLiteral("elsewhere")));
  const QString store = root.filePath(QStringLiteral("store"));
  QVERIFY(populateStore(store, 0));

  ImitatePass pass;
  pass.init(settingsFor(store, QDir(store).filePath("no-gpg")));
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  const QString alice = QStringLiteral("0123456789ABCDEF");
  pass.Init(root.filePath(QStringLiteral("elsewhere/")), {user(alice)});
  pass.Init(QStringLiteral("../elsewhere/"), {user(alice)});

  QCOMPARE(criticalSpy.count(), 2);
  QCOMPARE(errorSpy.count(), 2);
  QVERIFY2(criticalSpy.at(1).at(1).toString().contains(
               QStringLiteral("not inside the password store")),
           qPrintable(criticalSpy.at(1).at(1).toString()));
  QVERIFY2(
      !QFileInfo::exists(root.filePath(QStringLiteral("elsewhere/.gpg-id"))),
      "nothing is written outside the store");
}

/**
 * @brief /store/link/../team/ is checked as /store/team/, so that is where
 *        the list goes: written as given, the system took link first and
 *        put it beside the folder the link points to, outside the store.
 */
void tst_imitatepass::initWritesWhereItChecksPastALinkAndDotDot() {
#ifdef Q_OS_WIN
  QSKIP("uses a symbolic link and a shell script as fake gpg");
#else
  QTemporaryDir parent;
  QVERIFY(parent.isValid());
  const QDir root(parent.path());
  for (const char *dir : {"store/team", "elsewhere/target", "elsewhere/team"})
    QVERIFY(root.mkpath(QString::fromLatin1(dir)));
  const QString store = root.filePath(QStringLiteral("store"));
  QVERIFY(populateStore(store, 0));
  QVERIFY(QFile::link(root.filePath(QStringLiteral("elsewhere/target")),
                      QDir(store).filePath(QStringLiteral("link"))));
  const QString fakeGpg =
      writeSigningGpg(store, QDir(store).filePath("gpg-argv.log"));
  QVERIFY(!fakeGpg.isEmpty());

  ImitatePass pass;
  pass.init(settingsFor(store, fakeGpg));
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.Init(store + QStringLiteral("/link/../team/"),
            {user(QStringLiteral("0123456789ABCDEF"))});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));

  QVERIFY2(!QFileInfo::exists(
               root.filePath(QStringLiteral("elsewhere/team/.gpg-id"))),
           "nothing is written outside the store");
  QVERIFY2(
      QFileInfo::exists(QDir(store).filePath(QStringLiteral("team/.gpg-id"))),
      "the list goes to the folder that was checked");
#endif
}

/**
 * @brief A store root reached through a link, the folder spelled through the
 *        link's target: the entries are encrypted to the folder's new list,
 *        not the store root's, which the lookup found when it walked the
 *        folder in the target's spelling.
 */
void tst_imitatepass::initThroughALinkedStoreEncryptsToTheNewList() {
#ifdef Q_OS_WIN
  QSKIP("uses a symbolic link and a shell script as fake gpg");
#else
  QTemporaryDir storeDir;
  QTemporaryDir links;
  QVERIFY(storeDir.isValid() && links.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir store(storeDir.path());
  QVERIFY(store.mkpath(QStringLiteral("team")));
  {
    QFile e(store.filePath(QStringLiteral("team/e.gpg")));
    QVERIFY(e.open(QIODevice::WriteOnly));
    e.write("x");
  }
  const QString linkedStore = QDir(links.path()).filePath("store");
  QVERIFY(QFile::link(storeDir.path(), linkedStore));
  const QString gpgLog = store.filePath("gpg-argv.log");
  const QString fakeGpg = writeSigningGpg(storeDir.path(), gpgLog);
  QVERIFY(!fakeGpg.isEmpty());

  ImitatePass pass;
  pass.init(settingsFor(linkedStore, fakeGpg));
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  const QString fresh = QStringLiteral("FEDCBA9876543210");
  pass.Init(QFileInfo(storeDir.path()).canonicalFilePath() +
                QStringLiteral("/team/"),
            {user(fresh)});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));

  const QList<QStringList> enc = encryptCalls(loggedCalls(gpgLog));
  QCOMPARE(enc.size(), 1);
  QVERIFY2(
      enc.first().contains(fresh) &&
          !enc.first().contains(QStringLiteral("0123456789ABCDEF")),
      qPrintable("encrypted to the folder's list: " + enc.first().join(' ')));
#endif
}

/**
 * @brief The same store with a working Git: the `.gpg-id` is committed first,
 *        then each entry is re-encrypted to the new recipients and committed,
 *        with no critical() and a finishedInit, as before.
 */
void tst_imitatepass::initWithAWorkingGitCommitsTheListAndTheEntries() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
  if (git.isEmpty())
    QSKIP("git not installed");
  QTemporaryDir storeDir;
  QTemporaryDir toolsDir;
  QVERIFY(storeDir.isValid() && toolsDir.isValid());
  const QString gpgLog = QDir(toolsDir.path()).filePath("gpg-argv.log");
  AppSettings s = realGitStore(storeDir.path(), toolsDir.path(), gpgLog, git);
  QVERIFY2(!s.passStore.isEmpty(), "setting up the Git store failed");
  // No remote to pull from or push to.
  s.autoPull = false;
  s.autoPush = false;

  ImitatePass pass;
  pass.init(s);
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy initSpy(&pass, &Pass::finishedInit);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  const QString kept = QStringLiteral("0123456789ABCDEF");
  pass.Init(QDir(storeDir.path()).path() + QLatin1Char('/'), {user(kept)});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QVERIFY(initSpy.count() > 0 || initSpy.wait(5000));
  QCoreApplication::processEvents();
  QVERIFY2(rec.criticals.isEmpty(), qPrintable(rec.criticals.join(" | ")));

  const QList<QStringList> enc = encryptCalls(loggedCalls(gpgLog));
  QCOMPARE(enc.size(), 2);
  for (const QStringList &argv : enc)
    QCOMPARE(recipientsOf(argv), QStringList{kept});

  // initial, the .gpg-id with its signature, one per entry.
  QCOMPARE(commitCount(git, storeDir.path()), 4);
  QString log;
  QCOMPARE(
      runRealGit(git, storeDir.path(),
                 {QStringLiteral("log"), QStringLiteral("--reverse"),
                  QStringLiteral("--format=%s"), QStringLiteral("--name-only")},
                 &log),
      0);
  const qsizetype added = log.indexOf(QStringLiteral("Added "));
  const qsizetype reencrypted = log.indexOf(QStringLiteral("Re-encrypt for"));
  QVERIFY2(added > 0 && reencrypted > added,
           qPrintable("the list is committed before the entries: " + log));
  QVERIFY2(log.indexOf(QStringLiteral(".gpg-id.sig"), added) < reencrypted,
           qPrintable("the signature goes with the list: " + log));
  // Each entry by its name in the store, without .gpg (commitName()).
  for (const QString &entry :
       {QStringLiteral("entry0"), QStringLiteral("entry1")})
    QVERIFY2(log.contains("\nRe-encrypt for " + entry + " using QtPass.\n"),
             qPrintable(log));
  QString status;
  QCOMPARE(runRealGit(git, storeDir.path(),
                      {QStringLiteral("status"), QStringLiteral("--porcelain"),
                       QStringLiteral("--untracked-files=no")},
                      &status),
           0);
  QVERIFY2(status.trimmed().isEmpty(), qPrintable(status));
#endif
}

/**
 * @brief Hidden folders are walked (ANT-2026-4DLI3Z4U), so an untracked copy
 *        a .gitignore rule matches (.stversions/old.gpg) is re-encrypted too.
 *        git add refuses it without -f; the run must neither count that as
 *        a failure (which held the push) nor stage the copy the user chose to
 *        keep out of the repository. A tracked entry under an ignored folder
 *        (.aws/credentials.gpg) is still committed: plain git add stages it
 *        but exits 1, add -u does not.
 */
void tst_imitatepass::initReencryptsAnIgnoredHiddenCopyWithoutCommittingIt() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
  if (git.isEmpty())
    QSKIP("git not installed");
  QTemporaryDir storeDir;
  QTemporaryDir toolsDir;
  QVERIFY(storeDir.isValid() && toolsDir.isValid());
  const QString gpgLog = QDir(toolsDir.path()).filePath("gpg-argv.log");
  AppSettings s = realGitStore(storeDir.path(), toolsDir.path(), gpgLog, git);
  QVERIFY2(!s.passStore.isEmpty(), "setting up the Git store failed");
  s.autoPull = false;
  s.autoPush = false;
  const QDir store(storeDir.path());
  QVERIFY(store.mkpath(QStringLiteral(".stversions")));
  QVERIFY(store.mkpath(QStringLiteral(".aws")));
  QVERIFY(QFile::copy(store.filePath(QStringLiteral("entry0.gpg")),
                      store.filePath(QStringLiteral(".stversions/old.gpg"))));
  QVERIFY(QFile::copy(store.filePath(QStringLiteral("entry0.gpg")),
                      store.filePath(QStringLiteral(".aws/credentials.gpg"))));
  QCOMPARE(runRealGit(git, storeDir.path(),
                      {QStringLiteral("add"), QStringLiteral("--"),
                       QStringLiteral(".aws/credentials.gpg")}),
           0);
  QCOMPARE(runRealGit(git, storeDir.path(),
                      {QStringLiteral("commit"), QStringLiteral("-q"),
                       QStringLiteral("-m"), QStringLiteral("aws")}),
           0);
  {
    QFile ignore(store.filePath(QStringLiteral(".git/info/exclude")));
    QVERIFY(ignore.open(QIODevice::Append | QIODevice::Text));
    ignore.write(".stversions/\n.aws/\n");
  }

  ImitatePass pass;
  pass.init(s);
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy initSpy(&pass, &Pass::finishedInit);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  const QString kept = QStringLiteral("0123456789ABCDEF");
  pass.Init(store.path() + QLatin1Char('/'), {user(kept)});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QVERIFY(initSpy.count() > 0 || initSpy.wait(5000));
  QCoreApplication::processEvents();
  QVERIFY2(rec.criticals.isEmpty(), qPrintable(rec.criticals.join(" | ")));

  // The three tracked entries and the ignored copy are encrypted to the new
  // list.
  QCOMPARE(encryptCalls(loggedCalls(gpgLog)).size(), 4);
  // initial, aws, the .gpg-id with its signature, one per tracked entry
  // (.aws/credentials among them): the copy is not committed.
  QCOMPARE(commitCount(git, storeDir.path()), 6);
  QString status;
  QCOMPARE(runRealGit(git, storeDir.path(),
                      {QStringLiteral("status"), QStringLiteral("--porcelain"),
                       QStringLiteral("--untracked-files=no")},
                      &status),
           0);
  QVERIFY2(status.trimmed().isEmpty(), qPrintable(status));
  QString tracked;
  QCOMPARE(runRealGit(git, storeDir.path(),
                      {QStringLiteral("ls-files"), QStringLiteral("--"),
                       QStringLiteral(".stversions")},
                      &tracked),
           0);
  QVERIFY2(tracked.trimmed().isEmpty(), qPrintable(tracked));
#endif
}

/**
 * @brief Switching signing off must not leave the previous list's signature
 *        next to the new list, where pass would reject it.
 */
void tst_imitatepass::initRemovesTheOldSignatureWhenSigningIsOff() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QString sig = QDir(storeDir.path()).filePath(".gpg-id.sig");
  {
    QFile f(sig);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("old signature");
  }
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg)); // no signing key
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  UserInfo alice;
  alice.key_id = QStringLiteral("0123456789ABCDEF");
  alice.enabled = true;
  pass.Init(QDir(storeDir.path()).path() + QLatin1Char('/'), {alice});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QVERIFY2(!QFile::exists(sig), "the stale .gpg-id.sig must be gone");
#endif
}

/**
 * @brief The new ciphertext goes to a file in a directory QtPass created
 *        itself, outside the store. A symlink planted at 1.8.x's predictable
 *        <file>.reencrypt.tmp is never written through (it is removed as a
 *        leftover, its target untouched), and the scratch directory is gone
 *        afterwards.
 */
void tst_imitatepass::reencryptWritesThroughItsOwnTemporaryFileOnly() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg and a symlink");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString entry = QDir(storeDir.path()).filePath("entry0.gpg");
  const QString canary = QDir(storeDir.path()).filePath("canary");
  {
    QFile f(canary);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("untouched");
  }
  // The attacker's guess at the old name, pointing at something they want
  // overwritten.
  QVERIFY(QFile::link(canary, entry + ".reencrypt.tmp"));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());

  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(storeDir.path());
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCoreApplication::processEvents();
  QVERIFY2(rec.criticals.isEmpty(), qPrintable(rec.criticals.join("; ")));

  QFile check(canary);
  QVERIFY(check.open(QIODevice::ReadOnly));
  QCOMPARE(check.readAll(), QByteArrayLiteral("untouched"));
  const QList<QStringList> enc = encryptCalls(loggedCalls(logPath));
  QCOMPARE(enc.size(), 1);
  const QString output =
      enc.first().value(enc.first().indexOf(QStringLiteral("--output")) + 1);
  QVERIFY2(!output.startsWith(storeDir.path()),
           qPrintable("gpg must write outside the store: " + output));
  // A directory of QtPass's own, not a fixed name in the shared temp dir,
  // and gone with the run.
  QVERIFY2(QFileInfo(output).path() != QDir::tempPath(),
           qPrintable("gpg must write into a scratch directory: " + output));
  QVERIFY2(!QFileInfo::exists(QFileInfo(output).path()),
           "the scratch directory must not be left behind");
  QFile result(entry);
  QVERIFY(result.open(QIODevice::ReadOnly));
  QCOMPARE(result.readAll(), QByteArrayLiteral("ciphertext\n"));
  // The planted link sits under a name 1.8.x used for its temporary, so the
  // recovery pass removed it as a stale leftover: the link, not its target.
  const QStringList leftovers =
      QDir(storeDir.path())
          .entryList({QStringLiteral("*.tmp"), QStringLiteral("*.bak"),
                      QStringLiteral(".qtpass-*.tmp")},
                     QDir::Files | QDir::System | QDir::Hidden);
  QCOMPARE(leftovers, QStringList());
#endif
}

/**
 * @brief A crash between the two renames leaves X.gpg.reencrypt.bak and no
 *        X.gpg: the backup is the only copy, so the next run puts it back
 *        first and then re-encrypts it like any other entry.
 */
void tst_imitatepass::reencryptRestoresABackupWhoseOriginalIsMissing() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString entry = QDir(storeDir.path()).filePath("entry0.gpg");
  QVERIFY(QFile::rename(entry, entry + ".reencrypt.bak"));
  Recorder rec;
  int encrypts = 0;
  bool aborted = true;
  QVERIFY2(runReencrypt(storeDir.path(), rec, &encrypts, &aborted),
           "re-encryption must finish");
  QVERIFY2(!aborted, qPrintable(rec.criticals.join("; ")));
  QVERIFY2(QFile::exists(entry), "the entry must be back under its name");
  QVERIFY(!QFile::exists(entry + ".reencrypt.bak"));
  QCOMPARE(encrypts, 1);
  QVERIFY2(std::any_of(rec.statusMessages.cbegin(), rec.statusMessages.cend(),
                       [](const QString &m) { return m.contains("Restored"); }),
           "the user is told what happened");
#endif
}

/**
 * @brief The run re-encrypts in hidden folders too, as `pass init` does
 *        (ANT-2026-4DLI3Z4U), so it stages there: a backup an interrupted
 *        run left in one is put back and re-encrypted like any other.
 */
void tst_imitatepass::reencryptRestoresABackupInAHiddenFolder() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir store(storeDir.path());
  QVERIFY(store.mkpath(QStringLiteral(".stash")));
  const QString entry = store.filePath(QStringLiteral(".stash/entry0.gpg"));
  QVERIFY(QFile::rename(store.filePath(QStringLiteral("entry0.gpg")),
                        entry + ".reencrypt.bak"));
  Recorder rec;
  int encrypts = 0;
  bool aborted = true;
  QVERIFY2(runReencrypt(storeDir.path(), rec, &encrypts, &aborted),
           "re-encryption must finish");
  QVERIFY2(!aborted, qPrintable(rec.criticals.join("; ")));
  QVERIFY2(QFile::exists(entry), "the entry must be back under its name");
  QVERIFY(!QFile::exists(entry + ".reencrypt.bak"));
  QCOMPARE(encrypts, 1);
#endif
}

/**
 * @brief Scan finding ANT-2026-C9L3KHDU: a co-writer pushes a dangling link
 *        under the name a leftover backup goes back to. The link passes the
 *        exists() check, and Qt's rename followed it, creating its target
 *        outside the store with the backup's bytes. The target must never
 *        appear, and the backup must stay.
 */
void tst_imitatepass::restoreBackupDoesNotWriteThroughADanglingLink() {
#ifdef Q_OS_WIN
  QSKIP("uses a symlink and a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString entry = QDir(storeDir.path()).filePath("entry0.gpg");
  QVERIFY(QFile::rename(entry, entry + ".reencrypt.bak"));
  const QString planted = QDir(outsideDir.path()).filePath("planted");
  QVERIFY(QFile::link(planted, entry));
  QVERIFY(!QFileInfo::exists(planted));
  Recorder rec;
  int encrypts = 0;
  bool aborted = false;
  QVERIFY2(runReencrypt(storeDir.path(), rec, &encrypts, &aborted),
           "re-encryption must finish");
  QVERIFY2(!QFileInfo::exists(planted),
           "the backup must not be written through the link");
  QVERIFY2(QFileInfo(entry + ".reencrypt.bak").isFile(),
           "the backup must stay");
  QCOMPARE(encrypts, 0);
#endif
}

/**
 * @brief A backup next to a present original: two valid ciphertexts, and
 *        QtPass must not pick one. It reports and does nothing.
 */
void tst_imitatepass::reencryptStopsWhenBackupAndOriginalBothExist() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString entry = QDir(storeDir.path()).filePath("entry0.gpg");
  QVERIFY(QFile::copy(entry, entry + ".reencrypt.bak"));
  Recorder rec;
  int encrypts = 0;
  bool aborted = false;
  QVERIFY2(runReencrypt(storeDir.path(), rec, &encrypts, &aborted),
           "re-encryption must finish");
  QVERIFY(aborted);
  QVERIFY(rec.criticals.first().contains(".reencrypt.bak"));
  QCOMPARE(encrypts, 0);
  QVERIFY(QFile::exists(entry) && QFile::exists(entry + ".reencrypt.bak"));
#endif
}

/**
 * @brief A temporary a run was writing when the process died is never a
 *        source of truth; it is removed before the run, unless it is recent
 *        enough to be another writer's, still in flight.
 */
void tst_imitatepass::reencryptRemovesStaleTemporaries() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  // One of each name a crashed run can have left: a 2.0 development
  // build's, 1.8.x's, and today's staged write (hidden), all from hours
  // ago; and one staged write of this minute, another QtPass's in flight.
  const QDir store(storeDir.path());
  const QStringList stale{store.filePath("entry0.gpg.aB3xYz.tmp"),
                          store.filePath("entry0.gpg.reencrypt.tmp"),
                          store.filePath(".qtpass-aB3xYz.tmp")};
  const QDateTime hoursAgo = QDateTime::currentDateTime().addSecs(-3 * 3600);
  for (const QString &path : stale) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("half a ciphertext");
    // Flushed first: the buffered write would land after the timestamp.
    QVERIFY(f.flush());
    QVERIFY(f.setFileTime(hoursAgo, QFileDevice::FileModificationTime));
  }
  const QString inFlight = store.filePath(".qtpass-Zz9Qq1.tmp");
  {
    QFile f(inFlight);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("being written");
  }
  Recorder rec;
  int encrypts = 0;
  bool aborted = true;
  QVERIFY2(runReencrypt(storeDir.path(), rec, &encrypts, &aborted),
           "re-encryption must finish");
  QVERIFY2(!aborted, qPrintable(rec.criticals.join("; ")));
  for (const QString &path : stale) {
    QVERIFY2(!QFile::exists(path), qPrintable(path));
  }
  QVERIFY2(QFile::exists(inFlight),
           "a temporary of this hour may be another writer's, in flight");
  QVERIFY(QFile::remove(inFlight));
  QCOMPARE(encrypts, 1);
  QCOMPARE(store.entryList({QStringLiteral("*.tmp"), QStringLiteral("*.bak"),
                            QStringLiteral(".qtpass-*.tmp")},
                           QDir::Files | QDir::Hidden),
           QStringList());
#endif
}

/**
 * @brief A symlink under a backup's name is not a backup QtPass made:
 *        renaming it into place would make a symlink the entry and the run
 *        would re-encrypt whatever it points to. It is reported, not used.
 */
void tst_imitatepass::recoveryDoesNotPromoteASymlinkToAnEntry() {
#ifdef Q_OS_WIN
  QSKIP("uses a symlink and a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QString outside = QDir(outsideDir.path()).filePath("secret.gpg");
  {
    QFile f(outside);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("somebody else's ciphertext");
  }
  const QString entry = QDir(storeDir.path()).filePath("entry0.gpg");
  QVERIFY(QFile::link(outside, entry + ".reencrypt.bak"));
  Recorder rec;
  int encrypts = 0;
  bool aborted = false;
  QVERIFY2(runReencrypt(storeDir.path(), rec, &encrypts, &aborted),
           "re-encryption must finish");
  QVERIFY(aborted);
  QVERIFY(rec.criticals.first().contains("not a regular file"));
  QVERIFY2(!QFileInfo::exists(entry) && !QFileInfo(entry).isSymLink(),
           "no entry may appear under the backup's name");
  QCOMPARE(encrypts, 0);
  QFile check(outside);
  QVERIFY(check.open(QIODevice::ReadOnly));
  QCOMPARE(check.readAll(), QByteArrayLiteral("somebody else's ciphertext"));
#endif
}

/**
 * @brief A FIFO under a backup's name is no backup either: reported, not
 *        renamed into place, and the run stops for the user to look.
 */
void tst_imitatepass::recoveryDoesNotPromoteASpecialFileToAnEntry() {
#ifdef Q_OS_WIN
  QSKIP("uses mkfifo and a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QString entry = QDir(storeDir.path()).filePath("entry0.gpg");
  QCOMPARE(
      mkfifo(QFile::encodeName(entry + ".reencrypt.bak").constData(), 0600), 0);
  Recorder rec;
  int encrypts = 0;
  bool aborted = false;
  QVERIFY2(runReencrypt(storeDir.path(), rec, &encrypts, &aborted),
           "re-encryption must finish");
  QVERIFY(aborted);
  QVERIFY(rec.criticals.first().contains("not a regular file"));
  QVERIFY2(!QFileInfo::exists(entry), "no entry may appear under the name");
  QCOMPARE(encrypts, 0);
#endif
}

/**
 * @brief Many leftovers a run cannot put back are reported in one critical()
 *        with a capped list: one box each opened every box from inside the
 *        one before, and a few thousand planted names overflowed the stack.
 */
void tst_imitatepass::recoveryReportsManyLeftoversInOneBox() {
#ifdef Q_OS_WIN
  QSKIP("uses symlinks and a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir store(storeDir.path());
  // Forty dangling links under a backup's name, and a backup next to its
  // present original: forty-one things for the user to look at.
  for (int i = 0; i < 40; ++i) {
    QVERIFY(QFile::link(
        store.filePath(QStringLiteral("gone%1").arg(i)),
        store.filePath(QStringLiteral("link%1.gpg.reencrypt.bak").arg(i))));
  }
  const QString entry = store.filePath("entry0.gpg");
  QVERIFY(QFile::copy(entry, entry + ".reencrypt.bak"));
  Recorder rec;
  int encrypts = 0;
  bool aborted = false;
  QVERIFY2(runReencrypt(storeDir.path(), rec, &encrypts, &aborted),
           "re-encryption must finish");
  QVERIFY(aborted);
  QCOMPARE(encrypts, 0);
  QCOMPARE(rec.criticals.size(), 1);
  const QString &report = rec.criticals.first();
  QVERIFY2(report.contains("41 leftover(s)"), qPrintable(report));
  QVERIFY2(report.contains("and 26 more"), qPrintable(report));
  QCOMPARE(report.count("not a regular file") +
               report.count("Both are encrypted copies"),
           15);
#endif
}

/**
 * @brief With pass as the backend, an Update's `pass git pull` runs on
 *        RealPass's queue: the run waits for it before it lists the store,
 *        or the pull could put a link under a name the run already listed.
 *        And gpg gets the entry on stdin, not its name.
 */
void tst_imitatepass::reencryptWaitsForTheOtherBackend() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as a fake pass and gpg");
#else
  QTemporaryDir storeDir;
  QTemporaryDir scratch;
  QVERIFY(storeDir.isValid() && scratch.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  // The pull holds until the test releases it (or 30 s pass), so a slow
  // test thread cannot see it finish before the check below.
  const QString slowPass = QDir(scratch.path()).filePath("slow-pass");
  const QString release = QDir(scratch.path()).filePath("release");
  const auto releasePull = [&release] {
    QFile r(release);
    return r.open(QIODevice::WriteOnly);
  };
  {
    QFile f(slowPass);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write(QStringLiteral("#!/bin/sh\ni=0\nwhile [ ! -e '%1' ] && "
                           "[ $i -lt 300 ]; do sleep 0.1; i=$((i+1)); "
                           "done\nexit 0\n")
                .arg(release)
                .toUtf8());
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  const QString logPath = QDir(scratch.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(scratch.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());

  RealPass *real = PassBackendFactory::getRealPass();
  AppSettings rs = settingsFor(storeDir.path(), fakeGpg);
  rs.passExecutable = slowPass;
  real->init(rs);
  const auto idle = qScopeGuard([real, &releasePull] {
    releasePull();
    QTRY_VERIFY_WITH_TIMEOUT(real->isIdle(), 10000);
    real->init(AppSettings());
  });
  real->GitPull();
  QVERIFY(!PassBackendFactory::isIdle());

  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(storeDir.path());
  QTest::qWait(300);
  QVERIFY2(loggedCalls(logPath).isEmpty(),
           "nothing decrypted while the pull still runs");
  QVERIFY(releasePull());
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QVERIFY(real->isIdle());
  const QList<QStringList> calls = loggedCalls(logPath);
  QCOMPARE(encryptCalls(calls).size(), 1);
  for (const QStringList &call : calls) {
    if (call.contains(QStringLiteral("-d"))) {
      QVERIFY2(!call.join(' ').contains(QStringLiteral("entry0.gpg")),
               qPrintable("gpg is given the bytes, not the name: " +
                          call.join(' ')));
    }
  }
#endif
}

/**
 * @brief An entry the run listed as a regular file and that is a link by
 *        the time it is decrypted is refused: gpg given the name followed
 *        the link, and the file it points to was re-encrypted for this
 *        folder's recipients and committed under the entry's name.
 */
void tst_imitatepass::reencryptRefusesAnEntryThatBecameALink() {
#ifdef Q_OS_WIN
  QSKIP("uses a symlink and a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QString outside = QDir(outsideDir.path()).filePath("bank.gpg");
  {
    QFile f(outside);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("somebody else's ciphertext");
  }
  const QString entry = QDir(storeDir.path()).filePath("notes.gpg");
  QVERIFY(QFile::link(outside, entry));
  const QString logPath = QDir(outsideDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(outsideDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QString why;
  QVERIFY(!pass.reencryptSingleFile(entry, {kSigner}, &why));
  QVERIFY2(why.contains(QStringLiteral("no longer a regular file")),
           qPrintable(why));
  QVERIFY2(loggedCalls(logPath).isEmpty(), "gpg never saw the link");
  QVERIFY(QFileInfo(entry).isSymLink());
  QFile check(outside);
  QVERIFY(check.open(QIODevice::ReadOnly));
  QCOMPARE(check.readAll(), QByteArrayLiteral("somebody else's ciphertext"));
#endif
}

/**
 * @brief Re-encryption reads an entry with no link followed below the
 *        store, also when the store root is a link and the entry is
 *        spelled through it or through its target. A name under neither,
 *        or under a linked folder, is not read.
 */
void tst_imitatepass::decryptEntryReadsUnderTheStoreOnly() {
#ifdef Q_OS_WIN
  QSKIP("uses symlinks and a shell script as a fake gpg");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString real = tmp.filePath(QStringLiteral("real"));
  QVERIFY(QDir().mkpath(real + QStringLiteral("/team")));
  QVERIFY(QDir().mkpath(tmp.filePath(QStringLiteral("outside"))));
  const auto write = [](const QString &path, const QByteArray &bytes) {
    QFile f(path);
    return f.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           f.write(bytes) == bytes.size();
  };
  QVERIFY(write(real + QStringLiteral("/team/a.gpg"), "inside"));
  QVERIFY(write(tmp.filePath(QStringLiteral("outside/a.gpg")), "outside"));
  const QString linkedRoot = tmp.filePath(QStringLiteral("store"));
  QVERIFY(QFile::link(real, linkedRoot));
  QVERIFY(QFile::link(tmp.filePath(QStringLiteral("outside")),
                      real + QStringLiteral("/linked")));
  // "Decrypts" stdin by printing it.
  const QString gpg = tmp.filePath(QStringLiteral("gpg"));
  QVERIFY(write(gpg, "#!/bin/sh\ncat\n"));
  QVERIFY(QFile::setPermissions(gpg, QFile::ReadOwner | QFile::WriteOwner |
                                         QFile::ExeOwner));
  ImitatePass pass;
  pass.init(settingsFor(linkedRoot, gpg));
  const auto read = [&pass](const QString &name) {
    QByteArray plaintext;
    return pass.decryptEntry(name, &plaintext, nullptr) ? plaintext
                                                        : QByteArray();
  };
  QCOMPARE(read(linkedRoot + QStringLiteral("/team/a.gpg")),
           QByteArray("inside"));
  QCOMPARE(
      read(QFileInfo(real).canonicalFilePath() + QStringLiteral("/team/a.gpg")),
      QByteArray("inside"));
  QVERIFY(read(linkedRoot + QStringLiteral("/linked/a.gpg")).isEmpty());
  QVERIFY(read(tmp.filePath(QStringLiteral("outside/a.gpg"))).isEmpty());
#endif
}

/**
 * @brief A name that became a link after the listing is reported, even when
 *        the target is already encrypted for the folder's recipients: gpg
 *        reads a link given by name, so the recipient comparison alone would
 *        pass it over without a word.
 */
void tst_imitatepass::reencryptReportsALinkWhoseTargetHasTheRecipients() {
#ifdef Q_OS_WIN
  QSKIP("uses a symlink and a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 2));
  const QString outside = QDir(outsideDir.path()).filePath("bank.gpg");
  {
    QFile f(outside);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("somebody else's ciphertext");
  }
  // Every entry lists the folder's recipient. The first listing puts a link
  // under the other entry's name: a pull landing while the run works.
  const QString logPath = QDir(outsideDir.path()).filePath("gpg-argv.log");
  const QString marker = QDir(outsideDir.path()).filePath("linked");
  const QString script = QDir(outsideDir.path()).filePath("list-gpg.sh");
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    QTextStream out(&f);
    out << "#!/bin/sh\n"
        << "printf '%s\\n' \"$*\" >> '" << logPath << "'\n"
        << "for a in \"$@\"; do last=\"$a\"; done\n"
        << "if [ ! -e '" << marker << "' ]; then\n"
        << "  : > '" << marker << "'\n"
        << "  for e in '" << storeDir.path() << "'/entry*.gpg; do\n"
        << "    [ \"$e\" = \"$last\" ] || ln -sf '" << outside << "' \"$e\"\n"
        << "  done\n"
        << "fi\n"
        << "echo '[GNUPG:] ENC_TO 0123456789ABCDEF 1 0'\n"
        << "exit 0\n";
  }
  QVERIFY(QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                            QFile::ExeOwner));
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), script));
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(storeDir.path());
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCoreApplication::processEvents();
  QCOMPARE(rec.criticals.size(), 1);
  QVERIFY2(rec.criticals.first().contains("lies behind a link"),
           qPrintable(rec.criticals.first()));
  QCOMPARE(loggedCalls(logPath).size(), 1);
  QFile check(outside);
  QVERIFY(check.open(QIODevice::ReadOnly));
  QCOMPARE(check.readAll(), QByteArrayLiteral("somebody else's ciphertext"));
#endif
}

/**
 * @brief The same for a folder on the way: a pull that puts a link in place
 *        of the entries' folder while the run is in it gets the entries
 *        behind the link reported, not read.
 */
void tst_imitatepass::reencryptReportsAFolderThatBecameALink() {
#ifdef Q_OS_WIN
  QSKIP("uses a symlink and a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  const QDir store(storeDir.path());
  QVERIFY(populateStore(storeDir.path(), 0));
  QVERIFY(store.mkpath(QStringLiteral("team")));
  QVERIFY(populateStore(store.filePath(QStringLiteral("team")), 2));
  const QString elsewhere = QDir(outsideDir.path()).filePath("elsewhere");
  QVERIFY(QDir().mkpath(elsewhere));
  for (const QString &name :
       {QStringLiteral("entry0.gpg"), QStringLiteral("entry1.gpg")}) {
    QFile f(QDir(elsewhere).filePath(name));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("somebody else's ciphertext");
  }
  // The first listing moves the folder aside and puts a link in its place.
  const QString logPath = QDir(outsideDir.path()).filePath("gpg-argv.log");
  const QString marker = QDir(outsideDir.path()).filePath("linked");
  const QString team = store.filePath(QStringLiteral("team"));
  const QString script = QDir(outsideDir.path()).filePath("list-gpg.sh");
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    QTextStream out(&f);
    out << "#!/bin/sh\n"
        << "printf '%s\\n' \"$*\" >> '" << logPath << "'\n"
        << "if [ ! -e '" << marker << "' ]; then\n"
        << "  : > '" << marker << "'\n"
        << "  mv '" << team << "' '" << team << ".old' && ln -s '" << elsewhere
        << "' '" << team << "'\n"
        << "fi\n"
        << "echo '[GNUPG:] ENC_TO 0123456789ABCDEF 1 0'\n"
        << "exit 0\n";
  }
  QVERIFY(QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                            QFile::ExeOwner));
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), script));
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(storeDir.path());
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCoreApplication::processEvents();
  QCOMPARE(rec.criticals.size(), 1);
  QVERIFY2(rec.criticals.first().contains("lies behind a link"),
           qPrintable(rec.criticals.first()));
  QCOMPARE(loggedCalls(logPath).size(), 1);
  for (const QString &name :
       {QStringLiteral("entry0.gpg"), QStringLiteral("entry1.gpg")}) {
    QFile check(QDir(elsewhere).filePath(name));
    QVERIFY(check.open(QIODevice::ReadOnly));
    QCOMPARE(check.readAll(), QByteArrayLiteral("somebody else's ciphertext"));
  }
#endif
}

/**
 * @brief A symlinked .gpg is not a password entry: the run leaves it alone,
 *        re-encrypts the regular files, and says how many it skipped.
 */
void tst_imitatepass::reencryptSkipsSymlinkedEntries() {
#ifdef Q_OS_WIN
  QSKIP("uses a symlink and a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString outside = QDir(outsideDir.path()).filePath("secret.gpg");
  {
    QFile f(outside);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("somebody else's ciphertext");
  }
  QVERIFY(QFile::link(outside, QDir(storeDir.path()).filePath("escape.gpg")));
  // A symlinked directory must not be descended into either.
  QVERIFY(QFile::link(outsideDir.path(),
                      QDir(storeDir.path()).filePath("elsewhere")));
  Recorder rec;
  int encrypts = 0;
  bool aborted = true;
  QVERIFY2(runReencrypt(storeDir.path(), rec, &encrypts, &aborted),
           "re-encryption must finish");
  QVERIFY2(!aborted, qPrintable(rec.criticals.join("; ")));
  QCOMPARE(encrypts, 1);
  QFile check(outside);
  QVERIFY(check.open(QIODevice::ReadOnly));
  QCOMPARE(check.readAll(), QByteArrayLiteral("somebody else's ciphertext"));
  QVERIFY2(std::any_of(rec.statusMessages.cbegin(), rec.statusMessages.cend(),
                       [](const QString &m) { return m.contains("symlink"); }),
           "the user is told an entry was skipped");
#endif
}

/**
 * @brief Deleting a folder without git must not reach through a link: a link
 *        inside the folder goes as an entry, and a folder that is itself a
 *        link (the tree shows those) is unlinked, not emptied.
 *        QDir::removeRecursively() would have listed through the top-level
 *        link and deleted the target's files.
 */
void tst_imitatepass::removeFolderWithoutGitLeavesLinkTargetsAlone() {
#ifdef Q_OS_WIN
  QSKIP("creating a symlink needs a privilege a CI runner may lack");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  const QDir root(storeDir.path());
  const QDir outside(outsideDir.path());
  QVERIFY(root.mkpath(QStringLiteral("folder")));
  for (const QString &path : {root.filePath(QStringLiteral("folder/a.gpg")),
                              outside.filePath(QStringLiteral("secret.gpg"))}) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  QVERIFY(QFile::link(outsideDir.path(),
                      root.filePath(QStringLiteral("folder/elsewhere"))));
  QVERIFY(QFile::link(outsideDir.path(),
                      root.filePath(QStringLiteral("linked-folder"))));
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), QStringLiteral("/nonexistent/gpg")));
  pass.Remove(QStringLiteral("folder"), true);
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("folder"))));
  QVERIFY2(QFile::exists(outside.filePath(QStringLiteral("secret.gpg"))),
           "the link's target must keep its files");
  // The tree names a folder with a trailing separator; that must not turn
  // the link into its target.
  pass.Remove(QStringLiteral("linked-folder/"), true);
  QVERIFY2(
      !QFileInfo(root.filePath(QStringLiteral("linked-folder"))).isSymLink(),
      "the link itself is what gets removed");
  QVERIFY2(QFile::exists(outside.filePath(QStringLiteral("secret.gpg"))),
           "a folder that is a link must not have its target emptied");
#endif
}

/**
 * @brief A run started on a linked folder, or on a folder behind one, is
 *        refused before anything is walked: the files behind the link are
 *        not the store's, whatever .gpg-id a lexical walk up would find.
 *        The store root itself may be a link and is not refused.
 */
void tst_imitatepass::reencryptRefusesAFolderBehindALink() {
#ifdef Q_OS_WIN
  QSKIP("creating a symlink needs a privilege a CI runner may lack");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir outside(outsideDir.path());
  QVERIFY(outside.mkpath(QStringLiteral("sub")));
  {
    QFile f(outside.filePath(QStringLiteral("sub/secret.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("somebody else's ciphertext");
  }
  QVERIFY(
      QFile::link(outsideDir.path(),
                  QDir(storeDir.path()).filePath(QStringLiteral("shared"))));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  for (const QString &pick :
       {QDir(storeDir.path()).filePath(QStringLiteral("shared")),
        QDir(storeDir.path()).filePath(QStringLiteral("shared/sub/"))}) {
    pass.reencryptPath(pick);
    QCOMPARE(endSpy.count(), 1);
    QCOMPARE(criticalSpy.count(), 1);
    QVERIFY(criticalSpy.takeFirst().at(1).toString().contains("link"));
    endSpy.clear();
  }
  QVERIFY2(encryptCalls(loggedCalls(logPath)).isEmpty(),
           "nothing behind the link may be touched");
  QFile check(outside.filePath(QStringLiteral("sub/secret.gpg")));
  QVERIFY(check.open(QIODevice::ReadOnly));
  QCOMPARE(check.readAll(), QByteArrayLiteral("somebody else's ciphertext"));
#endif
}

/**
 * @brief Move and Copy clean ".." out of the destination before they check
 *        it: rename(2) follows a link first and applies ".." after it, so
 *        "handbook/../team-old" with handbook linked out of the store moved
 *        the folder next to the link's target (ANT-2026-MVI4DGGO).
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
  pass.init(settingsFor(storeDir.path(), unstartableGpg()));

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
 * @brief Show, edit (Insert), Move and Copy refuse an entry that is a link or
 *        lies behind a linked folder, before gpg or git is asked anything;
 *        Remove of the link itself unlinks it and leaves the target alone,
 *        Remove of something behind a link is refused. Init on a linked
 *        folder is refused as well.
 */
void tst_imitatepass::
    operationsRefuseLinkedEntriesAndFoldersButRemoveUnlinks() {
#ifdef Q_OS_WIN
  QSKIP("uses symlinks and a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  const QDir outside(outsideDir.path());
  QVERIFY(outside.mkpath(QStringLiteral("sub")));
  for (const QString &name :
       {QStringLiteral("secret.gpg"), QStringLiteral("sub/deep.gpg")}) {
    QFile f(outside.filePath(name));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("somebody else's ciphertext");
  }
  QVERIFY(QFile::link(outside.filePath(QStringLiteral("secret.gpg")),
                      root.filePath(QStringLiteral("Bank.gpg"))));
  QVERIFY(
      QFile::link(outsideDir.path(), root.filePath(QStringLiteral("shared"))));
  const QString logPath = root.filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  QSignalSpy showSpy(&pass, &Pass::finishedShow);

  pass.Show(QStringLiteral("Bank"));
  pass.Show(QStringLiteral("shared/sub/deep"));
  pass.Insert(QStringLiteral("Bank"), QStringLiteral("new secret"), true);
  pass.Insert(QStringLiteral("shared/fresh"), QStringLiteral("new"), false);
  pass.Move(root.filePath(QStringLiteral("Bank.gpg")),
            root.filePath(QStringLiteral("Moved.gpg")), false);
  pass.Move(root.filePath(QStringLiteral("entry0.gpg")),
            root.filePath(QStringLiteral("shared/entry0.gpg")), false);
  pass.Copy(root.filePath(QStringLiteral("Bank.gpg")),
            root.filePath(QStringLiteral("Copied.gpg")), false);
  pass.Copy(root.filePath(QStringLiteral("entry0.gpg")),
            root.filePath(QStringLiteral("shared/sub/entry0.gpg")), false);
  pass.Remove(QStringLiteral("shared/sub/deep"), false);
  pass.Remove(QStringLiteral("shared/sub"), true);
  UserInfo alice;
  alice.key_id = QStringLiteral("0123456789ABCDEF");
  alice.enabled = true;
  pass.Init(root.filePath(QStringLiteral("shared/")), {alice});
  // A real folder with a link planted under the .gpg-id name: not this
  // store's list, refused up front (and a write would replace it as an
  // entry, never through it).
  QVERIFY(root.mkpath(QStringLiteral("team")));
  {
    QFile f(outside.filePath(QStringLiteral("victim.txt")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("precious");
  }
  QVERIFY(QFile::link(outside.filePath(QStringLiteral("victim.txt")),
                      root.filePath(QStringLiteral("team/.gpg-id"))));
  pass.Init(root.filePath(QStringLiteral("team/")), {alice});
  // A drop on a folder copies to <folder>/<name>, and a dangling link there
  // passes exists().
  QVERIFY(root.mkpath(QStringLiteral("other")));
  QVERIFY(QFile::link(outside.filePath(QStringLiteral("not-yet.gpg")),
                      root.filePath(QStringLiteral("other/entry0.gpg"))));
  pass.Copy(root.filePath(QStringLiteral("entry0.gpg")),
            root.filePath(QStringLiteral("other/entry0.gpg")), false);
  QTest::qWait(300);
  QCOMPARE(criticalSpy.count(), 13);
  QVERIFY2(errorSpy.count() == 13,
           "every refusal ends the operation for the interface as well");
  {
    QFile check(outside.filePath(QStringLiteral("victim.txt")));
    QVERIFY(check.open(QIODevice::ReadOnly));
    QCOMPARE(check.readAll(), QByteArrayLiteral("precious"));
  }
  QVERIFY(!QFileInfo::exists(outside.filePath(QStringLiteral("not-yet.gpg"))));
  for (const QList<QVariant> &sig : criticalSpy) {
    QVERIFY2(sig.at(1).toString().contains(QStringLiteral("link")),
             qPrintable(sig.at(1).toString()));
  }
  QCOMPARE(showSpy.count(), 0);
  QVERIFY2(loggedCalls(logPath).isEmpty(), "gpg must not have been run");
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("Moved.gpg"))));
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("Copied.gpg"))));
  QVERIFY(!QFileInfo::exists(outside.filePath(QStringLiteral("entry0.gpg"))));
  QVERIFY(
      !QFileInfo::exists(outside.filePath(QStringLiteral("sub/entry0.gpg"))));
  QVERIFY(!QFileInfo::exists(outside.filePath(QStringLiteral("fresh.gpg"))));
  QVERIFY(!QFileInfo::exists(outside.filePath(QStringLiteral(".gpg-id"))));
  QVERIFY(QFile::exists(outside.filePath(QStringLiteral("sub/deep.gpg"))));

  // The link itself may be removed; what it pointed to stays.
  pass.Remove(QStringLiteral("Bank"), false);
  pass.Remove(QStringLiteral("shared"), true);
  QVERIFY(!QFileInfo(root.filePath(QStringLiteral("Bank.gpg"))).isSymLink());
  QVERIFY(!QFileInfo(root.filePath(QStringLiteral("shared"))).isSymLink());
  QCOMPARE(criticalSpy.count(), 13);
  QFile check(outside.filePath(QStringLiteral("secret.gpg")));
  QVERIFY(check.open(QIODevice::ReadOnly));
  QCOMPARE(check.readAll(), QByteArrayLiteral("somebody else's ciphertext"));
  QVERIFY(QFile::exists(outside.filePath(QStringLiteral("sub/deep.gpg"))));

  // A real entry still works: the guard is not a blanket refusal.
  pass.Show(QStringLiteral("entry0"));
  QVERIFY(showSpy.count() > 0 || showSpy.wait(5000));
#endif
}

/**
 * @brief With Git on, deleting a linked folder named the way the tree names
 *        it ("shared/") unlinks it and asks git only to forget it; a
 *        recursive "git rm" on "shared/" used to fail on the pathspec and
 *        leave the link.
 */
void tst_imitatepass::removeLinkedFolderWithGitUnlinksAndForgets() {
#ifdef Q_OS_WIN
  QSKIP("uses symlinks and a shell script as a fake git");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  {
    QFile f(QDir(outsideDir.path()).filePath(QStringLiteral("secret.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  QVERIFY(
      QFile::link(outsideDir.path(), root.filePath(QStringLiteral("shared"))));
  const QString gitLog = root.filePath("git-argv.log");
  const QString fakeGit =
      writeGitFailingOn(storeDir.path(), gitLog, QStringLiteral("never"));
  QVERIFY(!fakeGit.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), QStringLiteral("/nonexistent"));
  s.useGit = true;
  s.gitExecutable = fakeGit;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  pass.Remove(QStringLiteral("shared/"), true);
  // ls-files (tracked? the fake says yes), rm --cached, commit.
  QTRY_VERIFY_WITH_TIMEOUT(loggedCalls(gitLog).size() >= 3, 5000);
  QCOMPARE(criticalSpy.count(), 0);
  QVERIFY(!QFileInfo(root.filePath(QStringLiteral("shared"))).isSymLink());
  QVERIFY(QFile::exists(
      QDir(outsideDir.path()).filePath(QStringLiteral("secret.gpg"))));
  const QList<QStringList> calls = loggedCalls(gitLog);
  QVERIFY2(calls.at(0).contains(QStringLiteral("ls-files")),
           qPrintable(calls.at(0).join(' ')));
  QVERIFY2(calls.at(1).contains(QStringLiteral("rm")) &&
               calls.at(1).contains(QStringLiteral("--cached")) &&
               !calls.at(1).last().endsWith(QLatin1Char('/')),
           qPrintable(calls.at(1).join(' ')));
  QVERIFY2(calls.at(2).contains(QStringLiteral("commit")),
           qPrintable(calls.at(2).join(' ')));
  QTest::qWait(200);
  QCOMPARE(errorSpy.count(), 0);

  // A link git never knew (synced or planted, not committed): unlinked, and
  // git is not asked to commit a pathspec that matches nothing.
  QVERIFY(
      QFile::link(outsideDir.path(), root.filePath(QStringLiteral("stray"))));
  QFile::remove(gitLog);
  const QString refusingGit =
      writeGitFailingOn(storeDir.path(), gitLog, QStringLiteral("ls-files"));
  s.gitExecutable = refusingGit;
  pass.init(s);
  pass.Remove(QStringLiteral("stray"), true);
  QTRY_VERIFY_WITH_TIMEOUT(loggedCalls(gitLog).size() >= 1, 5000);
  QTest::qWait(300);
  QCOMPARE(loggedCalls(gitLog).size(), 1);
  QVERIFY(!QFileInfo(root.filePath(QStringLiteral("stray"))).isSymLink());
  QCOMPARE(criticalSpy.count(), 0);
  QCOMPARE(errorSpy.count(), 0);
#endif
}

/**
 * @brief A link under the .gpg-id name is not the folder's recipient list:
 *        the parent's list applies, and a linked list at the root reads as
 *        missing.
 */
void tst_imitatepass::linkedGpgIdIsNotARecipientList() {
#ifdef Q_OS_WIN
  QSKIP("uses symlinks");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("team")));
  {
    QFile f(QDir(outsideDir.path()).filePath(QStringLiteral(".gpg-id")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("EVIL\n");
  }
  QVERIFY(
      QFile::link(QDir(outsideDir.path()).filePath(QStringLiteral(".gpg-id")),
                  root.filePath(QStringLiteral("team/.gpg-id"))));
  const QString store = storeDir.path() + QLatin1Char('/');
  QCOMPARE(QDir::cleanPath(Pass::getGpgIdPath(
               root.filePath(QStringLiteral("team/x.gpg")), store)),
           QDir::cleanPath(root.filePath(QStringLiteral(".gpg-id"))));
  QVERIFY(!Pass::getRecipientList(root.filePath(QStringLiteral("team/x.gpg")),
                                  store)
               .contains(QStringLiteral("EVIL")));
  // The root list itself as a link: nothing to encrypt to.
  QVERIFY(QFile::remove(root.filePath(QStringLiteral(".gpg-id"))));
  QVERIFY(
      QFile::link(QDir(outsideDir.path()).filePath(QStringLiteral(".gpg-id")),
                  root.filePath(QStringLiteral(".gpg-id"))));
  QVERIFY(
      Pass::getRecipientList(root.filePath(QStringLiteral("team/x.gpg")), store)
          .isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), QStringLiteral("/nonexistent/gpg")));
  QStringList recipients{QStringLiteral("stale")};
  QVERIFY(pass.loadVerifiedRecipients(root.filePath(QStringLiteral(".gpg-id")),
                                      &recipients));
  QVERIFY(recipients.isEmpty());
#endif
}

/**
 * @brief Pass::linkedGpgId() with one cache for many folders gives the
 *        answers it gives without, and keeps one per folder climbed, so a
 *        tree check looks at each folder once: a folder already in the
 *        cache is not climbed again.
 */
void tst_imitatepass::linkedGpgIdAsksEachFolderOnceInATreeCheck() {
#ifdef Q_OS_WIN
  QSKIP("uses symlinks");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  const QString store = root.path() + QLatin1Char('/');
  constexpr int kDepth = 40;
  QStringList folders;
  QString relative;
  for (int i = 0; i < kDepth; ++i) {
    relative += (i == 0 ? QString() : QStringLiteral("/")) + QLatin1Char('d');
    folders << QDir::cleanPath(root.filePath(relative));
  }
  QVERIFY(root.mkpath(relative));
  // A linked list halfway down, and the folder's own list a quarter down:
  // folders from the link down name it, the ones above it name nothing.
  const QString outsideList =
      QDir(outsideDir.path()).filePath(QStringLiteral(".gpg-id"));
  {
    QFile f(outsideList);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("EVIL\n");
  }
  const QString linked = folders.at(kDepth / 2) + QStringLiteral("/.gpg-id");
  QVERIFY(QFile::link(outsideList, linked));
  {
    QFile f(folders.at(kDepth / 4) + QStringLiteral("/.gpg-id"));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("OWNER\n");
  }

  // Bottom first, as the folders of a tree check come, and top first.
  for (const bool bottomFirst : {true, false}) {
    Pass::LinkedWalks walks;
    QStringList order = folders;
    if (bottomFirst) {
      std::reverse(order.begin(), order.end());
    }
    for (const QString &folder : std::as_const(order)) {
      const std::optional<QString> uncached =
          Pass::linkedGpgId(folder + QLatin1Char('/'), store);
      QCOMPARE(Pass::linkedGpgId(folder + QLatin1Char('/'), store, &walks),
               uncached);
      const bool belowTheLink = folders.indexOf(folder) >= kDepth / 2;
      QCOMPARE(uncached.has_value(), belowTheLink);
      if (belowTheLink) {
        QCOMPARE(QDir::cleanPath(*uncached), linked);
      }
    }
    // One answer per folder, the store root's included: each was climbed
    // once, whichever order asked.
    QCOMPARE(walks.size(), kDepth + 1);
    QVERIFY(walks.contains(QDir::cleanPath(root.path())));
  }

  // A cached folder is not climbed again: its answer stands, even when the
  // tree changed since, and the folders below take it over.
  Pass::LinkedWalks walks;
  const QString planted = QStringLiteral("/planted/.gpg-id");
  walks.insert(folders.at(kDepth - 2), planted);
  QCOMPARE(Pass::linkedGpgId(folders.last() + QLatin1Char('/'), store, &walks),
           std::optional<QString>(planted));
  QCOMPARE(walks.value(folders.last()), std::optional<QString>(planted));
  QCOMPARE(walks.size(), 2);
#endif
}

/**
 * @brief Pass::skippedGpgId() names the folder list getGpgIdPath() passed
 *        over: one under the name that is not a regular file, or one gone
 *        although this device accepted a list there. A folder that never
 *        had a list, one whose own list is found, and the store root are
 *        not named.
 */
void tst_imitatepass::skippedGpgIdNamesOnlyAListThatWasPassedOver() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  const QString store = root.path() + QLatin1Char('/');
  QVERIFY(root.mkpath(QStringLiteral("secret/sub")));
  const QString entry = root.filePath(QStringLiteral("secret/sub/x.gpg"));
  const QString secretList = root.filePath(QStringLiteral("secret/.gpg-id"));

  // No list below the root's, none ever accepted there: nothing passed over.
  QCOMPARE(Pass::skippedGpgId(entry, store), std::optional<QString>());
  QCOMPARE(Pass::skippedGpgId(root.filePath(QStringLiteral("secret/")), store),
           std::optional<QString>());

  // The folder's own list is the one found: nothing passed over, also for
  // an entry in a folder below it.
  {
    QFile f(secretList);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(GpgIdGeneration::withHeader(1, QStringLiteral("secret"),
                                        QByteArrayLiteral("OWNER\n")));
  }
  QCOMPARE(QDir::cleanPath(Pass::getGpgIdPath(entry, store)),
           QDir::cleanPath(secretList));
  QCOMPARE(Pass::skippedGpgId(entry, store), std::optional<QString>());
  QCOMPARE(
      Pass::skippedGpgId(root.filePath(QStringLiteral("secret/y.gpg")), store),
      std::optional<QString>());

  // Accepted once, then removed: the root's list is what getGpgIdPath()
  // falls back to, and the folder's is named.
  QFile list(secretList);
  QVERIFY(list.open(QIODevice::ReadOnly));
  QCOMPARE(GpgIdGeneration::accept(secretList, list.readAll(), store),
           GpgIdGeneration::Verdict::Accepted);
  list.close();
  QVERIFY(QFile::remove(secretList));
  QCOMPARE(QDir::cleanPath(Pass::getGpgIdPath(entry, store)),
           QDir::cleanPath(root.filePath(QStringLiteral(".gpg-id"))));
  const std::optional<QString> removed = Pass::skippedGpgId(entry, store);
  QVERIFY(removed.has_value());
  QCOMPARE(QDir::cleanPath(*removed), QDir::cleanPath(secretList));

  // The same for a headerless list (pass, or QtPass before 2.0), which
  // has no generation to remember: accepted once, its removal is named too.
  QVERIFY(root.mkpath(QStringLiteral("legacy")));
  const QString legacyList = root.filePath(QStringLiteral("legacy/.gpg-id"));
  const QString legacyEntry = root.filePath(QStringLiteral("legacy/z.gpg"));
  {
    QFile f(legacyList);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("OWNER\n");
  }
  QCOMPARE(
      GpgIdGeneration::accept(legacyList, QByteArrayLiteral("OWNER\n"), store),
      GpgIdGeneration::Verdict::Accepted);
  QCOMPARE(Pass::skippedGpgId(legacyEntry, store), std::optional<QString>());
  QVERIFY(QFile::remove(legacyList));
  const std::optional<QString> headerless =
      Pass::skippedGpgId(legacyEntry, store);
  QVERIFY2(headerless.has_value(), "a removed headerless list is named");
  QCOMPARE(QDir::cleanPath(*headerless), QDir::cleanPath(legacyList));

  // The root's own list is never named: there is no parent to fall back to.
  QCOMPARE(Pass::skippedGpgId(root.filePath(QStringLiteral("y.gpg")), store),
           std::optional<QString>());
  QCOMPARE(Pass::skippedGpgId(store, store), std::optional<QString>());

#ifndef Q_OS_WIN
  // A link under the name of a list never accepted here, in a folder that
  // never had one: named all the same, dangling or not.
  QVERIFY(root.mkpath(QStringLiteral("team")));
  const QString teamList = root.filePath(QStringLiteral("team/.gpg-id"));
  QVERIFY(QFile::link(root.filePath(QStringLiteral(".gpg-id")), teamList));
  const QString teamEntry = root.filePath(QStringLiteral("team/x.gpg"));
  QCOMPARE(QDir::cleanPath(Pass::getGpgIdPath(teamEntry, store)),
           QDir::cleanPath(root.filePath(QStringLiteral(".gpg-id"))));
  const std::optional<QString> linked = Pass::skippedGpgId(teamEntry, store);
  QVERIFY(linked.has_value());
  QCOMPARE(QDir::cleanPath(*linked), QDir::cleanPath(teamList));
  QVERIFY(QFile::remove(teamList));
  QVERIFY(QFile::link(root.filePath(QStringLiteral("nowhere")), teamList));
  QVERIFY(Pass::skippedGpgId(teamEntry, store).has_value());
#endif
}

/**
 * @brief A folder removed together with its accepted list is still named by
 *        Pass::skippedGpgId(): the walk starts at the folder asked for, not
 *        at its nearest existing one, so an entry put back under the old
 *        name is not encrypted to the parent's list. The record is asked by
 *        the key the list had while it was there, also through a link to
 *        the store.
 */
/**
 * @brief In a check of every folder of a tree, each folder's record lookup
 * is done once, and the answers are the ones asked one by one: climbing
 * again from every folder of a co-writer's deep chain cost depth squared
 * record transactions on the GUI thread (scan finding ANT-2026-3IEW5YFJ).
 */
void tst_imitatepass::skippedGpgIdAsksEachFolderOnceInATreeCheck() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  const QString store = root.path() + QLatin1Char('/');
  constexpr int kDepth = 200;
  QStringList folders;
  QString relative;
  for (int i = 0; i < kDepth; ++i) {
    relative += (i == 0 ? QString() : QStringLiteral("/")) + QLatin1Char('d');
    folders << root.filePath(relative);
  }
  QVERIFY(root.mkpath(relative));
  // A list accepted halfway down, then gone: every folder below it names
  // it, the folders above name nothing.
  const QString middle = folders.at(kDepth / 2);
  const QString middleList = middle + QStringLiteral("/.gpg-id");
  {
    QFile f(middleList);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(GpgIdGeneration::withHeader(1, root.relativeFilePath(middle),
                                        QByteArrayLiteral("OWNER\n")));
  }
  {
    QFile f(middleList);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QCOMPARE(GpgIdGeneration::accept(middleList, f.readAll(), store),
             GpgIdGeneration::Verdict::Accepted);
  }
  QVERIFY(QFile::remove(middleList));

  // One climb from the bottom asks every level once: the yardstick, as a
  // record transaction costs very different times on each platform.
  QElapsedTimer timer;
  timer.start();
  const std::optional<QString> fromTheBottom =
      Pass::skippedGpgId(folders.last() + QLatin1Char('/'), store);
  const qint64 oneClimb = timer.elapsed();

  // Every folder with one cache costs about that climb; without it, half
  // the depth times as much.
  Pass::SkippedWalks walks;
  QList<std::optional<QString>> answers;
  timer.restart();
  for (const QString &folder : std::as_const(folders)) {
    answers << Pass::skippedGpgId(folder + QLatin1Char('/'), store, nullptr,
                                  &walks);
  }
  const qint64 allFolders = timer.elapsed();
  QVERIFY2(allFolders < 5 * oneClimb + 500,
           qPrintable(QStringLiteral("%1 ms for every folder, %2 ms for one "
                                     "climb")
                          .arg(allFolders)
                          .arg(oneClimb)));
  QCOMPARE(answers.last(), fromTheBottom);
  for (const int i : {0, kDepth / 2 - 1, kDepth / 2 + 1}) {
    QCOMPARE(answers.at(i),
             Pass::skippedGpgId(folders.at(i) + QLatin1Char('/'), store));
  }
  QVERIFY(!answers.first().has_value());
  QVERIFY(answers.last().has_value());
  QCOMPARE(QDir::cleanPath(*answers.last()), QDir::cleanPath(middleList));
}

void tst_imitatepass::skippedGpgIdAsksAFolderRemovedWithItsList() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  const QString store = root.path() + QLatin1Char('/');
  QVERIFY(root.mkpath(QStringLiteral("team/sub")));
  const QString subList = root.filePath(QStringLiteral("team/sub/.gpg-id"));
  const QString subEntry = root.filePath(QStringLiteral("team/sub/x.gpg"));
  {
    QFile f(subList);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(GpgIdGeneration::withHeader(1, QStringLiteral("team/sub"),
                                        QByteArrayLiteral("OWNER\n")));
  }
  {
    QFile f(subList);
    QVERIFY(f.open(QIODevice::ReadOnly));
    QCOMPARE(GpgIdGeneration::accept(subList, f.readAll(), store),
             GpgIdGeneration::Verdict::Accepted);
  }

  // The folder goes, its list with it: an entry restored under the old
  // name, or a folder by that name, still names the list.
  QVERIFY(QDir(root.filePath(QStringLiteral("team/sub"))).removeRecursively());
  std::optional<QString> skipped = Pass::skippedGpgId(subEntry, store);
  QVERIFY2(skipped.has_value(), "a folder removed with its list is asked too");
  QCOMPARE(QDir::cleanPath(*skipped), QDir::cleanPath(subList));
  skipped =
      Pass::skippedGpgId(root.filePath(QStringLiteral("team/sub/")), store);
  QVERIFY(skipped.has_value());
  QCOMPARE(QDir::cleanPath(*skipped), QDir::cleanPath(subList));

  // Two levels gone, and an entry in a new folder below the removed one.
  QVERIFY(QDir(root.filePath(QStringLiteral("team"))).removeRecursively());
  skipped = Pass::skippedGpgId(
      root.filePath(QStringLiteral("team/sub/new/y.gpg")), store);
  QVERIFY(skipped.has_value());
  QCOMPARE(QDir::cleanPath(*skipped), QDir::cleanPath(subList));

  // A folder that never had a list, existing or not, names nothing.
  QCOMPARE(
      Pass::skippedGpgId(root.filePath(QStringLiteral("fresh/z.gpg")), store),
      std::optional<QString>());
  QCOMPARE(Pass::skippedGpgId(root.filePath(QStringLiteral("team/other.gpg")),
                              store),
           std::optional<QString>());

#ifndef Q_OS_WIN
  // The same store reached through a link: the removed folder's list is
  // still the one the record knows.
  QTemporaryDir linkDir;
  QVERIFY(linkDir.isValid());
  const QString viaLink =
      QDir(linkDir.path()).filePath(QStringLiteral("store"));
  QVERIFY(QFile::link(root.path(), viaLink));
  const std::optional<QString> linked = Pass::skippedGpgId(
      viaLink + QStringLiteral("/team/sub/x.gpg"), viaLink + QLatin1Char('/'));
  QVERIFY2(linked.has_value(), "the record is asked by the list's own key");
#endif
}

/**
 * @brief An unreadable generation record is not "never seen": the first
 *        folder without its own list is named, with the record's reason,
 *        instead of falling back to the parent's list unchecked.
 */
void tst_imitatepass::skippedGpgIdFailsClosedWhenTheRecordIsUnreadable() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  const QString store = root.path() + QLatin1Char('/');
  QVERIFY(root.mkpath(QStringLiteral("secret")));
  const QString entry = root.filePath(QStringLiteral("secret/x.gpg"));

  const QString recordPath = GpgIdGeneration::recordFile();
  QVERIFY(QDir().mkpath(QFileInfo(recordPath).absolutePath()));
  QFile original(recordPath);
  const bool hadRecord = original.exists();
  QByteArray saved;
  if (hadRecord) {
    QVERIFY(original.open(QIODevice::ReadOnly));
    saved = original.readAll();
    original.close();
  }
  {
    QFile garbage(recordPath);
    QVERIFY(garbage.open(QIODevice::WriteOnly | QIODevice::Truncate));
    garbage.write("not a record");
  }

  QString why;
  const std::optional<QString> skipped = Pass::skippedGpgId(entry, store, &why);

  // Put the record back before checking, so a failure leaves no garbage.
  if (hadRecord) {
    QFile restore(recordPath);
    QVERIFY(restore.open(QIODevice::WriteOnly | QIODevice::Truncate));
    restore.write(saved);
  } else {
    QVERIFY(QFile::remove(recordPath));
  }

  QVERIFY(skipped.has_value());
  QCOMPARE(QDir::cleanPath(*skipped),
           QDir::cleanPath(root.filePath(QStringLiteral("secret/.gpg-id"))));
  QVERIFY2(!why.isEmpty(), "the record's reason is handed back");

  // Readable again: the folder that never had a list is not named.
  why.clear();
  QCOMPARE(Pass::skippedGpgId(entry, store, &why), std::optional<QString>());
  QVERIFY(why.isEmpty());
}

/**
 * @brief A folder's own list that this device never used is missed all the
 *        same once it is removed. One that was there when the store was
 *        first opened: the entries of its folder count as saved here from
 *        then on, so without the list on the record a save over one of
 *        them, or of a new one, went to the parent's readers with no
 *        question. One above a folder this device saved in, which came in
 *        later: a new entry beside that folder went to the root's readers.
 *        A folder that never had a list still takes its parent's.
 */
void tst_imitatepass::aListNeverUsedHereIsMissedOnceRemoved() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  const auto write = [&root](const QString &name, const QByteArray &bytes) {
    QFile f(root.filePath(name));
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
  };
  // A list as another device left it: the fake gpg verifies any signature.
  const auto list = [&write](const QString &folder) {
    return write(folder + QStringLiteral(".gpg-id"),
                 kSigner.toLatin1() + '\n') &&
           write(folder + QStringLiteral(".gpg-id.sig"), "sig");
  };
  const auto unlist = [&root](const QString &folder) {
    return QFile::remove(root.filePath(folder + QStringLiteral(".gpg-id"))) &&
           QFile::remove(root.filePath(folder + QStringLiteral(".gpg-id.sig")));
  };
  // There when this device opens the store for the first time.
  QVERIFY(root.mkpath(QStringLiteral("secret")));
  QVERIFY(root.mkpath(QStringLiteral("plain")));
  QVERIFY(write(QStringLiteral(".gpg-id.sig"), "sig"));
  QVERIFY(list(QStringLiteral("secret/")));
  QVERIFY(write(QStringLiteral("secret/entry.gpg"), "not really encrypted"));
  const QString logPath = root.filePath("gpg-argv.log");
  const QString fakeGpg = writeSigningGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.passSigningKey = kSigner;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  const QString store = root.path() + QLatin1Char('/');

  const auto refused = [&](const QString &name, bool overwrite,
                           const QString &missing) {
    QFile::remove(logPath);
    criticalSpy.clear();
    insertSpy.clear();
    pass.Insert(store + name, QStringLiteral("secret\n"), overwrite);
    QTest::qWait(300);
    return insertSpy.isEmpty() && criticalSpy.count() == 1 &&
           criticalSpy.first().at(0).toString() ==
               QStringLiteral("Recipient list missing") &&
           criticalSpy.first().at(1).toString().contains(
               QDir::toNativeSeparators(root.filePath(missing))) &&
           encryptCalls(loggedCalls(logPath)).isEmpty();
  };
  const auto savedFor = [&](const QString &name) {
    QFile::remove(logPath);
    criticalSpy.clear();
    insertSpy.clear();
    pass.Insert(store + name, QStringLiteral("secret\n"), false);
    if (!(insertSpy.count() > 0 || insertSpy.wait(15000)) ||
        !criticalSpy.isEmpty()) {
      return QStringList{QStringLiteral("not saved")};
    }
    const QList<QStringList> calls = encryptCalls(loggedCalls(logPath));
    return calls.size() == 1 ? recipientsOf(calls.first())
                             : QStringList{QStringLiteral("not one call")};
  };

  // Removed before this device saved anything there.
  QVERIFY(unlist(QStringLiteral("secret/")));
  QVERIFY2(refused(QStringLiteral("secret/entry"), true,
                   QStringLiteral("secret/.gpg-id")),
           "a save over an entry the first open took");
  QVERIFY2(refused(QStringLiteral("secret/new"), false,
                   QStringLiteral("secret/.gpg-id")),
           "a new entry in that folder");
  // A folder that never had a list takes the root's.
  QCOMPARE(savedFor(QStringLiteral("plain/x")),
           QStringList{QStringLiteral("0123456789ABCDEF")});

  // A pull brings two folders, each with a list of its own. A save in the
  // lower one takes its readers from that one's list, and notes both.
  QVERIFY(root.mkpath(QStringLiteral("admins/ci")));
  QVERIFY(list(QStringLiteral("admins/")));
  QVERIFY(list(QStringLiteral("admins/ci/")));
  QCOMPARE(savedFor(QStringLiteral("admins/ci/deploy")), QStringList{kSigner});
  QVERIFY(EntryRecord::known(root.filePath("admins/ci/deploy.gpg")));

  // The lists above an entry cannot be noted (the record is held while the
  // save ends): the entry is saved, but does not count as saved here.
  QVERIFY(root.mkpath(QStringLiteral("late")));
  QVERIFY(list(QStringLiteral("late/")));
  insertSpy.clear();
  criticalSpy.clear();
  pass.Insert(store + QStringLiteral("late/held"), QStringLiteral("secret\n"),
              false);
  {
    QLockFile held(GpgIdGeneration::recordFile() + QStringLiteral(".lock"));
    QVERIFY(held.tryLock(0));
    QVERIFY(insertSpy.count() > 0 || insertSpy.wait(15000));
  }
  QVERIFY(QFile::exists(root.filePath("late/held.gpg")));
  QVERIFY(!EntryRecord::known(root.filePath("late/held.gpg")));
  QCOMPARE(GpgIdGeneration::seen(root.filePath(QStringLiteral("late/.gpg-id"))),
           std::optional<bool>(true));

  QVERIFY(unlist(QStringLiteral("admins/")));
  QVERIFY2(refused(QStringLiteral("admins/attack"), false,
                   QStringLiteral("admins/.gpg-id")),
           "a new entry beside the folder saved in");

  // A move and a copy save there as well: into the lower of two folders.
  QVERIFY(write(QStringLiteral("one.gpg"), "not really encrypted"));
  QVERIFY(write(QStringLiteral("two.gpg"), "not really encrypted"));
  for (const char *top : {"moved", "copied"}) {
    const QString folder = QLatin1String(top);
    QVERIFY(root.mkpath(folder + QStringLiteral("/ci")));
    QVERIFY(list(folder + QLatin1Char('/')));
    QVERIFY(list(folder + QStringLiteral("/ci/")));
  }
  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.Move(root.filePath("one.gpg"), root.filePath("moved/ci/one.gpg"),
              false);
    QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  }
  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.Copy(root.filePath("two.gpg"), root.filePath("copied/ci/two.gpg"),
              false);
    QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  }
  for (const char *top : {"moved", "copied"}) {
    const QString folder = QLatin1String(top);
    QVERIFY(unlist(folder + QLatin1Char('/')));
    QVERIFY2(refused(folder + QStringLiteral("/attack"), false,
                     folder + QStringLiteral("/.gpg-id")),
             top);
  }

  // Users saved for the lower folder re-encrypts what is in it. That does
  // not make the entry one saved here; the list above is missed as well.
  QVERIFY(root.mkpath(QStringLiteral("users/ci")));
  QVERIFY(list(QStringLiteral("users/")));
  QVERIFY(list(QStringLiteral("users/ci/")));
  QVERIFY(write(QStringLiteral("users/ci/e.gpg"), "not really encrypted"));
  {
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.Init(store + QStringLiteral("users/ci/"), {user(kSigner)});
    QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  }
  QCOMPARE(GpgIdGeneration::seen(root.filePath("users/.gpg-id")),
           std::optional<bool>(true));
  QVERIFY(!EntryRecord::known(root.filePath("users/ci/e.gpg")));
  QVERIFY(unlist(QStringLiteral("users/")));
  QVERIFY2(refused(QStringLiteral("users/attack"), false,
                   QStringLiteral("users/.gpg-id")),
           "a new entry above a folder re-encrypted here");

  // A folder renamed here takes its list, and that of a folder in it, to a
  // new path: missed there too.
  QVERIFY(root.mkpath(QStringLiteral("team/deep")));
  QVERIFY(list(QStringLiteral("team/")));
  QVERIFY(list(QStringLiteral("team/deep/")));
  QVERIFY(write(QStringLiteral("team/e.gpg"), "not really encrypted"));
  QVERIFY(write(QStringLiteral("team/deep/e.gpg"), "not really encrypted"));
  pass.Move(root.filePath("team"), root.filePath("crew"), false);
  QVERIFY(QFile::exists(root.filePath("crew/deep/e.gpg")));
  QVERIFY(!EntryRecord::known(root.filePath("crew/deep/e.gpg")));
  QVERIFY(unlist(QStringLiteral("crew/deep/")));
  QVERIFY2(refused(QStringLiteral("crew/deep/new"), false,
                   QStringLiteral("crew/deep/.gpg-id")),
           "a list inside the renamed folder");
  QVERIFY(unlist(QStringLiteral("crew/")));
  QVERIFY2(refused(QStringLiteral("crew/new"), false,
                   QStringLiteral("crew/.gpg-id")),
           "the renamed folder's own list");

  // Without a signing key nothing is noted: the parent's list applies.
  QVERIFY(root.mkpath(QStringLiteral("unsigned")));
  QVERIFY(list(QStringLiteral("unsigned/")));
  s.passSigningKey.clear();
  pass.init(s);
  QCOMPARE(savedFor(QStringLiteral("unsigned/x")), QStringList{kSigner});
  QCOMPARE(
      GpgIdGeneration::seen(root.filePath(QStringLiteral("unsigned/.gpg-id"))),
      std::optional<bool>(false));
#endif
}

/** @brief Without Git, and with. */
void tst_imitatepass::whatIsMovedOrRunOverIsNotSavedHere_data() {
  QTest::addColumn<bool>("useGit");
  QTest::newRow("without Git") << false;
  QTest::newRow("with Git") << true;
}

/**
 * @brief An entry someone else put in the store does not count as saved
 *        here for being renamed, moved, copied or re-encrypted from this
 *        device, alone or in a folder with entries that do. Those keep
 *        counting where they go, but not in a folder that holds only
 *        entries never seen here: one of them would vouch for all. A path
 *        that was moved away from or deleted counts no more.
 */
void tst_imitatepass::whatIsMovedOrRunOverIsNotSavedHere() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QFETCH(const bool, useGit);
  const QString git = QStandardPaths::findExecutable(QStringLiteral("git"));
  if (useGit && git.isEmpty()) {
    QSKIP("git not found");
  }
  QTemporaryDir storeDir;
  QTemporaryDir tools;
  QVERIFY(storeDir.isValid() && tools.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  const QString store = root.path() + QLatin1Char('/');
  const auto at = [&root](const char *name) {
    return root.filePath(QLatin1String(name));
  };
  const auto known = [&at](const char *name) {
    return EntryRecord::known(at(name));
  };
  const auto write = [&](const char *name, const QByteArray &bytes) {
    QFile f(at(name));
    return root.mkpath(QFileInfo(f).absolutePath()) &&
           f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
  };
  QVERIFY(write(".gpg-id", kSigner.toLatin1() + '\n'));
  QVERIFY(write(".gpg-id.sig", "sig"));
  const QString fakeGpg =
      writeSigningGpg(tools.path(), tools.filePath("gpg-argv.log"));
  QVERIFY(!fakeGpg.isEmpty());
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.passSigningKey = kSigner;
  if (useGit) {
    QVERIFY(commitStoreToRealGit(git, storeDir.path()));
    s.useGit = true;
    // Git itself, but a commit says that it began and waits while told to.
    s.gitExecutable = writeScriptedGit(
        tools.path(), tools.filePath(QStringLiteral("git.log")),
        QStringLiteral("*)\n"
                       "  n=0\n"
                       "  case \" $* \" in *' commit '*)\n"
                       "    while [ -e '%1/hold' ] && [ $n -lt 300 ]; do\n"
                       "      : > '%1/began'; sleep 0.1; n=$((n + 1))\n"
                       "    done;;\n"
                       "  esac\n"
                       "  exec '%2' \"$@\";;")
            .arg(tools.path(), git));
    QVERIFY(!s.gitExecutable.isEmpty());
  }
  ImitatePass pass;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  const auto save = [&](const char *name) {
    insertSpy.clear();
    pass.Insert(store + QLatin1String(name), QStringLiteral("secret\n"), false);
    return insertSpy.count() > 0 || insertSpy.wait(15000);
  };
  // What a pull brings; git mv and git rm only take what is committed.
  const auto pulled = [&](const char *name) {
    const QString file = QLatin1String(name);
    return write(name, QByteArrayLiteral("not really encrypted ") + name) &&
           (!useGit ||
            (QProcess::execute(git, {"-C", root.path(), "add", "-f", file}) ==
                 0 &&
             QProcess::execute(git, {"-C", root.path(), "commit", "-q", "-m",
                                     "pulled", "--", file}) == 0));
  };
  const auto move = [&](const char *from, const char *to, bool force = false) {
    QSignalSpy done(&pass, &Pass::finishedMove);
    pass.Move(at(from), at(to), force);
    return !useGit || done.count() > 0 || done.wait(15000);
  };
  const auto copy = [&](const char *from, const char *to) {
    QSignalSpy done(&pass, &ImitatePass::endReencryptPath);
    pass.Copy(at(from), at(to), false);
    return done.count() > 0 || done.wait(15000);
  };
  const auto remove = [&](const char *name, bool folder) {
    QSignalSpy done(&pass, &Pass::finishedRemove);
    pass.Remove(QLatin1Char('/') + QLatin1String(name), folder);
    return !useGit || done.count() > 0 || done.wait(15000);
  };

  QVERIFY(root.mkpath(QStringLiteral("web")));
  QVERIFY(save("web/own") && save("web/more"));
  QVERIFY(known("web/own.gpg"));
  QVERIFY(pulled("web/admins/root-pw.gpg"));
  QVERIFY(!known("web/admins/root-pw.gpg"));

  // The folder renamed, and back: own entries count, the other does not.
  QVERIFY(move("web", "websites"));
  QTRY_VERIFY(known("websites/own.gpg"));
  QVERIFY(!known("websites/admins/root-pw.gpg"));
  QVERIFY(move("websites", "web"));
  QTRY_VERIFY(known("web/own.gpg"));
  QVERIFY(!known("web/admins/root-pw.gpg"));
  QVERIFY(pulled("websites/own.gpg"));
  QVERIFY2(!known("websites/own.gpg"), "put back under the old name");

  // Renamed or copied alone.
  QVERIFY(move("web/admins/root-pw.gpg", "web/admins/pw.gpg"));
  QTRY_VERIFY(QFile::exists(at("web/admins/pw.gpg")));
  QVERIFY(!known("web/admins/pw.gpg"));
  QVERIFY(copy("web/admins/pw.gpg", "web/admins/copy.gpg"));
  QVERIFY(QFile::exists(at("web/admins/copy.gpg")));
  QVERIFY(!known("web/admins/copy.gpg"));
  QVERIFY(copy("web/own.gpg", "web/own2.gpg"));
  QVERIFY(known("web/own.gpg") && known("web/own2.gpg"));

  // An own entry does not vouch for a folder of entries never seen here.
  QVERIFY(copy("web/own.gpg", "web/admins/own.gpg"));
  QVERIFY(QFile::exists(at("web/admins/own.gpg")));
  QVERIFY(!known("web/admins/own.gpg"));
  QVERIFY(move("web/more.gpg", "web/admins/more.gpg"));
  QTRY_VERIFY(QFile::exists(at("web/admins/more.gpg")));
  QVERIFY(!known("web/admins/more.gpg"));
  // One that is empty says nothing.
  QVERIFY(root.mkpath(QStringLiteral("fresh")));
  QVERIFY(move("web/own2.gpg", "fresh/own2.gpg"));
  QTRY_VERIFY(known("fresh/own2.gpg"));

  // Renamed where it is the only one known: the folder was known by it.
  QVERIFY(root.mkpath(QStringLiteral("mix")));
  QVERIFY(save("mix/mine") && pulled("mix/theirs.gpg"));
  QVERIFY(move("mix/mine.gpg", "mix/renamed.gpg"));
  QTRY_VERIFY(known("mix/renamed.gpg"));
  QVERIFY(!known("mix/theirs.gpg"));

  // Re-encrypted under the same list.
  {
    QSignalSpy done(&pass, &ImitatePass::endReencryptPath);
    pass.reencryptPath(root.path());
    QVERIFY(done.count() > 0 || done.wait(15000));
  }
  QVERIFY(known("web/own.gpg"));
  QVERIFY(!known("web/admins/pw.gpg"));

  // In place of an own entry, with the user's yes to replacing it.
  QVERIFY(move("web/admins/pw.gpg", "web/own.gpg", true));
  QTRY_VERIFY(!known("web/own.gpg"));
  QVERIFY(QFile::exists(at("web/own.gpg")));

  // Nothing moved: still known.
  criticalSpy.clear();
  QVERIFY(save("top"));
  pass.Move(at("top.gpg"), at("fresh/own2.gpg"), false);
  QCOMPARE(criticalSpy.count(), 1);
  QVERIFY(known("top.gpg") && known("fresh/own2.gpg"));

  // Deleted, alone or with its folder, and put back by someone else.
  QVERIFY(remove("top", false));
  QVERIFY(!QFile::exists(at("top.gpg")));
  QVERIFY(remove("fresh", true));
  QVERIFY(!QFile::exists(at("fresh/own2.gpg")));
  QVERIFY(pulled("top.gpg") && pulled("fresh/own2.gpg"));
  QVERIFY(!known("top.gpg"));
  QVERIFY(!known("fresh/own2.gpg"));

  // Through Git a save may still wait its turn when the next step is asked
  // for: it counts for that step all the same.
  if (useGit) {
    pass.Insert(store + QStringLiteral("fresh/late"), QStringLiteral("s\n"),
                false);
    QVERIFY(remove("fresh", true));
    QVERIFY(!QFile::exists(at("fresh/late.gpg")));
    QVERIFY2(!known("fresh/late.gpg"), "saved, then deleted with its folder");
    pass.Insert(store + QStringLiteral("top"), QStringLiteral("s\n"), true);
    QVERIFY(move("top.gpg", "renamed.gpg"));
    QTRY_VERIFY(known("renamed.gpg"));
    QVERIFY(!known("top.gpg"));

    // A new entry and then its folder moved: the folder is that one still.
    QVERIFY(root.mkpath(QStringLiteral("late")));
    QVERIFY(save("late/old"));
    criticalSpy.clear();
    pass.Insert(store + QStringLiteral("late/new"), QStringLiteral("s\n"),
                false);
    QVERIFY(move("late", "later"));
    QTRY_VERIFY(known("later/old.gpg") && known("later/new.gpg"));
    QVERIFY(criticalSpy.isEmpty());

    // Two moves into one empty folder: the first brings an entry never seen
    // here, so the second's does not vouch for the folder.
    QVERIFY(root.mkpath(QStringLiteral("both")));
    QVERIFY(save("own") && pulled("other.gpg"));
    {
      QSignalSpy done(&pass, &Pass::finishedMove);
      pass.Move(at("other.gpg"), at("both/other.gpg"), false);
      pass.Move(at("own.gpg"), at("both/own.gpg"), false);
      QTRY_COMPARE_WITH_TIMEOUT(done.count(), 2, 15000);
    }
    QVERIFY(QFile::exists(at("both/own.gpg")));
    QVERIFY(!known("both/other.gpg") && !known("both/own.gpg"));

    // No copy of such an entry over one that is being moved, nor to where
    // it goes, or into a folder that is: also not once git mv has run and
    // only the commit is left.
    QVERIFY(root.mkpath(QStringLiteral("dir")));
    QVERIFY(save("mine") && save("dir/in"));
    const auto refused = [&] {
      return criticalSpy.count() == 1 &&
             criticalSpy.first().at(1).toString().contains(
                 QStringLiteral("still being moved"));
    };
    const auto refusedCopy = [&](const char *to) {
      criticalSpy.clear();
      pass.Copy(at("both/other.gpg"), at(to), true);
      return refused();
    };
    // Nor is the folder it goes to deleted: what is on its way there would
    // stay on the record.
    QVERIFY(root.mkpath(QStringLiteral("goal")));
    QVERIFY(save("goal/there") && save("goes"));
    const auto refusedRemoval = [&](const char *folder) {
      criticalSpy.clear();
      pass.Remove(QLatin1String(folder), true);
      return refused();
    };
    {
      QFile hold(tools.filePath(QStringLiteral("hold")));
      QVERIFY(hold.open(QIODevice::WriteOnly));
      hold.close();
      QSignalSpy done(&pass, &Pass::finishedMove);
      pass.Move(at("mine.gpg"), at("mine2.gpg"), false);
      pass.Move(at("dir"), at("dir2"), false);
      QVERIFY(refusedCopy("mine.gpg") && refusedCopy("mine2.gpg"));
      QVERIFY(refusedCopy("dir/new.gpg"));
      pass.Move(at("goes.gpg"), at("goal/goes.gpg"), false);
      QVERIFY(refusedRemoval("goal") && refusedRemoval("dir"));
      // The commit starts once what git mv said has been taken in.
      QTRY_VERIFY_WITH_TIMEOUT(
          QFile::exists(tools.filePath(QStringLiteral("began"))), 15000);
      QVERIFY(QFile::exists(at("mine2.gpg")));
      QCOMPARE(done.count(), 0);
      QVERIFY(refusedCopy("mine.gpg") && refusedCopy("mine2.gpg"));
      QVERIFY(hold.remove());
      QTRY_COMPARE_WITH_TIMEOUT(done.count(), 3, 15000);
    }
    QVERIFY(known("mine2.gpg") && known("dir2/in.gpg"));
    QVERIFY(known("goal/there.gpg") && known("goal/goes.gpg"));
    QVERIFY(remove("goal", true));
    QVERIFY(!known("goal/there.gpg") && !known("goal/goes.gpg"));
    // Once it has settled the name is free.
    criticalSpy.clear();
    pass.Copy(at("both/other.gpg"), at("mine.gpg"), false);
    QVERIFY(criticalSpy.isEmpty() && QFile::exists(at("mine.gpg")));
    QVERIFY(!known("mine.gpg"));
  }
#endif
}

/**
 * @brief A folder whose signed list is gone is not moved or renamed, nor is
 *        a folder it is in or an entry in it, and that entry is not copied:
 *        under another name nothing would tell that a list is missing, and
 *        the next save there went to the parent's readers. Without a signing
 *        key the parent's list applies and the move goes ahead.
 */
void tst_imitatepass::aFolderWithoutItsListIsNotMovedOrCopied() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QTemporaryDir tools;
  QVERIFY(storeDir.isValid() && tools.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  const auto write = [&root](const QString &name, const QByteArray &bytes) {
    QFile f(root.filePath(name));
    return f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size();
  };
  QVERIFY(root.mkpath(QStringLiteral("ops/.old/ci")));
  QVERIFY(root.mkpath(QStringLiteral("ops/aws")));
  for (const char *folder : {"", "ops/.old/ci/", "ops/aws/"}) {
    const QString list = QLatin1String(folder) + QStringLiteral(".gpg-id");
    QVERIFY(write(list, kSigner.toLatin1() + '\n'));
    QVERIFY(write(list + QStringLiteral(".sig"), "sig"));
  }
  QVERIFY(write(QStringLiteral("ops/aws/key.gpg"), "not really encrypted"));
  QVERIFY(write(QStringLiteral("ops/.old/ci/k.gpg"), "not really encrypted"));
  const QString fakeGpg =
      writeSigningGpg(tools.path(), tools.filePath("gpg-argv.log"));
  QVERIFY(!fakeGpg.isEmpty());
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.passSigningKey = kSigner;
  ImitatePass pass;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QString note;
  QVERIFY(
      GpgIdGeneration::noteSeen({root.filePath("ops/.old/ci/.gpg-id")}, &note));

  const auto refused = [&](const QString &from, const QString &to, bool copy,
                           const QString &missing) {
    criticalSpy.clear();
    if (copy) {
      pass.Copy(root.filePath(from), root.filePath(to), false);
    } else {
      pass.Move(root.filePath(from), root.filePath(to), false);
    }
    return criticalSpy.count() == 1 &&
           criticalSpy.first().at(0).toString() ==
               QStringLiteral("Recipient list missing") &&
           criticalSpy.first().at(1).toString().contains(
               QDir::toNativeSeparators(root.filePath(missing))) &&
           QFileInfo::exists(root.filePath(from)) &&
           !QFileInfo::exists(root.filePath(to));
  };
  const QString list = QStringLiteral("ops/aws/.gpg-id");
  const QString key = QStringLiteral("ops/aws/key.gpg");
  QVERIFY(QFile::remove(root.filePath(list)));
  QVERIFY(refused("ops/aws", "ops/amazon", false, list));
  QVERIFY(refused("ops", "operations", false, list));
  QVERIFY(refused(key, "key.gpg", false, list));
  QVERIFY(refused(key, "key.gpg", true, list));
  // Also when the folder holds no entry yet: the next one saved there would
  // go to the parent's readers.
  QVERIFY(QFile::rename(root.filePath(key), root.filePath("aside")));
  QVERIFY(refused("ops", "operations", false, list));
  QVERIFY(QFile::rename(root.filePath("aside"), root.filePath(key)));
  // Nor does anything go in there, where it could not be saved over nor
  // moved out again.
  QVERIFY(write(QStringLiteral("top.gpg"), "not really encrypted"));
  QVERIFY(refused("top.gpg", "ops/aws/top.gpg", false, list));
  QVERIFY(refused("top.gpg", "ops/aws/top.gpg", true, list));
  // Its own list back, one in a hidden folder gone.
  QVERIFY(write(list, kSigner.toLatin1() + '\n'));
  QVERIFY(QFile::remove(root.filePath("ops/.old/ci/.gpg-id")));
  QVERIFY(refused("ops", "operations", false, "ops/.old/ci/.gpg-id"));
  QVERIFY(QFile::remove(root.filePath("ops/.old/ci/k.gpg")));
  QVERIFY(refused("ops", "operations", false, "ops/.old/ci/.gpg-id"));
  // That one is no reason to keep the folder beside it where it is.
  criticalSpy.clear();
  pass.Move(root.filePath("ops/aws"), root.filePath("ops/amazon"), false);
  QVERIFY(criticalSpy.isEmpty());
  QVERIFY(QFile::exists(root.filePath("ops/amazon/key.gpg")));

  s.passSigningKey.clear();
  pass.init(s);
  pass.Move(root.filePath("ops"), root.filePath("operations"), false);
  QVERIFY(criticalSpy.isEmpty());
  QVERIFY(QFile::exists(root.filePath("operations/amazon/key.gpg")));
#endif
}

/**
 * @brief In a signed store, someone without the signing key removes a
 *        folder's own list, or links it to the root's, so its entries would
 *        fall back to the parent's (validly signed) recipients. Nothing is
 *        encrypted, on insert nor on re-encryption, until the folder's list
 *        is saved again.
 */
void tst_imitatepass::aRemovedOrLinkedFolderListIsRefusedWhenSigning() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("secret")));
  const QString logPath = root.filePath("gpg-argv.log");
  const QString fakeGpg = writeSigningGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.passSigningKey = kSigner;
  pass.init(s);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  const UserInfo owner = user(kSigner);
  const UserInfo team =
      user(QStringLiteral("89ABCDEF0123456789ABCDEF0123456789ABCDEF"), false);
  const QString store = root.path() + QLatin1Char('/');
  const QString secret = root.filePath(QStringLiteral("secret")) + '/';
  const QString secretList = secret + QStringLiteral(".gpg-id");

  // The whole team at the root, only the owner in secret/.
  pass.Init(store, {owner, team});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  endSpy.clear();
  pass.Init(secret, {owner});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  endSpy.clear();
  QCOMPARE(criticalSpy.count(), 0);

  // An entry in secret/ goes to the owner alone.
  QFile::remove(logPath);
  pass.Insert(secret + QStringLiteral("entry"), QStringLiteral("secret\n"),
              false);
  QVERIFY(insertSpy.count() > 0 || insertSpy.wait(15000));
  insertSpy.clear();
  QCOMPARE(recipientsOf(encryptCalls(loggedCalls(logPath)).first()),
           QStringList{kSigner});

  const auto expectRefused = [&](const char *what) {
    QFile::remove(logPath);
    criticalSpy.clear();
    pass.Insert(secret + QStringLiteral("other"), QStringLiteral("secret\n"),
                false);
    QTest::qWait(300);
    QVERIFY2(insertSpy.isEmpty(), what);
    QCOMPARE(criticalSpy.count(), 1);
    QCOMPARE(criticalSpy.first().at(0).toString(),
             QStringLiteral("Recipient list missing"));
    const QString why = criticalSpy.first().at(1).toString();
    QVERIFY2(why.contains(QDir::toNativeSeparators(secretList)) &&
                 why.contains(QStringLiteral("parent folder")) &&
                 why.contains(QStringLiteral("Users")),
             qPrintable(why));
    // Re-encryption takes the same way and stops before encrypting.
    criticalSpy.clear();
    pass.reencryptPath(secret);
    QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
    endSpy.clear();
    QCoreApplication::processEvents();
    QVERIFY2(!criticalSpy.isEmpty() &&
                 criticalSpy.first().at(0).toString() ==
                     QStringLiteral("Recipient list missing"),
             what);
    QVERIFY2(encryptCalls(loggedCalls(logPath)).isEmpty(), what);
  };

  // Removed, signature and all: the team's list is not the folder's.
  QVERIFY(QFile::remove(secretList));
  QVERIFY(QFile::remove(secretList + QStringLiteral(".sig")));
  expectRefused("a removed folder list must not fall back to the parent's");

  // Linked to the root's list (and its signature): no better.
  QVERIFY(QFile::link(root.filePath(QStringLiteral(".gpg-id")), secretList));
  QVERIFY(QFile::link(root.filePath(QStringLiteral(".gpg-id.sig")),
                      secretList + QStringLiteral(".sig")));
  expectRefused("a linked folder list must not stand in for its own");

  // The way through: remove the links, save the folder's recipients again.
  QVERIFY(QFile::remove(secretList));
  QVERIFY(QFile::remove(secretList + QStringLiteral(".sig")));
  criticalSpy.clear();
  pass.Init(secret, {owner});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCOMPARE(criticalSpy.count(), 0);
  QFile::remove(logPath);
  pass.Insert(secret + QStringLiteral("other"), QStringLiteral("secret\n"),
              false);
  QVERIFY(insertSpy.count() > 0 || insertSpy.wait(15000));
  QCOMPARE(criticalSpy.count(), 0);
  QCOMPARE(recipientsOf(encryptCalls(loggedCalls(logPath)).first()),
           QStringList{kSigner});
#endif
}

/**
 * @brief Without a signing key the lookup is pass's: a folder whose list
 *        was removed takes its parent's, even where a list was accepted
 *        before.
 */
void tst_imitatepass::aRemovedFolderListFallsBackToTheParentWithoutSigning() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("secret")));
  const QString store = root.path() + QLatin1Char('/');
  const QString secretList = root.filePath(QStringLiteral("secret/.gpg-id"));
  const QByteArray list = GpgIdGeneration::withHeader(
      1, QStringLiteral("secret"), QByteArrayLiteral("OWNER\n"));
  {
    QFile f(secretList);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(list);
  }
  QCOMPARE(GpgIdGeneration::accept(secretList, list, store),
           GpgIdGeneration::Verdict::Accepted);
  QVERIFY(QFile::remove(secretList));

  const QString logPath = root.filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  pass.Insert(root.filePath(QStringLiteral("secret/entry")),
              QStringLiteral("secret\n"), false);
  QVERIFY(insertSpy.count() > 0 || insertSpy.wait(15000));
  QCOMPARE(criticalSpy.count(), 0);
  QCOMPARE(recipientsOf(encryptCalls(loggedCalls(logPath)).first()),
           QStringList{QStringLiteral("0123456789ABCDEF")});
#endif
}

/**
 * @brief GitInit() and GitPull() are thin executor wrappers: `git init
 *        <store>` and `git pull` run and complete through the ordinary
 *        finishedGitInit / finishedGitPull path.
 */
void tst_imitatepass::gitInitAndPullRunThroughTheExecutor() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a recording fake git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGit = writeRecordingGit(storeDir.path(), gitLog);
  QVERIFY(!fakeGit.isEmpty());
  AppSettings s = settingsFor(storeDir.path(), unstartableGpg());
  s.useGit = true;
  s.gitExecutable = fakeGit;
  ImitatePass pass;
  pass.init(s);
  QSignalSpy initSpy(&pass, &Pass::finishedGitInit);
  QSignalSpy pullSpy(&pass, &Pass::finishedGitPull);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);

  pass.GitInit();
  QVERIFY2(initSpy.count() > 0 || initSpy.wait(5000),
           "git init must complete through finishedGitInit");
  pass.GitPull();
  QVERIFY2(pullSpy.count() > 0 || pullSpy.wait(5000),
           "git pull must complete through finishedGitPull");
  QCOMPARE(errorSpy.count(), 0);
  const QList<QStringList> calls = loggedCalls(gitLog);
  QCOMPARE(calls.size(), 2);
  QCOMPARE(calls.at(0).first(), QStringLiteral("init"));
  QCOMPARE(QDir::cleanPath(calls.at(0).last()),
           QDir::cleanPath(storeDir.path()));
  QCOMPARE(calls.at(1), QStringList{QStringLiteral("pull")});
#endif
}

/**
 * @brief The pull before an edit stops at its deadline: a remote that never
 *        answers froze the window, autoclear included (scan finding
 *        ANT-2026-OVSRX5SC). The status bar says it did not finish.
 */
void tst_imitatepass::gitPullBlockingStopsAtItsDeadline() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  // As git runs its remote helper: a child that would go on fetching.
  const QString childPid = QDir(storeDir.path()).filePath("child.pid");
  const QString silentGit = writeScriptedGit(
      storeDir.path(), gitLog,
      QStringLiteral("  *' pull') sleep 30 & echo $! > '%1'; wait;;")
          .arg(childPid));
  QVERIFY(!silentGit.isEmpty());
  AppSettings s = settingsFor(storeDir.path(), unstartableGpg());
  s.useGit = true;
  s.gitExecutable = silentGit;
  ImitatePass pass;
  pass.init(s);
  QSignalSpy statusSpy(&pass, &Pass::statusMsg);
  QElapsedTimer timer;
  timer.start();
  pass.GitPull_b(300);
  QVERIFY2(timer.elapsed() < 5000,
           qPrintable(QString::number(timer.elapsed())));
  QCOMPARE(statusSpy.count(), 1);
  const QString msg = statusSpy.first().at(0).toString();
  QVERIFY2(msg.contains(QStringLiteral("did not finish")), qPrintable(msg));
  // The pull's own child is stopped too.
  QFile pidFile(childPid);
  QVERIFY(pidFile.open(QIODevice::ReadOnly));
  const auto child = static_cast<pid_t>(pidFile.readAll().trimmed().toInt());
  QVERIFY(child > 0);
  QTRY_VERIFY_WITH_TIMEOUT(::kill(child, 0) != 0, 3000);
#endif
}

/**
 * @brief GitPull_b() blocks, runs git in the store (-C) and only speaks up
 *        when the pull fails, quoting git's stderr in the status bar.
 */
void tst_imitatepass::gitPullBlockingReportsAFailedPull() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString okGit = writeRecordingGit(storeDir.path(), gitLog);
  const QString failingGit = writeScriptedGit(
      storeDir.path(), gitLog,
      QStringLiteral("  *' pull') printf 'fatal: no remote\\n' >&2; exit 1;;"));
  QVERIFY(!okGit.isEmpty() && !failingGit.isEmpty());
  AppSettings s = settingsFor(storeDir.path(), unstartableGpg());
  s.useGit = true;
  s.gitExecutable = okGit;
  ImitatePass pass;
  pass.init(s);
  QSignalSpy statusSpy(&pass, &Pass::statusMsg);

  pass.GitPull_b(Pass::kBlockingPullMs);
  QVERIFY2(statusSpy.isEmpty(), "a pull that worked has nothing to say");
  QList<QStringList> calls = loggedCalls(gitLog);
  QCOMPARE(calls.size(), 1);
  QCOMPARE(calls.first().at(0), QStringLiteral("-C"));
  QCOMPARE(QDir::cleanPath(calls.first().at(1)),
           QDir::cleanPath(storeDir.path()));
  QCOMPARE(calls.first().last(), QStringLiteral("pull"));

  s.gitExecutable = failingGit;
  pass.init(s);
  pass.GitPull_b(Pass::kBlockingPullMs);
  QCOMPARE(statusSpy.count(), 1);
  const QString msg = statusSpy.first().at(0).toString();
  QVERIFY2(msg.contains(QStringLiteral("Git pull failed")) &&
               msg.contains(QStringLiteral("fatal: no remote")),
           qPrintable(msg));

  // With git enabled but no executable configured nothing runs at all.
  s.gitExecutable.clear();
  pass.init(s);
  statusSpy.clear();
  pass.GitPull_b(Pass::kBlockingPullMs);
  QCOMPARE(loggedCalls(gitLog).size(), 2);
  QCOMPARE(statusSpy.count(), 1);
  QVERIFY2(statusSpy.first().at(0).toString().contains("not configured"),
           qPrintable(statusSpy.first().at(0).toString()));
#endif
}

/**
 * @brief A store with no .gpg-id (signing off) has nobody to encrypt to:
 *        Insert() says so and never starts gpg.
 */
void tst_imitatepass::insertRefusesWhenTheStoreHasNoRecipientList() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a recording fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);

  pass.Insert(QStringLiteral("entry"), QStringLiteral("secret\n"), false);
  QTest::qWait(200);
  QCOMPARE(insertSpy.count(), 0);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Can not edit"));
  QVERIFY2(criticalSpy.first().at(1).toString().contains(
               QStringLiteral("Could not read encryption key")),
           qPrintable(criticalSpy.first().at(1).toString()));
  QVERIFY2(loggedCalls(logPath).isEmpty(), "gpg must not have been run");
  QVERIFY2(!QFile::exists(QDir(storeDir.path()).filePath("entry.gpg")),
           "no entry may appear when the add was refused");
#endif
}

/**
 * @brief gpg writes into a private temporary directory; when none can be
 *        made (TMPDIR unusable) the add is refused up front with the reason,
 *        rather than gpg being pointed into the store.
 */
void tst_imitatepass::insertReportsAnUnusableTemporaryLocation() {
#ifdef Q_OS_WIN
  QSKIP("redirects TMPDIR and uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);

  const QByteArray oldTmp = qgetenv("TMPDIR");
  const bool hadTmp = qEnvironmentVariableIsSet("TMPDIR");
  qputenv("TMPDIR", QByteArrayLiteral("/nonexistent/qtpass-test-tmp"));
  pass.Insert(QStringLiteral("entry"), QStringLiteral("secret\n"), false);
  if (hadTmp)
    qputenv("TMPDIR", oldTmp);
  else
    qunsetenv("TMPDIR");
  QTest::qWait(200);

  QCOMPARE(insertSpy.count(), 0);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Cannot write"));
  QVERIFY2(criticalSpy.first().at(1).toString().contains(
               QStringLiteral("temporary directory")),
           qPrintable(criticalSpy.first().at(1).toString()));
  QVERIFY2(loggedCalls(logPath).isEmpty(), "gpg must not have been run");
  QVERIFY2(!QFile::exists(QDir(storeDir.path()).filePath("entry.gpg")),
           "no entry may appear when the add was refused");
#endif
}

/**
 * @brief With git on, deleting an entry is `git rm -f -- <file>` followed by
 *        a commit naming the entry, and the interface hears finishedRemove.
 */
void tst_imitatepass::removeEntryWithGitAsksGitToRemoveAndCommit() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a recording fake git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGit = writeRecordingGit(storeDir.path(), gitLog);
  QVERIFY(!fakeGit.isEmpty());
  AppSettings s = settingsFor(storeDir.path(), unstartableGpg());
  s.useGit = true;
  s.gitExecutable = fakeGit;
  ImitatePass pass;
  pass.init(s);
  QSignalSpy removeSpy(&pass, &Pass::finishedRemove);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);

  pass.Remove(QStringLiteral("entry0"), false);
  QVERIFY2(removeSpy.count() > 0 || removeSpy.wait(5000),
           "finishedRemove must follow the commit");
  QCOMPARE(errorSpy.count(), 0);
  const QList<QStringList> calls = loggedCalls(gitLog);
  QCOMPARE(calls.size(), 2);
  const QString entry = QDir(storeDir.path()).filePath("entry0.gpg");
  QCOMPARE(calls.at(0).mid(0, 3),
           (QStringList{QStringLiteral("rm"), QStringLiteral("-f"),
                        QStringLiteral("--")}));
  QCOMPARE(QDir::cleanPath(calls.at(0).last()), QDir::cleanPath(entry));
  QVERIFY2(calls.at(1).first() == QStringLiteral("commit") &&
               calls.at(1).contains(QStringLiteral("Remove")) &&
               calls.at(1).contains(QStringLiteral("entry0")) &&
               QDir::cleanPath(calls.at(1).last()) == QDir::cleanPath(entry),
           qPrintable(calls.at(1).join(' ')));
#endif
}

/**
 * @brief With Git on, a folder Git holds nothing of (new and empty, or with
 *        only files never committed) is removed all the same. `git rm -rf`
 *        fails on such a folder ("pathspec did not match any files") and
 *        left it in the tree (issue 181). Git is asked what it tracks and
 *        nothing more: there is nothing to commit.
 */
void tst_imitatepass::removeFolderGitDoesNotKnowWithGitOn() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("fresh")));
  QVERIFY(root.mkpath(QStringLiteral("drafts/deeper")));
  {
    QFile f(root.filePath(QStringLiteral("drafts/deeper/never-added.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  const QString gitLog = root.filePath("git-argv.log");
  // ls-files exits 1: Git tracks nothing under the folder.
  const QString fakeGit =
      writeGitFailingOn(storeDir.path(), gitLog, QStringLiteral("ls-files"), 1);
  QVERIFY(!fakeGit.isEmpty());
  AppSettings s = settingsFor(storeDir.path(), unstartableGpg());
  s.useGit = true;
  s.gitExecutable = fakeGit;
  ImitatePass pass;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);

  pass.Remove(QStringLiteral("fresh/"), true);
  pass.Remove(QStringLiteral("drafts/"), true);
  QTest::qWait(200);
  QVERIFY2(!QFileInfo::exists(root.filePath(QStringLiteral("fresh"))),
           "the empty folder must be gone");
  QVERIFY2(!QFileInfo::exists(root.filePath(QStringLiteral("drafts"))),
           "the folder of uncommitted files must be gone");
  QVERIFY(QFile::exists(root.filePath(QStringLiteral("entry0.gpg"))));
  QCOMPARE(criticalSpy.count(), 0);
  QCOMPARE(errorSpy.count(), 0);
  const QList<QStringList> calls = loggedCalls(gitLog);
  for (const QStringList &call : calls) {
    QVERIFY2(call.contains(QStringLiteral("ls-files")),
             qPrintable(call.join(' ')));
  }
  QCOMPARE(calls.size(), 2);

  // A probe that fails (exit 128: a damaged or locked index) is no answer.
  // The folder is not removed from disk; git rm is asked, as before, and
  // reports what is wrong.
  QVERIFY(root.mkpath(QStringLiteral("unsure")));
  QFile::remove(gitLog);
  const QString brokenGit =
      writeGitFailingOn(storeDir.path(), gitLog, QStringLiteral("ls-files"));
  QVERIFY(!brokenGit.isEmpty());
  s.gitExecutable = brokenGit;
  ImitatePass unsure;
  unsure.init(s);
  unsure.Remove(QStringLiteral("unsure/"), true);
  QTRY_VERIFY_WITH_TIMEOUT(loggedCalls(gitLog).size() >= 3, 5000);
  QVERIFY2(QFileInfo::exists(root.filePath(QStringLiteral("unsure"))),
           "a failed probe must not remove the folder from disk");
  const QList<QStringList> unsureCalls = loggedCalls(gitLog);
  QVERIFY2(unsureCalls.at(0).contains(QStringLiteral("ls-files")),
           qPrintable(unsureCalls.at(0).join(' ')));
  QVERIFY2(unsureCalls.at(1).contains(QStringLiteral("rm")) &&
               unsureCalls.at(1).contains(QStringLiteral("-rf")),
           qPrintable(unsureCalls.at(1).join(' ')));
#endif
}

/**
 * @brief A link the store cannot unlink (its folder is read-only) is
 *        reported as a failed delete; nothing is asked of git and the
 *        link's target is untouched.
 */
void tst_imitatepass::removeReportsALinkItCannotUnlink() {
#ifdef Q_OS_WIN
  QSKIP("uses a symlink and directory permissions");
#else
  if (geteuid() == 0)
    QSKIP("root ignores directory permissions");
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("sub")));
  const QString sub = root.filePath(QStringLiteral("sub"));
  QVERIFY(QFile::link(outsideDir.path(),
                      root.filePath(QStringLiteral("sub/shared"))));
  const QString gitLog = root.filePath("git-argv.log");
  const QString fakeGit = writeRecordingGit(storeDir.path(), gitLog);
  QVERIFY(!fakeGit.isEmpty());
  AppSettings s = settingsFor(storeDir.path(), unstartableGpg());
  s.useGit = true;
  s.gitExecutable = fakeGit;
  ImitatePass pass;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);

  QVERIFY(QFile::setPermissions(sub, QFile::ReadOwner | QFile::ExeOwner));
  pass.Remove(QStringLiteral("sub/shared"), true);
  const bool stillLinked =
      QFileInfo(root.filePath(QStringLiteral("sub/shared"))).isSymLink();
  QVERIFY(QFile::setPermissions(sub, QFile::ReadOwner | QFile::WriteOwner |
                                         QFile::ExeOwner));
  QTest::qWait(200);
  QVERIFY2(stillLinked, "the link must still be there when unlinking failed");
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Delete failed"));
  QVERIFY2(criticalSpy.first().at(1).toString().contains(
               QStringLiteral("Could not remove the link")),
           qPrintable(criticalSpy.first().at(1).toString()));
  // The read-only rebase/merge probe may run; git must not be asked to forget
  // (rm/commit) a link whose unlink failed.
  QVERIFY2(loggedCalls(gitLog).isEmpty(),
           "git must not be asked to forget a link whose unlink failed");
  QVERIFY(QFileInfo(outsideDir.path()).isDir());
#endif
}

/**
 * @brief With a signing key the recipient list carries a folder line, and a
 *        folder that is not inside the store has no such line to give. Init
 *        refuses such a folder before that, signing or not
 *        (initRefusesAFolderOutsideTheStore), and writes nothing there.
 */
void tst_imitatepass::initRefusesAFolderOutsideTheStoreWhenSigning() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeSigningGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.passSigningKey = kSigner;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy startSpy(&pass, &ImitatePass::startReencryptPath);

  pass.Init(outsideDir.path() + QLatin1Char('/'), {user(kSigner)});
  QTest::qWait(200);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Not part of the store"));
  QVERIFY2(criticalSpy.first().at(1).toString().contains(
               QStringLiteral("not inside the password store")),
           qPrintable(criticalSpy.first().at(1).toString()));
  QVERIFY2(!QFile::exists(QDir(outsideDir.path()).filePath(".gpg-id")),
           "no recipient list may be written outside the store");
  QVERIFY2(!QFile::exists(QDir(outsideDir.path()).filePath(".gpg-id.sig")),
           "no signature may be written outside the store");
  QCOMPARE(startSpy.count(), 0);
#endif
}

/**
 * @brief When gpg cannot make the signature, Init stops there: the failure
 *        is reported with gpg's own words, no signature file appears and no
 *        re-encryption to the new list starts.
 */
void tst_imitatepass::initReportsAFailedSignature() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  const QString logPath = root.filePath("gpg-argv.log");
  const QString fakeGpg = writeCustomGpg(
      storeDir.path(), logPath,
      {{QStringLiteral("sign"),
        QStringLiteral("cat >/dev/null; printf 'gpg: signing failed: No "
                       "secret key\\n' >&2; exit 2")}});
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.passSigningKey = kSigner;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy startSpy(&pass, &ImitatePass::startReencryptPath);

  pass.Init(root.path() + QLatin1Char('/'), {user(kSigner)});
  QTest::qWait(300);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("GPG signing failed!"));
  const QString why = criticalSpy.first().at(1).toString();
  QVERIFY2(why.contains(QStringLiteral("Failed to sign")) &&
               why.contains(QStringLiteral("No secret key")),
           qPrintable(why));
  QVERIFY2(!QFile::exists(root.filePath(".gpg-id.sig")),
           "a failed signing leaves no signature file");
  QCOMPARE(startSpy.count(), 0);
  QVERIFY2(encryptCalls(loggedCalls(logPath)).isEmpty(),
           "nothing may be encrypted to an unsigned list");
  // The new list is written: a later backup commit would take it along.
  QVERIFY2(pass.autoPushHeld(), "the written list holds automatic pushes");

  // Without a word from gpg the message still names the file.
  const QString silentGpg =
      writeCustomGpg(storeDir.path(), logPath,
                     {{QStringLiteral("sign"), QStringLiteral("exit 2")}});
  s.gpgExecutable = silentGpg;
  pass.init(s);
  criticalSpy.clear();
  pass.Init(root.path() + QLatin1Char('/'), {user(kSigner)});
  QTest::qWait(300);
  QCOMPARE(criticalSpy.count(), 1);
  QVERIFY2(
      criticalSpy.first().at(1).toString().endsWith(
          QStringLiteral("Failed to sign %1.").arg(root.filePath(".gpg-id"))),
      qPrintable(criticalSpy.first().at(1).toString()));
#endif
}

/**
 * @brief A signature gpg made but does not verify afterwards (no VALIDSIG
 *        by a configured key) is not trusted: the signer does not place it,
 *        Init reports the failed signing and no re-encryption starts.
 */
void tst_imitatepass::initRefusesASignatureThatDoesNotVerify() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  const QString logPath = root.filePath("gpg-argv.log");
  const QString fakeGpg = writeCustomGpg(
      storeDir.path(), logPath,
      {{QStringLiteral("verify"), QStringLiteral("cat >/dev/null")}});
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.passSigningKey = kSigner;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy startSpy(&pass, &ImitatePass::startReencryptPath);

  pass.Init(root.path() + QLatin1Char('/'), {user(kSigner)});
  QTest::qWait(300);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("GPG signing failed!"));
  QVERIFY2(criticalSpy.first().at(1).toString().contains(
               QStringLiteral("does not verify")),
           qPrintable(criticalSpy.first().at(1).toString()));
  QVERIFY2(!QFile::exists(root.filePath(".gpg-id.sig")),
           "a signature that does not verify is not placed");
  QCOMPARE(startSpy.count(), 0);
  QVERIFY2(encryptCalls(loggedCalls(logPath)).isEmpty(),
           "nothing may be encrypted to a list whose signature is bad");
#endif
}

/**
 * @brief Without the secret half of the signing key the list could be
 *        written but never signed, and then refused everywhere: Init stops
 *        before writing anything.
 */
void tst_imitatepass::initRefusesWhenTheSigningKeyHasNoSecret() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const QDir root(storeDir.path());
  const QString logPath = root.filePath("gpg-argv.log");
  const QString fakeGpg =
      writeCustomGpg(storeDir.path(), logPath,
                     {{QStringLiteral("seckeys"), QStringLiteral("exit 0")}});
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.passSigningKey = kSigner;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy startSpy(&pass, &ImitatePass::startReencryptPath);

  pass.Init(root.path() + QLatin1Char('/'), {user(kSigner)});
  QTest::qWait(200);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("No signing key!"));
  QVERIFY2(!QFile::exists(root.filePath(".gpg-id")),
           "no list may be written that cannot be signed");
  QCOMPARE(startSpy.count(), 0);
  const QList<QStringList> calls = loggedCalls(logPath);
  QCOMPARE(calls.size(), 1);
  QVERIFY2(calls.first().contains(QStringLiteral("--list-secret-keys")),
           qPrintable("the one gpg call is the secret-key check: " +
                      calls.first().join(' ')));
#endif
}

/**
 * @brief Signing switched off and the old signature cannot be removed (a
 *        directory sits under its name): Init reports it instead of leaving
 *        the new list under a stale signature pass would reject.
 */
void tst_imitatepass::initRefusesAListOrSignatureThatIsNotAFile() {
  // A folder under the signature's name cannot be removed as an old
  // signature: Init wrote the new list first and stopped there, so it was
  // neither committed nor were the entries re-encrypted to it. Nothing is
  // written now, and the message says why. The same for the list's name.
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral(".gpg-id.sig")));
  QVERIFY(root.mkpath(QStringLiteral("team/.gpg-id")));
  const QString logPath = root.filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy startSpy(&pass, &ImitatePass::startReencryptPath);

  for (const QString &folder : {QString(), QStringLiteral("team/")}) {
    criticalSpy.clear();
    pass.Init(root.path() + QLatin1Char('/') + folder,
              {user(QStringLiteral("FEDCBA9876543210"))});
    QTest::qWait(200);
    QCOMPARE(criticalSpy.count(), 1);
    QCOMPARE(criticalSpy.first().at(0).toString(),
             QStringLiteral("Recipients not changed"));
    QVERIFY2(criticalSpy.first().at(1).toString().contains(
                 QStringLiteral("not a regular file")),
             qPrintable(criticalSpy.first().at(1).toString()));
  }
  QFile list(root.filePath(".gpg-id"));
  QVERIFY(list.open(QIODevice::ReadOnly));
  QCOMPARE(list.readAll(), QByteArray("0123456789ABCDEF\n"));
  QVERIFY2(QFileInfo(root.filePath(".gpg-id.sig")).isDir(),
           "what sits under the signature's name is left alone");
  QVERIFY(QFileInfo(root.filePath("team/.gpg-id")).isDir());
  QCOMPARE(startSpy.count(), 0);
#endif
}

/**
 * @brief Signing switched off in a git store: the old, tracked signature is
 *        removed and its removal goes into the same commit as the new list,
 *        so no revision holds the list under a signature that is not its own.
 */
void tst_imitatepass::initCommitsTheRemovalOfATrackedOldSignature() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  const QString sig = root.filePath(".gpg-id.sig");
  {
    QFile f(sig);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("old signature");
  }
  const QString gpgLog = root.filePath("gpg-argv.log");
  const QString gitLog = root.filePath("git-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), gpgLog);
  // ls-files says "tracked", diff --cached says "something staged".
  const QString fakeGit = writeGitFailingOn(storeDir.path(), gitLog, QString());
  QVERIFY(!fakeGpg.isEmpty() && !fakeGit.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.useGit = true;
  s.addGPGId = true;
  s.gitExecutable = fakeGit;
  pass.init(s);
  QSignalSpy initSpy(&pass, &Pass::finishedInit);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  QSignalSpy criticalSpy(&pass, &Pass::critical);

  pass.Init(root.path() + QLatin1Char('/'),
            {user(QStringLiteral("0123456789ABCDEF"))});
  QVERIFY2(endSpy.count() > 0 || endSpy.wait(15000),
           "the re-encryption Init starts must finish");
  QVERIFY2(initSpy.count() > 0 || initSpy.wait(5000),
           "finishedInit must follow the .gpg-id commit");
  QCOMPARE(criticalSpy.count(), 0);
  QVERIFY2(!QFile::exists(sig), "the old signature must be gone");
  const QList<QStringList> git = loggedCalls(gitLog);
  QList<QStringList> commits;
  for (const QStringList &c : git)
    if (c.contains(QStringLiteral("commit")))
      commits << c;
  QVERIFY2(!commits.isEmpty(), "the new list must have been committed");
  const QStringList &first = commits.first();
  const QStringList paths =
      first.mid(first.lastIndexOf(QStringLiteral("--")) + 1);
  QVERIFY2(paths.size() == 2 && paths.first().endsWith(".gpg-id") &&
               paths.last().endsWith(".gpg-id.sig"),
           qPrintable("the removed signature goes into the .gpg-id commit: " +
                      first.join(' ')));
#endif
}

/**
 * @brief Git on but "add .gpg-id" off: the list is written and the folder
 *        re-encrypted, git is never asked about the .gpg-id, and the
 *        interface still gets its finishedInit.
 */
void tst_imitatepass::initWithGitButWithoutAddGpgIdStillFinishes() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  const QString gpgLog = root.filePath("gpg-argv.log");
  const QString gitLog = root.filePath("git-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), gpgLog);
  const QString fakeGit = writeRecordingGit(storeDir.path(), gitLog);
  QVERIFY(!fakeGpg.isEmpty() && !fakeGit.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.useGit = true;
  s.addGPGId = false;
  s.gitExecutable = fakeGit;
  pass.init(s);
  QSignalSpy initSpy(&pass, &Pass::finishedInit);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  QSignalSpy criticalSpy(&pass, &Pass::critical);

  pass.Init(root.path() + QLatin1Char('/'),
            {user(QStringLiteral("FEDCBA9876543210"))});
  QVERIFY2(endSpy.count() > 0 || endSpy.wait(15000),
           "the re-encryption Init starts must finish");
  QVERIFY2(initSpy.count() > 0 || initSpy.wait(5000),
           "finishedInit must be emitted with git on and add .gpg-id off");
  QCOMPARE(criticalSpy.count(), 0);
  QCOMPARE(contentsOf(root.filePath(".gpg-id")),
           QByteArrayLiteral("FEDCBA9876543210\n"));
  QCOMPARE(encryptCalls(loggedCalls(gpgLog)).size(), 1);
  for (const QStringList &c : loggedCalls(gitLog))
    QVERIFY2(!c.join(' ').contains(QStringLiteral(".gpg-id")),
             qPrintable("git must not see the .gpg-id: " + c.join(' ')));
#endif
}

/**
 * @brief A symlink under a stale temporary's name is a leftover QtPass never
 *        made; the link is removed (never what it points to) and the run
 *        goes on.
 */
void tst_imitatepass::recoveryRemovesALinkUnderATemporaryName() {
#ifdef Q_OS_WIN
  QSKIP("uses a symlink and a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QTemporaryDir outsideDir;
  QVERIFY(storeDir.isValid() && outsideDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString outside = QDir(outsideDir.path()).filePath("victim");
  {
    QFile f(outside);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("precious");
  }
  const QString stale = QDir(storeDir.path()).filePath("entry0.gpg.aB3xYz.tmp");
  QVERIFY(QFile::link(outside, stale));
  Recorder rec;
  int encrypts = 0;
  bool aborted = true;
  QVERIFY2(runReencrypt(storeDir.path(), rec, &encrypts, &aborted),
           "re-encryption must finish");
  QVERIFY2(!aborted, qPrintable(rec.criticals.join("; ")));
  QVERIFY2(!QFileInfo(stale).isSymLink() && !QFileInfo::exists(stale),
           "the link under the temporary's name must be gone");
  QCOMPARE(contentsOf(outside), QByteArrayLiteral("precious"));
  QCOMPARE(encrypts, 1);
#endif
}

/**
 * @brief A folder whose (unsigned) .gpg-id is missing has nobody to encrypt
 *        to: the run stops with a verification failure before any file is
 *        touched.
 */
void tst_imitatepass::reencryptStopsWhenTheFolderHasNoRecipients() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  QVERIFY(QFile::remove(QDir(storeDir.path()).filePath(".gpg-id")));
  Recorder rec;
  int encrypts = 0;
  bool aborted = false;
  QVERIFY2(runReencrypt(storeDir.path(), rec, &encrypts, &aborted),
           "re-encryption must finish");
  QVERIFY2(aborted, "a folder without recipients must abort the run");
  QCOMPARE(rec.criticals.size(), 1);
  QVERIFY2(rec.criticals.first().contains(
               QStringLiteral("Could not verify .gpg-id")),
           qPrintable(rec.criticals.first()));
  QCOMPARE(encrypts, 0);
  QVERIFY2(
      std::none_of(rec.statusMessages.cbegin(), rec.statusMessages.cend(),
                   [](const QString &m) { return m.contains("completed"); }),
      "an aborted run is not summarised as completed");
  QCOMPARE(contentsOf(QDir(storeDir.path()).filePath("entry0.gpg")),
           QByteArrayLiteral("not really encrypted"));
#endif
}

/**
 * @brief gpg fails to encrypt: the scratch directory it was to write into is
 *        removed, the entry keeps its bytes and is counted as failed.
 */
void tst_imitatepass::reencryptRemovesItsTemporaryWhenEncryptionFails() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeCustomGpg(
      storeDir.path(), logPath,
      {{QStringLiteral("encrypt"), QStringLiteral("cat >/dev/null; exit 2")}});
  QVERIFY(!fakeGpg.isEmpty());
  QStringList criticals;
  QStringList status;
  QList<QStringList> calls;
  expectSingleFailureLeavesEntryIntact(storeDir.path(), fakeGpg, &criticals,
                                       &status, &calls, logPath);
  if (QTest::currentTestFailed())
    return;
  QCOMPARE(contentsOf(QDir(storeDir.path()).filePath("entry0.gpg")),
           QByteArrayLiteral("not really encrypted"));
  // Decrypt, encrypt; no verification of a ciphertext that was never written.
  QCOMPARE(encryptCalls(calls).size(), 1);
  const QStringList enc = encryptCalls(calls).first();
  const QString output = enc.value(enc.indexOf(QStringLiteral("--output")) + 1);
  QVERIFY2(!QFileInfo::exists(QFileInfo(output).path()),
           qPrintable("the scratch directory must be gone: " + output));
  int decrypts = 0;
  for (const QStringList &c : calls)
    if (c.first() == QStringLiteral("-d"))
      ++decrypts;
  QCOMPARE(decrypts, 1);
#endif
}

/**
 * @brief The new ciphertext must decrypt before it replaces the entry: one
 *        that does not is discarded and the entry stays as it was.
 */
void tst_imitatepass::reencryptDiscardsACiphertextThatDoesNotDecrypt() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeCustomGpg(
      storeDir.path(), logPath,
      {{QStringLiteral("decrypt"),
        QStringLiteral("case \"$last\" in *.tmp) exit 2;; *) printf "
                       "'plaintext\\n';; esac")}});
  QVERIFY(!fakeGpg.isEmpty());
  QStringList criticals;
  QStringList status;
  QList<QStringList> calls;
  expectSingleFailureLeavesEntryIntact(storeDir.path(), fakeGpg, &criticals,
                                       &status, &calls, logPath);
  if (QTest::currentTestFailed())
    return;
  QCOMPARE(contentsOf(QDir(storeDir.path()).filePath("entry0.gpg")),
           QByteArrayLiteral("not really encrypted"));
  QVERIFY2(std::any_of(calls.cbegin(), calls.cend(),
                       [](const QStringList &c) {
                         return c.first() == QStringLiteral("-d") &&
                                c.last().endsWith(QStringLiteral(".tmp"));
                       }),
           "the new ciphertext must have been test-decrypted");
#endif
}

/**
 * @brief A ciphertext that decrypts to something other than the plaintext
 *        that went in is discarded as well (defence in depth against a gpg
 *        that encrypted the wrong bytes).
 */
void tst_imitatepass::reencryptDiscardsACiphertextWhoseContentDiffers() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeCustomGpg(
      storeDir.path(), logPath,
      {{QStringLiteral("decrypt"),
        QStringLiteral("case \"$last\" in *.tmp) printf 'tampered\\n';; *) "
                       "printf 'plaintext\\n';; esac")}});
  QVERIFY(!fakeGpg.isEmpty());
  QStringList criticals;
  QStringList status;
  QList<QStringList> calls;
  expectSingleFailureLeavesEntryIntact(storeDir.path(), fakeGpg, &criticals,
                                       &status, &calls, logPath);
  if (QTest::currentTestFailed())
    return;
  QCOMPARE(contentsOf(QDir(storeDir.path()).filePath("entry0.gpg")),
           QByteArrayLiteral("not really encrypted"));
  QVERIFY2(std::any_of(calls.cbegin(), calls.cend(),
                       [](const QStringList &c) {
                         return c.first() == QStringLiteral("-d") &&
                                c.last().endsWith(QStringLiteral(".tmp"));
                       }),
           "the new ciphertext must have been test-decrypted and compared");
#endif
}

/**
 * @brief Commit messages name a file relative to the store, never by its
 *        local path, which a push carries into the shared history; a path
 *        outside the store gives its file name alone.
 */
void tst_imitatepass::commitMessagesNameFilesRelativeToTheStore() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), QString()));
  const QDir store(storeDir.path());
  QCOMPARE(pass.commitName(store.filePath(QStringLiteral("work/bank.gpg"))),
           QStringLiteral("work/bank"));
  QCOMPARE(pass.commitName(store.filePath(QStringLiteral("work/.gpg-id"))),
           QStringLiteral("work/.gpg-id"));
  QCOMPARE(pass.commitName(store.filePath(QStringLiteral(".gpg-id"))),
           QStringLiteral(".gpg-id"));
  QTemporaryDir elsewhere;
  QVERIFY(elsewhere.isValid());
  QCOMPARE(
      pass.commitName(QDir(elsewhere.path()).filePath(QStringLiteral("x.gpg"))),
      QStringLiteral("x"));
}

/**
 * @brief The check after encrypting compares bytes: two plaintexts that are
 *        not UTF-8 and differ only there decode to the same text (each odd
 *        byte a U+FFFD), so compared as text a wrong ciphertext passed.
 */
void tst_imitatepass::reencryptComparesTheBytesNotTheirText() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeCustomGpg(
      storeDir.path(), logPath,
      {{QStringLiteral("decrypt"),
        QStringLiteral("case \"$last\" in *.tmp) printf 'pl\\350in\\n';; *) "
                       "printf 'pl\\351in\\n';; esac")}});
  QVERIFY(!fakeGpg.isEmpty());
  QStringList criticals;
  QStringList status;
  QList<QStringList> calls;
  expectSingleFailureLeavesEntryIntact(storeDir.path(), fakeGpg, &criticals,
                                       &status, &calls, logPath);
  if (QTest::currentTestFailed())
    return;
  QCOMPARE(contentsOf(QDir(storeDir.path()).filePath("entry0.gpg")),
           QByteArrayLiteral("not really encrypted"));
#endif
}

/**
 * @brief The entry disappears while gpg encrypts (another client deleted
 *        it): the new ciphertext is dropped and the file counted as failed;
 *        nothing is invented under its name.
 */
void tst_imitatepass::reencryptFailsWhenTheOriginalVanishesBeforeTheSwap() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString entry = QDir(storeDir.path()).filePath("entry0.gpg");
  const QString fakeGpg = writeCustomGpg(
      storeDir.path(), logPath,
      {{QStringLiteral("encrypt"),
        QStringLiteral("cat >/dev/null; rm -f '%1'; printf 'ciphertext\\n' > "
                       "\"$outfile\"")
            .arg(entry)}});
  QVERIFY(!fakeGpg.isEmpty());
  QStringList criticals;
  QStringList status;
  QList<QStringList> calls;
  expectSingleFailureLeavesEntryIntact(storeDir.path(), fakeGpg, &criticals,
                                       &status, &calls, logPath);
  if (QTest::currentTestFailed())
    return;
  QVERIFY2(!QFileInfo::exists(entry),
           "a deleted entry must not come back as the new ciphertext");
#endif
}

/**
 * @brief The new ciphertext is gone by the time it should take the entry's
 *        place: the entry is untouched and the user is told. Also pins the
 *        newline the decrypted text gets when gpg prints none.
 */
void tst_imitatepass::reencryptLeavesTheOriginalWhenTheCiphertextVanishes() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  // The test-decrypt of the scratch file answers correctly, then the file
  // is gone before it is placed.
  const QString fakeGpg = writeCustomGpg(
      storeDir.path(), logPath,
      {{QStringLiteral("decrypt"),
        QStringLiteral("case \"$last\" in *.tmp) printf 'plaintext\\n'; rm -f "
                       "\"$last\";; *) printf 'plaintext\\n';; esac")}});
  QVERIFY(!fakeGpg.isEmpty());
  QStringList criticals;
  QStringList status;
  QList<QStringList> calls;
  expectSingleFailureLeavesEntryIntact(storeDir.path(), fakeGpg, &criticals,
                                       &status, &calls, logPath);
  if (QTest::currentTestFailed())
    return;
  QCOMPARE(contentsOf(QDir(storeDir.path()).filePath("entry0.gpg")),
           QByteArrayLiteral("not really encrypted"));
  QVERIFY2(std::any_of(criticals.cbegin(), criticals.cend(),
                       [](const QString &m) {
                         return m.contains("gpg wrote no ciphertext") &&
                                m.contains("entry0.gpg");
                       }),
           qPrintable(criticals.join(" | ")));
#endif
}

/**
 * @brief The reason a ciphertext could not be placed is about the scratch
 *        file gpg wrote, which the user has never seen: the summary line
 *        names the entry anyway.
 */
void tst_imitatepass::reencryptNamesTheEntryWhenTheReasonNamesTheScratchFile() {
#ifdef Q_OS_WIN
  QSKIP("uses file permissions and a shell script as a fake gpg");
#else
  if (geteuid() == 0)
    QSKIP("root ignores file permissions");
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  // gpg writes its ciphertext and leaves it unreadable: the verify-decrypt
  // (this fake answers from nothing) still succeeds, the copy into the
  // store cannot read it.
  const QString fakeGpg = writeCustomGpg(
      storeDir.path(), logPath,
      {{QStringLiteral("encrypt"), QStringLiteral("cat >/dev/null; printf "
                                                  "'ciphertext\\n' > "
                                                  "\"$outfile\"; chmod 000 "
                                                  "\"$outfile\"")}});
  QVERIFY(!fakeGpg.isEmpty());
  QStringList criticals;
  QStringList status;
  QList<QStringList> calls;
  expectSingleFailureLeavesEntryIntact(storeDir.path(), fakeGpg, &criticals,
                                       &status, &calls, logPath);
  if (QTest::currentTestFailed())
    return;
  QCOMPARE(contentsOf(QDir(storeDir.path()).filePath("entry0.gpg")),
           QByteArrayLiteral("not really encrypted"));
  QVERIFY2(std::any_of(criticals.cbegin(), criticals.cend(),
                       [](const QString &m) {
                         return m.contains("entry0.gpg could not be "
                                           "re-encrypted:") &&
                                m.contains("Cannot read");
                       }),
           qPrintable(criticals.join(" | ")));
#endif
}

/**
 * @brief A folder that cannot be written fails every entry in it the same
 *        way: one dialog lists them all with the reason, not one dialog per
 *        entry before the summary.
 */
void tst_imitatepass::reencryptReportsSystematicFailuresInOneDialog() {
#ifdef Q_OS_WIN
  QSKIP("uses directory permissions and a shell script as a fake gpg");
#else
  if (geteuid() == 0)
    QSKIP("root ignores directory permissions");
  QTemporaryDir storeDir;
  QTemporaryDir toolDir;
  QVERIFY(storeDir.isValid() && toolDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 3));
  const QString logPath = QDir(toolDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeCustomGpg(toolDir.path(), logPath, {});
  QVERIFY(!fakeGpg.isEmpty());
  QVERIFY(QFile::setPermissions(storeDir.path(),
                                QFile::ReadOwner | QFile::ExeOwner));
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(storeDir.path());
  const bool finished = endSpy.count() > 0 || endSpy.wait(15000);
  QCoreApplication::processEvents();
  // Before any failure return: a store the test cannot write is a store
  // QTemporaryDir cannot clean up either.
  QVERIFY(QFile::setPermissions(
      storeDir.path(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
  QVERIFY(finished);
  QCOMPARE(rec.criticals.size(), 1);
  const QString summary = rec.criticals.first();
  QVERIFY2(summary.contains(QStringLiteral("could not be re-encrypted")),
           qPrintable(summary));
  for (int i = 0; i < 3; ++i) {
    QVERIFY2(summary.contains(QStringLiteral("entry%1.gpg").arg(i)),
             qPrintable(summary));
  }
  // Every listed line names its entry, whatever the reason was about. The
  // first line is the heading ("N file(s) could not be re-encrypted:"), the
  // rest are the files.
  const QStringList listed = summary.split(u'\n', Qt::SkipEmptyParts);
  QCOMPARE(listed.size(), 4);
  QVERIFY2(listed.first().endsWith(u':'), qPrintable(listed.first()));
  for (const QString &line : listed.mid(1)) {
    QVERIFY2(line.contains(QStringLiteral("entry")), qPrintable(line));
  }
  QVERIFY2(summary.contains(QStringLiteral("temporary file next to")),
           qPrintable(summary));
  QVERIFY2(!rec.statusMessages.isEmpty() &&
               rec.statusMessages.last().contains(QStringLiteral("3 failed")),
           qPrintable(rec.statusMessages.join(" | ")));
#endif
}

/**
 * @brief The staged ciphertext cannot take the entry's place (the name is a
 *        directory by then): the entry is left as it is, the staged file is
 *        gone, the user is told and the file is counted as failed.
 */
void tst_imitatepass::reencryptLeavesTheEntryWhenTheSwapFails() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString entry = QDir(storeDir.path()).filePath("entry0.gpg");
  // While "encrypting", the entry's name becomes a directory: still there
  // for the vanished check, not replaceable by rename(2).
  const QString fakeGpg = writeCustomGpg(
      storeDir.path(), logPath,
      {{QStringLiteral("encrypt"),
        QStringLiteral("cat >/dev/null; rm -f '%1'; mkdir '%1'; printf "
                       "'ciphertext\\n' > \"$outfile\"")
            .arg(entry)}});
  QVERIFY(!fakeGpg.isEmpty());
  QStringList criticals;
  QStringList status;
  QList<QStringList> calls;
  expectSingleFailureLeavesEntryIntact(storeDir.path(), fakeGpg, &criticals,
                                       &status, &calls, logPath);
  if (QTest::currentTestFailed())
    return;
  QVERIFY(QFileInfo(entry).isDir());
  QVERIFY2(std::any_of(criticals.cbegin(), criticals.cend(),
                       [](const QString &m) {
                         return m.contains("Failed to replace") &&
                                m.contains("entry0.gpg");
                       }),
           qPrintable(criticals.join(" | ")));
  QVERIFY2(QDir(storeDir.path())
               .entryList({QStringLiteral(".qtpass-*.tmp")},
                          QDir::Files | QDir::Hidden)
               .isEmpty(),
           "the staged file must not be left behind");
#endif
}

/**
 * @brief The new ciphertext is staged next to the entry; when nothing can be
 *        created there (the folder is read-only) the file is counted as
 *        failed and left exactly as it was, the user told why, and no
 *        temporary is left anywhere.
 */
void tst_imitatepass::reencryptFailsWhenNoTemporaryCanBeMadeNextToTheEntry() {
#ifdef Q_OS_WIN
  QSKIP("uses directory permissions and a shell script as a fake gpg");
#else
  if (geteuid() == 0)
    QSKIP("root ignores directory permissions");
  QTemporaryDir storeDir;
  QTemporaryDir toolDir;
  QVERIFY(storeDir.isValid() && toolDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  // The fake gpg and its log live outside the store, which is about to
  // become read-only.
  const QString logPath = QDir(toolDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeCustomGpg(toolDir.path(), logPath, {});
  QVERIFY(!fakeGpg.isEmpty());
  QVERIFY(QFile::setPermissions(storeDir.path(),
                                QFile::ReadOwner | QFile::ExeOwner));
  QStringList criticals;
  QStringList status;
  QList<QStringList> calls;
  expectSingleFailureLeavesEntryIntact(storeDir.path(), fakeGpg, &criticals,
                                       &status, &calls, logPath);
  QVERIFY(QFile::setPermissions(
      storeDir.path(), QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
  if (QTest::currentTestFailed())
    return;
  QCOMPARE(contentsOf(QDir(storeDir.path()).filePath("entry0.gpg")),
           QByteArrayLiteral("not really encrypted"));
  // The scratch file is outside the store, so gpg did encrypt; only the
  // placing failed.
  QCOMPARE(encryptCalls(calls).size(), 1);
  QVERIFY2(std::any_of(criticals.cbegin(), criticals.cend(),
                       [](const QString &m) {
                         return m.contains("temporary file next to") &&
                                m.contains("entry0.gpg");
                       }),
           qPrintable(criticals.join(" | ")));
#endif
}

/**
 * @brief The entry is re-encrypted on disk but `git add` fails: the
 *        repository is behind, so the file counts as failed and the run is
 *        not pushed.
 */
void tst_imitatepass::reencryptCountsAFailedGitAddAsAFailure() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGit =
      writeGitFailingOn(storeDir.path(), gitLog, QStringLiteral("add"));
  QVERIFY(!fakeGit.isEmpty());
  Recorder rec;
  QList<QStringList> git;
  int encrypts = 0;
  QVERIFY(runReencryptWithGit(storeDir.path(), fakeGit, rec, &git, &encrypts));
  QCOMPARE(encrypts, 1);
  QCOMPARE(contentsOf(QDir(storeDir.path()).filePath("entry0.gpg")),
           QByteArrayLiteral("ciphertext\n"));
  QVERIFY2(std::any_of(rec.criticals.cbegin(), rec.criticals.cend(),
                       [](const QString &m) {
                         return m.contains("could not be re-encrypted") &&
                                m.contains("entry0.gpg");
                       }),
           qPrintable(rec.criticals.join(" | ")));
  QVERIFY2(
      std::any_of(rec.statusMessages.cbegin(), rec.statusMessages.cend(),
                  [](const QString &m) { return m.contains("Not pushing"); }),
      qPrintable(rec.statusMessages.join(" | ")));
  QVERIFY2(!hasPush(git),
           "a store the repository does not match is not pushed");
  QVERIFY2(std::none_of(git.cbegin(), git.cend(),
                        [](const QStringList &c) {
                          return c.contains(QStringLiteral("commit"));
                        }),
           "nothing is committed after a failed add");
#endif
}

/**
 * @brief Like a failed add, a failed per-file commit counts the file as
 *        failed and keeps the run from being pushed.
 */
void tst_imitatepass::reencryptCountsAFailedGitCommitAsAFailure() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGit =
      writeGitFailingOn(storeDir.path(), gitLog, QStringLiteral("commit"));
  QVERIFY(!fakeGit.isEmpty());
  Recorder rec;
  QList<QStringList> git;
  int encrypts = 0;
  QVERIFY(runReencryptWithGit(storeDir.path(), fakeGit, rec, &git, &encrypts));
  QCOMPARE(encrypts, 1);
  QVERIFY2(std::any_of(rec.criticals.cbegin(), rec.criticals.cend(),
                       [](const QString &m) {
                         return m.contains("could not be re-encrypted") &&
                                m.contains("entry0.gpg");
                       }),
           qPrintable(rec.criticals.join(" | ")));
  QVERIFY2(std::any_of(git.cbegin(), git.cend(),
                       [](const QStringList &c) {
                         return c.contains(QStringLiteral("add")) &&
                                c.last().endsWith("entry0.gpg");
                       }),
           "the file was added before the commit failed");
  QVERIFY2(std::any_of(git.cbegin(), git.cend(),
                       [](const QStringList &c) {
                         return c.contains(QStringLiteral("commit")) &&
                                c.contains(QStringLiteral("Re-encrypt"));
                       }),
           "the per-file commit was attempted");
  QVERIFY2(!hasPush(git), "a run with a failed file is not pushed");
#endif
}

/**
 * @brief The backup commit needs `git status`; when that fails the run is
 *        aborted with a dialog before any file is touched.
 */
void tst_imitatepass::reencryptAbortsWhenGitStatusFails() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGit =
      writeGitFailingOn(storeDir.path(), gitLog, QStringLiteral("status"));
  QVERIFY(!fakeGit.isEmpty());
  Recorder rec;
  QList<QStringList> git;
  int encrypts = 0;
  QVERIFY(runReencryptWithGit(storeDir.path(), fakeGit, rec, &git, &encrypts));
  QCOMPARE(encrypts, 0);
  QCOMPARE(rec.criticals.size(), 1);
  QVERIFY2(rec.criticals.first().contains(
               QStringLiteral("Could not inspect git status")),
           qPrintable(rec.criticals.first()));
  QCOMPARE(contentsOf(QDir(storeDir.path()).filePath("entry0.gpg")),
           QByteArrayLiteral("not really encrypted"));
  QVERIFY2(
      std::none_of(rec.statusMessages.cbegin(), rec.statusMessages.cend(),
                   [](const QString &m) { return m.contains("completed"); }),
      qPrintable(rec.statusMessages.join(" | ")));
  QVERIFY2(!hasPush(git), "an aborted run is not pushed");
#endif
}

/**
 * @brief A dirty tree is committed (tracked files only, `add -u`) before
 *        re-encryption; when that commit fails there is no safe state to fall
 *        back to, so the run is aborted with a dialog.
 */
void tst_imitatepass::reencryptAbortsWhenTheBackupCommitFails() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGit = writeScriptedGit(
      storeDir.path(), gitLog,
      QStringLiteral("  *' status '*) printf ' M entry0.gpg\\n';;\n"
                     "  *' commit '*) exit 1;;"));
  QVERIFY(!fakeGit.isEmpty());
  Recorder rec;
  QList<QStringList> git;
  int encrypts = 0;
  QVERIFY(runReencryptWithGit(storeDir.path(), fakeGit, rec, &git, &encrypts));
  QCOMPARE(encrypts, 0);
  QCOMPARE(rec.criticals.size(), 1);
  QVERIFY2(rec.criticals.first().contains(
               QStringLiteral("git backup could not be created")),
           qPrintable(rec.criticals.first()));
  QVERIFY2(std::any_of(git.cbegin(), git.cend(),
                       [](const QStringList &c) {
                         return c.contains(QStringLiteral("add")) &&
                                c.contains(QStringLiteral("-u"));
                       }),
           "only tracked changes are staged for the backup");
  QVERIFY2(std::any_of(git.cbegin(), git.cend(),
                       [](const QStringList &c) {
                         return c.contains(QStringLiteral("commit")) &&
                                c.contains(QStringLiteral("Backup"));
                       }),
           "the backup commit was attempted");
  QVERIFY2(!hasPush(git), "an aborted run is not pushed");
#endif
}

/**
 * @brief A cancel that lands while the run is still waiting for the executor
 *        queue to drain (a Show is running) ends the run without ever
 *        starting the worker: no file is looked at and the summary says so.
 */
void tst_imitatepass::reencryptCancelledBeforeTheWorkerStartsEndsAtOnce() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a slow fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 2));
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  // Every call takes a second: long enough for the cancel to land while the
  // Show below still occupies the executor.
  const QString fakeGpg = writeCustomGpg(
      storeDir.path(), logPath,
      {{QStringLiteral("decrypt"), QStringLiteral("sleep 1; printf 'pw\\n'")}});
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy showSpy(&pass, &Pass::finishedShow);
  QSignalSpy startSpy(&pass, &ImitatePass::startReencryptPath);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);

  pass.Show(QStringLiteral("entry0"));
  pass.reencryptPath(storeDir.path());
  QCOMPARE(startSpy.count(), 1);
  pass.cancelReencryptPath();
  QVERIFY2(endSpy.count() > 0 || endSpy.wait(5000),
           "the cancelled run must end without waiting for the worker");
  QCoreApplication::processEvents();
  QVERIFY2(rec.progress.isEmpty(), "no file may have been looked at");
  QVERIFY2(rec.criticals.isEmpty(), qPrintable(rec.criticals.join(" | ")));
  QVERIFY2(!rec.statusMessages.isEmpty() &&
               rec.statusMessages.last().contains(
                   QStringLiteral("cancelled: 0 of 0")),
           qPrintable(rec.statusMessages.join(" | ")));
  QVERIFY2(showSpy.count() > 0 || showSpy.wait(5000),
           "the Show that held the executor must still complete");
  QVERIFY2(encryptCalls(loggedCalls(logPath)).isEmpty(),
           "nothing may be re-encrypted after the cancel");
#endif
}

/**
 * @brief With autoPull on the run pulls first, telling the user so, and a
 *        pull that works changes nothing else about the run.
 */
void tst_imitatepass::reencryptPullsFirstWhenAutoPullIsOn() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGit = writeRecordingGit(storeDir.path(), gitLog);
  QVERIFY(!fakeGit.isEmpty());
  Recorder rec;
  QList<QStringList> git;
  int encrypts = 0;
  QVERIFY2(runReencryptWithGit(storeDir.path(), fakeGit, rec, &git, &encrypts,
                               true, true),
           "the run and its push must finish");
  QVERIFY2(rec.criticals.isEmpty(), qPrintable(rec.criticals.join(" | ")));
  QCOMPARE(encrypts, 1);
  QVERIFY2(!git.isEmpty(), "git must have been asked to pull");
  QVERIFY2(git.first().first() == QStringLiteral("-C") &&
               git.first().last() == QStringLiteral("pull"),
           qPrintable("the pull comes first, in the store: " +
                      git.first().join(' ')));
  // Pull first, then the backup commit: the "Updating" notice precedes it.
  const int updating = rec.statusMessages.indexOf(
      QRegularExpression(QStringLiteral("^Updating password-store")));
  const int backup = rec.statusMessages.indexOf(
      QRegularExpression(QStringLiteral("^Creating backup commit")));
  QVERIFY2(updating >= 0 && backup > updating,
           qPrintable(rec.statusMessages.join(" | ")));
  QVERIFY2(hasPush(git), "a clean run with autoPush on is pushed");
#endif
}

/**
 * @brief A pull that fails without leaving a merge behind (no remote, say)
 *        leaves the store as it was: the user is told and the run goes on.
 */
void tst_imitatepass::reencryptGoesOnWhenThePullFailsCleanly() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGit = writeScriptedGit(
      storeDir.path(), gitLog, QStringLiteral("  *' pull') exit 1;;"));
  QVERIFY(!fakeGit.isEmpty());
  Recorder rec;
  QList<QStringList> git;
  int encrypts = 0;
  QVERIFY2(runReencryptWithGit(storeDir.path(), fakeGit, rec, &git, &encrypts,
                               true, true),
           "the run and its push must finish");
  QVERIFY2(rec.criticals.isEmpty(), qPrintable(rec.criticals.join(" | ")));
  QCOMPARE(encrypts, 1);
  QVERIFY2(std::any_of(rec.statusMessages.cbegin(), rec.statusMessages.cend(),
                       [](const QString &m) {
                         return m.contains("Git pull failed") &&
                                m.contains("as it is");
                       }),
           qPrintable(rec.statusMessages.join(" | ")));
  QVERIFY2(std::any_of(git.cbegin(), git.cend(),
                       [](const QStringList &c) {
                         return c.contains(QStringLiteral("ls-files")) &&
                                c.contains(QStringLiteral("--unmerged"));
                       }),
           "the run must check for an unfinished merge");
  QVERIFY2(std::any_of(rec.statusMessages.cbegin(), rec.statusMessages.cend(),
                       [](const QString &m) {
                         return m.contains("completed") &&
                                m.contains("1 files re-encrypted");
                       }),
           qPrintable(rec.statusMessages.join(" | ")));
  QVERIFY2(hasPush(git), "a failed pull alone does not stop the push");
#endif
}

/**
 * @brief A pull that stopped in a merge leaves conflict markers and an
 *        unmerged index; re-encrypting on top of that would commit the mess,
 *        so the run is aborted with a dialog and nothing is encrypted.
 */
void tst_imitatepass::reencryptAbortsWhenThePullLeavesConflicts() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGit = writeScriptedGit(
      storeDir.path(), gitLog,
      QStringLiteral("  *' pull') exit 1;;\n"
                     "  *' ls-files --unmerged') printf '100644 0123abcd 1\\t"
                     "entry0.gpg\\n';;"));
  QVERIFY(!fakeGit.isEmpty());
  Recorder rec;
  QList<QStringList> git;
  int encrypts = 0;
  QVERIFY(runReencryptWithGit(storeDir.path(), fakeGit, rec, &git, &encrypts,
                              true));
  QCOMPARE(encrypts, 0);
  QCOMPARE(rec.criticals.size(), 1);
  QVERIFY2(rec.criticals.first().contains(QStringLiteral("unmerged")),
           qPrintable(rec.criticals.first()));
  QCOMPARE(contentsOf(QDir(storeDir.path()).filePath("entry0.gpg")),
           QByteArrayLiteral("not really encrypted"));
  QVERIFY2(!hasPush(git), "an aborted run is not pushed");
  QVERIFY2(std::none_of(git.cbegin(), git.cend(),
                        [](const QStringList &c) {
                          return c.contains(QStringLiteral("status"));
                        }),
           "no backup commit is attempted on an unmerged tree");
#endif
}

/**
 * @brief A pull whose checkout failed at one path (a link git could not
 *        create) exits non-zero with no unmerged entry, HEAD still behind its
 *        upstream, and the pulled versions of the other files already in the
 *        work tree. The backup commit would take those as the user's own, so
 *        the run is aborted with a dialog and nothing is encrypted.
 */
void tst_imitatepass::reencryptAbortsWhenThePullStoppedBehindItsUpstream() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGit = writeScriptedGit(
      storeDir.path(), gitLog,
      QStringLiteral("  *' pull') exit 1;;\n"
                     "  *' rev-list --count HEAD..@{upstream}') echo 1;;\n"
                     "  *' status '*) echo ' M entry0.gpg';;"));
  QVERIFY(!fakeGit.isEmpty());
  Recorder rec;
  QList<QStringList> git;
  int encrypts = 0;
  QVERIFY(runReencryptWithGit(storeDir.path(), fakeGit, rec, &git, &encrypts,
                              true));
  QCOMPARE(encrypts, 0);
  QCOMPARE(rec.criticals.size(), 1);
  QVERIFY2(rec.criticals.first().contains(QStringLiteral("up to date")),
           qPrintable(rec.criticals.first()));
  QVERIFY2(!hasPush(git), "an aborted run is not pushed");
  QVERIFY2(std::none_of(git.cbegin(), git.cend(),
                        [](const QStringList &c) {
                          return c.contains(QStringLiteral("commit"));
                        }),
           "no backup commit is made over the half-pulled tree");
#endif
}

/**
 * @brief The worker's own auto-pull can stop in a rebase that leaves no
 *        unmerged index entry, which pullBeforeReencrypt() does not catch. The
 *        re-check before the backup commit must still abort, so `git add -u`
 *        does not conclude the rebase.
 */
void tst_imitatepass::reencryptAbortsWhenTheWorkerPullLeavesARebase() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  // The pull succeeds but leaves a rebase-merge directory (no unmerged entry);
  // rev-parse --git-path answers with the markers so the re-check sees it.
  const QString arms =
      QStringLiteral(
          "  *' pull') mkdir -p '%1/.git/rebase-merge'; exit 0;;\n"
          "  *'rev-parse '*) printf '%s\\n' .git/rebase-merge "
          ".git/rebase-apply "
          ".git/MERGE_HEAD .git/CHERRY_PICK_HEAD .git/REVERT_HEAD; exit 0;;")
          .arg(storeDir.path());
  const QString fakeGit = writeScriptedGit(storeDir.path(), gitLog, arms);
  QVERIFY(!fakeGit.isEmpty());
  Recorder rec;
  QList<QStringList> git;
  int encrypts = 0;
  QVERIFY(runReencryptWithGit(storeDir.path(), fakeGit, rec, &git, &encrypts,
                              true));
  QCOMPARE(encrypts, 0);
  QCOMPARE(rec.criticals.size(), 1);
  QVERIFY2(rec.criticals.first().contains(QStringLiteral("rebase")),
           qPrintable(rec.criticals.first()));
  QVERIFY2(!hasPush(git), "an aborted run is not pushed");
  QVERIFY2(std::none_of(git.cbegin(), git.cend(),
                        [](const QStringList &c) {
                          return c.contains(QStringLiteral("-u"));
                        }),
           "the backup commit's add -u must not run on a stopped rebase");
#endif
}

/**
 * @brief The failure dialog lists at most fifteen files and says how many
 *        more there are, so a store of thousands does not produce a dialog
 *        taller than the screen.
 */
void tst_imitatepass::failureDialogListsAtMostFifteenFiles() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  const int fileCount = 17;
  QVERIFY(populateStore(storeDir.path(), fileCount));
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), unstartableGpg()));
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);

  pass.reencryptPath(storeDir.path());
  QVERIFY2(endSpy.count() > 0 || endSpy.wait(30000),
           "re-encryption must finish");
  QCoreApplication::processEvents();
  QCOMPARE(rec.criticals.size(), 1);
  const QString dialog = rec.criticals.first();
  QVERIFY2(dialog.startsWith(QStringLiteral("17 file")) &&
               dialog.contains(QStringLiteral("could not be re-encrypted")),
           qPrintable(dialog));
  int listed = 0;
  for (int i = 0; i < fileCount; ++i)
    if (dialog.contains(QStringLiteral("entry%1.gpg").arg(i)))
      ++listed;
  QCOMPARE(listed, 15);
  QVERIFY2(dialog.contains(QStringLiteral("and 2 more")), qPrintable(dialog));
  QVERIFY2(!rec.statusMessages.isEmpty() &&
               rec.statusMessages.last().contains(QStringLiteral("17 failed")),
           qPrintable(rec.statusMessages.last()));
}

/**
 * @brief The recipients of an entry come from gpg's ENC_TO status lines on
 *        stdout, all of them: stderr is capped, and a listing cut short
 *        there matched a folder's list that left out a recipient the entry
 *        is still encrypted to, so its re-encryption was skipped.
 */
void tst_imitatepass::recipientListingReadsEveryEncToLine() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString script =
      QDir(storeDir.path()).filePath(QStringLiteral("list-gpg.sh"));
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    f.write("#!/bin/sh\n"
            "awk 'BEGIN { for (i = 0; i < 3000; i++) {\n"
            "  printf \"[GNUPG:] ENC_TO %016X 18 0\\n\", i\n"
            "  printf \"gpg: public key is %016X\\n\", i > \"/dev/stderr\"\n"
            "} }'\n"
            "echo 'gpg: [GNUPG:] ENC_TO FFFFFFFFFFFFFFFF in a user ID'\n"
            "exit 0\n");
    f.close();
    QVERIFY(f.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner));
  }
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), script));
  const QStringList keys = pass.getKeysFromFile(
      QDir(storeDir.path()).filePath(QStringLiteral("entry0.gpg")));
  QCOMPARE(keys.size(), 3000);
  QCOMPARE(keys.first(), QStringLiteral("0000000000000000"));
  QCOMPARE(keys.last(), QStringLiteral("0000000000000BB7"));
#endif
}

/**
 * @brief Moving a folder without git: the destination is the path it gets.
 *        Named inside an existing folder it lands there under that name,
 *        onto a file it is refused with a message, and to a new name it is
 *        renamed.
 */
void tst_imitatepass::moveFolderResolvesItsDestination() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  for (const QString &folder :
       {QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c"),
        QStringLiteral("target")}) {
    QVERIFY(root.mkpath(folder));
  }
  for (const QString &folder :
       {QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")}) {
    QFile f(root.filePath(folder + QStringLiteral("/x.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(folder.toUtf8());
  }
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), unstartableGpg()));
  QSignalSpy criticalSpy(&pass, &Pass::critical);

  // Into an existing folder: the path names the folder and the name in it.
  pass.Move(root.filePath(QStringLiteral("a")),
            root.filePath(QStringLiteral("target/a")), false);
  QVERIFY2(!QFileInfo::exists(root.filePath(QStringLiteral("a"))),
           "the folder must have moved into the destination folder");
  QCOMPARE(contentsOf(root.filePath(QStringLiteral("target/a/x.gpg"))),
           QByteArrayLiteral("a"));
  QCOMPARE(criticalSpy.count(), 0);
  // Onto a file: refused with a message that says why, nothing moves.
  pass.Move(root.filePath(QStringLiteral("b")),
            root.filePath(QStringLiteral("entry0.gpg")), false);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(), QStringLiteral("Move failed"));
  QVERIFY2(criticalSpy.first().at(1).toString().contains(
               QStringLiteral("already exists. Nothing was changed")),
           qPrintable(criticalSpy.first().at(1).toString()));
  criticalSpy.clear();
  QCOMPARE(contentsOf(root.filePath(QStringLiteral("b/x.gpg"))),
           QByteArrayLiteral("b"));
  QCOMPARE(contentsOf(root.filePath(QStringLiteral("entry0.gpg"))),
           QByteArrayLiteral("not really encrypted"));
  // To a new name.
  pass.Move(root.filePath(QStringLiteral("c")),
            root.filePath(QStringLiteral("renamed")), false);
  QVERIFY2(!QFileInfo::exists(root.filePath(QStringLiteral("c"))),
           "the folder must have been renamed");
  QCOMPARE(contentsOf(root.filePath(QStringLiteral("renamed/x.gpg"))),
           QByteArrayLiteral("c"));
  QCOMPARE(criticalSpy.count(), 0);
}

/**
 * @brief Without git a forced move over an existing entry replaces it on
 *        the filesystem: the destination holds the source's bytes and the
 *        source is gone; unforced, the clash is refused and both stay.
 */
void tst_imitatepass::moveWithForceReplacesTheDestinationWithoutGit() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 2));
  const QDir root(storeDir.path());
  const QString src = root.filePath(QStringLiteral("entry0.gpg"));
  const QString dst = root.filePath(QStringLiteral("entry1.gpg"));
  {
    QFile f(src);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write("moved bytes");
  }
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), unstartableGpg()));

  pass.Move(src, dst, false);
  QCOMPARE(contentsOf(src), QByteArrayLiteral("moved bytes"));
  QCOMPARE(contentsOf(dst), QByteArrayLiteral("not really encrypted"));
  pass.Move(src, dst, true);
  QVERIFY2(!QFileInfo::exists(src), "the source must be gone after the move");
  QCOMPARE(contentsOf(dst), QByteArrayLiteral("moved bytes"));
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
  if (geteuid() == 0)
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
  pass.init(settingsFor(storeDir.path(), unstartableGpg()));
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
 * @brief The callers check the name they hand over; the path it makes is
 *        another one when that name is the store itself, as ".." typed in
 *        Rename is: with .gpg appended it lies beside the store. Nothing
 *        is moved or copied to a path that is not inside the store.
 */
void tst_imitatepass::aNameThatLeavesTheStoreIsRefused() {
  QTemporaryDir outer;
  QVERIFY(outer.isValid());
  const QString store = outer.filePath(QStringLiteral("store"));
  QVERIFY(QDir().mkpath(store + QStringLiteral("/sub")));
  QVERIFY(populateStore(store, 1));
  const QDir root(store);
  const QString entry = root.filePath(QStringLiteral("entry0.gpg"));
  const QString inner = root.filePath(QStringLiteral("sub/x.gpg"));
  QVERIFY(QFile::copy(entry, inner));
  ImitatePass pass;
  pass.init(settingsFor(store, unstartableGpg()));
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy started(&pass, &ImitatePass::startReencryptPath);
  const auto listing = [&outer] {
    QStringList all;
    QDirIterator it(outer.path(), QDir::AllEntries | QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
      all << it.next();
    }
    all.sort();
    return all;
  };
  const QStringList before = listing();
  const auto refused = [&](const char *title) {
    const bool ok =
        criticalSpy.count() == 1 &&
        criticalSpy.first().at(0).toString() == QLatin1String(title) &&
        criticalSpy.first().at(1).toString().contains(
            QStringLiteral("is not inside the password store"));
    if (!ok) {
      qWarning("%d message(s)%s", int(criticalSpy.count()),
               criticalSpy.isEmpty()
                   ? ""
                   : qPrintable(QStringLiteral(": ") +
                                criticalSpy.first().at(1).toString()));
    }
    criticalSpy.clear();
    return ok;
  };
  // ".." typed in Rename, in a folder of the store's root.
  pass.Move(inner, root.filePath(QStringLiteral("sub/..")), false);
  QVERIFY(refused("Move failed"));
  // The store itself, and "." typed for an entry in the root.
  pass.Move(entry, store, false);
  QVERIFY(refused("Move failed"));
  pass.Move(entry, root.filePath(QStringLiteral(".")), false);
  QVERIFY(refused("Move failed"));
  pass.Copy(entry, store, false);
  QVERIFY(refused("Copy failed"));
  // A path outside it, for an entry and for a folder.
  pass.Move(entry, outer.filePath(QStringLiteral("elsewhere")), false);
  QVERIFY(refused("Move failed"));
  pass.Copy(entry, root.filePath(QStringLiteral("../elsewhere.gpg")), false);
  QVERIFY(refused("Copy failed"));
  pass.Move(root.filePath(QStringLiteral("sub")),
            outer.filePath(QStringLiteral("elsewhere")), false);
  QVERIFY(refused("Move failed"));
  QCOMPARE(listing(), before);
  QCOMPARE(started.count(), 0);

  // Inside the store the same spelling is a name like any other.
  pass.Move(inner, root.filePath(QStringLiteral("sub/../up")), false);
  QCOMPARE(criticalSpy.count(), 0);
  QVERIFY(QFileInfo(root.filePath(QStringLiteral("up.gpg"))).isFile());
  QVERIFY(!QFileInfo::exists(inner));
}

/**
 * @brief A move whose resulting name is a folder already is refused with a
 *        message that says so, and nothing moves: an entry dropped on a
 *        folder that holds a folder named like the entry's file (a drop
 *        hands over that folder plus the file name), the same as a rename,
 *        and a folder moved into a folder that holds one of its name. A
 *        forced move with a folder at either end is refused too. Without
 *        Git these moves failed before as well, on Linux at least, with
 *        "Could not move": this pins the message and that nothing moves.
 *        The destination is the path the item gets, never a folder to put
 *        it in: a folder handed an existing folder is refused like the
 *        rest, and goes into it only when the path names it there. An
 *        entry handed a folder's name becomes an entry of that name beside
 *        the folder.
 */
void tst_imitatepass::moveOntoANameAFolderHasIsRefused() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 2));
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("team/entry0.gpg")));
  QVERIFY(root.mkpath(QStringLiteral("team/private")));
  QVERIFY(root.mkpath(QStringLiteral("private")));
  const QString planted =
      root.filePath(QStringLiteral("team/entry0.gpg/x.gpg"));
  const QString kept = root.filePath(QStringLiteral("private/y.gpg"));
  for (const QString &file : {planted, kept}) {
    QFile f(file);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("someone else's");
  }
  const QString entry = root.filePath(QStringLiteral("entry0.gpg"));
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), unstartableGpg()));
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy started(&pass, &ImitatePass::startReencryptPath);
  const auto refused = [&](const char *what) {
    if (criticalSpy.count() != 1 ||
        criticalSpy.first().at(0).toString() != QStringLiteral("Move failed") ||
        !criticalSpy.first().at(1).toString().startsWith(
            QStringLiteral("A folder named")) ||
        !criticalSpy.first().at(1).toString().contains(
            QStringLiteral("already exists"))) {
      qWarning("%s: %d message(s)%s", what, int(criticalSpy.count()),
               criticalSpy.isEmpty()
                   ? ""
                   : qPrintable(QStringLiteral(": ") +
                                criticalSpy.first().at(1).toString()));
      return false;
    }
    criticalSpy.clear();
    return true;
  };

  // Dropped on the folder (the drop hands over the folder plus the entry's
  // file name), renamed to that name, and forced.
  pass.Move(entry, root.filePath(QStringLiteral("team/entry0.gpg")), false);
  QVERIFY(refused("entry dropped on the folder"));
  pass.Move(entry, root.filePath(QStringLiteral("team/entry0")), false);
  QVERIFY(refused("entry renamed to the name"));
  // Forced: the yes was to an entry replacing an entry.
  const auto forcedRefused = [&](const char *what) {
    const bool ok = criticalSpy.count() == 1 &&
                    criticalSpy.first().at(1).toString().contains(
                        QStringLiteral("Only an entry can replace an entry"));
    if (!ok) {
      qWarning("%s: %d message(s)", what, int(criticalSpy.count()));
    }
    criticalSpy.clear();
    return ok;
  };
  pass.Move(entry, root.filePath(QStringLiteral("team/entry0")), true);
  QVERIFY(refused("forced, a name not taken as such"));
  pass.Move(entry, root.filePath(QStringLiteral("team")), true);
  QVERIFY(forcedRefused("forced onto a folder"));
  pass.Move(entry, root.filePath(QStringLiteral("team/entry0.gpg")), true);
  QVERIFY(forcedRefused("forced onto the folder of its name"));
  pass.Move(root.filePath(QStringLiteral("private")),
            root.filePath(QStringLiteral("elsewhere")), true);
  QVERIFY(forcedRefused("a folder, forced"));
  pass.Copy(entry, root.filePath(QStringLiteral("team")), true);
  QVERIFY(forcedRefused("a copy forced onto a folder"));
  QVERIFY(!QFileInfo::exists(
      root.filePath(QStringLiteral("team/entry0.gpg/entry0.gpg"))));
  QVERIFY(QFileInfo(root.filePath(QStringLiteral("private"))).isDir());
  QVERIFY2(QFileInfo(entry).isFile(), "the entry is where it was");
  QCOMPARE(QDir(root.filePath(QStringLiteral("team/entry0.gpg")))
               .entryList(QDir::AllEntries | QDir::NoDotAndDotDot),
           QStringList{QStringLiteral("x.gpg")});
  QCOMPARE(contentsOf(planted), QByteArrayLiteral("someone else's"));

  // A folder dropped on a folder that holds one of its name: the drop
  // hands over team/private.
  pass.Move(root.filePath(QStringLiteral("private")),
            root.filePath(QStringLiteral("team/private")), false);
  QVERIFY(refused("folder into a folder that holds its name"));
  // Handed the folder alone, that is the name asked for, and it is taken.
  pass.Move(root.filePath(QStringLiteral("private")),
            root.filePath(QStringLiteral("team")), false);
  QVERIFY(refused("folder onto a folder"));
  QVERIFY(QFileInfo(root.filePath(QStringLiteral("private"))).isDir());
  QVERIFY(!QFileInfo::exists(
      root.filePath(QStringLiteral("team/private/private"))));
  // An existing folder is not entered: the folder stays where it was.
  QVERIFY(root.mkpath(QStringLiteral("other")));
  pass.Move(root.filePath(QStringLiteral("other")),
            root.filePath(QStringLiteral("team/private")), false);
  QVERIFY(refused("a folder handed an existing folder"));
  QVERIFY2(QFileInfo(root.filePath(QStringLiteral("other"))).isDir(),
           "the folder is where it was");
  QVERIFY(
      !QFileInfo::exists(root.filePath(QStringLiteral("team/private/other"))));
  // Named inside that folder it is a new name: it moves.
  pass.Move(root.filePath(QStringLiteral("other")),
            root.filePath(QStringLiteral("team/private/other")), false);
  QVERIFY2(criticalSpy.isEmpty(), "into a folder is still a move");
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("other"))));
  QVERIFY(
      QFileInfo(root.filePath(QStringLiteral("team/private/other"))).isDir());
  QCOMPARE(contentsOf(kept), QByteArrayLiteral("someone else's"));
  QVERIFY2(QDir(root.filePath(QStringLiteral("team/private")))
               .entryList(QDir::Files)
               .isEmpty(),
           "nothing of the folder that stayed is in the one of its name");
  // An entry handed the name of a folder: that is the name it gets, beside
  // the folder, and the folder is not entered.
  pass.Move(root.filePath(QStringLiteral("entry1.gpg")),
            root.filePath(QStringLiteral("team")), false);
  QVERIFY2(criticalSpy.isEmpty(), "a name no entry has is free");
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("entry1.gpg"))));
  QVERIFY(QFileInfo(root.filePath(QStringLiteral("team.gpg"))).isFile());
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("team/entry1.gpg"))));
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("team/team.gpg"))));
  QCOMPARE(started.count(), 0);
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
  pass.init(settingsFor(storeDir.path(), unstartableGpg()));
  QSignalSpy criticalSpy(&pass, &Pass::critical);

  // As "Rename password" hands it over: the new name without ".gpg".
  pass.Move(src, root.filePath(QStringLiteral("entry1")), false);
  QVERIFY(QFileInfo::exists(src));
  QVERIFY(QFileInfo::exists(taken));
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(), QStringLiteral("Move failed"));
}

/**
 * @brief A forced move without Git removed the destination entry and then
 *        renamed: when the rename failed, the destination was gone and the
 *        source not moved, and a forced move of an entry onto its own name
 *        deleted it. The destination is now replaced in the one rename.
 */
void tst_imitatepass::aFailedForcedMoveWithoutGitKeepsTheDestination() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  const QString own = root.filePath(QStringLiteral("entry0.gpg"));
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), unstartableGpg()));
  pass.Move(own, own, true);
  QCOMPARE(contentsOf(own), QByteArrayLiteral("not really encrypted"));
#ifndef Q_OS_WIN
  if (geteuid() == 0)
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
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(), QStringLiteral("Move failed"));
#endif
}

/**
 * @brief With git on, Move is `git mv` (with -f when forced) and one commit
 *        naming both entries relative to the store; the interface hears
 *        finishedMove once the commit is done.
 */
void tst_imitatepass::moveWithGitUsesGitMvAndCommits() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a recording fake git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  const QString gitLog = root.filePath("git-argv.log");
  const QString fakeGit = writeRecordingGit(storeDir.path(), gitLog);
  QVERIFY(!fakeGit.isEmpty());
  AppSettings s = settingsFor(storeDir.path(), unstartableGpg());
  s.useGit = true;
  s.gitExecutable = fakeGit;
  ImitatePass pass;
  pass.init(s);
  QSignalSpy moveSpy(&pass, &Pass::finishedMove);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  const QString src = root.filePath(QStringLiteral("entry0.gpg"));
  const QString dst = root.filePath(QStringLiteral("renamed.gpg"));

  pass.Move(src, dst, false);
  QVERIFY2(moveSpy.count() > 0 || moveSpy.wait(5000),
           "finishedMove must follow the commit");
  QCOMPARE(errorSpy.count(), 0);
  QList<QStringList> calls = loggedCalls(gitLog);
  QCOMPARE(calls.size(), 2);
  QCOMPARE(calls.at(0).mid(0, 2),
           (QStringList{QStringLiteral("mv"), QStringLiteral("--")}));
  QCOMPARE(QDir::cleanPath(calls.at(0).at(2)), QDir::cleanPath(src));
  QCOMPARE(QDir::cleanPath(calls.at(0).at(3)), QDir::cleanPath(dst));
  QVERIFY2(calls.at(1).first() == QStringLiteral("commit") &&
               calls.at(1).join(' ').contains(
                   QStringLiteral("Moved for entry0 to renamed using QtPass.")),
           qPrintable(calls.at(1).join(' ')));

  // Forced: git gets -f.
  QFile::remove(gitLog);
  moveSpy.clear();
  pass.Move(src, dst, true);
  QVERIFY2(moveSpy.count() > 0 || moveSpy.wait(5000),
           "finishedMove must follow the forced move's commit");
  calls = loggedCalls(gitLog);
  QCOMPARE(calls.size(), 2);
  QCOMPARE(calls.at(0).mid(0, 3),
           (QStringList{QStringLiteral("mv"), QStringLiteral("-f"),
                        QStringLiteral("--")}));
  QCOMPARE(errorSpy.count(), 0);
#endif
}

/**
 * @brief Copying into a folder that does not exist is refused before any
 *        byte is staged: the copy fails with a dialog that names the missing
 *        folder, nothing is created (the folder is not made on the way) and
 *        no re-encryption starts.
 */
void tst_imitatepass::copyFailsWhenTheDestinationFolderDoesNotExist() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), unstartableGpg()));
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy startSpy(&pass, &ImitatePass::startReencryptPath);
  const QString dst = root.filePath(QStringLiteral("nowhere/new.gpg"));

  pass.Copy(root.filePath(QStringLiteral("entry0.gpg")), dst, false);
  QTest::qWait(200);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(), QStringLiteral("Copy failed"));
  QCOMPARE(criticalSpy.first().at(1).toString(),
           QStringLiteral("The folder %1 does not exist.")
               .arg(QDir::toNativeSeparators(
                   root.filePath(QStringLiteral("nowhere")))));
  QVERIFY2(!QFileInfo::exists(dst),
           "nothing may be created at the destination");
  QVERIFY2(!QFileInfo::exists(root.filePath(QStringLiteral("nowhere"))),
           "the missing folder must not be created");
  QCOMPARE(startSpy.count(), 0);
  QCOMPARE(
      root.entryList({QStringLiteral(".*.tmp")}, QDir::Files | QDir::Hidden)
          .size(),
      0);
}

/**
 * @brief gpg exits 0 without writing a ciphertext: that is not an entry. The
 *        add fails through the failed-operation path with a message that
 *        says so, and nothing appears under the entry's name.
 */
void tst_imitatepass::insertFailsWhenGpgWritesNoCiphertext() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  const QString logPath = root.filePath("gpg-argv.log");
  const QString fakeGpg = writeCustomGpg(
      storeDir.path(), logPath,
      {{QStringLiteral("encrypt"), QStringLiteral("cat >/dev/null")}});
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);

  pass.Insert(QStringLiteral("new"), QStringLiteral("s\n"), false);
  QVERIFY2(errorSpy.count() > 0 || errorSpy.wait(15000),
           "the add must fail through processErrorExit");
  QCOMPARE(insertSpy.count(), 0);
  QVERIFY2(errorSpy.first().at(1).toString().contains(
               QStringLiteral("wrote no ciphertext")),
           qPrintable(errorSpy.first().at(1).toString()));
  QVERIFY2(!QFileInfo::exists(root.filePath(QStringLiteral("new.gpg"))),
           "an empty ciphertext must not become an entry");
  QCOMPARE(
      root.entryList({QStringLiteral(".*.tmp")}, QDir::Files | QDir::Hidden)
          .size(),
      0);
  QCOMPARE(encryptCalls(loggedCalls(logPath)).size(), 1);
#endif
}

/**
 * @brief The entry's folder disappears while gpg runs (deleted by another
 *        client): the ciphertext cannot be staged next to the entry, the add
 *        fails with the reason, and the folder is not recreated.
 */
void tst_imitatepass::insertFailsWhenTheEntryFolderVanishes() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("sub")));
  const QString logPath = root.filePath("gpg-argv.log");
  const QString fakeGpg = writeCustomGpg(
      storeDir.path(), logPath,
      {{QStringLiteral("encrypt"),
        QStringLiteral("cat >/dev/null; rm -rf '%1'; printf 'ciphertext\\n' > "
                       "\"$outfile\"")
            .arg(root.filePath(QStringLiteral("sub")))}});
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);

  pass.Insert(QStringLiteral("sub/new"), QStringLiteral("s\n"), false);
  QVERIFY2(errorSpy.count() > 0 || errorSpy.wait(15000),
           "the add must fail through processErrorExit");
  QCOMPARE(insertSpy.count(), 0);
  QVERIFY2(errorSpy.first().at(1).toString().contains(
               QStringLiteral("Cannot create a temporary file next to")),
           qPrintable(errorSpy.first().at(1).toString()));
  QVERIFY2(!QFileInfo::exists(root.filePath(QStringLiteral("sub"))),
           "the vanished folder must not be recreated");
  QCOMPARE(encryptCalls(loggedCalls(logPath)).size(), 1);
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
  pass.Insert(QStringLiteral("entry"), QStringLiteral("secret\n"), false);
  QVERIFY(insertSpy.count() > 0 || insertSpy.wait(15000));
  const QList<QStringList> enc = encryptCalls(loggedCalls(logPath));
  QCOMPARE(enc.size(), 1);
  QCOMPARE(recipientsOf(enc.first()),
           (QStringList{QStringLiteral("<bob@example.com>"),
                        QStringLiteral("0123456789ABCDEF"),
                        QStringLiteral("@partial.example"),
                        QStringLiteral("<carol@example.com>")}));
#endif
}

/**
 * @brief When the signing key of a list is held by two key blocks, the
 *        refusal the user sees names both and what to do, not only that
 *        the signature is invalid (Henk on #2405, scan finding
 *        ANT-2026-51HP7K09).
 */
void tst_imitatepass::aSigningKeyTwoKeysHoldIsNamedWhenRefused() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  {
    QFile sig(QDir(storeDir.path()).filePath(QStringLiteral(".gpg-id.sig")));
    QVERIFY(sig.open(QIODevice::WriteOnly));
    sig.write("sig");
  }
  const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
  const QString fakeGpg = writeCustomGpg(
      storeDir.path(), logPath,
      {{QStringLiteral("listkeys"),
        QStringLiteral(
            "printf 'pub:u:4096:1:AAAAAAAAAAAAAAAA:1:::u:::scSC:\\nuid:u::::1::"
            "H::Owner <o@example.invalid>:\\npub:u:4096:1:BBBBBBBBBBBBBBBB:1:::"
            "u:::scSC:\\nuid:u::::1::H::Thief <t@example.invalid>:\\n'")}});
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.passSigningKey = kSigner;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  pass.Insert(QDir(storeDir.path()).filePath("entry"),
              QStringLiteral("secret\n"), false);
  QTRY_VERIFY_WITH_TIMEOUT(criticalSpy.count() > 0, 15000);
  const QString message = criticalSpy.first().value(1).toString();
  QVERIFY2(message.contains(QStringLiteral("held by more than one key")) &&
               message.contains(QStringLiteral("Thief")),
           qPrintable(message));
  QVERIFY(encryptCalls(loggedCalls(logPath)).isEmpty());
#endif
}

/**
 * @brief The backup commit's `git add -u` would record conflict markers as
 *        the resolution of any unmerged path, whichever operation left it.
 *        Every porcelain status of an unmerged path stops the run before
 *        anything is staged or encrypted; a staged addition, deletion or
 *        modification, and a line too short to hold a status, do not.
 */
void tst_imitatepass::backupCommitRefusesEveryUnmergedStatus_data() {
  QTest::addColumn<QString>("line");
  QTest::addColumn<bool>("refused");
  QTest::newRow("both modified") << QStringLiteral("UU entry0.gpg") << true;
  QTest::newRow("both added") << QStringLiteral("AA entry0.gpg") << true;
  QTest::newRow("both deleted") << QStringLiteral("DD entry0.gpg") << true;
  QTest::newRow("added by us") << QStringLiteral("AU entry0.gpg") << true;
  QTest::newRow("added by them") << QStringLiteral("UA entry0.gpg") << true;
  QTest::newRow("deleted by us") << QStringLiteral("DU entry0.gpg") << true;
  QTest::newRow("deleted by them") << QStringLiteral("UD entry0.gpg") << true;
  QTest::newRow("staged addition") << QStringLiteral("A  new.gpg") << false;
  QTest::newRow("staged deletion") << QStringLiteral("D  old.gpg") << false;
  QTest::newRow("modified twice") << QStringLiteral("MM entry0.gpg") << false;
  QTest::newRow("deleted in tree") << QStringLiteral(" D old.gpg") << false;
  QTest::newRow("too short") << QStringLiteral("M") << false;
}

void tst_imitatepass::backupCommitRefusesEveryUnmergedStatus() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QFETCH(QString, line);
  QFETCH(bool, refused);
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  // The repository-wide status lists the path; the store's own is clean, so
  // a run that goes on makes no backup commit.
  const QString fakeGit = writeScriptedGit(
      storeDir.path(), gitLog,
      QStringLiteral("  *'--untracked-files=no -- .') ;;\n"
                     "  *'--untracked-files=no') printf '%s\\n' '%1';;")
          .arg(line));
  QVERIFY(!fakeGit.isEmpty());
  Recorder rec;
  QList<QStringList> git;
  int encrypts = 0;
  QVERIFY(runReencryptWithGit(storeDir.path(), fakeGit, rec, &git, &encrypts,
                              false, !refused));
  if (refused) {
    QCOMPARE(encrypts, 0);
    QCOMPARE(rec.criticals.size(), 1);
    QVERIFY2(rec.criticals.first().contains(QStringLiteral("unmerged files")),
             qPrintable(rec.criticals.first()));
    QVERIFY2(std::none_of(git.cbegin(), git.cend(),
                          [](const QStringList &c) {
                            return c.contains(QStringLiteral("add")) ||
                                   c.contains(QStringLiteral("commit"));
                          }),
             "nothing may be staged or committed over a conflict");
    QVERIFY2(!hasPush(git), "an aborted run is not pushed");
  } else {
    QVERIFY2(rec.criticals.isEmpty(), qPrintable(rec.criticals.join(" | ")));
    QCOMPARE(encrypts, 1);
    QVERIFY2(hasPush(git), "a clean run with autoPush on is pushed");
  }
#endif
}

/**
 * @brief The second status, of the store's own folder, decides whether a
 *        backup commit is needed. When git cannot answer it the run stops
 *        with the same dialog as the first, before anything is encrypted.
 */
void tst_imitatepass::reencryptAbortsWhenTheStoreStatusFails() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGit = writeScriptedGit(
      storeDir.path(), gitLog,
      QStringLiteral("  *'--untracked-files=no -- .') exit 128;;"));
  QVERIFY(!fakeGit.isEmpty());
  Recorder rec;
  QList<QStringList> git;
  int encrypts = 0;
  QVERIFY(runReencryptWithGit(storeDir.path(), fakeGit, rec, &git, &encrypts));
  QCOMPARE(encrypts, 0);
  QCOMPARE(rec.criticals.size(), 1);
  QVERIFY2(rec.criticals.first().contains(
               QStringLiteral("Could not inspect git status")),
           qPrintable(rec.criticals.first()));
  QCOMPARE(contentsOf(QDir(storeDir.path()).filePath("entry0.gpg")),
           QByteArrayLiteral("not really encrypted"));
  QVERIFY2(!hasPush(git), "an aborted run is not pushed");
#endif
}

/**
 * @brief A modified store whose changes cannot be staged has no backup to
 *        fall back to: the run stops with a dialog, no commit is attempted
 *        and nothing is encrypted.
 */
void tst_imitatepass::reencryptAbortsWhenTheBackupCannotBeStaged() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGit = writeScriptedGit(
      storeDir.path(), gitLog,
      QStringLiteral("  *'--untracked-files=no -- .') echo ' M entry0.gpg';;\n"
                     "  *' add -u -- .') exit 128;;"));
  QVERIFY(!fakeGit.isEmpty());
  Recorder rec;
  QList<QStringList> git;
  int encrypts = 0;
  QVERIFY(runReencryptWithGit(storeDir.path(), fakeGit, rec, &git, &encrypts));
  QCOMPARE(encrypts, 0);
  QCOMPARE(rec.criticals.size(), 1);
  QVERIFY2(rec.criticals.first().contains(
               QStringLiteral("git backup could not be created")),
           qPrintable(rec.criticals.first()));
  QVERIFY2(std::none_of(git.cbegin(), git.cend(),
                        [](const QStringList &c) {
                          return c.contains(QStringLiteral("commit"));
                        }),
           "no commit may follow a failed add");
  QVERIFY2(!hasPush(git), "an aborted run is not pushed");
#endif
}

/**
 * @brief As pass's git_commit(), a store that sets pass.signcommits gets
 *        signed commits: the backup commit and each entry's re-encryption
 *        commit carry -S, so a commit that cannot be signed fails rather
 *        than going in unsigned.
 */
void tst_imitatepass::signedCommitsSettingSignsEveryCommitOfARun() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGit = writeScriptedGit(
      storeDir.path(), gitLog,
      QStringLiteral("  *' pass.signcommits') echo true;;\n"
                     "  *' status '*) echo ' M entry0.gpg';;"));
  QVERIFY(!fakeGit.isEmpty());
  Recorder rec;
  QList<QStringList> git;
  int encrypts = 0;
  QVERIFY(runReencryptWithGit(storeDir.path(), fakeGit, rec, &git, &encrypts,
                              false, true));
  QVERIFY2(rec.criticals.isEmpty(), qPrintable(rec.criticals.join(" | ")));
  QCOMPARE(encrypts, 1);
  QList<QStringList> commits;
  for (const QStringList &c : std::as_const(git)) {
    if (c.contains(QStringLiteral("commit"))) {
      commits << c;
    }
  }
  QCOMPARE(commits.size(), 2);
  QVERIFY2(commits.first().contains(QStringLiteral("Backup")),
           qPrintable(commits.first().join(' ')));
  QVERIFY2(commits.last().contains(QStringLiteral("Re-encrypt")),
           qPrintable(commits.last().join(' ')));
  for (const QStringList &c : std::as_const(commits)) {
    QCOMPARE(c.value(c.indexOf(QStringLiteral("commit")) + 1),
             QStringLiteral("-S"));
  }
#endif
}

/**
 * @brief After a failed pull, a store whose unmerged files cannot even be
 *        listed may have stopped in a merge: unknown is not clean, so the
 *        run stops with a dialog before the backup commit.
 */
void tst_imitatepass::reencryptAbortsWhenTheUnmergedCheckAfterAPullFails() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGit =
      writeScriptedGit(storeDir.path(), gitLog,
                       QStringLiteral("  *' pull') exit 1;;\n"
                                      "  *' ls-files --unmerged') exit 128;;"));
  QVERIFY(!fakeGit.isEmpty());
  Recorder rec;
  QList<QStringList> git;
  int encrypts = 0;
  QVERIFY(runReencryptWithGit(storeDir.path(), fakeGit, rec, &git, &encrypts,
                              true));
  QCOMPARE(encrypts, 0);
  QCOMPARE(rec.criticals.size(), 1);
  QVERIFY2(rec.criticals.first().contains(
               QStringLiteral("Could not check the store for unmerged files")),
           qPrintable(rec.criticals.first()));
  QVERIFY2(std::none_of(git.cbegin(), git.cend(),
                        [](const QStringList &c) {
                          return c.contains(QStringLiteral("status"));
                        }),
           "no backup commit is attempted after an unknown pull");
  QVERIFY2(!hasPush(git), "an aborted run is not pushed");
#endif
}

/**
 * @brief A failed pull in a store whose branch has no upstream (rev-list
 *        cannot count what is behind) had nothing to merge: the run goes on
 *        with the store as it is, and says so.
 */
void tst_imitatepass::aFailedPullWithoutAnUpstreamStillReencrypts() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGit = writeScriptedGit(
      storeDir.path(), gitLog,
      QStringLiteral("  *' pull') exit 1;;\n"
                     "  *' rev-list --count HEAD..@{upstream}') exit 128;;"));
  QVERIFY(!fakeGit.isEmpty());
  Recorder rec;
  QList<QStringList> git;
  int encrypts = 0;
  QVERIFY(runReencryptWithGit(storeDir.path(), fakeGit, rec, &git, &encrypts,
                              true, true));
  QVERIFY2(rec.criticals.isEmpty(), qPrintable(rec.criticals.join(" | ")));
  QCOMPARE(encrypts, 1);
  QVERIFY2(std::any_of(rec.statusMessages.cbegin(), rec.statusMessages.cend(),
                       [](const QString &m) {
                         return m.contains("Git pull failed") &&
                                m.contains("as it is");
                       }),
           qPrintable(rec.statusMessages.join(" | ")));
  QVERIFY2(std::any_of(git.cbegin(), git.cend(),
                       [](const QStringList &c) {
                         return c.contains(QStringLiteral("rev-list"));
                       }),
           "the run must ask how far behind its upstream the store is");
#endif
}

/**
 * @brief A yes to the question about entries a list member would gain
 *        covers the entries it was given for, no more: the run that follows
 *        re-encrypts those to the list and leaves the other named entry as
 *        it was, without asking about it again.
 */
void tst_imitatepass::aYesReencryptsOnlyTheEntriesAgreedTo() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString store = tmp.path();
  const QString logPath = QDir(store).filePath("gpg-argv.log");
  const QString script = QDir(store).filePath("group-gpg.sh");
  {
    QFile f(script);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
    QTextStream out(&f);
    // Every entry only A reads; the list `grp` encrypts to A and B.
    out << "#!/bin/sh\n"
        << "printf '%s\\n' \"$*\" >> '" << logPath << "'\n"
        << "out=''; prev=''\n"
        << "for a in \"$@\"; do [ \"$prev\" = '--output' ] && out=\"$a\"; "
           "prev=\"$a\"; done\n"
        << "case \"$*\" in\n"
        << "  *--list-only*probe.gpg*) echo '[GNUPG:] ENC_TO AAAAAAAAAAAAAAAA "
           "18 0'; echo '[GNUPG:] ENC_TO BBBBBBBBBBBBBBBB 18 0';;\n"
        << "  *--list-only*) echo '[GNUPG:] ENC_TO AAAAAAAAAAAAAAAA 18 0';;\n"
        << "  *--list-keys) printf 'pub:u:255:22:AAAAAAAAAAAAAAAA:::::::::\\n"
           "fpr:::::::::AAAA111111111111111111111111111111111111:\\n"
           "uid:u::::::::Alice <a@example.org>:\\n"
           "pub:u:255:22:BBBBBBBBBBBBBBBB:::::::::\\n"
           "fpr:::::::::BBBB222222222222222222222222222222222222:\\n"
           "uid:u::::::::Bob <b@example.org>:\\n';;\n"
        << "  -d\\ *) cat >/dev/null; printf 'plaintext\\n';;\n"
        << "  *-eq*) cat >/dev/null; printf 'ciphertext\\n' > \"$out\";;\n"
        << "esac\n"
        << "exit 0\n";
    out.flush();
    f.close();
    QVERIFY(QFile::setPermissions(script, QFile::ReadOwner | QFile::WriteOwner |
                                              QFile::ExeOwner));
  }
  const QString agreed = QDir(store).filePath("agreed.gpg");
  const QString other = QDir(store).filePath("other.gpg");
  {
    QFile list(QDir(store).filePath(".gpg-id"));
    QVERIFY(list.open(QIODevice::WriteOnly));
    QVERIFY(list.write("grp\n") > 0);
    QFile a(agreed);
    QVERIFY(a.open(QIODevice::WriteOnly));
    QVERIFY(a.write("sealed-a") > 0);
    QFile o(other);
    QVERIFY(o.open(QIODevice::WriteOnly));
    QVERIFY(o.write("sealed-o") > 0);
  }
  ImitatePass pass;
  pass.init(settingsFor(store, script));
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy unexpected(&pass, &ImitatePass::unexpectedRecipients);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(store);
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCoreApplication::processEvents();
  QCOMPARE(unexpected.count(), 1);
  QStringList named = unexpected.first().at(1).toStringList();
  named.sort();
  QCOMPARE(named, (QStringList{agreed, other}));

  unexpected.clear();
  endSpy.clear();
  QFile::remove(logPath);
  pass.reencryptAlso(store, {agreed}, settingsFor(store, script));
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCoreApplication::processEvents();
  QCOMPARE(unexpected.count(), 0);
  QVERIFY2(rec.criticals.isEmpty(), qPrintable(rec.criticals.join(" | ")));
  QList<QStringList> entryEncrypts;
  for (const QStringList &call : encryptCalls(loggedCalls(logPath))) {
    if (!call.join(' ').contains(QStringLiteral("probe.gpg"))) {
      entryEncrypts << call;
    }
  }
  QCOMPARE(entryEncrypts.size(), 1);
  QCOMPARE(recipientsOf(entryEncrypts.first()), QStringList{"grp"});
  QCOMPARE(contentsOf(agreed), QByteArrayLiteral("ciphertext\n"));
  QCOMPARE(contentsOf(other), QByteArrayLiteral("sealed-o"));
  QVERIFY2(!rec.statusMessages.isEmpty() &&
               rec.statusMessages.last().contains(
                   QStringLiteral("1 files re-encrypted")),
           qPrintable(rec.statusMessages.join(" | ")));
#endif
}

/**
 * @brief As `pass mv`, what is moved under another folder's list is
 *        encrypted for that list: a single entry and a folder without a list
 *        of its own are re-encrypted, each on its own, and the entries that
 *        were there already are left alone. A rename under the same list
 *        re-encrypts nothing.
 */
void tst_imitatepass::moveIntoAnotherListReencryptsWhatMovedOnly() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("team")));
  QVERIFY(root.mkpath(QStringLiteral("plain")));
  const QList<QPair<QString, QByteArray>> files{
      {QStringLiteral("team/.gpg-id"), "FEDCBA9876543210\n"},
      {QStringLiteral("team/neighbour.gpg"), "neighbour bytes"},
      {QStringLiteral("plain/x.gpg"), "x bytes"}};
  for (const auto &file : files) {
    QFile f(root.filePath(file.first));
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write(file.second) > 0);
  }
  const QString logPath = root.filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy startSpy(&pass, &ImitatePass::startReencryptPath);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);

  pass.Move(root.filePath(QStringLiteral("entry0.gpg")),
            root.filePath(QStringLiteral("team/entry0.gpg")), false);
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QList<QStringList> encrypts = encryptCalls(loggedCalls(logPath));
  QCOMPARE(encrypts.size(), 1);
  QCOMPARE(recipientsOf(encrypts.first()),
           QStringList{QStringLiteral("FEDCBA9876543210")});
  QCOMPARE(contentsOf(root.filePath(QStringLiteral("team/entry0.gpg"))),
           QByteArrayLiteral("ciphertext\n"));
  QCOMPARE(contentsOf(root.filePath(QStringLiteral("team/neighbour.gpg"))),
           QByteArrayLiteral("neighbour bytes"));

  pass.Move(root.filePath(QStringLiteral("plain")),
            root.filePath(QStringLiteral("team/plain")), false);
  QVERIFY(endSpy.count() > 1 || endSpy.wait(15000));
  encrypts = encryptCalls(loggedCalls(logPath));
  QCOMPARE(encrypts.size(), 2);
  QCOMPARE(recipientsOf(encrypts.last()),
           QStringList{QStringLiteral("FEDCBA9876543210")});
  QCOMPARE(contentsOf(root.filePath(QStringLiteral("team/plain/x.gpg"))),
           QByteArrayLiteral("ciphertext\n"));
  QCOMPARE(contentsOf(root.filePath(QStringLiteral("team/neighbour.gpg"))),
           QByteArrayLiteral("neighbour bytes"));

  // A rename under the same list.
  pass.Move(root.filePath(QStringLiteral("team/neighbour.gpg")),
            root.filePath(QStringLiteral("team/renamed")), false);
  QTest::qWait(300);
  QCOMPARE(contentsOf(root.filePath(QStringLiteral("team/renamed.gpg"))),
           QByteArrayLiteral("neighbour bytes"));
  QCOMPARE(startSpy.count(), 2);
  QCOMPARE(encryptCalls(loggedCalls(logPath)).size(), 2);
  QCOMPARE(criticalSpy.count(), 0);
#endif
}

/**
 * @brief A folder that has its own list takes it along wherever it is
 *        moved: its entries keep the recipients they had, so nothing is
 *        re-encrypted.
 */
void tst_imitatepass::aFolderMovedWithItsOwnListIsNotReencrypted() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("team")));
  QVERIFY(root.mkpath(QStringLiteral("archive")));
  for (const auto &file : QList<QPair<QString, QByteArray>>{
           {QStringLiteral("team/.gpg-id"), "FEDCBA9876543210\n"},
           {QStringLiteral("team/x.gpg"), "x bytes"}}) {
    QFile f(root.filePath(file.first));
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write(file.second) > 0);
  }
  const QString logPath = root.filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy startSpy(&pass, &ImitatePass::startReencryptPath);

  pass.Move(root.filePath(QStringLiteral("team")),
            root.filePath(QStringLiteral("archive/team")), false);
  QTest::qWait(300);
  QCOMPARE(contentsOf(root.filePath(QStringLiteral("archive/team/x.gpg"))),
           QByteArrayLiteral("x bytes"));
  QCOMPARE(startSpy.count(), 0);
  QVERIFY(encryptCalls(loggedCalls(logPath)).isEmpty());
  QCOMPARE(criticalSpy.count(), 0);
#endif
}

/**
 * @brief While a folder is being re-encrypted, a move out of it or into it
 *        is refused with a dialog and changes nothing: the worker has
 *        listed its entries and would miss or rewrite what moved. A move
 *        elsewhere in the store goes ahead.
 */
void tst_imitatepass::aMoveIntoTheFolderBeingReencryptedIsRefused() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a blocking fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("team")));
  QVERIFY(root.mkpath(QStringLiteral("other")));
  for (const QString &name :
       {QStringLiteral("team/a.gpg"), QStringLiteral("other/b.gpg")}) {
    QFile f(root.filePath(name));
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write("bytes") > 0);
  }
  QTemporaryDir toolsDir;
  QVERIFY(toolsDir.isValid());
  const QString marker = QDir(toolsDir.path()).filePath("started");
  const QString fakeGpg = writeBlockingGpg(toolsDir.path(), marker, 30);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(root.filePath(QStringLiteral("team")));
  QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(marker), 10000);
  QSignalSpy criticalSpy(&pass, &Pass::critical);

  // Out of the folder being re-encrypted, and into it.
  pass.Move(root.filePath(QStringLiteral("team/a.gpg")),
            root.filePath(QStringLiteral("moved")), false);
  pass.Move(root.filePath(QStringLiteral("other/b.gpg")),
            root.filePath(QStringLiteral("team/b.gpg")), false);
  QCOMPARE(criticalSpy.count(), 2);
  for (const QList<QVariant> &call : std::as_const(criticalSpy)) {
    QCOMPARE(call.at(0).toString(), QStringLiteral("Move not started"));
  }
  QVERIFY(QFileInfo::exists(root.filePath(QStringLiteral("team/a.gpg"))));
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("moved.gpg"))));
  QVERIFY(QFileInfo::exists(root.filePath(QStringLiteral("other/b.gpg"))));
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("team/b.gpg"))));

  // Elsewhere in the store.
  pass.Move(root.filePath(QStringLiteral("other/b.gpg")),
            root.filePath(QStringLiteral("other/c")), false);
  QCOMPARE(criticalSpy.count(), 2);
  QVERIFY(QFileInfo::exists(root.filePath(QStringLiteral("other/c.gpg"))));

  pass.cancelReencryptPath();
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
#endif
}

/**
 * @brief With Git a move settles only once git mv has run. Until then a
 *        second move of the same source, or onto the same destination, is
 *        refused with a dialog instead of being queued behind it.
 */
void tst_imitatepass::aMoveOfAPathStillBeingMovedIsRefused() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a slow fake git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 2));
  const QDir root(storeDir.path());
  const QString gitLog = root.filePath("git-argv.log");
  const QString fakeGit = writeScriptedGit(
      storeDir.path(), gitLog, QStringLiteral("  mv\\ *) sleep 1;;"));
  QVERIFY(!fakeGit.isEmpty());
  AppSettings s = settingsFor(storeDir.path(), unstartableGpg());
  s.useGit = true;
  s.gitExecutable = fakeGit;
  ImitatePass pass;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy moveSpy(&pass, &Pass::finishedMove);

  pass.Move(root.filePath(QStringLiteral("entry0.gpg")),
            root.filePath(QStringLiteral("renamed")), false);
  pass.Move(root.filePath(QStringLiteral("entry0.gpg")),
            root.filePath(QStringLiteral("elsewhere")), false);
  pass.Move(root.filePath(QStringLiteral("entry1.gpg")),
            root.filePath(QStringLiteral("renamed")), false);
  QCOMPARE(criticalSpy.count(), 2);
  for (const QList<QVariant> &call : std::as_const(criticalSpy)) {
    QCOMPARE(call.at(0).toString(), QStringLiteral("Move not started"));
  }
  QVERIFY(moveSpy.count() > 0 || moveSpy.wait(10000));
  QTest::qWait(300);
  QCOMPARE(moveSpy.count(), 1);
  int mvs = 0;
  for (const QStringList &call : loggedCalls(gitLog)) {
    mvs += call.value(0) == QStringLiteral("mv") ? 1 : 0;
  }
  QCOMPARE(mvs, 1);
#endif
}

/**
 * @brief A push asked for while a move is still running through Git waits
 *        for the move: it would otherwise publish the store before the move
 *        is committed. Once the move has settled, the push goes, once.
 */
void tst_imitatepass::aPushAskedForDuringAMoveWaitsForTheMove() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a slow fake git");
#else
  // By hand, and the automatic push that follows an edit.
  for (const bool automatic : {false, true}) {
    QTemporaryDir storeDir;
    QVERIFY(storeDir.isValid());
    QVERIFY(populateStore(storeDir.path(), 1));
    const QDir root(storeDir.path());
    const QString gitLog = root.filePath("git-argv.log");
    const QString fakeGit = writeScriptedGit(
        storeDir.path(), gitLog, QStringLiteral("  mv\\ *) sleep 1;;"));
    QVERIFY(!fakeGit.isEmpty());
    AppSettings s = settingsFor(storeDir.path(), unstartableGpg());
    s.useGit = true;
    s.gitExecutable = fakeGit;
    ImitatePass pass;
    pass.init(s);
    QSignalSpy moveSpy(&pass, &Pass::finishedMove);
    QSignalSpy pushSpy(&pass, &Pass::finishedGitPush);

    pass.Move(root.filePath(QStringLiteral("entry0.gpg")),
              root.filePath(QStringLiteral("renamed")), false);
    if (automatic) {
      pass.GitPushAutomatic();
    } else {
      pass.GitPush();
    }
    QVERIFY(moveSpy.count() > 0 || moveSpy.wait(10000));
    QVERIFY(pushSpy.count() > 0 || pushSpy.wait(5000));
    QTest::qWait(300);
    QStringList subcommands;
    for (const QStringList &call : loggedCalls(gitLog)) {
      subcommands << call.value(0);
    }
    QCOMPARE(subcommands,
             (QStringList{QStringLiteral("mv"), QStringLiteral("commit"),
                          QStringLiteral("push")}));
  }
#endif
}

/**
 * @brief Before an edit is saved, the question names whoever the entry's
 *        list encrypts to and its recipient IDs do not: a subkey counts for
 *        its primary key, a key without a user ID is named by its ID, and a
 *        key gpg encrypts to but does not list still counts. When the entry
 *        already reaches everyone on the list, nothing is asked.
 */
void tst_imitatepass::editReadersNameOnlyWhoWouldGainTheEntry() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  QTemporaryDir stateDir;
  QVERIFY(stateDir.isValid());
  const QDir state(stateDir.path());
  const QString fa = QStringLiteral("AAAA") + QString(36, QLatin1Char('1'));
  const QString fb = QStringLiteral("BBBB") + QString(36, QLatin1Char('2'));
  {
    // Alice has two user IDs and a subkey; B has no user ID; the last key
    // block's own ID field is empty.
    QFile keys(state.filePath(QStringLiteral("keys")));
    QVERIFY(keys.open(QIODevice::WriteOnly));
    QVERIFY(
        keys.write(QStringLiteral("pub:u:255:22:AAAAAAAAAAAAAAAA:::::::::\n"
                                  "fpr:::::::::%1:\n"
                                  "uid:u::::::::Alice <a@example.org>:\n"
                                  "uid:u::::::::Alice Again <a2@example.org>:\n"
                                  "sub:u:255:18:A2A2A2A2A2A2A2A2:::::::::\n"
                                  "fpr:::::::::A2A2%3:\n"
                                  "pub:u:255:22:BBBBBBBBBBBBBBBB:::::::::\n"
                                  "fpr:::::::::%2:\n"
                                  "pub:u:255:22::::::::::\n"
                                  "fpr:::::::::DDDD%3:\n")
                       .arg(fa, fb, QString(36, QLatin1Char('4')))
                       .toUtf8()) > 0);
  }
  const QString fakeGpg = writeReadersGpg(stateDir.path());
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  const QString entryIds = state.filePath(QStringLiteral("entry-ids"));
  const QString probeIds = state.filePath(QStringLiteral("probe-ids"));

  // Read by Alice's subkey; the list reaches Alice, B and a key gpg found
  // for the probe but does not list.
  QVERIFY(writeEncTo(entryIds, {QStringLiteral("A2A2A2A2A2A2A2A2")}));
  QVERIFY(writeEncTo(probeIds, {QStringLiteral("AAAAAAAAAAAAAAAA"),
                                QStringLiteral("BBBBBBBBBBBBBBBB"),
                                QStringLiteral("CCCCCCCCCCCCCCCC")}));
  Pass::EditReaders readers =
      pass.readersAnEditWouldAdd(QStringLiteral("entry0"));
  QCOMPARE(readers.names,
           (QStringList{fb.right(16), QStringLiteral("CCCCCCCCCCCCCCCC")}));
  QVERIFY(!readers.notSavedHere);

  // Read by B only: Alice gains it, named by her first user ID.
  QVERIFY(writeEncTo(entryIds, {QStringLiteral("BBBBBBBBBBBBBBBB")}));
  QVERIFY(writeEncTo(probeIds, {QStringLiteral("AAAAAAAAAAAAAAAA"),
                                QStringLiteral("BBBBBBBBBBBBBBBB")}));
  readers = pass.readersAnEditWouldAdd(QStringLiteral("entry0"));
  QCOMPARE(readers.names,
           QStringList{
               QStringLiteral("Alice <a@example.org> (%1)").arg(fa.right(16))});

  // Read by everyone the list reaches: nothing to ask.
  QVERIFY(writeEncTo(entryIds, {QStringLiteral("AAAAAAAAAAAAAAAA"),
                                QStringLiteral("BBBBBBBBBBBBBBBB")}));
  readers = pass.readersAnEditWouldAdd(QStringLiteral("entry0"));
  QVERIFY2(readers.names.isEmpty(), qPrintable(readers.names.join('|')));
  QVERIFY(!readers.notSavedHere);

  // A keyring that cannot be listed tells no ID's key: none is taken as
  // reading the entry already, and each is named by its ID.
  {
    QFile marker(state.filePath(QStringLiteral("keys-fail")));
    QVERIFY(marker.open(QIODevice::WriteOnly));
  }
  readers = pass.readersAnEditWouldAdd(QStringLiteral("entry0"));
  QCOMPARE(readers.names, (QStringList{QStringLiteral("AAAAAAAAAAAAAAAA"),
                                       QStringLiteral("BBBBBBBBBBBBBBBB")}));
#endif
}

/**
 * @brief The question before an edit is only asked when its answer can be
 *        told: a name that is no entry, a list that cannot be read or names
 *        nobody, a probe gpg refuses or whose recipients it does not say,
 *        and an entry gpg lists no recipients for all ask nothing (Insert()
 *        refuses or carries out the save). An entry whose recipient IDs are
 *        all hidden asks about anyone on the list.
 */
void tst_imitatepass::editReadersAskNothingWhenTheyCannotBeTold() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("folder.gpg")));
  QTemporaryDir stateDir;
  QVERIFY(stateDir.isValid());
  const QDir state(stateDir.path());
  {
    QFile keys(state.filePath(QStringLiteral("keys")));
    QVERIFY(keys.open(QIODevice::WriteOnly));
    QVERIFY(keys.write("pub:u:255:22:AAAAAAAAAAAAAAAA:::::::::\n"
                       "fpr:::::::::AAAA111111111111111111111111111111111111:\n"
                       "uid:u::::::::Alice <a@example.org>:\n") > 0);
  }
  const QString fakeGpg = writeReadersGpg(stateDir.path());
  QVERIFY(!fakeGpg.isEmpty());
  const QString entryIds = state.filePath(QStringLiteral("entry-ids"));
  const QString probeIds = state.filePath(QStringLiteral("probe-ids"));
  const QString probeFails = state.filePath(QStringLiteral("probe-fails"));
  QVERIFY(writeEncTo(entryIds, {QStringLiteral("BBBBBBBBBBBBBBBB")}));
  QVERIFY(writeEncTo(probeIds, {QStringLiteral("AAAAAAAAAAAAAAAA")}));
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  const Pass::EditReaders none;
  const QString entry = QStringLiteral("entry0");
  // The setup asks about Alice, so each case below is the one change.
  QCOMPARE(pass.readersAnEditWouldAdd(entry).names.size(), 1);

  QCOMPARE(pass.readersAnEditWouldAdd(QStringLiteral("new-one")), none);
  QCOMPARE(pass.readersAnEditWouldAdd(QStringLiteral("folder")), none);
  // Without a signing key a pusher could change the list itself: a folder
  // of entries never saved here asks nothing for a new entry either.
  {
    QFile unseen(root.filePath(QStringLiteral("folder.gpg/old.gpg")));
    QVERIFY(unseen.open(QIODevice::WriteOnly));
  }
  QVERIFY(pass.readersANewEntryWouldGet(QStringLiteral("folder.gpg/new"))
              .isEmpty());
  QVERIFY(QFile::remove(root.filePath(QStringLiteral("folder.gpg/old.gpg"))));
  {
    QFile marker(probeFails);
    QVERIFY(marker.open(QIODevice::WriteOnly));
  }
  QCOMPARE(pass.readersAnEditWouldAdd(entry), none);
  QVERIFY(QFile::remove(probeFails));
  QVERIFY(writeEncTo(probeIds, {}));
  QCOMPARE(pass.readersAnEditWouldAdd(entry), none);
  QVERIFY(writeEncTo(probeIds, {QStringLiteral("AAAAAAAAAAAAAAAA")}));
  QVERIFY(writeEncTo(entryIds, {}));
  QCOMPARE(pass.readersAnEditWouldAdd(entry), none);

  // Hidden recipient IDs (throw-keyids): who reads it cannot be told.
  QVERIFY(writeEncTo(entryIds, {QStringLiteral("0000000000000000"),
                                QStringLiteral("0000000000000000")}));
  const Pass::EditReaders hidden = pass.readersAnEditWouldAdd(entry);
  QCOMPARE(hidden.names.size(), 1);
  QVERIFY2(hidden.names.first().contains(QStringLiteral("cannot be told")),
           qPrintable(hidden.names.first()));
  QVERIFY(!hidden.notSavedHere);

  // A list of no recipients, and one too large to read.
  QFile list(root.filePath(QStringLiteral(".gpg-id")));
  QVERIFY(list.open(QIODevice::WriteOnly | QIODevice::Truncate));
  QVERIFY(list.write("\n") > 0);
  list.close();
  QCOMPARE(pass.readersAnEditWouldAdd(entry), none);
  QVERIFY(list.open(QIODevice::WriteOnly | QIODevice::Truncate));
  QVERIFY(list.write(QByteArray(Util::kMaxGpgIdBytes + 1, 'A')) > 0);
  list.close();
  QCOMPARE(pass.readersAnEditWouldAdd(entry), none);
#endif
}

/**
 * @brief A recipient list larger than any list could be is not read whole
 *        to find out: the save is refused, saying why, and gpg is never
 *        started.
 */
void tst_imitatepass::insertRefusesARecipientListTooLargeToRead() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  {
    QFile list(root.filePath(QStringLiteral(".gpg-id")));
    QVERIFY(list.open(QIODevice::WriteOnly | QIODevice::Truncate));
    const QByteArray line("0123456789ABCDEF\n");
    QByteArray big;
    while (big.size() <= Util::kMaxGpgIdBytes)
      big += line;
    QVERIFY(list.write(big) == big.size());
  }
  const QString logPath = root.filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  pass.Insert(QStringLiteral("new"), QStringLiteral("secret\n"), false);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.first().at(0).toString(),
           QStringLiteral("Check .gpg-id file signature!"));
  QVERIFY2(criticalSpy.first().at(1).toString().contains(
               QStringLiteral("cannot be read as a recipient list")),
           qPrintable(criticalSpy.first().at(1).toString()));
  QTest::qWait(200);
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("new.gpg"))));
  QVERIFY2(loggedCalls(logPath).isEmpty(), "gpg must not be started");
#endif
}

/**
 * @brief Saving the recipients a folder already has, with its list already
 *        committed, stages nothing new: no empty commit is attempted (it
 *        would fail and read as a failed change), the entries are still
 *        re-encrypted and the interface hears finishedInit.
 */
void tst_imitatepass::initCommitsNothingWhenTheListIsAlreadyCommitted() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  const QString gpgLog = root.filePath("gpg-argv.log");
  const QString gitLog = root.filePath("git-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), gpgLog);
  // Every git call succeeds: `diff --cached --quiet` says nothing is staged.
  const QString fakeGit = writeRecordingGit(storeDir.path(), gitLog);
  QVERIFY(!fakeGpg.isEmpty() && !fakeGit.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.useGit = true;
  s.addGPGId = true;
  s.gitExecutable = fakeGit;
  pass.init(s);
  QSignalSpy initSpy(&pass, &Pass::finishedInit);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  QSignalSpy criticalSpy(&pass, &Pass::critical);

  pass.Init(root.path() + QLatin1Char('/'),
            {user(QStringLiteral("0123456789ABCDEF"))});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QVERIFY(initSpy.count() > 0 || initSpy.wait(5000));
  QCOMPARE(criticalSpy.count(), 0);
  QCOMPARE(encryptCalls(loggedCalls(gpgLog)).size(), 1);
  const QList<QStringList> git = loggedCalls(gitLog);
  QVERIFY2(std::any_of(git.cbegin(), git.cend(),
                       [](const QStringList &c) {
                         return c.contains(QStringLiteral("diff")) &&
                                c.contains(QStringLiteral("--quiet"));
                       }),
           "git must be asked whether anything is staged");
  QVERIFY2(std::none_of(git.cbegin(), git.cend(),
                        [](const QStringList &c) {
                          return c.contains(QStringLiteral("commit")) &&
                                 c.join(' ').contains(
                                     QStringLiteral(".gpg-id"));
                        }),
           "no commit of an unchanged list");
#endif
}

/**
 * @brief When git cannot say whether the new list is staged (`diff --cached`
 *        fails without a word), the change is treated as not committed: the
 *        entries are still re-encrypted, and the dialog quotes git's exit
 *        code since there is no message to show.
 */
void tst_imitatepass::initNamesGitsExitCodeWhenTheStagedCheckFails() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  const QString gpgLog = root.filePath("gpg-argv.log");
  const QString gitLog = root.filePath("git-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), gpgLog);
  const QString fakeGit = writeScriptedGit(
      storeDir.path(), gitLog,
      QStringLiteral("  *' diff --cached --quiet '*) exit 128;;"));
  QVERIFY(!fakeGpg.isEmpty() && !fakeGit.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.useGit = true;
  s.addGPGId = true;
  s.gitExecutable = fakeGit;
  pass.init(s);
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy errorSpy(&pass, &Pass::processErrorExit);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);

  pass.Init(root.path() + QLatin1Char('/'),
            {user(QStringLiteral("FEDCBA9876543210"))});
  QVERIFY2(errorSpy.count() > 0, "the failed git step must be reported");
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QTest::qWait(200);
  QCoreApplication::processEvents();
  const QList<QStringList> enc = encryptCalls(loggedCalls(gpgLog));
  QCOMPARE(enc.size(), 1);
  QCOMPARE(recipientsOf(enc.first()),
           QStringList{QStringLiteral("FEDCBA9876543210")});
  QCOMPARE(rec.criticals.size(), 1);
  QVERIFY2(rec.criticals.first().contains(
               QStringLiteral("Git exited with code 128.")),
           qPrintable(rec.criticals.first()));
  const QList<QStringList> git = loggedCalls(gitLog);
  QVERIFY2(std::none_of(git.cbegin(), git.cend(),
                        [](const QStringList &c) {
                          return c.contains(QStringLiteral("commit"));
                        }),
           "nothing may be committed after the failed check");
#endif
}

/**
 * @brief A pull can make the folder being re-encrypted a link to somewhere
 *        outside the store. The run checks again after its pull and leaves
 *        it alone with a dialog: recovery and the walk would otherwise
 *        rename and rewrite files beyond the store.
 */
void tst_imitatepass::aFolderAPullTurnsIntoALinkIsLeftAlone() {
#ifdef Q_OS_WIN
  QSKIP("uses symlinks and shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("team")));
  {
    QFile f(root.filePath(QStringLiteral("team/x.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write("x bytes") > 0);
  }
  QTemporaryDir outside;
  QVERIFY(outside.isValid());
  const QString outsideEntry =
      QDir(outside.path()).filePath(QStringLiteral("y.gpg"));
  {
    QFile f(outsideEntry);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write("outside bytes") > 0);
  }
  const QString team = root.filePath(QStringLiteral("team"));
  const QString gpgLog = root.filePath("gpg-argv.log");
  const QString gitLog = root.filePath("git-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), gpgLog);
  const QString fakeGit = writeScriptedGit(
      storeDir.path(), gitLog,
      QStringLiteral("  *' pull') rm -rf '%1' && ln -s '%2' '%1';;")
          .arg(team, outside.path()));
  QVERIFY(!fakeGpg.isEmpty() && !fakeGit.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.useGit = true;
  s.gitExecutable = fakeGit;
  s.autoPull = true;
  s.autoPush = true;
  pass.init(s);
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(team);
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QTest::qWait(300);
  QCoreApplication::processEvents();
  QVERIFY2(QFileInfo(team).isSymLink(), "the pull must have made the link");
  QCOMPARE(rec.criticals.size(), 1);
  QVERIFY2(rec.criticals.first().contains(QStringLiteral("after pulling")),
           qPrintable(rec.criticals.first()));
  QVERIFY(encryptCalls(loggedCalls(gpgLog)).isEmpty());
  QCOMPARE(contentsOf(outsideEntry), QByteArrayLiteral("outside bytes"));
  QVERIFY2(!hasPush(loggedCalls(gitLog)), "an aborted run is not pushed");
#endif
}

/**
 * @brief A store that sets pass.signcommits gets a signed commit for a new
 *        entry too, as pass does, not only for the commits of a run.
 */
void tst_imitatepass::aStoreThatSignsCommitsGetsASignedInsertCommit() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  const QString gpgLog = root.filePath("gpg-argv.log");
  const QString gitLog = root.filePath("git-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), gpgLog);
  const QString fakeGit =
      writeScriptedGit(storeDir.path(), gitLog,
                       QStringLiteral("  *' pass.signcommits') echo true;;"));
  QVERIFY(!fakeGpg.isEmpty() && !fakeGit.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  s.useGit = true;
  s.gitExecutable = fakeGit;
  pass.init(s);
  QSignalSpy insertSpy(&pass, &Pass::finishedInsert);
  pass.Insert(QStringLiteral("new"), QStringLiteral("secret\n"), false);
  QVERIFY(insertSpy.count() > 0 || insertSpy.wait(10000));
  QCOMPARE(contentsOf(root.filePath(QStringLiteral("new.gpg"))),
           QByteArrayLiteral("ciphertext\n"));
  QList<QStringList> commits;
  for (const QStringList &c : loggedCalls(gitLog)) {
    if (c.value(0) == QStringLiteral("commit")) {
      commits << c;
    }
  }
  QCOMPARE(commits.size(), 1);
  QCOMPARE(commits.first().value(1), QStringLiteral("-S"));
  QVERIFY2(commits.first().join(' ').contains(
               QStringLiteral("Add for new using QtPass.")),
           qPrintable(commits.first().join(' ')));
#endif
}

/**
 * @brief With Git off, pulling and pushing do nothing at all; with Git on
 *        but no git executable set, the user is told git was skipped rather
 *        than the queue being handed an empty program. A cancel with no run
 *        in progress changes nothing.
 */
void tst_imitatepass::gitStaysQuietWhenItIsOff() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a recording fake git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QString gitLog = QDir(storeDir.path()).filePath("git-argv.log");
  const QString fakeGit = writeRecordingGit(storeDir.path(), gitLog);
  QVERIFY(!fakeGit.isEmpty());
  AppSettings s = settingsFor(storeDir.path(), unstartableGpg());
  s.gitExecutable = fakeGit;
  ImitatePass pass;
  pass.init(s);
  QSignalSpy statusSpy(&pass, &Pass::statusMsg);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.GitPull();
  pass.GitPull_b(1000);
  pass.GitPush();
  pass.cancelReencryptPath();
  QTest::qWait(300);
  QVERIFY2(!QFileInfo::exists(gitLog), "git must not be started");
  QCOMPARE(statusSpy.count(), 0);
  QCOMPARE(endSpy.count(), 0);

  s.useGit = true;
  s.gitExecutable.clear();
  pass.init(s);
  pass.GitPull();
  pass.GitPush();
  QCOMPARE(statusSpy.count(), 2);
  for (const QList<QVariant> &call : std::as_const(statusSpy)) {
    QVERIFY2(call.at(0).toString().contains(
                 QStringLiteral("Git executable not configured")),
             qPrintable(call.at(0).toString()));
  }

  // A run then works without Git: no backup commit, nothing pushed.
  const QString gpgLog = QDir(storeDir.path()).filePath("gpg-argv.log");
  s.gpgExecutable = writeRecordingGpg(storeDir.path(), gpgLog);
  QVERIFY(!s.gpgExecutable.isEmpty());
  s.autoPush = true;
  pass.init(s);
  statusSpy.clear();
  pass.reencryptPath(storeDir.path());
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCOMPARE(encryptCalls(loggedCalls(gpgLog)).size(), 1);
  for (const QList<QVariant> &call : std::as_const(statusSpy)) {
    QVERIFY2(!call.at(0).toString().contains(QStringLiteral("backup")) &&
                 !call.at(0).toString().contains(QStringLiteral("Updating")),
             qPrintable(call.at(0).toString()));
  }
  QVERIFY2(!QFileInfo::exists(gitLog), "git must not be started");
#endif
}

/**
 * @brief Re-encrypting one path (what a move hands over) takes it only when
 *        it is an entry: a file that is no `.gpg` entry is left alone and
 *        the run reports nothing re-encrypted, while an entry on its own is
 *        re-encrypted without its neighbours.
 */
void tst_imitatepass::reencryptOfOnePathTakesOnlyAnEntry() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 2));
  const QDir root(storeDir.path());
  const QString notes = root.filePath(QStringLiteral("notes.txt"));
  {
    QFile f(notes);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write("plain notes") > 0);
  }
  const QString logPath = root.filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QObject ctx;
  Recorder rec;
  record(pass, ctx, rec);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);

  pass.reencryptPath(notes);
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCoreApplication::processEvents();
  QVERIFY2(!QFileInfo::exists(logPath), "gpg must not be started");
  QCOMPARE(contentsOf(notes), QByteArrayLiteral("plain notes"));
  QVERIFY2(!rec.statusMessages.isEmpty() &&
               rec.statusMessages.last().contains(
                   QStringLiteral("0 files re-encrypted")),
           qPrintable(rec.statusMessages.join(" | ")));

  pass.reencryptPath(root.filePath(QStringLiteral("entry1.gpg")));
  QVERIFY(endSpy.count() > 1 || endSpy.wait(15000));
  QCoreApplication::processEvents();
  QCOMPARE(encryptCalls(loggedCalls(logPath)).size(), 1);
  QCOMPARE(contentsOf(root.filePath(QStringLiteral("entry1.gpg"))),
           QByteArrayLiteral("ciphertext\n"));
  QCOMPARE(contentsOf(root.filePath(QStringLiteral("entry0.gpg"))),
           QByteArrayLiteral("not really encrypted"));
  QVERIFY2(rec.criticals.isEmpty(), qPrintable(rec.criticals.join(" | ")));
#endif
}

/**
 * @brief gpg exiting 0 with no output is not a decryption: an entry that
 *        decrypts to nothing, or a new ciphertext that reads back as
 *        nothing, fails the entry and leaves it as it was.
 */
void tst_imitatepass::reencryptFailsWhenADecryptionGivesNothing() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  // The entry itself (read on stdin), then the new ciphertext (a .tmp).
  for (const QString &decrypt :
       {QStringLiteral("cat >/dev/null"),
        QStringLiteral("case \"$last\" in *.tmp) ;; *) printf "
                       "'plaintext\\n';; esac")}) {
    QTemporaryDir storeDir;
    QVERIFY(storeDir.isValid());
    QVERIFY(populateStore(storeDir.path(), 1));
    const QString logPath = QDir(storeDir.path()).filePath("gpg-argv.log");
    const QString fakeGpg = writeCustomGpg(
        storeDir.path(), logPath, {{QStringLiteral("decrypt"), decrypt}});
    QVERIFY(!fakeGpg.isEmpty());
    QStringList criticals;
    QStringList status;
    QList<QStringList> calls;
    expectSingleFailureLeavesEntryIntact(storeDir.path(), fakeGpg, &criticals,
                                         &status, &calls, logPath);
    if (QTest::currentTestFailed())
      return;
    QCOMPARE(contentsOf(QDir(storeDir.path()).filePath("entry0.gpg")),
             QByteArrayLiteral("not really encrypted"));
  }
#endif
}

/**
 * @brief Only the users ticked in the dialog go into the list: one left
 *        unticked is neither written nor encrypted to.
 */
void tst_imitatepass::initWritesOnlyTheEnabledUsers() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  const QString logPath = root.filePath("gpg-argv.log");
  const QString fakeGpg = writeRecordingGpg(storeDir.path(), logPath);
  QVERIFY(!fakeGpg.isEmpty());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), fakeGpg));
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  UserInfo unticked = user(QStringLiteral("0123456789ABCDEF"));
  unticked.enabled = false;
  pass.Init(root.path() + QLatin1Char('/'),
            {unticked, user(QStringLiteral("FEDCBA9876543210"))});
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCOMPARE(criticalSpy.count(), 0);
  QCOMPARE(contentsOf(root.filePath(".gpg-id")),
           QByteArrayLiteral("FEDCBA9876543210\n"));
  const QList<QStringList> enc = encryptCalls(loggedCalls(logPath));
  QCOMPARE(enc.size(), 1);
  QCOMPARE(recipientsOf(enc.first()),
           QStringList{QStringLiteral("FEDCBA9876543210")});
#endif
}

/**
 * @brief While one run is active another cannot start: asking to re-encrypt
 *        again, or to re-encrypt entries the user agreed to, says a run is
 *        already going, and a copy made meanwhile is placed but left for a
 *        later run instead of being taken into this one.
 */
void tst_imitatepass::aSecondRunWaitsWhileOneIsActive() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a blocking fake gpg");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("team")));
  QVERIFY(root.mkpath(QStringLiteral("other")));
  for (const QString &name :
       {QStringLiteral("team/a.gpg"), QStringLiteral("other/b.gpg")}) {
    QFile f(root.filePath(name));
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write("bytes") > 0);
  }
  QTemporaryDir toolsDir;
  QVERIFY(toolsDir.isValid());
  const QString marker = QDir(toolsDir.path()).filePath("started");
  const QString fakeGpg = writeBlockingGpg(toolsDir.path(), marker, 30);
  QVERIFY(!fakeGpg.isEmpty());
  const AppSettings s = settingsFor(storeDir.path(), fakeGpg);
  ImitatePass pass;
  pass.init(s);
  QSignalSpy startSpy(&pass, &ImitatePass::startReencryptPath);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.reencryptPath(root.filePath(QStringLiteral("team")));
  QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(marker), 10000);
  QSignalSpy statusSpy(&pass, &Pass::statusMsg);
  QSignalSpy criticalSpy(&pass, &Pass::critical);

  pass.reencryptPath(root.path(), s);
  pass.reencryptAlso(root.path(), {root.filePath(QStringLiteral("team/a.gpg"))},
                     s);
  pass.Copy(root.filePath(QStringLiteral("other/b.gpg")),
            root.filePath(QStringLiteral("other/c")), false);
  QCOMPARE(contentsOf(root.filePath(QStringLiteral("other/c.gpg"))),
           QByteArrayLiteral("bytes"));
  QCOMPARE(criticalSpy.count(), 0);
  QCOMPARE(startSpy.count(), 1);
  QCOMPARE(endSpy.count(), 0);
  int alreadyRunning = 0;
  for (const QList<QVariant> &call : std::as_const(statusSpy)) {
    alreadyRunning +=
        call.at(0).toString() ==
                QStringLiteral("A re-encryption is already running")
            ? 1
            : 0;
  }
  QCOMPARE(alreadyRunning, 3);

  pass.cancelReencryptPath();
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
#endif
}

/**
 * @brief Like a delete, a move and a copy are refused while a pull is still
 *        in flight: the pull's conflict, which no call-time check can see
 *        yet, could otherwise swallow the change.
 */
void tst_imitatepass::refusesToMoveOrCopyWhileAPullIsInFlight() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  const QString gitLog = root.filePath("git-argv.log");
  const QString fakeGit = writeScriptedGit(storeDir.path(), gitLog,
                                           QStringLiteral("  pull) sleep 2;;"));
  QVERIFY(!fakeGit.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), unstartableGpg());
  s.useGit = true;
  s.gitExecutable = fakeGit;
  pass.init(s);
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy pullSpy(&pass, &Pass::finishedGitPull);
  pass.GitPull();
  pass.Move(root.filePath(QStringLiteral("entry0.gpg")),
            root.filePath(QStringLiteral("moved")), false);
  pass.Copy(root.filePath(QStringLiteral("entry0.gpg")),
            root.filePath(QStringLiteral("copied")), false);
  QCOMPARE(criticalSpy.count(), 2);
  for (const QList<QVariant> &call : std::as_const(criticalSpy)) {
    QCOMPARE(call.at(0).toString(), QStringLiteral("Update in progress"));
  }
  QVERIFY(QFileInfo::exists(root.filePath(QStringLiteral("entry0.gpg"))));
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("moved.gpg"))));
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("copied.gpg"))));
  QVERIFY(pullSpy.count() > 0 || pullSpy.wait(10000));
#endif
}

/**
 * @brief An entry copied in from outside the store is committed under its
 *        file name alone: a "../.." path or an absolute one would put the
 *        local layout into a commit that autoPush publishes.
 */
void tst_imitatepass::copyFromOutsideTheStoreCommitsOnlyTheName() {
#ifdef Q_OS_WIN
  QSKIP("uses a shell script as a recording fake git");
#else
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 0));
  QTemporaryDir outside;
  QVERIFY(outside.isValid());
  const QString source =
      QDir(outside.path()).filePath(QStringLiteral("imported.gpg"));
  {
    QFile f(source);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write("imported bytes") > 0);
  }
  const QDir root(storeDir.path());
  const QString gitLog = root.filePath("git-argv.log");
  const QString fakeGit = writeRecordingGit(storeDir.path(), gitLog);
  QVERIFY(!fakeGit.isEmpty());
  ImitatePass pass;
  AppSettings s = settingsFor(storeDir.path(), unstartableGpg());
  s.useGit = true;
  s.gitExecutable = fakeGit;
  pass.init(s);
  QSignalSpy copySpy(&pass, &Pass::finishedCopy);
  QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
  pass.Copy(source, root.filePath(QStringLiteral("imported.gpg")), false);
  QVERIFY(copySpy.count() > 0 || copySpy.wait(10000));
  QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
  QCOMPARE(contentsOf(root.filePath(QStringLiteral("imported.gpg"))),
           QByteArrayLiteral("imported bytes"));
  QStringList messages;
  for (const QStringList &c : loggedCalls(gitLog)) {
    if (c.value(0) == QStringLiteral("commit")) {
      messages << c.join(' ');
    }
  }
  QCOMPARE(messages.size(), 1);
  QVERIFY2(messages.first().contains(QStringLiteral(
               "Copied from imported to imported using QtPass.")),
           qPrintable(messages.first()));
  QVERIFY2(!messages.first().contains(outside.path()),
           qPrintable(messages.first()));
#endif
}

/**
 * @brief A leftover temporary the run cannot remove (its folder is read
 *        only) does not stop the run: a temporary is never a source of
 *        truth, so it is only logged, and the entries are re-encrypted.
 */
void tst_imitatepass::recoveryGoesOnPastTemporariesItCannotRemove() {
#ifdef Q_OS_WIN
  QSKIP("uses directory permissions and symlinks");
#else
  if (geteuid() == 0)
    QSKIP("root ignores directory permissions");
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  QVERIFY(root.mkpath(QStringLiteral("locked")));
  const QString stale =
      root.filePath(QStringLiteral("locked/.qtpass-abcdef.tmp"));
  const QString link =
      root.filePath(QStringLiteral("locked/x.gpg.reencrypt.tmp"));
  {
    QFile f(stale);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.write("half") > 0);
    // Flushed first: the buffered write would land after the timestamp.
    QVERIFY(f.flush());
    QVERIFY(f.setFileTime(QDateTime::currentDateTime().addSecs(-7200),
                          QFileDevice::FileModificationTime));
  }
  QVERIFY(QFile::link(root.filePath(QStringLiteral("entry0.gpg")), link));
  const QString locked = root.filePath(QStringLiteral("locked"));
  const auto writable = qScopeGuard([&locked] {
    QFile::setPermissions(locked, QFile::ReadOwner | QFile::WriteOwner |
                                      QFile::ExeOwner);
  });
  QVERIFY(QFile::setPermissions(locked, QFile::ReadOwner | QFile::ExeOwner));
  Recorder rec;
  int encrypts = 0;
  bool aborted = false;
  QVERIFY2(runReencrypt(storeDir.path(), rec, &encrypts, &aborted),
           "re-encryption must finish");
  QVERIFY2(!aborted, qPrintable(rec.criticals.join(" | ")));
  QCOMPARE(encrypts, 1);
  QVERIFY(QFileInfo::exists(stale));
  QVERIFY(QFileInfo(link).isSymLink());
  QCOMPARE(contentsOf(root.filePath(QStringLiteral("entry0.gpg"))),
           QByteArrayLiteral("ciphertext\n"));
#endif
}

/**
 * @brief With pass.signcommits set, the commit of a new recipient list is
 *        signed as well; when git cannot say what the setting is, the
 *        commit goes in as git would make it, unsigned.
 */
void tst_imitatepass::initSignsTheListCommitWhenTheStoreAsks() {
#ifdef Q_OS_WIN
  QSKIP("uses shell scripts as fake gpg and git");
#else
  for (const bool asks : {true, false}) {
    QTemporaryDir storeDir;
    QVERIFY(storeDir.isValid());
    QVERIFY(populateStore(storeDir.path(), 1));
    const QDir root(storeDir.path());
    const QString gpgLog = root.filePath("gpg-argv.log");
    const QString gitLog = root.filePath("git-argv.log");
    const QString fakeGpg = writeRecordingGpg(storeDir.path(), gpgLog);
    const QString fakeGit = writeScriptedGit(
        storeDir.path(), gitLog,
        QStringLiteral("  *' pass.signcommits') %1;;\n"
                       "  *' diff --cached --quiet '*) exit 1;;")
            .arg(asks ? QStringLiteral("echo true")
                      : QStringLiteral("exit 1")));
    QVERIFY(!fakeGpg.isEmpty() && !fakeGit.isEmpty());
    ImitatePass pass;
    AppSettings s = settingsFor(storeDir.path(), fakeGpg);
    s.useGit = true;
    s.addGPGId = true;
    s.gitExecutable = fakeGit;
    pass.init(s);
    QSignalSpy initSpy(&pass, &Pass::finishedInit);
    QSignalSpy endSpy(&pass, &ImitatePass::endReencryptPath);
    pass.Init(root.path() + QLatin1Char('/'),
              {user(QStringLiteral("FEDCBA9876543210"))});
    QVERIFY(endSpy.count() > 0 || endSpy.wait(15000));
    QVERIFY(initSpy.count() > 0 || initSpy.wait(5000));
    QStringList listCommit;
    for (const QStringList &c : loggedCalls(gitLog)) {
      if (c.contains(QStringLiteral("commit")) &&
          c.join(' ').contains(QStringLiteral("Added .gpg-id"))) {
        listCommit = c;
      }
    }
    QVERIFY2(!listCommit.isEmpty(), "the new list must be committed");
    const qsizetype at = listCommit.indexOf(QStringLiteral("commit"));
    QCOMPARE(listCommit.value(at + 1) == QStringLiteral("-S"), asks);
  }
#endif
}

/**
 * @brief A move or copy whose source is gone (removed by a pull, say, while
 *        the menu was open) changes nothing, and each says why: the item is
 *        not there any more.
 */
void tst_imitatepass::moveAndCopyOfAMissingSourceChangeNothing() {
  QTemporaryDir storeDir;
  QVERIFY(storeDir.isValid());
  QVERIFY(populateStore(storeDir.path(), 1));
  const QDir root(storeDir.path());
  ImitatePass pass;
  pass.init(settingsFor(storeDir.path(), unstartableGpg()));
  QSignalSpy criticalSpy(&pass, &Pass::critical);
  QSignalSpy startSpy(&pass, &ImitatePass::startReencryptPath);
  const QString missing = root.filePath(QStringLiteral("gone.gpg"));

  const QString gone = QStringLiteral("%1 is not there any more.")
                           .arg(QDir::toNativeSeparators(missing));

  pass.Move(missing, root.filePath(QStringLiteral("moved")), false);
  QCOMPARE(criticalSpy.count(), 1);
  QCOMPARE(criticalSpy.at(0).at(0).toString(), QStringLiteral("Move failed"));
  QCOMPARE(criticalSpy.at(0).at(1).toString(), gone);
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("moved.gpg"))));
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("moved"))));

  pass.Copy(missing, root.filePath(QStringLiteral("copied")), false);
  QCOMPARE(criticalSpy.count(), 2);
  QCOMPARE(criticalSpy.at(1).at(0).toString(), QStringLiteral("Copy failed"));
  QCOMPARE(criticalSpy.at(1).at(1).toString(), gone);
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("copied.gpg"))));
  QVERIFY(!QFileInfo::exists(root.filePath(QStringLiteral("copied"))));
  QCOMPARE(startSpy.count(), 0);
}

QTEST_MAIN(tst_imitatepass)
#include "tst_imitatepass.moc"
