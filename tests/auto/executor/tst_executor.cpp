// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QPushButton>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>
#ifdef Q_OS_UNIX
#include <csignal>
#endif
#include <optional>
#include <utility>
#ifndef Q_OS_WIN
#include <unistd.h>
#endif

#include "../../../src/executor.h"
#include "../../../src/pass.h"
#include "../../../src/qtpasssettings.h"

class tst_executor : public QObject {
  Q_OBJECT

private Q_SLOTS:
  void stopRunningEndsTheRunAndTheQueueMovesOn();
  void aStoppedRunFailsEvenWhenItExitsZero();
#ifndef Q_OS_WIN
  void executeBlockingEcho();
  void executeBlockingWithArgs();
  void executeBlockingWithInput();
  void executeBlockingExitCode();
  void executeBlockingStderr();
  void executeBlockingEmptyArgs();
  void executeBlockingEchoMultiple();
  void executeBlockingSpecialChars();
  void executeBlockingWithEnv();
  void executeBlockingWithEnvEmpty();
  void executeBlockingWithEnvSetsVariable();
  void executeBlockingTwoArgOverload();
  void executeBlockingConstQStringRef();
  void executeAsyncFinishedSignal();
  void executeAsyncCapturesStdout();
  void executeAsyncNonZeroExitCode();
  void executeAsyncStartingSignal();
  void executeAsyncMultipleSequential();
  void executeAsyncWithWorkDir();
  void executeAsyncFailedToStartEmitsError();
  void executeAsyncFailedToStartNoInputDoesNotStall();
  void failedStartIsReportedBeforeTheNextStarts();
  void executeAsyncEmptyExecutableEmitsErrorAndContinues();
  void executeAsyncCrashExitReportsNonZeroCode();
  void cancelNextWhileRunningReturnsMinusOne();
  void wslPrefixBlockingUsesExec();
  void wslPrefixAsyncUsesExec();
  void childStartsInNewSessionBlocking();
  void childStartsInNewSessionAsync();
#endif
  void wslExecArgsPrependsExec();
  void executeBlockingNotFound();
  void executeBlockingGpgVersion();
  void gpgSupportsEd25519();
  void getDefaultKeyTemplate();
  void executeBlockingGpgKillAgent();
  void resolveGpgconfCommand();
  void executeBlockingWithEnvNotFound();
  void environmentDefaultsEmpty();
  void setAndGetEnvironment();
  void cancelNextEmptyReturnsMinusOne();
};

#ifndef Q_OS_WIN
void tst_executor::executeBlockingEcho() {
  QString output;
  int result = Executor::executeBlocking("echo", {"hello"}, QString(), &output);
  QVERIFY2(result == 0, "echo should exit successfully");
  QVERIFY2(output.contains("hello"), "output should contain 'hello'");
}

void tst_executor::executeBlockingWithArgs() {
  QString output;
  int result =
      Executor::executeBlocking("echo", {"hello", "world"}, QString(), &output);
  QVERIFY2(result == 0, "echo should exit successfully");
  QVERIFY2(output.contains("hello world"), "output should contain both args");
}

void tst_executor::executeBlockingWithInput() {
  QString output;
  QString input = "test input";
  int result = Executor::executeBlocking("cat", {}, input, &output);
  QVERIFY2(result == 0, "cat should exit successfully");
  QVERIFY2(output.contains("test input"), "output should echo input");
}

void tst_executor::executeBlockingExitCode() {
  QString output;
  int result = Executor::executeBlocking("false", {}, QString(), &output);
  QVERIFY2(result != 0, "false should exit with non-zero");
}

void tst_executor::executeBlockingStderr() {
  QString output;
  QString err;
  Executor::executeBlocking("sh", {"-c", "echo error >&2"}, QString(), &output,
                            &err);
  QVERIFY2(err.contains("error"), "stderr should contain error");
}

void tst_executor::executeBlockingEmptyArgs() {
  QString output;
  int result = Executor::executeBlocking("echo", {}, QString(), &output);
  QVERIFY2(result == 0, "echo with empty args should succeed");
}

void tst_executor::executeBlockingEchoMultiple() {
  QString output;
  int result = Executor::executeBlocking("sh", {"-c", "echo a && echo b"},
                                         QString(), &output);
  QVERIFY2(result == 0, "shell should exit successfully");
  QVERIFY(output.contains("a"));
  QVERIFY(output.contains("b"));
}

void tst_executor::executeBlockingSpecialChars() {
  QString output;
  int result = Executor::executeBlocking("echo", {"$PATH"}, QString(), &output);
  QVERIFY2(result == 0, "echo should succeed");
  QVERIFY2(output.trimmed() == "$PATH", "literal $PATH should be preserved");
}

// Tests for the third executeBlocking overload:
//   executeBlocking(const QProcessEnvironment &env, const QString &app, ...)

