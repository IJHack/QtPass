// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include "executor.h"
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QFileInfo>
#include <QScopeGuard>
#include <QStringDecoder>
#include <QThread>
#include <QTimer>
#include <algorithm>
#include <climits>
#include <utility>

#include "qtpasslogging.h"

#ifdef Q_OS_UNIX
#include <csignal>
#include <sys/stat.h>
#endif

namespace {
/// Executor::setChildUmask(); negative for none.
std::atomic_int g_childUmask{-1};
/// How often a cancellable blocking run re-checks its cancel flag.
constexpr int kBlockingCancelPollMs = 100;
/// Grace between terminate() and kill() once a blocking run is cancelled;
/// gpg and git exit on SIGTERM well within this.
constexpr int kBlockingKillGraceMs = 1000;

/**
 * @brief Bytes of stdout @p process holds, whichever channel it reads.
 *        bytesAvailable() counts the selected read channel only, so with
 *        stderr selected a stdout of any length would pass the limit.
 * @param process The process.
 * @return The stdout bytes not read yet.
 */
auto stdoutBytes(QProcess &process) -> qint64 {
  const QProcess::ProcessChannel selected = process.readChannel();
  if (selected == QProcess::StandardOutput) {
    return process.bytesAvailable();
  }
  process.setReadChannel(QProcess::StandardOutput);
  const qint64 bytes = process.bytesAvailable();
  process.setReadChannel(selected);
  return bytes;
}
} // namespace

Executor::Executor(QObject *parent) : QObject(parent) {
  connect(&m_process, &QProcess::finished, this, &Executor::onProcessFinished);
  connect(&m_process, &QProcess::started, this, &Executor::starting);
  // Read as it arrives, so what QProcess buffers stays small: stderr into
  // the cap, stdout nobody asked for into nothing.
  connect(&m_process, &QProcess::readyReadStandardError, this,
          [this]() { m_stderr.append(m_process.readAllStandardError()); });
  connect(&m_process, &QProcess::readyReadStandardOutput, this, [this]() {
    if (m_discardStdout) {
      m_process.readAllStandardOutput();
    } else if (stdoutBytes(m_process) > kMaxStdoutBytes) {
      dropOverlongStdout();
    }
  });
}

namespace {

/**
 * @brief Length of a UTF-8 sequence from its lead byte.
 * @param lead The first byte.
 * @return 1 to 4, or 0 for a continuation byte.
 */
auto utf8SequenceLength(unsigned char lead) -> int {
  if (lead < 0x80) {
    return 1;
  }
  if ((lead & 0xC0) == 0x80) {
    return 0;
  }
  if ((lead & 0xE0) == 0xC0) {
    return 2;
  }
  if ((lead & 0xF0) == 0xE0) {
    return 3;
  }
  return 4;
}

} // namespace

void Executor::CappedOutput::countStatus(const QByteArray &line) {
  static const QByteArray prefix = QByteArrayLiteral("[GNUPG:] ");
  if (!line.startsWith(prefix)) {
    return;
  }
  QByteArray keyword = line.mid(prefix.size());
  keyword.truncate(keyword.indexOf(' ') < 0 ? keyword.size()
                                            : keyword.indexOf(' '));
  if (keyword.endsWith('\r')) {
    keyword.chop(1);
  }
  const QString key = QString::fromLatin1(keyword);
  if (m_status.contains(key) || m_status.size() < kMaxStatusKeywords) {
    ++m_status[key];
  }
}

void Executor::CappedOutput::append(const QByteArray &chunk) {
  // Status records, whole lines at a time, before the text is cut.
  qsizetype start = 0;
  for (qsizetype end = chunk.indexOf('\n'); end >= 0;
       start = end + 1, end = chunk.indexOf('\n', start)) {
    if (!m_lineTooLong &&
        m_line.size() + (end - start) <= kMaxStatusLineBytes) {
      m_line.append(chunk.constData() + start, end - start);
      countStatus(m_line);
    }
    m_line.clear();
    m_lineTooLong = false;
  }
  if (!m_lineTooLong) {
    if (m_line.size() + (chunk.size() - start) > kMaxStatusLineBytes) {
      m_line.clear();
      m_lineTooLong = true;
    } else {
      m_line.append(chunk.constData() + start, chunk.size() - start);
    }
  }

  constexpr qsizetype half = kMaxStderrBytes / 2;
  qsizetype from = 0;
  if (m_head.size() < half) {
    from = qMin(half - m_head.size(), chunk.size());
    m_head.append(chunk.constData(), from);
  }
  if (from == chunk.size()) {
    return;
  }
  m_tail.append(chunk.constData() + from, chunk.size() - from);
  if (m_tail.size() > half) {
    const qsizetype excess = m_tail.size() - half;
    m_dropped += excess;
    m_tail.remove(0, excess);
  }
}

