// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include "imitatepass.h"
#include "executor.h"
#include "util.h"
#include <QCryptographicHash>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QPointer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QThread>
#include <algorithm>
#include <utility>

#ifdef QT_DEBUG
#include "debughelper.h"
#endif

#ifdef Q_OS_UNIX
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace {

/// Most bytes of a .gpg-id.sig handed to gpg (see readBoundedRegularFile()).
constexpr qint64 kMaxSignatureBytes = 4 * 1024;
/// Most bytes of a .gpg-id handed to gpg.
constexpr qint64 kMaxGpgIdBytes = 1024 * 1024;

/**
 * @brief Read @p path whole when it is a regular file of at most
 *        @p maxBytes, without following a link and without blocking.
 *
 * A FIFO planted under the name would block gpg, and the GUI thread
 * waiting for it; a sparse file of gigabytes would be read whole. On Unix
 * the file is opened with O_NONBLOCK and O_NOFOLLOW and checked with
 * fstat(), so nothing swapped in after a check of the name is read.
 * @param path The file.
 * @param maxBytes The most bytes accepted.
 * @param bytes Set to the contents on success.
 * @return true when the file was read.
 */
auto readBoundedRegularFile(const QString &path, qint64 maxBytes,
                            QByteArray *bytes) -> bool {
#ifdef Q_OS_UNIX
  int fd;
  do {
    fd = ::open(QFile::encodeName(path).constData(),
                O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
  } while (fd < 0 && errno == EINTR);
  if (fd < 0) {
    return false;
  }
  // Everything below goes through this descriptor: what was checked is
  // what is read.
  struct stat st{};
  bool ok =
      ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size <= maxBytes;
  QByteArray data;
  while (ok) {
    char buffer[4096];
    const ssize_t n = ::read(fd, buffer, sizeof buffer);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      ok = n == 0;
      break;
    }
    data.append(buffer, static_cast<int>(n));
    ok = data.size() <= maxBytes;
  }
  ::close(fd);
  if (ok) {
    *bytes = data;
  }
  return ok;
#else
  const QFileInfo info(path);
  QFile file(path);
  if (info.isSymLink() || !info.isFile() || info.size() > maxBytes ||
      !file.open(QIODevice::ReadOnly)) {
    return false;
  }
  *bytes = file.read(maxBytes + 1);
  return bytes->size() <= maxBytes;
#endif
}

/**
 * @brief The bytes of a recipients file.
 * @param path The `.gpg-id`.
 * @return Its bytes; empty when it is no regular file or cannot be read.
 */
auto gpgIdBytes(const QString &path) -> QByteArray {
  QByteArray bytes;
  return readBoundedRegularFile(path, kMaxGpgIdBytes, &bytes) ? bytes
                                                              : QByteArray();
}

/// The most bytes of an entry that are hashed: somewhat over the 64 MiB of
/// plaintext gpg may return.
constexpr qint64 kMaxEntryBytes = 65LL * 1024 * 1024;

/**
 * @brief SHA-256 of an entry's bytes. A link to a file is read, as gpg reads
 * it; one to a device, which may never end, is not.
 * @param path The entry.
 * @return The hash; empty when it is no regular file, too large, or cannot be
 *         read.
 */
auto entryHash(const QString &path) -> QByteArray {
  QFile file(path);
  if (!QFileInfo(path).isFile() || !file.open(QIODevice::ReadOnly)) {
    return {};
  }
  QCryptographicHash hash(QCryptographicHash::Sha256);
  qint64 total = 0;
  while (true) {
    const QByteArray chunk = file.read(64LL * 1024);
    if (chunk.isEmpty()) {
      break;
    }
    total += chunk.size();
    if (total > kMaxEntryBytes) {
      return {};
    }
    hash.addData(chunk);
  }
  return file.error() == QFileDevice::NoError ? hash.result() : QByteArray();
}

/**
 * @brief entryHash() of the entries under a folder that its list applies to,
 * hidden ones included. One below a `.gpg-id` of its own is not given to whom
 * the folder's list adds, also not when a pull removes that list.
 * @param folder The folder.
 * @param store The password store.
 * @return The hashes by cleaned path.
 */
auto entryHashesUnder(const QString &folder, const QString &store)
    -> QHash<QString, QByteArray> {
  const auto listOf = [&store](const QString &file) {
    return QDir::cleanPath(Pass::getGpgIdPath(file, store));
  };
  const QString list = listOf(QDir(folder).filePath(QStringLiteral("x.gpg")));
  QHash<QString, QByteArray> hashes;
  QDirIterator entries(folder, {QStringLiteral("*.gpg")},
                       QDir::Files | QDir::Hidden,
                       QDirIterator::Subdirectories);
  while (entries.hasNext()) {
    const QString entry = entries.next();
    if (listOf(entry) == list) {
      hashes.insert(QDir::cleanPath(entry), entryHash(entry));
    }
  }
  return hashes;
}

} // namespace

using Enums::CLIPBOARD_ALWAYS;
using Enums::CLIPBOARD_NEVER;
using Enums::CLIPBOARD_ON_DEMAND;
using Enums::GIT_ADD;
using Enums::GIT_COMMIT;
using Enums::GIT_COPY;
using Enums::GIT_INIT;
using Enums::GIT_MOVE;
using Enums::GIT_PULL;
using Enums::GIT_PUSH;
using Enums::GIT_RM;
using Enums::GPG_GENKEYS;
using Enums::INVALID;
using Enums::PASS_COPY;
using Enums::PASS_GREP;
using Enums::PASS_INIT;
using Enums::PASS_INSERT;
using Enums::PASS_MOVE;
using Enums::PASS_OTP_GENERATE;
using Enums::PASS_REMOVE;
using Enums::PASS_SHOW;
using Enums::PROCESS_COUNT;

/**
 * @brief ImitatePass::ImitatePass for situations when pass is not available
 * we imitate the behavior of pass https://www.passwordstore.org/
 */
ImitatePass::ImitatePass() = default;

ImitatePass::~ImitatePass() {
  static constexpr int kGrepThreadTimeoutMs = 5000;
  for (QThread *t : std::as_const(m_grepThreads))
    if (t && t->isRunning())
      t->requestInterruption();
  QElapsedTimer elapsed;
  elapsed.start();
  for (QThread *t : std::as_const(m_grepThreads)) {
    if (t && t->isRunning()) {
      const int remaining =
          kGrepThreadTimeoutMs - static_cast<int>(elapsed.elapsed());
      if (remaining > 0)
        t->wait(remaining);
    }
  }
}

auto ImitatePass::commitName(const QString &path) const -> QString {
  QString name = QDir(m_settings.passStore).relativeFilePath(path);
  // Not under the store as spelled (a copy from elsewhere, the store's
  // other spelling through a link, another drive): "../.." or an absolute
  // path would carry the local layout too, so the file name alone.
  if (name == QLatin1String("..") || name.startsWith(QLatin1String("../")) ||
      Util::isAbsoluteFsPath(name)) {
    name = QFileInfo(path).fileName();
  }
  name.replace(Util::endsWithGpg(), "");
  return name;
}

auto ImitatePass::pgit(const QString &path) const -> QString {
  return translatePathForWsl(path, m_settings.gitExecutable);
}

auto ImitatePass::pgpg(const QString &path) const -> QString {
  return translatePathForWsl(path, m_settings.gpgExecutable);
}

/**
 * @brief ImitatePass::GitInit git init wrapper
 */
void ImitatePass::GitInit() {
  executeGit(GIT_INIT, {"init", pgit(m_settings.passStore)});
}

/**
 * @brief ImitatePass::GitPull git pull wrapper
 */
void ImitatePass::GitPull() {
  if (gitReady()) {
    executeGit(GIT_PULL, {"pull"});
  }
}

/**
 * @brief ImitatePass::GitPull_b git pull wrapper
 */
void ImitatePass::GitPull_b() {
  // -C the store: executeBlocking sets no working directory, so the pull
  // ran in QtPass's launch directory, another repository or none.
  Executor::executeBlocking(exec.environment(), m_settings.gitExecutable,
                            {"-C", pgit(m_settings.passStore), "pull"});
}

auto ImitatePass::pullBeforeReencrypt() -> bool {
  if (!m_settings.autoPull || !gitConfigured()) {
    return true;
  }
  emit statusMsg(tr("Updating password-store"), 2000);
  const QString git = m_settings.gitExecutable;
  const QString store = pgit(m_settings.passStore);
  if (Executor::executeBlocking(exec.environment(), git,
                                {"-C", store, "pull"}) == 0) {
    return true;
  }
  // One that stopped in a merge leaves conflict markers and an unmerged
  // index (scan ANT-2026-K22L035R).
  QString unmerged;
  if (Executor::executeBlocking(exec.environment(), git,
                                {"-C", store, "ls-files", "--unmerged"},
                                &unmerged) != 0) {
    // Unknown is not clean: the pull may have stopped in a merge.
    emit critical(tr("Git pull failed"),
                  tr("Could not check the store for unmerged files after the "
                     "pull. Check it with git before re-encrypting."));
    return false;
  }
  if (!unmerged.trimmed().isEmpty()) {
    emit critical(tr("Git pull failed"),
                  tr("The pull left the store with unmerged files. Resolve "
                     "the conflict before re-encrypting."));
    return false;
  }
  // One that fetched and then failed at one path in the checkout leaves
  // HEAD and the index where they were, with some pulled files already in
  // the work tree. No upstream (rev-list fails): nothing to merge.
  QString behind;
  if (Executor::executeBlocking(
          exec.environment(), git,
          {"-C", store, "rev-list", "--count", "HEAD..@{upstream}"},
          &behind) == 0 &&
      behind.trimmed().toInt() > 0) {
    emit critical(tr("Git pull failed"),
                  tr("The pull stopped before the store was up to date with "
                     "its remote, and may have left files of the pulled "
                     "commits in it. Check the store with git before "
                     "re-encrypting."));
    return false;
  }
  emit statusMsg(tr("Git pull failed, re-encrypting the store as it is"), 5000);
  return true;
}

