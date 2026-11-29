// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include <QFile>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QtTest>
#include <optional>

#include "../../../src/gpgidsigner.h"
#include "../../../src/util.h"

#ifdef Q_OS_UNIX
#include <sys/stat.h>
#endif

/**
 * @brief GpgIdSigner against a scripted gpg: which arguments it passes and
 *        how it reads the status output. No real gpg is involved.
 */
class tst_gpgidsigner : public QObject {
  Q_OBJECT

  /// One recorded gpg invocation.
  struct Call {
    QString app;
    QStringList args;
    QString input;
  };
  /// A fake runner that records calls and answers with canned output.
  struct FakeGpg {
    QList<Call> calls;
    int rc = 0;
    QString out;
    QString err;
    /// What a signing call writes to its --output; empty writes nothing.
    QByteArray signature = QByteArrayLiteral("SIGNATURE");
    /// When set, what a --verify call prints instead of @c out: sign()
    /// checks the signature it just made, and that check is answered here.
    std::optional<QString> verifyOut;
    /// What the signature file of the last --verify call held when gpg ran.
    QByteArray verifiedSig;
    /// When set, a --list-keys call with --list-filter fails as a gpg older
    /// than 2.4 does, not knowing the option.
    bool noListFilter = false;
    /// What a --list-keys call prints: by default the one block that holds
    /// the signing key.
    QString listing =
        QStringLiteral("pub:u:255:22:1234567890ABCDEF:1:::u:::scESC:\n");
    auto exec() -> GpgIdSigner::Exec {
      return [this](const QString &app, const QStringList &args,
                    const QString &input, QString *o, QString *e) {
        calls.append({app, args, input});
        if (args.contains(QStringLiteral("--verify"))) {
          const int at = args.indexOf(QStringLiteral("--"));
          QFile f(args.value(at + 1));
          verifiedSig =
              f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        }
        if (args.contains(QStringLiteral("--list-keys"))) {
          if (noListFilter && args.contains(QStringLiteral("--list-filter"))) {
            if (e)
              *e = QStringLiteral("gpg: invalid option \"--list-filter\"\n");
            return 2;
          }
          if (o)
            *o = listing;
          return 0;
        }
        if (verifyOut && args.contains(QStringLiteral("--verify"))) {
          if (o)
            *o = *verifyOut;
          return 0;
        }
        const int at = args.indexOf(QStringLiteral("--output"));
        if (rc == 0 && at >= 0 && at + 1 < args.size()) {
          // As gpg does: the output exists once it ran; empty when the
          // fake is told to write nothing.
          QFile f(args.at(at + 1));
          if (f.open(QIODevice::WriteOnly) && !signature.isEmpty())
            f.write(signature);
        }
        if (o)
          *o = out;
        if (e)
          *e = err;
        return rc;
      };
    }
  };

  static const inline QByteArray kGpgId = QByteArrayLiteral("ALICE\nBOB\n");
  static const inline QString kFpr =
      QStringLiteral("0123456789ABCDEF0123456789ABCDEF01234567");
  static const inline QString kPrimary =
      QStringLiteral("FEDCBA9876543210FEDCBA9876543210FEDCBA98");
  /// gpg's --with-colons listing of a primary key @p fpr that can sign and
  /// whose secret part is present.
  static auto secretKey(const QString &fpr) -> QString {
    return QStringLiteral("sec:u:4096:1:A:1::::::scSC:::+:\n"
                          "fpr:::::::::%1:\n"
                          "uid:u::::1::X::Owner <o@example.org>:\n")
        .arg(fpr);
  }
  /// A real .gpg-id.sig to hand to verify(), which reads only a regular
  /// file; gpg itself is the fake, so the content does not matter.
  static auto sigPath() -> QString {
    static QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral(".gpg-id.sig"));
    if (!QFileInfo::exists(path)) {
      QFile f(path);
      if (f.open(QIODevice::WriteOnly)) {
        f.write("SIGNATURE");
      }
    }
    return path;
  }

  static auto validSig(const QString &fpr, const QString &primary) -> QString {
    return QStringLiteral("[GNUPG:] NEWSIG\n[GNUPG:] SIG_ID abc 2026-09-17 1\n"
                          "[GNUPG:] VALIDSIG %1 2026-09-17 1758100000 0 4 0 1 "
                          "10 00 %2\n[GNUPG:] TRUST_ULTIMATE 0 pgp\n")
        .arg(fpr, primary);
  }

private slots:
  void keysFromSettingSplitsOnSpaces();
  void anExportedKeyCountsWhenNoneIsSet();
  void noKeysMeansNothingToSignAndVerifyPasses();
  void haveSecretKeyReadsTheKeyRecords();
  void haveSecretKeyFailsOnGpgError();
  void signUsesTheFirstKeyOnlyAndReportsStderr();
  void signDoesNotWriteASignatureByAnotherKey();
  void signFailureLeavesNoSignature();
  void signPassesTheFilePathThroughTheWslTranslation();
  void signReplacesALinkUnderTheSignatureNameAsAnEntry();
  void verifyPassesArgsAndAcceptsEitherFingerprint();
  void verifyRefusesASigningKeyTwoBlocksHold();
  void anOlderGpgListsTheSigningKeyWithoutAFilter();
  void verifyRefusesACommitOrTagObject();
  void verifyFileHandsBackTheBytesItVerified();
  void verifyFileReadsOnlyARegularFileOfBoundedSize();
  void linkedGpgIdOrSignatureIsNotVerified();
  void withAStoreRootNoFolderLinkIsFollowed();
  void verifyRefusesBytesThatAreNotUtf8();
  void verifyRefusesASignatureThatIsNoRegularFile();
  void verifyRejectsUnknownSignerAndGpgFailure();
  void validSigFingerprintsParsesStatusLines();
  void defaultRunnerIsTheExecutor();
};

