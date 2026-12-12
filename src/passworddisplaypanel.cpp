// SPDX-FileCopyrightText: 2014 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements PasswordDisplayPanel; the value browser and
 *        open-in-browser button are built by file-local helpers.
 */
#include "passworddisplaypanel.h"
#include "appsettings.h"
#include "otpcodewidget.h"
#include "qpushbuttonasqrcode.h"
#include "qpushbuttonshowpassword.h"
#include "qpushbuttonwithclipboard.h"
#include "secretlineedit.h"
#include "secrettextbrowser.h"
#include "themedicon.h"
#include "totp.h"
#include "util.h"

#include <QBoxLayout>
#include <QDesktopServices>
#include <QDrag>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPalette>
#include <QPushButton>
#include <QTextBrowser>
#include <QUrl>

PasswordDisplayPanel::PasswordDisplayPanel(QGridLayout *grid,
                                           QBoxLayout *container,
                                           QWidget *widgetParent,
                                           QObject *parent)
    : QObject(parent), m_grid(grid), m_container(container),
      m_widgetParent(widgetParent) {}

void PasswordDisplayPanel::clear() {
  while (m_grid->count() > 0) {
    QLayoutItem *item = m_grid->takeAt(0);
    if (QWidget *widget = item->widget()) {
      // A drag out of a field value runs QDrag::exec() inside the value
      // widget's own mouse handler, and clear() can be reached from that
      // nested event loop (a drop on the search box, the panel autoclear
      // timer, a second "qtpass NAME"). Deleting the row then - even with
      // deleteLater(), which the drag's loop would deliver - frees it under
      // its own handler and crashes. A row that has a QDrag among its children
      // is hidden now and deleted once that QDrag is gone, which Qt does after
      // the drag ends; rows without a drag are deleted at once as before.
      const QList<QDrag *> drags = widget->findChildren<QDrag *>();
      if (drags.isEmpty()) {
        delete widget;
      } else {
        widget->hide();
        connect(drags.last(), &QObject::destroyed, widget,
                [widget]() { widget->deleteLater(); });
      }
    }
    delete item;
  }
  m_container->setSpacing(0);
}

auto PasswordDisplayPanel::currentOtpCode() const -> QString {
  // displayFields() renders at most one OTP row, so the first match is it.
  for (int i = 0; i < m_grid->count(); ++i) {
    QWidget *widget = m_grid->itemAt(i)->widget();
    if (widget == nullptr) {
      continue;
    }
    if (auto *otp = widget->findChild<OtpCodeWidget *>()) {
      return otp->code();
    }
  }
  return {};
}

void PasswordDisplayPanel::displayFields(const QString &password,
                                         const NamedValues &namedValues,
                                         const AppSettings &s,
                                         const QString &otpConfig) {
  // Rows are numbered as they are added rather than assuming the password
  // occupies row 0: an entry written by `pass otp insert` has no password row,
  // and starting at 1 regardless left an empty grid row above the OTP row.
  int position = 0;
  // Defence in depth: getPasswordForDisplay() already blanks a password line
  // that holds a shared secret (an otpauth URI from `pass otp insert`, or an
  // OTP field holding a seed); refuse one here too.
  if (!password.isEmpty() && !FileContent::isOtpPasswordLine(password)) {
    // The password is hidden in addField when needed.
    addField(position, QObject::tr("Password"), password, s);
    ++position;
  }
  bool otpRendered = false;
  for (const NamedValue &nv : namedValues) {
    // Keyed on the value too: a field called anything whose value is an otpauth
    // URI is still a shared secret, and isLineHidden() hides it from the text
    // browser, so suppressing only OTP/TOTP names leaked `2fa:` and friends.
    if (FileContent::isOtpFieldName(nv.name) ||
        FileContent::carriesOtpUri(nv.value)) {
      // Never render an OTP field verbatim: addField() would display the
      // shared secret and hand it to a copy button. Unconditional, so it stays
      // hidden when OTP support is off and otpConfig is empty.
      if (!otpRendered && !otpConfig.isEmpty()) {
        addOtpField(position, otpConfig, s);
        ++position;
        otpRendered = true;
      }
      continue;
    }
    addField(position, nv.name, nv.value, s);
    ++position;
  }
  // The configuration came from the entry body rather than from a field.
  if (!otpConfig.isEmpty() && !otpRendered) {
    addOtpField(position, otpConfig, s);
  }
  m_container->setSpacing(m_grid->count() == 0 ? 0 : 6);
}

