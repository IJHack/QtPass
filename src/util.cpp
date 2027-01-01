// SPDX-FileCopyrightText: 2014 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @class Util
 * @brief Static utility functions implementation.
 *
 * Implementation of utility functions for path handling, binary discovery,
 * and configuration validation.
 *
 * @see util.h
 */

#include "util.h"
#include "appsettings.h"
#include "executor.h"
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QUrl>
#include <algorithm>
#ifdef Q_OS_WIN
#include <windows.h>
#else
#include <dirent.h>
#include <sys/time.h>
#endif
#ifdef Q_OS_UNIX
#include <cerrno>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef QT_DEBUG
#include "debughelper.h"
#endif

QProcessEnvironment Util::_env;
bool Util::_envInitialised = false;

/**
 * @brief Initializes the process environment and augments PATH with
 * platform-specific GPG locations.
 * @example
 * Util::initialiseEnvironment();
 *
 * @note On macOS, appends common MacGPG2 and /usr/local/bin paths if available.
 * @note On Windows, appends common WinGPG and GnuPG installation paths if
 * available.
 */
void Util::initialiseEnvironment() {
  if (!_envInitialised) {
    _env = QProcessEnvironment::systemEnvironment();
#ifdef __APPLE__
    QString path = _env.value("PATH");
    if (!path.contains("/usr/local/MacGPG2/bin") &&
        QDir("/usr/local/MacGPG2/bin").exists())
      path += ":/usr/local/MacGPG2/bin";
    if (!path.contains("/usr/local/bin"))
      path += ":/usr/local/bin";
    _env.insert("PATH", path);
#endif
#ifdef Q_OS_WIN
    QString path = _env.value("PATH");
    if (!path.contains("C:\\Program Files\\WinGPG\\x86") &&
        QDir("C:\\Program Files\\WinGPG\\x86").exists())
      path += ";C:\\Program Files\\WinGPG\\x86";
    if (!path.contains("C:\\Program Files\\GnuPG\\bin") &&
        QDir("C:\\Program Files\\GnuPG\\bin").exists())
      path += ";C:\\Program Files\\GnuPG\\bin";
    _env.insert("PATH", path);
#endif
#ifdef QT_DEBUG
    dbg() << _env.value("PATH");
#endif
    _envInitialised = true;
  }
}

/**
 * @brief Resolves the path to the password store directory.
 * @details Initializes the environment, checks for the {@code
 * PASSWORD_STORE_DIR} variable, and falls back to a platform-specific default
 * location under the user's home directory.
 * @return QString - Normalized path to the password store folder.
 */
auto Util::findPasswordStore() -> QString {
  QString path;
  initialiseEnvironment();
  if (_env.contains("PASSWORD_STORE_DIR")) {
    path = _env.value("PASSWORD_STORE_DIR");
    // Expand current-user tilde forms ("~" and "~/...") — env vars set in
    // non-shell contexts (systemd units, .desktop entries, quoted shell
    // assignments) skip shell tilde expansion, leaving "~" literal.
    // Note: "~username" forms are intentionally not resolved here.
    if (path == "~") {
      path = QDir::homePath();
    } else if (path.startsWith("~/")) {
      path = QDir::homePath() + path.mid(1);
    }
  } else {
#ifdef Q_OS_WIN
    path = QDir(QDir::homePath()).filePath("password-store");
#else
    path = QDir(QDir::homePath()).filePath(".password-store");
#endif
  }
  return Util::normalizeFolderPath(QDir::cleanPath(path));
}

auto Util::normalizeFolderPath(const QString &path) -> QString {
  QString normalizedPath = path;
  if (!normalizedPath.endsWith('/')) {
    normalizedPath += '/';
  }
  return normalizedPath;
}

/**
 * @brief Finds the absolute path of a binary by searching the PATH environment
 * variable.
 *
 * Iterates through each PATH entry, checks whether the binary exists and is
 * executable, and returns the first matching absolute file path. On Windows, if
 * no local match is found, it may fall back to a WSL invocation when the binary
 * name is valid and WSL appears to support it.
 *
 * @example
 * QString result = Util::findBinaryInPath("git");
 * // Expected output sample: "/usr/bin/git" or "wsl git"
 *
 * @param QString binary - The name of the binary to locate.
 * @return QString - The absolute path to the binary, or an empty string if not
 * found.
 */
