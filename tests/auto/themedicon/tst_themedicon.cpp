// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include <QtTest>

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QImageReader>
#include <QPainter>
#include <QPalette>
#include <QTemporaryDir>

#include "../../../src/signalcolor.h"
#include "../../../src/themedicon.h"

/**
 * @brief The bundled icons: every file renders, each is drawn in the
 *        palette's colour or in the signal red, and they are the whole set
 *        where there is no icon theme.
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
  void textInkIconsAreMasks();
  void fromThemeFallsBackToBundled();
  void withoutAThemeNothingElseAnswers();
  void aThemeThatHasTheIconWins();
  void theChoiceIsMadeOnEachCall();
  void unknownNameIsNull();

private:
  /// The application palette as the suite found it.
  QPalette m_original;
  /// Qt's icon theme search paths as the suite found them.
  QStringList m_themeSearchPaths;
  /// Qt's fallback icon search paths as the suite found them.
  QStringList m_fallbackSearchPaths;
};

namespace {

/// A colour no platform palette uses, so a match is not a coincidence.
const QColor kFirstInk(18, 164, 52);
/// A second one, to prove the icon follows a change.
const QColor kSecondInk(200, 90, 230);
/// A third one, for an icon that is not a bundled one.
const QColor kForeignInk(250, 20, 200);
/// The icon theme the tests build.
const QString kTestTheme = QStringLiteral("qtpass-test-theme");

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

/**
 * @brief Write a square of one colour: an icon that is not a bundled one.
 * @param path Where to write the PNG; no SVG plugin is needed to read it.
 * @return true when the file was written.
 */
auto writeForeignIcon(const QString &path) -> bool {
  QImage image(QSize(24, 24), QImage::Format_ARGB32);
  image.fill(kForeignInk);
  return image.save(path, "PNG");
}

/**
 * @brief Build an icon theme that has "edit-copy" and nothing else, and make
 *        it the current theme. cleanup() takes it away again.
 * @param dir An empty directory to build the theme in.
 * @return true when the theme is on disk and set.
 */
auto useThemeWithEditCopy(const QTemporaryDir &dir) -> bool {
  const QDir root(dir.path());
  if (!root.mkpath(kTestTheme + QStringLiteral("/24x24/actions"))) {
    return false;
  }
  QFile index(root.filePath(kTestTheme + QStringLiteral("/index.theme")));
  if (!index.open(QIODevice::WriteOnly)) {
    return false;
  }
  index.write("[Icon Theme]\nName=qtpass-test-theme\n"
              "Directories=24x24/actions\n\n"
              "[24x24/actions]\nSize=24\nType=Fixed\n");
  index.close();
  if (!writeForeignIcon(root.filePath(
          kTestTheme + QStringLiteral("/24x24/actions/edit-copy.png")))) {
    return false;
  }
  QIcon::setThemeSearchPaths({dir.path()});
  QIcon::setThemeName(kTestTheme);
  return true;
}

/**
 * @brief Whether it is no surprise that this run has an icon theme.
 *
 * Only a process that starts without a theme name can show what happens
 * without one: on a desktop Qt always reports a name, "hicolor" at least,
 * and clearing a name set here brings that one back. The offscreen platform
 * starts without, and that is where the suite runs in CI. So a theme there
 * that the environment did not ask for must fail the test, not skip it.
 * @return false on the offscreen platform with no theme asked for.
 */
auto anIconThemeIsExpected() -> bool {
  return QGuiApplication::platformName() != QLatin1String("offscreen") ||
         qEnvironmentVariableIsSet("QT_QPA_PLATFORMTHEME") ||
         qEnvironmentVariableIsSet("QT_QPA_SYSTEM_ICON_THEME");
}

/**
 * @brief Whether Qt, asked without ThemedIcon, has an icon of its own for
 *        "edit-copy" while no icon theme is active.
 *
 * On the offscreen platform that is the square a test put in a fallback
 * search path, and its colour is checked. On Windows and macOS themselves
 * the platform's symbol font answers first, so there any icon will do.
 * @return true when something other than a bundled icon answers.
 */
auto somethingElseAnswers() -> bool {
  const QIcon other = QIcon::fromTheme(QStringLiteral("edit-copy"));
  if (QGuiApplication::platformName() == QLatin1String("offscreen")) {
    return drawnIn(other, kForeignInk);
  }
  return !other.isNull();
}

} // namespace

/**
 * @brief Without Qt's SVG image plugin no bundled icon renders, here or in
 *        the application; skip rather than fail on such a build.
 */
void tst_themedicon::initTestCase() {
  m_original = QApplication::palette();
  m_themeSearchPaths = QIcon::themeSearchPaths();
  m_fallbackSearchPaths = QIcon::fallbackSearchPaths();
  if (!QImageReader::supportedImageFormats().contains("svg")) {
    QSKIP("Qt's SVG image plugin is not installed");
  }
}

/**
 * @brief Undo what a test set: the palette, and Qt's icon lookup. Clearing
 *        the theme name makes Qt reset the search paths to the platform's,
 *        without the ":/icons" it had added, so they are put back after it.
 */
void tst_themedicon::cleanup() {
  QApplication::setPalette(m_original);
  QIcon::setFallbackSearchPaths(m_fallbackSearchPaths);
  QIcon::setThemeName(QString());
  QIcon::setThemeSearchPaths(m_themeSearchPaths);
}

