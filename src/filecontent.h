// SPDX-FileCopyrightText: 2018 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Parser for a decrypted password entry: password line, `key: value`
 * fields, remaining text and the OTP configuration.
 */
#ifndef SRC_FILECONTENT_H_
#define SRC_FILECONTENT_H_

#include <QList>
#include <QString>
#include <QStringList>
#include <functional>

/**
 * @struct NamedValue
 * @ingroup store
 * @brief A name/value pair parsed from a password file field.
 */
struct NamedValue {
  /**
   * @brief Field name (the part before the colon in "name: value").
   */
  QString name;
  /**
   * @brief Field value (the part after the colon in "name: value").
   */
  QString value;
  /**
   * @brief The field's verbatim source line, colon and spacing intact.
   *
   * The edit dialog writes an untouched field back from this, so saving
   * does not reformat `key:value` to `key: value`, trim the value, or drop
   * a field whose value is empty. Empty when the field has no source line
   * (a template field the file did not fill).
   */
  QString originalLine = {};
};

/**
 * @brief Two fields are equal when name and value match; originalLine is
 * formatting, not content, and is left out so tests can compare against
 * literals.
 * @param a One field.
 * @param b The other field.
 * @return true when both name and value are equal.
 */
inline bool operator==(const NamedValue &a, const NamedValue &b) {
  return a.name == b.name && a.value == b.value;
}

/**
 * @ingroup store
 * @brief The NamedValues class is mostly a list of NamedValue
 * but also has a method to take a specific NamedValue pair out of the list.
 */
class NamedValues : public QList<NamedValue> {
public:
  /** @brief Construct an empty list. */
  NamedValues();
  /**
   * @brief Construct a NamedValues list from an initializer list.
   * @param values Initial set of NamedValue pairs.
   */
  NamedValues(std::initializer_list<NamedValue> values);

  /**
   * @brief Remove and return the value for the named field.
   * @param name Field name to look up and remove.
   * @return The value of the removed field, or an empty string if not found.
   */
  auto takeValue(const QString &name) -> QString;

  /**
   * @brief Remove and return the named field, its original line included.
   * @param name Field name to look up and remove.
   * @return The removed NamedValue, or a default-constructed one (empty name)
   *         if not found.
   */
  auto takeNamedValue(const QString &name) -> NamedValue;
};

/**
 * @class FileContent
 * @ingroup store
 * @brief Represents the parsed contents of a password file.
 *
 * Splits the file into a password line, named key/value fields, and
 * remaining data. Use FileContent::parse to construct an instance.
 */
class FileContent {
public:
  /**
   * @brief Most named fields parse() takes from one entry.
   *
   * Every field becomes a row of widgets in the display panel. An entry is
   * compressed before it is encrypted, so a small one in a shared store
   * could decompress into millions of "a: b" lines within the plaintext
   * limit; lines past this many fields stay in the remaining text. They are
   * still looked at for an OTP configuration, as fields would be.
   */
  static constexpr int kMaxNamedFields = 1000;

  /**
   * @brief Most lines of remaining text getRemainingDataForDisplay() gives.
   *
   * The text browser makes a block, with its layout, per line. Past this
   * many the display text ends with one line saying how many more there
   * are; getRemainingData() keeps them all, so saving loses nothing. The
   * edit dialog uses the same number for the whole entry (password and
   * fields included) and does not load one with more lines.
   */
  static constexpr int kMaxDisplayLines = 10000;

  /**
   * @brief @p text cut to kMaxDisplayLines lines, as
   * getRemainingDataForDisplay() is: for showing an entry as it is
   * (displayAsIs).
   * @param text The text to show.
   * @return @p text when it is short enough, else its first kMaxDisplayLines
   *         lines and one saying how many more there are.
   */
  [[nodiscard]] static auto boundedForDisplay(const QString &text) -> QString;

