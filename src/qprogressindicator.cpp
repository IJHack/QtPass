// SPDX-FileCopyrightText: 2011 Morgan Leborgne
// SPDX-FileCopyrightText: 2015 Anne Jan Brouwer
// SPDX-License-Identifier: MIT
/**
 * @file
 * @brief Implements QProgressIndicator: the animation timer and the painting.
 */
#include "qprogressindicator.h"
#include <QPainter>

QProgressIndicator::QProgressIndicator(QWidget *parent) : QWidget(parent) {
  setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
  setFocusPolicy(Qt::NoFocus);
}

auto QProgressIndicator::isAnimated() const -> bool { return m_timerId != -1; }

void QProgressIndicator::setDisplayedWhenStopped(bool state) {
  m_displayedWhenStopped = state;

  update();
}

auto QProgressIndicator::isDisplayedWhenStopped() const -> bool {
  return m_displayedWhenStopped;
}

void QProgressIndicator::startAnimation() {
  m_angle = 0;

  if (m_timerId == -1) {
    m_timerId = startTimer(m_delay);
  }
}

void QProgressIndicator::stopAnimation() {
  if (m_timerId != -1) {
    killTimer(m_timerId);
  }

  m_timerId = -1;

  update();
}

void QProgressIndicator::setAnimationDelay(int delay) {
  if (m_timerId != -1) {
    killTimer(m_timerId);
  }

  m_delay = delay;

  if (m_timerId != -1) {
    m_timerId = startTimer(m_delay);
  }
}

void QProgressIndicator::setColor(const QColor &color) {
  m_color = color;

  update();
}

auto QProgressIndicator::sizeHint() const -> QSize { return {20, 20}; }

auto QProgressIndicator::heightForWidth(int w) const -> int { return w; }

void QProgressIndicator::timerEvent(QTimerEvent * /*event*/) {
  m_angle = (m_angle + 30) % 360;

  update();
}

void QProgressIndicator::paintEvent(QPaintEvent * /*event*/) {
  if (!m_displayedWhenStopped && !isAnimated()) {
    return;
  }

  int width = qMin(this->width(), this->height());

  QPainter p(this);
  p.setRenderHint(QPainter::Antialiasing);

  auto outerRadius = static_cast<int>((width - 1) * 0.5);
  auto innerRadius = static_cast<int>((width - 1) * 0.5 * 0.38);

  int capsuleHeight = outerRadius - innerRadius;
  int capsuleWidth = (width > 32) ? static_cast<int>(capsuleHeight * 0.23)
                                  : static_cast<int>(capsuleHeight * 0.35);
  int capsuleRadius = capsuleWidth / 2;

  for (int i = 0; i < 12; ++i) {
    QColor color = m_color.isValid() ? m_color : palette().windowText().color();
    color.setAlphaF(1.0F - (static_cast<float>(i) / 12.0F));
    p.setPen(Qt::NoPen);
    p.setBrush(color);
    p.save();
    p.translate(rect().center());
    // Whole degrees, as the int conversion of the float sum gave.
    p.rotate(m_angle - i * 30);
    p.drawRoundedRect(static_cast<int>(-capsuleWidth * 0.5),
                      -(innerRadius + capsuleHeight), capsuleWidth,
                      capsuleHeight, capsuleRadius, capsuleRadius);
    p.restore();
  }
}