// When bytes were left out, the head may end and the tail begin in the
// middle of a character: both are cut back to whole ones, so the text
// still decodes as UTF-8 rather than falling back to another encoding.
auto Executor::CappedOutput::take() -> QByteArray {
  QByteArray all;
  if (m_dropped == 0) {
    all = m_head + m_tail;
  } else {
    QByteArray head = m_head;
    qsizetype chopped = 0;
    for (qsizetype back = 1; back <= qMin<qsizetype>(4, head.size()); ++back) {
      const int length = utf8SequenceLength(
          static_cast<unsigned char>(head.at(head.size() - back)));
      if (length != 0) {
        if (length > back) {
          chopped = back;
          head.chop(back);
        }
        break;
      }
    }
    qsizetype start = 0;
    while (start < m_tail.size() &&
           utf8SequenceLength(static_cast<unsigned char>(m_tail.at(start))) ==
               0) {
      ++start;
    }
    all = head + QByteArrayLiteral("\n[... ") +
          QByteArray::number(m_dropped + chopped + start) +
          QByteArrayLiteral(" bytes left out ...]\n") + m_tail.mid(start);
  }
  m_head.clear();
  m_tail.clear();
  m_dropped = 0;
  // A last line without a line end is a record too.
  if (!m_lineTooLong && !m_line.isEmpty()) {
    countStatus(m_line);
  }
  m_line.clear();
  m_lineTooLong = false;
  return all;
}

namespace {
/**
 * @brief How long ~Executor waits for a killed command to be gone, in
 *        milliseconds.
 */
constexpr int killWaitMs = 5000;
} // namespace

Executor::~Executor() {
  m_process.blockSignals(true);
  // What ~QProcess does for a command still running, without its warning
  // that nobody ended the process: ending it here is meant. The wait is
  // short: a process that outlives its kill is left to ~QProcess, which
  // waits its own 30 seconds and then does warn. So the result of the wait
  // changes nothing here.
  if (m_process.state() != QProcess::NotRunning) {
    m_process.kill();
    static_cast<void>(m_process.waitForFinished(killWaitMs));
  }
}

void Executor::detachFromTerminal(QProcess &process) {
#if defined(Q_OS_UNIX) && QT_VERSION >= QT_VERSION_CHECK(6, 7, 0)
  // A child inherits QtPass's controlling terminal when QtPass was started
  // from one. git (HTTPS credentials) and ssh (key passphrase, host key) then
  // prompt on that /dev/tty, and as the queue runs one command at a time,
  // every decrypt and save waits behind a prompt nobody sees: QtPass looks
  // frozen. In a session of its own the child has no terminal, so git and
  // ssh use SSH_ASKPASS/GIT_ASKPASS when set and otherwise fail with an
  // error QtPass shows. GIT_TERMINAL_PROMPT=0 is not set on top: without a
  // tty git has nothing to prompt on, and some credential helpers read it as
  // "no interaction at all" and would skip their own dialogs.
  //
  // gpg is unaffected: pinentry is started by gpg-agent, which finds the
  // terminal through GPG_TTY (set by the user's shell) or the tty on gpg's
  // stdin, here always a pipe. pass is a shell script running that gpg and
  // git, so the same holds for it.
  //
  // Signal dispositions are left alone (no ResetSignalHandlers): exec()
  // already resets caught signals, and QtPass sets no SIG_IGN of its own, so
  // that flag would only undo what QtPass's own parent chose (nohup, say).
  // Terminal signals (Ctrl+C, the SIGHUP of a closed terminal) now reach
  // QtPass but not the child; the children are short-lived and, with no
  // terminal, cannot sit waiting for input.
  QProcess::UnixProcessParameters params = process.unixProcessParameters();
  params.flags |= QProcess::UnixProcessFlag::CreateNewSession;
  process.setUnixProcessParameters(params);
#else
  Q_UNUSED(process);
#endif
}

