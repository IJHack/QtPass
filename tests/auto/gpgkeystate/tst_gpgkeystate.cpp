// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include <QtTest>
#include <algorithm>

#include "../../../src/gpgkeystate.h"
#include "../../../src/gpgkeystate_p.h"
#include "../../../src/pass.h"
#include "../../../src/userinfo.h"

class tst_gpgkeystate : public QObject {
  Q_OBJECT

private Q_SLOTS:
  void parseMultiKeyPublic();
  void parseMultiKeyPublic_data();
  void parseSecretKeys();
  void parseSecretKeys_data();
  void parseSingleKey();
  void parseSingleKey_data();
  void parseKeyRollover();
  void parseKeyRollover_data();
  void classifyRecordTypes();
  void classifyRecordEmpty();
  void handlePubSecEmptyFields();
  void handlePubSecShortList();
  void handleFprEdgeCases();
  void classifyRecordWithConstQString();
  void parseGpgColonOutputWithGrpRecord();
  void parseGpgColonOutputUnknownRecordTypes();
  void parseGpgColonOutputAllPublicRecordTypes();
  void multipleUidRecordsOnlyFirstNameUsed();
  void nameComesFromTheUidThatEarnedTheValidity_data();
  void nameComesFromTheUidThatEarnedTheValidity();
  void pubRecordDoesNotSetHaveSecret();
  void secRecordSetsHaveSecretOnlyWhenSecretTrue();
  void createdDateParsedFromEpoch();
  void expiryDateParsedFromEpoch();
  void fprWithEmptyKeyIdIsNoop();
  void parseGpgColonOutputEmpty();
  void parseGpgColonOutputPubWithoutUid();
  void parseGpgColonOutputOnlySubRecords();
  void parseGpgColonOutputShortLinesIgnored();
  void keyLinesHeldTwiceFindsAKeyBoundAsSomeoneElsesSubkey();
  void parserKeepsEveryUserId();
};

void tst_gpgkeystate::parseMultiKeyPublic() {
  QFETCH(QString, input);
  QFETCH(int, expectedCount);

  const bool includeSecretKeys = false;
  QList<UserInfo> result = parseGpgColonOutput(input, includeSecretKeys);

  QVERIFY2(result.size() == expectedCount,
           qPrintable(QString("Expected %1 keys, got %2")
                          .arg(expectedCount)
                          .arg(result.size())));

  for (const UserInfo &user : result) {
    QVERIFY2(!user.have_secret,
             "Public keys should not have secret capability");
  }

  if (expectedCount > 0) {
    QVERIFY2(!result.at(0).key_id.isEmpty(), "First key should have key_id");
    QVERIFY2(!result.at(0).name.isEmpty(), "First key should have name");
  }
  if (expectedCount > 1) {
    QVERIFY2(!result.at(1).key_id.isEmpty(), "Second key should have key_id");
    QVERIFY2(!result.at(1).name.isEmpty(), "Second key should have name");
  }
}

void tst_gpgkeystate::parseMultiKeyPublic_data() {
  QTest::addColumn<QString>("input");
  QTest::addColumn<int>("expectedCount");

  QString input = R"(tru::1:1775005973:0:3:1:5
pub:u:4096:1:31850CF72D9CDDE9:1774947438:::u:::escarESCA::::::23::0:
fpr:::::::::13A47CCE2B3DA3AC340A274A31850CF72D9CDDE9:
uid:u::::1774947438::CBF23008234AA5F88824CE76140F482FAE34923E::Anne Jan Brouwer <henk@annejan.com>::::::::::0:
sub:u:4096:1:6DF67C6BAD8383CB:1774947438::::::esa::::::23:
pub:f:4096:1:693A0AF3FA364E76:1775005968:::f:::escarESCA::::::23::0:
fpr:::::::::4EF2550F79F4E9E68B09F71D693A0AF3FA364E76:
uid:f::::1775005968::8AA011711F27F6E08DF71653718C299A13B323A0::Harrie de Bot <harrie@annejan.com>::::::::::0:)";

  QTest::newRow("two-public-keys") << input << 2;
}

