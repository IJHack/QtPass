// SPDX-FileCopyrightText: 2015 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include "passworddialog.h"
#include "filecontent.h"
#include "pass.h"
#include "passwordconfiguration.h"
#include "qtpasssettings.h"
#include "secretlineedit.h"
#include "totp.h"
#include "ui_passworddialog.h"
#include "util.h"
#include <algorithm>

#include <QAction>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QHash>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QShortcut>
#include <QTextDocument>
#include <utility>

#ifdef QT_DEBUG
#include "debughelper.h"
#endif

namespace {
/// Dynamic property holding a field row's verbatim source line, so
/// getPassword() can write an untouched field back exactly as it was read.
const char kOriginalLineProperty[] = "qtpassOriginalLine";

/**
 * @brief A one-line field's text without the CR and LF a paste or a drop can
 * put into a QLineEdit. Each field is written as one line of the entry, so a
 * break of its own would end that line early: a password pasted as
 * "\nhunter2" was saved as an empty first line.
 * @param text The field's text.
 * @return The text with every CR and LF removed.
 */
auto oneLine(QString text) -> QString {
  text.remove(QLatin1Char('\n'));
  text.remove(QLatin1Char('\r'));
  return text;
}
} // namespace

/**
 * @brief PasswordDialog::PasswordDialog basic constructor.
 * @param passConfig configuration constant
 * @param parent
 */
PasswordDialog::PasswordDialog(PasswordConfiguration passConfig,
                               QWidget *parent)
    : QDialog(parent), ui(new Ui::PasswordDialog),
      m_passConfig(std::move(passConfig)), m_pass(QtPassSettings::getPass()) {
  // m_pass is captured once from the singleton here. This constructor is
  // only reached from tests; production always uses the two-arg overload
  // that receives an explicit Pass* with a stable, caller-controlled lifetime.
  m_templating = false;
  m_isNew = false;

  ui->setupUi(this);
  ui->lineEditPassword->setMaxLength(SecretLineEdit::kMaxLength);
  setLength(m_passConfig.length);
  setPasswordCharTemplate(m_passConfig.selected);

  connect(m_pass, &Pass::finishedShow, this, &PasswordDialog::setPass);
}

/**
 * @brief PasswordDialog::PasswordDialog complete constructor.
 * @param file
 * @param isNew
 * @param parent pointer
 */
PasswordDialog::PasswordDialog(Pass *pass, const AppSettings &s, QString file,
                               const bool &isNew, QWidget *parent)
    : QDialog(parent), ui(new Ui::PasswordDialog), m_pass(pass),
      m_file(std::move(file)), m_isNew(isNew) {

  ui->setupUi(this);
  // QLineEdit's own limit of 32767 cut a long key line, and OK saved the cut
  // value (see SecretLineEdit::kMaxLength).
  ui->lineEditPassword->setMaxLength(SecretLineEdit::kMaxLength);

  setWindowTitle(this->windowTitle() + " " + m_file);
  m_passConfig = s.passwordConfiguration;
  usePwgen(s.usePwgen);
  setTemplate(s.passTemplate, s.useTemplate);
  templateAll(s.templateAllFields);

  setLength(m_passConfig.length);
  setPasswordCharTemplate(m_passConfig.selected);

  connect(m_pass, &Pass::finishedShow, this, &PasswordDialog::setPass);
  connect(m_pass, &Pass::processErrorExit, this, &PasswordDialog::onShowError);
  connect(m_pass, &Pass::finishedInsert, this,
          &PasswordDialog::onInsertFinished);
  connect(m_pass, &Pass::insertFailed, this, &PasswordDialog::onInsertFailed);
  connect(this, &PasswordDialog::rejected, this, &PasswordDialog::on_rejected);

  if (!isNew) {
    // Show() is asynchronous: it forks gpg/pass and finishedShow only lands
    // once the event loop runs again, so right after construction the fields
    // are still empty. Clicking Ok in that window used to report Accepted
    // while writing nothing, and the late setPass() then overwrote whatever
    // was typed. Lock the editor and Ok until the decrypt arrives.
    ui->statusLabel->setText(tr("Decrypting…"));
    setEditorEnabled(false);
    ui->buttonBox->button(QDialogButtonBox::Ok)->setEnabled(false);
    m_pass->Show(m_file);
  }
}

