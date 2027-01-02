// SPDX-FileCopyrightText: 2014 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements Util; the staged, link-safe store writes
 * (stageFileReplacing() and its helpers) and the store walk (walkStore())
 * live here.
 */
#include "util.h"
#include "appsettings.h"
#include "executor.h"
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileDevice>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QRegularExpressionMatchIterator>
#include <QScopeGuard>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QUrl>

#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#ifdef Q_OS_WIN
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <cerrno>
#include <cstdio>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#include "qtpasslogging.h"

QProcessEnvironment Util::_env;
bool Util::_envInitialised = false;

// macOS and Windows: append the usual GPG install directories to PATH.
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
    qCDebug(lcQtPass) << _env.value("PATH");
    _envInitialised = true;
  }
}

auto Util::findPasswordStore() -> QString {
  QString path;
  initialiseEnvironment();
  if (_env.contains("PASSWORD_STORE_DIR")) {
    path = Util::expandTilde(_env.value("PASSWORD_STORE_DIR"));
  } else {
#ifdef Q_OS_WIN
    path = QDir(QDir::homePath()).filePath("password-store");
#else
    path = QDir(QDir::homePath()).filePath(".password-store");
#endif
  }
  return Util::normalizeFolderPath(QDir::cleanPath(path));
}

auto Util::expandTilde(const QString &path) -> QString {
  if (path == QLatin1String("~")) {
    return QDir::homePath();
  }
  if (path.startsWith(QLatin1String("~/"))) {
    return QDir::homePath() + path.mid(1);
  }
  return path;
}

auto Util::isAbsoluteFsPath(const QString &path) -> bool {
  return QDir::isAbsolutePath(path) && !path.startsWith(QLatin1Char(':'));
}

auto Util::sameObject(const QString &a, const QString &b) -> bool {
#ifdef Q_OS_WIN
  const QString canonical = QFileInfo(a).canonicalFilePath();
  return !canonical.isEmpty() &&
         canonical.compare(QFileInfo(b).canonicalFilePath(),
                           Qt::CaseInsensitive) == 0;
#else
  struct stat first{};
  struct stat second{};
  return ::stat(QFile::encodeName(a).constData(), &first) == 0 &&
         ::stat(QFile::encodeName(b).constData(), &second) == 0 &&
         first.st_dev == second.st_dev && first.st_ino == second.st_ino;
#endif
}

auto Util::joinPath(const QString &dir, const QString &name) -> QString {
  if (name.startsWith(QLatin1Char(':'))) {
    return dir.endsWith(QLatin1Char('/')) ? dir + name
                                          : dir + QLatin1Char('/') + name;
  }
  return QDir(dir).filePath(name);
}

auto Util::normalizeFolderPath(const QString &path) -> QString {
  QString normalizedPath = path;
  if (!normalizedPath.endsWith('/')) {
    normalizedPath += '/';
  }
  return normalizedPath;
}

void Util::applyPassProcessDefaults() {
  // pass unsets these before it runs git: a GIT_DIR inherited from the
  // environment (QtPass started from a git hook, or an IDE terminal) would
  // send every commit and push to that repository instead of the store.
  for (const char *variable :
       {"GIT_DIR", "GIT_WORK_TREE", "GIT_NAMESPACE", "GIT_INDEX_FILE",
        "GIT_INDEX_VERSION", "GIT_OBJECT_DIRECTORY", "GIT_COMMON_DIR",
        // QtPass sets GIT_LITERAL_PATHSPECS for its git; git refuses a
        // pathspec when one of these is set as well.
        "GIT_GLOB_PATHSPECS", "GIT_NOGLOB_PATHSPECS", "GIT_ICASE_PATHSPECS"}) {
    qunsetenv(variable);
  }
  Executor::setChildUmask(
      passUmask(qEnvironmentVariable("PASSWORD_STORE_UMASK")));
}

auto Util::passUmask(const QString &value) -> int {
  // Taken as it is, as bash's umask builtin (which pass hands it to) takes
  // it: " 022" is no umask there either. pass then keeps the session's;
  // QtPass falls back to 077.
  // anchoredPattern(), not ^...$: $ also matches before a final newline.
  static const QRegularExpression octal(
      QRegularExpression::anchoredPattern(QStringLiteral("[0-7]{1,4}")));
  if (!octal.match(value).hasMatch()) {
    return 077;
  }
  return value.toInt(nullptr, 8);
}

auto Util::gitCeiling(const QString &store) -> QString {
  if (store.isEmpty()) {
    return {};
  }
  QString path = QFileInfo(store).canonicalFilePath();
  if (path.isEmpty()) {
    path = QDir::cleanPath(QDir(store).absolutePath());
  }
  return QFileInfo(path).absolutePath();
}

#ifndef Q_OS_WIN
namespace {
/**
 * @brief Open @p path for reading, following a link, but only when it ends
 * at a regular file, and never waiting: O_NONBLOCK keeps a FIFO from
 * blocking the open until a writer comes, and the open handle is judged
 * (fstat), so a FIFO or a device is refused. Unlike Util::openRegularFile(),
 * a link is fine: git's own metadata may be one.
 * @param path The file.
 * @param file Receives the open file on success; untouched otherwise.
 * @return Whether @p file is open on a regular file.
 */
auto openFollowedRegularFile(const QString &path, QFile &file) -> bool {
  const int fd = ::open(QFile::encodeName(path).constData(),
                        O_RDONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) {
    return false;
  }
  struct stat info{};
  if (::fstat(fd, &info) != 0 || !S_ISREG(info.st_mode) ||
      !file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
    ::close(fd);
    return false;
  }
  return true;
}

/**
 * @brief Where git starts its walk for @p store: the real path of its
 * nearest existing folder, with the part that does not exist yet appended.
 * @param store The store as pass gets it (`PASSWORD_STORE_DIR`).
 * @return The path, or empty when no part of it exists.
 */
auto gitWalkStart(const QString &store) -> QString {
  // git walks up from the real folder, so the real path is the one to walk,
  // and for a store that does not exist yet the one it will have: its
  // nearest existing folder resolved, the rest appended. By the raw string:
  // QDir and QFileInfo clean a path by name, and "link/.." is the parent
  // of the link's target, not the folder the link is in. On macOS the
  // temporary folder is under /var, a link to /private/var.
  // Absolute as git means it, a leading "/" (Qt would take ":name" for a
  // resource path).
  QString path =
      store.startsWith(u'/') ? store : QDir::currentPath() + u'/' + store;
  while (path.size() > 1 && path.endsWith(u'/')) {
    path.chop(1);
  }
  QString rest;
  while (!QFileInfo::exists(path)) {
    const qsizetype slash = path.lastIndexOf(u'/');
    if (slash < 0) {
      return {};
    }
    const QString name = path.mid(slash + 1);
    rest = rest.isEmpty() ? name : name + u'/' + rest;
    path = slash == 0 ? QStringLiteral("/") : path.left(slash);
  }
  const QString real = QFileInfo(path).canonicalFilePath();
  const QString start = real.isEmpty() ? QDir::cleanPath(path) : real;
  return rest.isEmpty() ? start : QDir::cleanPath(start + u'/' + rest);
}

/**
 * @brief The ceiling git stops below when pass runs it for @p store
 * (`GIT_CEILING_DIRECTORIES=$PREFIX/..`), as git reads that list.
 * @param store The store as pass gets it.
 * @param start Where git starts its walk (gitWalkStart()).
 * @return The longest entry @p start lies under, or empty for none.
 */
auto passCeilingFor(const QString &store, const QString &start) -> QString {
  // The pieces of pass's ceiling as git takes them (setup.c,
  // canonicalize_ceiling_entry): relative ones are dropped, the rest
  // resolved, one that cannot be resolved is dropped; after an empty piece
  // ("::") they are kept exactly as written. A piece can still be a real
  // ceiling: "/repo/:vault/.." holds "/repo/".
  QString ceiling;
  bool afterEmpty = false;
  const QStringList pieces =
      (store + QStringLiteral("/..")).split(QLatin1Char(':'));
  for (const QString &piece : pieces) {
    if (piece.isEmpty()) {
      afterEmpty = true;
      continue;
    }
    if (!piece.startsWith(u'/')) {
      continue;
    }
    const QString entry =
        afterEmpty ? piece : QFileInfo(piece).canonicalFilePath();
    // git stops below the longest entry the store lies under
    // (longest_ancestor_length: "/" is above everything).
    const QString under = entry == u'/' ? entry : entry + u'/';
    if (!entry.isEmpty() && start.startsWith(under) &&
        entry.size() > ceiling.size()) {
      ceiling = entry;
    }
  }
  return ceiling;
}

/**
 * @brief Whether git takes @p candidate for a repository (setup.c,
 * is_git_directory()): HEAD naming a ref or an object, objects/ and refs/.
 * An empty or broken .git is passed by, as git passes it by.
 * @param candidate The folder.
 * @return Whether it is a repository to git.
 */
auto isGitDirectory(const QString &candidate) -> bool {
  const QDir dir(candidate);
  if (!QFileInfo(dir.filePath(QStringLiteral("objects"))).isDir() ||
      !QFileInfo(dir.filePath(QStringLiteral("refs"))).isDir()) {
    return false;
  }
  // As git (setup.c, validate_headref()): a HEAD that is a link counts
  // when the link text starts with "refs/", without reading what it
  // names, and not otherwise. Anything else is read only when it is a
  // regular file, without waiting: a HEAD that is a FIFO (a pushed commit
  // can carry a link to one, or to a device) blocked the open and the
  // read on the GUI thread when Settings opened.
  const QString headPath = dir.filePath(QStringLiteral("HEAD"));
  if (const QFileInfo headInfo(headPath); headInfo.isSymLink()) {
    // The link text as stored (Qt 6.6), not the path it resolves to.
    return headInfo.readSymLink().startsWith(QLatin1String("refs/"));
  }
  QFile head;
  if (!openFollowedRegularFile(headPath, head)) {
    return false;
  }
  static const QRegularExpression valid(
      QStringLiteral("^(?:ref: refs/|[0-9a-f]{40}\\s*$|[0-9a-f]{64}\\s*$)"));
  return valid.match(QString::fromUtf8(head.read(256))).hasMatch();
}

/// What git finds at one folder of its walk.
enum class Found {
  Nothing,    ///< No repository: git goes on up.
  Repository, ///< A repository: git stops and uses it.
  Refused     ///< A .git git cannot use: git stops with an error.
};

/**
 * @brief What git finds at @p dir: a .git folder that is a repository,
 * or a .git file naming one (`gitdir: ...`), is the repository. Any other
 * .git file stops git with an error, and pass then commits nothing; a .git
 * folder that is no repository is passed by.
 * @param dir The folder.
 * @return What git does there.
 */
auto repositoryAt(const QString &dir) -> Found {
  const QString dotGit = QDir(dir).filePath(QStringLiteral(".git"));
  const QFileInfo info(dotGit);
  if (info.isDir()) {
    return isGitDirectory(dotGit) ? Found::Repository : Found::Nothing;
  }
  if (!info.exists()) {
    return Found::Nothing;
  }
  // The same for a .git file (or a link to one): a FIFO there blocked in
  // open().
  QFile file;
  if (!openFollowedRegularFile(dotGit, file)) {
    return Found::Refused;
  }
  const QString line = QString::fromUtf8(file.readLine(4096)).trimmed();
  if (!line.startsWith(QLatin1String("gitdir: "))) {
    return Found::Refused;
  }
  const QString target = line.mid(8);
  return isGitDirectory(target.startsWith(u'/') ? target
                                                : QDir(dir).filePath(target))
             ? Found::Repository
             : Found::Refused;
}
} // namespace
#endif

