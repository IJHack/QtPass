// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include <memory>

#include <QAbstractButton>
#include <QApplication>
#include <QDataStream>
#include <QDir>
#include <QElapsedTimer>
#include <QFileSystemModel>
#include <QMessageBox>
#include <QMimeData>
#include <QTimer>
#include <QtTest>

#include "../../../src/pass.h"
#include "../../../src/storemodel.h"
#include "../testpass.h"

class tst_storemodel : public QObject {
  Q_OBJECT

private Q_SLOTS:
  void dataRemovesGpgExtension();
  void dataWithInvalidIndex();
  void flagsWithValidIndex();
  void flagsWithInvalidIndex();
  void mimeTypes();
  void mimeData();
  void mimeDataRoundTripFile();
  void mimeDataRoundTripDirectory();
  void mimeDataDeserializeUnknownKind();
  void canDropNullData();
  void canDropWrongMimeType();
  void canDropEmptyEncodedData();
  void canDropColumnGreaterThanZero();
  void canDropDirOnDir();
  void canDropFileOnDir();
  void canDropFileOnFile();
  void canDropDirOnFile();
  void aDropAtTheEdgeOfAFolderRowIsRefused();
  void noToForceOverwriteCallsNoBackend();
  void dropMimeDataRejectsSourceOutsideStore();
  void dropMimeDataRejectsAbsoluteOutsideSource();
  void dropMimeDataRejectsSymlinkEscape();
  void dropWithoutBackendDoesNothing();
  void dropIgnoreActionAcceptsWithoutCallingTheBackend();
  void dropFileOntoFolderMovesItIntoTheFolder();
  void dropFileOntoFolderWithCopyActionCopies();
  void dropAsksBeforeAPassRunGivesEntriesNewReaders();
  void dropFolderOntoFolderNestsIt();
  void dropOfWhatChangedKindCallsNoBackend();
  void lessThan();
  void lessThanDirsFirst();
  void supportedDropActions();
  void supportedDragActions();
  void filterAcceptsRowHidden();
  void filterExcludesGitDirectory();
  void filterAcceptsRowVisible();
  void filterAcceptsAColonName();
  void setModelAndStore();
  void showThisWithNullFs();
  void showThisAsksNoParent();
  void wordsFilterMatchesInOrder();
  void wordsFilterDoesNotBacktrack();
  void getStoreBasic();
  void filterRegularExpression();
  void setStoreUpdatesPath();
  void dataEditRoleKeepsGpgExtension();
  void dataKeepsGpgOnAFolderName();
  void filterAcceptsNonGpgFileMatchingRegex();
  void rootIndexForNullFs();
  void rootIndexForMatchesManualMapping();
};

/**
 * @brief ".gpg" is dropped from an entry's name, not from a folder's: a
 *        folder renamed to "admins.gpg" must not pass in the tree for the
 *        "admins" it may stand in for (scan finding ANT-2026-VO6BE4T0).
 */
void tst_storemodel::dataKeepsGpgOnAFolderName() {
  QTemporaryDir tempDir;
  QVERIFY(QDir(tempDir.path()).mkdir(QStringLiteral("admins.gpg")));
  QFile f(tempDir.path() + "/admins.gpg/root-pw.gpg");
  QVERIFY(f.open(QFile::WriteOnly));
  f.close();

  QFileSystemModel fsm;
  fsm.setRootPath(tempDir.path());
  StoreModel sm;
  sm.setModelAndStore(&fsm, tempDir.path());

  const QModelIndex folder =
      sm.mapFromSource(fsm.index(tempDir.path() + "/admins.gpg"));
  QCOMPARE(sm.data(folder, Qt::DisplayRole).toString(),
           QStringLiteral("admins.gpg"));
  const QModelIndex entry =
      sm.mapFromSource(fsm.index(tempDir.path() + "/admins.gpg/root-pw.gpg"));
  QCOMPARE(sm.data(entry, Qt::DisplayRole).toString(),
           QStringLiteral("root-pw"));

  // The search matches the name shown: a folder with entries that do not
  // match, and an empty folder too.
  sm.setFilterRegularExpression(
      QRegularExpression(QStringLiteral("admins\\.gpg$")));
  QVERIFY(sm.showThis(fsm.index(tempDir.path() + "/admins.gpg")));
  QVERIFY(QDir(tempDir.path()).mkdir(QStringLiteral("empty.gpg")));
  const QModelIndex empty = fsm.index(tempDir.path() + "/empty.gpg");
  sm.setFilterRegularExpression(
      QRegularExpression(QStringLiteral("empty\\.gpg$")));
  QVERIFY(sm.showThis(empty));
}

void tst_storemodel::dataRemovesGpgExtension() {
  QTemporaryDir tempDir;
  QFile f(tempDir.path() + "/test.gpg");
  QVERIFY(f.open(QFile::WriteOnly));
  f.close();

  QFileSystemModel fsm;
  fsm.setRootPath(tempDir.path());

  StoreModel sm;
  sm.setModelAndStore(&fsm, tempDir.path());

  QModelIndex sourceIndex = fsm.index(tempDir.path() + "/test.gpg");
  QModelIndex proxyIndex = sm.mapFromSource(sourceIndex);
  QVariant displayData = sm.data(proxyIndex, Qt::DisplayRole);
  QVERIFY(displayData.isValid());
  QVERIFY(displayData.canConvert<QString>());
  QString name = displayData.toString();
  QVERIFY(!name.endsWith(".gpg"));
}

void tst_storemodel::flagsWithValidIndex() {
  QTemporaryDir tempDir;
  QFile f(tempDir.path() + "/test.gpg");
  QVERIFY(f.open(QFile::WriteOnly));
  f.close();

  QFileSystemModel fsm;
  fsm.setRootPath(tempDir.path());

  StoreModel sm;
  sm.setModelAndStore(&fsm, tempDir.path());

  QModelIndex sourceIndex = fsm.index(tempDir.path() + "/test.gpg");
  QModelIndex proxyIndex = sm.mapFromSource(sourceIndex);
  Qt::ItemFlags flags = sm.flags(proxyIndex);
  QVERIFY(flags & Qt::ItemIsDragEnabled);
  QVERIFY(flags & Qt::ItemIsDropEnabled);
}

