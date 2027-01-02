// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QScopeGuard>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

#include <filesystem>
#include <system_error>
#ifndef Q_OS_WIN
#include <unistd.h>
#endif

#include "../../../src/entryrecord.h"
#include "../../../src/gpgidgeneration.h"
#include "../../../src/pass.h"
#include "../testsettings.h"

class tst_gpgidgeneration : public QObject {
  Q_OBJECT

  static void write(const QString &path, const QByteArray &bytes) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QCOMPARE(f.write(bytes), bytes.size());
  }
  static auto gen(const std::optional<GpgIdGeneration::Header> &h) -> qint64 {
    return h ? h->generation : -1;
  }

private slots:
  void initTestCase() { isolateTestSettings(); }
  void entryRecordSeedsOnceAndRemembersWrites();
  void theRecordFollowsAMoveACopyAndARemoval();
  void entryRecordSeedsAStoreRootThatIsALink();
  void entryRecordDoesNotRetryAFailedSeed();
  void noteSeenMarksAListWithoutAcceptingIt();
  void seedNotesTheListsBelowTheStoreRoot();
  void seedThatCannotNoteTheListsSeedsNothing();
  void aStoreSeededWithoutListsGetsThemNotedOnce();
  void noteListsAtTakesEveryListUpToTheRoot();
  void moreListsThanAnyStoreHoldsAreNotNoted();
  void parseIsStrict();
  void headerRoundTripsAndIsIgnoredByTheRecipientParser();
  void folderOfIsStoreRelativeAndCanonical();
  void keyIsTheCanonicalPathHashed();
  void acceptRefusesARollbackAndRemembersTheHighest();
  void acceptTellsTwoListsOfOneGenerationApart();
  void recordWrittenDigestsTheBytesJustWritten();
  void aRecordHeldByAnotherProcessFailsClosed();
  void acceptRefusesAListWrittenForAnotherFolder();
  void folderLineIsTheBytesSigned();
  void reserveNextIsOneAboveRecordAndVerifiedDiskAndRecorded();
  void reserveNextNeverExceedsWhatParseAccepts();
  void reservationIsWrittenThrough();
  void unreadableRecordFailsClosed();
  void storeLineIsStrictAndRoundTrips();
  void acceptRefusesAListOfAnotherStore();
  void aNewListWithoutAStoreLineIsRefusedOnceTheStoreHasAnId();
  void storeIdForKeepsTakesOverOrMakesAnId();
  void malformedStorePinsFailClosed();
  void storeIdsSurviveAnOlderQtPassRewritingTheRecord();
  void aStoreIdOfAnotherStoreIsRefusedUntilAdopted();
};

/**
 * @brief No header is generation 0 (a list from pass or from before), one
 *        generation line with one folder line is that header, anything else
 *        under our name is not a list to trust.
 */
namespace {
/**
 * @brief Write a file, replacing what is there.
 * @param path The file.
 * @param bytes What it is to hold.
 * @return Whether all of it was written.
 */
auto writeFile(const QString &path, const QByteArray &bytes) -> bool {
  QFile f(path);
  return f.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
         f.write(bytes) == bytes.size();
}
/**
 * @brief Read a file.
 * @param path The file.
 * @return Its bytes; none when it cannot be read.
 */
auto readFile(const QString &path) -> QByteArray {
  QFile f(path);
  return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}
} // namespace

/**
 * @brief EntryRecord takes a store's entries once, when first seen, and
 *        after that only what this device writes: an entry that appears
 *        later under a new path (a renamed folder) is not known. Hidden
 *        folders are left out, and the record holds no plain path (scan
 *        finding ANT-2026-VO6BE4T0).
 */
void tst_gpgidgeneration::entryRecordSeedsOnceAndRemembersWrites() {
  QTemporaryDir store;
  QVERIFY(store.isValid());
  QDir root(store.path());
  QVERIFY(root.mkpath(QStringLiteral("admins")));
  QVERIFY(root.mkpath(QStringLiteral(".git")));
  const auto touch = [&root](const QString &name) {
    QFile f(root.filePath(name));
    return f.open(QIODevice::WriteOnly) && f.write("x") == 1;
  };
  QVERIFY(touch(QStringLiteral("top.gpg")));
  QVERIFY(touch(QStringLiteral("admins/root-pw.gpg")));
  QVERIFY(touch(QStringLiteral(".git/hidden.gpg")));

  EntryRecord::seedStore(store.path());
  QVERIFY(EntryRecord::known(root.filePath(QStringLiteral("top.gpg"))));
  QVERIFY(
      EntryRecord::known(root.filePath(QStringLiteral("admins/root-pw.gpg"))));
  QVERIFY(
      !EntryRecord::known(root.filePath(QStringLiteral(".git/hidden.gpg"))));

  // A rename after the seed: new paths, and a second seed adds nothing.
  QVERIFY(root.rename(QStringLiteral("admins"), QStringLiteral("admins.gpg")));
  EntryRecord::seedStore(store.path());
  const QString moved = root.filePath(QStringLiteral("admins.gpg/root-pw.gpg"));
  QVERIFY(!EntryRecord::known(moved));

  // Any of several, read once: none known, none asked, one known.
  const QString top = root.filePath(QStringLiteral("top.gpg"));
  QVERIFY(!EntryRecord::anyKnown({moved, root.filePath("nowhere.gpg")}));
  QVERIFY(!EntryRecord::anyKnown({}));
  QVERIFY(EntryRecord::anyKnown({moved, top}));

  EntryRecord::remember({moved});
  QVERIFY(EntryRecord::known(moved));
  QVERIFY(root.mkpath(QStringLiteral("copied")));
  QVERIFY(touch(QStringLiteral("copied/a.gpg")));
  // Only an entry: a folder does not vouch for what is in it.
  EntryRecord::remember({root.filePath(QStringLiteral("copied")),
                         root.filePath(QStringLiteral("copied/none.gpg"))});
  QVERIFY(!EntryRecord::known(root.filePath(QStringLiteral("copied/a.gpg"))));
  QVERIFY(
      !EntryRecord::known(root.filePath(QStringLiteral("copied/none.gpg"))));

  QFile record(EntryRecord::recordFile());
  QVERIFY(record.open(QIODevice::ReadOnly));
  const QByteArray bytes = record.readAll();
  QVERIFY2(!bytes.contains("root-pw") && !bytes.contains("admins"),
           "paths are kept hashed");
  record.close();

  // A record that cannot be read knows nothing: unknown is asked about.
  QVERIFY(record.open(QIODevice::WriteOnly | QIODevice::Truncate));
  record.write("not json");
  record.close();
  QVERIFY(!EntryRecord::known(moved));
  QVERIFY(QFile::remove(EntryRecord::recordFile()));
}

/**
 * @brief What was known of an entry goes where the entry goes, what was not
 *        known stays unknown, and a path that was emptied is forgotten: also
 *        when a link took the name, and for hidden entries and folders.
 */
void tst_gpgidgeneration::theRecordFollowsAMoveACopyAndARemoval() {
  QTemporaryDir store;
  QVERIFY(store.isValid());
  QDir root(store.path());
  const auto at = [&root](const char *name) {
    return root.filePath(QLatin1String(name));
  };
  const auto known = [&at](const char *name) {
    return EntryRecord::known(at(name));
  };
  QVERIFY(root.mkpath(QStringLiteral("web/.old")));
  for (const char *name :
       {"web/own.gpg", "web/.own.gpg", "web/.old/own.gpg", "web/other.gpg"}) {
    QVERIFY(writeFile(at(name), "x"));
  }
  EntryRecord::remember(
      {at("web/own.gpg"), at("web/.own.gpg"), at("web/.old/own.gpg")});

  // A folder moved: each entry keeps its own answer.
  EntryRecord::Snapshot taken = EntryRecord::snapshot(at("web"));
  QCOMPARE(taken.items.size(), 4);
  QVERIFY(root.rename(QStringLiteral("web"), QStringLiteral("site")));
  EntryRecord::settle(taken, at("site"), true);
  QVERIFY(known("site/own.gpg") && known("site/.own.gpg") &&
          known("site/.old/own.gpg"));
  QVERIFY(!known("site/other.gpg"));
  // What is put back under the old names was not saved here.
  QVERIFY(root.mkpath(QStringLiteral("web/.old")));
  for (const char *name : {"web/own.gpg", "web/.own.gpg", "web/.old/own.gpg"}) {
    QVERIFY(writeFile(at(name), "x"));
    QVERIFY2(!known(name), name);
  }

  // Saved after the folder was looked at, before it was moved: a new entry,
  // and one that was not known until then. One elsewhere is no part of it.
  QVERIFY(root.mkpath(QStringLiteral("late")));
  QVERIFY(root.mkpath(QStringLiteral("later")));
  QVERIFY(writeFile(at("late/old.gpg"), "x"));
  taken = EntryRecord::snapshot(at("late"));
  for (const char *name : {"late/old.gpg", "late/new.gpg", "later/x.gpg"}) {
    QVERIFY(writeFile(at(name), "y"));
    EntryRecord::remember({at(name)});
    taken.update(at(name), true);
  }
  QCOMPARE(taken.items.size(), 2);
  QVERIFY(root.rename(QStringLiteral("late"), QStringLiteral("there")));
  EntryRecord::settle(taken, at("there"), true);
  QVERIFY(known("there/old.gpg") && known("there/new.gpg"));
  QVERIFY(!known("late/old.gpg") && !known("late/new.gpg"));
  QVERIFY(known("later/x.gpg"));
  // Replaced by one that is not known, before the folder moved back.
  taken = EntryRecord::snapshot(at("there"));
  taken.update(at("there/old.gpg"), false);
  QVERIFY(root.rename(QStringLiteral("there"), QStringLiteral("back")));
  EntryRecord::settle(taken, at("back"), true);
  QVERIFY(!known("back/old.gpg") && known("back/new.gpg"));

  // A copy leaves the original known.
  taken = EntryRecord::snapshot(at("site/own.gpg"));
  QCOMPARE(taken.items.size(), 1);
  QVERIFY(QFile::copy(at("site/own.gpg"), at("site/copy.gpg")));
  EntryRecord::settle(taken, at("site/copy.gpg"), true);
  QVERIFY(known("site/own.gpg") && known("site/copy.gpg"));

  // An entry not known, over one that was: what is there now is not known.
  taken = EntryRecord::snapshot(at("site/other.gpg"));
  QVERIFY(QFile::remove(at("site/copy.gpg")));
  QVERIFY(QFile::copy(at("site/other.gpg"), at("site/copy.gpg")));
  EntryRecord::settle(taken, at("site/copy.gpg"), true);
  QVERIFY(!known("site/copy.gpg"));
  // Nor is a known one that is not to be carried.
  taken = EntryRecord::snapshot(at("site/own.gpg"));
  EntryRecord::settle(taken, at("site/copy.gpg"), false);
  QVERIFY(known("site/own.gpg") && !known("site/copy.gpg"));

  // A removal that removed only some of a folder forgets only those.
  taken = EntryRecord::snapshot(at("site"));
  QVERIFY(QFile::remove(at("site/.own.gpg")));
  EntryRecord::settle(taken, {}, false);
  QVERIFY(known("site/own.gpg") && known("site/.old/own.gpg"));
  QVERIFY(writeFile(at("site/.own.gpg"), "x"));
  QVERIFY(!known("site/.own.gpg"));

#ifndef Q_OS_WIN
  // A link in place of the entry is not the entry: its path is forgotten,
  // and what the link points to keeps its own answer.
  taken = EntryRecord::snapshot(at("site/own.gpg"));
  QVERIFY(QFile::rename(at("site/own.gpg"), at("site/away.gpg")));
  QVERIFY(QFile::link(at("site/.old/own.gpg"), at("site/own.gpg")));
  EntryRecord::settle(taken, at("site/away.gpg"), true);
  QVERIFY(known("site/away.gpg") && known("site/.old/own.gpg"));
  QVERIFY(EntryRecord::snapshot(at("site/own.gpg")).items.isEmpty());
  QVERIFY(QFile::remove(at("site/own.gpg")));
  QVERIFY(writeFile(at("site/own.gpg"), "x"));
  QVERIFY(!known("site/own.gpg"));
#endif

  // A record that cannot be read: nothing is known, so nothing is carried.
  const QByteArray good = readFile(EntryRecord::recordFile());
  QVERIFY(writeFile(EntryRecord::recordFile(), "not json"));
  taken = EntryRecord::snapshot(at("site/.old/own.gpg"));
  QCOMPARE(taken.items.size(), 1);
  QVERIFY(!taken.items.first().known);
  QVERIFY(writeFile(EntryRecord::recordFile(), good));
  QVERIFY(known("site/.old/own.gpg"));
  QVERIFY(QFile::remove(EntryRecord::recordFile()));
}

