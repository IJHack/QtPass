// SPDX-FileCopyrightText: 2018 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPointingDevice>
#include <QSignalSpy>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QStyleHints>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QTreeView>
#include <QVBoxLayout>
#include <QtTest>

#include "../../../src/appsettings.h"
#include "../../../src/deselectabletreeview.h"
#include "../../../src/passworddialog.h"
#include "../../../src/qprogressindicator.h"
#include "../../../src/qpushbuttonasqrcode.h"
#include "../../../src/qpushbuttonshowpassword.h"
#include "../../../src/qpushbuttonwithclipboard.h"
#include "../../../src/qtpass.h"
#include "../../../src/qtpasssettings.h"
#include "../../../src/strayclickguard.h"
#include "../testsettings.h"
#include "passwordconfiguration.h"

/**
 * @brief A tree as the store tree is set up (rows can be dragged) that
 *        counts the drags it would start instead of starting them.
 */
class DragCountingTree : public QTreeView {
public:
  /** @brief How often startDrag() ran. */
  int drags = 0;

protected:
  /** @brief Count, and start no drag. */
  void startDrag(Qt::DropActions /*supportedActions*/) override { ++drags; }
};

/**
 * @brief What lies over a view and goes away at a click on it, as the
 *        search results do.
 */
class HidesOnPress : public QWidget {
public:
  using QWidget::QWidget;

protected:
  /**
   * @brief Take the press and go.
   * @param event The press.
   */
  void mousePressEvent(QMouseEvent *event) override {
    hide();
    event->accept();
  }
};

/**
 * @brief Counts the button presses that reach the object it filters for.
 */
class PressCounter : public QObject {
public:
  int count = 0; ///< Presses seen.

protected:
  /**
   * @brief Count a press; filter nothing.
   * @param watched The object filtered for.
   * @param event Its event.
   * @return false.
   */
  auto eventFilter(QObject *watched, QEvent *event) -> bool override {
    if (event->type() == QEvent::MouseButtonPress) {
      ++count;
    }
    return QObject::eventFilter(watched, event);
  }
};

/**
 * @brief Send one mouse event to a widget, as Qt delivers it, on the clock
 *        that QTest's own mouse events use.
 * @param target The widget; for a view, its viewport.
 * @param type Press, release, move or the second press of a double-click.
 * @param global Position on the screen.
 * @param button The button the event is about (none for a move).
 * @param buttons The buttons held once the event is applied.
 * @param after Milliseconds after the mouse event before this one, for its
 *        time stamp; negative for an event without a time stamp.
 * @param device What the event comes from: the mouse, or a touch screen.
 */
static void sendMouse(
    QWidget *target, QEvent::Type type, const QPoint &global,
    Qt::MouseButton button, Qt::MouseButtons buttons, int after,
    const QPointingDevice *device = QPointingDevice::primaryPointingDevice()) {
  QMouseEvent event(type, QPointF(target->mapFromGlobal(global)),
                    QPointF(global), button, buttons, Qt::NoModifier, device);
  if (after >= 0) {
    QTest::lastMouseTimestamp += after;
    event.setTimestamp(static_cast<quint64>(QTest::lastMouseTimestamp));
  }
  QApplication::sendEvent(target, &event);
}

/**
 * @brief A left click: a press and, 20 ms later, its release.
 * @param target The widget; for a view, its viewport.
 * @param global Position on the screen.
 * @param after As for sendMouse(), for the press.
 * @param press QEvent::MouseButtonDblClick for a click that Qt hands on as
 *        the second of a double-click. Qt does so when the first press
 *        went to a widget of the same window; after one to another window
 *        (a list, a menu, a dialog) the second is a plain press.
 * @param device As for sendMouse().
 */
static void sendClick(
    QWidget *target, const QPoint &global, int after,
    QEvent::Type press = QEvent::MouseButtonPress,
    const QPointingDevice *device = QPointingDevice::primaryPointingDevice()) {
  sendMouse(target, press, global, Qt::LeftButton, Qt::LeftButton, after,
            device);
  sendMouse(target, QEvent::MouseButtonRelease, global, Qt::LeftButton,
            Qt::NoButton, after < 0 ? -1 : 20, device);
}

/**
 * @brief A tree as the store tree is set up, six rows, guarded, in a frame
 *        as the main window holds it, and shown. While it lives the
 *        double-click interval is kInterval, whatever the platform has.
 */
struct GuardedTree {
  /// The double-click interval the tests run with, in ms.
  static constexpr int kInterval = 400;
  /// Between two clicks that have nothing to do with each other, in ms.
  static constexpr int kPause = 3 * kInterval;
  QWidget frame;            ///< What holds the view.
  DragCountingTree view;    ///< The guarded view.
  QStandardItemModel model; ///< Its six rows.
  StrayClickGuard *guard;   ///< Its guard.
  /// What lies over the view at times: a list, a menu, a dialog.
  QWidget over;
  int platformInterval; ///< The interval to put back.

  GuardedTree()
      : model(6, 1), guard(nullptr),
        platformInterval(
            QGuiApplication::styleHints()->mouseDoubleClickInterval()) {
    QGuiApplication::styleHints()->setMouseDoubleClickInterval(kInterval);
    fill();
    view.setModel(&model);
    // As the store tree: rows can be dragged, a double-click opens no
    // editor.
    view.setEditTriggers(QAbstractItemView::NoEditTriggers);
    view.setDragEnabled(true);
    view.setDragDropMode(QAbstractItemView::InternalMove);
    auto *layout = new QVBoxLayout(&frame);
    layout->addWidget(&view);
    // Room for the six rows, whatever the font and the style: fits() says
    // whether it was enough.
    frame.resize(260, 120 + 8 * view.sizeHintForRow(0));
    guard = new StrayClickGuard(&view);
    frame.show();
    // It lies over all of the frame; the events for it are sent by hand.
    over.setParent(&frame);
    over.setGeometry(frame.rect());
    over.hide();
    // Stamps start above zero, which means "no time stamp".
    QTest::lastMouseTimestamp += kPause;
  }
  ~GuardedTree() {
    over.setParent(nullptr);
    view.setParent(nullptr);
    QGuiApplication::styleHints()->setMouseDoubleClickInterval(
        platformInterval);
  }
  Q_DISABLE_COPY_MOVE(GuardedTree)

  /** @brief Put the six rows in the model. */
  void fill() {
    for (int i = 0; i < 6; ++i) {
      model.setItem(i, 0, new QStandardItem(QStringLiteral("row %1").arg(i)));
    }
  }
  /**
   * @brief Whether the six rows lie in the viewport, so a click on each
   *        reaches it.
   * @return true when they do.
   */
  [[nodiscard]] auto fits() const -> bool {
    return rows()->rect().contains(view.visualRect(model.index(5, 0)));
  }

  /**
   * @brief The viewport, which gets the mouse events.
   * @return The viewport of the guarded view.
   */
  [[nodiscard]] auto rows() const -> QWidget * { return view.viewport(); }
  /**
   * @brief The middle of a row.
   * @param row The row.
   * @return Its position on the screen.
   */
  [[nodiscard]] auto at(int row) const -> QPoint {
    return rows()->mapToGlobal(view.visualRect(model.index(row, 0)).center());
  }
  /**
   * @brief The index of a row.
   * @param row The row.
   * @return Its index.
   */
  [[nodiscard]] auto index(int row) const -> QModelIndex {
    return model.index(row, 0);
  }
};

class tst_ui : public QObject {
  Q_OBJECT

private Q_SLOTS:
  void initTestCase();
  void contentRemainsSame();
  void templateCommentLinesAreNoFields();
  void keyValueLinesFollowTemplateSettings();
  void emptyPassword();
  void multilineRemainingData();
  void cleanupTestCase();
  void passwordDialogBasic();
  void passwordDialogWithTemplate();
  void passwordDialogShowCheckboxTogglesEchoMode();
  void passwordDialogSetLengthUpdatesSpinBox();
  void passwordDialogSetPasswordCharTemplateUpdatesCombo();
  void passwordDialogUsePwgenDisablesTemplateSelector();
  void passwordDialogSetPassPopulatesField();
  void passwordDialogSetAvailableTemplatesAppliesDefault();
  void passwordDialogCycleTemplateAdvancesToNext();
  void passwordDialogCycleTemplateWrapsToFirst();
  void passwordDialogCycleTemplateNoOpWhenEmpty();
  void qrCodePopupDeletesOnClose();
  void qrCodePopupHasDeleteOnCloseAttribute();
  void createQRCodePopupSetsDeleteOnClose();
  void dialogWithoutDeleteOnCloseDoesNotAutoDelete();

  // QPushButtonWithClipboard tests
  void clipboardButtonDefaultText();
  void clipboardButtonConstructorText();
  void clipboardButtonGetSetText();
  void clipboardButtonSetEmptyText();
  void clipboardButtonSetAndGetRoundtrip();
  void clipboardButtonClickEmitsSignal();
  void clipboardButtonClickSignalCarriesText();
  void clipboardButtonClickAfterSetTextCarriesNewText();

  // QPushButtonAsQRCode tests
  void qrCodeButtonDefaultText();
  void qrCodeButtonConstructorText();
  void qrCodeButtonGetSetText();
  void qrCodeButtonSetEmptyText();
  void qrCodeButtonSetAndGetRoundtrip();
  void qrCodeButtonClickEmitsSignal();
  void qrCodeButtonClickSignalCarriesText();
  void qrCodeButtonClickAfterSetTextCarriesNewText();

  // QPushButtonShowPassword tests
  void showPasswordButtonInitialEchoMode();
  void showPasswordButtonClickTogglesEchoMode();
  void showPasswordButtonDoubleClickRestoresEchoMode();

  // QProgressIndicator tests
  void progressIndicatorDefaultNotAnimated();
  void progressIndicatorDefaultDelay();
  void progressIndicatorDefaultNotDisplayedWhenStopped();
  void progressIndicatorDefaultColor();
  void progressIndicatorStartAnimation();
  void progressIndicatorStopAnimation();
  void progressIndicatorStartStopCycle();
  void progressIndicatorSetAnimationDelay();
  void progressIndicatorSetDisplayedWhenStopped();
  void progressIndicatorSetColor();
  void progressIndicatorSizeHint();
  void progressIndicatorHeightForWidth();
  void progressIndicatorStopWhenNotRunningIsHarmless();
  void progressIndicatorStartTwiceDoesNotDuplicate();
  void progressIndicatorPaintsNothingWhileStoppedByDefault();
  void progressIndicatorPaintsWhenStoppedIfDisplayedWhenStopped();
  void progressIndicatorPaintsCapsulesWhileAnimated();
  void progressIndicatorPaintsInTheChosenColour();
  void progressIndicatorPaintsInThePaletteColourByDefault();
  void progressIndicatorSetAnimationDelayWhileRunningKeepsTicking();

  // QtPass::showTextAsQRCode with a stand-in qrencode
  void showTextAsQRCodeFeedsTextToQrencodeAndShowsItsImage();
  void showTextAsQRCodeReportsQrencodeStderr();
  void showTextAsQRCodeReportsExitCodeWhenStderrIsEmpty();
  void showTextAsQRCodeReportsACrash();

  // DeselectableTreeView tests
  void deselectableTreeViewConstruction();
  void deselectableTreeViewHasEmptyClickedSignal();
  void deselectableTreeViewClickDoesNotBlock();
  void deselectableTreeViewClearsSelectionAfterDoubleClickInterval();
  void deselectableTreeViewDoubleClickKeepsSelection();
  void deselectableTreeViewFollowsTheRowAClickHandlerMoves();
  void deselectableTreeViewSecondClickCancelsPendingDeselect();
  void deselectableTreeViewArrowClickKeepsSelection();
  void deselectableTreeViewForgetsAClickWhenHidden();
  void strayClickGuardDropsTheRestOfADoubleClickThatBeganElsewhere();
  void strayClickGuardGoesByWhenAPressWasMade();
  void strayClickGuardDropsAReleaseWithoutItsPress();
  void strayClickGuardLetsAClickAgainThrough();
  void strayClickGuardKnowsTheRowUnderThePointer();
  void strayClickGuardsShareWhatTheySee();
  void strayClickGuardDropsWhatQtDeliversAfterAClickElsewhere();
};

/**
 * @brief tst_ui::contentRemainsSame test that content set with
 * PasswordDialog::setPassword is repeated when calling
 * PasswordDialog::getPassword.
 */
