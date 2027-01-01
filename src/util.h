// SPDX-FileCopyrightText: 2014 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SRC_UTIL_H_
#define SRC_UTIL_H_

#include "appsettings.h"
#include "storemodel.h"
#include <QFileSystemModel>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QString>

constexpr int MS_PER_SECOND = 1000;

class StoreModel;

/*!
    \class Util
    \brief Some static utilities to be used elsewhere.
 */
class Util {
public:
  /**
   * @brief Locate an executable by searching the process PATH and (on Windows)
   * falling back to WSL.
   * @param binary Executable name or relative path to locate (e.g., "gpg" or
   * "pass").
   * @return QString Absolute path to the executable if found, empty QString
   * otherwise.
   */
  static auto findBinaryInPath(const QString &binary) -> QString;
  /**
   * @brief Locate the password store directory.
   * @return QString Path to the password store, always ends with '/'.
   */
  static auto findPasswordStore() -> QString;
  /**
   * @brief Ensure a folder path always ends with '/'.
   *
   * Qt normalises paths to forward slashes internally, so this function
   * appends '/' unconditionally rather than the platform-native separator.
   * Callers that need native separators can call QDir::toNativeSeparators()
   * themselves.
   *
   * @param path The folder path to normalize.
   * @return QString Path with a trailing '/' added if it was missing.
   */
  static auto normalizeFolderPath(const QString &path) -> QString;
  /**
   * @brief Verify that the required configuration is complete.
   * @param s Application settings snapshot (passStore, usePass, executables).
   * @return bool `true` if the password store's `.gpg-id` exists AND the
   * configured executable (pass or gpg, depending on settings) exists or is a
   * WSL wrapper; `false` otherwise.
   */
  static auto configIsValid(const AppSettings &s) -> bool;
  /**
   * @brief Get the selected folder path, either relative to the configured pass
   * store or absolute.
   * @param index Model index selecting the file or folder.
   * @param forPass If true, return the path relative to the pass store;
   * otherwise return an absolute path.
   * @param model Filesystem model used to resolve the index.
   * @param storeModel StoreModel used to map view indexes to the filesystem
   * model.
   * @param passStore Root directory of the password store.
   * @return QString Folder path that always ends with the native directory
   * separator. Returns an empty string when `index` is invalid and `forPass` is
   * true; otherwise returns the pass store root.
   */
  static auto getDir(const QModelIndex &index, bool forPass,
                     const QFileSystemModel &model,
                     const StoreModel &storeModel, const QString &passStore)
      -> QString;
  /**
   * @brief Returns a regex to match .gpg file extensions.
   * @return Reference to static regex
   */
  static auto endsWithGpg() -> const QRegularExpression &;
  /**
   * @brief Returns a regex to match URL protocols.
   * @return Reference to static regex
   */
  static auto protocolRegex() -> const QRegularExpression &;
  /**
   * @brief Check whether a value is a safe, launchable web URL.
   *
   * Stricter than protocolRegex(): intended to gate an "open in browser"
   * action, where launching a non-web scheme would be a security risk.
   * Returns true only when the trimmed value:
   * - contains no control characters (CR, LF, NUL),
   * - parses to a valid QUrl,
   * - has scheme exactly "http" or "https" (case-insensitive),
   * - has a non-empty host,
   * - carries no embedded userinfo (user:password\@host).
   *
   * Deliberately rejects file://, javascript:, data:, ftp/ssh/webdav and
   * scheme-less inputs (e.g. "www.example.com").
   *
   * @param value Candidate URL string (typically a password-file field).
   * @return true if the value is a launchable http(s) URL, false otherwise.
   */
  static auto isLaunchableWebUrl(const QString &value) -> bool;
  /**
   * @brief @p text with the characters that change how the text around them
   * reads replaced by U+FFFD, for showing text that comes from the store or
   * a key (a key's user ID) as plain text.
   *
   * Replaced: C0 controls (but tab and, with @p lineBreaks, line feed and
   * a carriage return right before one), DEL, C1 controls, the line and
   * paragraph separators U+2028 and U+2029, and the bidi embedding,
   * override and isolate controls (U+202A to U+202E, U+2066 to U+2069). A
   * line separator in a user ID drew a fake second line. The left-to-right
   * and right-to-left marks stay: right-to-left names use them as they
   * should.
   * @param text Text to show.
   * @param lineBreaks Keep line feeds (a message of several lines).
   * @return @p text with those characters shown as U+FFFD.
   */
  [[nodiscard]] static auto displayable(const QString &text,
                                        bool lineBreaks = true) -> QString;
  /** @brief Longest name shownName() leaves whole. */
  static constexpr qsizetype kMaxShownName = 120;
  /**
   * @brief A name or path from the store, as a label shows it: one line, at
   * most @p max characters.
   *
   * A label is as wide as its longest line, and its window grows with it.
   * Line breaks and other controls show as U+FFFD (displayable()), a tab as
   * a space, and a longer name is cut in the middle with an ellipsis, never
   * between the halves of a surrogate pair. The full name stays where it is
   * used; this is only what is shown.
   * @param name The name or path.
   * @param max Most characters to show.
   * @return The name as shown.
   */
  [[nodiscard]] static auto shownName(const QString &name,
                                      qsizetype max = kMaxShownName) -> QString;
  /**
   * @brief Turn plain text into HTML with clickable links for safe web URLs.
   *
   * The single rule for every place a value is rendered into an
   * `<a href>`: the text is HTML-escaped, and only the protocolRegex()
   * matches that are plain ASCII and also pass isLaunchableWebUrl() become
   * anchors (a right-to-left letter, a bidi control or a look-alike host
   * makes a link read as another address than the one it opens). Everything
   * else (ssh://, ftp://, URLs carrying user:pass\@ credentials, ...) stays
   * escaped plain text, so a click can never hand a non-web scheme or a
   * secret to the OS URL handler via QTextBrowser::setOpenExternalLinks().
   *
   * @param text   Plain (unescaped) text, possibly containing URLs.
   * @param linked Optional out parameter, set to true when at least one
   *               anchor was produced.
   * @return HTML-escaped text with anchors for launchable http(s) URLs.
   */
  static auto linkifyUrls(const QString &text, bool *linked = nullptr)
      -> QString;
  /** @brief Longest run of white space boundSpaceRuns() leaves. */
  static constexpr qsizetype kMaxSpaceRun = 1000;
  /**
   * @brief @p text with every run of white space other than tabs and line
   * feeds cut to kMaxSpaceRun characters, for showing it with its white
   * space kept.
   *
   * Qt's line layout never finishes a wrapped line with 65536 or more spaces
   * in a row (seen on Qt 6.11 and 6.12), so one crafted entry would freeze
   * the window. No text needs a longer run to read right.
   *
   * @param text Plain text to show.
   * @return @p text, with each longer run cut.
   */
  [[nodiscard]] static auto boundSpaceRuns(const QString &text) -> QString;
  /**
   * @brief Returns a regex to match newline characters.
   * @return Reference to static regex
   */
  static auto newLinesRegex() -> const QRegularExpression &;
  /**
   * @brief Check whether a `.gpg-id` token may be passed to gpg as a key
   * selector.
   * Accepts any non-empty token that does not start with `-`, exactly as
   * `pass` does: key IDs and fingerprints of every version, emails, `=Exact
   * User ID`, plain name substrings and the @, /, #, & routing prefixes.
   * @param keyId The string to validate.
   * @return true if gpg may be given the token, false otherwise.
   */
  static auto isValidKeyId(const QString &keyId) -> bool;
  /**
   * @brief Read @p path whole when it is a regular file of at most
   *        @p maxBytes, without following a link and without blocking.
   *
   * A FIFO planted under the name would block the reader, and the GUI
   * thread with it; a sparse file of gigabytes would be read whole. On Unix
   * the file is opened with O_NONBLOCK and O_NOFOLLOW and checked with
   * fstat(), so nothing swapped in after a check of the name is read. Only
   * the last part of the name is not followed: a linked folder on the way
   * is the caller's to refuse.
   * @param path The file.
   * @param maxBytes The most bytes accepted.
   * @param bytes Set to the contents on success.
   * @return true when the file was read.
   */
  static auto readBoundedRegularFile(const QString &path, qint64 maxBytes,
                                     QByteArray *bytes) -> bool;
  /**
   * @brief Join a store name onto a folder. Like QDir::filePath(), except
   *        that a name starting with ':' is a name, not a Qt resource path
   *        that QDir would take for absolute and hand back unjoined.
   * @param dir The folder.
   * @param name A name or relative path below it.
   * @return The joined path.
   */
  static auto joinPath(const QString &dir, const QString &name) -> QString;
  /**
   * @brief QDir::isAbsolutePath() for a file system path: a name starting
   *        with ':' is relative here, as joinPath() joins it.
   * @param path The path.
   * @return Whether the file system takes it for absolute.
   */
  static auto isAbsoluteFsPath(const QString &path) -> bool;
  /**
   * @brief Whether a folder between @p storeRoot and @p path is a symbolic
   * link (or, on Windows, a junction).
   *
   * The tree lists a linked folder's children too, so it can show a place
   * outside the store as if it were in it. @p path itself and the root are
   * not checked: removing a link only unlinks it, and a linked store root is
   * the user's own setup.
   * @param path File or folder under the store, absolute.
   * @param storeRoot The configured store.
   * @return true when the way down passes through a link.
   */
  static auto isBehindLink(const QString &path, const QString &storeRoot)
      -> bool;

  /**
   * @brief Whether @p dir holds an entry whose name Qt cannot read: one
   * that does not come back as the same bytes through QFile::decodeName()
   * and encodeName() (a name that is not valid UTF-8 on Linux). Qt's own
   * listings drop or mangle such names, so a walk does not see what is
   * behind them, while pass's find does. Always false on Windows, whose
   * names are UTF-16.
   * @param dir The folder to look in.
   * @return true when such a name is there.
   */
  static auto hasUnreadableName(const QString &dir) -> bool;

private:
  static void initialiseEnvironment();
  static QProcessEnvironment _env;
  static bool _envInitialised;
};

#endif // SRC_UTIL_H_
