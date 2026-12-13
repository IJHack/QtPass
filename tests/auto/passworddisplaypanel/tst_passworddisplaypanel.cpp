// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include <QtTest>

#include <QAccessible>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDrag>
#include <QElapsedTimer>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QSignalSpy>
#include <QStyle>
#include <QStyleFactory>
#include <QTextBrowser>
#include <QTextDocument>
#include <QVBoxLayout>
#include <QWidget>
#include <memory>

#include "../../../src/appsettings.h"
#include "../../../src/filecontent.h"
#include "../../../src/otpcodewidget.h"
#include "../../../src/passworddisplaypanel.h"
#include "../../../src/qpushbuttonasqrcode.h"
#include "../../../src/qpushbuttonshowpassword.h"
#include "../../../src/qpushbuttonwithclipboard.h"
#include "../../../src/secrettextbrowser.h"
#include "../../../src/totp.h"
#include "../../../src/util.h"

class tst_passworddisplaypanel : public QObject {
  Q_OBJECT

  QWidget *m_parent = nullptr;
  QGridLayout *m_grid = nullptr;
  QVBoxLayout *m_container = nullptr;
  PasswordDisplayPanel *m_panel = nullptr;

private Q_SLOTS:
  void init();
  void cleanup();
  void displayFieldsAddsRows();
  void secretFieldsHideWithThePassword();
  void templateMarkedFieldsHideWithThePassword();
  void aValueIsShownAsOneBlock();
  void aLongUnbrokenValueWrapsAnywhere();
  void aLongFieldNameIsShownShort();
  void manyMarkedNamesAreLookedUpAtOnce();
  void hideEveryFieldHidesThemAll();
  void fieldNamesArePlainText();
  void doubleClickOnARowAsksForEdit();
  void displayFieldsSkipsEmptyPassword();
  void clearRemovesAllRows();
  void clearDefersARowWhileADragIsInProgress();
  void otpFieldRendersLiveCodeInPlace();
  void otpFieldNeverShowsTheSecret();
  void otpFieldSuppressedWhenSupportDisabled();
  void otpConfigFromBodyIsAppended();
  void invalidOtpConfigRendersPlaceholder();
  void otpCodeMatchesRfcVectorForPinnedTime();
  void otpCountdownIsABarThatShrinks();
  void otpCountdownShowsTheSecondsBesideTheBar();
  void otpCountdownHasRoomForALongStep();
  void otpCountdownMirrorsInARightToLeftLayout();
  void otpCountdownTakesItsColoursFromThePalette();
  void otpCountdownKeepsItsColourInAnInactiveWindow();
  void otpCountdownFollowsAPaletteChange();
  void otpCountdownLooksTheSameInEveryStyle();
  void otpCountdownIsANamedProgressBarToAssistiveTools();
  void otpCopyButtonEmitsCurrentCode();
  void otpRowHonoursClipboardNever();
  void aShownSecretIsNeverALink();
  void otpRowSurvivesClearWithoutCrashing();
  void duplicateOtpFieldsRenderOneRow();
  void currentOtpCodeReturnsDisplayedCode();
  void currentOtpCodeEmptyWithoutOtpRow();
  void currentOtpCodeEmptyAfterClear();
  void otpUriAsPasswordIsNeverRendered();
  void otpUriInDifferentlyNamedFieldIsNeverRendered();
  void iconOnlyFieldButtonsAreNamed();
  void fieldValueRendersHtmlSpecialsVerbatim_data();
  void fieldValueRendersHtmlSpecialsVerbatim();
  void visiblePasswordRendersHtmlSpecialsVerbatim();
  void passwordRowKeepsSurroundingWhitespace();
  void fieldValueWithUrlStillLinksAndEscapes();
  void fieldValueWithUrlKeepsItsWhiteSpace();
  void longRunsOfSpacesAreCutForDisplayOnly();
  void fieldValueWithNonWebUrlGetsNoAnchor_data();
  void fieldValueWithNonWebUrlGetsNoAnchor();
  void fieldValueLinksOnlyTheLaunchableUrl();
  void fieldLinkCopyGoesThroughCopyRequested();
  void browserMenuFindsTheLinkInsideAFrame_data();
  void browserMenuFindsTheLinkInsideAFrame();
  void urlButtonToolTipShowsUrlVerbatim_data();
  void urlButtonToolTipShowsUrlVerbatim();

private:
  [[nodiscard]] auto otpWidgetAt(int row) const -> OtpCodeWidget *;
  [[nodiscard]] auto browserAt(int row) const -> QTextBrowser *;
  [[nodiscard]] auto urlButtonAt(int row) const -> QPushButton *;
};

void tst_passworddisplaypanel::init() {
  m_parent = new QWidget;
  m_grid = new QGridLayout;
  m_container = new QVBoxLayout(m_parent);
  m_container->addLayout(m_grid);
  m_panel = new PasswordDisplayPanel(m_grid, m_container, m_parent);
}

void tst_passworddisplaypanel::cleanup() {
  delete m_panel;
  m_panel = nullptr;
  delete m_parent;
  m_parent = nullptr;
  m_grid = nullptr;
  m_container = nullptr;
}

void tst_passworddisplaypanel::displayFieldsAddsRows() {
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"url", "https://example.org"}}, s);
  // Two fields (password + url), each a label + value widget => 4 grid items.
  QCOMPARE(m_grid->count(), 4);
}

/**
 * @brief With "Hide password", the other secrets an entry holds (a PIN, an
 *        API key) are behind the eye button too, and get no URL button;
 *        other fields stay as they are. With other secrets switched off
 *        only the password is; without "Hide password", nothing is.
 */
void tst_passworddisplaypanel::secretFieldsHideWithThePassword() {
  const NamedValues fields{
      {QStringLiteral("pin"), QStringLiteral("1234")},
      {QStringLiteral("API key"), QStringLiteral("https://example.org/k")},
      {QStringLiteral("keyboard layout"), QStringLiteral("dvorak")},
      {QStringLiteral("url"), QStringLiteral("https://example.org")}};
  const auto hidden = [this](const QString &name) {
    const auto *edit = m_parent->findChild<QLineEdit *>(name);
    return edit != nullptr && edit->echoMode() == QLineEdit::Password;
  };
  AppSettings s;
  s.hidePassword = true;
  m_panel->displayFields(QStringLiteral("secret"), fields, s);
  QVERIFY(hidden(QStringLiteral("Password")));
  QVERIFY(hidden(QStringLiteral("pin")));
  QVERIFY(hidden(QStringLiteral("API key")));
  QVERIFY(!hidden(QStringLiteral("keyboard layout")));
  QVERIFY(!hidden(QStringLiteral("url")));
  const auto countUrlButtons = [this]() {
    int buttons = 0;
    for (int row = 0; row < m_grid->rowCount(); ++row) {
      buttons += urlButtonAt(row) != nullptr ? 1 : 0;
    }
    return buttons;
  };
  QCOMPARE(countUrlButtons(), 1); // the url field's, not the hidden API key's

  // Other secrets switched off: only the password, as in 1.8.
  m_panel->clear();
  s.hideSecretFields = false;
  m_panel->displayFields(QStringLiteral("secret"), fields, s);
  QVERIFY(hidden(QStringLiteral("Password")));
  QVERIFY(!hidden(QStringLiteral("pin")));
  QVERIFY(!hidden(QStringLiteral("API key")));

  // Shown in plain view, a secret field keeps its link: the API key's
  // button is back next to the url's.
  QCOMPARE(countUrlButtons(), 2);

  m_panel->clear();
  s.hidePassword = false;
  s.hideSecretFields = true;
  m_panel->displayFields(QStringLiteral("secret"), fields, s);
  QVERIFY(!hidden(QStringLiteral("pin")));
  QVERIFY(!hidden(QStringLiteral("API key")));
  QCOMPARE(countUrlButtons(), 2);
}

/**
 * @brief A field a template marks secret is hidden with the password, by its
 *        whole name in any case, also with "Also hide other secrets" off;
 *        a name that only holds it is not. Without "Hide password" the mark
 *        does nothing.
 */
void tst_passworddisplaypanel::templateMarkedFieldsHideWithThePassword() {
  const NamedValues fields{
      {QStringLiteral("iban"), QStringLiteral("NL00BANK0123456789")},
      {QStringLiteral("iban owner"), QStringLiteral("A. Jansen")},
      {QStringLiteral("login"), QStringLiteral("ajansen")}};
  const auto hidden = [this](const QString &name) {
    const auto *edit = m_parent->findChild<QLineEdit *>(name);
    return edit != nullptr && edit->echoMode() == QLineEdit::Password;
  };
  m_panel->setMarkedSecrets({QStringLiteral("IBAN")});
  AppSettings s;
  s.hidePassword = true;
  s.hideSecretFields = false;
  m_panel->displayFields(QStringLiteral("secret"), fields, s);
  QVERIFY(hidden(QStringLiteral("Password")));
  QVERIFY2(hidden(QStringLiteral("iban")), "marked, in another case");
  QVERIFY2(!hidden(QStringLiteral("iban owner")), "a whole name, not a word");
  QVERIFY(!hidden(QStringLiteral("login")));

  m_panel->clear();
  s.hidePassword = false;
  m_panel->displayFields(QStringLiteral("secret"), fields, s);
  QVERIFY(!hidden(QStringLiteral("iban")));
}

