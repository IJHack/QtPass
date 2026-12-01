// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements GpgIdSigner on top of gpg's `--status-fd` output.
 */
#include "gpgidsigner.h"

#include "executor.h"
#include "util.h"
#include <QCoreApplication>
#include <QFile>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <algorithm>
#include <utility>

#include "qtpasslogging.h"

GpgIdSigner::GpgIdSigner(QString gpgExecutable, QStringList signingKeys,
                         Exec exec)
    : m_gpg(std::move(gpgExecutable)), m_keys(std::move(signingKeys)),
      m_exec(std::move(exec)) {
  if (!m_exec) {
    m_exec = [](const QString &app, const QStringList &args,
                const QString &input, QString *out, QString *err) {
      return Executor::executeBlocking(app, args, input, out, err);
    };
  }
}

auto GpgIdSigner::keysFromSetting(const QString &passSigningKey)
    -> QStringList {
  QStringList keys = passSigningKey.split(QLatin1Char(' '), Qt::SkipEmptyParts);
  // gpg prints fingerprints in upper case in its status lines; accept them
  // typed either way.
  for (QString &key : keys) {
    key = key.toUpper();
  }
  return keys;
}

auto GpgIdSigner::settingOrExported(const QString &passSigningKey) -> QString {
  const QString own = passSigningKey.trimmed();
  if (!own.isEmpty()) {
    return own;
  }
  return QProcessEnvironment::systemEnvironment()
      .value(QStringLiteral("PASSWORD_STORE_SIGNING_KEY"))
      .trimmed();
}

auto GpgIdSigner::run(const QStringList &args, QString *out, QString *err,
                      const QString &input) const -> int {
  return m_exec(m_gpg, args, input, out, err);
}

namespace {
/// One key of a `--list-secret-keys` listing, as haveSecretKey() judges it.
struct Key {
  bool signs = false;   ///< Can sign: valid, `s` capability, secret here.
  bool valid = false;   ///< Not revoked, expired or invalid.
  bool primary = false; ///< A `sec` record, not an `ssb`.
  QString fpr;          ///< Its own fingerprint, from the `fpr` after it.
};

/**
 * @brief Read gpg's `--with-colons --list-secret-keys` output into blocks:
 *        a primary key, then its subkeys.
 * @param out gpg's standard output.
 * @return The blocks, in listing order.
 */
auto signingBlocks(const QString &out) -> QList<QList<Key>> {
  // Records, one per line: a key (sec, or ssb for a subkey) and later its
  // own fpr (an rvk may come between). A user ID is a record of its own,
  // with its colons and line breaks escaped, so nothing a key's owner
  // wrote can pass for either; a search of the whole output for the
  // fingerprint could be fooled by one. A key signs when it can (s in its
  // own capabilities), is not revoked, expired or invalid, and its secret
  // part is here (field 15 is # for a stub).
  QList<QList<Key>> blocks;
  bool awaitingFpr = false;
  const QStringList lines = out.split(QLatin1Char('\n'));
  for (const QString &line : lines) {
    const QStringList fields = line.trimmed().split(QLatin1Char(':'));
    const QString &type = fields.first();
    const bool primary = type == QLatin1String("sec");
    if (primary || type == QLatin1String("ssb")) {
      if (primary) {
        blocks.append(QList<Key>());
      }
      if (blocks.isEmpty()) {
        awaitingFpr = false;
        continue;
      }
      const QString validity = fields.value(1);
      Key k;
      k.primary = primary;
      k.valid = validity != QLatin1String("r") &&
                validity != QLatin1String("e") &&
                validity != QLatin1String("i");
      k.signs = k.valid && fields.value(11).contains(QLatin1Char('s')) &&
                fields.value(14) != QLatin1String("#");
      blocks.last().append(k);
      awaitingFpr = true;
    } else if (type == QLatin1String("fpr") && awaitingFpr) {
      blocks.last().last().fpr = fields.value(9);
      awaitingFpr = false;
    }
  }
  return blocks;
}

/**
 * @brief Whether @p blocks hold a secret key that signs as @p key.
 * @param blocks The listing, as signingBlocks() reads it.
 * @param key The configured key's fingerprint.
 * @return Whether gpg can sign with @p key here.
 */
auto signsWith(const QList<QList<Key>> &blocks, const QString &key) -> bool {
  // Configured as a subkey, that subkey must sign. Configured as a primary
  // key, gpg's --local-user picks a signing key from its whole block, so
  // the primary or any of its subkeys will do.
  for (const QList<Key> &block : std::as_const(blocks)) {
    // A revoked or expired primary key takes its subkeys with it.
    if (block.isEmpty() || !block.first().valid) {
      continue;
    }
    for (const Key &k : block) {
      if (k.fpr.compare(key, Qt::CaseInsensitive) != 0) {
        continue;
      }
      if (k.signs) {
        return true;
      }
      if (k.primary && std::any_of(block.cbegin(), block.cend(),
                                   [](const Key &sub) { return sub.signs; })) {
        return true;
      }
    }
  }
  return false;
}
} // namespace

