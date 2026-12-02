// SPDX-FileCopyrightText: 2011 Morgan Leborgne
// SPDX-FileCopyrightText: 2015 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
/**
 * @file
 * @brief Spinner widget that shows the application is busy.
 */
#ifndef SRC_QPROGRESSINDICATOR_H_
#define SRC_QPROGRESSINDICATOR_H_

#include <QColor>
#include <QWidget>

/**
 * @class QProgressIndicator
 * @ingroup ui
 * @brief Indeterminate progress indicator: twelve fading capsules that turn
 * while the application is busy.
 *
 * The widget is square. By default it draws nothing while it does not
 * animate, but it stays shown and keeps its place in the layout. It draws in
 * the palette's window text colour unless setColor() gave it a valid colour
 * of its own, so it follows a light or dark theme.
 *
 * Written by Morgan Leborgne (MIT licence) and maintained here since 2015.
 */
class QProgressIndicator : public QWidget {
  Q_OBJECT

public:
  /**
   * @brief Create a stopped indicator with a fixed size policy that never
   * takes keyboard focus.
   * @param parent Widget the indicator is placed in.
   */
  explicit QProgressIndicator(QWidget *parent = nullptr);

  /**
   * @brief Delay between animation steps.
   * @return Milliseconds between two steps; 40 by default.
   * @sa setAnimationDelay
   */
  [[nodiscard]] auto animationDelay() const -> int { return m_delay; }

  /**
   * @brief Whether the indicator is animating.
   * @return true while the animation timer runs.
   * @sa startAnimation stopAnimation
   */
  [[nodiscard]] auto isAnimated() const -> bool;

  /**
   * @brief Whether the indicator is drawn while it does not animate.
   * @return true if it is drawn when stopped; false by default.
   * @sa setDisplayedWhenStopped
   */
  [[nodiscard]] auto isDisplayedWhenStopped() const -> bool;

  /**
   * @brief Colour set with setColor().
   * @return The colour; invalid while the palette colour is in use.
   * @sa setColor
   */
  [[nodiscard]] auto color() const -> const QColor & { return m_color; }

  /**
   * @brief Preferred size of the indicator.
   * @return 20 by 20 pixels.
   */
  [[nodiscard]] auto sizeHint() const -> QSize override;

  /**
   * @brief Keep the indicator square.
   * @param w Width on offer.
   * @return The same value as the height.
   */
  [[nodiscard]] auto heightForWidth(int w) const -> int override;

public slots:
  /**
   * @brief Start the spin animation from its first position.
   * @sa stopAnimation isAnimated
   */
  void startAnimation();

  /**
   * @brief Stop the spin animation.
   * @sa startAnimation isAnimated
   */
  void stopAnimation();

  /**
   * @brief Set the delay between animation steps.
   *
   * A value above 40 slows the animation, a smaller one speeds it up. A
   * running animation goes on with the new delay.
   *
   * @param delay Delay in milliseconds.
   * @sa animationDelay
   */
  void setAnimationDelay(int delay);

  /**
   * @brief Set whether the indicator is drawn while it does not animate.
   * @param state true to draw it when stopped, false to draw nothing then.
   * @sa isDisplayedWhenStopped
   */
  void setDisplayedWhenStopped(bool state);

  /**
   * @brief Set the colour the indicator is drawn in.
   * @param color The colour to use. An invalid QColor goes back to the
   * palette's window text colour.
   * @sa color
   */
  void setColor(const QColor &color);

protected:
  /**
   * @brief Turn the indicator one step (30 degrees) and repaint.
   * @param event Timer event; not used.
   */
  void timerEvent(QTimerEvent *event) override;

  /**
   * @brief Draw the twelve capsules, the newest opaque and the rest fading.
   * @param event Paint event; not used.
   */
  void paintEvent(QPaintEvent *event) override;

private:
  /** @brief Rotation of the first capsule, in degrees. */
  int m_angle{0};
  /** @brief Id of the animation timer, or -1 while stopped. */
  int m_timerId{-1};
  /** @brief Milliseconds between two animation steps. */
  int m_delay{40};
  /** @brief Whether the indicator is drawn while it does not animate. */
  bool m_displayedWhenStopped{false};
  /** @brief Colour from setColor(); invalid means the palette colour. */
  QColor m_color;
};

#endif // SRC_QPROGRESSINDICATOR_H_
