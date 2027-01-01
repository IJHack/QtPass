// SPDX-FileCopyrightText: 2015 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements UsersDialog; selectRecipients() matches the `.gpg-id`
 * lines against the keyring and lists the ones no key answers to.
 */
#include "usersdialog.h"
#include "importkeydialog.h"
#include "pass.h"
#include "plainmessagebox.h"
#include "qtpasssettings.h"
#include "signalcolor.h"
#include "ui_usersdialog.h"
#include "util.h"
#include "windowstatestore.h"
#include <QApplication>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFont>
#include <QHash>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPalette>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QWidget>
#include <algorithm>
#include <iterator>
#include <utility>

#include "qtpasslogging.h"
UsersDialog::UsersDialog(Pass *pass, const AppSettings &s, QString dir,
                         QWidget *parent)
    : UsersDialog(pass, s, std::move(dir), Preselect::FromList, parent) {}

UsersDialog::UsersDialog(Pass *pass, const AppSettings &s, QString dir,
                         Preselect preselect, QWidget *parent)
    : QDialog(parent), ui(new Ui::UsersDialog), m_pass(pass),
      m_passStore(s.passStore), m_gpgExe(s.gpgExecutable),
      m_dir(std::move(dir)), m_preselect(preselect) {
  Q_ASSERT(pass);
  ui->setupUi(this);
  showFolder();

  restoreDialogState();
  if (!loadGpgKeys()) {
    connect(ui->buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
    return;
  }

  loadRecipients();
  showNestedLists();
  populateList();

  connectSignals();
}

void UsersDialog::connectSignals() {
  connect(ui->buttonBox, &QDialogButtonBox::accepted, this,
          &UsersDialog::accept);
  connect(ui->buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
  connect(ui->listWidget, &QListWidget::itemChanged, this,
          &UsersDialog::itemChange);
  // importKeyButton is wired via Qt's automatic on_<name>_<signal> mechanism
  // already triggered by setupUi().

  ui->lineEdit->setClearButtonEnabled(true);
}

void UsersDialog::restoreDialogState() {
  WindowStateStore::attach(*this, QStringLiteral("usersDialog"));
}

auto UsersDialog::loadGpgKeys() -> bool {
  QList<UserInfo> users = m_pass->listKeys();
  if (users.isEmpty()) {
    QMessageBox::critical(parentWidget(), tr("Keylist missing"),
                          tr("Could not fetch list of available GPG keys"));
    reject();
    return false;
  }

  markSecretKeys(users);

  m_userList = std::move(users);
  m_keyringRows = m_userList.size();
  return true;
}

void UsersDialog::markSecretKeys(QList<UserInfo> &users) {
  QList<UserInfo> secret_keys = m_pass->listKeys("", true);
  QSet<QString> secretKeyIds;
  for (const UserInfo &sec : std::as_const(secret_keys)) {
    secretKeyIds.insert(sec.key_id);
  }
  for (auto &user : users) {
    if (secretKeyIds.contains(user.key_id)) {
      user.have_secret = true;
    }
  }
}

void UsersDialog::showRecipientWarning(const QString &text,
                                       const QString &name) {
  // Plain text before the text is set: it can quote the store's recipient
  // list, which as rich text could make Qt load a file (<img src=...>).
  auto *banner = new QLabel(this);
  banner->setTextFormat(Qt::PlainText);
  // And with nothing in it that changes how the rest reads: a folder name
  // with a bidi override mirrored the warning after it.
  banner->setText(Util::displayable(text));
  banner->setObjectName(name);
  banner->setWordWrap(true);
  // Palette, not a stylesheet colour, so it reads on dark themes too; red as
  // ProcessOutputPanel paints error lines.
  QFont bold = banner->font();
  bold.setBold(true);
  banner->setFont(bold);
  QPalette palette = banner->palette();
  palette.setColor(QPalette::WindowText, SignalColor::signal());
  banner->setPalette(palette);
  banner->setContentsMargins(4, 4, 4, 4);
  // In a scroll area of a few lines: the text quotes folder paths a
  // co-writer chose, and a word-wrapped label is as wide as its longest
  // run without a space and as tall as its lines. Unscrolled it sized the
  // dialog to tens of thousands of pixels; a scroll area asks for at most
  // a bounded size, and all of the text can still be read.
  auto *area = new QScrollArea(this);
  area->setWidget(banner);
  area->setWidgetResizable(true);
  area->setFrameShape(QFrame::NoFrame);
  area->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
  area->setMaximumHeight(banner->fontMetrics().lineSpacing() * 8 + 8);
  ui->verticalLayout->insertWidget(ui->verticalLayout->indexOf(ui->label) + 1,
                                   area);
}

void UsersDialog::showFolder() {
  const QString relative = QDir(QDir::cleanPath(m_passStore))
                               .relativeFilePath(QDir::cleanPath(m_dir));
  QString text;
  if (relative.isEmpty() || relative == QLatin1Char('.')) {
    text = tr("For the whole password store");
  } else {
    // A folder outside the store (no caller passes one) shows as it is.
    const QString shown = relative.startsWith(QStringLiteral(".."))
                              ? QDir::cleanPath(m_dir)
                              : relative;
    text = tr("For the folder %1")
               .arg(Util::shownName(QDir::toNativeSeparators(shown)));
  }
  auto *where = new QLabel(this);
  where->setObjectName(QStringLiteral("folderLabel"));
  // Plain text: the name is one a co-writer of the store chose.
  where->setTextFormat(Qt::PlainText);
  where->setText(text);
  QFont bold = where->font();
  bold.setBold(true);
  where->setFont(bold);
  ui->verticalLayout->insertWidget(0, where);
}

void UsersDialog::showNestedLists() {
  // The walk re-encryption takes: links, .git and .extensions are not
  // entered; other hidden folders are, as `pass init` walks them.
  const QString dir = QDir::cleanPath(m_dir);
  if (!QFileInfo(dir).isDir()) {
    return;
  }
  QStringList unlisted;
  const QStringList lists =
      Util::regularFilesUnder(dir, {QStringLiteral(".gpg-id")}, nullptr,
                              Util::HiddenEntries::FilesAndFolders, &unlisted);
  const auto relative = [&dir](const QString &folder) {
    return QDir::toNativeSeparators(QDir(dir).relativeFilePath(folder));
  };
  QStringList nested;
  for (const QString &list : lists) {
    const QString folder = QFileInfo(list).path();
    if (QDir::cleanPath(folder) != dir) {
      nested << relative(folder);
    }
  }
  QStringList unread;
  for (const QString &folder : std::as_const(unlisted)) {
    unread << relative(folder);
  }
  constexpr qsizetype kMaxNamed = 5;
  const auto named = [](const QStringList &folders) {
    QString names = folders.mid(0, kMaxNamed).join(QStringLiteral(", "));
    if (folders.size() > kMaxNamed) {
      names += QStringLiteral(", …");
    }
    return names;
  };
  QStringList text;
  if (!nested.isEmpty()) {
    //: %1 lists folders, such as "work, work/bank". Shown when changing the
    //: recipients of a folder that has folders with their own list below it.
    text << tr("%n folder(s) below this one have their own recipients, which "
               "saving here does not change: %1",
               nullptr, static_cast<int>(nested.size()))
                .arg(named(nested));
  }
  if (!unread.isEmpty()) {
    //: %1 lists folders, such as "work, work/bank", that QtPass could not
    //: read: no permission, or a name in them that is not valid UTF-8.
    text << tr("%n folder(s) below this one could not be read, so whether "
               "they have their own recipients is unknown: %1",
               nullptr, static_cast<int>(unread.size()))
                .arg(named(unread));
  }
  if (!text.isEmpty()) {
    showRecipientWarning(text.join(QLatin1Char('\n')),
                         QStringLiteral("nestedListsWarning"));
  }
}

namespace {

/// A key ID as written anywhere: without a 0x prefix, upper case.
auto normalisedKeyId(const QString &id) -> QString {
  const QString trimmed = id.trimmed();
  return (trimmed.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)
              ? trimmed.mid(2)
              : trimmed)
      .toUpper();
}

/// Whether two hex identifiers name the same key. v4 key IDs are fingerprint
/// suffixes; v5/v6 key IDs are the first 16 digits, with the short ID in the
/// following eight. Do not accept a v5/v6 fingerprint's tail as its key ID.
auto keyIdsMatch(const QString &first, const QString &second) -> bool {
  static const QRegularExpression hexId(QStringLiteral("^[0-9A-F]{8,}$"));
  const QString a = normalisedKeyId(first);
  const QString b = normalisedKeyId(second);
  if (!hexId.match(a).hasMatch() || !hexId.match(b).hasMatch()) {
    return false;
  }
  if (a.size() == 64) {
    return b == a || (b.size() == 16 && a.startsWith(b)) ||
           (b.size() == 8 && a.mid(8, 8) == b);
  }
  if (b.size() == 64) {
    return a == b || (a.size() == 16 && b.startsWith(a)) ||
           (a.size() == 8 && b.mid(8, 8) == a);
  }
  return a.endsWith(b) || b.endsWith(a);
}

/// The hex identifier a .gpg-id line names, without "0x" and a trailing
/// "!", when the line is one in the lengths gpg reads as a key ID or
/// fingerprint (8, 16, 40 or 64 digits); empty otherwise.
auto keyIdOfLine(const QString &recipient) -> QString {
  static const QRegularExpression hexLine(
      QStringLiteral("^(?:0[xX])?([0-9A-Fa-f]+)!?$"));
  const QRegularExpressionMatch match = hexLine.match(recipient.trimmed());
  if (!match.hasMatch()) {
    return {};
  }
  const QString digits = match.captured(1);
  const qsizetype size = digits.size();
  return size == 8 || size == 16 || size == 40 || size == 64 ? digits
                                                             : QString();
}

/// The text a .gpg-id line searches the user IDs for, after gpg's "=",
/// "<...>", "@" and "*" markers; empty when the line is not one of those
/// forms or a plain name.
auto nameTermOfLine(const QString &recipient) -> QString {
  const QString line = recipient.trimmed();
  if (line.isEmpty()) {
    return {};
  }
  // A leading 0x, digits only, or groups of four digits split by spaces (a
  // fingerprint as gpg prints it) is a key ID gpg reads in its own way
  // (keyIdOfLine() takes the lengths it accepts); ".", "+", "#", "&", "^",
  // "/", "[" and ":" start search modes this dialog does not model.
  static const QRegularExpression hexish(QStringLiteral(
      "^(?:0[xX]|[0-9A-Fa-f]+!?$|[0-9A-Fa-f]{4}(?:\\s+[0-9A-Fa-f]{4})+!?$)"));
  if (hexish.match(line).hasMatch() ||
      QStringLiteral(".+#&^/[:!\\").contains(line.front())) {
    return {};
  }
  QString term = line;
  if (term.startsWith(u'<')) {
    if (!term.endsWith(u'>')) {
      return {};
    }
    term = term.mid(1, term.size() - 2);
  } else if (term.startsWith(u'=') || term.startsWith(u'@') ||
             term.startsWith(u'*')) {
    term.remove(0, 1);
  }
  return term;
}

/// Whether answersTo() can judge @p recipient on its own: a key ID or
/// fingerprint in a length gpg reads as one, or a name. For those every key
/// gpg resolves the line to is one answersTo() matches, given the key's full
/// listing, so a line that matches no listed key names no key in the
/// keyring. Any other form (a fingerprint written with spaces or between
/// colons, a keygrip, "*" alone) needs gpg's own answer.
auto judgedLocally(const QString &recipient) -> bool {
  return !keyIdOfLine(recipient).isEmpty() ||
         !nameTermOfLine(recipient).isEmpty();
}

/// Whether @p recipient, a .gpg-id line judgedLocally() accepts, names
/// @p key the way gpg's -r resolves it: a key ID or fingerprint of the key
/// or of one of its subkeys (v4 key IDs are a fingerprint's tail, v5/v6 ones
/// its head), or else a name, matched case-insensitively as a substring of
/// any of its user IDs. That is as loose as gpg's substring search and
/// looser than its exact ("="), mailbox ("<...>") and domain ("@") ones, so
/// it may claim a key gpg would not, but never misses one gpg finds.
auto answersTo(const UserInfo &key, const QString &recipient) -> bool {
  const QString keyId = keyIdOfLine(recipient);
  if (!keyId.isEmpty()) {
    return keyIdsMatch(key.key_id, keyId) ||
           std::any_of(key.subkeys.cbegin(), key.subkeys.cend(),
                       [&keyId](const QString &subkey) {
                         return keyIdsMatch(subkey, keyId);
                       });
  }
  const QString term = nameTermOfLine(recipient);
  if (term.isEmpty()) {
    return false;
  }
  const auto holds = [&term](const QString &uid) {
    return uid.contains(term, Qt::CaseInsensitive);
  };
  return holds(key.name) ||
         std::any_of(key.uids.cbegin(), key.uids.cend(), holds);
}

/// @p listed with each line once, in first-seen order: a line listed twice
/// is one recipient, and one row.
auto uniqueLines(const QStringList &listed) -> QStringList {
  QStringList lines;
  QSet<QString> seen;
  for (const QString &line : listed) {
    if (!seen.contains(line)) {
      seen.insert(line);
      lines.append(line);
    }
  }
  return lines;
}

} // namespace

void UsersDialog::selectRecipients(const QStringList &listed) {
  QStringList recipients = uniqueLines(listed);

  // OK saves what is ticked, so the ticks are the keys gpg's -r reaches for
  // the list, found by a throwaway encryption. A keyring search would also
  // find keys that only resemble a recipient: a user ID containing its
  // address, a subkey bound to its key, which whoever made the key decides.
  // Every reached key must have a row, or OK would drop it.
  if (!setAsideHeldTwice(&recipients)) {
    return;
  }
  const std::optional<QStringList> reached =
      m_pass->encryptionReaches(recipients);
  if (reached && !reached->isEmpty() && tickReached(*reached, recipients)) {
    return;
  }
  // gpg refused the list as a whole: one line it cannot encrypt to (a
  // key gone, expired or revoked), as in a list edited after someone
  // left. Each line on its own, so the others still tick only what they
  // reach, and a line gpg cannot encrypt to is kept as written. Address
  // and name lines first, where look-alike keys come from: a key ID or
  // fingerprint reaches the same key by probe or search. A line past the
  // few probed is kept as written too, so OK writes it back and adds no
  // key; only a line whose probe names no one goes to the search below.
  if (!reached && !probeEachLine(&recipients)) {
    return;
  }
  // What a probe could not settle: gpg encrypted but did not say whom, or
  // reached a key without a row. The keyring search below, as before.
  searchKeyring(recipients);
}

void UsersDialog::keepAsWritten(const QString &line, const QString &why) {
  UserInfo kept;
  kept.key_id = line;
  kept.enabled = true;
  kept.name = " ?? " + why;
  m_userList.append(kept);
}

auto UsersDialog::keyringRowsHolding(const QString &id) const -> QList<int> {
  // Rows past the keyring's are lines kept as written: such a line is no
  // key ID, whatever digits it ends in.
  QList<int> rows;
  const int count = static_cast<int>(qMin(m_keyringRows, m_userList.size()));
  for (int row = 0; row < count; ++row) {
    if (answersTo(m_userList.at(row), id)) {
      rows << row;
    }
  }
  return rows;
}

auto UsersDialog::rowNamedBy(const QString &line, const QSet<int> &reachedRows,
                             const QStringList &considered) const
    -> std::optional<int> {
  // The key gpg encrypts a line to is one of those it looked at. One key
  // looked at is that key; two are an address both carry, or a group in
  // gpg.conf, and which keys the line then means is not for the dialog to
  // guess from the subkeys reached: a key may hold another's.
  const QString written = keyIdOfLine(line);
  if (written.isEmpty() && considered.size() != 1) {
    return std::nullopt;
  }
  // A reached key's own primary key: the one written, or the one gpg
  // looked at. Several rows can only answer to a short ID that collides:
  // those all hold it, so below the line names no one row.
  const QString &keyId = written.isEmpty() ? considered.first() : written;
  QList<int> primaries;
  for (const int row : reachedRows) {
    if (keyIdsMatch(m_userList.at(row).key_id, keyId)) {
      primaries << row;
    }
  }
  if (primaries.size() == 1) {
    return primaries.first();
  }
  if (written.isEmpty()) {
    return std::nullopt;
  }
  // Or the subkey of one key, written with "!". setAsideHeldTwice() took
  // the lines that two keys hold before this, so the count is a second
  // guard: two rows that hold the line are the shared subkey itself.
  const QList<int> holders = keyringRowsHolding(line);
  if (holders.size() == 1 && reachedRows.contains(holders.first())) {
    return holders.first();
  }
  return std::nullopt;
}

// Ticks the rows @p ids (what a probe of @p lines reached) belong to;
// false, ticking nothing, when one has no row. A long key ID is a line
// answersTo() judges as gpg does: the key's or one of its subkeys'. An
// ID on more than one row is a subkey bound to several keys, where the
// probe of the list cannot tell which key gpg chose for which line: each
// line then ticks the one row it names (rowNamedBy()), and a line that
// names no single row is kept as written, so OK neither adds the key that
// shares the subkey nor drops the recipient the line meant. A line that
// does name one row must tick it: kept as a row of its own, it stayed in
// the list when the user unticked that key. Ticks are only added: after a
// key import the rows ticked before stay.
auto UsersDialog::tickReached(const QStringList &ids, const QStringList &lines)
    -> bool {
  bool shared = false;
  QSet<int> reachedRows;
  for (const QString &id : ids) {
    const QList<int> rows = keyringRowsHolding(id);
    if (rows.isEmpty()) {
      return false;
    }
    shared = shared || rows.size() > 1;
    for (const int row : rows) {
      reachedRows.insert(row);
    }
  }
  if (!shared) {
    for (const int row : std::as_const(reachedRows)) {
      m_userList[row].enabled = true;
    }
    return true;
  }
  // gpg is asked which key a line that is no key ID means, a blocking call
  // each, so only for a few: past those a line is kept as written,
  // unchecked, as is one gpg names no key for (a gpg before 2.1.13).
  constexpr int kMaxLinesAsked = 10;
  int asked = 0;
  for (const QString &line : lines) {
    QStringList considered;
    if (keyIdOfLine(line).isEmpty()) {
      const std::optional<QStringList> answer =
          asked++ < kMaxLinesAsked ? m_pass->encryptionConsiders(line)
                                   : std::nullopt;
      if (!answer || answer->isEmpty()) {
        keepAsWritten(line, tr("Not checked; kept as written"));
        continue;
      }
      considered = *answer;
    }
    if (const std::optional<int> row =
            rowNamedBy(line, reachedRows, considered)) {
      m_userList[*row].enabled = true;
      // One exact subkey stays that line: written as the key, gpg would
      // choose among all its subkeys, the one of another key included.
      const bool exactSubkey =
          considered.isEmpty() && line.endsWith(QLatin1Char('!'));
      const QString keyId = m_userList.at(*row).key_id;
      QStringList &written = m_writtenAs[keyId];
      const QString &text = exactSubkey ? line : keyId;
      if (!written.contains(text)) {
        written << text;
      }
    } else if (considered.isEmpty()) {
      keepAsWritten(line, tr("Matches more than one key; kept as written"));
    } else {
      // Named after the keys gpg looked at: the row is a recipient that
      // unticking those keys' own rows does not remove.
      keepAsWritten(line,
                    tr("Matches %1; kept as written").arg(namesOf(considered)));
    }
  }
  return true;
}

// A key ID or fingerprint that two key blocks hold (someone bound another
// person's key to their own as a subkey) may encrypt to either, and one
// that a single block holds only as a subkey encrypts to that block: kept
// as written and named, and not looked up, which would tick the other key.
// A keyring that cannot be listed leaves every line untold: all kept as
// written, nothing probed.
auto UsersDialog::setAsideHeldTwice(QStringList *recipients) -> bool {
  if (const std::optional<QHash<QString, QStringList>> held =
          m_pass->keyLinesHeldTwice(*recipients);
      !held || !held->isEmpty()) {
    showRecipientWarning(Pass::describeKeyLinesHeldTwice(held),
                         QStringLiteral("heldTwiceWarning"));
    QStringList rest;
    for (const QString &line : std::as_const(*recipients)) {
      if (!held) {
        keepAsWritten(line, tr("Keys could not be checked; kept as written"));
      } else if (held->contains(line)) {
        keepAsWritten(
            line, held->value(line).size() > 1
                      ? tr("Held by more than one key; kept as written")
                      : tr("Only a subkey of another key; kept as written"));
      } else {
        rest << line;
      }
    }
    if (rest.isEmpty()) {
      return false;
    }
    *recipients = std::move(rest);
  }
  return true;
}

auto UsersDialog::probeEachLine(QStringList *recipients) -> bool {
  QStringList order;
  std::copy_if(recipients->cbegin(), recipients->cend(),
               std::back_inserter(order),
               [](const QString &line) { return keyIdOfLine(line).isEmpty(); });
  std::copy_if(
      recipients->cbegin(), recipients->cend(), std::back_inserter(order),
      [](const QString &line) { return !keyIdOfLine(line).isEmpty(); });
  constexpr int kMaxLineProbes = 10;
  QStringList unsure;
  int probes = 0;
  for (const QString &line : std::as_const(order)) {
    if (probes++ >= kMaxLineProbes) {
      keepAsWritten(line, tr("Not checked; kept as written"));
      continue;
    }
    // A one-line list: the probe that failed was this line's own.
    const std::optional<QStringList> one =
        recipients->size() == 1 ? std::nullopt
                                : m_pass->encryptionReaches({line});
    if (!one) {
      keepAsWritten(line, tr("Key not found in keyring, or not usable"));
    } else if (one->isEmpty() || !tickReached(*one, {line})) {
      unsure << line;
    }
  }
  if (unsure.isEmpty()) {
    return false;
  }
  *recipients = std::move(unsure);
  return true;
}

void UsersDialog::searchKeyring(const QStringList &recipients) {
  // One gpg call resolves every recipient, by key ID or by email/UID.
  QList<UserInfo> resolved = m_pass->listKeys(recipients);
  if (resolved.isEmpty() && recipients.size() > 1) {
    // One line gpg cannot read as a key search ("0x", a fingerprint one
    // digit short) aborts that whole call with exit code 2, so nothing is
    // listed for the other lines, whose keys are in the keyring all the same.
    // Every form judgedLocally() accepts gpg reads, so ask again for those;
    // the rest get a call of their own below.
    QStringList readable;
    std::copy_if(recipients.cbegin(), recipients.cend(),
                 std::back_inserter(readable), judgedLocally);
    if (!readable.isEmpty() && readable.size() < recipients.size()) {
      resolved = m_pass->listKeys(std::move(readable));
    }
  }

  // A line answersTo() cannot judge gets gpg's own verdict, one blocking
  // call each on the dialog's way up. Only unusual forms need it, so a few
  // are asked; past that a line is listed unticked as not looked up, so it
  // does not stay in the list unseen (a member could otherwise hide behind
  // it a key the user unticks).
  constexpr int kMaxLookups = 10;
  int lookups = 0;
  QHash<QString, bool> perLineHasKey;
  QSet<QString> notLookedUp;
  for (const QString &recipient : std::as_const(recipients)) {
    if (judgedLocally(recipient)) {
      continue;
    }
    if (lookups++ >= kMaxLookups) {
      notLookedUp.insert(recipient);
      continue;
    }
    const QList<UserInfo> keys = m_pass->listKeys(recipient);
    perLineHasKey.insert(recipient, !keys.isEmpty());
    resolved += keys;
  }

  for (UserInfo &user : m_userList) {
    if (std::any_of(resolved.cbegin(), resolved.cend(),
                    [&user](const UserInfo &key) {
                      return key.key_id == user.key_id;
                    })) {
      user.enabled = true;
    }
  }
  // Only what gpg itself cannot find is reported missing. A per-line answer
  // is gpg's own verdict for that line and decides it outright; that also
  // keeps a genuinely unreadable line ("0x") reported missing. Any other
  // line is missing when no key gpg resolved answers to it: the full listing
  // carries every user ID and subkey, so nothing is left for gpg to add.
  for (const QString &recipient : std::as_const(recipients)) {
    UserInfo missing;
    missing.key_id = recipient;
    if (notLookedUp.contains(recipient)) {
      missing.name = " ?? " + tr("Not looked up in keyring");
      m_notLookedUp.insert(recipient);
      m_userList.append(missing);
      continue;
    }
    const auto cached = perLineHasKey.constFind(recipient);
    const bool found = cached != perLineHasKey.constEnd()
                           ? cached.value()
                           : std::any_of(resolved.cbegin(), resolved.cend(),
                                         [&recipient](const UserInfo &key) {
                                           return answersTo(key, recipient);
                                         });
    if (!found) {
      missing.enabled = true;
      missing.name = " ?? " + tr("Key not found in keyring");
      m_userList.append(missing);
    }
  }
}

void UsersDialog::loadRecipients() {
  // A store that had no list when it was chosen (a new profile): a list
  // that appeared since is nobody's choice, and was read under the active
  // backend's signing policy, not the new profile's.
  if (m_preselect == Preselect::Nothing) {
    return;
  }
  // Through the backend: with a signing key only a verified list may be
  // preselected, since OK signs whatever is selected.
  const Pass::RecipientsForEditing loaded =
      m_pass->recipientsForEditing(m_dir, m_passStore);
  m_listRead = true;
  m_readState = static_cast<int>(loaded.state);
  m_readRecipients = loaded.recipients;
  if (!loaded.warning.isEmpty()) {
    showRecipientWarning(loaded.warning);
  }
  // A folder without .gpg-id (new store, new profile) has no recipients yet;
  // listKeys() with no filter would return the whole keyring, preselected.
  if (loaded.state != Pass::RecipientsForEditing::State::Rejected &&
      !loaded.recipients.isEmpty()) {
    selectRecipients(loaded.recipients);
  }
}

UsersDialog::~UsersDialog() = default;

auto UsersDialog::listChangedSinceRead() const -> bool {
  const Pass::RecipientsForEditing now =
      m_pass->recipientsForEditing(m_dir, m_passStore);
  return static_cast<int>(now.state) != m_readState ||
         now.recipients != m_readRecipients;
}

void UsersDialog::accept() {
  if (!hasSelection()) {
    // Nothing to encrypt to: an empty .gpg-id would make every insert fail
    // and the wizard never offers this dialog again once the file exists.
    return;
  }
  // OK writes the whole selection, ticked from the list as it was read. A
  // newer list that arrived meanwhile (a pull the watchdog let run on under
  // the dialog, a sync) would be overwritten by the old one plus the user's
  // change: someone just removed came back, signed as the next generation.
  if (m_listRead && listChangedSinceRead()) {
    QMessageBox::warning(
        this, tr("Recipients not changed"),
        tr("The recipient list of this folder changed while this dialog was "
           "open, for example through an update from Git. OK would have "
           "written the old list back. Close this dialog and open it again "
           "to see the new list."));
    return;
  }
  if (m_initOnAccept) {
    // The pass backend re-encrypts every entry itself: asked first when one
    // would gain a reader it does not have.
    if (!PlainMessageBox::confirmPassRun(this, m_passStore, [this] {
          return m_pass->entriesInitWouldWiden(m_dir, selectedUsers());
        })) {
      return;
    }
    if (m_listRead) {
      // Compared again by the backend at the last point before it writes:
      // a pull in a terminal can still land between here and there.
      Pass::RecipientsForEditing read;
      read.state = static_cast<Pass::RecipientsForEditing::State>(m_readState);
      read.recipients = m_readRecipients;
      // Refused there (changed after all, or another operation runs): the
      // dialog stays open with the selection, as the message asks to save
      // again.
      if (!m_pass->initIfUnchanged(m_dir, selectedUsers(), m_dir, m_passStore,
                                   read)) {
        return;
      }
    } else {
      m_pass->Init(m_dir, selectedUsers());
    }
  }

  QDialog::accept();
}

auto UsersDialog::selectedUsers() const -> QList<UserInfo> {
  if (m_writtenAs.isEmpty()) {
    return m_userList;
  }
  QList<UserInfo> users;
  users.reserve(m_userList.size());
  for (qsizetype row = 0; row < m_userList.size(); ++row) {
    const UserInfo &user = m_userList.at(row);
    // Keyring rows only: a row after them holds a line, which could be
    // written to look like a key's ID.
    const QStringList written =
        row < m_keyringRows ? m_writtenAs.value(user.key_id) : QStringList();
    if (!user.enabled || written.isEmpty()) {
      users << user;
      continue;
    }
    for (const QString &text : written) {
      UserInfo line = user;
      line.key_id = text;
      users << line;
    }
  }
  return users;
}

auto UsersDialog::hasSelection() const -> bool {
  return std::any_of(m_userList.cbegin(), m_userList.cend(),
                     [](const UserInfo &user) { return user.enabled; });
}

void UsersDialog::updateOkButton() {
  if (auto *ok = ui->buttonBox->button(QDialogButtonBox::Ok)) {
    ok->setEnabled(hasSelection());
  }
}

void UsersDialog::keyPressEvent(QKeyEvent *event) {
  switch (event->key()) {
  case Qt::Key_Escape:
    ui->lineEdit->clear();
    break;
  default:
    break;
  }
}

void UsersDialog::itemChange(QListWidgetItem *item) {
  if (!item) {
    return;
  }
  bool ok = false;
  const int index = item->data(Qt::UserRole).toInt(&ok);
  if (!ok) {
    qCWarning(lcQtPass)
        << "UsersDialog::itemChange: invalid user index data for item";
    return;
  }
  if (index < 0 || index >= m_userList.size()) {
    qCWarning(lcQtPass) << "UsersDialog::itemChange: user index out of range:"
                        << index << "valid range is [0,"
                        << (m_userList.size() - 1) << "]";
    return;
  }
  m_userList[index].enabled = item->checkState() == Qt::Checked;
  updateOkButton();
}

void UsersDialog::populateList(const QString &filter) {
  // Invalidate cached datetime so expiry checks use fresh current time
  m_cachedDateTimeValid = false;

  QString patternString = "*" + filter + "*";
  if (m_cachedPatternString != patternString) {
    // A user ID is not a path: "*" and "?" must match a "/" as well, or a
    // key named "ACME A/S" or "(dev/ops)" drops out of the search and stays
    // ticked unseen while the listed rows are unticked.
    QRegularExpression re(
        QRegularExpression::wildcardToRegularExpression(
            patternString, QRegularExpression::NonPathWildcardConversion),
        QRegularExpression::CaseInsensitiveOption);
    if (re.isValid()) {
      m_cachedNameFilter = re;
      m_cachedPatternString = std::move(patternString);
    }
  }
  const QRegularExpression &nameFilter = m_cachedNameFilter;
  // Sorted once at the end: with sorting on, each badge and tick below
  // re-sorted every row added so far, and a .gpg-id of thousands of
  // unknown recipients kept the dialog from opening for minutes.
  ui->listWidget->setSortingEnabled(false);
  ui->listWidget->clear();

  for (int i = 0; i < m_userList.size(); ++i) {
    const auto &user = m_userList.at(i);
    if (!passesFilter(user, filter, nameFilter)) {
      continue;
    }

    // Built outside the list and added whole: an item made with the list as
    // its parent is in it at once, and each setter below then reports a
    // change for a row that has no user index yet.
    auto *item = new QListWidgetItem(buildUserText(user));
    applyUserStyling(item, user);
    item->setCheckState(user.enabled ? Qt::Checked : Qt::Unchecked);
    item->setData(Qt::UserRole, QVariant::fromValue(i));
    ui->listWidget->addItem(item);
  }
  // setSortingEnabled() only sets the flag; sortItems() sorts.
  ui->listWidget->sortItems();
  ui->listWidget->setSortingEnabled(true);
  updateOkButton();
}

bool UsersDialog::passesFilter(const UserInfo &user, const QString &filter,
                               const QRegularExpression &nameFilter) const {
  if (!filter.isEmpty() && !nameFilter.match(user.name).hasMatch()) {
    return false;
  }
  // A ticked key is one the folder is encrypted to: it is shown whatever
  // its state, or an expired or missing recipient stays in .gpg-id unseen and
  // cannot be unticked. "Show unusable keys" is about keys to add. A line
  // listed unticked without a lookup is shown too: OK would drop it unseen.
  if (user.enabled || ui->checkBox->isChecked() ||
      m_notLookedUp.contains(user.key_id)) {
    return true;
  }
  return user.isValid() && !isUserExpired(user);
}

auto UsersDialog::isUserExpired(const UserInfo &user) const -> bool {
  if (!m_cachedDateTimeValid) {
    m_cachedCurrentDateTime = QDateTime::currentDateTime();
    m_cachedDateTimeValid = true;
  }
  // gpg marks a key it already judged expired with validity 'e'.
  return user.validity == 'e' ||
         (user.expiry.isValid() && m_cachedCurrentDateTime > user.expiry);
}

namespace {
/**
 * @brief Text cut to a length a list row can draw at once.
 *
 * A .gpg-id line no key answers to is shown as written, up to the 1 MiB the
 * list may hold: Qt elided such a row on every paint in time quadratic in
 * its tabs and script changes, and the dialog hung for minutes. No user ID
 * or key ID is this long.
 * @param text A user ID or key ID.
 * @param maxShown How many characters of it to show at most.
 * @return The text, or its first @p maxShown characters followed by an
 *         ellipsis; a surrogate pair is never split.
 */
auto shortened(const QString &text, qsizetype maxShown = 256) -> QString {
  if (text.size() <= maxShown) {
    return text;
  }
  qsizetype cut = maxShown;
  if (text.at(cut - 1).isHighSurrogate()) {
    --cut;
  }
  return text.left(cut) + QChar(0x2026);
}
} // namespace

// Each name cut short and only the first few given, so that one long user
// ID cannot push the others out of the row's text.
auto UsersDialog::namesOf(const QStringList &fingerprints) const -> QString {
  constexpr qsizetype kMaxNames = 5;
  constexpr qsizetype kMaxNameShown = 40;
  QStringList names;
  for (const QString &fingerprint : fingerprints.mid(0, kMaxNames)) {
    QString name = fingerprint;
    for (qsizetype row = 0; row < qMin(m_keyringRows, m_userList.size());
         ++row) {
      if (keyIdsMatch(m_userList.at(row).key_id, fingerprint)) {
        name = m_userList.at(row).name;
        break;
      }
    }
    names << shortened(name, kMaxNameShown);
  }
  if (fingerprints.size() > kMaxNames) {
    names << QString(QChar(0x2026));
  }
  return names.join(QStringLiteral(", "));
}

QString UsersDialog::buildUserText(const UserInfo &user) const {
  // One line for the user ID: a line separator in it (gpg escapes only
  // ASCII) drew a line that looked like the key's fingerprint.
  // The key ID too: a recipient no key answers to is the .gpg-id line as
  // written, which may hold the same separators.
  QString text = Util::displayable(shortened(user.name), false) + "\n" +
                 Util::displayable(shortened(user.key_id), false);
  if (user.created.isValid()) {
    text += " " + tr("created") + " " +
            QLocale::system().toString(user.created, QLocale::ShortFormat);
  }
  if (user.expiry.isValid()) {
    text += " " + tr("expires") + " " +
            QLocale::system().toString(user.expiry, QLocale::ShortFormat);
  }
  return text;
}

void UsersDialog::applyUserStyling(QListWidgetItem *item,
                                   const UserInfo &user) const {
  const QString originalText = item->text();
  // Status badge first: an own key can be expired too, and then the marker
  // matters more than the "you can decrypt with this" colour.
  bool badged = true;
  // Expired before invalid: gpg gives an expired key validity 'e', which is
  // not a valid one, and "expired" says what to do about it.
  if (isUserExpired(user)) {
    // A lone dark-red foreground is unreadable on dark themes, and gpg
    // refuses to encrypt to expired keys anyway.
    item->setBackground(Qt::darkRed);
    item->setForeground(Qt::white);
    item->setText(tr("[EXPIRED] ") + originalText);
  } else if (!user.isValid()) {
    item->setBackground(Qt::darkRed);
    item->setForeground(Qt::white);
    item->setText(tr("[INVALID] ") + originalText);
  } else if (!user.fullyValid()) {
    item->setBackground(Qt::darkYellow);
    item->setForeground(Qt::white);
    item->setText(tr("[PARTIAL] ") + originalText);
  } else {
    item->setText(originalText);
    badged = false;
  }
  if (user.have_secret) {
    if (!badged) {
      item->setForeground(QApplication::palette().color(QPalette::Link));
    }
    QFont font = item->font();
    font.setBold(true);
    item->setFont(font);
  }
}

void UsersDialog::on_lineEdit_textChanged(const QString &filter) {
  populateList(filter);
}

void UsersDialog::on_checkBox_clicked() { populateList(ui->lineEdit->text()); }

void UsersDialog::selectImportedKey(const QString &importedKey) {
  // The stored key_id, not the item text.
  for (int i = 0; i < ui->listWidget->count(); ++i) {
    QListWidgetItem *item = ui->listWidget->item(i);
    bool ok = false;
    const int idx = item != nullptr ? item->data(Qt::UserRole).toInt(&ok) : -1;
    if (ok && idx >= 0 && idx < m_userList.size() &&
        !m_userList[idx].key_id.isEmpty() &&
        keyIdsMatch(m_userList[idx].key_id, importedKey)) {
      ui->listWidget->setCurrentItem(item);
      return;
    }
  }
}

void UsersDialog::on_importKeyButton_clicked() {
  ImportKeyDialog dialog(m_gpgExe, this);
  if (dialog.exec() != QDialog::Accepted) {
    return;
  }

  // Non-empty after Accepted, but an empty id would make the endsWith()
  // below match the first listed key.
  const QString importedKey = dialog.importedKeyId();
  if (importedKey.isEmpty()) {
    return;
  }

  // loadGpgKeys() rebuilds the key list from the keyring and drops every tick.
  // Remember which recipients were selected (the .gpg-id list and the user's
  // own ticks, including any "key not found" rows) and re-apply them after, so
  // importing a key does not silently remove the other recipients.
  QStringList selected;
  for (const UserInfo &user : std::as_const(m_userList)) {
    if (user.enabled) {
      selected.append(user.key_id);
    }
  }

  if (!loadGpgKeys()) {
    return;
  }

  // Re-apply the remembered selection. Most saved identifiers are a key ID that
  // is in the rebuilt list, so match those exactly first (no gpg lookup). An
  // identifier that does not match a row is one that was listed as "key not
  // found" - a short ID or email that gpg could not resolve, or whose key has
  // just been imported and now shows under its fingerprint. Hand those to
  // selectRecipients(), which resolves each against the refreshed keyring,
  // ticks the matching row, and re-adds a "key not found" row for any that
  // still does not resolve.
  QStringList unresolved;
  for (const QString &keyId : std::as_const(selected)) {
    bool matched = false;
    for (UserInfo &user : m_userList) {
      if (user.key_id == keyId) {
        user.enabled = true;
        matched = true;
      }
    }
    if (!matched) {
      unresolved.append(keyId);
    }
  }
  if (!unresolved.isEmpty()) {
    selectRecipients(unresolved);
  }

  // Clear the filter so the just-imported key is visible. setText("") still
  // emits textChanged once, so don't double-populate.
  {
    const QSignalBlocker blocker(ui->lineEdit);
    ui->lineEdit->clear();
  }
  populateList(QString());

  selectImportedKey(importedKey);
}
