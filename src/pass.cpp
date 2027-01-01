// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include "pass.h"
#include "gpgkeystate.h"
#include "util.h"
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTemporaryDir>
#include <QTextStream>
#include <algorithm>
#include <utility>
#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

#ifdef QT_DEBUG
#include "debughelper.h"
#endif

using Enums::GIT_INIT;
using Enums::GIT_PULL;
using Enums::GIT_PUSH;
using Enums::GPG_GENKEYS;
using Enums::PASS_COPY;
using Enums::PASS_GREP;
using Enums::PASS_INIT;
using Enums::PASS_INSERT;
using Enums::PASS_MOVE;
using Enums::PASS_OTP_GENERATE;
using Enums::PASS_REMOVE;
using Enums::PASS_SHOW;

namespace {
/**
 * @brief Returns a non-empty charset value, using a fallback when needed.
 * @param input Preferred charset value.
 * @param fallback Charset to use when @p input is empty.
 * @return @p input if it is not empty; otherwise @p fallback.
 */
auto fallbackCharset(const QString &input, const QString &fallback) -> QString {
  return input.isEmpty() ? fallback : input;
}

/**
 * @brief Resolve the effective password character set from configuration.
 *
 * Uses the selected charset index from @p passConfig when it is within range;
 * otherwise falls back to the ALLCHARS entry. If the resolved charset string
 * is empty, falls back again to the ALLCHARS value.
 *
 * @param passConfig Password generation configuration.
 * @return Non-empty charset string to use for password generation.
 */
auto effectiveCharset(const PasswordConfiguration &passConfig) -> QString {
  int sel = passConfig.selected;
  if (sel < 0 || sel >= PasswordConfiguration::CHARSETS_COUNT)
    sel = PasswordConfiguration::ALLCHARS;
  return fallbackCharset(
      passConfig.Characters[sel],
      passConfig.Characters[PasswordConfiguration::ALLCHARS]);
}
} // namespace

/**
 * @brief Pass::Pass wrapper for using either pass or the pass imitation
 */
Pass::Pass() : env(QProcessEnvironment::systemEnvironment()) {
  connect(&exec,
          static_cast<void (Executor::*)(int, int, const QString &,
                                         const QString &)>(&Executor::finished),
          this, &Pass::finished);
  connect(&exec, &Executor::error, this, &Pass::finished);

  connect(&exec, &Executor::starting, this, &Pass::startingExecuteWrapper);
  // Merge our vars into WSLENV rather than blindly appending a duplicate
  // entry. WSLENV flags: /p translates the path, /u forwards from Windows
  // into WSL only; /w would be the other direction, from WSL out, and leaves
  // pass inside WSL without the value. Everything updateEnv() sets for pass
  // has to cross, the signing key above all: without it pass does not check
  // the .gpg-id signature.
  const QStringList wslenvVars = {
      QStringLiteral("PASSWORD_STORE_DIR/p"),
      QStringLiteral("PASSWORD_STORE_SIGNING_KEY/u"),
      QStringLiteral("PASSWORD_STORE_GENERATED_LENGTH/u"),
      QStringLiteral("PASSWORD_STORE_CHARACTER_SET/u"),
      QStringLiteral("PASSWORD_STORE_GPG_OPTS/u")};
  const QString existing = env.value(QStringLiteral("WSLENV"));
  if (existing.isEmpty()) {
    env.insert(QStringLiteral("WSLENV"), wslenvVars.join(':'));
  } else {
    QStringList parts = existing.split(':', Qt::SkipEmptyParts);
    for (const QString &v : wslenvVars) {
      if (!parts.contains(v))
        parts.append(v);
    }
    env.insert(QStringLiteral("WSLENV"), parts.join(':'));
  }
}

/**
 * @brief Executes a wrapper command.
 * @param id Process ID
 * @param app Application to execute
 * @param args Arguments
 * @param readStdout Whether to read stdout
 * @param readStderr Whether to read stderr
 */
void Pass::executeWrapper(PROCESS id, const QString &app,
                          const QStringList &args, bool readStdout,
                          bool readStderr) {
  executeWrapper(id, app, args, QString(), readStdout, readStderr);
}

void Pass::executeWrapper(PROCESS id, const QString &app,
                          const QStringList &args, QString input,
                          bool readStdout, bool readStderr) {
  beforeExecute(id);
#ifdef QT_DEBUG
  dbg() << app << args;
#endif
  exec.execute(id, m_settings.passStore, app, args, std::move(input),
               readStdout, readStderr);
}

void Pass::beforeExecute(PROCESS /*id*/) {}

/**
 * @brief Initializes the pass wrapper with a settings snapshot.
 * @param settings Application settings to use for this backend lifetime.
 */
void Pass::init(const AppSettings &settings) {
  m_settings = settings;
  // A key exported for pass counts when none is set here: pass checks the
  // list against it, and so do QtPass's own checks. Dropping it turned every
  // check off.
  m_settings.passSigningKey = signingKeyOrExported(m_settings.passSigningKey);
#ifdef __APPLE__
  // If it exists, prepend gpgtools to PATH
  if (QFile(QStringLiteral("/usr/local/MacGPG2/bin")).exists())
    env.insert(QStringLiteral("PATH"),
               QStringLiteral("/usr/local/MacGPG2/bin:") +
                   env.value(QStringLiteral("PATH")));
  // Add missing /usr/local/bin (exact component match, no leading colon)
  const QString currentPath = env.value(QStringLiteral("PATH"));
  if (!currentPath.split(':', Qt::SkipEmptyParts)
           .contains(QStringLiteral("/usr/local/bin"))) {
    env.insert(QStringLiteral("PATH"),
               currentPath.isEmpty()
                   ? QStringLiteral("/usr/local/bin")
                   : QStringLiteral("/usr/local/bin:") + currentPath);
  }
#endif

  // GNUPGHOME: the configured gpgHome wins over the inherited environment,
  // but only when it exists. A gpgHome that is gone (the 1.7.0 test suite
  // left its temporary keyring path in the live QtPass.conf, #1711) would
  // make every gpg call fail with "No secret key"; fall back to whatever the
  // environment says and tell the user. Clearing the setting at runtime
  // restores the inherited value as well instead of keeping the old path.
  const QString inheritedHome = QProcessEnvironment::systemEnvironment().value(
      QStringLiteral("GNUPGHOME"));
  const auto useInheritedHome = [this, &inheritedHome]() {
    if (inheritedHome.isEmpty()) {
      env.remove(QStringLiteral("GNUPGHOME"));
    } else {
      env.insert(QStringLiteral("GNUPGHOME"), inheritedHome);
    }
  };
  if (m_settings.gpgHome.isEmpty()) {
    useInheritedHome();
  } else {
    QDir absHome(m_settings.gpgHome);
    absHome.makeAbsolute();
    if (absHome.exists()) {
      env.insert(QStringLiteral("GNUPGHOME"), absHome.path());
    } else {
      if (inheritedHome.isEmpty()) {
        qWarning() << "gpgHome" << absHome.path()
                   << "does not exist; using the default GnuPG home";
        emit statusMsg(tr("Configured GPG home %1 does not exist, using the "
                          "default keyring")
                           .arg(absHome.path()),
                       5000);
      } else {
        qWarning() << "gpgHome" << absHome.path()
                   << "does not exist; using GNUPGHOME" << inheritedHome
                   << "from the environment";
        emit statusMsg(tr("Configured GPG home %1 does not exist, using "
                          "GNUPGHOME %2 from the environment")
                           .arg(absHome.path(), inheritedHome),
                       5000);
      }
      useInheritedHome();
    }
  }
}

/**
 * @brief Pass::Generate use either pwgen or internal password
 * generator
 * @param length of the desired password
 * @param charset to use for generation
 * @return the password
 */