void tst_gpgkeystate::parseSecretKeys() {
  QFETCH(QString, input);
  QFETCH(int, expectedCount);
  QFETCH(bool, expectHaveSecret);

  const bool includeSecretKeys = true;
  QList<UserInfo> result = parseGpgColonOutput(input, includeSecretKeys);

  QVERIFY2(result.size() == expectedCount,
           qPrintable(QString("Expected %1 keys, got %2")
                          .arg(expectedCount)
                          .arg(result.size())));

  if (expectedCount > 0) {
    QVERIFY(!result.isEmpty());
    for (int i = 0; i < result.size(); ++i) {
      const UserInfo &user = result.at(i);
      QVERIFY2(
          user.have_secret == expectHaveSecret,
          qPrintable(QString("Key at index %1 has have_secret=%2, expected %3")
                         .arg(i)
                         .arg(user.have_secret)
                         .arg(expectHaveSecret)));
    }
  }
}

void tst_gpgkeystate::parseSecretKeys_data() {
  QTest::addColumn<QString>("input");
  QTest::addColumn<int>("expectedCount");
  QTest::addColumn<bool>("expectHaveSecret");

  QString input =
      R"(sec:u:4096:1:31850CF72D9CDDE9:1774947438:::u:::escarESCA:::+:::23::0:
fpr:::::::::13A47CCE2B3DA3AC340A274A31850CF72D9CDDE9:
uid:u::::1774947438::CBF23008234AA5F88824CE76140F482FAE34923E::Anne Jan Brouwer <henk@annejan.com>::::::::::0:
ssb:u:4096:1:6DF67C6BAD8383CB:1774947438::::::esa:::+:::23:)";

  QTest::newRow("single-secret-key") << input << 1 << true;
}

void tst_gpgkeystate::parseSingleKey() {
  QFETCH(QString, input);
  QFETCH(int, expectedCount);
  QFETCH(QString, expectedKeyId);

  const bool includeSecretKeys = false;
  QList<UserInfo> result = parseGpgColonOutput(input, includeSecretKeys);
  QVERIFY2(result.size() == expectedCount,
           qPrintable(QString("Expected %1 keys, got %2")
                          .arg(expectedCount)
                          .arg(result.size())));

  if (!result.isEmpty()) {
    QVERIFY2(!result.first().key_id.isEmpty(),
             "Parsed key should have a key_id");
    if (!expectedKeyId.isEmpty()) {
      QVERIFY2(result.first().key_id == expectedKeyId,
               qPrintable(QString("Expected key_id %1, got %2")
                              .arg(expectedKeyId)
                              .arg(result.first().key_id)));
    }
  }
}

void tst_gpgkeystate::parseSingleKey_data() {
  QTest::addColumn<QString>("input");
  QTest::addColumn<int>("expectedCount");
  QTest::addColumn<QString>("expectedKeyId");

  QTest::newRow("pub-only")
      << "pub:u:4096:1:ABC123:1774947438:::u::::::23::0:" << 1 << "ABC123";
  QTest::newRow("pub-with-fpr") << "pub:u:4096:1:ABC123:1774947438:::u::::::23:"
                                   ":0:\nfpr:::::::::FINGERPRINT123456789:"
                                << 1 << "ABC123";
}

void tst_gpgkeystate::parseKeyRollover() {
  QFETCH(QString, input);
  QFETCH(int, expectedCount);

  const bool includeSecretKeys = false;
  QList<UserInfo> result = parseGpgColonOutput(input, includeSecretKeys);
  QVERIFY2(result.size() == expectedCount,
           qPrintable(QString("Expected %1 keys, got %2")
                          .arg(expectedCount)
                          .arg(result.size())));

  auto containsKeyId = [&](const QString &keyId) {
    return std::any_of(
        result.cbegin(), result.cend(),
        [&](const UserInfo &user) { return user.key_id == keyId; });
  };

  QVERIFY2(containsKeyId("AAA111"), "Expected AAA111 key to be parsed");
  QVERIFY2(containsKeyId("BBB222"), "Expected BBB222 key to be parsed");
  QVERIFY2(containsKeyId("CCC333"), "Expected CCC333 key to be parsed");
}

