// SPDX-FileCopyrightText: 2014 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include "storemodel.h"
#include "pass.h"
#include "passrunquestion.h"
#include "pathvalidator.h"
#include "util.h"
#include <QApplication>
#include <QDebug>
#include <QDir>
#include <QFileSystemModel>
#include <QMessageBox>
#include <QMimeData>
#include <QRegularExpression>
#include <QtGlobal>

auto operator<<(
    QDataStream &out,
    const dragAndDropInfoPasswordStore &dragAndDropInfoPasswordStore)
    -> QDataStream & {
  out << static_cast<quint8>(dragAndDropInfoPasswordStore.kind)
      << dragAndDropInfoPasswordStore.path;
  return out;
}

auto operator>>(QDataStream &in,
                dragAndDropInfoPasswordStore &dragAndDropInfoPasswordStore)
    -> QDataStream & {
  quint8 k;
  in >> k >> dragAndDropInfoPasswordStore.path;
  switch (k) {
  case static_cast<quint8>(dragAndDropInfoPasswordStore::ItemKind::Directory):
    dragAndDropInfoPasswordStore.kind =
        dragAndDropInfoPasswordStore::ItemKind::Directory;
    break;
  case static_cast<quint8>(dragAndDropInfoPasswordStore::ItemKind::File):
    dragAndDropInfoPasswordStore.kind =
        dragAndDropInfoPasswordStore::ItemKind::File;
    break;
  default:
    dragAndDropInfoPasswordStore.kind =
        dragAndDropInfoPasswordStore::ItemKind::Unknown;
    break;
  }
  return in;
}

/**
 * @brief StoreModel::StoreModel
 * SubClass of QSortFilterProxyModel via
 * http://www.qtcentre.org/threads/46471-QTreeView-Filter
 */
StoreModel::StoreModel() { fs = nullptr; }

void StoreModel::setPass(Pass *pass) { m_pass = pass; }

/**
 * @brief StoreModel::filterAcceptsRow should row be shown, wrapper for
 * StoreModel::showThis method.
 * @param sourceRow
 * @param sourceParent
 * @return
 */
auto StoreModel::filterAcceptsRow(int sourceRow,
                                  const QModelIndex &sourceParent) const
    -> bool {
  // Nothing under a folder that leads back into its own path is listed,
  // also when the file system model loaded it anyway.
  if (fs != nullptr && sourceParent.isValid() &&
      leadsBack(fs->filePath(sourceParent))) {
    return false;
  }
  QModelIndex index = sourceModel()->index(sourceRow, 0, sourceParent);
  return showThis(index);
}

/**
 * @brief StoreModel::showThis should a row be shown, based on our search
 * criteria.
 * @param index
 * @return
 */
auto StoreModel::showThis(const QModelIndex &index) const -> bool {
  bool retVal = false;
  if (fs == nullptr) {
    return retVal;
  }
  // Gives you the info for number of children with a parent. A folder that
  // leads back into its own path (a link such as `x -> .`) is judged by its
  // name like an entry: entering it would never end.
  if (sourceModel()->rowCount(index) > 0 && !leadsBack(fs->filePath(index))) {
    for (int nChild = 0; nChild < sourceModel()->rowCount(index); ++nChild) {
      QModelIndex childIndex = sourceModel()->index(nChild, 0, index);
      if (!childIndex.isValid()) {
        break;
      }
      retVal = showThis(childIndex);
      if (retVal) {
        break;
      }
    }
  } else {
    QModelIndex useIndex = sourceModel()->index(index.row(), 0, index.parent());
    QString path = fs->filePath(useIndex);
    path = QDir(store).relativeFilePath(path);
    // Only what lies in the current store. The file system model keeps the
    // rows of a store shown earlier (a profile switch only re-roots it), and
    // a search would otherwise match those, open one and save it encrypted
    // to this store's recipients.
    if (path == QLatin1String("..") || path.startsWith(QLatin1String("../")) ||
        Util::isAbsoluteFsPath(path)) {
      return false;
    }
    if (path.startsWith(".git")) {
      return false;
    }
    // As data() shows it: ".gpg" is dropped from an entry's name only.
    if (!fs->isDir(useIndex)) {
      path.replace(Util::endsWithGpg(), "");
    }
    retVal = path.contains(filterRegularExpression());
  }
  return retVal;
}