auto Pass::generatePassword(unsigned int length, const QString &charset)
    -> QString {
  if (length == 0) {
    emit critical(tr("Invalid password length"),
                  tr("Can't generate password with zero length."));
    return {};
  }
  QString passwd;
  if (m_settings.usePwgen) {
    // --secure goes first as it overrides --no-* otherwise
    QStringList args;
    args.append("-1");
    if (!m_settings.lessRandom) {
      args.append("--secure");
    }
    args.append(m_settings.avoidCapitals ? "--no-capitalize" : "--capitalize");
    args.append(m_settings.avoidNumbers ? "--no-numerals" : "--numerals");
    if (m_settings.useSymbols) {
      args.append("--symbols");
    }
    args.append(QString::number(length));
    // executeBlocking returns 0 on success, non-zero on failure
    if (Executor::executeBlocking(m_settings.pwgenExecutable, args, &passwd) ==
        0) {
      static const QRegularExpression literalNewLines{"[\\n\\r]"};
      passwd.remove(literalNewLines);
      if (passwd.isEmpty()) {
        // Exit 0 and nothing on stdout (a wrapper script, a pwgen that
        // rejects the length quietly): as silent as a failed start was.
        emit critical(
            tr("Password generation failed"),
            tr("pwgen (\"%1\") gave no password. Check the pwgen program "
               "in the settings, or turn \"Use pwgen\" off.")
                .arg(m_settings.pwgenExecutable));
      }
    } else {
      passwd.clear();
#ifdef QT_DEBUG
      qDebug() << __FILE__ << ":" << __LINE__ << "\t"
               << "pwgen fail";
#endif
      // Report it, as the other generation failures do: otherwise Generate
      // does nothing silently and OK then saves an empty (or, on Edit, the
      // old) password.
      emit critical(
          tr("Password generation failed"),
          tr("Could not run pwgen (\"%1\"). Check the pwgen program in the "
             "settings, or turn \"Use pwgen\" off.")
              .arg(m_settings.pwgenExecutable));
    }
  } else {
    // Validate charset - if CUSTOM is selected but chars are empty,
    // fall back to ALLCHARS to prevent weak passwords (issue #780)
    const QString cs = fallbackCharset(
        charset, m_settings.passwordConfiguration
                     .Characters[PasswordConfiguration::ALLCHARS]);
    if (cs.length() > 0) {
      passwd = generateRandomPassword(cs, length);
    } else {
      emit critical(
          tr("No characters chosen"),
          tr("Can't generate password, there are no characters to choose from "
             "set in the configuration!"));
    }
  }
  return passwd;
}

/**
 * @brief Pass::gpgSupportsEd25519 check if GPG supports ed25519 (ECC)
 * GPG 2.1+ supports ed25519 which is much faster for key generation
 * @return true if ed25519 is supported
 */
bool Pass::gpgSupportsEd25519(const QString &gpgExecutable) {
  const QString exe =
      gpgExecutable.isEmpty() ? QStringLiteral("gpg") : gpgExecutable;
  QString out, err;
  if (Executor::executeBlocking(exe, {"--version"}, &out, &err) != 0) {
    return false;
  }
  QRegularExpression versionRegex(R"(gpg \(GnuPG\) (\d+)\.(\d+))");
  QRegularExpressionMatch match = versionRegex.match(out);
  if (!match.hasMatch()) {
    return false;
  }
  int major = match.captured(1).toInt();
  int minor = match.captured(2).toInt();
  return major > 2 || (major == 2 && minor >= 1);
}

/**
 * @brief Pass::getDefaultKeyTemplate return default key generation template
 * Uses ed25519 if supported, otherwise falls back to RSA
 * @return GPG batch template string
 */
QString Pass::getDefaultKeyTemplate(const QString &gpgExecutable) {
  if (gpgSupportsEd25519(gpgExecutable)) {
    return QStringLiteral("%echo Generating a default key\n"
                          "Key-Type: EdDSA\n"
                          "Key-Curve: Ed25519\n"
                          "Subkey-Type: ECDH\n"
                          "Subkey-Curve: Curve25519\n"
                          "Name-Real: \n"
                          "Name-Comment: QtPass\n"
                          "Name-Email: \n"
                          "Expire-Date: 0\n"
                          "%no-protection\n"
                          "%commit\n"
                          "%echo done");
  }
  return QStringLiteral("%echo Generating a default key\n"
                        "Key-Type: RSA\n"
                        "Subkey-Type: RSA\n"
                        "Name-Real: \n"
                        "Name-Comment: QtPass\n"
                        "Name-Email: \n"
                        "Expire-Date: 0\n"
                        "%no-protection\n"
                        "%commit\n"
                        "%echo done");
}

namespace {
/**
 * @brief Resolve a candidate gpgconf path from the trailing WSL path segment.
 *
 * Takes the directory portion of @p lastPart (separated by '/' or '\\') and
 * appends "gpgconf"; if no separator is present, returns the bare executable
 * name "gpgconf".
 *
 * @param lastPart Path fragment that may contain a directory and executable.
 * @return Full path ending in "gpgconf", or "gpgconf" as a fallback.
 */
auto resolveWslGpgconfPath(const QString &lastPart) -> QString {
  qsizetype lastSep = lastPart.lastIndexOf('/');
  if (lastSep < 0) {
    lastSep = lastPart.lastIndexOf('\\');
  }
  if (lastSep >= 0) {
    return lastPart.left(lastSep + 1) + "gpgconf";
  }
  return QStringLiteral("gpgconf");
}

/**
 * @brief Finds the path to the gpgconf executable in the same directory as the
 * given GPG path.
 * @example
 * QString result = findGpgconfInGpgDir(gpgPath);
 * std::cout << result.toStdString() << std::endl; // Expected output: path to
 * gpgconf or empty string
 *
 * @param gpgPath - Absolute path to a GPG executable or related file used to
 * locate gpgconf.
 * @return QString - The full path to gpgconf if found and executable; otherwise
 * an empty QString.
 */
QString findGpgconfInGpgDir(const QString &gpgPath) {
  QFileInfo gpgInfo(gpgPath);
  if (!gpgInfo.isAbsolute()) {
    return {};
  }

  QDir dir(gpgInfo.absolutePath());

#ifdef Q_OS_WIN
  QFileInfo candidateExe(dir.filePath("gpgconf.exe"));
  if (candidateExe.isExecutable()) {
    return candidateExe.filePath();
  }
#endif

  QFileInfo candidate(dir.filePath("gpgconf"));
  if (candidate.isExecutable()) {
    return candidate.filePath();
  }
  return {};
}

// Compatibility shim for Qt < 5.15 where QProcess::splitCommand is not
// available. Keep this fallback while supporting pre-5.15 builds; remove once
// the project's minimum supported Qt version is raised to 5.15 or newer.
#if QT_VERSION < QT_VERSION_CHECK(5, 15, 0)
/**
 * @brief Splits a command string into arguments while respecting quotes and
 * escape characters.
 * @example
 * QStringList result = splitCommandCompat("cmd \"arg one\" 'arg two'
 * escaped\\ space");
 * // Expected output: ["cmd", "arg one", "arg two", "escaped space"]
 *
 * @param command - The input command string to split into individual arguments.
 * @return QStringList - A list of parsed command arguments.
 */
QStringList splitCommandCompat(const QString &command) {
  QStringList result;
  QString current;
  bool inSingleQuote = false;
  bool inDoubleQuote = false;
  bool escaping = false;
  for (QChar ch : command) {
    if (escaping) {
      current.append(ch);
      escaping = false;
      continue;
    }
    if (ch == '\\') {
      escaping = true;
      continue;
    }
    if (ch == '\'' && !inDoubleQuote) {
      inSingleQuote = !inSingleQuote;
      continue;
    }
    if (ch == '"' && !inSingleQuote) {
      inDoubleQuote = !inDoubleQuote;
      continue;
    }
    if (ch.isSpace() && !inSingleQuote && !inDoubleQuote) {
      if (!current.isEmpty()) {
        result.append(current);
        current.clear();
      }
      continue;
    }
    current.append(ch);
  }
  if (escaping) {
    current.append('\\');
  }
  if (!current.isEmpty()) {
    result.append(current);
  }
  return result;
}
#endif

} // namespace

/**
 * @brief Resolves the appropriate gpgconf command from a given GPG executable
 * path or command string.
 * @example
 * ResolvedGpgconfCommand result = Pass::resolveGpgconfCommand("wsl.exe
 * /usr/bin/gpg"); std::cout << result.first.toStdString() << std::endl; //
 * Expected output sample
 *
 * @param const QString &gpgPath - Path or command string pointing to the GPG
 * executable.
 * @return ResolvedGpgconfCommand - A pair containing the resolved gpgconf
 * command and its arguments.
 */
auto Pass::resolveGpgconfCommand(const QString &gpgPath)
    -> ResolvedGpgconfCommand {
  if (gpgPath.trimmed().isEmpty()) {
    return {"gpgconf", {}};
  }

#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
  QStringList parts = QProcess::splitCommand(gpgPath);
#else
  QStringList parts = splitCommandCompat(gpgPath);
#endif

  if (parts.isEmpty()) {
    return {"gpgconf", {}};
  }

  const QString first = parts.first();
  if (first.compare("wsl", Qt::CaseInsensitive) == 0 ||
      first.compare("wsl.exe", Qt::CaseInsensitive) == 0) {
    if (parts.size() >= 2 && parts.at(1).startsWith("sh")) {
      return {"gpgconf", {}};
    }
    if (parts.size() >= 2 &&
        QFileInfo(parts.last()).fileName().startsWith("gpg")) {
      QString wslGpgconf = resolveWslGpgconfPath(parts.last());
      parts.removeLast();
      // Run gpgconf directly rather than through the distribution's default
      // shell, which would word-split and expand the arguments. Keep any
      // --exec/-e the user already put in the command.
      if (!parts.contains("--exec") && !parts.contains("-e")) {
        parts.append("--exec");
      }
      parts.append(wslGpgconf);
      return {parts.first(), parts.mid(1)};
    }
    return {"gpgconf", {}};
  }

  if (!first.contains('/') && !first.contains('\\')) {
    return {"gpgconf", {}};
  }

  QString gpgconfPath = findGpgconfInGpgDir(first);
  if (!gpgconfPath.isEmpty()) {
    return {gpgconfPath, {}};
  }

  return {"gpgconf", {}};
}