auto Util::repositoryPassClimbsTo(const QString &store) -> QString {
#ifdef Q_OS_WIN
  Q_UNUSED(store);
  return {};
#else
  if (!store.contains(QLatin1Char(':'))) {
    return {};
  }
  const QString start = gitWalkStart(store);
  if (start.isEmpty()) {
    return {};
  }
  const QString ceiling = passCeilingFor(store, start);
  // The store's own repository comes first; only without one does git look
  // further up, and never into the ceiling. By name from here: the real
  // path holds no link or "..".
  for (QString dir = start;;) {
    switch (repositoryAt(dir)) {
    case Found::Repository:
      return dir == start ? QString() : std::move(dir);
    case Found::Refused:
      return {};
    case Found::Nothing:
      break;
    }
    // A bare repository: git stops there, and pass, finding no work tree,
    // commits nothing.
    if (isGitDirectory(dir)) {
      return {};
    }
    const QString up = QFileInfo(dir).absolutePath();
    if (up == dir || up == ceiling) {
      return {};
    }
    dir = up;
  }
#endif
}

namespace {
/// setGitOwnerForTests(): who owns "the user's own" store, when set.
std::optional<uint> s_gitOwnerForTests;
} // namespace

void Util::setGitOwnerForTests(std::optional<uint> user) {
  s_gitOwnerForTests = user;
}

/// setBeforePlacingForTests(): called between staging and the rename.
std::function<void(const QString &)> s_beforePlacingForTests;

void Util::setBeforePlacingForTests(std::function<void(const QString &)> hook) {
  s_beforePlacingForTests = std::move(hook);
}

#ifdef Q_OS_UNIX
namespace {
/**
 * @brief What git's protected configuration holds for `safe.directory`.
 * @param git The git executable; "git" from PATH when empty.
 * @return The entries, one "scope<TAB>value" per line; nothing when git
 *         cannot be asked.
 */
auto safeDirectoryEntries(const QString &git) -> std::optional<QString> {
  // Outside any repository, as git reads its protected config: no
  // repository's own config, and no includeIf "gitdir:" or "onbranch:"
  // that matches (a GIT_DIR, even one that cannot exist, would be matched
  // against them, and one that cannot exist makes git config fail). From
  // "/", which a user cannot make a repository; a local scope is dropped
  // by the caller in any case.
  QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
  env.remove(QStringLiteral("GIT_DIR"));
  env.remove(QStringLiteral("GIT_WORK_TREE"));
  env.remove(QStringLiteral("GIT_COMMON_DIR"));
  // git config alone reads GIT_CONFIG in place of the system and global
  // configuration (and reports it as "command"); the ownership check never
  // reads it.
  env.remove(QStringLiteral("GIT_CONFIG"));
  QProcess process;
  process.setProcessEnvironment(env);
  process.setWorkingDirectory(QStringLiteral("/"));
  // Bounded: Git calls wait for this, and a git that never answers trusts
  // nothing.
  constexpr int kQueryTimeoutMs = 5000;
  QString out;
  if (Executor::executeBlocking(
          process, git.isEmpty() ? QStringLiteral("git") : git,
          {QStringLiteral("config"), QStringLiteral("--show-scope"),
           QStringLiteral("--type=path"), QStringLiteral("--get-all"),
           QStringLiteral("safe.directory")},
          QString(), &out, nullptr, nullptr, kQueryTimeoutMs) != 0) {
    return std::nullopt;
  }
  return out;
}

/**
 * @brief Whether one `safe.directory` path names the repository at @p root.
 * @param value The entry: neither empty nor `*`.
 * @param root The store's canonical path.
 * @return True when @p value is an absolute path that is @p root, or ends
 *         in a slash and `*` and holds @p root below it.
 */
auto safeDirectoryNames(const QString &value, const QString &root) -> bool {
  if (!QDir::isAbsolutePath(value)) {
    return false;
  }
  if (value.endsWith(QLatin1String("/*"))) {
    const QString base = value.chopped(2);
    QString prefix = QFileInfo(base.isEmpty() ? QStringLiteral("/") : base)
                         .canonicalFilePath();
    if (prefix.isEmpty()) {
      return false;
    }
    if (!prefix.endsWith(QLatin1Char('/'))) {
      prefix += QLatin1Char('/');
    }
    return root.startsWith(prefix);
  }
  const QString named = QFileInfo(value).canonicalFilePath();
  return !named.isEmpty() && named == root;
}

/**
 * @brief Whether git's `safe.directory` trusts the repository at @p root,
 * as git's ownership check would judge it in place of ownership.
 *
 * Read as git reads it: only from system, global and command-line
 * configuration (a repository cannot vouch for itself), in order. `*`
 * trusts every repository, an empty value forgets the entries before it,
 * a path ending in a slash and `*` trusts what lies below it, and any other
 * absolute path trusts that one folder, compared after resolving links.
 * Relative entries (including git's ".") and paths that do not exist trust
 * nothing.
 * @param root The store's canonical path.
 * @param git The git executable; "git" from PATH when empty.
 * @return True when an entry names @p root; false when none does or git
 *         cannot be asked.
 */
auto isSafeDirectory(const QString &root, const QString &git) -> bool {
  const std::optional<QString> out = safeDirectoryEntries(git);
  if (!out) {
    return false;
  }
  bool safe = false;
  const QStringList lines = out->split(QLatin1Char('\n'));
  for (const QString &line : lines) {
    const qsizetype tab = line.indexOf(QLatin1Char('\t'));
    if (tab < 0) {
      continue;
    }
    const QString scope = line.left(tab);
    if (scope != QLatin1String("system") && scope != QLatin1String("global") &&
        scope != QLatin1String("command")) {
      continue;
    }
    const QString value = line.mid(tab + 1);
    if (value.isEmpty()) {
      safe = false;
    } else {
      safe = safe || value == QLatin1String("*") ||
             safeDirectoryNames(value, root);
    }
  }
  return safe;
}
} // namespace
#endif