void tst_storemodel::flagsWithInvalidIndex() {
  QTemporaryDir tempDir;
  QFileSystemModel fsm;
  StoreModel sm;
  sm.setModelAndStore(&fsm, tempDir.path());

  QModelIndex invalidIndex;
  Qt::ItemFlags flags = sm.flags(invalidIndex);
  QVERIFY(flags & Qt::ItemIsDropEnabled);
}

void tst_storemodel::mimeTypes() {
  StoreModel sm;
  QStringList types = sm.mimeTypes();
  QVERIFY2(types.contains(kStoreDragMimeType),
           "mimeTypes() should advertise the store drag MIME type");
}

void tst_storemodel::lessThan() {
  QTemporaryDir tempDir;
  QFile passwordA(tempDir.path() + "/aaa.gpg");
  QVERIFY(passwordA.open(QFile::WriteOnly));
  passwordA.close();
  QFile passwordB(tempDir.path() + "/bbb.gpg");
  QVERIFY(passwordB.open(QFile::WriteOnly));
  passwordB.close();

  QFileSystemModel fsm;
  fsm.setRootPath(tempDir.path());

  StoreModel sm;
  sm.setModelAndStore(&fsm, tempDir.path());

  QModelIndex indexA = fsm.index(tempDir.path() + "/aaa.gpg");
  QModelIndex indexB = fsm.index(tempDir.path() + "/bbb.gpg");

  QVERIFY(sm.lessThan(indexA, indexB));
}

void tst_storemodel::supportedDropActions() {
  StoreModel sm;
  Qt::DropActions actions = sm.supportedDropActions();
  QVERIFY(actions & Qt::CopyAction);
  QVERIFY(actions & Qt::MoveAction);
}

void tst_storemodel::supportedDragActions() {
  StoreModel sm;
  Qt::DropActions actions = sm.supportedDragActions();
  QVERIFY(actions & Qt::CopyAction);
  QVERIFY(actions & Qt::MoveAction);
}

void tst_storemodel::filterAcceptsRowHidden() {
  QTemporaryDir tempDir;
  QFile f(tempDir.path() + "/secret.gpg");
  QVERIFY(f.open(QFile::WriteOnly));
  f.close();

  QFileSystemModel fsm;
  fsm.setRootPath(tempDir.path());

  StoreModel sm;
  sm.setModelAndStore(&fsm, tempDir.path());

  sm.setFilterRegularExpression("nothing-matches-this");
  QModelIndex index = fsm.index(tempDir.path() + "/secret.gpg");
  bool result = sm.filterAcceptsRow(index.row(), index.parent());
  QVERIFY(!result);
}

void tst_storemodel::filterExcludesGitDirectory() {
  QTemporaryDir tempDir;
  QDir dir(tempDir.path());
  QVERIFY(dir.mkdir(".git"));

  QFileSystemModel fsm;
  fsm.setRootPath(tempDir.path());

  StoreModel sm;
  sm.setModelAndStore(&fsm, tempDir.path());

  QModelIndex gitIndex = fsm.index(tempDir.path() + "/.git");
  bool result = sm.filterAcceptsRow(gitIndex.row(), gitIndex.parent());
  QVERIFY2(!result, ".git directory should be hidden");
}

/**
 * @brief An entry whose name starts with ':' is part of the store and shown,
 *        not taken for a Qt resource path outside it (follow-up to scan
 *        finding ANT-2026-70DZK0Q9).
 */
void tst_storemodel::filterAcceptsAColonName() {
#ifdef Q_OS_WIN
  QSKIP("Windows does not allow ':' in a file or directory name");
#endif
  QTemporaryDir tempDir;
  QFile passwordFile(tempDir.path() + "/:colon.gpg");
  QVERIFY(passwordFile.open(QFile::WriteOnly));
  passwordFile.close();

  QFileSystemModel fsm;
  fsm.setRootPath(tempDir.path());

  StoreModel sm;
  sm.setModelAndStore(&fsm, tempDir.path());

  sm.setFilterRegularExpression("colon");
  QModelIndex index = fsm.index(tempDir.path() + "/:colon.gpg");
  QVERIFY(index.isValid());
  QVERIFY(sm.filterAcceptsRow(index.row(), index.parent()));
}

void tst_storemodel::filterAcceptsRowVisible() {
  QTemporaryDir tempDir;
  QFile passwordFile(tempDir.path() + "/mypassword.gpg");
  QVERIFY(passwordFile.open(QFile::WriteOnly));
  passwordFile.close();

  QFileSystemModel fsm;
  fsm.setRootPath(tempDir.path());

  StoreModel sm;
  sm.setModelAndStore(&fsm, tempDir.path());

  sm.setFilterRegularExpression("password");
  QModelIndex index = fsm.index(tempDir.path() + "/mypassword.gpg");
  bool result = sm.filterAcceptsRow(index.row(), index.parent());
  QVERIFY(result);
}

void tst_storemodel::dataWithInvalidIndex() {
  QFileSystemModel fsm;
  QTemporaryDir tempDir;
  StoreModel sm;
  sm.setModelAndStore(&fsm, tempDir.path());

  QModelIndex invalidIndex;
  QVariant result = sm.data(invalidIndex, Qt::DisplayRole);
  QVERIFY(result.isNull());
}

void tst_storemodel::mimeData() {
  QTemporaryDir tempDir;
  QFile testFile(tempDir.path() + "/testfile.gpg");
  QVERIFY(testFile.open(QFile::WriteOnly));
  testFile.close();

  QFileSystemModel fsm;
  fsm.setRootPath(tempDir.path());

  StoreModel sm;
  sm.setModelAndStore(&fsm, tempDir.path());

  QModelIndex sourceIndex = fsm.index(tempDir.path() + "/testfile.gpg");
  QModelIndex proxyIndex = sm.mapFromSource(sourceIndex);
  QMimeData *data = sm.mimeData(QModelIndexList() << proxyIndex);
  QVERIFY2(data != nullptr, "mimeData() should return a non-null QMimeData");
  QVERIFY2(data->hasFormat(kStoreDragMimeType),
           "mimeData() should carry the store drag MIME type");
  delete data;
}