/**
 * @brief Pass::GenerateGPGKeys internal gpg keypair generator . .
 * @param batch GnuPG style configuration string
 */
void Pass::GenerateGPGKeys(QString batch) {
  const QString gpgPath = m_settings.gpgExecutable;
  if (gpgPath.isEmpty()) {
    // No gpg configured: executeWrapper would hand an empty executable to the
    // Executor, which silently drops it (see Executor::execute), leaving the
    // keygen dialog spinning with no feedback. Surface the misconfiguration
    // instead. Deferred via a queued call so we do not re-enter
    // KeygenDialog::done(), which drives key generation synchronously.
    QMetaObject::invokeMethod(
        this,
        [this]() {
          emit processErrorExit(1, tr("No GPG executable configured"));
        },
        Qt::QueuedConnection);
    return;
  }

  // Kill any stale GPG agents that might be holding locks on the key database.
  // This helps avoid "database locked" timeouts during key generation.
  ResolvedGpgconfCommand resolvedGpgconf = resolveGpgconfCommand(gpgPath);
  QStringList killArgs = resolvedGpgconf.arguments;
  killArgs << "--kill";
  killArgs << "gpg-agent";
  // Use same environment as key generation to target correct gpg-agent
  if (Executor::executeBlocking(env, resolvedGpgconf.program, killArgs) != 0) {
    qWarning() << "Failed to kill gpg-agent";
  }

  executeWrapper(GPG_GENKEYS, gpgPath, {"--gen-key", "--no-tty", "--batch"},
                 std::move(batch), true, true);
}

namespace {
/**
 * @brief The key ID or fingerprint @p line names, as gpg reads it: 8, 16,
 *        40 or 64 hex digits, with an optional 0x and trailing "!", or a
 *        fingerprint grouped with spaces as `gpg --fingerprint` prints it.
 * @param line A recipient line.
 * @return The digits in upper case, without 0x, "!" or spaces; empty for
 *         any other line.
 */
auto keyOfLine(const QString &line) -> QString {
  QString key = line.trimmed();
  if (key.endsWith(QLatin1Char('!'))) {
    key.chop(1);
  }
  if (key.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) {
    key.remove(0, 2);
  }
  static const QRegularExpression grouped(
      QStringLiteral("^[0-9A-Fa-f]{4}(?:\\s+[0-9A-Fa-f]{4})+$"));
  if (grouped.match(key).hasMatch()) {
    static const QRegularExpression space(QStringLiteral("\\s"));
    key.remove(space);
    if (key.size() != 40 && key.size() != 64) {
      return {};
    }
  }
  static const QRegularExpression hex(QStringLiteral(
      "^(?:[0-9A-Fa-f]{8}|[0-9A-Fa-f]{16}|[0-9A-Fa-f]{40}|[0-9A-Fa-f]{64})$"));
  return hex.match(key).hasMatch() ? key.toUpper() : QString();
}

/**
 * @brief One key block of a colon listing: its primary fingerprint and
 *        name, and the key IDs and fingerprints of the key and its subkeys.
 */
struct KeyBlock {
  QString primary;    ///< Primary fingerprint, upper case.
  QString name;       ///< First user ID.
  QStringList keyIds; ///< Key IDs of the key and its subkeys.
  QStringList fprs;   ///< Fingerprints of the key and its subkeys.
};

/**
 * @brief Split a `--with-colons --with-fingerprint
 *        --with-subkey-fingerprint` listing into key blocks, once.
 * @param listing The listing.
 * @return The blocks, in listing order.
 */
auto keyBlocks(const QString &listing) -> QList<KeyBlock> {
  QList<KeyBlock> blocks;
  bool expectPrimary = false;
  for (const QString &line :
       listing.split(Util::newLinesRegex(), Qt::SkipEmptyParts)) {
    const QStringList f = line.split(QLatin1Char(':'));
    const QString type = f.value(0);
    if (type == QLatin1String("pub")) {
      blocks.append(KeyBlock{});
      blocks.last().keyIds << f.value(4).toUpper();
      expectPrimary = true;
    } else if (blocks.isEmpty()) {
      continue;
    } else if (type == QLatin1String("sub")) {
      blocks.last().keyIds << f.value(4).toUpper();
      expectPrimary = false;
    } else if (type == QLatin1String("fpr")) {
      const QString fpr = f.value(9).toUpper();
      blocks.last().fprs << fpr;
      if (expectPrimary) {
        blocks.last().primary = fpr;
        expectPrimary = false;
      }
    } else if (type == QLatin1String("uid") && blocks.last().name.isEmpty()) {
      blocks.last().name = Pass::plainUserId(f.value(9));
    }
  }
  return blocks;
}

/**
 * @brief How a holder is named: its first user ID and key ID (a v4
 *        fingerprint's tail, a v5/v6 one's head).
 * @param block The holder.
 * @return The name.
 */
auto holderName(const KeyBlock &block) -> QString {
  const QString id = block.primary.size() == 64 ? block.primary.left(16)
                                                : block.primary.right(16);
  return block.name.isEmpty() ? id
                              : QStringLiteral("%1 (%2)").arg(block.name, id);
}
} // namespace

auto Pass::fullKeyListing(QString *listing, bool inStoreEnvironment) -> int {
  const QStringList args{QStringLiteral("--batch"),
                         QStringLiteral("--no-tty"),
                         QStringLiteral("--with-colons"),
                         QStringLiteral("--with-fingerprint"),
                         QStringLiteral("--with-subkey-fingerprint"),
                         QStringLiteral("--list-keys")};
  return inStoreEnvironment
             ? Executor::executeBlocking(env, m_settings.gpgExecutable, args,
                                         listing)
             : Executor::executeBlocking(m_settings.gpgExecutable, args,
                                         listing);
}

auto Pass::refuseKeyLinesHeldTwice(const QStringList &lines,
                                   bool inStoreEnvironment) -> bool {
  const KeyLineCheck check = keyLinesHeldTwice(lines, inStoreEnvironment);
  if (check.listed && check.held.isEmpty()) {
    return false;
  }
  emit critical(check.listed ? tr("A recipient key is held twice")
                             : tr("Cannot check the recipient keys"),
                describeKeyLinesHeldTwice(check));
  return true;
}

auto Pass::enabledKeyLines(const QList<UserInfo> &users) -> QStringList {
  QStringList lines;
  for (const UserInfo &user : users) {
    if (user.enabled) {
      lines << user.key_id;
    }
  }
  return lines;
}

auto Pass::keyLinesHeldTwice(const QStringList &lines, bool inStoreEnvironment)
    -> KeyLineCheck {
  if (std::none_of(lines.cbegin(), lines.cend(), [](const QString &line) {
        return !keyOfLine(line).isEmpty();
      })) {
    return {};
  }
  QString listing;
  const int rc = fullKeyListing(&listing, inStoreEnvironment);
  // A gpg that does not start encrypts to nobody either: the operation
  // fails on its own, as it did before this check. One that starts but
  // cannot list its keyring is not trusted to resolve a key line.
  if (rc == -1) {
    return {};
  }
  KeyLineCheck check;
  if (rc != 0) {
    check.listed = false;
    return check;
  }
  check.held = keyLinesHeldTwiceIn(lines, listing);
  return check;
}

auto Pass::keyLinesHeldTwiceIn(const QStringList &lines, const QString &listing)
    -> QHash<QString, QStringList> {
  // The listing split once, each line looked up in it. A line with "!" is
  // judged the same: gpg then takes exactly the key named, so it cannot be
  // redirected to the other block's own subkey, but naming a key two blocks
  // hold is refused all the same, which is only stricter.
  const QList<KeyBlock> blocks = keyBlocks(listing);
  QHash<QString, QStringList> held;
  for (const QString &line : lines) {
    const QString key = keyOfLine(line);
    if (key.isEmpty()) {
      continue;
    }
    const bool isId = key.size() == 8 || key.size() == 16;
    QStringList named;
    for (const KeyBlock &block : blocks) {
      const bool holds =
          isId ? std::any_of(
                     block.keyIds.cbegin(), block.keyIds.cend(),
                     [&key](const QString &id) { return id.endsWith(key); })
               : block.fprs.contains(key);
      if (holds) {
        named << holderName(block);
      }
    }
    if (named.size() > 1) {
      held.insert(line, named);
    }
  }
  return held;
}