/**
 * @brief PasswordDialog::~PasswordDialog basic destructor.
 */
PasswordDialog::~PasswordDialog() { delete ui; }

/**
 * @brief PasswordDialog::on_checkBoxShow_stateChanged hide or show passwords.
 * @param arg1
 */
void PasswordDialog::on_checkBoxShow_stateChanged(int arg1) {
  if (arg1) {
    ui->lineEditPassword->setEchoMode(QLineEdit::Normal);
  } else {
    ui->lineEditPassword->setEchoMode(QLineEdit::Password);
  }
}

/**
 * @brief PasswordDialog::on_createPasswordButton_clicked generate a random
 * password.
 */
void PasswordDialog::on_createPasswordButton_clicked() {
  ui->widget->setEnabled(false);
  const int currentIndex = ui->passwordTemplateSwitch->currentIndex();
  if (currentIndex < 0 ||
      currentIndex >= static_cast<int>(PasswordConfiguration::CHARSETS_COUNT)) {
    ui->widget->setEnabled(true);
    return;
  }

  QString newPass = m_pass->generatePassword(
      static_cast<unsigned int>(ui->spinBox_pwdLength->value()),
      m_passConfig.Characters[static_cast<PasswordConfiguration::characterSet>(
          currentIndex)]);
  if (!newPass.isEmpty()) {
    ui->lineEditPassword->setText(newPass);
  }
  ui->widget->setEnabled(true);
}

void PasswordDialog::accept() {
  if (m_saving) {
    return;
  }
  save();
}

void PasswordDialog::reject() {
  if (m_saving) {
    const QMessageBox::StandardButton answer = QMessageBox::question(
        this, tr("Still saving"),
        tr("The entry is still being saved. Close the dialog anyway? If "
           "saving then fails, what you typed is lost."),
        QMessageBox::Yes | QMessageBox::No, QMessageBox::No);
    // The insert may have reported while the question was up.
    if (answer != QMessageBox::Yes || !m_saving) {
      return;
    }
    // Whatever the insert reports later, the main window shows it.
    m_saving = false;
  }
  QDialog::reject();
}

/**
 * @brief PasswordDialog::save insert the entry and wait for the result.
 */
void PasswordDialog::save() {
  // For an existing entry, refuse to save until its decrypted content has
  // loaded (Show is asynchronous). getPassword() always returns at least a
  // newline, so the previous isEmpty() check never fired and clicking OK early
  // overwrote the entry with the empty dialog fields.
  if (!m_isNew && !m_contentLoaded) {
    return;
  }

  // Canonicalise before serialising: getPassword() stays a dumb serializer.
  normalizeOtpField();

  QString newValue = getPassword();
  if (newValue.right(1) != "\n") {
    newValue += "\n";
  }

  // Saving over an entry encrypts it to its folder's list as it is now. A
  // list that changed under the entry (removed, or its folder renamed past
  // it, so a parent's list applies) would hand it to someone who cannot read
  // it: asked, and asked again if the answer was given for a list that
  // changed while the question was open.
  if (!m_isNew) {
    QStringList shown;
    for (QStringList gain = m_pass->readersAnEditWouldAdd(m_file);
         !gain.isEmpty() && gain != shown;
         gain = m_pass->readersAnEditWouldAdd(m_file)) {
      shown = gain;
      // Plain text: the names are user IDs, chosen by whoever holds the
      // key the question is about, and markup in one could restyle the
      // text or hide the name.
      QMessageBox box(QMessageBox::Question, tr("Give this entry new readers?"),
                      tr("Saving re-encrypts %1 to its folder's recipients, "
                         "and that now includes someone who cannot read it: "
                         "%2.\n\nIf you did not change who may read this "
                         "folder, its recipient list may have been changed or "
                         "removed, or the folder renamed or moved. Save "
                         "anyway?")
                          .arg(m_file, gain.join(QStringLiteral(", "))),
                      QMessageBox::Save | QMessageBox::Cancel, this);
      box.setTextFormat(Qt::PlainText);
      box.setDefaultButton(QMessageBox::Cancel);
      if (box.exec() != QMessageBox::Save) {
        return;
      }
    }
  }

  setSaving(true);
  // A refusal (an unusable or unsigned .gpg-id) comes through critical()
  // before Insert() returns, with nothing started that could still report.
  QString refusal;
  const QMetaObject::Connection refused =
      connect(m_pass, &Pass::critical, this,
              [&refusal](const QString &, const QString &message) {
                refusal = message;
              });
  m_pass->Insert(m_file, newValue, !m_isNew);
  disconnect(refused);
  if (m_saving && !refusal.isEmpty()) {
    setSaving(false);
    showNotSaved(refusal);
  }
}