void tst_storemodel::lessThanDirsFirst() {
#ifdef Q_OS_MAC
  QSKIP("Directory sorting differs on macOS");
#else
  QTemporaryDir tempDir;
  QVERIFY(QDir(tempDir.path()).mkdir("folder"));
  QVERIFY(QDir(tempDir.path()).exists("folder"));
  QFile file(tempDir.path() + "/file.gpg");
  QVERIFY(file.open(QFile::WriteOnly));
  file.close();

  QFileSystemModel fsm;
  fsm.setRootPath(tempDir.path());

  StoreModel sm;
  sm.setModelAndStore(&fsm, tempDir.path());

  QCoreApplication::processEvents();
  QTRY_VERIFY(fsm.index(tempDir.path() + "/folder").isValid());
  QTRY_VERIFY(fsm.index(tempDir.path() + "/file.gpg").isValid());

  QModelIndex sourceFolderIdx = fsm.index(tempDir.path() + "/folder");
  QModelIndex sourceFileIdx = fsm.index(tempDir.path() + "/file.gpg");

  QVERIFY(sm.lessThan(sourceFolderIdx, sourceFileIdx));
#endif
}

void tst_storemodel::setModelAndStore() {
  QFileSystemModel fsm;
  StoreModel sm;

  QString storePath = "/test/store";
  sm.setModelAndStore(&fsm, storePath);

  QVERIFY(sm.sourceModel() == &fsm);
}

void tst_storemodel::showThisWithNullFs() {
  StoreModel sm;
  QModelIndex index;
  bool result = sm.showThis(index);
  QVERIFY(!result);
}

namespace {
/// A file system model that counts parent() calls.
class ParentCountingModel : public QFileSystemModel {
public:
  /// How often parent() was asked since the last reset.
  mutable int parents = 0;
  /**
   * @brief Count the call, then answer as QFileSystemModel does.
   * @param child The index whose parent is asked.
   * @return The parent's index.
   */
  [[nodiscard]] auto parent(const QModelIndex &child) const
      -> QModelIndex override {
    ++parents;
    return QFileSystemModel::parent(child);
  }
  using QFileSystemModel::parent;
};
} // namespace

/**
 * @brief The filter takes each row's path from the row itself. Through
 * parent(), QFileSystemModel looks each folder up among all its siblings,
 * so a co-writer's push of many one-entry folders made every key typed in
 * the search freeze the window (scan finding ANT-2026-YL6RC1I6).
 */
void tst_storemodel::showThisAsksNoParent() {
  QTemporaryDir tempDir;
  const QString store = tempDir.path() + "/store";
  QVERIFY(QDir(store).mkpath("archive/2026"));
  QVERIFY(QDir(tempDir.path()).mkpath("other"));
  for (const QString &name :
       {store + "/archive/2026/bank.gpg", tempDir.path() + "/other/bank.gpg"}) {
    QFile entry(name);
    QVERIFY(entry.open(QFile::WriteOnly));
  }

  ParentCountingModel fsm;
  fsm.setRootPath(tempDir.path());
  StoreModel sm;
  sm.setModelAndStore(&fsm, store);
  const QModelIndex folder = fsm.index(store + "/archive");
  const QModelIndex leaf = fsm.index(store + "/archive/2026/bank.gpg");
  const QModelIndex outside = fsm.index(tempDir.path() + "/other/bank.gpg");
  QVERIFY(leaf.isValid());
  QVERIFY(outside.isValid());
  QTRY_VERIFY(fsm.fileInfo(leaf).exists());
  QTRY_VERIFY(fsm.fileInfo(outside).exists());
  QTRY_COMPARE(fsm.rowCount(folder), 1);

  fsm.parents = 0;
  sm.setFilterRegularExpression("2026/bank");
  QVERIFY2(sm.showThis(leaf), "matched on its path in the store");
  QVERIFY2(sm.showThis(folder), "a folder holding a match is shown");
  sm.setFilterRegularExpression("bank");
  QVERIFY2(!sm.showThis(outside), "an entry outside the store is not");
  sm.setFilterRegularExpression("nothing-matches-this");
  QVERIFY(!sm.showThis(leaf));
  QCOMPARE(fsm.parents, 0);
}

/**
 * @brief The search box's words match literally and in order, with anything
 *        in between, in any case, and across a line break in a name.
 */
void tst_storemodel::wordsFilterMatchesInOrder() {
  const auto matches = [](const QString &query, const QString &path) {
    return StoreModel::wordsFilter(query).match(path).hasMatch();
  };
  QVERIFY(matches("work vpn", "work/acme/vpn"));
  QVERIFY(matches("WORK  Vpn", "work/acme/vpn"));
  QVERIFY(!matches("vpn work", "work/acme/vpn"));
  QVERIFY(matches("acme", "work/acme/vpn"));
  QVERIFY(matches("o v", "work/acme/vpn"));
  QVERIFY2(!matches("cme acme", "work/acme/vpn"), "words do not overlap");
  QVERIFY(matches("ab abc", "xab/abc"));
  QVERIFY(matches("[team] (x)", "a/[team]/b(x)"));
  QVERIFY(!matches("[team]", "a/team/b"));
  QVERIFY(matches("first second", "first\nsecond"));
  QVERIFY(StoreModel::wordsFilter("   ").pattern().isEmpty());
  QVERIFY(StoreModel::wordsFilter("x").isValid());
}

/**
 * @brief A path that holds the first word, repeats the second and lacks the
 * last is searched once: joined with a greedy `.*`, PCRE backtracked through
 * every repeat, and a co-writer's long folder names froze the search (scan
 * finding ANT-2026-TMKUCXVJ).
 */