auto Util::findBinaryInPath(const QString &binary) -> QString {
  if (binary.isEmpty()) {
    return {};
  }

  initialiseEnvironment();

  QString ret;

  const QString binaryWithSep = QDir::separator() + binary;

  if (_env.contains("PATH")) {
    QString path = _env.value("PATH");
#ifdef Q_OS_WIN
    const QChar delimiter = ';';
#else
    const QChar delimiter = ':';
#endif
    QStringList entries = path.split(delimiter);

    for (const QString &entryConst : entries) {
      QString fullPath = entryConst + binaryWithSep;
      QFileInfo qfi(fullPath);
#ifdef Q_OS_WIN
      if (!qfi.exists()) {
        QString fullPathExe = fullPath + ".exe";
        qfi = QFileInfo(fullPathExe);
      }
#endif
      if (!qfi.exists()) {
        continue;
      }
      if (!qfi.isExecutable()) {
        continue;
      }

      ret = qfi.absoluteFilePath();
      break;
    }
  }
#ifdef Q_OS_WIN
  if (ret.isEmpty()) {
    // Cache per-binary WSL lookup result — the wsl --version probe is a
    // blocking subprocess that can run several times per session for
    // missing binaries; once decided, the answer doesn't change at runtime.
    static QHash<QString, QString> wslBinaryCache;
    const bool hasWhitespace =
        std::any_of(binary.cbegin(), binary.cend(),
                    [](const QChar ch) { return ch.isSpace(); });
    if (!hasWhitespace) {
      auto cached = wslBinaryCache.constFind(binary);
      if (cached != wslBinaryCache.constEnd()) {
        ret = cached.value();
      } else {
        QString wslCommand = QStringLiteral("wsl ") + binary;
#ifdef QT_DEBUG
        dbg() << "Util::findBinaryInPath(): falling back to WSL for binary"
              << binary;
#endif
        QString out, err;
        QString cachedResult;
        if (Executor::executeBlocking(wslCommand, {"--version"}, &out, &err) ==
                0 &&
            !out.isEmpty() && err.isEmpty()) {
#ifdef QT_DEBUG
          dbg() << "Util::findBinaryInPath(): using WSL binary" << wslCommand;
#endif
          cachedResult = wslCommand;
        }
        wslBinaryCache.insert(binary, cachedResult);
        ret = cachedResult;
      }
    }
  }
#endif

  return ret;
}

/**
 * @brief Checks whether the current QtPass configuration is valid.
 * @example
 * AppSettings s = QtPassSettings::load();
 * bool result = Util::configIsValid(s);
 * std::cout << std::boolalpha << result << std::endl; // Expected output: true
 * or false
 *
 * @param s Application settings snapshot to validate.
 * @return bool - True if the configuration file exists and the required
 * executable is available; otherwise false.
 */
auto Util::configIsValid(const AppSettings &s) -> bool {
  const QString configFilePath = QDir(s.passStore).filePath(".gpg-id");
  if (!QFile(configFilePath).exists()) {
    return false;
  }

  const QString executable = s.usePass ? s.passExecutable : s.gpgExecutable;

  if (executable.startsWith(QStringLiteral("wsl "))) {
    // Probe WSL once per session — availability doesn't change at runtime
    // and the executeBlocking call is a blocking subprocess.
    static const bool wslAvailable = []() {
      QString out;
      QString err;
      return Executor::executeBlocking(QStringLiteral("wsl"),
                                       {QStringLiteral("--version")}, &out,
                                       &err) == 0 &&
             !out.isEmpty() && err.isEmpty();
    }();
    if (wslAvailable) {
      return true;
    }
  }
  return QFile(executable).exists();
}

/**
 * @brief Returns a directory path derived from a model index, optionally
 * relative to the pass store.
 * @example
 * QString result = Util::getDir(index, true, model, storeModel, passStore);
 * std::cout << result.toStdString() << std::endl; // Expected output: relative
 * directory path with trailing separator
 *
 * @param index Source index used to resolve the file or directory path.
 * @param forPass If true, returns a path relative to the pass store;
 * otherwise returns an absolute path.
 * @param model File system model used to obtain file information.
 * @param storeModel Proxy model used to map the provided index to the source
 * model.
 * @param passStore Absolute path to the password store root directory.
 * @return QString - The resolved directory path, always ending with the
 * platform's directory separator.
 */
