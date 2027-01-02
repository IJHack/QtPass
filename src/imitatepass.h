// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief ImitatePass, the backend that does what `pass` does by running gpg
 * and git itself.
 */
#ifndef SRC_IMITATEPASS_H_
#define SRC_IMITATEPASS_H_

#include "entryrecord.h"
#include "gpgidsigner.h"
#include "nativegrep.h"
#include "pass.h"
#include "simpletransaction.h"
#include <QQueue>
#include <QSet>
#include <QTemporaryDir>

#include <atomic>
#include <memory>
#include <optional>

class QRegularExpression;
class QThread;

/**
 * @class ImitatePass
 * @ingroup backend
 * @brief Implementation that imitates 'pass' when the real tool is unavailable.
 *
 * ImitatePass provides a complete password store implementation using direct
 * GPG operations when 'pass' is not installed or not enabled. It handles:
 * - Direct GPG encryption/decryption
 * - Git operations via direct subprocess calls
 * - GPG key management and recipient lists
 * - File-based password storage (.gpg files)
 * - Re-encryption when recipients change
 *
 * This is used as a fallback when RealPass cannot be initialized.
 */
class ImitatePass : public Pass {
  Q_OBJECT

  friend class tst_util;
  friend class tst_imitatepass;

protected:
  /**
   * @brief The signer for this store's `.gpg-id`, bound to the configured gpg
   * and signing keys and to execBlocking(), so a verification on the
   * re-encryption worker can be interrupted like every other gpg run there.
   * @return A signer; cheap to build, valid while m_settings is.
   */
  auto gpgIdSigner() -> GpgIdSigner;
  /**
   * @brief Read a `.gpg-id`, verify its detached signature and parse the
   * recipients from the bytes that were verified.
   *
   * One read serves both the check and the parse, so a file swapped in
   * between cannot smuggle in a recipient the signature never covered.
   * @param gpgIdFile The `.gpg-id`.
   * @param recipients Receives the recipients; empty on failure.
   * @param why Receives, if not null, what to tell the user on failure: a
   *        bad signature, or a signed list older than one accepted before
   *        (GpgIdGeneration).
   * @return false when the file cannot be read, the signature is bad or the
   *         list is a rollback (with a signing key configured). true
   *         otherwise, also for an empty list; the caller decides what an
   *         empty list means.
   */
  auto loadVerifiedRecipients(const QString &gpgIdFile, QStringList *recipients,
                              QString *why = nullptr) -> bool;
  /**
   * @brief Write the enabled recipients to a .gpg-id, atomically: a write
   * that fails halfway (full disk, dead network share) leaves the previous
   * file in place instead of a truncated list that would then be signed
   * and encrypted to.
   * @param gpgIdFile Path to .gpg-id file.
   * @param users List of recipients.
   * @param written Receives the exact bytes written, if not null: what the
   *        signature is then made over.
   * @return true when the file was written; false after reporting through
   *         critical().
   */
  auto writeGpgIdFile(const QString &gpgIdFile, const QList<UserInfo> &users,
                      QByteArray *written = nullptr) -> bool;
  /**
   * @brief Sign a `.gpg-id` with the configured key and verify the result;
   * failures are reported through critical().
   * @param gpgIdFile Path to .gpg-id file.
   * @param contents The bytes just written as that file: the signature is
   *        made over these, not over whatever is under the name by then.
   * @return true on success, false on failure.
   */
  auto signGpgIdFile(const QString &gpgIdFile, const QByteArray &contents)
      -> bool;
  /**
   * @brief Refuse a folder, or a `.gpg-id`/`.gpg-id.sig` in it, that is a
   * link: writing there would reach outside the store.
   * @param path The folder, with its trailing separator.
   * @return Whether it was refused (and the user told).
   */
  auto refuseLinkedGpgIdFolder(const QString &path) -> bool;
  /**
   * @brief The recipients to encrypt @p file to: its folder's `.gpg-id`,
   * verified when a signing key is set.
   * @param file The entry, absolute.
   * @param recipients Receives the key IDs.
   * @return false when there are none to use (the user was told why).
   */
  auto recipientsForEntry(const QString &file, QStringList *recipients) -> bool;
  /**
   * @brief The file a copy of @p src to @p dest writes: what
   * resolveMoveDestination() makes of @p dest. Refused (the user told why)
   * when that refuses, when it is a link or the source itself, or when it is
   * taken and @p force is off.
   * @param src The entry to copy.
   * @param dest The path the copy is to have.
   * @param force Whether an existing entry may be replaced.
   * @return The file, or an empty string when refused.
   */
  auto copyDestination(const QString &src, const QString &dest, bool force)
      -> QString;
  /**
   * @brief Put the generation header on a list that is about to be signed:
   * reserve a generation above what this device accepted and what the
   * verified list on disk says, and bind the list to its folder, so no older
   * or relocated signed list comes back.
   * @param gpgIdFile The `.gpg-id` being written.
   * @param signer Its signer, which verifies the list on disk.
   * @param contents The key IDs, one per line; receives the header too.
   * @return false when no generation could be reserved (the user was told);
   * an unrecordable list must not be written, it would let the old one back.
   */
  auto addGenerationHeader(const QString &gpgIdFile, const GpgIdSigner &signer,
                           QByteArray *contents) -> bool;
  /**
   * @brief Bring the signature in line with the list just written: a new one
   * when signing is on, the old one removed when it is off (pass and other
   * clients would reject the new list under it).
   * @param gpgIdFile The `.gpg-id` that was written.
   * @param written Its bytes, which are what gets signed.
   * @param signer Whether and with which keys to sign.
   * @param useGit Whether the store is a Git repository QtPass manages.
   * @param sigToCommit Receives the signature file to commit, if any.
   * @return false when signing or removing failed (the user was told).
   */
  auto settleSignature(const QString &gpgIdFile, const QByteArray &written,
                       const GpgIdSigner &signer, bool useGit,
                       QString *sigToCommit) -> bool;
  /**
   * @brief Stage a `.gpg-id` and, when given, its `.sig`, and commit both in
   * one commit, so no commit in the history has a recipient list without
   * the signature that covers it. Nothing is committed when neither file
   * changed.
   * @param gpgIdFile Absolute path of the `.gpg-id`.
   * @param gpgIdSigFile Absolute path of the `.gpg-id.sig`, or empty when no
   *        signing key is configured.
   * @param out Receives the concatenated stdout of the git commands.
   * @param err Receives the concatenated stderr of the git commands.
   * @return Exit code of the first failing git command, 0 on success.
   */
  auto gitAddGpgId(const QString &gpgIdFile, const QString &gpgIdSigFile,
                   QString *out, QString *err) -> int;
  /**
   * @brief How a commit message names a file of the store: relative to the
   * store, without `.gpg` ("work/bank", "work/.gpg-id"), never the local
   * path, which the shared history would carry to everyone.
   * @param path Absolute path, normally inside the store.
   * @return The store-relative name; for a path outside the store, its
   *         file name alone.
   */
  [[nodiscard]] auto commitName(const QString &path) const -> QString;
  /**
   * @brief Check whether git already tracks a file in the store.
   * @param file Absolute path inside the password store.
   * @return true when the file is in the git index.
   */
  auto gitTracks(const QString &file) -> bool;
  /**
   * @brief Whether git is sure it tracks nothing at or under a path.
   *
   * `git ls-files --error-unmatch` exits 1 when no tracked file matches;
   * any other failure (a damaged or locked index, git not starting) is not
   * an answer, and a caller that would delete on "nothing tracked" must
   * not take it for one.
   * @param file Absolute path inside the password store.
   * @return true only when git answered that nothing there is tracked.
   */
  auto gitTracksNothingAt(const QString &file) -> bool;
  /**
   * @brief The start of a `git commit` for the store: "commit", and "-S"
   * when git config pass.signcommits is true there, as pass signs its own.
   * @return The arguments, to which the message and paths are appended.
   */
  auto commitArgs() -> QStringList;
  /**
   * @brief Recipients for the directory of @p file, from its verified
   * `.gpg-id`.
   * @param file Password file path.
   * @param verified Cache of `.gpg-id` path to the recipients its verified
   *        contents held; a hit skips gpg and reuses exactly that list.
   * @param gpgId Output parameter for recipient key IDs, sorted.
   * @return true on success, false when the file is unreadable or its
   *         signature is bad (reported through critical()).
   */
  auto verifyGpgIdForDir(const QString &file,
                         QHash<QString, QStringList> &verified,
                         QStringList &gpgId) -> bool;
  /**
   * @brief Create git backup commit before re-encryption.
   * @return true if backup created or not needed, false if backup failed.
   */
  auto createBackupCommit() -> bool;
  /**
   * @brief Whether a change the backup commit would record came from the
   * remote rather than from the user: an entry whose bytes are a version
   * some remote-tracking branch has had at that path, or whose removal
   * one of them made.
   *
   * A pull that stopped mid-checkout writes such files and leaves HEAD
   * where it was; pullBeforeReencrypt() sees that in its own run, but not
   * the leftovers of an earlier pull (auto-pull off, or a later pull that
   * went through). An entry the user wrote is encrypted afresh, so its
   * bytes are in no commit.
   * @param known Set to false when git could not answer; the result is
   *        then false and says nothing.
   * @return true when at least one such change is in the store.
   */
  auto changesFromTheRemote(bool *known) -> bool;
  /**
   * @brief Read recipients from file.
   * @param fileName Path to file.
   * @return List of key IDs.
   */
  auto getKeysFromFile(const QString &fileName) -> QStringList;
  /**
   * @brief The primary keys behind key IDs from an entry (ENC_TO).
   * @param ids Long key IDs of encryption subkeys.
   * @param primaries Key ID to primary fingerprint, filled from one key
   *        listing on first use.
   * @param names Primary fingerprint to its first user ID, filled with it.
   * @return The fingerprints; a key ID gpg does not know is left out.
   */
  auto primaryKeysOf(const QStringList &ids, QHash<QString, QString> &primaries,
                     QHash<QString, QString> &names) -> QSet<QString>;
  /**
   * @brief The primary keys gpg encrypts to for @p recipients, found by a
   * throwaway encryption outside the store with the arguments a real one
   * uses, so groups, `!` suffixes and key lookups count as `-r` makes them.
   * @param recipients A recipient list.
   * @param primaries As for primaryKeysOf().
   * @param names As for primaryKeysOf().
   * @param lookUp Whether gpg may look keys up (auto-key-locate, WKD) as a
   *        real encryption would; false for a list being replaced, whose
   *        removed recipients should not be fetched over the network.
   * @return The fingerprints; nothing when gpg cannot encrypt to the list.
   */
  auto keysEncryptedTo(const QStringList &recipients,
                       QHash<QString, QString> &primaries,
                       QHash<QString, QString> &names, bool lookUp = true)
      -> std::optional<QSet<QString>>;
  /**
   * @brief SHA-256 of an entry's bytes, read as a regular file without
   * following a link.
   * @param file The entry, absolute.
   * @return The hash; empty when it cannot be read so.
   */
  auto entryHash(const QString &file) const -> QByteArray;
  /**
   * @brief entryHash() of the entries under a folder that its list applies
   * to, hidden ones included, as the re-encryption walks them. Not those
   * below a `.gpg-id` of their own.
   * @param folder The folder, absolute.
   * @return The hashes by cleaned path.
   */
  auto entryHashesUnder(const QString &folder) const
      -> QHash<QString, QByteArray>;
  /**
   * @brief Re-encrypt single file with new recipients.
   * @param fileName File to re-encrypt.
   * @param recipients New recipient key IDs.
   * @param why Receives, for a failure the user can act on (the new
   * ciphertext could not be put under the entry's name), the reason for the
   * run's summary; left empty for a gpg failure, which is logged.
   * @return true on success, false on failure.
   */
  auto reencryptSingleFile(const QString &fileName,
                           const QStringList &recipients, QString *why) -> bool;
  /**
   * @brief Decrypt @p fileName for re-encryption.
   *
   * Bytes, not text: an entry that is not UTF-8 (a Latin-1 password, a
   * binary key) went through QString before, and every such byte came back
   * as U+FFFD in the re-encrypted entry.
   * The entry is read without following a link and given to gpg on
   * stdin, so a link put under its name since the run listed it is refused.
   * @param fileName The entry to read.
   * @param plaintext Receives exactly what gpg printed.
   * @param why Set when the entry is no longer a regular file; may be null.
   * @return Whether gpg decrypted it to something.
   */
  auto decryptEntry(const QString &fileName, QByteArray *plaintext,
                    QString *why) -> bool;
  /**
   * @brief Encrypt @p plaintext to @p recipients, into @p output.
   * @param output Where gpg writes the ciphertext; outside the store.
   * @param recipients The keys to encrypt to; gpg.conf adds none.
   * @param plaintext The bytes to encrypt, fed on stdin.
   * @return Whether gpg wrote the ciphertext.
   */
  auto encryptFor(const QString &output, const QStringList &recipients,
                  const QByteArray &plaintext) -> bool;
  /**
   * @brief Decrypt @p ciphertext again and compare it with @p plaintext,
   * byte for byte, so nothing replaces an entry until it is known to hold
   * what it held.
   * @param ciphertext The file gpg just wrote.
   * @param plaintext What it must decrypt to.
   * @return Whether it does.
   */
  auto ciphertextHolds(const QString &ciphertext, const QByteArray &plaintext)
      -> bool;
  /**
   * @brief Stage and commit a re-encrypted entry, when the store is a Git
   * repository QtPass manages.
   * @param fileName The entry that was replaced.
   * @return Whether the repository is up to date with the file; false makes
   * the run count the file as failed, so a partial store is not pushed.
   */
  auto commitReencrypted(const QString &fileName) -> bool;
  /**
   * @brief Refuse a forced move or copy with a folder at either end, with
   *        a message: the user's yes was to one entry replacing another.
   * @param src Cleaned source path.
   * @param dest Cleaned destination as the caller handed it over.
   * @param force Whether the caller asks to replace what is there.
   * @param title Title of the message: the move's or the copy's.
   * @return true when refused.
   */
  auto refuseForcedOntoFolder(const QString &src, const QString &dest,
                              bool force, const QString &title) -> bool;
  /**
   * @brief The entries in a folder, to know the folder again after a move.
   * @param folder The folder, absolute.
   * @return entryHash() of every regular `*.gpg` file below it, hidden
   *         ones and those in hidden folders too, by its path relative to
   *         the folder.
   */
  auto entriesBelow(const QString &folder) const -> QHash<QString, QByteArray>;
  /**
   * @brief Whether a folder holds an entry that it did not hold earlier:
   *        what a moved folder must not, where it landed.
   * @param folder The folder, as it is now.
   * @param entries What entriesBelow() gave for it before the move.
   * @return true when an entry is there under a name that was not, with
   *         other bytes than it had, or that cannot be read. Entries that
   *         are gone do not count: a delete may have run in between.
   */
  auto holdsAnotherEntry(const QString &folder,
                         const QHash<QString, QByteArray> &entries) const
      -> bool;
  /**
   * @brief Where a move or copy of @p src to @p dest puts it, or why not.
   *
   * @p dest is the path the item has afterwards, never a folder to put it
   * in: an entry gets `.gpg` appended unless it has it, a folder keeps the
   * name as given. Nothing that exists there is entered or replaced, except
   * an entry by an entry with @p force, and the source itself under another
   * spelling of its name (a rename in case only on a file system that
   * ignores case). The folder it goes into must exist.
   * @param src The entry file or folder, absolute and clean.
   * @param dest The path it is to have, absolute and clean.
   * @param force The user's yes to replacing the entry at that path.
   * @param why Set to the reason when refused; left alone when @p dest is
   *        the source's own path, where there is nothing to do.
   * @return The path it gets; empty when refused or nothing is to do.
   */
  auto resolveMoveDestination(const QString &src, const QString &dest,
                              bool force, QString *why = nullptr) -> QString;

public:
  /**
   * @brief Execute git move operation.
   * @param src Source path.
   * @param destFile Destination path.
   * @param force Overwrite existing.
   */
  void executeMoveGit(const QString &src, const QString &destFile, bool force);