void tst_gpgkeystate::parseKeyRollover_data() {
  QTest::addColumn<QString>("input");
  QTest::addColumn<int>("expectedCount");

  QString input = R"(pub:u:4096:1:AAA111:1774947438:::u::::
fpr:::::::::AAA111FINGERPRINT:
uid:u::::1774947438::NAME1::user1@test.com:::::::0:
pub:u:4096:1:BBB222:1774947438:::u::::
fpr:::::::::BBB222FINGERPRINT:
uid:u::::1774947438::NAME2::user2@test.com:::::::0:
pub:u:4096:1:CCC333:1774947438:::u::::
fpr:::::::::CCC333FINGERPRINT:
uid:u::::1774947438::NAME3::user3@test.com:::::::0:)";

  QTest::newRow("three-keys-rollover") << input << 3;
}

void tst_gpgkeystate::classifyRecordTypes() {
  QVERIFY2(classifyRecord("pub") == GpgRecordType::Pub,
           "Should classify pub record");
  QVERIFY2(classifyRecord("sec") == GpgRecordType::Sec,
           "Should classify sec record");
  QVERIFY2(classifyRecord("uid") == GpgRecordType::Uid,
           "Should classify uid record");
  QVERIFY2(classifyRecord("fpr") == GpgRecordType::Fpr,
           "Should classify fpr record");
  QVERIFY2(classifyRecord("sub") == GpgRecordType::Sub,
           "Should classify sub record");
  QVERIFY2(classifyRecord("ssb") == GpgRecordType::Ssb,
           "Should classify ssb record");
  QVERIFY2(classifyRecord("grp") == GpgRecordType::Grp,
           "Should classify grp record");
  QVERIFY2(classifyRecord("unknown") == GpgRecordType::Unknown,
           "Should classify unknown record types as Unknown");
}

void tst_gpgkeystate::classifyRecordEmpty() {
  QVERIFY2(classifyRecord("") == GpgRecordType::Unknown,
           "Should classify empty as Unknown");
  QVERIFY2(classifyRecord("PUB") == GpgRecordType::Unknown,
           "Should be case-sensitive");
  QVERIFY2(classifyRecord("pubx") == GpgRecordType::Unknown,
           "Should not match partial");
}

void tst_gpgkeystate::handlePubSecEmptyFields() {
  UserInfo user;
  QStringList props;
  props << "pub"
        << "" // validity empty
        << "4096"
        << "1"
        << "keyId00001"
        << "" // created empty
        << "" // expiry empty
        << ""
        << ""
        << "Test User"; // name

  handlePubSecRecord(props, false, user);

  QVERIFY2(user.key_id == "keyId00001", "Should parse key_id");
  QVERIFY2(user.name == "Test User", "Should parse name");
  QVERIFY2(user.validity == '-', "Empty validity should be dash");
  QVERIFY2(!user.created.isValid(), "Empty created should be invalid");
  QVERIFY2(!user.expiry.isValid(), "Empty expiry should be invalid");
  QVERIFY2(!user.have_secret, "Should not have secret");
}

void tst_gpgkeystate::handlePubSecShortList() {
  QStringList shortProps;
  shortProps.append("pub");
  shortProps.append("");
  shortProps.append("4096");
  shortProps.append("1");
  shortProps.append(""); // 5: created

  auto verifyShortListIgnored = [](const UserInfo &u, const char *ctx) {
    QVERIFY2(u.key_id.isEmpty(), "Short list should be ignored");
    QVERIFY2(u.name.isEmpty(), "Short list ignored: name empty");
    QVERIFY2(u.validity == '-', "Short list ignored: default validity");
    QVERIFY2(!u.created.isValid(), "Short list ignored: created invalid");
    QVERIFY2(!u.expiry.isValid(), "Short list ignored: expiry invalid");
    QVERIFY2(!u.have_secret, ctx);
  };

  UserInfo publicUser;
  handlePubSecRecord(shortProps, false, publicUser);
  verifyShortListIgnored(publicUser,
                         "Short list ignored: no secret for public");

  UserInfo secretUser;
  handlePubSecRecord(shortProps, true, secretUser);
  verifyShortListIgnored(secretUser,
                         "Short list ignored: no secret for secret input");
}

