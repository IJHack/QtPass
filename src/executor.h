// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Executor, the FIFO queue every gpg, git and pass child process of
 * QtPass goes through, and the WSL command parsing it shares with the
 * settings code.
 */
#ifndef SRC_EXECUTOR_H_
#define SRC_EXECUTOR_H_

#include <QHash>
#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQueue>
#include <atomic>
#include <optional>
#include <utility>

/**
 * @class Executor
 * @ingroup process
 * @brief Runs non-interactive external commands in FIFO order using a single
 * QProcess.
 *
 * Queues execution requests and emits per-request completion or error signals;
 * supports optional stdin, configurable stdout/stderr capture, and per-request
 * working directory and environment.
 */

class Executor : public QObject {
  Q_OBJECT

  /**
   * @struct ExecQueueItem
   * @brief Execution queue item for non-interactive ordered execution.
   */
  struct ExecQueueItem {
    /** @brief Identifier the caller gave; echoed in finished()/error(). */
    int id;
    /** @brief Executable as configured; resolved when started. */
    QString app;
    /** @brief Arguments for the executable. */
    QStringList args;
    /** @brief Data written to the process's stdin, then closed. */
    QString input;
    /** @brief Whether stdout is captured for finished(). */
    bool readStdout;
    /**
     * @brief Whether stderr is captured; it is read regardless when the
     * process exits non-zero.
     */
    bool readStderr;
    /** @brief Working directory to start in; empty for the current one. */
    QString workingDir;
  };