  /**
   * @brief Commit one path to git.
   * @param file Changed file path.
   * @param msg Commit message.
   */
  void gitCommit(const QString &file, const QString &msg);
  /**
   * @brief Commit these paths and nothing else: a change someone staged
   * meanwhile stays staged, out of a commit autoPush would send.
   * @param files Changed paths (a moved entry's old and new path).
   * @param msg Commit message.
   */
  void gitCommit(const QStringList &files, const QString &msg);

  /**
   * @brief Execute git command.
   * @param id Process identifier.
   * @param args Git arguments.
   * @param input Input to stdin.
   * @param readStdout Capture stdout.
   * @param readStderr Capture stderr.
   */
  void executeGit(PROCESS id, const QStringList &args,
                  QString input = QString(), bool readStdout = true,
                  bool readStderr = true);
  /**
   * @brief Git is enabled and an executable is configured.
   * @return true when git commands can actually run.
   */
  auto gitConfigured() const -> bool;
  /**
   * @brief gitConfigured() plus a status message when git is enabled but
   * no executable is configured.
   * @return true when git commands can actually run.
   */
  auto gitReady() -> bool;
  /**
   * @brief Execute GPG command.
   * @param id Process identifier.
   * @param args GPG arguments.
   * @param input Input to stdin.
   * @param readStdout Capture stdout.
   * @param readStderr Capture stderr.
   */
  void executeGpg(PROCESS id, const QStringList &args,
                  QString input = QString(), bool readStdout = true,
                  bool readStderr = true);