namespace {
#ifdef Q_OS_WIN
/// One folder may be spelled in either case on Windows.
constexpr Qt::CaseSensitivity pathCase = Qt::CaseInsensitive;
#else
/// Paths differing in case are different folders.
constexpr Qt::CaseSensitivity pathCase = Qt::CaseSensitive;
#endif

/**
 * @brief Whether folder @p dir is @p other or a folder above it.
 * @param dir Canonical path of a folder.
 * @param other Canonical path of another folder.
 * @return true when @p other is @p dir or lies under it.
 */
auto isSameOrAbove(const QString &dir, const QString &other) -> bool {
  if (other.compare(dir, pathCase) == 0) {
    return true;
  }
  const QString prefix =
      dir.endsWith(QLatin1Char('/')) ? dir : dir + QLatin1Char('/');
  return other.startsWith(prefix, pathCase);
}
} // namespace

auto StoreModel::leadsBack(const QString &path) const -> bool {
  const QString relative = QDir(store).relativeFilePath(path);
  if (relative == QLatin1String(".") || relative == QLatin1String("..") ||
      relative.startsWith(QLatin1String("../")) ||
      Util::isAbsoluteFsPath(relative)) {
    return false;
  }
  const QFileInfo info(path);
  if (!info.isDir()) {
    return false;
  }
  const QString target = info.canonicalFilePath();
  if (target.isEmpty()) {
    return true;
  }
  // Compare with every folder on the way up to the store: a cycle through
  // several links comes back to one of them.
  const QString root = QDir::cleanPath(store);
  QString up = QDir::cleanPath(path);
  do {
    up = QFileInfo(up).path();
    const QString seen = QFileInfo(up).canonicalFilePath();
    if (!seen.isEmpty() && isSameOrAbove(target, seen)) {
      return true;
    }
  } while (up.compare(root, pathCase) != 0 && QFileInfo(up).path() != up);
  return false;
}

auto StoreModel::leadsBackAt(const QModelIndex &proxyIndex) const -> bool {
  return fs != nullptr && proxyIndex.isValid() &&
         leadsBack(fs->filePath(mapToSource(proxyIndex)));
}

auto StoreModel::hasChildren(const QModelIndex &parent) const -> bool {
  return !leadsBackAt(parent) && QSortFilterProxyModel::hasChildren(parent);
}

auto StoreModel::canFetchMore(const QModelIndex &parent) const -> bool {
  return !leadsBackAt(parent) && QSortFilterProxyModel::canFetchMore(parent);
}

void StoreModel::fetchMore(const QModelIndex &parent) {
  if (!leadsBackAt(parent)) {
    QSortFilterProxyModel::fetchMore(parent);
  }
}

/**
 * @brief StoreModel::setModelAndStore update the source model and store.
 * @param sourceModel
 * @param passStore
 */
void StoreModel::setModelAndStore(QFileSystemModel *sourceModel,
                                  const QString &passStore) {
  setSourceModel(sourceModel);
  fs = sourceModel;
  store = passStore;
}

auto StoreModel::rootIndexFor(const QString &path) -> QModelIndex {
  if (fs == nullptr) {
    return {};
  }
  return mapFromSource(fs->setRootPath(QDir::cleanPath(path)));
}

void StoreModel::setStore(const QString &passStore) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
  // beginFilterChange() is available since Qt 6.9, but the Direction-scoped
  // endFilterChange(QSortFilterProxyModel::Direction) overload is only
  // available since Qt 6.10, which is the preferred API for scoped and more
  // efficient filter updates.
  beginFilterChange();
  store = passStore;
  endFilterChange(QSortFilterProxyModel::Direction::Rows);
#else
  // Direction-scoped filter changes are unavailable before Qt 6.10, so older
  // Qt versions must manually invalidate filters. We update the store and
  // manually invalidate the filter as a compatibility path.
  store = passStore;
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
  QSortFilterProxyModel::invalidateFilter();
#else
  invalidateFilter();
#endif
#endif
}

/**
 * @brief StoreModel::data don't show the .gpg at the end of a file.
 * @param index
 * @param role
 * @return
 */