void Executor::setChildUmask(int mask) { g_childUmask.store(mask); }

auto Executor::childUmask() -> int { return g_childUmask.load(); }

void Executor::startProcess(QProcess &process, const QString &app,
                            const QStringList &args) {
  detachFromTerminal(process);
#ifdef Q_OS_UNIX
  // In the child, between fork and exec: umask() is async-signal-safe.
  if (const int mask = g_childUmask.load(); mask >= 0) {
    process.setChildProcessModifier(
        [mask] { ::umask(static_cast<mode_t>(mask)); });
  }
#endif
  if (const auto wsl = parseWslCommand(app)) {
    process.start(wsl->launcher, wsl->argv(args));
  } else {
    process.start(resolveExecutable(app), args);
  }
}

auto Executor::resolveExecutable(const QString &app) -> QString {
  if (app.isEmpty() || QDir::isAbsolutePath(app)) {
    return app;
  }
  const QDir appDir(QCoreApplication::applicationDirPath());
  QStringList candidates{QDir::cleanPath(appDir.absoluteFilePath(app))};
#ifdef Q_OS_WIN
  candidates << QDir::cleanPath(
      appDir.absoluteFilePath(app + QStringLiteral(".exe")));
#endif
  for (const QString &candidate : std::as_const(candidates)) {
    // A stray non-executable file of that name must not mask PATH.
    const QFileInfo info(candidate);
    if (info.isFile() && info.isExecutable()) {
      return candidate;
    }
  }
  return app;
}

auto Executor::WslCommand::argv(const QStringList &args) const -> QStringList {
  return options + QStringList{QStringLiteral("--exec"), command} + args;
}

auto Executor::WslCommand::with(const QString &program) const -> WslCommand {
  return {launcher, options, program};
}

auto Executor::parseWslCommand(const QString &app)
    -> std::optional<WslCommand> {
  const QStringList parts = QProcess::splitCommand(app);
  if (parts.size() < 2) {
    return std::nullopt;
  }
  // The file name after the last separator of either kind: a Windows path
  // has to be recognised as such wherever the parser runs.
  const QString &launcher = parts.first();
  const qsizetype separator = std::max(launcher.lastIndexOf(QLatin1Char('/')),
                                       launcher.lastIndexOf(QLatin1Char('\\')));
  const QString launcherName = launcher.mid(separator + 1);
  const bool isWsl =
      launcherName.compare(QLatin1String("wsl"), Qt::CaseInsensitive) == 0 ||
      launcherName.compare(QLatin1String("wsl.exe"), Qt::CaseInsensitive) == 0;
  if (!isWsl) {
    return std::nullopt;
  }
  WslCommand wsl;
#ifdef Q_OS_WIN
  // A bare wsl or wsl.exe in any case is looked up on PATH as `wsl`; a path
  // stays as is.
  wsl.launcher = separator < 0 ? QStringLiteral("wsl") : launcher;
#else
  // QtPass running inside WSL reaches wsl.exe through interop under exactly
  // that name; nothing says `wsl` resolves too, so start what was written.
  wsl.launcher = launcher;
#endif
  // wsl.exe options that take a value; anything else starting with `-` is a
  // flag. A user-written -e/--exec is dropped, argv() always adds one.
  static const QStringList valued{
      QStringLiteral("-d"),   QStringLiteral("--distribution"),
      QStringLiteral("-u"),   QStringLiteral("--user"),
      QStringLiteral("--cd"), QStringLiteral("--shell-type")};
  qsizetype i = 1;
  for (; i < parts.size() && parts.at(i).startsWith(QLatin1Char('-')); ++i) {
    const QString &option = parts.at(i);
    if (option == QLatin1String("-e") || option == QLatin1String("--exec")) {
      continue;
    }
    if (valued.contains(option)) {
      if (i + 1 >= parts.size()) {
        return std::nullopt;
      }
      wsl.options << option << parts.at(++i);
    } else {
      wsl.options << option;
    }
  }
  // Exactly one program. More is a shell command line (`sh -c "..."`),
  // which is what --exec exists to keep out.
  if (i != parts.size() - 1) {
    return std::nullopt;
  }
  wsl.command = parts.at(i);
  return wsl;
}

