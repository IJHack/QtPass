// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @ingroup keys
 * @brief EntryRecord: the entry paths this device has saved, kept outside
 *        the store.
 */
#ifndef SRC_ENTRYRECORD_H_
#define SRC_ENTRYRECORD_H_

#include <QString>
#include <QStringList>
#include <optional>

/**
 * @class EntryRecord
 * @ingroup keys
 * @brief Remembers, outside the store, which entry paths this device has
 *        saved, so an entry that appeared under a new path is told apart.
 *
 * Someone who can push to a shared store can rename a folder past its own
 * signed recipient list: its entries then fall back to a parent's list, and
 * the recipient IDs inside them, which the same person can write, say
 * nothing to trust. What they cannot write is this device's own record. A
 * rename moves every entry to a path this device never saved, and the edit
 * dialog asks before saving over such an entry.
 *
 * Paths are kept as SHA-256 of their canonical form (as GpgIdGeneration::key()
 * does), in a JSON file beside the generation record. A store is seeded once
 * with the entries it holds when first seen (trust on first use).
 */
class EntryRecord {
public:
  /**
   * @brief Whether this device saved @p entryFile, or found it there when
   *        the store was seeded.
   * @param entryFile Absolute path of a `.gpg` entry.
   * @return false also when the record cannot be read: unknown is asked
   *         about.
   */
  static auto known(const QString &entryFile) -> bool;
  /**
   * @brief Whether known() holds for at least one of @p entryFiles, with
   *        the record read once.
   * @param entryFiles Absolute paths of `.gpg` entries.
   * @return false also for no entries, and when the record cannot be read.
   */
  static auto anyKnown(const QStringList &entryFiles) -> bool;
  /**
   * @brief Record entries this device has just written.
   * @param paths Absolute paths of entries, or of folders whose entries
   *        (`*.gpg`, links and hidden folders left out) are all recorded.
   */
  static void remember(const QStringList &paths);
  /**
   * @brief The own `.gpg-id` of every folder below @p folder, walked as
   *        remember() walks it: links and names that start with a dot left
   *        out.
   * @param folder A folder; anything else has none.
   * @param error Receives why there is no answer.
   * @return Their paths, or nothing when the folder holds more lists or
   *         entries than any store does, so that some may be left out.
   */
  static auto listsBelow(const QString &folder, QString *error = nullptr)
      -> std::optional<QStringList>;
  /**
   * @brief Record every entry of a store the first time it is seen, and
   *        note the recipient list of every folder below its root
   *        (GpgIdGeneration::noteSeen()), so one removed later is missed.
   *        Later calls for the same store do nothing. Tried once per store
   *        and run: a seed that could not be written is not retried later
   *        in the run, when a pull may have brought entries in. A store
   *        seeded by a release candidate, which took no lists, gets them
   *        noted once; its entries are not taken again.
   * @param storeRoot The store's root folder.
   */
  static void seedStore(const QString &storeRoot);
  /**
   * @brief Where the record is kept.
   * @return Its absolute path.
   */
  static auto recordFile() -> QString;
};

#endif // SRC_ENTRYRECORD_H_