auto StoreModel::data(const QModelIndex &index, int role) const -> QVariant {
  if (!index.isValid()) {
    return {};
  }

  QVariant initial_value;
  initial_value = QSortFilterProxyModel::data(index, role);

  // ".gpg" ends an entry's name, not a folder's: a folder renamed to
  // "admins.gpg" is shown as that, not as the "admins" it may stand in for.
  if (role == Qt::DisplayRole &&
      !(fs != nullptr && fs->isDir(mapToSource(index)))) {
    QString name = initial_value.toString();
    name.replace(Util::endsWithGpg(), "");
    initial_value.setValue(name);
  }

  return initial_value;
}

/**
 * @brief StoreModel::supportedDropActions enable drop.
 * @return
 */
auto StoreModel::supportedDropActions() const -> Qt::DropActions {
  return Qt::CopyAction | Qt::MoveAction;
}

/**
 * @brief StoreModel::supportedDragActions enable drag.
 * @return
 */
auto StoreModel::supportedDragActions() const -> Qt::DropActions {
  return Qt::CopyAction | Qt::MoveAction;
}

/**
 * @brief StoreModel::flags
 * @param index
 * @return
 */
auto StoreModel::flags(const QModelIndex &index) const -> Qt::ItemFlags {
  Qt::ItemFlags defaultFlags = QSortFilterProxyModel::flags(index);

  if (index.isValid()) {
    return Qt::ItemIsDragEnabled | Qt::ItemIsDropEnabled | defaultFlags;
  }
  return Qt::ItemIsDropEnabled | defaultFlags;
}

/**
 * @brief StoreModel::mimeTypes
 * @return
 */
auto StoreModel::mimeTypes() const -> QStringList {
  QStringList types;
  types << "application/vnd.qtpass.dragAndDropInfoPasswordStore";
  return types;
}

/**
 * @brief StoreModel::mimeData
 * @param indexes
 * @return
 */
auto StoreModel::mimeData(const QModelIndexList &indexes) const -> QMimeData * {
  dragAndDropInfoPasswordStore info;

  if (indexes.isEmpty())
    return nullptr;
  QByteArray encodedData;
  // only use the first, otherwise we should enable multiselection
  QModelIndex index = indexes.at(0);
  if (index.isValid()) {
    QModelIndex useIndex = mapToSource(index);
    const QFileInfo fileInfo = fs->fileInfo(useIndex);

    if (fileInfo.isDir()) {
      info.kind = dragAndDropInfoPasswordStore::ItemKind::Directory;
    } else if (fileInfo.isFile()) {
      info.kind = dragAndDropInfoPasswordStore::ItemKind::File;
    }
    info.path = fileInfo.absoluteFilePath();
    QDataStream stream(&encodedData, QIODevice::WriteOnly);
    stream << info;
  }

  auto *mimeData = new QMimeData();
  mimeData->setData("application/vnd.qtpass.dragAndDropInfoPasswordStore",
                    encodedData);
  return mimeData;
}

/**
 * @brief StoreModel::canDropMimeData
 * @param data
 * @param action
 * @param row
 * @param column
 * @param parent
 * @return
 */
auto StoreModel::canDropMimeData(const QMimeData *data, Qt::DropAction action,
                                 int row, int column,
                                 const QModelIndex &parent) const -> bool {
#ifdef QT_DEBUG
  qDebug() << action << row;
#else
  Q_UNUSED(action)
#endif

  if (data == nullptr ||
      !data->hasFormat("application/vnd.qtpass.dragAndDropInfoPasswordStore")) {
    return false;
  }

  QByteArray encodedData =
      data->data("application/vnd.qtpass.dragAndDropInfoPasswordStore");
  if (encodedData.isEmpty()) {
    return false;
  }
  QDataStream stream(&encodedData, QIODevice::ReadOnly);
  dragAndDropInfoPasswordStore info;
  stream >> info;
  if (stream.status() != QDataStream::Ok) {
    return false;
  }

  QModelIndex useIndex =
      this->index(parent.row(), parent.column(), parent.parent());

  if (column > 0) {
    return false;
  }

  // A drop between two rows (row >= 0) names the folder that holds them as
  // parent. At the upper or lower edge of a folder's row that is the folder
  // one level up, while the pointer is on the folder itself, and below an
  // open folder the line is drawn above its first entry. The entry then
  // landed outside the folder meant, and was re-encrypted for other
  // readers. So only between entries: there the folder that holds them is
  // the one reading.
  if (row >= 0 && (isFolderRow(row - 1, parent) || isFolderRow(row, parent))) {
    return false;
  }

  using IK = dragAndDropInfoPasswordStore::ItemKind;
  // you can drop a folder on a folder
  if (fs->fileInfo(mapToSource(useIndex)).isDir() &&
      info.kind == IK::Directory) {
    return true;
  }
  // you can drop a file on a folder
  if (fs->fileInfo(mapToSource(useIndex)).isDir() && info.kind == IK::File) {
    return true;
  }
  // you can drop a file on a file
  if (fs->fileInfo(mapToSource(useIndex)).isFile() && info.kind == IK::File) {
    return true;
  }

  return false;
}

