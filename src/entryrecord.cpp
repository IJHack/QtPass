// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements EntryRecord: a JSON file of hashed entry paths, written
 *        under a lock file as the generation record is.
 */
#include "entryrecord.h"
#include "gpgidgeneration.h"
#include "qtpasslogging.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QMutex>
#include <QSaveFile>
#include <QSet>

#include <optional>

namespace {

constexpr int kRecordFormat = 1;
/// A store's mark once its entries were taken; a release candidate of 2.0
/// stopped there.
constexpr int kSeededEntries = 1;
/// A store's mark once the recipient lists of its folders were noted too.
constexpr int kSeededLists = 2;
/// More entries than any store holds: past it a seed stops rather than
/// fill the record with a runaway tree.
constexpr int kMaxSeeded = 200000;
/// More recipient lists than any store holds. The record they are noted in
/// is read whole at every save, and holds the accepted lists of all stores:
/// a push of countless folders must not fill it.
constexpr int kMaxLists = 10000;
constexpr int kLockTimeoutMs = 2000;

/**
 * @brief The record: hashed entry paths and hashed store roots seeded.
 */
struct Record {
  QJsonObject entries; ///< Path hash to 1.
  QJsonObject stores;  ///< Store root hash to 1.
};

/**
 * @brief Read the record.
 * @return It, empty when there is none yet; nothing when it cannot be read.
 */
auto load() -> std::optional<Record> {
  const QString path = EntryRecord::recordFile();
  if (!QFileInfo::exists(path)) {
    return Record{};
  }
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    return std::nullopt;
  }
  QJsonParseError parse{};
  const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &parse);
  if (parse.error != QJsonParseError::NoError || !doc.isObject() ||
      doc.object().value(QLatin1String("format")).toInt() != kRecordFormat) {
    return std::nullopt;
  }
  return Record{doc.object().value(QLatin1String("entries")).toObject(),
                doc.object().value(QLatin1String("stores")).toObject()};
}

/**
 * @brief Write the record, owner-only, replacing it whole.
 * @param record What to write.
 * @return Whether it was written.
 */
auto save(const Record &record) -> bool {
  QJsonObject root;
  root.insert(QLatin1String("format"), kRecordFormat);
  root.insert(QLatin1String("entries"), record.entries);
  root.insert(QLatin1String("stores"), record.stores);
  QSaveFile file(EntryRecord::recordFile());
  if (!file.open(QIODevice::WriteOnly)) {
    return false;
  }
  file.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
  const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Compact);
  return file.write(bytes) == bytes.size() && file.commit();
}

/**
 * @brief Add the `*.gpg` entries in @p dir and its folders to @p found, up
 *        to @p limit. A name starting with "." is left out before the walk
 *        goes into it (.git, say, which QDir does not count as hidden on
 *        Windows), and so are links and junctions, as the tree shows them.
 * @param dir A folder.
 * @param limit At most this many entries in all.
 * @param found Receives the entries' absolute paths.
 * @param lists Receives the `.gpg-id` of each folder below @p dir that has
 *        one of its own (a regular file, no link), if not null. Not that
 *        of @p dir itself: a store root's list has no parent to fall back
 *        to, so nothing asks whether it was seen. Stops growing at one
 *        more than kMaxLists, which tells the caller there are too many.
 */
void collectEntries(const QString &dir, int limit, QStringList &found,
                    QStringList *lists = nullptr) {
  const QFileInfoList children = QDir(dir).entryInfoList(
      QDir::Dirs | QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot);
  for (const QFileInfo &child : children) {
    if (found.size() >= limit) {
      return;
    }
    // A junction is no link to Qt on Windows, so it is named here too.
    if (child.fileName().startsWith(QLatin1Char('.')) || child.isSymLink() ||
        child.isJunction()) {
      continue;
    }
    if (child.isDir()) {
      const QFileInfo list(child.absoluteFilePath() +
                           QStringLiteral("/.gpg-id"));
      if (lists != nullptr && lists->size() <= kMaxLists && list.isFile() &&
          !list.isSymLink() && !list.isJunction()) {
        *lists << list.absoluteFilePath();
      }
      collectEntries(child.absoluteFilePath(), limit, found, lists);
    } else if (child.fileName().endsWith(QLatin1String(".gpg"),
                                         Qt::CaseInsensitive)) {
      found << child.absoluteFilePath();
    }
  }
}

/**
 * @brief The entries @p path stands for: itself, or every `*.gpg` below it
 *        when it is a folder (collectEntries()).
 * @param path An entry or a folder.
 * @param limit At most this many.
 * @return Their absolute paths.
 */
auto entriesOf(const QString &path, int limit) -> QStringList {
  const QFileInfo info(path);
  if (info.isSymLink()) {
    return {};
  }
  if (!info.isDir()) {
    return {info.absoluteFilePath()};
  }
  QStringList found;
  collectEntries(path, limit, found);
  return found;
}

/**
 * @brief Why a walk of collectEntries() may have left lists out: it stops
 *        at kMaxSeeded entries, and keeps no more than kMaxLists lists.
 * @param folder The folder walked.
 * @param entries What it found.
 * @param lists The lists it found.
 * @return The reason, for the log; empty when the walk was complete.
 */