  /**
   * @class TransactionHelper
   * @brief RAII helper for wrapping operations in transactions.
   */
  class TransactionHelper {
    /** @brief The transaction being bracketed; not owned. */
    SimpleTransaction *m_transaction;
    /** @brief What the transaction reports as once its last step ends. */
    PROCESS m_result;

  public:
    /**
     * @brief Start transaction.
     * @param trans Transaction object.
     * @param result Result code on commit.
     */
    TransactionHelper(SimpleTransaction *trans, PROCESS result)
        : m_transaction(trans), m_result(result) {
      m_transaction->transactionStart();
    }
    /**
     * @brief End transaction on destruction.
     */
    ~TransactionHelper() { m_transaction->transactionEnd(m_result); }
  };

protected:
  /// storeEnvironment() as it was when the worker started; the worker's
  /// processes run in it.
  QProcessEnvironment m_reencryptEnv;
  /**
   * @brief Executor::executeBlocking() for the re-encryption helpers.
   *
   * Runs in the store's environment (storeEnvironment(); on the worker, the
   * copy taken when it started), which carries the git ceiling QtPass's own
   * does not. On the owning thread this is a plain blocking run. On the worker
   * thread it hands m_reencryptCancel to the cancellable executeBlocking()
   * overload: nothing is started once the flag is set, and a process that is
   * running when it gets set is terminated (then killed) by the worker thread,
   * which is what lets cancelReencryptPath() and the destructor interrupt an
   * active gpg or git without touching its QProcess or pid.
   * @param app The program.
   * @param args Its arguments.
   * @param input What to write to its stdin.
   * @param process_out Receives stdout, if not null.
   * @param process_err Receives stderr, if not null.
   * @return Exit code, or -1 when refused, failed to start or interrupted.
   */
  [[nodiscard]] auto execBlocking(const QString &app, const QStringList &args,
                                  const QString &input = QString(),
                                  QString *process_out = nullptr,
                                  QString *process_err = nullptr) -> int;
  /**
   * @brief Overload capturing stdout (and stderr) without stdin input.
   * @param app The program.
   * @param args Its arguments.
   * @param process_out Receives stdout.
   * @param process_err Receives stderr, if not null.
   * @return As the overload above.
   */
  [[nodiscard]] auto execBlocking(const QString &app, const QStringList &args,
                                  QString *process_out,
                                  QString *process_err = nullptr) -> int;
  /**
   * @brief execBlocking() on bytes (Executor::executeBlockingRaw()), for an
   * entry's plaintext, which need not be UTF-8.
   * @param app The program.
   * @param args Its arguments.
   * @param input Bytes to write to its stdin (empty = none).
   * @param process_out Receives stdout as written, if not null.
   * @return As execBlocking().
   */
  [[nodiscard]] auto execBlockingRaw(const QString &app,
                                     const QStringList &args,
                                     const QByteArray &input,
                                     QByteArray *process_out) -> int;
  /**
   * @brief Give @p process the environment for the calling thread: the
   * store's on the owning thread, the re-encryption run's on its worker.
   * @param process The process to set up.
   * @return The cancel flag to pass on: null on the owning thread, the
   *         re-encryption run's on the worker.
   */
  auto prepareBlocking(QProcess &process) -> const std::atomic_bool *;
  /**
   * @brief Run git with `-C <store>` in the store, blocking.
   * @param args The git arguments (without the executable or `-C`).
   * @param out Receives stdout; may be null.
   * @return true when git ran and exited 0 (git on and configured).
   */
  auto storeGit(const QStringList &args, QString *out) -> bool override;
  /**
   * @brief Handle process completion.
   * @param id Process identifier.
   * @param exitCode Process exit code.
   * @param out Standard output from the process.
   * @param err Standard error from the process.
   */
  void finished(int id, int exitCode, const QString &out,
                const QString &err) override;