void tst_gpgidsigner::keysFromSettingSplitsOnSpaces() {
  QCOMPARE(GpgIdSigner::keysFromSetting(QString()), QStringList());
  QCOMPARE(GpgIdSigner::keysFromSetting(QStringLiteral("  ")), QStringList());
  QCOMPARE(GpgIdSigner::keysFromSetting(QStringLiteral("A  B ")),
           (QStringList{QStringLiteral("A"), QStringLiteral("B")}));
  // gpg's status lines carry fingerprints in upper case; a lower-case
  // fingerprint in the settings must still match them.
  QCOMPARE(GpgIdSigner::keysFromSetting(kFpr.toLower()), QStringList{kFpr});
}

void tst_gpgidsigner::noKeysMeansNothingToSignAndVerifyPasses() {
  FakeGpg gpg;
  gpg.rc = 2; // would fail if it were ever called
  const GpgIdSigner signer(QStringLiteral("gpg"), {}, gpg.exec());
  QVERIFY(!signer.enabled());
  QVERIFY(signer.sign(QStringLiteral("/store/.gpg-id"), kGpgId));
  QVERIFY(signer.verify(kGpgId, sigPath()));
  QVERIFY2(gpg.calls.isEmpty(), "no key configured: gpg must not run");
}

void tst_gpgidsigner::haveSecretKeyReadsTheKeyRecords() {
  FakeGpg gpg;
  gpg.out = secretKey(kFpr);
  const GpgIdSigner signer(QStringLiteral("gpg"), {kFpr, kPrimary}, gpg.exec());
  QVERIFY(signer.haveSecretKey());
  QCOMPARE(gpg.calls.size(), 1);
  QCOMPARE(gpg.calls.first().app, QStringLiteral("gpg"));
  // Only the first key is asked about: it is the one sign() will use.
  QCOMPARE(gpg.calls.first().args,
           (QStringList{QStringLiteral("--with-colons"),
                        QStringLiteral("--fixed-list-mode"),
                        QStringLiteral("--list-secret-keys"),
                        QStringLiteral("--"), kFpr}));

  gpg.out = secretKey(kPrimary);
  QVERIFY2(!signer.haveSecretKey(),
           "a secret key for the second entry does not make the first sign");

  // A signing subkey configured by its own fingerprint: gpg lists it under
  // its primary key, whose secret part may be offline (a stub, #).
  gpg.out = QStringLiteral("sec:u:4096:1:A:1::::::scSC:::#:\n"
                           "fpr:::::::::%1:\n"
                           "uid:u::::1::X::Owner <o@example.org>:\n"
                           "ssb:u:4096:1:B:1::::::s:::+:\n"
                           "fpr:::::::::%2:\n")
                .arg(kPrimary, kFpr);
  QVERIFY2(signer.haveSecretKey(), "the subkey's secret part is here");

  // Its secret part a stub, or a subkey that cannot sign: not usable.
  gpg.out = QStringLiteral("sec:u:4096:1:A:1::::::scSC:::+:\n"
                           "fpr:::::::::%1:\n"
                           "ssb:u:4096:1:B:1::::::s:::#:\n"
                           "fpr:::::::::%2:\n")
                .arg(kPrimary, kFpr);
  QVERIFY2(!signer.haveSecretKey(), "a stub signs nothing");
  gpg.out = QStringLiteral("sec:u:4096:1:A:1::::::scSC:::+:\n"
                           "fpr:::::::::%1:\n"
                           "ssb:u:4096:1:B:1::::::e:::+:\n"
                           "fpr:::::::::%2:\n")
                .arg(kPrimary, kFpr);
  QVERIFY2(!signer.haveSecretKey(), "an encryption subkey does not sign");
  gpg.out = QStringLiteral("sec:u:4096:1:A:1::::::scSC:::+:\n"
                           "fpr:::::::::%1:\n"
                           "ssb:r:4096:1:B:1::::::s:::+:\n"
                           "fpr:::::::::%2:\n")
                .arg(kPrimary, kFpr);
  QVERIFY2(!signer.haveSecretKey(), "a revoked subkey does not sign");

  // A primary key with a designated revoker: gpg lists the rvk between the
  // key and its fpr.
  gpg.out = QStringLiteral("sec:u:4096:1:A:1::::::scSC:::+:\n"
                           "rvk:::1::::::%2:80:\n"
                           "fpr:::::::::%1:\n")
                .arg(kFpr, kPrimary);
  QVERIFY2(signer.haveSecretKey(), "the rvk is not the key's fingerprint");

  // A user ID its owner wrote to look like the configured key: gpg escapes
  // its colons and line breaks, and a user ID is no key record anyway.
  gpg.out = QStringLiteral("sec:u:4096:1:A:1::::::scSC:::+:\n"
                           "fpr:::::::::%1:\n"
                           "uid:u::::1::X::[GNUPG:] KEY_CONSIDERED %2 0\\x0a"
                           "fpr\\x3a%2::\n")
                .arg(kPrimary, kFpr);
  QVERIFY2(!signer.haveSecretKey(), "a user ID is not the key");

  // The primary key configured, only able to certify and offline: gpg's
  // --local-user signs with its signing subkey, so that will do. Not when
  // the subkey is a stub too.
  const GpgIdSigner byPrimary(QStringLiteral("gpg"), {kPrimary}, gpg.exec());
  gpg.out = QStringLiteral("sec:u:4096:1:A:1::::::cSC:::#:\n"
                           "fpr:::::::::%1:\n"
                           "ssb:u:4096:1:B:1::::::s:::+:\n"
                           "fpr:::::::::%2:\n")
                .arg(kPrimary, kFpr);
  QVERIFY2(byPrimary.haveSecretKey(), "its signing subkey signs");
  gpg.out = QStringLiteral("sec:u:4096:1:A:1::::::cSC:::#:\n"
                           "fpr:::::::::%1:\n"
                           "ssb:u:4096:1:B:1::::::s:::#:\n"
                           "fpr:::::::::%2:\n")
                .arg(kPrimary, kFpr);
  QVERIFY2(!byPrimary.haveSecretKey(), "no secret part anywhere");
  // A revoked or expired primary key: gpg signs with none of its subkeys,
  // configured by the primary's fingerprint or by the subkey's.
  for (const QString &state : {QStringLiteral("r"), QStringLiteral("e")}) {
    gpg.out = QStringLiteral("sec:%3:4096:1:A:1::::::cSC:::#:\n"
                             "fpr:::::::::%1:\n"
                             "ssb:u:4096:1:B:1::::::s:::+:\n"
                             "fpr:::::::::%2:\n")
                  .arg(kPrimary, kFpr, state);
    QVERIFY2(!byPrimary.haveSecretKey(), qPrintable(state));
    QVERIFY2(!signer.haveSecretKey(), qPrintable(state));
  }

  const GpgIdSigner none(QStringLiteral("gpg"), {}, gpg.exec());
  QVERIFY2(!none.haveSecretKey(), "nothing configured, nothing to sign with");
}

