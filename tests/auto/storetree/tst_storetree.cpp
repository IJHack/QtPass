// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include <QDir>
#include <QFile>
#include <QFileSystemModel>
#include <QHeaderView>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTreeView>
#include <QtTest>

#include "../../../src/storetree.h"
#include "../testpass.h"

/**
 * @brief StoreTree without a MainWindow: re-rooting, filtering and the two
 *        path mappings (folder for an index, pass name for an index) that
 *        every tree action depends on.
 */
class tst_storetree : public QObject {
  Q_OBJECT

private slots:
  void init();
  void setStoreRootsViewAndProxyTogether();
  void dirForFolderFileAndInvalidIndex();
  void fileForEntryFolderAndInvalidIndex();
  void filterHidesNonMatchesAndSetStoreClearsIt();
  void switchingStoresMovesTheRoot();
  void searchNeverMatchesAnEarlierStore();
  void aStoreReachedThroughALinkStillLists();
  void aLinkInsideTheStoreIsListedButNeverEntered();
  void theTreeFollowsChangesWithoutQtWatchingThem();
  void aBurstOfChangesIsOneReload();
  void aReloadAskedForDuringOneRunsAfterIt();
  void aReloadSwapsOnceItsListingsAreIn();
  void aFolderCollapsedDuringAReloadStaysWatched();
  void aStoreShownAgainIsListedAfresh();
  void aSearchWidenedAfterAReloadStillFindsEveryFolder();
  void aCurrentFolderThatIsGoneIsReported();
  void aFolderListedDuringABuildIsInTheFreshModel();
  void aCurrentFolderNotListedAtTheSwapComesBack();
  void aPickAfterTheSwapEndsTheRestore();
  void aRowThatIsOnlyCurrentIsNotThePickedFolder();
  void aRowInsideACollapsedFolderIsNotShown();
  void spaceSelectsTheRowWithTheFocusFrame();
  void spaceGoesToANameThatStartsWithASpace();
  void aRestoreEndsWithTheLateListings();
  void aCurrentHiddenAfterAFullSwapIsNotWaitedFor();
  void aSearchFindsEntriesInFoldersNeverListed();
  void aSearchListsNothingBehindALink();
  void aStoreAFilterHidWholeIsTheRootAgain();

private:
  auto makeEntry(const QString &relative) -> QString;
  auto waitFor(StoreTree &tree, const QString &absolute) -> QModelIndex;

  QTemporaryDir m_dir;
  QString m_store;
};

void tst_storetree::init() {
  QVERIFY(m_dir.isValid());
  m_store = QDir(m_dir.path()).filePath(QStringLiteral("store"));
  QVERIFY(QDir().mkpath(m_store + QStringLiteral("/folder/deeper")));
  makeEntry(QStringLiteral("top.gpg"));
  makeEntry(QStringLiteral("folder/inner.gpg"));
  makeEntry(QStringLiteral("folder/deeper/leaf.gpg"));
  makeEntry(QStringLiteral("folder/notes.txt"));
}

auto tst_storetree::makeEntry(const QString &relative) -> QString {
  const QString path = QDir(m_store).filePath(relative);
  QFile f(path);
  if (f.open(QIODevice::WriteOnly)) {
    f.write("x");
  }
  return path;
}

auto tst_storetree::waitFor(StoreTree &tree, const QString &absolute)
    -> QModelIndex {
  // QFileSystemModel populates asynchronously; the proxy sees rows only once
  // the source model has them.
  QModelIndex index;
  QTRY_VERIFY_WITH_TIMEOUT_RETURN((index = tree.indexFor(absolute)).isValid(),
                                  5000, QModelIndex());
  return index;
}

void tst_storetree::setStoreRootsViewAndProxyTogether() {
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  QCOMPARE(tree.store(), m_store);
  QCOMPARE(view.model(), &tree.proxy());
  QCOMPARE(tree.proxy().getStore(), m_store);
  QVERIFY(waitFor(tree, m_store + QStringLiteral("/top.gpg")).isValid());
  QCOMPARE(view.rootIndex(), tree.rootIndex());
  QVERIFY2(view.isColumnHidden(1) && view.isColumnHidden(2) &&
               view.isColumnHidden(3),
           "only the name column is shown");
  QCOMPARE(view.header()->sectionResizeMode(0), QHeaderView::Stretch);
  QCOMPARE(view.header()->sortIndicatorSection(), 0);
}

void tst_storetree::dirForFolderFileAndInvalidIndex() {
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  const QString root = QDir(m_store).absolutePath() + QDir::separator();

  QCOMPARE(tree.dirFor(QModelIndex(), false), root);
  QCOMPARE(tree.dirFor(QModelIndex(), true), QString());

  const QModelIndex folder = waitFor(tree, m_store + QStringLiteral("/folder"));
  QVERIFY(folder.isValid());
  QCOMPARE(tree.dirFor(folder, false),
           QDir(m_store).absoluteFilePath(QStringLiteral("folder")) +
               QDir::separator());
  QCOMPARE(tree.dirFor(folder, true),
           QStringLiteral("folder") + QDir::separator());

  const QModelIndex leaf =
      waitFor(tree, m_store + QStringLiteral("/folder/deeper/leaf.gpg"));
  QVERIFY(leaf.isValid());
  QCOMPARE(tree.dirFor(leaf, true),
           QStringLiteral("folder/deeper") + QDir::separator());

  view.setCurrentIndex(leaf);
  QCOMPARE(tree.currentDir(true), tree.dirFor(leaf, true));
}