void tst_gpgkeystate::handleFprEdgeCases() {
  UserInfo user;
  user.key_id = "id123";

  QStringList emptyProps;
  for (int i = 0; i < 10; ++i)
    emptyProps.append("");
  handleFprRecord(emptyProps, user);
  QVERIFY2(user.key_id == "id123", "Empty fpr should not change key_id");

  QStringList nonMatchingProps;
  for (int i = 0; i < 10; ++i)
    nonMatchingProps.append("");
  nonMatchingProps[9] = "otherFingerprint";
  handleFprRecord(nonMatchingProps, user);
  QVERIFY2(user.key_id == "id123", "Non-matching fpr should not change key_id");

  user.key_id = "id456";
  QStringList matchingProps;
  for (int i = 0; i < 10; ++i)
    matchingProps.append("");
  matchingProps[9] = "full fingerprint id456";
  handleFprRecord(matchingProps, user);
  QVERIFY2(user.key_id == "full fingerprint id456",
           "fpr ending with key_id should update to full fingerprint");
}

// Tests targeting the const-ref refactor in gpgkeystate.cpp.
// The PR changed `const QString record_type = props[0]` to
// `const QString &record_type = props[0]` inside parseGpgColonOutput.
// These tests verify that classifyRecord and parseGpgColonOutput correctly
// handle all record types with the const-ref binding in place.

void tst_gpgkeystate::classifyRecordWithConstQString() {
  // Verify classifyRecord is callable with a const QString& and returns the
  // correct GpgRecordType for each recognised tag.
  const QString pubTag = QStringLiteral("pub");
  QCOMPARE(classifyRecord(pubTag), GpgRecordType::Pub);

  const QString secTag = QStringLiteral("sec");
  QCOMPARE(classifyRecord(secTag), GpgRecordType::Sec);

  const QString uidTag = QStringLiteral("uid");
  QCOMPARE(classifyRecord(uidTag), GpgRecordType::Uid);

  const QString fprTag = QStringLiteral("fpr");
  QCOMPARE(classifyRecord(fprTag), GpgRecordType::Fpr);

  const QString subTag = QStringLiteral("sub");
  QCOMPARE(classifyRecord(subTag), GpgRecordType::Sub);

  const QString ssbTag = QStringLiteral("ssb");
  QCOMPARE(classifyRecord(ssbTag), GpgRecordType::Ssb);

  const QString grpTag = QStringLiteral("grp");
  QCOMPARE(classifyRecord(grpTag), GpgRecordType::Grp);

  const QString unknownTag = QStringLiteral("tru");
  QCOMPARE(classifyRecord(unknownTag), GpgRecordType::Unknown);
}

void tst_gpgkeystate::parseGpgColonOutputWithGrpRecord() {
  // A 'grp' record appears in real GPG output but is not a key/uid carrier.
  // After the const-ref change, parseGpgColonOutput should still skip grp
  // lines without crashing and return only the real key.
  const QString input =
      QStringLiteral("pub:u:4096:1:AAABBBCCC:1774947438:::u::::\n"
                     "grp:::::::::GROUPKEYID:\n"
                     "uid:u::::1774947438::HASH::Alice <alice@test.org>::::\n");

  QList<UserInfo> result = parseGpgColonOutput(input, false);
  QVERIFY2(result.size() == 1,
           "grp record should be ignored; only one key expected");
  QVERIFY2(result.first().key_id == QStringLiteral("AAABBBCCC"),
           "key_id should be parsed correctly alongside grp record");
}

void tst_gpgkeystate::parseGpgColonOutputUnknownRecordTypes() {
  // Lines with unrecognised record types ('tru', 'rvk', 'spk', etc.) must
  // be silently skipped. The const-ref binding of record_type should not
  // introduce dangling-reference problems for these paths.
  const QString input =
      QStringLiteral("tru::1:9999999999:0:3:1:5\n"
                     "pub:f:4096:1:DEADBEEF01:1774947438:::f::::\n"
                     "rvk:::::::::REVOKER_FINGERPRINT:\n"
                     "fpr:::::::::DEADBEEF01FINGERPRINT:\n"
                     "uid:f::::1774947438::H::Bob <bob@test.org>::::\n");

  QList<UserInfo> result = parseGpgColonOutput(input, false);
  QVERIFY2(result.size() == 1,
           "tru/rvk records should be ignored; one key expected");
  QVERIFY2(result.first().key_id == QStringLiteral("DEADBEEF01"),
           "key_id should be parsed despite surrounding unknown records");
}

