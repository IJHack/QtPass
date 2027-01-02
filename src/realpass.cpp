// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include "realpass.h"
#include "debughelper.h"
#include "pathvalidator.h"
#include "util.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <utility>

#ifndef Q_OS_WIN
#include <sys/stat.h>
#endif

using Enums::GIT_INIT;
using Enums::GIT_PULL;
using Enums::GIT_PUSH;
using Enums::PASS_COPY;
using Enums::PASS_GREP;
using Enums::PASS_INIT;
using Enums::PASS_INSERT;
using Enums::PASS_MOVE;
using Enums::PASS_OTP_GENERATE;
using Enums::PASS_REMOVE;
using Enums::PASS_SHOW;

RealPass::RealPass() = default;

/**
 * @brief RealPass::GitInit pass git init wrapper
 */
void RealPass::GitInit() { executePass(GIT_INIT, {"git", "init"}); }

namespace {
/**
 * @brief What a pull that left the remote's changes out told: git writes
 *        fetch progress to stderr and a conflict to stdout, so both.
 * @param out The pull's standard output.
 * @param err The pull's standard error.
 * @return stderr, then stdout, each only when it has text.
 */
auto pullReport(const QString &out, const QString &err) -> QString {
  if (err.trimmed().isEmpty()) {
    return out;
  }
  if (out.trimmed().isEmpty()) {
    return err;
  }
  return err.trimmed() + QLatin1Char('\n') + out;
}
} // namespace

/**
 * @brief RealPass::GitInit pass git pull wrapper which blocks until process
 *                          finishes
 */
void RealPass::GitPull_b() {
  // In the store's environment, as every queued pass call: pass picks its
  // store from PASSWORD_STORE_DIR alone, so without it the pull before an
  // edit went to ~/.password-store instead of the configured store.
  QString out;
  QString err;
  int result =
      Executor::executeBlocking(exec.environment(), m_settings.passExecutable,
                                {"git", "pull"}, &out, &err);
  if (result == 0 && pullLeftChanges()) {
    // pass exits 0 whatever git did. A conflict is told on stdout.
    result = 1;
    err = pullReport(out, err);
  }
  if (result != 0) {
#ifdef QT_DEBUG
    dbg() << "Git pull failed with code:" << result;
#endif
    // The entry about to be edited is not up to date with the remote.
    emit statusMsg(tr("Git pull failed: %1").arg(err.trimmed()), 5000);
  }
}

/**
 * @brief RealPass::GitPull pass git pull wrapper
 */
void RealPass::GitPull() { executePass(GIT_PULL, {"git", "pull"}); }

auto RealPass::pullLeftChanges() -> bool {
  if (!m_settings.useGit) {
    return false;
  }
  const auto git = [this](const QStringList &args, QString *out) {
    QString err;
    return Executor::executeBlocking(
        exec.environment(), m_settings.passExecutable,
        QStringList{QStringLiteral("git")} + args, out, &err);
  };
  QString unmerged;
  if (git({QStringLiteral("ls-files"), QStringLiteral("--unmerged")},
          &unmerged) == 0 &&
      !unmerged.trimmed().isEmpty()) {
    return true;
  }
  QString out;
  if (git({QStringLiteral("rev-list"), QStringLiteral("--count"),
           QStringLiteral("HEAD..@{u}")},
          &out) != 0) {
    return false;
  }
  // Without an upstream git prints only to stderr: no number.
  bool known = false;
  const int behind = out.trimmed().toInt(&known);
  return known && behind > 0;
}

/**
 * @brief RealPass::GitPush pass git push wrapper
 */
void RealPass::GitPush() { executePass(GIT_PUSH, {"git", "push"}); }

/**
 * @brief RealPass::Show pass show
 *
 * @param file      file to decrypt
 *
 * @return  if block is set, returns exit status of internal decryption
 * process
 *          otherwise returns QProcess::NormalExit
 */
void RealPass::Show(QString file) {
  // "--" ends the options so an entry whose name begins with "-" (for example
  // "--" or "-c", which a co-writer can push) is read as a path, not a `pass
  // show` option that could decrypt a file outside the store or run a clip.
  executePass(PASS_SHOW, {"show", "--", file}, "", true);
}

/**
 * @brief RealPass::OtpGenerate pass otp
 * @param file      file containing OTP uri
 */
void RealPass::OtpGenerate(QString file) {
  executePass(PASS_OTP_GENERATE, {"otp", "--", file}, "", true);
}