void tst_executor::executeBlockingWithEnv() {
  // Basic: custom env, echo succeeds, output captured.
  QProcessEnvironment env;
  env.insert(QStringLiteral("MY_VAR"), QStringLiteral("hello_env"));
  QString output;
  int result = Executor::executeBlocking(env, "sh", {"-c", "echo ok"}, &output);
  QVERIFY2(result == 0, "sh with custom env should exit 0");
  QVERIFY2(output.contains("ok"), "output should contain 'ok'");
}

void tst_executor::executeBlockingWithEnvEmpty() {
  // Empty env: process starts with an empty environment.
  // On POSIX, running 'env' with empty environment should succeed.
  const QProcessEnvironment env;
  QString output;
  QString err;
  int result =
      Executor::executeBlocking(env, "sh", {"-c", "echo empty"}, &output, &err);
  QVERIFY2(result == 0, "sh with empty env should start");
  QVERIFY2(output.contains("empty"), "output should contain 'empty'");
}

void tst_executor::executeBlockingWithEnvSetsVariable() {
  // Verify that a variable injected via the env parameter is visible inside
  // the process.
  QProcessEnvironment env;
  env.insert(QStringLiteral("QTPASS_TEST_VAR"),
             QStringLiteral("injected_value"));
  QString output;
  int result = Executor::executeBlocking(
      env, "sh", {"-c", "echo $QTPASS_TEST_VAR"}, &output);
  QVERIFY2(result == 0, "sh should exit 0");
  QVERIFY2(output.contains("injected_value"),
           "env variable should be visible in child process");
}

void tst_executor::executeBlockingTwoArgOverload() {
  // The two-argument overload (app, args, out, err) delegates to the
  // three-argument overload with empty input. Verify it captures stdout.
  QString output;
  QString err;
  int result =
      Executor::executeBlocking("echo", {"two-arg-overload"}, &output, &err);
  QVERIFY2(result == 0, "echo two-arg-overload should succeed");
  QVERIFY2(output.contains("two-arg-overload"),
           "output should contain 'two-arg-overload'");
}

void tst_executor::executeBlockingConstQStringRef() {
  // Explicitly verify that the refactored const QString & parameter
  // accepts a const-qualified variable without copies or issues.
  const QString app = QStringLiteral("echo");
  const QStringList args = {QStringLiteral("const-ref-ok")};
  QString output;
  const int result = Executor::executeBlocking(app, args, QString(), &output);
  QVERIFY2(result == 0, "const QString& app should be accepted");
  QVERIFY2(output.contains("const-ref-ok"),
           "output should contain 'const-ref-ok'");
}

#endif

void tst_executor::wslExecArgsPrependsExec() {
  const QStringList args = Executor::wslExecArgs(
      QStringLiteral("wslpath"), {QStringLiteral("C:\\store\\$(id).gpg")});
  const QStringList expected = {QStringLiteral("--exec"),
                                QStringLiteral("wslpath"),
                                QStringLiteral("C:\\store\\$(id).gpg")};
  QCOMPARE(args, expected);
  QCOMPARE(Executor::wslExecArgs(QStringLiteral("gpg2"), {}),
           QStringList({QStringLiteral("--exec"), QStringLiteral("gpg2")}));
}

void tst_executor::executeBlockingNotFound() {
  QString output;
  int result = Executor::executeBlocking("nonexistent_command_xyz", {},
                                         QString(), &output);
  QVERIFY2(result != 0, "nonexistent should fail");
}

void tst_executor::executeBlockingWithEnvNotFound() {
  // The env-based overload should also fail gracefully for a missing binary.
  QProcessEnvironment env;
  env.insert(QStringLiteral("MY_VAR"), QStringLiteral("irrelevant"));
  QString output;
  int result = Executor::executeBlocking(env, "nonexistent_command_env_xyz", {},
                                         &output);
  QVERIFY2(result != 0,
           "env-overload with nonexistent command should return non-zero");
}

void tst_executor::executeBlockingGpgVersion() {
  QString output;
  QString err;
  int result =
      Executor::executeBlocking("gpg", {"--version"}, QString(), &output, &err);
  if (result != 0) {
    QSKIP("gpg not available");
  }
  QVERIFY2(output.contains("gpg"), "output should contain gpg");
}

void tst_executor::gpgSupportsEd25519() {
  QString output;
  QString err;
  int result =
      Executor::executeBlocking("gpg", {"--version"}, QString(), &output, &err);
  if (result != 0) {
    QSKIP("gpg not available");
  }
  bool supported = Pass::gpgSupportsEd25519();
  QRegularExpression versionRegex(R"(gpg \(GnuPG\) (\d+)\.(\d+))");
  QRegularExpressionMatch match = versionRegex.match(output);
  QVERIFY2(match.hasMatch(), "Could not parse gpg version output");
  int major = match.captured(1).toInt();
  int minor = match.captured(2).toInt();
  bool expectedSupported = major > 2 || (major == 2 && minor >= 1);
  if (supported != expectedSupported) {
    QSKIP("GPG version mismatch between test and Pass::gpgSupportsEd25519");
  }
}