void PasswordDialog::setSaving(bool saving) {
  if (saving) {
    m_focusBeforeSave = focusWidget();
  }
  m_saving = saving;
  setEditorEnabled(!saving);
  // Cancel stays: a save that never reports (an unanswered PIN prompt, a
  // queue held up by a hanging pull) must not leave quitting as the only
  // way out. reject() asks first.
  ui->buttonBox->button(QDialogButtonBox::Ok)->setEnabled(!saving);
  ui->statusLabel->setText(saving ? tr("Saving…") : QString());
  if (!saving) {
    // Disabling the widget with the focus moved it onto Cancel, which then
    // became the default: the next Enter, pressed to try again, would close
    // the dialog and drop what was typed. The focus goes back where it was,
    // or to the password; Cancel losing it makes OK the default again.
    QWidget *back = m_focusBeforeSave;
    m_focusBeforeSave = nullptr;
    if (back == nullptr || !back->isEnabled() || !back->isVisible()) {
      back = ui->lineEditPassword;
    }
    back->setFocus(Qt::OtherFocusReason);
  }
}

void PasswordDialog::onInsertFinished() {
  // Only one insert can be in flight while this modal dialog waits: an
  // earlier dialog closed only once its own had reported.
  if (!m_saving) {
    return;
  }
  setSaving(false);
  QDialog::accept();
}

void PasswordDialog::onInsertFailed(const QString &err, bool written) {
  if (!m_saving) {
    return;
  }
  setSaving(false);
  // The entry is in the store and a later step (git add or commit) failed,
  // which the main window reports. Kept open, a new entry could only be
  // tried again under a name it now has.
  if (m_isNew && written) {
    QDialog::accept();
    return;
  }
  showNotSaved(err);
}

void PasswordDialog::showNotSaved(const QString &err) {
  ui->statusLabel->setText(tr("Not saved: %1").arg(err.trimmed()));
}

/**
 * @brief PasswordDialog::on_rejected handle Cancel click for QDialog
 */
void PasswordDialog::on_rejected() { setPassword(QString()); }

/**
 * @brief PasswordDialog::setPassword populate the (templated) fields.
 * @param password
 */
void PasswordDialog::setPassword(const QString &password) {
  // Which lines become fields is the user's choice, not ours: the template's
  // fields when templating is on, every `key: value` line only with "Template
  // all fields". Forcing allFields (#1138, for #132) turned every such line
  // in every store into a label-locked widget, also with templates off, and
  // took away plain-text editing of those lines (#1766). The same rule is
  // applied in MainWindow when rendering the entry.
  FileContent fileContent =
      FileContent::parse(password, m_templating ? m_fields : QStringList(),
                         m_templating && m_allFields);
  ui->lineEditPassword->setText(fileContent.getPassword());

  QWidget *previous = ui->checkBoxShow;
  // first set templated values
  NamedValues namedValues = fileContent.getNamedValues();
  for (QLineEdit *line : std::as_const(m_templateLines)) {
    const NamedValue nv = namedValues.takeNamedValue(line->objectName());
    line->setText(nv.value);
    line->setProperty(kOriginalLineProperty, nv.originalLine);
    previous = line;
  }
  // show remaining values (if there are)
  // Remove previously created dynamic widgets to prevent duplicates and leaks
  for (QLineEdit *line : std::as_const(m_otherLines)) {
    ui->formLayout->removeRow(line);
  }
  m_otherLines.clear();
  for (const NamedValue &nv : std::as_const(namedValues)) {
    auto *line = new QLineEdit();
    line->setMaxLength(SecretLineEdit::kMaxLength);
    line->setObjectName(nv.name);
    line->setText(nv.value);
    line->setProperty(kOriginalLineProperty, nv.originalLine);
    ui->formLayout->addRow(new QLabel(nv.name), line);
    setTabOrder(previous, line);
    m_otherLines.append(line);
    previous = line;
  }

  // setPlainText (not insertPlainText) so re-populating replaces the body
  // instead of appending a second copy, which would be saved back as
  // duplicated content.
  ui->plainTextEdit->setPlainText(fileContent.getRemainingData());
  m_loadedNotes = fileContent.getRemainingData();
  m_loadedNotesShown = ui->plainTextEdit->document()->toRawText();

  // m_otherLines was just rebuilt, so the OTP field may be a new widget.
  hookOtpField();
}