namespace {

// Scope every rule to the widget type so the transparent background does not
// cascade into the field's standard context menu (a child QMenu), which would
// otherwise render transparent too.
constexpr const char *kButtonStyle =
    "QPushButton { border-style: none; background: transparent; padding: 0; "
    "margin: 0; icon-size: 16px; color: inherit; }";

// 26px matches the action-button visual height for consistent alignment.
constexpr int kFieldHeight = 26;

/// A read-only, one-line browser showing @p value. Only launchable http(s)
/// URLs become anchors (the open-in-browser button's predicate):
/// setOpenExternalLinks() would hand ssh://, ftp:// or user:pass@ URLs
/// straight to the OS URL handler on click. With @p links false nothing
/// does: a secret is shown, never opened.
auto valueBrowser(const QString &field, const QString &value,
                  const QString &lineStyle, bool links) -> SecretTextBrowser * {
  auto *browser = new SecretTextBrowser();
  browser->setOpenExternalLinks(true);
  browser->setOpenLinks(true);
  browser->setMaximumHeight(kFieldHeight);
  browser->setMinimumHeight(kFieldHeight);
  browser->setSizePolicy(
      QSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum));
  browser->setObjectName(field);
  // Both branches keep white space, which can hang Qt's layout on a run of
  // 65536 spaces; the copy button still gets the value itself. One line:
  // a carriage return or U+2029 in a value made a block each, millions of
  // them for a crafted password line.
  const QString shown =
      Util::boundSpaceRuns(Util::withoutOtherBlockBreaks(value));
  // A value of hundreds of thousands of letters in a row (a crafted
  // password line) wraps anywhere: at word boundaries Qt took minutes.
  if (Util::hasLongUnbrokenRun(shown)) {
    browser->setWordWrapMode(QTextOption::WrapAnywhere);
  }
  bool linked = false;
  const QString linkedText =
      links ? Util::linkifyUrls(shown, &linked) : QString();
  if (linked) {
    // Always HTML here: the text is escaped and carries anchor tags, so do
    // not leave the interpretation to setText()'s auto-detection. With its
    // white space kept, as setPlainText() below keeps it.
    browser->setHtml(QStringLiteral("<span style=\"white-space: pre-wrap;\">") +
                     linkedText + QStringLiteral("</span>"));
  } else {
    // Plain text: escaping plus setText() showed `a&b` as `a&amp;b` unless
    // the value happened to contain a '<'.
    browser->setPlainText(shown);
  }
  browser->setReadOnly(true);
  browser->setStyleSheet(lineStyle);
  browser->setContentsMargins(0, 0, 0, 0);
  return browser;
}

/// An "open in browser" button for @p url, already validated.
auto urlButton(const QString &url, QWidget *parent) -> QPushButton * {
  auto *button = new QPushButton(parent);
  button->setIcon(ThemedIcon::fromTheme(QStringLiteral("applications-internet"),
                                        QStringLiteral("open-url")));
  // Escape for the tooltip only; the launched URL stays the validated value.
  // <qt> forces rich text: auto-detection would show `&amp;` literally, and
  // plain text misreads a URL containing `&lt;`. Rich text wraps, breaking
  // the URL at `/` and `?`; white-space:nowrap keeps it on one line (<nobr>
  // is not enough: Qt only makes its spaces non-breaking).
  button->setToolTip(
      QStringLiteral("<qt style=\"white-space:nowrap\">%1</qt>")
          .arg(QObject::tr("Open %1 in browser").arg(url.toHtmlEscaped())));
  button->setStyleSheet(QString::fromLatin1(kButtonStyle));
  button->setCursor(Qt::PointingHandCursor);
  QObject::connect(button, &QPushButton::clicked, button, [url]() {
    // Re-validate: never hand an unvalidated string to the OS URL handler.
    if (Util::isLaunchableWebUrl(url)) {
      QDesktopServices::openUrl(QUrl(url));
    }
  });
  return button;
}

} // namespace

void PasswordDisplayPanel::setMarkedSecrets(const QStringList &names) {
  // Case-folded into a set once: isSecret() runs for every field line of an
  // entry, and a store's .templates may mark thousands of names, so a scan
  // of the list per line froze the window for minutes.
  m_markedSecrets.clear();
  for (const QString &name : names) {
    m_markedSecrets.insert(name.toCaseFolded());
  }
}

auto PasswordDisplayPanel::hides(const QString &field,
                                 const AppSettings &s) const -> bool {
  return s.hidePassword &&
         (s.hideAllFields || field == QObject::tr("Password") ||
          isSecret(field, s));
}