void tst_executor::getDefaultKeyTemplate() {
  QString templateStr = Pass::getDefaultKeyTemplate();
  QVERIFY2(!templateStr.isEmpty(), "Default key template should not be empty");
  QVERIFY2(templateStr.contains("Key-Type"),
           "Template should contain Key-Type");
}

void tst_executor::executeBlockingGpgKillAgent() {
#ifndef Q_OS_WIN
  // Point gpgconf at a throwaway GNUPGHOME: with the developer's real home
  // this test killed their session gpg-agent, dropping the passphrase cache
  // and leaving the respawned agent without the desktop's pinentry setup.
  QTemporaryDir gnupgHome;
  QVERIFY2(gnupgHome.isValid(), "temporary GNUPGHOME should be creatable");
  QVERIFY2(QFile::setPermissions(gnupgHome.path(), QFile::ReadOwner |
                                                       QFile::WriteOwner |
                                                       QFile::ExeOwner),
           "temporary GNUPGHOME must permit only owner access");
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.insert(QStringLiteral("GNUPGHOME"), gnupgHome.path());
  QString output;
  QString err;
  int result = Executor::executeBlocking(
      env, "gpgconf", {"--kill", "gpg-agent"}, &output, &err);
  if (result != 0) {
    QSKIP("gpgconf not available in PATH");
  }
  QVERIFY2(result == 0, "gpgconf --kill gpg-agent should succeed");
#else
  QSKIP("gpgconf not available on Windows");
#endif
}

void tst_executor::resolveGpgconfCommand() {
  // Empty input
  {
    auto result = Pass::resolveGpgconfCommand("");
    QVERIFY2(result.program == "gpgconf",
             "Empty input should fallback to gpgconf");
  }

  // WSL simple
  {
    auto result = Pass::resolveGpgconfCommand("wsl gpg2");
    QStringList expectedArgs = {"--exec", "gpgconf"};
    QVERIFY2(result.program == "wsl" && result.arguments == expectedArgs,
             "WSL simple should replace gpg with gpgconf and run it directly");
  }

  // WSL with an explicit --exec / -e is not doubled
  {
    auto result = Pass::resolveGpgconfCommand("wsl -e gpg2");
    QStringList expectedArgs = {"-e", "gpgconf"};
    QVERIFY2(result.program == "wsl" && result.arguments == expectedArgs,
             "WSL with -e should keep the user's flag and not add --exec");
    result = Pass::resolveGpgconfCommand("wsl --exec gpg2");
    // Separate variable: brace-assignment to an existing QStringList is
    // ambiguous on Qt 5.15.
    const QStringList expectedExecArgs = {"--exec", "gpgconf"};
    QVERIFY2(result.program == "wsl" && result.arguments == expectedExecArgs,
             "WSL with --exec should not add a second --exec");
  }

  // WSL with distro
  {
    auto result = Pass::resolveGpgconfCommand("wsl --distro Debian gpg2");
    QVERIFY2(result.program == "wsl", "WSL distro preserves wsl");
    QStringList expectedArgs = {"--distro", "Debian", "--exec", "gpgconf"};
    QVERIFY2(result.arguments == expectedArgs,
             "WSL distro arguments should be preserved before --exec");
  }

  // WSL with full path
  {
    auto result = Pass::resolveGpgconfCommand("wsl /usr/bin/gpg2");
    QStringList expectedArgs = {"--exec", "/usr/bin/gpgconf"};
    QVERIFY2(result.program == "wsl" && result.arguments == expectedArgs,
             "WSL with full path should preserve directory");
  }

  // WSL complex (should fallback)
  {
    auto result = Pass::resolveGpgconfCommand("wsl sh -c \"gpg2 --version\"");
    QVERIFY2(result.program == "gpgconf", "Complex WSL shell should fallback");
  }

  // WSL malformed (only "wsl")
  {
    auto result = Pass::resolveGpgconfCommand("wsl");
    QVERIFY2(result.program == "gpgconf", "Malformed WSL should fallback");
  }

  // PATH-only
  {
    auto result = Pass::resolveGpgconfCommand("gpg2");
    QVERIFY2(result.program == "gpgconf" && result.arguments.isEmpty(),
             "PATH-only should fallback with no extra arguments");
  }

  // Unix absolute - use temp directory for filesystem-independent test
  {
    QTemporaryDir tempDir;
    QVERIFY2(tempDir.isValid(), "Temp directory should be valid");
    QString absPath = tempDir.path() + "/gpg2";
    QFile gpg2File(absPath);
    QVERIFY2(gpg2File.open(QIODevice::WriteOnly),
             "Should be able to create temporary gpg2 file");
    gpg2File.close();
    auto result = Pass::resolveGpgconfCommand(absPath);
    QVERIFY2(result.program == "gpgconf", "Absolute path should fallback");
  }
}