/**
 * @brief A store root that is itself a link (a synced folder) is walked
 *        where it points: its entries are seeded, not passed over (scan
 *        finding ANT-2026-VO6BE4T0).
 */
void tst_gpgidgeneration::entryRecordSeedsAStoreRootThatIsALink() {
#ifdef Q_OS_WIN
  QSKIP("needs a symbolic link");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  QDir dir(tmp.path());
  QVERIFY(dir.mkpath(QStringLiteral("real/web")));
  {
    QFile f(dir.filePath(QStringLiteral("real/web/site.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly) && f.write("x") == 1);
  }
  const QString link = dir.filePath(QStringLiteral("store"));
  QVERIFY(QFile::link(dir.filePath(QStringLiteral("real")), link));
  EntryRecord::seedStore(link);
  QVERIFY(EntryRecord::known(link + QStringLiteral("/web/site.gpg")));
#endif
}

/**
 * @brief A first seed that cannot take the record's lock is not retried
 *        later in the run: a later seed could take entries a pull brought
 *        in as saved. The store stays unseeded, so its entries are unknown
 *        and an edit asks (scan finding ANT-2026-VO6BE4T0).
 */
void tst_gpgidgeneration::entryRecordDoesNotRetryAFailedSeed() {
  QTemporaryDir store;
  QVERIFY(store.isValid());
  QDir root(store.path());
  {
    QFile f(root.filePath(QStringLiteral("old.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly) && f.write("x") == 1);
  }
  QDir().mkpath(QFileInfo(EntryRecord::recordFile()).absolutePath());
  {
    QLockFile busy(EntryRecord::recordFile() + QStringLiteral(".lock"));
    QVERIFY(busy.tryLock(0));
    EntryRecord::seedStore(store.path());
  }
  // A pull brings an entry in; a later init() seeds again.
  {
    QFile f(root.filePath(QStringLiteral("pulled.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly) && f.write("x") == 1);
  }
  EntryRecord::seedStore(store.path());
  QVERIFY(!EntryRecord::known(root.filePath(QStringLiteral("pulled.gpg"))));
  QVERIFY(!EntryRecord::known(root.filePath(QStringLiteral("old.gpg"))));
}

/**
 * @brief noteSeen() puts a list on the record without accepting it: seen()
 *        turns true and nothing else changes. A list on the record keeps
 *        its generation and digest, nothing new is nothing written, a held
 *        record notes nothing, and a noted list is accepted afterwards as
 *        one never seen is, with or without a header.
 */
void tst_gpgidgeneration::noteSeenMarksAListWithoutAcceptingIt() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString store = dir.path();
  const QDir root(store);
  const auto makeList = [&root](const char *folder) {
    return root.mkpath(QLatin1String(folder))
               ? root.filePath(QLatin1String(folder) +
                               QStringLiteral("/.gpg-id"))
               : QString();
  };
  const QString a = makeList("a");
  const QString b = makeList("b");
  const QString c = makeList("c");
  const QString d = makeList("d");
  const QString e = makeList("e");
  QVERIFY(!e.isEmpty());
  using Verdict = GpgIdGeneration::Verdict;
  const QByteArray accepted =
      GpgIdGeneration::withHeader(3, QStringLiteral("a"), "ALICE\n");
  QCOMPARE(GpgIdGeneration::accept(a, accepted, store), Verdict::Accepted);

  // Nothing new: nothing written.
  const QByteArray before = readFile(GpgIdGeneration::recordFile());
  QVERIFY(!before.isEmpty());
  QVERIFY(GpgIdGeneration::noteSeen({}));
  QVERIFY(GpgIdGeneration::noteSeen({a}));
  QCOMPARE(readFile(GpgIdGeneration::recordFile()), before);

  QCOMPARE(GpgIdGeneration::seen(b), std::optional<bool>(false));
  QVERIFY(GpgIdGeneration::noteSeen({a, b, c, d}));
  for (const QString &noted : {b, c, d}) {
    QCOMPARE(GpgIdGeneration::seen(noted), std::optional<bool>(true));
    QCOMPARE(GpgIdGeneration::remembered(noted), std::optional<qint64>(0));
  }
  // What was on the record is as it was: the generation, and the bytes.
  QCOMPARE(GpgIdGeneration::remembered(a), std::optional<qint64>(3));
  QCOMPARE(GpgIdGeneration::accept(a, accepted, store), Verdict::Accepted);
  QCOMPARE(GpgIdGeneration::accept(
               a,
               GpgIdGeneration::withHeader(3, QStringLiteral("a"), "MALLORY\n"),
               store),
           Verdict::Conflict);

  // A noted list is no accepted one: any list there is taken as a first.
  QCOMPARE(GpgIdGeneration::accept(b, "ALICE\n", store), Verdict::Accepted);
  QCOMPARE(GpgIdGeneration::accept(b, "BOB\n", store), Verdict::Accepted);
  QCOMPARE(GpgIdGeneration::accept(
               c,
               GpgIdGeneration::withHeader(1, QStringLiteral("c"), "ALICE\n"),
               store),
           Verdict::Accepted);
  QCOMPARE(GpgIdGeneration::remembered(c), std::optional<qint64>(1));
  QCOMPARE(GpgIdGeneration::reserveNext(d, std::nullopt),
           std::optional<qint64>(1));

  // A record someone else holds: nothing is noted, and the caller is told.
  QString why;
  {
    QLockFile other(GpgIdGeneration::recordFile() + QStringLiteral(".lock"));
    QVERIFY(other.tryLock(0));
    QVERIFY(!GpgIdGeneration::noteSeen({e}, &why));
  }
  QVERIFY2(why.contains(QStringLiteral("locked")), qPrintable(why));
  QCOMPARE(GpgIdGeneration::seen(e), std::optional<bool>(false));
}

/**
 * @brief The first seed notes the recipient list of every folder below the
 *        store root, so one that is removed before this device used it is
 *        missed: the walk up from an entry there stops at it instead of
 *        going on to a parent's list. Not the root's own list, not a link
 *        under the name, not a list in a folder the walk leaves out.
 */
void tst_gpgidgeneration::seedNotesTheListsBelowTheStoreRoot() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString store = dir.path();
  const QDir root(store);
  QVERIFY(root.mkpath(QStringLiteral("admins/ci")));
  QVERIFY(root.mkpath(QStringLiteral("plain")));
  QVERIFY(root.mkpath(QStringLiteral("linked")));
  QVERIFY(root.mkpath(QStringLiteral(".hidden")));
  for (const char *name :
       {"top.gpg", "admins/root-pw.gpg", "admins/ci/deploy.gpg", "plain/x.gpg",
        ".gpg-id", "admins/.gpg-id", "admins/ci/.gpg-id", ".hidden/.gpg-id"}) {
    QVERIFY(writeFile(root.filePath(QLatin1String(name)), "ALICE\n"));
  }
#ifndef Q_OS_WIN
  // A link is nobody's own list. It points at the root's, whose key the
  // record would then hold.
  QVERIFY(QFile::link(root.filePath(QStringLiteral(".gpg-id")),
                      root.filePath(QStringLiteral("linked/.gpg-id"))));
#endif
  const QString admins = root.filePath(QStringLiteral("admins/.gpg-id"));
  const QString ci = root.filePath(QStringLiteral("admins/ci/.gpg-id"));
  QCOMPARE(GpgIdGeneration::seen(admins), std::optional<bool>(false));

  EntryRecord::seedStore(store);
  QCOMPARE(GpgIdGeneration::seen(admins), std::optional<bool>(true));
  QCOMPARE(GpgIdGeneration::seen(ci), std::optional<bool>(true));
  QCOMPARE(GpgIdGeneration::seen(root.filePath(QStringLiteral(".gpg-id"))),
           std::optional<bool>(false));
  QCOMPARE(
      GpgIdGeneration::seen(root.filePath(QStringLiteral(".hidden/.gpg-id"))),
      std::optional<bool>(false));
  QCOMPARE(
      GpgIdGeneration::seen(root.filePath(QStringLiteral("plain/.gpg-id"))),
      std::optional<bool>(false));
  QVERIFY(
      EntryRecord::known(root.filePath(QStringLiteral("admins/root-pw.gpg"))));

  // Removed without this device ever having used it: missed all the same,
  // for an entry the seed took and for a new one.
  const QString entry = root.filePath(QStringLiteral("admins/root-pw.gpg"));
  QCOMPARE(Pass::skippedGpgId(entry, store), std::optional<QString>());
  QVERIFY(QFile::remove(admins));
  QCOMPARE(Pass::skippedGpgId(entry, store), std::optional<QString>(admins));
  QCOMPARE(Pass::skippedGpgId(root.filePath(QStringLiteral("admins/new.gpg")),
                              store),
           std::optional<QString>(admins));
  // The folder below has its own list, and one that never had a list still
  // takes its parent's.
  QCOMPARE(Pass::skippedGpgId(
               root.filePath(QStringLiteral("admins/ci/deploy.gpg")), store),
           std::optional<QString>());
  QCOMPARE(
      Pass::skippedGpgId(root.filePath(QStringLiteral("plain/x.gpg")), store),
      std::optional<QString>());
}

/**
 * @brief A seed that cannot note the lists takes no entry either and leaves
 *        the store unmarked: an entry known without the lists above it is
 *        what lets a list be removed unmissed. Every entry is then asked
 *        about, and the seed is not tried again in this run.
 */
void tst_gpgidgeneration::seedThatCannotNoteTheListsSeedsNothing() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString store = dir.path();
  const QDir root(store);
  QVERIFY(root.mkpath(QStringLiteral("admins")));
  const QString list = root.filePath(QStringLiteral("admins/.gpg-id"));
  const QString entry = root.filePath(QStringLiteral("admins/root-pw.gpg"));
  QVERIFY(writeFile(list, "ALICE\n"));
  QVERIFY(writeFile(entry, "x"));
  QDir().mkpath(QFileInfo(GpgIdGeneration::recordFile()).absolutePath());
  {
    QLockFile busy(GpgIdGeneration::recordFile() + QStringLiteral(".lock"));
    QVERIFY(busy.tryLock(0));
    EntryRecord::seedStore(store);
  }
  QVERIFY(!EntryRecord::known(entry));
  QCOMPARE(GpgIdGeneration::seen(list), std::optional<bool>(false));
  const QString mark = GpgIdGeneration::key(QDir::cleanPath(store));
  QVERIFY(!QJsonDocument::fromJson(readFile(EntryRecord::recordFile()))
               .object()
               .value(QLatin1String("stores"))
               .toObject()
               .contains(mark));
  EntryRecord::seedStore(store);
  QVERIFY(!EntryRecord::known(entry));
}

/**
 * @brief A store that a release candidate of 2.0 seeded has its entries on
 *        the record and none of its lists. Its lists are noted once, at the
 *        next open; an entry that came in since stays unknown, as it was.
 */
void tst_gpgidgeneration::aStoreSeededWithoutListsGetsThemNotedOnce() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString store = dir.path();
  const QDir root(store);
  QVERIFY(root.mkpath(QStringLiteral("admins")));
  const QString list = root.filePath(QStringLiteral("admins/.gpg-id"));
  const QString seeded = root.filePath(QStringLiteral("admins/root-pw.gpg"));
  const QString since = root.filePath(QStringLiteral("admins/pulled.gpg"));
  QVERIFY(writeFile(list, "ALICE\n"));
  QVERIFY(writeFile(seeded, "x"));
  QVERIFY(writeFile(since, "x"));
  // The record as the release candidate left it: the entry, and the store
  // marked 1. What other tests put there stays.
  const QString mark = GpgIdGeneration::key(QDir::cleanPath(store));
  QDir().mkpath(QFileInfo(EntryRecord::recordFile()).absolutePath());
  QJsonObject record =
      QJsonDocument::fromJson(readFile(EntryRecord::recordFile())).object();
  QJsonObject entries = record.value(QLatin1String("entries")).toObject();
  QJsonObject stores = record.value(QLatin1String("stores")).toObject();
  entries.insert(GpgIdGeneration::key(seeded), 1);
  stores.insert(mark, 1);
  record.insert(QLatin1String("format"), 1);
  record.insert(QLatin1String("entries"), entries);
  record.insert(QLatin1String("stores"), stores);
  QVERIFY(writeFile(EntryRecord::recordFile(),
                    QJsonDocument(record).toJson(QJsonDocument::Compact)));
  QVERIFY(EntryRecord::known(seeded));
  QCOMPARE(GpgIdGeneration::seen(list), std::optional<bool>(false));

  EntryRecord::seedStore(store);
  QCOMPARE(GpgIdGeneration::seen(list), std::optional<bool>(true));
  QVERIFY(EntryRecord::known(seeded));
  QVERIFY(!EntryRecord::known(since));
  QCOMPARE(QJsonDocument::fromJson(readFile(EntryRecord::recordFile()))
               .object()
               .value(QLatin1String("stores"))
               .toObject()
               .value(mark)
               .toInt(),
           2);
}

/**
 * @brief A save notes every list from the entry's folder up to the store
 *        root, not only the one its readers come from: the list of a folder
 *        above, which arrived after the first open and was never used
 *        here, is missed once removed, so a new entry there does not go to
 *        the root's readers.
 */
void tst_gpgidgeneration::noteListsAtTakesEveryListUpToTheRoot() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString store = dir.path();
  const QDir root(store);
  QVERIFY(root.mkpath(QStringLiteral("admins/ci")));
  QVERIFY(root.mkpath(QStringLiteral("other")));
  for (const char *name :
       {".gpg-id", "admins/.gpg-id", "admins/ci/.gpg-id", "other/.gpg-id"}) {
    QVERIFY(writeFile(root.filePath(QLatin1String(name)), "ALICE\n"));
  }
  const QString admins = root.filePath(QStringLiteral("admins/.gpg-id"));
  const QString attack = root.filePath(QStringLiteral("admins/attack.gpg"));
  QVERIFY(Pass::noteListsAt(
      {root.filePath(QStringLiteral("admins/ci/deploy.gpg"))}, store));
  QCOMPARE(GpgIdGeneration::seen(admins), std::optional<bool>(true));
  QCOMPARE(
      GpgIdGeneration::seen(root.filePath(QStringLiteral("admins/ci/.gpg-id"))),
      std::optional<bool>(true));
  QCOMPARE(GpgIdGeneration::seen(root.filePath(QStringLiteral(".gpg-id"))),
           std::optional<bool>(false));
  QCOMPARE(
      GpgIdGeneration::seen(root.filePath(QStringLiteral("other/.gpg-id"))),
      std::optional<bool>(false));
  QVERIFY(QFile::remove(admins));
  QCOMPARE(Pass::skippedGpgId(attack, store), std::optional<QString>(admins));

#ifndef Q_OS_WIN
  // A link under the name is nobody's own list: what it points at is not
  // noted for it.
  QVERIFY(root.mkpath(QStringLiteral("linked")));
  QVERIFY(QFile::link(root.filePath(QStringLiteral("other/.gpg-id")),
                      root.filePath(QStringLiteral("linked/.gpg-id"))));
  QVERIFY(Pass::noteListsAt({root.filePath(QStringLiteral("linked/x.gpg"))},
                            store));
  QCOMPARE(
      GpgIdGeneration::seen(root.filePath(QStringLiteral("other/.gpg-id"))),
      std::optional<bool>(false));
#endif

  // A folder stands for what is in it too: the lists that came along with
  // a moved one. Not those beside it.
  QVERIFY(root.mkpath(QStringLiteral("moved/deep")));
  QVERIFY(root.mkpath(QStringLiteral("beside")));
  for (const char *name :
       {"moved/.gpg-id", "moved/deep/.gpg-id", "beside/.gpg-id"}) {
    QVERIFY(writeFile(root.filePath(QLatin1String(name)), "ALICE\n"));
  }
  QVERIFY(Pass::noteListsAt({root.filePath(QStringLiteral("moved"))}, store));
  for (const char *name : {"moved/.gpg-id", "moved/deep/.gpg-id"}) {
    QCOMPARE(GpgIdGeneration::seen(root.filePath(QLatin1String(name))),
             std::optional<bool>(true));
  }
  QCOMPARE(
      GpgIdGeneration::seen(root.filePath(QStringLiteral("beside/.gpg-id"))),
      std::optional<bool>(false));

  // An entry in the store root has no list to note, and that is no failure.
  QVERIFY(Pass::noteListsAt({root.filePath(QStringLiteral("top.gpg"))}, store));
  // A held record is one: the caller then does not count the entry as saved.
  QLockFile other(GpgIdGeneration::recordFile() + QStringLiteral(".lock"));
  QVERIFY(other.tryLock(0));
  QVERIFY(!Pass::noteListsAt({root.filePath(QStringLiteral("other/x.gpg"))},
                             store));
}

/**
 * @brief A store with more recipient lists than any real one holds, as a
 *        push could make it, is neither seeded nor noted in part: leaving
 *        some out without a word would let those be removed unmissed, and
 *        noting all would slow every later save on this device.
 */
void tst_gpgidgeneration::moreListsThanAnyStoreHoldsAreNotNoted() {
#ifdef Q_OS_WIN
  QSKIP("making ten thousand folders takes too long there");
#else
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString store = dir.path();
  const QDir root(store);
  for (int i = 0; i <= 10000; ++i) {
    const QString folder = QStringLiteral("f%1").arg(i);
    QVERIFY(root.mkdir(folder));
    QVERIFY(writeFile(root.filePath(folder + QStringLiteral("/.gpg-id")), "A"));
  }
  const QString entry = root.filePath(QStringLiteral("f0/x.gpg"));
  QVERIFY(writeFile(entry, "x"));
  const QString list = root.filePath(QStringLiteral("f0/.gpg-id"));
  EntryRecord::seedStore(store);
  QVERIFY(!EntryRecord::known(entry));
  QCOMPARE(GpgIdGeneration::seen(list), std::optional<bool>(false));
  QString why;
  QVERIFY(!Pass::noteListsAt({store}, store, &why));
  QVERIFY2(why.contains(QStringLiteral("10000")), qPrintable(why));
  // One fewer is not too many.
  QVERIFY(QFile::remove(root.filePath(QStringLiteral("f10000/.gpg-id"))));
  QCOMPARE(EntryRecord::listsBelow(store).value_or(QStringList()).size(),
           10000);
#endif
}

void tst_gpgidgeneration::parseIsStrict() {
  QString err;
  QCOMPARE(gen(GpgIdGeneration::parse("ALICE\nBOB\n")), 0);
  QCOMPARE(gen(GpgIdGeneration::parse("")), 0);
  QCOMPARE(gen(GpgIdGeneration::parse("# just a comment\nALICE\n")), 0);
  QVERIFY(!GpgIdGeneration::parse("ALICE\n")->folder.has_value());
  const auto ok = GpgIdGeneration::parse(
      "# QtPass-GpgId-Generation: 17\n# QtPass-GpgId-Folder: .\nALICE\n");
  QCOMPARE(gen(ok), 17);
  QCOMPARE(ok->folder, std::optional<QString>(QStringLiteral(".")));
  const auto crlf = GpgIdGeneration::parse(
      "ALICE\n# QtPass-GpgId-Folder: work/mail\r\n# QtPass-GpgId-Generation: "
      "3\r\n");
  QCOMPARE(gen(crlf), 3);
  QCOMPARE(crlf->folder, std::optional<QString>(QStringLiteral("work/mail")));
  QCOMPARE(gen(GpgIdGeneration::parse("# QtPass-GpgId-Generation: "
                                      "999999999999999999\n# "
                                      "QtPass-GpgId-Folder: .\n")),
           999999999999999999LL);
  const char *bad[] = {
      "# QtPass-GpgId-Generation: banana\n# QtPass-GpgId-Folder: .\n",
      "# QtPass-GpgId-Generation: -1\n# QtPass-GpgId-Folder: .\n",
      "# QtPass-GpgId-Generation: 17 \n# QtPass-GpgId-Folder: .\n",
      "# QtPass-GpgId-Generation: 1999999999999999999\n# QtPass-GpgId-Folder: "
      ".\n",
      "# QtPass-GpgId-Generation:17\n# QtPass-GpgId-Folder: .\n",
      "# QtPass-GpgId-Generation: \n# QtPass-GpgId-Folder: .\n",
      "# QtPass-GpgId-Generation: 1\n# QtPass-GpgId-Generation: 2\n# "
      "QtPass-GpgId-Folder: .\n",
      "# QtPass-GpgId-Generation: 5\n# QtPass-GpgId-Folder: .\n# "
      "QtPass-GpgId-Folder: .\n",
      "# QtPass-GpgId-Generation\n",
      "# QtPass-GpgId-Generation: 0x10\n# QtPass-GpgId-Folder: .\n",
      "# QtPass-GpgId-Generation: 7\n",
      "# QtPass-GpgId-Folder: \n# QtPass-GpgId-Generation: 7\n",
      "# QtPass-GpgId-Something: 7\n",
      // A folder that would not survive being written back (found by
      // fuzz_gpgid): "\r\r\n" leaves a \r in it, a tab or DEL is no name.
      "# QtPass-GpgId-Generation: 7\n# QtPass-GpgId-Folder: 7w]\r\r\n",
      "# QtPass-GpgId-Generation: 7\n# QtPass-GpgId-Folder: a\tb\n",
      "# QtPass-GpgId-Generation: 7\n# QtPass-GpgId-Folder: a\x7f\n",
  };
  for (const char *b : bad) {
    err.clear();
    QVERIFY2(!GpgIdGeneration::parse(b, &err).has_value(), b);
    QVERIFY2(!err.isEmpty(), b);
  }
  const QByteArray nul("# QtPass-GpgId-Generation: 7\n# QtPass-GpgId-Folder: "
                       "a\0b\n",
                       56);
  err.clear();
  QVERIFY(!GpgIdGeneration::parse(nul, &err).has_value());
  QVERIFY(!err.isEmpty());
  // A folder line alone (no generation) is odd but not a lie about
  // freshness; it parses as generation 0 with a folder.
  const auto folderOnly = GpgIdGeneration::parse("# QtPass-GpgId-Folder: x\n");
  QCOMPARE(gen(folderOnly), 0);
}

/**
 * @brief The header QtPass writes parses back, and is comments to the
 *        recipient parser, as it is to pass 1.7.4 and later.
 */
void tst_gpgidgeneration::headerRoundTripsAndIsIgnoredByTheRecipientParser() {
  const QByteArray list = GpgIdGeneration::withHeader(
      42, QStringLiteral("work/mail"), "ALICE\nBOB\n");
  QCOMPARE(list,
           QByteArrayLiteral("# QtPass-GpgId-Generation: 42\n# "
                             "QtPass-GpgId-Folder: work/mail\nALICE\nBOB\n"));
  const auto header = GpgIdGeneration::parse(list);
  QCOMPARE(gen(header), 42);
  QCOMPARE(header->folder, std::optional<QString>(QStringLiteral("work/mail")));
  QCOMPARE(Pass::parseRecipients(list, QStringLiteral("test")),
           (QStringList{QStringLiteral("ALICE"), QStringLiteral("BOB")}));
}

/// The folder a list is bound to: `.` at the root, `/`-separated below, the
/// same through a link or a `..`, nothing outside the store or through a
/// name with a line break.
void tst_gpgidgeneration::folderOfIsStoreRelativeAndCanonical() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QDir root(dir.path());
  QVERIFY(root.mkpath(QStringLiteral("store/work/mail")));
  QVERIFY(root.mkpath(QStringLiteral("elsewhere")));
  const QString store = root.filePath(QStringLiteral("store"));
  QCOMPARE(GpgIdGeneration::folderOf(store + "/.gpg-id", store),
           std::optional<QString>(QStringLiteral(".")));
  QCOMPARE(GpgIdGeneration::folderOf(store + "/.gpg-id", store + "/"),
           std::optional<QString>(QStringLiteral(".")));
  QCOMPARE(GpgIdGeneration::folderOf(store + "/work/mail/.gpg-id", store),
           std::optional<QString>(QStringLiteral("work/mail")));
  QCOMPARE(
      GpgIdGeneration::folderOf(store + "/work/../work/mail/.gpg-id", store),
      std::optional<QString>(QStringLiteral("work/mail")));
  QVERIFY(!GpgIdGeneration::folderOf(
               root.filePath(QStringLiteral("elsewhere/.gpg-id")), store)
               .has_value());
#ifndef Q_OS_WIN
  QVERIFY(QFile::link(store, root.filePath(QStringLiteral("link"))));
  QCOMPARE(GpgIdGeneration::folderOf(
               root.filePath(QStringLiteral("link/work/mail/.gpg-id")), store),
           std::optional<QString>(QStringLiteral("work/mail")));
  // A line break would end the folder line; what follows it would be read
  // as a recipient of the signed list.
  const QString broken = QStringLiteral("store/x\nEVE");
  QVERIFY(root.mkpath(broken));
  QVERIFY(!GpgIdGeneration::folderOf(
               root.filePath(broken + QStringLiteral("/.gpg-id")), store)
               .has_value());
  // Nor any other control character: parse() would refuse the list.
  for (const QString &name :
       {QStringLiteral("store/x\rEVE"), QStringLiteral("store/x\tEVE"),
        QStringLiteral("store/x") + QChar(0x7f) + QStringLiteral("EVE")}) {
    QVERIFY(root.mkpath(name));
    QVERIFY2(!GpgIdGeneration::folderOf(
                  root.filePath(name + QStringLiteral("/.gpg-id")), store)
                  .has_value(),
             qPrintable(name));
  }
#endif
}

/**
 * @brief Spelling does not matter: the key is a hash of the canonical path,
 *        so a trailing separator, a `..` or a link on the way name the same
 *        state, and a file that does not exist yet still has a key.
 */
void tst_gpgidgeneration::keyIsTheCanonicalPathHashed() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QDir root(dir.path());
  QVERIFY(root.mkpath(QStringLiteral("store/sub")));
  const QString file = root.filePath(QStringLiteral("store/.gpg-id"));
  write(file, "ALICE\n");
  const QString key = GpgIdGeneration::key(file);
  QCOMPARE(key.size(), 64);
  QCOMPARE(GpgIdGeneration::key(
               root.filePath(QStringLiteral("store/sub/../.gpg-id"))),
           key);
  QCOMPARE(
      GpgIdGeneration::key(root.filePath(QStringLiteral("store//.gpg-id"))),
      key);
#ifndef Q_OS_WIN
  QVERIFY(QFile::link(root.filePath(QStringLiteral("store")),
                      root.filePath(QStringLiteral("link"))));
  QCOMPARE(GpgIdGeneration::key(root.filePath(QStringLiteral("link/.gpg-id"))),
           key);
#endif
  QVERIFY(GpgIdGeneration::key(
              root.filePath(QStringLiteral("store/sub/.gpg-id"))) != key);
  const QString fresh =
      GpgIdGeneration::key(root.filePath(QStringLiteral("store/new/.gpg-id")));
  QCOMPARE(fresh.size(), 64);
  QVERIFY(fresh != key);
}

/**
 * @brief First sight is accepted (nothing to compare against), a higher
 *        generation is accepted and remembered, an equal one is accepted, a
 *        lower one is refused with a reason that names both numbers and
 *        warns about the preselected recipients, an equal one with other
 *        bytes is a conflict while the same bytes pass again, a headerless
 *        one is refused as unbound with its own explanation while one with
 *        only a folder line is an ordinary rollback, a malformed one is
 *        refused, and a reservation climbs above the refused one.
 */
void tst_gpgidgeneration::acceptRefusesARollbackAndRemembersTheHighest() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString store = dir.path();
  const QString file = QDir(store).filePath(QStringLiteral(".gpg-id"));
  const auto list = [](qint64 g, const char *who) {
    return GpgIdGeneration::withHeader(g, QStringLiteral("."), who);
  };
  write(file, list(17, "ALICE\n"));
  QString why;
  QCOMPARE(GpgIdGeneration::remembered(file), std::optional<qint64>(0));
  QVERIFY(GpgIdGeneration::accept(file, list(17, "ALICE\n"), store, &why) ==
          GpgIdGeneration::Verdict::Accepted);
  QCOMPARE(GpgIdGeneration::remembered(file), std::optional<qint64>(17));
  QVERIFY(GpgIdGeneration::accept(file, list(18, "ALICE\nBOB\n"), store) ==
          GpgIdGeneration::Verdict::Accepted);
  QCOMPARE(GpgIdGeneration::remembered(file), std::optional<qint64>(18));
  why.clear();
  QVERIFY2(GpgIdGeneration::accept(file, list(18, "ALICE\nCAROL\n"), store,
                                   &why) == GpgIdGeneration::Verdict::Conflict,
           "two devices both making 18 from 17 is git's conflict; the one "
           "that accepted the first 18 does not take the other for it");
  QVERIFY2(why.contains(QStringLiteral("generation 18")) &&
               why.contains(QStringLiteral("same generation")) &&
               why.contains(QStringLiteral("Git")) &&
               why.contains(QStringLiteral("Users")) &&
               why.contains(GpgIdGeneration::recordFile()),
           qPrintable(why));
  QVERIFY2(GpgIdGeneration::accept(file, list(18, "ALICE\nBOB\n"), store) ==
               GpgIdGeneration::Verdict::Accepted,
           "the same 18 again is the same list");
  why.clear();
  QCOMPARE(GpgIdGeneration::accept(file, list(17, "ALICE\nBOB\n"), store, &why),
           GpgIdGeneration::Verdict::Rollback);
  QVERIFY2(why.contains(QStringLiteral("generation 17")) &&
               why.contains(QStringLiteral("generation 18")) &&
               why.contains(QStringLiteral("Users")) &&
               why.contains(QStringLiteral("preselected")) &&
               why.contains(GpgIdGeneration::recordFile()),
           qPrintable(why));
  why.clear();
  QVERIFY2(GpgIdGeneration::accept(file, "ALICE\nBOB\n", store, &why) ==
               GpgIdGeneration::Verdict::Unbound,
           "a list from before generations existed, or from pass, is below, "
           "and with no folder line it is nobody's rollback to recover");
  QVERIFY2(why.contains(QStringLiteral("no generation line")) &&
               why.contains(QStringLiteral("pass")) &&
               why.contains(QStringLiteral("another folder")) &&
               why.contains(QStringLiteral("afresh")) &&
               !why.contains(QStringLiteral("preselected")),
           qPrintable(why));
  why.clear();
  QVERIFY2(GpgIdGeneration::accept(file, "# QtPass-GpgId-Folder: .\nALICE\n",
                                   store,
                                   &why) == GpgIdGeneration::Verdict::Rollback,
           "a folder line alone binds the list here: an ordinary rollback");
  QVERIFY(GpgIdGeneration::accept(
              file,
              "# QtPass-GpgId-Generation: x\n# QtPass-GpgId-Folder: .\nALICE\n",
              store, &why) != GpgIdGeneration::Verdict::Accepted);
  QCOMPARE(GpgIdGeneration::remembered(file), std::optional<qint64>(18));
  // Saving again is the way through: one above the highest known, and the
  // reservation itself moves the record.
  QCOMPARE(GpgIdGeneration::reserveNext(file, 17), std::optional<qint64>(19));
  QCOMPARE(GpgIdGeneration::remembered(file), std::optional<qint64>(19));
}

/**
 * @brief Equal generation, different bytes: two devices both wrote it, or
 *        one authentic list of that generation was swapped for another. The
 *        record keeps a digest of the exact bytes with the generation; a
 *        record without a digest (a write not read back yet) takes the
 *        next bytes seen as the ones; headerless lists, generation 0, are
 *        not pinned, since pass writes a new one for every change.
 */
void tst_gpgidgeneration::acceptTellsTwoListsOfOneGenerationApart() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString store = dir.path();
  const QString file = QDir(store).filePath(QStringLiteral(".gpg-id"));
  const auto list = [](qint64 g, const char *who) {
    return GpgIdGeneration::withHeader(g, QStringLiteral("."), who);
  };
  QString why;
  QCOMPARE(GpgIdGeneration::accept(file, list(1, "ALICE\n"), store),
           GpgIdGeneration::Verdict::Accepted);
  QCOMPARE(GpgIdGeneration::accept(file, list(2, "BOB\n"), store),
           GpgIdGeneration::Verdict::Accepted);
  QCOMPARE(GpgIdGeneration::accept(file, list(2, "BOB\n"), store),
           GpgIdGeneration::Verdict::Accepted);
  QCOMPARE(GpgIdGeneration::accept(file, list(2, "CAROL\n"), store, &why),
           GpgIdGeneration::Verdict::Conflict);
  QVERIFY2(why.contains(QStringLiteral("generation 2")) &&
               why.contains(QStringLiteral("generation 3")) &&
               why.contains(QStringLiteral("checking the recipients")),
           qPrintable(why));
  QCOMPARE(GpgIdGeneration::remembered(file), std::optional<qint64>(2));
  QVERIFY2(GpgIdGeneration::accept(file, list(3, "CAROL\n"), store) ==
               GpgIdGeneration::Verdict::Accepted,
           "a higher generation is a new list, whatever the bytes");
  QCOMPARE(GpgIdGeneration::accept(file, list(3, "DAVE\n"), store),
           GpgIdGeneration::Verdict::Conflict);

  // A record that knows the generation but not the bytes (a reservation
  // whose write was never recorded): the next bytes seen are taken as the
  // list, then pinned. Edited on disk, as the record is read afresh.
  {
    QFile record(GpgIdGeneration::recordFile());
    QVERIFY(record.open(QIODevice::ReadOnly));
    QJsonObject root = QJsonDocument::fromJson(record.readAll()).object();
    record.close();
    QJsonObject lists = root.value(QLatin1String("lists")).toObject();
    QJsonObject item = lists.value(GpgIdGeneration::key(file)).toObject();
    QCOMPARE(item.value(QLatin1String("generation")).toString(),
             QStringLiteral("3"));
    QVERIFY(item.contains(QLatin1String("sha256")));
    item.remove(QLatin1String("sha256"));
    lists.insert(GpgIdGeneration::key(file), item);
    root.insert(QLatin1String("lists"), lists);
    QVERIFY(record.open(QIODevice::WriteOnly | QIODevice::Truncate));
    record.write(QJsonDocument(root).toJson());
  }
  QCOMPARE(GpgIdGeneration::accept(file, list(3, "ERIN\n"), store),
           GpgIdGeneration::Verdict::Accepted);
  QCOMPARE(GpgIdGeneration::accept(file, list(3, "CAROL\n"), store),
           GpgIdGeneration::Verdict::Conflict);

  // Headerless lists are generation 0, where nothing is pinned: pass writes
  // one for every change (also through QtPass's pass backend), so other
  // bytes at generation 0 are the normal course of a store kept with pass.
  QTemporaryDir other;
  QVERIFY(other.isValid());
  const QString plain = QDir(other.path()).filePath(QStringLiteral(".gpg-id"));
  QCOMPARE(GpgIdGeneration::accept(plain, "ALICE\n", other.path()),
           GpgIdGeneration::Verdict::Accepted);
  QCOMPARE(GpgIdGeneration::accept(plain, "ALICE\nBOB\n", other.path()),
           GpgIdGeneration::Verdict::Accepted);
  QCOMPARE(GpgIdGeneration::remembered(plain), std::optional<qint64>(0));
  // Still seen: its removal is not a folder that never had a list.
  QCOMPARE(GpgIdGeneration::seen(plain), std::optional<bool>(true));
  QCOMPARE(GpgIdGeneration::seen(
               QDir(other.path()).filePath(QStringLiteral("never/.gpg-id"))),
           std::optional<bool>(false));
}