void tst_ui::contentRemainsSame() {
  QScopedPointer<PasswordDialog> d(
      new PasswordDialog(PasswordConfiguration{}, nullptr));
  d->setTemplate("", false);
  QString input = "pw\n";
  d->setPass(input);
  QCOMPARE(d->getPassword(), input);

  d.reset(new PasswordDialog(PasswordConfiguration{}, nullptr));
  input = "pw\nname: value\n";
  d->setPass(input);
  QCOMPARE(d->getPassword(), input);

  d.reset(new PasswordDialog(PasswordConfiguration{}, nullptr));
  d->setTemplate("name", false);
  d->setPass(input);
  QCOMPARE(d->getPassword(), input);

  d.reset(new PasswordDialog(PasswordConfiguration{}, nullptr));
  d->setTemplate("name", true);
  d->setPass(input);
  QCOMPARE(d->getPassword(), input);

  d.reset(new PasswordDialog(PasswordConfiguration{}, nullptr));
  d->setTemplate("", false);
  d->templateAll(true);
  d->setPass(input);
  QCOMPARE(d->getPassword(), input);

  d.reset(new PasswordDialog(PasswordConfiguration{}, nullptr));
  d->setTemplate("", true);
  d->templateAll(true);
  d->setPass(input);
  QCOMPARE(d->getPassword(), input);

  d.reset(new PasswordDialog(PasswordConfiguration{}, nullptr));
  d->setTemplate("name", true);
  d->templateAll(true);
  d->setPass(input);
  QCOMPARE(d->getPassword(), input);
}

/**
 * @brief A comment line in the template, such as a "# secret:" line that
 * marks fields to hide, is no field: the editor shows no row for it and
 * writes none.
 */
void tst_ui::templateCommentLinesAreNoFields() {
  QScopedPointer<PasswordDialog> d(
      new PasswordDialog(PasswordConfiguration{}, nullptr));
  d->setTemplate(QStringLiteral("name\n# secret: pin\npin"), true);
  QVERIFY(d->findChild<QLineEdit *>(QStringLiteral("name")) != nullptr);
  QVERIFY(d->findChild<QLineEdit *>(QStringLiteral("pin")) != nullptr);
  QVERIFY2(d->findChild<QLineEdit *>(QStringLiteral("# secret: pin")) ==
               nullptr,
           "the marker line must not become a field");
  const QString input = QStringLiteral("pw\nname: value\npin: 1234\n");
  d->setPass(input);
  QCOMPARE(d->getPassword(), input);
}

/**
 * @brief Which `key: value` lines become fields follows the settings, not a
 * hard-coded "all". Regression for #1766: with templates off, every such
 * line was turned into a label-locked field, so the key could no longer be
 * edited as text.
 */
void tst_ui::keyValueLinesFollowTemplateSettings() {
  const QString input = "pw\nDB: db-value\nlogin: user\nfree text\n";
  const auto lineEditNamed = [](PasswordDialog *d, const char *name) {
    return d->findChild<QLineEdit *>(QLatin1String(name));
  };
  const auto body = [](PasswordDialog *d) {
    return d->findChild<QPlainTextEdit *>(QStringLiteral("plainTextEdit"))
        ->toPlainText();
  };
  // Templated modes write the template's fields first, so the line order can
  // legitimately change; the content must not.
  const auto sameLines = [](const QString &a, const QString &b) {
    QStringList la = a.split('\n'), lb = b.split('\n');
    la.sort();
    lb.sort();
    return la == lb;
  };

  // Templates off: nothing is split out, the whole rest is editable text.
  QScopedPointer<PasswordDialog> d(
      new PasswordDialog(PasswordConfiguration{}, nullptr));
  d->setTemplate("login", false);
  d->templateAll(false);
  d->setPass(input);
  QVERIFY2(lineEditNamed(d.data(), "DB") == nullptr,
           "templates off: DB must not become a field");
  QVERIFY2(lineEditNamed(d.data(), "login") == nullptr,
           "templates off: the template's own field must not appear either");
  QVERIFY(body(d.data()).contains(QStringLiteral("DB: db-value")));
  QVERIFY(body(d.data()).contains(QStringLiteral("login: user")));
  QCOMPARE(d->getPassword(), input);

  // Templates on, all-fields off: only the template's field is a widget.
  d.reset(new PasswordDialog(PasswordConfiguration{}, nullptr));
  d->setTemplate("login", true);
  d->templateAll(false);
  d->setPass(input);
  QVERIFY(lineEditNamed(d.data(), "login") != nullptr);
  QCOMPARE(lineEditNamed(d.data(), "login")->text(), QStringLiteral("user"));
  QVERIFY2(lineEditNamed(d.data(), "DB") == nullptr,
           "all-fields off: a line outside the template stays text");
  QVERIFY(body(d.data()).contains(QStringLiteral("DB: db-value")));
  QVERIFY(sameLines(d->getPassword(), input));

  // Templates on, all-fields on: every key: value line is a widget.
  d.reset(new PasswordDialog(PasswordConfiguration{}, nullptr));
  d->setTemplate("login", true);
  d->templateAll(true);
  d->setPass(input);
  QVERIFY(lineEditNamed(d.data(), "login") != nullptr);
  QVERIFY(lineEditNamed(d.data(), "DB") != nullptr);
  QCOMPARE(lineEditNamed(d.data(), "DB")->text(), QStringLiteral("db-value"));
  QVERIFY(!body(d.data()).contains(QStringLiteral("DB:")));
  QVERIFY(body(d.data()).contains(QStringLiteral("free text")));
  QVERIFY(sameLines(d->getPassword(), input));
}

// PasswordDialog's constructor reaches QtPassSettings::getPass(), which loads
// the real settings and can mkpath() the configured store, so redirect
// QSettings before any test runs.
void tst_ui::initTestCase() { isolateTestSettings(); }

void tst_ui::cleanupTestCase() {}

void tst_ui::emptyPassword() {
  QScopedPointer<PasswordDialog> d(
      new PasswordDialog(PasswordConfiguration{}, nullptr));
  d->setTemplate("", false);
  d->setPass("");
  QString result = d->getPassword();
  QVERIFY(result.isEmpty() || result == "\n");
}

void tst_ui::multilineRemainingData() {
  QScopedPointer<PasswordDialog> d(
      new PasswordDialog(PasswordConfiguration{}, nullptr));
  d->setTemplate("", false);
  QString input = "secret\nline1\nline2\nline3\n";
  d->setPass(input);
  QString result = d->getPassword();
  QStringList lines = result.split("\n");
  QVERIFY(lines.length() >= 4);
  lines.removeFirst();
  QString remaining = lines.join("\n") + (result.endsWith("\n") ? "\n" : "");
  QVERIFY(remaining.contains("line1"));
  QVERIFY(remaining.contains("line2"));
  QVERIFY(remaining.contains("line3"));
}

void tst_ui::passwordDialogBasic() {
  PasswordConfiguration config;
  config.length = 20;
  QScopedPointer<PasswordDialog> d(new PasswordDialog(config, nullptr));
  d->setTemplate("", false);
  d->setPass("testpassword");
  QString result = d->getPassword();
  QVERIFY(result.contains("testpassword"));
}

void tst_ui::passwordDialogWithTemplate() {
  PasswordConfiguration config;
  QScopedPointer<PasswordDialog> d(new PasswordDialog(config, nullptr));
  d->setTemplate("username", false);
  d->setPass("mypassword\nusername: testuser");
  QString result = d->getPassword();
  QVERIFY(result.contains("mypassword"));
}

/**
 * @brief The "Show password" checkbox flips the password line-edit echo
 *        mode between Password (hidden) and Normal (visible).
 */
void tst_ui::passwordDialogShowCheckboxTogglesEchoMode() {
  PasswordConfiguration config;
  QScopedPointer<PasswordDialog> d(new PasswordDialog(config, nullptr));
  auto *line = d->findChild<QLineEdit *>(QStringLiteral("lineEditPassword"));
  auto *checkBox = d->findChild<QCheckBox *>(QStringLiteral("checkBoxShow"));
  QVERIFY2(line != nullptr, "lineEditPassword widget must exist");
  QVERIFY2(checkBox != nullptr, "checkBoxShow widget must exist");

  QCOMPARE(line->echoMode(), QLineEdit::Password);
  checkBox->setChecked(true);
  QCOMPARE(line->echoMode(), QLineEdit::Normal);
  checkBox->setChecked(false);
  QCOMPARE(line->echoMode(), QLineEdit::Password);
}

/**
 * @brief setLength writes through to the password-length spinbox.
 */
void tst_ui::passwordDialogSetLengthUpdatesSpinBox() {
  PasswordConfiguration config;
  QScopedPointer<PasswordDialog> d(new PasswordDialog(config, nullptr));
  auto *spin = d->findChild<QSpinBox *>(QStringLiteral("spinBox_pwdLength"));
  QVERIFY2(spin != nullptr, "spinBox_pwdLength widget must exist");
  d->setLength(32);
  QCOMPARE(spin->value(), 32);
  d->setLength(8);
  QCOMPARE(spin->value(), 8);
}

/**
 * @brief setPasswordCharTemplate selects the matching index in the
 *        character-template combo box.
 */
void tst_ui::passwordDialogSetPasswordCharTemplateUpdatesCombo() {
  PasswordConfiguration config;
  QScopedPointer<PasswordDialog> d(new PasswordDialog(config, nullptr));
  auto *combo =
      d->findChild<QComboBox *>(QStringLiteral("passwordTemplateSwitch"));
  QVERIFY2(combo != nullptr, "passwordTemplateSwitch widget must exist");
  const int n = combo->count();
  QVERIFY2(n > 0, "the combo must come pre-populated with character sets");
  // setPasswordCharTemplate forwards the value through; values past the
  // last index are clamped/ignored by QComboBox, so confine the test to
  // valid indices.
  d->setPasswordCharTemplate(0);
  QCOMPARE(combo->currentIndex(), 0);
  if (n > 1) {
    d->setPasswordCharTemplate(1);
    QCOMPARE(combo->currentIndex(), 1);
  }
}

/**
 * @brief usePwgen(true) disables the in-app template selector + label
 *        because pwgen runs an external generator; usePwgen(false)
 *        restores them.
 */
void tst_ui::passwordDialogUsePwgenDisablesTemplateSelector() {
  PasswordConfiguration config;
  QScopedPointer<PasswordDialog> d(new PasswordDialog(config, nullptr));
  auto *combo =
      d->findChild<QComboBox *>(QStringLiteral("passwordTemplateSwitch"));
  auto *label = d->findChild<QLabel *>(QStringLiteral("label_characterset"));
  QVERIFY2(combo != nullptr, "passwordTemplateSwitch widget must exist");
  QVERIFY2(label != nullptr, "label_characterset widget must exist");

  d->usePwgen(true);
  QVERIFY2(!combo->isEnabled(), "pwgen mode must disable the combo box");
  QVERIFY2(!label->isEnabled(), "pwgen mode must disable the label");

  d->usePwgen(false);
  QVERIFY2(combo->isEnabled(), "non-pwgen restores the combo box");
  QVERIFY2(label->isEnabled(), "non-pwgen restores the label");
}

/**
 * @brief setPass() is a thin wrapper around setPassword() — the password
 *        ends up in the first line returned by getPassword.
 */
void tst_ui::passwordDialogSetPassPopulatesField() {
  PasswordConfiguration config;
  QScopedPointer<PasswordDialog> d(new PasswordDialog(config, nullptr));
  d->setPass(QStringLiteral("hunter2\n"));
  QVERIFY2(d->getPassword().startsWith(QStringLiteral("hunter2")),
           "setPass should populate the password line");
}

/**
 * @brief setAvailableTemplates applies the named default — visible by
 *        the corresponding template field widgets appearing in the form.
 */
void tst_ui::passwordDialogSetAvailableTemplatesAppliesDefault() {
  PasswordConfiguration config;
  QScopedPointer<PasswordDialog> d(new PasswordDialog(config, nullptr));
  QHash<QString, QStringList> templates;
  templates[QStringLiteral("login")] =
      QStringList{QStringLiteral("username"), QStringLiteral("url")};
  templates[QStringLiteral("creditcard")] =
      QStringList{QStringLiteral("number"), QStringLiteral("cvv")};

  d->setAvailableTemplates(templates, QStringLiteral("login"));

  // setTemplate names each line-edit after its field; we should see the
  // "login"-template fields populated.
  QVERIFY2(d->findChild<QLineEdit *>(QStringLiteral("username")) != nullptr,
           "username field must exist after login template");
  QVERIFY2(d->findChild<QLineEdit *>(QStringLiteral("url")) != nullptr,
           "url field must exist after login template");
  // creditcard fields must NOT be present.
  QVERIFY2(d->findChild<QLineEdit *>(QStringLiteral("number")) == nullptr,
           "number field belongs to the unselected creditcard template");
}

/**
 * @brief cycleTemplate() advances to the next alphabetical template.
 *        Sorted order: creditcard, login. Default = login → cycle → creditcard.
 */