auto Util::getDir(const QModelIndex &index, bool forPass,
                  const QFileSystemModel &model, const StoreModel &storeModel,
                  const QString &passStore) -> QString {
  QString abspath = QDir(passStore).absolutePath() + QDir::separator();
  if (!index.isValid()) {
    return forPass ? "" : abspath;
  }
  QFileInfo info = model.fileInfo(storeModel.mapToSource(index));
  QString filePath =
      (info.isFile() ? info.absolutePath() : info.absoluteFilePath());
  if (forPass) {
    filePath = QDir(abspath).relativeFilePath(filePath);
  }
  filePath += QDir::separator();
  return filePath;
}

/**
 * @brief Returns a regex matching strings that end with the .gpg extension.
 *
 * @return QRegularExpression reference
 */
auto Util::endsWithGpg() -> const QRegularExpression & {
  static const QRegularExpression expr{R"(\.gpg$)"};
  return expr;
}

/**
 * @brief Returns a regex matching common remote/network protocol schemes.
 *
 * Matches http://, https://, ftp://, ftps://, ssh://, sftp://, webdav://,
 * webdavs://
 *
 * The URL text ends at the first whitespace character (space, tab, CR, LF),
 * quote or bracket, so a URL on its own line in multi-line text (pass file
 * bodies, gpg stderr) is captured without the line break that follows it.
 *
 * Note: Local file URLs (file:///) are intentionally excluded by design, as
 * they represent local paths rather than network protocols. If this behavior
 * needs to change, update both this function and the corresponding test.
 *
 * @return QRegularExpression reference
 */
auto Util::protocolRegex() -> const QRegularExpression & {
  static const QRegularExpression regex{
      R"(((?:https?|ftp|ssh|sftp|ftps|webdav|webdavs)://[^"\s<>\)\]\[]+))"};
  return regex;
}

/**
 * @brief Validate a value as a launchable http(s) URL.
 *
 * Security gate for the "open in browser" action. See util.h for the full
 * contract. Deliberately stricter than protocolRegex(): only http/https,
 * valid host, no embedded credentials, no control characters.
 *
 * @param value Candidate URL string.
 * @return true if launchable in a browser, false otherwise.
 */
auto Util::isLaunchableWebUrl(const QString &value) -> bool {
  const QString trimmed = value.trimmed();
  if (trimmed.isEmpty()) {
    return false;
  }
  // Reject control characters first, before QUrl normalisation can hide a
  // CR/LF/NUL injection into the OS URL handler.
  for (const QChar &c : trimmed) {
    if (c == QLatin1Char('\r') || c == QLatin1Char('\n') ||
        c == QChar(QChar::Null)) {
      return false;
    }
  }
  const QUrl url(trimmed, QUrl::StrictMode);
  if (!url.isValid()) {
    return false;
  }
  const QString scheme = url.scheme().toLower();
  if (scheme != QLatin1String("http") && scheme != QLatin1String("https")) {
    return false;
  }
  if (url.host().isEmpty()) {
    return false;
  }
  // Embedded userinfo (user:pass@host) would leak into browser history.
  if (!url.userName().isEmpty() || !url.password().isEmpty()) {
    return false;
  }
  return true;
}

namespace {
/**
 * @brief Whether a character would hide or reorder the text around it.
 * @param u The UTF-16 code unit.
 * @return True for C0 controls other than tab, DEL and the C1 controls, the
 *         line and paragraph separators, and the bidirectional overrides
 *         and isolates.
 */
auto isDeceptiveChar(char16_t u) -> bool {
  return (u < 0x20 && u != u'\t') || (u >= 0x7f && u <= 0x9f) || u == 0x2028 ||
         u == 0x2029 || (u >= 0x202a && u <= 0x202e) ||
         (u >= 0x2066 && u <= 0x2069);
}
} // namespace

auto Util::displayable(const QString &text, bool lineBreaks) -> QString {
  QString shown = text;
  for (int i = 0; i < shown.size(); ++i) {
    const char16_t u = shown.at(i).unicode();
    // A carriage return before a line feed is a Windows line end, not a
    // character of its own.
    const bool lineEnd =
        lineBreaks && (u == u'\n' || (u == u'\r' && i + 1 < shown.size() &&
                                      shown.at(i + 1) == QLatin1Char('\n')));
    if (!lineEnd && isDeceptiveChar(u)) {
      shown[i] = QChar(QChar::ReplacementCharacter);
    }
  }
  return shown;
}