/**
 * @brief PasswordDialog::otpLineEdit find the OTP configuration field.
 * @return the matching QLineEdit, or nullptr when there is none
 */
auto PasswordDialog::otpLineEdit() const -> QLineEdit * {
  QList<QLineEdit *> allLines(m_templateLines);
  allLines.append(m_otherLines);
  QLineEdit *firstMatch = nullptr;
  for (QLineEdit *line : std::as_const(allLines)) {
    if (!FileContent::isOtpFieldName(line->objectName())) {
      continue;
    }
    // Prefer a populated field. The default template creates an empty `OTP`
    // widget, and setPassword() fills template widgets by exact name, so an
    // entry storing `TOTP:` leaves that one empty and puts the real secret in
    // m_otherLines. Returning the empty template widget meant the actual value
    // was never validated or normalised.
    if (!line->text().trimmed().isEmpty()) {
      return line;
    }
    if (firstMatch == nullptr) {
      firstMatch = line;
    }
  }
  return firstMatch;
}

/**
 * @brief PasswordDialog::hookOtpField attach validation to the OTP field.
 *
 * setTemplate() and setPassword() both recreate the field widgets, so this is
 * called from each of them rather than once from the constructor.
 */
void PasswordDialog::hookOtpField() {
  // Drop the previous warning indicator. Only m_otherLines widgets are deleted
  // by removeRow(); a template widget survives, so simply forgetting the action
  // left it installed forever and the next validate added a second icon.
  //
  // m_otpWarning is a QPointer, so it is already null when the QLineEdit that
  // owned the action was one of the m_otherLines widgets setPassword() just
  // deleted — dereferencing a raw pointer here was a use-after-free.
  if (!m_otpWarning.isNull()) {
    if (auto *owner = qobject_cast<QWidget *>(m_otpWarning->parent())) {
      owner->removeAction(m_otpWarning);
    }
    delete m_otpWarning;
  }
  m_otpWarning = nullptr;
  m_otpFieldEdited = false;

  QLineEdit *otp = otpLineEdit();
  if (otp == nullptr) {
    return;
  }
  otp->setPlaceholderText(tr("otpauth:// URI or base32 secret"));
  connect(otp, &QLineEdit::textChanged, this, &PasswordDialog::validateOtpField,
          Qt::UniqueConnection);
  // textEdited, not textChanged: it fires only for user input, so programmatic
  // population does not count as the user having touched the field.
  connect(
      otp, &QLineEdit::textEdited, this, [this]() { m_otpFieldEdited = true; },
      Qt::UniqueConnection);
  // Canonicalise as soon as the user leaves the field, so the value they end
  // up saving is the value they were shown.
  connect(otp, &QLineEdit::editingFinished, this,
          &PasswordDialog::normalizeOtpField, Qt::UniqueConnection);
  validateOtpField();
}

/**
 * @brief PasswordDialog::validateOtpField flag an unusable OTP value.
 */