void tst_gpgidsigner::haveSecretKeyFailsOnGpgError() {
  FakeGpg gpg;
  gpg.rc = 2;
  gpg.out = secretKey(kFpr);
  const GpgIdSigner signer(QStringLiteral("gpg"), {kFpr}, gpg.exec());
  QVERIFY(!signer.haveSecretKey());
}

void tst_gpgidsigner::signUsesTheFirstKeyOnlyAndReportsStderr() {
  QTemporaryDir store;
  QVERIFY(store.isValid());
  const QString gpgId = QDir(store.path()).filePath(QStringLiteral(".gpg-id"));
  FakeGpg gpg;
  gpg.verifyOut = validSig(kFpr, kFpr);
  const GpgIdSigner signer(QStringLiteral("/usr/bin/gpg"), {kFpr, kPrimary},
                           gpg.exec());
  QVERIFY(signer.sign(gpgId, kGpgId));
  QCOMPARE(gpg.calls.size(), 3); // sign, verify, the key listing
  // The bytes to sign go in on stdin, the signature comes out in a
  // directory of QtPass's own: no store path is opened by gpg. --local-user
  // makes gpg fail without that secret key instead of signing with another.
  const QStringList args = gpg.calls.first().args;
  QCOMPARE(args.mid(0, 4), (QStringList{QStringLiteral("--local-user"), kFpr,
                                        QStringLiteral("--yes"),
                                        QStringLiteral("--detach-sign")}));
  QCOMPARE(args.at(4), QStringLiteral("--output"));
  QVERIFY2(!args.at(5).startsWith(store.path()), qPrintable(args.at(5)));
  QCOMPARE(args.last(), QStringLiteral("-"));
  QCOMPARE(gpg.calls.first().input, QString::fromUtf8(kGpgId));
  // Then the new signature is checked, in the scratch, against the same
  // bytes, before it goes next to the list.
  QCOMPARE(
      gpg.calls.at(1).args.mid(0, 6),
      (QStringList{
          QStringLiteral("--batch"), QStringLiteral("--trust-model=pgp"),
          QStringLiteral("--no-auto-check-trustdb"), QStringLiteral("--verify"),
          QStringLiteral("--status-fd=1"), QStringLiteral("--")}));
  const QStringList checkArgs = gpg.calls.at(1).args;
  const QString checkedSig = checkArgs.at(checkArgs.size() - 2); // before "-"
  QVERIFY2(!checkedSig.startsWith(store.path()), qPrintable(checkedSig));
  QCOMPARE(gpg.verifiedSig, gpg.signature);
  QCOMPARE(gpg.calls.at(1).input, QString::fromUtf8(kGpgId));
  QFile sig(gpgId + QStringLiteral(".sig"));
  QVERIFY(sig.open(QIODevice::ReadOnly));
  QCOMPARE(sig.readAll(), gpg.signature);
  QVERIFY2(!QFileInfo::exists(args.at(5)), "the scratch is gone");

  gpg.rc = 2;
  gpg.err = QStringLiteral("gpg: signing failed: No secret key\n");
  QString error;
  QVERIFY(!signer.sign(gpgId, kGpgId, &error));
  QCOMPARE(error, gpg.err);

  // gpg says it succeeded but wrote an empty signature: none is placed,
  // and the one there stays.
  gpg.rc = 0;
  gpg.signature.clear();
  QVERIFY(!signer.sign(gpgId, kGpgId, &error));
  QVERIFY2(error.contains(QStringLiteral("no signature")), qPrintable(error));
  QFile still(gpgId + QStringLiteral(".sig"));
  QVERIFY(still.open(QIODevice::ReadOnly));
  QCOMPARE(still.readAll(), QByteArrayLiteral("SIGNATURE"));
  still.close();

  // Bytes that do not survive the executor's UTF-8 round trip are not
  // signed as something else: gpg is not run, the signature stays.
  gpg.signature = QByteArrayLiteral("OTHER");
  const int calls = gpg.calls.size();
  QVERIFY(!signer.sign(gpgId, QByteArrayLiteral("ALICE\xff\n"), &error));
  QVERIFY2(error.contains(QStringLiteral("UTF-8")), qPrintable(error));
  QCOMPARE(gpg.calls.size(), calls);
  QFile kept(gpgId + QStringLiteral(".sig"));
  QVERIFY(kept.open(QIODevice::ReadOnly));
  QCOMPARE(kept.readAll(), QByteArrayLiteral("SIGNATURE"));
}