void tst_storemodel::wordsFilterDoesNotBacktrack() {
  // As pushed: 14 nested folders of 250 characters repeating both words, and
  // the filter asked for every folder on the way to each of 200 files.
  const QString folder = QStringLiteral("customersacme").repeated(20).left(250);
  QStringList paths;
  QString path = QStringLiteral("customers/acme");
  for (int depth = 0; depth < 14; ++depth) {
    path += QLatin1Char('/') + folder;
    for (int file = 0; file < 200; ++file) {
      paths << path + QStringLiteral("/f%1").arg(file);
    }
  }
  const QRegularExpression filter =
      StoreModel::wordsFilter(QStringLiteral("customers acme jira"));
  QElapsedTimer timer;
  timer.start();
  for (const QString &candidate : std::as_const(paths)) {
    QVERIFY(!filter.match(candidate).hasMatch());
  }
  // A greedy ".*" join took 1.6 s here.
  QVERIFY2(timer.elapsed() < 500, qPrintable(QString::number(timer.elapsed())));
}

void tst_storemodel::getStoreBasic() {
  QTemporaryDir tempDir;
  QVERIFY2(tempDir.isValid(), "Temporary directory should be valid");
  QFileSystemModel fsm;
  StoreModel sm;
  sm.setModelAndStore(&fsm, tempDir.path());
  QString store = sm.getStore();
  QVERIFY2(store == tempDir.path(), "Store path should match");
}

void tst_storemodel::filterRegularExpression() {
  StoreModel sm;
  sm.setFilterRegularExpression(QRegularExpression("test"));
  QRegularExpression result = sm.filterRegularExpression();
  QVERIFY2(result.pattern() == "test", "Filter should match test");
}

namespace {
auto makeMimeData(StoreDragItem::ItemKind kind, const QString &path)
    -> std::unique_ptr<QMimeData> {
  StoreDragItem info;
  info.kind = kind;
  info.path = path;

  QByteArray encoded;
  QDataStream stream(&encoded, QIODevice::WriteOnly);
  stream << info;

  auto mime = std::make_unique<QMimeData>();
  mime->setData(kStoreDragMimeType, encoded);
  return mime;
}

/**
 * A Pass that only records what the drop asked for. The accept paths of
 * dropMimeData() were never exercised: without setPass() performDrop()
 * returns false at its null check, which is how the file-onto-folder Copy
 * regression (#1748) slipped through.
 */
class RecordingPass : public NullPass {
public:
  struct Op {
    QString what;
    QString src;
    QString dest;
    bool force;
  };
  void Move(const QString src, const QString dest, const bool force) override {
    ops.append({QStringLiteral("move"), src, dest, force});
  }
  void Copy(const QString src, const QString dest, const bool force) override {
    ops.append({QStringLiteral("copy"), src, dest, force});
  }
  QList<Op> ops;
};

struct DropFixture {
  QTemporaryDir tempDir;
  QFileSystemModel fsm;
  StoreModel sm;
  QString filePath;
  QString folderPath;

  DropFixture() {
    QFile f(tempDir.path() + "/file.gpg");
    const bool fileOpened = f.open(QFile::WriteOnly);
    QVERIFY2(fileOpened, "QFile::open failed creating temp file.gpg");
    f.close();
    filePath = tempDir.path() + "/file.gpg";

    const bool folderCreated = QDir(tempDir.path()).mkdir("folder");
    QVERIFY2(folderCreated, "QDir::mkdir failed creating folder");
    folderPath = tempDir.path() + "/folder";

    fsm.setRootPath(tempDir.path());
    sm.setModelAndStore(&fsm, tempDir.path());

    // QFileSystemModel populates rows asynchronously; spin until both
    // entries are visible to the proxy before exercising drop logic.
    QTRY_VERIFY(fsm.index(filePath).isValid());
    QTRY_VERIFY(fsm.index(folderPath).isValid());
  }

  [[nodiscard]] auto fileProxy() const -> QModelIndex {
    return sm.mapFromSource(fsm.index(filePath));
  }
  [[nodiscard]] auto folderProxy() const -> QModelIndex {
    return sm.mapFromSource(fsm.index(folderPath));
  }
};
} // namespace

void tst_storemodel::dropWithoutBackendDoesNothing() {
  DropFixture fx;
  auto mime = makeMimeData(StoreDragItem::ItemKind::File, fx.filePath);
  QVERIFY2(
      !fx.sm.dropMimeData(mime.get(), Qt::MoveAction, 0, 0, fx.folderProxy()),
      "with no Pass set the drop must be refused, not crash");
}

void tst_storemodel::dropIgnoreActionAcceptsWithoutCallingTheBackend() {
  DropFixture fx;
  RecordingPass pass;
  fx.sm.setPass(&pass);
  auto mime = makeMimeData(StoreDragItem::ItemKind::File, fx.filePath);
  QVERIFY(
      fx.sm.dropMimeData(mime.get(), Qt::IgnoreAction, 0, 0, fx.folderProxy()));
  QVERIFY(pass.ops.isEmpty());
}

/**
 * @brief The accept path: a file dropped on a folder is moved into it, no
 *        force, with the store-side absolute paths. The backend is handed
 *        the path the entry is to have, the folder plus the entry's file
 *        name with its .gpg, never the folder alone.
 */
void tst_storemodel::dropFileOntoFolderMovesItIntoTheFolder() {
  DropFixture fx;
  RecordingPass pass;
  fx.sm.setPass(&pass);
  auto mime = makeMimeData(StoreDragItem::ItemKind::File, fx.filePath);
  QVERIFY(
      fx.sm.dropMimeData(mime.get(), Qt::MoveAction, 0, 0, fx.folderProxy()));
  QCOMPARE(pass.ops.size(), 1);
  QCOMPARE(pass.ops.first().what, QStringLiteral("move"));
  QCOMPARE(pass.ops.first().src, QDir::cleanPath(fx.filePath));
  QCOMPARE(pass.ops.first().dest,
           QDir::cleanPath(fx.folderPath + QStringLiteral("/file.gpg")));
  QVERIFY2(!pass.ops.first().force, "dropping into a folder never forces");
}

/**
 * @brief A drop that the pass backend says would give an entry already in
 *        the destination a new reader asks first: No moves nothing, Yes
 *        moves (scan finding ANT-2026-SEN4VBBB).
 */