auto PasswordDisplayPanel::isSecret(const QString &field,
                                    const AppSettings &s) const -> bool {
  if (!s.hidePassword) {
    return false;
  }
  const bool marked = m_markedSecrets.contains(field.toCaseFolded());
  return marked || (s.hideSecretFields &&
                    FileContent::isSecretFieldName(field, s.secretFieldNames));
}

void PasswordDisplayPanel::addActionButtons(QLayout *layout,
                                            const QString &field,
                                            const QString &value,
                                            const AppSettings &s) {
  const QString buttonStyle = QString::fromLatin1(kButtonStyle);
  if (s.clipBoardType != Enums::CLIPBOARD_NEVER) {
    auto *copy = new QPushButtonWithClipboard(value, m_widgetParent);
    connect(copy, &QPushButtonWithClipboard::textClicked, this,
            &PasswordDisplayPanel::copyRequested);
    copy->setStyleSheet(buttonStyle);
    layout->addWidget(copy);
  }
  if (s.useQrencode) {
    auto *qr = new QPushButtonAsQRCode(value, m_widgetParent);
    connect(qr, &QPushButtonAsQRCode::textClicked, this,
            &PasswordDisplayPanel::qrRequested);
    qr->setStyleSheet(buttonStyle);
    layout->addWidget(qr);
  }
  // Never on the password field, nor on any field hidden like it: its value
  // must not reach a tooltip or the browser. A field shown in plain view
  // keeps its link.
  if (field != QObject::tr("Password") && !hides(field, s) &&
      Util::isLaunchableWebUrl(value)) {
    layout->addWidget(urlButton(value, m_widgetParent));
  }
}

void PasswordDisplayPanel::addHiddenPassword(QLayout *layout,
                                             const QString &field,
                                             const QString &value,
                                             const QString &lineStyle) {
  // Shown with the eye button, the password can be selected and copied;
  // SecretLineEdit marks that copy and reports it, as the value browsers do.
  auto *passwordLineEdit = new SecretLineEdit();
  connect(passwordLineEdit, &SecretLineEdit::copied, this,
          &PasswordDisplayPanel::textCopied);
  passwordLineEdit->setObjectName(field);
  // As stored: the line-break filter is for input, and the eye button and a
  // copy must show and copy the password the entry holds.
  passwordLineEdit->setStoredText(value);
  passwordLineEdit->setReadOnly(true);
  passwordLineEdit->setStyleSheet(lineStyle);
  passwordLineEdit->setContentsMargins(0, 0, 0, 0);
  passwordLineEdit->setEchoMode(QLineEdit::Password);
  auto *showButton =
      new QPushButtonShowPassword(passwordLineEdit, m_widgetParent);
  showButton->setStyleSheet(QString::fromLatin1(kButtonStyle));
  showButton->setContentsMargins(0, 0, 0, 0);
  layout->addWidget(showButton);
  layout->addWidget(passwordLineEdit);
}

void PasswordDisplayPanel::addField(int position, const QString &field,
                                    const QString &value,
                                    const AppSettings &s) {
  const QString trimmedField = field.trimmed();
  // The password row keeps its value exactly: a leading or trailing space is
  // part of the password, so the copy button, QR code and revealed text must
  // return what is stored, as Ctrl+C on the tree and the edit dialog do. The
  // carriage return of a CRLF line end is gone already
  // (FileContent::passwordLine()), and dropping another here would make this
  // row disagree with Ctrl+C. Every other row is `name: value`, where the
  // whitespace around the value is layout and is trimmed.
  const QString displayValue =
      trimmedField == QObject::tr("Password") ? value : value.trimmed();
  QFrame *frame = createFieldFrame();
  addActionButtons(frame->layout(), trimmedField, displayValue, s);
  const QString lineStyle =
      s.useMonospace
          ? "QLineEdit, QTextBrowser { border-style: none; background: "
            "transparent; font-family: monospace; }"
          : "QLineEdit, QTextBrowser { border-style: none; background: "
            "transparent; }";
  // The password, and with it the other secrets an entry holds (a PIN, a
  // CVV, an API key, what a template marks): behind the eye button too.
  if (hides(trimmedField, s)) {
    addHiddenPassword(frame->layout(), trimmedField, displayValue, lineStyle);
  } else {
    // A password or another secret is never a link, also when shown: a
    // click on a URL-shaped one handed it to the browser, its history and
    // the command line of the URL handler.
    AppSettings asHidden = s;
    asHidden.hidePassword = true;
    asHidden.hideSecretFields = true;
    const bool secret = trimmedField == QObject::tr("Password") ||
                        isSecret(trimmedField, asHidden);
    SecretTextBrowser *browser =
        valueBrowser(trimmedField, displayValue, lineStyle, !secret);
    connect(browser, &SecretTextBrowser::copied, this,
            &PasswordDisplayPanel::textCopied);
    // "Copy Link Location" in a field's menu: copied as the copy button
    // copies, with the secret hints and the autoclear.
    connect(browser, &SecretTextBrowser::linkCopyRequested, this,
            &PasswordDisplayPanel::copyRequested);
    frame->layout()->addWidget(browser);
  }
  // Plain text before the name is set: a field name comes from the entry,
  // and as rich text <img src="/dev/zero"> has Qt read that file without end.
  auto *label = new QLabel();
  label->setTextFormat(Qt::PlainText);
  // Bounded: the label sizes the main window.
  label->setText(Util::shownName(trimmedField));
  addRow(position, label, frame);
}

