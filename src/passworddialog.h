// SPDX-FileCopyrightText: 2015 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SRC_PASSWORDDIALOG_H_
#define SRC_PASSWORDDIALOG_H_

#include "appsettings.h"

#include <QDialog>
#include <QPointer>

namespace Ui {
class PasswordDialog;
}

class Pass;
class QAction;
class QLineEdit;
class QWidget;

/**
 * @class PasswordDialog
 * @brief Dialog for inserting and editing passwords, optionally using
 * templates.
 *
 * Manages UI for entering, generating, and templating password-related fields.
 */
class PasswordDialog : public QDialog {
  Q_OBJECT

public:
  /**
   * @brief Construct a PasswordDialog for entering a new password.
   * @param passConfig Password generation configuration.
   * @param parent Optional parent widget.
   */
  explicit PasswordDialog(PasswordConfiguration passConfig,
                          QWidget *parent = nullptr);
  /**
   * @brief Construct a PasswordDialog for editing an existing password file.
   * @param pass Backend used to show, insert, and generate passwords.
   * @param s Application settings snapshot (password config, template, pwgen).
   * @param file Path to the password file being edited.
   * @param isNew true if creating a new entry, false if editing existing.
   * @param parent Optional parent widget.
   */
  PasswordDialog(Pass *pass, const AppSettings &s, QString file,
                 const bool &isNew, QWidget *parent = nullptr);
  ~PasswordDialog() override;

  /**
   * @brief OK: insert the entry and close as accepted only once the insert
   * has succeeded.
   *
   * The insert is asynchronous. Until it reports back the dialog stays open
   * with its fields locked; when it fails (a missing recipient key, an
   * unusable `.gpg-id`) the fields come back with what was typed and the
   * reason is shown, instead of the entry being lost with the closed dialog.
   */
  void accept() override;

  /**
   * @brief Cancel, Esc and the window's close button. While an insert is in
   * flight they ask first: closing then means a failure can no longer hand
   * back what was typed, but a save that never reports must not leave
   * quitting as the only way out.
   */
  void reject() override;

  /**
   * @brief Populate the dialog's password field with the given text.
   * @param password Password text to display.
   * @sa getPassword
   */
  void setPassword(const QString &password);

  /**
   * @brief Retrieve the current text from the dialog's password field.
   * @return Current password as a QString.
   * @sa setPassword
   */
  auto getPassword() -> QString;

  /**
   * @brief Set the template fields and whether templating is enabled.
   * @param rawFields Template text containing field definitions.
   * @param useTemplate true to enable the template, false to disable.
   */
  void setTemplate(const QString &rawFields, bool useTemplate);

  /**
   * @brief Whether every `key: value` line becomes a field of its own.
   *
   * Mirrors the "Template all fields" setting. Off, only the template's
   * fields get widgets and every other line stays in the free-text body,
   * where the user can edit key and value alike.
   * @param templateAll true to split every tokenisable line into a field.
   */
  void templateAll(bool templateAll);

  /**
   * @brief Set the desired password length shown in the dialog.
   * @param length Desired password length.
   */
  void setLength(int length);

  /**
   * @brief Set the password character template index.
   * @param templateIndex Index identifying the character template to use.
   */
  void setPasswordCharTemplate(int templateIndex);

  /**
   * @brief Enable or disable pwgen-style password generation mode.
   * @param usePwgen true to enable pwgen mode, false to disable.
   */
  void usePwgen(bool usePwgen);

  /**
   * @brief Set available templates from file and select default.
   * @param templates Hash of template name to field list.
   * @param defaultTemplate Name of default template.
   */
  void setAvailableTemplates(const QHash<QString, QStringList> &templates,
                             const QString &defaultTemplate);

public slots:
  /**
   * @brief Cycle to next template (Ctrl+T).
   */
  void cycleTemplate();

  /**
   * @brief Populate the dialog's password field from pass show output.
   * @param output Output from the pass show command.
   */
  void setPass(const QString &output);

private slots:
  void on_checkBoxShow_stateChanged(int arg1);
  void on_createPasswordButton_clicked();
  void on_rejected();

  /**
   * @brief The insert started by accept() succeeded: close as accepted.
   */
  void onInsertFinished();
  /**
   * @brief The insert started by accept() failed: unlock the fields, which
   * still hold what was typed, and show why.
   * @param err The reason reported by the backend.
   * @param written true when the entry was written and only a later step
   *        (git) failed; a new entry then closes the dialog.
   */
  void onInsertFailed(const QString &err, bool written);