void Util::requireExplicitBareRepository(QProcessEnvironment &env) {
  const QString key = QStringLiteral("safe.bareRepository");
  const QString value = QStringLiteral("explicit");
  const QString countText = env.value(QStringLiteral("GIT_CONFIG_COUNT"));
  bool ok = countText.isEmpty();
  int count = countText.isEmpty() ? 0 : countText.toInt(&ok);
  if (!ok || count < 0) {
    // git refuses to start with a malformed count, so the entries it was
    // meant to cover never applied: start the list afresh.
    count = 0;
  }
  // Keys and these values are case-insensitive to git; the last entry wins.
  QString last;
  for (int i = 0; i < count; ++i) {
    if (env.value(QStringLiteral("GIT_CONFIG_KEY_%1").arg(i))
            .compare(key, Qt::CaseInsensitive) == 0) {
      last = env.value(QStringLiteral("GIT_CONFIG_VALUE_%1").arg(i));
    }
  }
  // git reads GIT_CONFIG_PARAMETERS (`git -c`) after the numbered entries,
  // so when that names the key at all, explicit must be its last entry. Not
  // parsed: the string must end in this separate token, which a value
  // cannot fake (a quote inside one is written '\'', so it never follows a
  // blank); appending once too often does no harm.
  const QString parameters = env.value(QStringLiteral("GIT_CONFIG_PARAMETERS"));
  const QString explicitEntry =
      QStringLiteral("'safe.bareRepository=explicit'");
  if (parameters.contains(QLatin1String("barerepository"),
                          Qt::CaseInsensitive) &&
      parameters != explicitEntry &&
      !parameters.endsWith(QLatin1Char(' ') + explicitEntry)) {
    env.insert(QStringLiteral("GIT_CONFIG_PARAMETERS"),
               parameters + QLatin1Char(' ') + explicitEntry);
  }
  if (last.compare(value, Qt::CaseInsensitive) == 0) {
    return;
  }
  env.insert(QStringLiteral("GIT_CONFIG_KEY_%1").arg(count), key);
  env.insert(QStringLiteral("GIT_CONFIG_VALUE_%1").arg(count), value);
  env.insert(QStringLiteral("GIT_CONFIG_COUNT"), QString::number(count + 1));
}

auto Util::gitStoreVariables(const QString &store, const QString &git,
                             std::optional<uint> asUser)
    -> QList<std::pair<QString, QString>> {
  const QString ceiling = gitCeiling(store);
  if (ceiling.isEmpty()) {
    return {};
  }
  QList<std::pair<QString, QString>> vars{
      {QStringLiteral("GIT_CEILING_DIRECTORIES"), ceiling}};
#ifdef Q_OS_WIN
  const QChar separator = QLatin1Char(';');
#else
  const QChar separator = QLatin1Char(':');
#endif
  // git splits the ceiling list on the separator: "/home/a:b" would be
  // "/home/a" and "b", neither of them the parent, and git would climb.
  if (ceiling.contains(separator)) {
    QString root = QFileInfo(store).canonicalFilePath();
    if (root.isEmpty()) {
      root = QDir::cleanPath(QDir(store).absolutePath());
    }
    QString gitDir = QDir(root).filePath(QStringLiteral(".git"));
#ifdef Q_OS_UNIX
    // What discovery's ownership check would have looked at: the work tree,
    // the .git, and the directory a gitfile names. Not the user's: no
    // repository at all, under a path that cannot be created (its parent
    // is a device), rather than another user's hooks run as this one.
    const uint me = asUser.value_or(
        s_gitOwnerForTests.value_or(static_cast<uint>(::geteuid())));
    const auto ownedOrMissing = [me](const QString &path) {
      const QFileInfo info(path);
      return !info.exists() || info.ownerId() == me;
    };
    bool owned = ownedOrMissing(root) && ownedOrMissing(gitDir);
    if (owned && QFileInfo(gitDir).isFile()) {
      QFile gitFile(gitDir);
      if (gitFile.open(QIODevice::ReadOnly)) {
        const QString line =
            QString::fromUtf8(gitFile.readLine(4096)).trimmed();
        if (line.startsWith(QLatin1String("gitdir:"))) {
          const QString target = line.mid(7).trimmed();
          owned = ownedOrMissing(QDir(root).absoluteFilePath(target));
        }
      }
    }
    // Or trusted as git would trust it in place of ownership.
    if (!owned && !isSafeDirectory(root, git)) {
      gitDir = QStringLiteral("/dev/null/.git");
    }
#else
    // Git for Windows runs the same ownership check during discovery, on
    // SIDs, with its own rules for the Administrators group; this pin skips
    // it there and does not repeat it (a known gap, #2089).
    Q_UNUSED(git);
    Q_UNUSED(asUser);
#endif
    vars.append({QStringLiteral("GIT_DIR"), gitDir});
    vars.append({QStringLiteral("GIT_WORK_TREE"), root});
  }
  return vars;
}

auto Util::mkpathForStore(const QString &path) -> bool {
  const QString clean = QDir::cleanPath(QDir(path).absolutePath());
  if (QFileInfo(clean).isDir()) {
    return true;
  }
  const QString parent = QFileInfo(clean).absolutePath();
  if (parent != clean && !mkpathForStore(parent)) {
    return false;
  }
#ifdef Q_OS_UNIX
  // The store's umask, as git and gpg get it: a store shared with a group
  // (PASSWORD_STORE_UMASK=007) gets group folders, the default owner-only.
  const int umask = Executor::childUmask() >= 0 ? Executor::childUmask() : 077;
  QFile::Permissions permissions;
  const std::array<QFile::Permission, 9> bits = {
      QFile::ReadOwner, QFile::WriteOwner, QFile::ExeOwner,
      QFile::ReadGroup, QFile::WriteGroup, QFile::ExeGroup,
      QFile::ReadOther, QFile::WriteOther, QFile::ExeOther};
  for (int i = 0; i < 9; ++i) {
    if ((umask & (0400 >> i)) == 0) {
      permissions |= bits[i];
    }
  }
  // mkdir() still takes QtPass's own umask off (a session's 022 would drop
  // the group's write bit); set the mode exactly afterwards. That only ever
  // widens it to what was asked, never past.
  const bool made = QDir().mkdir(clean, permissions) &&
                    QFile::setPermissions(clean, permissions);
#else
  // Windows: permissions here would become an ACL of their own, replacing
  // the inherited one; the folder takes its parent's, as before.
  const bool made = QDir().mkdir(clean);
#endif
  return made || QFileInfo(clean).isDir();
}