/**
 * @brief A store's .templates may mark thousands of names secret, and every
 * field line of an entry asks isSecret(): each answer is a lookup, not a
 * scan of every mark, so a co-writer's marks and a long entry cannot freeze
 * the window (scan finding ANT-2026-Q7ZADQ8F). Any case still matches,
 * beyond ASCII too, by case folding as before.
 */
void tst_passworddisplaypanel::manyMarkedNamesAreLookedUpAtOnce() {
  QStringList marks;
  for (int i = 0; i < 10000; ++i) {
    marks << QString::number(i, 16);
  }
  marks << QStringLiteral("ÄRZTEKAMMER") << QStringLiteral("\u00B5g");
  m_panel->setMarkedSecrets(marks);
  AppSettings s;
  s.hidePassword = true;
  s.hideSecretFields = false;
  QVERIFY(m_panel->isSecret(QStringLiteral("ärztekammer"), s));
  QVERIFY(m_panel->isSecret(QStringLiteral("FFF"), s));
  QVERIFY2(
      m_panel->isSecret(QStringLiteral("\u039CG"), s),
      "the micro sign folds to the Greek mu, as a compare in any case does");
  QVERIFY(!m_panel->isSecret(QStringLiteral("note"), s));

  QElapsedTimer timer;
  timer.start();
  int found = 0;
  for (int i = 0; i < 50000; ++i) {
    found += m_panel->isSecret(QStringLiteral("note"), s) ? 1 : 0;
  }
  QCOMPARE(found, 0);
  QVERIFY2(timer.elapsed() < 1000,
           qPrintable(QString::number(timer.elapsed())));
}

/**
 * @brief A value row is one line: a carriage return, U+2029 or a frame mark
 * in the value made a block each, millions for a crafted password line
 * (scan finding ANT-2026-PJR4L456).
 */
void tst_passworddisplaypanel::aValueIsShownAsOneBlock() {
  const QString password =
      QStringLiteral("a\rb\u2029c\uFDD0d\uFDD1").repeated(1000);
  AppSettings s;
  s.hidePassword = false;
  m_panel->displayFields(password, NamedValues{}, s);
  SecretTextBrowser *value = nullptr;
  for (int i = 0; i < m_grid->count() && value == nullptr; ++i) {
    if (QWidget *w = m_grid->itemAt(i)->widget()) {
      value = w->findChild<SecretTextBrowser *>();
    }
  }
  QVERIFY(value != nullptr);
  QCOMPARE(value->document()->blockCount(), 1);
}

/**
 * @brief A value of hundreds of thousands of letters in a row wraps anywhere
 * and lays out at once: at word boundaries Qt took seconds, quadratic in the
 * run (scan finding ANT-2026-0RRSZ1YR). A value of words keeps word wrap.
 */
void tst_passworddisplaypanel::aLongUnbrokenValueWrapsAnywhere() {
  const auto valueRow = [this]() -> SecretTextBrowser * {
    for (int i = 0; i < m_grid->count(); ++i) {
      if (QWidget *w = m_grid->itemAt(i)->widget()) {
        if (auto *b = w->findChild<SecretTextBrowser *>()) {
          return b;
        }
      }
    }
    return nullptr;
  };
  AppSettings s;
  s.hidePassword = false;
  m_panel->displayFields(QStringLiteral("a few words"), NamedValues{}, s);
  SecretTextBrowser *value = valueRow();
  QVERIFY(value != nullptr);
  QCOMPARE(value->wordWrapMode(), QTextOption::WrapAtWordBoundaryOrAnywhere);

  m_panel->clear();
  m_panel->displayFields(QString(400000, QLatin1Char('a')), NamedValues{}, s);
  value = valueRow();
  QVERIFY(value != nullptr);
  QCOMPARE(value->wordWrapMode(), QTextOption::WrapAnywhere);
  value->resize(600, 26);
  QElapsedTimer timer;
  timer.start();
  value->document()->setTextWidth(600);
  (void)value->document()->size();
  QVERIFY2(timer.elapsed() < 2000,
           qPrintable(QString::number(timer.elapsed())));
}

/**
 * @brief A field name of tens of thousands of characters and line breaks is
 * shown on one short line: the label sized the main window to hundreds of
 * thousands of pixels (scan finding ANT-2026-MRD4LUFB).
 */
void tst_passworddisplaypanel::aLongFieldNameIsShownShort() {
  const QString name =
      QString(60000, QLatin1Char('W')) + QString(60, QChar(0x2028));
  AppSettings s;
  s.hidePassword = false;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{name, QStringLiteral("x")}}, s);
  bool found = false;
  for (const QLabel *label : m_parent->findChildren<QLabel *>()) {
    if (label->text().startsWith(QStringLiteral("WWWW"))) {
      found = true;
      QVERIFY2(label->text().size() <= Util::kMaxShownName,
               qPrintable(QString::number(label->text().size())));
      QVERIFY(!label->text().contains(QChar(0x2028)));
    }
  }
  QVERIFY2(found, "the field's label is shown");
}

/**
 * @brief "Hide every field" puts every field behind the eye button, with no
 *        link button, the url's included; only with "Hide password". An
 *        unusable OTP configuration's message stays readable.
 */
void tst_passworddisplaypanel::hideEveryFieldHidesThemAll() {
  const NamedValues fields{
      {QStringLiteral("login"), QStringLiteral("ajansen")},
      {QStringLiteral("url"), QStringLiteral("https://example.org")},
      {QStringLiteral("OTP"), QStringLiteral("not base32!")}};
  const auto hidden = [this](const QString &name) {
    const auto *edit = m_parent->findChild<QLineEdit *>(name);
    return edit != nullptr && edit->echoMode() == QLineEdit::Password;
  };
  const auto urlButtons = [this]() {
    int buttons = 0;
    for (int row = 0; row < m_grid->rowCount(); ++row) {
      buttons += urlButtonAt(row) != nullptr ? 1 : 0;
    }
    return buttons;
  };
  AppSettings s;
  s.hidePassword = true;
  s.hideSecretFields = false;
  s.hideAllFields = true;
  m_panel->displayFields(QStringLiteral("secret"), fields, s,
                         QStringLiteral("not base32!"));
  QVERIFY(hidden(QStringLiteral("Password")));
  QVERIFY(hidden(QStringLiteral("login")));
  QVERIFY(hidden(QStringLiteral("url")));
  QCOMPARE(urlButtons(), 0);
  QVERIFY2(!hidden(QStringLiteral("OTP code")),
           "the OTP message is not a value to hide");

  m_panel->clear();
  s.hidePassword = false;
  m_panel->displayFields(QStringLiteral("secret"), fields, s);
  QVERIFY(!hidden(QStringLiteral("login")));
  QCOMPARE(urlButtons(), 1);
}

/**
 * @brief A field name comes from the entry, which other writers of a shared
 * store control: as rich text, <img src="/dev/zero"> would have Qt read
 * that file without end. Names are shown as the text they are.
 */
void tst_passworddisplaypanel::fieldNamesArePlainText() {
  AppSettings s;
  const QString name = QStringLiteral("<img src=\"/nonexistent\">");
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{name, QStringLiteral("v")}}, s);
  bool found = false;
  const auto labels = m_parent->findChildren<QLabel *>();
  for (const QLabel *label : labels) {
    if (label->text() == name) {
      found = true;
      QCOMPARE(label->textFormat(), Qt::PlainText);
    }
  }
  QVERIFY2(found, "the field's label shows the name as it is");
}

/**
 * @brief A double-click on a field's label or on its value asks the window
 *        to open the editor; a single click does not.
 */
void tst_passworddisplaypanel::doubleClickOnARowAsksForEdit() {
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"url", "https://example.org"}}, s);
  m_parent->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_parent));
  QSignalSpy spy(m_panel, &PasswordDisplayPanel::editRequested);

  QWidget *label = m_grid->itemAtPosition(1, 0)->widget();
  QWidget *frame = m_grid->itemAtPosition(1, 1)->widget();
  QVERIFY(label != nullptr && frame != nullptr);
  QTest::mouseClick(label, Qt::LeftButton);
  QCOMPARE(spy.count(), 0);
  QTest::mouseDClick(label, Qt::LeftButton);
  QCOMPARE(spy.count(), 1);
  auto *browser = frame->findChild<QTextBrowser *>();
  QVERIFY2(browser != nullptr, "the value is shown in a text browser");
  QTest::mouseDClick(browser->viewport(), Qt::LeftButton);
  QCOMPARE(spy.count(), 2);
}

void tst_passworddisplaypanel::displayFieldsSkipsEmptyPassword() {
  AppSettings s;
  m_panel->displayFields(QString(), NamedValues{}, s);
  QVERIFY2(m_grid->count() == 0,
           "An empty password with no fields must leave the grid empty");
}

void tst_passworddisplaypanel::clearRemovesAllRows() {
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"), NamedValues{}, s);
  QVERIFY2(m_grid->count() > 0, "precondition: grid populated");
  m_panel->clear();
  QVERIFY2(m_grid->count() == 0, "clear() must remove every grid row");
}