  /**
   * @brief parse parses the given fileContent in a FileContent object.
   * The password is accessible through getPassword.
   * The named value pairs (name: value) are parsed and depending on the
   * templateFields and allFields parameters accessible through getNamedValues,
   * getRemainingData or getRemainingDataForDisplay.
   *
   * @param fileContent the file content to parse.
   *
   * @param templateFields the fields in the template.
   * Fields in the template will always be in getNamedValues() at the beginning
   * of the list in the same order.
   *
   * @param allFields whether all fields should be considered as named values.
   * If set to false only templateFields are returned in getNamedValues().
   *
   * @param alsoField a field besides those, by its trimmed name: a secret
   * the panel hides, which must not be left in the remaining text in plain
   * view. Empty: none.
   *
   * @return A FileContent instance with password, named values, and remaining
   *         data populated from the parsed input.
   */
  static auto parse(const QString &fileContent,
                    const QStringList &templateFields, bool allFields,
                    const std::function<bool(const QString &)> &alsoField = {})
      -> FileContent;

  /**
   * @brief The password: the first line, without the "\r" of a CRLF line end
   * (passwordLine()).
   * @return the password from the parsed file.
   */
  [[nodiscard]] auto getPassword() const -> QString;

  /**
   * @brief Like getPassword but empty when the password line holds a TOTP
   * shared secret (isOtpPasswordLine()).
   *
   * `pass otp insert` writes the URI as the entry's only line, so it lands in
   * the password position, and an `OTP:`/`TOTP:` field holding a seed written
   * there by hand is the same secret. It is not a password: it must never be
   * rendered or placed on the clipboard. getPassword() still returns it so the
   * edit dialog round-trips the file unchanged.
   * @return The password, or an empty string when it is an OTP line.
   */
  [[nodiscard]] auto getPasswordForDisplay() const -> QString;

  /**
   * @return the named values in the file in the order of appearance, with
   * template values first.
   */
  [[nodiscard]] auto getNamedValues() const -> NamedValues;

  /**
   * @return the data that is not the password and not in getNamedValues.
   */
  [[nodiscard]] auto getRemainingData() const -> QString;

  /**
   * @brief Like getRemainingData but without data that should not be displayed
   * (like a TOTP secret).
   * @return Remaining data string safe for display.
   */
  [[nodiscard]] auto getRemainingDataForDisplay() const -> QString;

  /**
   * @brief How many lines getRemainingData() holds.
   * @return The line count; 0 when there is no remaining text.
   */
  [[nodiscard]] auto getRemainingLineCount() const -> qsizetype;

  /**
   * @brief Whether a field name designates the one-time password field.
   * @param name Field name as written in the file; surrounding whitespace is
   *        ignored.
   * @return true for "OTP" or "TOTP", compared case-insensitively.
   */
  [[nodiscard]] static auto isOtpFieldName(const QString &name) -> bool;

  /**
   * @brief Whether a field name names a secret: one of @p secrets occurs in
   * it as whole words, compared case-insensitively ("key" matches "API key"
   * and "Recovery key", not "keyboard layout"). A word ends where a letter
   * does not follow, so digits and `_` separate too ("PIN2", "api_key"); a
   * plural "s" may follow ("tokens"); and camelCase words count ("apiKey",
   * "clientSecret", "APIKey").
   * @param name Field name as written in the file.
   * @param secrets The secret field names (AppSettings::secretFieldNames).
   * @return true when one of them occurs in @p name.
   */
  [[nodiscard]] static auto isSecretFieldName(const QString &name,
                                              const QStringList &secrets)
      -> bool;

  /**
   * @brief Whether a field value is an otpauth URI, and therefore a secret.
   *
   * A URI is a shared secret whatever the field is called, so both the
   * display-suppression and the OTP lookup key off the value as well as the
   * name; suppressing only `OTP:`/`TOTP:` leaked `2fa:` and friends.
   * @param value Field value; surrounding whitespace is ignored.
   * @return true when it starts with "otpauth://", compared case-insensitively.
   */
  [[nodiscard]] static auto isOtpUriValue(const QString &value) -> bool;