auto Util::findBinaryInPath(const QString &binary) -> QString {
  if (binary.isEmpty()) {
    return {};
  }

  initialiseEnvironment();

  const QStringList dirs =
      _env.value(QStringLiteral("PATH"))
          .split(QDir::listSeparator(), Qt::SkipEmptyParts);
  QString ret;
  if (QDir::fromNativeSeparators(binary).contains(u'/')) {
    // An explicit path is not a PATH search: an absolute path is checked
    // as-is, a relative one is resolved against the PATH directories. The
    // directory-list overload refuses such names, so handle them here.
    if (QDir::isAbsolutePath(binary)) {
      ret = QStandardPaths::findExecutable(binary);
    } else if (!dirs.isEmpty()) {
      ret = QStandardPaths::findExecutable(binary, dirs);
    }
  } else {
    ret = findBinaryInPath(binary, dirs);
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
        qCDebug(lcQtPass)
            << "Util::findBinaryInPath(): falling back to WSL for binary"
            << binary;
        QString out, err;
        QString cachedResult;
        if (Executor::executeBlocking(wslCommand, {"--version"}, &out, &err) ==
                0 &&
            !out.isEmpty() && err.isEmpty()) {
          qCDebug(lcQtPass)
              << "Util::findBinaryInPath(): using WSL binary" << wslCommand;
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

// Bare names only: QStandardPaths::findExecutable() returns an absolute binary
// without consulting searchPaths, and a relative one with ".." could escape
// them.
auto Util::findBinaryInPath(const QString &binary,
                            const QStringList &searchPaths) -> QString {
  if (binary.isEmpty() || QDir::fromNativeSeparators(binary).contains(u'/')) {
    return {};
  }
  QStringList dirs;
  dirs.reserve(searchPaths.size());
  for (const QString &dir : searchPaths) {
    if (!dir.isEmpty()) {
      dirs.append(dir);
    }
  }
  if (dirs.isEmpty()) {
    // QStandardPaths::findExecutable() treats an empty list as "use PATH".
    return {};
  }
  return QStandardPaths::findExecutable(binary, dirs);
}

auto Util::configIsValid(const AppSettings &s) -> bool {
  const QString configFilePath = QDir(s.passStore).filePath(".gpg-id");
  if (!QFile(configFilePath).exists()) {
    return false;
  }

  const QString executable = s.usePass ? s.passExecutable : s.gpgExecutable;

  if (const auto wsl = Executor::parseWslCommand(executable)) {
    // Probe WSL once per session — availability doesn't change at runtime
    // and the executeBlocking call is a blocking subprocess.
    static const bool wslAvailable = [&wsl]() {
      QString out;
      QString err;
      return Executor::executeBlocking(wsl->launcher,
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

auto Util::endsWithGpg() -> const QRegularExpression & {
  static const QRegularExpression expr{R"(\.gpg$)"};
  return expr;
}

// Stops at whitespace, quotes and brackets so a URL on its own line keeps no
// line break. file:/// is excluded on purpose (local, not network); the test
// relies on that.
auto Util::protocolRegex() -> const QRegularExpression & {
  static const QRegularExpression regex{
      R"(((?:https?|ftp|ssh|sftp|ftps|webdav|webdavs)://[^"\s<>\)\]\[]+))"};
  return regex;
}

namespace {
/**
 * @brief Whether @p c ends the scheme or the authority of a URL.
 * @param c The character.
 * @return True for '/', '?' and '#'.
 */
auto endsUrlPart(QChar c) -> bool {
  return c == QLatin1Char('/') || c == QLatin1Char('?') ||
         c == QLatin1Char('#');
}

/**
 * @brief Whether @p c is an ASCII letter.
 * @param c The character.
 * @return True for a-z and A-Z.
 */
auto isAsciiLetter(QChar c) -> bool {
  return (c >= QLatin1Char('a') && c <= QLatin1Char('z')) ||
         (c >= QLatin1Char('A') && c <= QLatin1Char('Z'));
}

/**
 * @brief Where the part after a URL's scheme starts, as QUrl finds it.
 * @param url The candidate URL.
 * @return The index after the scheme's ':'; 0 when the text before the
 *         first ':' is no scheme, or no ':' comes before a '/', '?' or '#'.
 */
auto afterScheme(const QString &url) -> qsizetype {
  qsizetype colon = -1;
  for (qsizetype i = 0; i < url.size() && !endsUrlPart(url.at(i)); ++i) {
    if (url.at(i) == QLatin1Char(':')) {
      colon = i;
      break;
    }
  }
  bool scheme = colon > 0 && isAsciiLetter(url.at(0));
  for (qsizetype i = 1; scheme && i < colon; ++i) {
    const QChar c = url.at(i);
    scheme =
        isAsciiLetter(c) || (c >= QLatin1Char('0') && c <= QLatin1Char('9')) ||
        c == QLatin1Char('+') || c == QLatin1Char('-') || c == QLatin1Char('.');
  }
  return scheme ? colon + 1 : 0;
}

/**
 * @brief The length of a URL's authority, found as QUrl finds it.
 *
 * QUrl takes the text before the first ':' that comes before any '/', '?'
 * or '#' as the scheme when it is one (a letter, then letters, digits,
 * '+', '-' or '.'); the rest starts there, or at the start otherwise. An
 * authority follows a "//" at that point and runs to the first '/', '?'
 * or '#'. So "//host" has one too, and a "://" later in the text does not
 * start it.
 * @param url The candidate URL.
 * @return The authority's length, or -1 when there is none.
 */
auto authorityLength(const QString &url) -> qsizetype {
  const qsizetype hier = afterScheme(url);
  if (url.mid(hier, 2) != QLatin1String("//")) {
    return -1;
  }
  qsizetype end = hier + 2;
  while (end < url.size() && !endsUrlPart(url.at(end))) {
    ++end;
  }
  return end - (hier + 2);
}
} // namespace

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
  // QUrl runs the host through Unicode normalisation, which takes time in
  // the square of a run of combining marks out of canonical order: one line
  // of an entry kept the window busy for minutes. A host has at most 253
  // characters and a port six more, so a longer authority is no web
  // address anyway.
  constexpr qsizetype kMaxAuthority = 259;
  if (authorityLength(trimmed) > kMaxAuthority) {
    return false;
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
  for (qsizetype i = 0; i < shown.size(); ++i) {
    const char16_t u = shown.at(i).unicode();
    // A carriage return before a line feed is a Windows line end (git or
    // gpg output quoted in a message), not a character of its own.
    const bool lineEnd =
        lineBreaks && (u == u'\n' || (u == u'\r' && i + 1 < shown.size() &&
                                      shown.at(i + 1) == u'\n'));
    if (!lineEnd && isDeceptiveChar(u)) {
      shown[i] = QChar(QChar::ReplacementCharacter);
    }
  }
  return shown;
}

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
    // stays plain text; the open button still takes it.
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
  // With a link in it, no bidi embedding, override or isolate control is
  // drawn: an override earlier in the entry (U+202E) drew the link text
  // reversed, so it read as another address. Shown as U+FFFD, so the user
  // sees that something was there; the copy button still copies the value.
  if (linked != nullptr ? *linked : html.contains(QLatin1String("<a href="))) {
    for (QChar &c : html) {
      const char16_t u = c.unicode();
      if ((u >= 0x202A && u <= 0x202E) || (u >= 0x2066 && u <= 0x2069)) {
        c = QChar(QChar::ReplacementCharacter);
      }
    }
  }
  return html;
}

auto Util::isOtherBlockBreak(QChar c) -> bool {
  const char16_t u = c.unicode();
  return u == u'\r' || u == 0x2029 || u == 0xFDD0 || u == 0xFDD1;
}

auto Util::withoutOtherBlockBreaks(QString text) -> QString {
  for (QChar &c : text) {
    if (isOtherBlockBreak(c)) {
      c = QLatin1Char(' ');
    }
  }
  return text;
}

auto Util::hasLongUnbrokenRun(QStringView text) -> bool {
  qsizetype run = 0;
  for (const QChar c : text) {
    // A no-break space (U+00A0, U+2007, U+202F) is white space to
    // isSpace(), but Qt does not wrap at it.
    const char16_t u = c.unicode();
    const bool breaks =
        c.isSpace() && u != 0x00A0 && u != 0x2007 && u != 0x202F;
    run = breaks ? 0 : run + 1;
    if (run > kMaxUnbrokenRun) {
      return true;
    }
  }
  return false;
}

auto Util::plainToolTip(const QString &text) -> QString {
  // Escaped, with its white space kept: two names that differ only in it
  // must not read the same; a long run is cut as everywhere it is kept.
  return QStringLiteral("<p style=\"white-space: pre-wrap;\">") +
         boundSpaceRuns(displayable(text, false)).toHtmlEscaped() +
         QStringLiteral("</p>");
}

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
      bounded += QStringView(text).sliced(from, i - from);
    }
    from = i + 1;
  }
  if (from == 0) {
    return text;
  }
  bounded += QStringView(text).sliced(from);
  return bounded;
}

auto Util::newLinesRegex() -> const QRegularExpression & {
  static const QRegularExpression regex{"[\r\n]"};
  return regex;
}

// No content heuristics: a line rejected here is erased the next time .gpg-id
// is rewritten. A leading `-` is refused because the recipients also go
// positionally to `gpg --list-keys`, where it would parse as an option.
auto Util::isValidKeyId(const QString &keyId) -> bool {
  return !keyId.isEmpty() && !keyId.startsWith('-');
}