// A field value can be dragged out of the panel; the drag runs QDrag::exec()
// inside the value widget's own mouse handler, and clear() can be reached from
// that nested loop. Deleting the row then frees it under its own handler and
// crashes. clear() must keep such a row alive (hidden) until its QDrag is gone.
void tst_passworddisplaypanel::clearDefersARowWhileADragIsInProgress() {
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"), NamedValues{}, s);
  QVERIFY2(m_grid->count() > 0, "precondition: grid populated");

  // The row that holds the password value, and its value widget.
  QPointer<QWidget> row;
  SecretTextBrowser *value = nullptr;
  for (int i = 0; i < m_grid->count() && !value; ++i) {
    QWidget *w = m_grid->itemAt(i)->widget();
    if (w == nullptr) {
      continue;
    }
    if (auto *b = w->findChild<SecretTextBrowser *>()) {
      row = w;
      value = b;
    }
  }
  QVERIFY2(value != nullptr, "a value widget to drag must exist");

  // A drag in progress: Qt parents the QDrag to its source widget.
  QPointer<QDrag> drag = new QDrag(value);

  m_panel->clear();

  QVERIFY2(m_grid->count() == 0, "clear() still empties the grid");
  // Deliver any deferred deletions now, while the drag is still alive: a plain
  // hide()+deleteLater() would drop the row here, so this proves the row is
  // held by the drag-destruction connection, not merely deferred.
  QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
  QVERIFY2(!row.isNull(),
           "a row with a drag in progress must not be deleted under the drag");
  QVERIFY2(row->isHidden(), "the deferred row must be hidden");

  // The drag ends: Qt destroys the QDrag, and the row is then deleted.
  delete drag;
  QTRY_VERIFY2(row.isNull(), "the row must be deleted once its drag is gone");
}

/// RFC 6238 appendix B seed, so a pinned time has a published expected code.
static const QString kOtpUri = QStringLiteral(
    "otpauth://totp/Example:alice?secret=GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ&"
    "issuer=Example&digits=6&period=30");
/// The base32 secret embedded in kOtpUri, used for leak assertions.
static const QString kOtpSecret =
    QStringLiteral("GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ");

auto tst_passworddisplaypanel::otpWidgetAt(int row) const -> OtpCodeWidget * {
  QLayoutItem *item = m_grid->itemAtPosition(row, 1);
  if (item == nullptr || item->widget() == nullptr) {
    return nullptr;
  }
  return item->widget()->findChild<OtpCodeWidget *>();
}

/**
 * @brief Collect everything the grid exposes to the user for a given widget.
 *
 * Must cover every sink addField() writes a value into, not just QLabel:
 * field values go into a QTextBrowser (or a QLineEdit for the password) and the
 * copy payload lives inside QPushButtonWithClipboard. An earlier version read
 * only QLabel::text() and toolTip(), which made the "secret is never shown"
 * assertions pass even with the suppression removed entirely.
 */
static auto widgetText(const QWidget *widget) -> QString {
  QString text = widget->toolTip();
  if (const auto *label = qobject_cast<const QLabel *>(widget)) {
    text += label->text();
  } else if (const auto *browser = qobject_cast<const QTextBrowser *>(widget)) {
    text += browser->toPlainText();
    text += browser->toHtml();
  } else if (const auto *edit = qobject_cast<const QLineEdit *>(widget)) {
    text += edit->text();
  } else if (const auto *copy =
                 qobject_cast<const QPushButtonWithClipboard *>(widget)) {
    text += copy->getTextToCopy();
  }
  return text;
}

/// Collect every string the grid renders or would hand to the clipboard.
static auto renderedText(QGridLayout *grid) -> QString {
  QString text;
  for (int i = 0; i < grid->count(); ++i) {
    QWidget *widget = grid->itemAt(i)->widget();
    if (widget == nullptr) {
      continue;
    }
    text += widgetText(widget);
    const QList<QWidget *> all = widget->findChildren<QWidget *>();
    for (const QWidget *child : all) {
      text += widgetText(child);
    }
  }
  return text;
}

void tst_passworddisplaypanel::otpFieldRendersLiveCodeInPlace() {
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"OTP", kOtpUri}}, s, kOtpUri);
  // Password plus one OTP row: still exactly two grid items per row.
  QCOMPARE(m_grid->count(), 4);
  QVERIFY2(otpWidgetAt(1) != nullptr,
           "the OTP row must render an OtpCodeWidget in the field's position");
}

void tst_passworddisplaypanel::otpFieldNeverShowsTheSecret() {
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"OTP", kOtpUri}}, s, kOtpUri);
  const QString text = renderedText(m_grid);
  QVERIFY2(!text.contains(kOtpSecret), "the shared secret must never be shown");
  QVERIFY2(!text.contains(QStringLiteral("otpauth")),
           "the otpauth URI must never be shown");
}

/**
 * @brief With OTP support off MainWindow passes an empty config; the field must
 * still be suppressed rather than falling through to a verbatim row.
 */
void tst_passworddisplaypanel::otpFieldSuppressedWhenSupportDisabled() {
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"OTP", kOtpUri}}, s, QString());
  // Only the password row remains.
  QCOMPARE(m_grid->count(), 2);
  const QString text = renderedText(m_grid);
  QVERIFY2(!text.contains(kOtpSecret), "the shared secret must never be shown");
}

void tst_passworddisplaypanel::otpConfigFromBodyIsAppended() {
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"url", "https://example.org"}}, s,
                         kOtpUri);
  // Password, url, then the appended OTP row.
  QCOMPARE(m_grid->count(), 6);
  QVERIFY2(otpWidgetAt(2) != nullptr,
           "a body-sourced OTP row must be appended after the named fields");
}

void tst_passworddisplaypanel::invalidOtpConfigRendersPlaceholder() {
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"OTP", QStringLiteral("not base32!")}}, s,
                         QStringLiteral("not base32!"));
  QCOMPARE(m_grid->count(), 4);
  QVERIFY2(otpWidgetAt(1) == nullptr,
           "an unusable configuration must not produce a live code widget");

  QWidget *value = m_grid->itemAtPosition(1, 1)->widget();
  QVERIFY(value != nullptr);
  QVERIFY2(value->findChild<QPushButtonWithClipboard *>() == nullptr,
           "the placeholder must not be offered as clipboard content");
  // It says why: "!" is not written in a secret.
  const QString expected = Totp::describe(Totp::Refusal::NotASecret);
  QStringList shown;
  for (const QTextBrowser *browser : value->findChildren<QTextBrowser *>()) {
    shown << browser->toPlainText();
  }
  if (const auto *browser = qobject_cast<QTextBrowser *>(value)) {
    shown << browser->toPlainText();
  }
  QVERIFY2(shown.join(QLatin1Char('\n')).contains(expected),
           qPrintable(shown.join(QLatin1Char('\n'))));
}

/**
 * @brief refresh() takes an explicit time so the code is deterministic instead
 * of racing the wall clock.
 */
void tst_passworddisplaypanel::otpCodeMatchesRfcVectorForPinnedTime() {
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"OTP", kOtpUri}}, s, kOtpUri);
  OtpCodeWidget *otp = otpWidgetAt(1);
  QVERIFY(otp != nullptr);

  otp->refresh(1234567890ULL);
  QCOMPARE(otp->code(), QStringLiteral("005924"));
  QCOMPARE(otp->secondsRemaining(), 30U - (1234567890U % 30U));

  auto *progress = otp->findChild<QProgressBar *>();
  QVERIFY(progress != nullptr);
  QCOMPARE(progress->maximum(), 30);
  QCOMPARE(progress->value(), static_cast<int>(otp->secondsRemaining()));

  // A different period must produce a different code.
  otp->refresh(1111111109ULL);
  QCOMPARE(otp->code(), QStringLiteral("081804"));
}