/**
 * @brief RealPass::Insert pass insert
 */
void RealPass::Insert(QString file, QString newValue, bool overwrite) {
  m_insertTarget = QDir::cleanPath(
      Util::isAbsoluteFsPath(file)
          ? file + ".gpg"
          : Util::joinPath(m_settings.passStore, file) + ".gpg");
  m_insertTargetExisted = QFileInfo::exists(m_insertTarget);
  if (refuseMisreadList(m_insertTarget, QString())) {
    emit insertFailed(tr("The recipient list for this entry reads differently "
                         "in pass. Nothing was saved."),
                      false);
    return;
  }
  QStringList args = {"insert", "-m"};
  if (overwrite) {
    args.append("-f");
  }
  args.append("--");
  args.append(file);
  executePass(PASS_INSERT, args, newValue);
}

auto RealPass::insertWritten() const -> bool {
  return !m_insertTarget.isEmpty() && !m_insertTargetExisted &&
         QFileInfo::exists(m_insertTarget);
}

auto RealPass::refuseMisreadList(const QString &entry, const QString &tree,
                                 const QString &except) -> bool {
  QStringList lists;
  if (!entry.isEmpty()) {
    const QString nearest = Pass::getGpgIdPath(entry, m_settings.passStore);
    // A .gpg-id that is a link to nothing is passed over on the way up, by
    // pass as by getGpgIdPath(). It counts all the same: a rename in the
    // store (one this very move makes, or a pull) can give the link its
    // target, and pass then reads lines nobody checked.
    // The folders are walked as text: an insert may be about to make some
    // of them, and QDir::cdUp() does not leave a folder that is not there.
    const QString stop = QDir::cleanPath(QFileInfo(nearest).absolutePath());
    QString dir = QDir::cleanPath(QFileInfo(entry).absolutePath());
    for (;;) {
      const QString candidate = dir + QStringLiteral("/.gpg-id");
      const QFileInfo info(candidate);
      if (info.isSymLink() && !info.exists()) {
        lists << candidate;
      }
      const qsizetype slash = dir.lastIndexOf(QLatin1Char('/'));
      if (dir == stop || slash <= 0) {
        break;
      }
      dir.truncate(slash);
    }
    lists << nearest;
  }
  if (!tree.isEmpty() && QFileInfo(tree).isDir()) {
    // A name Qt cannot read hides what is behind it, a list included, while
    // pass's find walks into it and re-encrypts there: the walk must be
    // complete (scan ANT-2026-MYROPA32). Every folder of the tree, links
    // not followed, as pass's find does not follow them.
    QStringList folders{tree};
    QDirIterator dirs(tree, QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot,
                      QDirIterator::Subdirectories);
    while (dirs.hasNext()) {
      const QString folder = dirs.next();
      if (!QFileInfo(folder).isSymLink()) {
        folders << folder;
      }
    }
    for (const QString &folder : std::as_const(folders)) {
      if (Util::hasUnreadableName(folder)) {
        emit critical(
            tr("Cannot check the recipient lists"),
            //: %1 is a folder. "UTF-8" is the text encoding; keep it as is.
            tr("%1 holds a file or folder whose name is not valid UTF-8. "
               "QtPass cannot see what is behind that name, while pass would "
               "re-encrypt it, so nothing was changed. Rename it, then try "
               "again.")
                .arg(QDir::toNativeSeparators(folder)));
        return true;
      }
    }
    // pass re-encrypts every entry below the folder to its own nearest list,
    // so each list in the tree counts. Links are not followed: pass's find
    // does not follow them either.
    QDirIterator it(tree, {QStringLiteral(".gpg-id")},
                    QDir::Files | QDir::Hidden | QDir::System,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
      lists << it.next();
    }
  }
  const QString skip =
      except.isEmpty() ? QString()
                       : QDir::cleanPath(QFileInfo(except).absoluteFilePath());
  constexpr qint64 kMaxGpgIdBytes = 64 * 1024;
  for (const QString &list : std::as_const(lists)) {
    const QString absolute =
        QDir::cleanPath(QFileInfo(list).absoluteFilePath());
    if (absolute == skip) {
      continue;
    }
    // A link is read through, as pass reads it.
    const QFileInfo info(list);
    if (!info.exists() && !info.isSymLink()) {
      continue; // a missing list is pass's to report
    }
    QString why;
    QFile file(list);
    if (!info.exists()) {
      why = tr("it is a link to a file that is not there");
    } else if (!info.isFile() || info.size() > kMaxGpgIdBytes ||
               !file.open(QIODevice::ReadOnly)) {
      why = tr("it is not a regular file of at most 64 KiB");
    } else {
      why = Pass::passReadsDifferently(file.read(kMaxGpgIdBytes + 1));
    }
    if (why.isEmpty()) {
      continue;
    }
    emit critical(tr("Recipient list reads differently"),
                  //: %1 is the list's path, %2 says what is wrong with it.
                  tr("pass reads %1 differently from QtPass (%2), so it could "
                     "encrypt to recipients the Users dialog does not show, "
                     "or run gpg with an option from the list. Nothing was "
                     "encrypted. Check the recipients in Users for that "
                     "folder and press OK to write the list anew.")
                      .arg(QDir::toNativeSeparators(list), why));
    return true;
  }
  return false;
}

