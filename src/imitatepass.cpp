// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements ImitatePass: the gpg and git command sequences behind each
 * operation, the transactions that group them, and the re-encryption worker
 * thread.
 */
#include "imitatepass.h"
#include "entryrecord.h"
#include "executor.h"
#include "gpgidgeneration.h"
#include "passbackendfactory.h"
#include "pathvalidator.h"
#include "util.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QLocale>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QThread>
#include <QTimer>
#include <algorithm>
#include <utility>

#include "qtpasslogging.h"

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
using Enums::PASS_REMOVE;
using Enums::PASS_SHOW;
using Enums::PROCESS_COUNT;

ImitatePass::ImitatePass() : m_grep(this) {
  connect(&m_grep, &NativeGrep::finished, this, &ImitatePass::finishedGrep);
}

ImitatePass::~ImitatePass() {
  // Grep workers wind down meanwhile; m_grep's destructor waits for them.
  m_grep.cancel();
  // The re-encryption worker calls members, so join it with no timeout; it
  // ends its own blocked process on the flag (see execBlocking()).
  if (m_reencryptThread && m_reencryptThread->isRunning()) {
    m_reencryptCancel.store(true);
    m_reencryptThread->wait();
  }
}

// The helpers are shared by the owning thread and the worker; thread affinity
// tells them apart. Only the worker touches its QProcess, so a cancel can
// never hit an exited process or a reused pid.
auto ImitatePass::prepareBlocking(QProcess &process)
    -> const std::atomic_bool * {
  // In the store's environment: the git ceiling QtPass's own does not
  // carry.
  if (QThread::currentThread() == thread()) {
    process.setProcessEnvironment(storeEnvironment());
    return nullptr;
  }
  process.setProcessEnvironment(withCurrentGitPin(m_reencryptEnv));
  return &m_reencryptCancel;
}

auto ImitatePass::execBlocking(const QString &app, const QStringList &args,
                               const QString &input, QString *process_out,
                               QString *process_err) -> int {
  QProcess process;
  const std::atomic_bool *cancel = prepareBlocking(process);
  return Executor::executeBlocking(process, app, args, input, process_out,
                                   process_err, cancel);
}

auto ImitatePass::execBlockingRaw(const QString &app, const QStringList &args,
                                  const QByteArray &input,
                                  QByteArray *process_out) -> int {
  QProcess process;
  const std::atomic_bool *cancel = prepareBlocking(process);
  return Executor::executeBlockingRaw(process, app, args, input, process_out,
                                      nullptr, cancel);
}

auto ImitatePass::execBlocking(const QString &app, const QStringList &args,
                               QString *process_out, QString *process_err)
    -> int {
  return execBlocking(app, args, QString(), process_out, process_err);
}

auto ImitatePass::translatePathForWsl(const QString &path,
                                      const QString &exe) const -> QString {
  return Executor::translatePathForWsl(path, exe);
}

auto ImitatePass::storeGit(const QStringList &args, QString *out) -> bool {
  if (!m_settings.useGit || m_settings.gitExecutable.isEmpty()) {
    return false;
  }
  // -C the store: executeBlocking sets no working directory, so git would
  // otherwise run in QtPass's launch directory.
  const QString store = pgit(m_settings.passStore);
  return execBlocking(m_settings.gitExecutable,
                      QStringList{QStringLiteral("-C"), store} + args, out,
                      nullptr) == 0;
}

auto ImitatePass::pgit(const QString &path) const -> QString {
  return translatePathForWsl(path, m_settings.gitExecutable);
}

auto ImitatePass::pgpg(const QString &path) const -> QString {
  return translatePathForWsl(path, m_settings.gpgExecutable);
}

void ImitatePass::GitInit() {
  executeGit(GIT_INIT, {"init", pgit(m_settings.passStore)});
}

void ImitatePass::GitPull() {
  if (gitReady()) {
    executeGit(GIT_PULL, {"pull"});
  }
}

// Blocks until git finishes.
void ImitatePass::GitPull_b(int timeoutMs) {
  if (!gitReady())
    return;
  // -C the store: executeBlocking sets no working directory, so without it
  // git would run in QtPass's launch directory and pull an unrelated
  // repository, or fail with "not a git repository".
  QString err;
  QProcess process;
  const std::atomic_bool *cancel = prepareBlocking(process);
  QElapsedTimer timer;
  timer.start();
  const int rc =
      Executor::executeBlocking(process, m_settings.gitExecutable,
                                {"-C", pgit(m_settings.passStore), "pull"},
                                QString(), nullptr, &err, cancel, timeoutMs);
  if (rc != 0 && timer.elapsed() >= timeoutMs) {
    emit statusMsg(pullTimedOut(timeoutMs), 5000);
  } else if (rc != 0) {
    emit statusMsg(tr("Git pull failed: %1").arg(err.trimmed()), 5000);
  }
}

void ImitatePass::GitPush() {
  // Now it would send the new .gpg-id with entries still encrypted to the
  // previous recipients, a key just removed among them, also when the run
  // then fails, and push a clean run twice. The same for a move whose
  // re-encryption is not decided yet, or waits for the run in flight.
  if ((m_reencryptActive && !m_reencryptPushing) || !m_pendingMoves.isEmpty() ||
      !m_movedToReencrypt.isEmpty()) {
    m_pushAfterReencrypt = true;
    m_deferredPushByHand = m_deferredPushByHand || !pushIsAutomatic();
    return;
  }
  if (gitReady()) {
    executeGit(GIT_PUSH, {"push"});
  }
}