void PasswordDialog::validateOtpField() {
  QLineEdit *otp = otpLineEdit();
  if (otp == nullptr) {
    return;
  }

  const QString text = otp->text().trimmed();
  const bool bad = !text.isEmpty() && !Totp::isValid(text);
  if (bad) {
    if (m_otpWarning.isNull()) {
      // Theme-aware indicator: no hardcoded colours and no extra layout row.
      m_otpWarning =
          otp->addAction(QIcon::fromTheme(QStringLiteral("dialog-warning")),
                         QLineEdit::TrailingPosition);
    }
    otp->setToolTip(tr("Invalid OTP secret"));
  } else {
    if (!m_otpWarning.isNull()) {
      otp->removeAction(m_otpWarning);
      delete m_otpWarning;
      m_otpWarning = nullptr;
    }
    otp->setToolTip(QString());
  }
}

// Only a value typed or pasted into this field is rewritten; an untouched
// one, otpauth:// URI or not, is written back as read. Base32::sanitizeInput()
// maps 1 to L and 8 to B, so a backup code like `12345678` passes as base32
// and was silently rewritten on any OK. A bare secret left alone still works:
// Totp::parse() accepts one.
void PasswordDialog::normalizeOtpField() {
  QLineEdit *otp = otpLineEdit();
  if (otp == nullptr) {
    return;
  }
  const QString text = otp->text().trimmed();
  if (text.isEmpty()) {
    return;
  }
  // Only what the user typed or pasted here: an untouched line is written
  // back as it was read, as every other untouched line is (#2147).
  // Canonicalising it on every OK lost parameters with capitalised names, the
  // text after a "#", and turned backup codes into secrets.
  if (!m_otpFieldEdited) {
    return;
  }
  // fileName(), not completeBaseName(): the latter truncates at the last dot,
  // turning an entry called github.com into a label of "github". m_file already
  // has its .gpg suffix stripped by MainWindow::getFile().
  const QString canonical = Totp::normalize(text, QFileInfo(m_file).fileName());
  if (!canonical.isEmpty()) {
    otp->setText(canonical);
  }
}

/**
 * @brief PasswordDialog::getPassword  join the (templated) fields to a QString
 * for writing back.
 * @return collapsed password.
 */
auto PasswordDialog::getPassword() -> QString {
  QString passFile = oneLine(ui->lineEditPassword->text()) + "\n";
  QList<QLineEdit *> allLines(m_templateLines);
  allLines.append(m_otherLines);
  for (QLineEdit *line : std::as_const(allLines)) {
    const QString text = oneLine(line->text());
    const QString name = line->objectName();
    const QString original = line->property(kOriginalLineProperty).toString();
    // A field whose name and value are still exactly what was parsed keeps its
    // source line verbatim: reserialising would turn `key:value` into
    // `key: value`, trim whitespace the value carried, and drop a field with an
    // empty value (`recovery:`) entirely. The widget holds trimmed name/value,
    // so compare against the original line split and trimmed the same way.
    if (!original.isEmpty()) {
      const qsizetype colon = original.indexOf(QLatin1Char(':'));
      if (colon >= 0 && original.left(colon).trimmed() == name &&
          original.right(original.length() - colon - 1).trimmed() == text) {
        passFile += original + "\n";
        continue;
      }
    }
    if (text.isEmpty()) {
      continue;
    }
    passFile += name + ": " + text + "\n";
  }
  // Not toPlainText(): it saves a blank for every no-break space (U+00A0) in
  // the notes, so any OK rewrites even lines the user never touched and a
  // passphrase or recovery code with no-break spaces is corrupted. The raw
  // document text keeps the no-break spaces; only the block and line
  // separators it uses are normalised back to '\n'.
  QString notes = ui->plainTextEdit->document()->toRawText();
  // Untouched: the notes as the entry held them. The editor turned a CR,
  // CRLF, U+2028, U+2029 or U+FDD0 into a line break when they loaded
  // (scan ANT-2026-S22NOKXC), and an OK must not rewrite what nobody edited.
  if (notes == m_loadedNotesShown) {
    return passFile + m_loadedNotes;
  }
  notes.replace(QChar(QChar::ParagraphSeparator), QLatin1Char('\n'));
  notes.replace(QChar(QChar::LineSeparator), QLatin1Char('\n'));
  passFile += notes;
  return passFile;
}

