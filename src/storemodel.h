// SPDX-FileCopyrightText: 2014 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SRC_STOREMODEL_H_
#define SRC_STOREMODEL_H_

#include <QFileInfo>
#include <QSortFilterProxyModel>

/**
 * @class StoreModel
 * @brief QSortFilterProxyModel for filtering and displaying password store.
 *
 * StoreModel wraps QFileSystemModel to provide password store-specific
 * filtering and display functionality. It handles:
 * - Hiding .gpg-id files from display
 * - Removing .gpg extension from file names
 * - Supporting drag and drop operations
 * - Custom sorting (directories before files)
 */
class Pass;
class QFileSystemModel;

/**
 * @struct dragAndDropInfoPasswordStore
 * @brief Holds information for drag and drop operations in the password store.
 */
struct dragAndDropInfoPasswordStore {
  /**
   * @brief Type of the dragged item.
   */
  enum class ItemKind {
    Unknown,   /**< Item type has not been determined yet */
    Directory, /**< Dragged item is a directory */
    File       /**< Dragged item is a file */
  };

  ItemKind kind{ItemKind::Unknown}; /**< Type of dragged item */
  QString path;                     /**< Full path to the dragged item */
};

class QDataStream;

/**
 * @brief Serialize a dragAndDropInfoPasswordStore for the QtPass MIME type.
 * @param out Stream to write to.
 * @param info Drag/drop info to serialize.
 * @return The same stream, for chaining.
 */
auto operator<<(QDataStream &out, const dragAndDropInfoPasswordStore &info)
    -> QDataStream &;

/**
 * @brief Deserialize a dragAndDropInfoPasswordStore from the QtPass MIME type.
 *
 * Unrecognised kind bytes resolve to ItemKind::Unknown rather than being
 * rejected, so a future protocol bump remains decode-safe.
 *
 * @param in Stream to read from.
 * @param info Drag/drop info to populate.
 * @return The same stream, for chaining.
 */
auto operator>>(QDataStream &in, dragAndDropInfoPasswordStore &info)
    -> QDataStream &;

class StoreModel : public QSortFilterProxyModel {
  Q_OBJECT

private:
  QFileSystemModel *fs;
  QString store;
  Pass *m_pass{nullptr};

  auto parseDropData(const QMimeData *data,
                     dragAndDropInfoPasswordStore *outInfo) -> bool;
  auto executeDropAction(const dragAndDropInfoPasswordStore &info,
                         Qt::DropAction action, const QModelIndex &parent)
      -> bool;
  /**
   * @brief Whether a row is a folder.
   * @param row Row under @p parent; may be out of range.
   * @param parent Proxy index of the folder that holds the row.
   * @return true for a folder's row; false for an entry or no row at all.
   */
  [[nodiscard]] auto isFolderRow(int row, const QModelIndex &parent) const
      -> bool;
  /**
   * @brief Tell the user that a drop was refused because @p path is taken.
   * @param path What already has the name the dragged item would get.
   * @param action Qt::MoveAction or Qt::CopyAction, for the title.
   */
  void warnTaken(const QString &path, Qt::DropAction action) const;
  /**
   * @brief Perform the actual Move/Copy for a validated drop.
   * @param cleanedSrc Canonical source path (inside the store).
   * @param cleanedDest Canonical destination path (inside the store).
   * @param action Qt::MoveAction or Qt::CopyAction.
   * @param force Overwrite an existing destination.
   * @return true once the operation has been dispatched.
   */
  auto performDrop(const QString &cleanedSrc, const QString &cleanedDest,
                   Qt::DropAction action, bool force) -> bool;
  /**
   * @brief Whether a folder inside the store leads back into its own path:
   *        it resolves to itself or a folder above it, or to one of the
   *        folders between it and the store root (a link such as `x -> .`,
   *        `x -> /`, or a cycle through several links). Such a folder is
   *        never entered; other linked folders are.
   * @param path Path as the file system model names it.
   * @return true for such a folder; false for the store root, anything
   *         outside the store and anything that is not a folder.
   */
  [[nodiscard]] auto leadsBack(const QString &path) const -> bool;
  /**
   * @brief leadsBack() for an index of this model.
   * @param proxyIndex Index in this model.
   * @return true for a folder that leads back into its own path.
   */
  [[nodiscard]] auto leadsBackAt(const QModelIndex &proxyIndex) const -> bool;

public:
  /**
   * @brief Construct a StoreModel.
   */
  StoreModel();

  /**
   * @brief Inject the Pass backend for drag-and-drop Move/Copy operations.
   * @param pass Pass backend instance; must outlive this StoreModel.
   */
  void setPass(Pass *pass);

  /**
   * @brief Filter whether a row should be displayed.
   * @param source_row Row index in source model.
   * @param source_parent Parent index in source model.
   * @return true if row should be displayed.
   */
  [[nodiscard]] auto filterAcceptsRow(int source_row,
                                      const QModelIndex &source_parent) const
      -> bool override;