auto Executor::wslExecArgs(const QString &command, const QStringList &args)
    -> QStringList {
  return WslCommand{QStringLiteral("wsl"), {}, command}.argv(args);
}

auto Executor::translatePathForWsl(const QString &path, const QString &exe)
    -> QString {
  QString normalizedPath = QDir::cleanPath(path);
  const auto wsl = parseWslCommand(exe);
  if (!wsl) {
    return normalizedPath;
  }
  QString wslPath;
  const auto wslpath = wsl->with(QStringLiteral("wslpath"));
  const int rc = executeBlocking(wslpath.launcher,
                                 wslpath.argv({normalizedPath}), &wslPath);
  // Only the line end wslpath prints: white space at the end of the path is
  // the name's own ("team " beside "team", a folder named " "), and trimmed
  // it made git remove or move the neighbour, or the whole store.
  QString translated = std::move(wslPath);
  if (translated.endsWith(QLatin1Char('\n'))) {
    translated.chop(1);
  }
  if (translated.endsWith(QLatin1Char('\r'))) {
    translated.chop(1);
  }
  return (rc == 0 && !translated.isEmpty()) ? translated : normalizedPath;
}

void Executor::executeNext() {
  // Nothing starts while a failed start's error() is still on its way: every
  // other failure is emitted before the next item starts (onProcessFinished),
  // and a caller that drops the rest of its work on a failure (ImitatePass's
  // insert-then-commit) relies on that order. The posted error continues the
  // queue once it is out.
  if (running || m_pendingErrors > 0 || m_execQueue.isEmpty()) {
    return;
  }
  // A copy, and marked running, before anyone hears of it: a slot on
  // dequeuing() that queues more cannot invalidate it or start it a second
  // time, and one that calls cancelNext() cannot drop it.
  const ExecQueueItem i = m_execQueue.head();
  running = true;
  ++m_runSerial;
  emit dequeuing(i.id, true);

  // An empty executable never emits finished(); dropping it wedged the queue
  // (#1682). Fail it like a failed-to-start process so the queue drains.
  if (i.app.isEmpty()) {
    qCDebug(lcQtPass) << "No executable set for:" << i.id;
    const int failedId = i.id;
    running = false;
    m_execQueue.dequeue();
    ++m_pendingErrors;
    QMetaObject::invokeMethod(
        this,
        [this, failedId]() {
          emit error(failedId, -1, QString(),
                     tr("No executable configured for this command"));
          --m_pendingErrors;
          executeNext();
          postDrainedIfIdle();
        },
        Qt::QueuedConnection);
    return;
  }

  // Always set it: an item without a directory runs in the application's
  // cwd, not wherever the previous item happened to run.
  m_process.setWorkingDirectory(i.workingDir);
  m_stderr.clear();
  m_discardStdout = !i.readStdout;
  startProcess(m_process, i.app, i.args);

  // A failed start never emits finished(), so `running` would stall the queue
  // and waiters (the keygen dialog) would hang. The emit is queued so it does
  // not re-enter KeygenDialog::done(), still on the stack; -1 goes through
  // Pass::finished's non-zero error gate.
  if (!m_process.waitForStarted(-1)) {
    qCDebug(lcQtPass) << "Process failed to start:" << i.id << " " << i.app;
    const int failedId = i.id;
    const QString failedApp = i.app;
    m_process.closeWriteChannel();
    running = false;
    m_execQueue.dequeue();
    ++m_pendingErrors;
    QMetaObject::invokeMethod(
        this,
        [this, failedId, failedApp]() {
          emit error(failedId, -1, QString(),
                     tr("Failed to start %1").arg(failedApp));
          --m_pendingErrors;
          executeNext();
          postDrainedIfIdle();
        },
        Qt::QueuedConnection);
    return;
  }

  if (!i.input.isEmpty()) {
    QByteArray data = i.input.toUtf8();
    if (m_process.write(data) != data.length()) {
      qCDebug(lcQtPass) << "Not all data written to process:" << i.id << " "
                        << i.app;
    }
  }
  m_process.closeWriteChannel();
}

void Executor::execute(int id, const QString &app, const QStringList &args,
                       bool readStdout, bool readStderr) {
  execute(id, QString(), app, args, QString(), readStdout, readStderr);
}

void Executor::execute(int id, const QString &workDir, const QString &app,
                       const QStringList &args, bool readStdout,
                       bool readStderr) {
  execute(id, workDir, app, args, QString(), readStdout, readStderr);
}