/**
 * @brief The writer records the bytes it wrote right after writing them, so
 *        its own list is recognised and another one of that generation is
 *        not; bytes of a generation other than the reserved one are not
 *        recorded (something else moved the record in between).
 */
void tst_gpgidgeneration::recordWrittenDigestsTheBytesJustWritten() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString store = dir.path();
  const QString file = QDir(store).filePath(QStringLiteral(".gpg-id"));
  const auto list = [](qint64 g, const char *who) {
    return GpgIdGeneration::withHeader(g, QStringLiteral("."), who);
  };
  QCOMPARE(GpgIdGeneration::reserveNext(file, std::nullopt),
           std::optional<qint64>(1));
  QString why;
  QVERIFY2(!GpgIdGeneration::recordWritten(file, list(2, "ALICE\n"), &why),
           "not the reserved generation");
  QVERIFY2(why.contains(QStringLiteral("generation 1")) &&
               why.contains(QStringLiteral("generation 2")),
           qPrintable(why));
  QVERIFY(GpgIdGeneration::recordWritten(file, list(1, "ALICE\n")));
  QCOMPARE(GpgIdGeneration::accept(file, list(1, "ALICE\n"), store),
           GpgIdGeneration::Verdict::Accepted);
  QCOMPARE(GpgIdGeneration::accept(file, list(1, "BOB\n"), store),
           GpgIdGeneration::Verdict::Conflict);
  // Reserving the next number drops the digest: the old bytes must not
  // pass for the new generation while it is being written.
  QCOMPARE(GpgIdGeneration::reserveNext(file, 1), std::optional<qint64>(2));
  QCOMPARE(GpgIdGeneration::accept(file, list(2, "BOB\n"), store),
           GpgIdGeneration::Verdict::Accepted);
}