/**
 * @brief RealPass::Remove pass remove wrapper
 */
void RealPass::Remove(QString file, bool isDir) {
  // A symbolic link found inside the store is not a folder of the store. For a
  // folder, `pass rm -rf` is handed the name with a trailing slash and follows
  // the link, emptying whatever it points to outside the store. Such a link can
  // arrive with a `git pull` from a shared store, so refuse the delete rather
  // than recurse through it; the link itself can be removed outside QtPass.
  // A folder comes with a trailing separator, through which lstat() follows
  // the link: look at the name without it.
  if (isDir &&
      QFileInfo(QDir::cleanPath(Util::joinPath(m_settings.passStore, file)))
          .isSymLink()) {
    emit critical(
        tr("Refusing to delete a link"),
        tr("\"%1\" is a symbolic link, not a folder of the store, so "
           "it was not deleted. Remove the link outside QtPass if you "
           "meant to.")
            .arg(file));
    emit finishedRemove(QString(), QString());
    return;
  }
  // A folder or entry under a linked folder is outside the store too: pass
  // would delete in the folder the link points to.
  if (Util::isBehindLink(Util::joinPath(m_settings.passStore, file),
                         m_settings.passStore)) {
    emit critical(tr("Refusing to delete through a link"),
                  tr("\"%1\" lies under a symbolic link, so it is not in the "
                     "store and was not deleted.")
                      .arg(file));
    emit finishedRemove(QString(), QString());
    return;
  }
  // The checks above saw the store as it is now. A pull still in flight
  // can turn the folder into a link after them, and `pass rm -rf`, queued
  // behind the pull, would then empty what the link points to.
  if (refusePendingPull()) {
    emit finishedRemove(QString(), QString());
    return;
  }
  // What it removes: a folder as named, an entry as its file.
  m_removePending.enqueue(QDir::cleanPath(Util::joinPath(
      m_settings.passStore, isDir ? file : file + QStringLiteral(".gpg"))));
  executePass(PASS_REMOVE, {"rm", (isDir ? "-rf" : "-f"), "--", file});
}

/**
 * @brief RealPass::Init initialize pass repository
 *
 * @param path  Absolute path to new password-store
 * @param users list of users with ability to decrypt new password-store
 */
void RealPass::Init(QString path, const QList<UserInfo> &users) {
  // remove the passStore directory otherwise,
  // pass would create a passStore/passStore/dir
  // but you want passStore/dir
  QString normalizedPath = QDir::cleanPath(path);
  QString normalizedStore = QDir::cleanPath(m_settings.passStore);
  QString dirWithoutPassdir;
  if (normalizedPath.startsWith(normalizedStore)) {
    dirWithoutPassdir = normalizedPath.mid(normalizedStore.size());
    if (dirWithoutPassdir.startsWith('/')) {
      dirWithoutPassdir.remove(0, 1);
    }
  } else {
    dirWithoutPassdir = normalizedPath;
  }
  // pass init writes this folder's own list, then re-encrypts every entry
  // below it, each to its nearest list: the lists further down count.
  const QString folder =
      QDir::cleanPath(Util::joinPath(normalizedStore, dirWithoutPassdir));
  if (refuseMisreadList(QString(), folder,
                        QDir(folder).filePath(QStringLiteral(".gpg-id")))) {
    return;
  }
  QStringList args = {"init", "--path=" + dirWithoutPassdir};
  foreach (const UserInfo &user, users) {
    if (user.enabled) {
      args.append(user.key_id);
    }
  }
  executePass(PASS_INIT, args);
}

