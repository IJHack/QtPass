// SPDX-FileCopyrightText: 2014 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @class PasswordDisplayPanel
 * @brief Password-field rendering implementation.
 *
 * @see passworddisplaypanel.h
 */

#include "passworddisplaypanel.h"
#include "appsettings.h"
#include "otpcodewidget.h"
#include "qpushbuttonasqrcode.h"
#include "qpushbuttonshowpassword.h"
#include "qpushbuttonwithclipboard.h"
#include "secretlineedit.h"
#include "secrettextbrowser.h"
#include "totp.h"
#include "util.h"

#include <QBoxLayout>
#include <QDesktopServices>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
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
      delete widget;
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
  // Defence in depth: MainWindow passes FileContent::getPasswordForDisplay(),
  // which is already empty for an entry whose password line holds a shared
  // secret (an otpauth URI from `pass otp insert`, or an OTP field with a
  // seed). Refuse to render one even if it gets here.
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
      // Never render an OTP field verbatim: its value is the shared secret,
      // and addField() would both display it and hand it to a copy button.
      // The skip is unconditional, so the secret stays hidden even when OTP
      // support is switched off and otpConfig is empty.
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

void PasswordDisplayPanel::appendField(const QString &field,
                                       const QString &value,
                                       const AppSettings &s) {
  // Each row is two grid items (label + value frame), so the next free row is
  // count() / 2 — the same sequential scheme displayFields() uses.
  addField(m_grid->count() / 2, field, value, s);
}