auto Pass::describeKeyLinesHeldTwice(const KeyLineCheck &check) -> QString {
  const QHash<QString, QStringList> *held = &check.held;
  if (!check.listed) {
    return tr("gpg could not list the keyring, so QtPass cannot tell whether "
              "each key ID and fingerprint in the recipient list names one "
              "key. Nothing was encrypted.");
  }
  QStringList lines = held->keys();
  lines.sort();
  QStringList parts;
  for (const QString &line : std::as_const(lines)) {
    parts << tr("%1 is held by more than one key: %2")
                 .arg(line, held->value(line).join(QStringLiteral(", ")));
  }
  return parts.join(QStringLiteral("\n")) + QStringLiteral("\n\n") +
         tr("gpg may encrypt to any of them, so nothing is encrypted to this "
            "list. A key that holds someone else's key as a subkey was "
            "made to do so: look at it, and delete it if you did not expect "
            "it.");
}

/**
 * @brief Pass::listKeys list users
 * @param keystrings
 * @param secret list private keys
 * @return QList<UserInfo> users
 */
auto Pass::listKeys(QStringList keystrings, bool secret) -> QList<UserInfo> {
  QStringList args = {"--no-tty", "--with-colons", "--with-fingerprint"};
  args.append(secret ? "--list-secret-keys" : "--list-keys");

  bool wholeKeyring = true;
  for (const QString &keystring : std::as_const(keystrings)) {
    if (!keystring.isEmpty()) {
      args.append(keystring);
      wholeKeyring = false;
    }
  }
  QString p_out;
  const int rc =
      Executor::executeBlocking(m_settings.gpgExecutable, args, &p_out);
  // Exit 2 is gpg's "an error occurred", also after a complete listing of
  // the keyring in which one key could not be handled: that key must not
  // hide all the others. With a search, exit 2 says a pattern found no key
  // or could not be read, and callers rely on getting nothing then.
  if (rc != 0 && !(wholeKeyring && rc == 2)) {
    return {};
  }
  return parseGpgColonOutput(p_out, secret);
}

/**
 * @brief Pass::listKeys list users
 * @param keystring
 * @param secret list private keys
 * @return QList<UserInfo> users
 */
auto Pass::listKeys(const QString &keystring, bool secret) -> QList<UserInfo> {
  return listKeys(QStringList(keystring), secret);
}

/**
 * @brief Maps GPG stderr (which may include --status-fd 2 tokens) to a
 * user-friendly encryption error string.
 *
 * Checked in order: machine-readable [GNUPG:] status tokens first (locale-
 * independent), then case-insensitive substring fallbacks for GPG builds that
 * don't emit status tokens.
 *
 * @param err Raw stderr from GPG
 * @return Translated human-readable error, or empty string if not recognised
 */
namespace {

/**
 * @brief Checks if @p str contains any of the @p patterns (case-sensitive).
 * @param str String to search in.
 * @param patterns Patterns to search for.
 * @return true if any pattern is found, false otherwise.
 */
auto containsAny(const QString &str, const QStringList &patterns) -> bool {
  for (const QString &p : patterns) {
    if (str.contains(p)) {
      return true;
    }
  }
  return false;
}

/**
 * @brief Checks if str contains any of the patterns (case-insensitive).
 * @param str String to search in (will be lowercased once).
 * @param patterns List of patterns to search for (must be lowercase; caller
 * should convert patterns to lowercase before calling).
 * @return true if any pattern is found.
 */
auto containsAnyCaseInsensitive(const QString &str, const QStringList &patterns)
    -> bool {
  const QString lower = str.toLower();
  for (const QString &p : patterns) {
    if (lower.contains(p)) {
      return true;
    }
  }
  return false;
}

} // namespace

auto gpgErrorMessage(const QString &err) -> QString {
  // Machine-readable status tokens added by --status-fd 2
  if (containsAny(err, {QStringLiteral("[GNUPG:] KEYEXPIRED"),
                        QStringLiteral("[GNUPG:] INV_RECP 5 ")}))
    return QCoreApplication::translate(
        "Pass", "Encryption failed: GPG key has expired. Please renew or "
                "replace it.");
  if (containsAny(err, {QStringLiteral("[GNUPG:] KEYREVOKED"),
                        QStringLiteral("[GNUPG:] INV_RECP 4 ")}))
    return QCoreApplication::translate(
        "Pass", "Encryption failed: GPG key has been revoked.");
  if (containsAny(err, {QStringLiteral("[GNUPG:] NO_PUBKEY"),
                        QStringLiteral("[GNUPG:] INV_RECP")}))
    return QCoreApplication::translate(
        "Pass", "Encryption failed: recipient GPG key not found or invalid. "
                "Check that the key ID in .gpg-id is correct and imported.");
  if (err.contains(QStringLiteral("[GNUPG:] FAILURE")))
    return QCoreApplication::translate(
        "Pass", "Encryption failed. Check that your GPG key is valid.");

  // Locale-dependent fallbacks
  if (containsAnyCaseInsensitive(err, {QLatin1String("key has expired"),
                                       QLatin1String("key expired")}))
    return QCoreApplication::translate(
        "Pass", "Encryption failed: GPG key has expired. Please renew or "
                "replace it.");
  if (containsAnyCaseInsensitive(err, {QLatin1String("key has been revoked"),
                                       QLatin1String("revoked")}))
    return QCoreApplication::translate(
        "Pass", "Encryption failed: GPG key has been revoked.");
  if (containsAnyCaseInsensitive(err, {QLatin1String("no public key"),
                                       QLatin1String("unusable public key"),
                                       QLatin1String("no secret key")}))
    return QCoreApplication::translate(
        "Pass", "Encryption failed: recipient GPG key not found or invalid. "
                "Check that the key ID in .gpg-id is correct and imported.");
  if (containsAnyCaseInsensitive(err, {QLatin1String("encryption failed")}))
    return QCoreApplication::translate(
        "Pass", "Encryption failed. Check that your GPG key is valid.");

  return {};
}

namespace {
/**
 * @brief Determine whether a line from `pass grep` output is an entry header.
 *
 * Detects the ANSI blue escape (\x1B[94m) emitted by `pass grep`; as a
 * plain-text fallback, treats a non-indented line ending in ':' as a header.
 *
 * @param rawLine Original unmodified output line (with any ANSI codes).
 * @param trimmedLine The line after surrounding whitespace has been stripped.
 * @return true if the line is an entry header; otherwise false.
 */
auto isGrepHeaderLine(const QString &rawLine, const QString &trimmedLine)
    -> bool {
  return rawLine.startsWith(QStringLiteral("\x1B[94m")) ||
         (!rawLine.startsWith(' ') && !rawLine.startsWith('\t') &&
          trimmedLine.endsWith(':'));
}
} // namespace

/**
 * @brief Parses 'pass grep' raw output into (entry, matches) pairs.
 *
 * pass grep emits ANSI blue color (\x1B[94m) at the start of each entry
 * header line. This is checked before stripping ANSI so headers are detected
 * reliably regardless of locale.
 */
auto parseGrepOutput(const QString &rawOut)
    -> QList<QPair<QString, QStringList>> {
  static const QRegularExpression ansi(
      QStringLiteral(R"(\x1B\[[0-9;]*[a-zA-Z])"));
  QList<QPair<QString, QStringList>> results;
  QString currentEntry;
  QStringList currentMatches;
  for (const QString &rawLine : rawOut.split('\n')) {
    QString line = rawLine;
    line.remove('\r');
    line.remove(ansi);
    line = line.trimmed();
    const bool isHeader = isGrepHeaderLine(rawLine, line);
    if (isHeader) {
      if (!currentEntry.isEmpty() && !currentMatches.isEmpty())
        results.append({currentEntry, currentMatches});
      currentEntry = line.endsWith(':') ? line.chopped(1) : line;
      currentMatches.clear();
    } else if (!currentEntry.isEmpty()) {
      if (!line.isEmpty())
        currentMatches << line;
    }
  }
  if (!currentEntry.isEmpty() && !currentMatches.isEmpty())
    results.append({currentEntry, currentMatches});
  return results;
}

/**
 * @brief Pass::processFinished reemits specific signal based on what process
 * has finished
 * @param id    id of Pass process that was scheduled and finished
 * @param exitCode  return code of a process
 * @param out   output generated by process(if capturing was requested, empty
 *              otherwise)
 * @param err   error output generated by process(if capturing was requested,
 *              or error occurred)
 */
void Pass::finished(int id, int exitCode, const QString &out,
                    const QString &err) {
  auto pid = static_cast<PROCESS>(id);

  if (exitCode != 0) {
    handleProcessError(pid, exitCode, out, err);
    return;
  }

  emitProcessFinishedSignal(pid, out, err);
}