  /**
   * @brief Commands waiting to run, head first. The head stays queued while
   * it runs and is dequeued in onProcessFinished().
   */
  QQueue<ExecQueueItem> m_execQueue;
  /** @brief The one process object; every queued command reuses it. */
  QProcess m_process;
  /**
   * @brief Whether the head of the queue has been started (or is being
   * dequeued, see dequeuing()) and has not finished yet.
   */
  bool running{false};
  /**
   * @brief Start the head of the queue unless something runs or the queue
   * is empty.
   *
   * Marks the executor running and emits dequeuing() before touching the
   * item, so a slot there cannot invalidate it. An item with no executable
   * is failed with a queued error() (an empty command used to wedge the
   * queue, #1682) and the next one is tried at once. Called after each
   * execute() and from onProcessFinished().
   */
  void executeNext();
  /// Post one check for drained(), coalesced: it comes after what is
  /// being emitted now, and fires only when the executor is idle and no
  /// error() of a failed start is still on its way.
  void postDrainedIfIdle();
  /// error()s of failed starts posted but not delivered yet; nothing new
  /// starts while there is one (executeNext()).
  int m_pendingErrors = 0;
  /// A drained() check is posted and not run yet.
  bool m_drainCheckPosted = false;
  /// Counts the commands started, so a run can be told from the next one of
  /// the same kind (runningSerial()).
  quint64 m_runSerial = 0;
  /// The run stopRunning() was called for, 0 for none: it ends as a failure
  /// whatever it exits with.
  quint64 m_stoppedRun = 0;
  /// lastOutputLossless(): set by collectOutput(), true again after the
  /// emit, so a receiver that runs later never reads a stale value.
  bool m_outputLossless = true;
  /**
   * @brief Start @p process running @p app, handling the "wsl " prefix once
   * for both the queued and the blocking path.
   *
   * Also applies detachFromTerminal() and the umask from setChildUmask(),
   * so every child QtPass starts gets both.
   * @param process Process object to start; configured by the caller.
   * @param app Executable as configured (see resolveExecutable() and
   *        parseWslCommand()).
   * @param args Command arguments.
   */
  static void startProcess(QProcess &process, const QString &app,
                           const QStringList &args);
  /**
   * @brief Read what a finished process produced, according to the queue
   * item's readStdout/readStderr flags; stderr is always read on a non-zero
   * exit so the caller can report it.
   * @param item The queue item the process ran for.
   * @param exitCode Its exit code.
   * @return stdout and stderr, each empty when not read.
   */
  auto collectOutput(const ExecQueueItem &item, int exitCode)
      -> std::pair<QString, QString>;
  /**
   * @brief Shared blocking run: start @p process, optionally feed @p input on
   * stdin, wait, and capture stdout/stderr. Backs the executeBlocking
   * overloads. The caller configures @p process (e.g. environment) first.
   *
   * With a null @p cancel the wait is a plain waitForFinished(-1). With a
   * non-null one the wait polls the flag; once it is set this thread
   * terminate()s the child, gives it a short grace period, kill()s it if it
   * is still running, waits one more grace period at most, and returns -1.
   * A flag that is already set skips the start altogether.
   * @param process Pre-configured QProcess to run.
   * @param app Executable path.
   * @param args Command arguments.
   * @param input Data to write to stdin (empty = none).
   * @param process_out If non-null, receives stdout.
   * @param process_err If non-null, receives stderr.
   * @param cancel Optional flag another thread may set to end the run.
   * @param timeoutMs Time for the whole run, start included; negative for
   *        none.
   * @return Process exit code, or -1 on start/crash failure, cancel or
   *         timeout.
   */
  static auto runBlocking(QProcess &process, const QString &app,
                          const QStringList &args, const QString &input,
                          QString *process_out, QString *process_err,
                          const std::atomic_bool *cancel = nullptr,
                          int timeoutMs = -1) -> int;
  /**
   * @brief runBlocking() on bytes: @p input is written and stdout returned
   * as they are, with no text decoding or encoding. stderr is still decoded.
   * @param process Pre-configured QProcess to run.
   * @param app Executable path.
   * @param args Command arguments.
   * @param input Bytes to write to stdin (empty = none).
   * @param process_out If non-null, receives stdout.
   * @param process_err If non-null, receives stderr.
   * @param cancel Optional flag another thread may set to end the run.
   * @param timeoutMs Time for the whole run, start included; negative for
   *        none.
   * @return Process exit code, or -1 on start/crash failure, cancel or
   *         timeout.
   */
  static auto runBlockingRaw(QProcess &process, const QString &app,
                             const QStringList &args, const QByteArray &input,
                             QByteArray *process_out, QString *process_err,
                             const std::atomic_bool *cancel = nullptr,
                             int timeoutMs = -1) -> int;

public:
  /**
   * @brief Most bytes of a command's stderr kept: the first and the last
   *        half of this, with a note of how much was left out between.
   *
   * gpg writes a line per packet it rejects and git one per ref, so an
   * entry or a repository someone else made could fill gigabytes, all of
   * it held in memory and then shown (scan ANT-2026-VQGRD45V). The end is
   * kept because that is where the error is.
   */
  static constexpr qsizetype kMaxStderrBytes = qsizetype{64} * 1024;

  /**
   * @brief Most bytes of a command's stdout taken in. A run that prints more
   *        is stopped and fails, with no output.
   *
   * Above the plaintext limit gpg is given (Pass::kMaxPlaintextBytes, 64
   * MiB, --max-output), so no decryption that limit lets through is cut;
   * stdout must be whole or not at all. What that limit does not count
   * (what gpg prints about a crafted entry's packets, git's output) was
   * kept however long it was (scan ANT-2026-VQGRD45V).
   */
  static constexpr qsizetype kMaxStdoutBytes = qsizetype{65} * 1024 * 1024;