void tst_storemodel::dropAsksBeforeAPassRunGivesEntriesNewReaders() {
  class WideningPass : public RecordingPass {
  public:
    auto entriesMoveWouldWiden(const QString &, const QString &)
        -> QStringList override {
      return {planted};
    }
    QString planted;
  };
  DropFixture fx;
  WideningPass pass;
  pass.planted = fx.folderPath + QStringLiteral("/planted.gpg");
  fx.sm.setPass(&pass);
  QMessageBox::StandardButton answer = QMessageBox::No;
  int asked = 0;
  QTimer poker;
  poker.setInterval(20);
  QObject::connect(&poker, &QTimer::timeout, [&asked, &answer]() {
    auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
    if (box == nullptr || box->property("tst_driven").toBool()) {
      return;
    }
    box->setProperty("tst_driven", true);
    ++asked;
    box->button(answer)->click();
  });
  poker.start();
  auto mime = makeMimeData(StoreDragItem::ItemKind::File, fx.filePath);
  QVERIFY(
      !fx.sm.dropMimeData(mime.get(), Qt::MoveAction, 0, 0, fx.folderProxy()));
  QCOMPARE(asked, 1);
  QVERIFY2(pass.ops.isEmpty(), "No moves nothing");
  answer = QMessageBox::Yes;
  auto again = makeMimeData(StoreDragItem::ItemKind::File, fx.filePath);
  QVERIFY(
      fx.sm.dropMimeData(again.get(), Qt::MoveAction, 0, 0, fx.folderProxy()));
  QCOMPARE(asked, 2);
  QCOMPARE(pass.ops.size(), 1);
}

/**
 * @brief An entry dropped on an entry asks "Force overwrite?". No is no:
 *        the backend is not called. Passed on as "not forced", the backend
 *        read the destination again, and a folder that had taken the
 *        entry's place meanwhile got the entry. Yes is one forced move.
 */
void tst_storemodel::noToForceOverwriteCallsNoBackend() {
  DropFixture fx;
  const QString other = fx.tempDir.path() + QStringLiteral("/other.gpg");
  {
    QFile f(other);
    QVERIFY(f.open(QIODevice::WriteOnly));
  }
  RecordingPass pass;
  fx.sm.setPass(&pass);
  QMessageBox::StandardButton answer = QMessageBox::No;
  int asked = 0;
  QTimer poker;
  poker.setInterval(20);
  QObject::connect(&poker, &QTimer::timeout, [&asked, &answer]() {
    auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
    if (box == nullptr || box->property("tst_driven").toBool()) {
      return;
    }
    box->setProperty("tst_driven", true);
    ++asked;
    box->button(answer)->click();
  });
  poker.start();
  for (const Qt::DropAction action : {Qt::MoveAction, Qt::CopyAction}) {
    auto mime = makeMimeData(StoreDragItem::ItemKind::File, other);
    QVERIFY(!fx.sm.dropMimeData(mime.get(), action, -1, 0, fx.fileProxy()));
  }
  QCOMPARE(asked, 2);
  QVERIFY2(pass.ops.isEmpty(), "No calls no backend");
  answer = QMessageBox::Yes;
  auto mime = makeMimeData(StoreDragItem::ItemKind::File, other);
  QVERIFY(
      fx.sm.dropMimeData(mime.get(), Qt::MoveAction, -1, 0, fx.fileProxy()));
  QCOMPARE(asked, 3);
  QCOMPARE(pass.ops.size(), 1);
  QCOMPARE(pass.ops.first().what, QStringLiteral("move"));
  QCOMPARE(pass.ops.first().dest, QDir::cleanPath(fx.filePath));
  QVERIFY2(pass.ops.first().force, "Yes is a forced move");
}

/**
 * @brief A copy of a file dropped on a folder is handed over as a move is:
 *        with the path the copy is to have, inside the folder.
 */
void tst_storemodel::dropFileOntoFolderWithCopyActionCopies() {
  DropFixture fx;
  RecordingPass pass;
  fx.sm.setPass(&pass);
  auto mime = makeMimeData(StoreDragItem::ItemKind::File, fx.filePath);
  QVERIFY(
      fx.sm.dropMimeData(mime.get(), Qt::CopyAction, 0, 0, fx.folderProxy()));
  QCOMPARE(pass.ops.size(), 1);
  QCOMPARE(pass.ops.first().what, QStringLiteral("copy"));
  QCOMPARE(pass.ops.first().src, QDir::cleanPath(fx.filePath));
  QCOMPARE(pass.ops.first().dest,
           QDir::cleanPath(fx.folderPath + QStringLiteral("/file.gpg")));
  QVERIFY(!pass.ops.first().force);
}

/**
 * @brief A folder dropped on a folder goes *inside* it: the destination
 *        is target/<source name>, not the target itself.
 */
void tst_storemodel::dropFolderOntoFolderNestsIt() {
  DropFixture fx;
  const QString other = fx.tempDir.path() + QStringLiteral("/other");
  QVERIFY(QDir().mkdir(other));
  QTRY_VERIFY(fx.fsm.index(other).isValid());
  RecordingPass pass;
  fx.sm.setPass(&pass);
  auto mime = makeMimeData(StoreDragItem::ItemKind::Directory, other);
  QVERIFY(
      fx.sm.dropMimeData(mime.get(), Qt::MoveAction, 0, 0, fx.folderProxy()));
  QCOMPARE(pass.ops.size(), 1);
  QCOMPARE(pass.ops.first().src, QDir::cleanPath(other));
  QCOMPARE(pass.ops.first().dest,
           QDir::cleanPath(fx.folderPath + QStringLiteral("/other")));
  QVERIFY(!pass.ops.first().force);

  // A payload that ends in "/." (another program can offer one) has no
  // file name of its own. The name comes from the source as the backend
  // gets it, so the folder dropped on is still not handed over as a name.
  pass.ops.clear();
  auto dotted = makeMimeData(StoreDragItem::ItemKind::Directory,
                             other + QStringLiteral("/."));
  QVERIFY(
      fx.sm.dropMimeData(dotted.get(), Qt::CopyAction, 0, 0, fx.folderProxy()));
  QCOMPARE(pass.ops.size(), 1);
  QCOMPARE(pass.ops.first().src, QDir::cleanPath(other));
  QCOMPARE(pass.ops.first().dest,
           QDir::cleanPath(fx.folderPath + QStringLiteral("/other")));
}

