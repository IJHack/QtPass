// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements ThemedIcon: an icon engine that recolours a bundled
 *        SVG with a palette colour at paint time.
 */
#include "themedicon.h"

#include "signalcolor.h"

#include <QGuiApplication>
#include <QIconEngine>
#include <QImage>
#include <QPainter>
#include <QPalette>
#include <QPixmap>

namespace {

/// Opacity of the signal ink on a disabled control; the palette has no
/// disabled variant of a colour it does not know.
constexpr float kDisabledSignalAlpha = 0.4F;

/**
 * @brief Draws one bundled SVG in a colour chosen when it is painted.
 *
 * The shape comes from Qt's own SVG icon engine; only its alpha is kept and
 * filled with the ink. Nothing is cached here, so a palette change shows on
 * the next repaint. Qt's SVG engine caches the rendered shapes.
 */
class PaletteIconEngine : public QIconEngine {
public:
  /**
   * @brief Create an engine for a resource.
   * @param resource Resource path of the SVG, for example
   *        ":/icons/view.svg".
   * @param ink The colour to draw it in.
   */
  PaletteIconEngine(const QString &resource, ThemedIcon::Ink ink)
      : m_shape(resource), m_ink(ink) {}

  /**
   * @brief Paint the icon centred in a rectangle, at the device's pixel
   *        ratio.
   * @param painter The painter to draw with.
   * @param rect The rectangle to draw into, in logical pixels.
   * @param mode Normal, disabled, active or selected.
   * @param state On or off; the bundled icons have one state.
   */
  void paint(QPainter *painter, const QRect &rect, QIcon::Mode mode,
             QIcon::State state) override {
    const QPaintDevice *device = painter->device();
    const qreal ratio = device != nullptr ? device->devicePixelRatioF()
                                          : qGuiApp->devicePixelRatio();
    QPixmap tinted = pixmap(rect.size() * ratio, mode, state);
    if (tinted.isNull()) {
      return;
    }
    tinted.setDevicePixelRatio(ratio);
    QRectF target(QPointF(0, 0), tinted.deviceIndependentSize());
    target.moveCenter(QRectF(rect).center());
    painter->drawPixmap(target.topLeft(), tinted);
  }

  /**
   * @brief Render the icon in the current ink.
   * @param size The size in device pixels.
   * @param mode Normal, disabled, active or selected; picks the ink.
   * @param state On or off; the bundled icons have one state.
   * @return The tinted pixmap, null when the SVG could not be rendered.
   */
  auto pixmap(const QSize &size, QIcon::Mode mode, QIcon::State state)
      -> QPixmap override {
    const QPixmap shape = m_shape.pixmap(size, 1.0, QIcon::Normal, state);
    if (shape.isNull()) {
      return {};
    }
    QImage image =
        shape.toImage().convertToFormat(QImage::Format_ARGB32_Premultiplied);
    QPainter painter(&image);
    painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
    painter.fillRect(image.rect(), inkFor(mode));
    painter.end();
    return QPixmap::fromImage(image);
  }

  /**
   * @brief Copy this engine, as QIcon does when it detaches.
   * @return A new engine for the same resource and ink.
   */
  [[nodiscard]] auto clone() const -> QIconEngine * override {
    return new PaletteIconEngine(*this);
  }

private:
  /**
   * @brief The colour to draw in right now.
   * @param mode The icon mode being painted.
   * @return The signal red, faded when disabled, or the palette's button
   *         text colour for that mode.
   */
  [[nodiscard]] auto inkFor(QIcon::Mode mode) const -> QColor {
    if (m_ink == ThemedIcon::Ink::Signal) {
      QColor color = SignalColor::signal();
      if (mode == QIcon::Disabled) {
        color.setAlphaF(kDisabledSignalAlpha);
      }
      return color;
    }
    const QPalette palette = QGuiApplication::palette();
    if (mode == QIcon::Disabled) {
      return palette.color(QPalette::Disabled, QPalette::ButtonText);
    }
    if (mode == QIcon::Selected) {
      return palette.color(QPalette::Active, QPalette::HighlightedText);
    }
    return palette.color(QPalette::Active, QPalette::ButtonText);
  }

  /// The SVG as Qt renders it, in the ink the file happens to carry.
  QIcon m_shape;
  /// Which colour replaces the file's ink.
  ThemedIcon::Ink m_ink;
};

} // namespace

// A text-ink icon is marked as a mask: only its shape matters. The one
// place Qt hands an icon to the platform as a picture is the macOS menu bar
// (macOS 26 shows icons in menus), and there a mask is tinted by the system
// like its own symbols: on the highlighted row, when disabled, on a
// light/dark switch. Unmarked it would keep the colour it was first drawn
// in. The signal icons are not masks, or they would lose their red there.
auto ThemedIcon::bundled(const QString &name, Ink ink) -> QIcon {
  QIcon icon(new PaletteIconEngine(
      QStringLiteral(":/icons/") + name + QStringLiteral(".svg"), ink));
  icon.setIsMask(ink == Ink::Text);
  return icon;
}

// Without an icon theme name Qt has no icon theme to look in. What still
// answers QIcon::fromTheme() then is the platform's symbol font (Windows,
// macOS, Android), and for some of the names only: a toolbar of two kinds of
// icon. So no name, no lookup, and the whole set is the bundled one. Qt's
// own styles make the same check before they ask the theme. Asked on every
// call: a theme set later is used by the icons made after it.
auto ThemedIcon::fromTheme(const QString &iconName, const QString &bundledName,
                           Ink ink) -> QIcon {
  const QIcon drawing = bundled(bundledName, ink);
  if (QIcon::themeName().isEmpty()) {
    return drawing;
  }
  return QIcon::fromTheme(iconName, drawing);
}
