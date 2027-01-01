// SPDX-FileCopyrightText: 2015 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include "usersdialog.h"
#include "importkeydialog.h"
#include "pass.h"
#include "passrunquestion.h"
#include "qtpasssettings.h"
#include "ui_usersdialog.h"
#include "util.h"
#include <QApplication>
#include <QCloseEvent>
#include <QDateTime>
#include <QDir>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QRegularExpression>
#include <QSet>
#include <QSignalBlocker>
#include <QWidget>
#include <algorithm>
#include <utility>

#ifdef QT_DEBUG
#include "debughelper.h"
#endif
/**
 * @brief UsersDialog::UsersDialog basic constructor
 * @param pass Active Pass backend.
 * @param s Application settings snapshot.
 * @param dir Password directory
 * @param parent
 */
UsersDialog::UsersDialog(Pass *pass, const AppSettings &s, QString dir,
                         QWidget *parent)
    : QDialog(parent), ui(new Ui::UsersDialog), m_pass(pass),
      m_passStore(s.passStore), m_gpgExe(s.gpgExecutable),
      m_dir(std::move(dir)) {
  Q_ASSERT(pass);
  ui->setupUi(this);
  showFolder();

  restoreDialogState();
  if (!loadGpgKeys()) {
    connect(ui->buttonBox, &QDialogButtonBox::rejected, this, &QDialog::reject);
    return;
  }

  loadRecipients();
  populateList();

  connectSignals();
}

