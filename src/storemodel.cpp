// SPDX-FileCopyrightText: 2014 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements StoreModel and the StoreDragItem stream operators; the
 *        drop validation lives in executeDropAction().
 */
#include "storemodel.h"
#include "pass.h"
#include "pathvalidator.h"
#include "plainmessagebox.h"
#include "qtpasslogging.h"
#include "util.h"
#include <QApplication>
#include <QDebug>
#include <QFileInfo>
#include <QFileSystemModel>
#include <QMessageBox>
#include <QMimeData>
#include <QRegularExpression>
#include <QtGlobal>

auto operator<<(QDataStream &out, const StoreDragItem &item) -> QDataStream & {
  out << static_cast<quint8>(item.kind) << item.path;
  return out;
}

auto operator>>(QDataStream &in, StoreDragItem &item) -> QDataStream & {
  quint8 k;
  in >> k >> item.path;
  switch (k) {
  case static_cast<quint8>(StoreDragItem::ItemKind::Directory):
    item.kind = StoreDragItem::ItemKind::Directory;
    break;
  case static_cast<quint8>(StoreDragItem::ItemKind::File):
    item.kind = StoreDragItem::ItemKind::File;
    break;
  default:
    item.kind = StoreDragItem::ItemKind::Unknown;
    break;
  }
  return in;
}

// Filter approach via http://www.qtcentre.org/threads/46471-QTreeView-Filter
StoreModel::StoreModel() { fs = nullptr; }

void StoreModel::setPass(Pass *pass) { m_pass = pass; }

auto StoreModel::filterAcceptsRow(int sourceRow,
                                  const QModelIndex &sourceParent) const
    -> bool {
  QModelIndex index = sourceModel()->index(sourceRow, 0, sourceParent);
  return showThis(index);
}

auto StoreModel::showThis(const QModelIndex &index) const -> bool {
  if (fs == nullptr) {
    return false;
  }
  // Through filePath() a filter pass cost entries times sibling folders,
  // again on every key typed in the search.
  const QString filePath = pathOf(index);
  QString path = QDir(store).relativeFilePath(filePath);
  // Only what lies in the current store. The file system model keeps the
  // rows of a store shown earlier (a profile switch only re-roots it), and
  // a search would otherwise match those, open one and save it encrypted
  // to this store's recipients. Folders above the store still lead there.
  const bool outside = path == QLatin1String("..") ||
                       path.startsWith(QLatin1String("../")) ||
                       Util::isAbsoluteFsPath(path);
  // A link inside the store is neither an entry nor a folder (SECURITY.md):
  // it is listed by its name, so it can be deleted, but never entered. A
  // planted `x -> .` was an endlessly expandable folder, and the search's
  // expandAll() loaded it level after level until memory ran out.
  const bool inside = !outside && path != QLatin1String(".");
  if (inside && Util::isUnderLink(filePath, store, false)) {
    return false;
  }
  const bool link = inside && Util::isLinkedFolder(filePath);
  if (!link && sourceModel()->rowCount(index) > 0) {
    return showsFolder(index, path, inside, outside);
  }
  if (outside || path.startsWith(".git")) {
    return false;
  }
  // As data() shows it: ".gpg" is dropped from an entry's name only.
  // The model knows a row's kind without a stat.
  if (!(fs != nullptr ? fs->isDir(index) : QFileInfo(filePath).isDir())) {
    path.replace(Util::endsWithGpg(), "");
  }
  return path.contains(filterRegularExpression());
}

auto StoreModel::showsFolder(const QModelIndex &index, const QString &path,
                             bool inside, bool outside) const -> bool {
  for (int nChild = 0; nChild < sourceModel()->rowCount(index); ++nChild) {
    const QModelIndex childIndex = sourceModel()->index(nChild, 0, index);
    if (!childIndex.isValid()) {
      break;
    }
    if (showThis(childIndex)) {
      return true;
    }
  }
  // Or, in a search, by its own name as data() shows it: `admins.gpg` is
  // found by that name even when none of its entries is. Without a search
  // a folder still shows only for what it holds, so .git and folders of
  // other files stay out.
  return inside && !outside && !path.startsWith(QLatin1String(".git")) &&
         !filterRegularExpression().pattern().isEmpty() &&
         path.contains(filterRegularExpression());
}

auto StoreModel::wordsFilter(const QString &query) -> QRegularExpression {
  // Regular expressions belong to the content search; here a typed "[" or
  // "(" must not switch filtering off, so each word is escaped.
  QString pattern;
  const QStringList words = query.split(QLatin1Char(' '), Qt::SkipEmptyParts);
  for (const QString &word : words) {
    pattern += QStringLiteral("(?>.*?") + QRegularExpression::escape(word) +
               QLatin1Char(')');
  }
  if (pattern.isEmpty()) {
    return {};
  }
  return QRegularExpression(QLatin1Char('^') + pattern,
                            QRegularExpression::CaseInsensitiveOption |
                                QRegularExpression::DotMatchesEverythingOption);
}