namespace {

/// A colour no platform palette uses, so a match is not a coincidence.
const QColor kCountdownAccent(1, 254, 3);
/// A second such colour, for what must replace the first or stay unused.
const QColor kCountdownOther(254, 1, 253);

/**
 * @brief The countdown of an OTP widget, with the test accent colour in
 *        every colour group.
 * @param otp The widget to look in.
 * @return The countdown, or nullptr if there is none.
 */
auto countdownOf(OtpCodeWidget *otp) -> QProgressBar * {
  auto *bar = otp->findChild<QProgressBar *>(QStringLiteral("otpCountdown"));
  if (bar != nullptr) {
    // The fill rule compares Accent and Highlight against Window, so all
    // three are set: with a platform's own Highlight and Window the rule
    // could pick that Highlight instead.
    QPalette palette = bar->palette();
    palette.setColor(QPalette::Window, Qt::white);
    palette.setColor(QPalette::Accent, kCountdownAccent);
    palette.setColor(QPalette::Highlight, kCountdownAccent);
    bar->setPalette(palette);
  }
  return bar;
}

/**
 * @brief Paint the countdown at its preferred size into a transparent image.
 *        render() works on a hidden widget, and the flags leave the window
 *        background out.
 * @param bar The countdown.
 * @return What it painted.
 */
auto renderCountdown(QProgressBar *bar) -> QImage {
  bar->resize(bar->sizeHint());
  QImage image(bar->size(), QImage::Format_ARGB32_Premultiplied);
  image.fill(Qt::transparent);
  bar->render(&image, QPoint(), QRegion(), QWidget::RenderFlags());
  return image;
}

/**
 * @brief The columns of an image that hold a fully opaque pixel of a colour.
 * @param image The image to scan.
 * @param colour The colour to look for.
 * @return The x positions, in rising order.
 */
auto columnsOf(const QImage &image, const QColor &colour) -> QList<int> {
  QList<int> columns;
  for (int x = 0; x < image.width(); ++x) {
    for (int y = 0; y < image.height(); ++y) {
      const QRgb px = image.pixel(x, y);
      if (qAlpha(px) == 255 && QColor(px).rgb() == colour.rgb()) {
        columns.append(x);
        break;
      }
    }
  }
  return columns;
}

/**
 * @brief The columns that hold text drawn in a colour. Glyphs are smoothed,
 *        so few of their pixels are fully opaque; the colour of a partly
 *        covered one is still the pen's.
 * @param image The image to scan.
 * @param colour The pen colour to look for.
 * @return The x positions, in rising order.
 */
auto textColumnsOf(const QImage &image, const QColor &colour) -> QList<int> {
  QList<int> columns;
  for (int x = 0; x < image.width(); ++x) {
    for (int y = 0; y < image.height(); ++y) {
      // The image is premultiplied, and so is what pixel() returns.
      const QColor px = QColor::fromRgba(qUnpremultiply(image.pixel(x, y)));
      if (px.alpha() >= 96 && qAbs(px.red() - colour.red()) <= 6 &&
          qAbs(px.green() - colour.green()) <= 6 &&
          qAbs(px.blue() - colour.blue()) <= 6) {
        columns.append(x);
        break;
      }
    }
  }
  return columns;
}

/**
 * @brief Whether anything at all was painted in a range of columns.
 * @param image The image to scan.
 * @param from First column.
 * @param to One past the last column.
 * @return true if a pixel there is not transparent.
 */
auto paintedBetween(const QImage &image, int from, int to) -> bool {
  for (int x = qMax(0, from); x < qMin(to, image.width()); ++x) {
    for (int y = 0; y < image.height(); ++y) {
      if (qAlpha(image.pixel(x, y)) > 0) {
        return true;
      }
    }
  }
  return false;
}

/**
 * @brief An OTP widget for a period, without a panel around it.
 * @param period The time step in seconds.
 * @return The widget; the caller owns it.
 */
auto otpWidgetForPeriod(int period) -> std::unique_ptr<OtpCodeWidget> {
  const auto settings = Totp::parse(
      QStringLiteral("otpauth://totp/Example:alice?secret=%1&period=%2")
          .arg(kOtpSecret)
          .arg(period));
  if (!settings) {
    return nullptr;
  }
  return std::make_unique<OtpCodeWidget>(*settings, true, false);
}

} // namespace

/**
 * @brief The countdown is a bar in the accent colour that gets shorter and
 *        is never empty while a second remains. Qt's styles laid a
 *        QProgressBar of this size out so differently that Windows 11
 *        showed a number and no bar.
 */
void tst_passworddisplaypanel::otpCountdownIsABarThatShrinks() {
  const auto otp = otpWidgetForPeriod(30);
  QVERIFY(otp != nullptr);
  QProgressBar *bar = countdownOf(otp.get());
  QVERIFY(bar != nullptr);

  bar->setValue(30);
  const int full = columnsOf(renderCountdown(bar), kCountdownAccent).size();
  bar->setValue(15);
  const int half = columnsOf(renderCountdown(bar), kCountdownAccent).size();
  bar->setValue(1);
  const int last = columnsOf(renderCountdown(bar), kCountdownAccent).size();
  bar->setValue(0);
  const QImage empty = renderCountdown(bar);

  QVERIFY2(
      full > half && half > last && last > 0,
      qPrintable(
          QStringLiteral("%1, %2, %3 columns").arg(full).arg(half).arg(last)));
  QVERIFY(full >= 24);
  QVERIFY(qAbs(2 * half - full) <= 4);
  // Used up, the bar is still there: a track without the accent.
  QVERIFY(columnsOf(empty, kCountdownAccent).isEmpty());
  QVERIFY(paintedBetween(empty, 0, full));

  // One second of a day is far less than a pixel, and still shows.
  const auto day = otpWidgetForPeriod(86400);
  QVERIFY(day != nullptr);
  QProgressBar *dayBar = countdownOf(day.get());
  QVERIFY(dayBar != nullptr);
  dayBar->setValue(1);
  QVERIFY(!columnsOf(renderCountdown(dayBar), kCountdownAccent).isEmpty());

  // A range without steps is a track and no fill, not a division by zero.
  dayBar->setRange(0, 0);
  QVERIFY(columnsOf(renderCountdown(dayBar), kCountdownAccent).isEmpty());
}

/**
 * @brief The seconds are painted next to the bar, not on it, change with
 *        the value and keep clear of the end of the row.
 */
void tst_passworddisplaypanel::otpCountdownShowsTheSecondsBesideTheBar() {
  const auto otp = otpWidgetForPeriod(30);
  QVERIFY(otp != nullptr);
  QProgressBar *bar = countdownOf(otp.get());
  QVERIFY(bar != nullptr);

  bar->setValue(30);
  const QImage full = renderCountdown(bar);
  const QList<int> barColumns = columnsOf(full, kCountdownAccent);
  QVERIFY(!barColumns.isEmpty());
  const int barEnd = barColumns.last() + 1;
  QVERIFY2(barEnd < full.width(), "the number needs room beside the bar");
  QVERIFY2(paintedBetween(full, barEnd + 1, full.width()),
           "the seconds must be painted beside the bar");
  QVERIFY2(!paintedBetween(full, full.width() - 2, full.width()),
           "the number must not touch the frame of the row");
  QCOMPARE(bar->text(), bar->locale().toString(30));

  // Right of the pill only, and a value with fewer digits: the end cap of
  // the pill differs between two values whatever the number does, and two
  // digits can be drawn alike where a font has no glyphs.
  bar->setValue(7);
  const QImage later = renderCountdown(bar);
  QCOMPARE(bar->text(), bar->locale().toString(7));
  const int from = barEnd + 1;
  QVERIFY(full.copy(from, 0, full.width() - from, full.height()) !=
          later.copy(from, 0, later.width() - from, later.height()));
}

/**
 * @brief A step can be a day (86400 seconds): the countdown gets wider for
 *        the number and the bar keeps its length.
 */
void tst_passworddisplaypanel::otpCountdownHasRoomForALongStep() {
  const auto usual = otpWidgetForPeriod(30);
  const auto day = otpWidgetForPeriod(86400);
  QVERIFY(usual != nullptr && day != nullptr);
  QProgressBar *usualBar = countdownOf(usual.get());
  QProgressBar *dayBar = countdownOf(day.get());
  QVERIFY(usualBar != nullptr && dayBar != nullptr);

  const QFontMetrics metrics(dayBar->font());
  QVERIFY(dayBar->sizeHint().width() > usualBar->sizeHint().width());
  QCOMPARE(dayBar->minimumSizeHint(), dayBar->sizeHint());

  usualBar->setValue(30);
  dayBar->setValue(86400);
  const QImage dayImage = renderCountdown(dayBar);
  const QList<int> dayColumns = columnsOf(dayImage, kCountdownAccent);
  QCOMPARE(dayColumns.size(),
           columnsOf(renderCountdown(usualBar), kCountdownAccent).size());
  QVERIFY(!dayColumns.isEmpty());
  // What the bar paints: text() leaves out the group separator.
  QVERIFY(dayImage.width() - dayColumns.last() - 1 >=
          metrics.horizontalAdvance(dayBar->text()));
}

/**
 * @brief In a right-to-left layout the bar is on the other side and empties
 *        towards the other side.
 */
void tst_passworddisplaypanel::otpCountdownMirrorsInARightToLeftLayout() {
  const auto otp = otpWidgetForPeriod(30);
  QVERIFY(otp != nullptr);
  QProgressBar *bar = countdownOf(otp.get());
  QVERIFY(bar != nullptr);
  bar->setValue(10);

  const QImage leftToRight = renderCountdown(bar);
  const QList<int> ltrColumns = columnsOf(leftToRight, kCountdownAccent);
  QVERIFY(!ltrColumns.isEmpty());
  QVERIFY(ltrColumns.last() < leftToRight.width() / 2);

  otp->setLayoutDirection(Qt::RightToLeft);
  const QImage rightToLeft = renderCountdown(bar);
  const QList<int> rtlColumns = columnsOf(rightToLeft, kCountdownAccent);
  QCOMPARE(rtlColumns.size(), ltrColumns.size());
  QVERIFY(rtlColumns.first() > rightToLeft.width() / 2);
  QCOMPARE(rtlColumns.last(), rightToLeft.width() - 1 - ltrColumns.first());
}

/**
 * @brief The fill is the Accent of the palette. A palette that was built by
 *        hand has Qt's default there, a shade of Base that does not show on
 *        the window: then the fill is the Highlight. A disabled countdown
 *        takes the disabled colours.
 */
