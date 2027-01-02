// SPDX-FileCopyrightText: 2027 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements StrayClickGuard as an event filter on the application.
 */
#include "strayclickguard.h"
#include <QAbstractItemView>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDragLeaveEvent>
#include <QEvent>
#include <QGuiApplication>
#include <QMouseEvent>
#include <QPointingDevice>
#include <QStyleHints>
#include <QTimer>

StrayClickGuard::StrayClickGuard(QAbstractItemView *view)
    : QObject(view), m_view(view), m_viewport(view->viewport()) {
  Record &all = record();
  if (all.guards++ == 0) {
    all.clock.start();
  }
  // On the application, not on the viewport: where the press before went
  // is half of every rule.
  QCoreApplication::instance()->installEventFilter(this);
}

StrayClickGuard::~StrayClickGuard() {
  Record &all = record();
  if (--all.guards == 0) {
    all = Record{};
  }
}

auto StrayClickGuard::record() -> Record & {
  // One for all guards. A filter on the application that drops an event
  // keeps it from the filters installed before it, so a guard with a
  // record of its own would miss each press another guard dropped.
  static Record all;
  return all;
}

void StrayClickGuard::settle() {
  m_settledAfter = record().last.serial;
  // What called this may keep the application busy for longer than the
  // interval, with a press waiting: count from when it is free again.
  m_waiting = true;
  QTimer::singleShot(0, this, [this]() {
    m_waiting = false;
    m_settled.start();
  });
}

void StrayClickGuard::notePress(QWidget *receiver, const QMouseEvent *event) {
  Record &all = record();
  // The same press again: each guard notes it, a widget that ignores a
  // press hands it to its parent, and a press that closes a popup is sent
  // once more to what lay under the popup. All keep the time stamp and the
  // position, and no release comes in between.
  const QPointF moved = event->globalPosition() - all.last.at;
  const bool again = all.last.valid && !all.released &&
                     event->button() == all.last.button &&
                     event->timestamp() == all.last.stamp &&
                     qAbs(moved.x()) < 1 && qAbs(moved.y()) < 1;
  if (!again) {
    all.before = all.last;
    all.last = Press{};
    all.last.valid = true;
    all.last.serial = all.before.serial + 1;
    all.last.stamp = event->timestamp();
    all.last.seen = all.clock.elapsed();
    all.last.at = event->globalPosition();
    all.last.button = event->button();
    all.released = false;
  }
  if (receiver->rect().contains(event->position().toPoint())) {
    all.last.inside = true;
  }
  if (receiver == m_viewport) {
    all.last.view = m_viewport;
    all.last.row = m_view->indexAt(event->position().toPoint());
  }
}

auto StrayClickGuard::stray(const QMouseEvent *event) const -> bool {
  Record &all = record();
  Press &now = all.last;
  const Press &before = all.before;
  const QStyleHints *hints = QGuiApplication::styleHints();
  const int interval = hints->mouseDoubleClickInterval();
  // Rule 5: what lies here came up less than an interval ago.
  now.early =
      m_waiting || (m_settled.isValid() && m_settled.elapsed() < interval);
  now.chained = false;
  if (!before.valid) {
    return now.early;
  }
  const bool mine = before.view == m_viewport;
  // The press before began on something else.
  const bool elsewhere = mine ? before.chained : before.inside;
  const bool second = event->type() == QEvent::MouseButtonDblClick;
  // By when the presses were made. One that waited in the queue while the
  // application was busy is handled late, and is no later for that.
  const bool stamped = now.stamp != 0 && before.stamp != 0;
  const qint64 since = stamped ? static_cast<qint64>(now.stamp) -
                                     static_cast<qint64>(before.stamp)
                               : now.seen - before.seen;
  const bool soon = since >= 0 && since < interval;
  // A finger is no mouse: Qt allows a tap more room than a click.
  int distance = hints->mouseDoubleClickDistance();
  if (event->pointingDevice()->type() ==
      QInputDevice::DeviceType::TouchScreen) {
    distance = qMax(distance, hints->touchDoubleTapDistance());
  }
  const QPointF moved = now.at - before.at;
  const bool near = qAbs(moved.x()) <= distance && qAbs(moved.y()) <= distance;
  if (second && elsewhere) {
    // Rule 1: Qt has measured.
    now.chained = true;
  } else if (soon && m_settledAfter == before.serial) {
    // Rule 4: the second was on its way when the rows changed.
    now.chained = true;
  } else if (soon && near) {
    // Rules 2 and 3. The row at the spot of the press before, not at this
    // one: the two may lie on either side of the line between two rows.
    now.chained =
        elsewhere ||
        (mine &&
         before.row !=
             m_view->indexAt(m_viewport->mapFromGlobal(before.at).toPoint()));
  }
  // The rest of a double-click whose first press rule 5 named.
  return now.chained || now.early || (second && mine && before.early);
}