auto StoreModel::isLinkInStore(const QModelIndex &proxyIndex) const -> bool {
  if (fs == nullptr || !proxyIndex.isValid()) {
    return false;
  }
  // The same path showThis() lists the row by, or a link it lists would
  // still get an expand arrow on Windows.
  const QString filePath = pathOf(mapToSource(proxyIndex));
  const QString path = QDir(store).relativeFilePath(filePath);
  if (path == QLatin1String(".") || path == QLatin1String("..") ||
      path.startsWith(QLatin1String("../")) || Util::isAbsoluteFsPath(path)) {
    return false;
  }
  return Util::isLinkedFolder(filePath);
}

auto StoreModel::pathOf(const QModelIndex &sourceIndex) const -> QString {
  // filePath() only for a node that has no file information yet.
  const QFileInfo info = fs->fileInfo(sourceIndex);
  return info.filePath().isEmpty() ? fs->filePath(sourceIndex)
                                   : info.absoluteFilePath();
}

// NOLINTNEXTLINE(google-default-arguments): see the declaration.
auto StoreModel::hasChildren(const QModelIndex &parent) const -> bool {
  return !isLinkInStore(parent) && QSortFilterProxyModel::hasChildren(parent);
}

auto StoreModel::canFetchMore(const QModelIndex &parent) const -> bool {
  return !isLinkInStore(parent) && QSortFilterProxyModel::canFetchMore(parent);
}

void StoreModel::fetchMore(const QModelIndex &parent) {
  if (!isLinkInStore(parent)) {
    QSortFilterProxyModel::fetchMore(parent);
  }
}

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
  // The Direction-scoped endFilterChange() overload needs Qt 6.10.
  beginFilterChange();
  store = passStore;
  endFilterChange(QSortFilterProxyModel::Direction::Rows);
#else
  store = passStore;
  invalidateFilter();
#endif
}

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

auto StoreModel::supportedDropActions() const -> Qt::DropActions {
  return Qt::CopyAction | Qt::MoveAction;
}

auto StoreModel::supportedDragActions() const -> Qt::DropActions {
  return Qt::CopyAction | Qt::MoveAction;
}

auto StoreModel::flags(const QModelIndex &index) const -> Qt::ItemFlags {
  Qt::ItemFlags defaultFlags = QSortFilterProxyModel::flags(index);

  if (index.isValid()) {
    return Qt::ItemIsDragEnabled | Qt::ItemIsDropEnabled | defaultFlags;
  }
  return Qt::ItemIsDropEnabled | defaultFlags;
}

auto StoreModel::mimeTypes() const -> QStringList {
  QStringList types;
  types << kStoreDragMimeType;
  return types;
}

auto StoreModel::mimeData(const QModelIndexList &indexes) const -> QMimeData * {
  StoreDragItem info;

  if (indexes.isEmpty())
    return nullptr;
  QByteArray encodedData;
  // only use the first, otherwise we should enable multiselection
  QModelIndex index = indexes.at(0);
  if (index.isValid()) {
    QModelIndex useIndex = mapToSource(index);
    const QFileInfo fileInfo = fs->fileInfo(useIndex);

    if (fileInfo.isDir()) {
      info.kind = StoreDragItem::ItemKind::Directory;
    } else if (fileInfo.isFile()) {
      info.kind = StoreDragItem::ItemKind::File;
    }
    info.path = fileInfo.absoluteFilePath();
    QDataStream stream(&encodedData, QIODevice::WriteOnly);
    stream << info;
  }

  auto *mimeData = new QMimeData();
  mimeData->setData(kStoreDragMimeType, encodedData);
  return mimeData;
}

auto StoreModel::canDropMimeData(const QMimeData *data, Qt::DropAction action,
                                 int row, int column,
                                 const QModelIndex &parent) const -> bool {
  qCDebug(lcQtPass) << "canDropMimeData" << action << row;

  const auto parsed = parseDropData(data);
  if (!parsed) {
    return false;
  }
  const StoreDragItem &info = *parsed;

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

  using IK = StoreDragItem::ItemKind;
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

  const auto info = parseDropData(data);
  if (!info) {
    return false;
  }

  return executeDropAction(*info, action, parent);
}

