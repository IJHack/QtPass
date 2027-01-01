// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief StoreTree: owns the QFileSystemModel and StoreModel behind the
 *        password tree view and maps view indexes to store paths.
 */
#ifndef SRC_STORETREE_H_
#define SRC_STORETREE_H_

#include "storemodel.h"
#include <QFileInfo>
#include <QFileSystemModel>
#include <QFileSystemWatcher>
#include <QModelIndex>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <memory>

class Pass;
class QTreeView;

/**
 * @class StoreTree
 * @ingroup store
 * @brief The password store as shown in the tree: the QFileSystemModel, the
 *        StoreModel proxy on top of it and the QTreeView they drive, with
 *        the path questions the main window keeps asking.
 *
 * Owns the two models. setStore() is the one place that re-roots the file
 * system model, the proxy and the view together (this sequence used to be
 * spelled out five times); dirFor()/fileFor() are the two path mappings
 * that were duplicated across MainWindow and Util.
 *
 * The file system model does not watch the store itself: when files in a
 * folder it lists change, Qt finds each changed row by a linear search, so
 * a pulled commit that rewrote N entries of one folder froze the window for
 * on the order of N² comparisons (half a minute for 20000). StoreTree
 * watches the folders the model has listed instead and, once they have
 * been quiet for a moment, builds a fresh model (reload()), which costs
 * time linear in what it lists.
 *
 * The file system model lists a folder only when asked. A search judges a
 * folder that was never listed by its name alone, so while a filter is set
 * StoreTree has every folder of the store listed, and filters again as the
 * listings come in (searchRefreshed()).
 */
class StoreTree : public QObject {
  Q_OBJECT

public:
  /**
   * @brief Attach the proxy model to the view and set its look: hidden
   *        header, indentation, scroll bars, context-menu policy. Column
   *        hiding and sorting need a source model and happen in setStore().
   * @param view The tree view to drive.
   * @param parent Owner.
   */
  explicit StoreTree(QTreeView *view, QObject *parent = nullptr);

  /**
   * @brief Point everything at @p path: file system root, proxy store and
   *        view root index. Also drops a search filter.
   * @param path Password store directory.
   */
  void setStore(const QString &path);

  /**
   * @brief List the store again in a fresh file system model and swap it in
   *        once the store root and every folder listed before (expanded
   *        or not, so a search still sees inside it) are listed again,
   *        keeping the expanded folders, the current entry and the scroll
   *        position. Runs by itself a moment after a listed folder changed.
   */
  void reload();

  /**
   * @brief Hand the proxy the backend it drops onto.
   * @param pass Active backend (not owned).
   */
  void setPass(Pass *pass);

  /**
   * @brief Filter the visible entries. With a pattern, the folders of the
   *        store not listed yet are listed too, and searchRefreshed() tells
   *        when what they hold has been filtered in.
   * @param pattern Regular expression matched against entry names; an
   *                invalid or empty one shows everything.
   */
  void setFilter(const QRegularExpression &pattern);

  /**
   * @brief The folder an index stands for.
   * @param index View index; a file maps to its folder, an invalid index to
   *              the store root.
   * @param forPass true for a store-relative path ("" for the root),
   *                false for an absolute one.
   * @return Folder path ending in the native separator (see forPass).
   */
  [[nodiscard]] auto dirFor(const QModelIndex &index, bool forPass) const
      -> QString;

  /**
   * @brief dirFor() applied to the row the user picked (selectedIndex()):
   *        the store root when no row is selected.
   * @param forPass As in dirFor().
   * @return Folder path.
   */
  [[nodiscard]] auto currentDir(bool forPass) const -> QString;

  /**
   * @brief The row the user picked: the view's current index while it is
   *        selected too.
   *
   * A row can be current without being selected, and then nothing shows
   * it as chosen: the keyboard focus makes the first row current when it
   * reaches the tree (Tab, or the focus a closed dialog hands back), and
   * a Ctrl+click deselects a row but leaves it current. What acts on "the
   * folder the user chose" goes by this, not by currentIndex().
   * @return The selected current index, or an invalid one.
   */
  [[nodiscard]] auto selectedIndex() const -> QModelIndex;