/**
 * @brief The destination is named for what was dragged, an entry or a
 *        folder. When the questions are answered and something of the other
 *        kind lies at the source, the user is told and no backend is
 *        called: the name would be read for the wrong kind.
 */
void tst_storemodel::dropOfWhatChangedKindCallsNoBackend() {
  DropFixture fx;
  const QString other = fx.tempDir.path() + QStringLiteral("/other.gpg");
  {
    QFile f(other);
    QVERIFY(f.open(QIODevice::WriteOnly));
  }
  RecordingPass pass;
  fx.sm.setPass(&pass);
  QStringList titles;
  QStringList texts;
  QTimer poker;
  poker.setInterval(20);
  QObject::connect(&poker, &QTimer::timeout, [&titles, &texts, &other]() {
    auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
    if (box == nullptr || box->property("tst_driven").toBool()) {
      return;
    }
    box->setProperty("tst_driven", true);
    titles << box->windowTitle();
    texts << box->text();
    if (QAbstractButton *yes = box->button(QMessageBox::Yes)) {
      // While "Force overwrite?" is open, a folder takes the entry's place.
      QFile::remove(other);
      QDir().mkdir(other);
      yes->click();
      return;
    }
    box->accept();
  });
  poker.start();

  // Dragged as an entry, a folder by the time of the Yes.
  auto entry = makeMimeData(StoreDragItem::ItemKind::File, other);
  QVERIFY(
      !fx.sm.dropMimeData(entry.get(), Qt::MoveAction, -1, 0, fx.fileProxy()));
  // A message box on macOS has no title: the count holds there.
  const auto sameTitles = [&titles](const QStringList &expected) {
#ifdef Q_OS_MACOS
    return titles.size() == expected.size();
#else
    return titles == expected;
#endif
  };
  QVERIFY2(sameTitles({QStringLiteral("Force overwrite?"),
                       QStringLiteral("Not moved")}),
           qPrintable(titles.join(QLatin1Char('|'))));
  QVERIFY2(texts.last().contains(QStringLiteral("changed in the meantime")),
           qPrintable(texts.last()));
  QVERIFY(QFileInfo(other).isDir());

  // Dragged as a folder, an entry now: a copy says "Not copied".
  titles.clear();
  auto folder = makeMimeData(StoreDragItem::ItemKind::Directory, fx.filePath);
  QVERIFY(!fx.sm.dropMimeData(folder.get(), Qt::CopyAction, 0, 0,
                              fx.folderProxy()));
  QVERIFY2(sameTitles({QStringLiteral("Not copied")}),
           qPrintable(titles.join(QLatin1Char('|'))));
  QVERIFY2(texts.last().contains(QStringLiteral("changed in the meantime")),
           qPrintable(texts.last()));

  // Dragged as an entry, gone now.
  titles.clear();
  auto gone = makeMimeData(StoreDragItem::ItemKind::File,
                           fx.tempDir.path() + QStringLiteral("/gone.gpg"));
  QVERIFY(
      !fx.sm.dropMimeData(gone.get(), Qt::MoveAction, 0, 0, fx.folderProxy()));
  QVERIFY2(sameTitles({QStringLiteral("Not moved")}),
           qPrintable(titles.join(QLatin1Char('|'))));
  QVERIFY2(texts.last().contains(QStringLiteral("changed in the meantime")),
           qPrintable(texts.last()));

  QVERIFY2(pass.ops.isEmpty(), "no backend call");
}

void tst_storemodel::mimeDataRoundTripFile() {
  StoreDragItem in;
  in.kind = StoreDragItem::ItemKind::File;
  in.path = "/path/to/file.gpg";

  QByteArray buf;
  QDataStream out(&buf, QIODevice::WriteOnly);
  out << in;

  StoreDragItem back;
  QDataStream stream(&buf, QIODevice::ReadOnly);
  stream >> back;

  QCOMPARE(back.kind, StoreDragItem::ItemKind::File);
  QCOMPARE(back.path, in.path);
}

void tst_storemodel::mimeDataRoundTripDirectory() {
  StoreDragItem in;
  in.kind = StoreDragItem::ItemKind::Directory;
  in.path = "/path/to/folder";

  QByteArray buf;
  QDataStream out(&buf, QIODevice::WriteOnly);
  out << in;

  StoreDragItem back;
  QDataStream stream(&buf, QIODevice::ReadOnly);
  stream >> back;

  QCOMPARE(back.kind, StoreDragItem::ItemKind::Directory);
  QCOMPARE(back.path, in.path);
}

void tst_storemodel::mimeDataDeserializeUnknownKind() {
  // An on-the-wire kind byte that doesn't map to File or Directory must
  // resolve to ItemKind::Unknown rather than aliasing onto a real kind.
  QByteArray buf;
  QDataStream out(&buf, QIODevice::WriteOnly);
  out << static_cast<quint8>(99) << QString("/some/path");

  StoreDragItem back;
  QDataStream stream(&buf, QIODevice::ReadOnly);
  stream >> back;

  QCOMPARE(back.kind, StoreDragItem::ItemKind::Unknown);
  QCOMPARE(back.path, QString("/some/path"));
}

void tst_storemodel::canDropNullData() {
  DropFixture fx;
  QVERIFY(
      !fx.sm.canDropMimeData(nullptr, Qt::MoveAction, 0, 0, fx.folderProxy()));
}

void tst_storemodel::canDropWrongMimeType() {
  DropFixture fx;
  QMimeData mime;
  mime.setText("not the right format");
  QVERIFY(
      !fx.sm.canDropMimeData(&mime, Qt::MoveAction, 0, 0, fx.folderProxy()));
}

void tst_storemodel::canDropEmptyEncodedData() {
  DropFixture fx;
  QMimeData mime;
  mime.setData(kStoreDragMimeType, QByteArray());
  QVERIFY(
      !fx.sm.canDropMimeData(&mime, Qt::MoveAction, 0, 0, fx.folderProxy()));
}

