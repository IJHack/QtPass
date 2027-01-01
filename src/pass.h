// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SRC_PASS_H_
#define SRC_PASS_H_

#include "appsettings.h"
#include "enums.h"
#include "executor.h"
#include "userinfo.h"

#include <QHash>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQueue>
#include <QSet>
#include <QString>
#include <QStringList>
#include <cassert>
#include <map>

/**
 * @struct ResolvedGpgconfCommand
 * @brief Represents a command invocation for gpgconf operations.
 *
 * On Unix this is typically just the gpgconf binary; on Windows/WSL it may be
 * a wrapper such as wsl.exe with gpgconf as a prefixed argument.
 */
struct ResolvedGpgconfCommand {
  /**
   * @brief Executable to run — may be a bare name resolved via PATH or a
   * wrapper (e.g. wsl.exe) rather than a direct gpgconf path.
   */
  QString program;
  /**
   * @brief Full argv list, including any wrapper/prefix args followed by the
   * actual gpgconf operation flags (e.g. ["--kill", "gpg-agent"]).
   */
  QStringList arguments;
};

/**
 * @class Pass
 * @brief Abstract base class for password store operations.
 *
 * Pass provides an abstraction layer for password management, supporting both
 * the native 'pass' utility and gopass/imitation backends. It handles:
 * - Password file operations (show, insert, remove, move, copy)
 * - GPG key management and Git integration
 * - OTP generation
 * - Random password generation
 *
 * Subclasses must implement Git and password operations.
 */
class Pass : public QObject {
  Q_OBJECT

  bool wrapperRunning{false};
  QProcessEnvironment env;

protected:
  /**
   * @brief Application settings snapshot injected at init() time.
   *
   * Populated by init(AppSettings) and valid for the lifetime of this backend
   * instance. Subclasses read it in place of calling QtPassSettings directly.
   */
  AppSettings m_settings;
  /**
   * @brief Internal command executor for queuing and running subprocesses.
   */
  Executor exec;

  /**
   * @brief Alias for Enums::PROCESS used throughout this class.
   */
  using PROCESS = Enums::PROCESS;

public:
  /**
   * @brief Construct a Pass instance.
   */
  Pass();
  /**
   * @brief Initialize the Pass instance with a settings snapshot.
   * @param settings Application settings to use for this backend lifetime.
   */
  void init(const AppSettings &settings);
  /**
   * @brief Check if GPG supports Ed25519 encryption.
   * @param gpgExecutable Path to the gpg binary (defaults to "gpg").
   * @return true if Ed25519 is supported.
   */
  static bool gpgSupportsEd25519(const QString &gpgExecutable = {});
  /**
   * @brief Get default key template for new GPG keys.
   * @param gpgExecutable Path to the gpg binary (defaults to "gpg").
   * @return Default template string.
   */
  static QString getDefaultKeyTemplate(const QString &gpgExecutable = {});

  ~Pass() override = default;

  // Git operations
  /**
   * @brief Initialize Git repository in password store.
   */
  virtual void GitInit() = 0;
  /**
   * @brief Pull changes from remote Git repository.
   */
  virtual void GitPull() = 0;
  /**
   * @brief Pull with rebase from remote.
   */
  virtual void GitPull_b() = 0;
  /**
   * @brief Push changes to remote Git repository.
   */
  virtual void GitPush() = 0;

