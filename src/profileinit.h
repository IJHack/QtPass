// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Initialising a new profile's store (.gpg-id, signature, Git) with
 * blocking processes, apart from the active store's backend.
 */
#ifndef SRC_PROFILEINIT_H_
#define SRC_PROFILEINIT_H_

#include <QCoreApplication>
#include <QList>
#include <QProcessEnvironment>
#include <QString>

class QProcess;
struct AppSettings;
struct UserInfo;

/**
 * @class ProfileInit
 * @ingroup settings
 * @brief Turn a directory into a password store without going through the
 *        Pass backend of the currently active store.
 *
 * The backend is a shared singleton bound to the active store (settings
 * snapshot, PASSWORD_STORE_DIR, one FIFO of asynchronous processes), so a
 * new profile cannot be initialised through it without racing the active
 * store (#1774). Everything here is synchronous and touches only @p dir.
 */
class ProfileInit {
  Q_DECLARE_TR_FUNCTIONS(ProfileInit)

public:
  /**
   * @brief The environment QtPass runs gpg in outside the active store's
   * backend: the system's, with GNUPGHOME set to the configured GPG home
   * when there is one, so lookups and signatures use the keyring that signs.
   * @param s The settings naming the GPG home.
   * @return The environment for a gpg process.
   */
  static auto gpgEnvironment(const AppSettings &s) -> QProcessEnvironment;
  /**
   * @brief Check if a profile path needs initialization.
   * @param path The profile path to check.
   * @return true if the path exists but has no .gpg-id file.
   */
  static auto needsInit(const QString &path) -> bool;

  /**
   * @brief Write the recipients and, if wanted, put the folder under git.
   *
   * Writes `<dir>/.gpg-id` with the enabled key ids, signs it when
   * @p s.passSigningKey is set, and when @p useGit runs `git init`,
   * `git add` and `git commit` inside @p dir with blocking processes.
   * Existing `*.gpg` files are left alone: re-encrypting them needs the
   * backend, i.e. the profile has to be the active store; @p note says so.
   * @param dir Directory to initialise; created if missing.
   * @param users Key list; only entries with enabled == true are written.
   * @param settings Settings for the gpg/git executables and the signing
   *        key; with no signing key set, one exported for pass counts
   *        (GpgIdSigner::settingOrExported()).
   * @param useGit Whether to create a repository and commit the file.
   * @param note Receives a translated message for the user (empty on a quiet
   *             success): the error, or the warning about existing entries.
   * @return true when the .gpg-id (and signature/commit if requested) is in
   *         place.
   */
  static auto initialise(const QString &dir, const QList<UserInfo> &users,
                         const AppSettings &settings, bool useGit,
                         QString *note) -> bool;

  /**
   * @brief Put an existing store under Git: `git init`, stage the `.gpg`
   * entries and the `.gpg-id` files (nothing else that may lie around in the
   * folder) and make a first commit, with blocking processes of their own in
   * @p dir.
   * @param dir The store.
   * @param s Settings for the git executable.
   * @param note Receives a translated error on failure.
   * @return true when the repository exists and the commit is made.
   */
  static auto initGit(const QString &dir, const AppSettings &s, QString *note)
      -> bool;

  /**
   * @brief Whether git has a name and e-mail to commit with, i.e.
   * `user.name` and `user.email` resolve (globally or in @p dir).
   * @param dir Directory to ask in; a repository's own config counts.
   * @param s Settings for the git executable.
   * @return true when a commit would not fail for lack of an identity.
   */
  static auto gitIdentityConfigured(const QString &dir, const AppSettings &s)
      -> bool;

private:
  ProfileInit() = default;
  /**
   * @brief Whether the profile has a signing key whose secret key gpg does
   * not hold, so no list may be written: writing one takes the next
   * generation, and an unsigned list then leaves this device's record ahead
   * of the store's own.
   * @param s The settings naming gpg, its home and the signing key.
   * @param note Receives the translated reason, naming a configured GPG
   *        home that does not exist.
   * @return true when initialising must stop.
   */
  static auto signingKeyUnavailable(const AppSettings &s, QString *note)
      -> bool;
  /**
   * @brief The encrypted entries under @p dir that the new root list
   * covers: visible regular `.gpg` files, sub-folders included, except
   * those under a sub-folder whose own `.gpg-id` decides for them (as pass
   * reads it with @p viaPass, as the native backend does without).
   * @param dir The store, absolute.
   * @param viaPass Whether the profile uses the `pass` backend.
   * @return The entries that kept their old recipients.
   */
  static auto entriesOnThisList(const QString &dir, bool viaPass)
      -> QStringList;
  /**
   * @brief Write the enabled recipients to @p gpgIdFile, whole or not at
   * all; with @p signed_ the list carries the generation and folder header a
   * signed store's lists are checked against (GpgIdGeneration).
   * @param gpgIdFile The `.gpg-id` to write.
   * @param users The recipients; the enabled ones are written.
   * @param signed_ Whether the store gets a signing key, i.e. the header.
   * @param note Receives the reason on failure.
   * @param written Receives the exact bytes written, if not null.
   * @return Whether the file was written.
   */
  static auto writeGpgId(const QString &gpgIdFile, const QList<UserInfo> &users,
                         bool signed_, QString *note,
                         QByteArray *written = nullptr) -> bool;
  /**
   * @brief Sign the list just written as @p gpgIdFile, over the bytes
   * @p contents that were written.
   * @param gpgIdFile The `.gpg-id`; `<gpgIdFile>.sig` is written.
   * @param contents The bytes written as that file.
   * @param s The settings naming gpg and the signing key.
   * @param note Receives the reason on failure.
   * @return Whether the signature is in place.
   */
  static auto signGpgId(const QString &gpgIdFile, const QByteArray &contents,
                        const AppSettings &s, QString *note) -> bool;
  /**
   * @brief `git init` in @p dir, stage the `.gpg-id` and its signature, and
   * commit them (signed when `pass.signcommits` is set), with a QProcess of
   * its own in the store's Git environment.
   * @param dir The store, absolute.
   * @param gpgIdFile The `.gpg-id` just written.
   * @param sigFile Its `.sig`, or empty when the store is not signed.
   * @param s Settings for the git executable and the GPG home.
   * @param note Receives a translated error naming the failed git command.
   * @return Whether the commit was made.
   */
  static auto commitGpgId(const QString &dir, const QString &gpgIdFile,
                          const QString &sigFile, const AppSettings &s,
                          QString *note) -> bool;
  /**
   * @brief Run one set-up git command on @p git and wait for it: `init` and
   * `add`, which read what lies in the folder, for at most two minutes, as
   * the window waits too; a commit, which git may sign and so wait for the
   * passphrase, without a limit.
   * @param git The process, set up for the store.
   * @param s Settings for the git executable.
   * @param dir The store, named in the note.
   * @param args The git arguments; the first names the command.
   * @param note Receives a translated error naming the command, or that it
   *        ran out of time.
   * @return Whether the command succeeded.
   */
  static auto runGit(QProcess &git, const AppSettings &s, const QString &dir,
                     const QStringList &args, QString *note) -> bool;
  /**
   * @brief Whether staging @p files in @p dir is refused because git could
   * wait on something there for good: a .gitattributes or .gitignore on
   * the way that is not a regular file, or a repository in a sub-folder.
   * @param dir The store.
   * @param files Paths relative to @p dir that git is to stage.
   * @param note Receives a translated reason naming the path.
   * @return true when git must not be run.
   */
  static auto refusedForGit(const QString &dir, const QStringList &files,
                            QString *note) -> bool;
};

#endif // SRC_PROFILEINIT_H_