namespace {
/**
 * @brief Whether the walk can see what is in @p dir: read permission to list
 * it and, on Unix, search permission to look at what it holds (without it the
 * names come, but no entry reads as a file or a folder), and no name Qt
 * leaves out of the listing (Util::hasUnreadableName()).
 * @param dir An existing directory.
 * @return false when the walk would miss what is in it.
 */
auto canList(const QString &dir) -> bool {
#ifdef Q_OS_WIN
  // Qt answers from the attributes alone unless told to read the ACL.
  QNtfsPermissionCheckGuard aclCheck;
  return QFileInfo(dir).isReadable();
#else
  const QFileInfo info(dir);
  return info.isReadable() && info.isExecutable() &&
         !Util::hasUnreadableName(dir);
#endif
}

/**
 * @brief Walk @p dir's real, visible directories in sorted pre-order and hand
 * every entry to @p visit before any recursion; a directory is entered only
 * when @p visit returns true for it. A directory that cannot be read goes to
 * @p unlisted, when given: its listing would come back empty, as an empty
 * folder's does, and what is in it would be left out without a sign.
 */
template <typename Visit>
void walkStore(const QString &dir, Visit visit,
               QStringList *unlisted = nullptr) {
  // Absolute, so the results are whatever the caller's cwd; not canonical,
  // so a linked root keeps the name it was configured under.
  QStringList pending{QDir(QDir::cleanPath(dir)).absolutePath()};
  while (!pending.isEmpty()) {
    const QDir current(pending.takeLast());
    if (unlisted != nullptr && current.exists() && !canList(current.path())) {
      qCWarning(lcQtPass) << "Cannot list" << current.path();
      *unlisted << current.path();
      continue;
    }
    // Every entry once, links and hidden entries included, so the decision
    // what to do with each is taken here, before any recursion. QDir::System
    // keeps dangling links in the listing.
    const QFileInfoList entries =
        current.entryInfoList(QDir::Dirs | QDir::Files | QDir::Hidden |
                                  QDir::System | QDir::NoDotAndDotDot,
                              QDir::Name);
    QStringList subdirs;
    for (const QFileInfo &entry : entries) {
      if (visit(entry)) {
        subdirs << entry.filePath();
      }
    }
    // Pushed last-to-first so the next one taken is the first by name.
    for (auto it = subdirs.crbegin(); it != subdirs.crend(); ++it) {
      pending << *it;
    }
  }
}

/// A symlink or an NTFS junction: never entered, never listed.
auto isLink(const QFileInfo &entry) -> bool {
  return entry.isSymLink() || entry.isJunction();
}

/// Hidden by attribute, or by the dot convention on every platform: Qt 6.11
/// on macOS answers isHidden() from the UF_HIDDEN flag alone once an entry
/// was lstat()ed (qfilesystemengine_unix.cpp marks the attribute known there
/// without the dot check), and Windows does not consider .stversions hidden
/// at all.
auto isHiddenEntry(const QFileInfo &entry) -> bool {
  return entry.isHidden() || entry.fileName().startsWith(QLatin1Char('.'));
}

/// A real directory that is part of the store: .git, .stversions,
/// .Trash-1000 are not, as with QDirIterator without QDir::Hidden.
auto isStoreDirectory(const QFileInfo &entry) -> bool {
  return !isLink(entry) && entry.isDir() && !isHiddenEntry(entry);
}

/// A real hidden directory that `pass init` walks: every one but .git and
/// .extensions, which its find prunes.
auto isWalkedHiddenDirectory(const QFileInfo &entry) -> bool {
  return !isLink(entry) && entry.isDir() && isHiddenEntry(entry) &&
         entry.fileName() != QLatin1String(".git") &&
         entry.fileName() != QLatin1String(".extensions");
}
} // namespace

auto Util::regularFilesUnder(const QString &dir, const QStringList &nameFilters,
                             QStringList *skipped, HiddenEntries hidden,
                             QStringList *unlisted) -> QStringList {
  QStringList files;
  walkStore(
      dir,
      [&](const QFileInfo &entry) {
        if (isStoreDirectory(entry) ||
            (hidden == HiddenEntries::FilesAndFolders &&
             isWalkedHiddenDirectory(entry))) {
          return true;
        }
        const bool named = QDir::match(nameFilters, entry.fileName());
        if (isLink(entry) || (!entry.isDir() && !entry.isFile())) {
          // A linked directory hides everything behind it; a linked file, or a
          // FIFO, socket or device, is only of interest under a name the caller
          // asked for.
          if (skipped != nullptr && (entry.isDir() || named)) {
            qCWarning(lcQtPass) << "Skipping" << entry.filePath()
                                << ": not a regular file or directory";
            *skipped << entry.filePath();
          }
          return false;
        }
        if (entry.isFile() && named &&
            (hidden != HiddenEntries::Skip || !isHiddenEntry(entry))) {
          files << entry.filePath();
        }
        return false;
      },
      unlisted);
  return files;
}

auto Util::directoriesUnder(const QString &dir, HiddenEntries hidden)
    -> QStringList {
  QStringList dirs;
  walkStore(dir, [&](const QFileInfo &entry) {
    if (!isStoreDirectory(entry) && (hidden != HiddenEntries::FilesAndFolders ||
                                     !isWalkedHiddenDirectory(entry))) {
      return false;
    }
    dirs << entry.filePath();
    return true;
  });
  return dirs;
}

auto Util::newEntryFolders(const QString &storePath, const QString &current,
                           qsizetype maxFolders, qsizetype maxChars)
    -> QStringList {
  const QDir store(QDir(QDir::cleanPath(storePath)).absolutePath());
  QStringList folders;
  qsizetype chars = 0;
  bool full = false;
  walkStore(store.path(), [&](const QFileInfo &entry) {
    if (full || !isStoreDirectory(entry)) {
      return false;
    }
    const QString rel = store.relativeFilePath(entry.filePath());
    if (rel.startsWith(u'.') || rel.contains(QStringLiteral("/."))) {
      return false;
    }
    // Once full, nothing further is listed or entered: what is already
    // queued is only looked at.
    if (folders.size() >= maxFolders || chars + rel.size() > maxChars) {
      full = true;
      return false;
    }
    chars += rel.size();
    folders << rel;
    return true;
  });
  if (full) {
    qCDebug(lcQtPass) << "New-entry folder list cut at" << folders.size()
                      << "folders";
  }
  // Only a folder the walk would have listed: real, visible, and not
  // under a link or junction (one would write the entry outside the store).
  const QString here = QDir::cleanPath(current);
  if (here != QStringLiteral(".") && !here.isEmpty() &&
      !here.startsWith(u'.') && !here.contains(QStringLiteral("/.")) &&
      !folders.contains(here)) {
    // Joined, not QDir::filePath(): that takes ":team" for a Qt resource.
    const QString path = joinPath(store.path(), here);
    if (isStoreDirectory(QFileInfo(path)) && !isUnderLink(path, store.path())) {
      folders << here;
    }
  }
  std::sort(folders.begin(), folders.end());
  folders.prepend(QString());
  return folders;
}

auto Util::hasUnreadableName(const QString &dir) -> bool {
#ifdef Q_OS_WIN
  Q_UNUSED(dir);
  return false;
#else
  // The names as bytes, as readdir() gives them; Qt's own listing has
  // already dropped the ones this is looking for.
  DIR *listing = ::opendir(QFile::encodeName(dir).constData());
  if (listing == nullptr) {
    return false;
  }
  const auto close = qScopeGuard([listing] { ::closedir(listing); });
  while (const dirent *entry = ::readdir(listing)) {
    if (!QByteArrayView(entry->d_name).isValidUtf8()) {
      return true;
    }
  }
  return false;
#endif
}

auto Util::isLinkedFolder(const QString &path) -> bool {
  return isLink(QFileInfo(QDir::cleanPath(path)));
}

auto Util::isUnderLink(const QString &path, const QString &storeRoot,
                       bool includeSelf) -> bool {
  // "C:/Store" and "c:/store" are one directory on Windows; a path spelled
  // the other way must not skip the walk (as in Pass::getGpgIdPath).
#ifdef Q_OS_WIN
  constexpr auto cs = Qt::CaseInsensitive;
#else
  constexpr auto cs = Qt::CaseSensitive;
#endif
  const QString root = QDir::cleanPath(storeRoot);
  // A root of "/" or "C:/" already ends in the separator.
  const QString prefix =
      root.endsWith(QLatin1Char('/')) ? root : root + QLatin1Char('/');
  const auto isRoot = [&](const QString &p) {
    return p.compare(root, cs) == 0;
  };
  QString current = QDir::cleanPath(path);
  if (!current.startsWith(prefix, cs)) {
    // Not under the store as named: only the entry itself can be judged.
    return includeSelf && !isRoot(current) && isLinkedFolder(current);
  }
  if (!includeSelf) {
    current = QFileInfo(current).path();
  }
  for (; !isRoot(current) && current.startsWith(prefix, cs);
       current = QFileInfo(current).path()) {
    if (isLinkedFolder(current)) {
      return true;
    }
  }
  return false;
}

