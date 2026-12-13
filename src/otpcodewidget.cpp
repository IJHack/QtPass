// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file
 * @brief Implements OtpCodeWidget: builds the code label, copy button and
 * countdown, paints the countdown, and owns the one-second refresh timer.
 *
 * @see otpcodewidget.h
 */

#include "otpcodewidget.h"
#include "qpushbuttonwithclipboard.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QPainter>
#include <QPainterPath>
#include <QProgressBar>
#include <QStyle>
#include <QTimer>
#include <QtMath>
#include <algorithm>
#include <utility>

namespace {

/// Refresh cadence: the countdown is shown in whole seconds.
constexpr int kRefreshIntervalMs = 1000;
/// Matches the action-button visual height used elsewhere in the field rows.
constexpr int kCountdownHeight = 18;
/// Length of the bar: more than a pixel a second for the usual 30-second step.
constexpr int kBarLength = 40;
/// Thickness of the bar; its ends are half circles.
constexpr int kBarThickness = 8;
/// The least the bar shows while seconds remain, so it is never empty then.
constexpr int kMinimumFill = 3;
/// Space between the bar and the number.
constexpr int kNumberGap = 4;
/// Space after the number: the frame of the row leaves 2 pixels at that end,
/// fine for a button and too tight for a digit.
constexpr int kEndGap = 3;
/// Opacity of the window text colour in the part of the bar that is used up.
constexpr float kTrackAlpha = 0.2F;

/**
 * @brief How far two colours are apart in any one of red, green and blue:
 *        what makes a filled area stand out, by hue as well as brightness.
 * @param first One colour.
 * @param second The other colour.
 * @return The largest difference of a channel, 0..255.
 */
auto colourGap(const QColor &first, const QColor &second) -> int {
  return std::max({qAbs(first.red() - second.red()),
                   qAbs(first.green() - second.green()),
                   qAbs(first.blue() - second.blue())});
}

/**
 * @brief The colour the bar is filled with: Accent, or Highlight where that
 *        stands out more from the window.
 *
 * Accent is what the styles of Windows 11, macOS and KDE fill a progress bar
 * with. A palette that was built by hand, as for a custom dark theme, has
 * Qt's default there, a shade of Base that hardly shows on the window:
 * then Highlight is the colour to use.
 * @param palette The palette of the countdown.
 * @param group The colour group to read.
 * @return The fill colour.
 */
auto fillColour(const QPalette &palette, QPalette::ColorGroup group) -> QColor {
  const QColor window = palette.color(group, QPalette::Window);
  const QColor accent = palette.color(group, QPalette::Accent);
  const QColor highlight = palette.color(group, QPalette::Highlight);
  return colourGap(accent, window) >= colourGap(highlight, window) ? accent
                                                                   : highlight;
}

/**
 * @brief Countdown of an OTP code: a bar that gets shorter, with the seconds
 *        left beside it.
 *
 * It is a QProgressBar for the range, the value, the text and the
 * accessibility interface, but it paints itself. Every style lays a progress
 * bar out in its own way, and at this size that gave a number without a bar
 * (Windows 11 with Qt 6.8), a bar without a number (macOS) and a stub of a
 * bar (Breeze). Painted here it is the same everywhere, and the number is
 * on the window background, so it reads whatever the accent colour is.
 *
 * The colours come from the palette when it paints, so a change between a
 * light and a dark theme shows on the next repaint. There is no Q_OBJECT
 * macro on purpose: the class adds no signal, slot or property, and so it
 * stays a QProgressBar by name for findChild(), style sheets and tests.
 * Text visibility, alignment and orientation of the base class have no
 * effect.
 */
class CountdownBar : public QProgressBar {
public:
  /**
   * @brief Create a countdown that keeps the size it asks for.
   * @param parent Parent widget.
   */
  explicit CountdownBar(QWidget *parent) : QProgressBar(parent) {
    // As high as the row, like the code label beside it, so the two centre
    // their text in the same height.
    setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Minimum);
    // The layout places the widget, not what the style says a progress bar
    // covers: QMacStyle takes 1 pixel off the top and 3 off the bottom.
    setAttribute(Qt::WA_LayoutUsesWidgetRect);
  }