void Executor::execute(int id, const QString &app, const QStringList &args,
                       QString input, bool readStdout, bool readStderr) {
  execute(id, QString(), app, args, std::move(input), readStdout, readStderr);
}

void Executor::execute(int id, const QString &workDir, const QString &app,
                       const QStringList &args, QString input, bool readStdout,
                       bool readStderr) {
  // Queue even an empty executable: executeNext() reports it (#1682).
  // startProcess resolves the executable, as on the blocking path.
  m_execQueue.push_back(
      {id, app, args, std::move(input), readStdout, readStderr, workDir});
  executeNext();
}

// UTF-8 first; on a decoding error fall back to the system encoding.
// lossless, when given, says whether the text encodes back to exactly these
// bytes: what writing it to gpg or pass (toUtf8(), as every writer here
// does) would store. Not for bytes that are not UTF-8 (each became U+FFFD,
// or on Windows a code-page character), nor for a leading byte order mark,
// which the decoder drops without an error. A literal U+FFFD, as older
// QtPass versions left in such entries, does encode back.
static auto decodeAssumingUtf8(const QByteArray &in, bool *lossless = nullptr)
    -> QString {
  // Stateless: a truncated trailing byte becomes a replacement character
  // instead of being held back for a continuation that never comes.
  auto converter =
      QStringDecoder(QStringDecoder::Utf8, QStringDecoder::Flag::Stateless);
  QString out = converter(in);
  if (converter.hasError()) {
    auto fallback =
        QStringDecoder(QStringDecoder::System, QStringDecoder::Flag::Stateless);
    out = fallback(in);
  }
  if (lossless != nullptr) {
    *lossless = out.toUtf8() == in;
  }
  return out;
}

auto Executor::decodeText(const QByteArray &bytes) -> QString {
  return decodeAssumingUtf8(bytes);
}

// Returns an error code rather than throwing, matching QtPass's error
// handling elsewhere.
namespace {

#ifdef Q_OS_UNIX
/**
 * @brief Wait up to @p ms for every process in group @p group to exit.
 * @param group A process group id; the child's own pid, as it leads a
 *        session of its own (Executor::detachFromTerminal()).
 * @param ms Most milliseconds to wait.
 * @return true once the group is empty.
 */
auto waitForGroup(pid_t group, int ms) -> bool {
  QDeadlineTimer deadline(ms);
  // kill(-group, 0) fails with ESRCH once no process is left in it; while
  // one is, no new process can be given that id.
  while (::kill(-group, 0) == 0) {
    if (deadline.hasExpired()) {
      return false;
    }
    QThread::msleep(10);
  }
  return true;
}
#endif

/**
 * @brief Stop a running @p process from the thread that owns it:
 * terminate(), then kill() if it is still running after a grace period,
 * then at most one more grace period for it to exit.
 * A console gpg ignores terminate() on Windows (WM_CLOSE), hence the kill.
 *
 * On Unix the whole process group gets the signals and is waited for: pass
 * is a shell script, and the git it runs would otherwise go on pulling into
 * the store after the run was reported stopped.
 */
void stopBlocking(QProcess &process) {
#ifdef Q_OS_UNIX
  const auto group = static_cast<pid_t>(process.processId());
  const auto signalGroup = [group](int signal) {
    if (group > 0) {
      ::kill(-group, signal);
    }
  };
  signalGroup(SIGTERM);
#endif
  process.terminate();
  if (!process.waitForFinished(kBlockingKillGraceMs)) {
#ifdef Q_OS_UNIX
    signalGroup(SIGKILL);
#endif
    process.kill();
    // SIGKILL cannot be ignored, but a child in uninterruptible sleep (a
    // hung NFS or FUSE mount) dies only when the kernel lets it. Wait one
    // more grace period, not forever: the run is reported as failed either
    // way, and a blocking run then lasts at most its timeout plus twice the
    // grace.
    if (!process.waitForFinished(kBlockingKillGraceMs)) {
      qCWarning(lcQtPass) << "Process still running after kill():"
                          << process.program();
    }
  }
#ifdef Q_OS_UNIX
  if (group > 0 && !waitForGroup(group, kBlockingKillGraceMs)) {
    signalGroup(SIGKILL);
    if (!waitForGroup(group, kBlockingKillGraceMs)) {
      qCWarning(lcQtPass) << "Processes started by" << process.program()
                          << "still running after kill()";
    }
  }
#endif
}

/**
 * @brief What is left of @p deadline, as QProcess's wait functions take it:
 * -1 for none.
 */
auto msecsLeft(const QDeadlineTimer &deadline) -> int {
  if (deadline.isForever()) {
    return -1;
  }
  return static_cast<int>(
      std::clamp<qint64>(deadline.remainingTime(), 0, INT_MAX));
}

/**
 * @brief Wait for @p process to finish, stopping it when @p cancel is set
 * or @p deadline passes.
 *
 * Polls the flag; every QProcess call, terminate()/kill() included, stays on
 * this thread, so another thread can never act on an exited process (or a
 * pid the OS has since reused).
 * @return false when it was cancelled or ran out of time.
 */
auto waitOrCancel(QProcess &process, const std::atomic_bool *cancel,
                  const QDeadlineTimer &deadline) -> bool {
  if (cancel == nullptr) {
    // waitForFinished() can also fail (a poll error) with the child still
    // running; that is not completion either. Stop it rather than report
    // it done.
    if (!process.waitForFinished(msecsLeft(deadline)) &&
        process.state() != QProcess::NotRunning) {
      stopBlocking(process);
      return false;
    }
    return true;
  }
  while (!process.waitForFinished(
      deadline.isForever()
          ? kBlockingCancelPollMs
          : qMin(kBlockingCancelPollMs, msecsLeft(deadline)))) {
    if (process.state() == QProcess::NotRunning) {
      return true;
    }
    if (cancel->load() || deadline.hasExpired()) {
      stopBlocking(process);
      return false;
    }
  }
  return true;
}

} // namespace