void tst_ui::passwordDialogCycleTemplateAdvancesToNext() {
  PasswordConfiguration config;
  QScopedPointer<PasswordDialog> d(new PasswordDialog(config, nullptr));
  QHash<QString, QStringList> templates;
  templates[QStringLiteral("login")] = QStringList{QStringLiteral("username")};
  templates[QStringLiteral("creditcard")] = QStringList{QStringLiteral("cvv")};
  d->setAvailableTemplates(templates, QStringLiteral("creditcard"));
  QVERIFY(d->findChild<QLineEdit *>(QStringLiteral("cvv")) != nullptr);

  d->cycleTemplate();
  QVERIFY2(d->findChild<QLineEdit *>(QStringLiteral("username")) != nullptr,
           "cycling from creditcard should land on login");
  QVERIFY2(d->findChild<QLineEdit *>(QStringLiteral("cvv")) == nullptr,
           "old template fields must be cleared on cycle");
}

/**
 * @brief cycleTemplate() wraps from the last alphabetical template back
 *        to the first.
 */
void tst_ui::passwordDialogCycleTemplateWrapsToFirst() {
  PasswordConfiguration config;
  QScopedPointer<PasswordDialog> d(new PasswordDialog(config, nullptr));
  QHash<QString, QStringList> templates;
  templates[QStringLiteral("login")] = QStringList{QStringLiteral("username")};
  templates[QStringLiteral("creditcard")] = QStringList{QStringLiteral("cvv")};
  d->setAvailableTemplates(templates, QStringLiteral("login"));
  QVERIFY(d->findChild<QLineEdit *>(QStringLiteral("username")) != nullptr);

  d->cycleTemplate();
  QVERIFY2(d->findChild<QLineEdit *>(QStringLiteral("cvv")) != nullptr,
           "cycling from login (last) should wrap to creditcard");
}

/**
 * @brief cycleTemplate() is a no-op when no templates were registered.
 */
void tst_ui::passwordDialogCycleTemplateNoOpWhenEmpty() {
  PasswordConfiguration config;
  QScopedPointer<PasswordDialog> d(new PasswordDialog(config, nullptr));
  // The early-return path in cycleTemplate() must not crash or apply a
  // template (template fields would carry a known objectName like
  // "username" or "cvv"; their absence is the signal that nothing
  // happened).
  d->cycleTemplate();
  d->cycleTemplate();
  QVERIFY2(d->findChild<QLineEdit *>(QStringLiteral("username")) == nullptr,
           "no template was registered, so no template fields should appear");
  QVERIFY2(d->findChild<QLineEdit *>(QStringLiteral("cvv")) == nullptr,
           "no template was registered, so no template fields should appear");
}

/**
 * @brief tst_ui::qrCodePopupDeletesOnClose verifies that a QDialog with
 * Qt::WA_DeleteOnClose is automatically destroyed when closed.  This tests
 * the memory leak fix in showTextAsQRCode where the popup dialog now has
 * this attribute set.
 */
void tst_ui::qrCodePopupDeletesOnClose() {
  QPointer<QDialog> popup(
      new QDialog(nullptr, Qt::Popup | Qt::FramelessWindowHint));
  popup->setAttribute(Qt::WA_DeleteOnClose);
  QVERIFY(!popup.isNull());

  popup->close();
  QCoreApplication::processEvents();
  QTRY_VERIFY(popup.isNull());
}

/**
 * @brief tst_ui::qrCodePopupHasDeleteOnCloseAttribute verifies that setting
 * Qt::WA_DeleteOnClose on a QDialog causes testAttribute() to return true,
 * matching the behaviour added in showTextAsQRCode (memory-leak fix).
 */
void tst_ui::qrCodePopupHasDeleteOnCloseAttribute() {
  QDialog *popup = new QDialog(nullptr, Qt::Popup | Qt::FramelessWindowHint);
  popup->setAttribute(Qt::WA_DeleteOnClose);
  QVERIFY(popup->testAttribute(Qt::WA_DeleteOnClose));
  delete popup;
}

/**
 * @brief tst_ui::createQRCodePopupSetsDeleteOnClose verifies that
 * QtPass::createQRCodePopup creates a popup with Qt::WA_DeleteOnClose set.
 * This provides codecov coverage for the memory leak fix in showTextAsQRCode.
 */
void tst_ui::createQRCodePopupSetsDeleteOnClose() {
  QPixmap image;
  QDialog *popup = QtPass::createQRCodePopup(image);
  QVERIFY(popup->testAttribute(Qt::WA_DeleteOnClose));
  delete popup;
}

/**
 * @brief tst_ui::dialogWithoutDeleteOnCloseDoesNotAutoDelete is a regression
 * contrast test.  A QDialog that does NOT have Qt::WA_DeleteOnClose set must
 * remain alive after close(), demonstrating that the attribute set in
 * showTextAsQRCode is the actual cause of the auto-deletion behaviour.
 */
void tst_ui::dialogWithoutDeleteOnCloseDoesNotAutoDelete() {
  QPointer<QDialog> popup(
      new QDialog(nullptr, Qt::Popup | Qt::FramelessWindowHint));
  // Intentionally NOT setting WA_DeleteOnClose.
  QVERIFY(!popup->testAttribute(Qt::WA_DeleteOnClose));

  popup->close();
  QCoreApplication::processEvents();

  QVERIFY2(
      !popup.isNull(),
      "QDialog without WA_DeleteOnClose must NOT be deleted after close()");
  delete popup;
}

// ---- QPushButtonWithClipboard tests ----

void tst_ui::clipboardButtonDefaultText() {
  QPushButtonWithClipboard btn;
  QCOMPARE(btn.getTextToCopy(), QString(""));
}

void tst_ui::clipboardButtonConstructorText() {
  QPushButtonWithClipboard btn("hello");
  QCOMPARE(btn.getTextToCopy(), QString("hello"));
}

void tst_ui::clipboardButtonGetSetText() {
  QPushButtonWithClipboard btn("initial");
  btn.setTextToCopy("updated");
  QCOMPARE(btn.getTextToCopy(), QString("updated"));
}

void tst_ui::clipboardButtonSetEmptyText() {
  QPushButtonWithClipboard btn("nonempty");
  btn.setTextToCopy("");
  QCOMPARE(btn.getTextToCopy(), QString(""));
}

void tst_ui::clipboardButtonSetAndGetRoundtrip() {
  QPushButtonWithClipboard btn;
  QString text = "password123!@#";
  btn.setTextToCopy(text);
  QCOMPARE(btn.getTextToCopy(), text);
}

void tst_ui::clipboardButtonClickEmitsSignal() {
  QPushButtonWithClipboard btn("test");
  QSignalSpy spy(&btn, &QPushButtonWithClipboard::textClicked);
  btn.click();
  QCOMPARE(spy.count(), 1);
}

void tst_ui::clipboardButtonClickSignalCarriesText() {
  QPushButtonWithClipboard btn("mytext");
  QSignalSpy spy(&btn, &QPushButtonWithClipboard::textClicked);
  btn.click();
  QCOMPARE(spy.count(), 1);
  QList<QVariant> args = spy.takeFirst();
  QCOMPARE(args.at(0).toString(), QString("mytext"));
}

void tst_ui::clipboardButtonClickAfterSetTextCarriesNewText() {
  QPushButtonWithClipboard btn("original");
  btn.setTextToCopy("changed");
  QSignalSpy spy(&btn, &QPushButtonWithClipboard::textClicked);
  btn.click();
  QCOMPARE(spy.count(), 1);
  QList<QVariant> args = spy.takeFirst();
  QCOMPARE(args.at(0).toString(), QString("changed"));
}

// ---- QPushButtonAsQRCode tests ----

void tst_ui::qrCodeButtonDefaultText() {
  QPushButtonAsQRCode btn;
  QCOMPARE(btn.getTextToCopy(), QString(""));
}

void tst_ui::qrCodeButtonConstructorText() {
  QPushButtonAsQRCode btn("qrdata");
  QCOMPARE(btn.getTextToCopy(), QString("qrdata"));
}

void tst_ui::qrCodeButtonGetSetText() {
  QPushButtonAsQRCode btn("first");
  btn.setTextToCopy("second");
  QCOMPARE(btn.getTextToCopy(), QString("second"));
}

void tst_ui::qrCodeButtonSetEmptyText() {
  QPushButtonAsQRCode btn("nonempty");
  btn.setTextToCopy("");
  QCOMPARE(btn.getTextToCopy(), QString(""));
}

void tst_ui::qrCodeButtonSetAndGetRoundtrip() {
  QPushButtonAsQRCode btn;
  QString text = "otpauth://totp/Example?secret=JBSWY3DPEHPK3PXP";
  btn.setTextToCopy(text);
  QCOMPARE(btn.getTextToCopy(), text);
}

void tst_ui::qrCodeButtonClickEmitsSignal() {
  QPushButtonAsQRCode btn("somedata");
  QSignalSpy spy(&btn, &QPushButtonAsQRCode::textClicked);
  btn.click();
  QCOMPARE(spy.count(), 1);
}

void tst_ui::qrCodeButtonClickSignalCarriesText() {
  QPushButtonAsQRCode btn("payload");
  QSignalSpy spy(&btn, &QPushButtonAsQRCode::textClicked);
  btn.click();
  QCOMPARE(spy.count(), 1);
  QList<QVariant> args = spy.takeFirst();
  QCOMPARE(args.at(0).toString(), QString("payload"));
}

void tst_ui::qrCodeButtonClickAfterSetTextCarriesNewText() {
  QPushButtonAsQRCode btn("old");
  btn.setTextToCopy("new");
  QSignalSpy spy(&btn, &QPushButtonAsQRCode::textClicked);
  btn.click();
  QCOMPARE(spy.count(), 1);
  QList<QVariant> args = spy.takeFirst();
  QCOMPARE(args.at(0).toString(), QString("new"));
}

// ---- QPushButtonShowPassword tests ----

void tst_ui::showPasswordButtonInitialEchoMode() {
  QLineEdit line;
  line.setEchoMode(QLineEdit::Password);
  QPushButtonShowPassword btn(&line);
  // Initial state: echo mode should remain Password until button is clicked
  QCOMPARE(line.echoMode(), QLineEdit::Password);
}

void tst_ui::showPasswordButtonClickTogglesEchoMode() {
  QLineEdit line;
  line.setEchoMode(QLineEdit::Password);
  QPushButtonShowPassword btn(&line);
  // Click once: Password -> Normal
  btn.click();
  QCOMPARE(line.echoMode(), QLineEdit::Normal);
}

void tst_ui::showPasswordButtonDoubleClickRestoresEchoMode() {
  QLineEdit line;
  line.setEchoMode(QLineEdit::Password);
  QPushButtonShowPassword btn(&line);
  // Click once: Password -> Normal
  btn.click();
  QCOMPARE(line.echoMode(), QLineEdit::Normal);
  // Click again: Normal -> Password
  btn.click();
  QCOMPARE(line.echoMode(), QLineEdit::Password);
}

// ---- QProgressIndicator tests ----

void tst_ui::progressIndicatorDefaultNotAnimated() {
  QProgressIndicator indicator;
  QVERIFY(!indicator.isAnimated());
}

void tst_ui::progressIndicatorDefaultDelay() {
  QProgressIndicator indicator;
  QCOMPARE(indicator.animationDelay(), 40);
}

void tst_ui::progressIndicatorDefaultNotDisplayedWhenStopped() {
  QProgressIndicator indicator;
  QVERIFY(!indicator.isDisplayedWhenStopped());
}

void tst_ui::progressIndicatorDefaultColor() {
  QProgressIndicator indicator;
  QVERIFY(!indicator.color().isValid());
}

void tst_ui::progressIndicatorStartAnimation() {
  QProgressIndicator indicator;
  QVERIFY(!indicator.isAnimated());
  indicator.startAnimation();
  QVERIFY(indicator.isAnimated());
  indicator.stopAnimation();
}

void tst_ui::progressIndicatorStopAnimation() {
  QProgressIndicator indicator;
  indicator.startAnimation();
  QVERIFY(indicator.isAnimated());
  indicator.stopAnimation();
  QVERIFY(!indicator.isAnimated());
}

void tst_ui::progressIndicatorStartStopCycle() {
  QProgressIndicator indicator;
  indicator.startAnimation();
  QVERIFY(indicator.isAnimated());
  indicator.stopAnimation();
  QVERIFY(!indicator.isAnimated());
  indicator.startAnimation();
  QVERIFY(indicator.isAnimated());
  indicator.stopAnimation();
  QVERIFY(!indicator.isAnimated());
}

void tst_ui::progressIndicatorSetAnimationDelay() {
  QProgressIndicator indicator;
  indicator.setAnimationDelay(100);
  QCOMPARE(indicator.animationDelay(), 100);
}

void tst_ui::progressIndicatorSetDisplayedWhenStopped() {
  QProgressIndicator indicator;
  QVERIFY(!indicator.isDisplayedWhenStopped());
  indicator.setDisplayedWhenStopped(true);
  QVERIFY(indicator.isDisplayedWhenStopped());
  indicator.setDisplayedWhenStopped(false);
  QVERIFY(!indicator.isDisplayedWhenStopped());
}