  /**
   * @brief The bar, the gap, room for the longest number of the range and
   *        the gap after it.
   * @return The size in logical pixels; never lower than the font.
   */
  [[nodiscard]] auto sizeHint() const -> QSize override {
    ensurePolished();
    return {kBarLength + kNumberGap + numberWidth() + kEndGap,
            qMax(kCountdownHeight, fontMetrics().height())};
  }

  /**
   * @brief The countdown does not get smaller than its size hint.
   * @return sizeHint().
   */
  [[nodiscard]] auto minimumSizeHint() const -> QSize override {
    return sizeHint();
  }

protected:
  /**
   * @brief Paint the bar and the number; the style is not asked.
   * @param event Paint event; not used.
   */
  void paintEvent(QPaintEvent *event) override {
    Q_UNUSED(event)
    // The window that shows the code is seldom the active one, because the
    // code is typed somewhere else. Windows gives an inactive window an
    // accent in the window colour, so the active colours are asked by name.
    const QPalette colours = palette();
    const QPalette::ColorGroup group =
        isEnabled() ? QPalette::Active : QPalette::Disabled;
    const QColor ink = colours.color(group, QPalette::WindowText);
    QColor track = ink;
    track.setAlphaF(kTrackAlpha);

    // Laid out left to right, then mirrored for a right-to-left layout.
    const QRect bar = QStyle::visualRect(
        layoutDirection(), rect(),
        QRect(0, (height() - kBarThickness) / 2, kBarLength, kBarThickness));
    const QRect number = QStyle::visualRect(
        layoutDirection(), rect(),
        QRect(kBarLength + kNumberGap, 0, numberWidth(), height()));

    const int span = maximum() - minimum();
    const qreal left =
        span > 0
            ? qBound(0.0, static_cast<qreal>(value() - minimum()) / span, 1.0)
            : 0.0;

    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    // Edges on whole device pixels, so they are sharp. The widget itself can
    // start on a fraction of one at 125 % and 150 %, so the rounding is done
    // where it lands on the device, not in widget coordinates.
    const QTransform toDevice = painter.deviceTransform();
    const QTransform fromDevice = toDevice.inverted();
    const auto snapped = [&toDevice, &fromDevice](const QPointF &point) {
      const QPointF device = toDevice.map(point);
      return fromDevice.map(QPointF(qRound(device.x()), qRound(device.y())));
    };
    const QRectF pillRect(
        snapped(QPointF(bar.topLeft())),
        snapped(QPointF(bar.x() + bar.width(), bar.y() + bar.height())));
    qreal fillWidth = pillRect.width() * left;
    if (left > 0) {
      fillWidth = qMax(fillWidth, static_cast<qreal>(kMinimumFill));
    }
    // The fill starts where reading starts and shrinks towards that side.
    QRectF filled(pillRect);
    if (layoutDirection() == Qt::RightToLeft) {
      filled.setLeft(snapped(QPointF(pillRect.right() - fillWidth, 0)).x());
    } else {
      filled.setRight(snapped(QPointF(pillRect.left() + fillWidth, 0)).x());
    }

    QPainterPath pill;
    pill.addRoundedRect(pillRect, pillRect.height() / 2.0,
                        pillRect.height() / 2.0);
    painter.fillPath(pill, track);
    QPainterPath filledPart;
    filledPart.addRect(filled);
    painter.fillPath(pill.intersected(filledPart), fillColour(colours, group));

    // Against the right edge in both layout directions, so the last digit
    // does not move when the number gets a digit shorter. Not clipped to
    // its slot: a digit wider than measured runs into the gap, not off.
    painter.setPen(ink);
    painter.drawText(number,
                     Qt::AlignRight | Qt::AlignAbsolute | Qt::AlignVCenter |
                         Qt::TextDontClip,
                     text());
  }

private:
  /**
   * @brief Room the number needs at its longest.
   *
   * As many digits as the maximum has, each as wide as the widest digit of
   * the font, so the bar does not move when a digit changes. Measured in
   * fractions and rounded up once: digits are seldom a whole number of
   * pixels wide, and a slot rounded per digit cut off part of the first one.
   * @return The width in logical pixels.
   */
  [[nodiscard]] auto numberWidth() const -> int {
    const QFontMetricsF metrics(font());
    qreal widest = 0;
    for (int digit = 0; digit <= 9; ++digit) {
      widest =
          qMax(widest, metrics.horizontalAdvance(locale().toString(digit)));
    }
    return qCeil(widest *
                 static_cast<qreal>(QString::number(maximum()).size()));
  }
};

} // namespace

