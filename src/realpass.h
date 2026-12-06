// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SRC_REALPASS_H_
#define SRC_REALPASS_H_

#include "pass.h"

#include <QSet>

#include <QHash>

/**
 * @class RealPass
 * @brief Implementation of Pass that wraps the 'pass' command-line tool.
 *
 * RealPass delegates all password store operations to the external 'pass'
 * utility. It provides a Qt-native interface while handling:
 * - Git integration (init, pull, push)
 * - Password CRUD (show, insert, remove, move, copy)
 * - OTP generation
 * - Store initialization with GPG keys
 *
 * This is the primary implementation when 'pass' is available on the system.
 */
class RealPass : public Pass {
  /**
   * @brief Execute pass command with arguments.
   * @param id Process identifier.
   * @param args Command arguments.
   * @param input Input to pass to stdin.
   * @param readStdout Capture stdout.
   * @param readStderr Capture stderr.
   */
  void executePass(PROCESS id, const QStringList &args,
                   QString input = QString(), bool readStdout = true,
                   bool readStderr = true);
  /**
   * @brief Shared implementation of Move and Copy via `pass mv`/`pass cp`.
   * @param id Process id (PASS_MOVE or PASS_COPY).
   * @param subcommand The pass subcommand, "mv" or "cp".
   * @param src Source path.
   * @param dest Destination path.
   * @param force Overwrite an existing destination; without it a
   *        file-onto-file request is a no-op (pass would otherwise force).
   */
  void passMoveOrCopy(PROCESS id, const QString &subcommand, const QString &src,
                      const QString &dest, bool force);

  /**
   * @brief Whether the failed `pass insert` wrote its entry before its git
   * step failed. pass does not say, so: the entry did not exist when the
   * insert started and does now.
   * @return true when a new entry appeared.
   */
  [[nodiscard]] auto insertWritten() const -> bool override;

  /**
   * @brief Refuse to run pass when a recipient list it would read holds
   * lines pass reads differently from QtPass (Pass::passReadsDifferently()).
   *
   * Checks the list nearest to @p entry, when given, and every `.gpg-id`
   * below @p tree, when given, except @p except. A list that is there but
   * not a regular file of at most 64 KiB is refused too; a missing one is
   * left to pass. Emits critical() for the first refused list.
   * @param entry A path whose nearest list pass uses, or empty.
   * @param tree A folder whose own lists pass uses, or empty.
   * @param except A list pass is about to write itself, or empty.
   * @return Whether pass must not run.
   */
  auto refuseMisreadList(const QString &entry, const QString &tree,
                         const QString &except = QString()) -> bool;

  /// Where `pass mv` or `pass cp` puts @p src for @p dest, by pass's rules.
  struct PassMoveTarget {
    /// The destination as pass resolves it (`.gpg` added for an entry
    /// unless it names a folder).
    QString newPath;
    /// What is written: inside newPath when that is a folder.
    QString written;
  };
  /**
   * @brief Resolve a move or copy as pass does (passMoveOrCopy()).
   * @param src The source file or folder.
   * @param dest The destination.
   * @return Where pass reads the destination and what it writes.
   */
  [[nodiscard]] auto passMoveTarget(const QString &src,
                                    const QString &dest) const
      -> PassMoveTarget;
  /// Probe results kept over one check: list lines to the primary keys a
  /// throwaway encryption reaches, and the keyring's ID to primary map.
  struct WidenProbes {
    /// Joined list lines to primary fingerprints; empty for no answer.
    QHash<QString, QSet<QString>> reach;
    /// Key or subkey ID to primary fingerprint (Pass::primaryKeysOf()).
    QHash<QString, QString> primaries;
  };
  /**
   * @brief Whether re-encrypting @p entry to @p target would let someone
   *        read it who cannot now, and whom changing @p before into
   *        @p target does not add. A list the probe cannot read, and an
   *        entry whose recipients gpg cannot list, count as yes.
   * @param entry The entry.
   * @param target The list pass would encrypt it to.
   * @param before The list it had; equal to @p target when unchanged.
   * @param probes Kept across the entries of one check.
   * @return Whether it would gain a reader.
   */
  auto entryWouldGain(const QString &entry, const QStringList &target,
                      const QStringList &before, WidenProbes &probes) -> bool;
  /**
   * @brief Every entry pass's re-encryption walk takes below @p folder:
   *        `*.gpg` files, links and `.git` left out, as pass's find does.
   * @param folder An absolute folder.
   * @return Absolute paths.
   */
  [[nodiscard]] static auto passEntriesUnder(const QString &folder)
      -> QStringList;

  /// The entry the last Insert() writes, and whether it existed beforehand.
  QString m_insertTarget;
  bool m_insertTargetExisted = false;
  /// What each queued `pass rm` removes, absolute, in queue order.
  QQueue<QString> m_removePending;
  /// Where each queued `pass mv` or `pass cp` writes, absolute, in order.
  QQueue<QString> m_movePending;

public:
  /**
   * @brief Construct a RealPass instance.
   */
  RealPass();
  /**
   * @brief Destructor.
   */
  ~RealPass() override = default;
  /**
   * @brief Whether git refused a ref in a `pass git push`: pass ends with
   * exit 0 whatever git did, so the exit code says nothing.
   *
   * Judged by git's per-ref line: the "!" in the first column, one of the
   * summaries git writes with it ("[rejected]", "[remote rejected]",
   * "[remote failure]"), then a ref
   * (` ! [rejected] main -> main (fetch first)`). git writes these in
   * English in every locale, where "error:" is translated.
   * @param err git's standard error, where it writes those lines unless
   *        asked for --porcelain (which QtPass does not use).
   * @return true when a ref was rejected or failed to be pushed.
   */
  static auto pushRejected(const QString &err) -> bool;

