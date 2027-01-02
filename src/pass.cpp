// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements what both backends share: the environment the store's
 * processes run in, the refusals for links and paths outside the store, `.gpg-
 * id` lookup, and Pass::finished(), which routes each finished process to its
 * signal.
 */
#include "pass.h"

#include "entryrecord.h"
#include "gpgidgeneration.h"
#include "gpgidsigner.h"
#include "gpgkeystate.h"
#include "pathvalidator.h"
#include "processinfo.h"
#include "util.h"
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QLocale>
#include <QProcess>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSet>
#include <QTemporaryDir>
#include <QTextStream>
#include <algorithm>
#include <array>
#include <optional>
#include <utility>
#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

#include "qtpasslogging.h"

using Enums::GIT_INIT;
using Enums::GIT_PULL;
using Enums::GIT_PUSH;
using Enums::GPG_GENKEYS;
using Enums::PASS_COPY;
using Enums::PASS_INIT;
using Enums::PASS_INSERT;
using Enums::PASS_MOVE;
using Enums::PASS_REMOVE;
using Enums::PASS_SHOW;

namespace {
auto fallbackCharset(const QString &input, const QString &fallback) -> QString {
  return input.isEmpty() ? fallback : input;
}

auto effectiveCharset(const PasswordConfiguration &passConfig) -> QString {
  int sel = passConfig.selected;
  if (sel < 0 || sel >= PasswordConfiguration::CHARSETS_COUNT)
    sel = PasswordConfiguration::ALLCHARS;
  return fallbackCharset(
      passConfig.Characters[sel],
      passConfig.Characters[PasswordConfiguration::ALLCHARS]);
}

/**
 * @brief Add @p names to WSLENV in @p env, keeping its entries and adding no
 * duplicate.
 * @param env The environment to amend.
 * @param names WSLENV entries, each a variable name with its flags.
 */
void mergeIntoWslenv(QProcessEnvironment &env, const QStringList &names) {
  QStringList parts = env.value(QStringLiteral("WSLENV"))
                          .split(QLatin1Char(':'), Qt::SkipEmptyParts);
  for (const QString &name : names) {
    if (!parts.contains(name)) {
      parts.append(name);
    }
  }
  env.insert(QStringLiteral("WSLENV"), parts.join(QLatin1Char(':')));
}
} // namespace

Pass::Pass() : env(QProcessEnvironment::systemEnvironment()) {
  connect(&exec, &Executor::finished, this, &Pass::finished);
  connect(&exec, &Executor::error, this, &Pass::finished);

  connect(&exec, &Executor::starting, this, &Pass::startingExecuteWrapper);
  connect(&exec, &Executor::drained, this, [this] {
    // Idle means the queue is empty and nothing runs, so no insert is in
    // flight: force the pending count to zero. A report that never arrived
    // (the "No such transaction" path in ImitatePass::finished(), or any
    // later change that drops an insert without reporting) would otherwise
    // leave the count one too high for the rest of the session, and every
    // later dialog would take its own report for an earlier one and wait for
    // ever. Idle cannot fall between a dialog's insertsPending() read and its
    // own report, since that insert keeps the executor busy.
    m_insertsPending = 0;
    m_insertedEntries.clear();
    emit idle();
  });
  // Each queued process starts in the environment as the store is then:
  // the Git pin is judged at that moment (dequeuing() comes just before the
  // start, on this thread).
  connect(&exec, &Executor::dequeuing, this, [this](int, bool completes) {
    if (completes) {
      exec.setEnvironment(withCurrentGitPin(env));
    }
  });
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
      QStringLiteral("PASSWORD_STORE_GPG_OPTS/u"),
      QStringLiteral("GIT_CEILING_DIRECTORIES/p"),
      QStringLiteral("GIT_LITERAL_PATHSPECS/u")};
  mergeIntoWslenv(env, wslenvVars);
}

void Pass::executeWrapper(PROCESS id, const QString &app,
                          const QStringList &args, bool readStdout,
                          bool readStderr) {
  executeWrapper(id, app, args, QString(), readStdout, readStderr);
}

void Pass::executeWrapper(PROCESS id, const QString &app,
                          const QStringList &args, QString input,
                          bool readStdout, bool readStderr) {
  beforeExecute(id);
  qCDebug(lcQtPass) << app << loggableArgs(args);
  exec.execute(id, m_settings.passStore, app, args, std::move(input),
               readStdout, readStderr);
}

auto Pass::loggableArgs(const QStringList &args) -> QStringList {
  // Secrets travel on stdin (Insert's content, KeygenDialog's batch file),
  // never in argv; this keeps the log honest should that ever change.
  static const QStringList secretOptions{
      QStringLiteral("--passphrase"), QStringLiteral("--override-session-key")};
  QStringList out;
  bool hide = false;
  for (const QString &arg : args) {
    if (hide) {
      out << QStringLiteral("<redacted>");
      hide = false;
      continue;
    }
    if (arg.startsWith(QStringLiteral("otpauth://"))) {
      out << QStringLiteral("<redacted>");
      continue;
    }
    if (arg.startsWith(QStringLiteral("--passphrase=")) ||
        arg.startsWith(QStringLiteral("--override-session-key="))) {
      out << arg.left(arg.indexOf(u'=') + 1) + QStringLiteral("<redacted>");
      continue;
    }
    hide = secretOptions.contains(arg);
    out << arg;
  }
  return out;
}

void Pass::beforeExecute(PROCESS /*id*/) {}

void Pass::init(const AppSettings &settings) {
  m_settings = settings;
  // A key exported for pass counts when none is set here: pass checks the
  // list against it, and so do QtPass's own checks. Dropping it turned every
  // check off.
  m_settings.passSigningKey =
      GpgIdSigner::settingOrExported(m_settings.passSigningKey);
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

  // The configured gpgHome wins over GNUPGHOME only when it exists: a stale
  // one (#1711) fails every gpg call with "No secret key". Clearing the
  // setting restores the inherited value rather than keeping the old path.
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
        qCWarning(lcQtPass) << "gpgHome" << absHome.path()
                            << "does not exist; using the default GnuPG home";
        emit statusMsg(tr("Configured GPG home %1 does not exist, using the "
                          "default keyring")
                           .arg(absHome.path()),
                       5000);
      } else {
        qCWarning(lcQtPass)
            << "gpgHome" << absHome.path() << "does not exist; using GNUPGHOME"
            << inheritedHome << "from the environment";
        emit statusMsg(tr("Configured GPG home %1 does not exist, using "
                          "GNUPGHOME %2 from the environment")
                           .arg(absHome.path(), inheritedHome),
                       5000);
      }
      useInheritedHome();
    }
  }
  // With signed lists, the entries a store holds when this device first
  // opens it count as saved here (trust on first use), before anything a
  // pusher writes can land: not at the edit check, which would record a
  // renamed folder as saved. Unsigned stores never walk.
  if (!m_settings.passSigningKey.isEmpty()) {
    EntryRecord::seedStore(m_settings.passStore);
  }
}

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
      qCDebug(lcQtPass) << "pwgen fail";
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
    // An empty CUSTOM charset falls back to ALLCHARS, not a weak password
    // (#780).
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

bool Pass::gpgSupportsEd25519(const QString &gpgExecutable) {
  const QString exe =
      gpgExecutable.isEmpty() ? QStringLiteral("gpg") : gpgExecutable;
  QString out, err;
  if (Executor::executeBlocking(exe, {"--version"}, &out, &err) != 0) {
    return false;
  }
  static const QRegularExpression versionRegex(
      QStringLiteral(R"(gpg \(GnuPG\) (\d+)\.(\d+))"));
  QRegularExpressionMatch match = versionRegex.match(out);
  if (!match.hasMatch()) {
    return false;
  }
  int major = match.captured(1).toInt();
  int minor = match.captured(2).toInt();
  return major > 2 || (major == 2 && minor >= 1);
}

// ed25519 (GnuPG 2.1+) generates much faster than RSA.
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

} // namespace

auto Pass::resolveGpgconfCommand(const QString &gpgPath)
    -> ResolvedGpgconfCommand {
  if (gpgPath.trimmed().isEmpty()) {
    return {"gpgconf", {}};
  }

  // WSL: gpgconf next to the configured gpg, same distribution, via --exec
  // not the shell. An unparsed form (`wsl sh -c ...`, bare `wsl`) falls back
  // to gpgconf on the Windows PATH.
  if (const auto wsl = Executor::parseWslCommand(gpgPath)) {
    if (!QFileInfo(wsl->command).fileName().startsWith("gpg")) {
      return {"gpgconf", {}};
    }
    const auto gpgconf = wsl->with(resolveWslGpgconfPath(wsl->command));
    return {gpgconf.launcher, gpgconf.argv({})};
  }

  const QStringList parts = QProcess::splitCommand(gpgPath);
  if (parts.isEmpty()) {
    return {"gpgconf", {}};
  }
  const QString &first = parts.first();
  if (QFileInfo(first).fileName().compare("wsl", Qt::CaseInsensitive) == 0 ||
      QFileInfo(first).fileName().compare("wsl.exe", Qt::CaseInsensitive) ==
          0) {
    return {"gpgconf", {}};
  }

  if (!first.contains('/') && !first.contains('\\')) {
    return {"gpgconf", {}};
  }

  QString gpgconfPath = findGpgconfInGpgDir(first);
  if (!gpgconfPath.isEmpty()) {
    return {std::move(gpgconfPath), {}};
  }

  return {"gpgconf", {}};
}