void ImitatePass::sendDeferredPush() {
  if (!m_pushAfterReencrypt || m_reencryptActive || !m_pendingMoves.isEmpty() ||
      !m_movedToReencrypt.isEmpty()) {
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
  GitPush();
}

void ImitatePass::startMovedReencrypts() {
  // A run refused at its start (reencryptPath() said why) leaves the next.
  while (!m_reencryptActive && !m_movedToReencrypt.isEmpty()) {
    const MovedReencrypt moved = m_movedToReencrypt.takeFirst();
    const QString scope = moved.scope;
    // An entry the user moved is re-encrypted whatever it was encrypted to. A
    // folder is not taken whole: someone who can push may have put a copy of
    // an entry they cannot read in it, in a hidden folder even. Only whom the
    // move adds gains its entries without a question. Either way the list it
    // came from tells who still reads an entry left as it is.
    if (!moved.folder) {
      m_reencryptTrusted = {
          {scope, {moved.entries.value(scope), moved.toRecipients}}};
    }
    m_moved = moved;
    reencryptPath(scope);
    if (!m_reencryptActive) {
      m_reencryptTrusted.clear();
      m_moved.reset();
      // What moved is still encrypted for the recipients it came from: the
      // automatic push after the move waits, as after a run that did not
      // finish. A push by hand still goes.
      holdAutoPush(scope);
    }
  }
  sendDeferredPush();
}

void ImitatePass::Show(QString file) {
  if (refuseLinkedPath(file + ".gpg")) {
    return;
  }
  queueShow(file);
  file = m_settings.passStore + file + ".gpg";
  QStringList args = {"-d",      "--quiet",    "--yes", "--no-encrypt-to",
                      "--batch", "--use-agent"};
  args << maxOutputArgs() << QStringLiteral("--") << pgpg(file);
  executeGpg(PASS_SHOW, args);
}

namespace {

/// Cap on the entries listed in one aggregated re-encryption dialog.
constexpr int kReencryptMaxListedFailures = 15;

/**
 * @brief The arguments of every gpg encrypt call: @p leading, then encrypt
 * to exactly @p recipients from stdin into @p output. --no-encrypt-to keeps
 * an `encrypt-to` line in the user's gpg.conf from adding a recipient the
 * (possibly signed) .gpg-id does not list; --compress-algo=none mirrors
 * pass(1). --no-textmode keeps a `textmode` line from storing the entry as
 * text, which a decrypt hands back without its carriage returns: the entry
 * is stored as the bytes given.
 */
/// Stands for a recipient no key ID names: one gpg encrypted to without
/// saying whom, or whoever left a list gpg can no longer encrypt to.
constexpr QLatin1StringView kUnknownReader("?");

auto encryptArgs(QStringList leading, const QString &output,
                 const QStringList &recipients) -> QStringList {
  leading << "-eq" << "--compress-algo=none" << "--no-encrypt-to"
          << "--no-textmode" << "--output" << output;
  for (const QString &recipient : recipients) {
    // A bare address as gpg's exact form, not a pattern.
    leading << "-r" << Pass::exactRecipientArg(recipient);
  }
  leading << "-";
  return leading;
}

} // namespace

auto ImitatePass::recipientsForEntry(const QString &file,
                                     QStringList *recipients) -> bool {
  recipients->clear();
  if (refuseSkippedGpgId(file, gpgIdSigner().enabled())) {
    return false;
  }
  QString why;
  if (!loadVerifiedRecipients(Pass::getGpgIdPath(file, m_settings.passStore),
                              recipients, &why)) {
    emit critical(tr("Check .gpg-id file signature!"), why);
    return false;
  }
  if (recipients->isEmpty()) {
    emit critical(tr("Can not edit"),
                  tr("Could not read encryption key to use, .gpg-id "
                     "file missing or invalid."));
    return false;
  }
  return true;
}

/**
 * @brief The keys @p fprs as a question names them, sorted.
 *
 * With each key's ID: two keys can carry the same name, and a list that
 * swapped one for the other while the question was open must not read as
 * unchanged.
 * @param fprs Fingerprints of the keys.
 * @param names Each key's name by fingerprint, where known.
 * @return "name (key ID)", or the key ID alone for a key without a name.
 */
static auto readerNames(const QSet<QString> &fprs,
                        const QHash<QString, QString> &names) -> QStringList {
  QStringList who;
  for (const QString &fpr : fprs) {
    who << (names.contains(fpr)
                ? QStringLiteral("%1 (%2)").arg(names.value(fpr), fpr.right(16))
                : fpr.right(16));
  }
  who.sort();
  return who;
}

auto ImitatePass::readersAnEditWouldAdd(const QString &file) -> EditReaders {
  // The path Insert() writes, read as decryptEntry() reads it; anything
  // that cannot be told is left to Insert() to refuse or carry out.
  const QString path =
      QDir::cleanPath(Util::joinPath(m_settings.passStore, file) + ".gpg");
  const QFileInfo entry(path);
  if (!entry.isFile() || entry.isSymLink()) {
    return {};
  }
  const QString gpgIdPath = Pass::getGpgIdPath(path, m_settings.passStore);
  QStringList recipients;
  QString why;
  if (!loadVerifiedRecipients(gpgIdPath, &recipients, &why) ||
      recipients.isEmpty()) {
    return {};
  }
  QHash<QString, QString> primaries;
  QHash<QString, QString> names;
  const std::optional<QSet<QString>> now =
      keysEncryptedTo(recipients, primaries, names);
  if (!now || now->contains(kUnknownReader)) {
    return {};
  }
  // The entry's recipient IDs are written by whoever can push. With signed
  // lists, an entry whose folder takes a parent's list, at a path this
  // device never saved, may be a folder renamed past its own list with an
  // ID added for the attacker: asked about whatever its IDs say.
  const bool inherited =
      QDir::cleanPath(gpgIdPath) !=
      QDir::cleanPath(QDir(entry.absolutePath()).filePath(".gpg-id"));
  // Never seeded here: what the check finds may be the pusher's renamed
  // folder. A store not seeded yet knows nothing, so it asks.
  if (gpgIdSigner().enabled() && inherited && !EntryRecord::known(path)) {
    return {readerNames(*now, names), true};
  }
  const QStringList ids = getKeysFromFile(path);
  if (ids.isEmpty()) {
    return {};
  }
  const bool hidden =
      std::all_of(ids.cbegin(), ids.cend(), [](const QString &id) {
        return id == QLatin1String("0000000000000000");
      });
  if (hidden) {
    return {{tr("anyone on the list: the entry's recipients cannot be told")},
            false};
  }
  QSet<QString> gaining = *now;
  gaining.subtract(primaryKeysOf(ids, primaries, names));
  return {readerNames(gaining, names), false};
}

auto ImitatePass::readersANewEntryWouldGet(const QString &file) -> QStringList {
  if (!gpgIdSigner().enabled()) {
    return {};
  }
  const QString path =
      QDir::cleanPath(Util::joinPath(m_settings.passStore, file) + ".gpg");
  const QFileInfo entry(path);
  if (entry.exists() || entry.isSymLink()) {
    return {};
  }
  if (!inUnseenFolder(path)) {
    return {};
  }
  const QString gpgIdPath = Pass::getGpgIdPath(path, m_settings.passStore);
  QStringList recipients;
  QString why;
  if (!loadVerifiedRecipients(gpgIdPath, &recipients, &why) ||
      recipients.isEmpty()) {
    return {};
  }
  QHash<QString, QString> primaries;
  QHash<QString, QString> names;
  const std::optional<QSet<QString>> now =
      keysEncryptedTo(recipients, primaries, names);
  if (!now || now->contains(kUnknownReader)) {
    return {};
  }
  return readerNames(*now, names);
}

auto ImitatePass::inUnseenFolder(const QString &path,
                                 const EntryRecord::Snapshot &moved) const
    -> bool {
  const auto under = [](const QString &file, const QString &folder) {
    return file.startsWith(folder + QLatin1Char('/'));
  };
  const QString listFolder = QDir::cleanPath(
      QFileInfo(Pass::getGpgIdPath(path, m_settings.passStore)).path());
  // The folders between the entry and the list it takes. One that holds
  // entries (in it or below it), none of them saved here or there when the
  // store was first opened, appeared under its name since: a folder renamed
  // past its own list moves every entry to a path this device never saw. A
  // folder of no entries (one just made for this entry) says nothing.
  for (QString folder = QDir::cleanPath(QFileInfo(path).absolutePath());
       folder != listFolder && folder.startsWith(listFolder + QLatin1Char('/'));
       folder = QDir::cleanPath(QFileInfo(folder).path())) {
    // Everything below it counts: a folder of folders (team/service/...)
    // holds no entry directly. Dot-named entries too; links are left out.
    QStringList held = Util::regularFilesUnder(
        folder, {QStringLiteral("*.gpg")}, nullptr, Util::HiddenEntries::Files);
    held.removeIf(
        [&](const QString &file) { return file == path || under(file, path); });
    if (!held.isEmpty() && !under(moved.path, folder) &&
        !EntryRecord::anyKnown(held)) {
      return true;
    }
  }
  return false;
}

void ImitatePass::Insert(QString file, QString newValue, bool overwrite) {
  // The dialog names a new entry relative to the store; gpg used to resolve
  // that in its working directory. Everything below works on the one path.
  file = QDir::cleanPath(Util::joinPath(m_settings.passStore, file) + ".gpg");
  if (refuseLinkedPath(file)) {
    return;
  }
  if (refuseUnfinishedGitOperation()) {
    return;
  }
  // gpg used to refuse an existing output without --yes; it writes
  // elsewhere now, so the check is ours here, and again at the rename.
  const QFileInfo target(file);
  if (!overwrite && (target.exists() || target.isSymLink())) {
    emit critical(tr("Cannot add"), tr("%1 already exists.").arg(file));
    return;
  }
  QStringList recipients;
  if (!recipientsForEntry(file, &recipients)) {
    return;
  }
  // gpg never opens a store path for output: a co-writer could make it a link
  // after refuseLinkedPath(). gpg writes into a 0700 directory of our own and
  // placeEncryptedFile() brings the bytes in via an open handle and a rename.
  auto scratch = std::make_shared<QTemporaryDir>();
  if (!scratch->isValid()) {
    emit critical(tr("Cannot write"),
                  tr("Cannot create a temporary directory: %1")
                      .arg(scratch->errorString()));
    return;
  }
  // A line two key blocks hold may encrypt to either. Asked last, so a
  // refusal for anything else runs no gpg.
  if (refuseKeyLinesHeldTwice(recipients)) {
    return;
  }
  const QString output = scratch->filePath(QStringLiteral("entry.gpg"));
  TransactionHelper trans(&m_transaction, PASS_INSERT);
  const QStringList args =
      encryptArgs({"--batch", "--status-fd", "2"}, pgpg(output), recipients);
  m_pendingInserts.enqueue({std::move(scratch), output, file, overwrite});
  // Past every refusal: this insert is now queued and will report once.
  queueInsert(file);
  executeGpg(PASS_INSERT, args, newValue);
  if (!gitReady()) {
    return;
  }
  // -f so the store's own .gitignore (a tracked file any co-writer of a
  // shared store can push) cannot keep an entry untracked. An ignored,
  // uncommitted entry is expendable to Git: a later pull that needs its path
  // deletes it, and the typed secret is then in no file and no commit. Edits
  // are staged too: an entry left ignored and untracked by an older version
  // would otherwise fail the commit below. On a tracked path the add is a
  // no-op.
  executeGit(GIT_ADD, {"add", "-f", "--", pgit(file)});
  gitCommit(file, QString(overwrite ? "Edit" : "Add") + " for " +
                      commitName(file) + " using QtPass.");
}

auto ImitatePass::commitArgs() -> QStringList {
  // As pass's git_commit(): -S when the store (or the user's git config)
  // sets pass.signcommits. A commit that cannot be signed then fails, as
  // with pass, rather than going in unsigned.
  QString out;
  const bool sign = execBlocking(m_settings.gitExecutable,
                                 {"-C", pgit(m_settings.passStore), "config",
                                  "--bool", "--get", "pass.signcommits"},
                                 &out) == 0 &&
                    out.trimmed() == QLatin1String("true");
  return sign ? QStringList{"commit", "-S"} : QStringList{"commit"};
}

void ImitatePass::gitCommit(const QString &file, const QString &msg) {
  gitCommit(QStringList{file}, msg);
}

void ImitatePass::gitCommit(const QStringList &files, const QString &msg) {
  QStringList args = commitArgs() + QStringList{"-m", msg, "--"};
  for (const QString &file : files) {
    args << pgit(file);
  }
  executeGit(GIT_COMMIT, args);
}

void ImitatePass::Remove(QString file, bool isDir) {
  // No trailing separator: "link/" makes git look for what is behind the
  // link ("pathspec did not match") and rm follow it.
  file = QDir::cleanPath(m_settings.passStore + file);
  if (!isDir) {
    file += ".gpg";
  }
  // A link itself may go; anything behind one is not the store's to delete.
  if (refuseLinkedPath(file, LinkScope::ParentsOnly)) {
    return;
  }
  if (refuseUnfinishedGitOperation() || refusePendingPull() ||
      refuseWhileMoving(file, tr("Delete failed"))) {
    return;
  }
  // As in Move(): no message box inside the transaction, so it holds only
  // the Git commands.
  const QString path = commitName(file);
  if (Util::isLinkedFolder(file)) {
    // Unlink it here, never through a recursive rm: the link goes, what it
    // points to stays. Git then only has to forget it, if it knew it.
    if (!Util::removeTree(file)) {
      emit critical(tr("Delete failed"),
                    tr("Could not remove the link %1.").arg(file));
      return;
    }
    // Only when git knew it: a commit matching nothing (a link never
    // committed) exits 1 and reads as a failed removal. ls-files reads the
    // index, so it still answers now that the link is gone.
    if (gitReady() && gitTracks(file)) {
      // Nothing behind a link is on the record; one for every PASS_REMOVE.
      m_pendingRemovals.enqueue({});
      TransactionHelper trans(&m_transaction, PASS_REMOVE);
      executeGit(GIT_RM, {"rm", "-q", "--cached", "--", pgit(file)});
      gitCommit(file, "Remove for " + path + " using QtPass.");
    }
    return;
  }
  // A folder Git holds nothing of (just made and still empty, or with only
  // files that were never committed): git rm fails on the pathspec and
  // leaves it, so it is removed as without Git, and there is no commit to
  // make. An entry is left to git rm either way: its error names the file.
  // Only on git's own word: a probe that failed (a damaged or locked index)
  // says nothing, and the folder then goes to git rm, which reports it.
  const bool unknownToGit = isDir && gitReady() && gitTracksNothingAt(file);
  // Saved here, until it is gone: what someone pushes back under the name
  // afterwards is not.
  const EntryRecord::Snapshot known = EntryRecord::snapshot(file);
  if (gitReady() && !unknownToGit) {
    m_pendingRemovals.enqueue(known);
    TransactionHelper trans(&m_transaction, PASS_REMOVE);
    executeGit(GIT_RM, {"rm", (isDir ? "-rf" : "-f"), "--", pgit(file)});
    gitCommit(file, "Remove for " + path + " using QtPass.");
  } else {
    // Without Git nothing else reports a failure: git rm would print its own.
    if (isDir) {
      // Never QDir::removeRecursively(): it follows a junction inside the
      // folder and empties whatever that points to.
      if (!Util::removeTree(file)) {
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
    EntryRecord::settle(known, {}, false);
  }
}

auto ImitatePass::gpgIdSigner() -> GpgIdSigner {
  GpgIdSigner signer{m_settings.gpgExecutable,
                     GpgIdSigner::keysFromSetting(m_settings.passSigningKey),
                     [this](const QString &app, const QStringList &args,
                            const QString &input, QString *out, QString *err) {
                       return execBlocking(app, args, input, out, err);
                     }};
  signer.setStoreRoot(m_settings.passStore);
  return signer;
}

auto ImitatePass::addGenerationHeader(const QString &gpgIdFile,
                                      const GpgIdSigner &signer,
                                      QByteArray *contents) -> bool {
  const std::optional<QString> folder =
      GpgIdGeneration::folderOf(gpgIdFile, m_settings.passStore);
  if (!folder) {
    emit critical(tr("Cannot update"),
                  tr("%1 is not inside the password store, or a folder "
                     "name on the way holds a line break or another control "
                     "character, which a signed list cannot record.")
                      .arg(gpgIdFile));
    return false;
  }
  // The list on disk counts only if it is this folder's own, verified list:
  // a signature vouches for the bytes, the folder line for the place.
  std::optional<qint64> verifiedOnDisk;
  std::optional<QString> storeOnDisk;
  QByteArray current;
  if (signer.verifyFile(gpgIdFile, &current)) {
    const auto header = GpgIdGeneration::parse(current);
    if (header && (!header->folder || *header->folder == *folder)) {
      verifiedOnDisk = header->generation;
      // The store's id comes only from a list this store accepts. A refused
      // one (a rollback, a conflict) may be another store's, signed with
      // the same key and copied in: taking its id over would make the list
      // saved now one of that store too. Its generation still counts, so the
      // next one is above it. Without the record, which it is cannot be
      // told: a store id made up now could split the store from devices
      // that know its own.
      QString unavailable;
      const GpgIdGeneration::Verdict verdict = GpgIdGeneration::accept(
          gpgIdFile, current, m_settings.passStore, &unavailable);
      if (verdict == GpgIdGeneration::Verdict::RecordUnavailable) {
        emit critical(tr("Cannot update"), unavailable);
        return false;
      }
      if (verdict == GpgIdGeneration::Verdict::Accepted) {
        storeOnDisk = header->store;
      }
    }
  }
  QString why;
  // The store's id: the one this device knows, else the one this store's
  // lists already carry (#2050).
  const std::optional<QString> store =
      GpgIdGeneration::storeIdFor(m_settings.passStore, storeOnDisk, &why);
  if (!store) {
    emit critical(tr("Cannot update"), why);
    return false;
  }
  const std::optional<qint64> generation =
      GpgIdGeneration::reserveNext(gpgIdFile, verifiedOnDisk, &why);
  if (!generation) {
    emit critical(tr("Cannot update"), why);
    return false;
  }
  *contents =
      GpgIdGeneration::withHeader(*generation, *folder, *contents, *store);
  return true;
}

auto ImitatePass::writeGpgIdFile(const QString &gpgIdFile,
                                 const QList<UserInfo> &users,
                                 QByteArray *written) -> bool {
  QByteArray contents;
  bool secret_selected = false;
  for (const UserInfo &user : users) {
    if (user.enabled) {
      contents += (user.key_id + "\n").toUtf8();
      secret_selected |= user.have_secret;
    }
  }
  // Without a signing key the plain list stays (GpgIdGeneration).
  const GpgIdSigner signer = gpgIdSigner();
  if (signer.enabled() && !addGenerationHeader(gpgIdFile, signer, &contents)) {
    return false;
  }
  // Whole or not at all, owner-only (it names the store's keys); a link
  // planted since Init's check is replaced, not written through.
  QString writeError;
  if (!Util::writeFileReplacing(gpgIdFile, contents, true, &writeError)) {
    emit critical(tr("Cannot update"), writeError);
    return false;
  }
  if (written != nullptr) {
    *written = contents;
  }
  if (signer.enabled()) {
    // From now on these bytes are this generation. The list is signed either
    // way (unsigned is refused everywhere); if the record could not take them
    // (another writer, record busy), the user is told to save once more.
    QString why;
    if (!GpgIdGeneration::recordWritten(gpgIdFile, contents, &why)) {
      qCWarning(lcQtPass) << "Could not record the written .gpg-id:" << why;
      emit critical(
          tr("Recipient list written, but not recorded"),
          tr("%1 Save the recipients once more to get through.").arg(why));
    }
  }
  if (!secret_selected) {
    emit critical(
        tr("Check selected users!"),
        tr("None of the selected keys have a secret key available.\n"
           "You will not be able to decrypt any newly added passwords!"));
  }
  return true;
}

auto ImitatePass::signGpgIdFile(const QString &gpgIdFile,
                                const QByteArray &contents) -> bool {
  const GpgIdSigner signer = gpgIdSigner();
  QString why;
  if (!signer.sign(gpgIdFile, contents, &why)) {
    emit critical(
        tr("GPG signing failed!"),
        why.trimmed().isEmpty()
            ? tr("Failed to sign %1.").arg(gpgIdFile)
            : tr("Failed to sign %1: %2").arg(gpgIdFile, why.trimmed()));
    return false;
  }
  QByteArray signedBytes;
  if (!signer.verifyFile(gpgIdFile, &signedBytes)) {
    emit critical(tr("Check .gpg-id file signature!"),
                  tr("Signature for %1 is invalid.").arg(gpgIdFile));
    return false;
  }
  return true;
}

// Synchronous on purpose: queued on the async executor, the add/commit raced
// reencryptPath()'s blocking backup commit for index.lock and either left the
// .gpg-id untracked or found nothing to commit.
auto ImitatePass::gitAddGpgId(const QString &gpgIdFile,
                              const QString &gpgIdSigFile, QString *out,
                              QString *err) -> int {
  const QString git = m_settings.gitExecutable;
  const QString store = pgit(m_settings.passStore);
  auto run = [&](const QStringList &args) -> int {
    QString runOut;
    QString runErr;
    const int rc =
        execBlocking(git, QStringList{"-C", store} + args, &runOut, &runErr);
    if (out != nullptr) {
      out->append(runOut);
    }
    if (err != nullptr) {
      err->append(runErr);
    }
    return rc;
  };
  QStringList paths{pgit(gpgIdFile)};
  if (!gpgIdSigFile.isEmpty()) {
    paths << pgit(gpgIdSigFile);
  }
  // add stages new and modified files alike; already-clean ones are a no-op.
  int rc = run(QStringList{"add", "-f", "--"} + paths);
  if (rc != 0) {
    return rc;
  }
  // Re-initialising with the same recipients changes nothing; that is not a
  // failure, and `git commit` would make it one. diff --quiet: 0 nothing
  // staged, 1 something staged, anything else is git failing.
  rc = run(QStringList{"diff", "--cached", "--quiet", "--"} + paths);
  if (rc == 0) {
    return 0;
  }
  if (rc != 1) {
    return rc;
  }
  return run(commitArgs() +
             QStringList{"-m",
                         "Added " + commitName(gpgIdFile) + " using QtPass.",
                         "--"} +
             paths);
}

auto ImitatePass::gitTracks(const QString &file) -> bool {
  return execBlocking(m_settings.gitExecutable,
                      {"-C", pgit(m_settings.passStore), "ls-files",
                       "--error-unmatch", "--", pgit(file)}) == 0;
}

auto ImitatePass::gitTracksNothingAt(const QString &file) -> bool {
  // Exit 1 is git's "no such tracked path"; 128 and the rest are failures.
  return execBlocking(m_settings.gitExecutable,
                      {"-C", pgit(m_settings.passStore), "ls-files",
                       "--error-unmatch", "--", pgit(file)}) == 1;
}

auto ImitatePass::refuseLinkedGpgIdFolder(const QString &path) -> bool {
  // A link planted later is replaced, not written through: the writes stage
  // and rename.
  const QString folder = QDir::cleanPath(path);
  // Init() places a folder spelled through a linked root's target itself.
  const auto refusePlaced = [this](const QString &placed) {
    return refuseLinkedPath(placed, LinkScope::EntryAndParents,
                            PathSpelling::PlacedByCaller);
  };
  return refusePlaced(path) ||
         refusePlaced(folder + QStringLiteral("/.gpg-id")) ||
         refusePlaced(folder + QStringLiteral("/.gpg-id.sig"));
}

auto ImitatePass::settleSignature(const QString &gpgIdFile,
                                  const QByteArray &written,
                                  const GpgIdSigner &signer, bool useGit,
                                  QString *sigToCommit) -> bool {
  const QString gpgIdSigFile = gpgIdFile + ".sig";
  if (signer.enabled()) {
    if (!signGpgIdFile(gpgIdFile, written)) {
      return false;
    }
    *sigToCommit = gpgIdSigFile;
    return true;
  }
  if (!QFile::exists(gpgIdSigFile)) {
    return true;
  }
  // Signing was switched off; the removal goes into the same commit.
  const bool tracked = useGit && gitTracks(gpgIdSigFile);
  if (!QFile::remove(gpgIdSigFile)) {
    emit critical(
        tr("Cannot update"),
        tr("Failed to remove the old signature %1.").arg(gpgIdSigFile));
    return false;
  }
  if (tracked) {
    *sigToCommit = gpgIdSigFile;
  }
  return true;
}

auto ImitatePass::fullKeyListing(QString *listing) -> int {
  QString err;
  return execBlocking(m_settings.gpgExecutable,
                      {QStringLiteral("--batch"), QStringLiteral("--no-tty"),
                       QStringLiteral("--with-colons"),
                       QStringLiteral("--with-fingerprint"),
                       QStringLiteral("--with-subkey-fingerprint"),
                       QStringLiteral("--list-keys")},
                      listing, &err);
}

void ImitatePass::Init(QString path, const QList<UserInfo> &users) {
  // The .gpg-id is written as path + ".gpg-id": without the trailing
  // separator (the context menu hands over a cleaned path) that would be a
  // file beside the folder, not the folder's own list. A relative path names
  // a folder in the store, as it does for pass, not one in the working
  // directory.
  path = Util::joinPath(m_settings.passStore, path);
  // Cleaned before any check: the checks clean what they look at, and the
  // write must go to the same place. Left as /store/link/../team/, the
  // system resolves link first and writes beside wherever it points.
  path = Util::normalizeFolderPath(QDir::cleanPath(path));
  QString inStore;
  if (refuseLinkedGpgIdFolder(path) ||
      refuseFolderOutsideStore(path, &inStore)) {
    return;
  }
  // A pull still queued would land after the new list is written: as with
  // pass, nothing is changed until it has finished.
  if (refuseUnfinishedGitOperation() || refusePendingPull()) {
    return;
  }
  // From here on in the store's own spelling, the same folder: one spelled
  // through the target of a linked store root is not under the store as
  // named, so each entry's nearest list was looked up past the new one and
  // the entries were encrypted to the store root's.
  path = Util::normalizeFolderPath(
      QDir::cleanPath(Util::joinPath(m_settings.passStore, inStore)));
  const GpgIdSigner signer = gpgIdSigner();
  const QString gpgIdFile = path + ".gpg-id";
  if (refuseInitBeforeWrite(gpgIdFile, signer)) {
    return;
  }
  const bool useGit = gitReady();
  // What the folder's entries were encrypted to until now: the run below
  // re-encrypts those to the new list and leaves any other for the user.
  const std::optional<PreviousList> previous = previousListOf(path, gpgIdFile);
  // A line two key blocks hold may encrypt to either: refused after the
  // other checks, so a refusal for them runs no gpg, and before anything
  // is written.
  if (refuseKeyLinesHeldTwice(enabledKeyLines(users))) {
    return;
  }
  QByteArray written;
  QString sigToCommit;
  if (!writeGpgIdFile(gpgIdFile, users, &written)) {
    return;
  }
  // The new list is on disk: held from here, so a stop before the run (a
  // signature that fails, a refused start) leaves it out of a later backup
  // commit's push; a clean run of this folder releases it.
  holdAutoPush(path);
  if (!settleSignature(gpgIdFile, written, signer, useGit, &sigToCommit)) {
    return;
  }

  QString gitOut;
  QString gitErr;
  if (useGit && m_settings.addGPGId) {
    // Commit the .gpg-id (and .sig) before re-encrypting to it: the backup
    // commit only takes tracked files (#1685) and addFolder does not stage
    // it, so entries were pushed without their recipients file (#1682).
    const int gitExit = gitAddGpgId(gpgIdFile, sigToCommit, &gitOut, &gitErr);
    if (gitExit != 0) {
      reencryptAfterFailedCommit(path, gitExit, gitOut, gitErr, gpgIdFile,
                                 previous);
      return;
    }
  }
  m_writtenGpgId = WrittenGpgId{gpgIdFile, std::move(written)};
  keepPreviousList(gpgIdFile, previous);
  reencryptPath(path);
  if (!m_reencryptActive) {
    // Refused before it started; reencryptPath() said why. The list it
    // replaced still tells whom the change removed.
    m_writtenGpgId.reset();
  }
  // finishedInit once the .gpg-id landed in git, as the async path did.
  if (useGit) {
    Pass::finished(PASS_INIT, 0, gitOut, gitErr);
  }
}

void ImitatePass::keepPreviousList(
    const QString &gpgIdFile, const std::optional<PreviousList> &previous) {
  if (m_reencryptActive) {
    return;
  }
  // A list replaced earlier whose run did not finish stays the one to go
  // by: it, not the one in between, tells whom the changes removed.
  if (!(m_previousList && m_previousList->gpgIdFile == gpgIdFile)) {
    m_previousList = previous;
    return;
  }
  if (!previous) {
    return;
  }
  m_previousList->since << previous->recipients;
  // The entries are the ones there now. One that is still as the earlier
  // list had it goes by that list; one that run rewrote, or that came in
  // since, by the list just replaced, which is all this save added to.
  QHash<QString, PreviousList::Entry> entries = previous->entries;
  for (auto it = entries.begin(); it != entries.end(); ++it) {
    const auto earlier = m_previousList->entries.constFind(it.key());
    if (earlier != m_previousList->entries.constEnd() &&
        earlier->hash == it->hash) {
      *it = *earlier;
    }
  }
  m_previousList->entries = std::move(entries);
}

void ImitatePass::reencryptAfterFailedCommit(
    const QString &path, int gitExit, const QString &gitOut,
    const QString &gitErr, const QString &gpgIdFile,
    const std::optional<PreviousList> &previous) {
  Pass::finished(PASS_INIT, gitExit, gitOut, gitErr);
  // The new list is on disk either way. Stopping here left every entry
  // readable by whoever was just removed from it, so re-encrypt without
  // Git and say the change is not committed. Putting the old list back
  // is no way out: with signing the generation record has moved on and
  // would refuse it as a rollback.
  const QString why = gitErr.trimmed();
  keepPreviousList(gpgIdFile, previous);
  reencryptWithoutGit(
      path, why.isEmpty() ? tr("Git exited with code %1.").arg(gitExit) : why);
}

auto ImitatePass::refuseInitBeforeWrite(const QString &gpgIdFile,
                                        const GpgIdSigner &signer) -> bool {
  // A running re-encryption cannot take a second folder: the new list would
  // be written and its entries left encrypted to the old recipients, which
  // for a removed person means they can still read them. Nothing is written.
  if (m_reencryptActive) {
    emit critical(tr("Recipients not changed"),
                  tr("A re-encryption is still running. Wait until it has "
                     "finished, then save the recipients again."));
    return true;
  }
  if (signer.enabled() && !signer.haveSecretKey()) {
    emit critical(tr("No signing key!"),
                  tr("None of the secret signing keys is available.\n"
                     "You will not be able to change the user list!"));
    return true;
  }

  // Each name free or a regular file, before anything is written: a folder
  // named .gpg-id.sig stopped the change after the new list was on disk,
  // which was then neither committed nor were the entries re-encrypted to
  // it, while the dialog had closed as if done. Links were refused above.
  for (const QString &name : {gpgIdFile, gpgIdFile + QStringLiteral(".sig")}) {
    if (const QFileInfo info(name); info.exists() && !info.isFile()) {
      emit critical(tr("Recipients not changed"),
                    tr("%1 is not a regular file, so the recipients were not "
                       "changed. Move it out of the way, then save the "
                       "recipients again.")
                        .arg(QDir::toNativeSeparators(name)));
      return true;
    }
  }
  // The last point before the write: a list that changed since the users
  // dialog read it is not replaced by the old one plus the change.
  return refuseChangedList();
}

auto ImitatePass::previousListOf(const QString &path, const QString &gpgIdFile)
    -> std::optional<PreviousList> {
  QStringList before;
  if (loadVerifiedRecipients(
          // With a separator: the folder's own list, whatever is in it.
          Pass::getGpgIdPath(QDir::cleanPath(path) + QLatin1Char('/'),
                             m_settings.passStore),
          &before, nullptr) &&
      !before.isEmpty()) {
    PreviousList previous{gpgIdFile, before};
    const QHash<QString, QByteArray> hashes = entryHashesUnder(path);
    for (auto it = hashes.cbegin(); it != hashes.cend(); ++it) {
      previous.entries.insert(it.key(), {it.value(), before});
    }
    return previous;
  }
  return std::nullopt;
}

auto ImitatePass::recipientsAt(const QString &path) -> QStringList {
  QStringList recipients;
  if (!loadVerifiedRecipients(getGpgIdPath(path, m_settings.passStore),
                              &recipients, nullptr)) {
    return {};
  }
  recipients.sort();
  return recipients;
}

auto ImitatePass::loadVerifiedRecipients(const QString &gpgIdFile,
                                         QStringList *recipients, QString *why)
    -> bool {
  recipients->clear();
  if (why != nullptr) {
    *why = tr("Signature for %1 is invalid.").arg(gpgIdFile);
  }
  // A link under the .gpg-id name is not the store's list: with signing
  // off it reads as missing, with signing on verifyFile() refuses it.
  if (Util::isLinkedFolder(gpgIdFile)) {
    return !gpgIdSigner().enabled();
  }
  QByteArray contents;
  const GpgIdSigner signer = gpgIdSigner();
  if (signer.enabled()) {
    if (!verifySignedList(signer, gpgIdFile, &contents, why)) {
      return false;
    }
  } else {
    if (const QFileInfo info(gpgIdFile); !info.exists() && !info.isSymLink()) {
      // No file is not a bad signature; the empty list says it all.
      return true;
    }
    // Bounded, only a regular file, and no folder on the way followed:
    // see Util::readRegularFileInStore().
    std::optional<QByteArray> bytes = Util::readRegularFileInStore(
        m_settings.passStore, gpgIdFile, Util::kMaxGpgIdBytes);
    if (!bytes) {
      if (why != nullptr) {
        *why = tr("%1 cannot be read as a recipient list (a regular file "
                  "of at most %2).")
                   .arg(gpgIdFile,
                        QLocale().formattedDataSize(Util::kMaxGpgIdBytes));
      }
      return false;
    }
    contents = *std::move(bytes);
  }
  *recipients = Pass::parseRecipients(contents, gpgIdFile);
  return true;
}

void ImitatePass::reportUnrestorable(const QString &path,
                                     QStringList &problems) {
  problems << tr("%1 is not a regular file and was not restored. Look "
                 "at it and remove it, then re-encrypt again.")
                  .arg(path);
}

void ImitatePass::dropStaleTemporary(const QString &path) {
  // A crash's temporary is picked up by a run an hour later.
  if (QFileInfo(path).lastModified() >
      QDateTime::currentDateTime().addSecs(-3600)) {
    qCDebug(lcQtPass) << "Leaving a recent temporary alone:" << path;
    return;
  }
  if (!QFile::remove(path)) {
    qCWarning(lcQtPass) << "Could not remove stale temporary" << path;
  }
}

auto ImitatePass::restoreBackup(const QString &path, QStringList &problems)
    -> bool {
  // Belt and braces: the walker only lists regular files.
  const QFileInfo backup(path);
  if (backup.isSymLink() || !backup.isFile()) {
    reportUnrestorable(path, problems);
    return false;
  }
  const QString original =
      path.chopped(QStringLiteral(".reencrypt.bak").size());
  if (QFileInfo::exists(original)) {
    problems << tr("%1 exists next to %2. Both are encrypted copies of the "
                   "entry; check which one you want and delete the other, "
                   "then re-encrypt again.")
                    .arg(path, original);
    return false;
  }
  // Qt's rename opens the destination for writing when a plain rename
  // fails, and follows a symbolic link holding the name, writing the
  // backup's bytes wherever the link points: outside the store. A co-writer
  // can push such a dangling link (it passes the exists() check above, since
  // its target does not exist yet). Util::replaceFile renames at the path
  // level and refuses the link itself, never following it.
  if (!Util::replaceFile(path, original, false)) {
    problems << tr("%1 is missing and its backup %2 could not be renamed "
                   "back. Rename it by hand, then re-encrypt again.")
                    .arg(original, path);
    return false;
  }
  qCWarning(lcQtPass) << "Restored" << original << "from" << path;
  emit statusMsg(tr("Restored %1 from the backup an interrupted "
                    "re-encryption left behind.")
                     .arg(original),
                 5000);
  return true;
}

auto ImitatePass::recoverReencryptLeftovers(const QString &dir) -> bool {
  // .qtpass-XXXXXX.tmp is today's staging name; 1.8.x replaced entries via
  // X.gpg.reencrypt.tmp and .bak in two renames, builds up to 2.0 wrote
  // X.gpg.XXXXXX.tmp. A .tmp is never a source of truth; a .bak is the only
  // copy when X.gpg is missing, and one of two valid ones when it is not.
  //
  // Regular files only: renaming a link under a leftover name into an entry's
  // place would re-encrypt whatever it points to. Links come back in
  // `skipped`; linked directories are left to reencryptFiles() to mention.
  const QStringList leftoverNames{QStringLiteral(".qtpass-??????.tmp"),
                                  QStringLiteral("*.gpg.reencrypt.tmp"),
                                  QStringLiteral("*.gpg.??????.tmp"),
                                  QStringLiteral("*.gpg.reencrypt.bak")};
  const auto isTemporary = [](const QString &path) {
    return path.endsWith(QStringLiteral(".tmp"));
  };
  QStringList skipped;
  // Hidden files included: the staged name starts with a dot. Hidden
  // folders too: the run re-encrypts in them (below), so it stages there.
  const QStringList leftovers =
      Util::regularFilesUnder(QDir::cleanPath(dir), leftoverNames, &skipped,
                              Util::HiddenEntries::FilesAndFolders);
  // One report for all of them: a box per leftover opened each from inside
  // the one before (a modal box runs the next queued critical()), and a
  // store with thousands of them overflowed the stack.
  QStringList problems;
  for (const QString &path : std::as_const(skipped)) {
    if (!QDir::match(leftoverNames, QFileInfo(path).fileName())) {
      continue;
    }
    // Removing a link removes the link, never what it points to; a junction
    // or a directory symlink on Windows is a directory entry and goes with
    // rmdir.
    if (isTemporary(path)) {
      if (!QFile::remove(path) && !QDir().rmdir(path)) {
        qCWarning(lcQtPass) << "Could not remove stale temporary" << path;
      }
      continue;
    }
    reportUnrestorable(path, problems);
  }
  for (const QString &path : leftovers) {
    if (isTemporary(path)) {
      dropStaleTemporary(path);
    } else {
      restoreBackup(path, problems);
    }
  }
  if (problems.isEmpty()) {
    return true;
  }
  const qsizetype count = problems.size();
  if (count == 1) {
    emit critical(tr("Leftover from an earlier re-encryption"),
                  problems.first());
    return false;
  }
  QStringList listed = problems.mid(0, kReencryptMaxListedFailures);
  if (count > listed.size()) {
    listed << tr("... and %n more", nullptr,
                 static_cast<int>(count - listed.size()));
  }
  emit critical(tr("Leftovers from an earlier re-encryption"),
                tr("%n leftover(s) of an earlier re-encryption need a look "
                   "before the run can start:",
                   nullptr, static_cast<int>(count)) +
                    "\n\n" + listed.join("\n\n"));
  return false;
}

auto ImitatePass::verifyGpgIdForDir(const QString &file,
                                    QHash<QString, QStringList> &verified,
                                    QStringList &gpgId) -> bool {
  // Before the cache: two folders can resolve to the same list, and only
  // one of them may have had its own.
  if (refuseSkippedGpgId(file, gpgIdSigner().enabled())) {
    return false;
  }
  const QString gpgIdPath = Pass::getGpgIdPath(file, m_settings.passStore);
  // Keyed by .gpg-id, so every file under it gets exactly the list its
  // signature covered.
  const auto cached = verified.constFind(gpgIdPath);
  if (cached != verified.constEnd()) {
    gpgId = cached.value();
    return true;
  }
  QStringList recipients;
  QString why;
  if (!loadVerifiedRecipients(gpgIdPath, &recipients, &why)) {
    // An interrupted gpg is a cancel, not a bad signature.
    if (!m_reencryptCancel.load())
      emit critical(tr("Check .gpg-id file signature!"), why);
    return false;
  }
  // Once per list, as the cache holds it.
  if (refuseKeyLinesHeldTwice(recipients)) {
    return false;
  }
  recipients.sort();
  verified.insert(gpgIdPath, recipients);
  gpgId = std::move(recipients);
  return true;
}

// From gpg's status lines on stdout, one ENC_TO per recipient, rather than
// its human messages on stderr: stderr is capped (Executor::CappedOutput),
// and a listing cut short there could match the folder's list while the
// entry is still encrypted to a recipient it left out, so its
// re-encryption was skipped. stdout is read whole.
auto ImitatePass::getKeysFromFile(const QString &fileName) -> QStringList {
  // --decrypt, as pass has it: --list-only is an option, not a command, and
  // without a command gpg guesses one. A file that is OpenPGP data but not
  // encrypted it then saved under the entry's name without ".gpg": in the
  // store, and through a link under that name, over an existing file. With
  // --decrypt such data goes to standard output, capped at one byte, which
  // cannot make a whole status line. "--" keeps a file name that starts with
  // a dash from being read as an option.
  const QStringList args = {QStringLiteral("--batch"),
                            QStringLiteral("--no-secmem-warning"),
                            QStringLiteral("--no-permission-warning"),
                            QStringLiteral("--decrypt"),
                            QStringLiteral("--list-only"),
                            QStringLiteral("--max-output"),
                            QStringLiteral("1"),
                            QStringLiteral("--status-fd=1"),
                            QStringLiteral("--keyid-format=long"),
                            QStringLiteral("--"),
                            pgpg(fileName)};
  QString status;
  QString err;
  const int result =
      execBlocking(m_settings.gpgExecutable, args, &status, &err);
  if (result != 0) {
    return {};
  }
  static const QRegularExpression encTo(
      QStringLiteral("^\\[GNUPG:\\] ENC_TO ([0-9A-Fa-f]{16})(?: |$)"));
  QStringList actualKeys;
  const QStringList lines =
      status.split(Util::newLinesRegex(), Qt::SkipEmptyParts);
  for (const QString &line : lines) {
    const QRegularExpressionMatch match = encTo.match(line);
    if (match.hasMatch()) {
      actualKeys << match.captured(1).toUpper();
    }
  }
  actualKeys.sort();
  return actualKeys;
}

namespace {

/**
 * @brief Reads a colon listing of public keys into the two maps.
 * @param out The output of `gpg --with-colons --fixed-list-mode --list-keys`.
 * @param primaries Gets the long ID of each key and subkey, upper case, to
 *        the fingerprint of its primary key.
 * @param names Gets the fingerprint of each primary key to its first user
 *        ID, made displayable.
 */
void mapKeyListing(const QString &out, QHash<QString, QString> &primaries,
                   QHash<QString, QString> &names) {
  QString primaryFpr;
  QStringList pendingIds;
  bool inPrimary = false;
  for (const QString &line : out.split(Util::newLinesRegex())) {
    const QStringList f = line.split(QLatin1Char(':'));
    const QString type = f.value(0);
    if (type == QLatin1String("pub")) {
      inPrimary = true;
      primaryFpr.clear();
      pendingIds = {f.value(4).toUpper()};
    } else if (type == QLatin1String("sub")) {
      inPrimary = false;
      pendingIds << f.value(4).toUpper();
    } else if (type == QLatin1String("fpr") && inPrimary &&
               primaryFpr.isEmpty()) {
      primaryFpr = f.value(9).toUpper();
    } else if (type == QLatin1String("uid") && !primaryFpr.isEmpty() &&
               !names.contains(primaryFpr)) {
      names.insert(primaryFpr, Util::displayable(f.value(9), false));
    }
    if (!primaryFpr.isEmpty()) {
      for (const QString &id : std::as_const(pendingIds)) {
        if (!id.isEmpty()) {
          primaries.insert(id, primaryFpr);
        }
      }
      pendingIds.clear();
    }
  }
}

} // namespace

auto ImitatePass::primaryKeysOf(const QStringList &ids,
                                QHash<QString, QString> &primaries,
                                QHash<QString, QString> &names)
    -> QSet<QString> {
  // One listing of every public key, on first use: the long ID of each key
  // and subkey to the fingerprint of its primary key, and that key's first
  // user ID for the question.
  if (primaries.isEmpty()) {
    QString out;
    QString err;
    if (execBlocking(m_settings.gpgExecutable,
                     {QStringLiteral("--batch"),
                      QStringLiteral("--with-colons"),
                      QStringLiteral("--fixed-list-mode"),
                      QStringLiteral("--list-keys")},
                     &out, &err) == 0) {
      mapKeyListing(out, primaries, names);
    }
  }
  // A key gpg does not know (a hidden recipient, one not imported) is no
  // one this folder's list can name: left out.
  QSet<QString> result;
  for (const QString &id : ids) {
    const QString fpr = primaries.value(id.toUpper());
    if (!fpr.isEmpty()) {
      result.insert(fpr);
    }
  }
  return result;
}

auto ImitatePass::entryHash(const QString &file) const -> QByteArray {
  // Read as decryptEntry() reads it: a regular file, no link followed.
  const std::optional<QByteArray> bytes = Util::readRegularFileInStore(
      m_settings.passStore, file, kMaxPlaintextBytes + 1024LL * 1024);
  return bytes ? QCryptographicHash::hash(*bytes, QCryptographicHash::Sha256)
               : QByteArray();
}

auto ImitatePass::entryHashesUnder(const QString &folder) const
    -> QHash<QString, QByteArray> {
  QHash<QString, QByteArray> hashes;
  const QStringList entries =
      Util::regularFilesUnder(folder, {QStringLiteral("*.gpg")}, nullptr,
                              Util::HiddenEntries::FilesAndFolders);
  const auto listOf = [this](const QString &file) {
    return QDir::cleanPath(getGpgIdPath(file, m_settings.passStore));
  };
  // With a separator: the folder's own list, whatever is in it.
  const QString list = listOf(QDir::cleanPath(folder) + QLatin1Char('/'));
  for (const QString &entry : entries) {
    // One under a list of its own is not given to whom this folder's adds,
    // also not when the pull removes that list.
    if (listOf(entry) == list) {
      hashes.insert(QDir::cleanPath(entry), entryHash(entry));
    }
  }
  return hashes;
}

auto ImitatePass::keysEncryptedTo(const QStringList &recipients,
                                  QHash<QString, QString> &primaries,
                                  QHash<QString, QString> &names, bool lookUp)
    -> std::optional<QSet<QString>> {
  // What `-r` makes of the list, groups, `!` suffixes and key lookups
  // included: a throwaway encryption with the same arguments as a real one,
  // outside the store, read back for its recipients.
  QTemporaryDir scratch;
  if (!scratch.isValid()) {
    return std::nullopt;
  }
  const QString probe = scratch.filePath(QStringLiteral("probe.gpg"));
  // --no-throw-keyids for the probe only: with throw-keyids in gpg.conf it
  // would name no one, and nobody would count as gaining.
  QStringList leading{QStringLiteral("--yes"), QStringLiteral("--batch"),
                      QStringLiteral("--no-throw-keyids")};
  if (!lookUp) {
    leading << QStringLiteral("--no-auto-key-locate");
  }
  if (execBlockingRaw(m_settings.gpgExecutable,
                      encryptArgs(std::move(leading), pgpg(probe), recipients),
                      QByteArrayLiteral("probe"), nullptr) != 0) {
    return std::nullopt;
  }
  const QStringList ids = getKeysFromFile(probe);
  if (ids.isEmpty()) {
    // gpg encrypted but its recipients could not be read back: someone the
    // entry does not reach, as far as anyone can tell.
    return QSet<QString>{kUnknownReader};
  }
  QSet<QString> keys = primaryKeysOf(ids, primaries, names);
  // A key gpg encrypted to but did not list (fetched for the probe, say)
  // still counts, under its ID: no entry is taken to be readable by it.
  for (const QString &id : ids) {
    if (!primaries.contains(id.toUpper())) {
      keys.insert(id.toUpper());
    }
  }
  return keys;
}

auto ImitatePass::decryptEntry(const QString &fileName, QByteArray *plaintext,
                               QString *why) -> bool {
  // Read here, without following a link, and handed to gpg on stdin: the
  // name was listed as a regular file before the run, and a pull since may
  // have put a link there. gpg given the name would follow it, and the
  // file it points to would be re-encrypted for this folder's recipients.
  // The cap is on what decrypts; the ciphertext of an entry just under it
  // is a little larger (packet headers, one session key per recipient).
  constexpr qint64 kCiphertextMargin = 1024LL * 1024;
  // Every folder on the way down from the store is opened without
  // following a link too (readRegularFileUnder()), so none can become one
  // between a check and the read. The name may be spelled through the
  // target of a linked store root; anything under neither is refused.
  constexpr qint64 kMaxCiphertext = kMaxPlaintextBytes + kCiphertextMargin;
  const std::optional<QByteArray> ciphertext = Util::readRegularFileInStore(
      m_settings.passStore, fileName, kMaxCiphertext);
  if (!ciphertext) {
    qCDebug(lcQtPass) << "Not a regular file any more, or too large:"
                      << fileName;
    if (why != nullptr) {
      *why = tr("%1 is no longer a regular file, or is too large, and was "
                "not re-encrypted.")
                 .arg(fileName);
    }
    return false;
  }
  const QStringList args =
      QStringList{"-d",      "--quiet",    "--yes", "--no-encrypt-to",
                  "--batch", "--use-agent"} +
      maxOutputArgs();
  if (execBlockingRaw(m_settings.gpgExecutable, args, *ciphertext, plaintext) !=
          0 ||
      plaintext->isEmpty()) {
    qCDebug(lcQtPass) << "Decrypt error on re-encrypt for:" << fileName;
    return false;
  }
  // No newline added: an entry is re-encrypted as it was, as pass(1) does
  // (gpg -d | gpg -e); a binary key without one would have grown a byte.
  return true;
}

auto ImitatePass::encryptFor(const QString &output,
                             const QStringList &recipients,
                             const QByteArray &plaintext) -> bool {
  const QStringList args =
      encryptArgs({"--yes", "--batch"}, pgpg(output), recipients);
  if (execBlockingRaw(m_settings.gpgExecutable, args, plaintext, nullptr) !=
      0) {
    qCDebug(lcQtPass) << "Encrypt error on re-encrypt, output:" << output;
    return false;
  }
  return true;
}

auto ImitatePass::ciphertextHolds(const QString &ciphertext,
                                  const QByteArray &plaintext) -> bool {
  QByteArray decrypted;
  const QStringList args =
      QStringList{"-d", "--quiet", "--batch", "--use-agent"} + maxOutputArgs() +
      QStringList{QStringLiteral("--"), pgpg(ciphertext)};
  if (execBlockingRaw(m_settings.gpgExecutable, args, QByteArray(),
                      &decrypted) != 0 ||
      decrypted.isEmpty()) {
    qCDebug(lcQtPass) << "Verification failed for:" << ciphertext;
    return false;
  }
  // Defence in depth: gpg said it encrypted, and this is what comes back.
  // Exact: gpg returns the bytes it was given. Compared as text, the check
  // passed for an entry that had lost bytes, as both sides lost the same.
  if (decrypted != plaintext) {
    qCDebug(lcQtPass) << "Verification content mismatch for:" << ciphertext;
    return false;
  }
  return true;
}

auto ImitatePass::commitReencrypted(const QString &fileName) -> bool {
  if (!reencryptUsesGit()) {
    return true;
  }
  // -C the store so git runs there rather than in QtPass's launch directory
  // (executeBlocking sets no working directory).
  const QString store = pgit(m_settings.passStore);
  // Hidden folders are walked (ANT-2026-4DLI3Z4U), so a .gitignore rule may
  // match the entry. A tracked one is staged with add -u: plain add stages
  // it under an ignored folder (.aws/) but exits 1. An untracked one the
  // rules match (a copy in a sync tool's .stversions) is re-encrypted on
  // disk and is not repository content, so there is nothing to commit; -f
  // would commit copies the user chose to keep out. ls-files lists each case
  // (check-ignore refuses the literal pathspecs set for every git run).
  const QString gitPath = pgit(fileName);
  const auto listed = [&](const QStringList &which) -> std::optional<bool> {
    QString out;
    if (execBlocking(m_settings.gitExecutable,
                     QStringList{"-C", store, "ls-files", "-z"} + which +
                         QStringList{"--", gitPath},
                     &out) != 0) {
      return std::nullopt;
    }
    return !out.isEmpty();
  };
  const std::optional<bool> tracked = listed({});
  if (!tracked.has_value()) {
    qCDebug(lcQtPass) << "git ls-files failed after re-encrypting:" << fileName;
    return false;
  }
  if (!*tracked &&
      listed({"--others", "--ignored", "--exclude-standard"}).value_or(false)) {
    return true;
  }
  if (execBlocking(m_settings.gitExecutable,
                   *tracked
                       ? QStringList{"-C", store, "add", "-u", "--", gitPath}
                       : QStringList{"-C", store, "add", "--", gitPath}) != 0) {
    // The file on disk is re-encrypted correctly; only the repository is
    // now behind. Report it so the caller counts this file as failed and
    // the run is not pushed.
    qCDebug(lcQtPass) << "git add failed after re-encrypting:" << fileName;
    return false;
  }
  const QString path = commitName(fileName);
  if (execBlocking(m_settings.gitExecutable,
                   QStringList{"-C", store} + commitArgs() +
                       QStringList{"-m",
                                   "Re-encrypt for " + path + " using QtPass.",
                                   "--", gitPath}) != 0) {
    qCDebug(lcQtPass) << "git commit failed after re-encrypting:" << fileName;
    return false;
  }
  return true;
}

auto ImitatePass::reencryptSingleFile(const QString &fileName,
                                      const QStringList &recipients,
                                      QString *why) -> bool {
  qCDebug(lcQtPass) << "reencrypt" << fileName << "for" << recipients.size()
                    << "recipients";
  if (recipients.isEmpty()) {
    emit critical(tr("Can not edit"),
                  tr("Could not read encryption key to use, .gpg-id "
                     "file missing or invalid."));
    return false;
  }
  QByteArray plaintext;
  if (!decryptEntry(fileName, &plaintext, why)) {
    return false;
  }

  // gpg writes outside the store, into a 0700 directory with an unguessable
  // name no co-writer can pre-create or link; placeEncryptedFile() then
  // replaces the entry in one rename, as in Insert().
  QTemporaryDir scratch;
  if (!scratch.isValid()) {
    qCDebug(lcQtPass) << "Cannot create a scratch directory for re-encrypting"
                      << fileName;
    return false;
  }
  const QString tempPath = scratch.filePath(QStringLiteral("reencrypted.tmp"));
  if (!encryptFor(tempPath, recipients, plaintext) ||
      !ciphertextHolds(tempPath, plaintext)) {
    return false;
  }

  // Another client may have removed the entry while gpg ran; the rename
  // would bring it back under its old name. Best effort: the check and the
  // replace are two steps, as pass's own write is.
  const QFileInfo still(fileName);
  if (!still.exists() && !still.isSymLink()) {
    qCDebug(lcQtPass) << "Entry vanished before it could be replaced:"
                      << fileName;
    return false;
  }
  if (!placeEncryptedFile(tempPath, fileName, true, why)) {
    // Reported once, in the run's summary: an unwritable folder fails every
    // entry alike. The old ciphertext stays unless the post-rename check
    // failed, and then `why` says so.
    if (why != nullptr && !why->contains(fileName)) {
      // Every reason but the copy's names the entry; that one names the
      // file gpg wrote, in a scratch directory the user never sees.
      *why = tr("%1 could not be re-encrypted: %2").arg(fileName, *why);
    }
    return false;
  }
  return commitReencrypted(fileName);
}

namespace {
/**
 * @brief Whether `git status --porcelain` output lists an unmerged path.
 *
 * Porcelain v1 marks one with the status letters DD, AU, UD, UA, DU, AA or
 * UU: a conflict that a merge, rebase, cherry-pick or `git stash pop` left
 * unresolved.
 * @param porcelain The output of `git status --porcelain`.
 * @return true when at least one path is unmerged.
 */
auto listsUnmergedPath(const QString &porcelain) -> bool {
  const QStringList lines = porcelain.split(u'\n', Qt::SkipEmptyParts);
  for (const QString &line : lines) {
    if (line.size() < 2) {
      continue;
    }
    const QChar x = line.at(0);
    const QChar y = line.at(1);
    if (x == u'U' || y == u'U' || (x == y && (x == u'A' || x == u'D'))) {
      return true;
    }
  }
  return false;
}
} // namespace

auto ImitatePass::changesFromTheRemote(bool *known) -> bool {
  *known = true;
  const QString git = m_settings.gitExecutable;
  const QString store = pgit(m_settings.passStore);
  // No commit yet: nothing was checked out over, and a pull that stopped
  // leaves its files untracked, which `add -u` does not take.
  if (execBlocking(git, {"-C", store, "rev-parse", "--verify", "-q", "HEAD"}) !=
      0) {
    return false;
  }
  // What the commit would record, against HEAD, paths relative to the
  // store (git runs with -C the store).
  QString diff;
  if (execBlocking(git,
                   {"-C", store, "diff", "HEAD", "--name-status", "-z",
                    "--no-renames", "--relative", "--", "."},
                   &diff) != 0) {
    *known = false;
    return false;
  }
  QStringList modified;
  QStringList removed;
  const QStringList fields = diff.split(QChar(u'\0'), Qt::SkipEmptyParts);
  for (qsizetype i = 0; i + 1 < fields.size(); i += 2) {
    const QString status = fields.at(i).trimmed();
    if (status == QLatin1String("M") || status == QLatin1String("T")) {
      modified << fields.at(i + 1);
    } else if (status == QLatin1String("D")) {
      removed << fields.at(i + 1);
    }
  }
  if (modified.isEmpty() && removed.isEmpty()) {
    return false;
  }
  // Every tip the remote-tracking branches have had, from their reflogs:
  // a force-push takes the version the pull left out of what they reach
  // now.
  QString refs;
  if (execBlocking(
          git,
          {"-C", store, "for-each-ref", "--format=%(refname)", "refs/remotes"},
          &refs) != 0) {
    *known = false;
    return false;
  }
  QString tips;
  for (const QString &ref : refs.split(u'\n', Qt::SkipEmptyParts)) {
    // A ref without a reflog lists nothing and succeeds; a failure leaves
    // out what may be the only way to the leftover's version.
    QString seen;
    if (execBlocking(git,
                     {"-C", store, "reflog", "show", "--format=%H", ref, "--"},
                     &seen) != 0) {
      *known = false;
      return false;
    }
    tips += seen;
  }
  // Every version and removal those have had at the paths: merges
  // included (-m), and both sides of each (--full-history), as a merge
  // that keeps one side's version still brought the other's.
  QString history;
  if (execBlocking(git,
                   QStringList{"--literal-pathspecs", "-C", store, "log",
                               "--remotes", "--stdin", "--ignore-missing",
                               "--full-history", "-m", "--format=", "--raw",
                               "--no-abbrev", "-z", "--no-renames",
                               "--relative", "--"} +
                       modified + removed,
                   tips, &history) != 0) {
    *known = false;
    return false;
  }
  QHash<QString, QSet<QString>> versions;
  // Per path, the versions a remote commit removed.
  QHash<QString, QSet<QString>> removedThere;
  const QStringList records = history.split(QChar(u'\0'));
  for (qsizetype i = 0; i + 1 < records.size(); ++i) {
    // ":<mode> <mode> <blob> <blob> <status>", then the path.
    const QString meta = records.at(i).trimmed();
    if (!meta.startsWith(u':')) {
      continue;
    }
    const QStringList parts = meta.split(u' ', Qt::SkipEmptyParts);
    const QString &path = records.at(++i);
    if (parts.size() < 5) {
      continue;
    }
    if (parts.at(4).startsWith(u'D')) {
      removedThere[path].insert(parts.at(2));
    } else {
      versions[path].insert(parts.at(3));
    }
  }
  // A removal counts when the remote removed the version HEAD has: an
  // entry removed once and added back since is the user's to remove.
  QStringList gone;
  for (const QString &path : std::as_const(removed)) {
    if (removedThere.contains(path)) {
      gone << path;
    }
  }
  if (!gone.isEmpty()) {
    QString tree;
    if (execBlocking(git,
                     QStringList{"--literal-pathspecs", "-C", store, "ls-tree",
                                 "-z", "HEAD", "--"} +
                         gone,
                     &tree) != 0) {
      *known = false;
      return false;
    }
    // "<mode> <type> <blob>\t<path>", relative to the store.
    for (const QString &line : tree.split(QChar(u'\0'), Qt::SkipEmptyParts)) {
      const qsizetype tab = line.indexOf(u'\t');
      const QStringList parts = line.left(tab).split(u' ', Qt::SkipEmptyParts);
      if (tab > 0 && parts.size() == 3 &&
          removedThere.value(line.mid(tab + 1)).contains(parts.at(2))) {
        return true;
      }
    }
  }
  QStringList candidates;
  for (const QString &path : std::as_const(modified)) {
    if (versions.contains(path)) {
      candidates << path;
    }
  }
  if (candidates.isEmpty()) {
    return false;
  }
  // The bytes as `add -u` would record them: a link's text, not what it
  // points to, which `hash-object <path>` would read.
  const QDir root(QDir::cleanPath(m_settings.passStore));
  for (const QString &path : std::as_const(candidates)) {
    const QFileInfo info(root.filePath(path));
    QString blob;
    const int rc =
        info.isSymLink()
            ? execBlocking(git, {"-C", store, "hash-object", "--stdin"},
                           info.readSymLink(), &blob)
            : execBlocking(git, {"-C", store, "hash-object", "--", path},
                           &blob);
    if (rc != 0) {
      *known = false;
      return false;
    }
    if (versions.value(path).contains(blob.trimmed())) {
      return true;
    }
  }
  return false;
}

auto ImitatePass::createBackupCommit() -> bool {
  if (!reencryptUsesGit()) {
    return true;
  }
  emit statusMsg(tr("Creating backup commit"), 2000);
  const QString git = m_settings.gitExecutable;
  // -C the store: executeBlocking sets no working directory, so git would
  // run in QtPass's launch directory, possibly an unrelated repository.
  const QString store = pgit(m_settings.passStore);
  // Tracked files only: an untracked plaintext export or swap file must not
  // be swept into a commit that autoPush sends to the shared remote.
  QString statusOut;
  if (execBlocking(
          git, {"-C", store, "status", "--porcelain", "--untracked-files=no"},
          &statusOut) != 0) {
    // An interrupted git is a cancel, not a failure worth a dialog.
    if (!m_reencryptCancel.load())
      emit critical(
          tr("Backup commit failed"),
          tr("Could not inspect git status. Re-encryption was aborted."));
    return false;
  }
  // An unresolved conflict needs no merge or rebase in progress: a
  // `git stash pop` that conflicted leaves none of the markers the earlier
  // checks look for. `add -u` would record the work tree, conflict markers
  // and all, as the resolution, and the backup commit would be pushed.
  // The repository-wide status, not `ls-files` (which stops at the store's
  // folder): `add -u` stages a repository above the store as a whole.
  if (listsUnmergedPath(statusOut)) {
    if (!m_reencryptCancel.load())
      emit critical(tr("Unfinished Git operation"),
                    tr("The password store's Git repository has unmerged "
                       "files. Resolve the conflict with Git before "
                       "re-encrypting."));
    return false;
  }
  // The store only: in a repository above it, a modified tracked file
  // outside the store is not the store's to back up, and autoPush would
  // publish it. `.` is the store, as git runs with -C the store.
  QString storeStatus;
  if (execBlocking(git,
                   {"-C", store, "status", "--porcelain",
                    "--untracked-files=no", "--", "."},
                   &storeStatus) != 0) {
    if (!m_reencryptCancel.load())
      emit critical(
          tr("Backup commit failed"),
          tr("Could not inspect git status. Re-encryption was aborted."));
    return false;
  }
  if (!storeStatus.trimmed().isEmpty()) {
    // Scan ANT-2026-K22L035R: what an earlier pull left half checked out
    // would go into this commit as the user's own, signed with their key.
    bool known = true;
    const bool fromRemote = changesFromTheRemote(&known);
    if (!known) {
      if (!m_reencryptCancel.load())
        emit critical(
            tr("Backup commit failed"),
            tr("Could not inspect git status. Re-encryption was aborted."));
      return false;
    }
    if (fromRemote) {
      if (!m_reencryptCancel.load())
        emit critical(tr("Backup commit failed"),
                      tr("The pull stopped before the store was up to date "
                         "with its remote, and may have left files of the "
                         "pulled commits in it. Check the store with git "
                         "before re-encrypting."));
      return false;
    }
    if (execBlocking(git, {"-C", store, "add", "-u", "--", "."}) != 0 ||
        execBlocking(git, QStringList{"-C", store} + commitArgs() +
                              QStringList{"-m", "Backup before re-encryption",
                                          "--", "."}) != 0) {
      if (!m_reencryptCancel.load())
        emit critical(tr("Backup commit failed"),
                      tr("Re-encryption was aborted because a git backup "
                         "could not be created."));
      return false;
    }
  }
  return true;
}

/**
 * @brief Outcome of one reencryptPath() run; filled on the worker thread
 * and consumed by finishReencrypt() on the owning thread.
 */
struct ImitatePass::ReencryptResult {
  int total = 0;          ///< `.gpg` files found under the directory.
  int checked = 0;        ///< Files whose recipients were inspected.
  int reencrypted = 0;    ///< Files rewritten for the current recipients.
  QStringList rewritten;  ///< Those files, whose lists are noted.
  QStringList failed;     ///< One line per file that could not be
                          ///< re-encrypted: its path, or the reason (which
                          ///< names the path) when there is one to give.
  bool cancelled = false; ///< Stopped early by cancelReencryptPath(); the
                          ///< interrupted file, if any, is not in `failed`.
  bool aborted = false;   ///< Stopped early on an error already reported.
  QStringList unexpected; ///< Entries left alone: re-encrypting them
                          ///< would give them to someone on the list who
                          ///< cannot read them now (unexpectedRecipients()).
  QStringList unexpectedDetails;      ///< For each of those, who would gain it
                                      ///< (and who removed still reads it).
  QList<QByteArray> unexpectedHashes; ///< Their contents' SHA-256, which
                                      ///< reencryptAlso() holds them to.
  QList<QSet<QString>> unexpectedReaders; ///< The list's keys each was
                                          ///< named against.
  QHash<QString, QSet<QString>> stillReadByRemoved; ///< Of those, each one a
                                                    ///< removed recipient
                                                    ///< still reads, by whom.
  QStringList walked; ///< Entries whose recipients the run judged.
};

/// Per list: the primary keys gpg encrypts to now (none when it cannot),
/// and those it encrypted to before Init() replaced the list (the same when
/// it did not, or when the old list no longer resolves).
struct ImitatePass::ListKeys {
  std::optional<QSet<QString>> now; ///< Encrypted to now, if gpg can.
  QSet<QString> before;             ///< Encrypted to before Init().
  QSet<QString> since;              ///< On a list in between (PreviousList).
  bool beforeUnknown = false;       ///< Init() replaced a list gpg cannot
                                    ///< encrypt to: who left it is unknown.
  bool replaced = false;            ///< Init() replaced it (m_previousList).
  bool addsNobody = false;          ///< The pull changed it since the move.
};

/// What one run has learnt about who reads what: each key ID's primary
/// key, a name for the question, and each list's keys.
struct ImitatePass::WhoReads {
  QHash<QString, QString> primaries; ///< Key ID to primary fingerprint.
  QHash<QString, QString> names;     ///< Primary fingerprint to a name.
  QHash<QString, ListKeys> lists;    ///< `.gpg-id` path to its keys.
  /// An earlier list's lines to its keys (keysBefore()).
  QHash<QStringList, QSet<QString>> earlier;
};

/// How re-encrypting one entry changes who can read it.
struct ImitatePass::ReaderChange {
  bool gains = false;    ///< Someone not added by this change gains it.
  QSet<QString> gaining; ///< Those, by primary fingerprint.
  QSet<QString> losing;  ///< Removed recipients who still read it.
  QSet<QString> listNow; ///< The list's keys now.
};

namespace {
/// Poll interval while waiting for queued git commands to drain.
constexpr int kReencryptRetryMs = 100;
} // namespace

void ImitatePass::reencryptPath(const QString &dir,
                                const AppSettings &settings) {
  if (!m_reencryptActive) {
    init(settings);
    updateEnv();
  }
  reencryptPath(dir);
}

void ImitatePass::reencryptPath(const QString &dir) {
  if (m_reencryptActive) {
    emit statusMsg(tr("A re-encryption is already running"), 3000);
    return;
  }
  // The store root may be a link; a folder inside that is, or lies behind,
  // one is not part of the store. MainWindow refuses it too; this covers
  // Init().
  if (Util::isUnderLink(dir, m_settings.passStore)) {
    emit critical(tr("Not a folder of the store"),
                  tr("%1 is, or lies behind, a symbolic link or junction. What "
                     "that points to is not part of the password store and "
                     "was not re-encrypted.")
                      .arg(QDir::toNativeSeparators(QDir::cleanPath(dir))));
    emit endReencryptPath();
    return;
  }
  if (refuseUnfinishedGitOperation()) {
    // Re-encrypting now would run createBackupCommit()'s `git add -u` and
    // conclude the stopped merge; refuse before the worker starts.
    emit endReencryptPath();
    return;
  }
  m_reencryptActive = true;
  m_reencryptScope = dir;
  m_reencryptCancel.store(false);
  emit statusMsg(QFileInfo(dir).isDir()
                     ? tr("Re-encrypting from folder %1").arg(dir)
                     : tr("Re-encrypting %1").arg(dir),
                 3000);
  emit startReencryptPath();
  startReencryptWorker(dir);
}

// The worker's kill() after the grace period is needed: terminate() is only
// SIGTERM, or WM_CLOSE on Windows, which a console gpg ignores.
void ImitatePass::cancelReencryptPath() {
  if (!m_reencryptActive)
    return;
  m_reencryptCancel.store(true);
}

// Init(), Move() and Copy() queue async git commands right before
// reencryptPath(); the worker's blocking git would fight them for the index
// lock, so wait for the queue to drain. The other backend's too: with pass
// as the backend an Update's `pass git pull` runs on RealPass's queue, and
// the run listed the store while that pull could still change it.
void ImitatePass::startReencryptWorker(const QString &dir) {
  if (m_reencryptCancel.load()) {
    ReencryptResult result;
    result.cancelled = true;
    finishReencrypt(result);
    return;
  }
  if (!exec.isIdle() || !PassBackendFactory::isIdle()) {
    QTimer::singleShot(kReencryptRetryMs, this,
                       [this, dir]() { startReencryptWorker(dir); });
    return;
  }
  // Re-check now the queue is idle: a pull queued earlier through the
  // asynchronous GitPull() may have finished during the wait and left a
  // conflict. reencryptPath() checked before scheduling, but that was before
  // such a pull could run; starting the worker now would let its backup commit
  // conclude the stopped operation. The refusal already reported it, so finish
  // as an aborted run (clears m_reencryptActive, emits endReencryptPath).
  if (refuseUnfinishedGitOperation()) {
    ReencryptResult result;
    result.aborted = true;
    finishReencrypt(result);
    return;
  }

  // The worker calls member functions, so `this` must outlive it: the
  // destructor cancels and joins m_reencryptThread. `self` only guards the
  // queued completion, which may run after the thread object is gone.
  QPointer<ImitatePass> self(this);
  // The worker's own copy: env is the owning thread's to change meanwhile.
  updateEnv();
  m_reencryptEnv = storeEnvironment();
  QThread *thread = QThread::create([this, self = std::move(self), dir]() {
    ReencryptResult result = reencryptFiles(dir);
    QMetaObject::invokeMethod(
        self,
        [self, result = std::move(result)]() {
          if (self)
            self->finishReencrypt(result);
        },
        Qt::QueuedConnection);
  });
  m_reencryptThread = thread;
  connect(thread, &QThread::finished, this, [this, thread]() {
    if (m_reencryptThread == thread)
      m_reencryptThread = nullptr;
  });
  connect(thread, &QThread::finished, thread, &QObject::deleteLater);
  thread->start();
}

/**
 * @brief Pull before re-encryption when automatic pulling is configured.
 * @return true if no pull is needed, the pull succeeds, or a failed pull leaves
 * no unmerged files and HEAD not behind its upstream; false otherwise.
 */
auto ImitatePass::pullBeforeReencrypt() -> bool {
  if (!m_settings.autoPull || !reencryptUsesGit()) {
    return true;
  }
  emit statusMsg(tr("Updating password-store"), 2000);
  if (execBlocking(m_settings.gitExecutable,
                   {"-C", pgit(m_settings.passStore), "pull"}) == 0) {
    return true;
  }
  // A pull that could not reach the remote leaves the store as it was; one
  // that stopped in a merge leaves conflict markers and an unmerged index,
  // and re-encrypting on top of that would commit the mess.
  QString unmerged;
  if (execBlocking(m_settings.gitExecutable,
                   {"-C", pgit(m_settings.passStore), "ls-files", "--unmerged"},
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
  // A third kind: the fetch got the commits and the checkout then failed at
  // one path (a link git could not create, say). Git leaves HEAD and the
  // index where they were, but the pulled versions of the other files are
  // already in the work tree, and the backup commit would take them as the
  // user's own, signed with the user's key. HEAD still behind the upstream
  // after a failed pull means the pull may have got that far. No upstream
  // (rev-list fails) means there was nothing to merge.
  QString behind;
  if (execBlocking(m_settings.gitExecutable,
                   {"-C", pgit(m_settings.passStore), "rev-list", "--count",
                    "HEAD..@{upstream}"},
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

auto ImitatePass::entriesToReencrypt(const QString &dir, QStringList *failed)
    -> QStringList {
  // Regular files only: a symlink or junction is not a password entry, and
  // following one would decrypt and rewrite something outside the store.
  // One entry (what a move moved): itself, when it is one.
  if (const QFileInfo one(dir); !one.isDir()) {
    if (one.isFile() && !Util::isLinkedFolder(dir) &&
        one.fileName().endsWith(QLatin1String(".gpg"))) {
      return {one.filePath()};
    }
    return {};
  }
  QStringList skipped;
  QStringList unlisted;
  // Dot-named entries (.env.gpg) and entries in hidden folders
  // (.aws/credentials.gpg) too, as `pass init` walks them: left out, they
  // stayed encrypted to a recipient just removed while the run reported
  // success (ANT-2026-4DLI3Z4U). .git and .extensions stay closed, as pass
  // prunes them. A copy in a sync tool's folder (.stversions) is re-encrypted
  // to its folder's recipients like any entry; one that would gain a reader
  // is held and named first (ANT-2026-SEN4VBBB).
  const QStringList files =
      Util::regularFilesUnder(dir, QStringList() << "*.gpg", &skipped,
                              Util::HiddenEntries::FilesAndFolders, &unlisted);
  // A folder that cannot be read looked empty, and the run reported success
  // over it with its entries still encrypted to the old recipients (a key
  // just removed among them). Each is a failure: the dialog names it and
  // nothing is pushed.
  for (const QString &folder : std::as_const(unlisted)) {
    *failed << tr("%1 could not be read: its entries were not re-encrypted")
                   .arg(QDir::toNativeSeparators(folder));
  }
  if (!skipped.isEmpty()) {
    emit statusMsg(tr("%n entr(y/ies) skipped: a symlink, junction or special "
                      "file is not part of the store.",
                      "", static_cast<int>(skipped.size())),
                   5000);
  }
  return files;
}

auto ImitatePass::recipientsForDir(const QString &fileName,
                                   QHash<QString, QStringList> &verified,
                                   QStringList &gpgId, ReencryptResult &result)
    -> bool {
  if (!verifyGpgIdForDir(fileName, verified, gpgId)) {
    if (m_reencryptCancel.load()) {
      result.cancelled = true;
    } else {
      result.aborted = true;
    }
    return false;
  }
  if (gpgId.isEmpty() && !verified.isEmpty()) {
    emit critical(tr("GPG ID verification failed"),
                  tr("Could not verify .gpg-id for directory."));
    result.aborted = true;
    return false;
  }
  return true;
}

// Worker thread: only blocking helpers, nothing touching `exec` or the
// transaction state; signals reach the GUI queued. A helper failing while the
// cancel flag is set was interrupted: its file is neither checked nor failed.
auto ImitatePass::reencryptFiles(const QString &dir) -> ReencryptResult {
  ReencryptResult result;
  if (!startReencryptRun(dir, result)) {
    return result;
  }

  QStringList files = entriesToReencrypt(dir, &result.failed);
  // A run the user agreed to takes the entries they were shown, no more.
  if (!m_reencryptAgreed.isEmpty()) {
    files.erase(std::remove_if(files.begin(), files.end(),
                               [this](const QString &file) {
                                 return !m_reencryptAgreed.contains(file);
                               }),
                files.end());
  }
  result.total = static_cast<int>(files.size());
  emit reencryptProgress(0, result.total);

  QString currentDir;
  QHash<QString, QStringList> gpgIdFilesVerified;
  QStringList gpgId;
  WhoReads who;
  for (const QString &fileName : std::as_const(files)) {
    if (m_reencryptCancel.load()) {
      result.cancelled = true;
      break;
    }
    const QString fileDir = QFileInfo(fileName).path();
    if (fileDir != currentDir) {
      if (!recipientsForDir(fileName, gpgIdFilesVerified, gpgId, result)) {
        return result;
      }
      currentDir = fileDir;
    }
    if (!reencryptEntry(fileName, gpgId, who, result)) {
      result.cancelled = true;
      break;
    }
    result.checked++;
    emit reencryptProgress(result.checked, result.total);
  }
  return result;
}

auto ImitatePass::startReencryptRun(const QString &dir, ReencryptResult &result)
    -> bool {
  if (!pullBeforeReencrypt()) {
    result.aborted = true;
    return false;
  }
  // The GUI-thread checks ran before this worker's own pull.
  // pullBeforeReencrypt refuses an unmerged index, but a pull that stopped in a
  // rebase can leave a rebase-merge/rebase-apply state with no unmerged entry
  // yet; the backup commit's `git add -u` would then conclude it. Re-check
  // here, before any write, with the non-emitting detection (the refusal is
  // reported once, as an aborted run).
  if (const QString midOp = unfinishedGitOperationReason(); !midOp.isEmpty()) {
    if (!m_reencryptCancel.load()) {
      emit critical(tr("Unfinished Git operation"), midOp);
    }
    result.aborted = true;
    return false;
  }
  // reencryptPath() checked the folder before the pull; a pulled commit can
  // have made it, or a folder above it, a link since. Recovery and the walk
  // below would then rename and remove files beyond the store.
  if (Util::isUnderLink(dir, m_settings.passStore)) {
    emit critical(tr("Not part of the store"),
                  tr("%1 is, or lies behind, a symbolic link or junction "
                     "after pulling. What that points to is not part of the "
                     "password store and is left alone.")
                      .arg(QDir::toNativeSeparators(QDir::cleanPath(dir))));
    result.aborted = true;
    return false;
  }

  // Init() wrote the recipients the user ticked and committed them. A pull
  // that merged another change to the same list cleanly (a line removed
  // here, one added there) would have the run encrypt to keys nobody chose
  // in the dialog, and without a signing key nothing else notices.
  if (m_writtenGpgId) {
    const std::optional<QByteArray> now = Util::readRegularFileInStore(
        m_settings.passStore, m_writtenGpgId->file, Util::kMaxGpgIdBytes);
    if (!now || *now != m_writtenGpgId->bytes) {
      if (!m_reencryptCancel.load()) {
        emit critical(
            tr("Recipients changed by the pull"),
            tr("The pull changed the recipients of %1 after you saved "
               "them, so nothing was re-encrypted: entries in it may still "
               "be encrypted to the previous recipients, and anyone you "
               "just removed may still be able to read them. Open the users "
               "dialog for that folder again, check the recipients, and "
               "save.")
                .arg(QDir::toNativeSeparators(
                    QFileInfo(m_writtenGpgId->file).path())));
      }
      result.aborted = true;
      return false;
    }
  }

  // Leftovers of an interrupted run first: a restored entry then goes into
  // the backup commit like everything else, and a stale temporary does not.
  if (!recoverReencryptLeftovers(dir)) {
    result.aborted = true;
    return false;
  }

  if (!createBackupCommit()) {
    if (m_reencryptCancel.load()) {
      result.cancelled = true;
    } else {
      result.aborted = true;
    }
    return false;
  }
  return true;
}

auto ImitatePass::isTrustedEntry(const QString &fileName,
                                 const QStringList &gpgId,
                                 const QSet<QString> &listNow) const -> bool {
  // Both only while the bytes are the ones the user moved, copied or was
  // shown: the run pulls first, and Git follows a local rename, so what was
  // pushed to the entry's old path lands in the moved one. And only for the
  // list that applied then, which the pull may have added someone to.
  if (const auto trusted = m_reencryptTrusted.constFind(fileName);
      trusted != m_reencryptTrusted.constEnd() && !trusted->hash.isEmpty() &&
      trusted->recipients == gpgId && entryHash(fileName) == trusted->hash) {
    return true;
  }
  const auto agreed = m_reencryptAgreed.constFind(fileName);
  // An entry that cannot be read as a regular file hashes to nothing,
  // which matches no agreement.
  return agreed != m_reencryptAgreed.constEnd() && !agreed->hash.isEmpty() &&
         agreed->readers == listNow && entryHash(fileName) == agreed->hash;
}

auto ImitatePass::listKeysFor(const QString &gpgIdPath,
                              const QStringList &gpgId, WhoReads &who)
    -> const ListKeys & {
  if (const auto known = who.lists.constFind(gpgIdPath);
      known != who.lists.constEnd()) {
    return *known;
  }
  ListKeys fresh;
  fresh.now = keysEncryptedTo(gpgId, who.primaries, who.names);
  std::optional<QSet<QString>> before = fresh.now;
  if (m_moved) {
    // A list inside the folder came along with it: it adds nobody and took
    // nobody off. For any other, whoever was on the list the move came from
    // may still read an entry left as it is, also when the pull put another
    // list in the place of the one the user moved it to.
    const QString list = QDir::cleanPath(gpgIdPath);
    if (!list.startsWith(m_moved->scope + QLatin1Char('/'))) {
      fresh.addsNobody =
          list != m_moved->toList || gpgId != m_moved->toRecipients;
      before = m_moved->fromRecipients.isEmpty()
                   ? std::nullopt
                   : keysEncryptedTo(m_moved->fromRecipients, who.primaries,
                                     who.names, false);
    }
  } else if (m_previousList && m_previousList->gpgIdFile == gpgIdPath) {
    fresh.replaced = true;
    before = keysEncryptedTo(m_previousList->recipients, who.primaries,
                             who.names, false);
  }
  // A previous list gpg cannot encrypt to, or one whose probe names
  // nobody it can tell, exempts no one, and leaves unknown who was
  // taken off it.
  if (before && before->contains(kUnknownReader)) {
    before.reset();
  }
  fresh.before = before ? *before : fresh.now.value_or(QSet<QString>());
  fresh.beforeUnknown = !before;
  if (fresh.replaced && m_previousList) {
    for (const QStringList &list : std::as_const(m_previousList->since)) {
      const std::optional<QSet<QString>> keys =
          keysEncryptedTo(list, who.primaries, who.names, false);
      if (keys && !keys->contains(kUnknownReader)) {
        fresh.since.unite(*keys);
      } else {
        fresh.beforeUnknown = true;
      }
    }
  }
  return *who.lists.insert(gpgIdPath, fresh);
}

auto ImitatePass::keysBefore(const QStringList &recipients, const ListKeys &lk,
                             WhoReads &who) -> QSet<QString> {
  if (const auto known = who.earlier.constFind(recipients);
      known != who.earlier.constEnd()) {
    return *known;
  }
  // A list gpg cannot encrypt to, or whose keys it cannot tell: nobody
  // counts as added since.
  std::optional<QSet<QString>> keys;
  if (!recipients.isEmpty()) {
    keys = keysEncryptedTo(recipients, who.primaries, who.names, false);
  }
  if (!keys || keys->contains(kUnknownReader)) {
    keys = lk.now;
  }
  return *who.earlier.insert(recipients, keys.value_or(QSet<QString>()));
}

auto ImitatePass::readerChangeOf(const QString &fileName,
                                 const QStringList &keys, const ListKeys &lk,
                                 WhoReads &who) -> ReaderChange {
  ReaderChange change;
  if (!lk.now) {
    return change;
  }
  change.listNow = *lk.now;
  const QSet<QString> readers = primaryKeysOf(keys, who.primaries, who.names);
  change.gaining = *lk.now;
  change.gaining.subtract(readers);
  // Whom this change added gains every entry of the folder, as it
  // should.
  QSet<QString> added = *lk.now;
  QByteArray known;
  if (lk.replaced && m_previousList) {
    const PreviousList::Entry entry =
        m_previousList->entries.value(QDir::cleanPath(fileName));
    known = entry.hash;
    added.subtract(entry.recipients == m_previousList->recipients
                       ? lk.before
                       : keysBefore(entry.recipients, lk, who));
  } else {
    if (m_moved) {
      known = m_moved->entries.value(QDir::cleanPath(fileName));
    }
    added.subtract(lk.before);
  }
  // Not one the run's own pull put in the folder, or changed there: the
  // user did not move it, or could not see it when adding someone. Nor for
  // a list that pull changed: the user moved nothing to whom it added.
  if (!added.isEmpty() &&
      (lk.addsNobody || known.isEmpty() || entryHash(fileName) != known)) {
    added.clear();
  }
  change.gaining.subtract(added);
  change.gains = !change.gaining.isEmpty();
  // Who was taken off the list and still reads it, if it is skipped:
  // by this change, or by an earlier one that left it so (and is not
  // back on it now).
  QSet<QString> removed = lk.before;
  removed.unite(lk.since);
  removed.unite(m_removedReaders.value(fileName));
  removed.subtract(*lk.now);
  if (lk.beforeUnknown) {
    removed.insert(kUnknownReader);
  }
  // A recipient ID that names no known key (hidden by throw-keyids,
  // or not in the keyring) may be anyone removed. When every ID is
  // known, only those removed who are among them still read it.
  const bool readersKnown =
      std::all_of(keys.cbegin(), keys.cend(), [&who](const QString &id) {
        return who.primaries.contains(id.toUpper());
      });
  if (!readersKnown) {
    change.losing = std::move(removed);
  } else {
    change.losing = readers;
    change.losing.intersect(removed);
    // Who was taken off is not known (an old list gpg could not
    // encrypt to, or an earlier run that could not tell): any
    // reader no longer on the list may be one.
    if (removed.contains(kUnknownReader)) {
      QSet<QString> off = readers;
      off.subtract(*lk.now);
      change.losing.unite(off);
    }
  }
  return change;
}

auto ImitatePass::namedReaders(const QSet<QString> &fprs,
                               const QHash<QString, QString> &names)
    -> QString {
  QStringList who;
  for (const QString &fpr : fprs) {
    if (fpr == kUnknownReader) {
      who << tr("a recipient gpg does not name");
      continue;
    }
    who << names.value(fpr, fpr.right(16));
  }
  who.sort();
  return who.join(QStringLiteral(", "));
}

auto ImitatePass::holdForAgreement(const QString &fileName,
                                   const QStringList &keys,
                                   const ReaderChange &change,
                                   const WhoReads &who, ReencryptResult &result)
    -> bool {
  const QByteArray shownHash = entryHash(fileName);
  if (shownHash.isEmpty()) {
    // gpg lists its recipients, but its bytes cannot be held to a yes
    // (over the read cap, or no longer a regular file): reported as
    // left, not asked about, or the question would come back after
    // every yes.
    result.failed << tr("%1 was not re-encrypted: it would become "
                        "readable by %2, and it cannot be read to ask "
                        "about it (too large, or not a regular file).")
                         .arg(fileName,
                              namedReaders(change.gaining, who.names));
    if (!change.losing.isEmpty()) {
      result.stillReadByRemoved.insert(fileName, change.losing);
    }
    return true;
  }
  const bool hidden =
      !keys.isEmpty() &&
      std::all_of(keys.cbegin(), keys.cend(), [](const QString &id) {
        return id == QLatin1String("0000000000000000");
      });
  result.unexpected << fileName;
  result.unexpectedHashes << shownHash;
  result.unexpectedReaders << change.listNow;
  QString detail = hidden
                       ? tr("its recipients cannot be told (hidden key IDs); "
                            "it would become readable by %1")
                             .arg(namedReaders(change.gaining, who.names))
                       : tr("would become readable by %1")
                             .arg(namedReaders(change.gaining, who.names));
  if (!change.losing.isEmpty()) {
    // Named only where the entry's recipients say so; otherwise it
    // may be.
    detail +=
        QStringLiteral("; ") +
        (change.losing.contains(kUnknownReader) ||
                 !std::all_of(keys.cbegin(), keys.cend(),
                              [&who](const QString &id) {
                                return who.primaries.contains(id.toUpper());
                              })
             ? tr("may still be readable by someone taken off "
                  "the list")
             : tr("still readable by %1, who was removed")
                   .arg(namedReaders(change.losing, who.names)));
    result.stillReadByRemoved.insert(fileName, change.losing);
  }
  result.unexpectedDetails << detail;
  return false;
}

auto ImitatePass::reencryptEntry(const QString &fileName,
                                 const QStringList &gpgId, WhoReads &who,
                                 ReencryptResult &result) -> bool {
  // A pull since the listing may have put a link under the name, or in
  // place of a folder on the way to it. gpg given the name reads the
  // target, and one already encrypted for these recipients would pass the
  // comparison without a word.
  bool keepRecord = false;
  const QFileInfo entry(fileName);
  if (entry.isSymLink() || !entry.isFile() ||
      Util::isUnderLink(fileName, m_settings.passStore)) {
    result.failed << tr("%1 is no longer a regular file, or lies behind a "
                        "link, and was not re-encrypted.")
                         .arg(fileName);
  } else if (const QStringList keys = getKeysFromFile(fileName);
             keys != gpgId) {
    // Re-encrypting hands the entry to this folder's recipients. Someone
    // on the list who cannot read it yet, and whom this change did not
    // add, gains it: an entry copied in from a folder they cannot read
    // is left for the user to agree to. Taking readers away (a removed
    // recipient, a rotated subkey) needs no question. Who reads it now is
    // what its recipient IDs say, which a writer can add to: this stops a
    // copy, not a crafted entry (SECURITY.md).
    ReaderChange change;
    // No recipients gpg can list: not an entry it can decrypt either, so
    // the attempt below fails without handing anything over.
    if (!keys.isEmpty()) {
      change = readerChangeOf(
          fileName, keys,
          listKeysFor(Pass::getGpgIdPath(fileName, m_settings.passStore), gpgId,
                      who),
          who);
    }
    if (m_reencryptCancel.load()) {
      return false;
    }
    QString why;
    if (change.gains && !isTrustedEntry(fileName, gpgId, change.listNow)) {
      keepRecord = holdForAgreement(fileName, keys, change, who, result);
    } else if (reencryptSingleFile(fileName, gpgId, &why)) {
      result.reencrypted++;
      result.rewritten << fileName;
    } else if (m_reencryptCancel.load()) {
      // Interrupted by the cancel: the file is untouched, not failed.
      return false;
    } else {
      // The reason names the entry itself when there is one to give.
      result.failed << (why.isEmpty() ? fileName : why);
      // Not rewritten: whoever was removed still reads it.
      keepRecord = true;
    }
  }
  if (!keepRecord) {
    result.walked << fileName;
  }
  return true;
}

// No push after a cancel, abort or per-file failure: a partially re-encrypted
// store must not reach the remote before the user inspects it.
void ImitatePass::finishReencrypt(const ReencryptResult &result) {
  // Not on the entry record: a run goes over whatever the folder holds, also
  // what someone else put there. The lists they were encrypted under are
  // noted, so one that is removed is missed.
  noteLists(result.rewritten);
  reportFailedEntries(result.failed);
  // A run of only the entries the user agreed to settles those, not the
  // rest of the folder's holds (settleAutoPushHold()).
  const bool agreedRun = !m_reencryptAgreed.isEmpty();
  const bool stillRead = settleAutoPushHold(result, agreedRun);
  reportReencryptOutcome(result, stillRead);
  if (m_uncommittedGpgId) {
    const UncommittedGpgId uncommitted = *m_uncommittedGpgId;
    m_uncommittedGpgId.reset();
    reportUncommittedGpgId(uncommitted.folder, uncommitted.gitError,
                           !result.cancelled && !result.aborted &&
                               result.failed.isEmpty() &&
                               result.unexpected.isEmpty());
  }
  m_writtenGpgId.reset();
  // Whom the change removed is known only from the list it replaced: kept
  // until a full run of the folder has judged every entry, so a cancelled
  // or stopped one does not forget it.
  if (!result.cancelled && !result.aborted && !agreedRun) {
    m_previousList.reset();
  }
  m_reencryptTrusted.clear();
  m_moved.reset();
  m_reencryptAgreed.clear();
  rememberUnexpected(result);
  // No push after a cancel or abort; otherwise one asked for meanwhile is
  // still to make (by a run to come, or once a pending move settles).
  if (result.cancelled || result.aborted) {
    m_pushAfterReencrypt = false;
    m_deferredPushByHand = false;
  }
  const QString scope = m_reencryptScope;
  m_reencryptActive = false;
  emit endReencryptPath();
  // Asked after the run is over, so the interface is free for the question;
  // the entries were not touched, so nothing waits on the answer.
  if (!result.unexpected.isEmpty() && !result.cancelled && !result.aborted) {
    emit unexpectedRecipients(scope, result.unexpected,
                              result.unexpectedDetails);
  }
  startMovedReencrypts();
}

void ImitatePass::reportFailedEntries(const QStringList &failed) {
  if (failed.isEmpty()) {
    return;
  }
  QStringList listed = failed.mid(0, kReencryptMaxListedFailures);
  const int more = static_cast<int>(failed.size() - listed.size());
  if (more > 0) {
    listed << tr("... and %n more", nullptr, more);
  }
  emit critical(tr("Re-encryption failed"),
                tr("%n file(s) could not be re-encrypted:", nullptr,
                   static_cast<int>(failed.size())) +
                    "\n\n" + listed.join('\n'));
}

auto ImitatePass::settleAutoPushHold(const ReencryptResult &result,
                                     bool agreedRun) -> bool {
  // The recipients change is committed already: a run that did not finish
  // leaves entries for the previous recipients, which the next automatic
  // push (after any edit) would publish with it. A clean run releases only
  // the holds of what it covered. Also without Git: a recipients change
  // left uncommitted now is swept into a later commit (the next run's
  // backup commit) once Git is on, and pushed with it.
  // An entry left alone that a removed recipient still reads keeps the
  // automatic push waiting, as a failed one does: the change is not done.
  // Kept per entry across runs, until one re-encrypts it, finds nobody
  // removed reading it, or it is gone. A run of only the entries the user
  // agreed to settles those, not the rest of the folder's holds.
  for (const QString &file : result.walked) {
    m_removedReaders.remove(file);
  }
  for (auto it = result.stillReadByRemoved.cbegin();
       it != result.stillReadByRemoved.cend(); ++it) {
    m_removedReaders.insert(it.key(), it.value());
  }
  for (auto it = m_removedReaders.begin(); it != m_removedReaders.end();) {
    it = QFileInfo::exists(it.key()) ? std::next(it)
                                     : m_removedReaders.erase(it);
  }
  const QString heldScope = QDir::cleanPath(m_reencryptScope);
  const QString heldPrefix = heldScope + QLatin1Char('/');
  const bool stillRead =
      std::any_of(m_removedReaders.keyBegin(), m_removedReaders.keyEnd(),
                  [&heldScope, &heldPrefix](const QString &file) {
                    return file == heldScope || file.startsWith(heldPrefix);
                  });
  if (result.cancelled || result.aborted || !result.failed.isEmpty() ||
      stillRead) {
    holdAutoPush(m_reencryptScope);
  } else if (!agreedRun || (m_reencryptAgreed.contains(heldScope) &&
                            result.unexpected.isEmpty())) {
    // Agreed to a moved entry, and it was still that one: that is all its
    // run had to cover.
    releaseAutoPush(m_reencryptScope);
  }
  return stillRead;
}

void ImitatePass::reportReencryptOutcome(const ReencryptResult &result,
                                         bool stillRead) {
  if (result.cancelled) {
    emit statusMsg(tr("Re-encryption cancelled: %1 of %2 files checked, "
                      "%3 re-encrypted, %4 failed")
                       .arg(result.checked)
                       .arg(result.total)
                       .arg(result.reencrypted)
                       .arg(result.failed.size()),
                   5000);
  } else if (!result.aborted) {
    if (!result.failed.isEmpty()) {
      emit statusMsg(tr("Re-encryption completed: %1 succeeded, %2 failed")
                         .arg(result.reencrypted)
                         .arg(result.failed.size()),
                     5000);
    } else {
      emit statusMsg(tr("Re-encryption completed: %1 files re-encrypted")
                         .arg(result.reencrypted),
                     3000);
    }
    // With a moved entry's run still to come, that one pushes at its end.
    if (m_movedToReencrypt.isEmpty() &&
        (m_settings.autoPush || m_pushAfterReencrypt) && reencryptUsesGit()) {
      m_pushAfterReencrypt = false;
      m_deferredPushByHand = false;
      if (stillRead) {
        emit statusMsg(tr("Not pushing: an entry left as it is is still "
                          "readable by a removed recipient"),
                       5000);
      } else if (result.failed.isEmpty() && autoPushHeld()) {
        // Clean here, but another folder's run did not finish.
        emit statusMsg(tr("Not pushing: an earlier re-encryption in this "
                          "store did not finish"),
                       5000);
      } else if (result.failed.isEmpty()) {
        emit statusMsg(tr("Updating password-store"), 2000);
        m_reencryptPushing = true;
        GitPush();
        m_reencryptPushing = false;
      } else {
        emit statusMsg(tr("Not pushing: %n file(s) failed to re-encrypt",
                          nullptr, static_cast<int>(result.failed.size())),
                       5000);
      }
    }
  }
}

void ImitatePass::rememberUnexpected(const ReencryptResult &result) {
  // What was named, with the bytes it was named for: reencryptAlso() holds
  // the user's yes to those.
  m_lastUnexpected.clear();
  for (qsizetype i = 0; i < result.unexpected.size(); ++i) {
    m_lastUnexpected.insert(result.unexpected.at(i),
                            Agreed{result.unexpectedHashes.value(i),
                                   result.unexpectedReaders.value(i)});
  }
}

void ImitatePass::reencryptAlso(const QString &dir, const QStringList &files,
                                const AppSettings &settings) {
  if (m_reencryptActive) {
    emit statusMsg(tr("A re-encryption is already running"), 3000);
    return;
  }
  // Each with the bytes the user was shown it with: one changed since (a
  // pull, a co-writer) is named again rather than taken.
  m_reencryptAgreed.clear();
  for (const QString &file : files) {
    const auto shown = m_lastUnexpected.constFind(QDir::cleanPath(file));
    if (shown != m_lastUnexpected.constEnd()) {
      m_reencryptAgreed.insert(shown.key(), shown.value());
    }
  }
  if (m_reencryptAgreed.isEmpty()) {
    // MainWindow locked the interface for the run that does not start.
    emit statusMsg(tr("Nothing to re-encrypt: those entries were not named "
                      "by the last run"),
                   5000);
    emit endReencryptPath();
    return;
  }
  reencryptPath(dir, settings);
  if (!m_reencryptActive) {
    m_reencryptAgreed.clear();
  }
}

auto ImitatePass::reencryptUsesGit() const -> bool {
  return gitConfigured() && !m_uncommittedGpgId;
}

void ImitatePass::reencryptWithoutGit(const QString &dir,
                                      const QString &gitError) {
  if (m_reencryptActive) {
    // The run in flight was started with its own Git mode; this folder is
    // not part of it.
    reportUncommittedGpgId(dir, gitError, false);
    return;
  }
  m_uncommittedGpgId = UncommittedGpgId{dir, gitError};
  reencryptPath(dir);
  if (m_uncommittedGpgId && !m_reencryptActive) {
    // Refused before it started; reencryptPath() said why.
    m_uncommittedGpgId.reset();
    reportUncommittedGpgId(dir, gitError, false);
  }
}

void ImitatePass::reportUncommittedGpgId(const QString &dir,
                                         const QString &gitError,
                                         bool reencrypted) {
  const QString folder = QDir::toNativeSeparators(QDir::cleanPath(dir));
  if (reencrypted) {
    emit critical(
        tr("Recipients not committed"),
        tr("The recipients of %1 were changed and its entries were "
           "re-encrypted to them, but the Git commit failed:\n\n%2\n\n"
           "The change is not committed or pushed yet. Fix the Git problem, "
           "then commit the changes, or save the recipients again.")
            .arg(folder, gitError));
    return;
  }
  emit critical(
      tr("Recipients not committed"),
      tr("The recipients of %1 were changed, but the Git commit "
         "failed:\n\n%2\n\nRe-encryption did not complete, so some or all "
         "entries are still encrypted to the previous recipients, who can "
         "still read them. Nothing was committed or pushed. Fix the Git "
         "problem, then save the recipients again.")
          .arg(folder, gitError));
}

auto ImitatePass::refuseForcedOntoFolder(const QString &src,
                                         const QString &dest, bool force,
                                         const QString &title) -> bool {
  // "Force" is the user's yes to replacing one entry with another. Asked
  // about an entry, it is not a yes to what a folder now at that name
  // holds: the entry would go into the folder, over one of the same name.
  const bool onto = QFileInfo(dest).isDir();
  if (!force || (!onto && !QFileInfo(src).isDir())) {
    return false;
  }
  emit critical(title, tr("%1 is a folder. Only an entry can replace an "
                          "entry; nothing was changed.")
                           .arg(QDir::toNativeSeparators(onto ? dest : src)));
  return true;
}

auto ImitatePass::holdsAnotherEntry(
    const QString &folder, const QHash<QString, QByteArray> &entries) const
    -> bool {
  // By name and by bytes. By name alone a folder that landed inside another
  // can pass: each of its entries is one level deeper than it was, and when
  // the folder had a subfolder of its own name those deeper names were on
  // the list too. An entry that cannot be read is not known again either.
  const QHash<QString, QByteArray> now = entriesBelow(folder);
  for (auto it = now.cbegin(); it != now.cend(); ++it) {
    const auto was = entries.constFind(it.key());
    if (was == entries.cend() || it.value().isEmpty() ||
        was.value() != it.value()) {
      return true;
    }
  }
  return false;
}

auto ImitatePass::entriesBelow(const QString &folder) const
    -> QHash<QString, QByteArray> {
  const QDir base(folder);
  QHash<QString, QByteArray> entries;
  const QStringList files =
      Util::regularFilesUnder(folder, {QStringLiteral("*.gpg")}, nullptr,
                              Util::HiddenEntries::FilesAndFolders);
  for (const QString &file : files) {
    entries.insert(base.relativeFilePath(file), entryHash(file));
  }
  return entries;
}

namespace {
/**
 * @brief Whether @p to is the item at @p from under another spelling of its
 * own name: what a rename in case only finds on a file system that ignores
 * case. A hard link under another name is not.
 * @param from The item, absolute and clean.
 * @param to The name asked for, absolute and clean.
 * @return true when both are one object and differ in case only.
 */
auto respelled(const QString &from, const QString &to) -> bool {
  return from != to && from.compare(to, Qt::CaseInsensitive) == 0 &&
         Util::sameObject(from, to);
}

/**
 * @brief The path a move or copy of @p src to @p dest names: @p dest, with
 * `.gpg` appended for an entry that lacks it.
 *
 * Case-sensitive: only an actual ".gpg" entry already carries the suffix.
 * A neighbouring file like "login.GPG" is a different name, so it must not
 * be respelled to the real "login.gpg" entry, which a forced move would
 * then overwrite.
 * @param src The entry file or folder, absolute and clean.
 * @param dest The path it is to have, absolute and clean.
 * @return The path, whether or not something is there.
 */
auto namedDestination(const QString &src, const QString &dest) -> QString {
  if (QFileInfo(src).isFile() && !dest.endsWith(QLatin1String(".gpg"))) {
    return dest + QLatin1String(".gpg");
  }
  return dest;
}
} // namespace

auto ImitatePass::resolveMoveDestination(const QString &src,
                                         const QString &dest, bool force,
                                         QString *why) -> QString {
  const auto refuse = [why](const QString &reason) {
    if (why) {
      *why = reason;
    }
    return QString();
  };
  const QFileInfo srcInfo(src);
  const bool entry = srcInfo.isFile();
  if (!entry && !srcInfo.isDir()) {
    return refuse(
        tr("%1 is not there any more.").arg(QDir::toNativeSeparators(src)));
  }
  // dest is the name the item has afterwards. It is never read as "a
  // folder to put it in": which of the two it was used to be decided from
  // the disk at this moment, so a folder that took the name since the user
  // chose it (a pull, another program) got the item, and everything in it
  // then passed for what the user moved.
  QString destFile = namedDestination(src, dest);
  const QFileInfo destInfo(destFile);
  const QString shown = QDir::toNativeSeparators(destFile);
  // The callers check the name they were given. The path it makes is
  // another one when that name is the store itself ("..", typed in Rename):
  // with .gpg appended it lies beside the store.
  if (const QString store = QDir::cleanPath(m_settings.passStore);
      !m_settings.passStore.isEmpty() &&
      !PathValidator::isPathInStore(store, destFile)) {
    return refuse(
        tr("%1 is not inside the password store. Nothing was changed.")
            .arg(shown));
  }
  if (!QFileInfo(destInfo.path()).isDir()) {
    // No folder is made on the way: one dropped on and removed since would
    // come back under a name the user did not choose.
    return refuse(tr("The folder %1 does not exist.")
                      .arg(QDir::toNativeSeparators(destInfo.path())));
  }
  if (!destInfo.exists() && !destInfo.isSymLink()) {
    return destFile;
  }
  if (QDir::cleanPath(destFile) == QDir::cleanPath(src)) {
    // Its own name: nothing to do, and nothing to say.
    return {};
  }
  if (respelled(src, destFile)) {
    return destFile;
  }
  if (destInfo.isDir()) {
    return refuse(tr("A folder named %1 already exists. Nothing was changed; "
                     "rename one of them first.")
                      .arg(shown));
  }
  // force is the user's yes to replacing one entry with one entry.
  if (entry && force && destInfo.isFile()) {
    return destFile;
  }
  return refuse(
      tr("%1 already exists. Nothing was changed; rename one of them first.")
          .arg(shown));
}

void ImitatePass::executeMoveGit(const QString &src, const QString &destFile,
                                 bool force) {
  QStringList args;
  args << "mv";
  if (force) {
    args << "-f";
  }
  args << "--" << pgit(src) << pgit(destFile);
  executeGit(GIT_MOVE, args);

  // The move alone: with no path, the commit took whatever else was
  // staged.
  gitCommit(QStringList{src, destFile},
            QString("Moved for %1 to %2 using QtPass.")
                .arg(commitName(src), commitName(destFile)));
}

auto ImitatePass::commitName(const QString &path) const -> QString {
  QString name = QDir(m_settings.passStore).relativeFilePath(path);
  // Not under the store as spelled (a copy from elsewhere, the store's
  // other spelling through a link, another drive): "../.." or an absolute
  // path would carry the local layout too, so the file name alone.
  if (name == QLatin1String("..") || name.startsWith(QLatin1String("../")) ||
      QDir::isAbsolutePath(name)) {
    name = QFileInfo(path).fileName();
  }
  name.replace(Util::endsWithGpg(), "");
  return name;
}

void ImitatePass::Move(const QString src, const QString dest,
                       const bool force) {
  // Cleaned once, so the checks and the rename see one path: every check
  // removes ".." as text, while rename(2) follows a link first and applies
  // ".." after it, so "link/../x" was judged as <store>/x and landed beside
  // the link's target.
  const QString from = QDir::cleanPath(src);
  const QString to = QDir::cleanPath(dest);
  if (refuseLinkedPath(from) || refuseLinkedPath(to)) {
    return;
  }
  if (refuseUnfinishedGitOperation() || refusePendingPull()) {
    return;
  }
  // No message box opens inside the transaction: a process queued while one
  // is open (an entry opened from a search another instance forwarded) would
  // be booked as a step of the move, and its decrypted output reported as
  // the move's, which is not secret. So every check runs first, and the
  // transaction holds only the Git commands.
  if (refuseForcedOntoFolder(from, to, force, tr("Move failed"))) {
    return;
  }
  // The name it would get may be a folder already. git mv puts the item
  // inside such a folder and reports success, and everything the folder
  // held then passed for what the user moved: entries someone else put
  // there were re-encrypted for the recipients at the destination, unasked.
  // Whatever the source is, forced or not: nothing here replaces or enters
  // a folder, and every refusal says why.
  // First what is still on its way: a folder that a queued move is about
  // to make is not "missing", it is busy.
  if (refuseOverlappingMove(from, namedDestination(from, to))) {
    return;
  }
  QString why;
  const QString destFile = resolveMoveDestination(from, to, force, &why);
  if (destFile.isEmpty()) {
    if (!why.isEmpty()) {
      emit critical(tr("Move failed"), why);
    }
    return;
  }
  if (refuseLinkedPath(destFile) || refuseMissingLists(from, destFile)) {
    return;
  }

  qCDebug(lcQtPass) << "Move Source: " << from;
  qCDebug(lcQtPass) << "Move Destination: " << destFile;

  const bool folder = QFileInfo(from).isDir();
  PendingMove move{from,
                   destFile,
                   QDir::cleanPath(getGpgIdPath(from, m_settings.passStore)),
                   {},
                   std::nullopt,
                   folder,
                   folder ? entriesBelow(from) : QHash<QString, QByteArray>(),
                   EntryRecord::snapshot(from)};
  // Read now: the list itself may be elsewhere once the move settles. One
  // that does not verify adds nobody, so more is asked, not less.
  if (!loadVerifiedRecipients(move.fromList, &move.fromRecipients, nullptr)) {
    move.fromRecipients.clear();
  }

  if (gitReady()) {
    // Settled in finished() once the move's commands have run: only then
    // is it known whether git mv moved anything, and which list applies
    // where it landed (a move queued before this one may create that
    // folder). Every Move() through Git ends in one PASS_MOVE.
    m_pendingMoves.enqueue(move);
    TransactionHelper trans(&m_transaction, PASS_MOVE);
    executeMoveGit(from, destFile, force);
    return;
  }
  // A forced move replaces the destination entry in the one rename, as
  // git mv -f does: removing it first lost it when the rename then failed
  // (and lost the entry itself, moved onto its own name). A folder is never
  // replaced, forced or not. Without Git nothing else reports a failure.
  const bool moved = force && !folder ? Util::replaceFile(from, destFile, true)
                                      : QDir().rename(from, destFile);
  if (!moved) {
    emit critical(tr("Move failed"),
                  tr("Could not move %1 to %2.").arg(from, destFile));
    return;
  }
  move.landed = true;
  reencryptMoved(move);
  startMovedReencrypts();
}

auto ImitatePass::refuseMissingLists(const QString &src, const QString &dest)
    -> bool {
  if (!gpgIdSigner().enabled()) {
    return false;
  }
  SkippedWalks walks;
  if (refuseSkippedGpgId(src, true, {}, &walks) ||
      refuseSkippedGpgId(dest, true, {}, &walks)) {
    return true;
  }
  if (!QFileInfo(src).isDir()) {
    return false;
  }
  // Empty ones too: the next entry saved there would take a parent's list.
  const QStringList folders =
      Util::directoriesUnder(src, Util::HiddenEntries::FilesAndFolders);
  return std::any_of(folders.cbegin(), folders.cend(),
                     [this, &walks](const QString &folder) {
                       return refuseSkippedGpgId(folder, true, {}, &walks);
                     });
}

namespace {
/**
 * @brief Whether two paths are the same, or one is inside the other.
 * @param a One path.
 * @param b The other.
 * @return true if so.
 */
auto overlap(const QString &a, const QString &b) -> bool {
#ifdef Q_OS_WIN
  constexpr auto cs = Qt::CaseInsensitive;
#else
  constexpr auto cs = Qt::CaseSensitive;
#endif
  const QString x = QDir::cleanPath(a);
  const QString y = QDir::cleanPath(b);
  return x.compare(y, cs) == 0 || x.startsWith(y + QLatin1Char('/'), cs) ||
         y.startsWith(x + QLatin1Char('/'), cs);
}
} // namespace

auto ImitatePass::refuseWhileMoving(const QString &file, const QString &title)
    -> bool {
  for (const PendingMove &move : std::as_const(m_pendingMoves)) {
    for (const QString &path : {move.src, move.destFile}) {
      if (overlap(path, file)) {
        emit critical(title,
                      tr("%1 is still being moved. Try again once that has "
                         "finished.")
                          .arg(QDir::toNativeSeparators(path)));
        return true;
      }
    }
  }
  return false;
}

auto ImitatePass::refuseOverlappingMove(const QString &src,
                                        const QString &destFile) -> bool {
  QStringList busy;
  for (const MovedReencrypt &moved : std::as_const(m_movedToReencrypt)) {
    busy << moved.scope;
  }
  for (const PendingMove &move : std::as_const(m_pendingMoves)) {
    busy << move.src << move.destFile;
  }
  if (m_reencryptActive) {
    busy << m_reencryptScope;
  }
  for (const QString &path : std::as_const(busy)) {
    if (overlap(path, src) || overlap(path, destFile)) {
      emit critical(tr("Move not started"),
                    tr("%1 is still being moved or re-encrypted. Move it "
                       "again once that has finished.")
                        .arg(QDir::toNativeSeparators(QDir::cleanPath(path))));
      return true;
    }
  }
  return false;
}

void ImitatePass::reencryptMoved(const PendingMove &move) {
  // Only a move whose git mv (or rename) succeeded: one that failed, or
  // never ran, moved nothing, and re-encrypting the destination would
  // rewrite the entry that was there. Not the source name: something may
  // be written under it again before the move settles.
  if (move.landed != true) {
    return;
  }
  const QFileInfo landed(move.destFile);
  // The name was taken while the move waited for its turn: a folder is
  // where an entry was moved to, or a moved folder holds an entry it did
  // not have. git mv puts what it moves inside a folder that has its name,
  // and reports success. What is at the name is then not the user's to
  // vouch for: not recorded as saved here, not re-encrypted. The automatic
  // push waits, as after a run that did not finish. Fewer entries is the
  // folder still: a delete queued before the move ran first. An entry
  // with other bytes is not: a write queued before the move holds it too.
  if (landed.exists() &&
      (landed.isDir() != move.folder ||
       (move.folder && holdsAnotherEntry(move.destFile, move.entries)))) {
    EntryRecord::settle(move.known, {}, false);
    holdAutoPush(move.destFile);
    emit critical(
        tr("Moved, but not where you meant"),
        tr("Something else took the name %1 while the move ran, so what "
           "you moved is inside it or beside other entries. Nothing was "
           "re-encrypted, and nothing is pushed automatically for now. "
           "Look at what is there before you move anything back.")
            .arg(QDir::toNativeSeparators(move.destFile)));
    return;
  }
  // What this device had saved it still has, here. What someone else put in
  // the folder is no more the user's for having been moved.
  const bool noted = noteLists({move.destFile});
  EntryRecord::settle(move.known, move.destFile,
                      noted && !inUnseenFolder(move.destFile, move.known));
  if (!landed.exists() || Util::isLinkedFolder(move.destFile)) {
    return;
  }
  // As `pass mv`, what moved is encrypted for the recipients where it
  // landed. Not needed when the same list applies there (a rename, a move
  // within its folder's reach) or a folder took its own list along.
  const QString toList =
      QDir::cleanPath(getGpgIdPath(move.destFile, m_settings.passStore));
  if (toList == move.fromList ||
      (move.folder &&
       toList == QDir::cleanPath(QDir(move.destFile).filePath(".gpg-id")))) {
    return;
  }
  // The entry alone, or the folder: not its neighbours, which this move
  // did not touch. One run at a time: behind the one in flight, if any.
  MovedReencrypt moved{
      QDir::cleanPath(move.destFile), {},         toList, move.fromRecipients,
      recipientsAt(move.destFile),    move.folder};
  if (std::any_of(m_movedToReencrypt.cbegin(), m_movedToReencrypt.cend(),
                  [&moved](const MovedReencrypt &queued) {
                    return queued.scope == moved.scope;
                  })) {
    return;
  }
  // What moved, by its bytes: the run in flight, and this one, may pull.
  if (moved.folder) {
    moved.entries = entryHashesUnder(moved.scope);
  } else {
    moved.entries.insert(moved.scope, entryHash(moved.scope));
  }
  m_movedToReencrypt << std::move(moved);
}

auto ImitatePass::copyDestination(const QString &src, const QString &dest,
                                  bool force) -> QString {
  const auto refuse = [this, &src](const QString &to, const QString &why) {
    emit critical(tr("Copy failed"),
                  why.isEmpty() ? tr("Could not copy %1 to %2.").arg(src, to)
                                : why);
    return QString();
  };
  // The name the copy gets, judged as Move() judges it: .gpg appended, no
  // folder entered, nothing replaced without force.
  QString why;
  QString destFile = resolveMoveDestination(src, dest, force, &why);
  if (destFile.isEmpty()) {
    return refuse(dest, why);
  }
  // A link planted under that name (dangling ones pass exists()) is not an
  // entry to write.
  if (refuseLinkedPath(destFile)) {
    return {};
  }
  // The source under another spelling of its own name: a forced copy would
  // replace the only copy with itself.
  if (QFileInfo(src) == QFileInfo(destFile)) {
    return refuse(destFile, {});
  }
  return destFile;
}

void ImitatePass::Copy(const QString src, const QString dest,
                       const bool force) {
  // Cleaned once, as in Move().
  const QString from = QDir::cleanPath(src);
  const QString to = QDir::cleanPath(dest);
  // QFile::copy reads through a link: the target's bytes would become an
  // entry of the store.
  if (refuseLinkedPath(from) || refuseLinkedPath(to)) {
    return;
  }
  if (refuseUnfinishedGitOperation() || refusePendingPull()) {
    return;
  }
  if (refuseForcedOntoFolder(from, to, force, tr("Copy failed"))) {
    return;
  }
  // As in Move(): no message box inside the transaction.
  const QString destFile = copyDestination(from, to, force);
  if (destFile.isEmpty() || refuseWhileMoving(destFile, tr("Copy failed")) ||
      refuseMissingLists(from, destFile)) {
    return;
  }
  const EntryRecord::Snapshot known = EntryRecord::snapshot(from);
  // git has no "cp": copy on disk in both modes, then stage. Synchronous and
  // atomic (Util::copyFileReplacing follows no link), so it exists before the
  // re-encryption below and a forced overwrite survives a half-way failure;
  // without force nothing is replaced, not even what appeared since the check.
  QString why;
  if (!Util::copyFileReplacing(from, destFile, force, &why)) {
    emit critical(tr("Copy failed"),
                  tr("Could not copy %1 to %2.").arg(from, destFile) + "\n" +
                      why);
    return;
  }
  // Saved here when the original was.
  const bool noted = noteLists({destFile});
  EntryRecord::settle(known, destFile,
                      noted && !inUnseenFolder(destFile, known));
  if (gitReady()) {
    TransactionHelper trans(&m_transaction, PASS_COPY);
    executeGit(GIT_COPY, {"add", "-f", "--", pgit(destFile)});
    gitCommit(destFile, QString("Copied from %1 to %2 using QtPass.")
                            .arg(commitName(from), commitName(destFile)));
  }
  const QFileInfo written(destFile);
  // The entry the user copied is re-encrypted whatever it was encrypted to,
  // while it is still that copy. Not while a run is active: its worker reads
  // the list (and refuses this one).
  const bool idle = !m_reencryptActive;
  if (idle && written.isFile()) {
    const QString copied = QDir::cleanPath(written.absoluteFilePath());
    m_reencryptTrusted = {{copied, {entryHash(copied), recipientsAt(copied)}}};
  }
  if (written.isDir()) {
    reencryptPath(written.absoluteFilePath());
  } else if (written.isFile()) {
    reencryptPath(written.dir().path());
  }
  if (idle && !m_reencryptActive) {
    m_reencryptTrusted.clear();
  }
}

void ImitatePass::executeGpg(PROCESS id, const QStringList &args, QString input,
                             bool readStdout, bool readStderr) {
  executeWrapper(id, m_settings.gpgExecutable, args, std::move(input),
                 readStdout, readStderr);
}

// useGit can be on with no gitExecutable (fresh setup, git removed later);
// handing that to the Executor used to wedge the queue (#1682).
auto ImitatePass::gitConfigured() const -> bool {
  return m_settings.useGit && !m_settings.gitExecutable.isEmpty();
}

// Tells the user once per operation why git was skipped, so the store
// silently drifting from git does not go unnoticed.
auto ImitatePass::gitReady() -> bool {
  if (m_settings.useGit && m_settings.gitExecutable.isEmpty()) {
    emit statusMsg(tr("Git executable not configured, skipping git"), 3000);
    return false;
  }
  return m_settings.useGit;
}

void ImitatePass::executeGit(PROCESS id, const QStringList &args, QString input,
                             bool readStdout, bool readStderr) {
  // Callers check gitReady() first; an empty executable that still gets here
  // is reported by the Executor instead of wedging the queue (#1682).
  executeWrapper(id, m_settings.gitExecutable, args, std::move(input),
                 readStdout, readStderr);
}

// Only PASS_* processes reach Pass::finished, so to the interface this looks
// the same as RealPass.
void ImitatePass::finished(int id, int exitCode, const QString &out,
                           const QString &err) {
  qCDebug(lcQtPass) << "Imitate Pass";
  QString error = err;
  // A move's git mv runs first in its transaction, so in order: the first
  // pending move without an answer is this one's.
  if (id == GIT_MOVE) {
    for (PendingMove &move : m_pendingMoves) {
      if (!move.landed) {
        move.landed = exitCode == 0;
        break;
      }
    }
  }
  if (id == PASS_INSERT && !m_pendingInserts.isEmpty()) {
    // Insert()'s gpg step: place the ciphertext before the queued git steps
    // run (the executor starts the next item only after this returns). On
    // failure it fails like a gpg error: git steps cancelled below.
    // No dialog here: it would spin the event loop and run git steps first.
    exitCode = placePendingInsert(exitCode, &error);
  }
  PROCESS pid = m_transaction.transactionIsOver(static_cast<PROCESS>(id));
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
        qCDebug(lcQtPass) << "No such transaction!";
        return;
      }
      pid = m_transaction.transactionIsOver(static_cast<PROCESS>(id));
    }
  }
  Pass::finished(pid, exitCode, m_transactionOutput, error);
  m_transactionOutput.clear();
  if (pid == PASS_MOVE && !m_pendingMoves.isEmpty()) {
    reencryptMoved(m_pendingMoves.dequeue());
    startMovedReencrypts();
  }
  // Failed or not: only what is gone is forgotten.
  if (pid == PASS_REMOVE && !m_pendingRemovals.isEmpty()) {
    EntryRecord::settle(m_pendingRemovals.dequeue(), {}, false);
  }
}

auto ImitatePass::placePendingInsert(int exitCode, QString *error) -> int {
  const PendingInsert pending = m_pendingInserts.dequeue();
  // The flag answers for this insert, the one whose gpg step just ended, not
  // for whichever Insert() was called last: with two inserts queued, a gpg
  // failure of the second must report written=false even though the first
  // was placed. Cleared here, before placement, and set only on success.
  m_insertPlaced = false;
  if (exitCode != 0) {
    return exitCode;
  }
  // Insert() checked the repository when the save was requested, but a
  // pull queued before it (the asynchronous Update button) may have run
  // and stopped in a conflict while this gpg step encrypted. Placing the
  // entry and committing it now would land it in the unfinished operation,
  // where `git rebase --abort` would drop it. Re-check and, if so, fail the
  // save instead of placing it; finished() cancels the queued git steps.
  const QString midOp = unfinishedGitOperationReason();
  if (!midOp.isEmpty()) {
    *error = midOp;
    return 1;
  }
  m_insertPlaced = placeEncryptedFile(pending.output, pending.file,
                                      pending.overwrite, error);
  if (!m_insertPlaced) {
    return 1;
  }
  // The lists first: what counts as saved here relies on the lists above it,
  // so one of those that is removed later must be missed, not passed over
  // for a parent's.
  if (noteLists({pending.file})) {
    EntryRecord::remember({pending.file});
  }
  tellQueuedOf(pending.file);
  return 0;
}

void ImitatePass::tellQueuedOf(const QString &file) {
  if (m_pendingMoves.isEmpty() && m_pendingRemovals.isEmpty()) {
    return;
  }
  const bool known = EntryRecord::known(file);
  for (PendingMove &move : m_pendingMoves) {
    move.known.update(file, known);
    // Part of what the folder holds when it moves, or the folder would not
    // be known again where it lands (holdsAnotherEntry()).
    if (move.folder && file.startsWith(move.src + QLatin1Char('/'))) {
      move.entries.insert(file.mid(move.src.size() + 1), entryHash(file));
    }
  }
  for (EntryRecord::Snapshot &removal : m_pendingRemovals) {
    removal.update(file, known);
  }
}

auto ImitatePass::noteLists(const QStringList &paths) -> bool {
  QString why;
  if (!gpgIdSigner().enabled() ||
      noteListsAt(paths, m_settings.passStore, &why)) {
    return true;
  }
  qCWarning(lcQtPass) << "Recipient lists not noted, not remembered as saved:"
                      << why;
  return false;
}

auto ImitatePass::placeEncryptedFile(const QString &output, const QString &file,
                                     bool overwrite, QString *error) -> bool {
  if (QFileInfo(output).size() <= 0) {
    // gpg reported success and wrote nothing: not an entry.
    *error = tr("gpg wrote no ciphertext for %1.").arg(file);
    return false;
  }
  // A link planted since the check is replaced as an entry; without
  // overwrite, anything new under the name fails the add.
  return Util::copyFileReplacing(output, file, overwrite, error);
}

void ImitatePass::beforeExecute(PROCESS id) {
  m_transaction.transactionAdd(id);
}

// PCRE, as for RealPass (see Pass::Grep). Runs on a NativeGrep thread; the
// result arrives on this thread as finishedGrep.
void ImitatePass::Grep(QString pattern, bool caseInsensitive) {
  m_grep.search(pattern, caseInsensitive, m_settings.gpgExecutable,
                m_settings.passStore, exec.environment());
}