  /**
   * @class CappedOutput
   * @brief A stream of bytes held as its first and last
   *        kMaxStderrBytes / 2 bytes, with its gpg status records counted
   *        whole.
   *
   * What is left out of the text is still counted: a caller that judges a
   * run by its status records (RealPass counting END_ENCRYPTION against the
   * entries pass re-encrypted) reads statusCounts(), not the capped text.
   */
  class CappedOutput {
  public:
    /**
     * @brief Add what the process wrote next.
     * @param chunk The bytes, in order.
     */
    void append(const QByteArray &chunk);
    /**
     * @brief Everything kept, and start over.
     * @return The bytes as written when nothing was left out; otherwise the
     *         head, a line saying how many bytes were left out, and the
     *         tail, each cut at a UTF-8 character boundary.
     */
    auto take() -> QByteArray;
    /**
     * @brief How many complete lines of each gpg status keyword came by
     *        since the last take(), the left-out ones included.
     *
     * A line counts when it starts with "[GNUPG:] "; its keyword is the
     * word after that. Lines longer than kMaxStatusLineBytes, and keywords
     * past the first kMaxStatusKeywords, are not counted: gpg's own status
     * lines are short and few in kind.
     * @return Keyword to count.
     */
    [[nodiscard]] auto statusCounts() const -> QHash<QString, qint64> {
      return m_status;
    }
    /** @brief Drop everything, counts included, for the next command. */
    void clear() {
      take();
      m_status.clear();
    }
    /** @brief Longest line still looked at for a status keyword. */
    static constexpr qsizetype kMaxStatusLineBytes = 1024;
    /** @brief Most distinct status keywords counted. */
    static constexpr int kMaxStatusKeywords = 64;

  private:
    /**
     * @brief Count @p line if it is a status record.
     * @param line One line, without its line end.
     */
    void countStatus(const QByteArray &line);
    /** @brief The line not ended yet; empty once it ran too long. */
    QByteArray m_line;
    /** @brief The line not ended yet ran past kMaxStatusLineBytes. */
    bool m_lineTooLong = false;
    /** @brief Status keyword to count, see statusCounts(). */
    QHash<QString, qint64> m_status;
    /** @brief The first bytes, up to half the cap. */
    QByteArray m_head;
    /** @brief The latest bytes, up to half the cap. */
    QByteArray m_tail;
    /** @brief Bytes that fell out between head and tail. */
    qint64 m_dropped = 0;
  };

private:
  /**
   * @brief stderr of the running queued command, read as it arrives and
   *        capped.
   */
  CappedOutput m_stderr;
  /// lastStatusCounts(): set by collectOutput(), cleared after the emit.
  QHash<QString, qint64> m_lastStatus;
  /// The running queued command's stdout is not wanted: dropped as it comes.
  bool m_discardStdout = false;
  /**
   * @brief The running queued command printed more than kMaxStdoutBytes:
   *        drop its stdout, the rest of it too, and fail the run as a
   *        stopped one.
   */
  void dropOverlongStdout();

public:
  /**
   * @brief Construct an Executor with an optional parent QObject.
   * @param parent Parent QObject, or nullptr for no parent.
   */
  explicit Executor(QObject *parent = nullptr);
  /**
   * @brief Stop listening to the running process, then end it.
   *
   * Ending a command still running (a gpg decrypting at quit) emits
   * finished(). Delivered, that ran onProcessFinished() and the owner's
   * slots on an object half destroyed: Pass::finished() read members that
   * were already gone. The command is killed here and not left to
   * ~QProcess, which does the same but warns that it had to.
   */
  ~Executor() override;

  /**
   * @brief Queue a command without stdin input.
   * @param id Caller-assigned process identifier.
   * @param app Executable path.
   * @param args Command arguments.
   * @param readStdout Whether to capture stdout.
   * @param readStderr Whether to capture stderr.
   */
  void execute(int id, const QString &app, const QStringList &args,
               bool readStdout, bool readStderr = true);

  /**
   * @brief Queue a command with an explicit working directory.
   * @param id Caller-assigned process identifier.
   * @param workDir Working directory for the process.
   * @param app Executable path.
   * @param args Command arguments.
   * @param readStdout Whether to capture stdout.
   * @param readStderr Whether to capture stderr.
   */
  void execute(int id, const QString &workDir, const QString &app,
               const QStringList &args, bool readStdout,
               bool readStderr = true);

  /**
   * @brief Queue a command with optional stdin input.
   * @param id Caller-assigned process identifier.
   * @param app Executable path.
   * @param args Command arguments.
   * @param input Data to write to stdin.
   * @param readStdout Whether to capture stdout.
   * @param readStderr Whether to capture stderr.
   */
  void execute(int id, const QString &app, const QStringList &args,
               QString input = QString(), bool readStdout = false,
               bool readStderr = true);