/**
 * @brief ImitatePass::GitPush git push wrapper
 */
void ImitatePass::GitPush() {
  if (gitReady()) {
    executeGit(GIT_PUSH, {"push"});
  }
}

/**
 * @brief ImitatePass::Show shows content of file
 */
void ImitatePass::Show(QString file) {
  file = m_settings.passStore + file + ".gpg";
  QStringList args = {"-d",      "--quiet",    "--yes", "--no-encrypt-to",
                      "--batch", "--use-agent"};
  args << Pass::maxOutputArgs() << pgpg(file);
  executeGpg(PASS_SHOW, args);
}

/**
 * @brief ImitatePass::OtpGenerate generates an otp code
 */
void ImitatePass::OtpGenerate(QString file) {
#ifdef QT_DEBUG
  dbg() << "No OTP generation code for fake pass yet, attempting for file: " +
               file;
#else
  Q_UNUSED(file)
#endif
}

/**
 * @brief ImitatePass::Insert create new file with encrypted content
 *
 * @param file      file to be created
 * @param newValue  value to be stored in file
 * @param overwrite whether to overwrite existing file
 */
void ImitatePass::Insert(QString file, QString newValue, bool overwrite) {
  m_insertWritten = false;
  file = file + ".gpg";
  QString gpgIdPath = Pass::getGpgIdPath(file, m_settings.passStore);
  if (!verifyGpgIdFile(gpgIdPath)) {
    emit critical(tr("Check .gpg-id file signature!"), refusalFor(gpgIdPath));
    return;
  }
  transactionHelper trans(this, PASS_INSERT);
  QStringList recipients = Pass::getRecipientList(file, m_settings.passStore);
  if (recipients.isEmpty()) {
    // Already emit critical signal to notify user of error - no need to throw
    emit critical(tr("Can not edit"),
                  tr("Could not read encryption key to use, .gpg-id "
                     "file missing or invalid."));
    return;
  }
  // A line two key blocks hold may encrypt to either: refused, not guessed.
  if (refuseKeyLinesHeldTwice(recipients)) {
    return;
  }
  // --no-encrypt-to keeps an `encrypt-to` line in the user's gpg.conf from
  // adding a recipient that is not listed in the (possibly signed) .gpg-id;
  // --compress-algo=none mirrors pass(1). Both belong on every encrypt call.
  QStringList args = {"--batch",
                      "--status-fd",
                      "2",
                      "-eq",
                      "--compress-algo=none",
                      "--no-encrypt-to",
                      "--output",
                      pgpg(file)};
  for (auto &r : recipients) {
    args.append("-r");
    // A bare address as gpg's exact form, not a pattern.
    args.append(exactRecipientArg(r));
  }
  if (overwrite) {
    args.append("--yes");
  }
  args.append("-");
  executeGpg(PASS_INSERT, args, newValue);
  if (!m_settings.useWebDav && gitReady()) {
    // Git is used when enabled - this is the standard pass workflow
    // -f so the store's own .gitignore (a tracked file any co-writer of a
    // shared store can push) cannot keep an entry untracked. An ignored,
    // uncommitted entry is expendable to Git: a later pull that needs its
    // path deletes it, and the typed secret is then in no file and no commit.
    // Edits are staged too: an entry left ignored and untracked by an older
    // version would otherwise fail the commit below. On a tracked path the
    // add is a no-op.
    executeGit(GIT_ADD, {"add", "-f", pgit(file)});
    QString path = QDir(m_settings.passStore).relativeFilePath(file);
    path.replace(Util::endsWithGpg(), "");
    QString msg =
        QString(overwrite ? "Edit" : "Add") + " for " + path + " using QtPass.";
    gitCommit(file, msg);
  }
}

/**
 * @brief ImitatePass::gitCommit commit a file to git with an appropriate commit
 * message
 * @param file
 * @param msg
 */
void ImitatePass::gitCommit(const QString &file, const QString &msg) {
  if (file.isEmpty()) {
    executeGit(GIT_COMMIT, {"commit", "-m", msg});
  } else {
    executeGit(GIT_COMMIT, {"commit", "-m", msg, "--", pgit(file)});
  }
}

/**
 * @brief ImitatePass::Remove custom implementation of "pass remove"
 */
void ImitatePass::Remove(QString file, bool isDir) {
  file = m_settings.passStore + file;
  transactionHelper trans(this, PASS_REMOVE);
  // A folder or entry under a linked folder is outside the store: deleting
  // it would delete in the folder the link points to.
  if (Util::isBehindLink(file, m_settings.passStore)) {
    emit critical(tr("Refusing to delete through a link"),
                  tr("\"%1\" lies under a symbolic link, so it is not in the "
                     "store and was not deleted.")
                      .arg(QDir(m_settings.passStore).relativeFilePath(file)));
    return;
  }
  // The link checks here see the store as it is now; a pull still in flight
  // can change what they saw.
  if (refusePendingPull()) {
    return;
  }
  // A symbolic link found inside the store (one a `git pull` may have brought
  // in) is not a folder of the store. Never recurse through it: that would
  // empty whatever it points to outside the store. Remove the link itself only.
  // A folder comes with a trailing separator, through which lstat() follows
  // the link: look at the name without it, and remove that name.
  const bool isLink = QFileInfo(QDir::cleanPath(file)).isSymLink();
  if (isLink) {
    file = QDir::cleanPath(file);
  }
  if (!isDir) {
    file += ".gpg";
  }
  // A folder Git holds nothing of (just made and still empty, or with only
  // files that were never committed): git rm fails on the pathspec and
  // leaves it, so it is removed as without Git, and there is no commit to
  // make. Only on git's own word: a probe that failed (a damaged or locked
  // index) says nothing, and the folder then goes to git rm, which reports
  // it.
  const bool unknownToGit =
      isDir && !isLink && gitReady() && gitTracksNothingAt(file);
  if (gitReady() && !unknownToGit) {
    executeGit(GIT_RM, {"rm", (isDir && !isLink ? "-rf" : "-f"), pgit(file)});
    // Normalize path the same way as add/edit operations
    QString path = QDir(m_settings.passStore).relativeFilePath(file);
    path.replace(Util::endsWithGpg(), "");
    gitCommit(file, "Remove for " + path + " using QtPass.");
  } else {
    // Without Git nothing else reports a failure: git rm would print its own.
    if (isDir && !isLink) {
      QDir dir(file);
      if (!dir.removeRecursively()) {
        // As rm -rf, it went on past what it could not remove: the folder
        // is still there, without the entries that could go.
        emit critical(tr("Delete failed"),
                      tr("Could not remove all of %1. What could be removed "
                         "is gone; check what is left in it.")
                          .arg(file));
      }
    } else {
      QFile entry(file);
      if (!entry.remove()) {
        emit critical(
            tr("Delete failed"),
            tr("Could not remove %1: %2").arg(file, entry.errorString()));
      }
    }
  }
}

/**
 * @brief ImitatePass::Init initialize pass repository
 *
 * @param path      path in which new password-store will be created
 * @param users     list of users who shall be able to decrypt passwords in
 * path
 */
auto ImitatePass::checkSigningKeys(const QStringList &signingKeys) -> bool {
  QString out;
  QStringList args =
      QStringList{"--status-fd=1", "--list-secret-keys"} + signingKeys;
  int result = Executor::executeBlocking(m_settings.gpgExecutable, args, &out);
  if (result != 0) {
#ifdef QT_DEBUG
    dbg() << "GPG list-secret-keys failed with code:" << result;
#endif
    return false;
  }
  for (auto &key : signingKeys) {
    if (out.contains("[GNUPG:] KEY_CONSIDERED " + key)) {
      return true;
    }
  }
  return false;
}

/**
 * @brief Writes the selected users' GPG key IDs to a .gpg-id file.
 * @details Opens the specified file for writing, stores the key ID of each
 * enabled user on a separate line, and warns if none of the selected users has
 * a secret key available.
 *
 * @param QString &gpgIdFile - Path to the .gpg-id file to be written.
 * @param QList<UserInfo> &users - List of users to evaluate and write to the
 * file.
 * @return void - This function does not return a value.
 *
 */
void ImitatePass::writeGpgIdFile(const QString &gpgIdFile,
                                 const QList<UserInfo> &users) {
  QFile gpgId(gpgIdFile);
  if (!gpgId.open(QIODevice::WriteOnly | QIODevice::Text)) {
    emit critical(tr("Cannot update"),
                  tr("Failed to open .gpg-id for writing."));
    return;
  }
  bool secret_selected = false;
  for (const UserInfo &user : users) {
    if (user.enabled) {
      gpgId.write((user.key_id + "\n").toUtf8());
      secret_selected |= user.have_secret;
    }
  }
  gpgId.close();
  // Lock the file to owner-only access. The .gpg-id leaks which keys the
  // store is encrypted to; while the typical ~/.password-store is 0700,
  // users may relocate the store onto NFS/SMB/USB where the parent dir
  // perms are more lax. On platforms where setPermissions is a no-op
  // (Windows), this is silently best-effort.
  QFile::setPermissions(gpgIdFile, QFile::ReadOwner | QFile::WriteOwner);
  if (!secret_selected) {
    emit critical(
        tr("Check selected users!"),
        tr("None of the selected keys have a secret key available.\n"
           "You will not be able to decrypt any newly added passwords!"));
  }
}

