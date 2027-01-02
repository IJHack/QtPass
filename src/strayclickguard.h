// SPDX-FileCopyrightText: 2027 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief StrayClickGuard: keeps a view from taking mouse input the user
 *        aimed at what was in its place a moment ago.
 */
#ifndef SRC_STRAYCLICKGUARD_H_
#define SRC_STRAYCLICKGUARD_H_

#include <QElapsedTimer>
#include <QObject>
#include <QPersistentModelIndex>
#include <QPointF>
#include <QPointer>
#include <QWidget>

class QAbstractItemView;
class QMouseEvent;

/**
 * @class StrayClickGuard
 * @ingroup ui
 * @brief Drops mouse input on a view that was meant for what lay there
 *        before.
 *
 * The store tree and the content search results take each other's place.
 * A click on a result shows the tree where the results were, so the second
 * click of a double-click (or a third) lands on whatever tree row lies
 * under the pointer: another entry, which was then shown, copied, opened
 * for editing or dragged. The same holds for anything else that lies over
 * the view and goes away on a click: the list of the profile selector, a
 * menu, a dialog and its buttons. And for the view's own rows, when other
 * ones come up under the pointer between two clicks.
 *
 * The guards see every button press in the application and share one
 * record of them, so each knows where the press before the one at hand
 * went, also when another guard dropped it. "Began on something else"
 * below says of that press: it went to a widget that lay at that spot and
 * is not this view, or it was itself dropped for one of the first four
 * reasons. The view takes no press that is:
 * -# what Qt hands on as the second press of a double-click
 *    (QEvent::MouseButtonDblClick), when the first began on something
 *    else. Qt has measured time and distance itself;
 * -# within one double-click interval of the press before it, at the same
 *    spot, when that press began on something else: a third click, or the
 *    second when the first went to another window (a list, a menu, a
 *    dialog), which Qt does not call a double-click;
 * -# within one double-click interval of the press before it, at the same
 *    spot, when that one was on this view and another row lies now where
 *    it was made (the store was listed again, a filter was applied, the
 *    view scrolled);
 * -# within one double-click interval of the press before it, wherever
 *    that was, when settle() was called in between: what lies under the
 *    pointer changed between the two;
 * -# handled within one double-click interval after settle(): what lies
 *    there came up too short a time ago to have been aimed at. The
 *    interval runs from when the application is next free to handle
 *    input, so a press that waited while it was busy after settle() is
 *    not taken for a later one. The second press of a double-click whose
 *    first was dropped for this is dropped with it, and nothing after
 *    that.
 *
 * Rules 2 to 4 go by the time stamps of the events, not by when they are
 * handled, so where the platform stamps a press when it is made, one that
 * waited while the application was busy is still judged by that. Rule 5
 * goes by the clock.
 *
 * What follows a press the view did not take is dropped too: a move with
 * the button held (it would start a drag or a drag-selection from a press
 * made long before), the release (it would count as a click on the row
 * pressed last) and the menu of a right-click. A press the view did not
 * take includes one that came while the view was disabled; that one does
 * not make the press after it a stray one. A press the view took and never
 * saw the release of is ended when the view is hidden, and forgotten when
 * the next press goes to another widget. A further button pressed during a
 * gesture on the view shares that gesture's fate.
 *
 * A press that a popup gets only to be closed by it, outside the popup, is
 * not one that "began on something else": nothing lay over that spot.
 */
class StrayClickGuard : public QObject {
  Q_OBJECT

public:
  /**
   * @brief Guard a view.
   * @param view The view; it owns the guard.
   */
  explicit StrayClickGuard(QAbstractItemView *view);
  /** @brief Forget the shared record of presses with the last guard. */
  ~StrayClickGuard() override;
  Q_DISABLE_COPY_MOVE(StrayClickGuard)