void UsersDialog::showFolder() {
  const QString relative = QDir(QDir::cleanPath(m_passStore))
                               .relativeFilePath(QDir::cleanPath(m_dir));
  QString text;
  if (relative.isEmpty() || relative == QLatin1Char('.')) {
    text = tr("For the whole password store");
  } else {
    // A folder outside the store (no caller passes one) shows as it is.
    const bool outside = relative == QStringLiteral("..") ||
                         relative.startsWith(QStringLiteral("../")) ||
                         QDir::isAbsolutePath(relative);
    const QString shown = outside ? QDir::cleanPath(m_dir) : relative;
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

/**
 * @brief Restore dialog geometry from settings.
 */
void UsersDialog::restoreDialogState() {
  QByteArray savedGeometry = QtPassSettings::getDialogGeometry("usersDialog");
  bool hasSavedGeometry = !savedGeometry.isEmpty();
  if (hasSavedGeometry) {
    restoreGeometry(savedGeometry);
  }
  if (QtPassSettings::isDialogMaximized("usersDialog")) {
    showMaximized();
  } else if (hasSavedGeometry) {
    move(QtPassSettings::getDialogPos("usersDialog"));
    resize(QtPassSettings::getDialogSize("usersDialog"));
  }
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

  m_userList = users;
  return true;
}

void UsersDialog::markSecretKeys(QList<UserInfo> &users) {
  QList<UserInfo> secret_keys = m_pass->listKeys("", true);
  QSet<QString> secretKeyIds;
  for (const UserInfo &sec : secret_keys) {
    secretKeyIds.insert(sec.key_id);
  }
  for (auto &user : users) {
    if (secretKeyIds.contains(user.key_id)) {
      user.have_secret = true;
    }
  }
}

namespace {
/**
 * @brief The key ID or fingerprint @p line names: hex digits in a length
 *        gpg reads as one, with an optional 0x and trailing "!", or a
 *        fingerprint grouped with spaces.
 * @param line A recipient line.
 * @return The digits in upper case; empty for any other line.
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
  }
  static const QRegularExpression hex(QStringLiteral(
      "^(?:[0-9A-Fa-f]{8}|[0-9A-Fa-f]{16}|[0-9A-Fa-f]{40}|[0-9A-Fa-f]{64})$"));
  return hex.match(key).hasMatch() ? key.toUpper() : QString();
}

/**
 * @brief The address in a user ID: what stands between its last angle
 *        brackets, or the user ID itself when it is a bare address.
 * @param uid A user ID.
 * @return The address; empty when there is none.
 */
auto addressOf(const QString &uid) -> QString {
  const int open = uid.lastIndexOf(QLatin1Char('<'));
  const int close = uid.lastIndexOf(QLatin1Char('>'));
  if (open >= 0 && close > open) {
    return uid.mid(open + 1, close - open - 1).trimmed();
  }
  return uid.contains(QLatin1Char('@')) ? uid.trimmed() : QString();
}
} // namespace

auto UsersDialog::matchRecipients(const QStringList &lines,
                                  const QList<UserInfo> &keys)
    -> RecipientMatch {
  RecipientMatch match;
  for (const QString &line : lines) {
    const QString key = keyOfLine(line);
    QString term = line.trimmed();
    if (term.startsWith(QLatin1Char('<')) && term.endsWith(QLatin1Char('>'))) {
      term = term.mid(1, term.size() - 2).trimmed();
    }
    QList<int> rows;
    for (int row = 0; row < keys.size(); ++row) {
      const QString id = keys.at(row).key_id.toUpper();
      // Every user ID, not only the one shown: a line naming the real key's
      // second address must also find a look-alike that put it first.
      QStringList uids = keys.at(row).uids;
      if (!uids.contains(keys.at(row).name)) {
        uids << keys.at(row).name;
      }
      const auto namesTerm = [&term](const QString &uid) {
        return uid.compare(term, Qt::CaseInsensitive) == 0 ||
               (!addressOf(uid).isEmpty() &&
                addressOf(uid).compare(term, Qt::CaseInsensitive) == 0);
      };
      const bool hit =
          !key.isEmpty()
              // The primary key itself: a v4 key ID is its fingerprint's
              // tail, a v5/v6 one its head. A subkey does not count.
              ? (key.size() >= 40 ? id == key
                                  : id.endsWith(key) ||
                                        (id.size() == 64 && id.startsWith(key)))
              : std::any_of(uids.cbegin(), uids.cend(), namesTerm);
      if (hit) {
        rows << row;
      }
    }
    if (rows.size() == 1) {
      match.ticked << rows.first();
    } else if (rows.size() > 1) {
      match.ambiguous << line;
    } else {
      match.unmatched << line;
    }
  }
  return match;
}

void UsersDialog::loadRecipients() {
  const QStringList lines =
      Pass::getRecipientList(m_dir.isEmpty() ? "" : m_dir, m_passStore);
  const RecipientMatch match = matchRecipients(lines, m_userList);
  for (const int row : match.ticked) {
    m_userList[row].enabled = true;
  }
  // A line not ticked is kept as written (OK writes it back), so nothing a
  // key's maker chose is added and nothing the list said is dropped.
  const auto keep = [this](const QString &line, const QString &why) {
    UserInfo kept;
    kept.enabled = true;
    kept.key_id = line;
    kept.name = " ?? " + why;
    m_userList.append(kept);
  };
  for (const QString &line : match.ambiguous) {
    keep(line, tr("Matches more than one key; kept as written"));
  }
  // gpg's own answer tells a key that is missing from one that only does
  // not match exactly; asked for a few lines at most.
  constexpr int kMaxLookups = 10;
  int lookups = 0;
  for (const QString &line : match.unmatched) {
    const bool found =
        lookups++ < kMaxLookups && !m_pass->listKeys(line).isEmpty();
    keep(line, found ? tr("Not matched exactly; kept as written")
                     : tr("Key not found in keyring"));
  }
}

/**
 * @brief UsersDialog::~UsersDialog basic destructor.
 */
UsersDialog::~UsersDialog() { delete ui; }

/**
 * @brief UsersDialog::accept
 */
void UsersDialog::accept() {
  // The pass backend re-encrypts every entry itself: asked first when one
  // would gain a reader it does not have.
  if (!PassRunQuestion::confirm(this, m_passStore, [this] {
        return m_pass->entriesInitWouldWiden(m_dir, m_userList);
      })) {
    return;
  }
  m_pass->Init(m_dir, m_userList);

  QDialog::accept();
}

/**
 * @brief UsersDialog::closeEvent save window state on close.
 * @param event
 */
void UsersDialog::closeEvent(QCloseEvent *event) {
  QtPassSettings::setDialogGeometry("usersDialog", saveGeometry());
  if (!isMaximized()) {
    QtPassSettings::setDialogPos("usersDialog", pos());
    QtPassSettings::setDialogSize("usersDialog", size());
  }
  QtPassSettings::setDialogMaximized("usersDialog", isMaximized());
  event->accept();
}

/**
 * @brief UsersDialog::keyPressEvent clear the lineEdit when escape is pressed.
 * No action for Enter currently.
 * @param event
 */
void UsersDialog::keyPressEvent(QKeyEvent *event) {
  switch (event->key()) {
  case Qt::Key_Escape:
    ui->lineEdit->clear();
    break;
  default:
    break;
  }
}

/**
 * @brief UsersDialog::itemChange update the item information.
 * @param item
 */
void UsersDialog::itemChange(QListWidgetItem *item) {
  if (!item) {
    return;
  }
  bool ok = false;
  const int index = item->data(Qt::UserRole).toInt(&ok);
  if (!ok) {
#ifdef QT_DEBUG
    qWarning() << "UsersDialog::itemChange: invalid user index data for item";
#endif
    return;
  }
  if (index < 0 || index >= m_userList.size()) {
#ifdef QT_DEBUG
    qWarning() << "UsersDialog::itemChange: user index out of range:" << index
               << "valid range is [0," << (m_userList.size() - 1) << "]";
#endif
    return;
  }
  m_userList[index].enabled = item->checkState() == Qt::Checked;
}

/**
 * @brief UsersDialog::populateList update the view based on filter options
 * (such as searching).
 * @param filter
 */
void UsersDialog::populateList(const QString &filter) {
  // Invalidate cached datetime so expiry checks use fresh current time
  m_cachedDateTimeValid = false;

  QString patternString = "*" + filter + "*";
  if (m_cachedPatternString != patternString) {
    QRegularExpression re(
        QRegularExpression::wildcardToRegularExpression(patternString),
        QRegularExpression::CaseInsensitiveOption);
    if (re.isValid()) {
      m_cachedNameFilter = re;
      m_cachedPatternString = patternString;
    }
  }
  const QRegularExpression &nameFilter = m_cachedNameFilter;
  ui->listWidget->clear();

  for (int i = 0; i < m_userList.size(); ++i) {
    const auto &user = m_userList.at(i);
    if (!passesFilter(user, filter, nameFilter)) {
      continue;
    }

    auto *item = new QListWidgetItem(buildUserText(user), ui->listWidget);
    applyUserStyling(item, user);
    item->setCheckState(user.enabled ? Qt::Checked : Qt::Unchecked);
    item->setData(Qt::UserRole, QVariant::fromValue(i));
    ui->listWidget->addItem(item);
  }
}

/**
 * @brief Checks if a user passes the filter criteria.
 * @param user User to check
 * @param filter Filter string
 * @param nameFilter Compiled name filter regex
 * @return true if user passes filter
 */
bool UsersDialog::passesFilter(const UserInfo &user, const QString &filter,
                               const QRegularExpression &nameFilter) const {
  if (!filter.isEmpty() && !nameFilter.match(user.name).hasMatch()) {
    return false;
  }
  if (!user.isValid() && !ui->checkBox->isChecked()) {
    return false;
  }
  const bool expired = isUserExpired(user);
  return !(expired && !ui->checkBox->isChecked());
}

/**
 * @brief Checks if a user's key has expired.
 * @param user User to check
 * @return true if user's key is expired
 */
auto UsersDialog::isUserExpired(const UserInfo &user) const -> bool {
  if (!m_cachedDateTimeValid) {
    m_cachedCurrentDateTime = QDateTime::currentDateTime();
    m_cachedDateTimeValid = true;
  }
  return user.expiry.toSecsSinceEpoch() > 0 &&
         m_cachedCurrentDateTime > user.expiry;
}

/**
 * @brief Builds display text for a user.
 * @param user User to format
 * @return Formatted user text
 */
QString UsersDialog::buildUserText(const UserInfo &user) const {
  // A name comes from the key, which anyone can make: a line or paragraph
  // separator in it drew a second line that read as the key's own.
  QString text = Util::displayable(user.name, false) + "\n" +
                 Util::displayable(user.key_id, false);
  if (user.created.toSecsSinceEpoch() > 0) {
    text += " " + tr("created") + " " +
            QLocale::system().toString(user.created, QLocale::ShortFormat);
  }
  if (user.expiry.toSecsSinceEpoch() > 0) {
    text += " " + tr("expires") + " " +
            QLocale::system().toString(user.expiry, QLocale::ShortFormat);
  }
  return text;
}

/**
 * @brief Applies visual styling to a user list item based on key status.
 * @param item List widget item to style
 * @param user User whose status determines styling
 */
void UsersDialog::applyUserStyling(QListWidgetItem *item,
                                   const UserInfo &user) const {
  const QString originalText = item->text();
  if (user.have_secret) {
    const QPalette palette = QApplication::palette();
    item->setForeground(palette.color(QPalette::Link));
    QFont font = item->font();
    font.setBold(true);
    item->setFont(font);
  } else if (!user.isValid()) {
    item->setBackground(Qt::darkRed);
    item->setForeground(Qt::white);
    item->setText(tr("[INVALID] ") + originalText);
  } else if (isUserExpired(user)) {
    item->setForeground(Qt::darkRed);
    item->setText(tr("[EXPIRED] ") + originalText);
  } else if (!user.fullyValid()) {
    item->setBackground(Qt::darkYellow);
    item->setForeground(Qt::white);
    item->setText(tr("[PARTIAL] ") + originalText);
  } else {
    item->setText(originalText);
  }
}

/**
 * @brief UsersDialog::on_lineEdit_textChanged typing in the searchbox.
 * @param filter
 */
void UsersDialog::on_lineEdit_textChanged(const QString &filter) {
  populateList(filter);
}

/**
 * @brief UsersDialog::on_checkBox_clicked filtering.
 */
void UsersDialog::on_checkBox_clicked() { populateList(ui->lineEdit->text()); }

void UsersDialog::on_importKeyButton_clicked() {
  ImportKeyDialog dialog(m_gpgExe, this);
  if (dialog.exec() != QDialog::Accepted) {
    return;
  }

  // dialog.exec() == Accepted is only reachable after a successful import
  // (see ImportKeyDialog::importFromString), so importedKeyId() is non-empty
  // by construction. Guard anyway: an empty value would make the
  // bidirectional endsWith() below match the first listed key.
  const QString importedKey = dialog.importedKeyId();
  if (importedKey.isEmpty()) {
    return;
  }

  if (!loadGpgKeys()) {
    return;
  }

  // Clear the filter so the just-imported key is visible. setText("") still
  // emits textChanged once, so don't double-populate.
  {
    const QSignalBlocker blocker(ui->lineEdit);
    ui->lineEdit->clear();
  }
  populateList(QString());

  // Match against the user's stored key_id, not the visible item text.
  // gpg can return a 16-char long key id (IMPORTED status line) or a
  // 40-char fingerprint (IMPORT_OK status line); compare both directions
  // so a long-id match works against a fingerprint hit and vice versa.
  for (int i = 0; i < ui->listWidget->count(); ++i) {
    QListWidgetItem *item = ui->listWidget->item(i);
    if (item == nullptr) {
      continue;
    }
    bool ok = false;
    const int idx = item->data(Qt::UserRole).toInt(&ok);
    if (!ok || idx < 0 || idx >= m_userList.size()) {
      continue;
    }
    const QString &keyId = m_userList[idx].key_id;
    if (keyId.isEmpty()) {
      continue;
    }
    // Only perform endsWith checks when the suffix being matched is at least
    // 16 chars to avoid false positives with short IDs.
    if ((keyId.length() >= 16 &&
         importedKey.endsWith(keyId, Qt::CaseInsensitive)) ||
        (importedKey.length() >= 16 &&
         keyId.endsWith(importedKey, Qt::CaseInsensitive))) {
      ui->listWidget->setCurrentItem(item);
      break;
    }
  }
}