  /**
   * @brief Queue a command with working directory and optional stdin input.
   * @param id Caller-assigned process identifier.
   * @param workDir Working directory for the process.
   * @param app Executable path.
   * @param args Command arguments.
   * @param input Data to write to stdin.
   * @param readStdout Whether to capture stdout.
   * @param readStderr Whether to capture stderr.
   */
  void execute(int id, const QString &workDir, const QString &app,
               const QStringList &args, QString input = QString(),
               bool readStdout = false, bool readStderr = true);

  /**
   * @brief Run a command synchronously and return its exit code.
   * @param app Executable path.
   * @param args Command arguments.
   * @param input Data to write to stdin.
   * @param process_out If non-null, receives stdout output.
   * @param process_err If non-null, receives stderr output.
   * @return Process exit code.
   */
  [[nodiscard]] static auto executeBlocking(const QString &app,
                                            const QStringList &args,
                                            const QString &input = QString(),
                                            QString *process_out = nullptr,
                                            QString *process_err = nullptr)
      -> int;

  /**
   * @brief Run a command synchronously on a caller-supplied QProcess, with
   * optional cancellation.
   *
   * The caller configures @p process (environment, say) before the call;
   * it must be a fresh, not yet started object. QProcess is not thread-safe,
   * so @p process belongs to the calling thread for the whole run: no other
   * thread may call terminate(), kill() or anything else on it. To let a run
   * be cancelled, pass @p cancel: the wait then polls the flag, and once it
   * is set the calling thread itself terminate()s the child, waits a short
   * grace period, kill()s it if it is still running, waits one more grace
   * period at most, and returns -1. Setting the flag is the only thing
   * another thread does; it may do so at any time, before or during the run.
   * A run given @p timeoutMs ends the same way once that time has passed,
   * start included, so it returns within the timeout plus twice the grace
   * even when a kill()ed child cannot exit yet (uninterruptible sleep on a
   * hung mount). Not timed: QProcess::start() itself, which can block, for
   * example opening a FIFO named by a redirected channel (no caller
   * redirects one), and QProcess's destructor, which still waits for such a
   * child, for up to 30 s.
   * @param process Process object to run the command on.
   * @param app Executable path.
   * @param args Command arguments.
   * @param input Data to write to stdin.
   * @param process_out If non-null, receives stdout output.
   * @param process_err If non-null, receives stderr output.
   * @param cancel If non-null, a flag that ends the run when set.
   * @param timeoutMs Time for the whole run, start included; negative (the
   *        default) for none.
   * @return Process exit code, or -1 if it failed to start, crashed, was
   * cancelled or ran out of time.
   */
  [[nodiscard]] static auto executeBlocking(
      QProcess &process, const QString &app, const QStringList &args,
      const QString &input = QString(), QString *process_out = nullptr,
      QString *process_err = nullptr, const std::atomic_bool *cancel = nullptr,
      int timeoutMs = -1) -> int;

  /**
   * @brief executeBlocking() on bytes, for an entry's plaintext: @p input is
   * written to stdin and stdout returned exactly as they are, so content
   * that is not UTF-8 (a Latin-1 password, a binary key) passes through
   * unchanged. stderr is decoded as in executeBlocking(). A name of its own,
   * not an overload: a string literal or nullptr would be ambiguous.
   * @param process Process object to run the command on.
   * @param app Executable path.
   * @param args Command arguments.
   * @param input Bytes to write to stdin (empty = none).
   * @param process_out If non-null, receives stdout.
   * @param process_err If non-null, receives stderr.
   * @param cancel If non-null, a flag that ends the run when set.
   * @param timeoutMs Time for the whole run, start included; negative (the
   *        default) for none.
   * @return Process exit code, or -1 if it failed to start, crashed, was
   * cancelled or ran out of time.
   */
  [[nodiscard]] static auto
  executeBlockingRaw(QProcess &process, const QString &app,
                     const QStringList &args, const QByteArray &input,
                     QByteArray *process_out, QString *process_err = nullptr,
                     const std::atomic_bool *cancel = nullptr,
                     int timeoutMs = -1) -> int;