void tst_passworddisplaypanel::otpCountdownTakesItsColoursFromThePalette() {
  const auto otp = otpWidgetForPeriod(30);
  QVERIFY(otp != nullptr);
  QProgressBar *bar = countdownOf(otp.get());
  QVERIFY(bar != nullptr);
  bar->setValue(30);

  // Both far from the window: the accent wins. The seconds are in the
  // window text colour, right of the fill.
  const QColor ink(2, 3, 120);
  QPalette palette = bar->palette();
  palette.setColor(QPalette::Window, Qt::white);
  palette.setColor(QPalette::Highlight, kCountdownOther);
  palette.setColor(QPalette::WindowText, ink);
  bar->setPalette(palette);
  QImage image = renderCountdown(bar);
  const QList<int> fill = columnsOf(image, kCountdownAccent);
  QVERIFY(!fill.isEmpty());
  QVERIFY(columnsOf(image, kCountdownOther).isEmpty());
  const QList<int> digits = textColumnsOf(image, ink);
  QVERIFY(!digits.isEmpty());
  QVERIFY(digits.first() > fill.last());

  // An accent that is almost the window colour: the highlight shows.
  palette.setColor(QPalette::Accent, QColor(250, 250, 250));
  bar->setPalette(palette);
  image = renderCountdown(bar);
  QVERIFY(!columnsOf(image, kCountdownOther).isEmpty());

  // Disabled, the disabled colours and no others.
  const QColor disabledFill(3, 2, 250);
  const QColor disabledInk(120, 3, 2);
  palette.setColor(QPalette::Accent, kCountdownAccent);
  palette.setColor(QPalette::Disabled, QPalette::Accent, disabledFill);
  palette.setColor(QPalette::Disabled, QPalette::Highlight, disabledFill);
  palette.setColor(QPalette::Disabled, QPalette::WindowText, disabledInk);
  bar->setPalette(palette);
  bar->setEnabled(false);
  image = renderCountdown(bar);
  QVERIFY(!columnsOf(image, disabledFill).isEmpty());
  QVERIFY(columnsOf(image, kCountdownAccent).isEmpty());
  QVERIFY(!textColumnsOf(image, disabledInk).isEmpty());
  QVERIFY(textColumnsOf(image, ink).isEmpty());
}

/**
 * @brief The code is typed in another window, so the countdown is read
 *        while its own window is not the active one. Windows gives an
 *        inactive window an accent in the window colour; the bar must not
 *        go with it.
 */
void tst_passworddisplaypanel::otpCountdownKeepsItsColourInAnInactiveWindow() {
  const auto otp = otpWidgetForPeriod(30);
  QVERIFY(otp != nullptr);
  QProgressBar *bar = countdownOf(otp.get());
  QVERIFY(bar != nullptr);
  QPalette palette = bar->palette();
  palette.setColor(QPalette::Inactive, QPalette::Accent,
                   palette.color(QPalette::Inactive, QPalette::Window));
  palette.setColor(QPalette::Inactive, QPalette::Highlight,
                   palette.color(QPalette::Inactive, QPalette::Window));
  bar->setPalette(palette);
  bar->setValue(30);

  // A hidden widget reports the active colours; only a shown one in a
  // window that is not the active one reports the inactive ones.
  otp->show();
  QVERIFY(QTest::qWaitForWindowExposed(otp.get()));
  QWidget other;
  other.show();
  other.activateWindow();
  if (!QTest::qWaitForWindowActive(&other) ||
      bar->palette().currentColorGroup() != QPalette::Inactive) {
    QSKIP("this platform does not hand the activation to another window");
  }
  QVERIFY(!columnsOf(renderCountdown(bar), kCountdownAccent).isEmpty());
}

/**
 * @brief A change between a light and a dark theme reaches the countdown in
 *        the panel: nothing is cached, and refreshPalette() hands the new
 *        palette down, as MainWindow does on QEvent::PaletteChange.
 */
void tst_passworddisplaypanel::otpCountdownFollowsAPaletteChange() {
  const QPalette paletteBefore = QApplication::palette();
  const auto restore = qScopeGuard(
      [&paletteBefore]() { QApplication::setPalette(paletteBefore); });
  QPalette palette = paletteBefore;
  palette.setColor(QPalette::Window, Qt::white);
  palette.setColor(QPalette::Accent, kCountdownAccent);
  palette.setColor(QPalette::Highlight, kCountdownAccent);
  QApplication::setPalette(palette);

  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"OTP", kOtpUri}}, s, kOtpUri);
  OtpCodeWidget *otp = otpWidgetAt(1);
  QVERIFY(otp != nullptr);
  auto *bar = otp->findChild<QProgressBar *>(QStringLiteral("otpCountdown"));
  QVERIFY(bar != nullptr);
  otp->refresh(1234567890ULL);
  QVERIFY(!columnsOf(renderCountdown(bar), kCountdownAccent).isEmpty());

  palette.setColor(QPalette::Accent, kCountdownOther);
  palette.setColor(QPalette::Highlight, kCountdownOther);
  QApplication::setPalette(palette);
  m_panel->refreshPalette();
  const QImage after = renderCountdown(bar);
  QVERIFY(!columnsOf(after, kCountdownOther).isEmpty());
  QVERIFY(columnsOf(after, kCountdownAccent).isEmpty());
}

/**
 * @brief The countdown asks no style to paint, so two styles give the same
 *        picture to the pixel. Fusion and Windows are the two styles that
 *        are part of Qt Widgets on every platform.
 */
void tst_passworddisplaypanel::otpCountdownLooksTheSameInEveryStyle() {
  QImage reference;
  const QStringList keys{QStringLiteral("Fusion"), QStringLiteral("Windows")};
  for (const QString &key : keys) {
    // Declared before the widget: the style must outlive it.
    const std::unique_ptr<QStyle> style(QStyleFactory::create(key));
    QVERIFY2(style != nullptr, qPrintable(key));
    const auto otp = otpWidgetForPeriod(30);
    QVERIFY(otp != nullptr);
    QProgressBar *bar = countdownOf(otp.get());
    QVERIFY(bar != nullptr);
    bar->setStyle(style.get());
    bar->setValue(19);
    const QImage image = renderCountdown(bar);
    QVERIFY2(!columnsOf(image, kCountdownAccent).isEmpty(), qPrintable(key));
    if (reference.isNull()) {
      reference = image;
    }
    QVERIFY2(image == reference, qPrintable(key));
  }
}

/**
 * @brief The countdown paints itself but stays a progress bar with a range
 *        and a value for assistive tools. Like the icon-only buttons of the
 *        row it has a name, the words of its tooltip.
 */
void tst_passworddisplaypanel::
    otpCountdownIsANamedProgressBarToAssistiveTools() {
  const auto otp = otpWidgetForPeriod(30);
  QVERIFY(otp != nullptr);
  QProgressBar *bar = countdownOf(otp.get());
  QVERIFY(bar != nullptr);
  otp->refresh(1234567890ULL);
  QVERIFY(!bar->toolTip().isEmpty());
  QCOMPARE(bar->accessibleName(), bar->toolTip());

  QAccessibleInterface *iface = QAccessible::queryAccessibleInterface(bar);
  QVERIFY(iface != nullptr);
  QCOMPARE(iface->role(), QAccessible::ProgressBar);
  QCOMPARE(iface->text(QAccessible::Name), bar->toolTip());
  QCOMPARE(iface->text(QAccessible::Value),
           QString::number(otp->secondsRemaining()));
  QVERIFY(iface->valueInterface() != nullptr);
  QCOMPARE(iface->valueInterface()->maximumValue().toInt(), 30);
}

void tst_passworddisplaypanel::otpCopyButtonEmitsCurrentCode() {
  AppSettings s;
  s.clipBoardType = Enums::CLIPBOARD_ON_DEMAND;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"OTP", kOtpUri}}, s, kOtpUri);
  OtpCodeWidget *otp = otpWidgetAt(1);
  QVERIFY(otp != nullptr);
  otp->refresh(1234567890ULL);

  auto *button = otp->findChild<QPushButtonWithClipboard *>();
  QVERIFY2(button != nullptr,
           "a copy button is expected unless the clipboard is disabled");

  QSignalSpy spy(m_panel, &PasswordDisplayPanel::copyRequested);
  button->click();
  QCOMPARE(spy.count(), 1);
  QCOMPARE(spy.at(0).at(0).toString(), otp->code());
  QCOMPARE(spy.at(0).at(0).toString(), QStringLiteral("005924"));
}

/// CLIPBOARD_NEVER must not put the code on a copy button at all.
/**
 * @brief A shown password or other secret is never a link: a click on a
 *        URL-shaped one handed it to the browser. Other fields still are.
 */
void tst_passworddisplaypanel::aShownSecretIsNeverALink() {
  AppSettings s;
  s.hidePassword = false;
  const QString url = QStringLiteral("https://example.org/?p=s3cret");
  m_panel->displayFields(
      url,
      NamedValues{{QStringLiteral("pin"), url}, {QStringLiteral("url"), url}},
      s);
  const auto browser = [this](const QString &name) {
    return m_parent->findChild<QTextBrowser *>(name);
  };
  for (const QString &name :
       {QStringLiteral("Password"), QStringLiteral("pin")}) {
    QTextBrowser *b = browser(name);
    QVERIFY2(b != nullptr, qPrintable(name));
    QVERIFY2(!b->toHtml().contains(QStringLiteral("<a href")),
             qPrintable(name));
    QCOMPARE(b->toPlainText(), url);
  }
  QVERIFY(browser(QStringLiteral("url")) != nullptr);
  QVERIFY(browser(QStringLiteral("url"))
              ->toHtml()
              .contains(QStringLiteral("<a href")));
}