auto StrayClickGuard::takePress(const QMouseEvent *event) -> bool {
  Record &all = record();
  // A further button during a gesture shares that gesture's fate, also for
  // the press that follows. Not by the buttons alone: an event may name one
  // as held that is not.
  const bool further = m_gesture >= 0 && m_gesture == all.before.serial &&
                       event->buttons() != event->button();
  m_gesture = all.last.serial;
  if (further) {
    all.last.chained = all.before.chained;
    all.last.early = all.before.early;
    return m_taken;
  }
  const bool named = stray(event);
  // A disabled view takes no press; that alone makes nothing a stray.
  m_taken = m_viewport->isEnabled() && !named;
  m_pressTaken = m_taken;
  return m_taken;
}

auto StrayClickGuard::taken() const -> bool {
  // Another press since, on whatever widget: the release of what this view
  // took went to something else, such as a menu that the press opened.
  return m_taken && m_gesture == record().last.serial;
}

void StrayClickGuard::endGesture() {
  // The view waits for the release: it is in its dragging or selecting
  // state, in which it takes no press. A release sent in its place would
  // count as a click, or as a click beside the rows. A drag that leaves the
  // view ends that state and does nothing else.
  QDragLeaveEvent leave;
  QCoreApplication::sendEvent(m_viewport, &leave);
}

auto StrayClickGuard::eventFilter(QObject *watched, QEvent *event) -> bool {
  const QEvent::Type type = event->type();
  const bool press =
      type == QEvent::MouseButtonPress || type == QEvent::MouseButtonDblClick;
  if (press && watched->isWidgetType()) {
    notePress(static_cast<QWidget *>(watched),
              static_cast<const QMouseEvent *>(event));
  } else if (type == QEvent::MouseButtonRelease && watched->isWidgetType()) {
    record().released = true;
  }
  if (watched != m_viewport) {
    return false;
  }
  // A disabled view ignores mouse input itself; only the state is kept.
  bool drop = false;
  switch (type) {
  case QEvent::Hide:
    // The release will not come, or comes for rows no longer shown, and so
    // does the menu of a right-click.
    if (taken()) {
      endGesture();
    }
    m_gesture = -1;
    m_pressTaken = false;
    break;
  case QEvent::MouseButtonPress:
  case QEvent::MouseButtonDblClick:
    drop = !takePress(static_cast<const QMouseEvent *>(event));
    break;
  case QEvent::MouseMove:
    drop = !taken() &&
           static_cast<const QMouseEvent *>(event)->buttons() != Qt::NoButton;
    break;
  case QEvent::MouseButtonRelease:
    drop = !taken();
    if (static_cast<const QMouseEvent *>(event)->buttons() == Qt::NoButton) {
      m_gesture = -1;
    }
    break;
  case QEvent::ContextMenu:
    // The menu of a right-click the view did not take: on some platforms
    // it comes with the release, long after the press.
    drop = !m_pressTaken &&
           static_cast<const QContextMenuEvent *>(event)->reason() ==
               QContextMenuEvent::Mouse;
    break;
  default:
    break;
  }
  if (!drop || !m_viewport->isEnabled()) {
    return false;
  }
  event->accept();
  return true;
}