  /**
   * @brief Whether the failed insert had placed its entry (see
   * placeEncryptedFile()) before a later git step failed.
   * @param err Not needed: the placement is known, not inferred.
   * @return true when the entry is in the store.
   */
  [[nodiscard]] auto insertWritten(const QString &err) const -> bool override {
    Q_UNUSED(err);
    return m_insertPlaced;
  }

  /**
   * @brief Open a transaction for every execution.
   *
   * In native (imitate) mode each wrapped command is a git/gpg transaction;
   * register it before the subprocess runs.
   * @param id Process identifier.
   */
  void beforeExecute(PROCESS id) override;

public:
  /**
   * @brief Construct the backend and connect its content search.
   */
  ImitatePass();
  /**
   * @brief Cancel a running content search, and cancel and join a running
   * re-encryption worker, before the members they use go away.
   */
  ~ImitatePass() override;

  // Git operations
  /**
   * @brief Initialize Git repository.
   */
  void GitInit() override;
  /**
   * @brief Pull from remote.
   */
  void GitPull() override;
  /**
   * @brief Run git pull in the store and wait for it, at most @p timeoutMs.
   * @param timeoutMs Most milliseconds to wait (Pass::kBlockingPullMs).
   */
  void GitPull_b(int timeoutMs) override;
  /**
   * @brief Push to remote. While a re-encryption runs the push is held
   * (Users ▸ OK and a copy ask for it as soon as their commit is made, before
   * the worker is done) and made when the run ends with every file
   * re-encrypted; after a failed or cancelled run nothing is pushed.
   */
  void GitPush() override;

  // Password operations
  /**
   * @brief Show decrypted password.
   * @param file Path to the password file relative to store root.
   */
  void Show(QString file) override;
  /**
   * @brief Insert new password.
   * @param file Path to the password file.
   * @param newValue Password content to store.
   * @param overwrite true to overwrite an existing file.
   */
  void Insert(QString file, QString newValue, bool overwrite) override;
  auto readersAnEditWouldAdd(const QString &file) -> EditReaders override;
  auto readersANewEntryWouldGet(const QString &file) -> QStringList override;
  /**
   * @brief Remove password.
   * @param file Path to the file or directory to remove.
   * @param isDir true if removing a directory.
   */
  void Remove(QString file, bool isDir) override;
  /**
   * @brief Initialize store.
   *
   * Writes (and signs) the folder's `.gpg-id`, commits it when Git is used
   * and re-encrypts the folder to it. When that commit fails the entries are
   * still re-encrypted, without any Git step, and a critical() afterwards
   * says the change is not committed and whether the re-encryption
   * completed. Nothing is written while `.gpg-id` or `.gpg-id.sig` is
   * there as something other than a regular file (a folder).
   * @param path Root path of the password store.
   * @param users List of recipient GPG keys.
   */
  void Init(QString path, const QList<UserInfo> &users) override;

protected:
  /**
   * @brief Pass::fullKeyListing() in the calling thread's environment, so a
   *        re-encryption run's worker lists the store's keyring.
   * @param listing Receives the colon listing.
   * @return As Pass::fullKeyListing().
   */
  auto fullKeyListing(QString *listing) -> int override;

public:
  /**
   * @brief Re-encrypt entire directory.
   *
   * Emits startReencryptPath() synchronously, then runs the scan and the
   * per-file gpg calls on a worker thread. Progress is reported through
   * reencryptProgress(); per-file failures are collected and reported in a
   * single critical() once the run is over, followed by endReencryptPath().
   * A second call while a run is active is ignored. Dot-named entries
   * (`.env.gpg`) are re-encrypted too, as with `pass init`; hidden folders
   * (`.git`, `.stversions`) are not entered.
   * @param dir Directory path, or one entry's `.gpg` file (a move
   *        re-encrypts what it moved, not the folder around it).
   */
  void reencryptPath(const QString &dir);
  /**
   * @brief Re-encrypt @p dir under @p settings, the current profile's.
   *
   * This backend re-encrypts also when pass is the active one, and then is
   * not re-initialised on a profile switch: without this it would decrypt
   * the current profile's entries and encrypt them to the recipients and
   * signing policy of the profile it last ran for. The settings are taken
   * only when no run is active, so a running one keeps its own.
   * @param dir Directory path.
   * @param settings The current settings.
   */
  void reencryptPath(const QString &dir, const AppSettings &settings);
  /**
   * @brief Ask a running reencryptPath() to stop.
   *
   * Only sets a flag. The worker starts no further gpg or git process, and
   * the one it is blocked on (gpg waiting on pinentry, say) is terminated by
   * the worker itself, and killed if it is still running after a short grace
   * period, so the cancel takes effect promptly rather than after the current
   * file. The store stays
   * consistent: reencryptSingleFile() only replaces a file once the new
   * ciphertext is verified, so an interrupted file is left untouched, or
   * already re-encrypted but not yet committed when git was the process that
   * was interrupted. The remaining files are left untouched and the
   * interrupted file is not reported as a failure. endReencryptPath() is
   * still emitted when the worker has stopped.
   */
  void cancelReencryptPath();
  /**
   * @brief Re-encrypt @p files in @p dir after the user agreed to it.
   *
   * A run leaves alone an entry encrypted to other keys than its folder had
   * (unexpectedRecipients()): someone who can read one folder could have
   * copied it in from a folder they cannot read, and re-encrypting it would
   * hand them its plaintext. This runs @p dir again with @p files taken as
   * they are.
   * Only entries the last run named, each only while its bytes are those it
   * was named with; the run takes those and nothing else.
   * @param dir The folder of the run that found them.
   * @param files The entries, as unexpectedRecipients() named them.
   * @param settings The current settings, as for reencryptPath().
   */
  void reencryptAlso(const QString &dir, const QStringList &files,
                     const AppSettings &settings);

signals:
  /**
   * @brief A reencryptPath() run is about to start its worker thread.
   *
   * The main window disables the interface and shows a progress dialog
   * with a Cancel button on it. Always followed by endReencryptPath().
   */
  void startReencryptPath();
  /**
   * @brief A reencryptPath() run is over, whether it finished, failed, was
   * cancelled or was refused; the main window releases the interface.
   *
   * Also emitted without a preceding startReencryptPath() when the folder
   * is refused before anything starts.
   */
  void endReencryptPath();
  /**
   * @brief Re-encryption progress: @p current of @p total files checked.
   *
   * Emitted from the worker thread; connect with a queued (or automatic)
   * connection.
   * @param current Number of files checked so far, including this one.
   * @param total Total number of files found by the scan.
   */
  void reencryptProgress(int current, int total);
  /**
   * @brief A run left @p files alone: re-encrypting one would let someone
   * on its folder's list read it who cannot now, and whom the change of the
   * list did not add. An entry copied in from a folder they cannot read
   * must not reach them without the user's say. reencryptAlso() takes them
   * once the user agreed. Emitted after endReencryptPath().
   * @param dir The folder of the run.
   * @param files The entries left alone, absolute.
   * @param details For each, who would gain it, and who was removed from
   *        the list and still reads it (the run then holds the automatic
   *        push).
   */
  void unexpectedRecipients(const QString &dir, const QStringList &files,
                            const QStringList &details);

