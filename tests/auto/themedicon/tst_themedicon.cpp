// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include <QtTest>

#include <QApplication>
#include <QImage>
#include <QImageReader>
#include <QPainter>
#include <QPalette>

#include "../../../src/signalcolor.h"
#include "../../../src/themedicon.h"

/**
 * @brief The bundled fallback icons: every file renders, and each is drawn
 *        in the palette's colour, or in the signal red for delete.
 */
class tst_themedicon : public QObject {
  Q_OBJECT

private Q_SLOTS:
  void initTestCase();
  void cleanup();
  void everyBundledIconRenders_data();
  void everyBundledIconRenders();
  void followsPaletteWithoutBeingSetAgain();
  void disabledUsesDisabledText();
  void selectedUsesHighlightedText();
  void signalInkIgnoresPalette();
  void disabledSignalInkIsFaded();
  void paintsCentredAtTheDevicesRatio();
  void scalesWithDevicePixelRatio();
  void fromThemeFallsBackToBundled();
  void unknownNameIsNull();

private:
  /// The application palette as the suite found it.
  QPalette m_original;
};

namespace {

/// A colour no platform palette uses, so a match is not a coincidence.
const QColor kFirstInk(18, 164, 52);
/// A second one, to prove the icon follows a change.
const QColor kSecondInk(200, 90, 230);

/**
 * @brief Set the button text colour of the application palette.
 * @param active Colour for enabled controls.
 * @param disabled Colour for disabled controls.
 */
void setButtonText(const QColor &active, const QColor &disabled) {
  QPalette palette = QApplication::palette();
  palette.setColor(QPalette::Active, QPalette::ButtonText, active);
  palette.setColor(QPalette::Inactive, QPalette::ButtonText, active);
  palette.setColor(QPalette::Disabled, QPalette::ButtonText, disabled);
  QApplication::setPalette(palette);
}

/**
 * @brief Whether an icon is drawn, and in one colour only.
 *
 * Looks at the pixels that are at least half covered: a 1.5 pixel stroke on
 * whole coordinates covers no pixel completely, and the colour of a faint
 * edge pixel is rounded too far to compare.
 * @param icon The icon to render at 24 by 24.
 * @param ink The colour every such pixel must have, within rounding.
 * @param mode The icon mode to render.
 * @return true when at least one pixel is drawn and all of them match.
 */
auto drawnIn(const QIcon &icon, const QColor &ink,
             QIcon::Mode mode = QIcon::Normal) -> bool {
  const QImage image = icon.pixmap(QSize(24, 24), 1.0, mode)
                           .toImage()
                           .convertToFormat(QImage::Format_ARGB32);
  int drawn = 0;
  for (int y = 0; y < image.height(); ++y) {
    for (int x = 0; x < image.width(); ++x) {
      const QRgb pixel = image.pixel(x, y);
      if (qAlpha(pixel) < 128) {
        continue;
      }
      ++drawn;
      if (qAbs(qRed(pixel) - ink.red()) > 2 ||
          qAbs(qGreen(pixel) - ink.green()) > 2 ||
          qAbs(qBlue(pixel) - ink.blue()) > 2) {
        return false;
      }
    }
  }
  return drawn > 0;
}

} // namespace

/**
 * @brief Without Qt's SVG image plugin no bundled icon renders, here or in
 *        the application; skip rather than fail on such a build.
 */
void tst_themedicon::initTestCase() {
  m_original = QApplication::palette();
  if (!QImageReader::supportedImageFormats().contains("svg")) {
    QSKIP("Qt's SVG image plugin is not installed");
  }
}

void tst_themedicon::cleanup() { QApplication::setPalette(m_original); }

void tst_themedicon::everyBundledIconRenders_data() {
  QTest::addColumn<QString>("name");
  const QStringList names = {
      "applications-system",
      "dialog-ok-apply",
      "document-new",
      "document-properties",
      "edit-clear",
      "edit-copy",
      "edit-delete",
      "folder-new",
      "go-bottom",
      "go-top",
      "hide",
      "open-url",
      "qrcode",
      "view",
      "x-office-address-book",
  };
  for (const QString &name : names) {
    QTest::newRow(qPrintable(name)) << name;
  }
}

/**
 * @brief Each file in icons/ is something Qt's SVG renderer draws, in one
 *        ink: the palette's.
 */
void tst_themedicon::everyBundledIconRenders() {
  QFETCH(QString, name);
  setButtonText(kFirstInk, kSecondInk);
  QVERIFY(drawnIn(ThemedIcon::bundled(name), kFirstInk));
}

/**
 * @brief A light/dark switch at runtime: the same QIcon object draws in the
 *        new colour, nobody has to set it again.
 */
void tst_themedicon::followsPaletteWithoutBeingSetAgain() {
  const QIcon icon = ThemedIcon::bundled(QStringLiteral("view"));
  setButtonText(kFirstInk, kFirstInk);
  QVERIFY(drawnIn(icon, kFirstInk));
  setButtonText(kSecondInk, kSecondInk);
  QVERIFY(drawnIn(icon, kSecondInk));
  QVERIFY(!drawnIn(icon, kFirstInk));
}

void tst_themedicon::disabledUsesDisabledText() {
  setButtonText(kFirstInk, kSecondInk);
  const QIcon icon = ThemedIcon::bundled(QStringLiteral("edit-copy"));
  QVERIFY(drawnIn(icon, kSecondInk, QIcon::Disabled));
  QVERIFY(drawnIn(icon, kFirstInk, QIcon::Normal));
}

