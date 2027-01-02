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

#include <QList>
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
 * So the record grows only by what this device itself wrote (remember()), by
 * the first look at a store (seedStore()), and by taking along what it knew
 * already when it moves or copies an entry (settle()). Moving, copying or
 * re-encrypting an entry someone else put there is no saving of it. A path
 * this device emptied is forgotten, or what is pushed back under the old
 * name would pass for what was saved there.
 *
 * Paths are kept as SHA-256 of their canonical form (as GpgIdGeneration::key()
 * does), in a JSON file beside the generation record. A store is seeded once
 * with the entries it holds when first seen (trust on first use).
 */
class EntryRecord {
public:
  /**
   * @brief What is on the record of an entry, or of the entries in a
   *        folder, taken before a move, copy or removal and handed to
   *        settle() after it.
   */
  struct Snapshot {
    /**
     * @brief One entry.
     */
    struct Item {
      QString relative;   ///< Its path below the one taken; empty for itself.
      QString key;        ///< Its key on the record.
      bool known = false; ///< Whether it was on the record.
    };
    QString path;      ///< What was taken: an entry or a folder.
    QList<Item> items; ///< The entry, or every one in the folder.
    /**
     * @brief Take in an entry that this device wrote after the snapshot
     *        was taken and before the operation it is for ran.
     * @param entryFile The entry; one that is not at or below #path is
     *        passed over.
     * @param isKnown Whether it is on the record now.
     */
    void update(const QString &entryFile, bool isKnown);
  };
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
   * @param entryFiles Absolute paths of `.gpg` entries. A folder, a link
   *        and what is not there are left out: none of them was written.
   */
  static void remember(const QStringList &entryFiles);
  /**
   * @brief Take what the record knows of @p path, before it is moved,
   *        copied or removed: afterwards its keys can no longer be told
   *        when something else took the name.
   * @param path An entry, or a folder: hidden entries and folders in it
   *        count, links do not.
   * @return It; nothing is known when the record cannot be read.
   */
  static auto snapshot(const QString &path) -> Snapshot;
  /**
   * @brief Follow a move, copy or removal that has run. An entry that was
   *        known is known where it is now; one that was not takes away what
   *        was known of the place it landed on. A path that no longer holds
   *        what it held is forgotten. One update: a record that cannot be
   *        written leaves all as it was, which is logged.
   * @param before What was there, from snapshot().
   * @param to Where it went; empty after a removal.
   * @param carry false to know none of it at @p to, whatever was known.
   */
  static void settle(const Snapshot &before, const QString &to, bool carry);
  /**
   * @brief The own `.gpg-id` of every folder below @p folder, walked as
   *        seedStore() walks a store: links and names that start with a dot
   * left out.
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
