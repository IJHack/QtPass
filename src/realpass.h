// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief RealPass, the backend that hands every store operation to the `pass`
 * command-line tool.
 */
#ifndef SRC_REALPASS_H_
#define SRC_REALPASS_H_

#include "nativegrep.h"
#include "pass.h"
#include <QHash>
#include <optional>

class GpgIdSigner;
class QFileInfo;
#include <QQueue>
#include <QSet>

/**
 * @class RealPass
 * @ingroup backend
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
  /// The store's own search: `pass grep` runs `find -L`, which follows a
  /// link out of the store and decrypts what it finds there.
  NativeGrep m_grep;
  /// A linked folder whose removal commit is queued, with the store it
  /// was queued for: the profile may change before the commit ends.
  struct LinkCommit {
    QString rel;            ///< The folder, relative to the store.
    QString passExecutable; ///< The pass that runs the commit.
    /// Its environment (PASSWORD_STORE_DIR). Not "environ": a macro on
    /// Windows (stdlib.h).
    QProcessEnvironment environment;
  };
  /// Queued linked-folder removal commits (as GIT_COMMIT), oldest first;
  /// finished() judges each.
  QQueue<LinkCommit> m_linkCommits;

  /**
   * @brief Report a `pass init`, `mv` or `cp` that exited 0 having left
   * entries encrypted to the previous recipients: a critical message and
   * processErrorExit() instead of the completion signal, so the store is
   * not pushed as it now is (a later push still sends what pass committed).
   * @param pid PASS_INIT, PASS_MOVE or PASS_COPY.
   * @param out pass's standard output.
   * @param err pass's and gpg's standard error, status lines included.
   */
  void reportReencryptFailure(Enums::PROCESS pid, const QString &out,
                              const QString &err);
  /**
   * @brief With signed lists, note the lists that apply at @p path
   * (noteListsAt()), so one removed later is missed. Not noted is logged
   * only: pass itself goes by what is on disk.
   * @param path The entry or folder pass writes or wrote.
   */
  void noteLists(const QString &path);
  /**
   * @brief Finish a `pass init`, `mv` or `cp`: hold the automatic push for
   * a run that left entries to the previous recipients or failed after its
   * commit, release the holds a clean init covers, report what Git did not
   * record, then send any deferred push and hand the completion on.
   * @param pid PASS_INIT, PASS_MOVE or PASS_COPY.
   * @param exitCode pass's exit code.
   * @param out pass's standard output.
   * @param err pass's and gpg's standard error, status lines included.
   */
  void finishRecipientRun(Enums::PROCESS pid, int exitCode, const QString &out,
                          const QString &err);
  /**
   * @brief Remove a linked folder for Remove(): unlink it here, so that
   * `pass rm -rf` cannot follow it, and have pass's git forget and commit
   * it. Reports a failure, or ends with finishedRemove() or the queued
   * commit.
   * @param full The link's cleaned absolute path.
   */
  void removeLinkedFolder(const QString &full);
  /**
   * @brief Once the last queued init, move or copy has completed, make the
   * push asked for meanwhile (GitPush()). An automatic one is dropped while
   * a re-encryption in this store is held, and the status line says why; one
   * asked for by hand goes.
   */
  void sendDeferredPush();
  /**
   * @brief Judge a queued linked-folder removal commit by what is left
   * staged in the store it ran in: `pass git` exits 0 whatever git did.
   * @param commit The folder and the store it was queued for.
   * @param out The commit's standard output.
   * @param err The commit's standard error.
   */
  void finishLinkCommit(const LinkCommit &commit, const QString &out,
                        const QString &err);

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
   * @param force Overwrite an existing entry named as @p dest; without it
   *        that is refused (pass would otherwise force). Nothing else that
   *        exists where pass would write is overwritten, with or without it.
   */
  void passMoveOrCopy(PROCESS id, const QString &subcommand, const QString &src,
                      const QString &dest, bool force);
  /// What `pass mv`/`pass cp` is handed and what it then does with it.
  struct PassMoveTarget {
    QString passSrc;  ///< The source name handed to pass.
    QString passDest; ///< The destination name handed to pass.
    /// pass's own destination ($new_path): what it re-encrypts and stages,
    /// absolute.
    QString newPath;
    /// What comes out: newPath, or the source's name inside it when newPath
    /// is a folder (mv and cp put it there), absolute. Move() and Copy()
    /// refuse that case, unless the folder is the source itself respelled.
    QString written;
  };
  /**
   * @brief Name @p src and @p dest for `pass mv`/`pass cp`, and work out
   * where pass 1.7.4 then puts the source.
   *
   * pass resolves the names by its own rules: it takes the entry `<name>.gpg`
   * over a folder of the same name unless the name ends in a slash, appends
   * `.gpg` to the destination unless a folder is moved or the destination is
   * a folder (a link to one included), and mv and cp put the source inside
   * such a folder. The checks run on what this returns, not on the names as
   * the caller spelled them.
   * @param src The entry file or folder to move or copy, absolute.
   * @param dest The path it is to have, absolute, as the caller spelled
   *        it. `.gpg` is stripped from an entry's, which pass appends.
   * @return The names for pass and the paths it touches.
   */
  auto passMoveTarget(const QString &src, const QString &dest) const
      -> PassMoveTarget;
  /**
   * @brief Whether a move or copy stops at what already lies at pass's
   * destination: the source itself under its own name (nothing to do), or
   * anything else there, which is refused with a message. That includes a
   * folder of the name, which pass would move or copy into.
   * @param id PASS_MOVE or PASS_COPY, for the message title.
   * @param src The entry file or folder, absolute.
   * @param srcFileInfo @p src, as the caller already asked about it.
   * @param dest The destination as the caller spelled it, absolute.
   * @param occupied pass's own destination (PassMoveTarget::newPath).
   * @param force Consent to overwrite the entry named as @p dest only.
   * @return true when pass must not run.
   */
  auto stopsAtOccupiedTarget(PROCESS id, const QString &src,
                             const QFileInfo &srcFileInfo, const QString &dest,
                             const QString &occupied, bool force) -> bool;
  /**
   * @brief Whether a move or copy is refused for what pass would do along
   * the way: re-encrypt to an unverified list, follow a link inside a copied
   * folder, commit over unfinished or unrecorded Git work, move ignored
   * files, or encrypt to a key line two key blocks hold.
   * @param id PASS_MOVE or PASS_COPY.
   * @param src The entry file or folder, absolute.
   * @param srcFileInfo @p src, as the caller already asked about it.
   * @param target Where pass puts it.
   * @return true when refused; the refusal has been shown.
   */
  auto refuseMoveOrCopyRisks(PROCESS id, const QString &src,
                             const QFileInfo &srcFileInfo,
                             const PassMoveTarget &target) -> bool;
  /**
   * @brief The recipient lines pass re-encrypts to when it moves or copies
   * @p src as @p target says: the destination's list, the lists in a moved
   * folder, and those in a folder it writes into.
   * @param src The entry file or folder, absolute.
   * @param target Where pass puts it.
   * @param srcIsDir Whether @p src is a folder, as already established.
   * @param intoFolder Whether pass writes into an existing folder, as
   *        already established.
   * @return The lines, unsorted, possibly repeated.
   */
  [[nodiscard]] auto linesPassEncryptsTo(const QString &src,
                                         const PassMoveTarget &target,
                                         bool srcIsDir, bool intoFolder)
      -> QStringList;
  /**
   * @brief @p path as `pass` names it: relative to the store, without the
   * `.gpg` pass appends itself.
   * @param path The file or folder, absolute or relative to the working
   *        directory.
   * @param stripGpg Whether to drop a trailing `.gpg`.
   * @return The store-relative name.
   */
  auto passName(const QString &path, bool stripGpg) const -> QString;

  /**
   * @brief Whether the failed `pass insert` wrote its entry before its git
   * step failed. pass does not say, so: the entry's bytes differ from what
   * they were when that insert started to run (a new entry appeared, or an
   * existing one was rewritten), and pass did not say that the encryption
   * broke off (gpg can leave a partial file behind then).
   * @param err What pass reported on stderr.
   * @return true when the entry was written.
   */
  [[nodiscard]] auto insertWritten(const QString &err) const -> bool override;

  /**
   * @brief Refuse to have pass encrypt @p file when the list it would use
   * is a link (refuseLinkedList()), pass would read it differently from
   * QtPass (refuseMisreadList()), or, with signing on, not one QtPass
   * accepts: its folder's own list was passed over, the signature does not
   * verify, or the list is older than one this device accepted or signed
   * for another folder.
   * @param file The entry (or the place a move or copy writes to).
   * @return Whether it was refused (and the user told).
   */
  auto refuseUnverifiedList(const QString &file) -> bool;
  /**
   * @brief The lines of every folder's own `.gpg-id` that pass's walk of
   *        @p dir meets, for keyLinesHeldTwice(): pass re-encrypts each
   *        entry there to its folder's nearest list.
   * @param dir The folder pass walks.
   * @param except A list left out (the one Init() replaces); empty for none.
   * @return Their lines, together.
   */
  auto listLinesUnder(const QString &dir, const QString &except) -> QStringList;
  /**
   * @brief Whether pass re-encrypting @p entry to @p target would hand it to
   *        someone who cannot read it now, less whom the change from
   *        @p before to @p target adds.
   * @param entry The entry.
   * @param target The list pass would encrypt it to.
   * @param before The list that applied to it until now.
   * @param probes Probes of lists made so far, by their joined lines.
   * @return true when it would gain such a reader, or the target list
   *         cannot be probed.
   */
  auto entryWouldGain(const QString &entry, const QStringList &target,
                      const QStringList &before,
                      QHash<QString, std::optional<QSet<QString>>> &probes)
      -> bool;

  /**
   * @brief Refuse to have pass encrypt @p file when the walk to its list
   * meets a `.gpg-id` that is a link or junction (Pass::linkedGpgId()),
   * with or without a signing key: pass would follow it, while QtPass shows
   * the list of a folder above it.
   * @param file The entry or folder.
   * @param within When set, only a link under this folder (absolute,
   *        cleaned, with a trailing "/") is refused.
   * @param except A list about to be written (`pass init`'s own), not
   *        refused.
   * @param walks Passed on to Pass::linkedGpgId(), for a check of many
   *        folders; null for none.
   * @return Whether it was refused (and the user told).
   */
  auto refuseLinkedList(const QString &file, const QString &within = QString(),
                        const QString &except = QString(),
                        LinkedWalks *walks = nullptr) -> bool;

  /**
   * @brief Refuse to have pass encrypt @p file when its nearest `.gpg-id`
   * holds lines pass reads differently from the Users dialog
   * (Pass::passReadsDifferently()), with or without a signing key: pass
   * would encrypt to recipients the dialog does not show. A list that is
   * there but not a regular file within Util::kMaxGpgIdBytes is refused
   * too; a missing one is left to pass.
   * @param file The entry or folder.
   * @param within When set, only a list under this folder (absolute,
   *        cleaned, with a trailing "/") is refused.
   * @param except A list about to be written (`pass init`'s own), not
   *        refused.
   * @param checked Lists already found fine in this walk; the list is added
   *        when it is.
   * @return Whether it was refused (and the user told).
   */
  auto refuseMisreadList(const QString &file, const QString &within,
                         const QString &except, QSet<QString> &checked) -> bool;

  /**
   * @brief Run a git command in the store through `pass git`, blocking.
   * @param args The git arguments (without `git`).
   * @param out Receives stdout; may be null.
   * @return true when `pass git` ran and exited 0 (git on).
   */
  auto storeGit(const QStringList &args, QString *out) -> bool override;

  /**
   * @brief Run a git command in the store through `pass git`, blocking,
   * whether Git is on or not.
   * @param args The git arguments (without `git`).
   * @param out Receives stdout; may be null.
   * @return The exit code, or -1 for a run that did not finish (not
   *         started, killed, or stopped for printing more than
   *         Executor::kMaxStdoutBytes).
   */
  auto storeGitRun(const QStringList &args, QString *out) -> int;

  /**
   * @brief The Git repository pass commits @p path in: the store's own, or
   * one a folder in it holds (pass looks for the repository from the
   * path's folder, as git does).
   * @param path An absolute path in the store; it need not exist yet.
   * @return The repository's folder relative to the store, empty for the
   *         store's own (or when git cannot say).
   */
  auto repositoryOf(const QString &path) -> QString;

  /**
   * @brief `git status --porcelain -z` through `pass git`, read: one
   * "XY name" per entry, a rename's old name dropped. Empty without Git, or
   * when git cannot say.
   * @param args Further status arguments (options, then a pathspec relative
   *        to @p repository).
   * @param repository The repository to ask, as repositoryOf() gives it;
   *        its entries are named from the store.
   * @param known Set to false when git status did not finish (its output
   *        then says nothing); may be null.
   * @return The entries.
   */
  auto statusEntries(const QStringList &args,
                     const QString &repository = QString(),
                     bool *known = nullptr) -> QStringList;

  /**
   * @brief What git has not recorded at @p paths: `git status --porcelain`
   * lines, through `pass git`. Empty without Git, or when git cannot say.
   * @param paths Absolute paths in the store.
   * @param ignored Whether ignored files are listed too (as `!!`).
   * @param known Set to false when a git status did not finish; may be
   *        null.
   * @return The status entries, "XY name" each.
   */
  auto unrecorded(const QStringList &paths, bool ignored, bool *known = nullptr)
      -> QStringList;

  /**
   * @brief Refuse a `pass init`, `mv`, `cp` or `insert` when @p paths hold
   * changes git has not recorded, or anything at all is staged in the
   * repository it commits in. pass stages the folder it wrote with
   * `git add` and then commits the whole index, so a plaintext export lying
   * in the folder or staged anywhere, or files a failed pull wrote, would be
   * committed and pushed along with the change. Ignored files are left
   * alone, as `git add` leaves them. When the changes include untracked
   * files a file manager writes by itself (`.DS_Store`, `Thumbs.db`), the
   * message says which `.gitignore` lines keep them out for good, for the
   * `.gitignore` of each repository that reports them (unless a deeper
   * rule there un-ignores them again).
   * @param paths Absolute paths in the store that pass will stage; empty
   *        for none (an insert stages its own entry alone).
   * @param committing Absolute paths pass commits: the index of each one's
   *        repository (see repositoryOf()) is checked.
   * @return Whether it was refused (and the user told).
   */
  auto refuseUnrecordedChanges(const QStringList &paths,
                               const QStringList &committing) -> bool;

  /**
   * @brief Tell the user that git status did not finish, so whether Git
   * recorded the change is not known.
   */
  void reportUnrecordedStatusUnknown();

  /**
   * @brief After a `pass insert`, `init`, `mv` or `cp` that exited 0, say
   * so when git did not record the entries it wrote: pass exits 0 whatever
   * its `git add` and commit did (an entry a .gitignore matches, say), and
   * an unrecorded entry is not pushed and a pull may overwrite it.
   * @param paths Absolute paths the change wrote.
   */
  void reportUnrecorded(const QStringList &paths);
  /**
   * @brief After a `pass rm` that exited 0, say so when git did not record
   * the removal: pass exits 0 whatever its `git rm` and commit did, and a
   * removal git has not recorded is not pushed, so a pull or a teammate's
   * clone still has the entry.
   * @param path Absolute path of the entry or folder that was removed.
   */
  void reportUnrecordedRemoval(const QString &path);

  /**
   * @brief Refuse a `pass cp` of the folder @p src when anything in it is a
   * symbolic link or NTFS junction, or a folder in it holds a name Qt cannot
   * read.
   *
   * pass copies with `cp -r`. GNU cp copies a link as a link, but BSD and
   * macOS cp follow it with `-r`, so what a link pushed into a shared store
   * points to (a file in the user's home) would be copied into the store and
   * committed. Refused on every platform, so the result does not depend on
   * which cp pass finds. Hidden folders are walked too; links are not
   * followed.
   * @param src The folder to copy.
   * @return Whether it was refused (and the user told).
   */
  auto refuseLinkInCopiedFolder(const QString &src) -> bool;

  /**
   * @brief Refuse a `pass mv` or `cp` of the folder @p src when a file in
   * it that Git ignores would not be ignored where it lands: a rule naming
   * the old place (`/team/export.csv`) does not follow the file, and pass
   * stages the new path whole. Entries and recipient lists are not counted:
   * committing those is what pass is for.
   * @param src The folder moved or copied (anything else passes).
   * @param dest Where to, as handed to pass: an existing folder takes it in.
   * @return Whether it was refused (and the user told).
   */
  auto refuseIgnoredThatMoves(const QString &src, const QString &dest) -> bool;

  /**
   * @brief Those of @p moving that a `.gitignore` inside the folder
   * @p from ignores, by `git check-ignore -v`: the rule moves with them.
   * @param repository Where the files lie now, as repositoryOf() gives it.
   * @param from The folder, relative to that repository.
   * @param moving Its ignored files, relative to that repository.
   * @return The files a rule within @p from ignores; none when git could
   *         not say.
   */
  auto ignoredByRulesWithin(const QString &repository, const QString &from,
                            const QStringList &moving) -> QStringList;

  /**
   * @brief `git check-ignore --stdin -z` on @p paths through `pass git`.
   * @param repository Where to ask, as repositoryOf() gives it.
   * @param paths Paths relative to that repository.
   * @param verbose Whether to ask which rule matched (`-v`): four fields
   *        per ignored path (rule's file, line, pattern, path).
   * @param fields Receives the output's fields: the ignored paths, or the
   *        four fields each with @p verbose.
   * @return false when git could not say.
   */
  auto checkIgnore(const QString &repository, const QStringList &paths,
                   bool verbose, QStringList *fields) -> bool;

  /**
   * @brief Refuse, and tell the user, when @p entry is set: an entry named
   * like a password that is no regular file, which pass would hand to gpg.
   * @param entry Its path, or empty when there is none.
   * @return Whether it was refused.
   */
  auto refuseSpecialEntry(const QString &entry) -> bool;

  /**
   * @brief Refuse, and tell the user, when the store-relative name of
   * @p path holds a line feed or carriage return.
   *
   * pass finds an entry's folder with `$(dirname -- "$path")`, and command
   * substitution drops trailing line feeds: for `Finance<LF>/x` pass reads
   * `Finance/.gpg-id`, not the list QtPass checked. A co-writer can push
   * such a folder beside a real one. Move and copy are not refused: pass
   * finds the folder there without a command substitution, and renaming is
   * how the user gets rid of such a name.
   * @param path An entry or folder in the store.
   * @return Whether it was refused.
   */
  auto refuseLineBreakName(const QString &path) -> bool;

  /**
   * @brief For a folder pass is about to re-encrypt in a move or copy:
   * refuse when an entry pass's walk takes (hidden ones included) is no
   * regular file (refuseSpecialEntry()), or when the signed list of one of
   * them is not one QtPass accepts where it lies now (as
   * refuseUnverifiedList()).
   * @param dir The folder moved or copied, or the existing folder written
   *        into. Each of its folders' lists counts, used by an entry yet or
   *        not: a copy merges into a folder of the same name, so lists on
   *        either side meet the other side's entries.
   * @param onlyListsWithin Whether only lists inside @p dir count: for the
   *        folder that moves, whose entries get the destination's list in
   *        place of any list above it.
   * @param except A list about to be written (`pass init`'s own), neither
   *        verified nor refused for being missing.
   * @return Whether it was refused (and the user told).
   */
  auto refuseUnverifiedTree(const QString &dir, bool onlyListsWithin,
                            const QString &except = QString()) -> bool;

  /**
   * @brief The verifier for signed lists, gpg in the store's environment.
   * @return A GpgIdSigner with the configured signing keys.
   */
  auto listSigner() -> GpgIdSigner;

  /**
   * @brief The checks of refuseUnverifiedList() for @p file's nearest list,
   * once per list.
   * @param file The entry.
   * @param signer The verifier.
   * @param verified The lists already found good; extended.
   * @param within When set, only a list under this folder (absolute,
   *        cleaned, with a trailing "/") is verified; the skipped-list check
   *        applies regardless.
   * @param except A list about to be written, neither verified nor refused
   *        for being missing.
   * @param walks Passed on to skippedGpgId(), for a check of many folders;
   *        null for none.
   * @return Whether it was refused (and the user told).
   */
  auto refuseList(const QString &file, const GpgIdSigner &signer,
                  QSet<QString> &verified, const QString &within = QString(),
                  const QString &except = QString(),
                  SkippedWalks *walks = nullptr) -> bool;

  /**
   * @brief The executor is about to run (or drop) its next item: for an
   * insert, take its entry from m_insertQueue and fingerprint it now, not
   * when it was queued, so an earlier queued save of the same entry counts
   * as "before". Kept in m_insertPending for that insert's own completion.
   * For `pass init`, `mv` and `cp`, add `--status-fd 2` to that one
   * process's PASSWORD_STORE_GPG_OPTS, so finished() can tell whether every
   * entry was re-encrypted (reencryptFailed()), and move its scope from
   * m_reencryptScopes to m_reencryptPending (dropped when it does not
   * complete). A `pass rm` moves its path from m_removeQueue to
   * m_removePending the same way.
   * @param id The item's process id.
   * @param completes Whether a completion follows (not for a dropped one).
   */
  void onDequeuing(int id, bool completes);

  /**
   * @brief A SHA-256 of the size and first 64 KiB of the regular file
   * @p path (opened without following a link or blocking on a FIFO).
   *
   * Enough to tell a rewritten entry: each encryption starts with a fresh
   * session key. Not the whole file, which a co-writer could pad to
   * gigabytes on the GUI thread's way.
   * @param path The entry's file.
   * @return The hash; empty when @p path is no readable regular file.
   */
  static auto entryFingerprint(const QString &path) -> QByteArray;

  /// An insert's entry and its fingerprint when the insert started to run
  /// (empty when the entry did not exist).
  struct InsertRecord {
    QString target;    ///< The entry's file.
    QByteArray before; ///< Its fingerprint when the insert started.
  };
  /// The entries of the queued inserts, oldest first.
  QQueue<QString> m_insertQueue;
  /// The inserts that left the queue and have yet to complete, in the
  /// order their completions come (a failed start's error is posted, and
  /// the executor starts nothing else until it is out).
  QQueue<InsertRecord> m_insertPending;
  /// The insert whose completion is being handled.
  InsertRecord m_insertDone;
  /// What each queued `pass rm` removes (absolute path), oldest first.
  QQueue<QString> m_removeQueue;
  /// The removals that left the queue and have yet to complete, in
  /// completion order; a dropped one never gets here.
  QQueue<QString> m_removePending;
  /// What each queued init, move or copy re-encrypts (its folder, or the
  /// destination), oldest first, for the push hold.
  QQueue<QString> m_reencryptScopes;
  /// The scopes of the inits, moves and copies that left the queue and have
  /// yet to complete, in completion order; one the executor drops never
  /// gets here, so it cannot pair with a later command's completion.
  QQueue<QString> m_reencryptPending;
  /// A push was asked for while an init, move or copy was queued or
  /// running: sendDeferredPush() makes it once they have completed.
  bool m_pushAfterReencrypt = false;
  /// One of those pushes was asked for by hand: it goes despite a hold.
  bool m_deferredPushByHand = false;