auto GpgIdSigner::haveSecretKey() const -> bool {
  if (!enabled()) {
    return false;
  }
  // Only the first key signs (see sign()), so only its secret key matters:
  // a usable second key would let Init start and fail at the signature.
  const QString &key = m_keys.first();
  QString out;
  const int rc =
      run({QStringLiteral("--with-colons"), QStringLiteral("--fixed-list-mode"),
           QStringLiteral("--list-secret-keys"), QStringLiteral("--"), key},
          &out);
  if (rc != 0) {
    qCDebug(lcQtPass) << "GPG list-secret-keys failed with code:" << rc;
    return false;
  }
  return signsWith(signingBlocks(out), key);
}

auto GpgIdSigner::sign(const QString &gpgIdFile, const QByteArray &contents,
                       QString *error) const -> bool {
  if (!enabled()) {
    return true;
  }
  if (m_keys.size() > 1) {
    qCDebug(lcQtPass)
        << "Multiple signing keys configured; using only the first key:"
        << m_keys.first();
  }
  // The executor feeds stdin as UTF-8 text (see verify()).
  const QString text = QString::fromUtf8(contents);
  if (text.toUtf8() != contents) {
    if (error)
      *error = QCoreApplication::translate(
          "GpgIdSigner", "the recipient list is not valid UTF-8");
    return false;
  }
  QTemporaryDir scratch;
  if (!scratch.isValid()) {
    if (error)
      *error = scratch.errorString();
    return false;
  }
  const QString output = scratch.filePath(QStringLiteral("sig"));
  // --local-user, not --default-key: without that secret key gpg would
  // print "all values passed to '--default-key' ignored", sign with
  // whatever secret key it has and exit 0.
  const int rc = run(
      {QStringLiteral("--local-user"), m_keys.first(), QStringLiteral("--yes"),
       QStringLiteral("--detach-sign"), QStringLiteral("--output"),
       Executor::translatePathForWsl(output, m_gpg), QStringLiteral("-")},
      nullptr, error, text);
  if (rc != 0) {
    qCDebug(lcQtPass) << "GPG signing failed with code:" << rc;
    return false;
  }
  QFile signature(output);
  if (!signature.open(QIODevice::ReadOnly) || signature.size() <= 0) {
    if (error)
      *error =
          QCoreApplication::translate("GpgIdSigner", "gpg wrote no signature");
    return false;
  }
  const QByteArray bytes = signature.readAll();
  signature.close();
  // Checked before it is placed: a signature by any key but the configured
  // ones (an older gpg, a wrapper, a smartcard picking its own) is not
  // written, and the one there, if any, stays.
  // The signature is in this call's own scratch folder, outside the store:
  // checked by a copy of this signer without the store root.
  GpgIdSigner scratchSigner = *this;
  scratchSigner.m_storeRoot.clear();
  if (!scratchSigner.verify(contents, output)) {
    if (error)
      *error = QCoreApplication::translate(
          "GpgIdSigner",
          "the new signature does not verify as one of the signing keys");
    return false;
  }
  return Util::writeFileReplacing(gpgIdFile + QStringLiteral(".sig"), bytes,
                                  true, error);
}