/**
 * @brief RealPass::Move move a file (or folder)
 * @param src source file or folder
 * @param dest destination file or folder
 * @param force overwrite
 */
void RealPass::Move(const QString src, const QString dest, const bool force) {
  passMoveOrCopy(PASS_MOVE, QStringLiteral("mv"), src, dest, force);
}

/**
 * @brief RealPass::Copy copy a file (or folder)
 * @param src source file or folder
 * @param dest destination file or folder
 * @param force overwrite
 */
void RealPass::Copy(const QString src, const QString dest, const bool force) {
  passMoveOrCopy(PASS_COPY, QStringLiteral("cp"), src, dest, force);
}

namespace {
/**
 * @brief Whether @p a and @p b name the same file or folder, as a respelling
 * in case only does on a case-insensitive file system.
 * @param a One path.
 * @param b The other.
 * @return true when both exist and are one object.
 */
auto sameObject(const QString &a, const QString &b) -> bool {
#ifdef Q_OS_WIN
  const QString canonical = QFileInfo(a).canonicalFilePath();
  return !canonical.isEmpty() &&
         canonical.compare(QFileInfo(b).canonicalFilePath(),
                           Qt::CaseInsensitive) == 0;
#else
  struct stat first{};
  struct stat second{};
  return ::stat(QFile::encodeName(a).constData(), &first) == 0 &&
         ::stat(QFile::encodeName(b).constData(), &second) == 0 &&
         first.st_dev == second.st_dev && first.st_ino == second.st_ino;
#endif
}
} // namespace

auto RealPass::passMoveTarget(const QString &src, const QString &dest) const
    -> PassMoveTarget {
  const QString normalizedStore = QDir::cleanPath(m_settings.passStore);
  const QString normalizedSrc = QDir::cleanPath(QDir(src).absolutePath());
  const QString normalizedDest = QDir::cleanPath(QDir(dest).absolutePath());
  const QFileInfo destFileInfo(dest);
  const bool srcIsDir = QFileInfo(normalizedSrc).isDir();
  QString passDest = QDir(normalizedStore).relativeFilePath(normalizedDest);
  if (destFileInfo.isFile() && destFileInfo.suffix() == "gpg") {
    passDest.replace(Util::endsWithGpg(), "");
  }
  PassMoveTarget target;
  target.newPath = QDir::cleanPath(Util::joinPath(normalizedStore, passDest));
  if (!srcIsDir && !QFileInfo(target.newPath).isDir()) {
    target.newPath += QLatin1String(".gpg");
  }
  target.written =
      QFileInfo(target.newPath).isDir()
          ? Util::joinPath(target.newPath, QFileInfo(normalizedSrc).fileName())
          : target.newPath;
  return target;
}

auto RealPass::passEntriesUnder(const QString &folder) -> QStringList {
  QStringList entries;
  // pass's find prunes .git and skips links (`[[ -L $passfile ]]`); the
  // iterator does not follow linked folders.
  QDirIterator it(folder, {QStringLiteral("*.gpg")},
                  QDir::Files | QDir::Hidden | QDir::System,
                  QDirIterator::Subdirectories);
  while (it.hasNext()) {
    const QString path = QDir::cleanPath(it.next());
    if (QFileInfo(path).isSymLink() || QDir(folder)
                                           .relativeFilePath(path)
                                           .split(QLatin1Char('/'))
                                           .contains(QStringLiteral(".git"))) {
      continue;
    }
    entries << path;
  }
  return entries;
}

auto RealPass::entryWouldGain(const QString &entry, const QStringList &target,
                              const QStringList &before, WidenProbes &probes)
    -> bool {
  const auto probe = [this, &probes](const QStringList &lines) {
    const QString key = lines.join(QLatin1Char('\n'));
    if (!probes.reach.contains(key)) {
      probes.reach.insert(
          key, primaryKeysOf(probeKeys(lines, true), probes.primaries, true));
    }
    return probes.reach.value(key);
  };
  const QSet<QString> now = probe(target);
  // A list the probe cannot read gives no answer: asked about.
  if (now.isEmpty()) {
    return true;
  }
  const QStringList ids = recipientIdsOf(entry, true);
  // Recipients gpg could not list give none either.
  if (ids.isEmpty()) {
    return true;
  }
  QSet<QString> gaining = now;
  gaining.subtract(primaryKeysOf(QSet<QString>(ids.cbegin(), ids.cend()),
                                 probes.primaries, true));
  if (target != before) {
    const QSet<QString> old = probe(before);
    if (!old.isEmpty()) {
      QSet<QString> added = now;
      added.subtract(old);
      gaining.subtract(added);
    }
  }
  return !gaining.isEmpty();
}