void tst_passworddisplaypanel::otpRowHonoursClipboardNever() {
  AppSettings s;
  s.clipBoardType = Enums::CLIPBOARD_NEVER;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"OTP", kOtpUri}}, s, kOtpUri);
  OtpCodeWidget *otp = otpWidgetAt(1);
  QVERIFY(otp != nullptr);
  QVERIFY(otp->findChild<QPushButtonWithClipboard *>() == nullptr);
  // Nor can the code be selected and copied past that choice (or past the
  // secret hint and the autoclear, with a copy button).
  const auto *code = otp->findChild<QLabel *>(QStringLiteral("OTP code"));
  QVERIFY(code != nullptr);
  QVERIFY(!(code->textInteractionFlags() & Qt::TextSelectableByMouse));
  QVERIFY(!(code->textInteractionFlags() & Qt::TextSelectableByKeyboard));
}

/**
 * @brief The refresh timer is a child of the widget, so clear()'s delete must
 * stop it. A surviving timer would fire into a destroyed label.
 */
void tst_passworddisplaypanel::otpRowSurvivesClearWithoutCrashing() {
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"OTP", kOtpUri}}, s, kOtpUri);
  QVERIFY(otpWidgetAt(1) != nullptr);

  m_panel->clear();
  QCOMPARE(m_grid->count(), 0);
  // Longer than the one second refresh interval.
  QTest::qWait(1200);
  QCOMPARE(m_grid->count(), 0);
}

void tst_passworddisplaypanel::duplicateOtpFieldsRenderOneRow() {
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"OTP", kOtpUri}, {"TOTP", kOtpUri}}, s,
                         kOtpUri);
  // Password plus a single OTP row; the duplicate leaves no empty row behind.
  QCOMPARE(m_grid->count(), 4);
  QVERIFY(otpWidgetAt(1) != nullptr);
}

/**
 * @brief MainWindow::onOtp copies the code the user can see rather than
 * decrypting the entry again, so the panel must hand it out.
 */
void tst_passworddisplaypanel::currentOtpCodeReturnsDisplayedCode() {
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"OTP", kOtpUri}}, s, kOtpUri);
  OtpCodeWidget *otp = otpWidgetAt(1);
  QVERIFY(otp != nullptr);

  otp->refresh(1234567890ULL);
  QCOMPARE(m_panel->currentOtpCode(), QStringLiteral("005924"));
  QCOMPARE(m_panel->currentOtpCode(), otp->code());

  // Must track the live code, not a snapshot taken when the row was built.
  otp->refresh(1111111109ULL);
  QCOMPARE(m_panel->currentOtpCode(), QStringLiteral("081804"));
}

void tst_passworddisplaypanel::currentOtpCodeEmptyWithoutOtpRow() {
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"url", "https://example.org"}}, s);
  QVERIFY2(m_panel->currentOtpCode().isEmpty(),
           "an entry with no OTP must report no code");

  // Also when the field exists but OTP support is off.
  m_panel->clear();
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"OTP", kOtpUri}}, s, QString());
  QVERIFY(m_panel->currentOtpCode().isEmpty());
}

void tst_passworddisplaypanel::currentOtpCodeEmptyAfterClear() {
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"OTP", kOtpUri}}, s, kOtpUri);
  QVERIFY(!m_panel->currentOtpCode().isEmpty());

  // The panel autoclear timer wipes the row; there is then nothing to copy.
  m_panel->clear();
  QVERIFY(m_panel->currentOtpCode().isEmpty());
}

/**
 * @brief `pass otp insert` writes the URI as the entry's only line, so it
 * arrives as the "password". It is a shared secret and must not be rendered or
 * offered for copying.
 */
void tst_passworddisplaypanel::otpUriAsPasswordIsNeverRendered() {
  AppSettings s;
  s.clipBoardType = Enums::CLIPBOARD_ON_DEMAND;
  // Defence in depth: FileContent::getPasswordForDisplay() already blanks it,
  // but the panel must not render a password line that is a shared secret even
  // if one reaches it.
  m_panel->displayFields(kOtpUri, NamedValues{}, s, kOtpUri);

  const QString text = renderedText(m_grid);
  QVERIFY2(!text.contains(kOtpSecret), "the shared secret must never be shown");
  QVERIFY2(!text.contains(QStringLiteral("otpauth")),
           "the otpauth URI must never be shown");
  // Exactly one row, at row 0: skipping the password must not leave a gap.
  QCOMPARE(m_grid->count(), 2);
  QVERIFY2(otpWidgetAt(0) != nullptr,
           "the entry still has a usable OTP configuration, flush at the top");

  // An OTP field reaching the panel as the password is refused the same way.
  m_panel->clear();
  m_panel->displayFields(QStringLiteral("TOTP: ") + kOtpSecret, NamedValues{},
                         s, kOtpSecret);
  QVERIFY2(!renderedText(m_grid).contains(kOtpSecret),
           "a TOTP field's seed must never be shown as the password");
  QVERIFY(otpWidgetAt(0) != nullptr);

  // A password that only starts like an OTP field is shown as the password.
  m_panel->clear();
  m_panel->displayFields(QStringLiteral("totp:Secr3t!"), NamedValues{}, s);
  QVERIFY2(renderedText(m_grid).contains(QStringLiteral("totp:Secr3t!")),
           qPrintable(renderedText(m_grid)));
}

/**
 * @brief A field holding an otpauth URI is a secret whatever it is called;
 * suppression keyed only on the name leaked `2fa:`, `mfa:` and friends.
 */
void tst_passworddisplaypanel::otpUriInDifferentlyNamedFieldIsNeverRendered() {
  AppSettings s;
  s.clipBoardType = Enums::CLIPBOARD_ON_DEMAND;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"2fa", kOtpUri}}, s, kOtpUri);

  const QString text = renderedText(m_grid);
  QVERIFY2(!text.contains(kOtpSecret), "the shared secret must never be shown");
  QVERIFY2(!text.contains(QStringLiteral("otpauth")),
           "the otpauth URI must never be shown");

  // Nor when the URI is not the start of the value: a second colon, a list
  // dash, the split form.
  for (const QString &value :
       {QStringLiteral("backup phone: ") + kOtpUri,
        QStringLiteral("- ") + kOtpUri,
        QString(kOtpUri).replace(QStringLiteral("otpauth://"),
                                 QStringLiteral("otpauth: //"))}) {
    m_panel->displayFields(QStringLiteral("secret"),
                           NamedValues{{"AWS", value}}, s, kOtpUri);
    QVERIFY2(!renderedText(m_grid).contains(kOtpSecret), qPrintable(value));
  }
}

auto tst_passworddisplaypanel::browserAt(int row) const -> QTextBrowser * {
  QLayoutItem *item = m_grid->itemAtPosition(row, 1);
  if (item == nullptr || item->widget() == nullptr) {
    return nullptr;
  }
  return item->widget()->findChild<QTextBrowser *>();
}

/**
 * @brief Values are HTML-escaped so a URL can be wrapped in an anchor, but
 * QTextBrowser::setText() only treats the result as rich text when it happens
 * to contain a '<'. Everything else was shown literally, so a password such as
 * `a&b` read `a&amp;b` on screen and users typed the wrong secret.
 */
void tst_passworddisplaypanel::fieldValueRendersHtmlSpecialsVerbatim_data() {
  QTest::addColumn<QString>("value");
  QTest::newRow("ampersand") << QStringLiteral("fish&chips");
  QTest::newRow("double quote") << QStringLiteral("say \"hi\"");
  QTest::newRow("greater than") << QStringLiteral("a>b");
  QTest::newRow("less than") << QStringLiteral("a<b");
  QTest::newRow("apostrophe") << QStringLiteral("it's");
  QTest::newRow("all specials") << QStringLiteral("x&y\"z<w>v'u");
  QTest::newRow("entity-looking text") << QStringLiteral("&amp; &lt;br&gt;");
}

void tst_passworddisplaypanel::fieldValueRendersHtmlSpecialsVerbatim() {
  QFETCH(QString, value);
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"username", value}}, s);
  QTextBrowser *browser = browserAt(1);
  QVERIFY2(browser != nullptr, "a named field renders into a QTextBrowser");
  QCOMPARE(browser->toPlainText(), value);
}

/// The unhidden password row goes through the same text browser path.
void tst_passworddisplaypanel::visiblePasswordRendersHtmlSpecialsVerbatim() {
  const QString password = QStringLiteral("p&s\"w>rd");
  AppSettings s;
  s.hidePassword = false;
  m_panel->displayFields(password, NamedValues{}, s);
  QTextBrowser *browser = browserAt(0);
  QVERIFY2(browser != nullptr,
           "an unhidden password renders into a QTextBrowser");
  QCOMPARE(browser->toPlainText(), password);
}