/**
 * @brief Signs a GPG ID file and verifies its signature.
 * @example
 * bool result = ImitatePass::signGpgIdFile(gpgIdFile, signingKeys);
 * std::cout << result << std::endl; // Expected output: true if signing and
 * verification succeed
 *
 * @param QString &gpgIdFile - Path to the .gpg-id file to be signed.
 * @param QStringList &signingKeys - List of signing keys; only the first key is
 * used.
 * @return bool - True if the file was signed and its signature verified
 * successfully; otherwise false.
 */
auto ImitatePass::signGpgIdFile(const QString &gpgIdFile,
                                const QStringList &signingKeys) -> bool {
  QStringList args;
  // Use only the first signing key; multiple --default-key options would
  // override each other and only the last one would take effect.
  if (!signingKeys.isEmpty()) {
#ifdef QT_DEBUG
    if (signingKeys.size() > 1) {
      dbg() << "Multiple signing keys configured; using only the first key:"
            << signingKeys.first();
    }
#endif
    args.append(QStringList{"--default-key", signingKeys.first()});
  }
  args.append(QStringList{"--yes", "--detach-sign", gpgIdFile});
  int result = Executor::executeBlocking(m_settings.gpgExecutable, args);
  if (result != 0) {
#ifdef QT_DEBUG
    dbg() << "GPG signing failed with code:" << result;
#endif
    emit critical(tr("GPG signing failed!"),
                  tr("Failed to sign %1.").arg(gpgIdFile));
    return false;
  }
  if (!verifyGpgIdFile(gpgIdFile)) {
    emit critical(tr("Check .gpg-id file signature!"), refusalFor(gpgIdFile));
    return false;
  }
  return true;
}

/**
 * @brief Adds a GPG ID file and optionally its signature file to git, then
 * creates corresponding commit(s).
 *
 * Git runs synchronously here on purpose: Init follows up with reencryptPath,
 * whose backup and re-encryption commits are blocking as well. Queuing the
 * add/commit on the asynchronous executor instead let the two race for the
 * index lock, so either the queued `git add` died on `index.lock` (and the
 * cancelled commit left the .gpg-id untracked) or the backup commit absorbed
 * the file first and `git commit -- .gpg-id` failed with nothing to commit.
 *
 * @example
 * int rc = ImitatePass::gitAddGpgId(gpgIdFile, gpgIdSigFile, true, true,
 *                                   &out, &err);
 *
 * @param const QString &gpgIdFile - Path to the GPG ID file to add and commit.
 * @param const QString &gpgIdSigFile - Path to the signature file associated
 * with the GPG ID file.
 * @param bool addFile - Whether to stage the GPG ID file before committing.
 * @param bool addSigFile - Whether to stage and commit the signature file.
 * @param QString *out - Receives the concatenated stdout of the git commands.
 * @param QString *err - Receives the concatenated stderr of the git commands.
 * @return int - Exit code of the first failing git command, 0 on success.
 */
auto ImitatePass::gitAddGpgId(const QString &gpgIdFile,
                              const QString &gpgIdSigFile, bool addFile,
                              bool addSigFile, QString *out, QString *err)
    -> int {
  const QString git = m_settings.gitExecutable;
  const QString store = pgit(m_settings.passStore);
  auto run = [&](const QStringList &args) -> int {
    QString runOut;
    QString runErr;
    const int rc = Executor::executeBlocking(exec.environment(), git,
                                             QStringList{"-C", store} + args,
                                             &runOut, &runErr);
    if (out != nullptr) {
      out->append(runOut);
    }
    if (err != nullptr) {
      err->append(runErr);
    }
    return rc;
  };
  int rc = 0;
  if (addFile) {
    rc = run({"add", "-f", pgit(gpgIdFile)});
    if (rc != 0) {
      return rc;
    }
  }
  rc = run({"commit", "-m", "Added " + commitName(gpgIdFile) + " using QtPass.",
            "--", pgit(gpgIdFile)});
  if (rc != 0 || !addSigFile) {
    return rc;
  }
  rc = run({"add", "-f", pgit(gpgIdSigFile)});
  if (rc != 0) {
    return rc;
  }
  return run({"commit", "-m",
              "Added " + commitName(gpgIdSigFile) + " using QtPass.", "--",
              pgit(gpgIdSigFile)});
}

/**
 * @brief Checks whether git already tracks a file in the password store.
 *
 * @param const QString &file - Absolute path of the file inside the store.
 * @return bool - true when the file is in the index, false when it is
 * untracked or the lookup failed.
 */
auto ImitatePass::gitTracks(const QString &file) -> bool {
  return Executor::executeBlocking(exec.environment(), m_settings.gitExecutable,
                                   {"-C", pgit(m_settings.passStore),
                                    "ls-files", "--error-unmatch", "--",
                                    pgit(file)}) == 0;
}

/**
 * @brief ImitatePass::gitTracksNothingAt whether git answered that it
 *        tracks nothing at or under a path.
 */
auto ImitatePass::gitTracksNothingAt(const QString &file) -> bool {
  // Exit 1 is git's "no such tracked path"; 128 and the rest are failures.
  return Executor::executeBlocking(exec.environment(), m_settings.gitExecutable,
                                   {"-C", pgit(m_settings.passStore),
                                    "ls-files", "--error-unmatch", "--",
                                    pgit(file)}) == 1;
}

/**
 * @brief Initializes the pass entry by writing and optionally signing the GPG
 * ID files.
 *
 * @example
 * void result = ImitatePass::Init(path, users);
 *
 * @param QString path - Base path for the pass entry where ".gpg-id" and
 * optional signature files are created.
 * @param const QList<UserInfo> &users - List of users whose keys are written
 * into the GPG ID file.
 * @return void - No return value.
 */
void ImitatePass::Init(QString path, const QList<UserInfo> &users) {
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
  QStringList signingKeys =
      m_settings.passSigningKey.split(" ", Qt::SkipEmptyParts);
#else
  QStringList signingKeys =
      m_settings.passSigningKey.split(" ", QString::SkipEmptyParts);
#endif
  QString gpgIdSigFile = path + ".gpg-id.sig";
  bool addSigFile = false;
  if (!signingKeys.isEmpty()) {
    if (!checkSigningKeys(signingKeys)) {
      emit critical(tr("No signing key!"),
                    tr("None of the secret signing keys is available.\n"
                       "You will not be able to change the user list!"));
      return;
    }
    QFileInfo checkFile(gpgIdSigFile);
    if (!checkFile.exists() || !checkFile.isFile()) {
      addSigFile = true;
    }
  }

  const bool useGit = !m_settings.useWebDav && gitReady();
  QString gpgIdFile = path + ".gpg-id";
  bool addFile = false;
  if (m_settings.addGPGId && useGit) {
    // Stage the .gpg-id unless git already tracks it. Checking the working
    // tree instead is not enough: MainWindow::addFolder writes a folder's
    // .gpg-id without staging it, and since the backup commit before
    // re-encryption only picks up tracked files (#1685) nothing else ever
    // would. Without the add, `git commit -- <file>` below fails for the
    // untracked pathspec and the re-encrypted entries get pushed without
    // the recipients file they were encrypted to (#1682).
    addFile = !gitTracks(gpgIdFile);
  }
  // A line two key blocks hold may encrypt to either: refused before the
  // list is written and re-encrypted to.
  if (refuseKeyLinesHeldTwice(enabledKeyLines(users))) {
    return;
  }
  // What the folder's entries were encrypted to until now: whom this change
  // adds gains every entry, as adding someone means; anyone else gaining
  // one is asked about (reencryptPath()).
  const QStringList previous = Pass::getRecipientList(
      QDir(path).filePath(QStringLiteral("x.gpg")), m_settings.passStore);
  // Before the run pulls: what a pull brings in is not what they are given.
  const QHash<QString, QByteArray> entries =
      entryHashesUnder(path, m_settings.passStore);
  writeGpgIdFile(gpgIdFile, users);
  const QByteArray written = gpgIdBytes(gpgIdFile);

  if (!signingKeys.isEmpty()) {
    if (!signGpgIdFile(gpgIdFile, signingKeys)) {
      return;
    }
  }

  int gitExit = 0;
  QString gitOut;
  QString gitErr;
  if (useGit) {
    gitExit = gitAddGpgId(gpgIdFile, gpgIdSigFile, addFile, addSigFile, &gitOut,
                          &gitErr);
  }
  m_previousRecipients = previous;
  m_previousGpgIdFile = QDir::cleanPath(gpgIdFile);
  m_previousEntries = entries;
  m_writtenGpgId = written;
  reencryptPath(path);
  if (useGit) {
    // Same contract the asynchronous add/commit transaction used to provide:
    // finishedInit when the .gpg-id landed in git, processErrorExit otherwise.
    Pass::finished(PASS_INIT, gitExit, gitOut, gitErr);
  }
}

/**
 * @brief ImitatePass::verifyGpgIdFile verify detached gpgid file signature.
 * @param file which gpgid file.
 * @return was verification successful?
 */