void tst_storetree::fileForEntryFolderAndInvalidIndex() {
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  const QModelIndex inner =
      waitFor(tree, m_store + QStringLiteral("/folder/inner.gpg"));
  QVERIFY(inner.isValid());
  QCOMPARE(tree.fileFor(inner, true), QStringLiteral("folder/inner"));
  QCOMPARE(tree.fileFor(inner, false),
           QDir(m_store).absoluteFilePath(QStringLiteral("folder/inner.gpg")));
  QVERIFY(tree.fileInfo(inner).isFile());

  const QModelIndex folder = waitFor(tree, m_store + QStringLiteral("/folder"));
  QVERIFY2(tree.fileFor(folder, true).isEmpty(), "a folder is not an entry");
  QVERIFY(tree.fileFor(QModelIndex(), true).isEmpty());
  view.setCurrentIndex(inner);
  QCOMPARE(tree.currentFile(true), QStringLiteral("folder/inner"));
}

void tst_storetree::filterHidesNonMatchesAndSetStoreClearsIt() {
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  QVERIFY(waitFor(tree, m_store + QStringLiteral("/top.gpg")).isValid());
  QVERIFY(
      waitFor(tree, m_store + QStringLiteral("/folder/inner.gpg")).isValid());

  tree.setFilter(QRegularExpression(QStringLiteral("inner")));
  QCOMPARE(view.rootIndex(), tree.rootIndex());
  QVERIFY2(!tree.indexFor(m_store + QStringLiteral("/top.gpg")).isValid(),
           "an entry that does not match must be filtered out");
  QVERIFY(
      tree.indexFor(m_store + QStringLiteral("/folder/inner.gpg")).isValid());

  tree.setStore(m_store);
  QVERIFY2(waitFor(tree, m_store + QStringLiteral("/top.gpg")).isValid(),
           "setStore() drops the filter");
}

