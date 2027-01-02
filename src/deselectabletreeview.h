// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief DeselectableTreeView: a QTreeView that clears its selection when
 *        empty space or an already-selected row is clicked.
 */
#ifndef SRC_DESELECTABLETREEVIEW_H_
#define SRC_DESELECTABLETREEVIEW_H_

#include <QGuiApplication>
#include <QHideEvent>
#include <QMouseEvent>
#include <QPersistentModelIndex>
#include <QStyleHints>
#include <QTimer>
#include <QTreeView>

/**
 * @class DeselectableTreeView
 * @ingroup ui
 * @brief A QTreeView that clears its selection, and emits emptyClicked(),
 *        when the user clicks empty space or an already-selected item.
 *
 * The press records whether the row under the pointer was selected, the
 * release handles selection immediately and arms a single-shot timer for the
 * platform's double-click interval, and only when no double-click arrives in
 * that time does deselect() clear the selection. Opening an entry by
 * double-click therefore always wins over deselecting it.
 *
 * A click on the arrow in front of a folder is not a click on its row: it
 * opens or closes the folder and leaves the selection as it is.
 */
class DeselectableTreeView : public QTreeView {
  Q_OBJECT

public:
  /**
   * @brief Construct the view and arm the single-shot deselect timer.
   * @param parent Parent widget forwarded to QTreeView.
   */
  explicit DeselectableTreeView(QWidget *parent) : QTreeView(parent) {
    deselectTimer.setSingleShot(true);
    connect(&deselectTimer, &QTimer::timeout, this,
            &DeselectableTreeView::deselect);
  }
  /**
   * @brief Default destructor.
   */
  ~DeselectableTreeView() override = default;

signals:
  /**
   * @brief Emitted after deselect() has cleared the selection because of a
   *        single click on empty space or on a selected row; MainWindow
   *        clears the password panel in response.
   */
  void emptyClicked();

private:
  /**
   * @brief Set by mouseDoubleClickEvent() so a deselect() that fires after a
   *        double-click's first release does nothing.
   */
  bool doubleClickHappened = false;
  /**
   * @brief Whether the row under the last press was already selected; read
   *        and reset by the matching release.
   */
  bool clickSelected = false;
  /**
   * @brief Whether the row under the last press was expanded before that
   *        press; compared after the release to see a click on its arrow.
   */
  bool expandedAtPress = false;
  /**
   * @brief Single-shot timer, started by a qualifying release for one
   *        double-click interval; its timeout runs deselect().
   */
  QTimer deselectTimer;

  /**
   * @brief Remember whether the pressed row was already selected and cancel
   *        any pending deselect from the previous click.
   * @param event The mouse press; forwarded to QTreeView.
   */
  void mousePressEvent(QMouseEvent *event) override {
    // A new press belongs to a new click: whatever the previous release left
    // pending must not clear the selection this press is about to make.
    deselectTimer.stop();
    const QModelIndex pressed = indexAt(event->position().toPoint());
    clickSelected = selectionModel()->isSelected(pressed);
    expandedAtPress = isExpanded(pressed);
    QTreeView::mousePressEvent(event);
  }

  /**
   * @brief Let QTreeView handle the release at once, then, if the press was
   *        on a selected row and the release is over empty space or a still
   *        selected row, start deselectTimer. Not when the click opened or
   *        closed the row: that was a click on its arrow.
   * @param event The mouse release; forwarded to QTreeView first.
   */
  void mouseReleaseEvent(QMouseEvent *event) override {
    // Persistent: QTreeView::mouseReleaseEvent() emits clicked(), and what
    // that runs can change the model (a message box for a link, the file
    // system model reloading meanwhile); a plain index then names another
    // row, or memory that is gone.
    const QPersistentModelIndex item(indexAt(event->position().toPoint()));
    const bool pressWasOnSelection = clickSelected;
    clickSelected = false;

    // Handle the release immediately: waiting here would delay selection —
    // and therefore every decrypt — by the double-click interval.
    QTreeView::mouseReleaseEvent(event);

    const bool emptyOrSelected =
        !item.isValid() || selectionModel()->isSelected(item);
    if (!pressWasOnSelection || !emptyOrSelected)
      return;
    // indexAt() names the row for its arrow too, but QTreeView takes a click
    // there for the arrow alone: it opens or closes the folder (at the press
    // or at the release, as the style has it) and selects nothing. Counting
    // it as a second click on the row deselected the folder the user had
    // just picked, and Users then went by the whole store.
    if (item.isValid() && isExpanded(item) != expandedAtPress)
      return;

    // Deselecting is the one decision that must wait: a double-click starts
    // with a release, and opening the editor must win over clearing the
    // selection. Ask the platform how long a double-click may take instead
    // of assuming 200 ms.
    doubleClickHappened = false;
    deselectTimer.start(
        QGuiApplication::styleHints()->mouseDoubleClickInterval());
  }

  /**
   * @brief Drop a pending deselect: it was for a click on a tree that is
   *        no longer shown. MainWindow clears the search results on
   *        emptyClicked(), and a search that ended within a double-click
   *        interval of that click lost its results so.
   * @param event The hide event; forwarded to QTreeView.
   */
  void hideEvent(QHideEvent *event) override {
    deselectTimer.stop();
    QTreeView::hideEvent(event);
  }

  /**
   * @brief Timer slot: clear the selection and current index and emit
   *        emptyClicked(), unless a double-click happened in the meantime.
   */
  void deselect() {
    if (doubleClickHappened)
      return;
    clearSelection();
    selectionModel()->setCurrentIndex(QModelIndex(),
                                      QItemSelectionModel::Select);
    emit emptyClicked();
  }

  /**
   * @brief Cancel the pending deselect so the double-click opens the entry
   *        instead of clearing the selection.
   * @param event The double-click; forwarded to QTreeView.
   */
  void mouseDoubleClickEvent(QMouseEvent *event) override {
    doubleClickHappened = true;
    deselectTimer.stop();
    QTreeView::mouseDoubleClickEvent(event);
  }
};

#endif // SRC_DESELECTABLETREEVIEW_H_