  // Pass interface
public:
  /**
   * @brief Move password file.
   *
   * As `pass mv`, what moved is then re-encrypted for the recipients where
   * it landed, when another `.gpg-id` applies there than where it came from
   * (a folder with its own list takes that along): see reencryptMoved().
   * With Git that happens once the queued git mv has run. No message box
   * opens while the move's Git commands are being queued.
   *
   * @p dest is the path the item has afterwards, as
   * resolveMoveDestination() reads it, never a folder to put it in. A move
   * to a name that is a folder already is refused, whatever is moved and
   * forced or not: git mv would put the item inside that folder, and what
   * the folder held would pass for what the user moved. A forced move with
   * a folder at either end is refused as well. Every refusal is shown.
   * @param src Source path.
   * @param dest The path it is to have.
   * @param force true to overwrite existing destination.
   */
  void Move(const QString src, const QString dest, const bool force) override;
  /**
   * @brief Copy password file.
   * @param src Source path.
   * @param dest Destination path.
   * @param force true to overwrite existing destination.
   */
  void Copy(const QString src, const QString dest, const bool force) override;
  /**
   * @brief Search all password content by GPG-decrypting each .gpg file.
   *
   * Pattern is interpreted as a QRegularExpression (PCRE-like); RealPass::Grep
   * uses the same search, so both backends match alike.
   *
   * @param pattern Search pattern (QRegularExpression).
   * @param caseInsensitive true for case-insensitive search.
   */
  void Grep(QString pattern, bool caseInsensitive) override;
  /**
   * @brief Stop the running search (NativeGrep::cancel()).
   */
  void CancelGrep() override { m_grep.cancel(); }

private:
  /// Groups the git/gpg processes of one operation (Insert, Remove, Move,
  /// Copy) into a single completion; see finished() and TransactionHelper.
  SimpleTransaction m_transaction;
  /**
   * @brief A move whose re-encryption is decided once it has run.
   */
  struct PendingMove {
    QString src;      ///< What was moved.
    QString destFile; ///< Where to: the entry's `.gpg` file, or the folder.
    QString fromList; ///< The `.gpg-id` that applied to it before.
    /// That list's recipients, if verified; empty otherwise.
    QStringList fromRecipients;
    /// Whether its git mv succeeded, once that has run (finished()).
    std::optional<bool> landed;
    /// Whether a folder was moved, not an entry: as it was when Move() was
    /// called, not as the destination looks once the move has run.
    bool folder = false;
    /// For a folder: the entries in it when Move() was called
    /// (entriesBelow()), to know it again where it landed.
    QHash<QString, QByteArray> entries;
    /// What was on the entry record of it when Move() was called.
    EntryRecord::Snapshot known;
  };
  /// Moves through Git, in order, each settled when its PASS_MOVE ends.
  QQueue<PendingMove> m_pendingMoves;
  /// What was on the entry record of what each removal through Git takes
  /// away, in order, settled when its PASS_REMOVE ends.
  QQueue<EntryRecord::Snapshot> m_pendingRemovals;
  /**
   * @brief The run a settled move still needs, with what the user moved.
   */
  struct MovedReencrypt {
    QString scope; ///< The entry's `.gpg` file, or the folder, cleaned.
    /// SHA-256 of each entry when the move settled, before any later pull.
    QHash<QString, QByteArray> entries;
    QString toList; ///< The `.gpg-id` that applies where it landed.
    /// The recipients where it came from; empty when unknown.
    QStringList fromRecipients;
    /// Those where it landed, sorted, before any later pull: the move is for
    /// them. Empty when unknown.
    QStringList toRecipients;
    bool folder = false; ///< Whether a folder was moved, not an entry.
  };
  /// What settled moves still need re-encrypted: one run each, started by
  /// startMovedReencrypts() once no run is in flight. Pushes wait for them.
  QList<MovedReencrypt> m_movedToReencrypt;
  /// The moved entry or folder the current run is for. Same lifetime as
  /// m_reencryptTrusted.
  std::optional<MovedReencrypt> m_moved;
  /// The deferred push (m_pushAfterReencrypt) includes one asked for by
  /// hand, which a hold (autoPushHeld()) does not stop.
  bool m_deferredPushByHand = false;
  /**
   * @brief Start the runs in m_movedToReencrypt, one at a time, while none
   * is in flight; then send a deferred push once nothing is left.
   */
  void startMovedReencrypts();
  /**
   * @brief Make the push GitPush() deferred, once no run is in flight and
   * no move is waiting; an automatic one only while the store is not held.
   */
  void sendDeferredPush();
  /**
   * @brief Queue a re-encryption of what @p move moved, if it moved and
   * another `.gpg-id` applies where it landed; a folder that has its own
   * list is left as it is. Only that entry or folder, not what is around
   * it; startMovedReencrypts() starts it.
   * @param move The move, as Move() recorded it.
   */
  void reencryptMoved(const PendingMove &move);
  /**
   * @brief Refuse to copy to or delete @p file while a move from or to
   * there, or a folder around or in it, has not settled. The move would
   * vouch for the copy, or the copy's state would be taken for that of what
   * moved; and a removal would not know of what is still on its way there.
   * @param file The path to write or delete.
   * @param title The title of the message.
   * @return true if refused (the user told).
   */
  auto refuseWhileMoving(const QString &file, const QString &title) -> bool;
  /**
   * @brief Refuse a move of @p src to @p destFile that touches what an
   * earlier move or a re-encryption still has to settle: moving it again
   * meanwhile would leave the run for the place it is no longer at.
   * @param src What is to be moved.
   * @param destFile The path it is to have, `.gpg` included for an entry;
   * nothing need be known about what is there.
   * @return true if refused (the user told).
   */
  auto refuseOverlappingMove(const QString &src, const QString &destFile)
      -> bool;
  /// Background search over the decrypted store; relays to finishedGrep.
  NativeGrep m_grep;
  /**
   * @brief stdout of the steps of the transaction in flight, collected by
   * finished() and handed on, then cleared, when its last step ends.
   */
  QString m_transactionOutput;

  /// An Insert() whose gpg is running or queued: the private directory gpg
  /// writes into (removed with it), the entry it is for, and whether an
  /// existing entry may be replaced. Consumed by finished() when the gpg
  /// step ends; one per Insert(), in order.
  struct PendingInsert {
    /** @brief The private directory gpg writes into; removed with this. */
    std::shared_ptr<QTemporaryDir> scratch;
    /** @brief The ciphertext file gpg writes, inside @ref scratch. */
    QString output;
    /** @brief The entry's path in the store, where @ref output goes. */
    QString file;
    /** @brief Whether an entry already at @ref file may be replaced. */
    bool overwrite = false;
  };
  /** @brief The inserts whose gpg step has not ended yet, oldest first. */
  QQueue<PendingInsert> m_pendingInserts;
  /// The insert whose gpg step ended last placed its entry in the store; its
  /// git steps may still fail. Set per gpg completion in finished(), not per
  /// Insert() call, so a second queued insert's failure is not reported with
  /// an earlier insert's answer.
  bool m_insertPlaced = false;