  /**
   * @brief Check if a specific index should be shown.
   * @param index Model index to check.
   * @return true if index should be visible.
   */
  [[nodiscard]] auto showThis(const QModelIndex &index) const -> bool;

  /**
   * @brief No children for a folder that leads back into its own path, so
   *        the view shows no expand arrow and a search never enters it.
   * @param parent Proxy index.
   * @return false for such a folder, otherwise as the base class.
   */
  [[nodiscard]] auto
  hasChildren(const QModelIndex &parent = QModelIndex()) const -> bool override;
  /**
   * @brief Nothing to fetch under a folder that leads back into its own
   *        path, so the file system model never lists it.
   * @param parent Proxy index.
   * @return false for such a folder, otherwise as the base class.
   */
  [[nodiscard]] auto canFetchMore(const QModelIndex &parent) const
      -> bool override;
  /**
   * @brief Fetch more rows, except under a folder that leads back into its
   *        own path.
   * @param parent Proxy index.
   */
  void fetchMore(const QModelIndex &parent) override;

  /**
   * @brief Initialize model with source model and store path.
   * @param sourceModel Filesystem model to wrap.
   * @param passStore Root path of password store.
   */
  void setModelAndStore(QFileSystemModel *sourceModel,
                        const QString &passStore);

  /**
   * @brief Set the source filesystem root and map it to a proxy index.
   *
   * Wraps the recurring `mapFromSource(fs->setRootPath(path))` dance used to
   * point the tree view at a directory, so callers don't reach through to the
   * wrapped QFileSystemModel.
   * @param path Directory to make the source root.
   * @return Proxy index for `path`, or an invalid index if no source model is
   * set.
   */
  auto rootIndexFor(const QString &path) -> QModelIndex;

  /**
   * @brief Update the store path used for filtering without changing the source
   * model.
   * @param passStore New root path of password store.
   */
  void setStore(const QString &passStore);

  /**
   * @brief Get display data for index.
   * @param index Model index.
   * @param role Data role (e.g., Qt::DisplayRole).
   * @return Display data for the role.
   */
  [[nodiscard]] auto data(const QModelIndex &index, int role) const
      -> QVariant override;

  /**
   * @brief Compare two indices for sorting.
   * @param source_left Left index to compare.
   * @param source_right Right index to compare.
   * @return true if left < right.
   */
  [[nodiscard]] auto lessThan(const QModelIndex &source_left,
                              const QModelIndex &source_right) const
      -> bool override;

  /**
   * @brief Get the password store root path.
   * @return Store path.
   */
  [[nodiscard]] auto getStore() const -> QString { return store; }

  // QAbstractItemModel interface
public:
  /**
   * @brief Get supported drop actions.
   * @return Supported Qt::DropActions.
   */
  [[nodiscard]] auto supportedDropActions() const -> Qt::DropActions override;

  /**
   * @brief Get supported drag actions.
   * @return Supported Qt::DropActions.
   */
  [[nodiscard]] auto supportedDragActions() const -> Qt::DropActions override;

  /**
   * @brief Get item flags for index.
   * @param index Model index.
   * @return Item flags.
   */
  [[nodiscard]] auto flags(const QModelIndex &index) const
      -> Qt::ItemFlags override;

  /**
   * @brief Get supported MIME types for drag/drop.
   * @return List of MIME type strings.
   */
  [[nodiscard]] auto mimeTypes() const -> QStringList override;

  /**
   * @brief Create MIME data from indexes.
   * @param indexes List of selected indexes.
   * @return MIME data object.
   */
  [[nodiscard]] auto mimeData(const QModelIndexList &indexes) const
      -> QMimeData * override;

  /**
   * @brief Check if drop is possible.
   *
   * A drop between two rows (@p row >= 0) is refused when one of those rows
   * is a folder's: the pointer is then on the edge of that folder's row,
   * and the drop would go to the folder one level up.
   * @param data MIME data to drop.
   * @param action Drop action.
   * @param row -1 for a drop on @p parent itself; else the row under
   *        @p parent the drop would go before.
   * @param column Target column.
   * @param parent Target parent index.
   * @return true if drop is possible.
   */
  auto canDropMimeData(const QMimeData *data, Qt::DropAction action, int row,
                       int column, const QModelIndex &parent) const
      -> bool override;

  /**
   * @brief Handle dropped MIME data.
   * @param data MIME data to drop.
   * @param action Drop action.
   * @param row Target row.
   * @param column Target column.
   * @param parent Target parent index.
   * @return true if drop was handled.
   */
  auto dropMimeData(const QMimeData *data, Qt::DropAction action, int row,
                    int column, const QModelIndex &parent) -> bool override;
};

#endif // SRC_STOREMODEL_H_