  /**
   * @brief Whether the tree draws a row: every folder above it is
   *        expanded. A row selected inside a folder that was collapsed
   *        again stays selected, out of sight.
   * @param index View index.
   * @return False for an invalid index and for a row inside a collapsed
   *         folder.
   */
  [[nodiscard]] auto isShown(const QModelIndex &index) const -> bool;

  /**
   * @brief The entry an index stands for.
   * @param index View index; folders and invalid indexes yield an empty
   *              string.
   * @param forPass true for the pass name (store-relative, no .gpg),
   *                false for the absolute .gpg path.
   * @return Entry name or path, empty when @p index is not a file.
   */
  [[nodiscard]] auto fileFor(const QModelIndex &index, bool forPass) const
      -> QString;

  /**
   * @brief fileFor() applied to the view's current index.
   * @param forPass As in fileFor().
   * @return Entry name or path.
   */
  [[nodiscard]] auto currentFile(bool forPass) const -> QString;

  /**
   * @brief File system information for a view index.
   * @param index View index.
   * @return QFileInfo of the underlying path.
   */
  [[nodiscard]] auto fileInfo(const QModelIndex &index) const -> QFileInfo;

  /**
   * @brief The view index for an absolute path, or invalid when the file
   *        system model does not (yet) know it. Looking a path up can make
   *        the model list it, and so show a store a filter had hidden
   *        whole: the view is rooted at the store again then.
   * @param path Absolute path inside the store.
   * @return Proxy index.
   */
  [[nodiscard]] auto indexFor(const QString &path) const -> QModelIndex;

  /**
   * @brief The proxy's root index for the current store.
   * @return Proxy index of the store root.
   */
  [[nodiscard]] auto rootIndex() -> QModelIndex;

  /**
   * @brief The view's current index.
   * @return Proxy index, possibly invalid.
   */
  [[nodiscard]] auto currentIndex() const -> QModelIndex;

  /// @return The store directory set with setStore().
  [[nodiscard]] auto store() const -> QString { return m_store; }
  /// @return The proxy the view shows.
  [[nodiscard]] auto proxy() -> StoreModel & { return m_proxy; }
  /// @return The file system model under the proxy; reload() replaces it.
  [[nodiscard]] auto fileSystem() -> QFileSystemModel & { return *m_fs; }
  /// @return The tree view.
  [[nodiscard]] auto view() const -> QTreeView * { return m_view; }

signals:
  /**
   * @brief The file system model the view shows finished listing a folder;
   *        also once for the store root after reload() swapped models.
   * @param path Absolute folder path.
   */
  void directoryLoaded(const QString &path);
  /**
   * @brief After a reload() the current entry or folder could not be shown
   *        again: it was removed or renamed, or its folder was not listed
   *        yet. Nothing is current then, so currentDir() gives the store
   *        root, and a menu opened on that entry must not act on the root
   *        instead. One that still exists is made current again if it
   *        shows once the listings still under way at the swap are in.
   * @param path Absolute path the current entry had.
   */
  void currentEntryLost(const QString &path);
  /**
   * @brief While a filter is set, folders finished listing and the filter
   *        ran again: rows it hid may show now, collapsed.
   */
  void searchRefreshed();

private:
  friend class tst_storetree;
  friend class tst_mainwindow;