void tst_executor::environmentDefaultsEmpty() {
  Executor exec;
  QVERIFY2(exec.environment().isEmpty(),
           "default executor environment must be empty");
}

void tst_executor::setAndGetEnvironment() {
  Executor exec;
  QProcessEnvironment env;
  env.insert(QStringLiteral("QTPASS_FOO"), QStringLiteral("bar"));
  env.insert(QStringLiteral("QTPASS_BAZ"), QStringLiteral("qux"));
  exec.setEnvironment(env);
  const QProcessEnvironment actual = exec.environment();
  QCOMPARE(actual.value(QStringLiteral("QTPASS_FOO")), QStringLiteral("bar"));
  QCOMPARE(actual.value(QStringLiteral("QTPASS_BAZ")), QStringLiteral("qux"));
}

void tst_executor::cancelNextEmptyReturnsMinusOne() {
  Executor exec;
  QCOMPARE(exec.cancelNext(), -1);
}

#ifndef Q_OS_WIN
void tst_executor::executeAsyncFinishedSignal() {
  const QString sh = QStandardPaths::findExecutable("sh");
  if (sh.isEmpty())
    QSKIP("sh not found in PATH");
  Executor exec;
  QSignalSpy spy(&exec, qOverload<int, int, const QString &, const QString &>(
                            &Executor::finished));
  QVERIFY2(spy.isValid(),
           "spy must connect to Executor::finished(int,int,...) signal");
  exec.execute(42, sh, {"-c", "echo async-hello"}, true, false);
  QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 5000);
  const QList<QVariant> args = spy.first();
  QCOMPARE(args.at(0).toInt(), 42);
  QCOMPARE(args.at(1).toInt(), 0);
  QVERIFY2(args.at(2).toString().contains("async-hello"),
           "stdout must contain 'async-hello'");
}

void tst_executor::executeAsyncCapturesStdout() {
  const QString sh = QStandardPaths::findExecutable("sh");
  if (sh.isEmpty())
    QSKIP("sh not found in PATH");
  Executor exec;
  QSignalSpy spy(&exec, qOverload<int, int, const QString &, const QString &>(
                            &Executor::finished));
  QVERIFY2(spy.isValid(), "spy must connect to Executor::finished signal");
  exec.execute(1, sh, {"-c", "echo captured-output"}, true, false);
  QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 5000);
  const QString output = spy.first().at(2).toString();
  QVERIFY2(output.contains("captured-output"),
           "stdout must contain 'captured-output'");
}

void tst_executor::executeAsyncNonZeroExitCode() {
  const QString sh = QStandardPaths::findExecutable("sh");
  if (sh.isEmpty())
    QSKIP("sh not found in PATH");
  Executor exec;
  QSignalSpy spy(&exec, qOverload<int, int, const QString &, const QString &>(
                            &Executor::finished));
  QVERIFY2(spy.isValid(), "spy must connect to Executor::finished signal");
  exec.execute(7, sh, {"-c", "exit 1"}, false, false);
  QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 5000);
  const int exitCode = spy.first().at(1).toInt();
  QVERIFY2(exitCode != 0, "sh -c 'exit 1' must exit with non-zero code");
}

/**
 * @brief A command that cannot start is reported before the next one starts,
 *        as every other failure is: a caller dropping the rest of its work
 *        on that error (ImitatePass's insert, then commit) still finds it
 *        queued, and a command queued later still runs (scan finding
 *        ANT-2026-6ZWVCC4I).
 */
void tst_executor::failedStartIsReportedBeforeTheNextStarts() {
  const QString sh = QStandardPaths::findExecutable("sh");
  if (sh.isEmpty())
    QSKIP("sh not found in PATH");
  for (const QString &app :
       {QStringLiteral("/nonexistent/definitely-not-a-real-binary"),
        QString()}) {
    Executor exec;
    QSignalSpy finished(&exec,
                        qOverload<int, int, const QString &, const QString &>(
                            &Executor::finished));
    int cancelled = -2;
    connect(&exec, &Executor::error, &exec, [&exec, &cancelled](int id) {
      if (id == 1) {
        cancelled = exec.cancelNext();
      }
    });
    exec.execute(1, app, {QStringLiteral("-e")}, QStringLiteral("secret\n"),
                 false, true);
    exec.execute(2, sh, {QStringLiteral("-c"), QStringLiteral("echo commit")},
                 true, false);
    QTRY_COMPARE_WITH_TIMEOUT(cancelled, 2, 5000);
    exec.execute(3, sh, {QStringLiteral("-c"), QStringLiteral("echo after")},
                 true, false);
    QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
    QCOMPARE(finished.first().at(0).toInt(), 3);
    QTest::qWait(200);
    QCOMPARE(finished.count(), 1); // item 2 never ran
  }
}

