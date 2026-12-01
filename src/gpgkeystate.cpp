// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements the colon-listing parser: record classification, one
 * handler per record type, and primary-fingerprint lookup.
 */
#include "gpgkeystate.h"
#include "gpgkeystate_p.h"

#include "util.h"

#include <QDateTime>
#include <QRegularExpression>

#include <cctype>

/** @brief Fewest fields a record must have to be read at all. */
constexpr int GPG_MIN_FIELDS = 10;
/** @brief Field index of the validity letter (`u`, `f`, `r`, ...). */
constexpr int GPG_FIELD_VALIDITY = 1;
/** @brief Field index of the key ID. */
constexpr int GPG_FIELD_KEY_ID = 4;
/** @brief Field index of the creation time, in seconds since the epoch. */
constexpr int GPG_FIELD_CREATED = 5;
/** @brief Field index of the expiry time; empty for a key without one. */
constexpr int GPG_FIELD_EXPIRY = 6;
/** @brief Field index of the user ID. */
constexpr int GPG_FIELD_USERID = 9;
/**
 * @brief Field 9 of an `fpr` record: the fingerprint, in the slot the user
 * ID occupies in a `uid` record.
 */
constexpr int GPG_FIELD_FINGERPRINT = 9;

auto classifyRecord(const QString &record_type) -> GpgRecordType {
  if (record_type == "pub") {
    return GpgRecordType::Pub;
  }
  if (record_type == "sec") {
    return GpgRecordType::Sec;
  }
  if (record_type == "uid") {
    return GpgRecordType::Uid;
  }
  if (record_type == "fpr") {
    return GpgRecordType::Fpr;
  }
  if (record_type == "sub") {
    return GpgRecordType::Sub;
  }
  if (record_type == "ssb") {
    return GpgRecordType::Ssb;
  }
  if (record_type == "grp") {
    return GpgRecordType::Grp;
  }
  return GpgRecordType::Unknown;
}

void handlePubSecRecord(const QStringList &props, bool secret,
                        UserInfo &current_user) {
  if (props.size() < GPG_MIN_FIELDS) {
    return;
  }
  current_user.key_id = props[GPG_FIELD_KEY_ID];
  current_user.name = props[GPG_FIELD_USERID];
  if (!props[GPG_FIELD_VALIDITY].isEmpty()) {
    current_user.validity = props[GPG_FIELD_VALIDITY][0].toLatin1();
  }

  // An empty field (GnuPG's "no expiry") leaves the QDateTime null, so
  // callers distinguish "unset" from "set" with isValid() alone.
  bool okCreated = false;
  const qint64 createdSecs = props[GPG_FIELD_CREATED].toLongLong(&okCreated);
  if (okCreated) {
    current_user.created = QDateTime::fromSecsSinceEpoch(createdSecs);
  }

  bool okExpiry = false;
  const qint64 expirySecs = props[GPG_FIELD_EXPIRY].toLongLong(&okExpiry);
  if (okExpiry) {
    current_user.expiry = QDateTime::fromSecsSinceEpoch(expirySecs);
  }

  current_user.have_secret = secret;
}

/**
 * @brief How far a uid record's own validity vouches for its name.
 *
 * The key's validity on the pub record is that of its best uid, so the
 * name shown beside it has to be one that earned it: a certified key whose
 * owner adds an uncertified uid and makes it primary must not show that
 * name as valid.
 * @param validity The record's validity field.
 * @return 3 for ultimate or full, 2 for marginal, 1 for unknown or
 *         undefined, 0 for anything else (invalid, revoked, expired, never).
 */
auto uidNameRank(const QString &validity) -> int {
  switch (validity.isEmpty() ? '\0' : validity.at(0).toLatin1()) {
  case 'u':
  case 'f':
    return 3;
  case 'm':
    return 2;
  case '-':
  case 'q':
    return 1;
  default:
    return 0;
  }
}

/**
 * @brief Decode a field of GPG colon output: gpg writes a colon, a backslash
 *        and control characters in a user ID as `\xHH`.
 * @param field The field as gpg listed it
 * @return The field with each `\xHH` replaced by its byte, read as UTF-8
 */
auto decodeColonField(const QString &field) -> QString {
  if (!field.contains(QLatin1String("\\x"))) {
    return field;
  }
  const QByteArray in = field.toUtf8();
  const auto isHex = [](char c) {
    return std::isxdigit(static_cast<unsigned char>(c)) != 0;
  };
  QByteArray out;
  out.reserve(in.size());
  for (int i = 0; i < in.size(); ++i) {
    if (in.at(i) == '\\' && i + 3 < in.size() && in.at(i + 1) == 'x' &&
        isHex(in.at(i + 2)) && isHex(in.at(i + 3))) {
      out.append(static_cast<char>(in.mid(i + 2, 2).toInt(nullptr, 16)));
      i += 3;
    } else {
      out.append(in.at(i));
    }
  }
  return QString::fromUtf8(out);
}