void tst_themedicon::everyBundledIconRenders_data() {
  QTest::addColumn<QString>("name");
  const QStringList names = {
      "applications-system",
      "dialog-ok-apply",
      "dialog-warning",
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
 * @brief An icon in the signal ink keeps its red whatever the palette says:
 *        the same red as the error text.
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

/**
 * @brief A text-ink icon is a mask, so the macOS menu bar tints it itself;
 *        a signal icon is not, or it would lose its red there. The mark
 *        survives the way through fromTheme().
 */
void tst_themedicon::textInkIconsAreMasks() {
  QVERIFY(ThemedIcon::bundled(QStringLiteral("edit-copy")).isMask());
  QVERIFY(!ThemedIcon::bundled(QStringLiteral("edit-delete"),
                               ThemedIcon::Ink::Signal)
               .isMask());
  QVERIFY(ThemedIcon::fromTheme(QStringLiteral("qtpass-test-no-such-icon"),
                                QStringLiteral("go-top"))
              .isMask());
}

void tst_themedicon::fromThemeFallsBackToBundled() {
  setButtonText(kFirstInk, kSecondInk);
  const QIcon icon = ThemedIcon::fromTheme(
      QStringLiteral("qtpass-test-no-such-icon"), QStringLiteral("go-top"));
  QVERIFY(drawnIn(icon, kFirstInk));
}

/**
 * @brief With no icon theme, a bundled icon is not replaced by whatever
 *        else answers to its name.
 *
 * On Windows, macOS and Android that is the platform's symbol font, which
 * the offscreen platform does not have. A loose file in a fallback search
 * path stands in for it: also an icon Qt finds by name without an icon
 * theme.
 */
void tst_themedicon::withoutAThemeNothingElseAnswers() {
  if (!QIcon::themeName().isEmpty()) {
    QVERIFY2(anIconThemeIsExpected(),
             "the offscreen platform reports an icon theme");
    QSKIP("An icon theme is active; run with -platform offscreen");
  }
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  QVERIFY(writeForeignIcon(dir.filePath(QStringLiteral("edit-copy.png"))));
  QIcon::setFallbackSearchPaths({dir.path()});
  setButtonText(kFirstInk, kFirstInk);

  // The stand-in works: Qt hands out another icon for this name.
  QVERIFY(QIcon::themeName().isEmpty());
  QVERIFY(somethingElseAnswers());
  QVERIFY(drawnIn(ThemedIcon::fromTheme(QStringLiteral("edit-copy"),
                                        QStringLiteral("edit-copy")),
                  kFirstInk));
  QVERIFY(drawnIn(ThemedIcon::fromTheme(QStringLiteral("edit-copy"),
                                        QStringLiteral("edit-delete"),
                                        ThemedIcon::Ink::Signal),
                  SignalColor::signal()));
}

/**
 * @brief An icon theme that has the icon still wins and is not recoloured;
 *        the bundled icon covers a name that theme lacks.
 */
void tst_themedicon::aThemeThatHasTheIconWins() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  QVERIFY(useThemeWithEditCopy(dir));
  setButtonText(kFirstInk, kFirstInk);

  QCOMPARE(QIcon::themeName(), kTestTheme);
  QVERIFY(drawnIn(ThemedIcon::fromTheme(QStringLiteral("edit-copy"),
                                        QStringLiteral("edit-copy")),
                  kForeignInk));
  QVERIFY(drawnIn(ThemedIcon::fromTheme(QStringLiteral("edit-copy"),
                                        QStringLiteral("edit-delete"),
                                        ThemedIcon::Ink::Signal),
                  kForeignInk));
  // A made-up name: for a real one a desktop's own icon engine may answer,
  // as KDE's does, whatever the theme set here holds.
  QVERIFY(
      drawnIn(ThemedIcon::fromTheme(QStringLiteral("qtpass-test-no-such-icon"),
                                    QStringLiteral("go-top")),
              kFirstInk));
}

/**
 * @brief A theme set while %QtPass runs is used by the icons made after
 *        that, and no longer by the ones made after it is cleared.
 */
void tst_themedicon::theChoiceIsMadeOnEachCall() {
  if (!QIcon::themeName().isEmpty()) {
    QVERIFY2(anIconThemeIsExpected(),
             "the offscreen platform reports an icon theme");
    QSKIP("An icon theme is active; run with -platform offscreen");
  }
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  setButtonText(kFirstInk, kFirstInk);
  const auto editCopy = [] {
    return ThemedIcon::fromTheme(QStringLiteral("edit-copy"),
                                 QStringLiteral("edit-copy"));
  };

  QVERIFY(drawnIn(editCopy(), kFirstInk));
  QVERIFY(useThemeWithEditCopy(dir));
  QVERIFY(drawnIn(editCopy(), kForeignInk));
  // Something else answers to the name once the theme is gone; without it
  // Qt would have no icon and the last line could not fail.
  QTemporaryDir loose;
  QVERIFY(loose.isValid());
  QVERIFY(writeForeignIcon(loose.filePath(QStringLiteral("edit-copy.png"))));
  QIcon::setFallbackSearchPaths({loose.path()});
  QIcon::setThemeName(QString());
  QVERIFY(QIcon::themeName().isEmpty());
  QVERIFY(somethingElseAnswers());
  QVERIFY(drawnIn(editCopy(), kFirstInk));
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