void tst_ui::progressIndicatorSetColor() {
  QProgressIndicator indicator;
  QColor red(Qt::red);
  indicator.setColor(red);
  QCOMPARE(indicator.color(), red);
  indicator.setColor(QColor());
  QVERIFY(!indicator.color().isValid());
}

void tst_ui::progressIndicatorSizeHint() {
  QProgressIndicator indicator;
  QSize hint = indicator.sizeHint();
  QCOMPARE(hint, QSize(20, 20));
}

void tst_ui::progressIndicatorHeightForWidth() {
  QProgressIndicator indicator;
  QCOMPARE(indicator.heightForWidth(30), 30);
  QCOMPARE(indicator.heightForWidth(50), 50);
  QCOMPARE(indicator.heightForWidth(0), 0);
}

void tst_ui::progressIndicatorStopWhenNotRunningIsHarmless() {
  QProgressIndicator indicator;
  QVERIFY(!indicator.isAnimated());
  // Stopping when already stopped should not crash or change state
  indicator.stopAnimation();
  QVERIFY(!indicator.isAnimated());
}

void tst_ui::progressIndicatorStartTwiceDoesNotDuplicate() {
  QProgressIndicator indicator;
  indicator.startAnimation();
  QVERIFY(indicator.isAnimated());
  // Starting again when already running should remain animated without crash
  indicator.startAnimation();
  QVERIFY(indicator.isAnimated());
  indicator.stopAnimation();
  QVERIFY(!indicator.isAnimated());
}

namespace {

/**
 * @brief Paint the indicator at the given square size into a transparent
 * image, so what paintEvent() draws can be inspected pixel by pixel. render()
 * works on hidden widgets and the flags leave the window background out.
 */
auto renderIndicator(QProgressIndicator &indicator, int size) -> QImage {
  indicator.resize(size, size);
  QImage image(size, size, QImage::Format_ARGB32_Premultiplied);
  image.fill(Qt::transparent);
  indicator.render(&image, QPoint(), QRegion(), QWidget::RenderFlags());
  return image;
}

/**
 * @brief Whether any pixel of the image has been painted at all.
 */
auto hasOpaquePixel(const QImage &image) -> bool {
  for (int y = 0; y < image.height(); ++y) {
    for (int x = 0; x < image.width(); ++x) {
      if (qAlpha(image.pixel(x, y)) > 0) {
        return true;
      }
    }
  }
  return false;
}

/**
 * @brief Whether some fully opaque pixel has the given RGB colour: the
 * first capsule is drawn with alpha 1.0, so the chosen colour must appear
 * unblended somewhere.
 */
auto hasOpaquePixelOfColour(const QImage &image, const QColor &colour) -> bool {
  for (int y = 0; y < image.height(); ++y) {
    for (int x = 0; x < image.width(); ++x) {
      const QRgb px = image.pixel(x, y);
      if (qAlpha(px) == 255 && QColor(px).rgb() == colour.rgb()) {
        return true;
      }
    }
  }
  return false;
}

/**
 * @brief Write an executable /bin/sh script standing in for qrencode into
 * dir and point the (isolated) settings at it.
 * @return The script's path, empty when it could not be written.
 */
auto installFakeQrencode(const QTemporaryDir &dir, const QByteArray &body)
    -> QString {
  const QString path = QDir(dir.path()).filePath(QStringLiteral("qrencode"));
  QFile script(path);
  if (!script.open(QIODevice::WriteOnly | QIODevice::Text)) {
    return QString();
  }
  script.write("#!/bin/sh\n");
  script.write(body);
  script.close();
  if (!script.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                             QFile::ExeOwner)) {
    return QString();
  }
  AppSettings s = QtPassSettings::load();
  s.qrencodeExecutable = path;
  QtPassSettings::save(s);
  return path;
}

} // namespace

/**
 * @brief tst_ui::progressIndicatorPaintsNothingWhileStoppedByDefault pins the
 * early return in paintEvent(): a stopped indicator that is not displayed
 * when stopped leaves the widget untouched, so it disappears from the toolbar
 * between operations instead of showing a frozen spinner.
 */
void tst_ui::progressIndicatorPaintsNothingWhileStoppedByDefault() {
  QProgressIndicator indicator;
  QVERIFY(!indicator.isAnimated());
  QVERIFY(!indicator.isDisplayedWhenStopped());
  const QImage image = renderIndicator(indicator, 40);
  QVERIFY2(!hasOpaquePixel(image),
           "a stopped indicator must not paint anything by default");
}

/**
 * @brief tst_ui::progressIndicatorPaintsWhenStoppedIfDisplayedWhenStopped
 * pins that setDisplayedWhenStopped(true) makes the spinner visible even while
 * no animation is running.
 */
void tst_ui::progressIndicatorPaintsWhenStoppedIfDisplayedWhenStopped() {
  QProgressIndicator indicator;
  indicator.setDisplayedWhenStopped(true);
  QVERIFY(!indicator.isAnimated());
  const QImage image = renderIndicator(indicator, 40);
  QVERIFY2(hasOpaquePixel(image),
           "displayedWhenStopped must paint the spinner while stopped");
}

/**
 * @brief tst_ui::progressIndicatorPaintsCapsulesWhileAnimated pins the
 * geometry of the twelve capsules: something is drawn near the rim, nothing
 * in the hollow centre, for both the small (<= 32 px) and large capsule width
 * branch.
 */
void tst_ui::progressIndicatorPaintsCapsulesWhileAnimated() {
  QProgressIndicator indicator;
  indicator.startAnimation();
  QVERIFY(indicator.isAnimated());

  for (int size : {20, 64}) {
    const QImage image = renderIndicator(indicator, size);
    QVERIFY2(hasOpaquePixel(image),
             qPrintable(
                 QStringLiteral("size %1: spinner must be painted").arg(size)));
    // The capsules start at innerRadius = 0.38 * outerRadius from the centre,
    // so the very middle stays clear.
    const QRgb centre = image.pixel(size / 2, size / 2);
    QVERIFY2(
        qAlpha(centre) == 0,
        qPrintable(
            QStringLiteral("size %1: the centre must stay empty").arg(size)));
  }
  indicator.stopAnimation();
}

/**
 * @brief tst_ui::progressIndicatorPaintsInTheChosenColour pins that a valid
 * colour set through setColor() is what the capsules are drawn in.
 */
void tst_ui::progressIndicatorPaintsInTheChosenColour() {
  QProgressIndicator indicator;
  indicator.setDisplayedWhenStopped(true);
  const QColor paletteColour(0x12, 0x34, 0x56);
  QPalette palette = indicator.palette();
  palette.setColor(QPalette::WindowText, paletteColour);
  indicator.setPalette(palette);
  indicator.setColor(Qt::red);
  const QImage image = renderIndicator(indicator, 64);
  QVERIFY2(hasOpaquePixelOfColour(image, QColor(Qt::red)),
           "the leading capsule must be drawn fully opaque in the set colour");
  QVERIFY2(!hasOpaquePixelOfColour(image, paletteColour),
           "the palette text colour must not be used once a colour is set");
}

/**
 * @brief tst_ui::progressIndicatorPaintsInThePaletteColourByDefault pins the
 * fallback: with no colour set the spinner follows the palette's window text
 * colour, so it stays legible in both light and dark themes.
 */
void tst_ui::progressIndicatorPaintsInThePaletteColourByDefault() {
  QProgressIndicator indicator;
  indicator.setDisplayedWhenStopped(true);
  QPalette palette = indicator.palette();
  palette.setColor(QPalette::WindowText, QColor(0x12, 0x34, 0x56));
  indicator.setPalette(palette);
  QVERIFY(!indicator.color().isValid());
  const QImage image = renderIndicator(indicator, 64);
  QVERIFY2(hasOpaquePixelOfColour(image, QColor(0x12, 0x34, 0x56)),
           "without a colour the capsules follow palette().windowText()");
}

/**
 * @brief tst_ui::progressIndicatorSetAnimationDelayWhileRunningKeepsTicking
 * pins that changing the delay of a running spinner restarts its timer
 * rather than silently stopping the animation: the rendering keeps changing
 * afterwards and isAnimated() stays true.
 */
void tst_ui::progressIndicatorSetAnimationDelayWhileRunningKeepsTicking() {
  QProgressIndicator indicator;
  indicator.startAnimation();
  QVERIFY(indicator.isAnimated());
  indicator.setAnimationDelay(10);
  QCOMPARE(indicator.animationDelay(), 10);
  QVERIFY2(indicator.isAnimated(),
           "changing the delay must not stop a running animation");

  const QImage before = renderIndicator(indicator, 64);
  QVERIFY(hasOpaquePixel(before));
  // Each tick rotates the capsules by 30 degrees, so the picture changes.
  QTRY_VERIFY2(renderIndicator(indicator, 64) != before,
               "the timer must keep firing after setAnimationDelay()");
  indicator.stopAnimation();
  QVERIFY(!indicator.isAnimated());
}

// ---- QtPass::showTextAsQRCode tests ----

/**
 * @brief tst_ui::showTextAsQRCodeFeedsTextToQrencodeAndShowsItsImage pins the
 * success path: the text goes to qrencode's stdin, its PNG on stdout ends up
 * as the popup label's pixmap, the popup is shown modally and no status
 * message is emitted.
 */
void tst_ui::showTextAsQRCodeFeedsTextToQrencodeAndShowsItsImage() {
#ifdef Q_OS_WIN
  QSKIP("the stand-in qrencode is a shell script");
#else
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString pngPath = QDir(dir.path()).filePath(QStringLiteral("qr.png"));
  const QString stdinPath =
      QDir(dir.path()).filePath(QStringLiteral("stdin.txt"));
  QImage qr(23, 23, QImage::Format_RGB32);
  qr.fill(Qt::black);
  qr.setPixelColor(3, 3, Qt::white);
  QVERIFY(qr.save(pngPath, "PNG"));

  const QString exe =
      installFakeQrencode(dir, "cat > \"" + stdinPath.toUtf8() + "\"\ncat \"" +
                                   pngPath.toUtf8() + "\"\nexit 0\n");
  QVERIFY(!exe.isEmpty());

  QtPass qtpass;
  QSignalSpy status(&qtpass, &QtPass::statusMessage);

  // The popup runs a nested event loop; poke it closed from a timer once it
  // is up, remembering what it showed.
  QImage shown;
  bool popupSeen = false;
  QTimer poker;
  poker.setInterval(20);
  QObject::connect(&poker, &QTimer::timeout, [&]() {
    for (QWidget *w : QApplication::topLevelWidgets()) {
      auto *dialog = qobject_cast<QDialog *>(w);
      if (dialog == nullptr || dialog->windowType() != Qt::Popup ||
          !dialog->isVisible()) {
        continue;
      }
      auto *label = dialog->findChild<QLabel *>();
      if (label != nullptr) {
        shown = label->pixmap().toImage();
      }
      popupSeen = true;
      dialog->close();
      poker.stop();
    }
  });
  poker.start();
  // Never hang the suite if the popup is not found.
  QTimer::singleShot(10000, &poker, [&]() {
    for (QWidget *w : QApplication::topLevelWidgets()) {
      if (auto *dialog = qobject_cast<QDialog *>(w)) {
        dialog->close();
      }
    }
  });

  qtpass.showTextAsQRCode(QStringLiteral("hunter2\nline two"));
  poker.stop();

  QVERIFY2(popupSeen, "a visible popup dialog must have been exec()ed");
  // The bytes qrencode wrote to stdout are what the label shows, decoded.
  QCOMPARE(shown.size(), QSize(23, 23));
  QCOMPARE(shown.pixelColor(3, 3), QColor(Qt::white));
  QCOMPARE(shown.pixelColor(0, 0), QColor(Qt::black));
  QVERIFY2(status.isEmpty(), "no status message on success");

  QFile captured(stdinPath);
  QVERIFY(captured.open(QIODevice::ReadOnly));
  QCOMPARE(QString::fromUtf8(captured.readAll()),
           QStringLiteral("hunter2\nline two"));
#endif
}

/**
 * @brief tst_ui::showTextAsQRCodeReportsQrencodeStderr pins that a failing
 * qrencode's own error text (non-zero exit, something on stderr) is what the
 * status bar gets, verbatim.
 */
void tst_ui::showTextAsQRCodeReportsQrencodeStderr() {
#ifdef Q_OS_WIN
  QSKIP("the stand-in qrencode is a shell script");
#else
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  QVERIFY(!installFakeQrencode(dir, "cat > /dev/null\n"
                                    "echo 'too much data' >&2\n"
                                    "exit 1\n")
               .isEmpty());

  QtPass qtpass;
  QSignalSpy status(&qtpass, &QtPass::statusMessage);
  // Would block in QDialog::exec() if the error path were not taken.
  qtpass.showTextAsQRCode(QStringLiteral("hunter2"));

  QCOMPARE(status.count(), 1);
  QCOMPARE(status.first().at(0).toString().trimmed(),
           QStringLiteral("too much data"));
  QCOMPARE(status.first().at(1).toInt(), 2000);
#endif
}

