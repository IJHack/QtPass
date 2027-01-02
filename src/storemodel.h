// SPDX-FileCopyrightText: 2014 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief StoreModel, the filtering/sorting proxy over the store's
 *        QFileSystemModel, and StoreDragItem, the payload of a tree drag.
 */
#ifndef SRC_STOREMODEL_H_
#define SRC_STOREMODEL_H_

#include <QFileInfo>
#include <QRegularExpression>
#include <QSortFilterProxyModel>
#include <optional>

class Pass;
class QFileSystemModel;

/**
 * @struct StoreDragItem
 * @ingroup store
 * @brief What a drag from the store tree carries: the kind of the dragged
 * item and its path.
 *
 * Travels as the `kStoreDragMimeType` payload
 * (`application/vnd.qtpass.store-item`), serialised by operator<<() and read
 * back by operator>>().
 */
struct StoreDragItem {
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
 * @brief Serialize a StoreDragItem for the QtPass MIME type.
 * @param out Stream to write to.
 * @param info Drag/drop info to serialize.
 * @return The same stream, for chaining.
 */
auto operator<<(QDataStream &out, const StoreDragItem &info) -> QDataStream &;

/**
 * @brief Deserialize a StoreDragItem from the QtPass MIME type.
 *
 * Unrecognised kind bytes resolve to ItemKind::Unknown rather than being
 * rejected, so a future protocol bump remains decode-safe.
 *
 * @param in Stream to read from.
 * @param info Drag/drop info to populate.
 * @return The same stream, for chaining.
 */
auto operator>>(QDataStream &in, StoreDragItem &info) -> QDataStream &;

/// @cond DOXYGEN_MISPARSES_CONSTEXPR_INIT
// The one MIME type the store tree drags: a serialised StoreDragItem (see the
// struct's documentation). Hidden from Doxygen, which reads the
// constructor-style initialiser as a function taking a string literal.
inline constexpr QLatin1StringView
    kStoreDragMimeType("application/vnd.qtpass.store-item");
/// @endcond

/**
 * @class StoreModel
 * @ingroup store
 * @brief QSortFilterProxyModel for filtering and displaying password store.
 *
 * StoreModel wraps QFileSystemModel to provide password store-specific
 * filtering and display functionality. It handles:
 * - Hiding the `.git` directory from display
 * - Removing .gpg extension from file names
 * - Supporting drag and drop operations
 * - Custom sorting (directories before files)
 */
class StoreModel : public QSortFilterProxyModel {
  Q_OBJECT

private:
  /**
   * @brief The wrapped file system model, set by setModelAndStore(); null
   *        until then, which makes showThis() hide everything.
   */
  QFileSystemModel *fs;
  /**
   * @brief Store root used to make paths relative for filtering and for the
   *        drop boundary check.
   */
  QString store;
  /**
   * @brief Backend that performs drag-and-drop Move/Copy; not owned, null
   *        until setPass(), in which case drops are refused.
   */
  Pass *m_pass{nullptr};

  /**
   * @brief Decode the drag payload from @p data.
   * @param data MIME data of the drop; may be null.
   * @return The payload, or nothing when @p data is null, carries no payload
   * of ours, or the payload does not deserialise cleanly.
   */
  static auto parseDropData(const QMimeData *data)
      -> std::optional<StoreDragItem>;