  /**
   * @brief Whether @p text holds an otpauth URI anywhere: after a list dash,
   * in quotes, behind other text or a second colon, or split at its colon
   * as `otpauth: //` (as 1.8 to 2.0-rc2 saved it). What keeps a line off
   * the screen and the clipboard goes by this; what is read as the OTP
   * configuration goes by isOtpUriValue().
   * @param text A line or a field value.
   * @return true when "otpauth:" followed by "//" (blanks between allowed)
   *         occurs in it, compared case-insensitively.
   */
  [[nodiscard]] static auto carriesOtpUri(const QString &text) -> bool;

  /**
   * @brief Whether @p line carries a TOTP shared secret: a bare `otpauth://`
   * line, an `OTP:`/`TOTP:` field, or any line with an otpauth URI in it
   * (carriesOtpUri()).
   *
   * The rule for the lines below the password: such a line is never shown or
   * copied, only the code it yields is. The first line goes by
   * isOtpPasswordLine().
   * @param line One line of the entry.
   * @return true when the line holds a shared secret.
   */
  [[nodiscard]] static auto isOtpLine(const QString &line) -> bool;

  /**
   * @brief Whether an entry's first line holds a TOTP shared secret rather
   * than a password.
   *
   * Stricter than isOtpLine(), because the first line is the password in the
   * pass format: a line with an otpauth URI in it (carriesOtpUri()), or an
   * `OTP:`/`TOTP:` field whose value is written as a base32 seed
   * (base32 characters only, at least 16, and usable by Totp). A password
   * that merely starts with "otp:" or "totp:" (`totp:Secr3t!`) stays the
   * password; a long one of letters and the digits 2 to 7 only reads as a
   * seed and cannot be told apart.
   * @param line The entry's first line.
   * @return true when the line is an OTP secret and not the password.
   */
  [[nodiscard]] static auto isOtpPasswordLine(const QString &line) -> bool;

  /**
   * @brief The password of an entry: its first line, without the carriage
   * return of a CRLF line end.
   *
   * The one rule for every path that takes the password from decrypted text
   * (parse(), the Ctrl+C copy), so they agree with the password row: a "\r"
   * before the line feed is the line end, not part of the secret.
   * @param text Decrypted entry text, or just its first line.
   * @return Its first line, a trailing "\r" dropped.
   */
  [[nodiscard]] static auto passwordLine(QStringView text) -> QString;

  /**
   * @brief The entry's raw one-time password configuration, if it has one.
   *
   * Looked up in this order:
   *   1. the value of the first field whose name satisfies isOtpFieldName();
   *   2. the first bare `otpauth://` line in the body, which is how the
   *      `pass-otp` extension stores it;
   *   3. the value of the first `OTP:` line that was not promoted to a named
   *      value, which is what happens when the template does not list `OTP`.
   *
   * The string is returned verbatim and is not validated here: it may be an
   * `otpauth://` URI or a bare base32 secret. Totp::parse() does the
   * validation.
   * @return The OTP configuration string, or an empty string when the entry
   *         has none.
   */
  [[nodiscard]] auto getOtpUri() const -> QString;

private:
  /**
   * @brief Assemble a parsed entry; only parse() calls this.
   * @param password The first line.
   * @param namedValues The fields promoted out of the body.
   * @param remainingData The body lines that did not become fields.
   * @param remainingDataDisplay @p remainingData without secret-bearing
   *        lines, cut at kMaxDisplayLines.
   * @param otpUri The OTP configuration found, or empty.
   * @param remainingLines Line count of @p remainingData.
   */
  FileContent(QString password, NamedValues namedValues, QString remainingData,
              QString remainingDataDisplay, QString otpUri,
              qsizetype remainingLines);

  /** @brief The first line of the entry, without the "\r" of a CRLF line
   *  end (passwordLine()). */
  QString password;
  /** @brief Fields in order of appearance, template fields first. */
  NamedValues namedValues;
  /** @brief Body lines that are not fields, joined with newlines; complete. */
  QString remainingData, remainingDataDisplay; /**< remainingData for the
      panel: OTP-bearing lines and hidden secrets left out, at most
      kMaxDisplayLines lines plus a "more" line. */
  /** @brief Raw OTP configuration (URI or bare base32), or empty. */
  QString otpUri;
  /** @brief Number of lines in remainingData. */
  qsizetype remainingLines = 0;
};

#endif // SRC_FILECONTENT_H_
