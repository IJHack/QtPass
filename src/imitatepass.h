// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SRC_IMITATEPASS_H_
#define SRC_IMITATEPASS_H_

#include "pass.h"
#include "simpletransaction.h"
#include <QSet>

class QRegularExpression;
class QThread;

/**
 * @class ImitatePass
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
class ImitatePass : public Pass, private simpleTransaction {
  Q_OBJECT

  friend class tst_util;
  friend class tst_imitatepass;

protected:
  /**
   * @brief Whether exactly one key block holds the key that made a list's
   *        signature.
   *
   * gpg judges a signature by the block it picks for the signing key, and
   * reports a revocation only for that block. Someone holding a revoked
   * signing key's secret could bind it as a subkey of their own key: gpg
   * could then pick their block, where it is not revoked, and call the
   * signature good. A signing key two blocks hold is refused, as a
   * recipient line two blocks hold is.
   * @param fingerprint The fingerprint VALIDSIG names first.
   * @return true when gpg lists one block for it; false for none, more, or
   *         when gpg cannot list.
   */
  auto signingKeyHeldOnce(const QString &fingerprint) -> bool;
  /**
   * @brief The message for a list verifyGpgIdFile() refused: why, when the
   *        signing key is held by more than one key block (naming them and
   *        what to do); else that the signature is invalid.
   * @param gpgIdFile The list.
   * @return The message, translated.
   */
  auto refusalFor(const QString &gpgIdFile) const -> QString;
  /// Why the last verifyGpgIdFile() refused a good signature; see
  /// refusalFor().
  QString m_verifyRefusal;
  /**
   * @brief Verify .gpg-id file exists and is valid.
   * @param file Path to check.
   * @return true if valid.
   */
  auto verifyGpgIdFile(const QString &file) -> bool;
  /**
   * @brief Check if signing keys are valid.
   * @param signingKeys List of key IDs.
   * @return true if all keys valid.
   */
  auto checkSigningKeys(const QStringList &signingKeys) -> bool;
  /**
   * @brief Write recipients to .gpg-id file.
   * @param gpgIdFile Path to .gpg-id file.
   * @param users List of recipients.
   */
  void writeGpgIdFile(const QString &gpgIdFile, const QList<UserInfo> &users);
  /**
   * @brief Sign .gpg-id file with signing keys.
   * @param gpgIdFile Path to .gpg-id file.
   * @param signingKeys Key IDs to sign with.
   * @return true on success, false on failure.
   */
  auto signGpgIdFile(const QString &gpgIdFile, const QStringList &signingKeys)
      -> bool;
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
   * @brief Stage and commit .gpg-id (and optionally its signature) in git.
   *
   * Runs git synchronously so that the blocking re-encryption that follows
   * in Init cannot race the add/commit for the index lock.
   * @param gpgIdFile .gpg-id file path.
   * @param gpgIdSigFile Signature file path.
   * @param addFile Stage .gpg-id file.
   * @param addSigFile Stage signature file.
   * @param out Receives stdout of the git commands.
   * @param err Receives stderr of the git commands.
   * @return Exit code of the first failing git command, 0 on success.
   */
  auto gitAddGpgId(const QString &gpgIdFile, const QString &gpgIdSigFile,
                   bool addFile, bool addSigFile, QString *out = nullptr,
                   QString *err = nullptr) -> int;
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
   * @brief Verify .gpg-id file for a directory.
   * @param file Password file path.
   * @param gpgIdFilesVerified List of already verified .gpg-id files.
   * @param gpgId Output parameter for recipient key IDs.
   * @return true on success, false on failure.
   */
  auto verifyGpgIdForDir(const QString &file, QStringList &gpgIdFilesVerified,
                         QStringList &gpgId) -> bool;
  /**
   * @brief Create git backup commit before re-encryption.
   * @return true if backup created or not needed, false if backup failed.
   */
  auto createBackupCommit() -> bool;
  /**
   * @brief The pull before a re-encryption, with "Automatically pull" on.
   *
   * A pull that stopped in a merge (unmerged files), or after it fetched
   * and wrote some of the pulled files (HEAD still behind its upstream),
   * would have the backup commit's `add -u` record that as the user's
   * own change. Either stops the re-encryption, with a dialog. A pull that
   * did not reach the remote leaves the store as it was: re-encrypted as
   * it is.
   * @return true to go on with the re-encryption.
   */
  auto pullBeforeReencrypt() -> bool;
  /**
   * @brief Read recipients from file.
   * @param fileName Path to file.
   * @return List of key IDs.
   */
  auto getKeysFromFile(const QString &fileName) -> QStringList;
  /**
   * @brief Re-encrypt single file with new recipients.
   * @param fileName File to re-encrypt.
   * @param recipients New recipient key IDs.
   * @return true on success, false on failure.
   */
  auto reencryptSingleFile(const QString &fileName,
                           const QStringList &recipients) -> bool;
  /**
   * @brief Resolve destination for move operation.
   * @param src Source path.
   * @param dest Destination path.
   * @param force Overwrite existing.
   * @return Resolved destination path.
   */
  auto resolveMoveDestination(const QString &src, const QString &dest,
                              bool force) -> QString;