  /**
   * @brief Whether a row is a folder.
   * @param row Row under @p parent; may be out of range.
   * @param parent Proxy index of the folder that holds the row.
   * @return true for a folder's row; false for an entry or no row at all.
   */
  [[nodiscard]] auto isFolderRow(int row, const QModelIndex &parent) const
      -> bool;
  /**
   * @brief Resolve a validated drop into a Move or Copy.
   *
   * Both endpoints must resolve inside the store after symlink resolution
   * (the payload could be crafted). A directory is dropped into the target
   * folder; a file onto a folder goes into it, a file onto a file asks the
   * user before overwriting. A No there calls no backend at all. The
   * backend is handed the path the item is to have: the folder it was
   * dropped on plus its own name, never that folder alone.
   * @param info The decoded drag payload.
   * @param action Qt::MoveAction or Qt::CopyAction.
   * @param parent Proxy index of the drop target.
   * @return true once the operation has been dispatched to the backend;
   *         false for an escaping path, an unknown kind or a bad target.
   */
  auto executeDropAction(const StoreDragItem &info, Qt::DropAction action,
                         const QModelIndex &parent) -> bool;
  /**
   * @brief Perform the actual Move/Copy for a validated drop.
   * @param cleanedSrc Canonical source path (inside the store).
   * @param cleanedDest The path it is to have (inside the store).
   * @param action Qt::MoveAction or Qt::CopyAction.
   * @param force Overwrite the existing entry at @p cleanedDest.
   * @param folder Whether a folder was dragged. What lies at @p cleanedSrc
   *        when the questions are answered must still be of that kind;
   *        otherwise the user is told and no backend is called.
   * @return true once the operation has been dispatched.
   */
  auto performDrop(const QString &cleanedSrc, const QString &cleanedDest,
                   Qt::DropAction action, bool force, bool folder) -> bool;
  /**
   * @brief Whether a proxy index is a link (or junction) inside the store,
   *        the store root excluded.
   * @param proxyIndex Index in this model.
   * @return true for a link inside the store.
   */
  [[nodiscard]] auto isLinkInStore(const QModelIndex &proxyIndex) const -> bool;
  /**
   * @brief The path of a file system model index, as the node keeps it.
   *
   * Not QFileSystemModel::filePath(): that rebuilds the path through
   * parent(), which looks each folder up among all its siblings, and on
   * Windows it gives a resolved link's target instead of the link.
   * @param sourceIndex Index in the file system model; fs must be set.
   * @return The absolute path.
   */
  [[nodiscard]] auto pathOf(const QModelIndex &sourceIndex) const -> QString;

  /**
   * @brief showThis() for a folder with rows: shown when any of them is,
   *        or, in a search, when its own name matches.
   * @param index The folder's index in the source model.
   * @param path Its path relative to the store.
   * @param inside Whether it lies inside the store, below its root.
   * @param outside Whether it lies outside the store.
   * @return Whether the folder is shown.
   */
  [[nodiscard]] auto showsFolder(const QModelIndex &index, const QString &path,
                                 bool inside, bool outside) const -> bool;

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
   * @brief No children for a link inside the store: it is listed by name
   *        but never entered, so the view shows no expand arrow.
   * @param parent Proxy index.
   * @return false for a link inside the store, otherwise as the base class.
   */
  // The default argument is QAbstractItemModel's own, kept as declared there.
  // NOLINTBEGIN(google-default-arguments)
  [[nodiscard]] auto
  hasChildren(const QModelIndex &parent = QModelIndex()) const -> bool override;
  // NOLINTEND(google-default-arguments)
  /**
   * @brief Nothing to fetch under a link inside the store, so the file
   *        system model never lists what the link points to.
   * @param parent Proxy index.
   * @return false for a link inside the store, otherwise as the base class.
   */
  [[nodiscard]] auto canFetchMore(const QModelIndex &parent) const
      -> bool override;
  /**
   * @brief Fetch more rows, except under a link inside the store.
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
   * @brief The tree filter for what is typed in the search box.
   *
   * The words, split at spaces, are matched literally and in order, with
   * anything in between: "work vpn" finds work/acme/vpn. Each word is taken
   * at its first place after the one before, which is where an in-order
   * match can always continue, and the pattern is anchored with atomic
   * groups, so a path is searched once: a greedy `.*` join backtracked
   * through every repeat of a word in a long path.
   * @param query The search box text, with slashes as separators.
   * @return A case-insensitive pattern; empty for no words.
   */
  [[nodiscard]] static auto wordsFilter(const QString &query)
      -> QRegularExpression;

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