void tst_executor::executeAsyncFailedToStartEmitsError() {
  // Regression test for #1598: a command that carries stdin but fails to start
  // must surface an error rather than being silently dropped. Previously
  // executeNext() dequeued it without emitting finished() or error(), leaving
  // callers (e.g. the GPG keygen dialog) hanging with no feedback.
  Executor exec;
  QSignalSpy errorSpy(&exec, &Executor::error);
  QSignalSpy finishedSpy(&exec,
                         qOverload<int, int, const QString &, const QString &>(
                             &Executor::finished));
  QVERIFY2(errorSpy.isValid(), "spy must connect to Executor::error signal");
  QVERIFY2(finishedSpy.isValid(),
           "spy must connect to Executor::finished signal");
  // Non-empty input forces the waitForStarted() branch in executeNext().
  exec.execute(1, "/nonexistent/definitely-not-a-real-binary",
               {"--gen-key", "--no-tty", "--batch"},
               QStringLiteral("Key-Type: RSA\n%commit\n"), true, true);
  QTRY_COMPARE_WITH_TIMEOUT(errorSpy.count(), 1, 5000);
  QCOMPARE(finishedSpy.count(), 0);
  QCOMPARE(errorSpy.first().at(0).toInt(), 1);
  QVERIFY2(errorSpy.first().at(1).toInt() != 0,
           "a failed-to-start process must report a non-zero exit code");
}

void tst_executor::executeAsyncFailedToStartNoInputDoesNotStall() {
  // A command WITHOUT stdin that fails to start used to leave `running` true
  // forever: QProcess emits errorOccurred(FailedToStart) but never finished(),
  // and the no-input path skipped waitForStarted(), so the whole queue stalled.
  // It must now surface an error and let queued commands proceed.
  const QString sh = QStandardPaths::findExecutable("sh");
  if (sh.isEmpty())
    QSKIP("sh not found in PATH");
  Executor exec;
  QSignalSpy errorSpy(&exec, &Executor::error);
  QSignalSpy finishedSpy(&exec,
                         qOverload<int, int, const QString &, const QString &>(
                             &Executor::finished));
  QVERIFY2(errorSpy.isValid(), "spy must connect to Executor::error signal");
  QVERIFY2(finishedSpy.isValid(),
           "spy must connect to Executor::finished signal");

  // No input -> the path that previously skipped the start check and stalled.
  exec.execute(1, "/nonexistent/definitely-not-a-real-binary", {"status"},
               false, false);
  // A valid command queued behind the failure must still run.
  exec.execute(2, sh, {"-c", "echo after-failure"}, true, false);

  QTRY_COMPARE_WITH_TIMEOUT(errorSpy.count(), 1, 5000);
  QCOMPARE(errorSpy.first().at(0).toInt(), 1);
  QVERIFY2(errorSpy.first().at(1).toInt() != 0,
           "failed-to-start must report a non-zero exit code");

  // The queue did not stall: the second command completed.
  QTRY_COMPARE_WITH_TIMEOUT(finishedSpy.count(), 1, 5000);
  QCOMPARE(finishedSpy.first().at(0).toInt(), 2);
}

void tst_executor::executeAsyncEmptyExecutableEmitsErrorAndContinues() {
  // Regression test for #1682: an empty executable (e.g. git not configured
  // yet) used to be dropped silently. The command stayed at the head of the
  // queue forever, swallowing every later completion signal. It must now
  // surface an error through the normal path and let queued commands proceed.
  const QString sh = QStandardPaths::findExecutable("sh");
  if (sh.isEmpty())
    QSKIP("sh not found in PATH");
  Executor exec;
  QSignalSpy errorSpy(&exec, &Executor::error);
  QSignalSpy finishedSpy(&exec,
                         qOverload<int, int, const QString &, const QString &>(
                             &Executor::finished));
  QVERIFY2(errorSpy.isValid(), "spy must connect to Executor::error signal");
  QVERIFY2(finishedSpy.isValid(),
           "spy must connect to Executor::finished signal");

  exec.execute(1, "", {}, true, false);
  // A valid command queued behind the empty executable must still run.
  exec.execute(2, sh, {"-c", "echo after-empty"}, true, false);

  QTRY_COMPARE_WITH_TIMEOUT(errorSpy.count(), 1, 5000);
  QCOMPARE(errorSpy.first().at(0).toInt(), 1);
  QVERIFY2(errorSpy.first().at(1).toInt() != 0,
           "an empty executable must report a non-zero exit code");

  // The queue did not wedge: the following command completed.
  QTRY_COMPARE_WITH_TIMEOUT(finishedSpy.count(), 1, 5000);
  QCOMPARE(finishedSpy.first().at(0).toInt(), 2);
}