/**
 * @brief The record is one per user, not per process: while another QtPass
 *        holds the lock file next to it, nothing is read, accepted or
 *        reserved here (unknown state is not "never seen").
 */
void tst_gpgidgeneration::aRecordHeldByAnotherProcessFailsClosed() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString store = dir.path();
  const QString file = QDir(store).filePath(QStringLiteral(".gpg-id"));
  const auto list = [](qint64 g, const char *who) {
    return GpgIdGeneration::withHeader(g, QStringLiteral("."), who);
  };
  QCOMPARE(GpgIdGeneration::accept(file, list(1, "ALICE\n"), store),
           GpgIdGeneration::Verdict::Accepted);
  QLockFile other(GpgIdGeneration::recordFile() + QStringLiteral(".lock"));
  QVERIFY(other.tryLock(0));
  QString why;
  QCOMPARE(GpgIdGeneration::accept(file, list(1, "ALICE\n"), store, &why),
           GpgIdGeneration::Verdict::RecordUnavailable);
  QVERIFY2(why.contains(QStringLiteral("locked")) &&
               why.contains(GpgIdGeneration::recordFile()),
           qPrintable(why));
  other.unlock();
  QCOMPARE(GpgIdGeneration::accept(file, list(1, "ALICE\n"), store),
           GpgIdGeneration::Verdict::Accepted);
}