void tst_storemodel::canDropColumnGreaterThanZero() {
  DropFixture fx;
  auto mime = makeMimeData(StoreDragItem::ItemKind::File, fx.filePath);
  // The first column is the only meaningful drop target in a file
  // browser; secondary columns (size/date/etc.) must reject drops.
  QVERIFY(!fx.sm.canDropMimeData(mime.get(), Qt::MoveAction, 0, 1,
                                 fx.folderProxy()));
}

void tst_storemodel::canDropDirOnDir() {
  DropFixture fx;
  auto mime = makeMimeData(StoreDragItem::ItemKind::Directory, fx.folderPath);
  QVERIFY(fx.sm.canDropMimeData(mime.get(), Qt::MoveAction, 0, 0,
                                fx.folderProxy()));
}

void tst_storemodel::canDropFileOnDir() {
  DropFixture fx;
  auto mime = makeMimeData(StoreDragItem::ItemKind::File, fx.filePath);
  QVERIFY(fx.sm.canDropMimeData(mime.get(), Qt::MoveAction, 0, 0,
                                fx.folderProxy()));
}

void tst_storemodel::canDropFileOnFile() {
  // file-on-file is allowed at the canDrop layer; dropMimeData() then
  // surfaces an overwrite confirmation dialog before the actual move.
  DropFixture fx;
  auto mime = makeMimeData(StoreDragItem::ItemKind::File, fx.filePath);
  QVERIFY(
      fx.sm.canDropMimeData(mime.get(), Qt::MoveAction, 0, 0, fx.fileProxy()));
}

void tst_storemodel::canDropDirOnFile() {
  // The one combination explicitly disallowed by the #239 spec: a
  // folder dropped onto a file has no sensible interpretation.
  DropFixture fx;
  auto mime = makeMimeData(StoreDragItem::ItemKind::Directory, fx.folderPath);
  QVERIFY(
      !fx.sm.canDropMimeData(mime.get(), Qt::MoveAction, 0, 0, fx.fileProxy()));
}

/**
 * @brief A drop between two rows names the folder that holds them. Qt
 *        reports the upper and lower edge of every row that way, so a drop
 *        let go at the edge of a folder's row went to the folder one level
 *        up and was re-encrypted for its readers. Refused next to a folder
 *        row; between entries it still goes to the folder that holds them.
 */
void tst_storemodel::aDropAtTheEdgeOfAFolderRowIsRefused() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QDir root(dir.path());
  // Sorted: the folders first or last, as the platform has it; the rows
  // are looked up, not assumed.
  QVERIFY(root.mkpath(QStringLiteral("admins")));
  QVERIFY(root.mkpath(QStringLiteral("alice")));
  for (const QString &name :
       {QStringLiteral("admins/vpn.gpg"), QStringLiteral("admins/wiki.gpg"),
        QStringLiteral("alice/mail.gpg"), QStringLiteral("bank.gpg"),
        QStringLiteral("card.gpg")}) {
    QFile f(root.filePath(name));
    QVERIFY(f.open(QFile::WriteOnly));
    f.close();
  }
  QFileSystemModel fsm;
  StoreModel sm;
  fsm.setRootPath(dir.path());
  sm.setModelAndStore(&fsm, dir.path());
  sm.sort(0);
  // Looked up where used: the model fills from a thread of its own, and an
  // index held over a wait may name a row that is gone.
  const auto top = [&]() { return sm.mapFromSource(fsm.index(dir.path())); };
  const auto proxy = [&](const QString &name) {
    return sm.mapFromSource(fsm.index(root.filePath(name)));
  };
  QTRY_COMPARE(sm.rowCount(top()), 4);
  fsm.fetchMore(fsm.index(root.filePath(QStringLiteral("admins"))));
  QTRY_COMPARE(sm.rowCount(proxy(QStringLiteral("admins"))), 2);
  const QModelIndex admins = proxy(QStringLiteral("admins"));
  const QString dragged = root.filePath(QStringLiteral("alice/mail.gpg"));
  auto mime = makeMimeData(StoreDragItem::ItemKind::File, dragged);
  const auto can = [&](int row, const QModelIndex &parent) {
    return sm.canDropMimeData(mime.get(), Qt::MoveAction, row, 0, parent);
  };

  // On the folder itself: into it.
  QVERIFY(can(-1, admins));
  // The upper and the lower edge of the row "admins": between it and a
  // neighbour, which Qt reports as the store root. Refused.
  QVERIFY2(!can(admins.row(), top()), "the upper edge of a folder's row");
  QVERIFY2(!can(admins.row() + 1, top()), "the lower edge of a folder's row");
  const QModelIndex alice = proxy(QStringLiteral("alice"));
  QVERIFY(!can(alice.row(), top()));
  QVERIFY(!can(alice.row() + 1, top()));
  // dropMimeData() itself refuses it too, not only the hover check.
  QVERIFY(
      !sm.dropMimeData(mime.get(), Qt::MoveAction, admins.row() + 1, 0, top()));

  // Between two entries of the store root: the root, as the line shows.
  const QModelIndex bank = proxy(QStringLiteral("bank.gpg"));
  const QModelIndex card = proxy(QStringLiteral("card.gpg"));
  QCOMPARE(qAbs(bank.row() - card.row()), 1);
  QVERIFY(can(qMax(bank.row(), card.row()), top()));
  // Inside the folder, between and around its entries: the folder.
  QVERIFY(can(0, admins));
  QVERIFY(can(1, admins));
  QVERIFY(can(2, admins));
  // A row number past the end names no row: nothing to refuse it for.
  QVERIFY(can(99, admins));
}

// ---------------------------------------------------------------------------
// dropMimeData() path-traversal rejection (security regression for #1464)
//
// canDropMimeData is a UI policy layer (kind/column/MIME-type constraints)
// and intentionally does not touch the filesystem. The store-boundary check
// lives one layer down in executeDropAction. These tests exercise that
// layer with crafted mime data whose source path escapes the store and
// verify the drop is refused (returns false) without ever reaching Pass::Move
// or Pass::Copy.
// ---------------------------------------------------------------------------