/**
 * @brief gpg made a signature, but not by a configured key (a gpg that fell
 *        back to another secret key, as `--default-key` does): it is not
 *        written, and a signature already there stays.
 */
void tst_gpgidsigner::signDoesNotWriteASignatureByAnotherKey() {
  QTemporaryDir store;
  QVERIFY(store.isValid());
  const QString gpgId = QDir(store.path()).filePath(QStringLiteral(".gpg-id"));
  const QString other =
      QStringLiteral("1111111111111111111111111111111111111111");
  FakeGpg gpg;
  gpg.verifyOut = validSig(other, other);
  const GpgIdSigner signer(QStringLiteral("gpg"), {kFpr}, gpg.exec());
  QString error;
  QVERIFY(!signer.sign(gpgId, kGpgId, &error));
  QVERIFY2(error.contains(QStringLiteral("does not verify")),
           qPrintable(error));
  QVERIFY2(!QFileInfo::exists(gpgId + QStringLiteral(".sig")),
           "a signature by another key is not placed");

  {
    QFile old(gpgId + QStringLiteral(".sig"));
    QVERIFY(old.open(QIODevice::WriteOnly));
    old.write("OLD");
  }
  // No VALIDSIG at all, or gpg failing the check, is no better.
  gpg.verifyOut = QStringLiteral("[GNUPG:] NEWSIG\n[GNUPG:] ERRSIG 1 2 3\n");
  QVERIFY(!signer.sign(gpgId, kGpgId, &error));
  QFile kept(gpgId + QStringLiteral(".sig"));
  QVERIFY(kept.open(QIODevice::ReadOnly));
  QCOMPARE(kept.readAll(), QByteArrayLiteral("OLD"));
}

/**
 * @brief gpg failing to sign (no secret key for --local-user) leaves no
 *        signature behind and checks nothing.
 */
void tst_gpgidsigner::signFailureLeavesNoSignature() {
  QTemporaryDir store;
  QVERIFY(store.isValid());
  const QString gpgId = QDir(store.path()).filePath(QStringLiteral(".gpg-id"));
  FakeGpg gpg;
  gpg.rc = 2;
  gpg.err = QStringLiteral("gpg: skipped \"%1\": No secret key\n"
                           "gpg: signing failed: No secret key\n")
                .arg(kFpr);
  gpg.verifyOut = validSig(kFpr, kFpr);
  const GpgIdSigner signer(QStringLiteral("gpg"), {kFpr}, gpg.exec());
  QString error;
  QVERIFY(!signer.sign(gpgId, kGpgId, &error));
  QCOMPARE(error, gpg.err);
  QVERIFY(!QFileInfo::exists(gpgId + QStringLiteral(".sig")));
  QCOMPARE(gpg.calls.size(), 1);
}

void tst_gpgidsigner::signPassesTheFilePathThroughTheWslTranslation() {
  // Executor::translatePathForWsl() only calls wslpath for a "wsl " gpg; for
  // any other gpg it hands back the cleaned path, which is what shows here.
  FakeGpg gpg;
  const GpgIdSigner signer(QStringLiteral("gpg"), {kPrimary}, gpg.exec());
  gpg.out = validSig(kFpr, kPrimary);
  const QString dir = QFileInfo(sigPath()).absolutePath();
  QVERIFY(signer.verify(kGpgId, dir + QStringLiteral("//.gpg-id.sig")));
  // gpg gets the copy of the bytes read, by its cleaned path.
  const QStringList verifyArgs = gpg.calls.last().args;
  const QString copy = verifyArgs.at(verifyArgs.size() - 2); // before "-"
  QCOMPARE(copy, QDir::cleanPath(copy));
  QCOMPARE(gpg.verifiedSig, QByteArrayLiteral("SIGNATURE"));
}

/**
 * @brief The signature goes next to the list through a staged file and a
 *        rename: a link a co-writer planted under the `.sig` name after the
 *        caller's check is replaced as an entry, and what it pointed at is
 *        untouched (gpg --output on that name would have written through).
 */
void tst_gpgidsigner::signReplacesALinkUnderTheSignatureNameAsAnEntry() {
#ifdef Q_OS_WIN
  QSKIP("creating a symlink needs a privilege a CI runner may lack");
#else
  QTemporaryDir store;
  QTemporaryDir outside;
  QVERIFY(store.isValid() && outside.isValid());
  const QString gpgId = QDir(store.path()).filePath(QStringLiteral(".gpg-id"));
  const QString victim = QDir(outside.path()).filePath(QStringLiteral("v"));
  {
    QFile f(victim);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("precious");
  }
  QVERIFY(QFile::link(victim, gpgId + QStringLiteral(".sig")));
  FakeGpg gpg;
  gpg.verifyOut = validSig(kFpr, kPrimary);
  const GpgIdSigner signer(QStringLiteral("gpg"), {kPrimary}, gpg.exec());
  QVERIFY(signer.sign(gpgId, kGpgId));
  QVERIFY(!QFileInfo(gpgId + QStringLiteral(".sig")).isSymLink());
  QFile sig(gpgId + QStringLiteral(".sig"));
  QVERIFY(sig.open(QIODevice::ReadOnly));
  QCOMPARE(sig.readAll(), gpg.signature);
  QFile v(victim);
  QVERIFY(v.open(QIODevice::ReadOnly));
  QCOMPARE(v.readAll(), QByteArrayLiteral("precious"));
#endif
}