  /**
   * @brief Bring the ciphertext gpg wrote to @p output into the store as
   * @p file (Util::copyFileReplacing): through a temporary created next to
   * the entry and written by its open handle, then the operating system's
   * rename, which replaces the entry under that name (or, without
   * @p overwrite, fails when one has appeared) and follows nothing. Reports
   * nothing itself: Insert()'s finished() routes the reason through the
   * failed-operation path once the queued git steps are cancelled, and
   * re-encryption lists it in the run's summary.
   * @param output The file gpg wrote, in a directory of QtPass's own.
   * @param file The entry's path.
   * @param overwrite Whether an entry already there may be replaced.
   * @param error Receives why @p file could not be written, if not.
   * @return Whether @p file now holds the new ciphertext.
   */
  auto placeEncryptedFile(const QString &output, const QString &file,
                          bool overwrite, QString *error) -> bool;
  /**
   * @brief Finish the oldest pending insert after its gpg step: place the
   * ciphertext with placeEncryptedFile(), unless gpg failed or a Git
   * operation stopped half-way meanwhile. Sets m_insertPlaced.
   * @param exitCode The gpg step's exit code.
   * @param error Receives why the entry was not placed, if so.
   * @return @p exitCode when gpg failed, 1 when the entry was not placed,
   * else 0.
   */
  auto placePendingInsert(int exitCode, QString *error) -> int;
  /**
   * @brief With signed lists, note those that apply at @p paths
   * (noteListsAt()): what counts as saved here relies on them.
   * @param paths Entries and folders this device wrote, moved or copied.
   * @return false when they could not be noted, which is logged: nothing
   * there is to count as saved here then.
   */
  auto noteLists(const QStringList &paths) -> bool;
  /**
   * @brief Whether a folder between @p path and the recipient list it takes
   * holds entries, in it or below it, none of which this device saved or
   * found when it first opened the store: one that may have been renamed
   * past its own list.
   * @param path An entry or folder, there or not. It does not count itself.
   * @param moved What was moved or copied to @p path, if anything: a folder
   * it was in before is passed over. If it was known, so was that folder; if
   * not, there is nothing to carry (EntryRecord::settle()).
   * @return false also when every such folder is empty.
   */
  auto inUnseenFolder(const QString &path,
                      const EntryRecord::Snapshot &moved = {}) const -> bool;
  /**
   * @brief Tell the moves and removals still waiting for Git that this
   * device saved an entry: they looked at it when they were asked for, and
   * take what is there when their turn comes. None of them has begun: a
   * save is placed before what was asked for after it, and after what was
   * asked for before it has settled.
   * @param file The entry, written and settled on the entry record.
   */
  void tellQueuedOf(const QString &file);
  /**
   * @brief Refuse to move or copy @p src while it, or a folder in it, has
   * lost its signed recipient list: under another name nothing would tell
   * that one is missing. Nor into a folder that lost its own: nothing can
   * be saved there, and it could not be moved out again.
   * @param src The entry or folder.
   * @param dest The path it is to have.
   * @return true when refused; critical() was emitted.
   */
  auto refuseMissingLists(const QString &src, const QString &dest) -> bool;