void PasswordDisplayPanel::addRow(int position, QLabel *label, QFrame *frame) {
  m_grid->addWidget(label, position, 0);
  m_grid->addWidget(frame, position, 1);
  label->installEventFilter(this);
  frame->installEventFilter(this);
  // The value widgets swallow mouse events before the frame sees them.
  for (QWidget *child : frame->findChildren<QWidget *>()) {
    child->installEventFilter(this);
  }
}

auto PasswordDisplayPanel::eventFilter(QObject *watched, QEvent *event)
    -> bool {
  if (event->type() == QEvent::MouseButtonDblClick &&
      static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) {
    emit editRequested();
    return true;
  }
  return QObject::eventFilter(watched, event);
}

// The colour is baked into the stylesheet (a `palette(mid)` reference
// resolves once at polish time), so refreshPalette() re-runs this.
void PasswordDisplayPanel::applyFrameStyle(QFrame *frame) const {
  const QString borderColor =
      m_widgetParent->palette().color(QPalette::Mid).name();
  frame->setStyleSheet(QStringLiteral(".QFrame{border: 1px solid %1; "
                                      "border-radius: 5px;}")
                           .arg(borderColor));
}

void PasswordDisplayPanel::refreshPalette() {
  for (int i = 0; i < m_grid->count(); ++i) {
    if (auto *frame = qobject_cast<QFrame *>(m_grid->itemAt(i)->widget())) {
      applyFrameStyle(frame);
    }
  }
}

// Shared by addField() and addOtpField() so they cannot drift apart on
// spacing or border colour.
auto PasswordDisplayPanel::createFieldFrame() -> QFrame * {
  auto *frame = new QFrame();
  auto *frameLayout = new QHBoxLayout();
  frameLayout->setContentsMargins(5, 2, 2, 2);
  frameLayout->setSpacing(0);
  frame->setLayout(frameLayout);
  applyFrameStyle(frame);
  return frame;
}

// One label plus one frame, like every row, so grid rows match
// displayFields()' position counter. hidePassword does not apply (the code
// expires in seconds, next to a visible countdown), and there is no QR
// button: a QR of the configuration would show the shared secret.
void PasswordDisplayPanel::addOtpField(int position, const QString &otpConfig,
                                       const AppSettings &s) {
  Totp::Refusal why = Totp::Refusal::None;
  const std::optional<Totp::Settings> settings = Totp::parse(otpConfig, &why);
  if (!settings.has_value()) {
    // Report the problem without echoing what the user stored: the value is
    // still a would-be secret, so it gets neither a copy nor a QR button.
    // Why it gives no code (HOTP, an export, an unknown algorithm), where
    // parse() can say.
    AppSettings inert = s;
    inert.clipBoardType = Enums::CLIPBOARD_NEVER;
    inert.useQrencode = false;
    inert.hidePassword = false; // a message, never behind the eye button
    const QString reason = Totp::describe(why);
    addField(position, QObject::tr("OTP code"),
             reason.isEmpty()
                 ? QObject::tr("No OTP code found in this password entry")
                 : reason,
             inert);
    return;
  }

  auto *frame = createFieldFrame();
  auto *otpWidget =
      new OtpCodeWidget(*settings, s.clipBoardType != Enums::CLIPBOARD_NEVER,
                        s.useMonospace, frame);
  connect(otpWidget, &OtpCodeWidget::copyRequested, this,
          &PasswordDisplayPanel::copyRequested);
  frame->layout()->addWidget(otpWidget);

  addRow(position, new QLabel(QObject::tr("OTP code")), frame);
}