void PasswordDisplayPanel::addField(int position, const QString &field,
                                    const QString &value,
                                    const AppSettings &s) {
  QString trimmedField = field.trimmed();
  // The password keeps its surrounding whitespace: a space or tab is a valid
  // part of a secret, and trimming it would copy and save a different password
  // than the one stored. The "\r" of a CRLF line end is already gone
  // (FileContent::passwordLine()). Every other field is still trimmed for
  // display.
  QString displayValue;
  if (trimmedField == QObject::tr("Password")) {
    displayValue = value;
  } else {
    displayValue = value.trimmed();
  }

  // Scope every rule to the widget type so the transparent background does not
  // cascade into the field's standard context menu (a child QMenu), which would
  // otherwise render transparent too.
  const QString buttonStyle =
      "QPushButton { border-style: none; background: transparent; padding: 0; "
      "margin: 0; icon-size: 16px; color: inherit; }";

  // Combine the Copy button and the line edit in one widget
  auto *frame = createFieldFrame();
  QHBoxLayout *frameLayout = qobject_cast<QHBoxLayout *>(frame->layout());
  if (s.clipBoardType != Enums::CLIPBOARD_NEVER) {
    auto *fieldLabel =
        new QPushButtonWithClipboard(displayValue, m_widgetParent);
    connect(fieldLabel, &QPushButtonWithClipboard::clicked, this,
            &PasswordDisplayPanel::copyRequested);

    fieldLabel->setStyleSheet(buttonStyle);
    frameLayout->addWidget(fieldLabel);
  }

  if (s.useQrencode) {
    auto *qrbutton = new QPushButtonAsQRCode(displayValue, m_widgetParent);
    connect(qrbutton, &QPushButtonAsQRCode::clicked, this,
            &PasswordDisplayPanel::qrRequested);
    qrbutton->setStyleSheet(buttonStyle);
    frameLayout->addWidget(qrbutton);
  }

  // Show an explicit "open in browser" button when the value is a safe
  // http(s) URL. The inline clickable link still works for URLs embedded in
  // prose; this button is the discoverable affordance for url fields.
  // Never on the password field: its value is a secret and must not be
  // surfaced in a tooltip or handed to the browser.
  if (trimmedField != QObject::tr("Password") &&
      Util::isLaunchableWebUrl(displayValue)) {
    auto *urlButton = new QPushButton(m_widgetParent);
    urlButton->setIcon(QIcon::fromTheme(QStringLiteral("applications-internet"),
                                        QIcon(":/icons/open-url.svg")));
    // Escape only for tooltip rendering (rich-text safe display). The launched
    // URL must remain the original validated value; HTML escaping would change
    // it. The <qt> wrapper forces the rich-text path: QToolTip auto-detects
    // the format, and without a tag it would show the escaped entities
    // literally (`?a=1&amp;b=2`). Plain text is not an option either, because
    // a URL may legitimately contain `&lt;`, which auto-detection treats as
    // HTML. Rich text also turns on word wrap in QToolTip, and QLabel's
    // wrapped-size heuristic would then fold the URL into a cramped multi-line
    // box, breaking it at `/` and `?`; white-space:nowrap on the block keeps
    // the tooltip on one line. (<nobr> is not enough: Qt only turns its spaces
    // into non-breaking ones.)
    urlButton->setToolTip(
        QStringLiteral("<qt style=\"white-space:nowrap\">%1</qt>")
            .arg(QObject::tr("Open %1 in browser")
                     .arg(displayValue.toHtmlEscaped())));
    urlButton->setStyleSheet(buttonStyle);
    urlButton->setCursor(Qt::PointingHandCursor);
    connect(urlButton, &QPushButton::clicked, this, [displayValue]() {
      // Re-validate before launching (defence in depth: the value is
      // immutable here, but never hand an unvalidated string to the OS
      // URL handler).
      if (Util::isLaunchableWebUrl(displayValue)) {
        QDesktopServices::openUrl(QUrl(displayValue));
      }
    });
    frame->layout()->addWidget(urlButton);
  }

  // set the echo mode to password, if the field is "password"
  const QString lineStyle =
      s.useMonospace
          ? "QLineEdit, QTextBrowser { border-style: none; background: "
            "transparent; font-family: monospace; }"
          : "QLineEdit, QTextBrowser { border-style: none; background: "
            "transparent; }";

  // 26px matches the action-button visual height for consistent alignment.
  constexpr int fieldHeight = 26;
  if (s.hidePassword && trimmedField == QObject::tr("Password")) {
    // Shown with the eye button, the password can be selected and copied;
    // SecretLineEdit marks that copy and reports it, as the value browsers do.
    auto *passwordLineEdit = new SecretLineEdit();
    connect(passwordLineEdit, &SecretLineEdit::copied, this,
            &PasswordDisplayPanel::textCopied);
    passwordLineEdit->setObjectName(trimmedField);
    passwordLineEdit->setText(displayValue);
    passwordLineEdit->setReadOnly(true);
    passwordLineEdit->setStyleSheet(lineStyle);
    passwordLineEdit->setContentsMargins(0, 0, 0, 0);
    passwordLineEdit->setEchoMode(QLineEdit::Password);
    auto *showButton =
        new QPushButtonShowPassword(passwordLineEdit, m_widgetParent);
    showButton->setStyleSheet(buttonStyle);
    showButton->setContentsMargins(0, 0, 0, 0);
    frame->layout()->addWidget(showButton);
    frame->layout()->addWidget(passwordLineEdit);
  } else {
    auto *contentTextBrowser = new SecretTextBrowser();
    connect(contentTextBrowser, &SecretTextBrowser::copied, this,
            &PasswordDisplayPanel::textCopied);
    // "Copy Link Location" in a field's menu: copied as the copy button
    // copies, with the secret hints and the autoclear.
    connect(contentTextBrowser, &SecretTextBrowser::linkCopyRequested, this,
            &PasswordDisplayPanel::copyRequested);
    contentTextBrowser->setOpenExternalLinks(true);
    contentTextBrowser->setOpenLinks(true);
    contentTextBrowser->setMaximumHeight(fieldHeight);
    contentTextBrowser->setMinimumHeight(fieldHeight);
    contentTextBrowser->setSizePolicy(
        QSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum));
    contentTextBrowser->setObjectName(trimmedField);
    {
      // One rule for every inline anchor: only launchable http(s) URLs
      // become clickable (Util::isLaunchableWebUrl, the same predicate as the
      // open-in-browser button); ssh://, ftp:// or user:pass@ URLs stay plain
      // text, because setOpenExternalLinks() would hand them straight to the
      // OS URL handler on click.
      // Both branches keep white space, which can hang Qt's layout on a run
      // of 65536 spaces; the copy button still gets the value itself.
      const QString shown = Util::boundSpaceRuns(displayValue);
      // The password is never a link, also when shown: a click on a
      // URL-shaped one handed it to the browser, its history and the
      // command line of the URL handler.
      const bool secret = trimmedField == QObject::tr("Password");
      bool linked = false;
      const QString linkedText =
          secret ? QString() : Util::linkifyUrls(shown, &linked);
      if (!linked) {
        // Nothing to link, so show the value as-is. Escaping it and calling
        // setText() only rendered as rich text when the value happened to
        // contain a '<'; otherwise "&", '"' and ">" came out as HTML entities
        // and a password such as `a&b` read `a&amp;b` on screen.
        contentTextBrowser->setPlainText(shown);
      } else {
        // Always HTML here: the text is escaped and carries anchor tags, so
        // do not leave the interpretation to setText()'s auto-detection.
        // With its white space kept, as setPlainText() above keeps it.
        contentTextBrowser->setHtml(
            QStringLiteral("<span style=\"white-space: pre-wrap;\">") +
            linkedText + QStringLiteral("</span>"));
      }
    }
    contentTextBrowser->setReadOnly(true);
    contentTextBrowser->setStyleSheet(lineStyle);
    contentTextBrowser->setContentsMargins(0, 0, 0, 0);
    frame->layout()->addWidget(contentTextBrowser);
  }

  // set into the layout
  m_grid->addWidget(new QLabel(trimmedField), position, 0);
  m_grid->addWidget(frame, position, 1);
}