auto RealPass::entriesInitWouldWiden(const QString &dir,
                                     const QList<UserInfo> &users)
    -> QStringList {
  const QString store = QDir::cleanPath(m_settings.passStore);
  const QString folder = QDir::cleanPath(
      Util::isAbsoluteFsPath(dir) ? dir : Util::joinPath(store, dir));
  const QString ownList =
      QDir::cleanPath(QDir(folder).filePath(QStringLiteral(".gpg-id")));
  QStringList newLines;
  for (const UserInfo &user : users) {
    if (user.enabled) {
      newLines << user.key_id;
    }
  }
  WidenProbes probes;
  QStringList widened;
  for (const QString &path : passEntriesUnder(folder)) {
    const QString list = QDir::cleanPath(getGpgIdPath(path, store));
    const QStringList current = getRecipientList(path, store);
    // An entry under a list of its own below the folder keeps it; every
    // other one gets the list written now.
    const bool own =
        list != ownList && list.startsWith(folder + QLatin1Char('/'));
    if (entryWouldGain(path, own ? current : newLines, current, probes)) {
      widened << path;
    }
  }
  return widened;
}

auto RealPass::entriesMoveWouldWiden(const QString &src, const QString &dest)
    -> QStringList {
  // pass ends a mv or cp with reencrypt_path on where it landed: a folder
  // moved or copied, renamed included, is re-encrypted itself, and when it
  // lands in an existing folder, that whole folder is. What already lies in
  // the destination, and what someone else pushed into the folder that
  // moves, may be someone else's copy; the folder itself is the user's.
  const QString store = QDir::cleanPath(m_settings.passStore);
  const PassMoveTarget target = passMoveTarget(src, dest);
  WidenProbes probes;
  QStringList widened;
  if (QFileInfo(target.newPath).isDir()) {
    for (const QString &path : passEntriesUnder(target.newPath)) {
      const QStringList list = getRecipientList(path, store);
      if (entryWouldGain(path, list, list, probes)) {
        widened << path;
      }
    }
  }
  const QFileInfo srcInfo(src);
  if (!srcInfo.isDir() || srcInfo.isSymLink()) {
    return widened;
  }
  // Inside the folder that moves: an entry keeps a list that moves along
  // with it (one inside the folder), and otherwise gets the list where the
  // folder lands. Whom that adds gains every entry, as a move means.
  const QString from = QDir::cleanPath(srcInfo.absoluteFilePath());
  // pass reads the list from where the folder lands, which for a new name
  // does not exist yet: the nearest folder that does, as after the move.
  QString landingDir = QDir::cleanPath(target.written);
  while (!QFileInfo(landingDir).isDir() && landingDir.size() > store.size() &&
         landingDir.startsWith(store + QLatin1Char('/'))) {
    landingDir = QFileInfo(landingDir).path();
  }
  const QStringList landing = getRecipientList(
      Util::joinPath(landingDir, QStringLiteral("x.gpg")), store);
  for (const QString &path : passEntriesUnder(from)) {
    const QString list = QDir::cleanPath(getGpgIdPath(path, store));
    const QStringList current = getRecipientList(path, store);
    const bool alongWith = list.startsWith(from + QLatin1Char('/'));
    if (entryWouldGain(path, alongWith ? current : landing, current, probes)) {
      widened << path;
    }
  }
  return widened;
}

/**
 * @brief RealPass::passMoveOrCopy shared `pass mv` / `pass cp` implementation.
 * @param id PASS_MOVE or PASS_COPY.
 * @param subcommand "mv" or "cp".
 * @param src source file or folder.
 * @param dest destination file or folder.
 * @param force overwrite.
 */