void Pass::handleProcessError(PROCESS pid, int exitCode, const QString &out,
                              const QString &err) {
  Q_UNUSED(out);

  if (pid == PASS_GREP) {
    handleGrepError(exitCode, err);
    return;
  }

  if (pid == PASS_INSERT) {
    const QString friendly = gpgErrorMessage(err);
    const QString why =
        friendly.isEmpty() ? err : formatInsertError(friendly, err);
    emit insertFailed(why, insertWritten());
    emit processErrorExit(exitCode, why);
    return;
  }

  emit processErrorExit(exitCode, err);
}

void Pass::handleGrepError(int exitCode, const QString &err) {
  if (exitCode == 1) {
    emit finishedGrep({});
  } else {
    emit processErrorExit(exitCode, err);
    emit finishedGrep({});
  }
}

auto Pass::formatInsertError(const QString &friendly, const QString &err)
    -> QString {
  QStringList humanLines;
  for (const QString &line : err.split('\n')) {
    QString cleanedLine = line;
    cleanedLine.remove('\r');
    if (!cleanedLine.startsWith(QLatin1String("[GNUPG:]")))
      humanLines.append(cleanedLine);
  }
  const QString humanErr = humanLines.join('\n').trimmed();
  return humanErr.isEmpty() ? friendly : friendly + "\n\n" + humanErr;
}

/**
 * @brief Emit the appropriate finished signal for a completed subprocess.
 *
 * Emits a specific Qt signal corresponding to the given process identifier; for
 * grep results the stdout is parsed into a list of matches before emitting.
 *
 * @param pid The process identifier indicating which finished signal to emit.
 * @param out Standard output produced by the process.
 * @param err Standard error produced by the process.
 */
void Pass::emitProcessFinishedSignal(PROCESS pid, const QString &out,
                                     const QString &err) {
  /**
   * @brief Filter sensitive commands to prevent password leakage.
   *
   * Sensitive commands (PASS_SHOW, etc.) output plaintext passwords or
   * searchable content that should not be exposed to any UI listener.
   *
   * Using a default branch: if new PASS_* values are added, they
   * default to NOT leaking (safe by default). Making this
   * exhaustive would require updating here for every new
   * command and risk silent password leakage if forgotten.
   */
  switch (pid) {
  case PASS_SHOW:
  case PASS_OTP_GENERATE:
  case PASS_GREP:
  case PASS_INSERT:
    break;
  default:
    emit finishedAny(out, err);
    emit finishedAnyWithPid(out, err, pid);
    break;
  }

  switch (pid) {
  case GIT_INIT:
    emit finishedGitInit(out, err);
    break;
  case GIT_PULL:
    emit finishedGitPull(out, err);
    break;
  case GIT_PUSH:
    emit finishedGitPush(out, err);
    break;
  case PASS_SHOW:
    emit finishedShow(out);
    break;
  case PASS_OTP_GENERATE:
    emit finishedOtpGenerate(out);
    break;
  case PASS_INSERT:
    emit finishedInsert(out, err);
    break;
  case PASS_REMOVE:
    emit finishedRemove(out, err);
    break;
  case PASS_INIT:
    emit finishedInit(out, err);
    break;
  case PASS_MOVE:
    emit finishedMove(out, err);
    break;
  case PASS_COPY:
    emit finishedCopy(out, err);
    break;
  case GPG_GENKEYS:
    emit finishedGenerateGPGKeys(out, err);
    break;
  case PASS_GREP:
    emit finishedGrep(parseGrepOutput(out));
    break;
  default:
#ifdef QT_DEBUG
    dbg() << "Unhandled process type" << pid;
#endif
    break;
  }
}

/**
 * @brief Set or remove a single environment variable in the local env list.
 *
 * The provided key must include a trailing '=' (e.g. "FOO="). Existing entries
 * whose text begins with the given key are removed before the new value is
 * applied. If value is non-empty the pair "key+value" is appended; if value is
 * empty the variable is removed.
 *
 * The function asserts if key does not end with '='; if the assertion is not
 * active it will emit a warning and return without modifying env.
 *
 * @param key Environment variable name with trailing '=' (anchors the lookup).
 * @param value Value to set for the variable; an empty string unsets the
 * variable.
 */
void Pass::setEnvVar(const QString &key, const QString &value) {
  const bool hasEq = key.endsWith('=');
  Q_ASSERT_X(hasEq, "Pass::setEnvVar",
             "called with malformed key (missing '=')");
  if (!hasEq) {
    qWarning() << "Pass::setEnvVar called with malformed key (missing '='):"
               << key;
    return;
  }
  const QString varName = key.chopped(1);
  if (value.isEmpty())
    env.remove(varName);
  else
    env.insert(varName, value);
}

/**
 * @brief Update the process environment used for executing external commands.
 *
 * Updates environment entries for PASSWORD_STORE_SIGNING_KEY,
 * PASSWORD_STORE_DIR, PASSWORD_STORE_GENERATED_LENGTH, and
 * PASSWORD_STORE_CHARACTER_SET based on current settings, then applies the
 * environment to the internal executor.
 */
void Pass::updateEnv() {
  setEnvVar(QStringLiteral("PASSWORD_STORE_SIGNING_KEY="),
            m_settings.passSigningKey);
  setEnvVar(QStringLiteral("PASSWORD_STORE_DIR="), m_settings.passStore);

  const PasswordConfiguration &passConfig = m_settings.passwordConfiguration;
  setEnvVar(QStringLiteral("PASSWORD_STORE_GENERATED_LENGTH="),
            QString::number(passConfig.length));

  setEnvVar(QStringLiteral("PASSWORD_STORE_CHARACTER_SET="),
            effectiveCharset(passConfig));

  // pass hands PASSWORD_STORE_GPG_OPTS to every gpg it runs: the user's own
  // options (split as pass's shell splits them: spaces, tabs, newlines),
  // then the output limit ImitatePass passes directly.
  QStringList gpgOpts = QProcessEnvironment::systemEnvironment()
                            .value(QStringLiteral("PASSWORD_STORE_GPG_OPTS"))
                            .split(QRegularExpression(QStringLiteral("\\s+")),
                                   Qt::SkipEmptyParts);
  gpgOpts << maxOutputArgs();
  setEnvVar(QStringLiteral("PASSWORD_STORE_GPG_OPTS="),
            gpgOpts.join(QLatin1Char(' ')));

  // Harden every git QtPass runs, natively and the ones `pass` runs below it,
  // against a repository pushed into the store. With safe.bareRepository set to
  // "explicit", git refuses a folder that is merely laid out as a bare
  // repository, so a config of its own that a co-writer pushed (core.fsmonitor
  // and the like, which git would run as a command) is never read. The value is
  // appended at the next free GIT_CONFIG index so any the user set is kept, and
  // only when it is not already present, so repeated calls do not pile up.
  const int gitConfigCount =
      env.value(QStringLiteral("GIT_CONFIG_COUNT")).toInt();
  bool bareRepoGuarded = false;
  for (int i = 0; i < gitConfigCount; ++i) {
    if (env.value(QStringLiteral("GIT_CONFIG_KEY_%1").arg(i)) ==
        QStringLiteral("safe.bareRepository")) {
      bareRepoGuarded = true;
      break;
    }
  }
  if (!bareRepoGuarded) {
    env.insert(QStringLiteral("GIT_CONFIG_KEY_%1").arg(gitConfigCount),
               QStringLiteral("safe.bareRepository"));
    env.insert(QStringLiteral("GIT_CONFIG_VALUE_%1").arg(gitConfigCount),
               QStringLiteral("explicit"));
    env.insert(QStringLiteral("GIT_CONFIG_COUNT"),
               QString::number(gitConfigCount + 1));
  }

  exec.setEnvironment(env);

  pinStoreGitAttributes();
}