void tst_gpgkeystate::parseGpgColonOutputAllPublicRecordTypes() {
  // Exercise sub and ssb record types together with pub/uid/fpr to confirm
  // the const-ref record_type variable classifies them all correctly within
  // the parse loop.
  const QString input =
      QStringLiteral("pub:u:4096:1:MAINKEY001:1774947438:::u::::\n"
                     "fpr:::::::::MAINKEY001FINGERPRINT:\n"
                     "uid:u::::1774947438::HASH::Carol <carol@test.org>::::\n"
                     "sub:u:4096:1:SUBKEY001:1774947438::::::esa:::\n"
                     "ssb:u:4096:1:SUBKEY002:1774947438::::::esa:::\n");

  QList<UserInfo> result = parseGpgColonOutput(input, false);
  // sub and ssb records extend the current key; they do not create new entries.
  QVERIFY2(result.size() == 1,
           "sub/ssb records should not create additional UserInfo entries");
  QVERIFY2(result.first().key_id == QStringLiteral("MAINKEY001"),
           "key_id should reflect the pub record");
  QVERIFY2(!result.first().name.isEmpty(), "UID name should be populated");
}

void tst_gpgkeystate::multipleUidRecordsOnlyFirstNameUsed() {
  const QString input = QStringLiteral(
      "pub:u:4096:1:KEYID001:1774947438:::u::::\n"
      "uid:u::::1774947438::H1::First Name <first@test.org>::::\n"
      "uid:u::::1774947438::H2::Second Name <second@test.org>::::\n");
  QList<UserInfo> result = parseGpgColonOutput(input, false);
  QVERIFY2(result.size() == 1, "one key expected");
  QVERIFY2(result.first().name == QStringLiteral("First Name <first@test.org>"),
           "only the first uid record should set the name");
}

void tst_gpgkeystate::nameComesFromTheUidThatEarnedTheValidity_data() {
  QTest::addColumn<QString>("input");
  QTest::addColumn<QString>("name");
  // Scan ANT-2026-I8UP2BUX: the owner of a key the user certified adds a
  // uid nobody certified and makes it primary; the key stays valid.
  QTest::newRow("uncertified primary")
      << QStringLiteral("pub:f:4096:1:KEYID001:1774947438:::-::::\n"
                        "uid:-::::1774947438::H1::Bob <bob@test.org>::::\n"
                        "uid:f::::1774947438::H2::Alice <alice@test.org>::::\n")
      << QStringLiteral("Alice <alice@test.org>");
  QTest::newRow("marginal beats unknown")
      << QStringLiteral("pub:m:4096:1:KEYID001:1774947438:::-::::\n"
                        "uid:-::::1774947438::H1::Bob <bob@test.org>::::\n"
                        "uid:m::::1774947438::H2::Alice <alice@test.org>::::\n")
      << QStringLiteral("Alice <alice@test.org>");
  QTest::newRow("revoked primary")
      << QStringLiteral("pub:-:4096:1:KEYID001:1774947438:::-::::\n"
                        "uid:r::::1774947438::H1::Old <old@test.org>::::\n"
                        "uid:-::::1774947438::H2::New <new@test.org>::::\n")
      << QStringLiteral("New <new@test.org>");
  QTest::newRow("equal validity keeps the primary")
      << QStringLiteral(
             "pub:-:4096:1:KEYID001:1774947438:::-::::\n"
             "uid:-::::1774947438::H1::First <first@test.org>::::\n"
             "uid:-::::1774947438::H2::Second <second@test.org>::::\n")
      << QStringLiteral("First <first@test.org>");
}

/**
 * @brief The name listed for a key is that of its first uid with the best
 *        validity, so the key's validity, which GnuPG takes from its best
 *        uid, is never shown beside a name nobody certified.
 */
void tst_gpgkeystate::nameComesFromTheUidThatEarnedTheValidity() {
  QFETCH(QString, input);
  QFETCH(QString, name);
  const QList<UserInfo> result = parseGpgColonOutput(input, false);
  QCOMPARE(result.size(), 1);
  QCOMPARE(result.first().name, name);
}

void tst_gpgkeystate::pubRecordDoesNotSetHaveSecret() {
  const QString input =
      QStringLiteral("pub:u:4096:1:PUBKEY001:1774947438:::u::::\n"
                     "uid:u::::1774947438::H::Alice <alice@test.org>::::\n");
  QList<UserInfo> result = parseGpgColonOutput(input, true);
  QVERIFY2(result.size() == 1, "one key expected");
  QVERIFY2(!result.first().have_secret,
           "pub record must not set have_secret even when secret=true");
}