  /**
   * @brief Run a command synchronously capturing stdout and stderr.
   * @param app Executable path.
   * @param args Command arguments.
   * @param process_out Receives stdout output.
   * @param process_err If non-null, receives stderr output.
   * @return Process exit code.
   */
  [[nodiscard]] static auto
  executeBlocking(const QString &app, const QStringList &args,
                  QString *process_out, QString *process_err = nullptr) -> int;

  /**
   * @brief Run a command synchronously with a custom environment.
   * @param env Process environment for the child process.
   * @param app Executable path.
   * @param args Command arguments.
   * @param process_out If non-null, receives stdout output.
   * @param process_err If non-null, receives stderr output.
   * @return Process exit code.
   */
  [[nodiscard]] static auto
  executeBlocking(const QProcessEnvironment &env, const QString &app,
                  const QStringList &args, QString *process_out = nullptr,
                  QString *process_err = nullptr) -> int;

  /**
   * @brief The one rule for turning a configured executable into what runs.
   *
   * Absolute paths and "wsl ..." commands are used as given. A bare or
   * relative name is looked up next to the application first (the Windows
   * and macOS bundles ship gpg/git/pass there) and otherwise left for
   * QProcess's PATH lookup. Both the queued and the blocking path go through
   * this, so the same setting can no longer run two different binaries.
   * @param app Executable as configured.
   * @return What to hand to QProcess::start().
   */
  static auto resolveExecutable(const QString &app) -> QString;

  /**
   * @brief Make @p process start its child without a controlling terminal.
   *
   * On Unix the child starts in a new session (setsid), so it has no
   * /dev/tty. git and ssh then use an askpass helper when there is one and
   * fail at once otherwise, instead of prompting in the terminal QtPass was
   * started from while the queue waits behind them. Other Unix process
   * flags set on @p process are kept. Does nothing on Windows. Every child
   * QtPass starts goes through this; startProcess() calls it for the queued
   * and the blocking path.
   * @param process Process to configure; call it before start().
   */
  static void detachFromTerminal(QProcess &process);

  /**
   * @brief The umask every child QtPass starts gets, as pass sets its own.
   *
   * pass runs git and gpg under umask 077 (or PASSWORD_STORE_UMASK), so the
   * folders and files they create in the store, .git included, are the
   * user's alone. QtPass gives that umask to the processes it starts
   * (startProcess(), the queue and the blocking calls) and not to itself:
   * a browser or file manager it opens keeps the session's. Unix only.
   * @param mask The umask, or a negative value for none (the default).
   */
  static void setChildUmask(int mask);

  /**
   * @brief The umask setChildUmask() set.
   * @return The umask, or a negative value when none was set.
   */
  [[nodiscard]] static auto childUmask() -> int;

  /**
   * @brief A configured executable that runs a Linux program through WSL.
   *
   * The one definition of "a WSL command" in QtPass; see parseWslCommand().
   */
  struct WslCommand {
    /**
     * @brief What to start.
     *
     * On Windows a bare `wsl`/`wsl.exe` in any case becomes `wsl`, which the
     * PATH lookup resolves; elsewhere (QtPass itself running inside WSL,
     * where `wsl.exe` is reachable through interop but `wsl` need not be)
     * and for a launcher given as a path it stays as configured.
     */
    QString launcher;
    /**
     * @brief wsl.exe options that go before the program (`-d Debian`,
     * `-u me`), without any `-e`/`--exec`: argv() always adds that.
     */
    QStringList options;
    /** @brief The Linux program to run, looked up on the WSL PATH. */
    QString command;
    /**
     * @brief Arguments for @ref launcher that run @ref command with @p args.
     *
     * Always through `--exec`, so WSL starts the program itself instead of
     * handing the joined command line to the distribution's default shell.
     * Without it every argument (entry paths, .gpg-id recipients, commit
     * messages) is word-split and `$()`-expanded by that shell, and a
     * hostile password store gets code execution.
     * @param args Arguments for @ref command, passed through verbatim.
     * @return @ref options, `--exec`, @ref command, then @p args.
     */
    auto argv(const QStringList &args) const -> QStringList;
    /**
     * @brief The same launcher and options running another program.
     * @param program Linux program to run instead of @ref command.
     * @return A copy with @ref command replaced by @p program.
     */
    auto with(const QString &program) const -> WslCommand;
  };