  // Password operations
  /**
   * @brief Show decrypted password file.
   * @param file Path to password file relative to store root.
   */
  virtual void Show(QString file) = 0;
  /**
   * @brief Generate OTP for password file.
   *
   * Legacy passthrough to the `pass otp` extension. The UI no longer calls
   * this: MainWindow derives one-time passwords in-process via Totp, so OTP
   * works on every platform and with either backend. Kept for API
   * compatibility and for callers that specifically want the extension.
   * @param file Path to password file.
   */
  virtual void OtpGenerate(QString file) = 0;
  /**
   * @brief Insert or update password.
   * @param file Path to password file.
   * @param value Password content to store.
   * @param force Overwrite existing file.
   */
  virtual void Insert(QString file, QString value, bool force) = 0;
  /**
   * @brief Who saving over an existing entry would let read it who cannot
   *        read it now, each as "name (key ID)".
   *
   * Asked by the edit dialog before Insert(), so a list that changed under
   * the entry (removed, or its folder renamed or moved past it) does not
   * hand the entry to someone new unasked. None by default; the native
   * backend tells.
   * @param file The entry, relative to the store, without ".gpg".
   * @return The names; empty when nothing needs asking or it cannot be told.
   */
  virtual auto readersAnEditWouldAdd(const QString &file) -> QStringList {
    Q_UNUSED(file)
    return {};
  }
  /**
   * @brief The entries a `pass init` of @p dir would re-encrypt so that
   *        someone on their new list could read them who cannot now, and
   *        whom the change does not add. None by default: only the pass
   *        backend leaves the re-encryption to pass.
   * @param dir The folder, relative to the store or absolute.
   * @param users The keys Init() would write; the enabled ones count.
   * @return Absolute paths; empty when none.
   */
  virtual auto entriesInitWouldWiden(const QString &dir,
                                     const QList<UserInfo> &users)
      -> QStringList {
    Q_UNUSED(dir)
    Q_UNUSED(users)
    return {};
  }
  /**
   * @brief The entries a `pass mv` or `pass cp` of @p src to @p dest would
   *        re-encrypt so that someone on their list could read them who
   *        cannot now. None by default.
   * @param src The source file or folder.
   * @param dest The destination.
   * @return Absolute paths; empty when none.
   */
  virtual auto entriesMoveWouldWiden(const QString &src, const QString &dest)
      -> QStringList {
    Q_UNUSED(src)
    Q_UNUSED(dest)
    return {};
  }
  /**
   * @brief Remove password file or directory.
   * @param file Path to remove.
   * @param isDir true if removing a directory.
   */
  virtual void Remove(QString file, bool isDir) = 0;
  /**
   * @brief Move password file or directory.
   * @param srcDir Source path.
   * @param dest Destination path.
   * @param force Overwrite existing.
   */
  virtual void Move(const QString srcDir, const QString dest,
                    const bool force) = 0;
  /**
   * @brief Copy password file or directory.
   * @param srcDir Source path.
   * @param dest Destination path.
   * @param force Overwrite existing.
   */
  virtual void Copy(const QString srcDir, const QString dest,
                    const bool force) = 0;
  /**
   * @brief Initialize new password store.
   * @param path Root of password store.
   * @param users List of recipient GPG keys.
   */
  virtual void Init(QString path, const QList<UserInfo> &users) = 0;
  /**
   * @brief Search password content for a pattern.
   *
   * @warning The regular-expression dialect is **backend-dependent**, so the
   * same pattern can match differently depending on the configured backend:
   * - RealPass shells out to `pass grep`, which uses **POSIX BRE** (GNU grep
   *   default): e.g. `+`, `?`, `|`, `()` are literal unless backslash-escaped.
   * - ImitatePass evaluates the pattern with `QRegularExpression`, which is
   *   **PCRE**-style: those metacharacters are special without escaping.
   *
   * This Liskov wart is documented rather than papered over: a reliable
   * BRE↔PCRE translation is intractable and `grep -P` is unavailable on
   * macOS/BSD. Keep patterns to the common subset (literals, anchors `^`/`$`,
   * `.`, `*`, bracket classes) for backend-independent results.
   *
   * @param pattern Search pattern (regular expression; see dialect note).
   * @param caseInsensitive true for case-insensitive search.
   */
  virtual void Grep(QString pattern, bool caseInsensitive) = 0;

  /**
   * @brief Generate random password.
   * @param length Password length.
   * @param charset Character set to use.
   * @return Generated password.
   */
  virtual auto generatePassword(unsigned int length, const QString &charset)
      -> QString;