void RealPass::passMoveOrCopy(PROCESS id, const QString &subcommand,
                              const QString &src, const QString &dest,
                              const bool force) {
  QFileInfo srcFileInfo = QFileInfo(src);
  QFileInfo destFileInfo = QFileInfo(dest);

  // force mode?
  // pass uses always the force mode, when call from eg. QT. so we have to
  // check if this are to files and the user didn't want to move force
  if (!force && srcFileInfo.isFile() && destFileInfo.isFile()) {
    return;
  }

  QString normalizedStore = QDir::cleanPath(m_settings.passStore);
  QString normalizedSrc = QDir::cleanPath(QDir(src).absolutePath());
  QString normalizedDest = QDir::cleanPath(QDir(dest).absolutePath());

  // pass resolves the names by its own rules, so judge what it does with
  // them, not dest as spelled here. It takes the entry <name>.gpg over a
  // folder of the same name unless the name ends in a slash; it appends
  // .gpg to the destination unless a folder is moved or the destination is
  // a folder (a link to one too: -d follows it); and mv and cp put the
  // source inside such a folder.
  const bool srcIsDir = QFileInfo(normalizedSrc).isDir();
  QString passSrc = QDir(normalizedStore).relativeFilePath(normalizedSrc);
  QString passDest = QDir(normalizedStore).relativeFilePath(normalizedDest);
  // remove the .gpg because pass will not work
  if (srcFileInfo.isFile() && srcFileInfo.suffix() == "gpg") {
    passSrc.replace(Util::endsWithGpg(), "");
  }
  if (srcIsDir) {
    passSrc += QLatin1Char('/');
  }
  if (destFileInfo.isFile() && destFileInfo.suffix() == "gpg") {
    passDest.replace(Util::endsWithGpg(), "");
  }
  const PassMoveTarget target = passMoveTarget(src, dest);
  const QString &newPath = target.newPath;
  const QString &written = target.written;

  // Refuse a move or copy whose source or destination resolves, after any
  // symbolic links are followed, to a path outside the store: a co-writer
  // can push a link that pass would follow, moving ciphertext out of the
  // store or over a file outside it. cp follows a link at the name it
  // writes, so that name must not be one either.
  if (!PathValidator::isPathInStore(normalizedStore, normalizedSrc) ||
      !PathValidator::isPathInStore(normalizedStore, normalizedDest) ||
      !PathValidator::isPathInStore(normalizedStore, newPath) ||
      QFileInfo(written).isSymLink() ||
      !PathValidator::isPathInStore(normalizedStore, written)) {
    emit critical(tr("Refusing to move or copy through a link"),
                  tr("The source or destination lies outside the store, or "
                     "behind a symbolic link that points outside it, so the "
                     "operation was not carried out."));
    if (subcommand == QStringLiteral("mv"))
      emit finishedMove(QString(), QString());
    else
      emit finishedCopy(QString(), QString());
    return;
  }
  // Nor anything already where pass writes: the entry of that name in a
  // folder an entry is dropped on or renamed into, or a folder of the moved
  // folder's name, which cp -r merges into, writing through a link inside
  // it. Force is consent for the entry named as dest only.
  // What is there may be the source itself. Renamed to its own name or
  // dropped on its own folder: nothing to do. Respelled in case only on a
  // case-insensitive file system: pass renames it.
  const bool isSource = sameObject(written, normalizedSrc);
  if (isSource && written == normalizedSrc) {
    return;
  }
  // An entry handed a name, not a folder, that pass reads as a folder all
  // the same: a folder beside the entry it was dropped on (pass takes
  // "y" for y/ before y.gpg), or one named like the entry's file. pass
  // would put the entry inside and encrypt it for that folder's readers,
  // and a Yes to replacing an entry is no Yes to that.
  if (!srcIsDir && !isSource && QFileInfo(newPath).isDir() &&
      !QFileInfo(normalizedDest).isDir()) {
    emit critical(subcommand == QStringLiteral("mv") ? tr("Not moved")
                                                     : tr("Not copied"),
                  tr("A folder named %1 already exists, and pass would put "
                     "this inside it. Nothing was changed; rename one of "
                     "them first.")
                      .arg(QDir::toNativeSeparators(newPath)));
    if (subcommand == QStringLiteral("mv"))
      emit finishedMove(QString(), QString());
    else
      emit finishedCopy(QString(), QString());
    return;
  }
  if (QFileInfo::exists(written) && !isSource &&
      !(force && srcFileInfo.isFile() && written == normalizedDest)) {
    emit critical(subcommand == QStringLiteral("mv") ? tr("Not moved")
                                                     : tr("Not copied"),
                  tr("%1 already exists, and pass would replace it. Nothing "
                     "was changed; rename one of them first.")
                      .arg(QDir::toNativeSeparators(written)));
    if (subcommand == QStringLiteral("mv"))
      emit finishedMove(QString(), QString());
    else
      emit finishedCopy(QString(), QString());
    return;
  }

  // pass copies a folder with `cp -r`, which on BSD and macOS follows a link
  // inside it: what a link pushed into a shared store points to would be
  // copied into the store. Refused on every platform, so the result does not
  // depend on which cp pass finds. Hidden folders count; links are not
  // followed.
  if (subcommand == QStringLiteral("cp") && srcIsDir) {
    QDirIterator it(normalizedSrc,
                    QDir::AllEntries | QDir::Hidden | QDir::System |
                        QDir::NoDotAndDotDot,
                    QDirIterator::Subdirectories);
    while (it.hasNext()) {
      const QString path = it.next();
      if (it.fileInfo().isSymLink()) {
        emit critical(tr("Not copied"),
                      tr("%1 is a symbolic link. Copying the folder that "
                         "holds it would, on some systems, copy what it "
                         "points to into the store. Nothing was copied; "
                         "remove the link first.")
                          .arg(QDir::toNativeSeparators(path)));
        emit finishedCopy(QString(), QString());
        return;
      }
    }
  }

  // pass re-encrypts what lands at the written path to its nearest list, and
  // a folder's own lists travel with it. Into an existing folder it
  // re-encrypts that whole folder (reencrypt_path "$new_path"), so every
  // list below it counts too.
  if (refuseMisreadList(written, srcIsDir ? normalizedSrc : QString()) ||
      (QFileInfo(newPath).isDir() && refuseMisreadList(QString(), newPath))) {
    if (subcommand == QStringLiteral("mv"))
      emit finishedMove(QString(), QString());
    else
      emit finishedCopy(QString(), QString());
    return;
  }

  QStringList args;
  args << subcommand;
  if (force) {
    args << "-f";
  }
  args << "--";
  args << passSrc;
  args << passDest;
  m_movePending.enqueue(written);
  executePass(id, args);
}