void tst_gpgidsigner::verifyPassesArgsAndAcceptsEitherFingerprint() {
  FakeGpg gpg;
  gpg.out = validSig(kFpr, kPrimary);
  {
    const GpgIdSigner bySubkey(QStringLiteral("gpg"), {kFpr}, gpg.exec());
    QVERIFY(bySubkey.verify(kGpgId, sigPath()));
    // The signed data goes to gpg on stdin: the very bytes the caller holds,
    // not whatever is in the file by the time gpg opens it.
    const QStringList args = gpg.calls.first().args;
    // The trust model pinned: `trust-model always` in gpg.conf would hide
    // that a revoked key has also expired (scan finding ANT-2026-762RKXO4).
    QCOMPARE(args.mid(0, 6),
             (QStringList{
                 QStringLiteral("--batch"), QStringLiteral("--trust-model=pgp"),
                 QStringLiteral("--no-auto-check-trustdb"),
                 QStringLiteral("--verify"), QStringLiteral("--status-fd=1"),
                 QStringLiteral("--")}));
    QCOMPARE(args.last(), QStringLiteral("-"));
    // A copy of the bytes read, not the store's file: nothing swapped in
    // under the name (a FIFO, another signature) reaches gpg.
    const QString sigArg = args.at(args.size() - 2); // before "-"
    QVERIFY2(sigArg != sigPath(), qPrintable(sigArg));
    QCOMPARE(gpg.verifiedSig, QByteArrayLiteral("SIGNATURE"));
    QCOMPARE(gpg.calls.first().input, QString::fromUtf8(kGpgId));
  }
  {
    const GpgIdSigner byPrimary(
        QStringLiteral("gpg"), {QStringLiteral("OTHER"), kPrimary}, gpg.exec());
    QVERIFY2(byPrimary.verify(kGpgId, sigPath()),
             "the primary key's fingerprint is accepted too");
  }
}

/**
 * @brief A signing key two key blocks hold is refused: someone holding a
 *        revoked signing key's secret could bind it as a subkey of their
 *        own key, and gpg could pick their block, where it is not revoked,
 *        and call the signature good (scan finding ANT-2026-51HP7K09).
 */
void tst_gpgidsigner::verifyRefusesASigningKeyTwoBlocksHold() {
  FakeGpg gpg;
  gpg.out = validSig(kFpr, kPrimary);
  const GpgIdSigner signer(QStringLiteral("gpg"), {kPrimary}, gpg.exec());
  QVERIFY2(signer.verify(kGpgId, sigPath()), "one block: good");
  // The listing asked about the signing (sub)key VALIDSIG names first.
  const Call listed = gpg.calls.last();
  QVERIFY(listed.args.contains(QStringLiteral("--list-keys")));
  QCOMPARE(listed.args.last(), kFpr);
  // A list-filter of its own, selecting every key: one in gpg.conf could
  // hide the second block. gpg.conf itself stays, for its keyrings.
  const int filter = listed.args.indexOf(QStringLiteral("--list-filter"));
  QVERIFY(filter >= 0);
  QCOMPARE(listed.args.value(filter + 1), QStringLiteral("select=key_size>0"));
  QVERIFY(!listed.args.contains(QStringLiteral("--no-options")));
  QVERIFY(signer.refusal().isEmpty());

  gpg.listing =
      QStringLiteral("pub:u:255:22:1234567890ABCDEF:1:::u:::scESC:\n"
                     "uid:u::::1::H::Owner <owner@example.invalid>:\n"
                     "pub:u:255:22:FEDCBA0987654321:1:::u:::scESC:\n"
                     "uid:u::::1::H::Thief <thief@example.invalid>:\n");
  QVERIFY2(!signer.verify(kGpgId, sigPath()), "two blocks: refused");
  // The refusal names both holders and what to do.
  QVERIFY2(signer.refusal().contains(QStringLiteral("Owner")) &&
               signer.refusal().contains(QStringLiteral("Thief")) &&
               signer.refusal().contains(QStringLiteral("FEDCBA0987654321")) &&
               signer.refusal().contains(QStringLiteral("delete it")),
           qPrintable(signer.refusal()));
  gpg.listing.clear();
  QVERIFY2(!signer.verify(kGpgId, sigPath()), "no block listed: refused");
}

/**
 * @brief gpg before 2.4 does not know --list-filter (CodeRabbit on #2405):
 *        the signing key is then listed without it, as such a gpg cannot
 *        apply one from gpg.conf either, and a good signature still
 *        verifies (scan finding ANT-2026-51HP7K09).
 */
void tst_gpgidsigner::anOlderGpgListsTheSigningKeyWithoutAFilter() {
  FakeGpg gpg;
  gpg.out = validSig(kFpr, kPrimary);
  gpg.noListFilter = true;
  const GpgIdSigner signer(QStringLiteral("gpg"), {kPrimary}, gpg.exec());
  QVERIFY2(signer.verify(kGpgId, sigPath()), "one block, listed plainly");
  const Call last = gpg.calls.last();
  QVERIFY(last.args.contains(QStringLiteral("--list-keys")));
  QVERIFY(!last.args.contains(QStringLiteral("--list-filter")));
  gpg.listing +=
      QStringLiteral("pub:u:255:22:FEDCBA0987654321:1:::u:::scESC:\n");
  QVERIFY2(!signer.verify(kGpgId, sigPath()), "two blocks still refused");
}