  // GPG operations
  /**
   * @brief Generate GPG keys using batch script.
   * @param batch GPG batch script content.
   */
  void GenerateGPGKeys(QString batch);
  /**
   * @brief List GPG keys matching patterns.
   * @param keystrings List of search patterns.
   * @param secret Include secret keys.
   * @return List of matching keys; nothing when gpg failed. Without a
   *         pattern, a listing gpg ended with exit 2 is kept: one key it
   *         could not handle does not hide the rest of the keyring.
   */
  auto listKeys(QStringList keystrings, bool secret = false) -> QList<UserInfo>;
  /**
   * @brief What keyLinesHeldTwice() found. A struct rather than an optional
   *        type: main/ still builds as C++11 against Qt 5.
   */
  struct KeyLineCheck {
    bool listed = true; ///< Whether gpg listed the keyring.
    /// Each line more than one key block holds, with its holders.
    QHash<QString, QStringList> held;
  };
  /**
   * @brief The key ID and fingerprint lines of a recipient list that more
   *        than one key block holds, with those blocks.
   *
   * gpg resolves `-r <fingerprint>` among primary keys and subkeys, and
   * anyone can bind another person's public key to their own as a subkey:
   * after importing such a key, a line meant for one person may encrypt to
   * the other. Such a line is refused, not guessed at.
   * @param lines The lines of a recipient list.
   * @param inStoreEnvironment List the keyring the store's commands use
   *        (env, with a configured gpgHome), as Insert() and Init() encrypt
   *        with; false for the inherited one, which the re-encryption uses.
   * @return Each such line with its holders as "name (key ID)", and
   *         whether gpg listed the keyring at all.
   */
  auto keyLinesHeldTwice(const QStringList &lines,
                         bool inStoreEnvironment = true) -> KeyLineCheck;
  /**
   * @brief keyLinesHeldTwice() on a listing already made.
   * @param lines The lines of a recipient list.
   * @param listing Output of `gpg --with-colons --with-fingerprint
   *        --with-subkey-fingerprint --list-keys`.
   * @return As keyLinesHeldTwice().
   */
  static auto keyLinesHeldTwiceIn(const QStringList &lines,
                                  const QString &listing)
      -> QHash<QString, QStringList>;
  /**
   * @brief A message naming each line keyLinesHeldTwice() found and what
   *        the user can do about it.
   * @param check As keyLinesHeldTwice() returned it: lines held twice, or
   *        a keyring that could not be listed.
   * @return The message.
   */
  static auto describeKeyLinesHeldTwice(const KeyLineCheck &check) -> QString;
  /**
   * @brief The enabled users' key IDs, as Init() writes them to `.gpg-id`.
   * @param users The users the dialog handed over.
   * @return Their lines.
   */
  static auto enabledKeyLines(const QList<UserInfo> &users) -> QStringList;
  /**
   * @brief The signing key to use: the setting, or with none set, the
   *        PASSWORD_STORE_SIGNING_KEY exported for pass.
   *
   * pass checks `.gpg-id.sig` against that variable. QtPass removed it from
   * the environment of every pass it ran whenever its own setting was
   * empty, and checked nothing itself: a list someone appended their key to
   * was used without a word. An exported key now counts as the setting.
   * @param passSigningKey The setting.
   * @return The setting when it names a key, else the exported variable;
   *         empty when neither does.
   */
  static auto signingKeyOrExported(const QString &passSigningKey) -> QString;
  /**
   * @brief A user ID as a message may show it: no control characters, and no
   *        angle brackets that a message box could take for markup.
   * @param uid The user ID field of a colon listing.
   * @return The cleaned name.
   */
  static auto plainUserId(const QString &uid) -> QString;
  /**
   * @brief The gpg `-r` argument for one recipient line: a bare mail
   *        address in gpg's exact form, `<address>`; anything else as
   *        written.
   *
   * gpg reads a bare address as a case-insensitive substring of the user
   * ID: `bob@example.com` also matches `notbob@example.com`, and once Bob's
   * key is unusable gpg takes that one without a word. In angle brackets
   * only that address matches. Lines with their own gpg prefix (`=`, `<`,
   * `@`, `*`, `+`, `#`, `&`), spaces, or no `@` are left alone.
   * @param line One recipient line.
   * @return The argument.
   */
  static auto exactRecipientArg(const QString &line) -> QString;
  /**
   * @brief The `-r` argument for one recipient line, as this backend's
   *        encryption hands it to gpg: the probe (probeKeys()) must reach
   *        what the encryption will. The native backend matches a bare
   *        address exactly (exactRecipientArg()).
   * @param line One recipient line.
   * @return The argument.
   */
  virtual auto recipientArgument(const QString &line) const -> QString {
    return exactRecipientArg(line);
  }
  /**
   * @brief List GPG keys.
   * @param keystring Search pattern.
   * @param secret Include secret keys.
   * @return List of matching keys.
   */
  auto listKeys(const QString &keystring = "", bool secret = false)
      -> QList<UserInfo>;
  /**
   * @brief Update environment for subprocesses.
   */
  void updateEnv();