auto GpgIdSigner::validSigFingerprints(const QString &statusOutput)
    -> QStringList {
  static const QRegularExpression re(
      // 40 hex for v4 keys, 64 for v5/v6 (gpg 2.5+), either position.
      R"(^\[GNUPG:\] VALIDSIG ([A-F0-9]{40}(?:[A-F0-9]{24})?) .* )"
      R"(([A-F0-9]{40}(?:[A-F0-9]{24})?)\r?$)",
      QRegularExpression::MultilineOption);
  // gpg reports a signature by a revoked key as REVKEYSIG plus KEYREVOKED,
  // and still prints VALIDSIG and exits 0. A signing key revoked because it
  // was compromised must not vouch for a recipient list, so a signature
  // whose block (from one NEWSIG to the next) says so does not count. One
  // by an expired key does, as gpg calls it a good signature: expiry is not
  // compromise, and pass accepts it too.
  static const QRegularExpression revoked(
      QStringLiteral(R"(^\[GNUPG:\] (?:REVKEYSIG|KEYREVOKED)\b)"),
      QRegularExpression::MultilineOption);
  static const QRegularExpression newSig(
      QStringLiteral(R"(^\[GNUPG:\] NEWSIG\b)"),
      QRegularExpression::MultilineOption);
  const QRegularExpressionMatch m = re.match(statusOutput);
  if (!m.hasMatch()) {
    return {};
  }
  const qsizetype from =
      statusOutput.lastIndexOf(newSig, m.capturedStart()) < 0
          ? 0
          : statusOutput.lastIndexOf(newSig, m.capturedStart());
  const qsizetype to = statusOutput.indexOf(newSig, m.capturedEnd());
  const QString block = statusOutput.mid(from, to < 0 ? -1 : to - from);
  if (revoked.match(block).hasMatch()) {
    return {};
  }
  return {m.captured(1), m.captured(2)};
}

auto GpgIdSigner::readOwnFile(const QString &path, qint64 maxBytes) const
    -> std::optional<QByteArray> {
  return m_storeRoot.isEmpty()
             ? Util::readRegularFile(path, maxBytes)
             : Util::readRegularFileInStore(m_storeRoot, path, maxBytes);
}

auto GpgIdSigner::verify(const QByteArray &contents,
                         const QString &signatureFile) const -> bool {
  m_refusal.clear();
  if (!enabled()) {
    return true;
  }
  // The executor feeds stdin as UTF-8 text. A .gpg-id is one: key IDs,
  // fingerprints, e-mail addresses, comments. Bytes that would not survive
  // the round trip cannot be verified faithfully, so they are not verified
  // at all rather than as something else.
  const QString text = QString::fromUtf8(contents);
  if (text.toUtf8() != contents) {
    qCDebug(lcQtPass) << "Refusing to verify" << signatureFile
                      << ": the signed file is not valid UTF-8";
    return false;
  }
  // git signs a commit or tag the same way a .gpg-id is signed: a detached
  // signature over the object without its own signature header. With
  // pass.signcommits (or commit.gpgsign) the signing key signs QtPass's
  // commits, so such a commit and its signature could be pushed as .gpg-id and
  // .gpg-id.sig and would verify here as a signed recipient list - whose lines
  // (the commit's headers and message, part of which can be a pushed entry
  // name) then become recipients. A commit begins "tree <hash>" and a tag
  // "object <hash>"; refuse either before gpg is asked.
  static const QRegularExpression commitOrTag(
      QStringLiteral(R"(\A(?:tree|object) [0-9a-f]{40}(?:[0-9a-f]{24})?\n)"));
  if (commitOrTag.match(text).hasMatch()) {
    qCDebug(lcQtPass) << "Refusing to verify" << signatureFile
                      << ": the signed data is a git commit or tag object";
    return false;
  }
  // Same for the signature: a valid pair replayed from elsewhere through two
  // links is not this folder's list.
  if (Util::isLinkedFolder(signatureFile)) {
    qCDebug(lcQtPass) << "Refusing to verify" << signatureFile
                      << ": the signature file is a link";
    return false;
  }
  // Read as a regular file of bounded size, as the list itself is, and
  // give gpg a copy of those bytes: a FIFO planted under the name would
  // block gpg, and the GUI thread waiting for it, a sparse file of
  // gigabytes would be read whole, and either could be swapped in between
  // a check of the name and gpg opening it.
  const std::optional<QByteArray> signature =
      readOwnFile(signatureFile, kMaxSignatureBytes);
  if (!signature) {
    qCDebug(lcQtPass) << "Refusing to verify" << signatureFile
                      << ": not a regular file of at most" << kMaxSignatureBytes
                      << "bytes";
    return false;
  }
  QTemporaryDir scratch;
  if (!scratch.isValid()) {
    return false;
  }
  const QString copy = scratch.filePath(QStringLiteral("sig"));
  {
    QFile file(copy);
    if (!file.open(QIODevice::WriteOnly) ||
        file.write(*signature) != signature->size()) {
      return false;
    }
  }
  QString out;
  const QString sig = Executor::translatePathForWsl(copy, m_gpg);
  // "-" makes gpg read the signed data from stdin: the bytes we hold.
  // --batch stops at the first bad signature; without it gpg checked every
  // packet in the file, each against the key it names, however slow.
  // --trust-model pgp, whatever gpg.conf says: under `trust-model always`
  // gpg skips the trust check that reports KEYREVOKED, so a revoked key that
  // has also expired came back as merely expired (EXPKEYSIG) and its
  // signature counted. The model changes no verdict on the signature
  // itself, only which notes gpg adds to it. --no-auto-check-trustdb: a
  // keyring kept under another model would otherwise have its trustdb
  // rebuilt on the first such call; the revoked flag comes from the key
  // block, not from that computation.
  const int rc =
      run({QStringLiteral("--batch"), QStringLiteral("--trust-model=pgp"),
           QStringLiteral("--no-auto-check-trustdb"),
           QStringLiteral("--verify"), QStringLiteral("--status-fd=1"),
           QStringLiteral("--"), sig, QStringLiteral("-")},
          &out, nullptr, text);
  if (rc != 0) {
    qCDebug(lcQtPass) << "GPG verify failed with code:" << rc;
    return false;
  }
  const QStringList fingerprints = validSigFingerprints(out);
  for (const QString &key : m_keys) {
    if (fingerprints.contains(key)) {
      return heldByOneKey(fingerprints.value(0));
    }
  }
  return false;
}