void tst_gpgidsigner::verifyRefusesACommitOrTagObject() {
  FakeGpg gpg;
  // gpg would report a good signature by the signing key: the refusal below
  // must be the content check, not a gpg failure.
  gpg.out = validSig(kFpr, kPrimary);
  const GpgIdSigner signer(QStringLiteral("gpg"), {kFpr}, gpg.exec());

  // Control: an ordinary recipient list still verifies.
  QVERIFY(signer.verify(kGpgId, sigPath()));

  // A git commit object, validly signed through pass.signcommits, replayed as
  // a .gpg-id. Its message quotes a pushed entry name that looks like a key.
  const QByteArray commit =
      QByteArrayLiteral("tree ") + QByteArray(40, 'a') +
      QByteArrayLiteral("\nauthor A <a@b> 1 +0000\ncommitter A <a@b> 1 +0000\n"
                        "\nRename old to new\n") +
      kFpr.toUtf8() + QByteArrayLiteral("\n");
  const int callsBefore = gpg.calls.size();
  QVERIFY2(!signer.verify(commit, sigPath()),
           "a signed git commit must not verify as a .gpg-id");
  QCOMPARE(gpg.calls.size(), callsBefore); // refused before gpg is asked

  // A SHA-256 commit (64-hex tree) and a tag object ("object <hash>") too.
  const QByteArray commit256 = QByteArrayLiteral("tree ") +
                               QByteArray(64, 'f') + QByteArrayLiteral("\n") +
                               kFpr.toUtf8() + QByteArrayLiteral("\n");
  QVERIFY(!signer.verify(commit256, sigPath()));
  const QByteArray tag = QByteArrayLiteral("object ") + QByteArray(40, 'c') +
                         QByteArrayLiteral("\ntype commit\n") + kFpr.toUtf8() +
                         QByteArrayLiteral("\n");
  QVERIFY(!signer.verify(tag, sigPath()));
}

void tst_gpgidsigner::verifyRejectsUnknownSignerAndGpgFailure() {
  FakeGpg gpg;
  gpg.out = validSig(kFpr, kPrimary);
  const GpgIdSigner signer(
      QStringLiteral("gpg"),
      {QStringLiteral("1111111111111111111111111111111111111111")}, gpg.exec());
  QVERIFY2(!signer.verify(kGpgId, sigPath()),
           "a valid signature by someone else is not good enough");

  const GpgIdSigner mine(QStringLiteral("gpg"), {kFpr}, gpg.exec());
  gpg.rc = 1; // BADSIG: gpg exits non-zero, whatever it prints
  QVERIFY(!mine.verify(kGpgId, sigPath()));
  gpg.rc = 0;
  gpg.out = QStringLiteral("[GNUPG:] NEWSIG\n[GNUPG:] ERRSIG 1 2 3\n");
  QVERIFY2(!mine.verify(kGpgId, sigPath()),
           "exit 0 without VALIDSIG is not a verification");
  // What gpg 2.5 prints, exit 0, for the configured key once revoked.
  gpg.out =
      QStringLiteral("[GNUPG:] NEWSIG\n"
                     "[GNUPG:] REVKEYSIG 89ABCDEF01234567 Signer <s@x>\n"
                     "[GNUPG:] VALIDSIG %1 2026-10-27 1793095590 0 4 0 22 10 "
                     "00 %2\n[GNUPG:] KEYREVOKED\n")
          .arg(kFpr, kPrimary);
  QVERIFY2(!mine.verify(kGpgId, sigPath()),
           "a revoked signing key vouches for nothing");
}

/**
 * @brief A .gpg-id or .gpg-id.sig that is a link is refused before gpg is
 *        asked: a validly signed pair replayed from elsewhere through two
 *        links is not this folder's list.
 */
void tst_gpgidsigner::linkedGpgIdOrSignatureIsNotVerified() {
#ifdef Q_OS_WIN
  QSKIP("uses symlinks");
#else
  QTemporaryDir dir;
  QTemporaryDir outside;
  QVERIFY(dir.isValid() && outside.isValid());
  const QString realId = outside.filePath(QStringLiteral(".gpg-id"));
  const QString realSig = outside.filePath(QStringLiteral(".gpg-id.sig"));
  for (const QString &path : {realId, realSig}) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(kGpgId);
  }
  FakeGpg gpg;
  gpg.out = validSig(kFpr, kPrimary);
  const GpgIdSigner signer(QStringLiteral("gpg"), {kFpr}, gpg.exec());
  QByteArray contents;

  // Both linked.
  const QString gpgId = dir.filePath(QStringLiteral(".gpg-id"));
  QVERIFY(QFile::link(realId, gpgId));
  QVERIFY(QFile::link(realSig, gpgId + QStringLiteral(".sig")));
  QVERIFY(!signer.verifyFile(gpgId, &contents));
  QVERIFY(contents.isEmpty());

  // Real list, linked signature.
  QVERIFY(QFile::remove(gpgId));
  {
    QFile f(gpgId);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(kGpgId);
  }
  QVERIFY(!signer.verifyFile(gpgId, &contents));
  QVERIFY2(gpg.calls.isEmpty(), "gpg is never asked about a linked pair");

  // Real pair: verified as before.
  QVERIFY(QFile::remove(gpgId + QStringLiteral(".sig")));
  {
    QFile f(gpgId + QStringLiteral(".sig"));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write("sig");
  }
  QVERIFY(signer.verifyFile(gpgId, &contents));
  QCOMPARE(gpg.calls.size(), 2); // verify, the key listing
#endif
}

/**
 * @brief A .gpg-id.sig that is no regular file of sensible size is refused
 *        before gpg sees its path: a FIFO would block gpg and the GUI
 *        thread waiting for it, a sparse file of gigabytes be read whole.
 */