void tst_gpgkeystate::secRecordSetsHaveSecretOnlyWhenSecretTrue() {
  const QString secLine =
      QStringLiteral("sec:u:4096:1:SECKEY001:1774947438:::u::::\n"
                     "uid:u::::1774947438::H::Bob <bob@test.org>::::\n");

  QList<UserInfo> withSecret = parseGpgColonOutput(secLine, true);
  QVERIFY2(withSecret.size() == 1, "one key expected with secret=true");
  QVERIFY2(withSecret.first().have_secret,
           "sec record must set have_secret when secret=true");

  QList<UserInfo> withoutSecret = parseGpgColonOutput(secLine, false);
  QVERIFY2(withoutSecret.size() == 1, "one key expected with secret=false");
  QVERIFY2(!withoutSecret.first().have_secret,
           "sec record must not set have_secret when secret=false");
}

void tst_gpgkeystate::createdDateParsedFromEpoch() {
  const qint64 epoch = 1700000000;
  const QString input = QString("pub:u:4096:1:DATEKEY01:%1:::u::::\n"
                                "uid:u::::%1::H::Date Test <dt@test.org>::::\n")
                            .arg(epoch);
  QList<UserInfo> result = parseGpgColonOutput(input, false);
  QVERIFY2(result.size() == 1, "one key expected");
  QVERIFY2(result.first().created.isValid(),
           "created date must be valid when epoch is present");
  QVERIFY2(result.first().created.toSecsSinceEpoch() == epoch,
           "created date must round-trip through epoch seconds");
}

void tst_gpgkeystate::expiryDateParsedFromEpoch() {
  const qint64 created = 1700000000;
  const qint64 expiry = 1800000000;
  const QString input =
      QString("pub:u:4096:1:EXPKEY001:%1:%2:u::::\n"
              "uid:u::::%1::H::Expiry Test <et@test.org>::::\n")
          .arg(created)
          .arg(expiry);
  QList<UserInfo> result = parseGpgColonOutput(input, false);
  QVERIFY2(result.size() == 1, "one key expected");
  QVERIFY2(result.first().expiry.isValid(),
           "expiry date must be valid when epoch is present");
  QVERIFY2(result.first().expiry.toSecsSinceEpoch() == expiry,
           "expiry date must round-trip through epoch seconds");
}

void tst_gpgkeystate::fprWithEmptyKeyIdIsNoop() {
  UserInfo user;
  QStringList props;
  for (int i = 0; i < 10; ++i)
    props.append(QString());
  props[9] = QStringLiteral("SOMEFINGERPRINT");
  handleFprRecord(props, user);
  QVERIFY2(user.key_id.isEmpty(),
           "fpr record must not update key_id when key_id is empty");
}

void tst_gpgkeystate::parseGpgColonOutputEmpty() {
  QList<UserInfo> result = parseGpgColonOutput(QString(), false);
  QVERIFY2(result.isEmpty(), "empty input must produce an empty list");
}

void tst_gpgkeystate::parseGpgColonOutputPubWithoutUid() {
  // A pub record with a key_id but no uid record: the name is taken from the
  // pub record's userid field (field index 9).
  const QString input =
      QStringLiteral("pub:u:4096:1:NOUIDKEY1:1774947438:::u:Name Only:\n");
  QList<UserInfo> result = parseGpgColonOutput(input, false);
  QVERIFY2(result.size() == 1,
           "pub record without uid must still produce one UserInfo");
  QVERIFY2(result.first().key_id == QStringLiteral("NOUIDKEY1"),
           "key_id must be set from pub record");
  QCOMPARE(result.first().name, QStringLiteral("Name Only"));
}

void tst_gpgkeystate::parseGpgColonOutputOnlySubRecords() {
  // sub/ssb records without a preceding pub record must be ignored entirely.
  const QString input =
      QStringLiteral("sub:u:4096:1:ORPHANSUB1:1774947438::::::esa:::\n"
                     "ssb:u:4096:1:ORPHANSSB1:1774947438::::::esa:::\n");
  QList<UserInfo> result = parseGpgColonOutput(input, false);
  QVERIFY2(result.isEmpty(),
           "orphan sub/ssb records without a pub parent must be ignored");
}