  /**
   * @brief A file system model as the tree uses it: `*.gpg` only, and not
   *        watching (see the class description).
   * @return The new model, not rooted yet.
   */
  auto makeModel() -> std::unique_ptr<QFileSystemModel>;
  /**
   * @brief Hide the size, type and date columns and sort by name, once a
   *        source model is attached.
   */
  void setUpColumns();
  /**
   * @brief Watch @p dir from now on, as the shown model has listed it.
   * @param dir Absolute folder path.
   */
  void watchDir(const QString &dir);
  /**
   * @brief Swap in the model reload() built, restoring the view.
   */
  void swapInFresh();
  /**
   * @brief The watched folders the view shows expanded, for swapInFresh().
   * @return Their absolute paths, parents before their children.
   */
  [[nodiscard]] auto expandedDirs() const -> QStringList;
  /**
   * @brief Stop watching the folders that no longer exist.
   */
  void unwatchGoneDirs();
  /**
   * @brief The shown model listed @p path: watch it, list it in a model
   *        being built too, and filter again once the listings a swap did
   *        not wait for are done.
   * @param path Absolute folder path.
   */
  void shownListed(const QString &path);
  /**
   * @brief Have the shown model list every folder at or below @p folder
   *        that it has not listed yet, for a search. A folder still to be
   *        listed is asked for; its own folders follow from shownListed()
   *        when it is in. A link is not entered, as the proxy never shows
   *        what is behind one.
   * @param folder Index in the shown file system model.
   */
  void listFoldersBelow(const QModelIndex &folder);
  /**
   * @brief m_searchRefresh fired: filter again when listings came in since
   *        the last pass, and tell with searchRefreshed().
   */
  void refreshSearch();
  /**
   * @brief The proxy shows more rows: keepRoot(), and during a search have
   *        searchRefreshed() follow, as rows that come to show are
   *        collapsed.
   */
  void shownRowsInserted();
  /**
   * @brief Root the view at the store again when it lost that root: a
   *        filter that hides the whole store leaves the view without one,
   *        and rows shown later would appear from the file system root
   *        down.
   */
  void keepRoot() const;
  /**
   * @brief Make the entry a swap could not show current again, once it
   *        shows. The wait ends when the listings the swap did not wait for
   *        are in, or when another entry is made current, even one
   *        deselected since.
   */
  void restoreCurrent();

  /** @brief The tree view this object drives; owned by the main window. */
  QTreeView *m_view;
  /**
   * @brief Source model over the store directory, filtered to `*.gpg`;
   *        replaced by setStore() and reload().
   */
  std::unique_ptr<QFileSystemModel> m_fs;
  /**
   * @brief The model reload() replaced, kept until the next one: a caller
   *        still holding it reads stale rows instead of freed memory.
   */
  std::unique_ptr<QFileSystemModel> m_retired;
  /** @brief The model reload() is building, until it is swapped in. */
  std::unique_ptr<QFileSystemModel> m_fresh;
  /** @brief Folders m_fresh still has to list before the swap. */
  QSet<QString> m_freshPending;
  /** @brief Folders still being listed when m_fresh was swapped in. */
  QSet<QString> m_stillListing;
  /** @brief The current entry a swap could not show yet. */
  QString m_restoreCurrent;
  /** @brief A reload() came while m_fresh was built: run one after it. */
  bool m_reloadAgain = false;
  /** @brief Ends the wait for m_fresh: it is swapped in as it is. */
  QTimer m_freshDeadline;
  /**
   * @brief The folders the shown model has listed; reload() lists all of
   *        them again.
   */
  QFileSystemWatcher m_watcher;
  /** @brief Waits for the watched folders to be quiet, then reload(). */
  QTimer m_reloadTimer;
  /**
   * @brief Gathers the listings and the rows that come in during a search
   *        into one refreshSearch().
   */
  QTimer m_searchRefresh;
  /** @brief A folder was listed since the filter last ran. */
  bool m_searchStale = false;
  /** @brief refreshSearch() is filtering: its own row changes do not count. */
  bool m_refreshing = false;
  /**
   * @brief Proxy the view shows: hides `.git`, strips `.gpg`, applies the
   *        search filter and handles drag and drop.
   */
  StoreModel m_proxy;
  /** @brief Absolute store directory last passed to setStore(). */
  QString m_store;
};

#endif // SRC_STORETREE_H_