namespace {

/// The flags that keep Git from rewriting a file's bytes.
const QLatin1String kPinFlags(" -text -filter -ident -working-tree-encoding");

/**
 * @brief Whether Git, looking for a repository, would go up from @p dir to
 *        @p parent: not into a folder named in GIT_CEILING_DIRECTORIES, and
 *        not onto another file system (GIT_DISCOVERY_ACROSS_FILESYSTEM is
 *        off by default).
 * @param dir The folder looked in.
 * @param parent The folder above it.
 * @return true when Git goes on to @p parent.
 */
auto gitGoesUp(const QString &dir, const QString &parent) -> bool {
  // Git resolves each entry (links and all) until an empty one, and takes
  // the entries after that as written.
  bool resolve = true;
  for (const QString &ceiling : qEnvironmentVariable("GIT_CEILING_DIRECTORIES")
                                    .split(QDir::listSeparator())) {
    if (ceiling.isEmpty()) {
      resolve = false;
      continue;
    }
    if (!QDir::isAbsolutePath(ceiling)) {
      continue;
    }
    // After an empty entry Git compares the entry as written, less one
    // trailing slash: "/repo/child/.." is not "/repo" there.
    QString path = ceiling;
    if (resolve) {
      // One Git cannot resolve (not there) it leaves out.
      path = QFileInfo(ceiling).canonicalFilePath();
      if (path.isEmpty()) {
        continue;
      }
    } else if (path.size() > 1 && path.endsWith(QLatin1Char('/'))) {
      path.chop(1);
    }
    if (path == QDir::cleanPath(parent)) {
      return false;
    }
  }
#ifdef Q_OS_UNIX
  // A boolean as Git reads one: only a true value lets the search cross.
  const QString across =
      qEnvironmentVariable("GIT_DISCOVERY_ACROSS_FILESYSTEM").toLower();
  bool number = false;
  const qint64 count = across.toLongLong(&number);
  const bool crosses = (number && count != 0) || across == u"true" ||
                       across == u"yes" || across == u"on";
  if (!crosses) {
    struct stat here{};
    struct stat above{};
    if (::stat(QFile::encodeName(dir).constData(), &here) != 0 ||
        ::stat(QFile::encodeName(parent).constData(), &above) != 0 ||
        here.st_dev != above.st_dev) {
      return false;
    }
  }
#else
  Q_UNUSED(dir);
#endif
  return true;
}

/**
 * @brief Most bytes of a `.git` file or a `commondir` QtPass reads: one
 *        line with a path. Git refuses a `.git` file beyond this size too.
 */
constexpr qint64 kMaxGitFileBytes = qint64{1024} * 1024;

/**
 * @brief Most bytes of an `info/attributes` QtPass reads to keep the
 *        user's own lines: a few lines by hand, far below this.
 */
constexpr qint64 kMaxAttributesBytes = qint64{1024} * 1024;

/**
 * @brief Whether @p path names a symbolic link or an NTFS junction.
 * @param path The name; a trailing separator does not make it the target.
 * @return true for a link, one that points nowhere included.
 */
auto nameIsLink(const QString &path) -> bool {
  const QFileInfo info(QDir::cleanPath(path));
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
  return info.isSymLink() || info.isJunction();
#else
  return info.isSymLink();
#endif
}

/**
 * @brief Whether something is under the name @p path: a file, a folder, or
 *        a link, one that points nowhere included.
 * @param path The name.
 * @return true when the name is taken.
 */
auto nameTaken(const QString &path) -> bool {
  return QFileInfo::exists(path) || nameIsLink(path);
}

/**
 * @brief The first line of a file Git wrote, as Git reads it: only the line
 *        ending is dropped, white space in a path is kept.
 * @param bytes The file's contents.
 * @return The line, its bytes decoded as a file name.
 */
auto gitFileLine(const QByteArray &bytes) -> QString {
  const auto end = bytes.indexOf('\n');
  QByteArray line = bytes.left(end < 0 ? bytes.size() : end).left(4095);
  while (line.endsWith('\r')) {
    line.chop(1);
  }
  return QFile::decodeName(line);
}

/**
 * @brief The repository that holds @p store, found the way Git finds it:
 *        a `.git` directory, or a `.git` file (a worktree or submodule),
 *        in the store or, when @p searchUp is set, in a folder above it,
 *        stopping where Git stops (gitGoesUp()).
 * @param store The password store.
 * @param searchUp Whether to look in the folders above the store.
 * @param prefix Set to the store's path inside that repository's work
 *        tree, with '/' separators; empty when the store is its top.
 *
 * A `.git` file and a `commondir` are read as the regular files they are
 * (Util::readBoundedRegularFile()). Everyone who can write a synced store
 * folder can write the `.git` in it: a FIFO as `commondir` kept QtPass
 * from starting, and a link was read wherever it pointed. A `.git` that is
 * neither a folder nor a file (a FIFO, a link that points nowhere) is no
 * `.git` at all, for Git as here: the search goes on above when
 * @p searchUp is set.
 * @return The repository's common directory, where `info/attributes` is
 *         read for every worktree; empty when there is none.
 */
auto storeRepository(const QString &store, bool searchUp, QString *prefix)
    -> QString {
  // Resolved, as git started in the store sees it (its working directory
  // has no links): a linked store root names the repository of its target.
  QString start = QFileInfo(store).canonicalFilePath();
  if (start.isEmpty()) {
    start = QDir::cleanPath(QDir(store).absolutePath());
  }
  QDir dir(start);
  QStringList below;
  for (;;) {
    const QString dotGit = dir.absoluteFilePath(QStringLiteral(".git"));
    const QFileInfo info(dotGit);
    QString gitDir;
    QString common;
    if (info.isDir()) {
      gitDir = dotGit;
    } else if (info.isFile()) {
      // "gitdir: <path>", relative to the folder that holds the file. Read
      // as the regular file it is: Git would follow a link here, and where
      // it leads is not this store's to say. No repository then, and no
      // search above either.
      QByteArray bytes;
      if (!Util::readBoundedRegularFile(dotGit, kMaxGitFileBytes, &bytes)) {
        return {};
      }
      const QString line = gitFileLine(bytes);
      if (line.startsWith(QLatin1String("gitdir: "))) {
        gitDir = dir.absoluteFilePath(line.mid(8));
      }
    }
    if (!gitDir.isEmpty()) {
      // A worktree's own git directory names the shared one in commondir.
      common = gitDir;
      const QString commonDir = gitDir + QStringLiteral("/commondir");
      QByteArray bytes;
      if (Util::readBoundedRegularFile(commonDir, kMaxGitFileBytes, &bytes)) {
        const QString rel = gitFileLine(bytes);
        if (!rel.isEmpty()) {
          common = QDir(gitDir).absoluteFilePath(rel);
        }
      } else if (nameTaken(commonDir)) {
        // Git reads it, through a link too, and takes its attributes from
        // the folder it names. Unread, that folder is unknown: no pin.
        return {};
      }
      common = QDir::cleanPath(common);
      if (!QFileInfo::exists(common + QStringLiteral("/HEAD"))) {
        // A .git folder that is no repository (empty, say) Git passes
        // over and looks further up; a .git file it cannot follow stops it.
        if (!info.isDir()) {
          return {};
        }
        gitDir.clear();
      }
    }
    if (!gitDir.isEmpty()) {
      std::reverse(below.begin(), below.end());
      *prefix = below.join(QLatin1Char('/'));
      return common;
    }
    if (!searchUp) {
      return {};
    }
    const QString here = dir.absolutePath();
    below << dir.dirName();
    if (!dir.cdUp() || !gitGoesUp(here, dir.absolutePath())) {
      return {};
    }
  }
}

/**
 * @brief The `info/attributes` pattern for the files called @p name in the
 *        store at @p prefix: the bare name for a store at the top of its
 *        repository, otherwise anchored to the store's folder, so the pin
 *        touches no other file of a larger repository.
 * @param prefix The store's path in the work tree (see storeRepository()).
 * @param name `*.gpg`, `.gpg-id` or `.gpg-id.sig`.
 * @return The pattern, glob characters in @p prefix escaped, and quoted
 *         as Git reads a quoted pattern when it holds white space.
 */
auto pinPattern(const QString &prefix, const QString &name) -> QString {
  if (prefix.isEmpty()) {
    return name;
  }
  QString pattern(QLatin1Char('/'));
  bool quote = false;
  for (const QChar c : prefix) {
    if (c == u'*' || c == u'?' || c == u'[' || c == u'\\') {
      pattern += QLatin1Char('\\');
    }
    quote = quote || c == u' ' || c == u'\t' || c == u'\n' || c == u'\r' ||
            c == u'"';
    pattern += c;
  }
  pattern += QStringLiteral("/**/") + name;
  if (!quote) {
    return pattern;
  }
  QString quoted(QLatin1Char('"'));
  for (const QChar c : pattern) {
    if (c == u'\n') {
      quoted += QStringLiteral("\\n");
    } else if (c == u'\r') {
      quoted += QStringLiteral("\\r");
    } else if (c == u'\t') {
      quoted += QStringLiteral("\\t");
    } else {
      if (c == u'"' || c == u'\\') {
        quoted += QLatin1Char('\\');
      }
      quoted += c;
    }
  }
  return quoted + QLatin1Char('"');
}

} // namespace