auto StoreModel::parseDropData(const QMimeData *data)
    -> std::optional<StoreDragItem> {
  if (data == nullptr || !data->hasFormat(kStoreDragMimeType)) {
    return std::nullopt;
  }
  QByteArray encodedData = data->data(kStoreDragMimeType);
  if (encodedData.isEmpty()) {
    return std::nullopt;
  }
  QDataStream stream(&encodedData, QIODevice::ReadOnly);
  StoreDragItem info;
  stream >> info;
  if (stream.status() != QDataStream::Ok) {
    return std::nullopt;
  }
  return info;
}

auto StoreModel::executeDropAction(const StoreDragItem &info,
                                   Qt::DropAction action,
                                   const QModelIndex &parent) -> bool {
  QModelIndex destIndex =
      this->index(parent.row(), parent.column(), parent.parent());
  QFileInfo destFileinfo = fs->fileInfo(mapToSource(destIndex));
  QFileInfo srcFileInfo = QFileInfo(info.path);

  QString cleanedSrc = QDir::cleanPath(srcFileInfo.absoluteFilePath());
  QString cleanedDest = QDir::cleanPath(destFileinfo.absoluteFilePath());

  // Drop data could be crafted: both endpoints must resolve inside the store
  // after symlink resolution (e.g. no in-store symlink pointing at /etc).
  if (!PathValidator::isPathInStore(store, cleanedSrc) ||
      !PathValidator::isPathInStore(store, cleanedDest)) {
    qCWarning(lcQtPass)
        << "executeDropAction: rejecting drop that escapes the store"
        << "(src=" << cleanedSrc << "dest=" << cleanedDest << ")";
    return false;
  }

  // The backend is handed the path the item is to have, never the folder
  // it was dropped on: "into this folder" is decided here, from what the
  // user saw, and not again from the disk when the backend runs.
  // The name comes from the cleaned source, the one the backend gets: a
  // crafted payload that ends in "/." has no file name of its own.
  const QString name = QFileInfo(cleanedSrc).fileName();
  if (name.isEmpty()) {
    return false;
  }
  const QString inFolder = QDir::cleanPath(Util::joinPath(cleanedDest, name));
  switch (info.kind) {
  case StoreDragItem::ItemKind::Directory:
    // Dropping a folder onto a folder: move/copy it *into* the target.
    if (!destFileinfo.isDir()) {
      return false;
    }
    return performDrop(cleanedSrc, inFolder, action, false, true);
  case StoreDragItem::ItemKind::File:
    // File onto a folder drops into it (no clash); file onto an existing
    // file asks before overwriting.
    if (destFileinfo.isDir()) {
      return performDrop(cleanedSrc, inFolder, action, false, false);
    }
    // No is no: the backend is not called at all. Handed on as "not
    // forced", it judged the destination again from the disk, and a folder
    // that had taken the entry's place meanwhile got the entry.
    if (!PlainMessageBox::askYes(
            qobject_cast<QWidget *>(QObject::parent()), tr("Force overwrite?"),
            tr("overwrite %1 with %2?")
                .arg(Util::displayable(cleanedDest, false),
                     Util::displayable(cleanedSrc, false)))) {
      return false;
    }
    return performDrop(cleanedSrc, cleanedDest, action, true, false);
  default:
    qCWarning(lcQtPass)
        << "executeDropAction: unexpected ItemKind, ignoring drop";
    return false;
  }
}

auto StoreModel::performDrop(const QString &cleanedSrc,
                             const QString &cleanedDest, Qt::DropAction action,
                             bool force, bool folder) -> bool {
  if (!m_pass) {
    return false;
  }
  if (action != Qt::MoveAction && action != Qt::CopyAction) {
    return true;
  }
  // The pass backend re-encrypts what it moves or copies where that lands:
  // asked first when an entry already there would gain a reader it does
  // not have.
  if (!PlainMessageBox::confirmPassRun(QApplication::activeWindow(), store,
                                       [this, &cleanedSrc, &cleanedDest] {
                                         return m_pass->entriesMoveWouldWiden(
                                             cleanedSrc, cleanedDest);
                                       })) {
    return false;
  }
  // Questions stood open since the drag began. The destination was named
  // for what was dragged, an entry or a folder: what lies there now must
  // still be that, or the name would be read for the other kind.
  const QFileInfo dragged(cleanedSrc);
  if (folder ? !dragged.isDir() : !dragged.isFile()) {
    PlainMessageBox::warning(
        qobject_cast<QWidget *>(QObject::parent()),
        action == Qt::MoveAction ? tr("Not moved") : tr("Not copied"),
        tr("%1 changed in the meantime. Nothing was changed; try again.")
            .arg(Util::displayable(cleanedSrc, false)));
    return false;
  }
  if (action == Qt::MoveAction) {
    m_pass->Move(cleanedSrc, cleanedDest, force);
  } else {
    m_pass->Copy(cleanedSrc, cleanedDest, force);
  }
  return true;
}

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