/**
 * @brief A signed pair is only valid where it was written for: copied into
 *        a folder that never had a list (a key this device has not seen, so
 *        first sight would accept it) it is refused by its folder line.
 */
void tst_gpgidgeneration::acceptRefusesAListWrittenForAnotherFolder() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString store = dir.path();
  QVERIFY(QDir(store).mkpath(QStringLiteral("team")));
  const QByteArray rootList =
      GpgIdGeneration::withHeader(1, QStringLiteral("."), "ALICE\nBOB\n");
  const QString planted = QDir(store).filePath(QStringLiteral("team/.gpg-id"));
  write(planted, rootList);
  QString why;
  QCOMPARE(GpgIdGeneration::accept(planted, rootList, store, &why),
           GpgIdGeneration::Verdict::WrongFolder);
  QVERIFY2(why.contains(QStringLiteral("\".\"")) &&
               why.contains(QStringLiteral("\"team\"")),
           qPrintable(why));
  QCOMPARE(GpgIdGeneration::remembered(planted), std::optional<qint64>(0));
  // Written for team, it is accepted in team.
  const QByteArray teamList =
      GpgIdGeneration::withHeader(1, QStringLiteral("team"), "ALICE\n");
  QVERIFY(GpgIdGeneration::accept(planted, teamList, store) ==
          GpgIdGeneration::Verdict::Accepted);
  // And a list outside the store as named is nowhere.
  QTemporaryDir outside;
  QVERIFY(outside.isValid());
  const QString foreign =
      QDir(outside.path()).filePath(QStringLiteral(".gpg-id"));
  write(foreign, rootList);
  QVERIFY(GpgIdGeneration::accept(foreign, rootList, store, &why) !=
          GpgIdGeneration::Verdict::Accepted);
}