auto ImitatePass::verifyGpgIdFile(const QString &file) -> bool {
  m_verifyRefusal.clear();
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
  QStringList signingKeys =
      m_settings.passSigningKey.split(" ", Qt::SkipEmptyParts);
#else
  QStringList signingKeys =
      m_settings.passSigningKey.split(" ", QString::SkipEmptyParts);
#endif
  if (signingKeys.isEmpty()) {
    return true;
  }
  // Both files read here, bounded and only as the regular files they are,
  // and gpg checks copies of those bytes: given the names it would block
  // on a FIFO planted there, and a co-writer could fill a 64 KiB .sig with
  // signatures by a key built to be slow, each checked in turn. --batch
  // stops at the first bad one; 4 KiB holds two slow ones at most
  // (scan ANT-2026-XQUAU1HG).
  QByteArray list;
  QByteArray signature;
  if (!readBoundedRegularFile(file, kMaxGpgIdBytes, &list) ||
      !readBoundedRegularFile(file + ".sig", kMaxSignatureBytes, &signature)) {
    return false;
  }
  // git signs a commit or tag the same way a .gpg-id is signed: a detached
  // signature over the object without its own signature header. With
  // pass.signcommits (or commit.gpgsign) the signing key signs the store's
  // commits, so such a commit and its signature could be pushed as .gpg-id
  // and .gpg-id.sig and would verify here as a signed recipient list, whose
  // lines (the commit's headers and message) then become recipients. A
  // commit begins "tree <hash>" and a tag "object <hash>", SHA-1 or SHA-256;
  // refuse either before gpg is asked.
  static const QRegularExpression commitOrTag(
      QStringLiteral(R"(\A(?:tree|object) [0-9a-f]{40}(?:[0-9a-f]{24})?\n)"));
  if (commitOrTag.match(QString::fromLatin1(list.left(128))).hasMatch()) {
    return false;
  }
  QTemporaryDir scratch;
  if (!scratch.isValid()) {
    return false;
  }
  const QString listCopy = scratch.filePath(QStringLiteral("gpg-id"));
  const QString sigCopy = scratch.filePath(QStringLiteral("gpg-id.sig"));
  for (const auto &copy :
       {std::make_pair(listCopy, &list), std::make_pair(sigCopy, &signature)}) {
    QFile out(copy.first);
    if (!out.open(QIODevice::WriteOnly) ||
        out.write(*copy.second) != copy.second->size()) {
      return false;
    }
  }
  QString out;
  // --trust-model pgp, whatever gpg.conf says: under `trust-model always`
  // gpg skips the trust check that reports KEYREVOKED, so a revoked key that
  // has also expired came back as merely expired. --no-auto-check-trustdb:
  // the revoked flag comes from the key block, not from a rebuilt trustdb.
  QStringList args =
      QStringList{"--batch",     "--trust-model=pgp", "--no-auto-check-trustdb",
                  "--verify",    "--status-fd=1",     "--",
                  pgpg(sigCopy), pgpg(listCopy)};
  int result = Executor::executeBlocking(m_settings.gpgExecutable, args, &out);
  if (result != 0) {
#ifdef QT_DEBUG
    dbg() << "GPG verify failed with code:" << result;
#endif
    return false;
  }
  QRegularExpression re(
      R"(^\[GNUPG:\] VALIDSIG ([A-F0-9]{40}) .* ([A-F0-9]{40})\r?$)",
      QRegularExpression::MultilineOption);
  QRegularExpressionMatch m = re.match(out);
  if (!m.hasMatch()) {
    return false;
  }
  // gpg reports a signature by a revoked key as REVKEYSIG plus KEYREVOKED,
  // and still prints VALIDSIG and exits 0. A signing key revoked because it
  // was compromised must not vouch for a recipient list.
  static const QRegularExpression revoked(
      QStringLiteral(R"(^\[GNUPG:\] (?:REVKEYSIG|KEYREVOKED)\b)"),
      QRegularExpression::MultilineOption);
  if (revoked.match(out).hasMatch()) {
    return false;
  }
  QStringList fingerprints = m.capturedTexts();
  fingerprints.removeFirst();
  for (auto &key : signingKeys) {
    if (fingerprints.contains(key)) {
      return signingKeyHeldOnce(fingerprints.value(0));
    }
  }
  return false;
}

auto ImitatePass::signingKeyHeldOnce(const QString &fingerprint) -> bool {
  // A list-filter in gpg.conf hides key blocks from the listing, also with
  // --with-colons, and could hide the second one: one given here replaces
  // it and selects every key. The rest of gpg.conf stays, so the keyrings
  // listed are those the verification read. A gpg older than 2.4 knows no
  // --list-filter, and so none in gpg.conf either: listed without it.
  const QStringList listArgs{
      QStringLiteral("--batch"), QStringLiteral("--with-colons"),
      QStringLiteral("--list-keys"), QStringLiteral("--"), fingerprint};
  QString listing;
  QString listErr;
  int rc = Executor::executeBlocking(
      m_settings.gpgExecutable,
      QStringList{QStringLiteral("--list-filter"),
                  QStringLiteral("select=key_size>0")} +
          listArgs,
      &listing, &listErr);
  if (rc != 0 && listErr.contains(QLatin1String("list-filter"))) {
    listing.clear();
    rc =
        Executor::executeBlocking(m_settings.gpgExecutable, listArgs, &listing);
  }
  if (rc != 0) {
    return false;
  }
  // Each block by its first user ID, or its key ID when it has none.
  QStringList holders;
  bool named = true;
  for (const QString &line : listing.split(QLatin1Char('\n'))) {
    const QStringList field = line.split(QLatin1Char(':'));
    if (field.value(0) == QLatin1String("pub")) {
      holders << field.value(4);
      named = false;
    } else if (field.value(0) == QLatin1String("uid") && !named &&
               !holders.isEmpty()) {
      holders.last() = QStringLiteral("%1 (%2)").arg(
          Pass::plainUserId(field.value(9)), holders.last());
      named = true;
    }
  }
  if (holders.size() > 1) {
    m_verifyRefusal =
        tr("The signing key %1 is held by more than one key: %2. gpg may "
           "judge a signature by any of them, so no signed recipient list is "
           "accepted. A key that holds someone else's signing key as a "
           "subkey was made to do so: look at it, and delete it if you did "
           "not expect it.")
            .arg(fingerprint, holders.join(QStringLiteral(", ")));
  }
  return holders.size() == 1;
}

auto ImitatePass::refusalFor(const QString &gpgIdFile) const -> QString {
  return m_verifyRefusal.isEmpty()
             ? tr("Signature for %1 is invalid.").arg(gpgIdFile)
             : m_verifyRefusal;
}

/**
 * @brief ImitatePass::reencryptPath reencrypt all files under the chosen
 * directory
 *
 * This is still quite experimental..
 * @param dir
 */
auto ImitatePass::verifyGpgIdForDir(const QString &file,
                                    QStringList &gpgIdFilesVerified,
                                    QStringList &gpgId) -> bool {
  QString gpgIdPath = Pass::getGpgIdPath(file, m_settings.passStore);
  // Verify each .gpg-id signature only once, but always refresh the recipient
  // list for the current file: a cache hit means the signature was already
  // checked, not that gpgId still holds this directory's recipients — it may
  // carry a different directory's list, which would re-encrypt to wrong keys.
  if (!gpgIdFilesVerified.contains(gpgIdPath)) {
    if (!verifyGpgIdFile(gpgIdPath)) {
      emit critical(tr("Check .gpg-id file signature!"), refusalFor(gpgIdPath));
      return false;
    }
    // Once per list: a line two key blocks hold may encrypt to either. In
    // the inherited environment, as reencryptSingleFile() runs gpg.
    if (refuseKeyLinesHeldTwice(getRecipientList(file, m_settings.passStore),
                                false)) {
      return false;
    }
    gpgIdFilesVerified.append(gpgIdPath);
  }
  gpgId = getRecipientList(file, m_settings.passStore);
  gpgId.sort();
  return true;
}

/**
 * @brief Extracts and returns a sorted list of valid key IDs from a GPG key
 * listing file.
 * @example
 * QStringList result = ImitatePass::getKeysFromFile(fileName);
 * std::cout << result.join(", ").toStdString() << std::endl;
 *
 * @param fileName - Path to the file used to query and parse GPG key
 * information.
 * @return QStringList - A sorted list of 16-character key IDs found in the
 * file.
 */
auto ImitatePass::getKeysFromFile(const QString &fileName) -> QStringList {
  // --decrypt, as pass has it: --list-only is an option, not a command, and
  // without a command gpg guesses one. A file that is OpenPGP data but not
  // encrypted it then saves under the entry's name without ".gpg": in the
  // store, and through a link under that name. With --decrypt such data goes
  // to standard output, which is capped and not read: gpg names the keys on
  // standard error, and text from the file is not a key list. "--" keeps a
  // file name that starts with a dash from being read as an option.
  QStringList args = {"-v",
                      "--no-secmem-warning",
                      "--no-permission-warning",
                      "--batch",
                      "--decrypt",
                      "--list-only",
                      "--max-output",
                      "1",
                      "--keyid-format=long",
                      "--",
                      pgpg(fileName)};
  QString keys;
  const int result =
      Executor::executeBlocking(m_settings.gpgExecutable, args, nullptr, &keys);
  if (result != 0) {
    return {};
  }
  QStringList actualKeys;
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
  QStringList key = keys.split(Util::newLinesRegex(), Qt::SkipEmptyParts);
#else
  QStringList key = keys.split(Util::newLinesRegex(), QString::SkipEmptyParts);
#endif
  QListIterator<QString> itr(key);
  while (itr.hasNext()) {
    QString current = itr.next();
    QStringList cur = current.split(" ");
    if (cur.length() > 4) {
      QString actualKey = cur.takeAt(4);
      if (actualKey.length() == 16) {
        actualKeys << actualKey;
      }
    }
  }
  actualKeys.sort();
  return actualKeys;
}