/**
 * @brief tst_ui::showTextAsQRCodeReportsExitCodeWhenStderrIsEmpty pins the
 * fallback message for a silent failure: the exit code is named instead of
 * showing an empty status.
 */
void tst_ui::showTextAsQRCodeReportsExitCodeWhenStderrIsEmpty() {
#ifdef Q_OS_WIN
  QSKIP("the stand-in qrencode is a shell script");
#else
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  QVERIFY(!installFakeQrencode(dir, "cat > /dev/null\nexit 3\n").isEmpty());

  QtPass qtpass;
  QSignalSpy status(&qtpass, &QtPass::statusMessage);
  qtpass.showTextAsQRCode(QStringLiteral("hunter2"));

  QCOMPARE(status.count(), 1);
  QCOMPARE(status.first().at(0).toString(),
           QStringLiteral("qrencode exited with code 3"));
  QCOMPARE(status.first().at(1).toInt(), 2000);
#endif
}

/**
 * @brief tst_ui::showTextAsQRCodeReportsACrash pins that a qrencode killed by
 * a signal is reported as a crash and that its (meaningless) exit code is not
 * consulted.
 */
void tst_ui::showTextAsQRCodeReportsACrash() {
#ifdef Q_OS_WIN
  QSKIP("the stand-in qrencode is a shell script");
#else
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  QVERIFY(
      !installFakeQrencode(dir, "cat > /dev/null\nkill -SEGV $$\n").isEmpty());

  QtPass qtpass;
  QSignalSpy status(&qtpass, &QtPass::statusMessage);
  qtpass.showTextAsQRCode(QStringLiteral("hunter2"));

  QCOMPARE(status.count(), 1);
  QVERIFY2(status.first().at(0).toString() ==
               QStringLiteral("qrencode crashed"),
           qPrintable(QStringLiteral("status must report the crash, not an "
                                     "exit code: ") +
                      status.first().at(0).toString()));
  QCOMPARE(status.first().at(1).toInt(), 2000);
#endif
}

// ---- DeselectableTreeView tests ----

void tst_ui::deselectableTreeViewConstruction() {
  // Verify the view can be constructed and destroyed without issues
  QScopedPointer<DeselectableTreeView> view(new DeselectableTreeView(nullptr));
  QVERIFY(view != nullptr);
}

void tst_ui::deselectableTreeViewHasEmptyClickedSignal() {
  // Verify emptyClicked signal is connectable via QSignalSpy
  QScopedPointer<DeselectableTreeView> view(new DeselectableTreeView(nullptr));
  QSignalSpy spy(view.data(), &DeselectableTreeView::emptyClicked);
  QVERIFY(spy.isValid());
  // No click occurred yet, so count should be 0
  QCOMPARE(spy.count(), 0);
}

/// A release must return immediately. The old implementation spun
/// QCoreApplication::processEvents for 200 ms inside mouseReleaseEvent, which
/// delayed every click — and therefore every decrypt — by that much.
void tst_ui::deselectableTreeViewClickDoesNotBlock() {
  DeselectableTreeView view(nullptr);
  QStandardItemModel model(2, 1);
  model.setItem(0, 0, new QStandardItem(QStringLiteral("one")));
  model.setItem(1, 0, new QStandardItem(QStringLiteral("two")));
  view.setModel(&model);
  view.resize(200, 100);

  const QModelIndex first = model.index(0, 0);
  view.selectionModel()->select(first, QItemSelectionModel::Select);
  const QPoint pos = view.visualRect(first).center();

  QElapsedTimer timer;
  timer.start();
  QTest::mousePress(view.viewport(), Qt::LeftButton, Qt::NoModifier, pos);
  QTest::mouseRelease(view.viewport(), Qt::LeftButton, Qt::NoModifier, pos);
  const qint64 elapsed = timer.elapsed();

  QVERIFY2(elapsed < 100,
           qPrintable(QStringLiteral("a click took %1 ms").arg(elapsed)));
}

/// Clicking an already-selected item clears the selection once the platform's
/// double-click interval has passed without a second click.
void tst_ui::deselectableTreeViewClearsSelectionAfterDoubleClickInterval() {
  DeselectableTreeView view(nullptr);
  QStandardItemModel model(1, 1);
  model.setItem(0, 0, new QStandardItem(QStringLiteral("one")));
  view.setModel(&model);
  view.resize(200, 100);

  const QModelIndex first = model.index(0, 0);
  view.selectionModel()->select(first, QItemSelectionModel::Select);
  QVERIFY(view.selectionModel()->isSelected(first));

  QSignalSpy spy(&view, &DeselectableTreeView::emptyClicked);
  const QPoint pos = view.visualRect(first).center();
  QTest::mousePress(view.viewport(), Qt::LeftButton, Qt::NoModifier, pos);
  QTest::mouseRelease(view.viewport(), Qt::LeftButton, Qt::NoModifier, pos);

  QVERIFY2(spy.wait(5000), "emptyClicked should fire after the interval");
  QVERIFY(!view.selectionModel()->isSelected(first));
}

/// A click on the arrow in front of a selected folder opens or closes the
/// folder and leaves it selected: for QTreeView that click is not a click on
/// the row, though indexAt() names the row there. Deselected, the folder was
/// no longer what Users, Add and the other folder actions went by.
void tst_ui::deselectableTreeViewArrowClickKeepsSelection() {
  DeselectableTreeView view(nullptr);
  QStandardItemModel model;
  auto *folder = new QStandardItem(QStringLiteral("folder"));
  folder->appendRow(new QStandardItem(QStringLiteral("entry")));
  model.appendRow(folder);
  view.setModel(&model);
  view.resize(200, 100);

  const QModelIndex row = model.index(0, 0);
  view.selectionModel()->setCurrentIndex(row,
                                         QItemSelectionModel::ClearAndSelect);
  QVERIFY(view.selectionModel()->isSelected(row));

  QSignalSpy spy(&view, &DeselectableTreeView::emptyClicked);
  const int wait =
      QGuiApplication::styleHints()->mouseDoubleClickInterval() + 300;
  const QRect rect = view.visualRect(row);
  const QPoint arrow(rect.left() - view.indentation() / 2, rect.center().y());
  QCOMPARE(view.indexAt(arrow), row);

  QTest::mousePress(view.viewport(), Qt::LeftButton, Qt::NoModifier, arrow);
  QTest::mouseRelease(view.viewport(), Qt::LeftButton, Qt::NoModifier, arrow);
  QVERIFY(view.isExpanded(row));
  QVERIFY2(!spy.wait(wait), "opening a folder by its arrow deselected it");
  QVERIFY(view.selectionModel()->isSelected(row));
  QCOMPARE(view.currentIndex(), row);

  QTest::mousePress(view.viewport(), Qt::LeftButton, Qt::NoModifier, arrow);
  QTest::mouseRelease(view.viewport(), Qt::LeftButton, Qt::NoModifier, arrow);
  QVERIFY(!view.isExpanded(row));
  QVERIFY2(!spy.wait(wait), "closing a folder by its arrow deselected it");
  QVERIFY(view.selectionModel()->isSelected(row));

  // A click on the name of the selected folder still deselects it.
  const QPoint name = rect.center();
  QTest::mousePress(view.viewport(), Qt::LeftButton, Qt::NoModifier, name);
  QTest::mouseRelease(view.viewport(), Qt::LeftButton, Qt::NoModifier, name);
  QVERIFY2(spy.wait(5000), "a click on the name must still deselect");
  QVERIFY(!view.selectionModel()->isSelected(row));
}

/// The released row is followed when what clicked() runs changes the model
/// (a message box for a link, the file system model reloading meanwhile): a
/// plain index then named another row, or memory that was gone.
void tst_ui::deselectableTreeViewFollowsTheRowAClickHandlerMoves() {
  DeselectableTreeView view(nullptr);
  QStandardItemModel model(1, 1);
  model.setItem(0, 0, new QStandardItem(QStringLiteral("one")));
  view.setModel(&model);
  view.resize(200, 100);

  const QModelIndex first = model.index(0, 0);
  view.selectionModel()->select(first, QItemSelectionModel::Select);
  connect(&view, &QTreeView::clicked, &view, [&model] {
    model.insertRow(0, new QStandardItem(QStringLiteral("new")));
  });

  QSignalSpy spy(&view, &DeselectableTreeView::emptyClicked);
  const QPoint pos = view.visualRect(first).center();
  QTest::mousePress(view.viewport(), Qt::LeftButton, Qt::NoModifier, pos);
  QTest::mouseRelease(view.viewport(), Qt::LeftButton, Qt::NoModifier, pos);

  QVERIFY2(spy.wait(5000),
           "the selected row moved down, and its deselect must still run");
  QCOMPARE(model.item(1)->text(), QStringLiteral("one"));
  QVERIFY(!view.selectionModel()->isSelected(model.index(1, 0)));
}

/// A double-click opens the editor, so it must cancel the pending deselect.
void tst_ui::deselectableTreeViewDoubleClickKeepsSelection() {
  DeselectableTreeView view(nullptr);
  QStandardItemModel model(1, 1);
  model.setItem(0, 0, new QStandardItem(QStringLiteral("one")));
  view.setModel(&model);
  view.resize(200, 100);

  const QModelIndex first = model.index(0, 0);
  view.selectionModel()->select(first, QItemSelectionModel::Select);

  QSignalSpy spy(&view, &DeselectableTreeView::emptyClicked);
  const QPoint pos = view.visualRect(first).center();
  QTest::mousePress(view.viewport(), Qt::LeftButton, Qt::NoModifier, pos);
  QTest::mouseRelease(view.viewport(), Qt::LeftButton, Qt::NoModifier, pos);
  QTest::mouseDClick(view.viewport(), Qt::LeftButton, Qt::NoModifier, pos);

  // Wait out the interval: nothing may be cleared.
  QTest::qWait(QGuiApplication::styleHints()->mouseDoubleClickInterval() + 200);
  QCOMPARE(spy.count(), 0);
  QVERIFY(view.selectionModel()->isSelected(first));
}

/// Clicking a selected item and then another item before the interval passes
/// must not clear the new selection: the pending deselect belongs to the
/// first click and has to be cancelled by the second press.
void tst_ui::deselectableTreeViewSecondClickCancelsPendingDeselect() {
  DeselectableTreeView view(nullptr);
  QStandardItemModel model(2, 1);
  model.setItem(0, 0, new QStandardItem(QStringLiteral("one")));
  model.setItem(1, 0, new QStandardItem(QStringLiteral("two")));
  view.setModel(&model);
  view.resize(200, 200);

  const QModelIndex first = model.index(0, 0);
  const QModelIndex second = model.index(1, 0);
  view.selectionModel()->select(first, QItemSelectionModel::Select);

  QSignalSpy spy(&view, &DeselectableTreeView::emptyClicked);
  const QPoint firstPos = view.visualRect(first).center();
  QTest::mousePress(view.viewport(), Qt::LeftButton, Qt::NoModifier, firstPos);
  QTest::mouseRelease(view.viewport(), Qt::LeftButton, Qt::NoModifier,
                      firstPos);

  // Second click on a different row, before the pending deselect fires.
  const QPoint secondPos = view.visualRect(second).center();
  QTest::mousePress(view.viewport(), Qt::LeftButton, Qt::NoModifier, secondPos);
  QTest::mouseRelease(view.viewport(), Qt::LeftButton, Qt::NoModifier,
                      secondPos);

  QTest::qWait(QGuiApplication::styleHints()->mouseDoubleClickInterval() + 200);
  QCOMPARE(spy.count(), 0);
  QVERIFY2(view.selectionModel()->isSelected(second),
           "the second row must stay selected");
}

/**
 * @brief A click on the selected row deselects it one double-click
 *        interval later, and MainWindow then clears the search results
 *        too. When the tree was hidden in that time (a search ended and
 *        its results took the tree's place), the click is forgotten: the
 *        results went with it.
 */
void tst_ui::deselectableTreeViewForgetsAClickWhenHidden() {
  QStyleHints *hints = QGuiApplication::styleHints();
  const auto restoreInterval =
      qScopeGuard([hints, was = hints->mouseDoubleClickInterval()] {
        hints->setMouseDoubleClickInterval(was);
      });
  hints->setMouseDoubleClickInterval(200);
  DeselectableTreeView view(nullptr);
  QStandardItemModel model(3, 1);
  view.setModel(&model);
  view.show();
  QVERIFY(QTest::qWaitForWindowExposed(&view));
  QSignalSpy emptyClicked(&view, &DeselectableTreeView::emptyClicked);
  const QPoint onRow = view.visualRect(model.index(1, 0)).center();

  view.setCurrentIndex(model.index(1, 0));
  QTest::mouseClick(view.viewport(), Qt::LeftButton, Qt::NoModifier, onRow);
  view.hide();
  QTest::qWait(300);
  QCOMPARE(emptyClicked.count(), 0);
  QCOMPARE(view.currentIndex(), model.index(1, 0));
  // Shown, the same click deselects the row.
  view.show();
  QVERIFY(QTest::qWaitForWindowExposed(&view));
  QTest::mouseClick(view.viewport(), Qt::LeftButton, Qt::NoModifier, onRow);
  QTRY_COMPARE(emptyClicked.count(), 1);
  QVERIFY(!view.currentIndex().isValid());
}

