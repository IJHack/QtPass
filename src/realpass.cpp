// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements RealPass: builds the `pass` command lines and does itself
 * the few things `pass` must not be trusted with, such as removing a linked
 * folder without following it.
 */
#include "realpass.h"
#include "executor.h"
#include "gpgidsigner.h"
#include "pathvalidator.h"
#include "qtpasslogging.h"
#include "util.h"
#include <QSet>
#include <optional>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QProcess>
#include <QRegularExpression>
#include <algorithm>
#include <utility>

using Enums::GIT_COMMIT;
using Enums::GIT_INIT;
using Enums::GIT_PULL;
using Enums::GIT_PUSH;
using Enums::PASS_COPY;
using Enums::PASS_INIT;
using Enums::PASS_INSERT;
using Enums::PASS_MOVE;
using Enums::PASS_REMOVE;
using Enums::PASS_SHOW;

RealPass::RealPass() : m_grep(this) {
  connect(&m_grep, &NativeGrep::finished, this, &RealPass::finishedGrep);
  connect(&exec, &Executor::dequeuing, this, &RealPass::onDequeuing);
}

RealPass::~RealPass() { m_grep.cancel(); }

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

void RealPass::GitPull_b(int timeoutMs) {
  // In the store's environment, as every queued pass call: pass picks its
  // store from PASSWORD_STORE_DIR alone, so without it the pull before an
  // edit went to ~/.password-store instead of the configured store.
  QProcess process;
  process.setProcessEnvironment(storeEnvironment());
  QString err;
  QElapsedTimer timer;
  timer.start();
  QString out;
  int result = Executor::executeBlocking(process, m_settings.passExecutable,
                                         {"git", "pull"}, QString(), &out, &err,
                                         nullptr, timeoutMs);
  const int left =
      timeoutMs < 0
          ? -1
          : std::max(0, timeoutMs - static_cast<int>(timer.elapsed()));
  if (result == 0 && pullLeftChanges(left)) {
    // pass exits 0 whatever git did. A conflict is told on stdout.
    result = 1;
    err = pullReport(out, err);
  }
  // Out of time, whether in the pull or in the lookups after it: an
  // unfinished check is no clean result.
  if (timeoutMs >= 0 && timer.elapsed() >= timeoutMs) {
    emit statusMsg(pullTimedOut(timeoutMs), 5000);
  } else if (result != 0) {
    qCDebug(lcQtPass) << "Git pull failed with code:" << result;
    // As the native backend does: the entry about to be edited is not up to
    // date with the remote.
    emit statusMsg(tr("Git pull failed: %1").arg(err.trimmed()), 5000);
  }
}

void RealPass::GitPull() { executePass(GIT_PULL, {"git", "pull"}); }