/**
 * @brief Re-encrypts a single encrypted file for a new set of recipients.
 * @example
 * bool result = ImitatePass::reencryptSingleFile(fileName, recipients);
 * std::cout << result << std::endl; // Expected output: true on success, false
 * on failure
 *
 * @param const QString &fileName - Path to the encrypted file to re-encrypt.
 * @param const QStringList &recipients - List of recipient keys to encrypt the
 * file to.
 * @return bool - True if the file was successfully decrypted, re-encrypted,
 * verified, and replaced; otherwise false.
 */
auto ImitatePass::reencryptSingleFile(const QString &fileName,
                                      const QStringList &recipients) -> bool {
#ifdef QT_DEBUG
  dbg() << "reencrypt " << fileName << " for " << recipients;
#endif
  QString local_lastDecrypt;
  QStringList args =
      QStringList{"-d",      "--quiet",    "--yes", "--no-encrypt-to",
                  "--batch", "--use-agent"} +
      Pass::maxOutputArgs() + QStringList{pgpg(fileName)};
  int result = Executor::executeBlocking(m_settings.gpgExecutable, args,
                                         &local_lastDecrypt);

  if (result != 0 || local_lastDecrypt.isEmpty()) {
#ifdef QT_DEBUG
    dbg() << "Decrypt error on re-encrypt for:" << fileName;
#endif
    return false;
  }

  if (local_lastDecrypt.right(1) != "\n") {
    local_lastDecrypt += "\n";
  }

  // Use passed recipients instead of re-reading from file
  if (recipients.isEmpty()) {
    emit critical(tr("Can not edit"),
                  tr("Could not read encryption key to use, .gpg-id "
                     "file missing or invalid."));
    return false;
  }

  // Encrypt to temporary file for atomic replacement
  QString tempPath = fileName + ".reencrypt.tmp";
  // Same encrypt-only flags as Insert(): gpg.conf must not add recipients.
  args = QStringList{
      "--yes",           "--batch",  "-eq",         "--compress-algo=none",
      "--no-encrypt-to", "--output", pgpg(tempPath)};
  for (const auto &i : recipients) {
    args.append("-r");
    args.append(exactRecipientArg(i));
  }
  args.append("-");
  result = Executor::executeBlocking(m_settings.gpgExecutable, args,
                                     local_lastDecrypt);

  if (result != 0) {
#ifdef QT_DEBUG
    dbg() << "Encrypt error on re-encrypt for:" << fileName;
#endif
    QFile::remove(tempPath);
    return false;
  }

  // Verify encryption worked by attempting to decrypt the temp file
  QString verifyOutput;
  args = QStringList{"-d", "--quiet", "--batch", "--use-agent"} +
         Pass::maxOutputArgs() + QStringList{pgpg(tempPath)};
  result =
      Executor::executeBlocking(m_settings.gpgExecutable, args, &verifyOutput);
  if (result != 0 || verifyOutput.isEmpty()) {
#ifdef QT_DEBUG
    dbg() << "Verification failed for:" << tempPath;
#endif
    QFile::remove(tempPath);
    return false;
  }
  // Verify content matches original decrypted content (defense in depth)
  if (verifyOutput.trimmed() != local_lastDecrypt.trimmed()) {
#ifdef QT_DEBUG
    dbg() << "Verification content mismatch for:" << tempPath;
#endif
    QFile::remove(tempPath);
    return false;
  }

  // Atomic replace with backup: rename original to .bak, rename temp to
  // original, then remove backup
  QString backupPath = fileName + ".reencrypt.bak";
  if (!QFile::rename(fileName, backupPath)) {
#ifdef QT_DEBUG
    dbg() << "Failed to backup original file:" << fileName;
#endif
    QFile::remove(tempPath);
    return false;
  }
  if (!QFile::rename(tempPath, fileName)) {
#ifdef QT_DEBUG
    dbg() << "Failed to rename temp file to:" << fileName;
#endif
    // Restore backup and clean up temp file
    QFile::rename(backupPath, fileName);
    QFile::remove(tempPath);
    emit critical(
        tr("Re-encryption failed"),
        tr("Failed to replace %1. Original has been restored.").arg(fileName));
    return false;
  }
  // Success - remove backup
  QFile::remove(backupPath);

  if (!m_settings.useWebDav && gitConfigured()) {
    // -C the store so git runs there rather than in QtPass's launch directory
    // (executeBlocking sets no working directory).
    const QString store = pgit(m_settings.passStore);
    Executor::executeBlocking(exec.environment(), m_settings.gitExecutable,
                              {"-C", store, "add", pgit(fileName)});
    QString path = QDir(m_settings.passStore).relativeFilePath(fileName);
    path.replace(Util::endsWithGpg(), "");
    Executor::executeBlocking(exec.environment(), m_settings.gitExecutable,
                              {"-C", store, "commit", pgit(fileName), "-m",
                               "Re-encrypt for " + path + " using QtPass."});
  }

  return true;
}

/**
 * @brief Create git backup commit before re-encryption.
 * @return true if backup created or not needed, false if backup failed.
 */
auto ImitatePass::createBackupCommit() -> bool {
  if (!gitConfigured()) {
    return true;
  }
  emit statusMsg(tr("Creating backup commit"), 2000);
  const QString git = m_settings.gitExecutable;
  // Run git in the password store: executeBlocking does not set a working
  // directory, so without -C these commands would run in QtPass's launch
  // directory and either fail or operate on an unrelated repository.
  const QString store = pgit(m_settings.passStore);
  // Only tracked files belong in the backup. Untracked files in the store (a
  // plaintext export, an editor swap file, ...) must not be swept into a
  // commit that autoPush then sends to the shared remote, so both the status
  // check and the add are restricted to what git already knows about.
  QString statusOut;
  if (Executor::executeBlocking(
          exec.environment(), git,
          {"-C", store, "status", "--porcelain", "--untracked-files=no"},
          &statusOut) != 0) {
    emit critical(
        tr("Backup commit failed"),
        tr("Could not inspect git status. Re-encryption was aborted."));
    return false;
  }
  if (!statusOut.trimmed().isEmpty()) {
    if (Executor::executeBlocking(exec.environment(), git,
                                  {"-C", store, "add", "-u"}) != 0 ||
        Executor::executeBlocking(exec.environment(), git,
                                  {"-C", store, "commit", "-m",
                                   "Backup before re-encryption"}) != 0) {
      emit critical(tr("Backup commit failed"),
                    tr("Re-encryption was aborted because a git backup could "
                       "not be created."));
      return false;
    }
  }
  return true;
}

/**
 * @brief Re-encrypts all `.gpg` files under the given directory using the
 *        verified GPG key configuration for each folder.
 *
 * This method optionally pulls the latest changes before starting, creates a
 * backup commit, verifies `.gpg-id` files per directory, and re-encrypts files
 * whose current recipients do not match the expected keys. It emits progress,
 * status, and error signals throughout the process, and optionally pushes the
 * updated password-store when finished.
 *
 * @param dir - Root directory to scan recursively for `.gpg` files.
 * @return void
 */
auto ImitatePass::readersAnEditWouldAdd(const QString &file) -> QStringList {
  // The path Insert() writes; anything that cannot be told is left to
  // Insert() to refuse or carry out.
  // Joined as Insert() joins it: Qt takes a name that starts with ':' for a
  // resource path and QDir::filePath() then leaves the store folder off.
  const QString path = QDir::cleanPath(
      Util::joinPath(m_settings.passStore, file + QStringLiteral(".gpg")));
  const QFileInfo entry(path);
  if (!entry.isFile() || entry.isSymLink()) {
    return {};
  }
  if (!verifyGpgIdFile(Pass::getGpgIdPath(path, m_settings.passStore))) {
    return {};
  }
  const QStringList recipients =
      Pass::getRecipientList(path, m_settings.passStore);
  if (recipients.isEmpty()) {
    return {};
  }
  // In the store's environment: the save runs gpg through the executor,
  // which carries a configured GnuPG home.
  const QSet<QString> now = probeKeys(recipients, true);
  const QStringList ids = recipientIdsOf(path, true);
  // A list the probe cannot read, an entry whose recipients gpg cannot list
  // (no IDs) and one encrypted with hidden recipients (only zero IDs) give
  // no answer: asked about, as the re-encryption does.
  const bool hidden =
      std::all_of(ids.cbegin(), ids.cend(), [](const QString &id) {
        return id == QLatin1String("0000000000000000");
      });
  if (now.isEmpty() || hidden) {
    return {tr("anyone on the list: who may read this entry cannot be told")};
  }
  QHash<QString, QString> primaries;
  QHash<QString, QString> names;
  QSet<QString> gaining = primaryKeysOf(now, primaries, true, &names);
  gaining.subtract(primaryKeysOf(QSet<QString>(ids.cbegin(), ids.cend()),
                                 primaries, true, &names));
  // With each key's ID: two keys can carry the same name, and a list that
  // swapped one for the other while the question was open must not read as
  // unchanged.
  QStringList who;
  for (const QString &fpr : std::as_const(gaining)) {
    who << (names.contains(fpr)
                ? QStringLiteral("%1 (%2)").arg(names.value(fpr), fpr.right(16))
                : fpr.right(16));
  }
  who.sort();
  return who;
}

