// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief GpgIdSigner, which signs a store's `.gpg-id` and verifies an existing
 * `.gpg-id.sig` against the configured signing keys.
 */
#ifndef SRC_GPGIDSIGNER_H_
#define SRC_GPGIDSIGNER_H_

#include <QString>
#include <QStringList>
#include <functional>
#include <optional>

/**
 * @class GpgIdSigner
 * @ingroup keys
 * @brief The detached signature on a store's `.gpg-id`: whether the
 * configured signing key is usable, signing the file, and checking that an
 * existing `.gpg-id.sig` was made by one of the configured keys.
 *
 * Every gpg run goes through the @c Exec given at construction, so the
 * re-encryption worker can hand in its cancellable runner and tests a fake.
 * With no signing keys configured signing is off and verification passes:
 * `pass` itself only checks signatures when `PASSWORD_STORE_SIGNING_KEY` is
 * set.
 */
class GpgIdSigner {
public:
  /**
   * @brief Most bytes of a .gpg-id.sig verify() hands to gpg.
   *
   * A detached signature is well under a KiB; one by a 16384-bit RSA key,
   * armored, about 3 KiB. The cap also bounds gpg's work: it checks every
   * signature packet in the file, and one made with a key built to be slow
   * (a huge public exponent) takes seconds each. 64 KiB held enough of
   * them to freeze %QtPass for minutes (scan ANT-2026-XQUAU1HG); 4 KiB holds
   * two.
   */
  static constexpr qint64 kMaxSignatureBytes = qint64{4} * 1024;

  /**
   * @brief Blocking process runner: Executor::executeBlocking()'s shape.
   * @return The exit code, or -1 when the process could not run.
   */
  using Exec =
      std::function<int(const QString &app, const QStringList &args,
                        const QString &input, QString *out, QString *err)>;

  /**
   * @brief Create a signer.
   * @param gpgExecutable The gpg binary; a `wsl ` prefix routes file paths
   *        through wslpath.
   * @param signingKeys Full fingerprints from the settings (40 hex characters
   *        for v4 keys, 64 for v5/v6), as pass's PASSWORD_STORE_SIGNING_KEY
   *        requires: gpg reports fingerprints in its KEY_CONSIDERED and
   *        VALIDSIG status lines, so a short key ID would never pass
   *        haveSecretKey() or verify(). The first one signs, any of them
   *        verifies.
   * @param exec Process runner; Executor::executeBlocking() when empty.
   */
  GpgIdSigner(QString gpgExecutable, QStringList signingKeys,
              Exec exec = Exec());

  /**
   * @brief The store the lists and signatures this signer reads belong to.
   *
   * With a root set, verify() and verifyFile() read their files with
   * Util::readRegularFileInStore(): no folder on the way down from the
   * store is followed, so none swapped for a link between a check and the
   * read leads to another folder's list. Without one, only the last part
   * of the name is not followed (Util::readRegularFile()).
   * @param root The store root as configured.
   */
  void setStoreRoot(const QString &root) { m_storeRoot = root; }

  /**
   * @brief Split the settings value into keys, upper-cased the way gpg
   * prints fingerprints.
   * @param passSigningKey The space-separated setting.
   * @return The keys, without empties.
   */
  static auto keysFromSetting(const QString &passSigningKey) -> QStringList;

  /**
   * @brief The signing key to use: the setting, or with none set, the
   *        PASSWORD_STORE_SIGNING_KEY exported for pass.
   *
   * pass checks `.gpg-id.sig` against that variable. QtPass removed it from
   * the environment of every pass it ran whenever its own setting was
   * empty, and checked nothing itself: a list someone appended their key to
   * was used without a word. An exported key now counts as the setting.
   * @param passSigningKey The setting.
   * @return The setting when it names a key, else the exported variable;
   *         empty when neither does.
   */
  static auto settingOrExported(const QString &passSigningKey) -> QString;

  /**
   * @brief Whether any signing key is configured at all.
   * @return true when sign() will do something.
   */
  auto enabled() const -> bool { return !m_keys.isEmpty(); }

  /**
   * @brief The keys this signer was given.
   * @return The list from the constructor.
   */
  auto keys() const -> const QStringList & { return m_keys; }
  /**
   * @brief Why the last verify() refused a signature gpg called good, for
   *        the user: the signing key held by more than one key block, with
   *        their names and what to do. Empty for any other outcome.
   * @return The explanation, translated.
   */
  auto refusal() const -> QString { return m_refusal; }

  /**
   * @brief Whether gpg has the secret key that sign() will use, i.e. the
   * first configured key. Configured as a subkey, that subkey must sign;
   * as a primary key, it or one of its subkeys (gpg's --local-user picks
   * one). Signing means able to, not revoked or expired, and with the
   * secret part present (not a stub).
   * @return true when signing can work; false when no key is configured.
   */
  auto haveSecretKey() const -> bool;