auto RealPass::pullLeftChanges(int timeoutMs) -> bool {
  if (!m_settings.useGit) {
    return false;
  }
  QElapsedTimer timer;
  timer.start();
  // Each lookup gets what is left of the time; none left, nothing found.
  const auto git = [&](const QStringList &args, QString *out) {
    const int left =
        timeoutMs < 0 ? -1 : timeoutMs - static_cast<int>(timer.elapsed());
    if (timeoutMs >= 0 && left <= 0) {
      return -1;
    }
    QProcess process;
    process.setProcessEnvironment(exec.environment());
    QString err;
    return Executor::executeBlocking(process, m_settings.passExecutable,
                                     QStringList{QStringLiteral("git")} + args,
                                     QString(), out, &err, nullptr, left);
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

void RealPass::GitPush() {
  // Queued behind an init, move or copy, the push would run before its
  // outcome is known and send its commit even when the re-encryption then
  // fails (the hold is set only then): it waits for them.
  if (!m_reencryptScopes.isEmpty() || !m_reencryptPending.isEmpty()) {
    m_pushAfterReencrypt = true;
    m_deferredPushByHand = m_deferredPushByHand || !pushIsAutomatic();
    return;
  }
  executePass(GIT_PUSH, {"git", "push"});
}

void RealPass::sendDeferredPush() {
  if (!m_pushAfterReencrypt || !m_reencryptScopes.isEmpty() ||
      !m_reencryptPending.isEmpty()) {
    return;
  }
  const bool byHand = m_deferredPushByHand;
  m_pushAfterReencrypt = false;
  m_deferredPushByHand = false;
  if (!byHand && autoPushHeld()) {
    emit statusMsg(tr("Not pushing: an earlier re-encryption in this "
                      "store did not finish"),
                   5000);
    return;
  }
  executePass(GIT_PUSH, {"git", "push"});
}

void RealPass::Show(QString file) {
  // pass follows links as readily as gpg does.
  if (refuseLinkedPath(file + ".gpg")) {
    return;
  }
  queueShow(file);
  // "--" ends the options so an entry named "--" or "-c" (which a co-writer can
  // push) cannot be read as a pass option and decrypt a file outside the store
  // or run a clip; it is always a path.
  executePass(PASS_SHOW, {"show", "--", file}, "", true);
}

auto RealPass::listSigner() -> GpgIdSigner {
  GpgIdSigner signer{m_settings.gpgExecutable,
                     GpgIdSigner::keysFromSetting(m_settings.passSigningKey),
                     [this](const QString &app, const QStringList &args,
                            const QString &input, QString *out, QString *err) {
                       QProcess gpg;
                       gpg.setProcessEnvironment(exec.environment());
                       return Executor::executeBlocking(gpg, app, args, input,
                                                        out, err);
                     }};
  signer.setStoreRoot(m_settings.passStore);
  return signer;
}

auto RealPass::refuseList(const QString &file, const GpgIdSigner &signer,
                          QSet<QString> &verified, const QString &within,
                          const QString &except, SkippedWalks *walks) -> bool {
  if (refuseSkippedGpgId(file, true, except, walks)) {
    return true;
  }
  const QString gpgIdFile = Pass::getGpgIdPath(file, m_settings.passStore);
  const QString absolute =
      QDir::cleanPath(QFileInfo(gpgIdFile).absoluteFilePath());
  if (verified.contains(gpgIdFile) ||
      (!except.isEmpty() &&
       absolute == QDir::cleanPath(QFileInfo(except).absoluteFilePath())) ||
      (!within.isEmpty() && !absolute.startsWith(within))) {
    return false;
  }
  QString why =
      QCoreApplication::translate("ImitatePass", "Signature for %1 is invalid.")
          .arg(gpgIdFile);
  QByteArray contents;
  if (!verifySignedList(signer, gpgIdFile, &contents, &why)) {
    emit critical(QCoreApplication::translate("ImitatePass",
                                              "Check .gpg-id file signature!"),
                  why);
    return true;
  }
  verified.insert(gpgIdFile);
  return false;
}

auto RealPass::refuseLinkedList(const QString &file, const QString &within,
                                const QString &except, LinkedWalks *walks)
    -> bool {
  const std::optional<QString> linked =
      Pass::linkedGpgId(file, m_settings.passStore, walks);
  if (!linked) {
    return false;
  }
  const QString absolute =
      QDir::cleanPath(QFileInfo(*linked).absoluteFilePath());
  if ((!except.isEmpty() &&
       absolute == QDir::cleanPath(QFileInfo(except).absoluteFilePath())) ||
      (!within.isEmpty() && !absolute.startsWith(within))) {
    return false;
  }
  emit critical(
      tr("Recipient list is a link"),
      tr("%1 is a link. pass would encrypt to the recipients in the file it "
         "points to, while QtPass shows the list of a folder above it, so "
         "nothing was encrypted. Replace the link with a copy of the list, or "
         "remove it.")
          .arg(QDir::toNativeSeparators(*linked)));
  return true;
}

auto RealPass::refuseMisreadList(const QString &file, const QString &within,
                                 const QString &except, QSet<QString> &checked)
    -> bool {
  const QString gpgIdFile = Pass::getGpgIdPath(file, m_settings.passStore);
  const QString absolute =
      QDir::cleanPath(QFileInfo(gpgIdFile).absoluteFilePath());
  if (checked.contains(absolute) ||
      (!except.isEmpty() &&
       absolute == QDir::cleanPath(QFileInfo(except).absoluteFilePath())) ||
      (!within.isEmpty() && !absolute.startsWith(within))) {
    return false;
  }
  // A missing list is pass's to report. One that is there but not a
  // regular file within the limit (too large, a FIFO, a device, unreadable)
  // pass may still read in full, while the Users dialog shows none of it.
  // A link was refused before this.
  const std::optional<QByteArray> bytes = Util::readRegularFileInStore(
      m_settings.passStore, gpgIdFile, Util::kMaxGpgIdBytes);
  if (!bytes && QFileInfo::exists(gpgIdFile)) {
    emit critical(tr("Recipient list cannot be read"),
                  //: %1 is the list's path, %2 a size such as "1 MiB".
                  tr("%1 is not a regular file of at most %2, so QtPass "
                     "cannot show who pass would encrypt to. Nothing was "
                     "encrypted. Check the recipients in Users for that "
                     "folder and press OK to write the list anew.")
                      .arg(QDir::toNativeSeparators(gpgIdFile),
                           QLocale().formattedDataSize(Util::kMaxGpgIdBytes)));
    return true;
  }
  const QString misread =
      bytes ? Pass::passReadsDifferently(*bytes) : QString();
  if (misread.isEmpty()) {
    checked.insert(absolute);
    return false;
  }
  emit critical(tr("Recipient list reads differently"),
                //: %1 is the list's path, %2 says what is wrong with it.
                tr("pass reads %1 differently from the Users dialog (%2), so "
                   "it could encrypt to recipients the dialog does not show. "
                   "Nothing was encrypted. Check the recipients in Users for "
                   "that folder and press OK to write the list anew.")
                    .arg(QDir::toNativeSeparators(gpgIdFile), misread));
  return true;
}

auto RealPass::refuseUnverifiedList(const QString &file) -> bool {
  // pass verifies the signature itself, but knows nothing of the generation
  // and folder lines: an older authentic list put back, or one signed for
  // another folder, would get the secret (#2077). The same checks as the
  // native backend, with gpg in the store's environment. pass reads the list
  // again afterwards; a swap in between is a concurrent writer, out of
  // scope (SECURITY.md). A linked list differs from what QtPass shows,
  // signing key or not.
  QSet<QString> readAlike;
  if (refuseLinkedList(file) ||
      refuseMisreadList(file, QString(), QString(), readAlike)) {
    return true;
  }
  const GpgIdSigner signer = listSigner();
  if (!signer.enabled()) {
    return false;
  }
  QSet<QString> verified;
  return refuseList(file, signer, verified);
}

namespace {
/// @p dir and every folder under it as pass's reencrypt_path() walks them
/// (find without -L): hidden ones included, .git left out, no link
/// followed. Each entry pass re-encrypts lies in one of them, and its list
/// is that folder's nearest. A folder holding a name Qt cannot read
/// (Util::hasUnreadableName()) goes to @p unreadable instead of being
/// walked: find sees what Qt leaves out, a folder with its own list
/// included.
auto passFoldersUnder(const QString &dir, QStringList &unreadable)
    -> QStringList {
  QStringList folders{QDir::cleanPath(dir)};
  if (Util::hasUnreadableName(dir)) {
    unreadable << QDir::cleanPath(dir);
    return folders;
  }
  const QFileInfoList children = QDir(dir).entryInfoList(
      QDir::Dirs | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
  for (const QFileInfo &child : children) {
    if (child.isSymLink() || child.isJunction() ||
        child.fileName() == QLatin1String(".git")) {
      continue;
    }
    folders << passFoldersUnder(child.absoluteFilePath(), unreadable);
  }
  return folders;
}

/**
 * @brief The first entry in @p folders that pass's walk hands to gpg but
 *        that is no regular file: a FIFO, socket or device named like an
 *        entry ("*.gpg" in any case, as `find -iname`, hidden ones too).
 * @param folders Folders as passFoldersUnder() lists them.
 * @return Its path, or empty when there is none.
 *
 * gpg waits forever to open a FIFO nobody writes to, and the command queue
 * waits behind it. Links are left out, as pass skips them; a folder so
 * named makes gpg fail at once.
 */
auto firstSpecialEntry(const QStringList &folders) -> QString {
  for (const QString &folder : folders) {
    const QFileInfoList entries = QDir(folder).entryInfoList(
        {QStringLiteral("*.gpg")}, QDir::Files | QDir::System | QDir::Hidden,
        QDir::Name);
    for (const QFileInfo &entry : entries) {
      if (!entry.isSymLink() && !entry.isFile() && !entry.isDir()) {
        return entry.filePath();
      }
    }
  }
  return {};
}
} // namespace

auto RealPass::refuseSpecialEntry(const QString &entry) -> bool {
  if (entry.isEmpty()) {
    return false;
  }
  const QString title = tr("Not a password file");
  //: %1 is a path in the password store.
  const QString text =
      tr("%1 is named like a password but is not a regular file (for "
         "example a named pipe). pass would wait on it forever, so nothing "
         "was changed. Remove it, then try again.")
          .arg(QDir::toNativeSeparators(entry));
  emit critical(title, text);
  return true;
}

auto RealPass::refuseLineBreakName(const QString &path) -> bool {
  const QString name = passName(path, false);
  if (!name.contains(QLatin1Char('\n')) && !name.contains(QLatin1Char('\r'))) {
    return false;
  }
  QString shown = name;
  shown.replace(QLatin1Char('\n'), QStringLiteral("\\n"))
      .replace(QLatin1Char('\r'), QStringLiteral("\\r"));
  emit critical(tr("Name holds a line break"),
                //: %1 is a name in the password store, each line break in it
                //: shown as a backslash followed by n or r.
                tr("\"%1\" holds a line break. pass would read the recipient "
                   "list of another folder for it, so nothing was changed. "
                   "Move or rename it first.")
                    .arg(shown));
  return true;
}

auto RealPass::listLinesUnder(const QString &dir, const QString &except)
    -> QStringList {
  QStringList unreadable;
  QStringList lines;
  for (const QString &folder : passFoldersUnder(dir, unreadable)) {
    const QString list = QDir(folder).filePath(QStringLiteral(".gpg-id"));
    if (QDir::cleanPath(list) == QDir::cleanPath(except) ||
        !QFileInfo(list).isFile()) {
      continue;
    }
    // The folder's own list, read as such: a lookup through a made-up
    // entry name would land in a folder by that name, if there is one.
    if (const std::optional<QByteArray> bytes = Util::readRegularFileInStore(
            m_settings.passStore, list, Util::kMaxGpgIdBytes)) {
      lines << parseRecipients(*bytes, list);
    }
  }
  return lines;
}

auto RealPass::entryWouldGain(
    const QString &entry, const QStringList &target, const QStringList &before,
    QHash<QString, std::optional<QSet<QString>>> &probes) -> bool {
  const auto probe = [this, &probes](const QStringList &lines) {
    const QString key = lines.join(QLatin1Char('\n'));
    const auto cached = probes.constFind(key);
    if (cached != probes.constEnd()) {
      return cached.value();
    }
    std::optional<QSet<QString>> keys;
    if (const std::optional<QStringList> ids = encryptionReaches(lines);
        ids && !ids->isEmpty()) {
      keys = QSet<QString>();
      for (const QString &id : *ids) {
        keys->insert(id.toUpper());
      }
    }
    probes.insert(key, keys);
    return keys;
  };
  const std::optional<QSet<QString>> now = probe(target);
  // A list the probe cannot read gives no answer: asked about.
  if (!now) {
    return true;
  }
  const QStringList ids = entryReaders(entry);
  // Recipients gpg could not list (the listing failed for this path while
  // pass may still decrypt it): no answer, so asked about.
  if (ids.isEmpty()) {
    return true;
  }
  QSet<QString> gaining = *now;
  for (const QString &id : ids) {
    gaining.remove(id);
  }
  if (target != before) {
    if (const std::optional<QSet<QString>> old = probe(before)) {
      QSet<QString> added = *now;
      added.subtract(*old);
      gaining.subtract(added);
    }
  }
  return !gaining.isEmpty();
}

auto RealPass::entriesInitWouldWiden(const QString &dir,
                                     const QList<UserInfo> &users)
    -> QStringList {
  const QString folder =
      QDir::cleanPath(Util::joinPath(m_settings.passStore, dir));
  const QString ownList =
      QDir::cleanPath(QDir(folder).filePath(QStringLiteral(".gpg-id")));
  const QStringList newLines = enabledKeyLines(users);
  QHash<QString, std::optional<QSet<QString>>> probes;
  QStringList widened;
  QStringList unreadable;
  for (const QString &sub : passFoldersUnder(folder, unreadable)) {
    const QFileInfoList entries = QDir(sub).entryInfoList(
        {QStringLiteral("*.gpg")}, QDir::Files | QDir::Hidden);
    for (const QFileInfo &entry : entries) {
      if (entry.isSymLink()) {
        continue;
      }
      const QString path = entry.absoluteFilePath();
      const QString list =
          QDir::cleanPath(getGpgIdPath(path, m_settings.passStore));
      const QStringList current = getRecipientList(path, m_settings.passStore);
      // An entry under a list of its own below the folder keeps it; every
      // other one gets the list written now.
      const bool own =
          list != ownList && list.startsWith(folder + QLatin1Char('/'));
      const QStringList target = own ? current : newLines;
      if (entryWouldGain(path, target, current, probes)) {
        widened << path;
      }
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
  const PassMoveTarget target = passMoveTarget(src, dest);
  QHash<QString, std::optional<QSet<QString>>> probes;
  QStringList widened;
  QStringList unreadable;
  const bool intoFolder = QFileInfo(target.newPath).isDir();
  // A folder of that name that is not the source itself: Move() and Copy()
  // refuse it, so nothing gains a reader and there is nothing to ask.
  if (intoFolder && !Util::sameObject(target.newPath, src)) {
    return {};
  }
  if (intoFolder) {
    for (const QString &sub : passFoldersUnder(target.newPath, unreadable)) {
      const QFileInfoList entries = QDir(sub).entryInfoList(
          {QStringLiteral("*.gpg")}, QDir::Files | QDir::Hidden);
      for (const QFileInfo &entry : entries) {
        if (entry.isSymLink()) {
          continue;
        }
        const QString path = entry.absoluteFilePath();
        const QStringList list = getRecipientList(path, m_settings.passStore);
        if (entryWouldGain(path, list, list, probes)) {
          widened << path;
        }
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
  const QStringList landing =
      // With a separator: the folder's own list, whatever is in it.
      getRecipientList(target.written + QLatin1Char('/'), m_settings.passStore);
  for (const QString &sub : passFoldersUnder(from, unreadable)) {
    const QFileInfoList entries = QDir(sub).entryInfoList(
        {QStringLiteral("*.gpg")}, QDir::Files | QDir::Hidden);
    for (const QFileInfo &entry : entries) {
      if (entry.isSymLink()) {
        continue;
      }
      const QString path = entry.absoluteFilePath();
      const QString list =
          QDir::cleanPath(getGpgIdPath(path, m_settings.passStore));
      const QStringList current = getRecipientList(path, m_settings.passStore);
      const bool alongWith = list.startsWith(from + QLatin1Char('/'));
      const QStringList targetList = alongWith ? current : landing;
      if (entryWouldGain(path, targetList, current, probes)) {
        widened << path;
      }
    }
  }
  return widened;
}

auto RealPass::refuseUnverifiedTree(const QString &dir, bool onlyListsWithin,
                                    const QString &except) -> bool {
  // Every folder pass's walk takes. A name Qt cannot read hides what is
  // behind it, a linked list included, so the walk must be complete first,
  // signing key or not.
  QStringList unreadable;
  const QStringList folders = passFoldersUnder(dir, unreadable);
  if (!unreadable.isEmpty()) {
    const QString title = tr("Cannot check the recipient lists");
    //: %1 is a folder. "UTF-8" is the text encoding; keep it as is.
    const QString text =
        tr("%1 holds a file or folder whose name is not valid UTF-8. QtPass "
           "cannot see what is behind that name, while pass would re-encrypt "
           "it, so nothing was changed. Rename it, then try again.")
            .arg(QDir::toNativeSeparators(unreadable.first()));
    emit critical(title, text);
    return true;
  }
  if (refuseSpecialEntry(firstSpecialEntry(folders))) {
    return true;
  }
  // Absolute, as getGpgIdPath() hands lists back: a relative or other
  // spelling would match nothing and check nothing.
  const QString within =
      onlyListsWithin ? QDir::cleanPath(QFileInfo(dir).absoluteFilePath()) +
                            QLatin1Char('/')
                      : QString();
  // A linked list differs from what QtPass shows, signing key or not: in
  // every folder of the walk, and above them unless only the lists within
  // count (the folder that moves gets the destination's list, the folder
  // pass init writes its own).
  QSet<QString> readAlike;
  // Each folder's linked-list answer once for the whole tree: climbed again
  // from every folder, a deep chain cost depth squared stat calls.
  LinkedWalks linkedWalks;
  for (const QString &folder : folders) {
    if (refuseLinkedList(folder + QLatin1Char('/'), within, except,
                         &linkedWalks) ||
        refuseMisreadList(folder + QLatin1Char('/'), within, except,
                          readAlike)) {
      return true;
    }
  }
  const GpgIdSigner signer = listSigner();
  if (!signer.enabled()) {
    return false;
  }
  // One gpg call per list, before pass runs: a store with many lists makes
  // that a noticeable pause, so say what it is.
  emit statusMsg(tr("Checking the recipient lists under %1…")
                     .arg(QDir::toNativeSeparators(QDir::cleanPath(dir))),
                 3000);
  // pass mv and cp re-encrypt every entry of the folder they write to, each
  // to its nearest list, walking as passFoldersUnder() does. For the folder
  // that moves, the lists inside it go along: checked where they lie now
  // (after the move their folder line names the old place until the
  // recipients are saved there again), while a list above it is replaced
  // by the destination's, which the caller checks. For entries already in
  // the destination, their lists stay where they are: all of them count.
  QSet<QString> verified;
  // Each folder's skipped-list answer once for the whole tree: asked again
  // from every folder, a deep chain cost depth squared record lookups.
  SkippedWalks walks;
  // Every folder's list counts, also where no entry uses it yet: cp -r
  // merges an incoming folder into one of the same name, so the entries it
  // brings get a list already there, and a list it brings replaces the one
  // there for the entries already in it.
  for (const QString &folder : folders) {
    if (refuseList(folder, signer, verified, within, except, &walks)) {
      return true;
    }
  }
  return false;
}

auto RealPass::storeGit(const QStringList &args, QString *out) -> bool {
  return m_settings.useGit && storeGitRun(args, out) == 0;
}

auto RealPass::storeGitRun(const QStringList &args, QString *out) -> int {
  // `pass git` runs git in the store with PASSWORD_STORE_DIR set, as the
  // store's other quick lookups do; its exit code is git's own.
  QString err;
  return Executor::executeBlocking(
      exec.environment(), m_settings.passExecutable,
      QStringList{QStringLiteral("git")} + args, out, &err);
}

namespace {
/**
 * @brief @p args for `pass git`, run in @p repository.
 * @param repository A folder relative to the store; empty for the store.
 * @param args The git arguments.
 * @return `-C <repository>` and @p args.
 */
auto inRepository(const QString &repository, const QStringList &args)
    -> QStringList {
  if (repository.isEmpty()) {
    return args;
  }
  return QStringList{QStringLiteral("-C"), repository} + args;
}
} // namespace

auto RealPass::repositoryOf(const QString &path) -> QString {
  if (!m_settings.useGit) {
    return {};
  }
  const QString root = QDir::cleanPath(m_settings.passStore);
  // From the nearest folder that exists, as pass looks for it.
  QString folder = QDir::cleanPath(path);
  while (!QFileInfo(folder).isDir() &&
         folder.startsWith(root + QLatin1Char('/'))) {
    folder = QFileInfo(folder).path();
  }
  const QString relative = QDir(root).relativeFilePath(folder);
  if (relative == QLatin1String(".") || relative == QLatin1String("..") ||
      relative.startsWith(QLatin1String("../"))) {
    return {};
  }
  // The folder's place in its repository ("team/" in the store's own,
  // "" at the top of the one it holds itself).
  QString prefix;
  storeGit({QStringLiteral("-C"), relative, QStringLiteral("rev-parse"),
            QStringLiteral("--show-prefix")},
           &prefix);
  if (prefix.endsWith(QLatin1Char('\n'))) {
    prefix.chop(1);
  }
  const QString withSlash = relative + QLatin1Char('/');
  if (!withSlash.endsWith(prefix)) {
    return {};
  }
  QString repository = withSlash.chopped(prefix.size());
  if (repository.endsWith(QLatin1Char('/'))) {
    repository.chop(1);
  }
  return repository;
}

auto RealPass::statusEntries(const QStringList &args, const QString &repository,
                             bool *known) -> QStringList {
  if (known != nullptr) {
    *known = true;
  }
  if (!m_settings.useGit) {
    return {};
  }
  QString out;
  // -z: names as they are, not quoted when they hold a non-ASCII letter.
  // `pass git` exits 0 whatever git did: the output decides, and a git
  // that cannot say (no repository) prints nothing to it. -1 is a run that
  // did not finish: not started, killed, or stopped for printing more than
  // the Executor takes in. Its empty output does not mean "nothing".
  const int rc = storeGitRun(
      inRepository(repository, QStringList{QStringLiteral("status"),
                                           QStringLiteral("--porcelain"),
                                           QStringLiteral("-z")} +
                                   args),
      &out);
  if (rc < 0 && known != nullptr) {
    *known = false;
  }
  const QString place =
      repository.isEmpty() ? QString() : repository + QLatin1Char('/');
  QStringList entries;
  const QStringList fields = out.split(QChar(0), Qt::SkipEmptyParts);
  for (qsizetype i = 0; i < fields.size(); ++i) {
    const QString &field = fields.at(i);
    if (field.size() < 4 || field.at(2) != QLatin1Char(' ')) {
      continue;
    }
    entries << field.left(3) + place + field.mid(3);
    // A rename or copy, in the index or in the work tree (an intent-to-add
    // file), is followed by its old name.
    if (field.at(0) == QLatin1Char('R') || field.at(0) == QLatin1Char('C') ||
        field.at(1) == QLatin1Char('R') || field.at(1) == QLatin1Char('C')) {
      ++i;
    }
  }
  return entries;
}

auto RealPass::unrecorded(const QStringList &paths, bool ignored, bool *known)
    -> QStringList {
  if (known != nullptr) {
    *known = true;
  }
  if (paths.isEmpty()) {
    return {};
  }
  const QDir store(QDir::cleanPath(m_settings.passStore));
  // Each path in the repository pass commits it in: a folder may hold one
  // of its own, which the store's status does not look into.
  QMap<QString, QStringList> byRepository;
  for (const QString &path : paths) {
    const QString repository = repositoryOf(path);
    const QDir top(repository.isEmpty() ? store.path()
                                        : store.filePath(repository));
    byRepository[repository] << top.relativeFilePath(QDir::cleanPath(path));
  }
  QStringList entries;
  for (auto it = byRepository.cbegin(); it != byRepository.cend(); ++it) {
    QStringList args{QStringLiteral("--untracked-files=all")};
    if (ignored) {
      args << QStringLiteral("--ignored");
    }
    args << QStringLiteral("--");
    bool here = true;
    entries += statusEntries(args + it.value(), it.key(), &here);
    if (!here && known != nullptr) {
      *known = false;
    }
  }
  return entries;
}

namespace {
/**
 * @brief The untracked files among @p lines that a file manager writes by
 * itself in the folders it opens: Finder's `.DS_Store`, Explorer's
 * `Thumbs.db` and `desktop.ini`, Dolphin's `.directory`. A rule in a
 * .gitignore keeps those out; one Git already tracks it does not.
 * @param lines `git status --porcelain` entries.
 * @param paths Receives each such file's path, as the entry names it.
 * @return Each such name once, in that order.
 */
auto fileManagerFiles(const QStringList &lines, QStringList *paths)
    -> QStringList {
  QStringList found;
  for (const QString &name :
       {QStringLiteral(".DS_Store"), QStringLiteral("Thumbs.db"),
        QStringLiteral("desktop.ini"), QStringLiteral(".directory")}) {
    for (const QString &line : lines) {
      if (line.startsWith(QLatin1String("?? ")) &&
          QFileInfo(line.mid(3)).fileName() == name) {
        if (!found.contains(name)) {
          found << name;
        }
        *paths << line.mid(3);
      }
    }
  }
  return found;
}

/**
 * @brief Whether @p name is one pass writes: an entry or a recipient list.
 * @param name A file name.
 * @return true for `*.gpg`, `.gpg-id` and `.gpg-id.sig`.
 */
auto isStoreFileName(const QString &name) -> bool {
  return name.endsWith(QLatin1String(".gpg")) ||
         name == QLatin1String(".gpg-id") ||
         name == QLatin1String(".gpg-id.sig");
}

/// At most this many status lines are named in a message.
constexpr qsizetype kMaxNamedChanges = 10;

/**
 * @brief @p lines for a message: the first kMaxNamedChanges, and how many
 * more there are.
 * @param lines `git status --porcelain` lines.
 * @return One per line.
 */
auto namedChanges(const QStringList &lines) -> QString {
  QString named = lines.mid(0, kMaxNamedChanges).join(QLatin1Char('\n'));
  if (lines.size() > kMaxNamedChanges) {
    named += QLatin1Char('\n') +
             RealPass::tr("and %n more", nullptr,
                          static_cast<int>(lines.size() - kMaxNamedChanges));
  }
  return named;
}

/**
 * @brief The files of a move or copy that Git would no longer ignore where
 *        they land, as `old > new` lines.
 * @param moving The ignored files, where they are now.
 * @param landed The same files, where they land.
 * @param travelling Those of @p moving that a rule inside the folder
 *        ignores: the rule goes with them.
 * @param ignoredThere Those of @p landed that Git ignores there.
 * @return The exposed files, in the order of @p moving.
 */
auto exposedWhereLanded(const QStringList &moving, const QStringList &landed,
                        const QStringList &travelling,
                        const QStringList &ignoredThere) -> QStringList {
  QStringList exposed;
  for (qsizetype i = 0; i < landed.size(); ++i) {
    if (!travelling.contains(moving.at(i)) &&
        !ignoredThere.contains(landed.at(i))) {
      exposed << moving.at(i) + QStringLiteral(" > ") + landed.at(i);
    }
  }
  return exposed;
}
} // namespace

auto RealPass::refuseUnrecordedChanges(const QStringList &paths,
                                       const QStringList &committing) -> bool {
  bool known = true;
  QStringList changes = unrecorded(paths, false, &known);
  QStringList repositories;
  for (const QString &path : committing) {
    const QString repository = repositoryOf(path);
    if (!repositories.contains(repository)) {
      repositories << repository;
    }
  }
  // pass commits the whole index, not only what it staged: anything staged
  // elsewhere goes along.
  for (const QString &repository : std::as_const(repositories)) {
    bool here = true;
    const QStringList tracked = statusEntries(
        {QStringLiteral("--untracked-files=no")}, repository, &here);
    known = known && here;
    for (const QString &entry : tracked) {
      if (entry.at(0) != QLatin1Char(' ') && !changes.contains(entry)) {
        changes << entry;
      }
    }
  }
  if (!known) {
    // Not taken as "nothing": a status too long for the Executor (scan
    // ANT-2026-VQGRD45V) or a git that did not finish says nothing about
    // what pass would commit along. In the words the Executor already has,
    // under this check's title.
    const QString why =
        Executor::tr("%1 was stopped").arg(QStringLiteral("git status"));
    emit startingExecuteWrapper();
    emit critical(tr("Changes Git has not recorded"), why);
    emit processErrorExit(1, why);
    return true;
  }
  if (changes.isEmpty()) {
    return false;
  }
  QString why =
      tr("The folder holds changes Git has not recorded, and pass would "
         "commit and push them along with this one:\n\n%1\n\nCommit, "
         "remove or ignore them with Git first, then try again.")
          .arg(namedChanges(changes));
  // These come back in every folder the file manager opens: removing them
  // does not last, ignoring them once does, in the .gitignore of the
  // repository that reports them (a folder may hold one of its own).
  QStringList writtenAt;
  const QStringList written = fileManagerFiles(changes, &writtenAt);
  if (!written.isEmpty()) {
    const QDir store(QDir::cleanPath(m_settings.passStore));
    // Each .gitignore with the names its repository reports, alone: a
    // rule for a name that is not there could hide something else.
    QStringList ignoreFiles;
    QMap<QString, QStringList> namesFor;
    for (const QString &path : std::as_const(writtenAt)) {
      const QString repository = repositoryOf(store.filePath(path));
      const QString file = repository.isEmpty()
                               ? QStringLiteral(".gitignore")
                               : repository + QStringLiteral("/.gitignore");
      if (!ignoreFiles.contains(file)) {
        ignoreFiles << file;
      }
      const QString name = QFileInfo(path).fileName();
      if (!namesFor[file].contains(name)) {
        namesFor[file] << name;
      }
    }
    QStringList blocks;
    for (const QString &file : std::as_const(ignoreFiles)) {
      blocks << file + QStringLiteral(":\n") +
                    namesFor.value(file).join(QLatin1Char('\n'));
    }
    why += QStringLiteral("\n\n") +
           tr("The system writes %1 by itself, in folders a file manager "
              "opens (Finder on macOS, Explorer on Windows, Dolphin on "
              "KDE). Git leaves such files alone in every folder once each "
              ".gitignore in the store below holds its lines, committed:"
              "\n\n%2")
               .arg(written.join(QStringLiteral(", ")),
                    blocks.join(QStringLiteral("\n\n")));
  }
  // As the other refusals: the interface arms when an operation starts and
  // is released by processErrorExit(); a refusal starts nothing.
  emit startingExecuteWrapper();
  emit critical(tr("Changes Git has not recorded"), why);
  emit processErrorExit(1, why);
  return true;
}

void RealPass::reportUnrecordedStatusUnknown() {
  // Not taken as "all recorded": a status too long for the Executor (scan
  // ANT-2026-VQGRD45V) says nothing. In words that already exist, under the
  // title of the check before a commit.
  emit critical(
      tr("Changes Git has not recorded"),
      Executor::tr("%1 was stopped").arg(QStringLiteral("git status")));
}

void RealPass::reportUnrecorded(const QStringList &paths) {
  QStringList changes;
  bool known = true;
  const QStringList lines = unrecorded(paths, true, &known);
  if (!known) {
    reportUnrecordedStatusUnknown();
    return;
  }
  for (const QString &line : lines) {
    // What pass writes: entries and recipient lists. Other ignored files in
    // a folder are the user's own business.
    if (isStoreFileName(QFileInfo(line.mid(3)).fileName())) {
      changes << line;
    }
  }
  if (changes.isEmpty()) {
    return;
  }
  emit critical(tr("Saved, not committed"),
                tr("The change is in the store, but Git did not record it, "
                   "so it is not pushed, and a pull may overwrite it "
                   "(\"!!\" marks a file Git ignores):\n\n%1")
                    .arg(namedChanges(changes)));
}

void RealPass::reportUnrecordedRemoval(const QString &path) {
  QStringList changes;
  bool known = true;
  const QStringList lines = unrecorded({path}, false, &known);
  if (!known) {
    reportUnrecordedStatusUnknown();
    return;
  }
  for (const QString &line : lines) {
    // A removal git still has to hear of (" D"), or one it staged and did
    // not commit ("D "). What is left in a folder is not a removal.
    const bool removal =
        line.at(0) == QLatin1Char('D') || line.at(1) == QLatin1Char('D');
    if (removal && isStoreFileName(QFileInfo(line.mid(3)).fileName())) {
      changes << line;
    }
  }
  if (changes.isEmpty()) {
    return;
  }
  emit critical(tr("Deleted, not committed"),
                tr("This is gone from the store, but Git did not record "
                   "the removal, so it is not pushed, and a pull or a "
                   "teammate's copy still has it:\n\n%1")
                    .arg(namedChanges(changes)));
}

auto RealPass::refuseLinkInCopiedFolder(const QString &src) -> bool {
  QStringList folders{src};
  QString found;
  QString unreadable = Util::hasUnreadableName(src) ? src : QString();
  // Folder by folder, so each can be asked about names Qt leaves out.
  while (!folders.isEmpty() && found.isEmpty() && unreadable.isEmpty()) {
    QDirIterator it(folders.takeFirst(), QDir::AllEntries | QDir::Hidden |
                                             QDir::System |
                                             QDir::NoDotAndDotDot);
    while (it.hasNext()) {
      const QString path = it.next();
      if (Util::isLinkedFolder(path)) {
        found = path;
        break;
      }
      if (it.fileInfo().isDir()) {
        if (Util::hasUnreadableName(path)) {
          unreadable = path;
          break;
        }
        folders << path;
      }
    }
  }
  if (found.isEmpty() && unreadable.isEmpty()) {
    return false;
  }
  const QString why =
      found.isEmpty()
          ? tr("%1 holds a name QtPass cannot read, so it cannot tell "
               "whether copying the folder would copy something from outside "
               "the store. Nothing was copied.")
                .arg(QDir::toNativeSeparators(QDir::cleanPath(unreadable)))
          : tr("%1 is a symbolic link or junction. Copying the folder that "
               "holds it would, on some systems, copy what it points to into "
               "the store. Nothing was copied; remove the link first.")
                .arg(QDir::toNativeSeparators(QDir::cleanPath(found)));
  emit startingExecuteWrapper();
  emit critical(tr("Not copied"), why);
  emit processErrorExit(1, why);
  return true;
}

auto RealPass::refuseIgnoredThatMoves(const QString &src, const QString &dest)
    -> bool {
  if (!m_settings.useGit || !QFileInfo(src).isDir()) {
    return false;
  }
  const QDir store(QDir::cleanPath(m_settings.passStore));
  // pass moves a folder into an existing one, as mv does.
  const QString landing = QFileInfo(dest).isDir()
                              ? Util::joinPath(dest, QFileInfo(src).fileName())
                              : dest;
  // Each side in its own repository: where the files lie now, and the one
  // pass commits them in.
  const QString fromRepository = repositoryOf(src);
  const QString toRepository = repositoryOf(landing);
  const QString from =
      QDir(fromRepository.isEmpty() ? store.path()
                                    : store.filePath(fromRepository))
          .relativeFilePath(QDir::cleanPath(src));
  const QString to =
      QDir(toRepository.isEmpty() ? store.path() : store.filePath(toRepository))
          .relativeFilePath(QDir::cleanPath(landing));
  // ls-files names files relative to where git runs, where status names
  // them from the repository's root; both are that repository here.
  QString out;
  const int rc = storeGitRun(
      inRepository(fromRepository,
                   {QStringLiteral("ls-files"), QStringLiteral("-z"),
                    QStringLiteral("--others"), QStringLiteral("--ignored"),
                    QStringLiteral("--exclude-standard"), QStringLiteral("--"),
                    from}),
      &out);
  if (rc < 0) {
    // A listing that did not finish (one too long for the Executor, scan
    // ANT-2026-VQGRD45V) is not "nothing ignored": refused, in words that
    // already exist.
    const QString why =
        Executor::tr("%1 was stopped").arg(QStringLiteral("git ls-files"));
    emit startingExecuteWrapper();
    emit critical(tr("Ignored files would be committed"), why);
    emit processErrorExit(1, why);
    return true;
  }
  QStringList moving;
  QStringList landed;
  for (const QString &file : out.split(QChar(0), Qt::SkipEmptyParts)) {
    if (!file.startsWith(from + QLatin1Char('/')) ||
        isStoreFileName(QFileInfo(file).fileName())) {
      continue;
    }
    moving << file;
    landed << to + file.mid(from.size());
  }
  if (landed.isEmpty()) {
    return false;
  }
  // A rule in a .gitignore inside the folder goes with it, so what it
  // ignores stays ignored where it lands, and decides there: deeper rules
  // win. Into a folder that is already there, a rule waiting deeper in it
  // could undo that, so only the lookup there counts.
  const QStringList travelling =
      QFileInfo::exists(landing)
          ? QStringList()
          : ignoredByRulesWithin(fromRepository, from, moving);
  // A lookup that failed counts nothing as ignored: the move is refused.
  QStringList ignoredThere;
  if (!checkIgnore(toRepository, landed, false, &ignoredThere)) {
    ignoredThere.clear();
  }
  const QStringList exposed =
      exposedWhereLanded(moving, landed, travelling, ignoredThere);
  if (exposed.isEmpty()) {
    return false;
  }
  const QString why =
      tr("Git ignores these files only where they are now, and pass would "
         "commit and push them where they land:\n\n%1\n\nMove them out of "
         "the folder, or have Git ignore them there too, then try again.")
          .arg(namedChanges(exposed));
  emit startingExecuteWrapper();
  emit critical(tr("Ignored files would be committed"), why);
  emit processErrorExit(1, why);
  return true;
}

auto RealPass::ignoredByRulesWithin(const QString &repository,
                                    const QString &from,
                                    const QStringList &moving) -> QStringList {
  QStringList travelling;
  QStringList rules;
  if (checkIgnore(repository, moving, true, &rules)) {
    for (qsizetype i = 0; i + 3 < rules.size(); i += 4) {
      if (rules.at(i).startsWith(from + QLatin1Char('/'))) {
        travelling << rules.at(i + 3);
      }
    }
  }
  return travelling;
}

auto RealPass::checkIgnore(const QString &repository, const QStringList &paths,
                           bool verbose, QStringList *fields) -> bool {
  // check-ignore takes -z only with --stdin. Without
  // GIT_LITERAL_PATHSPECS (below) a name starting with ':' reads as
  // pathspec magic: "./" keeps every name a name. Git answers with the
  // name as given.
  const QString here = QStringLiteral("./");
  QString input;
  for (const QString &path : paths) {
    input += here + path + QChar(0);
  }
  QStringList args{QStringLiteral("check-ignore"), QStringLiteral("--stdin"),
                   QStringLiteral("-z")};
  if (verbose) {
    args << QStringLiteral("-v");
  }
  // check-ignore refuses every path under GIT_LITERAL_PATHSPECS, which
  // the store's environment sets; it takes its paths as names anyway.
  QProcessEnvironment environment = storeEnvironment();
  environment.remove(QStringLiteral("GIT_LITERAL_PATHSPECS"));
  QProcess lookup;
  lookup.setProcessEnvironment(environment);
  QString out;
  QString err;
  (void)Executor::executeBlocking(lookup, m_settings.passExecutable,
                                  QStringList{QStringLiteral("git")} +
                                      inRepository(repository, args),
                                  input, &out, &err);
  // pass git exits 0 whatever git did: a lookup that failed shows only on
  // stderr.
  if (!err.trimmed().isEmpty()) {
    return false;
  }
  *fields = out.split(QChar(0));
  if (!fields->isEmpty() && fields->constLast().isEmpty()) {
    fields->removeLast();
  }
  // The path is every field, or every fourth with -v.
  const qsizetype step = verbose ? 4 : 1;
  for (qsizetype i = step - 1; i < fields->size(); i += step) {
    if ((*fields)[i].startsWith(here)) {
      (*fields)[i].remove(0, here.size());
    }
  }
  return true;
}

void RealPass::Insert(QString file, QString newValue, bool overwrite) {
  if (refuseLinkedPath(file + ".gpg")) {
    return;
  }
  const QString entry =
      QDir::cleanPath(Util::joinPath(m_settings.passStore, file) + ".gpg");
  if (refuseLineBreakName(entry)) {
    return;
  }
  if (refuseUnverifiedList(entry)) {
    return;
  }
  if (refuseUnfinishedGitOperation() || refusePendingPull() ||
      refuseUnrecordedChanges({}, {entry})) {
    return;
  }
  // A line two key blocks hold may encrypt to either; last, so the
  // refusals above run no gpg.
  if (refuseKeyLinesHeldTwice(getRecipientList(entry, m_settings.passStore))) {
    return;
  }
  noteLists(entry);
  m_insertQueue.enqueue(entry);
  // Past every refusal: this insert is now queued and will report once.
  queueInsert(entry);
  QStringList args = {"insert", "-m"};
  if (overwrite) {
    args.append("-f");
  }
  // pass takes every name as one below the store root: an absolute one
  // would be saved under <store>/<the whole path>, for the root's list
  // rather than the one refuseUnverifiedList() checked.
  // A name that starts with a dash is still the entry, not an option.
  args.append(QStringLiteral("--"));
  args.append(passName(entry, true));
  executePass(PASS_INSERT, args, newValue);
}

void RealPass::onDequeuing(int id, bool completes) {
  if (id == PASS_INIT || id == PASS_MOVE || id == PASS_COPY) {
    // Leaves the queue with its command: a dropped one's scope must not
    // pair with the next completion.
    const QString scope =
        m_reencryptScopes.isEmpty() ? QString() : m_reencryptScopes.dequeue();
    if (!completes) {
      return;
    }
    m_reencryptPending.enqueue(scope);
    // pass exits 0 when it could not re-encrypt an entry (reencrypt_path
    // drops the temporary and carries on), so its exit code says nothing.
    // gpg's status lines do, in every locale: on stderr (fd 1 is the
    // `gpg -d | gpg -e` pipe), for this one process (Pass resets the
    // environment before each start), the last --status-fd winning over a
    // user's own; pass's own `--status-fd=1` for verifying a signed
    // .gpg-id comes later on its command line and still wins. WSLENV
    // already forwards PASSWORD_STORE_GPG_OPTS.
    QProcessEnvironment environment = exec.environment();
    const QString key = QStringLiteral("PASSWORD_STORE_GPG_OPTS");
    environment.insert(
        key,
        (environment.value(key) + QStringLiteral(" --status-fd 2")).trimmed());
    exec.setEnvironment(environment);
    return;
  }
  if (id == PASS_REMOVE) {
    // As a scope above: a dropped removal's path must not pair with the
    // next one's completion.
    if (!m_removeQueue.isEmpty()) {
      const QString removed = m_removeQueue.dequeue();
      if (completes) {
        m_removePending.enqueue(removed);
      }
    }
    return;
  }
  if (id != PASS_INSERT || m_insertQueue.isEmpty()) {
    return;
  }
  const QString target = m_insertQueue.dequeue();
  if (completes) {
    m_insertPending.enqueue({target, entryFingerprint(target)});
  }
}

auto RealPass::insertWritten(const QString &err) const -> bool {
  if (m_insertDone.target.isEmpty()) {
    return false;
  }
  // gpg broke off (a full disk, killed): pass says so, and what gpg left
  // at the entry's name, if anything, is no entry. The line is pass's own
  // (`die "Password encryption aborted."` after gpg in cmd_insert and
  // cmd_edit of password-store.sh), which pass does not translate.
  if (err.contains(QLatin1String("Password encryption aborted."))) {
    return false;
  }
  // pass writes the new ciphertext to the entry's name before it commits,
  // and an encryption never gives the same bytes twice (a fresh session
  // key), so an edited entry has changed as surely as a new one appeared.
  const QByteArray after = entryFingerprint(m_insertDone.target);
  return !after.isEmpty() && after != m_insertDone.before;
}

auto RealPass::entryFingerprint(const QString &path) -> QByteArray {
  QFile file;
  if (!Util::openRegularFile(path, file)) {
    return {};
  }
  // The size and the head only: this runs on the GUI thread before every
  // insert, and a co-writer could pad an entry to gigabytes. An encryption
  // never gives the same head twice, as the session key encrypted to each
  // recipient comes first and is fresh every time.
  constexpr qint64 kHeadBytes = qint64{64} * 1024;
  const QByteArray head = file.read(kHeadBytes);
  if (head.isEmpty() && file.size() > 0) {
    return {};
  }
  QCryptographicHash hash(QCryptographicHash::Sha256);
  hash.addData(QByteArray::number(file.size()) + '\n');
  hash.addData(head);
  return hash.result();
}

void RealPass::removeLinkedFolder(const QString &full) {
  if (!Util::removeTree(full)) {
    const QString why = tr("Could not remove the link %1.").arg(full);
    emit critical(tr("Delete failed"), why);
    emit processErrorExit(1, why);
    return;
  }
  if (m_settings.useGit) {
    // `pass git` exits 0 whatever git did, so ask by output whether git
    // knew the link (these quick lookups block; the commit is queued).
    const QString rel = QDir(m_settings.passStore).relativeFilePath(full);
    // With the store's environment (PASSWORD_STORE_DIR), as executePass.
    QString known;
    QString err;
    // The link is gone from disk either way. A failed lookup or rm leaves
    // git tracking it: say so rather than report a clean removal.
    bool recorded = Executor::executeBlocking(
                        exec.environment(), m_settings.passExecutable,
                        {"git", "ls-files", "--", rel}, &known, &err) == 0;
    if (recorded && !known.trimmed().isEmpty()) {
      recorded =
          Executor::executeBlocking(
              exec.environment(), m_settings.passExecutable,
              {"git", "rm", "-q", "--cached", "--", rel}, &known, &err) == 0;
      if (recorded) {
        // `pass git commit` is git's commit as it is: pass adds -S only
        // to the commits it makes itself, so ask as its git_commit() does.
        QString signs;
        const bool sign =
            Executor::executeBlocking(
                exec.environment(), m_settings.passExecutable,
                {"git", "config", "--bool", "--get", "pass.signcommits"},
                &signs, nullptr) == 0 &&
            signs.trimmed() == QLatin1String("true");
        QStringList commit{"git", "commit", "-q"};
        if (sign) {
          commit << "-S";
        }
        // Queued, as every other commit, so a signer or hook that waits
        // (a pinentry, an agent) does not freeze the window; finished()
        // judges it by what is left staged, since `pass git` exits 0
        // whatever git did.
        m_linkCommits.enqueue(
            {rel, m_settings.passExecutable, exec.environment()});
        executePass(GIT_COMMIT,
                    commit + QStringList{"-m",
                                         "Remove for " + rel + " using QtPass.",
                                         "--", rel});
        return;
      }
    }
    if (!recorded) {
      const QString why =
          tr("The link %1 was removed, but git could not record it: %2")
              .arg(rel, err.trimmed());
      emit critical(tr("Delete incomplete"), why);
      emit processErrorExit(1, why);
    }
  }
  // Nothing ran for pass to finish: the removal is done here, and the
  // store changed.
  emit finishedRemove(QString(), QString());
}

void RealPass::Remove(QString file, bool isDir) {
  // Nothing behind a link is the store's to delete.
  if (refuseLinkedPath(isDir ? file : file + ".gpg", LinkScope::ParentsOnly)) {
    return;
  }
  if (refuseUnfinishedGitOperation() || refusePendingPull()) {
    return;
  }
  // pass rm turns a folder into "<folder>/" and rm -rf then follows a link
  // and empties its target, so a linked folder is unlinked here and pass's
  // git is only asked to forget it. pass rm -f on a linked .gpg unlinks.
  const QString full = QDir::cleanPath(m_settings.passStore + file);
  if (isDir && Util::isLinkedFolder(full)) {
    removeLinkedFolder(full);
    return;
  }
  // An entry's file carries the suffix the tree leaves off.
  m_removeQueue.enqueue(isDir ? full : full + QStringLiteral(".gpg"));
  executePass(PASS_REMOVE, {"rm", (isDir ? "-rf" : "-f"), "--", file});
}

void RealPass::finished(int id, int exitCode, const QString &out,
                        const QString &err) {
  if (static_cast<PROCESS>(id) == GIT_COMMIT && !m_linkCommits.isEmpty()) {
    // Whatever the exit code (pass itself failing, or 0 whatever git
    // did), what is left staged decides.
    finishLinkCommit(m_linkCommits.dequeue(), out, err);
    return;
  }
  if (static_cast<PROCESS>(id) == PASS_INSERT) {
    // This completion's own insert, not whichever left the queue last.
    m_insertDone =
        m_insertPending.isEmpty() ? InsertRecord{} : m_insertPending.dequeue();
  }
  const auto pid = static_cast<PROCESS>(id);
  if (pid == PASS_INIT || pid == PASS_MOVE || pid == PASS_COPY) {
    finishRecipientRun(pid, exitCode, out, err);
    return;
  }
  if (pid == PASS_INSERT && exitCode == 0 && !m_insertDone.target.isEmpty()) {
    reportUnrecorded({m_insertDone.target});
  }
  if (pid == PASS_REMOVE && !m_removePending.isEmpty()) {
    const QString removed = m_removePending.dequeue();
    if (exitCode == 0) {
      reportUnrecordedRemoval(removed);
    }
  }
  if (pid == GIT_PULL && exitCode == 0 && pullLeftChanges()) {
    // As a push: pass exits 0 whatever git did. A conflict is told on
    // stdout, fetch progress on stderr: both are the error shown.
    Pass::finished(id, 1, out, pullReport(out, err));
    return;
  }
  if (pid == GIT_PUSH && exitCode == 0 &&
      (pushRejected(err) || pushLeftCommits())) {
    // pass ends with exit 0 whatever git did. Handed on as the failure it
    // is, so git's words are shown as an error and nothing that waits for
    // a push that went through runs.
    Pass::finished(id, 1, out, err);
    return;
  }
  Pass::finished(id, exitCode, out, err);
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

auto RealPass::pushLeftCommits() -> bool {
  QString out;
  if (!m_settings.useGit ||
      storeGitRun({QStringLiteral("rev-list"), QStringLiteral("--count"),
                   QStringLiteral("@{push}..HEAD")},
                  &out) != 0) {
    return false;
  }
  // Without a place to push to git prints only to stderr: no number.
  bool known = false;
  const int ahead = out.trimmed().toInt(&known);
  return known && ahead > 0;
}

/// Holds or releases the automatic push by how the run went, then hands
/// the completion on.
// pass takes a parent's list for a folder without one, and asks nothing: the
// record is what refuses that, so a list it wrote or moved belongs on it.
void RealPass::noteLists(const QString &path) {
  if (QString why; listSigner().enabled() &&
                   !noteListsAt({path}, m_settings.passStore, &why)) {
    qCWarning(lcQtPass) << "Recipient lists at" << path << "not noted:" << why;
  }
}

void RealPass::finishRecipientRun(PROCESS pid, int exitCode, const QString &out,
                                  const QString &err) {
  // Without a recorded scope (not queued through Init/Move/Copy), the
  // whole store: held as a whole, released by nothing short of it.
  const QString scope =
      m_reencryptPending.isEmpty() ? QString() : m_reencryptPending.dequeue();
  // Whatever the exit code: a list pass wrote or brought along before it
  // failed is there, and only what is there is noted.
  if (!scope.isEmpty()) {
    noteLists(scope);
  }
  // Counted by the Executor over the whole of stderr: err itself is
  // capped. Outside an emission of its own (a test driving finished())
  // there is no count, and err is all there is.
  const QHash<QString, qint64> status = exec.lastStatusCounts();
  if (exitCode == 0 && (status.isEmpty() ? reencryptFailed(out, err)
                                         : reencryptFailed(out, status))) {
    holdAutoPush(scope);
    sendDeferredPush();
    reportReencryptFailure(pid, out, err);
    return;
  }
  // A run that failed may have stopped after its commit (pass init commits
  // the new .gpg-id before re-encrypting; signing it may fail, the process
  // may be killed): held as well, until a clean init covers it. A move or
  // copy that failed before re-encrypting anything (the destination
  // exists, a mistyped name) changed no recipients: not held.
  // -1 is a run that did not finish (killed, or stopped for printing more
  // than the Executor takes in, which then drops all of its output): what
  // it re-encrypted is not known, so it is held too.
  if (exitCode != 0 && (pid == PASS_INIT || exitCode < 0 ||
                        out.contains(QLatin1String(": reencrypting to ")))) {
    holdAutoPush(scope);
  }
  // pass init re-encrypts everything under its folder: a clean run
  // releases the holds there. A move or copy covers only its entries.
  if (pid == PASS_INIT && exitCode == 0 && !scope.isEmpty()) {
    releaseAutoPush(scope);
  }
  if (exitCode == 0 && !scope.isEmpty()) {
    reportUnrecorded({scope});
  }
  sendDeferredPush();
  // The status lines are for this check, not for the output panel.
  Pass::finished(pid, exitCode, out, withoutStatusLines(err));
}

auto RealPass::reencryptFailed(const QString &out, const QString &err) -> bool {
  Executor::CappedOutput counter;
  counter.append(err.toUtf8());
  counter.take();
  return reencryptFailed(out, counter.statusCounts());
}

auto RealPass::reencryptFailed(const QString &out,
                               const QHash<QString, qint64> &status) -> bool {
  // pass's own line for each entry it re-encrypts ("name: reencrypting to
  // KEY..."), which it does not translate; one per line, counted once
  // even when the entry's own name holds the words.
  const QStringList outLines = out.split(QLatin1Char('\n'));
  const auto attempts = std::count_if(
      outLines.cbegin(), outLines.cend(), [](const QString &line) {
        return line.contains(QLatin1String(": reencrypting to "));
      });
  // A recipient gpg cannot encrypt to, or a decrypt that failed (no
  // secret key, pinentry cancelled, no smartcard): that entry was left as
  // it was. KEYEXPIRED and NO_SECKEY alone are not failures.
  for (const QLatin1String failure :
       {QLatin1String("INV_RECP"), QLatin1String("FAILURE"),
        QLatin1String("DECRYPTION_FAILED")}) {
    if (status.value(failure) > 0) {
      return true;
    }
  }
  // Without any status line the option did not reach gpg (a pass that does
  // not pass PASSWORD_STORE_GPG_OPTS on): nothing to judge by.
  return !status.isEmpty() &&
         status.value(QStringLiteral("END_ENCRYPTION")) < attempts;
}

void RealPass::reportReencryptFailure(PROCESS pid, const QString &out,
                                      const QString &err) {
  QStringList failures;
  for (QString line : err.split(QLatin1Char('\n'))) {
    line.remove(QLatin1Char('\r'));
    // Encrypt-side only: gpgErrorMessage() reads any FAILURE as a key that
    // cannot encrypt, wrong advice for a decrypt that failed (no secret
    // key, pinentry cancelled), whose reason gpg's own text gives.
    if (line.startsWith(QLatin1String("[GNUPG:] INV_RECP ")) ||
        line.startsWith(QLatin1String("[GNUPG:] FAILURE encrypt"))) {
      failures << line;
    }
  }
  const QString human = withoutStatusLines(err).trimmed();
  const QString reason = gpgErrorMessage(failures.join(QLatin1Char('\n')));
  QString body =
      tr("The recipients were changed, but some entries could not be "
         "re-encrypted for them: those are still encrypted to the previous "
         "recipients, who can still read them. With Git the change is "
         "committed locally and not pushed: QtPass does not push this store "
         "automatically until a re-encryption succeeds, and a push by hand "
         "sends it.");
  for (const QString &part : {reason, human}) {
    if (!part.isEmpty()) {
      body += QStringLiteral("\n\n") + part;
    }
  }
  // pass's "reencrypting to" lines and gpg's own text, for the output panel.
  emit finishedAnyWithPid(out, human, pid);
  emit critical(
      QCoreApplication::translate("ImitatePass", "Re-encryption failed"), body);
  // Not finishedInit/Move/Copy: that would push the store as it now is.
  emit processErrorExit(1, body);
}

void RealPass::finishLinkCommit(const LinkCommit &commit, const QString &out,
                                const QString &err) {
  // In the store the commit ran in, which a profile switch meanwhile does
  // not change.
  const QString &rel = commit.rel;
  QString staged;
  const bool committed =
      Executor::executeBlocking(
          commit.environment, commit.passExecutable,
          {"git", "diff", "--cached", "--name-only", "--", rel}, &staged,
          nullptr) == 0 &&
      staged.trimmed().isEmpty();
  if (committed) {
    // As Pass::finished() would: git's output (a hook's warning, say) for
    // the output panel, then the removal.
    emit finishedAnyWithPid(out, err, GIT_COMMIT);
    emit finishedRemove(out, err);
    return;
  }
  const QString why = tr("The link %1 was removed and git no longer tracks "
                         "it, but the commit failed: %2")
                          .arg(rel, err.trimmed());
  emit critical(tr("Delete incomplete"), why);
  emit processErrorExit(1, why);
  emit finishedRemove(QString(), QString());
}

void RealPass::Init(QString path, const QList<UserInfo> &users) {
  // A relative path names a folder in the store, as --path does for pass:
  // resolved once, so the checks below look where pass writes, not in the
  // working directory.
  const QString folder =
      QDir::cleanPath(Util::joinPath(m_settings.passStore, path));
  // pass init writes .gpg-id with a shell redirection and gpg writes the
  // signature with --output; both follow a link planted under those names.
  // --path is store-relative, or pass creates passStore/passStore/dir: the
  // store check hands it over as it judged it, so a store root reached
  // through a link and a folder spelled through its target agree (a lexical
  // relativeFilePath() made that ../../target/dir, which pass refuses).
  QString dirWithoutPassdir;
  const auto refusePlaced = [this](const QString &placed) {
    return refuseLinkedPath(placed, LinkScope::EntryAndParents,
                            PathSpelling::PlacedByCaller);
  };
  if (refusePlaced(folder) ||
      refusePlaced(folder + QStringLiteral("/.gpg-id")) ||
      refusePlaced(folder + QStringLiteral("/.gpg-id.sig")) ||
      refuseFolderOutsideStore(folder, &dirWithoutPassdir)) {
    return;
  }
  // pass init writes this folder's list and then re-encrypts everything
  // under it to each entry's nearest list, a deeper folder's own included:
  // those are checked as for a move. This folder's list is the one being
  // written, so it is neither verified nor missed. Walked in the store's
  // own spelling: a folder spelled through the target of a linked store
  // root is not under the store as named, and the lookup of each nearest
  // list would stop at once and miss the deeper ones.
  const QString inStore =
      QDir::cleanPath(Util::joinPath(m_settings.passStore, dirWithoutPassdir));
  if (refuseUnverifiedTree(inStore, true,
                           QDir(inStore).filePath(QStringLiteral(".gpg-id")))) {
    return;
  }
  if (refuseUnfinishedGitOperation() || refusePendingPull() ||
      refuseUnrecordedChanges({inStore}, {inStore})) {
    return;
  }
  // pass writes the list once `pass init` runs: under initIfUnchanged() it
  // must start now, with nothing queued before it, and the list is compared
  // as late as that allows.
  if (refuseBusyForExpectedList() || refuseChangedList()) {
    return;
  }
  QStringList args = {"init", "--path=" + dirWithoutPassdir};
  for (const UserInfo &user : users) {
    if (user.enabled) {
      args.append(user.key_id);
    }
  }
  // A line two key blocks hold may encrypt to either: the new list and every
  // list below that pass re-encrypts to, after the refusals above, so those
  // still run no gpg.
  if (refuseKeyLinesHeldTwice(
          enabledKeyLines(users) +
          listLinesUnder(inStore,
                         QDir(inStore).filePath(QStringLiteral(".gpg-id"))))) {
    return;
  }
  m_reencryptScopes.enqueue(inStore);
  executePass(PASS_INIT, args);
}

void RealPass::Move(const QString src, const QString dest, const bool force) {
  passMoveOrCopy(PASS_MOVE, QStringLiteral("mv"), src, dest, force);
}

void RealPass::Copy(const QString src, const QString dest, const bool force) {
  passMoveOrCopy(PASS_COPY, QStringLiteral("cp"), src, dest, force);
}

auto RealPass::passName(const QString &path, bool stripGpg) const -> QString {
  QString name =
      QDir(QDir::cleanPath(m_settings.passStore))
          .relativeFilePath(QDir::cleanPath(QDir(path).absolutePath()));
  if (stripGpg) {
    name.replace(Util::endsWithGpg(), "");
  }
  return name;
}

auto RealPass::passMoveTarget(const QString &src, const QString &dest) const
    -> PassMoveTarget {
  const QFileInfo srcInfo(src);
  const QFileInfo destInfo(dest);
  PassMoveTarget target;
  // A folder's name ends in a slash: without it pass takes an entry of the
  // same name beside the folder. pass appends .gpg to an entry itself.
  target.passSrc =
      srcInfo.isDir()
          ? passName(src, false) + QLatin1Char('/')
          : passName(src, srcInfo.isFile() &&
                              srcInfo.suffix() == QLatin1String("gpg"));
  // An entry named with .gpg would come out as "name.gpg.gpg"; the
  // destination usually does not exist yet. A folder keeps the name it is
  // given: pass appends nothing to it.
  target.passDest =
      passName(dest, !srcInfo.isDir() && !destInfo.isDir() &&
                         destInfo.suffix() == QLatin1String("gpg"));
  target.newPath = QDir::cleanPath(
      Util::joinPath(QDir::cleanPath(m_settings.passStore), target.passDest));
  // `[[ -d $old_path || -d $new_path ]] || new_path="${new_path}.gpg"`;
  // -d follows a link, as isDir() does.
  if (!srcInfo.isDir() && !QFileInfo(target.newPath).isDir()) {
    target.newPath += QLatin1String(".gpg");
  }
  target.written = QFileInfo(target.newPath).isDir()
                       ? Util::joinPath(target.newPath, srcInfo.fileName())
                       : target.newPath;
  return target;
}

void RealPass::passMoveOrCopy(PROCESS id, const QString &subcommand,
                              const QString &src, const QString &dest,
                              const bool force) {
  if (refuseLinkedPath(src)) {
    return;
  }
  // Everything below judges where pass puts the source, not dest as spelled
  // here: pass appends .gpg, or moves into a folder (or a link to one) of
  // the destination's name. Its folders count too: mv into a linked folder
  // moves out of the store, and cp writes through a link at the name.
  const PassMoveTarget target = passMoveTarget(src, dest);
  if (refuseLinkedPath(target.written)) {
    return;
  }

  // pass re-encrypts a moved or copied entry at its new place, and gpg
  // never returns from a FIFO named like one.
  const QFileInfo srcFileInfo(src);
  if (refuseSpecialEntry(srcFileInfo.exists() && !srcFileInfo.isFile() &&
                                 !srcFileInfo.isDir()
                             ? src
                             : QString())) {
    return;
  }

  const auto refuse = [this, id](const QString &why) {
    emit startingExecuteWrapper();
    emit critical(id == PASS_MOVE ? tr("Not moved") : tr("Not copied"), why);
    emit processErrorExit(1, why);
  };
  const QFileInfo newInfo(target.newPath);
  if (!QFileInfo(newInfo.path()).isDir()) {
    // pass makes the folders on the way (mkdir -p). One that was dropped
    // on and removed since would come back without its recipients list,
    // and what is moved would be encrypted for the list above it.
    refuse(tr("The folder %1 does not exist. Nothing was changed.")
               .arg(QDir::toNativeSeparators(newInfo.path())));
    return;
  }
  if (srcFileInfo.isDir() &&
      newInfo.fileName().endsWith(QLatin1String(".gpg"), Qt::CaseInsensitive)) {
    // pass finds what to re-encrypt by name (find -iname '*.gpg'), files
    // or not: it would take the folder for an entry, now and in every
    // later run over it, and report it as not re-encrypted.
    refuse(tr("pass takes a folder whose name ends in .gpg for an entry, "
              "and would report it as not re-encrypted. Nothing was "
              "changed; choose another name."));
    return;
  }
  if (stopsAtOccupiedTarget(id, src, srcFileInfo, dest, target.newPath,
                            force) ||
      refuseMoveOrCopyRisks(id, src, srcFileInfo, target)) {
    return;
  }

  QStringList args;
  args << subcommand;
  if (force) {
    args << "-f";
  }
  // A source or destination that begins with "-" is a path, not an option.
  args << "--";
  args << target.passSrc;
  args << target.passDest;
  m_reencryptScopes.enqueue(target.newPath);
  executePass(id, args);
}

auto RealPass::stopsAtOccupiedTarget(PROCESS id, const QString &src,
                                     const QFileInfo &srcFileInfo,
                                     const QString &dest,
                                     const QString &occupied, bool force)
    -> bool {
  // dest is the path the item is to have, and pass always forces when
  // called from QtPass: nothing that already lies at pass's destination is
  // written over, merged into or entered. Force is consent for the entry
  // named as dest only.
  if (!QFileInfo::exists(occupied)) {
    return false;
  }
  if (Util::sameObject(occupied, src)) {
    // The source itself. Renamed to its own name or dropped on its own
    // folder: nothing to do. Respelled in case only on a case-insensitive
    // file system: pass renames it.
    return occupied == QDir::cleanPath(QDir(src).absolutePath());
  }
  const bool folder = QFileInfo(occupied).isDir();
  if (!folder && force && srcFileInfo.isFile() &&
      occupied == QDir::cleanPath(QDir(dest).absolutePath())) {
    return false;
  }
  // A folder of that name, a link to one included: pass would put the
  // source inside it, under its own name, and re-encrypt all the folder
  // holds. It was asked for as a name, not as a place.
  const QString why =
      (folder ? tr("A folder named %1 already exists, and pass would put "
                   "this inside it. Nothing was changed; rename one of them "
                   "first.")
              : tr("%1 already exists, and pass would replace it. Nothing "
                   "was changed; rename one of them first."))
          .arg(QDir::toNativeSeparators(occupied));
  emit startingExecuteWrapper();
  emit critical(id == PASS_MOVE ? tr("Not moved") : tr("Not copied"), why);
  emit processErrorExit(1, why);
  return true;
}

auto RealPass::refuseMoveOrCopyRisks(PROCESS id, const QString &src,
                                     const QFileInfo &srcFileInfo,
                                     const PassMoveTarget &target) -> bool {
  // pass re-encrypts what it moves or copies to the destination's list, a
  // folder's entries also to the lists that go along with it, and, when it
  // writes into an existing folder, everything already in that folder too
  // (reencrypt_path on the whole destination).
  const bool intoFolder = QFileInfo(target.newPath).isDir();
  if (refuseUnverifiedList(target.written) ||
      (srcFileInfo.isDir() && refuseUnverifiedTree(src, true)) ||
      (intoFolder && refuseUnverifiedTree(target.newPath, false))) {
    return true;
  }
  // cp -r follows a link inside the folder on BSD and macOS.
  if (id == PASS_COPY && srcFileInfo.isDir() && refuseLinkInCopiedFolder(src)) {
    return true;
  }
  // pass stages what it moved or copied with `git add` on the new path,
  // and a folder brings whatever lies in it along. It commits there, and a
  // move commits the removal where the original was as well.
  const QStringList committing = id == PASS_MOVE
                                     ? QStringList{src, target.newPath}
                                     : QStringList{target.newPath};
  if (refuseUnfinishedGitOperation() || refusePendingPull() ||
      refuseUnrecordedChanges({src, target.newPath}, committing) ||
      refuseIgnoredThatMoves(src, target.newPath)) {
    return true;
  }
  // A line two key blocks hold may encrypt to either: every list pass
  // re-encrypts to here, last, so the refusals above run no gpg.
  return refuseKeyLinesHeldTwice(
      linesPassEncryptsTo(src, target, srcFileInfo.isDir(), intoFolder));
}

auto RealPass::linesPassEncryptsTo(const QString &src,
                                   const PassMoveTarget &target, bool srcIsDir,
                                   bool intoFolder) -> QStringList {
  QStringList lines = getRecipientList(target.written, m_settings.passStore);
  if (srcIsDir) {
    lines << listLinesUnder(src, QString());
  }
  if (intoFolder) {
    lines << listLinesUnder(target.newPath, QString());
  }
  return lines;
}

// Not `pass grep` (find -L follows links out of the store): the native
// search walks real files only (Util::regularFilesUnder), so it needs gpg.
void RealPass::Grep(QString pattern, bool caseInsensitive) {
  if (m_settings.gpgExecutable.isEmpty()) {
    emit statusMsg(tr("Search needs the GPG executable to be configured."),
                   5000);
    emit finishedGrep({});
    return;
  }
  m_grep.search(pattern, caseInsensitive, m_settings.gpgExecutable,
                m_settings.passStore, exec.environment());
}

void RealPass::executePass(PROCESS id, const QStringList &args, QString input,
                           bool readStdout, bool readStderr) {
  executeWrapper(id, m_settings.passExecutable, args, std::move(input),
                 readStdout, readStderr);
}