void tst_storemodel::dropMimeDataRejectsSourceOutsideStore() {
  DropFixture fx;
  // The fs model rooted at the store has no concept of /etc/passwd as a
  // child; crafting that path into the mime payload simulates a malicious
  // (or buggy) source that doesn't go through StoreModel::mimeData().
  auto mime = makeMimeData(StoreDragItem::ItemKind::File,
                           QStringLiteral("/etc/passwd"));
  QVERIFY2(
      !fx.sm.dropMimeData(mime.get(), Qt::MoveAction, 0, 0, fx.folderProxy()),
      "drop with src=/etc/passwd must be refused");
}

void tst_storemodel::dropMimeDataRejectsAbsoluteOutsideSource() {
  DropFixture fx;
  // Use a path inside QTemporaryDir's parent (system tempdir) but outside
  // the store to exercise the canonical-path check on a path that exists
  // on disk, not just one that the filesystem can't resolve.
  QTemporaryDir outside;
  QVERIFY2(outside.isValid(), "outside temp dir should be valid");
  auto mime = makeMimeData(StoreDragItem::ItemKind::File,
                           outside.path() + "/elsewhere.gpg");
  QVERIFY2(
      !fx.sm.dropMimeData(mime.get(), Qt::CopyAction, 0, 0, fx.folderProxy()),
      "drop with src in a sibling tempdir must be refused");
}

void tst_storemodel::dropMimeDataRejectsSymlinkEscape() {
#ifdef Q_OS_WIN
  QSKIP("symlink creation requires elevation on Windows");
#else
  DropFixture fx;
  // A symlink physically inside the store that resolves outside —
  // canonical-path resolution catches this even though the path string
  // starts with the store root.
  QTemporaryDir outside;
  QVERIFY2(outside.isValid(), "outside temp dir should be valid");
  const QString linkPath = fx.tempDir.path() + "/escape";
  QVERIFY2(QFile::link(outside.path(), linkPath),
           "QFile::link should create symlink in store");

  auto mime = makeMimeData(StoreDragItem::ItemKind::File, linkPath);
  QVERIFY2(
      !fx.sm.dropMimeData(mime.get(), Qt::MoveAction, 0, 0, fx.folderProxy()),
      "drop with src=<symlink-out-of-store> must be refused");
#endif
}

void tst_storemodel::setStoreUpdatesPath() {
  QTemporaryDir tempDir;
  QFileSystemModel fsm;
  StoreModel sm;
  sm.setModelAndStore(&fsm, tempDir.path());
  QVERIFY2(sm.getStore() == tempDir.path(),
           qPrintable(QStringLiteral("store should default to temporary "
                                     "directory: expected %1 but was %2")
                          .arg(tempDir.path())
                          .arg(sm.getStore())));

  QString newPath = tempDir.path() + "/substore";
  sm.setStore(newPath);
  QVERIFY2(sm.getStore() == newPath,
           qPrintable(QStringLiteral("store should update to substore after "
                                     "setStore: expected %1 but was %2")
                          .arg(newPath)
                          .arg(sm.getStore())));
}

void tst_storemodel::dataEditRoleKeepsGpgExtension() {
  QTemporaryDir tempDir;
  QFile f(tempDir.path() + "/secret.gpg");
  QVERIFY2(f.open(QFile::WriteOnly), "Failed to open test file for writing");
  f.close();

  QFileSystemModel fsm;
  fsm.setRootPath(tempDir.path());

  StoreModel sm;
  sm.setModelAndStore(&fsm, tempDir.path());

  QTRY_VERIFY(fsm.index(tempDir.path() + "/secret.gpg").isValid());
  QModelIndex sourceIndex = fsm.index(tempDir.path() + "/secret.gpg");
  QModelIndex proxyIndex = sm.mapFromSource(sourceIndex);

  QVariant editData = sm.data(proxyIndex, Qt::EditRole);
  QVERIFY2(editData.isValid(), "EditRole data must be valid");
  QVERIFY2(editData.toString().endsWith(".gpg"),
           "EditRole must not strip the .gpg extension");
}

void tst_storemodel::filterAcceptsNonGpgFileMatchingRegex() {
  QTemporaryDir tempDir;
  // This test sets the filter to "readme" explicitly. A plain text file
  // without a .gpg extension should not pass the filter unless the filter
  // explicitly matches its basename. This test only covers the explicit
  // "readme" filter behavior.
  QFile f(tempDir.path() + "/readme.txt");
  QVERIFY2(f.open(QFile::WriteOnly), "Failed to open test file for writing");
  f.close();

  QFileSystemModel fsm;
  fsm.setRootPath(tempDir.path());

  StoreModel sm;
  sm.setModelAndStore(&fsm, tempDir.path());

  QTRY_VERIFY(fsm.index(tempDir.path() + "/readme.txt").isValid());
  QModelIndex index = fsm.index(tempDir.path() + "/readme.txt");

  // Set a filter that would match "readme" if extension stripping happened
  sm.setFilterRegularExpression("readme");
  bool visible = sm.filterAcceptsRow(index.row(), index.parent());
  // readme.txt has no .gpg suffix; after stripping nothing, "readme.txt"
  // does contain "readme" so the filter accepts it. This documents the
  // actual behavior: the model does not restrict to .gpg files only.
  QVERIFY2(visible,
           "non-gpg file matching the regex is accepted by the filter");
}

void tst_storemodel::rootIndexForNullFs() {
  StoreModel sm;
  // No source model wired yet.
  QVERIFY2(!sm.rootIndexFor(QStringLiteral("/tmp")).isValid(),
           "rootIndexFor must return an invalid index without a source model");
}

void tst_storemodel::rootIndexForMatchesManualMapping() {
  QTemporaryDir tempDir;
  QVERIFY2(tempDir.isValid(), "precondition: temporary directory created");
  QFileSystemModel fsm;
  StoreModel sm;
  sm.setModelAndStore(&fsm, tempDir.path());

  const QModelIndex viaHelper = sm.rootIndexFor(tempDir.path());
  const QModelIndex manual =
      sm.mapFromSource(fsm.setRootPath(QDir::cleanPath(tempDir.path())));
  QCOMPARE(viaHelper, manual);
}

QTEST_MAIN(tst_storemodel)
#include "tst_storemodel.moc"