  /**
   * @brief Outcome of one reencryptPath() run; filled on the worker thread and
   * consumed by finishReencrypt() on the owning thread.
   */
  struct ReencryptResult;
  /// Set while a re-encryption run is pending or on the worker thread.
  bool m_reencryptActive = false;
  /// A push was asked for while a run was active (GitPush()); the run makes
  /// it at its end, when every file went through.
  bool m_pushAfterReencrypt = false;
  /// The folder the re-encryption in flight covers, for the push hold.
  QString m_reencryptScope;
  /// Set while finishReencrypt() pushes, so GitPush() does not hold it.
  bool m_reencryptPushing = false;
  /// Set by cancelReencryptPath() and the destructor; read by the worker
  /// between files and polled by Executor::executeBlocking() while the worker
  /// waits on a process, which the worker then ends itself. The flag is the
  /// only thing shared with the worker: its QProcess is not thread-safe and
  /// is never touched from another thread.
  std::atomic<bool> m_reencryptCancel{false};
  /**
   * @brief The re-encryption worker while it runs, null otherwise. The
   * destructor sets m_reencryptCancel and joins it.
   */
  QThread *m_reencryptThread = nullptr;
  /**
   * @brief Start the worker thread once the Executor queue is idle.
   * @param dir Directory passed to reencryptPath().
   */
  void startReencryptWorker(const QString &dir);
  /**
   * @brief Worker-thread body: scan @p dir and re-encrypt stale files.
   * @param dir Directory passed to reencryptPath().
   * @return Counts and the list of files that could not be re-encrypted.
   */
  auto reencryptFiles(const QString &dir) -> ReencryptResult;
  /// Per list: the primary keys gpg encrypts to now and before Init().
  struct ListKeys;
  /// What one run has learnt about who reads what.
  struct WhoReads;
  /// How re-encrypting one entry changes who can read it.
  struct ReaderChange;
  /**
   * @brief The checks a run makes after its own pull, before it writes:
   * no unfinished Git operation, @p dir not a link or behind one, the list
   * Init() wrote unchanged by the pull; then the leftovers of an
   * interrupted run, and the backup commit.
   * @param dir Directory passed to reencryptPath().
   * @param result Marked aborted or cancelled when the run stops.
   * @return Whether the run goes on.
   */
  auto startReencryptRun(const QString &dir, ReencryptResult &result) -> bool;
  /**
   * @brief Whether an entry that would gain readers is taken without a
   * question: the user moved or copied that entry in, or agreed to it in
   * reencryptAlso(), and its bytes and its list are still the ones they did
   * that with.
   * @param fileName The entry.
   * @param gpgId The recipients of its list now, sorted.
   * @param listNow The keys its list encrypts to now.
   * @return Whether it is re-encrypted without asking.
   */
  [[nodiscard]] auto isTrustedEntry(const QString &fileName,
                                    const QStringList &gpgId,
                                    const QSet<QString> &listNow) const -> bool;
  /**
   * @brief The keys of the list at @p gpgIdPath, worked out once per run.
   * @param gpgIdPath The `.gpg-id` the entry falls under.
   * @param gpgId The recipients read from it.
   * @param who The run's record; the result is kept in it.
   * @return Its keys now, and before Init() replaced it or, for a moved
   *         folder, those of the list where it came from.
   */
  auto listKeysFor(const QString &gpgIdPath, const QStringList &gpgId,
                   WhoReads &who) -> const ListKeys &;
  /**
   * @brief The keys an earlier list was encrypted to, asked of gpg once per
   * run.
   * @param recipients The lines of that list.
   * @param lk The keys of the list that applies now.
   * @param who The run's record of key IDs and names.
   * @return Its keys; those of the list now, so that nobody counts as added
   *         since, when it is empty or gpg cannot tell.
   */
  auto keysBefore(const QStringList &recipients, const ListKeys &lk,
                  WhoReads &who) -> QSet<QString>;
  /**
   * @brief Who would gain an entry by re-encrypting it to its list, other
   * than those this change added (only to the entries they
   * were added to, unchanged since), and who was taken off and still reads it.
   * @param fileName The entry.
   * @param keys The recipient key IDs it is encrypted to.
   * @param lk Its list's keys (listKeysFor()).
   * @param who The run's record of key IDs and names.
   * @return The change; nobody gains when gpg cannot encrypt to the list.
   */
  auto readerChangeOf(const QString &fileName, const QStringList &keys,
                      const ListKeys &lk, WhoReads &who) -> ReaderChange;
  /**
   * @brief The names of @p fprs for a question or a failure, sorted.
   * @param fprs Primary fingerprints, or kUnknownReader.
   * @param names Fingerprint to name, as the run learnt them.
   * @return The names, comma-separated.
   */
  static auto namedReaders(const QSet<QString> &fprs,
                           const QHash<QString, QString> &names) -> QString;
  /**
   * @brief Leave an entry that would gain readers for the user: named in
   * the question after the run, with the bytes it is named for, or
   * reported as failed when its bytes cannot be read to hold a yes to.
   * @param fileName The entry.
   * @param keys The recipient key IDs it is encrypted to.
   * @param change Who gains it and who still reads it.
   * @param who The run's record of key IDs and names.
   * @param result Gets the question or the failure.
   * @return Whether its removed-reader record is kept (reported as failed).
   */
  auto holdForAgreement(const QString &fileName, const QStringList &keys,
                        const ReaderChange &change, const WhoReads &who,
                        ReencryptResult &result) -> bool;
  /**
   * @brief Check one entry and re-encrypt it to @p gpgId when it is not
   * encrypted to those keys yet, unless it would gain readers no one
   * agreed to.
   * @param fileName The entry.
   * @param gpgId The recipients of its folder.
   * @param who The run's record of who reads what.
   * @param result Gets the entry's outcome.
   * @return false when the run was cancelled meanwhile.
   */
  auto reencryptEntry(const QString &fileName, const QStringList &gpgId,
                      WhoReads &who, ReencryptResult &result) -> bool;
  /**
   * @brief Pull before a run, when the store is a Git repository and
   * automatic pulling is on.
   * @return Whether re-encrypting may go ahead: false when a failed pull
   * left unmerged files, the check for them fails, or HEAD is still behind
   * its upstream (the checkout may have stopped half-way).
   */
  auto pullBeforeReencrypt() -> bool;
  /**
   * @brief The entries under @p dir a run considers, telling the user about
   * anything skipped for not being a regular file.
   * @param dir Directory to walk, recursively.
   * @param failed Receives a failure line for every folder that could not be
   *        read: its entries are not in the result, and the run must not
   *        pass for complete.
   * @return The `.gpg` files, links and special files left out.
   */
  auto entriesToReencrypt(const QString &dir, QStringList *failed)
      -> QStringList;
  /**
   * @brief The verified recipients for the folder @p fileName sits in.
   * @param fileName An entry in the folder.
   * @param verified Cache of the `.gpg-id` files already checked.
   * @param gpgId Receives the recipients to encrypt that folder to.
   * @param result Marked cancelled or aborted when the answer is no.
   * @return Whether the run may go on with this folder.
   */
  auto recipientsForDir(const QString &fileName,
                        QHash<QString, QStringList> &verified,
                        QStringList &gpgId, ReencryptResult &result) -> bool;
  /**
   * @brief Deal with what a crashed or failed earlier run left under @p dir
   * before touching anything: stale temporaries (today's staged
   * `.qtpass-XXXXXX.tmp`, 1.8.x's `<entry>.reencrypt.tmp`, the
   * `<entry>.XXXXXX.tmp` of builds in between) are removed unless they were
   * modified within the hour, where they may be another QtPass's write in
   * flight on a shared store; a 1.8.x `<entry>.reencrypt.bak` whose original
   * is missing is put back, one next to a present original is reported and
   * left alone (both are valid ciphertexts, the choice is the user's).
   * Whatever needs a human is reported in one critical(), the list capped.
   * @param dir Directory to scan, recursively.
   * @return false when something was reported that needs a human first.
   */
  auto recoverReencryptLeftovers(const QString &dir) -> bool;
  /**
   * @brief Remove a stale temporary a crashed run left, unless it was
   * modified within the hour: on a shared store it may be another QtPass's
   * write in flight under the same name.
   * @param path The temporary, a regular file.
   */
  void dropStaleTemporary(const QString &path);
  /**
   * @brief Put a 1.8.x backup back in its entry's place when the entry is
   * missing; report it when both exist (both are valid ciphertexts, the
   * choice is the user's) or when the rename fails.
   * @param path The `<entry>.reencrypt.bak` file.
   * @param problems Gets what to tell the user, if anything.
   * @return Whether nothing needs a human first.
   */
  auto restoreBackup(const QString &path, QStringList &problems) -> bool;
  /**
   * @brief Note for the user that a leftover is not a regular file and was
   * left.
   * @param path The leftover.
   * @param problems Gets the sentence for it.
   */
  void reportUnrestorable(const QString &path, QStringList &problems);
  /**
   * @brief Report the outcome of a run and emit endReencryptPath().
   * @param result Outcome produced by reencryptFiles().
   */
  void finishReencrypt(const ReencryptResult &result);
  /**
   * @brief Tell the user which entries a run could not re-encrypt, the
   * first few by name.
   * @param failed The entries that failed; nothing is shown when empty.
   */
  void reportFailedEntries(const QStringList &failed);
  /**
   * @brief Bring the record of entries a removed recipient still reads up
   * to date with a run, and hold the automatic push for the run's folder
   * when the change is not done there, or release it after a full, clean
   * run.
   * @param result The run's outcome.
   * @param agreedRun Whether the run took only entries the user agreed to,
   *        which settles those, not the folder's other holds.
   * @return Whether an entry in the run's folder is still read by someone
   *         the change removed.
   */
  auto settleAutoPushHold(const ReencryptResult &result, bool agreedRun)
      -> bool;
  /**
   * @brief The status line for a run, and the push after it when one is
   * due and nothing holds it.
   * @param result The run's outcome.
   * @param stillRead Whether a removed recipient still reads an entry in
   *        the run's folder (settleAutoPushHold()).
   */
  void reportReencryptOutcome(const ReencryptResult &result, bool stillRead);
  /**
   * @brief Keep what the run named in unexpectedRecipients(), with the
   * bytes and readers it was named for: reencryptAlso() takes the user's
   * yes from there.
   * @param result The run's outcome.
   */
  void rememberUnexpected(const ReencryptResult &result);