  /**
   * @brief Write `<file>.sig`, a detached signature by the first key over
   * @p contents, the bytes the caller just wrote as @p gpgIdFile.
   *
   * gpg signs what it is fed on stdin, not what is under the file's name by
   * the time it reads it (a co-writer of the store could have swapped the
   * list between the write and the signing, and the user's key would have
   * vouched for theirs), and writes the signature into a directory of
   * QtPass's own; the signature then goes next to the list through
   * Util::writeFileReplacing(), never by opening the `.sig` name.
   *
   * Only the first key signs, as `--local-user`: gpg then fails when that
   * secret key is missing, where `--default-key` would quietly sign with
   * another one. The new signature is verified against @p contents the way
   * verify() does before it is placed; one that is not by a configured key
   * is not written.
   * @param gpgIdFile The `.gpg-id` the signature is for; `<gpgIdFile>.sig`
   *        is written.
   * @param contents The exact bytes of that file, as written. UTF-8 text,
   *        as a recipient list is; anything else is refused, as verify()
   *        refuses it.
   * @param error Receives gpg's stderr, or the reason, when it fails.
   * @return true when the signature is in place and verified. Does nothing
   *         and returns true when no key is configured.
   */
  auto sign(const QString &gpgIdFile, const QByteArray &contents,
            QString *error = nullptr) const -> bool;

  /**
   * @brief Check a detached signature against the given bytes: gpg must
   * report a VALIDSIG whose key or primary-key fingerprint is one of the
   * configured keys.
   *
   * The data goes to gpg on stdin, so the caller verifies exactly the bytes
   * it is about to use as the recipient list; verifying a path and reading
   * it again afterwards would let anyone who can write to the store swap
   * the file in between (#1842).
   * @param contents The `.gpg-id` bytes.
   * @param signatureFile The `.gpg-id.sig` next to it.
   * @return true when the signature is good, or when no key is configured.
   */
  auto verify(const QByteArray &contents, const QString &signatureFile) const
      -> bool;

  /**
   * @brief Read @p gpgIdFile and verify it against `<file>.sig`.
   * @param gpgIdFile The `.gpg-id`.
   * @param contents Receives the bytes that were verified, so the caller can
   *        parse those and nothing else.
   * @return true when the signature is good, or when no key is configured.
   *         false when the file cannot be read.
   */
  auto verifyFile(const QString &gpgIdFile, QByteArray *contents) const -> bool;

  /**
   * @brief Pick the fingerprints out of gpg's `--status-fd` VALIDSIG line.
   * @param statusOutput gpg's status output.
   * @return The signing key's fingerprint and the primary key's fingerprint,
   *         or an empty list when there is no VALIDSIG, or when gpg says the
   *         key that made that signature is revoked (REVKEYSIG, KEYREVOKED).
   */
  static auto validSigFingerprints(const QString &statusOutput) -> QStringList;

private:
  /**
   * @brief Whether exactly one key block holds the key that made a
   *        signature.
   *
   * gpg judges a signature by the block it picks for the signing key, and
   * reports a revocation only for that block. Someone holding a revoked
   * signing key's secret could bind it as a subkey of their own key: gpg
   * could then pick their block, where it is not revoked, and call the
   * signature good. A signing key two blocks hold is refused, as a
   * recipient line two blocks hold is (Pass::keyLinesHeldTwice()).
   * @param signingFingerprint The fingerprint VALIDSIG names first.
   * @return true when gpg lists one block for it; false for none, more, or
   *         when gpg cannot list.
   */
  auto heldByOneKey(const QString &signingFingerprint) const -> bool;

  /** @brief The gpg executable, as configured. */
  QString m_gpg;
  /**
   * @brief The configured signing keys. The first one signs; a signature by
   * any of them verifies.
   */
  QStringList m_keys;
  /// See refusal(); set by the last verify().
  mutable QString m_refusal;
  /**
   * @brief Read a list or signature of the store: under m_storeRoot when
   *        set (see setStoreRoot()).
   * @param path The file.
   * @param maxBytes The most bytes accepted.
   * @return The contents, or nothing when it cannot be read that way.
   */
  [[nodiscard]] auto readOwnFile(const QString &path, qint64 maxBytes) const
      -> std::optional<QByteArray>;
  /** @brief See setStoreRoot(); empty when not set. */
  QString m_storeRoot;
  /** @brief How gpg is run; replaced by a fake in the unit tests. */
  Exec m_exec;

  /**
   * @brief Run gpg with @p args through m_exec.
   * @param args Arguments for gpg.
   * @param out If non-null, receives stdout.
   * @param err If non-null, receives stderr.
   * @param input Data for gpg's stdin; empty for none.
   * @return gpg's exit code.
   */
  auto run(const QStringList &args, QString *out = nullptr,
           QString *err = nullptr, const QString &input = QString()) const
      -> int;
};

#endif // SRC_GPGIDSIGNER_H_