void ImitatePass::reencryptAlso(const QString &dir, const QStringList &files) {
  // Each as the user was shown it: one changed since (the run pulls first)
  // is named again rather than taken.
  m_reencryptTrusted.clear();
  for (const QString &file : files) {
    const auto shown = m_lastUnexpected.constFind(QDir::cleanPath(file));
    if (shown != m_lastUnexpected.constEnd()) {
      m_reencryptTrusted.insert(shown.key(), shown.value());
    }
  }
  reencryptPath(dir);
}

void ImitatePass::reencryptPath(const QString &dir) {
  // For this run only, whatever way it ends.
  const auto forget = qScopeGuard([this] {
    m_previousRecipients.clear();
    m_previousGpgIdFile.clear();
    m_previousEntries.clear();
    m_writtenGpgId.clear();
    m_reencryptTrusted.clear();
  });
  m_lastUnexpected.clear();
  emit statusMsg(tr("Re-encrypting from folder %1").arg(dir), 3000);
  emit startReencryptPath();
  if (!pullBeforeReencrypt()) {
    emit endReencryptPath();
    return;
  }

  // A list the pull changed holds keys the user did not add here. One that
  // could not be read when it was saved (a link) cannot be compared.
  if (!m_previousGpgIdFile.isEmpty() &&
      (m_writtenGpgId.isEmpty() ||
       gpgIdBytes(m_previousGpgIdFile) != m_writtenGpgId)) {
    m_previousRecipients.clear();
  }

  // Create backup before re-encryption - abort if it fails
  if (!createBackupCommit()) {
    emit endReencryptPath();
    return;
  }

  // A folder the walk cannot read looks empty to QDirIterator: its entries
  // kept the old recipients, a key just removed among them, while the run
  // reported success and pushed. Each is a failure, named, and nothing is
  // pushed.
  QStringList unreadable;
  const auto checkReadable = [&unreadable](const QString &folder) {
    const QFileInfo info(folder);
#ifdef Q_OS_WIN
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
    // Qt answers from the attributes alone unless told to read the ACL.
    QNtfsPermissionCheckGuard aclCheck;
#endif
    const bool listable = info.isReadable();
#else
    // Read to list it, search to see what it holds.
    const bool listable = info.isReadable() && info.isExecutable();
#endif
    if (!listable) {
      unreadable << folder;
    }
  };
  // Dot-named entries (.env.gpg) and entries in hidden folders
  // (.aws/credentials.gpg) too, as `pass init` walks them: left out, they
  // stayed encrypted to a recipient just removed while the run reported
  // success (scan ANT-2026-4DLI3Z4U). Only .git and .extensions stay closed,
  // as pass prunes them; QDirIterator still lists what is below them, so
  // each path is checked.
  const QDir walkRoot(dir);
  const auto pruned = [&walkRoot](const QString &path) {
    const QStringList parts = walkRoot.relativeFilePath(path).split(
        QLatin1Char('/'), Qt::SkipEmptyParts);
    return std::any_of(parts.cbegin(), parts.cend(), [](const QString &part) {
      return part == QLatin1String(".git") ||
             part == QLatin1String(".extensions");
    });
  };
  checkReadable(dir);
  QDirIterator folders(
      dir, QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks | QDir::Hidden,
      QDirIterator::Subdirectories);
  while (folders.hasNext()) {
    const QString folder = folders.next();
    if (!pruned(folder)) {
      checkReadable(folder);
    }
  }

  QDir currentDir;
  QDirIterator gpgFiles(dir, QStringList() << "*.gpg",
                        QDir::Files | QDir::Hidden,
                        QDirIterator::Subdirectories);
  QStringList gpgIdFilesVerified;
  QStringList gpgId;
  int successCount = 0;
  int failCount = 0;
  // Per list: the keys gpg encrypts to now, and those it did before Init()
  // replaced it (the same when it did not, or the old one does not probe).
  QHash<QString, QPair<QSet<QString>, QSet<QString>>> probed;
  QSet<QString> now;
  QSet<QString> before;
  QStringList unexpected;
  QHash<QString, QString> primaries;
  for (const QString &folder : std::as_const(unreadable)) {
    failCount++;
    emit critical(tr("Re-encryption failed"),
                  tr("Failed to re-encrypt %1").arg(folder));
  }
  // An entry left for the user. Without a hash (too large, or unreadable) a
  // yes cannot be held to it, and the question would come back every time:
  // that one is a failure.
  const auto leave = [&](const QString &file, const Trusted &shown) {
    if (shown.hash.isEmpty()) {
      failCount++;
      emit critical(tr("Re-encryption failed"),
                    tr("Failed to re-encrypt %1").arg(file));
      return;
    }
    unexpected << file;
    m_lastUnexpected.insert(QDir::cleanPath(file), shown);
  };
  while (gpgFiles.hasNext()) {
    QString fileName = gpgFiles.next();
    // Nor a link to a device, which is no entry: gpg may read it for ever.
    if (pruned(gpgFiles.fileInfo().path()) || !gpgFiles.fileInfo().isFile()) {
      continue;
    }
    if (gpgFiles.fileInfo().path() != currentDir.path()) {
      if (!verifyGpgIdForDir(fileName, gpgIdFilesVerified, gpgId)) {
        emit endReencryptPath();
        return;
      }
      if (gpgId.isEmpty() && !gpgIdFilesVerified.isEmpty()) {
        emit critical(tr("GPG ID verification failed"),
                      tr("Could not verify .gpg-id for directory."));
        emit endReencryptPath();
        return;
      }
      currentDir = QDir(gpgFiles.fileInfo().path());
      const QString list =
          QDir::cleanPath(Pass::getGpgIdPath(fileName, m_settings.passStore));
      if (!probed.contains(list)) {
        // In the inherited environment, as reencryptSingleFile() runs gpg.
        const QSet<QString> current = probeKeys(gpgId, false);
        QSet<QString> old = current;
        if (list == m_previousGpgIdFile && !m_previousRecipients.isEmpty()) {
          old = probeKeys(m_previousRecipients, false);
          if (old.isEmpty()) {
            old = current;
          }
        }
        probed.insert(list, qMakePair(current, old));
      }
      now = probed.value(list).first;
      before = probed.value(list).second;
    }
    QStringList actualKeys = getKeysFromFile(fileName);
    // An entry that would become readable by someone on the list who cannot
    // read it now, and whom this change did not add, is left as it is and
    // asked about: a copy planted from a folder they are not on would
    // otherwise be handed to them. Taking readers away, and what the user
    // agreed to, go on as before.
    const QString cleaned = QDir::cleanPath(fileName);
    const QByteArray hash = entryHash(fileName);
    const QSet<QString> nowKeys = primaryKeysOf(now, primaries, false);
    const auto chosen = m_reencryptTrusted.constFind(cleaned);
    const bool trusted = chosen != m_reencryptTrusted.constEnd() &&
                         !hash.isEmpty() && chosen->hash == hash &&
                         chosen->list == gpgId &&
                         (chosen->copied || chosen->readers == nowKeys);
    // The entry's recipients from gpg's status lines, not its translated
    // messages, and every key by its primary, so a rotated subkey is the
    // same reader.
    const QStringList readerIds =
        trusted ? QStringList() : recipientIdsOf(fileName, false);
    // Recipients gpg could not list give no answer either: left for the
    // user, as a list the probe cannot read is.
    if (!trusted && readerIds.isEmpty()) {
      leave(fileName, {hash, gpgId, nowKeys});
      continue;
    }
    if (!readerIds.isEmpty()) {
      const QSet<QString> readers =
          primaryKeysOf(QSet<QString>(readerIds.cbegin(), readerIds.cend()),
                        primaries, false);
      QSet<QString> gaining = nowKeys;
      gaining.subtract(readers);
      // Whom Init() added gains the entries the folder had then, not one the
      // pull brought in or changed.
      if (!hash.isEmpty() && m_previousEntries.value(cleaned) == hash) {
        QSet<QString> added = nowKeys;
        added.subtract(primaryKeysOf(before, primaries, false));
        gaining.subtract(added);
      }
      // A list the probe cannot read gives no answer: left for the user.
      if (now.isEmpty() || !gaining.isEmpty()) {
        leave(fileName, {hash, gpgId, nowKeys});
        continue;
      }
    }
    if (actualKeys != gpgId) {
      if (reencryptSingleFile(fileName, gpgId)) {
        successCount++;
      } else {
        failCount++;
        emit critical(tr("Re-encryption failed"),
                      tr("Failed to re-encrypt %1").arg(fileName));
      }
    }
  }

  if (!unexpected.isEmpty()) {
    emit statusMsg(tr("Re-encryption left %n entry(s) as they were: they "
                      "would gain readers. Not pushing.",
                      nullptr, static_cast<int>(unexpected.size())),
                   5000);
  } else if (failCount > 0) {
    emit statusMsg(tr("Re-encryption completed: %1 succeeded, %2 failed")
                       .arg(successCount)
                       .arg(failCount),
                   5000);
  } else {
    emit statusMsg(
        tr("Re-encryption completed: %1 files re-encrypted").arg(successCount),
        3000);
  }

  // Not after a failure: the remote would get a store whose entries are
  // still readable by a recipient just removed.
  // Nor with entries left: someone taken off the list may still read them.
  if (m_settings.autoPush && gitConfigured() && failCount == 0 &&
      unexpected.isEmpty()) {
    emit statusMsg(tr("Updating password-store"), 2000);
    GitPush();
  }
  emit endReencryptPath();
  if (!unexpected.isEmpty()) {
    emit unexpectedRecipients(dir, unexpected);
  }
}