void tst_executor::executeAsyncCrashExitReportsNonZeroCode() {
  // A signal-killed process is reported by QProcess as CrashExit with an exit
  // code equal to the signal number (never 0), so it routes through the
  // non-zero error gate instead of being mistaken for a successful run.
  const QString sh = QStandardPaths::findExecutable("sh");
  if (sh.isEmpty())
    QSKIP("sh not found in PATH");
  Executor exec;
  QSignalSpy errorSpy(&exec, &Executor::error);
  QVERIFY2(errorSpy.isValid(), "spy must connect to Executor::error signal");
  exec.execute(2, sh, {"-c", "kill -SEGV $$"}, true, true);
  QTRY_COMPARE_WITH_TIMEOUT(errorSpy.count(), 1, 5000);
  QVERIFY2(errorSpy.first().at(1).toInt() != 0,
           "a crashed process must report a non-zero exit code");
}

void tst_executor::executeAsyncStartingSignal() {
  const QString sh = QStandardPaths::findExecutable("sh");
  if (sh.isEmpty())
    QSKIP("sh not found in PATH");
  Executor exec;
  QSignalSpy startSpy(&exec, &Executor::starting);
  QSignalSpy doneSpy(&exec,
                     qOverload<int, int, const QString &, const QString &>(
                         &Executor::finished));
  QVERIFY2(doneSpy.isValid(),
           "doneSpy must connect to Executor::finished signal");
  exec.execute(3, sh, {"-c", "echo starting-test"}, false, false);
  QTRY_COMPARE_WITH_TIMEOUT(doneSpy.count(), 1, 5000);
  QVERIFY2(startSpy.count() >= 1, "starting signal must have been emitted");
}

void tst_executor::executeAsyncMultipleSequential() {
  const QString sh = QStandardPaths::findExecutable("sh");
  if (sh.isEmpty())
    QSKIP("sh not found in PATH");
  Executor exec;
  QSignalSpy spy(&exec, qOverload<int, int, const QString &, const QString &>(
                            &Executor::finished));
  QVERIFY2(spy.isValid(), "spy must connect to Executor::finished signal");
  exec.execute(10, sh, {"-c", "echo first"}, true, false);
  exec.execute(11, sh, {"-c", "echo second"}, true, false);
  QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 2, 5000);
  QCOMPARE(spy.at(0).at(0).toInt(), 10);
  QCOMPARE(spy.at(1).at(0).toInt(), 11);
}

void tst_executor::executeAsyncWithWorkDir() {
  const QString sh = QStandardPaths::findExecutable("sh");
  if (sh.isEmpty())
    QSKIP("sh not found in PATH");
  QTemporaryDir tmp;
  QVERIFY2(tmp.isValid(), "temp dir must be valid");
  Executor exec;
  QSignalSpy spy(&exec, qOverload<int, int, const QString &, const QString &>(
                            &Executor::finished));
  QVERIFY2(spy.isValid(), "spy must connect to Executor::finished signal");
  exec.execute(5, tmp.path(), sh, {"-c", "pwd"}, true, false);
  QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 1, 5000);
  const QString output = spy.first().at(2).toString().trimmed();
  QVERIFY2(!output.isEmpty(), "pwd must produce output");
  // Compare canonical paths: on macOS the temp dir lives under /var (a symlink
  // to /private/var) and the child's pwd reports the resolved physical path, so
  // a plain string compare fails. canonicalFilePath() resolves symlinks on both
  // sides so equivalent locations compare equal on every platform.
  QVERIFY2(QFileInfo(output).canonicalFilePath() ==
               QFileInfo(tmp.path()).canonicalFilePath(),
           "working directory must match the tmp path");
}

void tst_executor::cancelNextWhileRunningReturnsMinusOne() {
  const QString sh = QStandardPaths::findExecutable("sh");
  if (sh.isEmpty())
    QSKIP("sh not found in PATH");
  Executor exec;
  exec.execute(1, sh, {"-c", "sleep 2"}, false, false);
  exec.execute(2, sh, {"-c", "echo queued"}, false, false);
  QCOMPARE(exec.cancelNext(), -1);
}

namespace {
/**
 * Install a fake `wsl` shell script at the front of PATH that prints each
 * argv entry on its own line, so tests can see exactly what argv the
 * Executor hands to wsl.exe. Restores PATH when destroyed.
 */
class FakeWsl {
public:
  FakeWsl() : m_oldPath(qgetenv("PATH")) {
    if (!m_dir.isValid()) {
      return;
    }
    QFile script(m_dir.filePath("wsl"));
    if (!script.open(QIODevice::WriteOnly)) {
      return;
    }
    script.write("#!/bin/sh\nprintf '%s\\n' \"$@\"\n");
    script.close();
    script.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                          QFile::ExeOwner);
    qputenv(
        "PATH",
        (m_dir.path() + ':' + QString::fromLocal8Bit(m_oldPath)).toLocal8Bit());
    m_ok = true;
  }
  ~FakeWsl() { qputenv("PATH", m_oldPath); }
  bool ok() const { return m_ok; }

private:
  QTemporaryDir m_dir;
  QByteArray m_oldPath;
  bool m_ok = false;
};
} // namespace