  /**
   * @brief Most bytes of plaintext a gpg decryption may produce.
   *
   * An OpenPGP message is compressed, so a small entry in a shared store can
   * decompress to gigabytes; gpg stops at this many (--max-output) instead of
   * filling QtPass's memory. Far above any real entry.
   */
  static constexpr qint64 kMaxPlaintextBytes = 64LL * 1024 * 1024;

  /**
   * @brief The gpg options that enforce kMaxPlaintextBytes.
   * @return "--max-output" and the limit, for a gpg decryption's arguments.
   */
  static auto maxOutputArgs() -> QStringList;

  // Static helpers
  /**
   * @brief Resolve the gpgconf command to kill agents.
   * @param gpgPath Path to gpg executable.
   * @return Resolved command with program and arguments.
   */
  static auto resolveGpgconfCommand(const QString &gpgPath)
      -> ResolvedGpgconfCommand;
  /**
   * @brief Get .gpg-id file path for a password file.
   * @param for_file Path to password file.
   * @param passStore Root directory of the password store.
   * @return Path to .gpg-id file.
   */
  static auto getGpgIdPath(const QString &for_file, const QString &passStore)
      -> QString;
  /**
   * @brief Why pass would read a `.gpg-id` differently from QtPass, if it
   * would.
   *
   * pass reads the list with `while read -r`, which keeps NUL-free bytes as
   * they are, strips only blanks and tabs, and drops a last line without a
   * line feed. QtPass decodes UTF-8 (losing a byte-order mark and invalid
   * bytes) and trims every kind of whitespace. A line that starts with a
   * dash is refused as well: pass 1.7.4 hands the lines to
   * `gpg --list-keys` without a `--` when it re-encrypts, so gpg takes such a
   * line as an option.
   * @param contents The file's bytes.
   * @return The first difference, as a phrase for a message; empty when
   *         both read the same recipients.
   */
  static auto passReadsDifferently(const QByteArray &contents) -> QString;
  /**
   * @brief Get list of recipients for a password file.
   * @param for_file Path to password file.
   * @param passStore Root directory of the password store.
   * @return List of recipient key IDs.
   */
  static auto getRecipientList(const QString &for_file,
                               const QString &passStore) -> QStringList;
  /**
   * @brief Get recipients as string.
   * @param for_file Path to password file.
   * @param passStore Root directory of the password store.
   * @param separator Separator between recipients.
   * @param count Pointer to store recipient count.
   * @return List of recipient key IDs.
   */
  static auto getRecipientString(const QString &for_file,
                                 const QString &passStore,
                                 const QString &separator = " ",
                                 int *count = nullptr) -> QStringList;

  /**
   * @brief Whether this backend has nothing queued or running.
   * @return true when no command waits or runs.
   */
  [[nodiscard]] auto isIdle() const -> bool { return exec.isIdle(); }

  /**
   * @brief Refuse a delete while a Git pull is queued or running.
   *
   * A delete checks at call time that its target is no link and lies under
   * none. A pull still in flight can make it one after that check, and the
   * delete, queued behind the pull, would then run through the link. Says
   * so (critical()) when it refuses; the caller ends its own operation.
   * @return true when a pull is in flight and the delete must not go on.
   */
  [[nodiscard]] auto refusePendingPull() -> bool;
  /**
   * @brief Stop the queued command that is running now
   *        (Executor::stopRunning()); it then ends as a failed run.
   * @return Whether one was running.
   */
  auto stopRunning() -> bool { return exec.stopRunning(); }
  /**
   * @brief Which run is going (Executor::runningSerial()).
   * @return A number no other run had, or 0 when nothing runs.
   */
  [[nodiscard]] auto runningSerial() const -> quint64 {
    return exec.runningSerial();
  }
  /**
   * @brief What kind of command is running now.
   * @return Its Enums::PROCESS, or Enums::INVALID when nothing runs.
   */
  [[nodiscard]] auto runningProcess() const -> Enums::PROCESS {
    const int id = exec.runningId();
    return id >= 0 && id < Enums::PROCESS_COUNT
               ? static_cast<Enums::PROCESS>(id)
               : Enums::INVALID;
  }