auto StoreModel::isFolderRow(int row, const QModelIndex &parent) const -> bool {
  if (fs == nullptr || row < 0 || row >= rowCount(parent)) {
    return false;
  }
  return fs->fileInfo(mapToSource(index(row, 0, parent))).isDir();
}

/**
 * @brief StoreModel::dropMimeData
 * @param data
 * @param action
 * @param row
 * @param column
 * @param parent
 * @return
 */
auto StoreModel::dropMimeData(const QMimeData *data, Qt::DropAction action,
                              int row, int column, const QModelIndex &parent)
    -> bool {
  if (!canDropMimeData(data, action, row, column, parent)) {
    return false;
  }

  if (action == Qt::IgnoreAction) {
    return true;
  }

  if (action != Qt::MoveAction && action != Qt::CopyAction) {
    return false;
  }

  dragAndDropInfoPasswordStore info;
  if (!parseDropData(data, &info)) {
    return false;
  }

  return executeDropAction(info, action, parent);
}

auto StoreModel::parseDropData(const QMimeData *data,
                               dragAndDropInfoPasswordStore *outInfo) -> bool {
  QByteArray encodedData =
      data->data("application/vnd.qtpass.dragAndDropInfoPasswordStore");
  if (encodedData.isEmpty()) {
    return false;
  }

  QDataStream stream(&encodedData, QIODevice::ReadOnly);
  dragAndDropInfoPasswordStore info;
  stream >> info;
  if (stream.status() != QDataStream::Ok) {
    return false;
  }

  *outInfo = info;
  return true;
}

void StoreModel::warnTaken(const QString &path, Qt::DropAction action) const {
  // Plain text: the name comes from the store, which others can write.
  QMessageBox box(QMessageBox::Warning,
                  action == Qt::MoveAction ? tr("Not moved") : tr("Not copied"),
                  QString(), QMessageBox::Ok,
                  qobject_cast<QWidget *>(QObject::parent()));
  box.setTextFormat(Qt::PlainText);
  const QString shown =
      Util::displayable(QDir::toNativeSeparators(path), false);
  box.setText(QFileInfo(path).isDir()
                  ? tr("A folder named %1 already exists. Nothing was "
                       "changed; rename one of them first.")
                        .arg(shown)
                  : tr("%1 already exists. Nothing was changed; rename one "
                       "of them first.")
                        .arg(shown));
  box.exec();
}