  /**
   * @brief Handle a process error while waiting for an entry's decrypt.
   *
   * When the asynchronous Show() fails, keep the dialog open and surface the
   * reason in statusLabel instead of closing silently: Ok stays disabled and
   * the editor keeps its lock so the user can only Cancel/withdraw.
   * @param exitCode Exit code of the failed process (unused).
   * @param err Error output to present to the user.
   */
  void onShowError(int exitCode, const QString &err);

private:
  /**
   * @brief Locate the field that holds the one-time password configuration.
   * @return The matching QLineEdit, or nullptr when the entry has no OTP field.
   */
  [[nodiscard]] auto otpLineEdit() const -> QLineEdit *;
  /**
   * @brief Enabled or grey out every editable field of the dialog.
   *
   * Used while an existing entry's decrypted content is being fetched, so an
   * early Ok cannot report success while writing nothing and a late setPass()
   * cannot clobber edits made on the still-empty fields.
   * @param enabled true to restore the editor, false to lock it.
   */
  void setEditorEnabled(bool enabled);
  /**
   * @brief Start inserting what the dialog holds and wait for the result.
   */
  void save();
  /**
   * @brief Lock or unlock the dialog while an insert is in flight.
   * @param saving true while waiting for the backend.
   */
  void setSaving(bool saving);
  /**
   * @brief Say why the entry was not saved and let the user try again; the
   * fields keep what was typed.
   * @param err The reason reported by the backend.
   */
  void showNotSaved(const QString &err);
  /**
   * @brief Connect validation and normalisation to the OTP field, if present.
   *
   * Called whenever the field widgets are rebuilt, since both setTemplate()
   * and setPassword() recreate them.
   */
  void hookOtpField();
  /**
   * @brief Flag an OTP value that is neither a URI nor valid base32.
   */
  void validateOtpField();
  /**
   * @brief Rewrite the OTP field as a canonical otpauth URI.
   *
   * A value that cannot be parsed is left exactly as the user typed it, so
   * nothing is silently destroyed.
   */
  void normalizeOtpField();

  Ui::PasswordDialog *ui;
  PasswordConfiguration m_passConfig;
  Pass *m_pass{nullptr};
  QStringList m_fields;
  QString m_file;
  bool m_templating{};
  bool m_allFields{};
  bool m_isNew{};
  /// True once the existing entry's decrypted content has been loaded, so
  /// save() can refuse to overwrite it with empty fields before the
  /// asynchronous Show completes.
  bool m_contentLoaded{};
  /// The notes as the entry held them, and as the editor held them right
  /// after loading. The editor cannot hold every character the way it was
  /// (a CR, U+2028, U+2029 or U+FDD0 becomes a line break), so getPassword()
  /// writes the first back while the editor still holds the second.
  QString m_loadedNotes;
  /// The editor's raw text right after the notes were loaded.
  QString m_loadedNotesShown;
  /// True from accept() starting an insert until the backend reports back.
  bool m_saving{};
  /// The widget that had the keyboard focus when the save started. Locking
  /// the dialog moves the focus along the tab chain onto Cancel, the only
  /// widget left enabled; a failed save gives it back, so the next Enter
  /// tries again instead of cancelling.
  QPointer<QWidget> m_focusBeforeSave;
  /// Last pwgen mode passed to usePwgen(), so the policy can be re-applied
  /// after setEditorEnabled() re-enables the character-set widgets.
  bool m_usePwgen{};
  QList<QLineEdit *> m_templateLines;
  QList<QLineEdit *> m_otherLines;
  QHash<QString, QStringList> m_availableTemplates;
  QString m_currentTemplateName;
  /// Warning indicator shown inside the OTP field; owned by that field.
  ///
  /// QPointer, not a raw pointer: the QAction is parented to the QLineEdit, and
  /// setPassword() deletes the m_otherLines widgets before calling
  /// hookOtpField(), so a raw pointer would already dangle there.
  QPointer<QAction> m_otpWarning;
  /// True once the user has typed in the OTP field. Only then may a value that
  /// is not already an otpauth URI be rewritten, so untouched data survives.
  bool m_otpFieldEdited{false};

  void applyTemplate(const QString &templateName);
};

#endif // SRC_PASSWORDDIALOG_H_