  /**
   * @brief Parse a configured executable as a WSL command.
   *
   * Accepts `wsl` or `wsl.exe` in any case, bare or as a path, followed by
   * wsl.exe options and exactly one program: `wsl gpg`, `WSL.EXE -d Debian
   * /usr/bin/gpg`, `C:\Windows\System32\wsl.exe -u me gpg`. A `-e`/`--exec`
   * the user wrote is dropped (argv() adds it), anything after the program
   * (`wsl sh -c "gpg"`) or a `wsl` with no program is not a WSL command.
   *
   * Every place that starts, probes or translates paths for a configured
   * executable goes through this, so a form one of them accepts cannot be
   * started differently by another.
   * @param app Executable as configured.
   * @return The parsed command, or nothing when @p app is not one.
   */
  static auto parseWslCommand(const QString &app) -> std::optional<WslCommand>;

  /**
   * @brief Build the wsl.exe argument list that runs @p command directly.
   * @param command Linux command to run (looked up on the WSL PATH).
   * @param args Arguments for @p command, passed through verbatim.
   * @return Arguments for `wsl`: `--exec`, @p command, then @p args.
   * @see WslCommand::argv
   */
  static auto wslExecArgs(const QString &command, const QStringList &args)
      -> QStringList;

  /**
   * @brief Decode process output as executeBlocking() does: UTF-8 first, the
   * system encoding when it is not UTF-8 (a Windows code page). For callers
   * that run a process on bytes (executeBlockingRaw()) and then read its
   * output as text.
   * @param bytes What the process wrote.
   * @return The text.
   */
  [[nodiscard]] static auto decodeText(const QByteArray &bytes) -> QString;

  /**
   * @brief Translate a native path for a WSL-routed executable.
   *
   * When @p exe is a WSL command (parseWslCommand()) the path is converted
   * with `wslpath` in the same distribution (the Linux binary cannot open
   * `C:\...`); otherwise it is only cleaned.
   * @param path Native filesystem path.
   * @param exe Executable the path is meant for.
   * @return Path suitable for @p exe.
   */
  static auto translatePathForWsl(const QString &path, const QString &exe)
      -> QString;

  /**
   * @brief Set the environment passed to all child processes.
   * @param env Process environment for child processes.
   */
  void setEnvironment(const QProcessEnvironment &env);
  /**
   * @brief Return the environment passed to child processes.
   * @return Process environment.
   */
  auto environment() const -> QProcessEnvironment;

  /**
   * @brief Cancel the next queued command without executing it.
   * @return The id of the cancelled command, or -1 if the queue was empty.
   */
  auto cancelNext() -> int;

  /**
   * @brief Stop the command that is running, if any: terminate it (its
   *        whole process group on Unix), and kill it if it is still running
   *        a grace period later. It then ends as a failed run, through
   *        error() as any other, and the queue moves on.
   *
   * Nothing else limits a queued command: a store entry crafted to keep gpg
   * busy for minutes held up every later show, save and Git step, while a
   * decrypt that waits for a passphrase must not be cut off by a timer.
   * @return Whether a command was running.
   */
  auto stopRunning() -> bool;

  /**
   * @brief Which run is going: a number no other run of this executor had.
   * @return It, or 0 when nothing runs.
   */
  [[nodiscard]] auto runningSerial() const -> quint64 {
    return running ? m_runSerial : 0;
  }