auto StoreModel::executeDropAction(const dragAndDropInfoPasswordStore &info,
                                   Qt::DropAction action,
                                   const QModelIndex &parent) -> bool {
  QModelIndex destIndex =
      this->index(parent.row(), parent.column(), parent.parent());
  QFileInfo destFileinfo = fs->fileInfo(mapToSource(destIndex));
  QFileInfo srcFileInfo = QFileInfo(info.path);

  QString cleanedSrc = QDir::cleanPath(srcFileInfo.absoluteFilePath());
  QString cleanedDest = QDir::cleanPath(destFileinfo.absoluteFilePath());

  // Both endpoints must resolve inside the password store after symlink
  // resolution. Drop data is encoded by the dragged item but could be
  // crafted; canonical-path checks stop drops that would move/copy outside
  // the store or follow a symlink out (e.g. a symlink within the store
  // pointing at /etc).
  if (!PathValidator::isPathInStore(store, cleanedSrc) ||
      !PathValidator::isPathInStore(store, cleanedDest)) {
    qWarning() << "executeDropAction: rejecting drop that escapes the store"
               << "(src=" << cleanedSrc << "dest=" << cleanedDest << ")";
    return false;
  }

  switch (info.kind) {
  case dragAndDropInfoPasswordStore::ItemKind::Directory: {
    // Dropping a folder onto a folder: move/copy it *into* the target.
    if (!destFileinfo.isDir()) {
      return false;
    }
    const QString destDir =
        QDir::cleanPath(Util::joinPath(cleanedDest, srcFileInfo.fileName()));
    if (destDir == cleanedSrc) {
      // Dropped on the folder it is in: nothing to do.
      return false;
    }
    // A folder of that name already in there: both backends would put the
    // dragged folder inside that one, not beside it.
    if (QFileInfo::exists(destDir) || QFileInfo(destDir).isSymLink()) {
      warnTaken(destDir, action);
      return false;
    }
    return performDrop(cleanedSrc, destDir, action, false);
  }
  case dragAndDropInfoPasswordStore::ItemKind::File:
    // File onto a folder drops into it (no clash); file onto an existing
    // file asks before overwriting.
    if (destFileinfo.isDir()) {
      // A folder in there that has the entry's file name: Git would put
      // the entry inside it, under the list that folder has.
      const QString inFolder =
          QDir::cleanPath(Util::joinPath(cleanedDest, srcFileInfo.fileName()));
      if (QFileInfo(inFolder).isDir()) {
        warnTaken(inFolder, action);
        return false;
      }
      return performDrop(cleanedSrc, cleanedDest, action, false);
    }
    // No is no: the backend is not called at all. Handed on as "not
    // forced", it judged the destination again from the disk, and a folder
    // that had taken the entry's place meanwhile got the entry.
    {
      // Plain text: the names come from the store, which others can write.
      QMessageBox box(QMessageBox::Question, tr("Force overwrite?"), QString(),
                      QMessageBox::Yes | QMessageBox::No,
                      qobject_cast<QWidget *>(QObject::parent()));
      box.setTextFormat(Qt::PlainText);
      // A line break or a direction control in a name shows as U+FFFD.
      box.setText(tr("overwrite %1 with %2?")
                      .arg(Util::displayable(cleanedDest, false),
                           Util::displayable(cleanedSrc, false)));
      if (box.exec() != QMessageBox::Yes) {
        return false;
      }
    }
    return performDrop(cleanedSrc, cleanedDest, action, true);
  default:
    qWarning() << "executeDropAction: unexpected ItemKind, ignoring drop";
    return false;
  }
}

auto StoreModel::performDrop(const QString &cleanedSrc,
                             const QString &cleanedDest, Qt::DropAction action,
                             bool force) -> bool {
  if (!m_pass) {
    return false;
  }
  // The pass backend re-encrypts the whole destination folder, and a folder
  // that moves: asked first when an entry would gain a reader it does not
  // have.
  if (!PassRunQuestion::confirm(qobject_cast<QWidget *>(QObject::parent()),
                                store, [this, &cleanedSrc, &cleanedDest] {
                                  return m_pass->entriesMoveWouldWiden(
                                      cleanedSrc, cleanedDest);
                                })) {
    return false;
  }
  if (action == Qt::MoveAction) {
    m_pass->Move(cleanedSrc, cleanedDest, force);
  } else if (action == Qt::CopyAction) {
    m_pass->Copy(cleanedSrc, cleanedDest, force);
  }
  return true;
}

/**
 * @brief StoreModel::lessThan
 * @param source_left
 * @param source_right
 * @return
 */
auto StoreModel::lessThan(const QModelIndex &source_left,
                          const QModelIndex &source_right) const -> bool {
/* matches logic in QFileSystemModelSorter::compareNodes() */
#ifndef Q_OS_MAC
  if (fs && (source_left.column() == 0 || source_left.column() == 1)) {
    bool leftD = fs->isDir(source_left);
    bool rightD = fs->isDir(source_right);

    if (leftD ^ rightD) {
      return leftD;
    }
  }
#endif

  return QSortFilterProxyModel::lessThan(source_left, source_right);
}