#ifndef Q_OS_WIN
namespace {

/// The filesystem cannot make hard links at all (FAT/exFAT refuse with
/// EPERM, some FUSE filesystems with ENOTSUP or ENOSYS).
auto hasNoHardLinks(int error) -> bool {
  return error == EPERM || error == ENOTSUP || error == EOPNOTSUPP ||
         error == ENOSYS;
}

/// rename() that fails with EEXIST instead of replacing, where the platform
/// has one; nothing when neither the platform nor the filesystem does.
auto renameExclusive(const QByteArray &source, const QByteArray &target)
    -> std::optional<bool> {
#if defined(__GLIBC__) &&                                                      \
    (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 28))
  if (::renameat2(AT_FDCWD, source.constData(), AT_FDCWD, target.constData(),
                  RENAME_NOREPLACE) == 0) {
    return true;
  }
  if (errno == EINVAL || errno == ENOSYS || hasNoHardLinks(errno)) {
    return std::nullopt;
  }
  return false;
#elif defined(Q_OS_MACOS)
  if (::renamex_np(source.constData(), target.constData(), RENAME_EXCL) == 0) {
    return true;
  }
  if (errno == EINVAL || errno == ENOTSUP) {
    return std::nullopt;
  }
  return false;
#else
  Q_UNUSED(source);
  Q_UNUSED(target);
  return std::nullopt;
#endif
}

/**
 * @brief Gives @p source the name @p target unless something already has it.
 *
 * A hard link is the one way every POSIX system can do that in one step:
 * linkat() fails with EEXIST rather than replacing. Where the filesystem has
 * no hard links, an exclusive rename does it; where that is missing too, the
 * name is checked and then renamed, which leaves a short window for another
 * writer to create it in between.
 */
auto placeWithoutReplacing(const QByteArray &source, const QByteArray &target)
    -> bool {
  // linkat() without AT_SYMLINK_FOLLOW follows nothing; link() would, on
  // macOS and the BSDs, hard-link whatever a symlink planted under the
  // source's name points at.
  if (::linkat(AT_FDCWD, source.constData(), AT_FDCWD, target.constData(), 0) ==
      0) {
    if (::unlink(source.constData()) == 0) {
      return true;
    }
    // Both names now hold the file. Take the new one away again so the
    // caller sees the state it started from, not a success with the source
    // still there.
    const int err = errno;
    ::unlink(target.constData());
    errno = err;
    return false;
  }
  if (!hasNoHardLinks(errno)) {
    return false;
  }
  if (const std::optional<bool> renamed = renameExclusive(source, target)) {
    return *renamed;
  }
  struct stat st{};
  if (::lstat(target.constData(), &st) == 0 || errno != ENOENT) {
    errno = EEXIST;
    return false;
  }
  return ::rename(source.constData(), target.constData()) == 0;
}

} // namespace
#endif