/**
 * @brief On a selected row the icon takes the colour of the selected text,
 *        not the button text colour it would vanish into the highlight
 *        with.
 */
void tst_themedicon::selectedUsesHighlightedText() {
  setButtonText(kFirstInk, kFirstInk);
  QPalette palette = QApplication::palette();
  palette.setColor(QPalette::Active, QPalette::HighlightedText, kSecondInk);
  QApplication::setPalette(palette);
  const QIcon icon = ThemedIcon::bundled(QStringLiteral("view"));
  QVERIFY(drawnIn(icon, kSecondInk, QIcon::Selected));
  QVERIFY(drawnIn(icon, kFirstInk, QIcon::Active));
}

/**
 * @brief Delete is the one icon with a colour of its own, the same red as
 *        the error text.
 */
void tst_themedicon::signalInkIgnoresPalette() {
  setButtonText(kFirstInk, kSecondInk);
  const QIcon icon = ThemedIcon::bundled(QStringLiteral("edit-delete"),
                                         ThemedIcon::Ink::Signal);
  QVERIFY(drawnIn(icon, SignalColor::signal()));
}

/**
 * @brief A disabled delete keeps its red and fades: the same shape, at less
 *        than half the opacity of the enabled one.
 */
void tst_themedicon::disabledSignalInkIsFaded() {
  const QIcon icon = ThemedIcon::bundled(QStringLiteral("edit-delete"),
                                         ThemedIcon::Ink::Signal);
  const QImage enabled = icon.pixmap(QSize(24, 24), 1.0, QIcon::Normal)
                             .toImage()
                             .convertToFormat(QImage::Format_ARGB32);
  const QImage disabled = icon.pixmap(QSize(24, 24), 1.0, QIcon::Disabled)
                              .toImage()
                              .convertToFormat(QImage::Format_ARGB32);
  QCOMPARE(disabled.size(), enabled.size());
  const QColor red = SignalColor::signal();
  int compared = 0;
  for (int y = 0; y < enabled.height(); ++y) {
    for (int x = 0; x < enabled.width(); ++x) {
      const QRgb before = enabled.pixel(x, y);
      const QRgb after = disabled.pixel(x, y);
      QVERIFY(qAlpha(after) <= qAlpha(before));
      if (qAlpha(before) < 250) {
        continue;
      }
      ++compared;
      QVERIFY2(qAlpha(after) > 64 && qAlpha(after) < 128,
               qPrintable(QString::number(qAlpha(after))));
      QVERIFY(qAbs(qRed(after) - red.red()) <= 4);
      QVERIFY(qAbs(qGreen(after) - red.green()) <= 4);
      QVERIFY(qAbs(qBlue(after) - red.blue()) <= 4);
    }
  }
  QVERIFY(compared > 0);
}

/**
 * @brief Painted on a high-DPI device, the icon lands in the middle of the
 *        rectangle it was given, at the device's resolution and nowhere
 *        else: the same pixels as pixmap() gives for that ratio.
 */
void tst_themedicon::paintsCentredAtTheDevicesRatio() {
  setButtonText(kFirstInk, kSecondInk);
  const QIcon icon = ThemedIcon::bundled(QStringLiteral("qrcode"));

  // 24 by 24 logical pixels on a device with two device pixels to one.
  QImage canvas(QSize(48, 48), QImage::Format_ARGB32_Premultiplied);
  canvas.setDevicePixelRatio(2.0);
  canvas.fill(Qt::transparent);
  QPainter painter(&canvas);
  icon.paint(&painter, QRect(4, 4, 16, 16));
  painter.end();

  // The logical rectangle (4,4 16x16) is device pixels (8,8 32x32).
  const QRect target(8, 8, 32, 32);
  for (int y = 0; y < canvas.height(); ++y) {
    for (int x = 0; x < canvas.width(); ++x) {
      if (!target.contains(x, y)) {
        QCOMPARE(qAlpha(canvas.pixel(x, y)), 0);
      }
    }
  }
  QImage expected = icon.pixmap(QSize(16, 16), 2.0)
                        .toImage()
                        .convertToFormat(QImage::Format_ARGB32_Premultiplied);
  QImage painted = canvas.copy(target);
  expected.setDevicePixelRatio(1.0);
  painted.setDevicePixelRatio(1.0);
  QCOMPARE(painted, expected);
}

/**
 * @brief On a high-DPI screen the icon is rendered at device resolution,
 *        not scaled up from the logical size.
 */
void tst_themedicon::scalesWithDevicePixelRatio() {
  const QIcon icon = ThemedIcon::bundled(QStringLiteral("qrcode"));
  const QPixmap pixmap = icon.pixmap(QSize(16, 16), 2.0);
  QCOMPARE(pixmap.size(), QSize(32, 32));
  QCOMPARE(pixmap.devicePixelRatio(), 2.0);
}

void tst_themedicon::fromThemeFallsBackToBundled() {
  setButtonText(kFirstInk, kSecondInk);
  const QIcon icon = ThemedIcon::fromTheme(
      QStringLiteral("qtpass-test-no-such-icon"), QStringLiteral("go-top"));
  QVERIFY(drawnIn(icon, kFirstInk));
}

/**
 * @brief A name with no file behind it draws nothing, as a plain QIcon of a
 *        missing file does.
 */
void tst_themedicon::unknownNameIsNull() {
  const QIcon icon = ThemedIcon::bundled(QStringLiteral("no-such-icon"));
  QVERIFY(icon.pixmap(QSize(24, 24)).isNull());
}

QTEST_MAIN(tst_themedicon)
#include "tst_themedicon.moc"