/**
 * @brief PasswordDialog::setTemplate set the template and create the fields.
 * @param rawFields
 */
void PasswordDialog::setTemplate(const QString &rawFields, bool useTemplate) {
  m_fields = rawFields.split('\n');
  m_templating = useTemplate;

  for (QLineEdit *line : std::as_const(m_templateLines)) {
    ui->formLayout->removeRow(line);
  }
  m_templateLines.clear();

  // Defensively remove all rows tracked in m_otherLines to prevent accumulation
  // when cycling templates or applying new templates after setPassword
  for (QLineEdit *line : std::as_const(m_otherLines)) {
    ui->formLayout->removeRow(line);
  }
  m_otherLines.clear();

  if (m_templating) {
    QWidget *previous = ui->checkBoxShow;
    for (const QString &field : std::as_const(m_fields)) {
      if (field.isEmpty()) {
        continue;
      }
      auto *line = new QLineEdit();
      line->setMaxLength(SecretLineEdit::kMaxLength);
      auto *label = new QLabel(field);
      line->setObjectName(field);
      ui->formLayout->addRow(label, line);
      setTabOrder(previous, line);
      m_templateLines.append(line);
      previous = line;
    }
  }

  hookOtpField();
}

/**
 * @brief PasswordDialog::templateAll split every `key: value` line into a
 *        field, not only the template's.
 * @param templateAll
 */
void PasswordDialog::templateAll(bool templateAll) {
  m_allFields = templateAll;
}

/**
 * @brief PasswordDialog::setLength
 * PasswordDialog::setLength password length.
 * @param length
 */
void PasswordDialog::setLength(int length) {
  ui->spinBox_pwdLength->setValue(length);
}

/**
 * @brief PasswordDialog::setPasswordCharTemplate
 * PasswordDialog::setPasswordCharTemplate chose the template style.
 * @param templateIndex
 */
void PasswordDialog::setPasswordCharTemplate(int templateIndex) {
  ui->passwordTemplateSwitch->setCurrentIndex(templateIndex);
}

/**
 * @brief PasswordDialog::usePwgen
 * PasswordDialog::usePwgen don't use own password generator.
 * @param usePwgen
 */
void PasswordDialog::usePwgen(bool usePwgen) {
  m_usePwgen = usePwgen;
  ui->passwordTemplateSwitch->setDisabled(usePwgen);
  ui->label_characterset->setDisabled(usePwgen);
}

/**
 * @brief Set available templates from .templates file and apply default.
 * @param templates Hash of template name to field list.
 * @param defaultTemplate Name of default template to select.
 */
void PasswordDialog::setAvailableTemplates(
    const QHash<QString, QStringList> &templates,
    const QString &defaultTemplate) {
  m_availableTemplates = templates;
  QStringList templateNames = templates.keys();
  if (templateNames.isEmpty()) {
    return;
  }
  std::sort(templateNames.begin(), templateNames.end());
  QString selected = defaultTemplate;
  if (!templateNames.contains(selected)) {
    selected = templateNames.first();
  }
  applyTemplate(selected);
}

/**
 * @brief Apply a template by name.
 * @param templateName Name of template to apply.
 */
void PasswordDialog::applyTemplate(const QString &templateName) {
  // Another template would rebuild the field rows under a pending insert.
  if (m_saving) {
    return;
  }
  auto it = m_availableTemplates.constFind(templateName);
  if (it != m_availableTemplates.constEnd()) {
    m_currentTemplateName = templateName;
    QString fields = it.value().join("\n");
    setTemplate(fields, true);
  }
}

/**
 * @brief Cycle to next template (Ctrl+T).
 */
void PasswordDialog::cycleTemplate() {
  if (m_availableTemplates.isEmpty()) {
    return;
  }
  QStringList names = m_availableTemplates.keys();
  std::sort(names.begin(), names.end());

  qsizetype currentIdx = names.indexOf(m_currentTemplateName);
  qsizetype nextIdx;
  if (currentIdx < 0) {
    nextIdx = 0;
  } else {
    nextIdx = (currentIdx + 1) % names.size();
  }
  applyTemplate(names.at(nextIdx));
}