auto Util::replaceFile(const QString &from, const QString &to, bool replace)
    -> bool {
#ifdef Q_OS_WIN
  const std::wstring source =
      QDir::toNativeSeparators(QFileInfo(from).absoluteFilePath())
          .toStdWString();
  const std::wstring target =
      QDir::toNativeSeparators(QFileInfo(to).absoluteFilePath()).toStdWString();
  // WRITE_THROUGH: the new entry is on the device when this returns.
  return MoveFileExW(source.c_str(), target.c_str(),
                     (replace ? MOVEFILE_REPLACE_EXISTING : 0) |
                         MOVEFILE_WRITE_THROUGH) != 0;
#else
  const QByteArray source = QFile::encodeName(from);
  const QByteArray target = QFile::encodeName(to);
  if (replace) {
    if (::rename(source.constData(), target.constData()) != 0) {
      return false;
    }
  } else {
    if (!placeWithoutReplacing(source, target)) {
      return false;
    }
  }
  // Sync the directory entry so a crash does not lose the new name. Best
  // effort: the bytes are already synced, and some network filesystems
  // cannot sync a directory.
  const int dir = ::open(QFile::encodeName(QFileInfo(to).path()).constData(),
                         O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (dir >= 0) {
    int rc;
    do {
      rc = ::fsync(dir);
    } while (rc != 0 && errno == EINTR);
    ::close(dir);
  }
  return true;
#endif
}

namespace {
#ifdef Q_OS_WIN
/**
 * @brief The attributes of an open handle when it is a file on disk.
 * @param handle The open handle.
 * @return The attributes; nothing for a directory, a device, anything that
 *         is not a disk file, or when they cannot be read.
 */
auto diskFileAttributes(HANDLE handle) -> std::optional<DWORD> {
  BY_HANDLE_FILE_INFORMATION info{};
  if (!GetFileInformationByHandle(handle, &info) ||
      (info.dwFileAttributes &
       (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE)) != 0 ||
      GetFileType(handle) != FILE_TYPE_DISK) {
    return std::nullopt;
  }
  return info.dwFileAttributes;
}

/**
 * @brief Open the file behind a reparse point that names no other file.
 *
 * A link, a junction or anything else that names another file is
 * refused. Any other reparse point (the placeholder of a cloud
 * provider such as OneDrive, whose content is not on disk yet) is
 * opened once more through it, so its filter fetches the content, and
 * only when that open reaches the very same file.
 * @param handle The reparse point itself, open; left open.
 * @param native Its native path.
 * @return A handle on the file reached through it; INVALID_HANDLE_VALUE
 *         when refused.
 */
auto openThroughReparsePoint(HANDLE handle, const std::wstring &native)
    -> HANDLE {
  FILE_ATTRIBUTE_TAG_INFO tag{};
  if (!GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &tag,
                                    sizeof(tag)) ||
      IsReparseTagNameSurrogate(tag.ReparseTag)) {
    return INVALID_HANDLE_VALUE;
  }
  HANDLE through =
      CreateFileW(native.c_str(), GENERIC_READ,
                  FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (through == INVALID_HANDLE_VALUE) {
    return INVALID_HANDLE_VALUE;
  }
  // The 128-bit file ID: the 64-bit index in BY_HANDLE_FILE_INFORMATION
  // is not unique on ReFS.
  FILE_ID_INFO firstId{};
  FILE_ID_INFO throughId{};
  const bool same =
      GetFileInformationByHandleEx(handle, FileIdInfo, &firstId,
                                   sizeof(firstId)) &&
      GetFileInformationByHandleEx(through, FileIdInfo, &throughId,
                                   sizeof(throughId)) &&
      firstId.VolumeSerialNumber == throughId.VolumeSerialNumber &&
      std::memcmp(&firstId.FileId, &throughId.FileId, sizeof(firstId.FileId)) ==
          0 &&
      diskFileAttributes(through).has_value();
  if (!same) {
    CloseHandle(through);
    return INVALID_HANDLE_VALUE;
  }
  return through;
}

/**
 * @brief Util::openRegularFile() for Windows.
 * @param path The file, as the caller names it.
 * @param file Receives the open file on success; untouched otherwise.
 * @return Whether @p file is open on a regular file.
 */
auto openRegularFileNative(const QString &path, QFile &file) -> bool {
  // FILE_FLAG_OPEN_REPARSE_POINT opens a symbolic link or junction itself
  // rather than its target, so the handle's attributes say what the name
  // was at the moment of the open.
  const std::wstring native =
      QDir::toNativeSeparators(QFileInfo(path).absoluteFilePath())
          .toStdWString();
  HANDLE handle = CreateFileW(
      native.c_str(), GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return false;
  }
  const std::optional<DWORD> attributes = diskFileAttributes(handle);
  if (!attributes) {
    CloseHandle(handle);
    return false;
  }
  if ((*attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
    const HANDLE through = openThroughReparsePoint(handle, native);
    CloseHandle(handle);
    if (through == INVALID_HANDLE_VALUE) {
      return false;
    }
    handle = through;
  }
  const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(handle),
                                 _O_RDONLY | _O_BINARY);
  if (fd < 0) {
    CloseHandle(handle);
    return false;
  }
  if (!file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
    _close(fd);
    return false;
  }
  return true;
}
#else
/**
 * @brief Hand an open descriptor to @p file when it is a regular file.
 * @param fd The descriptor, opened without following a link; closed here
 *        when refused, owned by @p file otherwise.
 * @param file Receives the open file on success; untouched otherwise.
 * @return Whether @p file is open on a regular file.
 */
auto adoptRegularFd(int fd, QFile &file) -> bool {
  struct stat st{};
  if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
    ::close(fd);
    return false;
  }
  // The descriptor, not the name, is what QFile opens here: the object
  // fstat() judged is the object read, so a name swapped between the check
  // and the read cannot make it read another file (the file's contents can
  // still change; the check is on what kind of file it is). CodeQL's
  // check-then-use pattern matcher sees an open after a check and cannot
  // tell (its alert on this line is dismissed as a false positive; inline
  // suppression comments are not read by the default setup).
  if (!file.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
    ::close(fd);
    return false;
  }
  return true;
}

/**
 * @brief Util::openRegularFile() for POSIX.
 * @param path The file, as the caller names it.
 * @param file Receives the open file on success; untouched otherwise.
 * @return Whether @p file is open on a regular file.
 */
auto openRegularFileNative(const QString &path, QFile &file) -> bool {
  // O_NOFOLLOW fails with ELOOP on a symbolic link; O_NONBLOCK keeps a FIFO
  // from blocking the open until fstat() can refuse it.
  const int fd = ::open(QFile::encodeName(path).constData(),
                        O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  return fd >= 0 && adoptRegularFd(fd, file);
}
#endif
} // namespace

auto Util::openRegularFile(const QString &path, QFile &file) -> bool {
  return openRegularFileNative(path, file);
}

namespace {
/**
 * @brief Read an open regular file whole when it holds at most @p maxBytes.
 * @param file Open on a regular file.
 * @param maxBytes The most bytes accepted.
 * @return The contents; nothing when larger or unreadable.
 */
auto readOpenFile(QFile &file, qint64 maxBytes) -> std::optional<QByteArray> {
  // A regular file's size is reliable, also when sparse: refuse a large one
  // before reading anything. One byte past the limit still guards a file
  // that grows meanwhile.
  if (file.size() > maxBytes) {
    return std::nullopt;
  }
  QByteArray bytes = file.read(maxBytes + 1);
  if (bytes.size() > maxBytes || file.error() != QFileDevice::NoError) {
    return std::nullopt;
  }
  return bytes;
}
} // namespace

auto Util::readRegularFile(const QString &path, qint64 maxBytes)
    -> std::optional<QByteArray> {
  QFile file;
  if (!openRegularFile(path, file)) {
    return std::nullopt;
  }
  return readOpenFile(file, maxBytes);
}

auto Util::readRegularFileInStore(const QString &store, const QString &path,
                                  qint64 maxBytes)
    -> std::optional<QByteArray> {
  const auto under = [&path](const QString &root) {
    const QString relative = QDir(root).relativeFilePath(QDir::cleanPath(path));
    return !root.isEmpty() && !isAbsoluteFsPath(relative) &&
           relative != QStringLiteral("..") &&
           !relative.startsWith(QStringLiteral("../"));
  };
  const QString root = QDir::cleanPath(store);
  if (under(root)) {
    return readRegularFileUnder(root, path, maxBytes);
  }
  const QString canonical = QFileInfo(root).canonicalFilePath();
  if (under(canonical)) {
    return readRegularFileUnder(canonical, path, maxBytes);
  }
  return std::nullopt;
}

namespace {
#ifdef Q_OS_WIN
/**
 * @brief Open a folder of the way to a file, to hold it in place.
 *
 * A reparse point that names another place (a symbolic link, a
 * junction: what the walk's isLink() leaves out) is refused, as
 * openRegularFile() refuses one as the file. A folder with another
 * reparse tag, such as a cloud provider's placeholder, is listed by the
 * walk and is read through here too.
 * @param folder The folder.
 * @param isRoot Whether it is the root, which is followed when a link.
 * @return The handle, open without FILE_SHARE_DELETE;
 *         INVALID_HANDLE_VALUE when refused.
 */
auto holdFolder(const QString &folder, bool isRoot) -> HANDLE {
  const std::wstring native = QDir::toNativeSeparators(folder).toStdWString();
  // GENERIC_READ (listing the folder) is data access, so the share mode
  // is enforced against a later open for DELETE; attribute access alone
  // would not be.
  HANDLE handle = CreateFileW(
      native.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
      OPEN_EXISTING,
      FILE_FLAG_BACKUP_SEMANTICS | (isRoot ? 0 : FILE_FLAG_OPEN_REPARSE_POINT),
      nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    return INVALID_HANDLE_VALUE;
  }
  FILE_ATTRIBUTE_TAG_INFO info{};
  if (!GetFileInformationByHandleEx(handle, FileAttributeTagInfo, &info,
                                    sizeof(info)) ||
      (info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
    CloseHandle(handle);
    return INVALID_HANDLE_VALUE;
  }
  const bool link = (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 &&
                    IsReparseTagNameSurrogate(info.ReparseTag);
  if (!isRoot && link) {
    CloseHandle(handle);
    return INVALID_HANDLE_VALUE;
  }
  return handle;
}

/**
 * @brief Util::readRegularFileUnder() for Windows, once the path is judged.
 * @param cleanRoot The store root, cleaned.
 * @param parts The names from the root down to the file.
 * @param path The file, spelled under the root.
 * @param maxBytes The most bytes accepted.
 * @return The contents; nothing when a folder or the file is refused.
 */
auto readUnderNative(const QString &cleanRoot, const QStringList &parts,
                     const QString &path, qint64 maxBytes)
    -> std::optional<QByteArray> {
  // No openat() here: each folder from the root down is opened by name and
  // held open, without FILE_SHARE_DELETE, until the file is read. A folder
  // held that way cannot be renamed, removed or replaced by a junction
  // meanwhile, so the file is opened through exactly the folders judged.
  // The root itself is followed (a linked store is the user's setup).
  std::vector<HANDLE> held;
  const auto release = qScopeGuard([&held] {
    for (HANDLE handle : held) {
      CloseHandle(handle);
    }
  });
  QString folder = cleanRoot;
  for (qsizetype i = 0; i < parts.size(); ++i) {
    const bool isRoot = i == 0;
    if (!isRoot) {
      folder += QLatin1Char('/') + parts.at(i - 1);
    }
    const HANDLE handle = holdFolder(folder, isRoot);
    if (handle == INVALID_HANDLE_VALUE) {
      return std::nullopt;
    }
    held.push_back(handle);
  }
  // openRegularFile() refuses a link or junction as the file itself, and
  // reads any other reparse point (a cloud placeholder) through.
  return Util::readRegularFile(path, maxBytes);
}
#else
/**
 * @brief Util::readRegularFileUnder() for POSIX, once the path is judged.
 * @param cleanRoot The store root, cleaned.
 * @param parts The names from the root down to the file.
 * @param path The file, spelled under the root; the walk goes by @p parts.
 * @param maxBytes The most bytes accepted.
 * @return The contents; nothing when a folder or the file is refused.
 */
auto readUnderNative(const QString &cleanRoot, const QStringList &parts,
                     const QString &path, qint64 maxBytes)
    -> std::optional<QByteArray> {
  Q_UNUSED(path)
  // The root by name, followed if it is a link (the user's setup); below it
  // nothing is.
  int dir = ::open(QFile::encodeName(cleanRoot).constData(),
                   O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (dir < 0) {
    return std::nullopt;
  }
  for (qsizetype i = 0; i + 1 < parts.size(); ++i) {
    const int next = ::openat(dir, QFile::encodeName(parts.at(i)).constData(),
                              O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    ::close(dir);
    if (next < 0) {
      return std::nullopt;
    }
    dir = next;
  }
  // As openRegularFile(): no link, no FIFO left blocking the open.
  const int fd = ::openat(dir, QFile::encodeName(parts.constLast()).constData(),
                          O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  ::close(dir);
  QFile file;
  if (fd < 0 || !adoptRegularFd(fd, file)) {
    return std::nullopt;
  }
  return readOpenFile(file, maxBytes);
}
#endif
} // namespace

auto Util::readRegularFileUnder(const QString &root, const QString &path,
                                qint64 maxBytes) -> std::optional<QByteArray> {
  const QString cleanRoot = QDir::cleanPath(root);
  const QString relative =
      QDir(cleanRoot).relativeFilePath(QDir::cleanPath(path));
  const QStringList parts = relative.split(QLatin1Char('/'));
  if (relative.isEmpty() || isAbsoluteFsPath(relative) ||
      parts.contains(QStringLiteral("..")) ||
      parts.contains(QStringLiteral(".")) || parts.contains(QString())) {
    return std::nullopt;
  }
  return readUnderNative(cleanRoot, parts, path, maxBytes);
}

auto Util::syncToDisk(QFileDevice &file) -> bool {
  if (!file.flush()) {
    return false;
  }
#ifdef Q_OS_WIN
  const HANDLE handle = reinterpret_cast<HANDLE>(_get_osfhandle(file.handle()));
  return handle != INVALID_HANDLE_VALUE && FlushFileBuffers(handle) != 0;
#else
  return ::fsync(file.handle()) == 0;
#endif
}

namespace {

/**
 * @brief What tells one file object from another on its filesystem: device
 * and inode on POSIX, volume serial and file index on Windows.
 */
struct FileIdentity {
  quint64 volume = 0;
  quint64 index = 0;
  bool known = false;
};

auto operator==(const FileIdentity &a, const FileIdentity &b) -> bool {
  return a.known && b.known && a.volume == b.volume && a.index == b.index;
}

/// The identity of the object @p file is open on, or an unknown one.
auto identityOf(const QFileDevice &file) -> FileIdentity {
#ifdef Q_OS_WIN
  const HANDLE handle = reinterpret_cast<HANDLE>(_get_osfhandle(file.handle()));
  BY_HANDLE_FILE_INFORMATION info;
  if (handle == INVALID_HANDLE_VALUE ||
      GetFileInformationByHandle(handle, &info) == 0) {
    return {};
  }
  // On FAT/exFAT the file ID is the directory entry's offset, which a rename
  // can move. They have no hard links either (the swap this catches needs
  // one), so the identity is left unknown there.
  DWORD flags = 0;
  if (GetVolumeInformationByHandleW(handle, nullptr, 0, nullptr, nullptr,
                                    &flags, nullptr, 0) == 0 ||
      (flags & FILE_SUPPORTS_HARD_LINKS) == 0) {
    return {};
  }
  return {info.dwVolumeSerialNumber,
          (static_cast<quint64>(info.nFileIndexHigh) << 32) |
              info.nFileIndexLow,
          true};
#else
  struct stat st{};
  if (::fstat(file.handle(), &st) != 0) {
    return {};
  }
  return {static_cast<quint64>(st.st_dev), static_cast<quint64>(st.st_ino),
          true};
#endif
}

/// Put @p text in @p error when there is one; false, for `return fail(...)`.
auto fail(QString *error, const QString &text) -> bool {
  if (error != nullptr) {
    *error = text;
  }
  return false;
}

/// A filled, synced temporary next to its destination.
struct Staged {
  QString path;
  FileIdentity identity;
  /// POSIX: a descriptor kept open on the temporary until the identity
  /// check, so the inode, and with it the number, stays the temporary's.
  std::shared_ptr<void> pin;
};

/**
 * @brief Create the temporary next to @p path (opaque name, exclusive,
 * owner-only), fill it through its handle and sync it. The QTemporaryFile
 * goes out of scope before the caller renames: it keeps its handle open for
 * as long as it lives, and Windows does not rename an open file.
 */
auto stageNextTo(const QString &path, const Util::Filler &fill, QString *why)
    -> std::optional<Staged> {
  Staged staged;
  {
    QTemporaryFile file(QFileInfo(path).path() +
                        QStringLiteral("/.qtpass-XXXXXX.tmp"));
    file.setAutoRemove(false);
    if (!file.open()) {
      *why = QCoreApplication::translate(
                 "Util", "Cannot create a temporary file next to %1: %2")
                 .arg(path, file.errorString());
      return std::nullopt;
    }
    staged.path = file.fileName();
    // Owner-only: a .gpg-id names the keys a store is encrypted to, an
    // entry is an entry. QTemporaryFile creates 0600 already; say so for
    // platforms where it may not.
    file.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
    *why = fill(file);
    if (why->isEmpty() && !Util::syncToDisk(file)) {
      *why = QCoreApplication::translate("Util", "Cannot write %1: %2")
                 .arg(path, file.errorString());
    }
    staged.identity = identityOf(file);
#ifndef Q_OS_WIN
    // Closed and unlinked by a co-writer before the rename, the temporary's
    // inode number would be free, and ext4 hands it to the next file made:
    // the very file swapped in would then pass the check below. Windows
    // cannot rename an open file, and NTFS does not reuse a file index so.
    if (const int fd = ::dup(file.handle()); fd >= 0) {
      staged.pin =
          std::shared_ptr<void>(nullptr, [fd](void *) { ::close(fd); });
    }
#endif
  }
  if (!why->isEmpty()) {
    QFile::remove(staged.path);
    return std::nullopt;
  }
  return staged;
}

/// Why replaceFile() could not put the temporary under @p path.
auto placementError(const QString &path, bool replace) -> QString {
  if (replace) {
    return QCoreApplication::translate("Util", "Failed to replace %1.")
        .arg(path);
  }
  const QFileInfo taken(path);
  return taken.exists() || taken.isSymLink()
             ? QCoreApplication::translate("Util", "%1 already exists.")
                   .arg(path)
             : QCoreApplication::translate("Util", "Failed to write %1.")
                   .arg(path);
}

/**
 * @brief Whether what is under @p path is the file that was filled: not a
 * link, and not another file (a hard link to something of the user's, say)
 * swapped in under the temporary's name. Opened without following, compared
 * by identity; only two known identities can prove a swap, otherwise every
 * write on such a store would be reported as tampering.
 */
auto isTheFileWritten(const QString &path, const FileIdentity &written)
    -> bool {
  QFile placed;
  if (!Util::openRegularFile(path, placed)) {
    return false;
  }
  const FileIdentity there = identityOf(placed);
  if (!written.known || !there.known) {
    qCWarning(lcQtPass) << "Cannot tell whether" << path
                        << "is the file that was written here";
    return true;
  }
  return there == written;
}

} // namespace

auto Util::stageFileReplacing(const QString &path, bool replace,
                              const Filler &fill, QString *error) -> bool {
  QString why;
  const std::optional<Staged> staged = stageNextTo(path, fill, &why);
  if (!staged) {
    return fail(error, why);
  }
  if (s_beforePlacingForTests) {
    s_beforePlacingForTests(staged->path);
  }
  if (!replaceFile(staged->path, path, replace)) {
    QFile::remove(staged->path);
    return fail(error, placementError(path, replace));
  }
  // A mismatch is reported and left: removing by name could take another
  // writer's file.
  if (!isTheFileWritten(path, staged->identity)) {
    return fail(
        error,
        QCoreApplication::translate(
            "Util", "%1 was swapped for another file while it was written.")
            .arg(path));
  }
  return true;
}

auto Util::writeFileReplacing(const QString &path, const QByteArray &bytes,
                              bool replace, QString *error) -> bool {
  return stageFileReplacing(
      path, replace,
      [&path, &bytes](QFileDevice &staged) -> QString {
        if (staged.write(bytes) != bytes.size()) {
          return QCoreApplication::translate("Util", "Cannot write %1: %2")
              .arg(path, staged.errorString());
        }
        return {};
      },
      error);
}

auto Util::copyFileReplacing(const QString &src, const QString &dst,
                             bool replace, QString *error) -> bool {
  QFile in;
  if (!openRegularFile(src, in)) {
    if (error)
      *error = QCoreApplication::translate("Util", "Cannot read %1.").arg(src);
    return false;
  }
  return stageFileReplacing(
      dst, replace,
      [&src, &dst, &in](QFileDevice &staged) -> QString {
        std::array<char, std::size_t{64} * 1024> buf;
        for (;;) {
          const qint64 n = in.read(buf.data(), buf.size());
          if (n < 0) {
            return QCoreApplication::translate("Util", "Cannot read %1: %2")
                .arg(src, in.errorString());
          }
          if (n == 0) {
            return {};
          }
          if (staged.write(buf.data(), n) != n) {
            return QCoreApplication::translate("Util", "Cannot write %1: %2")
                .arg(dst, staged.errorString());
          }
        }
      },
      error);
}

namespace {

/// Remove one directory entry that is not a real directory: a link goes as
/// the entry itself, never its target (a junction or a directory symlink on
/// Windows is a directory entry and goes with rmdir); a read-only file gets
/// write access and one more try, as QDir::removeRecursively() does.
auto removeEntry(const QFileInfo &entry) -> bool {
  const QString path = entry.filePath();
  if (isLink(entry)) {
    if (QFile::remove(path) || QDir().rmdir(path)) {
      return true;
    }
    qCWarning(lcQtPass) << "Could not remove link" << path;
    return false;
  }
  if (QFile::remove(path)) {
    return true;
  }
  const QFile::Permissions perms = QFile::permissions(path);
  if (!perms.testFlag(QFile::WriteUser) &&
      QFile::setPermissions(path, perms | QFile::WriteUser) &&
      QFile::remove(path)) {
    return true;
  }
  qCWarning(lcQtPass) << "Could not remove" << path;
  return false;
}

} // namespace

auto Util::removeTree(const QString &dir) -> bool {
  // A trailing separator makes lstat follow a link ("link/" is the target
  // directory); the link itself is what this is about.
  const QString path = QDir::cleanPath(dir);
  const QFileInfo top(path);
  if (isLink(top)) {
    // rm -rf on a link removes the link.
    return QFile::remove(path) || QDir().rmdir(path);
  }
  if (!top.isDir()) {
    return false;
  }
  bool ok = true;
  const QFileInfoList entries =
      QDir(path).entryInfoList(QDir::Dirs | QDir::Files | QDir::Hidden |
                                   QDir::System | QDir::NoDotAndDotDot,
                               QDir::Name);
  for (const QFileInfo &entry : entries) {
    const bool removed = entry.isDir() && !isLink(entry)
                             ? removeTree(entry.filePath())
                             : removeEntry(entry);
    ok = removed && ok;
  }
  return ok && QDir().rmdir(path);
}