/// The folder line names the folder by the bytes signed. A leading byte
/// order mark is part of the name, not dropped, so a list signed for a
/// look-alike "<U+FEFF>finance" is refused in finance/; and bytes that are
/// not UTF-8 are a malformed line, not U+FFFD that a real name could match.
void tst_gpgidgeneration::folderLineIsTheBytesSigned() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString store = dir.path();
  QVERIFY(QDir(store).mkpath(QStringLiteral("finance")));
  const QString bom = QString(QChar(0xFEFF));
  const QByteArray lookAlike = GpgIdGeneration::withHeader(
      1, bom + QStringLiteral("finance"), "MALLORY\n");
  const std::optional<GpgIdGeneration::Header> parsed =
      GpgIdGeneration::parse(lookAlike);
  QVERIFY(parsed && parsed->folder);
  QCOMPARE(*parsed->folder, bom + QStringLiteral("finance"));
  const QString planted =
      QDir(store).filePath(QStringLiteral("finance/.gpg-id"));
  write(planted, lookAlike);
  QCOMPARE(GpgIdGeneration::accept(planted, lookAlike, store),
           GpgIdGeneration::Verdict::WrongFolder);
  // A mark alone is not the root.
  const QString rootList = QDir(store).filePath(QStringLiteral(".gpg-id"));
  const QByteArray markOnly = GpgIdGeneration::withHeader(1, bom, "MALLORY\n");
  write(rootList, markOnly);
  QCOMPARE(GpgIdGeneration::accept(rootList, markOnly, store),
           GpgIdGeneration::Verdict::WrongFolder);
  // In a folder really named that way, the same list is accepted.
  const QString named = bom + QStringLiteral("finance");
  // Qt drops a leading byte order mark from each name it lists, so
  // QTemporaryDir looks for "finance" in there, cannot remove the folder
  // and leaves the directory behind. Removed here by its real name.
  const auto removeNamed = qScopeGuard([&store, &named] {
    std::error_code ignored;
    std::filesystem::remove_all(
        std::filesystem::path(QDir(store).filePath(named).toStdU16String()),
        ignored);
  });
  if (QDir(store).mkpath(named)) {
    const QString there =
        QDir(QDir(store).filePath(named)).filePath(QStringLiteral(".gpg-id"));
    write(there, lookAlike);
    QCOMPARE(GpgIdGeneration::accept(there, lookAlike, store),
             GpgIdGeneration::Verdict::Accepted);
  }

  // Not UTF-8: malformed, whatever folder it lies in.
  const QByteArray notUtf8 = GpgIdGeneration::kGenerationPrefix + "1\n" +
                             GpgIdGeneration::kFolderPrefix + "fin\xff\n" +
                             "MALLORY\n";
  QString why;
  QVERIFY(!GpgIdGeneration::parse(notUtf8, &why));
  QVERIFY2(why.contains(QStringLiteral("folder line")), qPrintable(why));
  const QString replaced = QStringLiteral("fin") + QChar(0xFFFD);
  if (QDir(store).mkpath(replaced)) {
    const QString there = QDir(QDir(store).filePath(replaced))
                              .filePath(QStringLiteral(".gpg-id"));
    write(there, notUtf8);
    QVERIFY(GpgIdGeneration::accept(there, notUtf8, store) !=
            GpgIdGeneration::Verdict::Accepted);
  }
}

/// A reservation is one above the record and the verified list on disk, and
/// is recorded at once: two writers cannot get the same number.
void tst_gpgidgeneration::
    reserveNextIsOneAboveRecordAndVerifiedDiskAndRecorded() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString file = QDir(dir.path()).filePath(QStringLiteral(".gpg-id"));
  QCOMPARE(GpgIdGeneration::reserveNext(file, std::nullopt),
           std::optional<qint64>(1));
  QCOMPARE(GpgIdGeneration::reserveNext(file, std::nullopt),
           std::optional<qint64>(2));
  QCOMPARE(GpgIdGeneration::reserveNext(file, 7), std::optional<qint64>(8));
  QCOMPARE(GpgIdGeneration::reserveNext(file, 3), std::optional<qint64>(9));
  QCOMPARE(GpgIdGeneration::remembered(file), std::optional<qint64>(9));
}

/**
 * @brief The counter cannot leave the grammar: a planted 18-nines line (not
 *        verified, so not taken) does not move it, a verified list at the
 *        ceiling refuses the save instead of writing a 19-digit header the
 *        parser would reject for good.
 */
void tst_gpgidgeneration::reserveNextNeverExceedsWhatParseAccepts() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString file = QDir(dir.path()).filePath(QStringLiteral(".gpg-id"));
  QCOMPARE(GpgIdGeneration::reserveNext(file, std::nullopt),
           std::optional<qint64>(1));
  QString why;
  QCOMPARE(
      GpgIdGeneration::reserveNext(file, GpgIdGeneration::kMaxGeneration - 1),
      std::optional<qint64>(GpgIdGeneration::kMaxGeneration));
  QVERIFY(GpgIdGeneration::parse(
              GpgIdGeneration::withHeader(GpgIdGeneration::kMaxGeneration,
                                          QStringLiteral("."), "ALICE\n"))
              .has_value());
  QVERIFY(!GpgIdGeneration::reserveNext(file, std::nullopt, &why).has_value());
  QVERIFY2(why.contains(QStringLiteral("highest")), qPrintable(why));
  QCOMPARE(GpgIdGeneration::remembered(file),
           std::optional<qint64>(GpgIdGeneration::kMaxGeneration));
  // A rollback or an unbound list against a record at the ceiling does not
  // promise a save that reserveNext() would refuse: the record goes first.
  why.clear();
  QCOMPARE(GpgIdGeneration::accept(
               file,
               GpgIdGeneration::withHeader(5, QStringLiteral("."), "ALICE\n"),
               dir.path(), &why),
           GpgIdGeneration::Verdict::Rollback);
  QVERIFY2(why.contains(QStringLiteral("highest")) &&
               why.contains(GpgIdGeneration::recordFile()) &&
               !why.contains(QStringLiteral("1000000000000000000")),
           qPrintable(why));
  why.clear();
  QCOMPARE(GpgIdGeneration::accept(file, "ALICE\n", dir.path(), &why),
           GpgIdGeneration::Verdict::Unbound);
  QVERIFY2(why.contains(QStringLiteral("highest")) &&
               !why.contains(QStringLiteral("1000000000000000000")),
           qPrintable(why));
}