void tst_gpgidsigner::verifyRefusesASignatureThatIsNoRegularFile() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  FakeGpg gpg;
  gpg.out = validSig(kFpr, kPrimary);
  const GpgIdSigner signer(QStringLiteral("gpg"), {kFpr}, gpg.exec());
  const QString big = dir.filePath(QStringLiteral("big.sig"));
  {
    QFile f(big);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.resize(GpgIdSigner::kMaxSignatureBytes + 1));
  }
  QVERIFY(!signer.verify(kGpgId, big));
  // Room for two signatures by a key built to be slow, not dozens
  // (ANT-2026-XQUAU1HG); an armored one by a 16384-bit key still fits.
  {
    QFile f(big);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.resize(8 * 1024));
  }
  QVERIFY(!signer.verify(kGpgId, big));
#ifdef Q_OS_UNIX
  const QString fifo = dir.filePath(QStringLiteral("fifo.sig"));
  QCOMPARE(::mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);
  QVERIFY(!signer.verify(kGpgId, fifo));
#endif
  QVERIFY(!signer.verify(kGpgId, dir.filePath(QStringLiteral("missing.sig"))));
  QVERIFY2(gpg.calls.isEmpty(), "gpg must not be given such a path");
  {
    QFile f(big);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.resize(3 * 1024));
  }
  QVERIFY(signer.verify(kGpgId, big));
  QCOMPARE(gpg.calls.size(), 2); // verify, the key listing
}

void tst_gpgidsigner::verifyRefusesBytesThatAreNotUtf8() {
  // stdin reaches gpg as UTF-8 text; bytes that would change on the way
  // are not verified as something else, they are not verified.
  FakeGpg gpg;
  gpg.out = validSig(kFpr, kPrimary);
  const GpgIdSigner signer(QStringLiteral("gpg"), {kFpr}, gpg.exec());
  QVERIFY(!signer.verify(QByteArrayLiteral("ALICE\xff\n"), sigPath()));
  QVERIFY2(gpg.calls.isEmpty(), "gpg must not be asked about altered bytes");
  QVERIFY(signer.verify(QByteArrayLiteral("ALICE \xc3\xa9\n"), sigPath()));
}

/**
 * @brief A .gpg-id larger than any real list (a sparse file of gigabytes,
 * say) is refused before it is read whole, and so is one that is no
 * regular file: a FIFO would block the GUI. gpg is not asked.
 */
void tst_gpgidsigner::verifyFileReadsOnlyARegularFileOfBoundedSize() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  FakeGpg gpg;
  gpg.out = validSig(kFpr, kPrimary);
  const GpgIdSigner signer(QStringLiteral("gpg"), {kFpr}, gpg.exec());

  const QString big = dir.filePath(QStringLiteral("big.gpg-id"));
  {
    QFile f(big);
    QVERIFY(f.open(QIODevice::WriteOnly));
    QVERIFY(f.resize(Util::kMaxGpgIdBytes + 1)); // sparse where it can be
  }
  QByteArray contents = "stale";
  QVERIFY(!signer.verifyFile(big, &contents));
  QVERIFY(contents.isEmpty());

#ifdef Q_OS_UNIX
  const QString fifo = dir.filePath(QStringLiteral("fifo.gpg-id"));
  QCOMPARE(::mkfifo(QFile::encodeName(fifo).constData(), 0600), 0);
  QVERIFY2(!signer.verifyFile(fifo, &contents), "a FIFO is no list");
#endif
  QVERIFY2(gpg.calls.isEmpty(), "nothing to verify was read");
}

void tst_gpgidsigner::verifyFileHandsBackTheBytesItVerified() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString gpgId = dir.filePath(QStringLiteral(".gpg-id"));
  for (const QString &name : {gpgId, gpgId + QStringLiteral(".sig")}) {
    QFile f(name);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(kGpgId);
  }
  FakeGpg gpg;
  gpg.out = validSig(kFpr, kPrimary);
  const GpgIdSigner signer(QStringLiteral("gpg"), {kFpr}, gpg.exec());
  QByteArray contents;
  QVERIFY(signer.verifyFile(gpgId, &contents));
  QCOMPARE(contents, kGpgId);
  QCOMPARE(gpg.calls.first().input, QString::fromUtf8(kGpgId));
  const QStringList verifyArgs = gpg.calls.first().args;
  QVERIFY(verifyArgs.at(verifyArgs.size() - 2) !=
          gpgId + QStringLiteral(".sig")); // the copy, before "-"
  QCOMPARE(gpg.verifiedSig, kGpgId);

  QByteArray none;
  QVERIFY2(!signer.verifyFile(dir.filePath(QStringLiteral("missing")), &none),
           "an unreadable .gpg-id cannot be verified");
  QVERIFY(none.isEmpty());
  QCOMPARE(gpg.calls.size(), 2); // verify, the key listing
}