/**
 * @brief Search all password content via 'pass grep'.
 *
 * The pattern is interpreted by `pass grep` (GNU grep, **POSIX BRE**), which
 * differs from the PCRE dialect used by the native backend — see
 * Pass::Grep for the cross-backend caveat.
 * @param pattern Search pattern (POSIX BRE).
 * @param caseInsensitive true for case-insensitive search.
 */
void RealPass::Grep(QString pattern, bool caseInsensitive) {
  QStringList args = {"grep"};
  if (caseInsensitive)
    args << "-i";
  args << "--" << pattern;
  executePass(PASS_GREP, args, QString(), true);
}

/**
 * @brief Wrapper for executing pass commands.
 * @param id Process identifier for this operation
 * @param args Command-line arguments for pass
 * @param input Input to pass to the process (typically empty)
 * @param readStdout Whether to capture standard output
 * @param readStderr Whether to capture standard error output
 */
void RealPass::executePass(PROCESS id, const QStringList &args, QString input,
                           bool readStdout, bool readStderr) {
  executeWrapper(id, m_settings.passExecutable, args, std::move(input),
                 readStdout, readStderr);
}

void RealPass::finished(int id, int exitCode, const QString &out,
                        const QString &err) {
  if (static_cast<PROCESS>(id) == PASS_INSERT && exitCode == 0) {
    reportUnrecorded(m_insertTarget, false);
  }
  if (static_cast<PROCESS>(id) == PASS_REMOVE && !m_removePending.isEmpty()) {
    const QString removed = m_removePending.dequeue();
    if (exitCode == 0) {
      reportUnrecorded(removed, true);
    }
  }
  if ((static_cast<PROCESS>(id) == PASS_MOVE ||
       static_cast<PROCESS>(id) == PASS_COPY) &&
      !m_movePending.isEmpty()) {
    const QString written = m_movePending.dequeue();
    if (exitCode == 0) {
      reportUnrecorded(written, false);
    }
  }
  if (static_cast<PROCESS>(id) == GIT_PULL && exitCode == 0 &&
      pullLeftChanges()) {
    // As a push: pass exits 0 whatever git did. A conflict is told on
    // stdout, fetch progress on stderr: both are the error shown.
    Pass::finished(id, 1, out, pullReport(out, err));
    return;
  }
  if (static_cast<PROCESS>(id) == GIT_PUSH && exitCode == 0 &&
      (pushRejected(err) || pushLeftCommits())) {
    // pass ends with exit 0 whatever git did. Handed on as the failure it
    // is, so git's words are shown as an error and nothing that waits for
    // a push that went through runs.
    Pass::finished(id, 1, out, err);
    return;
  }
  Pass::finished(id, exitCode, out, err);
}