/**
 * @brief Util::shownName a name from the store as one bounded line.
 * @param name The name or path.
 * @param max Most characters to show.
 * @return The name as shown.
 */
auto Util::shownName(const QString &name, qsizetype max) -> QString {
  QString line = displayable(name, false);
  line.replace(QLatin1Char('\t'), QLatin1Char(' '));
  if (line.size() <= max) {
    return line;
  }
  // Too short for an ellipsis between two ends: the head alone.
  if (max < 3) {
    qsizetype keep = std::max<qsizetype>(max, 0);
    if (keep > 0 && line.at(keep - 1).isHighSurrogate()) {
      --keep;
    }
    return line.left(keep);
  }
  qsizetype head = max / 3;
  if (line.at(head - 1).isHighSurrogate()) {
    --head;
  }
  qsizetype tail = max - max / 3 - 1;
  if (line.at(line.size() - tail).isLowSurrogate()) {
    --tail;
  }
  return line.left(head) + QChar(0x2026) + line.right(tail);
}

/**
 * @brief Escape text as HTML and link only launchable http(s) URLs.
 *
 * See util.h for the contract. Detection uses protocolRegex() so that the
 * URL text is delimited the same way everywhere; the decision whether a
 * match becomes an anchor is isLaunchableWebUrl(), the same predicate that
 * gates the "open in browser" button.
 *
 * @param text Plain text, not yet HTML-escaped.
 * @param linked Set to true when at least one anchor was emitted.
 * @return HTML string safe to hand to QTextBrowser::setHtml().
 */
auto Util::linkifyUrls(const QString &text, bool *linked) -> QString {
  if (linked != nullptr) {
    *linked = false;
  }
  QString html;
  html.reserve(text.size());
  qsizetype lastIndex = 0;
  QRegularExpressionMatchIterator it = protocolRegex().globalMatch(text);
  while (it.hasNext()) {
    const QRegularExpressionMatch match = it.next();
    const QString url = match.captured(0);
    // Only plain ASCII becomes a link: the link text is the URL as stored,
    // and a right-to-left letter, a bidi control or a look-alike host in it
    // makes it read as another address than the one it opens. Such a URL
    // stays plain text.
    const bool plain = std::all_of(url.cbegin(), url.cend(), [](QChar c) {
      return c.unicode() > 0x20 && c.unicode() < 0x7f;
    });
    if (!plain || !isLaunchableWebUrl(url)) {
      // Not a web URL (or it carries credentials): leave it in the escaped
      // plain-text run instead of making it clickable.
      continue;
    }
    const qsizetype start = match.capturedStart(0);
    html += text.mid(lastIndex, start - lastIndex).toHtmlEscaped();
    const QString escapedUrl = url.toHtmlEscaped();
    html += QStringLiteral("<a href=\"%1\">%1</a>").arg(escapedUrl);
    lastIndex = match.capturedEnd(0);
    if (linked != nullptr) {
      *linked = true;
    }
  }
  html += text.mid(lastIndex).toHtmlEscaped();
  return html;
}

// One pass, no regex: a pattern such as \s{1001,} retries from every
// character of a shorter run, which is quadratic on an entry made of them.
// A tab or a line feed ends a run in Qt's layout as well, so it ends one
// here; \v and U+0085 do not, so they count.
auto Util::boundSpaceRuns(const QString &text) -> QString {
  QString bounded;
  // Text before this index is in bounded already, or dropped.
  qsizetype from = 0;
  qsizetype run = 0;
  for (qsizetype i = 0; i < text.size(); ++i) {
    const QChar ch = text.at(i);
    if (!ch.isSpace() || ch == QLatin1Char('\t') || ch == QLatin1Char('\n')) {
      run = 0;
      continue;
    }
    if (++run <= kMaxSpaceRun) {
      continue;
    }
    if (run == kMaxSpaceRun + 1) {
      bounded += text.mid(from, i - from);
    }
    from = i + 1;
  }
  if (from == 0) {
    return text;
  }
  bounded += text.mid(from);
  return bounded;
}

/**
 * @brief Returns a regex matching newline characters (CR or LF).
 *
 * Useful for detecting or sanitising line breaks in text content.
 *
 * @return QRegularExpression reference
 */
auto Util::newLinesRegex() -> const QRegularExpression & {
  static const QRegularExpression regex{"[\r\n]"};
  return regex;
}