// A leading or trailing space is part of the password; the panel's copy
// button, QR code and shown text must return the stored value, as Ctrl+C on
// the tree and the edit dialog do. Only a named `key: value` field has its
// surrounding whitespace trimmed as layout.
void tst_passworddisplaypanel::passwordRowKeepsSurroundingWhitespace() {
  AppSettings s;
  s.hidePassword = false;
  // The copy button only exists when the clipboard is enabled.
  s.clipBoardType = Enums::CLIPBOARD_ALWAYS;
  m_panel->displayFields(QStringLiteral(" hunter2 "),
                         NamedValues{{"url", " x "}}, s);
  QTextBrowser *pw = browserAt(0);
  QVERIFY2(pw != nullptr, "the password renders into a QTextBrowser");
  QCOMPARE(pw->toPlainText(), QStringLiteral(" hunter2 "));
  QTextBrowser *url = browserAt(1);
  QVERIFY2(url != nullptr, "the named field renders into a QTextBrowser");
  QCOMPARE(url->toPlainText(), QStringLiteral("x"));
  auto *copy = m_parent->findChild<QPushButtonWithClipboard *>();
  QVERIFY2(copy != nullptr, "the password row renders a copy button");
  QCOMPARE(copy->getTextToCopy(), QStringLiteral(" hunter2 "));

  // Behind the eye button the value must be exact too.
  m_panel->clear();
  s.hidePassword = true;
  m_panel->displayFields(QStringLiteral(" hunter2 "), NamedValues{}, s);
  auto *edit = m_parent->findChild<QLineEdit *>(QStringLiteral("Password"));
  QVERIFY2(edit != nullptr, "the hidden password renders into a QLineEdit");
  QCOMPARE(edit->text(), QStringLiteral(" hunter2 "));
  // The line edit drops line breaks from what is typed or pasted, but not
  // from the stored value it is given to show.
  m_panel->clear();
  m_panel->displayFields(QStringLiteral("pa\u2028ss"), NamedValues{}, s);
  edit = m_parent->findChild<QLineEdit *>(QStringLiteral("Password"));
  QVERIFY(edit != nullptr);
  QCOMPARE(edit->text(), QStringLiteral("pa\u2028ss"));

  // The carriage return of a CRLF line end never reaches the panel
  // (FileContent::passwordLine()); a "\r" that does is part of the password
  // and is copied as Ctrl+C copies it, not dropped a second time.
  m_panel->clear();
  s.hidePassword = false;
  m_panel->displayFields(QStringLiteral("hunter2\r"), NamedValues{}, s);
  copy = m_parent->findChild<QPushButtonWithClipboard *>();
  QVERIFY(copy != nullptr);
  QCOMPARE(copy->getTextToCopy(), QStringLiteral("hunter2\r"));
}

/**
 * @brief A value that does contain a URL must still get a clickable anchor,
 * and the surrounding prose must not be double-escaped or mangled by the
 * rich-text path.
 */
void tst_passworddisplaypanel::fieldValueWithUrlStillLinksAndEscapes() {
  const QString value =
      QStringLiteral("see https://example.org/?a=1&b=2 & more");
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"), NamedValues{{"note", value}},
                         s);
  QTextBrowser *browser = browserAt(1);
  QVERIFY(browser != nullptr);
  QCOMPARE(browser->toPlainText(), value);
  const QString html = browser->toHtml();
  QVERIFY2(
      html.contains(
          QStringLiteral("<a href=\"https://example.org/?a=1&amp;b=2\"")),
      qPrintable(QStringLiteral("URL must be wrapped in an anchor: ") + html));
}

/**
 * @brief A value with a link in it is set as rich text, which collapses white
 * space unless told otherwise: "a  b" after the URL was shown, and copied, as
 * "a b", while a value without a link kept both spaces.
 */
void tst_passworddisplaypanel::fieldValueWithUrlKeepsItsWhiteSpace() {
  const QString value =
      QStringLiteral("https://example.org/a  b\tc, code  12  34");
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"), NamedValues{{"url", value}},
                         s);
  QTextBrowser *browser = browserAt(1);
  QVERIFY(browser != nullptr);
  QCOMPARE(browser->toPlainText(), value);
  QVERIFY2(browser->toHtml().contains(
               QStringLiteral("<a href=\"https://example.org/a\"")),
           qPrintable(browser->toHtml()));
}

/**
 * @brief Both kinds of value row keep white space, so both cut a long run of
 * spaces before Qt lays it out (65536 in a row never finish); the copy button
 * still hands over the value as stored.
 */
void tst_passworddisplaypanel::longRunsOfSpacesAreCutForDisplayOnly() {
  const QString run(Util::kMaxSpaceRun + 500, QLatin1Char(' '));
  const QString cut(Util::kMaxSpaceRun, QLatin1Char(' '));
  AppSettings s;
  s.hidePassword = false;
  s.clipBoardType = Enums::CLIPBOARD_ALWAYS;
  const QString password = QStringLiteral("a") + run + QStringLiteral("b");
  m_panel->displayFields(
      password,
      NamedValues{{"url", QStringLiteral("https://example.org/") + run + "x"}},
      s);
  QTextBrowser *plain = browserAt(0);
  QTextBrowser *linked = browserAt(1);
  QVERIFY(plain != nullptr && linked != nullptr);
  QCOMPARE(plain->toPlainText(), QStringLiteral("a") + cut + "b");
  QCOMPARE(linked->toPlainText(),
           QStringLiteral("https://example.org/") + cut + "x");
  auto *copy = m_parent->findChild<QPushButtonWithClipboard *>();
  QVERIFY2(copy != nullptr, "the password row renders a copy button");
  QCOMPARE(copy->getTextToCopy(), password);
}

/**
 * @brief The inline anchor is wired to setOpenExternalLinks(), so a click
 * hands the href straight to the OS URL handler. Only URLs that pass
 * Util::isLaunchableWebUrl() may therefore become anchors: an ssh:// or
 * ftp:// URL, or one carrying user:pass\@ credentials, is rendered as plain
 * text and never becomes clickable.
 */
void tst_passworddisplaypanel::fieldValueWithNonWebUrlGetsNoAnchor_data() {
  QTest::addColumn<QString>("value");
  QTest::newRow("ssh with credentials")
      << QStringLiteral("ssh://user:pass@host");
  QTest::newRow("ftp") << QStringLiteral("ftp://host");
  QTest::newRow("sftp in prose")
      << QStringLiteral("backup at sftp://backup.example.org/srv");
  QTest::newRow("https with credentials")
      << QStringLiteral("https://user:secret@example.com/");
  QTest::newRow("webdav") << QStringLiteral("webdav://files.example.org/dav");
}

void tst_passworddisplaypanel::fieldValueWithNonWebUrlGetsNoAnchor() {
  QFETCH(QString, value);
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"), NamedValues{{"url", value}},
                         s);
  QTextBrowser *browser = browserAt(1);
  QVERIFY(browser != nullptr);
  QCOMPARE(browser->toPlainText(), value);
  const QString html = browser->toHtml();
  QVERIFY2(
      !html.contains(QStringLiteral("<a href=")),
      qPrintable(QStringLiteral("non-web URL must not be an anchor: ") + html));
  QVERIFY2(urlButtonAt(1) == nullptr,
           "non-web URL must not get an open-in-browser button either");
}

/// A value mixing both kinds links the https URL and leaves the ssh one alone.
void tst_passworddisplaypanel::fieldValueLinksOnlyTheLaunchableUrl() {
  const QString value = QStringLiteral(
      "web https://example.org/?a=1&b=2 shell ssh://user:pass@host end");
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"), NamedValues{{"note", value}},
                         s);
  QTextBrowser *browser = browserAt(1);
  QVERIFY(browser != nullptr);
  QCOMPARE(browser->toPlainText(), value);
  const QString html = browser->toHtml();
  QVERIFY2(html.contains(
               QStringLiteral("<a href=\"https://example.org/?a=1&amp;b=2\"")),
           qPrintable(QStringLiteral("https URL must be an anchor: ") + html));
  QVERIFY2(
      !html.contains(QStringLiteral("<a href=\"ssh://")),
      qPrintable(QStringLiteral("ssh URL must not be an anchor: ") + html));
  QCOMPARE(html.count(QStringLiteral("<a href=")), 1);
}

/**
 * @brief Scan ANT-2026-F6XDGDW8, the field rows: "Copy Link Location" in a
 *        field's context menu was Qt's own action, which writes the link to
 *        the clipboard without the secret hints and without telling the
 *        clipboard manager. It now asks through copyRequested(), as the
 *        copy button does, and Qt's action writes nothing.
 */
void tst_passworddisplaypanel::fieldLinkCopyGoesThroughCopyRequested() {
  const QString url = QStringLiteral("https://example.org/reset?token=s3cr3t");
  AppSettings s;
  m_panel->displayFields(QStringLiteral("secret"), NamedValues{{"url", url}},
                         s);
  auto *browser = qobject_cast<SecretTextBrowser *>(browserAt(1));
  QVERIFY(browser != nullptr);
  m_parent->resize(900, 200);
  m_parent->show();
  QVERIFY(QTest::qWaitForWindowExposed(m_parent));

  QTextCursor cursor = browser->textCursor();
  cursor.setPosition(4);
  const QPoint pos = browser->cursorRect(cursor).center();
  QCOMPARE(browser->anchorAt(pos), url);

  QSignalSpy asked(m_panel, &PasswordDisplayPanel::copyRequested);
  QClipboard *clip = QApplication::clipboard();
  clip->setText(QStringLiteral("sentinel"));
  const QScopedPointer<QMenu> menu(browser->menuAt(pos));
  auto *copyLink = menu->findChild<QAction *>(QStringLiteral("link-copy"));
  QVERIFY2(copyLink != nullptr, "Qt's menu names the action link-copy");
  QVERIFY2(copyLink->isEnabled(), "the menu must see the link under pos");
  copyLink->trigger();
  QCOMPARE(asked.count(), 1);
  QCOMPARE(asked.first().first().toString(), url);
  QCOMPARE(clip->text(), QStringLiteral("sentinel"));
}