auto cutShort(const QString &folder, const QStringList &entries,
              const QStringList &lists) -> QString {
  if (entries.size() < kMaxSeeded && lists.size() <= kMaxLists) {
    return {};
  }
  return QStringLiteral("more than %1 entries or %2 recipient lists below %3")
      .arg(kMaxSeeded)
      .arg(kMaxLists)
      .arg(folder);
}

/**
 * @brief Run @p change on the record under its lock and save it.
 * @param change Edits the record; returns whether anything changed.
 */
template <typename Change> void update(Change change) {
  const QString path = EntryRecord::recordFile();
  QDir().mkpath(QFileInfo(path).absolutePath());
  QLockFile lock(path + QStringLiteral(".lock"));
  if (!lock.tryLock(kLockTimeoutMs)) {
    qCWarning(lcQtPass) << "Entry record busy, not updated:" << path;
    return;
  }
  std::optional<Record> record = load();
  if (!record) {
    qCWarning(lcQtPass) << "Entry record unreadable, not updated:" << path;
    return;
  }
  if (change(*record) && !save(*record)) {
    qCWarning(lcQtPass) << "Entry record not written:" << path;
  }
}

} // namespace

auto EntryRecord::recordFile() -> QString {
  return QFileInfo(GpgIdGeneration::recordFile()).absolutePath() +
         QStringLiteral("/QtPass-entries.json");
}

auto EntryRecord::known(const QString &entryFile) -> bool {
  return anyKnown({entryFile});
}

auto EntryRecord::anyKnown(const QStringList &entryFiles) -> bool {
  const QString path = recordFile();
  QLockFile lock(path + QStringLiteral(".lock"));
  if (!lock.tryLock(kLockTimeoutMs)) {
    return false;
  }
  // Read once, however many entries are asked about.
  const std::optional<Record> record = load();
  return record && std::any_of(entryFiles.cbegin(), entryFiles.cend(),
                               [&record](const QString &entryFile) {
                                 return record->entries.contains(
                                     GpgIdGeneration::key(entryFile));
                               });
}

void EntryRecord::remember(const QStringList &paths) {
  QStringList entries;
  for (const QString &path : paths) {
    entries << entriesOf(path, kMaxSeeded);
  }
  if (entries.isEmpty()) {
    return;
  }
  update([&entries](Record &record) {
    for (const QString &entry : std::as_const(entries)) {
      record.entries.insert(GpgIdGeneration::key(entry), 1);
    }
    return true;
  });
}

auto EntryRecord::listsBelow(const QString &folder, QString *error)
    -> std::optional<QStringList> {
  const QFileInfo info(folder);
  QStringList lists;
  if (!info.isDir() || info.isSymLink() || info.isJunction()) {
    return lists;
  }
  QStringList entries;
  collectEntries(folder, kMaxSeeded, entries, &lists);
  if (const QString why = cutShort(folder, entries, lists); !why.isEmpty()) {
    if (error != nullptr) {
      *error = why;
    }
    return std::nullopt;
  }
  return lists;
}

void EntryRecord::seedStore(const QString &storeRoot) {
  if (storeRoot.isEmpty() || !QFileInfo(storeRoot).isDir()) {
    return;
  }
  const QString store = GpgIdGeneration::key(QDir::cleanPath(storeRoot));
  // One try per store and run, the first open: a seed that could not be
  // written (the record busy or unreadable) is not retried at a later
  // init(), which may come after a pull and would take what the pull
  // brought as saved. The store then stays unseeded, and an edit asks.
  {
    static QMutex mutex;
    static QSet<QString> tried;
    const QMutexLocker locker(&mutex);
    if (tried.contains(store)) {
      return;
    }
    tried.insert(store);
  }
  update([&storeRoot, &store](Record &record) {
    const int mark = record.stores.value(store).toInt();
    if (mark >= kSeededLists) {
      return false;
    }
    // A store root may itself be a link (a synced folder): walked where it
    // points; links below it are still left out.
    const QString root = QFileInfo(storeRoot).canonicalFilePath();
    QStringList entries;
    QStringList lists;
    collectEntries(root, kMaxSeeded, entries, &lists);
    // The lists first: an entry counts as saved here only together with
    // the lists above it, or one of those could be removed unmissed and
    // the entry, still known, saved for a parent's readers. Not noted is
    // not seeded: the store stays unmarked and none of its entries is
    // known.
    QString why = cutShort(root, entries, lists);
    if (!why.isEmpty() || !GpgIdGeneration::noteSeen(lists, &why)) {
      qCWarning(lcQtPass) << "Recipient lists not noted, store not seeded:"
                          << why;
      return false;
    }
    // A store a release candidate seeded keeps the entries it took then:
    // what came in since is not known, as before.
    if (mark < kSeededEntries) {
      for (const QString &entry : std::as_const(entries)) {
        record.entries.insert(GpgIdGeneration::key(entry), 1);
      }
    }
    record.stores.insert(store, kSeededLists);
    return true;
  });
}