auto Executor::runBlocking(QProcess &process, const QString &app,
                           const QStringList &args, const QString &input,
                           QString *process_out, QString *process_err,
                           const std::atomic_bool *cancel, int timeoutMs)
    -> int {
  QByteArray out;
  const int rc = runBlockingRaw(process, app, args, input.toUtf8(),
                                process_out != nullptr ? &out : nullptr,
                                process_err, cancel, timeoutMs);
  if (process_out != nullptr) {
    *process_out = decodeAssumingUtf8(out);
  }
  return rc;
}

auto Executor::runBlockingRaw(QProcess &process, const QString &app,
                              const QStringList &args, const QByteArray &input,
                              QByteArray *process_out, QString *process_err,
                              const std::atomic_bool *cancel, int timeoutMs)
    -> int {
  if (cancel != nullptr && cancel->load())
    return -1;
  const QDeadlineTimer deadline = timeoutMs < 0
                                      ? QDeadlineTimer(QDeadlineTimer::Forever)
                                      : QDeadlineTimer(timeoutMs);
  // Read as it arrives (QProcess emits these from inside its waitFor*()
  // calls too), so neither channel piles up in QProcess's buffers: stderr
  // into the cap, stdout nobody asked for into nothing. Wanted stdout is
  // kept whole, as a decrypt must be lossless, up to kMaxStdoutBytes: past
  // that the run is killed and fails with none.
  CappedOutput err;
  const QMetaObject::Connection errReader = QObject::connect(
      &process, &QProcess::readyReadStandardError,
      [&process, &err]() { err.append(process.readAllStandardError()); });
  bool outTooLong = false;
  const QMetaObject::Connection outDropper = QObject::connect(
      &process, &QProcess::readyReadStandardOutput,
      [&process, &outTooLong, wanted = process_out != nullptr]() {
        if (!wanted || outTooLong) {
          process.readAllStandardOutput();
        } else if (stdoutBytes(process) > kMaxStdoutBytes) {
          outTooLong = true;
          process.readAllStandardOutput();
      // Not stopBlocking(): it waits, and this runs inside a wait.
#ifdef Q_OS_UNIX
          if (process.processId() > 0) {
            ::kill(-static_cast<pid_t>(process.processId()), SIGKILL);
          }
#endif
          process.kill();
        }
      });
  const auto disconnectReaders = qScopeGuard([&errReader, &outDropper]() {
    QObject::disconnect(errReader);
    QObject::disconnect(outDropper);
  });
  startProcess(process, app, args);
  if (!process.waitForStarted(msecsLeft(deadline))) {
    qCDebug(lcQtPass) << "Process failed to start:" << app;
    if (process.state() != QProcess::NotRunning) {
      stopBlocking(process);
    }
    return -1;
  }
  if (!input.isEmpty()) {
    if (process.write(input) != input.length()) {
      qCDebug(lcQtPass) << "Not all input written:" << app;
    }
  }
  // Always close stdin so a child blocking on EOF doesn't hang.
  process.closeWriteChannel();
  if (!waitOrCancel(process, cancel, deadline)) {
    return -1;
  }
  // Read before judging the exit: a process that crashed may have said why,
  // as the queued path (onProcessFinished) keeps it too.
  outTooLong = outTooLong || stdoutBytes(process) > kMaxStdoutBytes;
  if (process_out != nullptr) {
    *process_out = outTooLong ? QByteArray() : process.readAllStandardOutput();
  }
  if (process_err != nullptr) {
    err.append(process.readAllStandardError());
    *process_err = decodeAssumingUtf8(err.take());
  }
  if (outTooLong) {
    qCDebug(lcQtPass) << "stdout over" << kMaxStdoutBytes << "bytes:" << app;
    return -1;
  }
  return process.exitStatus() == QProcess::NormalExit ? process.exitCode() : -1;
}