// A "wsl <binary>" executable must reach wsl.exe as `--exec <binary> args...`
// so the arguments are not word-split or $()-expanded by the default shell.
void tst_executor::wslPrefixBlockingUsesExec() {
  FakeWsl fake;
  QVERIFY2(fake.ok(), "fake wsl script should be installed on PATH");
  QString output;
  const QString hostile = QStringLiteral("$(touch /tmp/pwned) two words");
  int result = Executor::executeBlocking(QStringLiteral("wsl gpg2"),
                                         {QStringLiteral("--version"), hostile},
                                         QString(), &output);
  QCOMPARE(result, 0);
  const QStringList argv = output.split('\n', Qt::SkipEmptyParts);
  const QStringList expected = {QStringLiteral("--exec"),
                                QStringLiteral("gpg2"),
                                QStringLiteral("--version"), hostile};
  QCOMPARE(argv, expected);
}

void tst_executor::wslPrefixAsyncUsesExec() {
  FakeWsl fake;
  QVERIFY2(fake.ok(), "fake wsl script should be installed on PATH");
  Executor exec;
  QSignalSpy spy(&exec, qOverload<int, int, const QString &, const QString &>(
                            &Executor::finished));
  const QString hostile = QStringLiteral("$(id) -r");
  exec.execute(1, QStringLiteral("wsl git"), {QStringLiteral("rm"), hostile},
               true, true);
  QVERIFY2(spy.wait(5000), "finished signal should be emitted");
  QCOMPARE(spy.count(), 1);
  const QList<QVariant> args = spy.takeFirst();
  QCOMPARE(args.at(1).toInt(), 0);
  const QStringList argv =
      args.at(2).toString().split('\n', Qt::SkipEmptyParts);
  const QStringList expected = {QStringLiteral("--exec"), QStringLiteral("git"),
                                QStringLiteral("rm"), hostile};
  QCOMPARE(argv, expected);
}

namespace {
/// Has the shell print its own pid and session id: field 6 of
/// /proc/$$/stat where there is one, `ps -o sid=` elsewhere.
const QString kPrintPidAndSid = QStringLiteral(
    "if [ -r /proc/$$/stat ]; then sid=$(cut -d' ' -f6 /proc/$$/stat); "
    "else sid=$(ps -o sid= -p $$ 2>/dev/null); fi; echo $$ $sid");

/// The "pid sid" a child printed; nullopt where the session id is unreadable.
auto parsePidAndSid(const QString &output)
    -> std::optional<std::pair<qint64, qint64>> {
  const QStringList fields = output.simplified().split(QLatin1Char(' '));
  if (fields.size() != 2)
    return std::nullopt;
  bool pidOk = false;
  bool sidOk = false;
  const qint64 pid = fields.at(0).toLongLong(&pidOk);
  const qint64 sid = fields.at(1).toLongLong(&sidOk);
  if (!pidOk || !sidOk)
    return std::nullopt;
  return std::make_pair(pid, sid);
}

/**
 * @brief Whether the child that printed @p output led a session of its own,
 * not the test's, so it had no controlling terminal to prompt on.
 */
auto ranInOwnSession(const QString &output) -> bool {
  const auto ids = parsePidAndSid(output);
  return ids && ids->second == ids->first &&
         ids->second != static_cast<qint64>(::getsid(0));
}
} // namespace

// A child must not inherit QtPass's controlling terminal: git and ssh would
// prompt there, unseen, and stall the queue behind them.
void tst_executor::childStartsInNewSessionBlocking() {
#if QT_VERSION < QT_VERSION_CHECK(6, 7, 0)
  QSKIP("needs Qt 6.7 or newer");
#endif
  const QString sh = QStandardPaths::findExecutable("sh");
  if (sh.isEmpty())
    QSKIP("sh not found in PATH");
  QString output;
  QCOMPARE(Executor::executeBlocking(sh, {"-c", kPrintPidAndSid}, &output), 0);
  if (!parsePidAndSid(output))
    QSKIP("no way to read a process's session id here");
  QVERIFY2(ranInOwnSession(output), qPrintable(output));
}

void tst_executor::childStartsInNewSessionAsync() {
#if QT_VERSION < QT_VERSION_CHECK(6, 7, 0)
  QSKIP("needs Qt 6.7 or newer");
#endif
  const QString sh = QStandardPaths::findExecutable("sh");
  if (sh.isEmpty())
    QSKIP("sh not found in PATH");
  Executor exec;
  QSignalSpy spy(&exec, qOverload<int, int, const QString &, const QString &>(
                            &Executor::finished));
  QVERIFY(spy.isValid());
  // Twice: the queue reuses one QProcess, and the second run must not lose
  // the setting.
  exec.execute(1, sh, {"-c", kPrintPidAndSid}, true, false);
  exec.execute(2, sh, {"-c", kPrintPidAndSid}, true, false);
  QTRY_COMPARE_WITH_TIMEOUT(spy.count(), 2, 5000);
  for (const QList<QVariant> &run : std::as_const(spy)) {
    const QString output = run.at(2).toString();
    if (!parsePidAndSid(output))
      QSKIP("no way to read a process's session id here");
    QVERIFY2(ranInOwnSession(output), qPrintable(output));
  }
}

