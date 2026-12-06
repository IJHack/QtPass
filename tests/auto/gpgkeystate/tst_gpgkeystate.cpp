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
  void parseV5V6PrimaryFingerprints();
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
  void everyUidAndSubkeyIsKept();
  void nameComesFromTheUidThatEarnedTheValidity_data();
  void nameComesFromTheUidThatEarnedTheValidity();
  void pubRecordDoesNotSetHaveSecret();
  void secRecordSetsHaveSecretOnlyWhenSecretTrue();
  void createdDateParsedFromEpoch();
  void expiryDateParsedFromEpoch();
  void expiryDistinguishedByValidityAndComparison();
  void fprWithEmptyKeyIdIsNoop();
  void parseGpgColonOutputEmpty();
  void parseGpgColonOutputPubWithoutUid();
  void parseGpgColonOutputOnlySubRecords();
  void parseGpgColonOutputShortLinesIgnored();
  void primaryFingerprintOfFindsTheKeysBlock();
  void primaryFingerprintOfV5AndCollidingIds();
  void blocksHoldingFindsAKeyBoundAsSomeoneElsesSubkey();
  void keyLineOnlyASubkeyOfAnotherKeyIsRefused();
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

  user.key_id = "0123456789ABCDEF";
  QStringList matchingProps;
  for (int i = 0; i < 10; ++i)
    matchingProps.append("");
  matchingProps[9] = "0123456789ABCDEF" + QString(24, QLatin1Char('A'));
  handleFprRecord(matchingProps, user);
  QCOMPARE(user.key_id, QStringLiteral("0123456789ABCDEF"));
  matchingProps[9] = QString(24, QLatin1Char('A')) + "0123456789ABCDEF";
  handleFprRecord(matchingProps, user);
  QCOMPARE(user.key_id, QString(24, QLatin1Char('A')) + "0123456789ABCDEF");

  // Mixed-case v4 tail match.
  user.key_id = "0123456789abcdef";
  matchingProps[9] = QString(24, QLatin1Char('A')) + "0123456789ABCDEF";
  handleFprRecord(matchingProps, user);
  QCOMPARE(user.key_id, QString(24, QLatin1Char('A')) + "0123456789ABCDEF");

  // v5/v6 keys: 64 hex characters.
  user.key_id = "0123456789ABCDEF";
  matchingProps[9] = "0123456789ABCDEF" + QString(48, QLatin1Char('A'));
  handleFprRecord(matchingProps, user);
  QCOMPARE(user.key_id,
           QString("0123456789ABCDEF") + QString(48, QLatin1Char('A')));

  user.key_id = "0123456789ABCDEF";
  matchingProps[9] = QString(48, QLatin1Char('A')) + "0123456789ABCDEF";
  handleFprRecord(matchingProps, user);
  QCOMPARE(user.key_id, QStringLiteral("0123456789ABCDEF"));

  user.key_id = "0123456789abcdef";
  matchingProps[9] = "0123456789ABCDEF" + QString(48, QLatin1Char('a'));
  handleFprRecord(matchingProps, user);
  QCOMPARE(user.key_id,
           QString("0123456789ABCDEF") + QString(48, QLatin1Char('a')));

  user.key_id = "0123456789ABCDEF";
  matchingProps[9] = "0123456789abcdef" + QString(48, QLatin1Char('a'));
  handleFprRecord(matchingProps, user);
  QCOMPARE(user.key_id,
           QString("0123456789abcdef") + QString(48, QLatin1Char('a')));

  user.key_id = "0123456789ABCDEF";
  matchingProps[9] = "0123456789ABCDEG" + QString(48, QLatin1Char('A'));
  handleFprRecord(matchingProps, user);
  QCOMPARE(user.key_id, QStringLiteral("0123456789ABCDEF"));

  user.key_id = "12345678";
  matchingProps[9] = "12345678" + QString(56, QLatin1Char('A'));
  handleFprRecord(matchingProps, user);
  QCOMPARE(user.key_id, QStringLiteral("12345678"));

  // Anything else shaped like text is not taken as an identity.
  user.key_id = "id456";
  matchingProps[9] = "full fingerprint id456";
  handleFprRecord(matchingProps, user);
  QVERIFY2(user.key_id == "id456",
           "a non-hex fpr field must not become the key ID");
}