  /**
   * @brief A `.gpg-id` Init() wrote but could not commit.
   */
  struct UncommittedGpgId {
    QString folder;   ///< The folder whose recipients changed.
    QString gitError; ///< What Git said when the commit failed.
  };
  /// Set by reencryptWithoutGit() for the run it starts and cleared by
  /// finishReencrypt(): that run does no Git at all (no pull, backup
  /// commit, per-entry commit or push) and ends with
  /// reportUncommittedGpgId(). Written only on the owning thread while no
  /// worker runs; the worker only reads it, through reencryptUsesGit().
  std::optional<UncommittedGpgId> m_uncommittedGpgId;
  /**
   * @brief The `.gpg-id` Init() wrote for the run it starts: the recipients
   * the user ticked, as written.
   */
  struct WrittenGpgId {
    QString file;     ///< The list's path.
    QByteArray bytes; ///< What Init() wrote there.
  };
  /// Set by Init() for the run it starts and cleared by finishReencrypt(),
  /// or at once when that run is refused before it starts. After its pull
  /// the worker stops when the list no longer holds these bytes: a merge
  /// changed the recipients the user chose. Written only on the owning
  /// thread while no worker runs; the worker only reads it.
  std::optional<WrittenGpgId> m_writtenGpgId;
  /**
   * @brief The list a folder had before Init() replaced it, for the run it
   * starts. It tells whom the change added (who then gains every entry, as
   * adding someone means) and whom it removed (who may still read an entry
   * left alone). An entry is not compared with it: the worker asks before
   * an entry gains anyone on the new list other than those added.
   */
  struct PreviousList {
    /**
     * @brief An entry as Init() found it, before the run's pull: whom the
     * change added since these recipients gains it while its bytes are these.
     */
    struct Entry {
      QByteArray hash;        ///< SHA-256 of its bytes.
      QStringList recipients; ///< The lines that applied to it then.
    };
    QString gpgIdFile;      ///< The list Init() wrote, which now applies.
    QStringList recipients; ///< The lines that applied there before.
    /// The lists replaced since, when a run between did not finish: whoever
    /// is on one of them may have been given an entry, and still read it.
    QList<QStringList> since = {};
    /// The entries its list applied to (entryHashesUnder()) when Init()
    /// replaced the list. With more than one Init() since the last full run,
    /// each as the first of them that found it with its bytes did.
    QHash<QString, Entry> entries = {};
  };
  /// Set by Init() for the run it starts and cleared by finishReencrypt().
  /// Written only on the owning thread while no worker runs.
  std::optional<PreviousList> m_previousList;
  /**
   * @brief The checks Init() runs before it writes anything: no
   * re-encryption running, the signing key's secret key available, the
   * list and its signature free or regular files, and the list unchanged
   * since the users dialog read it. Each refusal is shown.
   * @param gpgIdFile The `.gpg-id` Init() is to write.
   * @param signer The store's signer.
   * @return true when Init() must stop.
   */
  auto refuseInitBeforeWrite(const QString &gpgIdFile,
                             const GpgIdSigner &signer) -> bool;
  /**
   * @brief The verified list the entries of @p path were encrypted to
   * before Init() replaces it, as the PreviousList of the run it starts.
   * @param path The folder, in the store's own spelling, with a trailing
   *        separator.
   * @param gpgIdFile The `.gpg-id` Init() writes there.
   * @return That list, or nothing when there was none or it was empty or
   *         unverified.
   */
  auto previousListOf(const QString &path, const QString &gpgIdFile)
      -> std::optional<PreviousList>;
  /**
   * @brief Take @p previous as the PreviousList of the run Init() starts
   * for @p gpgIdFile, unless a run is active or an earlier, unfinished run
   * of the same list left one: that one still tells whom the changes
   * removed.
   * @param gpgIdFile The `.gpg-id` Init() wrote.
   * @param previous The list it replaced, if verified.
   */
  void keepPreviousList(const QString &gpgIdFile,
                        const std::optional<PreviousList> &previous);
  /**
   * @brief After Init() wrote the new list but could not commit it: report
   * Git's failure and re-encrypt without Git all the same, so nobody just
   * removed can still read the entries.
   * @param path The folder, in the store's own spelling.
   * @param gitExit Git's exit code.
   * @param gitOut Git's standard output.
   * @param gitErr Git's error output, shown as the reason when not empty.
   * @param gpgIdFile The `.gpg-id` Init() wrote.
   * @param previous The list it replaced, if verified.
   */
  void reencryptAfterFailedCommit(const QString &path, int gitExit,
                                  const QString &gitOut, const QString &gitErr,
                                  const QString &gpgIdFile,
                                  const std::optional<PreviousList> &previous);
  /**
   * @brief An entry the user moved or copied, as it was when they did.
   */
  struct Trusted {
    QByteArray hash;        ///< SHA-256 of its bytes.
    QStringList recipients; ///< Its list where it landed, sorted.
  };
  /**
   * @brief The recipients that apply to an entry or folder.
   * @param path The entry or folder.
   * @return Them, sorted; empty when there are none or they do not verify.
   */
  auto recipientsAt(const QString &path) -> QStringList;
  /// Entries the current run re-encrypts whatever they are encrypted to,
  /// while they and their list are this: what the user moved or copied there,
  /// one by one. Never a folder (m_moved), whose entries the user may not have
  /// seen. Cleared by finishReencrypt(); written only on the owning thread
  /// while no worker runs.
  QHash<QString, Trusted> m_reencryptTrusted;
  /// What the user was shown for an entry: its bytes and its folder's keys.
  struct Agreed {
    QByteArray hash;       ///< SHA-256 of the entry's bytes.
    QSet<QString> readers; ///< The primary keys its list encrypted to.
  };
  /// The entries the user agreed to in reencryptAlso(), with what they were
  /// shown: the run takes only these, and each only while its bytes and its
  /// folder's keys are unchanged. Same lifetime as m_reencryptTrusted.
  QHash<QString, Agreed> m_reencryptAgreed;
  /// What the last run named (unexpectedRecipients()), with what was shown;
  /// reencryptAlso() takes the user's yes from here.
  QHash<QString, Agreed> m_lastUnexpected;
  /// Entries left alone that a recipient taken off their folder's list
  /// still reads, by whom: the automatic push for their folder waits until
  /// a run re-encrypts them, finds nobody removed reading them, or they are
  /// gone. Kept across runs; written only on the owning thread while no
  /// worker runs.
  QHash<QString, QSet<QString>> m_removedReaders;
  /**
   * @brief gitConfigured(), unless the current run is one
   * reencryptWithoutGit() started.
   * @return Whether the re-encryption run may call Git.
   */
  auto reencryptUsesGit() const -> bool;
  /**
   * @brief Re-encrypt @p dir to the `.gpg-id` Init() wrote although its
   * commit failed, without any Git step (they would fail the same way), and
   * tell the user afterwards that the change is not committed.
   * @param dir The folder whose recipients changed.
   * @param gitError What Git said when the commit failed.
   */
  void reencryptWithoutGit(const QString &dir, const QString &gitError);
  /**
   * @brief Tell the user that the recipients of @p dir changed on disk but
   * the change is not committed, and whether the entries were re-encrypted.
   * @param dir The folder whose recipients changed.
   * @param gitError What Git said when the commit failed.
   * @param reencrypted Whether every entry was re-encrypted to the new
   *        recipients; false means some or all are still encrypted to the
   *        previous ones.
   */
  void reportUncommittedGpgId(const QString &dir, const QString &gitError,
                              bool reencrypted);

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
   * @brief Translate @p path for git when WSL-routed: wraps in wslpath
   * substitution, otherwise returns @p path unchanged.
   * @param path Native filesystem path.
   * @return Path suitable for the configured git executable.
   */
  auto pgit(const QString &path) const -> QString;
  /**
   * @brief Translate @p path for gpg when WSL-routed: wraps in wslpath
   * substitution, otherwise returns @p path unchanged.
   * @param path Native filesystem path.
   * @return Path suitable for the configured gpg executable.
   */
  auto pgpg(const QString &path) const -> QString;
};

#endif // SRC_IMITATEPASS_H_