void Pass::pinStoreGitAttributes() {
  if (m_settings.passStore.isEmpty()) {
    return;
  }
  // The repository Git commits the store's files into: the store's own, a
  // worktree's shared one, or a larger repository the store lies in. In the
  // last case the lines are anchored to the store's folder, and only with
  // Git on: a store without a repository of its own, under a dotfiles
  // repository in the home folder, leaves that repository alone.
  QString prefix;
  const QString gitDir =
      storeRepository(m_settings.passStore, m_settings.useGit, &prefix);
  if (gitDir.isEmpty()) {
    return;
  }

  // The marker lets us recognise and refresh our own block without disturbing
  // anything a user put in info/attributes by hand. Disabling text/eol,
  // working-tree-encoding, filter and ident keeps Git from rewriting the
  // bytes gpg produced for these paths. diff is left alone: it only changes
  // what Git shows, and pass's own "*.gpg diff=gpg" gives decrypted diffs.
  // A store inside a larger repository has a marker of its own, so two
  // such stores (two profiles) keep a block each.
  QString marker =
      QStringLiteral("# QtPass: keep encrypted store files byte-for-byte");
  if (!prefix.isEmpty()) {
    // One line, and two folder names never give one marker.
    QString where;
    for (const QChar c : prefix) {
      if (c == u'\\') {
        where += QStringLiteral("\\\\");
      } else if (c == u'\n') {
        where += QStringLiteral("\\n");
      } else if (c == u'\r') {
        where += QStringLiteral("\\r");
      } else {
        where += c;
      }
    }
    marker += QStringLiteral(" in /") + where;
  }
  QString block = marker + QLatin1Char('\n');
  QStringList rules;
  for (const QString &name :
       {QStringLiteral("*.gpg"), QStringLiteral(".gpg-id"),
        QStringLiteral(".gpg-id.sig")}) {
    rules << pinPattern(prefix, name) + kPinFlags;
    block += rules.constLast() + QLatin1Char('\n');
  }

  const QString infoDir = gitDir + QStringLiteral("/info");
  const QString attrPath = infoDir + QStringLiteral("/attributes");

  // info/ and the file are what they are, not what a link under the name
  // points to. Everyone who can write a synced store folder can write the
  // .git in it, and this runs at every start, with Git off too: a linked
  // attributes was read wherever it pointed and written back (a key file
  // copied into the store, or the pin appended to it), a linked info/ got
  // the file created in its target.
  if (nameIsLink(infoDir) ||
      (QFileInfo::exists(infoDir) && !QFileInfo(infoDir).isDir())) {
    return;
  }
  QString existing;
  if (nameTaken(attrPath)) {
    // A regular file of bounded size, read without following a link.
    // Anything else is left alone: writing now would drop the user's own
    // lines in it, or go through the link.
    QByteArray bytes;
    if (!Util::readBoundedRegularFile(attrPath, kMaxAttributesBytes, &bytes)) {
      return;
    }
    existing = QString::fromUtf8(bytes);
    // A file written on Windows in text mode has CR LF line ends.
    existing.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    if (existing.contains(block)) {
      return; // already pinned and unchanged
    }
  }

  if (!QDir().mkpath(infoDir)) {
    return;
  }

  // Keep any lines the user added themselves (outside our block), then append a
  // fresh copy of our block. A previous QtPass block is dropped so an updated
  // set of lines replaces an older one.
  QString preserved;
  if (!existing.isEmpty()) {
    const QStringList lines = existing.split(QLatin1Char('\n'));
    bool inBlock = false;
    for (const QString &line : lines) {
      if (line == marker) {
        inBlock = true;
        continue;
      }
      if (inBlock) {
        // Only the block's own lines: a user's rule after a cut-short
        // block stays.
        if (rules.contains(line)) {
          continue;
        }
        inBlock = false;
      }
      preserved += line + QLatin1Char('\n');
    }
    while (preserved.endsWith(QStringLiteral("\n\n"))) {
      preserved.chop(1);
    }
  }

  // QSaveFile resolves a link under the name and writes what it points
  // to. The read above found a regular file or nothing; a name swapped for
  // a link since then is caught here, except in the instant before the
  // open (main closes that too, with a staged write 1.8 does not have).
  if (nameIsLink(infoDir) || nameIsLink(attrPath)) {
    return;
  }
  QSaveFile out(attrPath);
  if (!out.open(QIODevice::WriteOnly | QIODevice::Text)) {
    return;
  }
  const QByteArray payload = (preserved + block).toUtf8();
  if (out.write(payload) == payload.size()) {
    out.commit();
  }
}

auto Pass::maxOutputArgs() -> QStringList {
  return {QStringLiteral("--max-output"), QString::number(kMaxPlaintextBytes)};
}

/**
 * @brief Pass::refusePendingPull refuse a delete while a pull is in flight.
 */
auto Pass::refusePendingPull() -> bool {
  if (!m_settings.useGit || !exec.hasQueued(GIT_PULL)) {
    return false;
  }
  emit critical(
      tr("Update in progress"),
      tr("The password store is being updated (a Git pull is in progress). "
         "Wait until it has finished, then try again."));
  return true;
}

/**
 * @brief Pass::getGpgIdPath return gpgid file path for some file (folder).
 * @param for_file which file (folder) would you like the gpgid file path for.
 * @return path to the gpgid file.
 */
auto Pass::getGpgIdPath(const QString &for_file, const QString &passStore)
    -> QString {
  QString normalizedStore = QDir::fromNativeSeparators(passStore);
  QString normalizedFile = QDir::fromNativeSeparators(for_file);
  QString fullPath = normalizedFile.startsWith(normalizedStore)
                         ? normalizedFile
                         : normalizedStore + "/" + normalizedFile;
  QDir gpgIdDir(QFileInfo(fullPath).absoluteDir());
  // QDir::cleanPath() always normalises to forward slashes, so use '/'
  // here rather than QDir::separator() (which returns '\\' on Windows).
  QString cleanPassStore = QDir::cleanPath(normalizedStore);
  bool found = false;
  while (gpgIdDir.exists()) {
    QString currentPath = QDir::cleanPath(gpgIdDir.absolutePath());
    const QString prefix =
        cleanPassStore.endsWith('/') ? cleanPassStore : cleanPassStore + "/";
    if (currentPath != cleanPassStore && !currentPath.startsWith(prefix)) {
      break;
    }
    if (QFile(gpgIdDir.absoluteFilePath(".gpg-id")).exists()) {
      found = true;
      break;
    }
    if (!gpgIdDir.cdUp()) {
      break;
    }
  }
  return found ? gpgIdDir.absoluteFilePath(".gpg-id")
               : QDir(normalizedStore).filePath(".gpg-id");
}

auto Pass::passReadsDifferently(const QByteArray &contents) -> QString {
  if (contents.startsWith("\xEF\xBB\xBF")) {
    return tr("it starts with a byte-order mark");
  }
  if (contents.contains('\0')) {
    return tr("it holds a NUL byte");
  }
  if (contents.contains('\r')) {
    return tr("it has Windows line ends (a carriage return)");
  }
  const QString text = QString::fromUtf8(contents);
  if (text.toUtf8() != contents) {
    return tr("it is not valid UTF-8");
  }
  const QStringList lines = text.split(QLatin1Char('\n'));
  for (qsizetype i = 0; i < lines.size(); ++i) {
    const QString &line = lines.at(i);
    const QString recipient = line.left(line.indexOf(QLatin1Char('#')));
    for (const QChar c : recipient) {
      // read strips blanks and tabs; trimmed() strips every space.
      if (c.isSpace() && c != QLatin1Char(' ') && c != QLatin1Char('\t')) {
        return tr("line %1 holds whitespace other than blanks and tabs")
            .arg(i + 1);
      }
    }
    const QString trimmed = recipient.trimmed();
    if (trimmed.startsWith(QLatin1Char('-'))) {
      return tr("line %1 starts with a dash").arg(i + 1);
    }
    // The text after the last line feed: read hands it over but the loop
    // ends without using it.
    if (i == lines.size() - 1 && !trimmed.isEmpty()) {
      return tr("its last line has no line end");
    }
  }
  return {};
}

/**
 * @brief Pass::getRecipientList return list of gpg-id's to encrypt for
 * @param for_file which file (folder) would you like recipients for
 * @return recipients gpg-id contents
 */
auto Pass::getRecipientList(const QString &for_file, const QString &passStore)
    -> QStringList {
  QFile gpgId(getGpgIdPath(for_file, passStore));
  if (!gpgId.open(QIODevice::ReadOnly | QIODevice::Text)) {
    return {};
  }
  QStringList recipients;
  while (!gpgId.atEnd()) {
    QString recipient(gpgId.readLine());
    recipient = recipient.split("#")[0].trimmed();
    if (recipient.isEmpty()) {
      continue;
    }
    if (!Util::isValidKeyId(recipient)) {
      // Never drop a recipient silently: the list is written back verbatim
      // by UsersDialog, so a skipped line disappears from .gpg-id.
      qWarning() << "Skipping unusable recipient in" << gpgId.fileName() << ":"
                 << recipient;
      continue;
    }
    recipients += recipient;
  }
  return recipients;
}

/**
 * @brief Pass::getRecipientString formatted string for use with GPG
 * @param for_file which file (folder) would you like recipients for
 * @param separator formatting separator eg: " -r "
 * @param count
 * @return recipient string
 */
auto Pass::getRecipientString(const QString &for_file, const QString &passStore,
                              const QString &separator, int *count)
    -> QStringList {
  Q_UNUSED(separator)
  QStringList recipients = Pass::getRecipientList(for_file, passStore);
  if (count) {
    *count = static_cast<int>(recipients.size());
  }
  return recipients;
}