/**
 * @brief A list, a menu or a dialog lies over the view and goes away with
 *        a click. The second click of a double-click reaches the view
 *        (as the second press of a double-click it never saw the first of
 *        when what lay there is part of the window, as a plain press when
 *        it was a window of its own),
 *        followed by moves with the button held and a release. None of it
 *        may select, click, double-click or drag a row, nor a third click
 *        or a right-click at that spot. A click somewhere else, or after
 *        an interval, is an ordinary click.
 */
void tst_ui::strayClickGuardDropsTheRestOfADoubleClickThatBeganElsewhere() {
  GuardedTree t;
  QVERIFY(QTest::qWaitForWindowExposed(&t.frame));
  QVERIFY(t.fits());
  const QStyleHints *hints = QGuiApplication::styleHints();
  const int interval = hints->mouseDoubleClickInterval();
  const int reach = hints->mouseDoubleClickDistance();
  QCOMPARE(interval, GuardedTree::kInterval);
  QSignalSpy clicked(&t.view, &QTreeView::clicked);
  QSignalSpy doubleClicked(&t.view, &QTreeView::doubleClicked);

  // The window coming up is no change under the pointer: a click at once
  // is taken.
  QTest::mouseClick(t.rows(), Qt::LeftButton, Qt::NoModifier,
                    t.view.visualRect(t.index(5)).center());
  QCOMPARE(clicked.count(), 1);
  clicked.clear();
  t.view.setCurrentIndex(t.index(0));

  // First click: on what lies over row 1. The press made long before was
  // on row 5, far from here: with it a move of one pixel starts a drag of
  // the selected row.
  sendClick(&t.over, t.at(1), 1000);
  sendMouse(t.rows(), QEvent::MouseButtonDblClick, t.at(1), Qt::LeftButton,
            Qt::LeftButton, 130);
  sendMouse(t.rows(), QEvent::MouseMove, t.at(1) + QPoint(1, 0), Qt::NoButton,
            Qt::LeftButton, 10);
  sendMouse(t.rows(), QEvent::MouseMove, t.at(1) + QPoint(2, 1), Qt::NoButton,
            Qt::LeftButton, 10);
  sendMouse(t.rows(), QEvent::MouseButtonRelease, t.at(1) + QPoint(2, 1),
            Qt::LeftButton, Qt::NoButton, 10);
  QVERIFY2(t.view.drags == 0, "a drag of the selected entry began");
  QCOMPARE(doubleClicked.count(), 0);
  QCOMPARE(clicked.count(), 0);
  QCOMPARE(t.view.currentIndex(), t.index(0));
  QVERIFY(!t.view.selectionModel()->isSelected(t.index(1)));
  // A move with no button held is no part of a gesture: the view gets it.
  t.view.setMouseTracking(true);
  QSignalSpy entered(&t.view, &QAbstractItemView::entered);
  sendMouse(t.rows(), QEvent::MouseMove, t.at(3), Qt::NoButton, Qt::NoButton,
            10);
  QCOMPARE(entered.count(), 1);
  t.view.setMouseTracking(false);

  // A third and a fourth click at that spot belong to the series, and so
  // does a right-click with its menu, also where the menu comes with the
  // release.
  t.view.setContextMenuPolicy(Qt::CustomContextMenu);
  QSignalSpy menu(&t.view, &QWidget::customContextMenuRequested);
  sendClick(t.rows(), t.at(1) + QPoint(reach, 0), 130);
  sendClick(t.rows(), t.at(1), 130);
  QContextMenuEvent byMouse(QContextMenuEvent::Mouse,
                            t.rows()->mapFromGlobal(t.at(1)), t.at(1));
  sendMouse(t.rows(), QEvent::MouseButtonPress, t.at(1), Qt::RightButton,
            Qt::RightButton, 130);
  QApplication::sendEvent(t.rows(), &byMouse);
  sendMouse(t.rows(), QEvent::MouseButtonRelease, t.at(1), Qt::RightButton,
            Qt::NoButton, 3000);
  QApplication::sendEvent(t.rows(), &byMouse);
  QCOMPARE(clicked.count(), 0);
  QCOMPARE(menu.count(), 0);
  QCOMPARE(t.view.currentIndex(), t.index(0));
  // The menu key is no click.
  QContextMenuEvent byKey(QContextMenuEvent::Keyboard,
                          t.rows()->mapFromGlobal(t.at(0)), t.at(0));
  QApplication::sendEvent(t.rows(), &byKey);
  QCOMPARE(menu.count(), 1);

  // The series ended with that pause: the next click is for the row.
  sendClick(t.rows(), t.at(1), 100);
  QCOMPARE(clicked.count(), 1);
  QCOMPARE(t.view.currentIndex(), t.index(1));
  // So is a double-click the view saw both presses of, and its menu.
  sendClick(t.rows(), t.at(1), 100, QEvent::MouseButtonDblClick);
  QCOMPARE(doubleClicked.count(), 1);
  QCOMPARE(doubleClicked.first().first().toModelIndex(), t.index(1));
  sendMouse(t.rows(), QEvent::MouseButtonPress, t.at(1), Qt::RightButton,
            Qt::RightButton, 1000);
  QApplication::sendEvent(t.rows(), &byMouse);
  sendMouse(t.rows(), QEvent::MouseButtonRelease, t.at(1), Qt::RightButton,
            Qt::NoButton, 20);
  QCOMPARE(menu.count(), 2);
  // Where the menu comes with the release, it comes after it.
  sendMouse(t.rows(), QEvent::MouseButtonPress, t.at(1), Qt::RightButton,
            Qt::RightButton, 1000);
  sendMouse(t.rows(), QEvent::MouseButtonRelease, t.at(1), Qt::RightButton,
            Qt::NoButton, 20);
  QApplication::sendEvent(t.rows(), &byMouse);
  QCOMPARE(menu.count(), 3);
  // A drag the view saw the press of still starts.
  sendMouse(t.rows(), QEvent::MouseButtonPress, t.at(1), Qt::LeftButton,
            Qt::LeftButton, 1000);
  for (int step = 1; step <= 3; ++step) {
    sendMouse(t.rows(), QEvent::MouseMove, t.at(1) + QPoint(0, 20 * step),
              Qt::NoButton, Qt::LeftButton, 10);
  }
  sendMouse(t.rows(), QEvent::MouseButtonRelease, t.at(4), Qt::LeftButton,
            Qt::NoButton, 10);
  QCOMPARE(t.view.drags, 1);

  // Where: a click on the view right after one on what lies over it, but
  // on another row, is a click the user moved the pointer for.
  clicked.clear();
  sendClick(&t.over, t.at(1), 1000);
  sendClick(t.rows(), t.at(4), 130);
  QCOMPARE(clicked.count(), 1);
  QCOMPARE(t.view.currentIndex(), t.index(4));
  // One double-click distance away is the same spot; a pixel more is not.
  sendClick(&t.over, t.at(2), 1000);
  sendClick(t.rows(), t.at(2) + QPoint(reach + 1, 0), 130);
  QCOMPARE(clicked.count(), 2);
  QCOMPARE(t.view.currentIndex(), t.index(2));
  sendClick(&t.over, t.at(3), 1000);
  sendClick(t.rows(), t.at(3) + QPoint(0, reach), 130);
  QCOMPARE(clicked.count(), 2);
  QCOMPARE(t.view.currentIndex(), t.index(2));
  // A finger is given the room Qt gives a tap; a mouse is not.
  const int tap = hints->touchDoubleTapDistance();
  if (tap > reach) {
    const QPointingDevice finger(QStringLiteral("finger"), 77,
                                 QInputDevice::DeviceType::TouchScreen,
                                 QPointingDevice::PointerType::Finger,
                                 QInputDevice::Capability::Position, 1, 0);
    sendClick(&t.over, t.at(5), 1000, QEvent::MouseButtonPress, &finger);
    sendClick(t.rows(), t.at(5) + QPoint(tap, 0), 130, QEvent::MouseButtonPress,
              &finger);
    QCOMPARE(clicked.count(), 2);
    sendClick(&t.over, t.at(5), 1000, QEvent::MouseButtonPress, &finger);
    sendClick(t.rows(), t.at(5) + QPoint(tap + 1, 0), 130,
              QEvent::MouseButtonPress, &finger);
    QCOMPARE(clicked.count(), 3);
    sendClick(&t.over, t.at(2), 1000);
    sendClick(t.rows(), t.at(2) + QPoint(tap, 0), 130);
    QCOMPARE(clicked.count(), 4);
    clicked.clear();
    sendClick(t.rows(), t.at(2), 1000);
    sendClick(t.rows(), t.at(2), 1000);
    QCOMPARE(clicked.count(), 2);
  }
  // When: press to press. One interval is no double-click any more, a
  // millisecond less is one.
  sendClick(&t.over, t.at(3), 1000);
  sendClick(t.rows(), t.at(3), interval - 20);
  QCOMPARE(clicked.count(), 3);
  QCOMPARE(t.view.currentIndex(), t.index(3));
  sendClick(&t.over, t.at(5), 1000);
  sendClick(t.rows(), t.at(5), interval - 21);
  QCOMPARE(clicked.count(), 3);
  QCOMPARE(t.view.currentIndex(), t.index(3));
  // What Qt hands on as the second press of a double-click is one: Qt has
  // measured.
  sendClick(&t.over, t.at(5), 1000);
  sendClick(t.rows(), t.at(5), 5000, QEvent::MouseButtonDblClick);
  QCOMPARE(doubleClicked.count(), 1);
  QCOMPARE(clicked.count(), 3);

  // A press that closes a popup is sent once more, to what lay under the
  // popup: one press, and the view's. Its double-click is the view's too.
  sendMouse(&t.over, QEvent::MouseButtonPress, t.at(0), Qt::LeftButton,
            Qt::LeftButton, 1000);
  sendClick(t.rows(), t.at(0), 0);
  QCOMPARE(clicked.count(), 4);
  QCOMPARE(t.view.currentIndex(), t.index(0));
  sendClick(t.rows(), t.at(0), 100, QEvent::MouseButtonDblClick);
  QCOMPARE(doubleClicked.count(), 2);
  // With a release in between they are two presses, also with one time
  // stamp: software can click that fast.
  sendMouse(&t.over, QEvent::MouseButtonPress, t.at(4), Qt::LeftButton,
            Qt::LeftButton, 1000);
  sendMouse(&t.over, QEvent::MouseButtonRelease, t.at(4), Qt::LeftButton,
            Qt::NoButton, 0);
  sendMouse(t.rows(), QEvent::MouseButtonPress, t.at(4), Qt::LeftButton,
            Qt::LeftButton, 0);
  sendMouse(t.rows(), QEvent::MouseButtonRelease, t.at(4), Qt::LeftButton,
            Qt::NoButton, 0);
  QCOMPARE(clicked.count(), 4);
  QCOMPARE(t.view.currentIndex(), t.index(0));
  // A press outside a popup only closes it. Nothing lay over that spot:
  // the click right after it there is for the row.
  QWidget popup;
  popup.setGeometry(QRect(t.at(5) + QPoint(3000, 3000), QSize(40, 40)));
  sendClick(&popup, t.at(4), 1000);
  sendClick(t.rows(), t.at(4), 130);
  QCOMPARE(clicked.count(), 5);
  QCOMPARE(t.view.currentIndex(), t.index(4));
  t.view.setCurrentIndex(t.index(0));

  // A second button during a gesture shares its fate: dropped with it,
  // and the click after it as well ...
  clicked.clear();
  const auto twoButtons = [&t](int after) {
    sendMouse(t.rows(), QEvent::MouseButtonPress, t.at(2), Qt::LeftButton,
              Qt::LeftButton, after);
    sendMouse(t.rows(), QEvent::MouseButtonPress, t.at(2), Qt::RightButton,
              Qt::LeftButton | Qt::RightButton, 20);
    sendMouse(t.rows(), QEvent::MouseButtonRelease, t.at(2), Qt::RightButton,
              Qt::LeftButton, 20);
    sendMouse(t.rows(), QEvent::MouseButtonRelease, t.at(2), Qt::LeftButton,
              Qt::NoButton, 20);
  };
  sendClick(&t.over, t.at(2), 1000);
  twoButtons(130);
  sendClick(t.rows(), t.at(2), 130);
  QCOMPARE(clicked.count(), 0);
  QCOMPARE(t.view.currentIndex(), t.index(0));
  // ... and taken with it: the release of the first button is the click.
  twoButtons(1000);
  QCOMPARE(clicked.count(), 1);
  QCOMPARE(t.view.currentIndex(), t.index(2));
}

