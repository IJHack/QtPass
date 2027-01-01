// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SRC_DESELECTABLETREEVIEW_H_
#define SRC_DESELECTABLETREEVIEW_H_

#include <QCoreApplication>
#include <QMouseEvent>
#include <QStyle>
#include <QTime>
#include <QTreeView>

/**
 * A QTreeView subclass that clears selection and emits a signal when the user
 * clicks an empty area or clicks a selected item in empty space.
 *
 * The view tracks press/release sequences to distinguish single- from
 * double-clicks and only clears selection for qualifying single-clicks.
 */

/**
 * Construct a DeselectableTreeView.
 * @param parent Parent widget forwarded to QTreeView.
 */

/**
 * Default destructor.
 */

/**
 * Emitted after the view clears its selection in response to a qualifying
 * click on empty space or on an already-selected item.
 */

/**
 * Record whether the item under the press position was selected.
 * @param event Mouse press event containing the press position.
 */

/**
 * Clear selection and emit emptyClicked() when a qualifying single-click
 * releases over empty space or over a selected item; otherwise, handle the
 * release normally.
 * @param event Mouse release event containing the release position.
 */

/**
 * Mark that a double-click occurred and handle the double-click normally.
 * @param event Mouse double-click event.
 */
class DeselectableTreeView : public QTreeView {
  Q_OBJECT

public:
  /**
   * @brief DeselectableTreeView standard constructor
   * @param parent
   */
  DeselectableTreeView(QWidget *parent) : QTreeView(parent) {}
  /**
   * @brief ~DeselectableTreeView standard destructor
   */
  ~DeselectableTreeView() override = default;

signals:
  /**
   * @brief emptyClicked event
   */
  void emptyClicked();

private:
  bool doubleClickHappened = false;
  bool clickSelected = false;

  /**
   * @brief Whether @p pos is on the arrow in front of @p index, for a style
   *        that opens and closes a folder at the release: the last
   *        indentation step before the name of a row that has children.
   * @param index The row under @p pos.
   * @param pos A point in the viewport.
   * @return true when a click there is the arrow's.
   */
  auto isOnArrow(const QModelIndex &index, const QPoint &pos) const -> bool {
    if (!index.isValid() || !model()->hasChildren(index)) {
      return false;
    }
    const QRect name = visualRect(index);
    return isRightToLeft() ? pos.x() > name.right() &&
                                 pos.x() <= name.right() + indentation()
                           : pos.x() < name.left() &&
                                 pos.x() >= name.left() - indentation();
  }

  /**
   * @brief mousePressEvent registers if the field was pre-selected
   *
   * A press on the arrow in front of a folder does not count: indexAt()
   * names the row there too, but QTreeView takes the click for the arrow
   * alone, opens or closes the folder and selects nothing. Counted as a
   * click on the selected row, it deselected the folder, and Users then
   * went by the whole store.
   * @param event
   */
  void mousePressEvent(QMouseEvent *event) override {
    const QModelIndex pressed = indexAt(event->pos());
    const bool wasExpanded = isExpanded(pressed);
    const bool togglesAtRelease =
        style()->styleHint(QStyle::SH_ListViewExpand_SelectMouseType, nullptr,
                           this) == QEvent::MouseButtonRelease;
    clickSelected = selectionModel()->isSelected(pressed);
    QTreeView::mousePressEvent(event);
    if (isExpanded(pressed) != wasExpanded ||
        (togglesAtRelease && isOnArrow(pressed, event->pos()))) {
      clickSelected = false;
    }
  }

  /**
   * @brief mouseReleaseEvent now deselects on click on empty space
   * @param event
   */
  void mouseReleaseEvent(QMouseEvent *event) override {
    doubleClickHappened = false;
    // The timer is to distinguish between single and double click
    QTime dieTime = QTime::currentTime().addMSecs(200);
    while (QTime::currentTime() < dieTime)
      QCoreApplication::processEvents(QEventLoop::AllEvents, 100);
    // could this be done nicer?
    if (!doubleClickHappened && clickSelected) {
      QModelIndex item = indexAt(event->pos());
      bool selected = selectionModel()->isSelected(indexAt(event->pos()));
      if ((item.row() == -1 && item.column() == -1) || selected) {
        clearSelection();
        const QModelIndex index;
        selectionModel()->setCurrentIndex(index, QItemSelectionModel::Select);
        emit emptyClicked();
      } else {
        QTreeView::mouseReleaseEvent(event);
      }
    } else {
      QTreeView::mouseReleaseEvent(event);
    }
    clickSelected = false;
  }

  /**
   * @brief mouseDoubleClickEvent
   * @param event
   */
  void mouseDoubleClickEvent(QMouseEvent *event) override {
    doubleClickHappened = true;
    QTreeView::mouseDoubleClickEvent(event);
  }
};

#endif // SRC_DESELECTABLETREEVIEW_H_