/* Copyright (C) 2017 Jason A. Donenfeld <Jason@zx2c4.com>. All Rights Reserved.
 */

/**
 * @brief Generates a random number bounded by the given value.
 * @param bound Upper bound (exclusive)
 * @return Random number in range [0, bound)
 */
auto Pass::boundedRandom(quint32 bound) -> quint32 {
  if (bound < 2) {
    return 0;
  }

  quint32 randval;
  // Rejection-sampling threshold to avoid modulo bias.
  // This follows the well-known "arc4random_uniform"-style approach:
  // reject values in the low range [0, min), where
  //   min = 2^32 % bound
  // so that the remaining range size is an exact multiple of `bound`.
  //
  // In quint32 arithmetic, (1 + ~bound) wraps to (2^32 - bound), therefore
  //   (1 + ~bound) % bound == 2^32 % bound.
  const quint32 rejectionThreshold = (1 + ~bound) % bound;

  do {
    randval = QRandomGenerator::system()->generate();
  } while (randval < rejectionThreshold);

  return randval % bound;
}

/**
 * @brief Generates a random password from the given charset.
 * @param charset Characters to use in the password
 * @param length Desired password length
 * @return Generated password string
 */
auto Pass::generateRandomPassword(const QString &charset, unsigned int length)
    -> QString {
  if (charset.isEmpty() || length == 0U) {
    return {};
  }
  QString out;
  for (unsigned int i = 0; i < length; ++i) {
    out.append(charset.at(static_cast<int>(
        boundedRandom(static_cast<quint32>(charset.length())))));
  }
  return out;
}

auto Pass::translatePathForWsl(const QString &path, const QString &exe) const
    -> QString {
  QString normalizedPath = QDir::cleanPath(path);
  if (!exe.startsWith(QStringLiteral("wsl ")))
    return normalizedPath;
  QString wslPath;
  const int rc = Executor::executeBlocking(
      QStringLiteral("wsl"),
      Executor::wslExecArgs(QStringLiteral("wslpath"), {normalizedPath}),
      &wslPath);
  // Only the line end wslpath prints: white space at the end of the path is
  // the name's own ("team " beside "team", a folder named " "), and trimmed
  // it made git remove or move the neighbour, or the whole store.
  QString translated = wslPath;
  if (translated.endsWith(QLatin1Char('\n'))) {
    translated.chop(1);
  }
  if (translated.endsWith(QLatin1Char('\r'))) {
    translated.chop(1);
  }
  return (rc == 0 && !translated.isEmpty()) ? translated : normalizedPath;
}

auto Pass::recipientIdsOf(const QString &file, bool inStoreEnvironment)
    -> QStringList {
  QString status;
  if (gpgBlocking({QStringLiteral("--batch"), QStringLiteral("--no-tty"),
                   QStringLiteral("--decrypt"), QStringLiteral("--list-only"),
                   QStringLiteral("--max-output"), QStringLiteral("1"),
                   QStringLiteral("--status-fd=1"),
                   QStringLiteral("--keyid-format=long"), QStringLiteral("--"),
                   translatePathForWsl(file, m_settings.gpgExecutable)},
                  &status, inStoreEnvironment) != 0) {
    return {};
  }
  static const QRegularExpression encTo(
      QStringLiteral("^\\[GNUPG:\\] ENC_TO ([0-9A-Fa-f]{16})(?: |$)"));
  QStringList ids;
  for (const QString &line :
       status.split(Util::newLinesRegex(), Qt::SkipEmptyParts)) {
    const QRegularExpressionMatch match = encTo.match(line);
    if (match.hasMatch()) {
      ids << match.captured(1).toUpper();
    }
  }
  return ids;
}

auto Pass::primaryKeysOf(const QSet<QString> &ids,
                         QHash<QString, QString> &primaries,
                         bool inStoreEnvironment,
                         QHash<QString, QString> *names) -> QSet<QString> {
  if (primaries.isEmpty()) {
    QString out;
    if (gpgBlocking({QStringLiteral("--batch"), QStringLiteral("--no-tty"),
                     QStringLiteral("--with-colons"),
                     QStringLiteral("--fixed-list-mode"),
                     QStringLiteral("--with-fingerprint"),
                     QStringLiteral("--list-keys")},
                    &out, inStoreEnvironment) == 0) {
      QString primary;
      QStringList pending;
      bool inPrimary = false;
      for (const QString &line : out.split(Util::newLinesRegex())) {
        const QStringList f = line.split(QLatin1Char(':'));
        const QString type = f.value(0);
        if (type == QLatin1String("pub")) {
          inPrimary = true;
          primary.clear();
          pending = QStringList{f.value(4).toUpper()};
        } else if (type == QLatin1String("sub")) {
          inPrimary = false;
          pending << f.value(4).toUpper();
        } else if (type == QLatin1String("fpr") && inPrimary &&
                   primary.isEmpty()) {
          primary = f.value(9).toUpper();
        } else if (type == QLatin1String("uid") && names != nullptr &&
                   !primary.isEmpty() && !names->contains(primary)) {
          QString uid = f.value(9);
          uid.replace(QLatin1String("\\x3a"), QLatin1String(":"));
          names->insert(primary, uid);
        }
        if (!primary.isEmpty()) {
          for (const QString &id : std::as_const(pending)) {
            primaries.insert(id, primary);
          }
          pending.clear();
        }
      }
    }
  }
  QSet<QString> keys;
  for (const QString &id : ids) {
    keys.insert(primaries.value(id, id));
  }
  return keys;
}

auto Pass::probeKeys(const QStringList &recipients, bool inStoreEnvironment)
    -> QSet<QString> {
  QSet<QString> keys;
  if (recipients.isEmpty()) {
    return keys;
  }
  QTemporaryDir scratch;
  if (!scratch.isValid()) {
    return keys;
  }
  const QString probe = scratch.filePath(QStringLiteral("probe.gpg"));
  // The plaintext comes from a file: a run in the store's environment
  // takes no input.
  const QString plain = scratch.filePath(QStringLiteral("probe"));
  {
    QFile file(plain);
    if (!file.open(QIODevice::WriteOnly) || file.write("probe\n") != 6) {
      return keys;
    }
  }
  // As reencryptSingleFile() encrypts, outside the store; --no-throw-keyids
  // so the probe names its recipients, and no key is fetched for it.
  QStringList args{QStringLiteral("--yes"),
                   QStringLiteral("--batch"),
                   QStringLiteral("-eq"),
                   QStringLiteral("--compress-algo=none"),
                   QStringLiteral("--no-encrypt-to"),
                   QStringLiteral("--no-throw-keyids"),
                   QStringLiteral("--no-auto-key-locate"),
                   QStringLiteral("--output"),
                   translatePathForWsl(probe, m_settings.gpgExecutable)};
  for (const QString &r : recipients) {
    args << QStringLiteral("-r") << recipientArgument(r);
  }
  args << QStringLiteral("--")
       << translatePathForWsl(plain, m_settings.gpgExecutable);
  if (gpgBlocking(args, nullptr, inStoreEnvironment) != 0) {
    return keys;
  }
  for (const QString &id : recipientIdsOf(probe, inStoreEnvironment)) {
    keys.insert(id);
  }
  return keys;
}

auto Pass::gpgBlocking(const QStringList &args, QString *out,
                       bool inStoreEnvironment) -> int {
  return inStoreEnvironment
             ? Executor::executeBlocking(env, m_settings.gpgExecutable, args,
                                         out)
             : Executor::executeBlocking(m_settings.gpgExecutable, args, out);
}

auto Pass::signingKeyOrExported(const QString &passSigningKey) -> QString {
  const QString own = passSigningKey.trimmed();
  if (!own.isEmpty()) {
    return own;
  }
  return QProcessEnvironment::systemEnvironment()
      .value(QStringLiteral("PASSWORD_STORE_SIGNING_KEY"))
      .trimmed();
}

auto Pass::exactRecipientArg(const QString &line) -> QString {
  static const QRegularExpression bareAddress(
      QStringLiteral("^[^=<>@*+#&\\s][^<>@\\s]*@[^<>@\\s]+$"));
  return bareAddress.match(line).hasMatch()
             ? QLatin1Char('<') + line + QLatin1Char('>')
             : line;
}

auto Pass::plainUserId(const QString &uid) -> QString {
  QString name;
  for (const QChar c : uid) {
    // The line and paragraph separators too: they are no control or
    // format character to Unicode, and break the line all the same.
    if (c.category() == QChar::Other_Control ||
        c.category() == QChar::Other_Format ||
        c.category() == QChar::Separator_Line ||
        c.category() == QChar::Separator_Paragraph) {
      continue;
    }
    name += c == QLatin1Char('<')   ? QChar(0x2039)
            : c == QLatin1Char('>') ? QChar(0x203A)
                                    : c;
  }
  return name;
}