  /**
   * @brief The id of the command that is running.
   * @return The id given to execute(), or -1 when nothing runs.
   */
  [[nodiscard]] auto runningId() const -> int {
    return running && !m_execQueue.isEmpty() ? m_execQueue.head().id : -1;
  }
  /**
   * @brief Whether no command is running and nothing is queued.
   * @return true when the executor has nothing in flight.
   */
  auto isIdle() const -> bool { return !running && m_execQueue.isEmpty(); }
  /**
   * @brief Whether the stdout of the item whose finished() or error() is
   * being emitted encodes back (toUtf8(), as every writer here does) to
   * exactly the bytes the process wrote. When false, writing that text back
   * changes the bytes whatever else happens to it.
   *
   * Valid only in a slot directly connected to those signals, while the
   * emission runs; at any other time, and when stdout was not read, true.
   * @return false when the output was not UTF-8 or began with a byte order
   *         mark.
   */
  [[nodiscard]] auto lastOutputLossless() const -> bool {
    return m_outputLossless;
  }

  /**
   * @brief The gpg status records on the stderr of the command whose
   *        finished() or error() is being emitted, counted by keyword over
   *        the whole stream (CappedOutput::statusCounts()).
   *
   * Valid only in a slot directly connected to those signals, while the
   * emission runs; empty at any other time.
   * @return Keyword to count.
   */
  [[nodiscard]] auto lastStatusCounts() const -> QHash<QString, qint64> {
    return m_lastStatus;
  }

  /**
   * @brief Whether a command with process id @p id is queued or running.
   *
   * The running command stays at the head of the queue until it finishes, so
   * one scan covers both the queued and the running one. Used to refuse a
   * store change while a Git pull is still in flight, whose conflict a
   * call-time check could not yet see.
   * @param id The process id to look for (an Enums::PROCESS value).
   * @return true when the queue holds a command with that id.
   */
  auto hasQueued(int id) const -> bool {
    for (const ExecQueueItem &item : m_execQueue) {
      if (item.id == id) {
        return true;
      }
    }
    return false;
  }

private slots:
  /**
   * @brief Finish the running item when its process exits.
   *
   * Dequeues the head, collects its output and emits finished() for a
   * normal exit or error() with exit code -1 for a crash (Qt leaves the
   * code undefined then, and 0 or 1 would be mistaken for success or
   * "no matches"), then starts the next item and posts a drained() check.
   * @param exitCode Exit code reported by QProcess.
   * @param exitStatus Whether the process exited normally or crashed.
   */
  void onProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);
signals:
  /**
   * @brief Emitted once the last queued item is done and nothing runs or
   * waits any more (isIdle()), after that item's finished() or error().
   */
  void drained();
  /**
   * @brief Emitted when a queued process exits normally, whatever its exit
   * code; a non-zero code is the receiver's to interpret (Pass does).
   * @param id Caller-assigned id the item was queued with.
   * @param exitCode Exit code of the process.
   * @param output stdout, when the item asked for it; empty otherwise.
   * @param errout stderr, when the item asked for it or the exit code is
   *        non-zero.
   */
  void finished(int id, int exitCode, const QString &output,
                const QString &errout);
  /**
   * @brief Emitted just before a queued process is started; the main
   * window shows the busy indicator on it.
   */
  void starting();
  /**
   * @brief Emitted, synchronously, when the queue's head leaves it: just
   * before it is started, when it cannot be (no executable, a failed
   * start), or when cancelNext() drops it. Lets a caller do per-item work
   * at the moment the item actually runs, not when it was queued.
   * @param id The item's id.
   * @param completes Whether finished() or error() follows for it: for
   *        every item but one cancelNext() dropped. Those that complete
   *        do so in the order they left the queue.
   *
   * A slot may queue more with execute(): that waits behind this item. The
   * executor counts as running while the signal is out, also for an item
   * cancelNext() drops, so cancelNext() drops nothing then (-1) and
   * nothing starts until the signal has returned.
   */
  void dequeuing(int id, bool completes);
  /**
   * @brief Emitted instead of finished() when a queued process could not be
   * started, had no executable configured, or crashed.
   * @param id Caller-assigned id the item was queued with.
   * @param exitCode Always -1; the real code is unknown in these cases.
   * @param output stdout read so far, when the item asked for it.
   * @param errout stderr, or a message saying what went wrong when the
   *        process left none.
   */
  void error(int id, int exitCode, const QString &output,
             const QString &errout);
};

#endif // SRC_EXECUTOR_H_