/**
 * @brief Handle a uid record in GPG colon output: its name is the key's
 *        name unless an earlier uid vouches at least as well for its own.
 * @param props The colon-split fields of the record
 * @param current_user UserInfo to populate with user name
 * @param nameRank uidNameRank() of the name taken so far; updated
 */
void handleUidRecord(const QStringList &props, UserInfo &current_user,
                     int &nameRank) {
  current_user.uids.append(decodeColonField(props[GPG_FIELD_USERID]));
  const int rank = uidNameRank(props[GPG_FIELD_VALIDITY]);
  if (current_user.name.isEmpty() || rank > nameRank) {
    current_user.name = props[GPG_FIELD_USERID];
    nameRank = rank;
  }
}

void handleFprRecord(const QStringList &props, UserInfo &current_user) {
  if (props.size() < GPG_MIN_FIELDS) {
    return;
  }
  // GnuPG reports the v4 key ID from the fingerprint's tail, and the v5/v6
  // key ID from its head. Promote only an exact 16-hex key ID with the
  // version-specific fingerprint shape and location; malformed or mismatched
  // input stays a key ID rather than becoming a false full identity.
  static const QRegularExpression keyIdShape(
      QStringLiteral("^[0-9A-Fa-f]{16}$"));
  static const QRegularExpression v4FingerprintShape(
      QStringLiteral("^[0-9A-Fa-f]{40}$"));
  static const QRegularExpression v5v6FingerprintShape(
      QStringLiteral("^[0-9A-Fa-f]{64}$"));
  const QString &keyId = current_user.key_id;
  if (!keyIdShape.match(keyId).hasMatch()) {
    return;
  }

  const QString &fingerprint = props[GPG_FIELD_FINGERPRINT];
  const bool isV4 = v4FingerprintShape.match(fingerprint).hasMatch() &&
                    fingerprint.endsWith(keyId, Qt::CaseInsensitive);
  const bool isV5V6 = v5v6FingerprintShape.match(fingerprint).hasMatch() &&
                      fingerprint.startsWith(keyId, Qt::CaseInsensitive);
  if (isV4 || isV5V6) {
    current_user.key_id = fingerprint;
  }
}

namespace {

/**
 * @brief The keys read so far from a GPG colon listing, and the key whose
 *        records are being read.
 */
struct ColonListing {
  QList<UserInfo> users; ///< The keys that are complete.
  UserInfo current;      ///< The key being read.
  /// The next fpr record is the key's own. Short records, uids and subkey
  /// records end the primary key's head. A designated revoker's rvk record
  /// sits between pub and its fpr; a keygrip's grp record follows the fpr.
  bool expectPrimaryFingerprint{};
  /// A subkey's fpr record follows its sub or ssb record.
  bool expectSubkeyFingerprint{};
  /// uidNameRank() of current.name; a name GnuPG 1 put on the pub record
  /// itself counts as unknown.
  int nameRank = 0;

  /**
   * @brief Keep the key being read, when there is one.
   */
  void keepCurrent() {
    if (!current.key_id.isEmpty()) {
      users.append(current);
    }
  }

  /**
   * @brief A record too short to read: it ends what was expected next.
   */
  void takeShort() {
    expectPrimaryFingerprint = false;
    expectSubkeyFingerprint = false;
  }

  /**
   * @brief A pub or sec record: the key before it is complete, a new one
   *        starts.
   * @param props The colon-split fields of the record.
   * @param secret Whether the record lists a secret key that is here.
   */
  void startKey(const QStringList &props, bool secret) {
    keepCurrent();
    current = UserInfo();
    handlePubSecRecord(props, secret, current);
    nameRank = current.name.isEmpty() ? 0 : 1;
    expectPrimaryFingerprint = true;
    expectSubkeyFingerprint = false;
  }

  /**
   * @brief A uid record. It ends the primary key's head.
   * @param props The colon-split fields of the record.
   */
  void takeUid(const QStringList &props) {
    expectPrimaryFingerprint = false;
    handleUidRecord(props, current, nameRank);
    expectSubkeyFingerprint = false;
  }

  /**
   * @brief A sub or ssb record. It ends the primary key's head.
   * @param props The colon-split fields of the record.
   */
  void takeSubkey(const QStringList &props) {
    expectPrimaryFingerprint = false;
    if (!props[GPG_FIELD_KEY_ID].isEmpty()) {
      current.subkeys.append(props[GPG_FIELD_KEY_ID]);
    }
    expectSubkeyFingerprint = true;
  }