void Pass::GenerateGPGKeys(QString batch) {
  const QString gpgPath = m_settings.gpgExecutable;
  if (gpgPath.isEmpty()) {
    // The executor would fail an empty executable with a generic process
    // error; the keygen dialog waits for generateGPGKeysFailed and a reason
    // it can show. Queued so we do not re-enter KeygenDialog::done(), which
    // drives key generation synchronously.
    QMetaObject::invokeMethod(
        this,
        [this]() {
          emit generateGPGKeysFailed(tr("No GPG executable configured"));
          emit processErrorExit(1, tr("No GPG executable configured"));
        },
        Qt::QueuedConnection);
    return;
  }

  // A stale gpg-agent holding the key database lock causes "database locked"
  // timeouts during key generation.
  ResolvedGpgconfCommand resolvedGpgconf = resolveGpgconfCommand(gpgPath);
  QStringList killArgs = resolvedGpgconf.arguments;
  killArgs << "--kill";
  killArgs << "gpg-agent";
  // Use same environment as key generation to target correct gpg-agent
  if (Executor::executeBlocking(env, resolvedGpgconf.program, killArgs) != 0) {
    qCWarning(lcQtPass) << "Failed to kill gpg-agent";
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
  const QStringList lines =
      listing.split(Util::newLinesRegex(), Qt::SkipEmptyParts);
  for (const QString &line : lines) {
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
      blocks.last().name = Util::displayable(f.value(9), false);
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

auto Pass::fullKeyListing(QString *listing) -> int {
  // In the store's environment: the keyring encryption uses.
  QProcess process;
  process.setProcessEnvironment(storeEnvironment());
  return Executor::executeBlocking(
      process, m_settings.gpgExecutable,
      {QStringLiteral("--batch"), QStringLiteral("--no-tty"),
       QStringLiteral("--with-colons"), QStringLiteral("--with-fingerprint"),
       QStringLiteral("--with-subkey-fingerprint"),
       QStringLiteral("--list-keys")},
      QString(), listing);
}

auto Pass::exportPublicKeys(const QString &gpg, const QStringList &keys,
                            QString *out, QString *err) -> int {
  QProcess process;
  process.setProcessEnvironment(storeEnvironment());
  return Executor::executeBlocking(
      process, gpg,
      QStringList{QStringLiteral("--armor"), QStringLiteral("--export")} + keys,
      QString(), out, err);
}

auto Pass::refuseKeyLinesHeldTwice(const QStringList &lines) -> bool {
  const std::optional<QHash<QString, QStringList>> held =
      keyLinesHeldTwice(lines);
  if (held && held->isEmpty()) {
    return false;
  }
  const bool twice =
      held && std::any_of(held->cbegin(), held->cend(),
                          [](const QStringList &h) { return h.size() > 1; });
  emit critical(!held   ? tr("Cannot check the recipient keys")
                : twice ? tr("A recipient key is held twice")
                        : tr("A recipient key is only a subkey"),
                describeKeyLinesHeldTwice(held));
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

auto Pass::keyLinesHeldTwice(const QStringList &lines)
    -> std::optional<QHash<QString, QStringList>> {
  if (std::none_of(lines.cbegin(), lines.cend(), [](const QString &line) {
        return !keyOfLine(line).isEmpty();
      })) {
    return QHash<QString, QStringList>();
  }
  QString listing;
  const int rc = fullKeyListing(&listing);
  // A gpg that does not start encrypts to nobody either: the operation
  // fails on its own, as it did before this check. One that starts but
  // cannot list its keyring is not trusted to resolve a key line.
  if (rc == -1) {
    return QHash<QString, QStringList>();
  }
  if (rc != 0) {
    return std::nullopt;
  }
  return keyLinesHeldTwiceIn(lines, listing);
}

auto Pass::keyLinesHeldTwiceIn(const QStringList &lines, const QString &listing)
    -> QHash<QString, QStringList> {
  // The listing split once, each line looked up in it. A line with "!" is
  // judged the same: gpg then takes exactly the key named, so it cannot be
  // redirected to the other block's own subkey, but naming a key two blocks
  // hold is refused all the same, which is only stricter.
  //
  // A line one block holds only as a subkey is refused too, unless it ends
  // in "!": the key it names is missing, and gpg would encrypt to the block
  // that bound it, someone else's key (scan finding ANT-2026-ZQIJE21W).
  // With "!" the subkey itself is meant, and gpg encrypts to exactly that.
  const QList<KeyBlock> blocks = keyBlocks(listing);
  QHash<QString, QStringList> held;
  for (const QString &line : lines) {
    const QString key = keyOfLine(line);
    if (key.isEmpty()) {
      continue;
    }
    const bool isId = key.size() == 8 || key.size() == 16;
    QStringList named;
    bool asPrimary = false;
    for (const KeyBlock &block : blocks) {
      const bool holds =
          isId ? std::any_of(
                     block.keyIds.cbegin(), block.keyIds.cend(),
                     [&key](const QString &id) { return id.endsWith(key); })
               : block.fprs.contains(key);
      if (holds) {
        named << holderName(block);
        // keyIds starts with the primary's own, from its pub record.
        asPrimary =
            isId ? block.keyIds.value(0).endsWith(key) : block.primary == key;
      }
    }
    if (named.size() > 1 || (named.size() == 1 && !asPrimary &&
                             !line.trimmed().endsWith(QLatin1Char('!')))) {
      held.insert(line, named);
    }
  }
  return held;
}

auto Pass::describeKeyLinesHeldTwice(
    const std::optional<QHash<QString, QStringList>> &held) -> QString {
  if (!held) {
    return tr("gpg could not list the keyring, so QtPass cannot tell whether "
              "each key ID and fingerprint in the recipient list names one "
              "key. Nothing was encrypted.");
  }
  QStringList lines = held->keys();
  lines.sort();
  QStringList parts;
  bool twice = false;
  for (const QString &line : std::as_const(lines)) {
    const QStringList holders = held->value(line);
    if (holders.size() > 1) {
      twice = true;
      parts << tr("%1 is held by more than one key: %2")
                   .arg(line, holders.join(QStringLiteral(", ")));
    } else {
      parts << tr("%1 is not a key in the keyring, only a subkey of %2")
                   .arg(line, holders.value(0));
    }
  }
  QString why;
  if (twice) {
    why = tr("gpg may encrypt to any of them, so nothing is encrypted to this "
             "list. A key that holds someone else's key as a subkey was "
             "made to do so: look at it, and delete it if you did not expect "
             "it.");
  }
  if (std::any_of(lines.cbegin(), lines.cend(), [&held](const QString &line) {
        return held->value(line).size() == 1;
      })) {
    if (!why.isEmpty()) {
      why += QStringLiteral("\n\n");
    }
    why += tr("gpg would encrypt to that other key, so nothing is encrypted "
              "to this list. If that key is not the one the line means, "
              "delete it from the keyring, then import the right key: "
              "importing alone leaves two keys holding the line. If that "
              "subkey itself is meant, end the line with \"!\", or write the "
              "fingerprint of the key that holds it.");
  }
  return parts.join(QStringLiteral("\n")) + QStringLiteral("\n\n") + why;
}

auto Pass::entryReaders(const QString &path) -> QStringList {
  // As ImitatePass::getKeysFromFile(): --decrypt --list-only, capped, so
  // data that is not encrypted goes nowhere.
  QProcess process;
  process.setProcessEnvironment(storeEnvironment());
  QString status;
  if (Executor::executeBlocking(
          process, m_settings.gpgExecutable,
          {QStringLiteral("--batch"), QStringLiteral("--no-tty"),
           QStringLiteral("--decrypt"), QStringLiteral("--list-only"),
           QStringLiteral("--max-output"), QStringLiteral("1"),
           QStringLiteral("--status-fd=1"),
           QStringLiteral("--keyid-format=long"), QStringLiteral("--"),
           Executor::translatePathForWsl(path, m_settings.gpgExecutable)},
          QString(), &status) != 0) {
    return {};
  }
  static const QRegularExpression encTo(
      QStringLiteral("^\\[GNUPG:\\] ENC_TO ([0-9A-Fa-f]{16})(?: |$)"));
  QStringList ids;
  const QStringList lines =
      status.split(Util::newLinesRegex(), Qt::SkipEmptyParts);
  for (const QString &line : lines) {
    const QRegularExpressionMatch match = encTo.match(line);
    if (match.hasMatch()) {
      ids << match.captured(1).toUpper();
    }
  }
  return ids;
}

auto Pass::exactRecipientArg(const QString &line) -> QString {
  static const QRegularExpression bareAddress(
      QStringLiteral("^[^=<>@*+#&\\s][^<>@\\s]*@[^<>@\\s]+$"));
  return bareAddress.match(line).hasMatch()
             ? QLatin1Char('<') + line + QLatin1Char('>')
             : line;
}

auto Pass::recipientArgument(const QString &line) const -> QString {
  return exactRecipientArg(line);
}

auto Pass::probeArguments(const QString &probe,
                          const QStringList &recipients) const -> QStringList {
  // --no-throw-keyids: with throw-keyids in gpg.conf the probe would name
  // no one.
  QStringList args{QStringLiteral("--batch"),
                   QStringLiteral("--no-tty"),
                   QStringLiteral("--yes"),
                   QStringLiteral("--quiet"),
                   QStringLiteral("--no-throw-keyids"),
                   QStringLiteral("--no-auto-key-locate"),
                   QStringLiteral("--no-encrypt-to"),
                   QStringLiteral("--output"),
                   probe,
                   QStringLiteral("--encrypt")};
  for (const QString &recipient : recipients) {
    args << QStringLiteral("-r") << recipientArgument(recipient);
  }
  return args;
}

auto Pass::encryptionReaches(const QStringList &recipients)
    -> std::optional<QStringList> {
  if (recipients.isEmpty()) {
    return std::nullopt;
  }
  QTemporaryDir scratch;
  if (!scratch.isValid()) {
    return std::nullopt;
  }
  const QString &gpg = m_settings.gpgExecutable;
  const QString probe = Executor::translatePathForWsl(
      scratch.filePath(QStringLiteral("probe.gpg")), gpg);
  if (Executor::executeBlocking(gpg, probeArguments(probe, recipients),
                                QStringLiteral("probe")) != 0) {
    return std::nullopt;
  }
  // As ImitatePass::getKeysFromFile(): --decrypt --list-only, capped.
  QString status;
  if (Executor::executeBlocking(
          gpg,
          {QStringLiteral("--batch"), QStringLiteral("--no-tty"),
           QStringLiteral("--decrypt"), QStringLiteral("--list-only"),
           QStringLiteral("--max-output"), QStringLiteral("1"),
           QStringLiteral("--status-fd=1"),
           QStringLiteral("--keyid-format=long"), QStringLiteral("--"), probe},
          QString(), &status) != 0) {
    return QStringList();
  }
  static const QRegularExpression encTo(
      QStringLiteral("^\\[GNUPG:\\] ENC_TO ([0-9A-Fa-f]{16})(?: |$)"));
  QStringList ids;
  const QStringList lines =
      status.split(Util::newLinesRegex(), Qt::SkipEmptyParts);
  for (const QString &line : lines) {
    const QRegularExpressionMatch match = encTo.match(line);
    if (match.hasMatch()) {
      ids << match.captured(1).toUpper();
    }
  }
  return ids;
}

auto Pass::encryptionConsiders(const QString &line)
    -> std::optional<QStringList> {
  QTemporaryDir scratch;
  if (line.isEmpty() || !scratch.isValid()) {
    return std::nullopt;
  }
  const QString &gpg = m_settings.gpgExecutable;
  const QString probe = Executor::translatePathForWsl(
      scratch.filePath(QStringLiteral("probe.gpg")), gpg);
  // The ciphertext goes to --output, so stdout carries the status lines.
  QStringList args = probeArguments(probe, {line});
  args.prepend(QStringLiteral("--status-fd=1"));
  QString status;
  if (Executor::executeBlocking(gpg, args, QStringLiteral("probe"), &status) !=
      0) {
    return std::nullopt;
  }
  // Whatever the flags say: a key gpg looked at and did not take still
  // makes the line one it had a choice for.
  static const QRegularExpression considered(QStringLiteral(
      "^\\[GNUPG:\\] KEY_CONSIDERED ([0-9A-Fa-f]{40}|[0-9A-Fa-f]{64})(?: |$)"));
  QStringList keys;
  const QStringList lines =
      status.split(Util::newLinesRegex(), Qt::SkipEmptyParts);
  for (const QString &statusLine : lines) {
    const QRegularExpressionMatch match = considered.match(statusLine);
    if (match.hasMatch() && !keys.contains(match.captured(1).toUpper())) {
      keys << match.captured(1).toUpper();
    }
  }
  return keys;
}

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

auto Pass::listKeys(const QString &keystring, bool secret) -> QList<UserInfo> {
  return listKeys(QStringList(keystring), secret);
}

namespace {

auto containsAny(const QString &str, const QStringList &patterns) -> bool {
  for (const QString &p : patterns) {
    if (str.contains(p)) {
      return true;
    }
  }
  return false;
}

// @p patterns must already be lowercase; only @p str is lowered.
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
  // pass passes no --status-fd, so this is all gpg says about a key that is
  // present but cannot encrypt: expired, revoked, without an encryption
  // subkey, or not trusted ("There is no assurance this key belongs to the
  // named user"). "Not found ... imported" would send the user the wrong
  // way; gpg's own lines, shown below this, say which it is.
  if (containsAnyCaseInsensitive(err, {QLatin1String("unusable public key")}))
    return QCoreApplication::translate(
        "Pass", "Encryption failed: a recipient's GPG key cannot be used. It "
                "may have expired or been revoked, have no encryption subkey, "
                "or not be trusted; gpg's message below says which.");
  if (containsAnyCaseInsensitive(err, {QLatin1String("no public key"),
                                       QLatin1String("no secret key")}))
    return QCoreApplication::translate(
        "Pass", "Encryption failed: recipient GPG key not found or invalid. "
                "Check that the key ID in .gpg-id is correct and imported.");
  if (containsAnyCaseInsensitive(err, {QLatin1String("encryption failed")}))
    return QCoreApplication::translate(
        "Pass", "Encryption failed. Check that your GPG key is valid.");

  return {};
}

void Pass::finished(int id, int exitCode, const QString &out,
                    const QString &err) {
  auto pid = static_cast<PROCESS>(id);

  // Pop the Show() this completion belongs to whether it worked or not, or
  // the next result would be attributed to the wrong file.
  QString shownFile;
  if (pid == PASS_SHOW && !m_pendingShows.isEmpty()) {
    shownFile = m_pendingShows.dequeue();
  }
  // Count this insert off, success or failure, before its result goes out, so
  // insertsPending() tracks the inserts still awaiting a report. Each insert
  // reaches here once as PASS_INSERT.
  // Its entry is handed out (reportedInsert()) while the report goes out.
  QString reported;
  if (pid == PASS_INSERT && m_insertsPending > 0) {
    --m_insertsPending;
    if (!m_insertedEntries.isEmpty()) {
      reported = m_insertedEntries.dequeue();
    }
  }
  m_reportedInsert = std::move(reported);
  const auto reportedOut = qScopeGuard([this] { m_reportedInsert.clear(); });

  if (exitCode != 0) {
    handleProcessError(pid, exitCode, out, err);
    return;
  }

  if (pid == PASS_SHOW) {
    emit finishedShow(out, shownFile, exec.lastOutputLossless());
    return;
  }
  emitProcessFinishedSignal(pid, out, err);
}

void Pass::handleProcessError(PROCESS pid, int exitCode, const QString &out,
                              const QString &err) {
  Q_UNUSED(out);

  if (pid == PASS_INSERT) {
    const QString friendly = gpgErrorMessage(err);
    const QString why =
        friendly.isEmpty() ? err : formatInsertError(friendly, err);
    const bool written = insertWritten(err);
    emit insertFailed(why, written);
    if (written) {
      // The entry is in the store; a git step after it failed (a commit
      // that could not be signed, with pass.signcommits, say). The dialog
      // closes on this, so say it here rather than only in the output
      // panel.
      emit critical(tr("Saved, not committed"),
                    tr("The entry is saved in the store, but recording it "
                       "in git failed. What was reported:\n\n%1")
                        .arg(err.trimmed()));
    }
    emit processErrorExit(exitCode, why);
    return;
  }

  if (pid == GPG_GENKEYS) {
    emit generateGPGKeysFailed(err);
  }
  emit processErrorExit(exitCode, err);
}

auto Pass::withoutStatusLines(const QString &err) -> QString {
  QStringList humanLines;
  for (const QString &line : err.split('\n')) {
    QString cleanedLine = line;
    cleanedLine.remove('\r');
    if (!cleanedLine.startsWith(QLatin1String("[GNUPG:]")))
      humanLines.append(cleanedLine);
  }
  return humanLines.join('\n');
}

auto Pass::formatInsertError(const QString &friendly, const QString &err)
    -> QString {
  const QString humanErr = withoutStatusLines(err).trimmed();
  return humanErr.isEmpty() ? friendly : friendly + "\n\n" + humanErr;
}

void Pass::emitProcessFinishedSignal(PROCESS pid, const QString &out,
                                     const QString &err) {
  // Only output that cannot contain a secret reaches the generic listeners
  // (the output panel among them); Enums::processInfo is the one table.
  if (pid >= 0 && pid < Enums::PROCESS_COUNT &&
      !Enums::processInfo(pid).secret) {
    emit finishedAnyWithPid(out, err, pid);
  }

  // The kind-specific signal. PASS_SHOW is emitted by finished(), which
  // knows the file. Content search runs in-process (NativeGrep), not
  // through `pass grep`, and emits finishedGrep itself.
  using Signal = void (Pass::*)(const QString &, const QString &);
  static const QHash<int, Signal> kSignals{
      {GIT_INIT, &Pass::finishedGitInit},
      {GIT_PULL, &Pass::finishedGitPull},
      {GIT_PUSH, &Pass::finishedGitPush},
      {PASS_INSERT, &Pass::finishedInsert},
      {PASS_REMOVE, &Pass::finishedRemove},
      {PASS_INIT, &Pass::finishedInit},
      {PASS_MOVE, &Pass::finishedMove},
      {PASS_COPY, &Pass::finishedCopy},
      {GPG_GENKEYS, &Pass::finishedGenerateGPGKeys},
  };
  // A store that became a repository after updateEnv() gets its pin now,
  // before anything is staged in it.
  if (pid == GIT_INIT) {
    pinStoreGitAttributes();
  }
  if (const Signal signal = kSignals.value(pid, nullptr)) {
    (this->*signal)(out, err);
  }
}

void Pass::setEnvVar(const QString &name, const QString &value) {
  if (value.isEmpty())
    env.remove(name);
  else
    env.insert(name, value);
}

void Pass::updateEnv() {
  setEnvVar(QStringLiteral("PASSWORD_STORE_SIGNING_KEY"),
            m_settings.passSigningKey);
  setEnvVar(QStringLiteral("PASSWORD_STORE_DIR"), m_settings.passStore);
  // Every path QtPass hands git names one file or folder: an entry called
  // "a*.gpg" must not make `git rm -f -- a*.gpg` remove every entry that
  // matches. Also reaches the git that pass runs, which passes names the
  // same way.
  setEnvVar(QStringLiteral("GIT_LITERAL_PATHSPECS"), QStringLiteral("1"));

  const PasswordConfiguration &passConfig = m_settings.passwordConfiguration;
  setEnvVar(QStringLiteral("PASSWORD_STORE_GENERATED_LENGTH"),
            QString::number(passConfig.length));

  setEnvVar(QStringLiteral("PASSWORD_STORE_CHARACTER_SET"),
            effectiveCharset(passConfig));

  // pass hands PASSWORD_STORE_GPG_OPTS to every gpg it runs: the user's own
  // options (split as pass's shell splits them: spaces, tabs, newlines),
  // then the output limit ImitatePass passes directly.
  static const QRegularExpression whitespace(QStringLiteral("\\s+"));
  QStringList gpgOpts = QProcessEnvironment::systemEnvironment()
                            .value(QStringLiteral("PASSWORD_STORE_GPG_OPTS"))
                            .split(whitespace, Qt::SkipEmptyParts);
  gpgOpts << maxOutputArgs();
  setEnvVar(QStringLiteral("PASSWORD_STORE_GPG_OPTS"),
            gpgOpts.join(QLatin1Char(' ')));

  // As pass does: git never looks for a repository above the store's own
  // parent. A store that is not a repository itself but lies inside one (a
  // dotfiles repository in the home folder) would otherwise have its entries
  // committed and pushed there by native git mode. Only in the environment
  // of the processes QtPass runs for the store, never QtPass's own, which a
  // file manager or terminal it opens would inherit. pass sets its own
  // ceiling whatever this says. A store kept inside a larger repository on
  // purpose opts out (gitUseParentRepository), and then, as without a
  // store, whatever ceiling QtPass was started with applies.
  // A ceiling git cannot take as one entry (the parent's path holds the
  // list separator) is backed by GIT_DIR and GIT_WORK_TREE naming the
  // store's own repository (Util::gitStoreVariables()); pass unsets those
  // for itself and keeps its own ceiling.
  setEnvVar(QStringLiteral("GIT_DIR"), QString());
  setEnvVar(QStringLiteral("GIT_WORK_TREE"), QString());
  if (m_settings.gitUseParentRepository || m_settings.passStore.isEmpty()) {
    setEnvVar(QStringLiteral("GIT_CEILING_DIRECTORIES"),
              qEnvironmentVariable("GIT_CEILING_DIRECTORIES"));
  } else {
    const auto variables =
        Util::gitStoreVariables(m_settings.passStore, m_settings.gitExecutable);
    for (const auto &[name, value] : variables) {
      setEnvVar(name, value);
    }
  }

  // Refuse a repository pushed into the store: git started in a folder laid
  // out as a bare repository would read its pushed config and run a command
  // named there. This reaches the git that pass runs too, which inherits the
  // environment.
  Util::requireExplicitBareRepository(env);
  // pass under WSL needs them too: the count and every entry below it.
  QStringList gitConfig{QStringLiteral("GIT_CONFIG_COUNT/u")};
  if (env.contains(QStringLiteral("GIT_CONFIG_PARAMETERS"))) {
    gitConfig << QStringLiteral("GIT_CONFIG_PARAMETERS/u");
  }
  const int gitConfigCount =
      env.value(QStringLiteral("GIT_CONFIG_COUNT")).toInt();
  for (int i = 0; i < gitConfigCount; ++i) {
    gitConfig << QStringLiteral("GIT_CONFIG_KEY_%1/u").arg(i)
              << QStringLiteral("GIT_CONFIG_VALUE_%1/u").arg(i);
  }
  mergeIntoWslenv(env, gitConfig);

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
 * @brief Most bytes of a `.git` file or a `commondir` %QtPass reads: one
 *        line with a path. Git refuses a `.git` file beyond this size too.
 */
constexpr qint64 kMaxGitFileBytes = qint64{1024} * 1024;

/**
 * @brief Most bytes of an `info/attributes` %QtPass reads to keep the
 *        user's own lines: a few lines by hand, far below this.
 */
constexpr qint64 kMaxAttributesBytes = qint64{1024} * 1024;

/**
 * @brief Whether something is under the name @p path: a file, a folder, or
 *        a link, one that points nowhere included.
 * @param path The name.
 * @return true when the name is taken.
 */
auto nameTaken(const QString &path) -> bool {
  return QFileInfo::exists(path) || Util::isLinkedFolder(path);
}

/**
 * @brief The first line of a file Git wrote, as Git reads it: only the line
 *        ending is dropped, white space in a path is kept.
 * @param bytes The file's contents.
 * @return The line, its bytes decoded as a file name.
 */
auto gitFileLine(const QByteArray &bytes) -> QString {
  const qsizetype end = bytes.indexOf('\n');
  QByteArray line = bytes.left(end < 0 ? bytes.size() : end).left(4095);
  while (line.endsWith('\r')) {
    line.chop(1);
  }
  return QFile::decodeName(line);
}

/**
 * @brief Who may read and write a new `info/attributes`: whoever may list
 *        and change @p infoDir, as a file Git creates there would be.
 *
 * The staged write makes its file owner-only; a repository shared with a
 * group would then have a file its other users' Git cannot read.
 * @param infoDir The repository's `info` folder, which exists.
 * @return The read and write permissions of that folder, and no more; for
 *         the owner always both, and never write for others: a folder all
 *         may write (with the sticky bit, say) is no reason for a file all
 *         may change.
 */
auto attributesPermissions(const QString &infoDir) -> QFileDevice::Permissions {
  const QFileDevice::Permissions folder = QFileInfo(infoDir).permissions();
  return (folder & (QFileDevice::ReadGroup | QFileDevice::WriteGroup |
                    QFileDevice::ReadOther)) |
         QFileDevice::ReadOwner | QFileDevice::WriteOwner |
         QFileDevice::ReadUser | QFileDevice::WriteUser;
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
 * @return The repository's common directory, where `info/attributes` is
 *         read for every worktree; empty when there is none, when a `.git`
 *         is a link to a file or a file beyond kMaxGitFileBytes, or when a
 *         `commondir` is anything but a regular file of at most that size.
 *
 * Both are read as the regular files they are (Util::readRegularFile()).
 * Everyone who can write a synced store folder can write the `.git` in it:
 * a FIFO as `commondir` kept %QtPass from starting, and a link was read
 * wherever it pointed. A refusal is logged. A `.git` that is neither a
 * folder nor a file (a FIFO, a link that points nowhere) is no `.git` at
 * all, for Git as here: the search goes on above when @p searchUp is set.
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
      // "gitdir: <path>", relative to the folder that holds the file.
      const auto bytes = Util::readRegularFile(dotGit, kMaxGitFileBytes);
      if (!bytes) {
        // Git would follow a link here. Where it leads is not this store's
        // to say: no repository, and no search above either.
        qCWarning(lcQtPass) << "Cannot read" << dotGit
                            << "as a regular file: attributes not pinned";
        return {};
      }
      const QString line = gitFileLine(*bytes);
      if (line.startsWith(QLatin1String("gitdir: "))) {
        gitDir = dir.absoluteFilePath(line.mid(8));
      }
    }
    if (!gitDir.isEmpty()) {
      // A worktree's own git directory names the shared one in commondir.
      common = gitDir;
      const QString commonDir = gitDir + QStringLiteral("/commondir");
      if (const auto bytes =
              Util::readRegularFile(commonDir, kMaxGitFileBytes)) {
        const QString rel = gitFileLine(*bytes);
        if (!rel.isEmpty()) {
          common = QDir(gitDir).absoluteFilePath(rel);
        }
      } else if (nameTaken(commonDir)) {
        // Git reads it, through a link too, and takes its attributes from
        // the folder it names. Unread, that folder is unknown: no pin.
        qCWarning(lcQtPass) << "Cannot read" << commonDir
                            << "as a regular file: attributes not pinned";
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

/**
 * @brief The lines of an `info/attributes` file outside the QtPass block:
 *        the block's own lines after @p marker are dropped, and the
 *        trailing blank lines but one.
 * @param existing The file's text; empty when it does not exist.
 * @param marker The line that opens the QtPass block.
 * @param rules The block's own lines; a line after the marker that is not
 *        one of them (a user's rule after a cut-short block) is kept.
 * @return The lines to keep, each ending in a newline; empty for none.
 */
auto userAttributeLines(const QString &existing, const QString &marker,
                        const QStringList &rules) -> QString {
  QString preserved;
  if (existing.isEmpty()) {
    return preserved;
  }
  const QStringList lines = existing.split(QLatin1Char('\n'));
  bool inBlock = false;
  for (const QString &line : lines) {
    if (line == marker) {
      inBlock = true;
      continue;
    }
    if (inBlock) {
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
  return preserved;
}
} // namespace

void Pass::pinStoreGitAttributes() {
  if (m_settings.passStore.isEmpty()) {
    return;
  }
  // The repository Git commits the store's files into: the store's own, or
  // a worktree's shared one. A larger repository the store lies in only
  // with Git on and "use the parent repository" set; otherwise git does not
  // climb there (withCurrentGitPin()). Its lines are anchored to the
  // store's folder.
  QString prefix;
  const QString gitDir = storeRepository(
      m_settings.passStore,
      m_settings.useGit && m_settings.gitUseParentRepository, &prefix);
  if (gitDir.isEmpty()) {
    return;
  }

  // The marker lets us recognise and refresh our own block without disturbing
  // anything a user put in info/attributes by hand. Disabling text/eol,
  // working-tree-encoding, filter and ident keeps Git from rewriting the
  // bytes gpg produced for these paths - a co-writer can push a .gitattributes
  // ("*.gpg text", a working-tree-encoding, a filter) that otherwise corrupts
  // the ciphertext QtPass commits. info/attributes outranks the in-tree file.
  // diff is left alone: it only changes what Git shows, and pass's own
  // "*.gpg diff=gpg" gives decrypted diffs.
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
  if (Util::isLinkedFolder(infoDir) ||
      (QFileInfo::exists(infoDir) && !QFileInfo(infoDir).isDir())) {
    qCWarning(lcQtPass) << infoDir
                        << "is a link or no folder: attributes not pinned";
    return;
  }
  QString existing;
  std::optional<QFileDevice::Permissions> replaced;
  if (nameTaken(attrPath)) {
    // Read as a regular file of bounded size, with no link followed below
    // the repository folder. Anything else is left alone: writing now
    // would drop the user's own lines in it, or go through the link.
    const auto bytes =
        Util::readRegularFileUnder(gitDir, attrPath, kMaxAttributesBytes);
    if (!bytes) {
      qCWarning(lcQtPass) << "Cannot read" << attrPath
                          << "as a regular file: attributes not pinned";
      return;
    }
    existing = QString::fromUtf8(*bytes);
    // A file written on Windows in text mode has CR LF line ends.
    existing.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    if (existing.contains(block)) {
      return; // already pinned and unchanged
    }
    // A file made read-only stays as it is, as before. (On Windows a
    // read-only file cannot be replaced, and a staged file with its
    // permissions could not be removed again.) By its write bits and not
    // only by what this user may do: root may write any file. Any write
    // bit will do, as a member of the repository's group writes by the
    // group's.
    const QFileInfo old(attrPath);
    const bool anyWriteBit =
        (old.permissions() &
         (QFileDevice::WriteOwner | QFileDevice::WriteGroup |
          QFileDevice::WriteOther)) != 0;
    if (old.isSymLink() || !old.isWritable() || !anyWriteBit) {
      qCWarning(lcQtPass) << attrPath
                          << "is a link or not writable: attributes not pinned";
      return;
    }
    // The file it replaces says who may read the new one.
    replaced = old.permissions();
  }

  if (!QDir().mkpath(infoDir)) {
    qCWarning(lcQtPass) << "Cannot create" << infoDir << "to pin attributes";
    return;
  }

  // Keep any lines the user added themselves (outside our block), then append a
  // fresh copy of our block. A previous QtPass block is dropped so an updated
  // set of lines replaces an older one.
  const QString preserved = userAttributeLines(existing, marker, rules);

  // The staged write never opens the name: a link planted under it since
  // the read is replaced as an entry, not written through (QSaveFile
  // resolves a link, and not the way the read did).
  const QByteArray payload = (preserved + block).toUtf8();
  // After mkpath(): a folder made just now has its permissions only now.
  // Never less than the owner's own, whatever the replaced file said.
  const QFileDevice::Permissions permissions =
      replaced.value_or(attributesPermissions(infoDir)) |
      QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ReadUser |
      QFileDevice::WriteUser;
  // The staging goes by name. Looked at again here, after the work above:
  // a folder swapped for a link since the first look is caught, except in
  // the instant before the temporary file is made.
  if (Util::isLinkedFolder(infoDir)) {
    qCWarning(lcQtPass) << infoDir << "is a link: attributes not pinned";
    return;
  }
  QString error;
  const bool written = Util::stageFileReplacing(
      attrPath, true,
      [&payload, permissions](QFileDevice &staged) -> QString {
        if (staged.write(payload) != payload.size()) {
          return staged.errorString();
        }
        // Not fatal: the file is then the owner's alone.
        staged.setPermissions(permissions);
        return {};
      },
      &error);
  if (!written) {
    qCWarning(lcQtPass) << "Cannot write" << attrPath
                        << "to pin attributes:" << error;
  }
}

auto Pass::withCurrentGitPin(QProcessEnvironment base) const
    -> QProcessEnvironment {
  if (m_settings.gitUseParentRepository || m_settings.passStore.isEmpty()) {
    return base;
  }
  base.remove(QStringLiteral("GIT_DIR"));
  base.remove(QStringLiteral("GIT_WORK_TREE"));
  const auto variables =
      Util::gitStoreVariables(m_settings.passStore, m_settings.gitExecutable);
  for (const auto &[name, value] : variables) {
    base.insert(name, value);
  }
  return base;
}

auto Pass::maxOutputArgs() -> QStringList {
  return {QStringLiteral("--max-output"), QString::number(kMaxPlaintextBytes)};
}

namespace {
/// File names compare the way the platform's file system compares them:
/// "C:/Store" and "c:/store" are the same directory on Windows.
#ifdef Q_OS_WIN
constexpr auto kPathCase = Qt::CaseInsensitive;
#else
constexpr auto kPathCase = Qt::CaseSensitive;
#endif

/// Whether @p path is @p dir or lies under it.
auto isAtOrUnder(const QString &path, const QString &dir,
                 const QString &dirPrefix) -> bool {
  return path.compare(dir, kPathCase) == 0 ||
         path.startsWith(dirPrefix, kPathCase);
}

/// Where the lookup of a .gpg-id starts and the store that bounds it.
struct GpgIdLookup {
  QDir start;
  /// The folder whose list is wanted, whether it exists or not.
  QString folder;
  QString storeDir;
  QString storePrefix;
};

/// The folder whose list @p for_file wants: its own for a folder, its
/// folder's for an entry.
auto gpgIdLookup(const QString &for_file, const QString &passStore)
    -> GpgIdLookup {
  const QString normalizedFile = QDir::fromNativeSeparators(for_file);
  // Inside the store means at a path boundary: "/store-other/x" is not
  // under "/store", however the prefix compares.
  const QString storeDir =
      QDir::cleanPath(QDir::fromNativeSeparators(passStore));
  const QString storePrefix = storeDir.endsWith(QLatin1Char('/'))
                                  ? storeDir
                                  : storeDir + QLatin1Char('/');
  const QString cleanFile = QDir::cleanPath(normalizedFile);
  const bool insideStore = isAtOrUnder(cleanFile, storeDir, storePrefix);
  // A relative name is one inside the store; an absolute path outside it
  // stays what it is and the walk stops at once.
  const QString fullPath =
      insideStore || (QDir::isAbsolutePath(cleanFile) &&
                      !cleanFile.startsWith(QLatin1Char(':')))
          ? cleanFile
          : storePrefix + cleanFile;
  // A folder (trailing separator, which cleanPath() dropped, or an existing
  // directory) wants its own list; an entry wants its folder's.
  const bool isFolder =
      normalizedFile.endsWith(QLatin1Char('/')) || QFileInfo(fullPath).isDir();
  // A folder that does not exist yet (an entry saved into a new folder, a
  // move to one) starts the walk at its nearest existing ancestor in the
  // store, as pass's set_gpg_recipients does: otherwise the walk ended at
  // once and the store root's list was taken over the one in between.
  const QString folder =
      QDir::cleanPath(isFolder ? fullPath : QFileInfo(fullPath).absolutePath());
  QString start = folder;
  while (!QFileInfo::exists(start) &&
         isAtOrUnder(QDir::cleanPath(start), storeDir, storePrefix) &&
         QDir::cleanPath(start) != storeDir) {
    start = QFileInfo(start).absolutePath();
  }
  return {QDir(start), folder, storeDir, storePrefix};
}

/// Whether @p candidate can be its folder's .gpg-id: a regular file, as
/// pass looks for (test -f), so a folder under the name is passed over as
/// pass passes it. A link under the name is not: whoever planted it chose
/// the recipients elsewhere.
auto isOwnGpgId(const QFileInfo &candidate) -> bool {
  return candidate.isFile() && !candidate.isSymLink() &&
         !candidate.isJunction();
}

/// Walk up from the lookup's start to the first folder inside the store
/// that has its own .gpg-id; nothing when none does. A link under the name
/// is skipped, so the parent's list applies instead.
auto nearestGpgId(const GpgIdLookup &lookup) -> std::optional<QString> {
  QDir dir = lookup.start;
  while (dir.exists() && isAtOrUnder(QDir::cleanPath(dir.absolutePath()),
                                     lookup.storeDir, lookup.storePrefix)) {
    const QFileInfo candidate(dir.absoluteFilePath(".gpg-id"));
    if (isOwnGpgId(candidate)) {
      return candidate.absoluteFilePath();
    }
    if (!dir.cdUp()) {
      break;
    }
  }
  return std::nullopt;
}

} // namespace

auto Pass::heldScopes() -> QSet<QString> & {
  static QSet<QString> scopes;
  return scopes;
}

auto Pass::scopePath(const QString &path) const -> QString {
  return QDir::cleanPath(QDir(m_settings.passStore).absoluteFilePath(path));
}

auto Pass::autoPushHeld() const -> bool {
  const QString store = scopePath(QString());
  const QSet<QString> &scopes = heldScopes();
  return std::any_of(scopes.cbegin(), scopes.cend(),
                     [&store](const QString &s) {
                       return isAtOrUnder(s, store, store + QLatin1Char('/'));
                     });
}

void Pass::GitPushAutomatic() {
  m_pushIsAutomatic = true;
  GitPush();
  m_pushIsAutomatic = false;
}

auto Pass::pushIsAutomatic() const -> bool { return m_pushIsAutomatic; }

void Pass::holdAutoPush(const QString &scope) {
  heldScopes().insert(scopePath(scope));
}

void Pass::releaseAutoPush(const QString &folder) {
  const QString root = scopePath(folder);
  QSet<QString> &scopes = heldScopes();
  for (auto it = scopes.begin(); it != scopes.end();) {
    it = isAtOrUnder(*it, root, root + QLatin1Char('/')) ? scopes.erase(it)
                                                         : std::next(it);
  }
}

auto Pass::refuseLinkedPath(const QString &path, LinkScope scope,
                            PathSpelling spelling) -> bool {
  const QString full = Util::joinPath(m_settings.passStore, path);
  // The link check below walks only under the store as configured: a path
  // spelled through the root's link target would get no more than the
  // entry itself judged. No caller makes one; say so if one starts to.
  if (spelling == PathSpelling::Configured &&
      PathValidator::isTargetSpelled(m_settings.passStore, full)) {
    qCWarning(lcQtPass)
        << "Path spelled through the store root's link target, not as the "
           "store is configured; Pass operations expect the configured "
           "spelling:"
        << full;
  }
  if (!Util::isUnderLink(full, m_settings.passStore,
                         scope == LinkScope::EntryAndParents)) {
    return false;
  }
  const QString why =
      tr("%1 is, or lies behind, a symbolic link or junction. What that "
         "points to is not part of the password store and is left alone.")
          .arg(QDir::toNativeSeparators(QDir::cleanPath(full)));
  refuseAsNotPartOfStore(why);
  return true;
}

auto Pass::refuseFolderOutsideStore(const QString &folder, QString *relative)
    -> bool {
  if (const std::optional<QString> inStore =
          PathValidator::storeRelativePath(m_settings.passStore, folder)) {
    if (relative != nullptr) {
      *relative = *inStore;
    }
    return false;
  }
  refuseAsNotPartOfStore(
      tr("%1 is not inside the password store. Recipients are set for the "
         "store or a folder in it.")
          .arg(QDir::toNativeSeparators(QDir::cleanPath(folder))));
  return true;
}

auto Pass::unfinishedGitOperationReason() -> QString {
  if (!m_settings.useGit) {
    return {};
  }
  // One git call names the path of each marker file or directory, whether or
  // not it exists; the backend runs it in the store (ImitatePass with
  // `-C <store>`, RealPass through `pass git`). The markers, paired with the
  // operation each one means, in the order git prints them back.
  // The names are Git's own commands, which the user then runs with --abort or
  // --continue; the translator comments say so.
  const std::array<std::pair<QLatin1String, QString>, 6> markers{{
      //: The Git command `git rebase`, inserted into "in the middle of a %1".
      //: Best kept as Git's command name.
      {QLatin1String("rebase-merge"), tr("rebase")},
      //: The Git command `git rebase`, inserted into "in the middle of a %1".
      //: Best kept as Git's command name.
      {QLatin1String("rebase-apply"), tr("rebase")},
      //: The Git command `git merge`, inserted into "in the middle of a %1".
      //: Best kept as Git's command name.
      {QLatin1String("MERGE_HEAD"), tr("merge")},
      //: The Git command `git cherry-pick`, inserted into "in the middle of a
      //: %1". Best kept as Git's command name.
      {QLatin1String("CHERRY_PICK_HEAD"), tr("cherry-pick")},
      //: The Git command `git revert`, inserted into "in the middle of a %1".
      //: Best kept as Git's command name.
      {QLatin1String("REVERT_HEAD"), tr("revert")},
      // A multi-commit cherry-pick or revert keeps its sequencer state after a
      // conflict resolution is committed, when CHERRY_PICK_HEAD/REVERT_HEAD is
      // already gone but `--continue` has more commits to apply. Checked last,
      // so the specific head above names the operation when it is still there.
      //: The Git commands `git cherry-pick` and `git revert`, inserted into
      //: "in the middle of a %1". Best kept as Git's command names.
      {QLatin1String("sequencer"), tr("cherry-pick or revert")},
  }};
  QStringList args{QStringLiteral("rev-parse")};
  for (const auto &marker : markers) {
    args << QStringLiteral("--git-path") << marker.first;
  }
  QString out;
  if (!storeGit(args, &out)) {
    // Git is off, the store is not a repository, or git could not be asked:
    // nothing is refused, as the operation would run anyway.
    return {};
  }
  const QStringList paths = out.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
  for (int i = 0; i < paths.size() && i < static_cast<int>(markers.size());
       ++i) {
    const QString path = paths.at(i).trimmed();
    const QString full = QDir::isAbsolutePath(path)
                             ? path
                             : QDir(m_settings.passStore).filePath(path);
    if (!QFileInfo::exists(full)) {
      continue;
    }
    //: %1 is a Git command name: rebase, merge, cherry-pick, revert, or
    //: "cherry-pick or revert".
    return tr("The password store's Git repository is in the middle of a %1. "
              "Finish or abort it with Git before changing the password store, "
              "or what you change may be lost.")
        .arg(markers.at(static_cast<size_t>(i)).second);
  }
  return {};
}

auto Pass::refusePendingPull() -> bool {
  if (!m_settings.useGit || !exec.hasQueued(Enums::GIT_PULL)) {
    return false;
  }
  const QString why =
      tr("The password store is being updated (a Git pull is in progress). "
         "Wait until it has finished, then try again.");
  // Like refuseAsNotPartOfStore(): the interface arms when an operation starts
  // and is released by processErrorExit(); a refusal starts nothing.
  emit startingExecuteWrapper();
  emit critical(tr("Update in progress"), why);
  emit processErrorExit(1, why);
  return true;
}

auto Pass::initIfUnchanged(const QString &path, const QList<UserInfo> &users,
                           const QString &dir, const QString &passStore,
                           const RecipientsForEditing &read) -> bool {
  m_expectedList = ExpectedList{dir, passStore, read.state, read.recipients};
  m_expectedListRefused = false;
  const auto done = qScopeGuard([this] { m_expectedList.reset(); });
  Init(path, users);
  return !m_expectedListRefused;
}

auto Pass::refuseChangedList() -> bool {
  if (!m_expectedList) {
    return false;
  }
  // A copy: recipientsForEditing() is a member call, after which the
  // optional cannot be known to hold a value any more.
  const ExpectedList expected = *m_expectedList;
  const RecipientsForEditing now =
      recipientsForEditing(expected.dir, expected.passStore);
  if (now.state == expected.state && now.recipients == expected.recipients) {
    return false;
  }
  const QString why =
      tr("The recipient list of this folder changed after the users dialog "
         "read it, for example through an update from Git. Nothing was "
         "written. Open the dialog again to see the new list.");
  m_expectedListRefused = true;
  emit startingExecuteWrapper();
  emit critical(tr("Recipients not changed"), why);
  emit processErrorExit(1, why);
  return true;
}

auto Pass::refuseBusyForExpectedList() -> bool {
  if (!m_expectedList || exec.isIdle()) {
    return false;
  }
  const QString why =
      tr("Another operation is still running. Wait until it has finished, "
         "then save the recipients again.");
  m_expectedListRefused = true;
  emit startingExecuteWrapper();
  emit critical(tr("Recipients not changed"), why);
  emit processErrorExit(1, why);
  return true;
}

auto Pass::refuseUnfinishedGitOperation() -> bool {
  const QString why = unfinishedGitOperationReason();
  if (why.isEmpty()) {
    return false;
  }
  // Like refuseAsNotPartOfStore(): the interface arms when an operation starts
  // and is released by finished()/processErrorExit(); a refusal starts
  // nothing, so it emits both ends.
  emit startingExecuteWrapper();
  emit critical(tr("Unfinished Git operation"), why);
  emit processErrorExit(1, why);
  return true;
}

void Pass::refuseAsNotPartOfStore(const QString &why) {
  // The interface arms itself when an operation starts and is released by
  // finished or processErrorExit; a refusal starts nothing, so emits both.
  emit startingExecuteWrapper();
  emit critical(tr("Not part of the store"), why);
  emit processErrorExit(1, why);
}

auto Pass::getGpgIdPath(const QString &for_file, const QString &passStore)
    -> QString {
  return nearestGpgId(gpgIdLookup(for_file, passStore))
      .value_or(
          QDir(QDir::fromNativeSeparators(passStore)).filePath(".gpg-id"));
}

auto Pass::refuseSkippedGpgId(const QString &file, bool signing,
                              const QString &except, SkippedWalks *walks)
    -> bool {
  // Without a signing key the parent's list applies, as it does for pass.
  if (!signing) {
    return false;
  }
  QString recordError;
  const std::optional<QString> skipped =
      skippedGpgId(file, m_settings.passStore, &recordError, walks);
  if (!skipped || (!except.isEmpty() &&
                   QDir::cleanPath(*skipped) == QDir::cleanPath(except))) {
    return false;
  }
  // The strings keep the context they were translated in.
  if (!recordError.isEmpty()) {
    emit critical(QCoreApplication::translate(
                      "ImitatePass", "Cannot check the recipient list"),
                  QCoreApplication::translate(
                      "ImitatePass", "%1 Whether %2 was removed cannot be "
                                     "told, so nothing was encrypted.")
                      .arg(recordError, QDir::toNativeSeparators(*skipped)));
    return true;
  }
  emit critical(
      QCoreApplication::translate("ImitatePass", "Recipient list missing"),
      QCoreApplication::translate(
          "ImitatePass",
          "The signed recipient list %1 is missing or is not a regular file. "
          "QtPass does not fall back to a parent folder's list for it: that "
          "list was not signed for this folder. If a link is under that name, "
          "remove it. Then open Users for that folder and save its "
          "recipients, which writes and signs a fresh list.")
          .arg(QDir::toNativeSeparators(*skipped)));
  return true;
}

auto Pass::verifySignedList(const GpgIdSigner &signer, const QString &gpgIdFile,
                            QByteArray *contents, QString *why) const -> bool {
  if (!signer.verifyFile(gpgIdFile, contents)) {
    // A good signature refused for its key (held by two key blocks) says
    // why, and what to do.
    if (why != nullptr && !signer.refusal().isEmpty()) {
      *why = signer.refusal();
    }
    return false;
  }
  // Authentic and unmodified is not the same as current: an older signed
  // list put back into the store is refused once this device has seen a
  // newer one, and one signed for another folder is refused here.
  QString reason;
  if (GpgIdGeneration::accept(gpgIdFile, *contents, m_settings.passStore,
                              &reason) != GpgIdGeneration::Verdict::Accepted) {
    if (why != nullptr) {
      *why = std::move(reason);
    }
    return false;
  }
  return true;
}

auto Pass::gpgIdVerdictIn(const QString &dir) -> std::optional<SkippedWalk> {
  const QFileInfo candidate(dir + QStringLiteral("/.gpg-id"));
  if (isOwnGpgId(candidate)) {
    return SkippedWalk{std::nullopt, QString()};
  }
  // A link under the name (dangling or not), or nothing under it where
  // this device accepted a list before: both are the folder's list gone,
  // not a folder that never had one.
  if (candidate.isSymLink() || candidate.isJunction()) {
    return SkippedWalk{candidate.absoluteFilePath(), QString()};
  }
  // An unreadable record is not "never seen": whether a list was accepted
  // here cannot be told, so this folder is refused too (fail closed), with
  // the record's own reason for the caller to show.
  QString why;
  const std::optional<bool> seen =
      GpgIdGeneration::seen(candidate.absoluteFilePath(), &why);
  if (!seen) {
    return SkippedWalk{candidate.absoluteFilePath(),
                       why.isEmpty()
                           ? tr("The generation record of the recipient lists "
                                "cannot be read.")
                           : why};
  }
  if (*seen) {
    return SkippedWalk{candidate.absoluteFilePath(), QString()};
  }
  return std::nullopt;
}

auto Pass::noteListsAt(const QStringList &paths, const QString &passStore,
                       QString *error) -> bool {
  QStringList lists;
  // Entries share their folders: each is looked at once.
  QSet<QString> climbed;
  for (const QString &path : paths) {
    const std::optional<QStringList> below =
        EntryRecord::listsBelow(path, error);
    if (!below) {
      return false;
    }
    lists << *below;
    const GpgIdLookup lookup = gpgIdLookup(path, passStore);
    // The folders skippedGpgId() asks about: short of the store root.
    QString dir = lookup.folder;
    while (dir.startsWith(lookup.storePrefix, kPathCase) &&
           !climbed.contains(dir)) {
      climbed.insert(dir);
      const QFileInfo candidate(dir + QStringLiteral("/.gpg-id"));
      if (isOwnGpgId(candidate)) {
        lists << candidate.absoluteFilePath();
      }
      const QString parent = QDir::cleanPath(QFileInfo(dir).absolutePath());
      if (parent == dir) {
        break;
      }
      dir = parent;
    }
  }
  return GpgIdGeneration::noteSeen(lists, error);
}

auto Pass::skippedGpgId(const QString &forFile, const QString &passStore,
                        QString *recordError, SkippedWalks *walks)
    -> std::optional<QString> {
  const GpgIdLookup lookup = gpgIdLookup(forFile, passStore);
  // A folder's answer depends only on it and the folders above it: kept
  // for every folder climbed, a tree check asks each one record lookup,
  // where climbing again from every folder cost depth squared.
  QStringList climbed;
  // By value: on a hit they come out of walks, which the inserts below
  // may rehash.
  // NOLINTBEGIN(performance-unnecessary-value-param): by value, see above.
  const auto answer = [&climbed, walks, recordError](
                          std::optional<QString> skipped, QString why) {
    // NOLINTEND(performance-unnecessary-value-param)
    if (walks != nullptr) {
      for (const QString &folder : std::as_const(climbed)) {
        walks->insert(folder, {skipped, why});
      }
    }
    if (recordError != nullptr && !why.isEmpty()) {
      *recordError = std::move(why);
    }
    return skipped;
  };
  // The same walk as nearestGpgId(), stopping at the list it finds, and
  // short of the store root: the root's own list has no parent to fall
  // back to, and the signature check refuses it when it is missing. It
  // starts at the folder asked for, not at its nearest existing one: a
  // folder removed together with its list is asked of the record too.
  QString dir = lookup.folder;
  while (dir.startsWith(lookup.storePrefix, kPathCase)) {
    if (walks != nullptr) {
      if (const auto known = walks->constFind(dir);
          known != walks->constEnd()) {
        return answer(known->skipped, known->recordError);
      }
    }
    climbed << dir;
    if (const std::optional<SkippedWalk> found = gpgIdVerdictIn(dir)) {
      return answer(found->skipped, found->recordError);
    }
    const QString parent = QDir::cleanPath(QFileInfo(dir).absolutePath());
    if (parent == dir) {
      break;
    }
    dir = parent;
  }
  return answer(std::nullopt, QString());
}

auto Pass::linkedGpgId(const QString &forFile, const QString &passStore,
                       LinkedWalks *walks) -> std::optional<QString> {
  const GpgIdLookup lookup = gpgIdLookup(forFile, passStore);
  // As in skippedGpgId(): a folder's answer depends only on it and the
  // folders above it, so a tree check climbs each folder once instead of
  // once per folder below it.
  QStringList climbed;
  const auto answer = [&climbed, walks](std::optional<QString> linked) {
    if (walks != nullptr) {
      for (const QString &folder : std::as_const(climbed)) {
        walks->insert(folder, linked);
      }
    }
    return linked;
  };
  // The walk of nearestGpgId(), root included, stopping at the list it
  // finds.
  QDir dir = lookup.start;
  while (dir.exists()) {
    const QString here = QDir::cleanPath(dir.absolutePath());
    if (!isAtOrUnder(here, lookup.storeDir, lookup.storePrefix)) {
      break;
    }
    if (walks != nullptr) {
      // By value: the inserts in answer() may rehash walks.
      if (const auto known = walks->constFind(here);
          known != walks->constEnd()) {
        return answer(std::optional<QString>(*known));
      }
    }
    climbed << here;
    const QFileInfo candidate(dir.absoluteFilePath(".gpg-id"));
    if (isOwnGpgId(candidate)) {
      return answer(std::nullopt);
    }
    if (candidate.isSymLink() || candidate.isJunction()) {
      return answer(candidate.absoluteFilePath());
    }
    if (!dir.cdUp()) {
      break;
    }
  }
  return answer(std::nullopt);
}

namespace {

/// What the Users dialog may preselect for a verified list, given what the
/// generation record says about it.
auto judgedRecipients(GpgIdGeneration::Verdict verdict,
                      const QByteArray &contents, const QString &gpgIdPath,
                      const QString &why) -> Pass::RecipientsForEditing {
  using RecipientsForEditing = Pass::RecipientsForEditing;
  RecipientsForEditing result;
  switch (verdict) {
  case GpgIdGeneration::Verdict::Accepted:
    result.state = RecipientsForEditing::State::Verified;
    result.recipients = Pass::parseRecipients(contents, gpgIdPath);
    break;
  case GpgIdGeneration::Verdict::Rollback:
    // Authentic and this folder's, only older: the recovery goes through
    // this dialog, so it is preselected, with the reason in view.
    result.state = RecipientsForEditing::State::VerifiedRollback;
    result.recipients = Pass::parseRecipients(contents, gpgIdPath);
    result.warning = why;
    break;
  case GpgIdGeneration::Verdict::Unbound:
  case GpgIdGeneration::Verdict::Conflict:
  case GpgIdGeneration::Verdict::WrongFolder:
  case GpgIdGeneration::Verdict::WrongStore:
  case GpgIdGeneration::Verdict::Malformed:
  case GpgIdGeneration::Verdict::RecordUnavailable:
    // Signed, but not shown to be this folder's list, not a list to trust,
    // or nothing to judge it by: preselecting it would sign it in.
    result.state = RecipientsForEditing::State::Rejected;
    result.warning =
        Pass::tr("%1 Nothing is preselected: saving would sign whatever is "
                 "in it. Select the recipients yourself.")
            .arg(why);
    break;
  }
  return result;
}

} // namespace

auto Pass::recipientsForEditing(const QString &dir, const QString &passStore)
    -> RecipientsForEditing {
  RecipientsForEditing result;
  const QString folder = dir.isEmpty() ? QString() : dir;
  const QString gpgIdPath = getGpgIdPath(folder, passStore);
  GpgIdSigner signer(m_settings.gpgExecutable,
                     GpgIdSigner::keysFromSetting(m_settings.passSigningKey));
  signer.setStoreRoot(passStore);
  if (!signer.enabled()) {
    // A list that is there but cannot be read as one (too large, not a
    // regular file, unreadable) is not an empty list: preselecting nothing
    // without a word would let OK write a new list over it, and later
    // re-encryptions drop whoever it named.
    // Read once and parsed from those bytes: a second read could find
    // something else under the name. A link counts as there, dangling too.
    const QFileInfo info(gpgIdPath);
    if (!info.exists() && !info.isSymLink()) {
      result.state = RecipientsForEditing::State::Unsigned;
      return result;
    }
    const std::optional<QByteArray> bytes = Util::readRegularFileInStore(
        passStore, gpgIdPath, Util::kMaxGpgIdBytes);
    if (!bytes) {
      result.state = RecipientsForEditing::State::Rejected;
      result.warning =
          tr("%1 cannot be read as a recipient list (a regular file of at "
             "most %2), so nothing is preselected. Check it before choosing "
             "recipients here: OK writes a new list over it.")
              .arg(gpgIdPath,
                   QLocale().formattedDataSize(Util::kMaxGpgIdBytes));
      return result;
    }
    result.state = RecipientsForEditing::State::Unsigned;
    result.recipients = parseRecipients(*bytes, gpgIdPath);
    const QString misread = passReadsDifferently(*bytes);
    if (!misread.isEmpty()) {
      //: %1 is the list's path, %2 says what is wrong with it.
      result.warning =
          tr("pass reads %1 differently from this dialog (%2), so it may "
             "encrypt to recipients not shown here. QtPass will not encrypt "
             "with it through pass: check the recipients, then OK writes the "
             "list anew.")
              .arg(gpgIdPath, misread);
    }
    return result;
  }
  QString recordError;
  if (const std::optional<QString> skipped =
          skippedGpgId(folder, passStore, &recordError)) {
    // The folder's own list was removed or replaced by a link (or the record
    // that would tell cannot be read): the list the walk found further up
    // was not signed for this folder, so preselecting it would sign it in
    // here with one click.
    result.state = RecipientsForEditing::State::Rejected;
    result.warning =
        recordError.isEmpty()
            ? tr("The recipient list %1 is missing or is not a regular file, "
                 "so nothing is preselected: the list of a parent folder was "
                 "not signed for this one. Select this folder's recipients "
                 "yourself; OK writes and signs a fresh list.")
                  .arg(*skipped)
            : tr("%1 Nothing is preselected: whether %2 was removed cannot "
                 "be told.")
                  .arg(recordError, *skipped);
    return result;
  }
  if (!QFileInfo::exists(gpgIdPath)) {
    // A folder without a list yet (new store, new profile): nothing to
    // verify and nothing to preselect.
    result.state = RecipientsForEditing::State::Verified;
    return result;
  }
  QByteArray contents;
  if (!signer.verifyFile(gpgIdPath, &contents)) {
    result.state = RecipientsForEditing::State::Rejected;
    result.warning =
        tr("The recipient list %1 does not verify against the signing key, "
           "so nothing is preselected: saving would sign whatever is in it. "
           "Select the recipients yourself; OK writes and signs a fresh list.")
            .arg(gpgIdPath);
    return result;
  }
  QString why;
  const GpgIdGeneration::Verdict verdict =
      GpgIdGeneration::accept(gpgIdPath, contents, passStore, &why);
  return judgedRecipients(verdict, contents, gpgIdPath, why);
}

/**
 * @brief How many lists storeIdKnownForAnotherStore() lets gpg verify: it
 * runs while a store opens, and lists that carry a known ID but do not
 * verify can be planted in any number.
 */
static constexpr int kMaxStoreIdVerifications = 8;

auto Pass::storeIdKnownForAnotherStore() -> std::optional<QString> {
  const QString store = m_settings.passStore;
  GpgIdSigner signer(m_settings.gpgExecutable,
                     GpgIdSigner::keysFromSetting(m_settings.passSigningKey));
  signer.setStoreRoot(store);
  if (!signer.enabled() || store.isEmpty()) {
    return std::nullopt;
  }
  // The record once, not once per list: another process can hold its lock
  // for seconds. Unreadable, or an ID for this store: nothing to ask.
  const std::optional<QStringList> shared =
      GpgIdGeneration::idsOfOtherStores(store);
  if (!shared || shared->isEmpty()) {
    return std::nullopt;
  }
  const auto idOf =
      [&shared](const QByteArray &contents) -> std::optional<QString> {
    const std::optional<GpgIdGeneration::Header> header =
        GpgIdGeneration::parse(contents);
    if (!header || !header->store || !shared->contains(*header->store)) {
      return std::nullopt;
    }
    return header->store;
  };
  // The top list first, then the folders': a store can have lists in folders
  // only (`pass init -p`), dot-named ones too, and its lists are refused
  // all the same.
  int verifications = 0;
  const QStringList lists =
      Util::regularFilesUnder(store, {QStringLiteral(".gpg-id")}, nullptr,
                              Util::HiddenEntries::FilesAndFolders);
  for (const QString &gpgIdFile : lists) {
    // The record first, on the bytes as they are: gpg runs only for the
    // rare store that will be asked about.
    const std::optional<QByteArray> bytes =
        Util::readRegularFileInStore(store, gpgIdFile, Util::kMaxGpgIdBytes);
    if (!bytes || !idOf(*bytes)) {
      continue;
    }
    // Asked about only what the signing key vouches for.
    QByteArray verified;
    if (signer.verifyFile(gpgIdFile, &verified)) {
      if (const std::optional<QString> id = idOf(verified)) {
        return id;
      }
    }
    if (++verifications >= kMaxStoreIdVerifications) {
      break;
    }
  }
  return std::nullopt;
}

auto Pass::adoptStoreId(const QString &id) -> bool {
  QString why;
  if (GpgIdGeneration::adoptStoreId(m_settings.passStore, id, &why)) {
    return true;
  }
  if (!why.isEmpty()) {
    emit critical(tr("Cannot update"), why);
  }
  return false;
}

auto Pass::getRecipientList(const QString &for_file, const QString &passStore)
    -> QStringList {
  const QString gpgIdPath = getGpgIdPath(for_file, passStore);
  // The root .gpg-id comes back whatever it is; a link is not a list.
  if (Util::isLinkedFolder(gpgIdPath)) {
    return {};
  }
  const std::optional<QByteArray> bytes =
      Util::readRegularFileInStore(passStore, gpgIdPath, Util::kMaxGpgIdBytes);
  if (!bytes) {
    return {};
  }
  return parseRecipients(*bytes, gpgIdPath);
}

auto Pass::parseRecipients(const QByteArray &contents,
                           const QString &sourceName) -> QStringList {
  QStringList recipients;
  const QString text = QString::fromUtf8(contents);
  for (const QString &line : text.split(QLatin1Char('\n'))) {
    QString recipient = line.split(QLatin1Char('#')).first().trimmed();
    if (recipient.isEmpty()) {
      continue;
    }
    if (!Util::isValidKeyId(recipient)) {
      // Never drop a recipient silently: the list is written back verbatim
      // by UsersDialog, so a skipped line disappears from .gpg-id.
      qCWarning(lcQtPass) << "Skipping unusable recipient in" << sourceName
                          << ":" << recipient;
      continue;
    }
    recipients += recipient;
  }
  return recipients;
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

/* Copyright (C) 2017 Jason A. Donenfeld <Jason@zx2c4.com>. All Rights Reserved.
 */

auto Pass::boundedRandom(quint32 bound) -> quint32 {
  if (bound < 2) {
    return 0;
  }

  quint32 randval;
  // arc4random_uniform-style rejection against modulo bias: drop values
  // below 2^32 % bound, which (1 + ~bound) % bound computes in quint32.
  const quint32 rejectionThreshold = (1 + ~bound) % bound;

  do {
    randval = QRandomGenerator::system()->generate();
  } while (randval < rejectionThreshold);

  return randval % bound;
}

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

auto Pass::pullTimedOut(int timeoutMs) -> QString {
  // The count in a variable first: older lupdate versions lose a tr() with
  // template arguments among its arguments.
  const int seconds = (timeoutMs + 999) / 1000;
  return tr("Git pull did not finish within %n second(s); editing the entry "
            "as it is here.",
            nullptr, seconds);
}