public:
  /**
   * @brief Execute git move operation.
   * @param src Source path.
   * @param destFile Destination path.
   * @param force Overwrite existing.
   */
  void executeMoveGit(const QString &src, const QString &destFile, bool force);

  /**
   * @brief Commit changes to git.
   * @param file Changed file path.
   * @param msg Commit message.
   */
  void gitCommit(const QString &file, const QString &msg);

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
   * @class transactionHelper
   * @brief RAII helper for wrapping operations in transactions.
   */
  class transactionHelper {
    simpleTransaction *m_transaction;
    PROCESS m_result;

  public:
    /**
     * @brief Start transaction.
     * @param trans Transaction object.
     * @param result Result code on commit.
     */
    transactionHelper(simpleTransaction *trans, PROCESS result)
        : m_transaction(trans), m_result(result) {
      m_transaction->transactionStart();
    }
    /**
     * @brief End transaction on destruction.
     */
    ~transactionHelper() { m_transaction->transactionEnd(m_result); }
  };

protected:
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
   * @brief Whether the failed insert's gpg step had written the entry
   * before a later git step failed.
   * @return true when the entry is in the store.
   */
  [[nodiscard]] auto insertWritten() const -> bool override {
    return m_insertWritten;
  }
  /// The last Insert()'s gpg wrote its entry; its git steps may still fail.
  bool m_insertWritten = false;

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
   * @brief Construct ImitatePass instance.
   */
  ImitatePass();
  /**
   * @brief Destructor.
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
   * @brief Pull with rebase.
   */
  void GitPull_b() override;
  /**
   * @brief Push to remote.
   */
  void GitPush() override;

  // Password operations
  /**
   * @brief Show decrypted password.
   * @param file Path to the password file relative to store root.
   */
  void Show(QString file) override;
  /**
   * @brief Generate OTP.
   * @param file Path to the password file.
   */
  void OtpGenerate(QString file) override;
  /**
   * @brief Insert new password.
   * @param file Path to the password file.
   * @param newValue Password content to store.
   * @param overwrite true to overwrite an existing file.
   */
  void Insert(QString file, QString newValue, bool overwrite) override;
  /**
   * @brief Who the folder's list would add as readers of an existing entry:
   *        a throwaway encryption to the list against the entry's own
   *        recipient IDs, both by primary key.
   * @param file The entry, relative to the store, without ".gpg".
   * @return "name (key ID)" for each; empty when none, or when it cannot be
   *         told and Insert() is left to refuse or carry out the save.
   */
  auto readersAnEditWouldAdd(const QString &file) -> QStringList override;
  /**
   * @brief Remove password.
   * @param file Path to the file or directory to remove.
   * @param isDir true if removing a directory.
   */
  void Remove(QString file, bool isDir) override;
  /**
   * @brief Initialize store.
   * @param path Root path of the password store.
   * @param users List of recipient GPG keys.
   */
  void Init(QString path, const QList<UserInfo> &users) override;

  /**
   * @brief Re-encrypt entire directory.
   * @param dir Directory path.
   */
  void reencryptPath(const QString &dir);
  /**
   * @brief Re-encrypt @p dir again, this time also the entries named, which
   *        the last run left because they would gain readers (the user
   *        agreed in the question).
   * @param dir The folder the last run walked.
   * @param files The entries the user agreed to re-encrypt.
   */
  void reencryptAlso(const QString &dir, const QStringList &files);