void tst_gpgkeystate::parseGpgColonOutputShortLinesIgnored() {
  // Lines with fewer than GPG_MIN_FIELDS colon-separated fields must be
  // silently skipped without crashing.
  const QString input = QStringLiteral(
      "pub:u:4096\n"
      "pub:u:4096:1:VALIDKEY1:1774947438:::u::::\n"
      "uid:u::::1774947438::H::Valid User <valid@test.org>::::\n");
  QList<UserInfo> result = parseGpgColonOutput(input, false);
  QVERIFY2(result.size() == 1,
           "short lines must be skipped; only the well-formed key is parsed");
  QVERIFY2(result.first().key_id == QStringLiteral("VALIDKEY1"),
           "key_id must be parsed from the well-formed pub record");
}

/**
 * @brief Pass::keyLinesHeldTwiceIn() reports a fingerprint or key ID line
 *        that two key blocks hold (Bob's key bound to Mallory's as a
 *        subkey), also grouped with spaces or with "!", names both holders,
 *        and leaves lines held once alone (scan finding ANT-2026-ZQIJE21W).
 */
void tst_gpgkeystate::keyLinesHeldTwiceFindsAKeyBoundAsSomeoneElsesSubkey() {
  const QString mallory =
      QStringLiteral("0E04E56B16E2D91D4C7EDB3C68C50C4D5A13F642");
  const QString bob =
      QStringLiteral("4EF2550F79F4E9E68B09F71D693A0AF3FA364E76");
  const QString listing =
      QStringLiteral(
          "pub:f:2048:1:68C50C4D5A13F642:1774947438:::f::::\n"
          "fpr:::::::::%1:\n"
          "uid:f::::1774947438::H::Mallory <mallory@example.org>::::\n"
          "sub:f:2048:1:8950E945CFD3C791:1774947438::::::e:\n"
          "fpr:::::::::84FE12E8695F67556B6655588950E945CFD3C791:\n"
          "sub:f:255:22:693A0AF3FA364E76:1774947438::::::a:\n"
          "fpr:::::::::%2:\n"
          "pub:f:255:22:693A0AF3FA364E76:1775005968:::f::::\n"
          "fpr:::::::::%2:\n"
          "uid:f::::1775005968::H::Bob <bob@example.org>::::\n")
          .arg(mallory, bob);
  const QString grouped =
      QStringLiteral("4EF2 550F 79F4 E9E6 8B09  F71D 693A 0AF3 FA36 4E76");
  const QHash<QString, QStringList> held =
      Pass::keyLinesHeldTwiceIn({mallory, bob, bob + QLatin1Char('!'),
                                 QStringLiteral("0x693a0af3fa364e76"), grouped,
                                 QStringLiteral("bob@example.org")},
                                listing);
  QStringList keys = held.keys();
  keys.sort();
  QStringList expected{bob, bob + QLatin1Char('!'),
                       QStringLiteral("0x693a0af3fa364e76"), grouped};
  expected.sort();
  QCOMPARE(keys, expected);
  QCOMPARE(held.value(bob),
           QStringList({QString::fromUtf8("Mallory \u2039mallory@example.org"
                                          "\u203A (68C50C4D5A13F642)"),
                        QString::fromUtf8("Bob \u2039bob@example.org\u203A "
                                          "(693A0AF3FA364E76)")}));
}

/**
 * @brief The parser keeps every user ID of a key, not only the one shown,
 *        so the Users dialog can match a recipient line against each (scan
 *        finding ANT-2026-8Z9SUHAD).
 */
void tst_gpgkeystate::parserKeepsEveryUserId() {
  const QString listing = QStringLiteral(
      "pub:u:4096:1:31850CF72D9CDDE9:1774947438:::u::::\n"
      "fpr:::::::::13A47CCE2B3DA3AC340A274A31850CF72D9CDDE9:\n"
      "uid:u::::1774947438::H1::Alice <alice@example.org>::::\n"
      "uid:u::::1774947438::H2::Alice <alice@work.example>::::\n");
  const QList<UserInfo> keys = parseGpgColonOutput(listing, false);
  QCOMPARE(keys.size(), 1);
  QCOMPARE(keys.first().uids,
           QStringList({QStringLiteral("Alice <alice@example.org>"),
                        QStringLiteral("Alice <alice@work.example>")}));
}

QTEST_MAIN(tst_gpgkeystate)
#include "tst_gpgkeystate.moc"