public:
  /**
   * @brief Construct a RealPass instance.
   */
  RealPass();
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
  /**
   * @brief Whether a `pass git push` that exited 0 left the branch's
   * commits where they were: the place it pushes to (`@{push}`) is still
   * behind HEAD.
   *
   * pass exits 0 whatever git did, and a push that failed before any ref
   * line (the remote unreachable, a login refused) has no "[rejected]"
   * for pushRejected() to see; git's own "fatal:" is in the user's
   * language. This asks git instead, in a way no locale changes.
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
   * @param timeoutMs How long the lookups may take together; -1 for no
   *        limit. Out of time, they count as nothing found.
   * @return true when Git is on and one of those holds; false otherwise,
   *         or when there is nothing to compare with (no upstream).
   */
  auto pullLeftChanges(int timeoutMs = -1) -> bool;
  /**
   * @brief Whether a `pass init`, `mv` or `cp` that exited 0 left entries
   * as they were: pass carries on past an entry gpg could not re-encrypt.
   *
   * Judged by gpg's status lines (onDequeuing() adds `--status-fd 2`),
   * which no locale changes: an INV_RECP, FAILURE or DECRYPTION_FAILED
   * line, or fewer END_ENCRYPTION lines than the entries pass said it was
   * re-encrypting ("name: reencrypting to ..." on stdout). KEYEXPIRED and
   * NO_SECKEY alone are not failures.
   * @param out pass's standard output.
   * @param err pass's and gpg's standard error.
   * @return true on a failure; false without any status line, since then
   *         the option did not reach gpg and there is nothing to judge by.
   */
  static auto reencryptFailed(const QString &out, const QString &err) -> bool;
  /**
   * @brief reencryptFailed() on status records already counted, as the
   *        Executor counts them over the whole of stderr
   *        (Executor::lastStatusCounts()): the stderr text it hands on is
   *        capped, and a large store's END_ENCRYPTION lines would not all
   *        be in it.
   * @param out pass's standard output.
   * @param status gpg status keyword to the number of its lines.
   * @return As reencryptFailed().
   */
  static auto reencryptFailed(const QString &out,
                              const QHash<QString, qint64> &status) -> bool;
  /**
   * @brief Destructor; lets the search workers wind down.
   */
  ~RealPass() override;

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
   * @brief Run `pass git pull` and wait for it, at most @p timeoutMs.
   * @param timeoutMs Most milliseconds to wait (Pass::kBlockingPullMs).
   */
  void GitPull_b(int timeoutMs) override;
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
   * @brief Insert new password.
   * @param file Path to password file.
   * @param newValue Password content.
   * @param overwrite true to overwrite existing.
   */
  void Insert(QString file, QString newValue, bool overwrite) override;
  /**
   * @brief Remove an entry or folder with `pass rm`.
   *
   * A folder that is a link is unlinked here instead, without deleting its
   * target; that removal is committed only when Git is enabled and the
   * tracking lookup and index removal both report success.
   * @param file Store-relative entry path, without `.gpg` for a password
   *        file.
   * @param isDir true to remove a directory; false to remove a password
   *        file.
   */
  void Remove(QString file, bool isDir) override;
  auto entriesInitWouldWiden(const QString &dir, const QList<UserInfo> &users)
      -> QStringList override;
  auto entriesMoveWouldWiden(const QString &src, const QString &dest)
      -> QStringList override;
  /**
   * @brief As written: pass hands each line to gpg itself, so the probe
   *        must reach what pass will.
   * @param line One recipient line.
   * @return @p line.
   */
  [[nodiscard]] auto recipientArgument(const QString &line) const
      -> QString override {
    return line;
  }
  /**
   * @brief Initialize password store.
   * @param path Store root path.
   * @param users GPG recipients.
   */
  void Init(QString path, const QList<UserInfo> &users) override;

protected:
  /**
   * @brief Finish a process; a linked-folder removal commit (GIT_COMMIT,
   * which RealPass uses for nothing else) is judged by finishLinkCommit().
   * @param id Process identifier.
   * @param exitCode Exit code.
   * @param out Standard output.
   * @param err Standard error.
   */
  void finished(int id, int exitCode, const QString &out,
                const QString &err) override;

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
   * @brief Search all password content by GPG-decrypting each real `.gpg`
   * file, as ImitatePass does.
   *
   * Not `pass grep`: that enumerates with `find -L`, which follows a link
   * out of the store and decrypts what it finds there. Same pattern
   * semantics as ImitatePass::Grep (QRegularExpression).
   * @param pattern Search pattern (QRegularExpression).
   * @param caseInsensitive true for case-insensitive search.
   */
  void Grep(QString pattern, bool caseInsensitive) override;
  /**
   * @brief Stop the running search (NativeGrep::cancel()).
   */
  void CancelGrep() override { m_grep.cancel(); }
};

#endif // SRC_REALPASS_H_