void tst_passworddisplaypanel::browserMenuFindsTheLinkInsideAFrame_data() {
  QTest::addColumn<bool>("mouse");
  QTest::newRow("mouse") << true;
  QTest::newRow("keyboard") << false;
}

/**
 * @brief The context menu event itself, for a browser whose viewport sits
 *        inside a wide frame. From the mouse the event reaches the browser
 *        by way of the viewport, with a viewport position. From the
 *        keyboard it is sent to the browser, and arrives with the place of
 *        the text cursor in the viewport. Either way the menu must find
 *        the link there.
 */
void tst_passworddisplaypanel::browserMenuFindsTheLinkInsideAFrame() {
  QFETCH(bool, mouse);
  const QString url = QStringLiteral("https://example.org/x");
  SecretTextBrowser browser;
  browser.setStyleSheet(QStringLiteral("QTextBrowser { border: 30px solid; }"));
  browser.setHtml(QStringLiteral("<a href=\"%1\">%1</a>").arg(url));
  browser.resize(500, 200);
  browser.show();
  QVERIFY(QTest::qWaitForWindowExposed(&browser));
  QVERIFY2(browser.viewport()->pos().y() >= 30, "the frame offsets the view");

  QTextCursor cursor = browser.textCursor();
  cursor.setPosition(4);
  browser.setTextCursor(cursor);
  const QPoint inViewport = browser.cursorRect(cursor).center();
  QCOMPARE(browser.anchorAt(inViewport), url);
  // The frame is wider than a line is high: off by it, there is no link.
  QVERIFY(browser.anchorAt(inViewport - browser.viewport()->pos()).isEmpty());

  QSignalSpy asked(&browser, &SecretTextBrowser::linkCopyRequested);
  if (mouse) {
    QContextMenuEvent event(QContextMenuEvent::Mouse, inViewport,
                            browser.viewport()->mapToGlobal(inViewport));
    QApplication::sendEvent(browser.viewport(), &event);
  } else {
    const QPoint inWidget = browser.viewport()->mapTo(&browser, inViewport);
    QContextMenuEvent event(QContextMenuEvent::Keyboard, inWidget,
                            browser.mapToGlobal(inWidget));
    QApplication::sendEvent(&browser, &event);
  }
  auto *menu = browser.findChild<QMenu *>();
  QVERIFY2(menu != nullptr, "the event shows a menu");
  auto *copyLink = menu->findChild<QAction *>(QStringLiteral("link-copy"));
  QVERIFY(copyLink != nullptr);
  QVERIFY2(copyLink->isEnabled(), "the menu must see the link under pos");
  copyLink->trigger();
  QCOMPARE(asked.count(), 1);
  QCOMPARE(asked.first().first().toString(), url);
  menu->close();
}

auto tst_passworddisplaypanel::urlButtonAt(int row) const -> QPushButton * {
  QLayoutItem *item = m_grid->itemAtPosition(row, 1);
  if (item == nullptr || item->widget() == nullptr) {
    return nullptr;
  }
  // The open-in-browser button is the only plain QPushButton in the row; the
  // copy, QR and show/hide affordances are subclasses (and carry tooltips of
  // their own, so the tooltip alone does not single it out).
  const auto buttons = item->widget()->findChildren<QPushButton *>();
  for (QPushButton *button : buttons) {
    if (qobject_cast<QPushButtonWithClipboard *>(button) == nullptr &&
        qobject_cast<QPushButtonAsQRCode *>(button) == nullptr &&
        qobject_cast<QPushButtonShowPassword *>(button) == nullptr &&
        !button->toolTip().isEmpty()) {
      return button;
    }
  }
  return nullptr;
}

/**
 * @brief Render a tooltip string the way QToolTip does: the format is
 * auto-detected, so the text is HTML only when Qt::mightBeRichText() says so.
 */
static auto renderedToolTip(const QString &toolTip) -> QString {
  QTextDocument doc;
  if (Qt::mightBeRichText(toolTip)) {
    doc.setHtml(toolTip);
  } else {
    doc.setPlainText(toolTip);
  }
  return doc.toPlainText();
}

/**
 * @brief Lay a tooltip out the way QToolTip's label does and report whether it
 * stays on one line. QTipLabel turns word wrap on for rich text, and QLabel's
 * wrapped-size heuristic then shrinks the box; a tooltip keeps its single line
 * only when the wrapped size hint equals the unwrapped one.
 */
static auto toolTipIsSingleLine(const QString &toolTip) -> bool {
  QLabel label;
  label.setTextFormat(Qt::AutoText);
  label.setText(toolTip);
  label.setWordWrap(Qt::mightBeRichText(toolTip));
  const QSize wrapped = label.sizeHint();
  label.setWordWrap(false);
  return wrapped == label.sizeHint();
}

/**
 * @brief The open-in-browser tooltip HTML-escapes the URL, but QToolTip only
 * treats the text as rich text when it looks like markup. A query string
 * therefore read `?a=1&amp;b=2` on hover. The escaping must be decoded again
 * for every launchable URL, including one whose query happens to spell out an
 * entity, and forcing rich text must not make the tooltip word-wrap: QLabel's
 * wrapped-size heuristic would fold the URL into a cramped box, broken at `/`
 * and `?`.
 */
void tst_passworddisplaypanel::urlButtonToolTipShowsUrlVerbatim_data() {
  QTest::addColumn<QString>("url");
  QTest::newRow("plain") << QStringLiteral("https://example.org/login");
  QTest::newRow("query string")
      << QStringLiteral("https://example.org/?a=1&b=2");
  QTest::newRow("entity-looking query")
      << QStringLiteral("https://example.org/?q=&lt;x&gt;");
  QTest::newRow("long sign-in URL") << QStringLiteral(
      "https://accounts.example.com/v3/signin/identifier?continue="
      "https%3A%2F%2Fmail.example.com%2Fmail%2F&flowName=GlifWebSignIn");
}

void tst_passworddisplaypanel::urlButtonToolTipShowsUrlVerbatim() {
  QFETCH(QString, url);
  AppSettings s;
  // Copy and QR buttons in the same row must not be mistaken for it.
  s.clipBoardType = Enums::CLIPBOARD_ON_DEMAND;
  s.useQrencode = true;
  m_panel->displayFields(QStringLiteral("secret"), NamedValues{{"url", url}},
                         s);
  QPushButton *button = urlButtonAt(1);
  QVERIFY2(button != nullptr,
           "a launchable URL gets an open-in-browser button");
  const QString rendered = renderedToolTip(button->toolTip());
  QVERIFY2(rendered.contains(url),
           qPrintable(QStringLiteral("tooltip must show the URL verbatim: ") +
                      rendered));
  QVERIFY2(!rendered.contains(QStringLiteral("&amp;")),
           qPrintable(QStringLiteral("tooltip must not show entities: ") +
                      rendered));
  QVERIFY2(toolTipIsSingleLine(button->toolTip()),
           qPrintable(QStringLiteral("tooltip must lay out on one line: ") +
                      button->toolTip()));
}

/**
 * @brief The copy, QR and show buttons are icon-only; a screen reader read
 *        them as "button". Each needs an accessible name (and a tooltip),
 *        and the show button's name follows its state.
 */
void tst_passworddisplaypanel::iconOnlyFieldButtonsAreNamed() {
  AppSettings s;
  s.clipBoardType = Enums::CLIPBOARD_ON_DEMAND;
  s.useQrencode = true;
  s.hidePassword = true;
  m_panel->displayFields(QStringLiteral("secret"),
                         NamedValues{{"url", "https://example.org"}}, s);

  auto *copy = m_parent->findChild<QPushButtonWithClipboard *>();
  QVERIFY(copy != nullptr);
  QVERIFY2(!copy->accessibleName().isEmpty() && !copy->toolTip().isEmpty(),
           "the copy button must be named");

  auto *qr = m_parent->findChild<QPushButtonAsQRCode *>();
  QVERIFY(qr != nullptr);
  QVERIFY2(!qr->accessibleName().isEmpty() && !qr->toolTip().isEmpty(),
           "the QR button must be named");

  auto *show = m_parent->findChild<QPushButtonShowPassword *>();
  QVERIFY(show != nullptr);
  const QString hiddenName = show->accessibleName();
  QVERIFY2(!hiddenName.isEmpty() && !show->toolTip().isEmpty(),
           "the show button must be named");
  show->click();
  QVERIFY2(show->accessibleName() != hiddenName,
           "revealing the password must rename the button to its hide role");
  show->click();
  QCOMPARE(show->accessibleName(), hiddenName);
}

QTEST_MAIN(tst_passworddisplaypanel)
#include "tst_passworddisplaypanel.moc"