/**
 * @brief Sets the password from pass show output.
 * @param output Output from pass show command
 */
void PasswordDialog::setPass(const QString &output) {
  // setPassword() replaces (not appends) every field, so if more than one
  // finishedShow arrives the last one wins rather than duplicating content.
  // We deliberately keep listening: the dialog is modal and always edits the
  // selected entry, so its own Show is the result that matters, and we cannot
  // safely disconnect on the first signal because finishedShow carries no
  // request identity — a stale queued Show could otherwise be consumed as ours.
  //
  // A line the fields cannot hold: QLineEdit drops what is past its
  // maxLength without a word, and OK would save the cut value over the
  // entry. Not loaded at all, so nothing can be saved from here. Every line
  // counts: a template switch can make a line of the notes a field. The CR
  // of a CRLF line end is not part of what a field holds.
  // Scanned by hand: QStringView::tokenize() is not in Qt 5.
  int longest = 0;
  for (int start = 0; start <= output.size();) {
    int end = output.indexOf(QLatin1Char('\n'), start);
    if (end < 0) {
      end = output.size();
    }
    int length = end - start;
    if (length > 0 && output.at(end - 1) == QLatin1Char('\r')) {
      --length;
    }
    longest = std::max(longest, length);
    start = end + 1;
  }
  if (longest > SecretLineEdit::kMaxLength) {
    // Also takes back an earlier load: a later answer says this entry is
    // not one the dialog can save.
    m_contentLoaded = false;
    setEditorEnabled(false);
    ui->buttonBox->button(QDialogButtonBox::Ok)->setEnabled(false);
    ui->statusLabel->setText(tr("This entry has a line of %n character(s), "
                                "too long to edit here.",
                                nullptr, longest));
    return;
  }
  setPassword(output);
  m_contentLoaded = true;
  // The decrypt landed: unlock the editor and Ok, and drop the "Decrypting…"
  // note so it cannot be mistaken for a warning.
  ui->statusLabel->clear();
  setEditorEnabled(true);
  ui->buttonBox->button(QDialogButtonBox::Ok)->setEnabled(true);
}

/**
 * @brief PasswordDialog::onShowError surface a decrypt failure in the dialog.
 * @param exitCode Ignored exit code of the failed process.
 * @param err Error output to present to the user.
 */
void PasswordDialog::onShowError(int /* exitCode */, const QString &err) {
  // React only while the dialog is still waiting for its own decrypt.
  // processErrorExit carries no request identity, but for an existing entry
  // the only Pass operation in flight is the Show() that opened this dialog.
  if (m_isNew || m_contentLoaded) {
    return;
  }
  // Keep the dialog open so the user can read why it is inert; Ok stays
  // locked and the only way out is Cancel. The old behaviour closed the
  // window silently, which looked like "nothing happened".
  ui->buttonBox->button(QDialogButtonBox::Ok)->setEnabled(false);
  setEditorEnabled(false);
  ui->statusLabel->setText(err);
}

/**
 * @brief PasswordDialog::setEditorEnabled lock or restore every editable field.
 * @param enabled true to restore the editor, false to grey it out.
 */
void PasswordDialog::setEditorEnabled(bool enabled) {
  ui->lineEditPassword->setEnabled(enabled);
  ui->createPasswordButton->setEnabled(enabled);
  ui->checkBoxShow->setEnabled(enabled);
  ui->passwordTemplateSwitch->setEnabled(enabled);
  ui->label_characterset->setEnabled(enabled);
  ui->spinBox_pwdLength->setEnabled(enabled);
  ui->plainTextEdit->setEnabled(enabled);
  for (QLineEdit *line : std::as_const(m_templateLines)) {
    line->setEnabled(enabled);
  }
  for (QLineEdit *line : std::as_const(m_otherLines)) {
    line->setEnabled(enabled);
  }
  // Re-apply the pwgen policy on the way back up, or the two widgets usePwgen()
  // locks would be spuriously re-enabled with the rest of the editor.
  if (enabled && m_usePwgen) {
    usePwgen(true);
  }
}