auto Executor::executeBlockingRaw(QProcess &process, const QString &app,
                                  const QStringList &args,
                                  const QByteArray &input,
                                  QByteArray *process_out, QString *process_err,
                                  const std::atomic_bool *cancel, int timeoutMs)
    -> int {
  return runBlockingRaw(process, app, args, input, process_out, process_err,
                        cancel, timeoutMs);
}

auto Executor::executeBlocking(const QString &app, const QStringList &args,
                               const QString &input, QString *process_out,
                               QString *process_err) -> int {
  QProcess internal;
  return runBlocking(internal, app, args, input, process_out, process_err);
}

auto Executor::executeBlocking(QProcess &process, const QString &app,
                               const QStringList &args, const QString &input,
                               QString *process_out, QString *process_err,
                               const std::atomic_bool *cancel, int timeoutMs)
    -> int {
  return runBlocking(process, app, args, input, process_out, process_err,
                     cancel, timeoutMs);
}

auto Executor::executeBlocking(const QString &app, const QStringList &args,
                               QString *process_out, QString *process_err)
    -> int {
  return executeBlocking(app, args, QString(), process_out, process_err);
}

auto Executor::executeBlocking(const QProcessEnvironment &env,
                               const QString &app, const QStringList &args,
                               QString *process_out, QString *process_err)
    -> int {
  QProcess process;
  process.setProcessEnvironment(env);
  return runBlocking(process, app, args, QString(), process_out, process_err);
}

void Executor::setEnvironment(const QProcessEnvironment &env) {
  m_process.setProcessEnvironment(env);
}

auto Executor::environment() const -> QProcessEnvironment {
  return m_process.processEnvironment();
}

void Executor::dropOverlongStdout() {
  // Not the queue's head: collectOutput() calls this after the item is
  // dequeued.
  qCDebug(lcQtPass) << "stdout over" << kMaxStdoutBytes
                    << "bytes, stopping the run";
  // Whole or not at all: a cut decryption saved back would lose the rest of
  // the entry. The rest is dropped as it comes, and the run fails as a
  // stopped one, also when it has already exited (then stopRunning() has
  // nothing to stop).
  m_discardStdout = true;
  m_process.readAllStandardOutput();
  if (!stopRunning()) {
    m_stoppedRun = m_runSerial;
  }
}

auto Executor::stopRunning() -> bool {
  if (!running || m_process.state() == QProcess::NotRunning) {
    return false;
  }
  const qint64 pid = m_process.processId();
  const quint64 run = m_runSerial;
  // Reported as stopped whatever it exits with (onProcessFinished()): a
  // command that exits 0 on SIGTERM did not do its work.
  m_stoppedRun = run;
  // Not blocking: finished() comes through the event loop as for any run,
  // and the queue moves on from there.
#ifdef Q_OS_UNIX
  if (pid > 0) {
    ::kill(-static_cast<pid_t>(pid), SIGTERM);
  }
#endif
  m_process.terminate();
  QTimer::singleShot(kBlockingKillGraceMs, this, [this, pid, run]() {
    const bool stillThisRun =
        running && m_runSerial == run && m_process.processId() == pid;
#ifdef Q_OS_UNIX
    // Also once the leader is gone: a child that ignored SIGTERM goes on in
    // the old process group while the queue has moved on. Not when the pid
    // came back as the next run's own (and so its group's) id. That a pid
    // is taken within the grace by some other process that leads a group of
    // its own is not ruled out: unlikely, and the price of reaching the
    // child.
    const bool pidReused =
        !stillThisRun && running && m_process.processId() == pid;
    if (pid > 0 && !pidReused) {
      ::kill(-static_cast<pid_t>(pid), SIGKILL);
    }
#endif
    if (stillThisRun) {
      m_process.kill();
    }
  });
  return true;
}