signals:
  /**
   * @brief Emitted before starting re-encryption.
   */
  void startReencryptPath();
  /**
   * @brief Emitted after finishing re-encryption.
   */
  void endReencryptPath();
  /**
   * @brief A re-encryption left entries as they were because their
   *        folder's list would give them to someone who cannot read them
   *        now (an entry copied in from a folder they are not on, say).
   * @param dir The folder walked.
   * @param files The entries left, absolute paths.
   */
  void unexpectedRecipients(const QString &dir, const QStringList &files);

  // Pass interface
public:
  /**
   * @brief Move password file.
   * @param src Source path.
   * @param dest Destination path.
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
   * Pattern is interpreted as a QRegularExpression (PCRE-like), which differs
   * from RealPass::Grep which uses system `pass grep` (POSIX BRE via grep).
   * The same pattern may produce different matches across the two backends.
   *
   * @param pattern Search pattern (QRegularExpression).
   * @param caseInsensitive true for case-insensitive search.
   */
  void Grep(QString pattern, bool caseInsensitive) override;
  /**
   * @brief Stop a running Grep() before it decrypts another entry.
   *
   * The gpg decrypting the current entry still finishes; then the walk ends
   * and finishedGrep() delivers an empty result. Does nothing when no search
   * runs.
   */
  void CancelGrep();

private:
  /// The list Init() replaced and its file, for the run it starts: whom the
  /// change added gains every entry, as adding someone means.
  QStringList m_previousRecipients;
  /// Init()'s .gpg-id, cleaned; empty outside its run.
  QString m_previousGpgIdFile;
  /// The bytes of Init()'s .gpg-id as written: another list after the pull
  /// is not the user's choice, and exempts no one. Nor does one that could
  /// not be read (empty).
  QByteArray m_writtenGpgId;
  /// SHA-256 of each entry under Init()'s folder, before the run's pull:
  /// whom the change added gains these alone.
  QHash<QString, QByteArray> m_previousEntries;
  /// What the user was shown, or copied, when they chose to re-encrypt it.
  struct Trusted {
    QByteArray hash;  ///< SHA-256 of the entry's bytes.
    QStringList list; ///< The recipients that applied to it, sorted.
    /// Primary keys that list encrypted to; empty when it was not probed (a
    /// copy) or gpg could not tell.
    QSet<QString> readers;
    bool copied = false; ///< A copy: taken whatever keys the list names.
  };
  /// Entries this run re-encrypts whatever they are encrypted to, while they
  /// are still what the user agreed to (reencryptAlso()) or copied.
  QHash<QString, Trusted> m_reencryptTrusted;
  /// The entries the last run left (unexpectedRecipients()), as it saw them.
  QHash<QString, Trusted> m_lastUnexpected;
  int m_grepSeq = 0;
  QList<QThread *> m_grepThreads;
  QString m_transactionOutput;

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

  static auto grepMatchFile(const QProcessEnvironment &env,
                            const QString &gpgExe, const QString &filePath,
                            const QRegularExpression &rx) -> QStringList;
  static auto grepScanStore(const QProcessEnvironment &env,
                            const QString &gpgExe, const QString &storeDir,
                            const QRegularExpression &rx)
      -> QList<QPair<QString, QStringList>>;
};

#endif // SRC_IMITATEPASS_H_