/**
 * @brief settle() says that what lies under the pointer has changed. A
 *        click right after it was aimed at what lay there before. So was a
 *        click made within an interval of the click before the change,
 *        however long the application took to handle it: while a large
 *        store is listed, the second click of a double-click waits for
 *        longer than an interval.
 */
void tst_ui::strayClickGuardGoesByWhenAPressWasMade() {
  GuardedTree t;
  QVERIFY(QTest::qWaitForWindowExposed(&t.frame));
  QVERIFY(t.fits());
  const int interval =
      QGuiApplication::styleHints()->mouseDoubleClickInterval();
  QSignalSpy clicked(&t.view, &QTreeView::clicked);

  // Other rows came up (a search ended, a timer put the tree back): a
  // click now, with none before it, is not for them.
  t.guard->settle();
  sendClick(t.rows(), t.at(1), 100000);
  QCOMPARE(clicked.count(), 0);
  QVERIFY(t.view.currentIndex() != t.index(1));
  // Once they have been there for an interval, it is.
  QTest::qWait(interval + 100);
  sendClick(t.rows(), t.at(1), 100000);
  QCOMPARE(clicked.count(), 1);
  QCOMPARE(t.view.currentIndex(), t.index(1));

  // The rows change between two clicks, and the second is handled long
  // after the change. It was made 150 ms after the first: not for the new
  // rows, wherever it lands.
  sendClick(t.rows(), t.at(2), 100000);
  QCOMPARE(clicked.count(), 2);
  t.guard->settle();
  QTest::qWait(interval + 100);
  sendClick(t.rows(), t.at(4), 130);
  QCOMPARE(clicked.count(), 2);
  QCOMPARE(t.view.currentIndex(), t.index(2));
  // The one after that, an interval later by its own stamp, is a click.
  sendClick(t.rows(), t.at(4), interval);
  QCOMPARE(clicked.count(), 3);
  QCOMPARE(t.view.currentIndex(), t.index(4));
  // With no change in between, a fast click on another row is one too.
  sendClick(t.rows(), t.at(3), 130);
  QCOMPARE(clicked.count(), 4);
  QCOMPARE(t.view.currentIndex(), t.index(3));

  // Events without a time stamp go by when they are handled.
  clicked.clear();
  sendClick(&t.over, t.at(0), -1);
  sendClick(t.rows(), t.at(0), -1);
  QCOMPARE(clicked.count(), 0);
  QTest::qWait(interval + 100);
  sendClick(&t.over, t.at(0), -1);
  QTest::qWait(interval + 100);
  sendClick(t.rows(), t.at(0), -1);
  QCOMPARE(clicked.count(), 1);
  QCOMPARE(t.view.currentIndex(), t.index(0));

  // One press with a stamp and one without: no two stamps to compare, so
  // by the clock, either way round.
  QTest::qWait(interval + 100);
  sendClick(&t.over, t.at(3), GuardedTree::kPause);
  sendClick(t.rows(), t.at(3), -1);
  QCOMPARE(clicked.count(), 1);
  QTest::qWait(interval + 100);
  sendClick(&t.over, t.at(3), -1);
  sendClick(t.rows(), t.at(3), 10 * GuardedTree::kPause);
  QCOMPARE(clicked.count(), 1);
  // A stamp that runs backwards says nothing of "within an interval".
  QTest::qWait(interval + 100);
  sendClick(&t.over, t.at(3), GuardedTree::kPause);
  QTest::lastMouseTimestamp -= interval;
  sendClick(t.rows(), t.at(3), 0);
  QTest::lastMouseTimestamp += interval;
  QCOMPARE(clicked.count(), 2);
  QCOMPARE(t.view.currentIndex(), t.index(3));
}

/**
 * @brief A press made while the view is disabled (an operation runs) does
 *        not reach it. Its release, once the view is enabled again, counted
 *        as a click on the row pressed last. The press does not make the
 *        click after it a stray one. The same for a press whose release
 *        comes after the view was hidden and shown: no click, and the view
 *        does not wait for that release for ever.
 */
void tst_ui::strayClickGuardDropsAReleaseWithoutItsPress() {
  GuardedTree t;
  QVERIFY(QTest::qWaitForWindowExposed(&t.frame));
  QVERIFY(t.fits());
  QSignalSpy clicked(&t.view, &QTreeView::clicked);

  // The row pressed last, which a lone release would count as clicked.
  sendClick(t.rows(), t.at(1), 1000);
  QCOMPARE(clicked.count(), 1);
  clicked.clear();

  // What a disabled view does not take goes to what holds it, as ever.
  PressCounter framePresses;
  t.frame.installEventFilter(&framePresses);
  t.view.setEnabled(false);
  sendMouse(t.rows(), QEvent::MouseButtonPress, t.at(1), Qt::LeftButton,
            Qt::LeftButton, 1000);
  QCOMPARE(framePresses.count, 1);
  t.view.setEnabled(true);
  sendMouse(t.rows(), QEvent::MouseMove, t.at(1) + QPoint(1, 0), Qt::NoButton,
            Qt::LeftButton, 10);
  sendMouse(t.rows(), QEvent::MouseButtonRelease, t.at(1), Qt::LeftButton,
            Qt::NoButton, 10);
  QVERIFY2(clicked.isEmpty(), "a release without its press was a click");
  // A disabled view hands the press on to its parents. It stays one press,
  // on the view: the click right after it, on that row, is taken.
  sendClick(t.rows(), t.at(1), 130);
  QCOMPARE(clicked.count(), 1);
  // The same without time stamps ...
  t.view.setEnabled(false);
  sendClick(t.rows(), t.at(2), -1);
  t.view.setEnabled(true);
  sendClick(t.rows(), t.at(2), -1);
  QCOMPARE(clicked.count(), 2);
  QCOMPARE(t.view.currentIndex(), t.index(2));
  // ... and when Qt makes a double-click of the two.
  t.view.setEnabled(false);
  sendClick(t.rows(), t.at(3), 1000);
  t.view.setEnabled(true);
  sendClick(t.rows(), t.at(3), 130, QEvent::MouseButtonDblClick);
  QVERIFY2(t.view.currentIndex() == t.index(3),
           "the click after a press on the disabled view was lost");
  clicked.clear();

  // A release alone, its press gone with a widget that was hidden under
  // the pointer: no click on the row pressed last either.
  sendMouse(t.rows(), QEvent::MouseButtonRelease, t.at(3), Qt::LeftButton,
            Qt::NoButton, 1000);
  QVERIFY2(clicked.isEmpty(), "a release alone was a click");

  // Pressed on the selected row and moved a pixel, which is the start of
  // a drag for the view; then hidden and shown again before the release.
  sendMouse(t.rows(), QEvent::MouseButtonPress, t.at(3), Qt::LeftButton,
            Qt::LeftButton, 1000);
  sendMouse(t.rows(), QEvent::MouseMove, t.at(3) + QPoint(1, 0), Qt::NoButton,
            Qt::LeftButton, 10);
  t.view.hide();
  t.view.show();
  QCoreApplication::processEvents();
  sendMouse(t.rows(), QEvent::MouseButtonRelease, t.at(3), Qt::LeftButton,
            Qt::NoButton, 10);
  QVERIFY2(clicked.isEmpty(), "a release after hide and show was a click");
  // The view is not left waiting for that release: the next click counts.
  sendClick(t.rows(), t.at(4), 1000);
  QCOMPARE(clicked.count(), 1);
  QCOMPARE(t.view.currentIndex(), t.index(4));
  QCOMPARE(t.view.drags, 0);

  // A right press opens a menu, and the menu gets the release and the
  // click on one of its items. A release that reaches the view after that
  // is not the end of the right-click: no click on its row.
  clicked.clear();
  sendMouse(t.rows(), QEvent::MouseButtonPress, t.at(2), Qt::RightButton,
            Qt::RightButton, 1000);
  sendClick(&t.over, t.at(2) + QPoint(30, 40), 1000);
  sendMouse(t.rows(), QEvent::MouseButtonRelease, t.at(2), Qt::LeftButton,
            Qt::NoButton, 1000);
  QVERIFY2(clicked.isEmpty(), "a release after a menu was a click");
  // Hidden with a right press down: the menu that comes with the release
  // is not one for the rows shown next.
  t.view.setContextMenuPolicy(Qt::CustomContextMenu);
  QSignalSpy menu(&t.view, &QWidget::customContextMenuRequested);
  sendMouse(t.rows(), QEvent::MouseButtonPress, t.at(2), Qt::RightButton,
            Qt::RightButton, 1000);
  t.view.hide();
  t.view.show();
  QCoreApplication::processEvents();
  QContextMenuEvent byMouse(QContextMenuEvent::Mouse,
                            t.rows()->mapFromGlobal(t.at(2)), t.at(2));
  QApplication::sendEvent(t.rows(), &byMouse);
  QCOMPARE(menu.count(), 0);

  // A press that names another button as held, with no gesture on the
  // view, is judged as any press: it is no part of one that was dropped.
  t.guard->settle();
  sendClick(t.rows(), t.at(3), 1000);
  QTest::qWait(GuardedTree::kInterval + 100);
  const int before = clicked.count();
  for (int i = 0; i < 2; ++i) {
    sendMouse(t.rows(), QEvent::MouseButtonPress, t.at(4), Qt::LeftButton,
              Qt::LeftButton | Qt::BackButton, 1000);
    sendMouse(t.rows(), QEvent::MouseButtonRelease, t.at(4), Qt::LeftButton,
              Qt::BackButton, 20);
    QCOMPARE(clicked.count(), before + 1 + i);
  }
  QCOMPARE(t.view.currentIndex(), t.index(4));
  // So is one that names no button at all.
  sendMouse(t.rows(), QEvent::MouseButtonPress, t.at(5), Qt::LeftButton,
            Qt::NoButton, 1000);
  sendMouse(t.rows(), QEvent::MouseButtonRelease, t.at(5), Qt::LeftButton,
            Qt::NoButton, 20);
  QCOMPARE(clicked.count(), before + 3);
  QCOMPARE(t.view.currentIndex(), t.index(5));
}

/**
 * @brief A click that comes too soon after settle() does nothing, and the
 *        user clicks again. That click is one, unless Qt hands it on as
 *        the second of a double-click: then it is dropped with the first,
 *        and the one after it is a click. A series that began on something
 *        else stays dropped to its end.
 */
void tst_ui::strayClickGuardLetsAClickAgainThrough() {
  GuardedTree t;
  QVERIFY(QTest::qWaitForWindowExposed(&t.frame));
  QVERIFY(t.fits());
  const int interval = GuardedTree::kInterval;
  const int pause = GuardedTree::kPause;
  QSignalSpy clicked(&t.view, &QTreeView::clicked);
  QSignalSpy doubleClicked(&t.view, &QTreeView::doubleClicked);

  // "Too soon" is by the clock, and lasts: a while after settle() a click
  // is still not taken, whatever its time stamp says. With an interval no
  // stall of the machine outlasts.
  QStyleHints *hints = QGuiApplication::styleHints();
  hints->setMouseDoubleClickInterval(50 * interval);
  t.guard->settle();
  QTest::qWait(interval / 4);
  sendClick(t.rows(), t.at(1), pause);
  hints->setMouseDoubleClickInterval(interval);
  QCOMPARE(clicked.count(), 0);
  // The click again, which Qt calls the second of a double-click: the
  // rest of a gesture that was not taken.
  QTest::qWait(interval);
  sendClick(t.rows(), t.at(1), 130, QEvent::MouseButtonDblClick);
  QCOMPARE(clicked.count(), 0);
  QCOMPARE(doubleClicked.count(), 0);
  QVERIFY(t.view.currentIndex() != t.index(1));
  // The one after that is a click, at that spot and at once.
  sendClick(t.rows(), t.at(1), 130);
  QCOMPARE(clicked.count(), 1);
  QCOMPARE(t.view.currentIndex(), t.index(1));

  // A click again that Qt hands on as a plain press is one at once.
  t.guard->settle();
  sendClick(t.rows(), t.at(2), pause);
  QCOMPARE(clicked.count(), 1);
  QTest::qWait(interval + 100);
  sendClick(t.rows(), t.at(2), 130);
  QCOMPARE(clicked.count(), 2);
  QCOMPARE(t.view.currentIndex(), t.index(2));

  // Not so when the first click went to what lay there: the second is
  // too soon as well, and the third is still part of that series.
  sendClick(&t.over, t.at(3), pause);
  t.guard->settle();
  sendClick(t.rows(), t.at(3), 130, QEvent::MouseButtonDblClick);
  QTest::qWait(interval + 100);
  sendClick(t.rows(), t.at(3), 130);
  QCOMPARE(clicked.count(), 2);
  QCOMPARE(t.view.currentIndex(), t.index(2));

  // A second button shares the fate of a press that came too soon,
  // however late it is pressed itself.
  t.guard->settle();
  sendMouse(t.rows(), QEvent::MouseButtonPress, t.at(4), Qt::LeftButton,
            Qt::LeftButton, pause);
  QTest::qWait(interval + 100);
  sendMouse(t.rows(), QEvent::MouseButtonPress, t.at(4), Qt::RightButton,
            Qt::LeftButton | Qt::RightButton, pause);
  sendMouse(t.rows(), QEvent::MouseButtonRelease, t.at(4), Qt::RightButton,
            Qt::LeftButton, 20);
  sendMouse(t.rows(), QEvent::MouseButtonRelease, t.at(4), Qt::LeftButton,
            Qt::NoButton, 20);
  QCOMPARE(clicked.count(), 2);
  QCOMPARE(t.view.currentIndex(), t.index(2));
  // And hands it on: the second press of a double-click after the two.
  sendClick(t.rows(), t.at(4), 130, QEvent::MouseButtonDblClick);
  QCOMPARE(clicked.count(), 2);
  sendClick(t.rows(), t.at(4), 130);
  QCOMPARE(clicked.count(), 3);
  QCOMPARE(t.view.currentIndex(), t.index(4));

  // The application is busy after settle() for longer than the interval:
  // a press that waited for it is handled late, and is too soon all the
  // same.
  QTest::qWait(interval + 100);
  t.guard->settle();
  QThread::msleep(interval + 100);
  sendClick(t.rows(), t.at(5), pause);
  QCOMPARE(clicked.count(), 3);
  // The interval runs from when the application is free again.
  QTest::qWait(interval + 100);
  t.guard->settle();
  QThread::msleep(interval + 100);
  QCoreApplication::processEvents();
  sendClick(t.rows(), t.at(5), pause);
  QCOMPARE(clicked.count(), 3);
  QTest::qWait(interval + 100);
  sendClick(t.rows(), t.at(5), pause);
  QCOMPARE(clicked.count(), 4);
  QCOMPARE(t.view.currentIndex(), t.index(5));
}