  /**
   * @brief Tell the guard that what lies under the pointer has just
   *        changed at a moment the user did not pick with a click on this
   *        view: the view took another's place, shows other rows, or
   *        something that lay over it went away by itself. Not tied to the
   *        view being shown: the window coming up is no such change.
   */
  void settle();

protected:
  /**
   * @brief Note every button press in the application, and drop the
   *        viewport's mouse events the rules above name.
   * @param watched The object the event is for.
   * @param event The event.
   * @return true for an event that is dropped.
   */
  auto eventFilter(QObject *watched, QEvent *event) -> bool override;

private:
  /** @brief A button press, as far as the rules need it. */
  struct Press {
    bool valid = false; ///< Whether a press was seen at all.
    qint64 serial = 0;  ///< Its number in the record, from 1.
    quint64 stamp = 0;  ///< The event's time stamp in ms; 0 for none.
    qint64 seen = 0;    ///< Record::clock when it was first delivered, ms.
    QPointF at;         ///< Where, in global coordinates.
    Qt::MouseButton button = Qt::NoButton; ///< Which button.
    /// Whether a widget it was delivered to lies at that spot. Not so for
    /// a press outside a popup, which the popup gets to be closed by.
    bool inside = false;
    /// The guarded viewport it reached, if any.
    QPointer<QWidget> view;
    /// The row of that view under it, when it reached one.
    QPersistentModelIndex row;
    /// Whether rules 1 to 4 named it: part of what began on something
    /// else, which the press after it may be too.
    bool chained = false;
    /// Whether rule 5 named it: it came too soon after settle().
    bool early = false;
  };
  /** @brief What all guards know of the presses in the application. */
  struct Record {
    Press last;          ///< The press noted last, anywhere.
    Press before;        ///< The one before it.
    QElapsedTimer clock; ///< Runs from the first guard; for Press::seen.
    /// A button was released since the last press was noted: the next
    /// press is a new one, whatever its time stamp.
    bool released = false;
    int guards = 0; ///< How many guards there are.
  };

  /**
   * @brief The record the guards share.
   * @return It.
   */
  [[nodiscard]] static auto record() -> Record &;
  /**
   * @brief Note a press delivered to a widget. One press is delivered more
   *        than once: to each parent when a widget ignores it, and again
   *        to what is under a popup that it closed.
   * @param receiver The widget.
   * @param event The press, or the second press of a double-click.
   */
  void notePress(QWidget *receiver, const QMouseEvent *event);
  /**
   * @brief Judge the press noted last, which is the one at hand and is for
   *        this view, and mark it (Press::chained, Press::early).
   * @param event That press.
   * @return true for a press the rules in the class description name.
   */
  [[nodiscard]] auto stray(const QMouseEvent *event) const -> bool;
  /**
   * @brief Decide whether the view takes a button press, and remember it
   *        for the moves and the release that follow.
   * @param event The press, or the second press of a double-click.
   * @return true when the view takes it.
   */
  auto takePress(const QMouseEvent *event) -> bool;
  /**
   * @brief Whether the gesture in progress is one the view took. Not so
   *        when another press was noted since, by any guard: a guard does
   *        not see the events that a guard made after it drops.
   * @return true for a gesture of which the view gets the moves and the
   *         release.
   */
  [[nodiscard]] auto taken() const -> bool;
  /**
   * @brief End a gesture the view began and will not see the release of,
   *        so it does not wait for that release for ever.
   */
  void endGesture();

  QAbstractItemView *m_view; ///< The view, which owns this guard.
  QWidget *m_viewport;       ///< Its viewport, which gets the mouse events.
  /// Runs from when the application was back in its event loop after
  /// settle(); invalid before the first.
  QElapsedTimer m_settled;
  /// settle() was called and the application has not been back in its
  /// event loop since: it may be busy for longer than the interval.
  bool m_waiting = false;
  /// Press::serial of the press noted last when settle() was called; -1
  /// before the first call.
  qint64 m_settledAfter = -1;
  /// Press::serial of the last press of the gesture in progress on this
  /// view, taken or not; -1 for none. It ends with the release of the
  /// last button and when the view is hidden, and is over when another
  /// press was noted since.
  qint64 m_gesture = -1;
  /// The view took the press that began that gesture; says nothing
  /// without one. See taken().
  bool m_taken = false;
  /// The view took the last press that began a gesture on it: only then is
  /// the menu of a right-click one for its rows.
  bool m_pressTaken = true;
};

#endif // SRC_STRAYCLICKGUARD_H_