auto RealPass::pushLeftCommits() -> bool {
  if (!m_settings.useGit) {
    return false;
  }
  QString out;
  QString err;
  if (Executor::executeBlocking(
          exec.environment(), m_settings.passExecutable,
          {QStringLiteral("git"), QStringLiteral("rev-list"),
           QStringLiteral("--count"), QStringLiteral("@{push}..HEAD")},
          &out, &err) != 0) {
    return false;
  }
  // Without a place to push to git prints only to stderr: no number.
  bool known = false;
  const int ahead = out.trimmed().toInt(&known);
  return known && ahead > 0;
}

void RealPass::reportUnrecorded(const QString &path, bool removal) {
  if (!m_settings.useGit || path.isEmpty()) {
    return;
  }
  const QDir store(QDir::cleanPath(m_settings.passStore));
  const QString rel = store.relativeFilePath(path);
  if (rel.isEmpty() || rel == QLatin1String(".") ||
      rel.startsWith(QLatin1String("../")) || QDir::isAbsolutePath(rel)) {
    return;
  }
  // pass stages the entry with a plain `git add`, which a pushed rule in a
  // .gitignore (`*.gpg`) turns into nothing: the entry is saved but not
  // committed, not pushed, and a pull can delete it (scan finding
  // ANT-2026-L2LXMCPM). pass exits 0 all the same; the status says.
  // -z: names as they are. `pass git` runs git in the store.
  QString out;
  QString err;
  Executor::executeBlocking(
      exec.environment(), m_settings.passExecutable,
      {QStringLiteral("git"), QStringLiteral("status"),
       QStringLiteral("--porcelain"), QStringLiteral("-z"),
       QStringLiteral("--untracked-files=all"), QStringLiteral("--ignored"),
       QStringLiteral("--"), rel},
      &out, &err);
  QStringList changes;
  const QStringList fields = out.split(QChar(0), Qt::SkipEmptyParts);
  for (int i = 0; i < fields.size(); ++i) {
    const QString &field = fields.at(i);
    if (field.size() < 4 || field.at(2) != QLatin1Char(' ')) {
      continue;
    }
    // What pass writes: entries and recipient lists. Other files in a
    // folder (a file manager's) are the user's own business. For a
    // removal, only one Git has not committed (" D" or "D ").
    const QString name = QFileInfo(field.mid(3)).fileName();
    const bool storeFile = name.endsWith(QLatin1String(".gpg")) ||
                           name == QLatin1String(".gpg-id");
    const bool removed =
        field.at(0) == QLatin1Char('D') || field.at(1) == QLatin1Char('D');
    if (storeFile && (!removal || removed)) {
      changes << field;
    }
    // A rename or copy is followed by its old name.
    if (field.at(0) == QLatin1Char('R') || field.at(0) == QLatin1Char('C') ||
        field.at(1) == QLatin1Char('R') || field.at(1) == QLatin1Char('C')) {
      ++i;
    }
  }
  if (changes.isEmpty()) {
    return;
  }
  if (removal) {
    emit critical(tr("Deleted, not committed"),
                  tr("This is gone from the store, but Git did not record "
                     "the removal, so it is not pushed, and a pull or a "
                     "teammate's copy still has it:\n\n%1")
                      .arg(changes.join(QLatin1Char('\n'))));
    return;
  }
  emit critical(tr("Saved, not committed"),
                tr("The change is in the store, but Git did not record it, "
                   "so it is not pushed, and a pull may overwrite it "
                   "(\"!!\" marks a file Git ignores):\n\n%1")
                    .arg(changes.join(QLatin1Char('\n'))));
}

auto RealPass::pushRejected(const QString &err) -> bool {
  // " ! [rejected]        main -> main (fetch first)", or for a deletion
  // " ! [remote rejected] gone (deletion prohibited)": the flag, one of the
  // summaries git writes with it (in English in every locale), then a
  // ref. A hook's own " ! [OK] checks passed" does not count.
  static const QRegularExpression flag(
      QStringLiteral("^[ \\t]*![ \\t]+\\[(?:rejected|remote rejected|remote "
                     "failure)\\][ \\t]+\\S"),
      QRegularExpression::MultilineOption);
  return flag.match(err).hasMatch();
}