/**
 * @brief Validate whether a string is an accepted GPG key identifier.
 *
 * Mirrors what `pass` itself accepts in `.gpg-id`: every non-empty token is
 * handed to gpg as a `-r` argument, and gpg resolves it — key ID or
 * fingerprint of any version (v4 hex, v6 hex, with or without `0x`),
 * `<email>`, `=Exact User ID`, a plain name substring, or a `@`/`/`/`#`/`&`
 * routing prefix. No content heuristics are applied here: they can only
 * reject recipients gpg would have accepted, and a rejected line is not just
 * skipped but erased the next time `.gpg-id` is rewritten.
 *
 * The one thing rejected is a token starting with `-`: the recipient list is
 * also passed positionally to `gpg --list-keys`, where such a token would be
 * parsed as an option instead of a key selector.
 *
 * Empty input is invalid.
 *
 * @param keyId Input key identifier string to validate.
 * @return true unless the input is empty or starts with `-`.
 */
auto Util::isValidKeyId(const QString &keyId) -> bool {
  return !keyId.isEmpty() && !keyId.startsWith('-');
}

auto Util::readBoundedRegularFile(const QString &path, qint64 maxBytes,
                                  QByteArray *bytes) -> bool {
#ifdef Q_OS_UNIX
  int fd;
  do {
    fd = ::open(QFile::encodeName(path).constData(),
                O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
  } while (fd < 0 && errno == EINTR);
  if (fd < 0) {
    return false;
  }
  // Everything below goes through this descriptor: what was checked is
  // what is read.
  struct stat st{};
  bool ok =
      ::fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size <= maxBytes;
  QByteArray data;
  while (ok) {
    char buffer[4096];
    const ssize_t n = ::read(fd, buffer, sizeof buffer);
    if (n < 0 && errno == EINTR) {
      continue;
    }
    if (n <= 0) {
      ok = n == 0;
      break;
    }
    data.append(buffer, static_cast<int>(n));
    ok = data.size() <= maxBytes;
  }
  ::close(fd);
  if (ok) {
    *bytes = data;
  }
  return ok;
#else
  const QFileInfo info(path);
  QFile file(path);
  if (info.isSymLink() || !info.isFile() || info.size() > maxBytes ||
      !file.open(QIODevice::ReadOnly)) {
    return false;
  }
  *bytes = file.read(maxBytes + 1);
  return bytes->size() <= maxBytes;
#endif
}

auto Util::isBehindLink(const QString &path, const QString &storeRoot) -> bool {
#ifdef Q_OS_WIN
  constexpr auto cs = Qt::CaseInsensitive;
#else
  constexpr auto cs = Qt::CaseSensitive;
#endif
  const QString root = QDir::cleanPath(storeRoot);
  const QString prefix =
      root.endsWith(QLatin1Char('/')) ? root : root + QLatin1Char('/');
  // cleanPath() drops a trailing separator, through which lstat() would
  // follow a link.
  for (QString current = QFileInfo(QDir::cleanPath(path)).path();
       current.startsWith(prefix, cs) && current.compare(root, cs) != 0;
       current = QFileInfo(current).path()) {
    const QFileInfo info(current);
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
    if (info.isSymLink() || info.isJunction()) {
#else
    if (info.isSymLink()) {
#endif
      return true;
    }
  }
  return false;
}

auto Util::joinPath(const QString &dir, const QString &name) -> QString {
  if (name.startsWith(QLatin1Char(':'))) {
    return dir.endsWith(QLatin1Char('/')) ? dir + name
                                          : dir + QLatin1Char('/') + name;
  }
  return QDir(dir).filePath(name);
}

auto Util::isAbsoluteFsPath(const QString &path) -> bool {
  return QDir::isAbsolutePath(path) && !path.startsWith(QLatin1Char(':'));
}

auto Util::hasUnreadableName(const QString &dir) -> bool {
#ifdef Q_OS_WIN
  Q_UNUSED(dir);
  return false;
#else
  // The names as bytes, as readdir() gives them; Qt's own listing has
  // already dropped or changed the ones this is looking for.
  DIR *listing = ::opendir(QFile::encodeName(dir).constData());
  if (listing == nullptr) {
    return false;
  }
  bool found = false;
  while (const dirent *entry = ::readdir(listing)) {
    const QByteArray name(entry->d_name);
    if (QFile::encodeName(QFile::decodeName(name)) != name) {
      found = true;
      break;
    }
  }
  ::closedir(listing);
  return found;
#endif
}