void tst_storetree::switchingStoresMovesTheRoot() {
  const QString other = QDir(m_dir.path()).filePath(QStringLiteral("other"));
  QVERIFY(QDir().mkpath(other));
  {
    QFile f(QDir(other).filePath(QStringLiteral("elsewhere.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  QVERIFY(waitFor(tree, m_store + QStringLiteral("/top.gpg")).isValid());

  tree.setStore(other);
  QCOMPARE(tree.store(), other);
  QCOMPARE(tree.proxy().getStore(), other);
  QVERIFY(waitFor(tree, other + QStringLiteral("/elsewhere.gpg")).isValid());
  QCOMPARE(view.rootIndex(), tree.rootIndex());
  QCOMPARE(tree.dirFor(QModelIndex(), false),
           QDir(other).absolutePath() + QDir::separator());
}

/**
 * @brief After a switch, a search matches only the current store. The file
 *        system model keeps the rows of the store shown before, and a search
 *        matched those: with nothing matching in the current store the view
 *        fell back to the file system's top and listed the earlier store's
 *        entry, which Return then opened and a save re-encrypted to the
 *        current store's recipients.
 */
void tst_storetree::searchNeverMatchesAnEarlierStore() {
  const QString other = QDir(m_dir.path()).filePath(QStringLiteral("other"));
  QVERIFY(QDir().mkpath(other));
  {
    QFile f(QDir(other).filePath(QStringLiteral("work.gpg")));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("x");
  }
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  QVERIFY(waitFor(tree, m_store + QStringLiteral("/top.gpg")).isValid());
  QVERIFY(
      waitFor(tree, m_store + QStringLiteral("/folder/inner.gpg")).isValid());

  tree.setStore(other);
  QVERIFY(waitFor(tree, other + QStringLiteral("/work.gpg")).isValid());

  // Nothing in the current store matches: nothing at all is listed.
  tree.setFilter(QRegularExpression(QStringLiteral("inner")));
  QVERIFY2(
      !tree.indexFor(m_store + QStringLiteral("/folder/inner.gpg")).isValid(),
      "the earlier store's entry must not match");
  const QModelIndex top = view.rootIndex();
  QStringList listed;
  std::function<void(const QModelIndex &)> walk =
      [&](const QModelIndex &parent) {
        for (int row = 0; row < tree.proxy().rowCount(parent); ++row) {
          const QModelIndex child = tree.proxy().index(row, 0, parent);
          listed << tree.fileSystem().filePath(tree.proxy().mapToSource(child));
          walk(child);
        }
      };
  walk(top);
  QVERIFY2(listed.filter(m_store).isEmpty(), qPrintable(listed.join(", ")));

  // A match in the current store still shows, the earlier store's does not.
  tree.setFilter(QRegularExpression(QStringLiteral("work|top")));
  QVERIFY(tree.indexFor(other + QStringLiteral("/work.gpg")).isValid());
  QVERIFY(!tree.indexFor(m_store + QStringLiteral("/top.gpg")).isValid());
}

/**
 * @brief A store configured through a link lists its entries, filtered or
 *        not: the boundary check compares the model's paths with the store
 *        as configured, so the model must spell them the same way, or every
 *        entry would count as outside the store and the tree go empty.
 */
void tst_storetree::aStoreReachedThroughALinkStillLists() {
#ifdef Q_OS_WIN
  QSKIP("symbolic links need privileges on Windows");
#else
  const QString link = QDir(m_dir.path()).filePath(QStringLiteral("via-link"));
  QVERIFY(QFile::link(m_store, link));
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(link);
  QVERIFY(waitFor(tree, link + QStringLiteral("/top.gpg")).isValid());
  QVERIFY(waitFor(tree, link + QStringLiteral("/folder/inner.gpg")).isValid());
  tree.setFilter(QRegularExpression(QStringLiteral("inner")));
  QVERIFY2(tree.indexFor(link + QStringLiteral("/folder/inner.gpg")).isValid(),
           "a match in a store reached through a link is listed");
  QVERIFY(!tree.indexFor(link + QStringLiteral("/top.gpg")).isValid());
#endif
}

/**
 * @brief A link inside the store is neither an entry nor a folder: it is
 *        listed by name (so it can be deleted) but has no children, and a
 *        search never reaches what is behind it. A planted `loop -> .` was
 *        an endlessly expandable folder that the search's expandAll() loaded
 *        level after level until memory ran out.
 */
void tst_storetree::aLinkInsideTheStoreIsListedButNeverEntered() {
#ifdef Q_OS_WIN
  QSKIP("symbolic links need privileges on Windows");
#else
  const QString loop = QDir(m_store).filePath(QStringLiteral("loop"));
  QVERIFY(QFile::link(QStringLiteral("."), loop));
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  QVERIFY(waitFor(tree, m_store + QStringLiteral("/top.gpg")).isValid());
  QVERIFY(
      waitFor(tree, m_store + QStringLiteral("/folder/inner.gpg")).isValid());
  QModelIndex link;
  QTRY_VERIFY((link = tree.indexFor(loop)).isValid());
  // Before anything behind it is loaded: no children, nothing to fetch,
  // and asking to fetch does not have the file system model list it.
  QFileSystemModel &fs = tree.fileSystem();
  QVERIFY(!tree.proxy().hasChildren(link));
  QVERIFY(!tree.proxy().canFetchMore(link));
  tree.proxy().fetchMore(link);
  QTest::qWait(200);
  QCOMPARE(fs.rowCount(fs.index(loop)), 0);
  // Have the file system model list what is behind the link, two levels
  // deep, as expanding it in the view once could.
  for (const QString &level : {loop, loop + QStringLiteral("/folder")}) {
    const QModelIndex source = fs.index(level);
    fs.fetchMore(source);
    QTRY_VERIFY(fs.rowCount(source) > 0);
  }
  tree.setFilter(QRegularExpression());
  QTRY_VERIFY((link = tree.indexFor(loop)).isValid());
  QCOMPARE(tree.proxy().rowCount(link), 0);

  // Expanding everything ends, and nothing behind the link is listed.
  tree.setFilter(QRegularExpression(QStringLiteral("inner")));
  view.expandAll();
  QStringList listed;
  std::function<void(const QModelIndex &, int)> walk =
      [&](const QModelIndex &parent, int depth) {
        QVERIFY(depth < 20);
        for (int row = 0; row < tree.proxy().rowCount(parent); ++row) {
          const QModelIndex child = tree.proxy().index(row, 0, parent);
          listed << tree.fileSystem().filePath(tree.proxy().mapToSource(child));
          walk(child, depth + 1);
        }
      };
  walk(view.rootIndex(), 0);
  QVERIFY2(listed.filter(QStringLiteral("/loop/")).isEmpty(),
           qPrintable(listed.join(", ")));
  QVERIFY2(listed.contains(m_store + QStringLiteral("/folder/inner.gpg")),
           qPrintable(listed.join(", ")));
#endif
}

/**
 * @brief The file system model does not watch the store: Qt finds each
 *        changed row of a watched folder by a linear search, so a pulled
 *        commit rewriting N entries of one folder froze the window for N²
 *        comparisons (scan finding ANT-2026-OJ33F28Z). StoreTree watches the
 *        listed folders itself and lists the store again: an added and a
 *        removed entry show, and the expanded folder and the current entry
 *        stay.
 */
void tst_storetree::theTreeFollowsChangesWithoutQtWatchingThem() {
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  QVERIFY(tree.fileSystem().testOption(QFileSystemModel::DontWatchForChanges));
  const QModelIndex folder = waitFor(tree, m_store + QStringLiteral("/folder"));
  view.expand(folder);
  const QString inner = m_store + QStringLiteral("/folder/inner.gpg");
  view.setCurrentIndex(waitFor(tree, inner));
  QVERIFY(waitFor(tree, m_store + QStringLiteral("/top.gpg")).isValid());

  const QFileSystemModel *before = &tree.fileSystem();
  makeEntry(QStringLiteral("folder/added.gpg"));
  QVERIFY(QFile::remove(m_store + QStringLiteral("/top.gpg")));
  QTRY_VERIFY_WITH_TIMEOUT(&tree.fileSystem() != before, 10000);
  QVERIFY(tree.fileSystem().testOption(QFileSystemModel::DontWatchForChanges));
  QVERIFY(
      waitFor(tree, m_store + QStringLiteral("/folder/added.gpg")).isValid());
  QVERIFY2(!tree.indexFor(m_store + QStringLiteral("/top.gpg")).isValid(),
           "a removed entry is gone");
  const QModelIndex folderNow =
      tree.indexFor(m_store + QStringLiteral("/folder"));
  QVERIFY(folderNow.isValid());
  QVERIFY2(view.isExpanded(folderNow), "the expanded folder stays expanded");
  QCOMPARE(tree.fileFor(view.currentIndex(), false), inner);
  QCOMPARE(view.rootIndex(), tree.rootIndex());
  QVERIFY(view.isColumnHidden(1) && view.isColumnHidden(2) &&
          view.isColumnHidden(3));
}

/**
 * @brief A burst of changes, as a pull that rewrites many entries, ends in
 *        one listing of the store, not one per change.
 */
void tst_storetree::aBurstOfChangesIsOneReload() {
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  QVERIFY(waitFor(tree, m_store + QStringLiteral("/top.gpg")).isValid());
  const int n = 2000;
  const QString prefix(120, QLatin1Char('x'));
  for (int i = 0; i < n; ++i) {
    makeEntry(QStringLiteral("%1%2.gpg").arg(prefix).arg(i));
  }
  QVERIFY(waitFor(tree,
                  m_store + QStringLiteral("/%1%2.gpg").arg(prefix).arg(n - 1))
              .isValid());
  QTest::qWait(1000);
  QSignalSpy loaded(&tree, &StoreTree::directoryLoaded);
  const QFileSystemModel *before = &tree.fileSystem();
  // As git does: every entry replaced by a new file.
  for (int i = 0; i < n; ++i) {
    const QString path =
        QDir(m_store).filePath(QStringLiteral("%1%2.gpg").arg(prefix).arg(i));
    QFile f(path + QStringLiteral(".new"));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("y");
    f.close();
    QVERIFY(QFile::remove(path));
    QVERIFY(QFile::rename(path + QStringLiteral(".new"), path));
    // Spread over a second, as a pull writes: the window keeps running.
    if (i % 200 == 199) {
      QTest::qWait(100);
    }
  }
  QTRY_VERIFY_WITH_TIMEOUT(&tree.fileSystem() != before, 10000);
  QTest::qWait(1500);
  int swaps = 0;
  for (const QList<QVariant> &args : std::as_const(loaded)) {
    swaps += args.at(0).toString() == m_store ? 1 : 0;
  }
  QVERIFY2(swaps >= 1 && swaps <= 2, qPrintable(QString::number(swaps)));
  QVERIFY(
      waitFor(tree, m_store + QStringLiteral("/%1%2.gpg").arg(prefix).arg(0))
          .isValid());
}

/**
 * @brief A reload() asked for while one is being built runs after it: what
 *        changed meanwhile may be missing from the first.
 */
void tst_storetree::aReloadAskedForDuringOneRunsAfterIt() {
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  QVERIFY(waitFor(tree, m_store + QStringLiteral("/top.gpg")).isValid());
  QTest::qWait(500);
  const QFileSystemModel *first = &tree.fileSystem();
  tree.reload();
  tree.reload();
  QTRY_VERIFY_WITH_TIMEOUT(&tree.fileSystem() != first, 10000);
  const QFileSystemModel *second = &tree.fileSystem();
  QTRY_VERIFY_WITH_TIMEOUT(&tree.fileSystem() != second, 10000);
}

/**
 * @brief A reload swaps in its model as soon as every folder is listed, not
 *        at the deadline: with the deadline far off, the swap still comes.
 */
void tst_storetree::aReloadSwapsOnceItsListingsAreIn() {
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  view.expand(waitFor(tree, m_store + QStringLiteral("/folder")));
  QVERIFY(
      waitFor(tree, m_store + QStringLiteral("/folder/inner.gpg")).isValid());
  QTest::qWait(500);
  tree.m_freshDeadline.setInterval(60000);
  const QFileSystemModel *before = &tree.fileSystem();
  tree.reload();
  QTRY_VERIFY_WITH_TIMEOUT(&tree.fileSystem() != before, 10000);
  QVERIFY(!tree.m_freshDeadline.isActive());
  QVERIFY(
      tree.indexFor(m_store + QStringLiteral("/folder/inner.gpg")).isValid());
}

/**
 * @brief A folder the new model listed but that was collapsed by the swap
 *        is still watched: expanded later, the model does not list it again.
 */
void tst_storetree::aFolderCollapsedDuringAReloadStaysWatched() {
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  view.expand(waitFor(tree, m_store + QStringLiteral("/folder")));
  QVERIFY(
      waitFor(tree, m_store + QStringLiteral("/folder/inner.gpg")).isValid());
  QTest::qWait(500);
  const QFileSystemModel *before = &tree.fileSystem();
  tree.reload();
  view.collapse(tree.indexFor(m_store + QStringLiteral("/folder")));
  QTRY_VERIFY_WITH_TIMEOUT(&tree.fileSystem() != before, 10000);
  view.expand(tree.indexFor(m_store + QStringLiteral("/folder")));
  // The entry must come by a reload, not by a listing still under way.
  QTest::qWait(500);
  const QFileSystemModel *listed = &tree.fileSystem();
  makeEntry(QStringLiteral("folder/later.gpg"));
  QTRY_VERIFY_WITH_TIMEOUT(&tree.fileSystem() != listed, 10000);
  QVERIFY(
      waitFor(tree, m_store + QStringLiteral("/folder/later.gpg")).isValid());
}

/**
 * @brief A store shown again after another is listed afresh: a model that
 *        listed it before kept its folders as they were, unwatched while
 *        the other store was shown.
 */
void tst_storetree::aStoreShownAgainIsListedAfresh() {
  const QString other = QDir(m_dir.path()).filePath(QStringLiteral("other"));
  QVERIFY(QDir().mkpath(other));
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  view.expand(waitFor(tree, m_store + QStringLiteral("/folder")));
  QVERIFY(
      waitFor(tree, m_store + QStringLiteral("/folder/inner.gpg")).isValid());
  tree.setStore(other);
  QTest::qWait(300);
  makeEntry(QStringLiteral("folder/meanwhile.gpg"));
  QTest::qWait(500);
  tree.setStore(m_store);
  view.expand(waitFor(tree, m_store + QStringLiteral("/folder")));
  QVERIFY(waitFor(tree, m_store + QStringLiteral("/folder/meanwhile.gpg"))
              .isValid());
  // The entry must come by a reload, not by a listing still under way.
  QTest::qWait(500);
  const QFileSystemModel *listed = &tree.fileSystem();
  makeEntry(QStringLiteral("folder/back.gpg"));
  QTRY_VERIFY_WITH_TIMEOUT(&tree.fileSystem() != listed, 10000);
  QVERIFY(
      waitFor(tree, m_store + QStringLiteral("/folder/back.gpg")).isValid());
}

/**
 * @brief A search widened after a reload still finds entries in folders it
 *        hid: the fresh model lists every folder the old one had, not only
 *        the expanded ones, and keeps watching them for the next reload
 *        (Henk's review of #2409). A folder never listed is judged by its
 *        name alone, and a hidden one cannot be expanded.
 */
void tst_storetree::aSearchWidenedAfterAReloadStillFindsEveryFolder() {
  QVERIFY(QDir().mkpath(m_store + QStringLiteral("/other")));
  QVERIFY(QDir().mkpath(m_store + QStringLiteral("/work")));
  makeEntry(QStringLiteral("other/banana.gpg"));
  makeEntry(QStringLiteral("work/bank.gpg"));
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  view.show();
  const QString other = m_store + QStringLiteral("/other");
  const QString work = m_store + QStringLiteral("/work");
  QVERIFY(waitFor(tree, other).isValid());
  QVERIFY(waitFor(tree, work).isValid());
  // A key typed, as MainWindow does it: expandAll(), then the filter.
  view.expandAll();
  QTRY_COMPARE(view.model()->rowCount(tree.indexFor(other)), 1);
  QTRY_COMPARE(view.model()->rowCount(tree.indexFor(work)), 1);
  tree.setFilter(StoreModel::wordsFilter(QStringLiteral("bank")));
  QVERIFY(!tree.indexFor(other).isValid());

  const QFileSystemModel *before = &tree.fileSystem();
  makeEntry(QStringLiteral("work/saved.gpg"));
  QTRY_VERIFY_WITH_TIMEOUT(&tree.fileSystem() != before, 10000);
  // A second save: the hidden folder must still be watched after the first
  // swap, or this reload no longer lists it.
  const QFileSystemModel *again = &tree.fileSystem();
  makeEntry(QStringLiteral("work/saved-again.gpg"));
  QTRY_VERIFY_WITH_TIMEOUT(&tree.fileSystem() != again, 10000);

  // Backspace: the search widens to "ban".
  view.expandAll();
  tree.setFilter(StoreModel::wordsFilter(QStringLiteral("ban")));
  QVERIFY(tree.indexFor(work).isValid());
  QTRY_VERIFY2_WITH_TIMEOUT(tree.indexFor(other).isValid(),
                            "other/banana is found", 3000);
}

/**
 * @brief A current folder removed on disk is reported after the reload, so
 *        a menu opened on it closes instead of acting on the store root; a
 *        current folder that is still there is not reported.
 */
void tst_storetree::aCurrentFolderThatIsGoneIsReported() {
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  const QString folder = m_store + QStringLiteral("/folder");
  const QString deeper = folder + QStringLiteral("/deeper");
  view.expand(waitFor(tree, folder));
  view.setCurrentIndex(waitFor(tree, deeper));
  QSignalSpy gone(&tree, &StoreTree::currentEntryLost);
  QTest::qWait(500);

  const QFileSystemModel *before = &tree.fileSystem();
  makeEntry(QStringLiteral("folder/beside-deeper.gpg"));
  QTRY_VERIFY_WITH_TIMEOUT(&tree.fileSystem() != before, 10000);
  QCOMPARE(gone.count(), 0);
  QCOMPARE(tree.currentDir(false), deeper + QDir::separator());

  const QFileSystemModel *listed = &tree.fileSystem();
  QVERIFY(QDir(deeper).removeRecursively());
  QTRY_VERIFY_WITH_TIMEOUT(&tree.fileSystem() != listed, 10000);
  QCOMPARE(gone.count(), 1);
  QCOMPARE(gone.first().at(0).toString(), deeper);
}

/**
 * @brief A folder the shown model lists while reload() builds is listed in
 *        the fresh model too: the build took its list of folders before, so
 *        a search after the swap judged it by its name alone.
 */
void tst_storetree::aFolderListedDuringABuildIsInTheFreshModel() {
  QVERIFY(QDir().mkpath(m_store + QStringLiteral("/during/inside")));
  makeEntry(QStringLiteral("during/inside/needle.gpg"));
  const QString inside = m_store + QStringLiteral("/during/inside");
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  view.show();
  view.expand(waitFor(tree, m_store + QStringLiteral("/during")));
  QVERIFY(waitFor(tree, inside).isValid());
  QTest::qWait(500);
  QVERIFY(!tree.m_watcher.directories().contains(inside));

  QFileSystemModel *before = &tree.fileSystem();
  tree.reload();
  QVERIFY(tree.m_fresh != nullptr);
  // The shown model reports the listing while the build runs.
  emit before->directoryLoaded(inside);
  // A search before the swap: the folder is not expanded, and once hidden
  // the next key's expandAll() cannot reach it.
  tree.setFilter(StoreModel::wordsFilter(QStringLiteral("needle")));
  QTRY_VERIFY_WITH_TIMEOUT(&tree.fileSystem() != before, 10000);

  view.expandAll();
  tree.setFilter(StoreModel::wordsFilter(QStringLiteral("needl")));
  QTRY_VERIFY2_WITH_TIMEOUT(
      tree.indexFor(inside + QStringLiteral("/needle.gpg")).isValid(),
      "during/inside/needle is found", 3000);
}

/**
 * @brief A current folder the swap came too early for (the deadline, before
 *        its listing) is reported lost, then made current again once it is
 *        listed; the search is applied again then, so it shows.
 */
void tst_storetree::aCurrentFolderNotListedAtTheSwapComesBack() {
  QVERIFY(QDir().mkpath(m_store + QStringLiteral("/late")));
  makeEntry(QStringLiteral("late/pick.gpg"));
  const QString late = m_store + QStringLiteral("/late");
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  view.show();
  view.expand(waitFor(tree, late));
  QVERIFY(waitFor(tree, late + QStringLiteral("/pick.gpg")).isValid());
  // The folder shows only through its entry.
  tree.setFilter(StoreModel::wordsFilter(QStringLiteral("pick")));
  view.setCurrentIndex(waitFor(tree, late));
  QTest::qWait(500);

  QSignalSpy lost(&tree, &StoreTree::currentEntryLost);
  tree.m_freshDeadline.setInterval(0);
  const QFileSystemModel *before = &tree.fileSystem();
  tree.reload();
  QTRY_VERIFY_WITH_TIMEOUT(&tree.fileSystem() != before, 10000);
  QCOMPARE(lost.count(), 1);
  QTRY_COMPARE_WITH_TIMEOUT(tree.currentDir(false), late + QDir::separator(),
                            5000);
  QVERIFY(tree.indexFor(late + QStringLiteral("/pick.gpg")).isValid());
}

/**
 * @brief An entry picked while a restore waits ends it: a later listing
 *        must not make the lost folder current again, also not after that
 *        pick was cleared again (a deselect).
 */
void tst_storetree::aPickAfterTheSwapEndsTheRestore() {
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  view.show();
  const QString folder = m_store + QStringLiteral("/folder");
  const QModelIndex top = waitFor(tree, m_store + QStringLiteral("/top.gpg"));
  QVERIFY(waitFor(tree, folder).isValid());
  view.setCurrentIndex(QModelIndex());
  // As a swap leaves it when the current folder was not listed yet.
  tree.m_restoreCurrent = folder;
  view.setCurrentIndex(top);
  view.setCurrentIndex(QModelIndex());
  // A listing, or a key in the search, tries the restore.
  tree.setFilter(QRegularExpression());
  QVERIFY2(!view.currentIndex().isValid(), "the deselect stays");
  QVERIFY(tree.m_restoreCurrent.isEmpty());

  // Without a pick the restore does run.
  tree.m_restoreCurrent = folder;
  tree.setFilter(QRegularExpression());
  QCOMPARE(tree.currentDir(false), folder + QDir::separator());
}

/**
 * @brief The folder actions go by the selected row. A row can be current
 *        without being selected (the keyboard focus makes the first row
 *        current when it reaches the tree, a Ctrl+click deselects a row and
 *        leaves it current), and nothing shows such a row as chosen:
 *        currentDir() is the store then, a reload does not put the row back
 *        selected, and it does not stand in the way of a restore.
 */
void tst_storetree::aRowThatIsOnlyCurrentIsNotThePickedFolder() {
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  const QString root = QDir(m_store).absolutePath() + QDir::separator();
  const QString folder = m_store + QStringLiteral("/folder");
  const QModelIndex shown = waitFor(tree, folder);
  QVERIFY(shown.isValid());

  view.selectionModel()->setCurrentIndex(shown, QItemSelectionModel::NoUpdate);
  QCOMPARE(view.currentIndex(), shown);
  QVERIFY(!view.selectionModel()->hasSelection());
  QVERIFY(!tree.selectedIndex().isValid());
  QCOMPARE(tree.currentDir(false), root);
  QCOMPARE(tree.currentDir(true), QString());

  // A restore still waiting takes the place of a row nobody picked.
  const QString deeper = folder + QStringLiteral("/deeper");
  QVERIFY(waitFor(tree, deeper).isValid());
  view.setCurrentIndex(QModelIndex());
  tree.m_restoreCurrent = deeper;
  view.selectionModel()->setCurrentIndex(waitFor(tree, folder),
                                         QItemSelectionModel::NoUpdate);
  QCOMPARE(tree.m_restoreCurrent, deeper);
  tree.setFilter(QRegularExpression());
  QCOMPARE(tree.currentDir(false), deeper + QDir::separator());

  // A reload keeps a picked row, and selects no row that was only current.
  view.setCurrentIndex(QModelIndex());
  view.selectionModel()->setCurrentIndex(waitFor(tree, folder),
                                         QItemSelectionModel::NoUpdate);
  QTest::qWait(500);
  const QFileSystemModel *before = &tree.fileSystem();
  makeEntry(QStringLiteral("beside-top.gpg"));
  QTRY_VERIFY_WITH_TIMEOUT(&tree.fileSystem() != before, 10000);
  QVERIFY2(!view.selectionModel()->hasSelection(),
           "the reload selected a row nobody picked");
  QCOMPARE(tree.currentDir(false), root);

  view.setCurrentIndex(waitFor(tree, folder));
  QCOMPARE(tree.selectedIndex(), view.currentIndex());
  QCOMPARE(tree.currentDir(false), folder + QDir::separator());
  const QFileSystemModel *listed = &tree.fileSystem();
  makeEntry(QStringLiteral("beside-top-2.gpg"));
  QTRY_VERIFY_WITH_TIMEOUT(&tree.fileSystem() != listed, 10000);
  QCOMPARE(tree.currentDir(false), folder + QDir::separator());
}

/**
 * @brief The way out for a row that only has the keyboard focus frame:
 *        Space selects it, and an arrow key selects the row it moves to.
 */
void tst_storetree::spaceSelectsTheRowWithTheFocusFrame() {
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  const QString root = QDir(m_store).absolutePath() + QDir::separator();
  const QString folder = m_store + QStringLiteral("/folder");
  QVERIFY(waitFor(tree, folder).isValid());
  // Both top rows listed: the arrow key below needs a row to move to.
  QVERIFY(waitFor(tree, m_store + QStringLiteral("/top.gpg")).isValid());
  QTRY_VERIFY(view.model()->rowCount(view.rootIndex()) >= 2);

  // Only current, as after Tab into the tree: Space selects that row.
  view.selectionModel()->setCurrentIndex(waitFor(tree, folder),
                                         QItemSelectionModel::NoUpdate);
  QCOMPARE(tree.currentDir(false), root);
  QTest::keyClick(&view, Qt::Key_Space);
  QCOMPARE(tree.selectedIndex(), waitFor(tree, folder));
  QCOMPARE(tree.currentDir(false), folder + QDir::separator());

  // An arrow key selects the row it moves to, not the row with the frame.
  view.setCurrentIndex(QModelIndex());
  const QModelIndex framed = waitFor(tree, folder);
  view.selectionModel()->setCurrentIndex(framed, QItemSelectionModel::NoUpdate);
  const bool down = view.indexBelow(framed).isValid();
  const QModelIndex next =
      down ? view.indexBelow(framed) : view.indexAbove(framed);
  QVERIFY2(next.isValid(), "the store has a row beside the folder");
  QTest::keyClick(&view, down ? Qt::Key_Down : Qt::Key_Up);
  QCOMPARE(tree.selectedIndex(), next);
  QVERIFY(!view.selectionModel()->isSelected(framed));
}

/**
 * @brief Space also starts the view's keyboard search: with a name in the
 *        tree that starts with a space, Space selects that row and not the
 *        one with the focus frame. currentDir() goes by the selected row.
 */
void tst_storetree::spaceGoesToANameThatStartsWithASpace() {
  const QString spaced = m_store + QStringLiteral("/ spaced");
  QVERIFY(QDir().mkpath(spaced));
  // The tests share the store: the next one gets it without this folder.
  const auto tidy = qScopeGuard([&spaced] { QDir().rmdir(spaced); });
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  const QString folder = m_store + QStringLiteral("/folder");
  QVERIFY(waitFor(tree, folder).isValid());
  QVERIFY(waitFor(tree, spaced).isValid());
  QTRY_VERIFY(view.model()->rowCount(view.rootIndex()) >= 2);

  view.selectionModel()->setCurrentIndex(waitFor(tree, folder),
                                         QItemSelectionModel::NoUpdate);
  QTest::keyClick(&view, Qt::Key_Space);
  QCOMPARE(tree.selectedIndex(), waitFor(tree, spaced));
  QCOMPARE(tree.currentDir(false), spaced + QDir::separator());
}

/**
 * @brief A row selected inside a folder stays selected when that folder is
 *        collapsed again, out of sight: isShown() tells it from a row the
 *        tree draws.
 */
void tst_storetree::aRowInsideACollapsedFolderIsNotShown() {
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  view.show();
  const QString folder = m_store + QStringLiteral("/folder");
  const QString deeper = folder + QStringLiteral("/deeper");
  view.expand(waitFor(tree, folder));
  view.setCurrentIndex(waitFor(tree, deeper));
  QVERIFY(tree.isShown(tree.selectedIndex()));
  QVERIFY(tree.isShown(waitFor(tree, folder)));
  QVERIFY(!tree.isShown(QModelIndex()));

  view.collapse(waitFor(tree, folder));
  QCOMPARE(tree.selectedIndex(), waitFor(tree, deeper));
  QVERIFY(!tree.isShown(tree.selectedIndex()));
  QVERIFY(tree.isShown(waitFor(tree, folder)));
  // The leaf two folders down, with only the upper one collapsed.
  view.expand(waitFor(tree, deeper));
  QVERIFY(!tree.isShown(waitFor(tree, deeper + QStringLiteral("/leaf.gpg"))));
  view.expand(waitFor(tree, folder));
  QVERIFY(tree.isShown(waitFor(tree, deeper + QStringLiteral("/leaf.gpg"))));
}

/**
 * @brief A restore waits only for the listings a swap did not wait for: a
 *        folder that does not show once they are in is not made current
 *        later, when the user clears a search without matches (Henk's note
 *        on #2409).
 */
void tst_storetree::aRestoreEndsWithTheLateListings() {
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  view.show();
  const QString folder = m_store + QStringLiteral("/folder");
  QVERIFY(waitFor(tree, folder).isValid());
  view.setCurrentIndex(QModelIndex());
  // As a swap at the deadline leaves it, with one listing still under way.
  tree.m_restoreCurrent = folder;
  tree.m_stillListing = {folder};
  // A search without matches: the folder does not show.
  tree.setFilter(StoreModel::wordsFilter(QStringLiteral("nomatchatall")));
  QVERIFY(!tree.m_restoreCurrent.isEmpty());
  emit tree.fileSystem().directoryLoaded(folder);
  QVERIFY(tree.m_restoreCurrent.isEmpty());
  // The search box cleared, steps later.
  tree.setFilter(QRegularExpression());
  QVERIFY2(!view.currentIndex().isValid(), "the left folder stays left");
}

/**
 * @brief A current folder a full swap cannot show (its only match was
 *        removed) is reported lost and not waited for: clearing the search
 *        later does not make it current again.
 */
void tst_storetree::aCurrentHiddenAfterAFullSwapIsNotWaitedFor() {
  QVERIFY(QDir().mkpath(m_store + QStringLiteral("/fades")));
  const QString match = makeEntry(QStringLiteral("fades/pickfade.gpg"));
  makeEntry(QStringLiteral("fades/other.gpg"));
  const QString fades = m_store + QStringLiteral("/fades");
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  view.show();
  view.expand(waitFor(tree, fades));
  QVERIFY(waitFor(tree, match).isValid());
  tree.setFilter(StoreModel::wordsFilter(QStringLiteral("pickfade")));
  view.setCurrentIndex(waitFor(tree, fades));
  QTest::qWait(500);

  QSignalSpy lost(&tree, &StoreTree::currentEntryLost);
  const QFileSystemModel *before = &tree.fileSystem();
  QVERIFY(QFile::remove(match));
  QTRY_VERIFY_WITH_TIMEOUT(&tree.fileSystem() != before, 10000);
  // On a slow runner the swap may come at the deadline, with listings
  // still under way: the wait ends only once they are in.
  QTRY_VERIFY_WITH_TIMEOUT(tree.m_stillListing.isEmpty(), 10000);
  QCOMPARE(lost.count(), 1);
  QVERIFY(tree.m_restoreCurrent.isEmpty());
  tree.setFilter(QRegularExpression());
  QVERIFY2(!view.currentIndex().isValid(), "not made current later");
}

namespace {
/**
 * @brief The paths the view shows below its root, by walking the rows.
 *
 * Not by StoreTree::indexFor(): looking a path up has the file system model
 * list it, which is what these tests must not do for the tree.
 * @param tree The tree.
 * @param view Its view.
 * @return Absolute paths of every row shown.
 */
auto shownPaths(StoreTree &tree, const QTreeView &view) -> QStringList {
  QStringList shown;
  QList<QModelIndex> todo{view.rootIndex()};
  while (!todo.isEmpty()) {
    const QModelIndex parent = todo.takeLast();
    for (int row = 0; row < tree.proxy().rowCount(parent); ++row) {
      const QModelIndex child = tree.proxy().index(row, 0, parent);
      shown << tree.fileSystem().filePath(tree.proxy().mapToSource(child));
      todo.append(child);
    }
  }
  return shown;
}
} // namespace

/**
 * @brief A search on a tree nobody expanded finds an entry two folders
 *        down. The file system model lists a folder only when asked, and
 *        the filter judged one it had not listed by its name alone, so a
 *        word handed over by a second %QtPass (`qtpass leaf`) or pasted
 *        into the search box showed an empty tree.
 */
void tst_storetree::aSearchFindsEntriesInFoldersNeverListed() {
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  const QString leaf = m_store + QStringLiteral("/folder/deeper/leaf.gpg");
  QTRY_VERIFY(
      shownPaths(tree, view).contains(m_store + QStringLiteral("/top.gpg")));
  QFileSystemModel &fs = tree.fileSystem();
  QVERIFY2(fs.canFetchMore(fs.index(m_store + QStringLiteral("/folder"))),
           "the folder is not listed yet");

  QSignalSpy refreshed(&tree, &StoreTree::searchRefreshed);
  tree.setFilter(StoreModel::wordsFilter(QStringLiteral("leaf")));
  QTRY_VERIFY2_WITH_TIMEOUT(
      shownPaths(tree, view).contains(leaf),
      qPrintable(shownPaths(tree, view).join(QStringLiteral(", "))), 5000);
  QTRY_VERIFY2_WITH_TIMEOUT(refreshed.count() >= 1,
                            "and says so, for the view to expand", 3000);
  QVERIFY(
      !shownPaths(tree, view).contains(m_store + QStringLiteral("/top.gpg")));

  // Without a search nothing is listed ahead of the user.
  QTreeView other;
  StoreTree lazy(&other);
  lazy.setStore(m_store);
  QTRY_VERIFY(
      shownPaths(lazy, other).contains(m_store + QStringLiteral("/top.gpg")));
  lazy.setFilter(QRegularExpression());
  QTest::qWait(300);
  QFileSystemModel &lazyFs = lazy.fileSystem();
  QVERIFY(
      lazyFs.canFetchMore(lazyFs.index(m_store + QStringLiteral("/folder"))));
}

/**
 * @brief The folders a search lists end at a link, as the tree never shows
 *        what is behind one: a planted `loop -> .` would be listed level
 *        after level without end.
 */
void tst_storetree::aSearchListsNothingBehindALink() {
#ifdef Q_OS_WIN
  QSKIP("symbolic links need privileges on Windows");
#else
  const QString loop = QDir(m_store).filePath(QStringLiteral("loop"));
  // The store outlives a test function: an earlier one may have left it.
  QVERIFY(QFileInfo(loop).isSymLink() ||
          QFile::link(QStringLiteral("."), loop));
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  QTRY_VERIFY(shownPaths(tree, view).contains(loop));

  QSignalSpy listed(&tree, &StoreTree::directoryLoaded);
  tree.setFilter(StoreModel::wordsFilter(QStringLiteral("leaf")));
  QTRY_VERIFY_WITH_TIMEOUT(
      shownPaths(tree, view)
          .contains(m_store + QStringLiteral("/folder/deeper/leaf.gpg")),
      5000);
  QTest::qWait(500);
  QFileSystemModel &fs = tree.fileSystem();
  QCOMPARE(fs.rowCount(fs.index(loop)), 0);
  for (const QList<QVariant> &signal : std::as_const(listed)) {
    QVERIFY2(!signal.first().toString().contains(QStringLiteral("/loop")),
             qPrintable(signal.first().toString()));
  }
#endif
}

/**
 * @brief A filter that hides the whole store leaves the view without its
 *        root; when rows of the store show again without a new filter, the
 *        view is rooted at the store again. With Qt 6.8 a second %QtPass
 *        that named an entry exactly (`qtpass folder/deeper/leaf`) left the
 *        tree showing the file system from "/" down.
 */
void tst_storetree::aStoreAFilterHidWholeIsTheRootAgain() {
  QTreeView view;
  StoreTree tree(&view);
  tree.setStore(m_store);
  const QString leaf = m_store + QStringLiteral("/folder/deeper/leaf.gpg");
  QTRY_VERIFY(
      shownPaths(tree, view).contains(m_store + QStringLiteral("/top.gpg")));

  // As MainWindow does for a name from a second instance: the filter, then
  // the look-up of the entry named exactly.
  tree.setFilter(StoreModel::wordsFilter(QStringLiteral("folder/deeper/leaf")));
  QVERIFY2(!view.rootIndex().isValid(), "nothing listed matches yet");
  // Qt 6.8 maps the entry although the filter still hides its folders; a
  // later Qt has the model show the store for the look-up.
  (void)tree.indexFor(leaf);
  if (tree.rootIndex().isValid()) {
    QCOMPARE(view.rootIndex(), tree.rootIndex());
  }
  // The search lists the folders: the store shows, as the view's root.
  QTRY_VERIFY_WITH_TIMEOUT(tree.rootIndex().isValid(), 5000);
  QCOMPARE(view.rootIndex(), tree.rootIndex());
  const QStringList onlyTheMatch{m_store + QStringLiteral("/folder"),
                                 m_store + QStringLiteral("/folder/deeper"),
                                 leaf};
  QTRY_COMPARE_WITH_TIMEOUT(shownPaths(tree, view), onlyTheMatch, 5000);
}

QTEST_MAIN(tst_storetree)
#include "tst_storetree.moc"