/// The record is on disk when a reservation returns, in a JSON file of its
/// own next to where the settings would be, never in QtPass.conf and never
/// in a registry (a Windows QSettings "file" is one), with the generation
/// as a string and no digest until the bytes are known.
void tst_gpgidgeneration::reservationIsWrittenThrough() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString file = QDir(dir.path()).filePath(QStringLiteral(".gpg-id"));
  QCOMPARE(GpgIdGeneration::reserveNext(file, std::nullopt),
           std::optional<qint64>(1));
  const QString recordFile = GpgIdGeneration::recordFile();
  QVERIFY2(recordFile.endsWith(QStringLiteral(".json")) &&
               !recordFile.contains(QStringLiteral("QtPass.conf")) &&
               !recordFile.contains(QStringLiteral("HKEY")),
           qPrintable(recordFile));
  const QSettings settings(QSettings::IniFormat, QSettings::UserScope,
                           QStringLiteral("IJHack"), QStringLiteral("QtPass"));
  QCOMPARE(QFileInfo(recordFile).absolutePath(),
           QFileInfo(settings.fileName()).absolutePath());
  QFile record(recordFile);
  QVERIFY(record.open(QIODevice::ReadOnly));
  const QJsonObject root = QJsonDocument::fromJson(record.readAll()).object();
  QCOMPARE(root.value(QLatin1String("format")).toInt(), 1);
  const QJsonObject item = root.value(QLatin1String("lists"))
                               .toObject()
                               .value(GpgIdGeneration::key(file))
                               .toObject();
  QCOMPARE(item.value(QLatin1String("generation")).toString(),
           QStringLiteral("1"));
  QVERIFY(!item.contains(QLatin1String("sha256")));
}

/**
 * @brief No freshness state, no acceptance and no reservation. A record
 *        that cannot be written (its folder read-only) yields no
 *        reservation, and a signed list above anything known is still
 *        refused because accepting it means recording it. A record that
 *        cannot be parsed (garbage where the JSON was, or JSON that is not
 *        a record) reads as nothing, not as 0, and keeps refusing.
 */
void tst_gpgidgeneration::unreadableRecordFailsClosed() {
#ifdef Q_OS_WIN
  QSKIP("permission bits do not stop writes on Windows");
#else
  if (::geteuid() == 0) {
    QSKIP("root writes anywhere");
  }
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString store = dir.path();
  const QString file = QDir(store).filePath(QStringLiteral(".gpg-id"));
  const auto list = [](qint64 g) {
    return GpgIdGeneration::withHeader(g, QStringLiteral("."), "ALICE\n");
  };
  QCOMPARE(GpgIdGeneration::reserveNext(file, std::nullopt),
           std::optional<qint64>(1));
  const QString recordFile = GpgIdGeneration::recordFile();
  QVERIFY(QFile::exists(recordFile));
  const QString recordDir = QFileInfo(recordFile).absolutePath();
  const QFile::Permissions was = QFile::permissions(recordDir);
  QVERIFY(QFile::setPermissions(recordDir, QFile::ReadOwner | QFile::ExeOwner));
  const auto restore =
      qScopeGuard([&] { QFile::setPermissions(recordDir, was); });
  // The garbage written below is not left for the tests after this one.
  const auto forget = qScopeGuard([&] { QFile::remove(recordFile); });
  QString why;
  QVERIFY2(!GpgIdGeneration::reserveNext(file, std::nullopt, &why).has_value(),
           "no record, no generation to write");
  QVERIFY(!why.isEmpty());
  why.clear();
  QVERIFY2(GpgIdGeneration::accept(file, list(5), store, &why) !=
               GpgIdGeneration::Verdict::Accepted,
           "accepting means recording; when that fails, nothing is accepted");
  QVERIFY(!why.isEmpty());
  why.clear();
  QVERIFY2(GpgIdGeneration::accept(file, list(1), store, &why) !=
               GpgIdGeneration::Verdict::Accepted,
           "while the record cannot be written, nothing is established");
  QVERIFY(QFile::setPermissions(recordDir, was));
  QVERIFY2(GpgIdGeneration::remembered(file) == std::optional<qint64>(1),
           "the refused 5 was not left pending in Qt's cache to be flushed "
           "later");
  QVERIFY(GpgIdGeneration::accept(file, list(1), store) ==
          GpgIdGeneration::Verdict::Accepted);

  // Garbage where the record was is "unknown", not "0".
  {
    QFile f(recordFile);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write("{unterminated\n\x00\x01garbage\n=\n");
  }
  why.clear();
  QVERIFY(!GpgIdGeneration::remembered(file, &why).has_value());
  QVERIFY2(why.contains(recordFile) && why.contains(QStringLiteral("repaired")),
           qPrintable(why));
  // So is a well-formed file that is not a record.
  {
    QFile f(recordFile);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write("{\"format\": 1, \"lists\": {\"abc\": {\"generation\": 7}}}\n");
  }
  QVERIFY2(!GpgIdGeneration::remembered(file).has_value(),
           "a generation that is not a string of digits is not a record");
  {
    QFile f(recordFile);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    f.write("{unterminated\n");
  }
  why.clear();
  QVERIFY(GpgIdGeneration::accept(file, list(5), store, &why) !=
          GpgIdGeneration::Verdict::Accepted);
  QVERIFY(!why.isEmpty());
  QVERIFY(!GpgIdGeneration::reserveNext(file, std::nullopt).has_value());
#endif
}

/**
 * @brief A store line is 32 lowercase hex digits, once, and only with a
 *        generation line; the header QtPass writes with one parses back.
 */
void tst_gpgidgeneration::storeLineIsStrictAndRoundTrips() {
  const QString id = QStringLiteral("0123456789abcdef0123456789abcdef");
  const QByteArray list =
      GpgIdGeneration::withHeader(4, QStringLiteral("team"), "ALICE\n", id);
  QVERIFY(list.contains("\n# QtPass-GpgId-Store: " + id.toLatin1() + "\n"));
  const auto parsed = GpgIdGeneration::parse(list);
  QVERIFY(parsed.has_value());
  QCOMPARE(parsed->generation, 4);
  QCOMPARE(parsed->store, std::optional<QString>(id));
  QCOMPARE(Pass::parseRecipients(list, QStringLiteral("test")),
           QStringList{QStringLiteral("ALICE")});
  QVERIFY2(!GpgIdGeneration::withHeader(4, QStringLiteral("."), "A\n")
                .contains("Store"),
           "no id, no line");
  const char *bad[] = {
      // upper case, short, long, not hex, empty, twice, without generation
      "# QtPass-GpgId-Generation: 1\n# QtPass-GpgId-Folder: .\n"
      "# QtPass-GpgId-Store: 0123456789ABCDEF0123456789ABCDEF\n",
      "# QtPass-GpgId-Generation: 1\n# QtPass-GpgId-Folder: .\n"
      "# QtPass-GpgId-Store: 0123\n",
      "# QtPass-GpgId-Generation: 1\n# QtPass-GpgId-Folder: .\n"
      "# QtPass-GpgId-Store: 0123456789abcdef0123456789abcdef0\n",
      "# QtPass-GpgId-Generation: 1\n# QtPass-GpgId-Folder: .\n"
      "# QtPass-GpgId-Store: 0123456789abcdef0123456789abcdeg\n",
      "# QtPass-GpgId-Generation: 1\n# QtPass-GpgId-Folder: .\n"
      "# QtPass-GpgId-Store: \n",
      "# QtPass-GpgId-Generation: 1\n# QtPass-GpgId-Folder: .\n"
      "# QtPass-GpgId-Store: 0123456789abcdef0123456789abcdef\n"
      "# QtPass-GpgId-Store: 0123456789abcdef0123456789abcdef\n",
      "# QtPass-GpgId-Store: 0123456789abcdef0123456789abcdef\n",
  };
  for (const char *b : bad) {
    QString err;
    QVERIFY2(!GpgIdGeneration::parse(b, &err).has_value(), b);
    QVERIFY2(!err.isEmpty(), b);
  }
}

/**
 * @brief #2050: a list of another store, signed with the same key and for
 *        the same folder, copied in, is refused once this device knows the
 *        store, whatever its generation: higher would have passed before,
 *        lower must not reach the Users dialog as this folder's rollback.
 *        The first store line seen is the one the store is known by.
 */