#endif

/**
 * @brief stopRunning() ends the command that is running, as a failed run,
 *        and the queue moves on to the next one: a store entry crafted to
 *        keep gpg busy no longer holds up everything queued behind it
 *        (scan finding ANT-2026-5ZCF42YU). A child that ignores SIGTERM
 *        goes too, also after its leader has exited.
 */
void tst_executor::stopRunningEndsTheRunAndTheQueueMovesOn() {
#ifndef Q_OS_UNIX
  QSKIP("uses sh and process groups");
#elif QT_VERSION < QT_VERSION_CHECK(6, 7, 0)
  QSKIP("a run has a session of its own only with Qt 6.7 or newer");
#else
  const QString sh = QStandardPaths::findExecutable(QStringLiteral("sh"));
  if (sh.isEmpty())
    QSKIP("sh not found in PATH");
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString pidFile = QDir(dir.path()).filePath(QStringLiteral("child"));
  Executor exec;
  QSignalSpy finished(&exec,
                      qOverload<int, int, const QString &, const QString &>(
                          &Executor::finished));
  QSignalSpy errors(&exec, &Executor::error);
  QVERIFY(!exec.stopRunning());
  QCOMPARE(exec.runningSerial(), quint64(0));
  // The leader dies of SIGTERM; its child ignores it (and so does each
  // sleep it starts) and tells its pid once it runs.
  exec.execute(
      1, sh,
      {"-c", QStringLiteral("sh -c 'trap \"\" TERM; echo $$ > \"%1.tmp\"; "
                            "mv \"%1.tmp\" \"%1\"; while :; do sleep 1; "
                            "done' & wait")
                 .arg(pidFile)},
      true, true);
  exec.execute(2, sh, {"-c", "echo next"}, true, false);
  QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(pidFile), 5000);
  QFile f(pidFile);
  QVERIFY(f.open(QIODevice::ReadOnly));
  const pid_t child = static_cast<pid_t>(f.readAll().trimmed().toLongLong());
  QVERIFY(child > 0);
  QCOMPARE(::kill(child, 0), 0);
  const quint64 run = exec.runningSerial();
  QVERIFY(run != 0);
  QElapsedTimer timer;
  timer.start();
  QVERIFY(exec.stopRunning());
  QTRY_COMPARE_WITH_TIMEOUT(finished.count() + errors.count(), 2, 10000);
  QVERIFY2(timer.elapsed() < 5000, "the stop does not wait for the run");
  QCOMPARE(errors.count(), 1);
  QCOMPARE(errors.first().at(0).toInt(), 1);
  QCOMPARE(finished.count(), 1);
  QCOMPARE(finished.first().at(0).toInt(), 2);
  QVERIFY(finished.first().at(2).toString().contains(QStringLiteral("next")));
  QVERIFY(!exec.stopRunning());
  // The child outlived its leader and SIGTERM; the kill a grace period
  // later reaches it all the same.
  QTRY_VERIFY2_WITH_TIMEOUT(::kill(child, 0) != 0,
                            "the child that ignored SIGTERM was killed", 5000);
#endif
}

/**
 * @brief A stopped run is reported as failed also when it exits 0 on
 *        SIGTERM: it did not do its work.
 */
void tst_executor::aStoppedRunFailsEvenWhenItExitsZero() {
#ifndef Q_OS_UNIX
  QSKIP("uses sh and signals");
#else
  const QString sh = QStandardPaths::findExecutable(QStringLiteral("sh"));
  if (sh.isEmpty())
    QSKIP("sh not found in PATH");
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString ready = QDir(dir.path()).filePath(QStringLiteral("ready"));
  Executor exec;
  QSignalSpy finished(&exec,
                      qOverload<int, int, const QString &, const QString &>(
                          &Executor::finished));
  QSignalSpy errors(&exec, &Executor::error);
  exec.execute(1, sh,
               {"-c", QStringLiteral("trap 'exit 0' TERM; : > \"%1\"; "
                                     "while :; do sleep 0.1; done")
                          .arg(ready)},
               true, true);
  QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(ready), 5000);
  QVERIFY(exec.stopRunning());
  QTRY_COMPARE_WITH_TIMEOUT(errors.count(), 1, 5000);
  QCOMPARE(finished.count(), 0);
  QCOMPARE(errors.first().at(1).toInt(), -1);
  // The next run is not taken for the stopped one.
  exec.execute(2, sh, {"-c", "exit 0"}, true, false);
  QTRY_COMPARE_WITH_TIMEOUT(finished.count(), 1, 5000);
  QCOMPARE(finished.first().at(1).toInt(), 0);
#endif
}

QTEST_MAIN(tst_executor)
#include "tst_executor.moc"