  /**
   * @brief Whether a Git push of this backend is queued or running.
   * @return true while one waits or runs.
   */
  [[nodiscard]] auto isPushing() const -> bool {
    return exec.hasQueued(Enums::GIT_PUSH);
  }

protected:
  /**
   * @brief Translate @p path for the given @p exe when WSL-routed: wraps in
   * wslpath substitution, otherwise returns @p path unchanged.
   * @param path Native filesystem path.
   * @param exe Executable path (checked for "wsl " prefix).
   * @return Path suitable for the given executable.
   */
  auto translatePathForWsl(const QString &path, const QString &exe) const
      -> QString;
  /**
   * @brief The key IDs a gpg encryption to @p recipients reaches: a
   *        throwaway encryption outside the store, read back.
   * @param recipients The lines of a recipient list.
   * @param inStoreEnvironment As for gpgBlocking().
   * @return The (sub)key IDs; empty when gpg could not encrypt or did not
   *         say.
   */
  auto probeKeys(const QStringList &recipients, bool inStoreEnvironment)
      -> QSet<QString>;
  /**
   * @brief Run gpg blocking for the probe and its listings (probeKeys(),
   *        recipientIdsOf(), primaryKeysOf()).
   *
   * Each caller asks the keyring the encryption it checks will use. In the
   * store's environment (`env`, which carries a configured GnuPG home): an
   * Insert(), which runs through the executor, and pass. In the inherited
   * one: the native re-encryption (reencryptSingleFile()), which runs gpg
   * that way itself.
   * @param args The arguments.
   * @param out Receives stdout when not null.
   * @param inStoreEnvironment Run in `env` rather than the inherited
   *        environment.
   * @return gpg's exit code; -1 when it did not run.
   */
  auto gpgBlocking(const QStringList &args, QString *out,
                   bool inStoreEnvironment) -> int;
  /**
   * @brief The long key IDs @p file is encrypted to, from gpg's status lines
   *        (ENC_TO), which read the same in every language, unlike its
   *        messages.
   * @param file An entry or probe.
   * @param inStoreEnvironment As for gpgBlocking().
   * @return The IDs in upper case; empty when gpg could not tell.
   */
  auto recipientIdsOf(const QString &file, bool inStoreEnvironment)
      -> QStringList;
  /**
   * @brief Each ID's primary key fingerprint, from one listing of the
   *        keyring per run (@p primaries, filled on first use), so a key
   *        that rotated its encryption subkey is still the same reader.
   * @param ids Key or subkey IDs.
   * @param primaries The listing, ID to primary fingerprint.
   * @param inStoreEnvironment As for gpgBlocking(); the same for every call
   *        that shares @p primaries.
   * @param names When given, filled from that same listing with each
   *        primary fingerprint's first user ID.
   * @return The primaries; an ID the keyring does not know stays itself.
   */
  auto primaryKeysOf(const QSet<QString> &ids,
                     QHash<QString, QString> &primaries,
                     bool inStoreEnvironment,
                     QHash<QString, QString> *names = nullptr) -> QSet<QString>;
  /**
   * @brief The whole public keyring as keyLinesHeldTwice() reads it.
   * @param listing Receives the colon listing.
   * @param inStoreEnvironment As for keyLinesHeldTwice().
   * @return gpg's exit code; -1 when it did not start.
   */
  virtual auto fullKeyListing(QString *listing, bool inStoreEnvironment) -> int;
  /**
   * @brief Refuse, with critical(), a recipient list with a line that more
   *        than one key block holds (keyLinesHeldTwice()), or one that
   *        cannot be checked.
   * @param lines The lines of the list.
   * @param inStoreEnvironment As for keyLinesHeldTwice().
   * @return true when refused.
   */
  auto refuseKeyLinesHeldTwice(const QStringList &lines,
                               bool inStoreEnvironment = true) -> bool;

  /**
   * @brief Whether the insert that just failed had put its entry in the
   * store before a later step failed. The backend that writes the entry
   * knows; this default says no.
   * @return true when the failed insert's entry was written.
   */
  [[nodiscard]] virtual auto insertWritten() const -> bool { return false; }