/**
 * @brief Build the bordered container every field row's value side lives in.
 *
 * Shared by addField() and addOtpField() so the two cannot drift apart on
 * spacing or border colour.
 * @return An empty QFrame carrying a QHBoxLayout.
 */
/**
 * @brief Apply the field-frame border, coloured from the current palette.
 *
 * The colour is baked into the stylesheet string (a `palette(mid)` reference
 * would be resolved once at polish time and never again), so this has to be
 * re-run from refreshPalette() when the theme changes.
 */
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

auto PasswordDisplayPanel::createFieldFrame() -> QFrame * {
  auto *frame = new QFrame();
  auto *frameLayout = new QHBoxLayout();
  frameLayout->setContentsMargins(5, 2, 2, 2);
  frameLayout->setSpacing(0);
  frame->setLayout(frameLayout);
  applyFrameStyle(frame);
  return frame;
}

/**
 * @brief Render the live one-time password row.
 *
 * Exactly two grid items are added (label plus frame), like every other row,
 * so appendField()'s count()/2 row arithmetic stays valid. The code, its copy
 * button and the countdown all live inside the frame.
 *
 * AppSettings::hidePassword deliberately does not apply: it is keyed on the
 * password field and exists to protect a long-lived secret, whereas hiding a
 * code that expires in seconds behind a reveal button next to a visible
 * countdown would only get in the way. No QR button is offered either, since a
 * QR code of the configuration would put the shared secret on screen.
 * @param position Grid row to render into.
 * @param otpConfig Raw OTP configuration, as stored in the entry.
 * @param s AppSettings snapshot supplying display settings.
 */
void PasswordDisplayPanel::addOtpField(int position, const QString &otpConfig,
                                       const AppSettings &s) {
  const std::optional<Totp::Settings> settings = Totp::parse(otpConfig);
  if (!settings.has_value()) {
    // Report the problem without echoing what the user stored: the value is
    // still a would-be secret, so it gets neither a copy nor a QR button.
    AppSettings inert = s;
    inert.clipBoardType = Enums::CLIPBOARD_NEVER;
    inert.useQrencode = false;
    addField(position, QObject::tr("OTP Code"),
             QObject::tr("No OTP code found in this password entry"), inert);
    return;
  }

  auto *frame = createFieldFrame();
  auto *otpWidget =
      new OtpCodeWidget(*settings, s.clipBoardType != Enums::CLIPBOARD_NEVER,
                        s.useMonospace, frame);
  connect(otpWidget, &OtpCodeWidget::copyRequested, this,
          &PasswordDisplayPanel::copyRequested);
  frame->layout()->addWidget(otpWidget);

  m_grid->addWidget(new QLabel(QObject::tr("OTP Code")), position, 0);
  m_grid->addWidget(frame, position, 1);
}
