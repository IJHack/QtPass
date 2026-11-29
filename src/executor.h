// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SRC_EXECUTOR_H_
#define SRC_EXECUTOR_H_

#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQueue>

/**
 * @class Executor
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
   * @struct execQueueItem
   * @brief Execution queue item for non-interactive ordered execution.
   */
  struct execQueueItem {
    /**
     * @brief id    identifier of process given by the caller
     */
    int id;
    /**
     * @brief app   executable path.
     */
    QString app;
    /**
     * @brief args  arguments for executable.
     */
    QStringList args;
    /**
     * @brief input     data to write to stdin of process
     */
    QString input;
    /**
     * @brief readStdout    whether to read stdout
     */
    bool readStdout;
    /**
     * @brief readStderr    whether to read stderr
     *                      it's read regardless of this setting in case of
     *                      non-0 return value of process
     */
    bool readStderr;
    /**
     * @brief workingDir    working directory in which the process will be
     *                      started
     */
    QString workingDir;
  };

  QQueue<execQueueItem> m_execQueue;
  QProcess m_process;
  bool running{false};
  /// error()s of failed starts posted but not delivered yet; nothing new
  /// starts while there is one (executeNext()).
  int m_pendingErrors = 0;
  /// Counts the commands started, so a run can be told from the next one of
  /// the same kind (runningSerial()).
  quint64 m_runSerial = 0;
  /// The run stopRunning() was called for, 0 for none: it ends as a failure
  /// whatever it exits with.
  quint64 m_stoppedRun = 0;
  void executeNext();
  void startProcess(const QString &app, const QStringList &args);
  static void startProcessBlocking(QProcess &internal, const QString &app,
                                   const QStringList &args);
  /**
   * @brief Shared blocking run: start @p process, optionally feed @p input on
   * stdin, wait, and capture stdout/stderr. Backs the executeBlocking
   * overloads. The caller configures @p process (e.g. environment) first.
   * @param process Pre-configured QProcess to run.
   * @param app Executable path.
   * @param args Command arguments.
   * @param input Data to write to stdin (empty = none).
   * @param process_out If non-null, receives stdout.
   * @param process_err If non-null, receives stderr.
   * @return Process exit code, or -1 on start/crash failure.
   */
  static auto runBlocking(QProcess &process, const QString &app,
                          const QStringList &args, const QString &input,
                          QString *process_out, QString *process_err) -> int;

public:
  /**
   * @brief Construct an Executor with an optional parent QObject.
   * @param parent Parent QObject, or nullptr for no parent.
   */
  explicit Executor(QObject *parent = nullptr);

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
   * @brief Make @p process start its child without a controlling terminal.
   *
   * On Unix with Qt 6.7 or newer the child starts in a new session (setsid),
   * so it has no /dev/tty. git and ssh then use an askpass helper when there
   * is one and fail at once otherwise, instead of prompting in the terminal
   * QtPass was started from while the queue waits behind them. Other Unix
   * process flags set on @p process are kept. Does nothing on Windows or
   * with older Qt. The queued and the blocking paths both call it.
   * @param process Process to configure; call it before start().
   */
  static void detachFromTerminal(QProcess &process);

  /**
   * @brief Run a command synchronously and return its exit code.
   * @param app Executable path.
   * @param args Command arguments.
   * @param input Data to write to stdin.
   * @param process_out If non-null, receives stdout output.
   * @param process_err If non-null, receives stderr output.
   * @return Process exit code.
   */
  static auto executeBlocking(const QString &app, const QStringList &args,
                              const QString &input = QString(),
                              QString *process_out = nullptr,
                              QString *process_err = nullptr) -> int;

  /**
   * @brief Run a command synchronously capturing stdout and stderr.
   * @param app Executable path.
   * @param args Command arguments.
   * @param process_out Receives stdout output.
   * @param process_err If non-null, receives stderr output.
   * @return Process exit code.
   */
  static auto executeBlocking(const QString &app, const QStringList &args,
                              QString *process_out,
                              QString *process_err = nullptr) -> int;

  /**
   * @brief Run a command synchronously with a custom environment.
   * @param env Process environment for the child process.
   * @param app Executable path.
   * @param args Command arguments.
   * @param process_out If non-null, receives stdout output.
   * @param process_err If non-null, receives stderr output.
   * @return Process exit code.
   */
  static auto executeBlocking(const QProcessEnvironment &env,
                              const QString &app, const QStringList &args,
                              QString *process_out = nullptr,
                              QString *process_err = nullptr) -> int;

  /**
   * @brief Build the wsl.exe argument list that runs @p command directly.
   *
   * Prefixes @p command and @p args with `--exec` so WSL launches the binary
   * itself instead of handing the joined command line to the distribution's
   * default shell. Without it every argument (entry paths, .gpg-id
   * recipients, commit messages) is word-split and `$()`-expanded by that
   * shell, so a hostile password store gets code execution.
   * @param command Linux command to run (looked up on the WSL PATH).
   * @param args Arguments for @p command, passed through verbatim.
   * @return Arguments for `wsl`: `--exec`, @p command, then @p args.
   */
  static auto wslExecArgs(const QString &command, const QStringList &args)
      -> QStringList;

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
   *        whole session on Unix with Qt 6.7 or newer), and kill it if it is
   *        still running a second later. It then ends as a failed run, and
   *        the queue moves on.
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
   * @brief Whether nothing is queued or running.
   * @return true when the executor has nothing in flight.
   */
  auto isIdle() const -> bool { return !running && m_execQueue.isEmpty(); }

  /**
   * @brief Whether a command with process id @p id is queued or running.
   *
   * The running command stays at the head of the queue until it finishes, so
   * one scan covers both the queued and the running one.
   * @param id The process id to look for (an Enums::PROCESS value).
   * @return true when the queue holds a command with that id.
   */
  auto hasQueued(int id) const -> bool {
    for (const execQueueItem &item : m_execQueue) {
      if (item.id == id) {
        return true;
      }
    }
    return false;
  }
private slots:
  void finished(int exitCode, QProcess::ExitStatus exitStatus);
signals:
  /**
   * @brief finished    signal that is emitted when process finishes
   *
   * @param id          id of the process
   * @param exitCode    return code of the process
   * @param output      stdout produced by the process
   * @param errout      stderr produced by the process
   */
  void finished(int id, int exitCode, const QString &output,
                const QString &errout);
  /**
   * @brief starting    signal that is emitted when process starts
   */
  void starting();
  /**
   * @brief error       signal that is emitted when process finishes with an
   * error
   *
   * @param id          id of the process
   * @param exitCode    return code of the process
   * @param output      stdout produced by the process
   * @param errout      stderr produced by the process
   */
  void error(int id, int exitCode, const QString &output,
             const QString &errout);
};

#endif // SRC_EXECUTOR_H_