auto GpgIdSigner::heldByOneKey(const QString &signingFingerprint) const
    -> bool {
  // A list-filter in gpg.conf hides key blocks from the listing, also with
  // --with-colons, and could hide the second one: one given here replaces
  // it and selects every key. The rest of gpg.conf stays, so the keyrings
  // listed are those the verification read. A gpg older than 2.4 knows no
  // --list-filter, and so none in gpg.conf either: listed without it.
  const QStringList listArgs{
      QStringLiteral("--batch"), QStringLiteral("--with-colons"),
      QStringLiteral("--list-keys"), QStringLiteral("--"), signingFingerprint};
  QString listing;
  QString listErr;
  int rc = run(QStringList{QStringLiteral("--list-filter"),
                           QStringLiteral("select=key_size>0")} +
                   listArgs,
               &listing, &listErr, QString());
  if (rc != 0 && listErr.contains(QLatin1String("list-filter"))) {
    listing.clear();
    rc = run(listArgs, &listing, nullptr, QString());
  }
  if (rc != 0) {
    qCDebug(lcQtPass) << "Refusing the signature: gpg cannot list the key"
                      << signingFingerprint;
    return false;
  }
  // Each block by its first user ID, or its key ID when it has none.
  QStringList holders;
  bool named = true;
  for (const QString &line : listing.split(QLatin1Char('\n'))) {
    const QStringList field = line.split(QLatin1Char(':'));
    if (field.value(0) == QLatin1String("pub")) {
      holders << field.value(4);
      named = false;
    } else if (field.value(0) == QLatin1String("uid") && !named &&
               !holders.isEmpty()) {
      holders.last() = QStringLiteral("%1 (%2)").arg(
          Util::displayable(field.value(9)), holders.last());
      named = true;
    }
  }
  if (holders.size() != 1) {
    qCDebug(lcQtPass) << "Refusing the signature:" << holders.size()
                      << "key blocks hold the signing key"
                      << signingFingerprint;
    if (holders.size() > 1) {
      m_refusal =
          QCoreApplication::translate(
              "GpgIdSigner",
              "The signing key %1 is held by more than one key: %2. "
              "gpg may judge a signature by any of them, so no "
              "signed recipient list is accepted. A key that holds "
              "someone else's signing key as a subkey was made to "
              "do so: look at it, and delete it if you did not "
              "expect it.")
              .arg(signingFingerprint, holders.join(QStringLiteral(", ")));
    }
    return false;
  }
  return true;
}

auto GpgIdSigner::verifyFile(const QString &gpgIdFile,
                             QByteArray *contents) const -> bool {
  // A link under the name is not the store's .gpg-id, whatever it points
  // to and however well that is signed.
  if (Util::isLinkedFolder(gpgIdFile)) {
    contents->clear();
    return false;
  }
  // Read as the regular file it is and bounded: a FIFO would block, a
  // sparse file of gigabytes be read whole, before any signature is checked.
  std::optional<QByteArray> bytes =
      readOwnFile(gpgIdFile, Util::kMaxGpgIdBytes);
  if (!bytes) {
    contents->clear();
    return false;
  }
  *contents = *std::move(bytes);
  return verify(*contents, gpgIdFile + QStringLiteral(".sig"));
}