/**
 * @brief The view's own rows change under the pointer between the two
 *        clicks of a double-click: the store was listed again, or a filter
 *        was applied. Nobody calls settle() for that. The second click is
 *        for the row that lay there; on the row now there it decrypted
 *        another entry.
 */
void tst_ui::strayClickGuardKnowsTheRowUnderThePointer() {
  GuardedTree t;
  QVERIFY(QTest::qWaitForWindowExposed(&t.frame));
  QVERIFY(t.fits());
  const int pause = GuardedTree::kPause;
  QSignalSpy clicked(&t.view, &QTreeView::clicked);
  QSignalSpy doubleClicked(&t.view, &QTreeView::doubleClicked);

  // A row goes, and the next one moves up under the pointer.
  const QPoint spot = t.at(2);
  sendClick(t.rows(), spot, pause);
  QCOMPARE(clicked.count(), 1);
  const QPersistentModelIndex first = t.view.currentIndex();
  t.model.removeRow(0);
  QVERIFY(t.view.indexAt(t.rows()->mapFromGlobal(spot)) != first);
  sendClick(t.rows(), spot, 130, QEvent::MouseButtonDblClick);
  QCOMPARE(doubleClicked.count(), 0);
  QCOMPARE(clicked.count(), 1);
  QCOMPARE(QPersistentModelIndex(t.view.currentIndex()), first);
  // The same for a plain press, and for all rows made anew.
  sendClick(t.rows(), spot, pause);
  QCOMPARE(clicked.count(), 2);
  t.model.clear();
  t.fill();
  sendClick(t.rows(), spot, 130);
  QCOMPARE(clicked.count(), 2);
  QVERIFY(!t.view.currentIndex().isValid());
  // After a pause the row there is the one the user sees.
  sendClick(t.rows(), spot, pause);
  QCOMPARE(clicked.count(), 3);
  QCOMPARE(t.view.currentIndex(), t.index(2));

  // Rows that change somewhere else leave the double-click alone.
  t.model.appendRow(new QStandardItem(QStringLiteral("late")));
  sendClick(t.rows(), spot, 130, QEvent::MouseButtonDblClick);
  QCOMPARE(doubleClicked.count(), 1);
  QCOMPARE(doubleClicked.first().first().toModelIndex(), t.index(2));

  // No row changed, and the second click lies just across the line
  // between two rows: it is a click on the row it is on.
  const QRect upper = t.view.visualRect(t.index(3));
  const QPoint above =
      t.rows()->mapToGlobal(QPoint(upper.center().x(), upper.bottom()));
  const QPoint below = above + QPoint(0, 2);
  QCOMPARE(t.view.indexAt(t.rows()->mapFromGlobal(above)), t.index(3));
  QCOMPARE(t.view.indexAt(t.rows()->mapFromGlobal(below)), t.index(4));
  sendClick(t.rows(), above, pause);
  QCOMPARE(t.view.currentIndex(), t.index(3));
  sendClick(t.rows(), below, 130, QEvent::MouseButtonDblClick);
  QCOMPARE(t.view.currentIndex(), t.index(4));
  sendClick(t.rows(), above, pause);
  sendClick(t.rows(), below, 130);
  QCOMPARE(t.view.currentIndex(), t.index(4));
}

/**
 * @brief Two guarded views, as the tree and the search results. A press
 *        that one guard drops never reaches the other guard as an event;
 *        it must know of it all the same, or the second press of that
 *        double-click is taken by the view that comes up in its place.
 */
void tst_ui::strayClickGuardsShareWhatTheySee() {
  {
    // What they share ends with the last of them: a press on what lay
    // over a view that is gone says nothing of the next view.
    GuardedTree gone;
    QVERIFY(QTest::qWaitForWindowExposed(&gone.frame));
    sendClick(&gone.over, gone.at(1), GuardedTree::kPause);
  }
  GuardedTree t;
  QVERIFY(QTest::qWaitForWindowExposed(&t.frame));
  QVERIFY(t.fits());
  const int pause = GuardedTree::kPause;
  QSignalSpy clicked(&t.view, &QTreeView::clicked);
  sendClick(t.rows(), t.at(1), 130, QEvent::MouseButtonDblClick);
  QCOMPARE(t.view.currentIndex(), t.index(1));
  clicked.clear();
  {
    // A guard that comes and goes while others live changes nothing of
    // it: not the presses, not the clock the ones without a stamp go by.
    QTest::qWait(50);
    sendClick(&t.over, t.at(0), -1);
    QTreeView passing;
    new StrayClickGuard(&passing);
  }
  sendClick(t.rows(), t.at(0), -1);
  QCOMPARE(clicked.count(), 0);
  QCOMPARE(t.view.currentIndex(), t.index(1));
  QTest::qWait(GuardedTree::kInterval + 100);
  // Made after the first, as the results are: its guard is asked first.
  QTreeView results;
  QStandardItemModel lines(6, 1);
  results.setModel(&lines);
  results.setGeometry(QRect(t.view.mapToGlobal(QPoint(0, 0)), t.view.size()));
  auto *resultGuard = new StrayClickGuard(&results);
  results.show();
  QVERIFY(QTest::qWaitForWindowExposed(&results));
  QWidget *resultRows = results.viewport();
  QVERIFY(resultRows->rect().contains(resultRows->mapFromGlobal(t.at(1))));
  QSignalSpy resultClicked(&results, &QTreeView::clicked);

  // The results came up under the pointer: the first press is too soon
  // for them, and their guard drops it.
  sendClick(t.rows(), t.at(5), pause);
  QCOMPARE(clicked.count(), 1);
  resultGuard->settle();
  sendClick(resultRows, t.at(1), pause);
  QCOMPARE(resultClicked.count(), 0);
  // The tree is back in their place for the second press.
  sendClick(t.rows(), t.at(1), 130, QEvent::MouseButtonDblClick);
  QCOMPARE(clicked.count(), 1);
  QCOMPARE(t.view.currentIndex(), t.index(5));
  // A press the other view took is one that went elsewhere too.
  QTest::qWait(GuardedTree::kInterval + 100);
  sendClick(resultRows, t.at(2), pause);
  QCOMPARE(resultClicked.count(), 1);
  sendClick(t.rows(), t.at(2), 130);
  QCOMPARE(clicked.count(), 1);
  // Also as the second press of a double-click, which Qt has measured:
  // nothing else says that these two belong together.
  sendClick(resultRows, t.at(4), pause);
  QCOMPARE(resultClicked.count(), 2);
  sendClick(t.rows(), t.at(4), 5000, QEvent::MouseButtonDblClick);
  QCOMPARE(clicked.count(), 1);
  QCOMPARE(t.view.currentIndex(), t.index(5));
  // And the other way round.
  sendClick(t.rows(), t.at(3), pause);
  QCOMPARE(clicked.count(), 2);
  sendClick(resultRows, t.at(3), 130);
  QCOMPARE(resultClicked.count(), 2);

  // The tree took a press and never saw its release. The press after it
  // is one the results' guard drops, so the tree's guard gets no event for
  // it: the release that comes then is no click on the tree all the same.
  QTest::qWait(GuardedTree::kInterval + 100);
  sendMouse(t.rows(), QEvent::MouseButtonPress, t.at(0), Qt::LeftButton,
            Qt::LeftButton, pause);
  resultGuard->settle();
  sendClick(resultRows, t.at(0), pause);
  QCOMPARE(resultClicked.count(), 2);
  sendMouse(t.rows(), QEvent::MouseButtonRelease, t.at(0), Qt::LeftButton,
            Qt::NoButton, 20);
  QCOMPARE(clicked.count(), 2);
}

/**
 * @brief The other tests make each event by hand, and so pick what kind
 *        the second press is. Here Qt delivers: clicks on the window, as
 *        the platform reports them. The second click of a double-click
 *        whose first hid what lay over the view, a third, and a click
 *        right after one on a menu item over the view: none is a click on
 *        a row.
 */
void tst_ui::strayClickGuardDropsWhatQtDeliversAfterAClickElsewhere() {
  GuardedTree t;
  QVERIFY(QTest::qWaitForWindowExposed(&t.frame));
  QVERIFY(t.fits());
  const int pause = GuardedTree::kPause;
  QSignalSpy clicked(&t.view, &QTreeView::clicked);
  QSignalSpy doubleClicked(&t.view, &QTreeView::doubleClicked);
  QWindow *window = t.frame.windowHandle();
  QVERIFY(window != nullptr);
  const auto click = [&](const QPoint &global) {
    QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                      t.frame.mapFromGlobal(global), 50);
    QCoreApplication::processEvents();
  };

  HidesOnPress cover(&t.frame);
  cover.setGeometry(t.frame.rect());
  cover.show();
  cover.raise();
  QCoreApplication::processEvents();
  click(t.at(1));
  QVERIFY(cover.isHidden());
  click(t.at(1));
  click(t.at(1));
  QCOMPARE(clicked.count(), 0);
  QCOMPARE(doubleClicked.count(), 0);
  // The view may have the focus by now, and with it a current row of its
  // own choosing: the first.
  QVERIFY(t.view.currentIndex() != t.index(1));
  // After a pause the same clicks are for the row: a click, a
  // double-click.
  QTest::lastMouseTimestamp += pause;
  click(t.at(1));
  QCOMPARE(clicked.count(), 1);
  QCOMPARE(t.view.currentIndex(), t.index(1));
  click(t.at(1));
  QCOMPARE(doubleClicked.count(), 1);

  // A menu over the view: the click on its item closes it, and the next
  // one at that spot goes to the window under it.
  QTest::lastMouseTimestamp += pause;
  clicked.clear();
  QMenu menu(&t.frame);
  QAction *item = menu.addAction(QStringLiteral("an item of the menu"));
  menu.popup(t.at(3) - QPoint(20, 6));
  QVERIFY(QTest::qWaitForWindowExposed(&menu));
  const QPoint onItem = menu.mapToGlobal(menu.actionGeometry(item).center());
  if (!t.rows()->rect().contains(t.rows()->mapFromGlobal(onItem)) ||
      !t.view.indexAt(t.rows()->mapFromGlobal(onItem)).isValid()) {
    menu.hide();
    QSKIP("the platform put the menu beside the rows");
  }
  QSignalSpy triggered(item, &QAction::triggered);
  QTest::mouseClick(menu.windowHandle(), Qt::LeftButton, Qt::NoModifier,
                    menu.actionGeometry(item).center(), 50);
  QCoreApplication::processEvents();
  QCOMPARE(triggered.count(), 1);
  QVERIFY(menu.isHidden());
  click(onItem);
  QCOMPARE(clicked.count(), 0);
  QCOMPARE(t.view.currentIndex(), t.index(1));
  QTest::lastMouseTimestamp += pause;
  click(onItem);
  QCOMPARE(clicked.count(), 1);
}

QTEST_MAIN(tst_ui)
#include "tst_ui.moc"