  /**
   * @brief Execute external wrapper command.
   * @param id Process identifier.
   * @param app Executable path.
   * @param args Command arguments.
   * @param readStdout Capture stdout.
   * @param readStderr Capture stderr.
   */
  void executeWrapper(PROCESS id, const QString &app, const QStringList &args,
                      bool readStdout = true, bool readStderr = true);
  /**
   * @brief Generate random password from charset.
   * @param charset Character set.
   * @param length Password length.
   * @return Generated password.
   */
  auto generateRandomPassword(const QString &charset, unsigned int length)
      -> QString;
  /**
   * @brief Generate random number in range.
   * @param bound Upper bound (exclusive).
   * @return Random number.
   */
  auto boundedRandom(quint32 bound) -> quint32;
  /**
   * @brief Set or remove an environment variable.
   *
   * The @p key must include a trailing '=' character (e.g. "FOO="). This
   * convention anchors the lookup so that "FOO=" never accidentally matches
   * "FOOBAR=". Callers are responsible for appending the '='; the function
   * asserts and warns (but does not modify env) if the '=' is missing.
   *
   * @param key Variable name with trailing '=' (e.g. "PASSWORD_STORE_DIR=").
   * @param value New value; an empty string removes the variable entirely.
   */
  void setEnvVar(const QString &key, const QString &value);

  /**
   * @brief Pin byte-for-byte Git attributes for the store's encrypted files.
   *
   * Writes override lines for `*.gpg`, `.gpg-id` and `.gpg-id.sig` into the
   * store repository's private `info/attributes`, which outranks any in-tree
   * `.gitattributes`. A co-writer of a shared store can push a `.gitattributes`
   * (`*.gpg text`, `working-tree-encoding=...`, a filter) that makes Git
   * transform the ciphertext QtPass commits so it no longer decrypts. The
   * override disables those conversions. It goes into the repository Git
   * commits the store into: the store's own, the shared one of a worktree,
   * or a larger repository the store lies in, where the lines name only the
   * store's folder. Idempotent: the block is marked and rewritten only when
   * absent or changed.
   *
   * Runs at every updateEnv(), with Git off too, and everyone who can write
   * a synced store folder can write the `.git` in it. So `info/attributes`,
   * a `.git` file and `commondir` are read only as regular files of bounded
   * size, without following a link, and nothing is written where `info` or
   * the file is a link. A link under one of these names, and a FIFO, a
   * device or a larger file as `info/attributes` or `commondir`, are left
   * alone: nothing is pinned then.
   */
  void pinStoreGitAttributes();

  /**
   * @brief Execute wrapper with input.
   * @param id Process identifier.
   * @param app Executable path.
   * @param args Command arguments.
   * @param input Input to pass to stdin.
   * @param readStdout Capture stdout.
   * @param readStderr Capture stderr.
   */
  void executeWrapper(PROCESS id, const QString &app, const QStringList &args,
                      QString input, bool readStdout, bool readStderr);
  /**
   * @brief Hook invoked just before a wrapped command is dispatched.
   *
   * Default is a no-op; backends override it to wrap execution (e.g.
   * ImitatePass registers a transaction). Keeps the dispatch surface a
   * single non-virtual executeWrapper instead of an overridden one.
   * @param id Process identifier of the command about to run.
   */
  virtual void beforeExecute(PROCESS id);

protected slots:
  /**
   * @brief Handle process completion.
   * @param id Process identifier.
   * @param exitCode Process exit code.
   * @param out Standard output.
   * @param err Standard error.
   */
  virtual void finished(int id, int exitCode, const QString &out,
                        const QString &err);

private:
  void handleProcessError(PROCESS pid, int exitCode, const QString &out,
                          const QString &err);
  void handleGrepError(int exitCode, const QString &err);
  auto formatInsertError(const QString &friendly, const QString &err)
      -> QString;
  void emitProcessFinishedSignal(PROCESS pid, const QString &out,
                                 const QString &err);

signals:
  /**
   * @brief Emitted when a process error occurs.
   */
  void error(QProcess::ProcessError);
  /**
   * @brief Emitted before executing a command.
   */
  void startingExecuteWrapper();
  /**
   * @brief Emit status message.
   * @param msg Status text.
   * @param timeout Display duration in milliseconds.
   */
  void statusMsg(const QString &msg, int timeout);
  /**
   * @brief Emit critical error.
   * @param title Error dialog title.
   * @param message Error description.
   */
  void critical(const QString &title, const QString &message);