  // Git operations
  /**
   * @brief Initialize Git repository in password store.
   */
  void GitInit() override;
  /**
   * @brief Pull changes from remote.
   */
  void GitPull() override;
  /**
   * @brief Pull with rebase.
   */
  void GitPull_b() override;
  /**
   * @brief Push changes to remote.
   */
  void GitPush() override;

  // Password operations
  /**
   * @brief Show decrypted password.
   * @param file Path to password file.
   */
  void Show(QString file) override;
  /**
   * @brief Generate OTP code.
   * @param file Path to password file with OTP.
   */
  void OtpGenerate(QString file) override;
  /**
   * @brief Insert new password.
   * @param file Path to password file.
   * @param newValue Password content.
   * @param overwrite true to overwrite existing.
   */
  void Insert(QString file, QString newValue, bool overwrite) override;
  /**
   * @brief Remove password or directory.
   * @param file Path to remove.
   * @param isDir true if removing directory.
   */
  void Remove(QString file, bool isDir) override;
  /**
   * @brief Initialize password store.
   * @param path Store root path.
   * @param users GPG recipients.
   */
  void Init(QString path, const QList<UserInfo> &users) override;
  /**
   * @brief The entries `pass init` of @p dir would hand someone new: each
   *        entry below the folder goes to its own list below it, or else
   *        to the one written now, less whom that adds.
   * @param dir The folder, relative to the store or absolute.
   * @param users The keys to write; the enabled ones count.
   * @return Absolute paths; empty when none.
   */
  auto entriesInitWouldWiden(const QString &dir, const QList<UserInfo> &users)
      -> QStringList override;
  /**
   * @brief The entries `pass mv` or `pass cp` would hand someone new: those
   *        already in a destination folder (re-encrypted whole), and those
   *        inside a folder that moves, each against the list it will get.
   * @param src The source file or folder.
   * @param dest The destination.
   * @return Absolute paths; empty when none.
   */
  auto entriesMoveWouldWiden(const QString &src, const QString &dest)
      -> QStringList override;
  /**
   * @brief As written: pass hands each line to gpg itself, so the probe
   *        must reach what pass will.
   * @param line One recipient line.
   * @return @p line.
   */
  auto recipientArgument(const QString &line) const -> QString override {
    return line;
  }

  // Pass interface
public:
  /**
   * @brief Move password file or directory.
   * @param src Source path.
   * @param dest Destination path.
   * @param force Overwrite existing.
   */
  void Move(const QString src, const QString dest, const bool force) override;
  /**
   * @brief Copy password file or directory.
   * @param src Source path.
   * @param dest Destination path.
   * @param force Overwrite existing.
   */
  void Copy(const QString src, const QString dest, const bool force) override;
  /**
   * @brief Search password content via 'pass grep'.
   * @param pattern Search pattern.
   * @param caseInsensitive true for case-insensitive search.
   */
  void Grep(QString pattern, bool caseInsensitive) override;

private:
  /**
   * @brief After a `pass insert`, `mv`, `cp` or `rm` that exited 0, with Git
   * on: warn when Git did not record the change (an entry ignored by a
   * rule, left untracked or staged; a removal not committed), as pass
   * exits 0 all the same.
   * @param path The entry or folder written or removed, absolute.
   * @param removal true for a `pass rm`: only removals count.
   */
  void reportUnrecorded(const QString &path, bool removal);
  /**
   * @brief Whether a `pass git push` that exited 0 left the branch's
   * commits where they were: the place it pushes to (`@{push}`) is still
   * behind HEAD.
   *
   * A push that failed before any ref line (the remote unreachable, a
   * login refused) has no "[rejected]" for pushRejected() to see, and
   * git's own "fatal:" is in the user's language. This asks git instead,
   * in a way no locale changes.
   * @return true when Git is on, `@{push}` is known and HEAD is ahead of
   *         it; false when it is not ahead, or when there is nothing to
   *         compare with (no upstream, push.default=nothing).
   */
  auto pushLeftCommits() -> bool;
  /**
   * @brief Whether a `pass git pull` that exited 0 left the remote's
   * changes out: files left unmerged (a conflict), or commits of the
   * upstream (`@{u}`) that HEAD does not have (a merge that git would not
   * start, local changes in the way).
   *
   * pass exits 0 whatever git did, and git's words for these are in the
   * user's language; this asks git in a way no locale changes. A fetch
   * that failed leaves `@{u}` as it was and is not seen.
   * @return true when Git is on and one of those holds; false otherwise,
   *         or when there is nothing to compare with (no upstream).
   */
  auto pullLeftChanges() -> bool;

protected:
  /**
   * @brief Hands a `pass git push` that git rejected on as failed, then
   * does what Pass::finished() does.
   * @param id Process identifier.
   * @param exitCode Process exit code.
   * @param out Standard output.
   * @param err Standard error.
   */
  void finished(int id, int exitCode, const QString &out,
                const QString &err) override;
};

#endif // SRC_REALPASS_H_