// Also -1 while the head is already running: that one is not cancelled.
auto Executor::cancelNext() -> int {
  if (running || m_execQueue.isEmpty()) {
    return -1;
  }
  const int id = m_execQueue.dequeue().id;
  // As in executeNext(): while the signal is out, a slot's cancelNext()
  // drops nothing and its execute() only queues. Nothing is started here
  // afterwards: the caller (ImitatePass dropping the rest of a failed
  // transaction from its completion handler) may cancel again, and the
  // queue moves on when that handler returns (onProcessFinished()).
  running = true;
  emit dequeuing(id, false);
  running = false;
  return id;
}

void Executor::onProcessFinished(int exitCode,
                                 QProcess::ExitStatus exitStatus) {
  ExecQueueItem i = m_execQueue.dequeue();
  running = false;
  // First: collectOutput() stops a run whose last stdout went over the
  // limit.
  auto [output, err] = collectOutput(i, exitCode);
  const bool stopped = m_stoppedRun != 0 && m_stoppedRun == m_runSerial;
  m_stoppedRun = 0;
  if (stopped) {
    // A stopped run failed, also when it exited 0 on SIGTERM.
    if (err.trimmed().isEmpty()) {
      err = tr("%1 was stopped").arg(i.app);
    }
    emit error(i.id, -1, output, err);
    m_outputLossless = true;
    m_lastStatus.clear();
  } else if (exitStatus == QProcess::NormalExit) {
    if (exitCode != 0) {
      qCDebug(lcQtPass) << i.app << "exited with" << exitCode << err;
    }
    emit finished(i.id, exitCode, output, err);
    m_outputLossless = true;
    m_lastStatus.clear();
  } else {
    // A signal-killed process usually leaves stderr empty; without this the
    // password pane would show nothing at all for the failure.
    if (err.trimmed().isEmpty()) {
      err = tr("%1 crashed or was killed").arg(i.app);
    }
    // Qt leaves exitCode undefined after a CrashExit (the signal number on
    // Unix), and Pass::finished gates on it: 0 would pass as success and 1
    // as grep's "no matches". Report -1, like the failed-to-start path.
    emit error(i.id, -1, output, err);
    m_outputLossless = true;
    m_lastStatus.clear();
  }
  executeNext();
  postDrainedIfIdle();
}

void Executor::postDrainedIfIdle() {
  // One check at a time, run after what is emitted now; it fires only once
  // nothing runs or waits and every posted error() of a failed start is
  // out (the last of those posts the check again).
  if (m_drainCheckPosted) {
    return;
  }
  m_drainCheckPosted = true;
  QMetaObject::invokeMethod(
      this,
      [this]() {
        m_drainCheckPosted = false;
        if (isIdle() && m_pendingErrors == 0) {
          emit drained();
        }
      },
      Qt::QueuedConnection);
}

auto Executor::collectOutput(const ExecQueueItem &item, int exitCode)
    -> std::pair<QString, QString> {
  QString output;
  QString err;
  m_outputLossless = true;
  if (item.readStdout && !m_discardStdout &&
      stdoutBytes(m_process) > kMaxStdoutBytes) {
    dropOverlongStdout();
  }
  if (item.readStdout && !m_discardStdout) {
    output = decodeAssumingUtf8(m_process.readAllStandardOutput(),
                                &m_outputLossless);
  }
  m_stderr.append(m_process.readAllStandardError());
  const QByteArray errBytes = m_stderr.take();
  m_lastStatus = m_stderr.statusCounts();
  if (item.readStderr || exitCode != 0) {
    err = decodeAssumingUtf8(errBytes);
  }
  return {output, err};
}