  /**
   * @brief Emitted on process error exit.
   * @param exitCode Process exit code.
   * @param err Error message or stderr output.
   */
  void processErrorExit(int exitCode, const QString &err);

  /**
   * @brief Emitted when an Insert() fails after it started a process,
   *        alongside the generic processErrorExit(); lets the password
   *        dialog keep what was typed and say why, without reacting to any
   *        other command failing meanwhile.
   * @param err What gpg or pass reported.
   * @param written true when this insert did put the entry in the store and
   *        only a later step (git add or commit) failed.
   */
  void insertFailed(const QString &err, bool written);

  /**
   * @brief Emitted when any operation finishes.
   * @param out Standard output from the process.
   * @param err Standard error from the process.
   */
  void finishedAny(const QString &out, const QString &err);
  /**
   * @brief Emitted when any operation finishes with process ID for filtering.
   * @param out Standard output from the process.
   * @param err Standard error from the process.
   * @param pid Process identifier for filtering/display.
   */
  void finishedAnyWithPid(const QString &out, const QString &err,
                          Enums::PROCESS pid);
  /**
   * @brief Emitted when Git init finishes.
   * @param out Standard output.
   * @param err Standard error.
   */
  void finishedGitInit(const QString &out, const QString &err);
  /**
   * @brief Emitted when Git pull finishes.
   * @param out Standard output.
   * @param err Standard error.
   */
  void finishedGitPull(const QString &out, const QString &err);
  /**
   * @brief Emitted when Git push finishes.
   * @param out Standard output.
   * @param err Standard error.
   */
  void finishedGitPush(const QString &out, const QString &err);
  /**
   * @brief Emitted when show finishes.
   * @param out Decrypted password file content.
   */
  void finishedShow(const QString &out);
  /**
   * @brief Emitted when OTP generation finishes.
   * @param out Generated OTP value.
   */
  void finishedOtpGenerate(const QString &out);
  /**
   * @brief Emitted when insert finishes.
   * @param out Standard output.
   * @param err Standard error.
   */
  void finishedInsert(const QString &out, const QString &err);
  /**
   * @brief Emitted when remove finishes.
   * @param out Standard output.
   * @param err Standard error.
   */
  void finishedRemove(const QString &out, const QString &err);
  /**
   * @brief Emitted when init finishes.
   * @param out Standard output.
   * @param err Standard error.
   */
  void finishedInit(const QString &out, const QString &err);
  /**
   * @brief Emitted when move finishes.
   * @param out Standard output.
   * @param err Standard error.
   */
  void finishedMove(const QString &out, const QString &err);
  /**
   * @brief Emitted when copy finishes.
   * @param out Standard output.
   * @param err Standard error.
   */
  void finishedCopy(const QString &out, const QString &err);
  /**
   * @brief Emitted when generate finishes.
   * @param out Standard output.
   * @param err Standard error.
   */
  void finishedGenerate(const QString &out, const QString &err);
  /**
   * @brief Emitted when GPG key generation finishes.
   * @param out Standard output.
   * @param err Standard error.
   */
  void finishedGenerateGPGKeys(const QString &out, const QString &err);
  /**
   * @brief Emitted when grep finishes with matching results.
   * @param results List of (entry path, matching lines) pairs.
   */
  void finishedGrep(const QList<QPair<QString, QStringList>> &results);
};

/**
 * @brief Maps GPG stderr (which may include --status-fd 2 tokens) to a
 * translated user-friendly encryption error string.
 *
 * Checks machine-readable [GNUPG:] status tokens first (locale-independent),
 * then falls back to case-insensitive substring matching for GPG builds that
 * do not emit status tokens. Returns an empty string when no known pattern
 * matches.
 *
 * Declared here so it can be exercised by unit tests without linking the full
 * Pass object.
 */
QString gpgErrorMessage(const QString &err);

/**
 * @brief Parses 'pass grep' raw output into (entry, matches) pairs.
 *
 * Declared here so it can be exercised by unit tests without linking the full
 * Pass object.
 */
QList<QPair<QString, QStringList>> parseGrepOutput(const QString &rawOut);

#endif // SRC_PASS_H_