void tst_gpgidgeneration::acceptRefusesAListOfAnotherStore() {
  QTemporaryDir a;
  QTemporaryDir b;
  QVERIFY(a.isValid() && b.isValid());
  const QString idA = QStringLiteral("aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
  const QString idB = QStringLiteral("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
  const QString fileB = QDir(b.path()).filePath(QStringLiteral(".gpg-id"));
  const QByteArray ownB =
      GpgIdGeneration::withHeader(5, QStringLiteral("."), "BOB\n", idB);
  write(fileB, ownB);
  QCOMPARE(GpgIdGeneration::accept(fileB, ownB, b.path()),
           GpgIdGeneration::Verdict::Accepted);
  QCOMPARE(GpgIdGeneration::storeIdFor(b.path(), std::nullopt),
           std::optional<QString>(idB));

  QString why;
  const QByteArray fromA =
      GpgIdGeneration::withHeader(9, QStringLiteral("."), "MALLORY\n", idA);
  write(fileB, fromA);
  QCOMPARE(GpgIdGeneration::accept(fileB, fromA, b.path(), &why),
           GpgIdGeneration::Verdict::WrongStore);
  QVERIFY2(why.contains(idA) && why.contains(idB), qPrintable(why));
  QCOMPARE(GpgIdGeneration::remembered(fileB), std::optional<qint64>(5));
  const QByteArray olderFromA =
      GpgIdGeneration::withHeader(2, QStringLiteral("."), "MALLORY\n", idA);
  QCOMPARE(GpgIdGeneration::accept(fileB, olderFromA, b.path()),
           GpgIdGeneration::Verdict::WrongStore);
  // B's own next list still passes.
  const QByteArray nextB =
      GpgIdGeneration::withHeader(6, QStringLiteral("."), "BOB\n", idB);
  QCOMPARE(GpgIdGeneration::accept(fileB, nextB, b.path()),
           GpgIdGeneration::Verdict::Accepted);
}

/**
 * @brief Once the store has an id, a new list without a store line is
 *        refused (it may be another store's, from before store lines); a
 *        list this device accepted before stays accepted, and a headerless
 *        list (pass) is as before. Before the store has an id, a list
 *        without one is accepted as before.
 */
void tst_gpgidgeneration::
    aNewListWithoutAStoreLineIsRefusedOnceTheStoreHasAnId() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString store = dir.path();
  QVERIFY(QDir(store).mkpath(QStringLiteral("team")));
  QVERIFY(QDir(store).mkpath(QStringLiteral("plain")));
  const QString root = QDir(store).filePath(QStringLiteral(".gpg-id"));
  const QString team = QDir(store).filePath(QStringLiteral("team/.gpg-id"));
  const QString plain = QDir(store).filePath(QStringLiteral("plain/.gpg-id"));
  const QString id = QStringLiteral("0123456789abcdef0123456789abcdef");

  const QByteArray oldRoot =
      GpgIdGeneration::withHeader(3, QStringLiteral("."), "ALICE\n");
  QCOMPARE(GpgIdGeneration::accept(root, oldRoot, store),
           GpgIdGeneration::Verdict::Accepted);
  const QByteArray teamList =
      GpgIdGeneration::withHeader(1, QStringLiteral("team"), "ALICE\n", id);
  QCOMPARE(GpgIdGeneration::accept(team, teamList, store),
           GpgIdGeneration::Verdict::Accepted);

  QCOMPARE(GpgIdGeneration::accept(root, oldRoot, store),
           GpgIdGeneration::Verdict::Accepted);
  QString why;
  const QByteArray newRoot =
      GpgIdGeneration::withHeader(4, QStringLiteral("."), "MALLORY\n");
  QCOMPARE(GpgIdGeneration::accept(root, newRoot, store, &why),
           GpgIdGeneration::Verdict::WrongStore);
  QVERIFY2(why.contains(QStringLiteral("no store ID line")) && why.contains(id),
           qPrintable(why));
  QCOMPARE(GpgIdGeneration::accept(plain, "ALICE\n", store),
           GpgIdGeneration::Verdict::Accepted);
}

/**
 * @brief The id to write: the one the store is known by; else the verified
 *        one on disk, taken over; else a new random one; each remembered.
 *        Two stores get two ids.
 */
void tst_gpgidgeneration::storeIdForKeepsTakesOverOrMakesAnId() {
  QTemporaryDir joined;
  QTemporaryDir fresh;
  QTemporaryDir other;
  QVERIFY(joined.isValid() && fresh.isValid() && other.isValid());
  // An ID no other test's store has: one the record knows another store
  // by is not taken over (aStoreIdOfAnotherStoreIsRefusedUntilAdopted()).
  const QString onDisk = QStringLiteral("1123456789abcdef0123456789abcdef");
  QCOMPARE(GpgIdGeneration::storeIdFor(joined.path(), onDisk),
           std::optional<QString>(onDisk));
  QCOMPARE(
      GpgIdGeneration::storeIdFor(
          joined.path(), QStringLiteral("ffffffffffffffffffffffffffffffff")),
      std::optional<QString>(onDisk));

  const std::optional<QString> made =
      GpgIdGeneration::storeIdFor(fresh.path(), QStringLiteral("not an id"));
  QVERIFY(made.has_value());
  QVERIFY2(GpgIdGeneration::parse(GpgIdGeneration::withHeader(
                                      1, QStringLiteral("."), "A\n", *made))
               .has_value(),
           qPrintable(*made));
  QCOMPARE(GpgIdGeneration::storeIdFor(fresh.path(), std::nullopt), made);
  const std::optional<QString> second =
      GpgIdGeneration::storeIdFor(other.path(), std::nullopt);
  QVERIFY(second.has_value() && *second != *made);
}

/**
 * @brief A record whose store ids are not what QtPass writes is unreadable:
 *        nothing is accepted against it, as for its lists.
 */
void tst_gpgidgeneration::malformedStorePinsFailClosed() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  QVERIFY(GpgIdGeneration::storeIdFor(dir.path(), std::nullopt).has_value());
  const QString storesFile = GpgIdGeneration::storeRecordFile();
  QFile in(storesFile);
  QVERIFY(in.open(QIODevice::ReadOnly));
  const QByteArray before = in.readAll();
  in.close();
  const auto restore = qScopeGuard([&] { write(storesFile, before); });
  QJsonObject root = QJsonDocument::fromJson(before).object();
  QJsonObject stores = root.value(QStringLiteral("stores")).toObject();
  QVERIFY(!stores.isEmpty());
  QJsonObject bad;
  bad.insert(QStringLiteral("id"), QStringLiteral("NOT-AN-ID"));
  stores.insert(QStringLiteral("x"), bad);
  root.insert(QStringLiteral("stores"), stores);
  write(storesFile, QJsonDocument(root).toJson());
  QString why;
  const QString file = QDir(dir.path()).filePath(QStringLiteral(".gpg-id"));
  QCOMPARE(GpgIdGeneration::accept(
               file, GpgIdGeneration::withHeader(1, QStringLiteral("."), "A\n"),
               dir.path(), &why),
           GpgIdGeneration::Verdict::RecordUnavailable);
  QVERIFY2(why.contains(storesFile), qPrintable(why));
  QVERIFY(!GpgIdGeneration::storeIdFor(dir.path(), std::nullopt).has_value());
}

/**
 * @brief A QtPass from before store IDs rewrites the generation record whole
 *        when it accepts or writes a list; the store IDs are in a file of
 *        their own, so they survive it, and another store's list stays
 *        refused.
 */
void tst_gpgidgeneration::storeIdsSurviveAnOlderQtPassRewritingTheRecord() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString file = QDir(dir.path()).filePath(QStringLiteral(".gpg-id"));
  const QString ours = QStringLiteral("2123456789abcdef0123456789abcdef");
  const QByteArray own =
      GpgIdGeneration::withHeader(2, QStringLiteral("."), "ALICE\n", ours);
  QCOMPARE(GpgIdGeneration::accept(file, own, dir.path()),
           GpgIdGeneration::Verdict::Accepted);

  // What an older QtPass writes: format 1, its lists, nothing else.
  const QString recordFile = GpgIdGeneration::recordFile();
  QFile in(recordFile);
  QVERIFY(in.open(QIODevice::ReadOnly));
  const QJsonObject lists = QJsonDocument::fromJson(in.readAll())
                                .object()
                                .value(QStringLiteral("lists"))
                                .toObject();
  in.close();
  QVERIFY(!lists.isEmpty());
  QJsonObject older;
  older.insert(QStringLiteral("format"), 1);
  older.insert(QStringLiteral("lists"), lists);
  write(recordFile, QJsonDocument(older).toJson());

  const QByteArray theirs = GpgIdGeneration::withHeader(
      9, QStringLiteral("."), "MALLORY\n",
      QStringLiteral("fedcba9876543210fedcba9876543210"));
  QCOMPARE(GpgIdGeneration::accept(file, theirs, dir.path()),
           GpgIdGeneration::Verdict::WrongStore);
  QCOMPARE(GpgIdGeneration::storeIdFor(dir.path(), std::nullopt),
           std::optional<QString>(ours));
}

/**
 * @brief Scan finding ANT-2026-4AYR1AE5: a store this device has no ID for
 *        does not take, at first sight, an ID it knows another store by.
 *        Such a list is refused (it may be that store's, copied in) until
 *        the user says this store is that one (adoptStoreId()), and a list
 *        saved meanwhile gets an ID of its own.
 */
void tst_gpgidgeneration::aStoreIdOfAnotherStoreIsRefusedUntilAdopted() {
  QTemporaryDir a;
  QTemporaryDir b;
  QTemporaryDir c;
  QVERIFY(a.isValid() && b.isValid() && c.isValid());
  const QString idA = QStringLiteral("abababababababababababababababab");
  const QString fileA = QDir(a.path()).filePath(QStringLiteral(".gpg-id"));
  const QString fileB = QDir(b.path()).filePath(QStringLiteral(".gpg-id"));
  const QByteArray list =
      GpgIdGeneration::withHeader(3, QStringLiteral("."), "ALICE\n", idA);
  QVERIFY(!GpgIdGeneration::storeIdOfAnotherStore(a.path(), idA));
  QCOMPARE(GpgIdGeneration::accept(fileA, list, a.path()),
           GpgIdGeneration::Verdict::Accepted);
  QVERIFY2(!GpgIdGeneration::storeIdOfAnotherStore(a.path(), idA),
           "the store that has the ID is not asked about");

  // The same list in a store this device has no ID for.
  QString why;
  QVERIFY(GpgIdGeneration::storeIdOfAnotherStore(b.path(), idA));
  QCOMPARE(GpgIdGeneration::accept(fileB, list, b.path(), &why),
           GpgIdGeneration::Verdict::WrongStore);
  QVERIFY2(why.contains(idA), qPrintable(why));
  QVERIFY2(GpgIdGeneration::storeIdOfAnotherStore(b.path(), idA),
           "a refused list pins nothing");
  // Generation 0 lists pin at first sight too.
  const QByteArray headerless = QByteArray("# QtPass-GpgId-Generation: 0\n"
                                           "# QtPass-GpgId-Folder: .\n"
                                           "# QtPass-GpgId-Store: ") +
                                idA.toLatin1() + "\nALICE\n";
  if (GpgIdGeneration::parse(headerless)) {
    QCOMPARE(GpgIdGeneration::accept(fileB, headerless, b.path()),
             GpgIdGeneration::Verdict::WrongStore);
  }

  // The user says it is the same store: taken, and the list accepted.
  QVERIFY(GpgIdGeneration::adoptStoreId(b.path(), idA));
  QVERIFY(!GpgIdGeneration::storeIdOfAnotherStore(b.path(), idA));
  QCOMPARE(GpgIdGeneration::accept(fileB, list, b.path()),
           GpgIdGeneration::Verdict::Accepted);

  // Saving in a third store over such a list gives it an ID of its own,
  // and that store then keeps it.
  const std::optional<QString> own = GpgIdGeneration::storeIdFor(c.path(), idA);
  QVERIFY(own.has_value());
  QVERIFY(*own != idA);
  QVERIFY(!GpgIdGeneration::adoptStoreId(c.path(), idA));
  QVERIFY(!GpgIdGeneration::adoptStoreId(b.path(), QStringLiteral("nope")));
  QCOMPARE(GpgIdGeneration::storeIdFor(c.path(), std::nullopt), own);
}

QTEST_MAIN(tst_gpgidgeneration)
#include "tst_gpgidgeneration.moc"