OtpCodeWidget::OtpCodeWidget(Totp::Settings settings, bool withCopyButton,
                             bool monospace, QWidget *parent)
    : QWidget(parent), m_settings(std::move(settings)) {
  // Same borderless look as the action buttons PasswordDisplayPanel builds.
  const QString buttonStyle =
      "QPushButton { border-style: none; background: transparent; padding: 0; "
      "margin: 0; icon-size: 16px; color: inherit; }";

  auto *layout = new QHBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(4);

  if (withCopyButton) {
    m_copyButton = new QPushButtonWithClipboard(QString(), this);
    m_copyButton->setStyleSheet(buttonStyle);
    connect(m_copyButton, &QPushButtonWithClipboard::textClicked, this,
            &OtpCodeWidget::copyRequested);
    layout->addWidget(m_copyButton);
  }

  m_codeLabel = new QLabel(this);
  m_codeLabel->setObjectName(QStringLiteral("OTP code"));
  // Not selectable: the label's own Copy and the X11 selection put the code
  // out without the secret hint or the autoclear, and past "never copy".
  // The copy button copies it the tracked way.
  m_codeLabel->setTextInteractionFlags(Qt::NoTextInteraction);
  if (monospace) {
    m_codeLabel->setStyleSheet("QLabel { font-family: monospace; }");
  }
  layout->addWidget(m_codeLabel);
  layout->addStretch();

  m_progress = new CountdownBar(this);
  m_progress->setObjectName(QStringLiteral("otpCountdown"));
  m_progress->setRange(0, static_cast<int>(m_settings.step));
  // Number-only format: no translatable string, and no unit to mistranslate.
  m_progress->setFormat(QStringLiteral("%v"));
  // The same words name the bar for a screen reader, which reads the seconds
  // as its value: the icon-only buttons of the row are named the same way.
  const QString purpose = tr("Seconds until the OTP code changes");
  m_progress->setToolTip(purpose);
  m_progress->setAccessibleName(purpose);
  layout->addWidget(m_progress);

  // The timer is a child of this widget: deleting the row stops it, so a
  // queued timeout can never reach a destroyed label.
  auto *timer = new QTimer(this);
  timer->setInterval(kRefreshIntervalMs);
  connect(timer, &QTimer::timeout, this,
          [this]() { refresh(Totp::currentUnixTime()); });
  timer->start();

  refresh(Totp::currentUnixTime());
}

void OtpCodeWidget::refresh(quint64 unixTime) {
  const quint64 counter = Totp::counter(m_settings, unixTime);
  if (!m_hasCode || counter != m_counter) {
    m_counter = counter;
    m_hasCode = true;
    m_code = Totp::generate(m_settings, unixTime);
    m_codeLabel->setText(m_code);
    if (m_copyButton != nullptr) {
      m_copyButton->setTextToCopy(m_code);
    }
  }

  m_secondsRemaining = Totp::secondsRemaining(m_settings, unixTime);
  m_progress->setValue(static_cast<int>(m_secondsRemaining));
}

auto OtpCodeWidget::code() const -> QString { return m_code; }

auto OtpCodeWidget::secondsRemaining() const -> uint {
  return m_secondsRemaining;
}