/**
 * @brief Resolves the final destination path for moving a file or directory,
 * applying .gpg handling for files.
 * @example
 * QString result = ImitatePass::resolveMoveDestination("/tmp/source.txt",
 * "/backup", false); std::cout << result.toStdString() << std::endl; //
 * Expected output sample: "/backup/source.txt.gpg"
 *
 * @param src - Source path to the file or directory.
 * @param dest - Requested destination path, which may be a file or directory.
 * @param force - When true, allows overwriting an existing destination file.
 * @return QString - Resolved destination path, or an empty QString if the
 * source/destination is invalid or conflicts occur.
 */
auto ImitatePass::resolveMoveDestination(const QString &src,
                                         const QString &dest, bool force)
    -> QString {
  QFileInfo srcFileInfo(src);
  QFileInfo destFileInfo(dest);
  QString destFile;
  QString srcFileBaseName = srcFileInfo.fileName();

  if (srcFileInfo.isFile()) {
    if (destFileInfo.isFile()) {
      if (!force) {
#ifdef QT_DEBUG
        dbg() << "Destination file already exists";
#endif
        return {};
      }
      destFile = dest;
    } else if (destFileInfo.isDir()) {
      destFile = Util::joinPath(dest, srcFileBaseName);
    } else {
      destFile = dest;
    }

    if (destFile.endsWith(".gpg", Qt::CaseInsensitive)) {
      destFile.chop(4);
    }
    destFile.append(".gpg");
  } else if (srcFileInfo.isDir()) {
    if (destFileInfo.isDir()) {
      destFile = Util::joinPath(dest, srcFileBaseName);
    } else if (destFileInfo.isFile()) {
#ifdef QT_DEBUG
      dbg() << "Destination is a file";
#endif
      return {};
    } else {
      destFile = dest;
    }
  } else {
#ifdef QT_DEBUG
    dbg() << "Source file does not exist";
#endif
    return {};
  }
  return destFile;
}

/**
 * @brief Moves a password store item in the Git repository and commits the
 * change.
 * @example
 * void result = className.executeMoveGit(src, destFile, force);
 *
 * @param const QString &src - Source path of the item to move.
 * @param const QString &destFile - Destination path of the item after the move.
 * @param bool force - Whether to force the move using Git's -f option.
 * @return void - This method does not return a value.
 */
void ImitatePass::executeMoveGit(const QString &src, const QString &destFile,
                                 bool force) {
  QStringList args;
  args << "mv";
  if (force) {
    args << "-f";
  }
  args << pgit(src);
  args << pgit(destFile);
  executeGit(GIT_MOVE, args);

  gitCommit("", QString("Moved for %1 to %2 using QtPass.")
                    .arg(commitName(src), commitName(destFile)));
}

/**
 * @brief Gives src the name destFile on disk, as git mv does with Git on.
 *
 * A forced move of an entry replaces the entry at destFile, which is set
 * aside first and only removed once src has its name: removing it up front
 * lost it when the rename then failed, and lost the entry itself when it was
 * moved onto its own name. A folder is never replaced, forced or not.
 * @return true when src now has the name destFile; on failure nothing moved.
 */
static auto moveWithoutGit(const QString &src, const QString &destFile,
                           bool force) -> bool {
  QDir qDir;
  if (!force || !QFileInfo(src).isFile() || !QFileInfo::exists(destFile)) {
    return qDir.rename(src, destFile);
  }
  if (QFileInfo(src) == QFileInfo(destFile)) {
    return true; // moved onto its own name: nothing to do
  }
  const QString aside = destFile + ".move.bak";
  if (!qDir.rename(destFile, aside)) {
    return false;
  }
  if (!qDir.rename(src, destFile)) {
    qDir.rename(aside, destFile);
    return false;
  }
  QFile::remove(aside);
  return true;
}

/**
 * @brief Moves a password entry from the source path to the destination path.
 * @example
 * ImitatePass::Move(src, dest, true);
 *
 * @param const QString src - The source path or entry name to move.
 * @param const QString dest - The destination path or entry name.
 * @param const bool force - If true, overwrites an existing destination entry
 * when necessary.
 * @return void - This function does not return a value.
 */
void ImitatePass::Move(const QString src, const QString dest,
                       const bool force) {
  // Cleaned once, so the store check and the rename see one path: the check
  // removes ".." as text, while rename(2) follows a link first and applies
  // ".." after it, so "link/../x" was judged as <store>/x and landed beside
  // the link's target.
  const QString from = QDir::cleanPath(src);
  const QString to = QDir::cleanPath(dest);
  transactionHelper trans(this, PASS_MOVE);
  QString destFile = resolveMoveDestination(from, to, force);
  if (destFile.isEmpty()) {
    return;
  }

#ifdef QT_DEBUG
  dbg() << "Move Source: " << from;
  dbg() << "Move Destination: " << destFile;
#endif

  if (gitReady()) {
    executeMoveGit(from, destFile, force);
  } else if (!moveWithoutGit(from, destFile, force)) {
    // Without Git nothing else reports a failure: git mv would print its own.
    emit critical(tr("Move failed"),
                  tr("Could not move %1 to %2.").arg(from, destFile));
  }
}

/**
 * @brief Copies a regular file onto dst, replacing dst atomically.
 *
 * The bytes are written to a temporary sibling that QSaveFile renames over
 * dst only once all of them are in, so a failure part-way (disk full,
 * permissions, a vanished source) leaves an existing dst untouched instead of
 * removed first and never rewritten. The source's permissions are carried
 * over, as QFile::copy would.
 * @return true on success; on failure nothing at dst has changed.
 */
static auto copyFileReplacing(const QString &src, const QString &dst) -> bool {
  QFile in(src);
  if (!QFileInfo(in).isFile() || !in.open(QIODevice::ReadOnly))
    return false;
  QSaveFile out(dst);
  if (!out.open(QIODevice::WriteOnly))
    return false;
  out.setPermissions(in.permissions());
  char buf[64 * 1024];
  for (;;) {
    const qint64 n = in.read(buf, sizeof buf);
    if (n < 0) {
      out.cancelWriting();
      return false;
    }
    if (n == 0)
      break;
    if (out.write(buf, n) != n) {
      out.cancelWriting();
      return false;
    }
  }
  return out.commit();
}

/**
 * @brief Copies a file or directory from source to destination, optionally
 * forcing overwrite.
 * @example
 * void result = ImitatePass::Copy(src, dest, force);
 *
 * @param QString src - Source path to copy from.
 * @param QString dest - Destination path to copy to: a new file name, or an
 * existing folder to copy into (like `pass cp`).
 * @param bool force - If true, overwrites the destination when it already
 * exists.
 * @return void - This function does not return a value.
 */
void ImitatePass::Copy(const QString src, const QString dest,
                       const bool force) {
  // Cleaned once, as in Move().
  const QString from = QDir::cleanPath(src);
  const QString to = QDir::cleanPath(dest);
  transactionHelper trans(this, PASS_COPY);
  // Like `pass cp`, dest may be an existing folder (a drag-and-drop copy hands
  // over the folder, not the new file name). Resolve the real target the same
  // way Move does: into the folder, .gpg appended, no clobbering without force.
  QString destFile = resolveMoveDestination(from, to, force);
  if (destFile.isEmpty()) {
    emit critical(tr("Copy failed"),
                  tr("Could not copy %1 to %2.").arg(from, to));
    return;
  }
  QFileInfo destFileInfo(destFile);
  // A folder destination that is the source's own folder resolves to the
  // source itself; with force that would replace the only copy with itself.
  if (QFileInfo(from) == destFileInfo) {
    emit critical(tr("Copy failed"),
                  tr("Could not copy %1 to %2.").arg(from, destFile));
    return;
  }
  // resolveMoveDestination only sees a clash when dest names the file; for a
  // folder destination the resolved <folder>/<entry>.gpg may exist as well.
  if (!force && destFileInfo.exists()) {
    emit critical(tr("Copy failed"),
                  tr("Could not copy %1 to %2.").arg(from, destFile));
    return;
  }
  // git has no "cp" subcommand, so copy on the filesystem in both modes and,
  // when using git, stage the new path afterwards. The copy is synchronous and
  // replaces the destination atomically (see copyFileReplacing), so it exists
  // before the re-encryption below runs and an entry being overwritten with
  // force survives a copy that fails half-way.
  if (!copyFileReplacing(from, destFile)) {
    emit critical(tr("Copy failed"),
                  tr("Could not copy %1 to %2.").arg(from, destFile));
    return;
  }
  // QFileInfo caches; the comparison above may have looked at a path that did
  // not exist yet, so re-read it before deciding what to re-encrypt.
  destFileInfo.refresh();
  if (gitReady()) {
    executeGit(GIT_COPY, {"add", "-f", pgit(destFile)});
    gitCommit("", QString("Copied from %1 to %2 using QtPass.")
                      .arg(commitName(from), commitName(destFile)));
  }
  // reecrypt all files under the new folder. What the user copied is
  // re-encrypted whatever it was encrypted to, unless a pull changes it or
  // the list that applies to it.
  if (destFileInfo.isFile()) {
    const QString copied = destFileInfo.absoluteFilePath();
    // Only a regular file of a sane size: the run refuses any other, but it
    // comes after this.
    const QFileInfo listFile(getGpgIdPath(copied, m_settings.passStore));
    QStringList list;
    if (listFile.isFile() && listFile.size() <= kMaxGpgIdBytes) {
      list = getRecipientList(copied, m_settings.passStore);
      list.sort();
    }
    m_reencryptTrusted = {
        {QDir::cleanPath(copied), {entryHash(copied), list, {}, true}}};
  }
  if (destFileInfo.isDir()) {
    reencryptPath(destFileInfo.absoluteFilePath());
  } else if (destFileInfo.isFile()) {
    reencryptPath(destFileInfo.dir().path());
  }
  m_reencryptTrusted.clear();
}