  /**
   * @brief An fpr record: the primary key's, a subkey's, or neither.
   * @param props The colon-split fields of the record.
   */
  void takeFingerprint(const QStringList &props) {
    if (expectPrimaryFingerprint) {
      handleFprRecord(props, current);
      expectPrimaryFingerprint = false;
    } else if (expectSubkeyFingerprint &&
               !props[GPG_FIELD_FINGERPRINT].isEmpty()) {
      current.subkeys.append(props[GPG_FIELD_FINGERPRINT]);
    }
    expectSubkeyFingerprint = false;
  }
};

} // namespace

auto parseGpgColonOutput(const QString &output, bool secret)
    -> QList<UserInfo> {
  const QStringList lines =
      output.split(Util::newLinesRegex(), Qt::SkipEmptyParts);

  ColonListing listing;
  for (const QString &key : lines) {
    QStringList props = key.split(':');
    if (props.size() < GPG_MIN_FIELDS) {
      listing.takeShort();
      continue;
    }

    const QString &record_type = props[0];
    const GpgRecordType type = classifyRecord(record_type);
    switch (type) {
    case GpgRecordType::Pub:
    case GpgRecordType::Sec:
      listing.startKey(props, secret && (type == GpgRecordType::Sec));
      break;
    case GpgRecordType::Uid:
      listing.takeUid(props);
      break;
    case GpgRecordType::Sub:
    case GpgRecordType::Ssb:
      listing.takeSubkey(props);
      break;
    case GpgRecordType::Fpr:
      listing.takeFingerprint(props);
      break;
    default:
      break;
    }
  }

  listing.keepCurrent();
  return listing.users;
}

auto primaryFingerprintOf(const QString &output, const QString &key)
    -> QString {
  const QStringList holders = blocksHolding(output, key);
  return holders.size() == 1 ? holders.first() : QString();
}

namespace {
/**
 * @brief A key as gpg is given it, reduced to the ID or fingerprint its
 *        colon listing shows: upper case, without a `0x` or a trailing `!`.
 * @param key The key as configured or typed.
 * @return The bare ID or fingerprint; empty for none.
 */
auto bareKey(const QString &key) -> QString {
  QString wanted = key.trimmed().toUpper();
  if (wanted.endsWith(QLatin1Char('!'))) {
    wanted.chop(1);
  }
  if (wanted.startsWith(QLatin1String("0X"))) {
    wanted.remove(0, 2);
  }
  return wanted;
}

/**
 * @brief Add the block's primary fingerprint to @p holders when the block
 *        holds the key, once.
 * @param holders The primaries found so far.
 * @param primary The block's primary fingerprint; empty when none was read.
 * @param holds Whether the block holds the key.
 */
void addHolder(QStringList &holders, const QString &primary, bool holds) {
  if (holds && !primary.isEmpty() && !holders.contains(primary)) {
    holders << primary;
  }
}
} // namespace

auto blocksHolding(const QString &output, const QString &key) -> QStringList {
  const QString wanted = bareKey(key);
  if (wanted.isEmpty()) {
    return {};
  }
  const bool isId = wanted.size() == 8 || wanted.size() == 16;
  QStringList holders;
  QString primary;
  bool expectPrimary = false;
  bool holds = false;
  // A pub or sub record carries the key's own ID: the fingerprint's tail
  // for v4 keys, its head for v5/v6. A short ID is the long one's tail.
  const auto namesKeyId = [&](const QStringList &props) {
    return isId && props[GPG_FIELD_KEY_ID].toUpper().endsWith(wanted);
  };
  const auto endBlock = [&] {
    addHolder(holders, primary, holds);
    primary.clear();
    holds = false;
  };
  const QStringList lines =
      output.split(Util::newLinesRegex(), Qt::SkipEmptyParts);
  for (const QString &line : lines) {
    const QStringList props = line.split(QLatin1Char(':'));
    if (props.size() < GPG_MIN_FIELDS) {
      continue;
    }
    switch (classifyRecord(props[0])) {
    case GpgRecordType::Pub:
      endBlock();
      expectPrimary = true;
      holds = holds || namesKeyId(props);
      break;
    case GpgRecordType::Sub:
      expectPrimary = false;
      holds = holds || namesKeyId(props);
      break;
    case GpgRecordType::Fpr:
      if (expectPrimary) {
        primary = props[GPG_FIELD_FINGERPRINT].toUpper();
        expectPrimary = false;
      }
      if (!isId && props[GPG_FIELD_FINGERPRINT].toUpper() == wanted) {
        holds = true;
      }
      break;
    default:
      break;
    }
  }
  endBlock();
  return holders;
}