void tst_gpgidsigner::validSigFingerprintsParsesStatusLines() {
  QCOMPARE(GpgIdSigner::validSigFingerprints(validSig(kFpr, kPrimary)),
           (QStringList{kFpr, kPrimary}));
  QCOMPARE(GpgIdSigner::validSigFingerprints(
               validSig(kFpr, kPrimary).replace('\n', "\r\n")),
           (QStringList{kFpr, kPrimary}));
  // A v5/v6 key signs with a 64-hex fingerprint; the primary may be either.
  const QString v5 = QString(64, QLatin1Char('A'));
  QCOMPARE(GpgIdSigner::validSigFingerprints(validSig(v5, kPrimary)),
           (QStringList{v5, kPrimary}));
  QCOMPARE(GpgIdSigner::validSigFingerprints(validSig(kFpr, v5)),
           (QStringList{kFpr, v5}));
  QVERIFY(GpgIdSigner::validSigFingerprints(QString()).isEmpty());
  QVERIFY(GpgIdSigner::validSigFingerprints(
              QStringLiteral("VALIDSIG %1 x %2").arg(kFpr, kPrimary))
              .isEmpty()); // not a status line

  // gpg prints VALIDSIG and exits 0 for a revoked signing key too; that
  // signature does not count. An expired one does, as gpg's "good
  // signature from expired key". The real status lines of gpg 2.5.
  const QString revoked =
      QStringLiteral("[GNUPG:] NEWSIG\n[GNUPG:] SIG_ID abc 2026-10-27 1\n"
                     "[GNUPG:] REVKEYSIG 89ABCDEF01234567 Signer <s@x>\n"
                     "[GNUPG:] VALIDSIG %1 2026-10-27 1793095590 0 4 0 22 10 "
                     "00 %2\n[GNUPG:] KEYREVOKED\n")
          .arg(kFpr, kPrimary);
  QVERIFY(GpgIdSigner::validSigFingerprints(revoked).isEmpty());
  QVERIFY(GpgIdSigner::validSigFingerprints(
              QString(revoked).remove(
                  QRegularExpression(QStringLiteral("^.*REVKEYSIG.*\n"),
                                     QRegularExpression::MultilineOption)))
              .isEmpty()); // KEYREVOKED alone says it as well
  const QString expired =
      QString(revoked)
          .replace(QStringLiteral("REVKEYSIG"), QStringLiteral("EXPKEYSIG"))
          .remove(QStringLiteral("[GNUPG:] KEYREVOKED\n"));
  QCOMPARE(GpgIdSigner::validSigFingerprints(expired),
           (QStringList{kFpr, kPrimary}));
  // A revoked key's signature after the one that counts does not spoil it.
  QCOMPARE(
      GpgIdSigner::validSigFingerprints(validSig(kFpr, kPrimary) + revoked),
      (QStringList{kFpr, kPrimary}));
}

void tst_gpgidsigner::defaultRunnerIsTheExecutor() {
  // No runner given: the real Executor runs the command. A gpg that does not
  // exist cannot have a secret key, and must not be reported as having one.
  const GpgIdSigner signer(QStringLiteral("/nonexistent/qtpass-gpg"), {kFpr});
  QVERIFY(!signer.haveSecretKey());
  QVERIFY(!signer.verify(kGpgId, QStringLiteral("/nonexistent/.gpg-id.sig")));
}

/**
 * @brief With the store root set, a list and signature behind a folder
 *        swapped for a link are not read, so gpg is never asked about
 *        another folder's pair; without it, only the last part of the name
 *        counts (the old reading).
 */
void tst_gpgidsigner::withAStoreRootNoFolderLinkIsFollowed() {
#ifdef Q_OS_WIN
  QSKIP("uses symlinks");
#else
  QTemporaryDir tmp;
  QVERIFY(tmp.isValid());
  const QString store = tmp.filePath(QStringLiteral("store"));
  const QString elsewhere = tmp.filePath(QStringLiteral("elsewhere"));
  QVERIFY(QDir().mkpath(store));
  QVERIFY(QDir().mkpath(elsewhere));
  for (const QString &name :
       {QStringLiteral(".gpg-id"), QStringLiteral(".gpg-id.sig")}) {
    QFile f(QDir(elsewhere).filePath(name));
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.write(name == QStringLiteral(".gpg-id") ? kGpgId : "SIGNATURE");
  }
  QVERIFY(QFile::link(elsewhere, store + QStringLiteral("/team")));
  const QString gpgId = store + QStringLiteral("/team/.gpg-id");

  FakeGpg gpg;
  gpg.out = validSig(kFpr, kPrimary);
  GpgIdSigner signer(QStringLiteral("gpg"), {kFpr}, gpg.exec());
  QByteArray contents;
  QVERIFY2(signer.verifyFile(gpgId, &contents), "without a root: read");
  QCOMPARE(gpg.calls.size(), 2); // verify, the key listing

  signer.setStoreRoot(store);
  QVERIFY(!signer.verifyFile(gpgId, &contents));
  QVERIFY(!signer.verify(kGpgId, gpgId + QStringLiteral(".sig")));
  QCOMPARE(gpg.calls.size(), 2); // no further gpg run
#endif
}

/**
 * @brief The setting wins; with none set, the key exported for pass counts;
 *        with neither, none (scan finding ANT-2026-3RLKFIL7).
 */
void tst_gpgidsigner::anExportedKeyCountsWhenNoneIsSet() {
  // PASSWORD_STORE_SIGNING_KEY as exported for pass, put back after.
  const QByteArray was = qgetenv("PASSWORD_STORE_SIGNING_KEY");
  const bool had = qEnvironmentVariableIsSet("PASSWORD_STORE_SIGNING_KEY");
  const auto restore = qScopeGuard([was, had] {
    if (had) {
      qputenv("PASSWORD_STORE_SIGNING_KEY", was);
    } else {
      qunsetenv("PASSWORD_STORE_SIGNING_KEY");
    }
  });
  qputenv("PASSWORD_STORE_SIGNING_KEY", " EXPORTEDKEY ");
  QCOMPARE(GpgIdSigner::settingOrExported(QStringLiteral("OWNKEY")),
           QStringLiteral("OWNKEY"));
  QCOMPARE(GpgIdSigner::settingOrExported(QStringLiteral("  ")),
           QStringLiteral("EXPORTEDKEY"));
  qunsetenv("PASSWORD_STORE_SIGNING_KEY");
  QVERIFY(GpgIdSigner::settingOrExported(QString()).isEmpty());
}

QTEST_MAIN(tst_gpgidsigner)
#include "tst_gpgidsigner.moc"