/**
 * @brief ImitatePass::executeGpg easy wrapper for running gpg commands
 * @param args
 */
void ImitatePass::executeGpg(PROCESS id, const QStringList &args, QString input,
                             bool readStdout, bool readStderr) {
  executeWrapper(id, m_settings.gpgExecutable, args, std::move(input),
                 readStdout, readStderr);
}

/**
 * @brief ImitatePass::gitConfigured git is enabled and an executable is set.
 *
 * useGit can be on while gitExecutable is empty (fresh setup, git removed
 * later). Handing that empty executable to the Executor used to wedge the
 * command queue (#1682); the git-only paths must not be taken in that case.
 * @return true when git commands can actually run.
 */
auto ImitatePass::gitConfigured() const -> bool {
  return m_settings.useGit && !m_settings.gitExecutable.isEmpty();
}

/**
 * @brief ImitatePass::gitReady gitConfigured() plus a status message.
 *
 * For the user-facing operations: tells the user once per operation why git
 * was skipped, so the store silently drifting from git does not go unnoticed.
 * @return true when git commands can actually run.
 */
auto ImitatePass::gitReady() -> bool {
  if (m_settings.useGit && m_settings.gitExecutable.isEmpty()) {
    emit statusMsg(tr("Git executable not configured, skipping git"), 3000);
    return false;
  }
  return m_settings.useGit;
}

/**
 * @brief ImitatePass::executeGit easy wrapper for running git commands
 * @param args
 */
void ImitatePass::executeGit(PROCESS id, const QStringList &args, QString input,
                             bool readStdout, bool readStderr) {
  // Callers check gitReady() first and fall back to plain filesystem
  // operations when no git executable is configured. Should an empty
  // executable still get here, the Executor now reports it as an error
  // instead of wedging the queue (#1682).
  executeWrapper(id, m_settings.gitExecutable, args, std::move(input),
                 readStdout, readStderr);
}

/**
 * @brief ImitatePass::finished this function is overloaded to ensure
 *                              identical behaviour to RealPass ie. only PASS_*
 *                              processes are visible inside Pass::finish, so
 *                              that interface-wise it all looks the same
 * @param id
 * @param exitCode
 * @param out
 * @param err
 */
void ImitatePass::finished(int id, int exitCode, const QString &out,
                           const QString &err) {
#ifdef QT_DEBUG
  dbg() << "Imitate Pass";
#endif
  if (id == PASS_INSERT && exitCode == 0) {
    // gpg writes the entry itself (--output); git add and commit follow.
    m_insertWritten = true;
  }
  PROCESS pid = transactionIsOver(static_cast<PROCESS>(id));
  m_transactionOutput.append(out);

  if (exitCode == 0) {
    if (pid == INVALID) {
      return;
    }
  } else {
    while (pid == INVALID) {
      id = exec.cancelNext();
      if (id == -1) {
        //  this is probably irrecoverable and shall not happen
#ifdef QT_DEBUG
        dbg() << "No such transaction!";
#endif
        return;
      }
      pid = transactionIsOver(static_cast<PROCESS>(id));
    }
  }
  Pass::finished(pid, exitCode, m_transactionOutput, err);
  m_transactionOutput.clear();
}

/**
 * @brief Register a transaction before each wrapped execution.
 *
 * Native mode treats every git/gpg invocation as a transaction; the base
 * Pass::executeWrapper calls this hook just before dispatching.
 * @param id Process identifier of the command about to run.
 */
void ImitatePass::beforeExecute(PROCESS id) { transactionAdd(id); }

/**
 * @brief Decrypt one .gpg file and return lines matching rx.
 */
auto ImitatePass::grepMatchFile(const QProcessEnvironment &env,
                                const QString &gpgExe, const QString &filePath,
                                const QRegularExpression &rx) -> QStringList {
  QString translatedPath = filePath;
  if (gpgExe.startsWith(QStringLiteral("wsl "))) {
    QString wslPath;
    const int wrc = Executor::executeBlocking(
        QStringLiteral("wsl"),
        Executor::wslExecArgs(QStringLiteral("wslpath"), {filePath}), &wslPath);
    const QString translated = wslPath.trimmed();
    if (wrc == 0 && !translated.isEmpty())
      translatedPath = translated;
  }
  QString plaintext;
  const int rc = Executor::executeBlocking(
      env, gpgExe,
      QStringList{"-d", "--quiet", "--yes", "--no-encrypt-to", "--batch",
                  "--use-agent"} +
          Pass::maxOutputArgs() + QStringList{translatedPath},
      &plaintext);
  if (rc != 0 || plaintext.isEmpty())
    return {};
  QStringList matches;
  for (const QString &line : plaintext.split('\n')) {
    QString candidate = line;
    if (candidate.endsWith('\r'))
      candidate.chop(1);
    const QString t = candidate.trimmed();
    if (!t.isEmpty() && candidate.contains(rx))
      matches << t;
  }
  return matches;
}

/**
 * @brief Walk the store, decrypt every .gpg file, collect matches.
 */
auto ImitatePass::grepScanStore(const QProcessEnvironment &env,
                                const QString &gpgExe, const QString &storeDir,
                                const QRegularExpression &rx)
    -> QList<QPair<QString, QStringList>> {
  QList<QPair<QString, QStringList>> results;
  QDirIterator it(storeDir, QStringList() << "*.gpg", QDir::Files,
                  QDirIterator::Subdirectories);
  while (it.hasNext()) {
    if (QThread::currentThread()->isInterruptionRequested())
      return {};
    const QString filePath = it.next();
    // A link is not an entry: QDir::Files lists links to files too, and gpg
    // given the name would decrypt whatever it points to, outside the store,
    // into the results.
    if (it.fileInfo().isSymLink()) {
      continue;
    }
    const QStringList matches = grepMatchFile(env, gpgExe, filePath, rx);
    if (!matches.isEmpty()) {
      QString entry = QDir(storeDir).relativeFilePath(filePath);
      if (entry.endsWith(QLatin1String(".gpg")))
        entry.chop(4);
      results.append({entry, matches});
    }
  }
  return results;
}

/**
 * @brief Ask every running search thread to stop at its next entry.
 */
void ImitatePass::CancelGrep() {
  for (QThread *t : std::as_const(m_grepThreads))
    if (t && t->isRunning())
      t->requestInterruption();
}

/**
 * @brief Search all password content by GPG-decrypting each .gpg file.
 *
 * The pattern is evaluated with `QRegularExpression` (**PCRE**), which differs
 * from the POSIX BRE dialect of the `pass` backend — see Pass::Grep for the
 * cross-backend caveat.
 *
 * Runs a background thread to avoid blocking the UI. Results are emitted on
 * the main thread via QMetaObject::invokeMethod. A sequence counter discards
 * results from superseded searches.
 */
void ImitatePass::Grep(QString pattern, bool caseInsensitive) {
  CancelGrep();
  // No wait() — blocking the UI thread while GPG decrypts would freeze the
  // interface. Stale results are discarded via the sequence counter.

  // Advance the sequence before any early return so in-flight workers from the
  // previous query fail the seq check and cannot publish stale results.
  const int seq = ++m_grepSeq;

  // Use trimmed() rather than isEmpty(): a whitespace-only string is a valid
  // regex that matches every non-empty line, which is almost never intentional
  // and would decrypt the entire store.
  //
  // Both early returns post finishedGrep via Qt::QueuedConnection so that the
  // signal is always delivered asynchronously after Grep() returns, matching
  // the contract of the threaded path.
  if (pattern.trimmed().isEmpty()) {
    QMetaObject::invokeMethod(
        this,
        [this, seq]() {
          if (m_grepSeq == seq)
            emit finishedGrep({});
        },
        Qt::QueuedConnection);
    return;
  }

  const QRegularExpression rx(
      pattern, caseInsensitive ? QRegularExpression::CaseInsensitiveOption
                               : QRegularExpression::PatternOptions{});
  if (!rx.isValid()) {
    QMetaObject::invokeMethod(
        this,
        [this, seq]() {
          if (m_grepSeq == seq)
            emit finishedGrep({});
        },
        Qt::QueuedConnection);
    return;
  }
  const QString gpgExe = m_settings.gpgExecutable;
  const QString storeDir = m_settings.passStore;
  const QProcessEnvironment env = exec.environment();
  QPointer<ImitatePass> self(this);

  auto emitResults = [self, seq](QList<QPair<QString, QStringList>> results) {
    if (!self)
      return;
    QMetaObject::invokeMethod(
        self,
        [self, seq, results = std::move(results)]() {
          if (self && self->m_grepSeq == seq)
            emit self->finishedGrep(results);
        },
        Qt::QueuedConnection);
  };

  QThread *thread = QThread::create(
      [gpgExe, storeDir, env, rx, emitResults = std::move(emitResults)]() {
        std::move(emitResults)(grepScanStore(env, gpgExe, storeDir, rx));
      });

  m_grepThreads.append(thread);
  connect(thread, &QThread::finished, thread, &QObject::deleteLater);
  connect(thread, &QThread::finished, this,
          [this, thread]() { m_grepThreads.removeOne(thread); });
  thread->start();
}