void tst_gpgkeystate::parseV5V6PrimaryFingerprints() {
  const QString first = QStringLiteral(
      "A1B2C3D4E5F60718293A4B5C6D7E8F90112233445566778899AABBCCDDEEFF00");
  const QString second = QStringLiteral(
      "A1B2C3D4E5F60718FFEEDDCCBBAA998877665544332211009988776655443322");
  const QString listing =
      QStringLiteral("pub:u:255:22:A1B2C3D4E5F60718:1774947438:::u::::\n"
                     "fpr:::::::::%1:\n"
                     "sub:u:255:18:1234567890ABCDEF:1774947438::::::e:\n"
                     "fpr:::::::::A1B2C3D4E5F60718%3:\n"
                     "uid:u::::1774947438::H::First <first@example.org>::::\n"
                     "pub:u:255:22:A1B2C3D4E5F60718:1774947439:::u::::\n"
                     "fpr:::::::::%2:\n"
                     "uid:u::::1774947439::H::Second "
                     "<second@example.org>::::\n")
          .arg(first)
          .arg(second)
          .arg(QString(48, QLatin1Char('B')));

  const QList<UserInfo> users = parseGpgColonOutput(listing, false);
  QCOMPARE(users.size(), 2);
  QCOMPARE(users.at(0).key_id, first);
  QCOMPARE(users.at(1).key_id, second);

  // A subkey fingerprint must not replace its primary key's identity.
  const QString subkeyListing =
      QStringLiteral(
          "pub:u:255:22:A1B2C3D4E5F60718:1774947438:::u::::\n"
          "fpr:::::::::%1:\n"
          "sub:u:255:18:1234567890ABCDEF:1774947438::::::e:\n"
          "fpr:::::::::%2:\n"
          "uid:u::::1774947438::H::Subkey test <sub@example.org>::::")
          .arg(QString(64, QLatin1Char('C')),
               QStringLiteral("A1B2C3D4E5F60718") +
                   QString(48, QLatin1Char('B')));
  const QList<UserInfo> subkeyUsers = parseGpgColonOutput(subkeyListing, false);
  QCOMPARE(subkeyUsers.size(), 1);
  QCOMPARE(subkeyUsers.first().key_id, QStringLiteral("A1B2C3D4E5F60718"));

  // When a primary key has no fpr record, a subkey's fingerprint that matches
  // the primary key's ID must not be taken because uid/sub resets the
  // expectation.
  const QString noPrimaryFprListing =
      QStringLiteral(
          "pub:u:255:22:A1B2C3D4E5F60718:1774947438:::u::::\n"
          "uid:u::::1774947438::H::Primary <primary@example.org>::::\n"
          "sub:u:255:18:1234567890ABCDEF:1774947438::::::e:\n"
          "fpr:::::::::%1:\n"
          "uid:u::::1774947438::H::Subkey <subkey@example.org>::::")
          .arg(QStringLiteral("A1B2C3D4E5F60718") +
               QString(48, QLatin1Char('B')));
  const QList<UserInfo> noPrimaryFprUsers =
      parseGpgColonOutput(noPrimaryFprListing, false);
  QCOMPARE(noPrimaryFprUsers.size(), 1);
  QCOMPARE(noPrimaryFprUsers.first().key_id,
           QStringLiteral("A1B2C3D4E5F60718"));

  // A designated revoker's rvk record between pub and fpr must not stop the
  // primary fingerprint from being taken. The grp record after the fpr is
  // where gpg --with-keygrip prints it.
  const QString revokerListing =
      QStringLiteral("pub:u:255:22:A1B2C3D4E5F60718:1774947438:::u::::\n"
                     "rvk:::22::::::%1:80:\n"
                     "fpr:::::::::%3:\n"
                     "grp:::::::::%2:\n"
                     "uid:u::::1774947438::H::Revoker <rvk@example.org>::::")
          .arg(QString(40, QLatin1Char('D')), QString(40, QLatin1Char('E')),
               first);
  const QList<UserInfo> revokerUsers =
      parseGpgColonOutput(revokerListing, false);
  QCOMPARE(revokerUsers.size(), 1);
  QCOMPARE(revokerUsers.first().key_id, first);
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

/**
 * @brief A recipient list may name a key by any of its user IDs or by a
 *        subkey, so the parser keeps them all: every uid (colon escapes
 *        decoded, revoked ones too) and each subkey's ID and fingerprint.
 *        A subkey's fpr must not replace the primary key's ID.
 */
void tst_gpgkeystate::everyUidAndSubkeyIsKept() {
  const QString input = QStringLiteral(
      "pub:u:255:22:D3DC2DCEA20CE159:1795499446:::u::::\n"
      "fpr:::::::::149D30615789F7CD996A6581D3DC2DCEA20CE159:\n"
      "uid:u::::1795499446::H1::Alice <alice@example.org>::::\n"
      "uid:r::::::H2::Ops\\x3a Alice \\x5cx41 <ops@example.org>::::\n"
      "sub:u:255:18:EBBFA1F57F2E64CD:1795499446::::::e::::\n"
      "fpr:::::::::4B9D410DA3140B35BAC7A28EEBBFA1F57F2E64CD:\n"
      "sub:e:255:18:8B2405AF290E713E:1795499532::::::e::::\n"
      "pub:u:255:22:1111222233334444:1795499446:::u::::\n"
      "fpr:::::::::AAAABBBBCCCCDDDDEEEEFFFF1111222233334444:\n"
      "uid:u::::1795499446::H3::Bob <bob@example.org>::::\n");
  const QList<UserInfo> result = parseGpgColonOutput(input, false);
  QCOMPARE(result.size(), 2);
  const UserInfo &alice = result.first();
  QCOMPARE(alice.key_id,
           QStringLiteral("149D30615789F7CD996A6581D3DC2DCEA20CE159"));
  QCOMPARE(alice.name, QStringLiteral("Alice <alice@example.org>"));
  QCOMPARE(alice.uids,
           (QStringList{QStringLiteral("Alice <alice@example.org>"),
                        QStringLiteral("Ops: Alice \\x41 <ops@example.org>")}));
  QCOMPARE(
      alice.subkeys,
      (QStringList{QStringLiteral("EBBFA1F57F2E64CD"),
                   QStringLiteral("4B9D410DA3140B35BAC7A28EEBBFA1F57F2E64CD"),
                   QStringLiteral("8B2405AF290E713E")}));
  const UserInfo &bob = result.last();
  QCOMPARE(bob.key_id,
           QStringLiteral("AAAABBBBCCCCDDDDEEEEFFFF1111222233334444"));
  QCOMPARE(bob.uids, QStringList{QStringLiteral("Bob <bob@example.org>")});
  QVERIFY(bob.subkeys.isEmpty());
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

void tst_gpgkeystate::expiryDistinguishedByValidityAndComparison() {
  // GnuPG leaves field 6 empty for a key without expiry. The three cases
  // must be told apart with isValid() and QDateTime comparison alone; no
  // caller may rely on toSecsSinceEpoch() of a null QDateTime.
  const QDateTime now = QDateTime::currentDateTime();
  const qint64 created = 1700000000;
  const qint64 pastExpiry = now.addYears(-1).toSecsSinceEpoch();
  const qint64 futureExpiry = now.addYears(1).toSecsSinceEpoch();
  const QString input =
      QString("pub:u:4096:1:NOEXPIRE1:%1::u::::\n"
              "uid:u::::%1::H::No Expiry <ne@test.org>::::\n"
              "pub:u:4096:1:PASTEXPI1:%1:%2:u::::\n"
              "uid:u::::%1::H::Past Expiry <pe@test.org>::::\n"
              "pub:u:4096:1:FUTUREXP1:%1:%3:u::::\n"
              "uid:u::::%1::H::Future Expiry <fe@test.org>::::\n")
          .arg(created)
          .arg(pastExpiry)
          .arg(futureExpiry);
  const QList<UserInfo> result = parseGpgColonOutput(input, false);
  QCOMPARE(result.size(), 3);

  const UserInfo &noExpiry = result.at(0);
  const UserInfo &past = result.at(1);
  const UserInfo &future = result.at(2);

  QVERIFY2(noExpiry.created.isValid(), "created is set even without expiry");
  QVERIFY2(!noExpiry.expiry.isValid(),
           "empty expiry field must leave a null QDateTime");
  QVERIFY2(noExpiry.expiry.isNull(), "no-expiry sentinel is the null value");

  QVERIFY2(past.expiry.isValid(), "past expiry must be a valid QDateTime");
  QVERIFY2(past.expiry < now, "past expiry compares before now");

  QVERIFY2(future.expiry.isValid(), "future expiry must be a valid QDateTime");
  QVERIFY2(future.expiry > now, "future expiry compares after now");

  QVERIFY2(past.expiry < future.expiry,
           "expiries must be ordered by their epoch seconds");
  QVERIFY2(past.expiry.timeSpec() == noExpiry.created.timeSpec(),
           "parsed timestamps share one time spec");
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
 * @brief A key block can hold another person's public key as a subkey:
 *        blocksHolding() names both holders of that fingerprint, by
 *        fingerprint or key ID, with or without "!", primaryFingerprintOf()
 *        then names neither, and Pass::keyLinesHeldTwiceIn() reports the
 *        line with both names (scan finding ANT-2026-ZQIJE21W).
 */
void tst_gpgkeystate::blocksHoldingFindsAKeyBoundAsSomeoneElsesSubkey() {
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
  const QStringList both{mallory, bob};
  QCOMPARE(blocksHolding(listing, bob), both);
  QCOMPARE(blocksHolding(listing, bob + QLatin1Char('!')), both);
  QCOMPARE(blocksHolding(listing, QStringLiteral("0x693a0af3fa364e76")), both);
  QCOMPARE(blocksHolding(listing, mallory), QStringList{mallory});
  QCOMPARE(primaryFingerprintOf(listing, bob), QString());

  const QHash<QString, QStringList> held = Pass::keyLinesHeldTwiceIn(
      {mallory, bob, QStringLiteral("bob@example.org")}, listing);
  QCOMPARE(held.keys(), QStringList{bob});
  QCOMPARE(held.value(bob),
           QStringList({QStringLiteral("Mallory <mallory@example.org> "
                                       "(68C50C4D5A13F642)"),
                        QStringLiteral("Bob <bob@example.org> "
                                       "(693A0AF3FA364E76)")}));

  // Grouped as gpg --fingerprint prints it: gpg reads it, so it is checked.
  const QString grouped =
      QStringLiteral("4EF2 550F 79F4 E9E6 8B09  F71D 693A 0AF3 FA36 4E76");
  QCOMPARE(Pass::keyLinesHeldTwiceIn({grouped}, listing).keys(),
           QStringList{grouped});

  // A v5/v6 holder is named by its fingerprint's head.
  const QString m64 =
      QString(16, QLatin1Char('A')) + QString(48, QLatin1Char('1'));
  const QString b64 =
      QString(16, QLatin1Char('B')) + QString(48, QLatin1Char('2'));
  const QString v5 =
      QStringLiteral("pub:f:255:22:%1:1:::f::::\nfpr:::::::::%2:\n"
                     "uid:f::::1::H::M::::\nsub:f:255:22:%3:1::::::a:\n"
                     "fpr:::::::::%4:\npub:f:255:22:%3:1:::f::::\n"
                     "fpr:::::::::%4:\nuid:f::::1::H::B::::\n")
          .arg(m64.left(16), m64, b64.left(16), b64);
  QCOMPARE(Pass::keyLinesHeldTwiceIn({b64}, v5).value(b64),
           QStringList({QStringLiteral("M (AAAAAAAAAAAAAAAA)"),
                        QStringLiteral("B (BBBBBBBBBBBBBBBB)")}));
}

/**
 * @brief Bob's own key is not in the keyring, only Mallory's, which binds
 *        Bob's public key as a subkey: one holder, so it is not "held
 *        twice", but gpg would encrypt Bob's line to Mallory. The line is
 *        refused naming Mallory, by fingerprint or key ID, unless it ends in
 *        "!" (then exactly that subkey is meant). A line naming a key's
 *        primary is not (scan finding ANT-2026-ZQIJE21W).
 */
void tst_gpgkeystate::keyLineOnlyASubkeyOfAnotherKeyIsRefused() {
  const QString mallory =
      QStringLiteral("0E04E56B16E2D91D4C7EDB3C68C50C4D5A13F642");
  const QString bob =
      QStringLiteral("4EF2550F79F4E9E68B09F71D693A0AF3FA364E76");
  const QString mallorySub =
      QStringLiteral("84FE12E8695F67556B6655588950E945CFD3C791");
  const QString listing =
      QStringLiteral(
          "pub:f:2048:1:68C50C4D5A13F642:1774947438:::f::::\n"
          "fpr:::::::::%1:\n"
          "uid:f::::1774947438::H::Mallory <mallory@example.org>::::\n"
          "sub:f:2048:1:8950E945CFD3C791:1774947438::::::e:\n"
          "fpr:::::::::%3:\n"
          "sub:f:255:22:693A0AF3FA364E76:1774947438::::::a:\n"
          "fpr:::::::::%2:\n")
          .arg(mallory, bob, mallorySub);
  const QStringList holder{
      QStringLiteral("Mallory <mallory@example.org> (68C50C4D5A13F642)")};
  const QString bobId = QStringLiteral("693A0AF3FA364E76");
  const QHash<QString, QStringList> held = Pass::keyLinesHeldTwiceIn(
      {bob, bobId, bob + QLatin1Char('!'), mallory,
       QStringLiteral("68C50C4D5A13F642"), QStringLiteral("bob@example.org")},
      listing);
  QStringList keys = held.keys();
  keys.sort();
  QStringList expected{bob, bobId};
  expected.sort();
  QCOMPARE(keys, expected);
  QCOMPARE(held.value(bob), holder);
  QCOMPARE(held.value(bobId), holder);
  // Mallory's own subkey, written without "!", is refused the same way: the
  // line names a subkey, and "!" says so.
  QCOMPARE(Pass::keyLinesHeldTwiceIn({mallorySub}, listing).keys(),
           QStringList{mallorySub});
  QVERIFY(Pass::keyLinesHeldTwiceIn({mallorySub + QLatin1Char('!')}, listing)
              .isEmpty());

  const QString text = Pass::describeKeyLinesHeldTwice(held);
  QVERIFY2(text.contains(bob +
                         QStringLiteral(" is not a key in the keyring, "
                                        "only a subkey of ") +
                         holder.first()),
           qPrintable(text));
  QVERIFY2(!text.contains(QStringLiteral("more than one key")),
           qPrintable(text));
}

/**
 * @brief primaryFingerprintOf() gives the primary fingerprint of the block
 *        that holds the key, named by its primary or a subkey fingerprint or
 *        by a key ID, in any case and with 0x; nothing for a key no block
 *        holds, whatever else gpg printed.
 */
void tst_gpgkeystate::primaryFingerprintOfFindsTheKeysBlock() {
  const QString alice =
      QStringLiteral("13A47CCE2B3DA3AC340A274A31850CF72D9CDDE9");
  const QString aliceSub =
      QStringLiteral("FEDCBA9876543210FEDCBA980123456789ABCDEF");
  const QString bob =
      QStringLiteral("4EF2550F79F4E9E68B09F71D693A0AF3FA364E76");
  const QString listing =
      QStringLiteral("tru::1:1774947438:0:3:1:5\n"
                     "pub:u:4096:1:31850CF72D9CDDE9:1774947438:::u::::\n"
                     "fpr:::::::::%1:\n"
                     "uid:u::::1774947438::H::Alice <alice@example.org>::::\n"
                     "sub:u:4096:1:0123456789ABCDEF:1774947438::::::s:\n"
                     "fpr:::::::::%2:\n"
                     "pub:f:4096:1:693A0AF3FA364E76:1775005968:::f::::\n"
                     "fpr:::::::::%3:\n"
                     "uid:f::::1775005968::H::Bob <bob@example.org>::::\n")
          .arg(alice, aliceSub, bob);
  QCOMPARE(primaryFingerprintOf(listing, alice), alice);
  QCOMPARE(primaryFingerprintOf(listing, aliceSub), alice);
  QCOMPARE(primaryFingerprintOf(listing, aliceSub.toLower()), alice);
  QCOMPARE(primaryFingerprintOf(listing, QStringLiteral("0x0123456789abcdef")),
           alice);
  QCOMPARE(primaryFingerprintOf(listing, QStringLiteral("89ABCDEF")), alice);
  QCOMPARE(primaryFingerprintOf(listing, bob), bob);
  QCOMPARE(primaryFingerprintOf(listing, QStringLiteral("FA364E76")), bob);
  // Not a whole fingerprint and not a key ID: no tail match.
  QCOMPARE(primaryFingerprintOf(listing, aliceSub.left(39)), QString());
  QCOMPARE(
      primaryFingerprintOf(
          listing, QStringLiteral("1111111111111111111111111111111111111111")),
      QString());
  QCOMPARE(primaryFingerprintOf(listing, QString()), QString());
  QCOMPARE(primaryFingerprintOf(QString(), alice), QString());
}

/**
 * @brief A v5/v6 key's ID is its fingerprint's head, so a key ID is matched
 *        against the record's own ID field, not a fingerprint's tail. A short
 *        ID that two keys share names neither.
 */
void tst_gpgkeystate::primaryFingerprintOfV5AndCollidingIds() {
  const QString v5 = QStringLiteral(
      "A1B2C3D4E5F60718293A4B5C6D7E8F90112233445566778899AABBCCDDEEFF00");
  const QString v5listing =
      QStringLiteral("pub:u:255:22:A1B2C3D4E5F60718:1774947438:::u::::\n"
                     "fpr:::::::::%1:\n"
                     "uid:u::::1774947438::H::Carol <carol@example.org>::::\n")
          .arg(v5);
  QCOMPARE(primaryFingerprintOf(v5listing, QStringLiteral("A1B2C3D4E5F60718")),
           v5);
  QCOMPARE(primaryFingerprintOf(v5listing, v5.toLower()), v5);
  // The tail of a v5 fingerprint is not its ID.
  QCOMPARE(primaryFingerprintOf(v5listing, v5.right(16)), QString());

  const QString first =
      QStringLiteral("1111111111111111111111111111AAAA2D9CDDE9");
  const QString second =
      QStringLiteral("2222222222222222222222222222BBBB2D9CDDE9");
  const QString colliding =
      QStringLiteral("pub:u:4096:1:1111AAAA2D9CDDE9:1774947438:::u::::\n"
                     "fpr:::::::::%1:\n"
                     "pub:u:4096:1:2222BBBB2D9CDDE9:1774947438:::u::::\n"
                     "fpr:::::::::%2:\n")
          .arg(first, second);
  QCOMPARE(primaryFingerprintOf(colliding, QStringLiteral("2D9CDDE9")),
           QString());
  QCOMPARE(primaryFingerprintOf(colliding, QStringLiteral("2222BBBB2D9CDDE9")),
           second);
}

QTEST_MAIN(tst_gpgkeystate)
#include "tst_gpgkeystate.moc"
