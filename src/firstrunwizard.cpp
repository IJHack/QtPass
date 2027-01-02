// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements FirstRunWizard and its pages; the store is created and
 * initialised in FirstRunWizard::initialiseStore() on Finish.
 */
#include "firstrunwizard.h"
#include "executor.h"
#include "gpgkeystate.h"
#include "imitatepass.h"
#include "keygendialog.h"
#include "passbackendfactory.h"
#include "plainmessagebox.h"
#include "profileinit.h"
#include "qtpasssettings.h"
#include "settingsconstants.h"
#include "util.h"
#include <QCheckBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPushButton>
#include <QSystemTrayIcon>
#include <QToolButton>
#include <QVBoxLayout>
#include <functional>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {

/// A line edit with a "…" button that opens a file or folder picker.
auto pathRow(QLineEdit *edit, QWidget *parent,
             const std::function<QString()> &pick) -> QWidget * {
  auto *row = new QWidget(parent);
  auto *layout = new QHBoxLayout(row);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->addWidget(edit);
  auto *browse = new QToolButton(row);
  browse->setText(QStringLiteral("…"));
  browse->setToolTip(FirstRunWizard::tr("Browse"));
  layout->addWidget(browse);
  QObject::connect(browse, &QToolButton::clicked, edit, [edit, pick]() {
    const QString chosen = pick();
    if (!chosen.isEmpty()) {
      edit->setText(chosen);
      emit edit->textEdited(chosen);
    }
  });
  return row;
}

auto runnable(const QString &exe) -> bool {
  return Executor::parseWslCommand(exe).has_value() ||
         (!exe.isEmpty() && QFileInfo(exe).isExecutable());
}

} // namespace

// --------------------------------------------------------------------------

FirstRunWizard::FirstRunWizard(QWidget *parent)
    : QWizard(parent), m_settings(QtPassSettings::load()),
      m_detectChoices(QtPassSettings::getInstance()
                          ->value(SettingsConstants::firstRunPending, false)
                          .toBool()) {
  setWindowTitle(tr("Welcome to QtPass"));
  setWizardStyle(QWizard::ModernStyle);
  setOption(QWizard::NoBackButtonOnStartPage);
  setOption(QWizard::HaveHelpButton, false);

  auto *intro = new QWizardPage(this);
  intro->setTitle(tr("Welcome to QtPass"));
  auto *introLayout = new QVBoxLayout(intro);
  auto *introText = new QLabel(
      tr("QtPass is a graphical front-end for <i>pass</i>, the standard Unix "
         "password manager: every password is a file encrypted with GnuPG, "
         "kept in a folder you can put under Git.<br><br>The next pages find "
         "GnuPG, make sure you have a key to encrypt to and pick the folder "
         "your passwords live in. Nothing is written until you press "
         "Finish."),
      intro);
  introText->setWordWrap(true);
  introText->setTextFormat(Qt::RichText);
  introLayout->addWidget(introText);
  setPage(IntroPage, intro);
  setPage(ProgramsPage, new ProgramsWizardPage(this));
  setPage(KeyPage, new KeyWizardPage(this));
  setPage(StorePage, new StoreWizardPage(this));
  setPage(DonePage, new DoneWizardPage(this));
  setStartId(IntroPage);
  resize(640, 480);
}

auto FirstRunWizard::secretKeys(const QString &gpgExecutable, QString *problem)
    -> QList<UserInfo> {
  if (!runnable(gpgExecutable)) {
    return {};
  }
  QString out;
  QString err;
  const int rc = Executor::executeBlocking(
      gpgExecutable,
      {QStringLiteral("--no-tty"), QStringLiteral("--with-colons"),
       QStringLiteral("--with-fingerprint"),
       QStringLiteral("--list-secret-keys")},
      &out, &err);
  if (rc != 0 && problem != nullptr) {
    constexpr qsizetype kMaxProblem = 400;
    // It may quote a user ID someone else chose: no bidi overrides or other
    // controls that change how the text around them reads.
    *problem = Util::displayable(err.trimmed());
    if (problem->size() > kMaxProblem) {
      *problem = problem->left(kMaxProblem) + QChar(0x2026);
    }
  }
  // Exit 2 is gpg's "an error occurred", also after a complete listing in
  // which one key could not be handled: setup must not stall on that key.
  if (rc != 0 && rc != 2) {
    return {};
  }
  return parseGpgColonOutput(out, true);
}

auto FirstRunWizard::isStore(const QString &path) -> bool {
  return !path.isEmpty() &&
         QFile::exists(QDir(path).filePath(QStringLiteral(".gpg-id")));
}

auto FirstRunWizard::initialiseStore(const QString &store) -> bool {
  QList<UserInfo> recipients;
  for (const UserInfo &key : std::as_const(m_keys)) {
    if (key.enabled) {
      recipients.append(key);
    }
  }
  const bool created = !QDir(store).exists();
  if (created && !Util::mkpathForStore(store)) {
    PlainMessageBox::warning(
        this, tr("Error"),
        tr("Failed to create password-store at: %1").arg(store));
    return false;
  }
#ifdef Q_OS_WIN
  // Only a folder made here is hidden, like ~/.password-store on Unix; a
  // folder the user picked keeps its attributes.
  if (created) {
    SetFileAttributes(store.toStdWString().c_str(), FILE_ATTRIBUTE_HIDDEN);
  }
#endif
  QString note;
  if (!ProfileInit::initialise(store, recipients, m_settings, m_settings.useGit,
                               &note)) {
    // ProfileInit writes .gpg-id before it signs and commits; take it back so
    // a second Finish runs the whole initialisation again instead of finding
    // a store that looks finished.
    QFile::remove(QDir(store).filePath(QStringLiteral(".gpg-id")));
    QFile::remove(QDir(store).filePath(QStringLiteral(".gpg-id.sig")));
    PlainMessageBox::warning(this, tr("Password store not initialised"), note);
    return false;
  }
  if (!note.isEmpty()) {
    // ProfileInit's own note talks of switching profiles; on the first run
    // the folder simply becomes the store.
    PlainMessageBox::show(
        this, QMessageBox::Information, tr("Password store"),
        tr("%1 already contains encrypted files; they were not "
           "re-encrypted to the ticked keys. Open Users after the start "
           "to do that.")
            .arg(QDir::toNativeSeparators(store)));
  }
  return true;
}

auto FirstRunWizard::initialiseGit(const QString &store) -> bool {
  QString note;
  if (ProfileInit::initGit(store, m_settings, &note)) {
    return true;
  }
  // Take the repository back too, so a second Finish retries the whole thing
  // instead of skipping a .git that never got its first commit.
  QDir(QDir(store).filePath(QStringLiteral(".git"))).removeRecursively();
  PlainMessageBox::warning(this, tr("Password store not initialised"), note);
  return false;
}

void FirstRunWizard::accept() {
  // The Finish button validates the page before calling this; a programmatic
  // accept() gets the same treatment so the last page's choices are in.
  if (currentPage() != nullptr && !currentPage()->validatePage()) {
    return;
  }
  const QString store = QDir::cleanPath(m_settings.passStore);
  // A profile's store opens as that profile, with its signing key: taken
  // before a new store's list is written, so it is signed with that key.
  // A refused or failed setup puts the previous choice back for a retry.
  const QString wasActive = m_settings.activeProfile;
  const QString wasKey = m_settings.passSigningKey;
  const QString wasStore = m_settings.passStore;
  // Matched as it is saved: the typed spelling can name another folder (a
  // link followed by "..").
  m_settings.passStore = Util::normalizeFolderPath(store);
  QtPassSettings::takeProfileOfStore(m_settings, QtPassSettings::getProfiles());
  const bool needsGit =
      m_settings.useGit && !QDir(store).exists(QStringLiteral(".git"));
  const bool ready = !isStore(store) ? initialiseStore(store)
                     : needsGit      ? initialiseGit(store)
                                     : true;
  if (!ready) {
    m_settings.activeProfile = wasActive;
    m_settings.passSigningKey = wasKey;
    m_settings.passStore = wasStore;
    return;
  }
  m_settings.passStore = Util::normalizeFolderPath(store);
  QtPassSettings::save(m_settings);
  // Chosen now: a later run (the store lost its list) keeps these choices.
  QtPassSettings::getInstance()->remove(SettingsConstants::firstRunPending);
  // The backend cached the old paths at construction.
  PassBackendFactory::invalidate();
  QWizard::accept();
}

// --------------------------------------------------------------------------

ProgramsWizardPage::ProgramsWizardPage(FirstRunWizard *wizard)
    : QWizardPage(wizard), m_wizard(wizard), m_gpg(new QLineEdit(this)),
      m_git(new QLineEdit(this)), m_pass(new QLineEdit(this)),
      m_usePass(new QCheckBox(tr("Use the pass command-line tool"), this)),
      m_gpgStatus(new QLabel(this)) {
  setTitle(tr("Programs"));
  setSubTitle(tr("GnuPG does the encrypting. pass and Git are optional; "
                 "QtPass can do their work itself."));
  auto *layout = new QFormLayout(this);
  auto pickExe = [this]() {
    return QFileDialog::getOpenFileName(this, tr("Select executable"),
                                        QString(), tr("All files (*)"));
  };
  layout->addRow(tr("GnuPG"), pathRow(m_gpg, this, pickExe));
  m_gpgStatus->setWordWrap(true);
  layout->addRow(QString(), m_gpgStatus);
  layout->addRow(tr("Git"), pathRow(m_git, this, pickExe));
  layout->addRow(tr("pass"), pathRow(m_pass, this, pickExe));
  m_usePass->setToolTip(tr("Run the pass script for every operation instead "
                           "of calling gpg and git directly"));
  layout->addRow(QString(), m_usePass);
  for (QLineEdit *edit : {m_gpg, m_git, m_pass}) {
    connect(edit, &QLineEdit::textEdited, this,
            &ProgramsWizardPage::updateStatus);
  }
}

void ProgramsWizardPage::initializePage() {
  AppSettings &s = m_wizard->m_settings;
  // QtPassSettings::initExecutables() fills empty paths from PATH only; a
  // stored path whose binary has moved would be shown as an error here, so
  // look it up again in that case.
  auto detect = [](QString &stored, const QStringList &names) {
    if (runnable(stored)) {
      return;
    }
    for (const QString &name : names) {
      const QString found = Util::findBinaryInPath(name);
      if (!found.isEmpty()) {
        stored = found;
        return;
      }
    }
  };
  detect(s.gpgExecutable, {QStringLiteral("gpg2"), QStringLiteral("gpg")});
  detect(s.gitExecutable, {QStringLiteral("git")});
  detect(s.passExecutable, {QStringLiteral("pass")});
  detect(s.pwgenExecutable, {QStringLiteral("pwgen")});
  m_gpg->setText(s.gpgExecutable);
  m_git->setText(s.gitExecutable);
  m_pass->setText(s.passExecutable);
  // Detected only the first time: a choice saved before (the wizard also
  // runs for a store whose recipient list went missing) stays, or Next and
  // Finish switched the backend without a word.
  m_usePass->setChecked(m_wizard->m_detectChoices
                            ? s.usePass || runnable(s.passExecutable)
                            : s.usePass);
  updateStatus();
}

void ProgramsWizardPage::updateStatus() {
  const QString gpg = m_gpg->text().trimmed();
  if (gpg.isEmpty()) {
    m_gpgStatus->setText(tr("GnuPG was not found. Install it (gpg or gpg2) "
                            "and enter its location here."));
  } else if (!runnable(gpg)) {
    m_gpgStatus->setText(tr("%1 is not an executable file.").arg(gpg));
  } else {
    m_gpgStatus->setText(QString());
  }
  m_usePass->setEnabled(runnable(m_pass->text().trimmed()));
  if (!m_usePass->isEnabled()) {
    m_usePass->setChecked(false);
  }
  emit completeChanged();
}

auto ProgramsWizardPage::isComplete() const -> bool {
  return runnable(m_gpg->text().trimmed());
}

auto ProgramsWizardPage::validatePage() -> bool {
  AppSettings &s = m_wizard->m_settings;
  s.gpgExecutable = m_gpg->text().trimmed();
  s.gitExecutable = m_git->text().trimmed();
  s.passExecutable = m_pass->text().trimmed();
  s.usePass = m_usePass->isChecked();
  return true;
}

// --------------------------------------------------------------------------

KeyWizardPage::KeyWizardPage(FirstRunWizard *wizard)
    : QWizardPage(wizard), m_wizard(wizard), m_list(new QListWidget(this)),
      m_generate(new QPushButton(tr("Generate a new key pair…"), this)),
      m_status(new QLabel(this)) {
  setTitle(tr("Your key"));
  setSubTitle(tr("Passwords are encrypted to GnuPG keys. Tick the keys that "
                 "should be able to open a new store; you need at least one "
                 "with its secret half on this machine."));
  auto *layout = new QVBoxLayout(this);
  layout->addWidget(m_list);
  // What gpg reports is shown here: as text, never as markup.
  m_status->setTextFormat(Qt::PlainText);
  m_status->setWordWrap(true);
  layout->addWidget(m_status);
  auto *buttons = new QHBoxLayout;
  buttons->addStretch();
  buttons->addWidget(m_generate);
  layout->addLayout(buttons);
  connect(m_generate, &QPushButton::clicked, this, &KeyWizardPage::generate);
  connect(m_list, &QListWidget::itemChanged, this,
          [this]() { emit completeChanged(); });
}

void KeyWizardPage::initializePage() { reload(); }

void KeyWizardPage::reload() {
  // What the user ticked and unticked so far, by key. The page lists again
  // after the key dialog and after Back and Next: giving every row its
  // default again ticked a key the user had unticked, and Finish then wrote
  // it to the new store's recipients. Kept for the life of the page: a
  // listing that fails, or leaves a key out, takes no choice with it. A row
  // the user could not tick (an expired key) is no choice of theirs.
  for (int i = 0; i < m_list->count() && i < m_wizard->m_keys.size(); ++i) {
    if ((m_list->item(i)->flags() & Qt::ItemIsEnabled) != 0) {
      m_chosen.insert(m_wizard->m_keys.at(i).key_id,
                      m_list->item(i)->checkState() == Qt::Checked);
    }
  }
  QString problem;
  m_wizard->m_keys =
      FirstRunWizard::secretKeys(m_wizard->m_settings.gpgExecutable, &problem);
  m_list->clear();
  const QDateTime now = QDateTime::currentDateTime();
  for (UserInfo &key : m_wizard->m_keys) {
    // An expired or otherwise unusable key would make every encryption to
    // the new store fail; list it, but do not tick it.
    QString why;
    if (key.expiry.isValid() && key.expiry < now) {
      why = tr("expired");
    } else if (!key.isValid()) {
      why = tr("not usable");
    }
    const bool usable = why.isEmpty();
    // Only a key the user trusts ultimately, which gpg gives the keys made
    // here, starts ticked. A colleague's key can be in this listing too: a
    // secret key block imported from them, or a public one bound to the
    // user's own subkey (gpg lists it as sec#). Certified, it shows as fully
    // valid, and ticked by default every new entry would be encrypted to them.
    // A key listed before keeps the user's choice.
    key.enabled = usable && m_chosen.value(key.key_id, key.validity == 'u');
    QString label = QStringLiteral("%1\n%2").arg(key.name, key.key_id);
    if (!usable) {
      label += QStringLiteral(" (%1)").arg(why);
    }
    auto *item = new QListWidgetItem(label, m_list);
    item->setFlags(usable ? (item->flags() | Qt::ItemIsUserCheckable)
                          : (item->flags() & ~Qt::ItemIsEnabled));
    item->setCheckState(key.enabled ? Qt::Checked : Qt::Unchecked);
  }
  // gpg's own words when it did not exit cleanly: "no secret key yet" would
  // send the user to make a key they may well have.
  if (!problem.isEmpty()) {
    //: %1 is what GnuPG reported, in its own words.
    m_status->setText(tr("GnuPG reported a problem while listing the secret "
                         "keys:\n%1")
                          .arg(problem));
  } else {
    m_status->setText(
        m_wizard->m_keys.isEmpty()
            ? tr("GnuPG has no secret key yet. Generate one here, "
                 "or import your existing key with gpg first.")
            : QString());
  }
  emit completeChanged();
}

void KeyWizardPage::generate() {
  // A backend of the wizard's own, set up from its copy of the settings, so
  // the chosen gpg is used and nothing is written before Finish. Each Pass
  // owns its Executor; the shared backend is not involved.
  ImitatePass pass;
  pass.init(m_wizard->m_settings);
  KeygenDialog d(m_wizard->m_settings.gpgExecutable, &pass, this);
  d.exec();
  reload();
}

auto KeyWizardPage::isComplete() const -> bool { return true; }

auto KeyWizardPage::validatePage() -> bool {
  for (int i = 0; i < m_list->count() && i < m_wizard->m_keys.size(); ++i) {
    m_wizard->m_keys[i].enabled = m_list->item(i)->checkState() == Qt::Checked;
  }
  return true;
}

// --------------------------------------------------------------------------

StoreWizardPage::StoreWizardPage(FirstRunWizard *wizard)
    : QWizardPage(wizard), m_wizard(wizard), m_path(new QLineEdit(this)),
      m_useGit(new QCheckBox(tr("Keep the store under Git"), this)),
      m_status(new QLabel(this)) {
  setTitle(tr("Password store"));
  setSubTitle(tr("The folder your passwords live in. An existing store is "
                 "used as it is; an empty or missing folder is set up for "
                 "the keys you ticked."));
  auto *layout = new QFormLayout(this);
  layout->addRow(tr("Folder"), pathRow(m_path, this, [this]() {
                   return QFileDialog::getExistingDirectory(
                       this, tr("Choose the password store folder"),
                       m_path->text());
                 }));
  m_status->setWordWrap(true);
  layout->addRow(QString(), m_status);
  layout->addRow(QString(), m_useGit);
  connect(m_path, &QLineEdit::textEdited, this, &StoreWizardPage::updateStatus);
}

void StoreWizardPage::initializePage() {
  QString path = m_wizard->m_settings.passStore;
  if (path.isEmpty()) {
    path = Util::findPasswordStore();
  }
  m_path->setText(QDir::toNativeSeparators(QDir::cleanPath(path)));
  const QString clean = QDir::cleanPath(path);
  const bool repository = QDir(clean).exists(QStringLiteral(".git"));
  bool haveGit = runnable(m_wizard->m_settings.gitExecutable);
  // A first commit needs a name and an e-mail; without them Finish would
  // fail at the very end. Ask git now and say what to do instead.
  const bool identity =
      haveGit && (repository || ProfileInit::gitIdentityConfigured(
                                    QDir::homePath(), m_wizard->m_settings));
  m_useGit->setToolTip(
      haveGit && !identity
          ? tr("Git has no name and e-mail to commit with yet. Run\n"
               "git config --global user.name \"Your Name\"\n"
               "git config --global user.email you@example.org\n"
               "and turn Git on in Settings afterwards.")
          : tr("Every change becomes a commit; a folder that is no "
               "repository yet gets one"));
  haveGit = haveGit && identity;
  m_useGit->setEnabled(haveGit);
  // On for a repository or a store still to be made, off for an existing
  // store that is no repository: turning Git on there would make every
  // remove fail in a folder git knows nothing about. A choice saved before
  // stays (see ProgramsWizardPage::initializePage()).
  m_useGit->setChecked(haveGit &&
                       (m_wizard->m_detectChoices
                            ? m_wizard->m_settings.useGit || repository ||
                                  !FirstRunWizard::isStore(clean)
                            : m_wizard->m_settings.useGit));
  updateStatus();
}

auto StoreWizardPage::recipients() const -> int {
  int ticked = 0;
  for (const UserInfo &key : std::as_const(m_wizard->m_keys)) {
    ticked += key.enabled ? 1 : 0;
  }
  return ticked;
}

void StoreWizardPage::updateStatus() {
  const QString path = QDir::cleanPath(m_path->text().trimmed());
  QString text;
  if (path.isEmpty()) {
    text = tr("Enter a folder.");
  } else if (FirstRunWizard::isStore(path)) {
    const int entries = static_cast<int>(
        Util::regularFilesUnder(path, {QStringLiteral("*.gpg")}).size());
    text = tr("An existing password store with %n entries.", nullptr, entries);
  } else if (QDir(path).exists()) {
    text = QDir(path).isEmpty()
               ? tr("An empty folder; it will be set up as a password store.")
               : tr("This folder is not a password store yet; a .gpg-id for "
                    "the ticked keys will be written into it.");
  } else {
    text = tr("The folder does not exist yet; it will be created.");
  }
  if (!path.isEmpty() && !FirstRunWizard::isStore(path) && recipients() == 0) {
    text += QLatin1Char(' ') +
            tr("Go back and tick at least one key to encrypt it to.");
  }
  m_status->setText(text);
  emit completeChanged();
}

auto StoreWizardPage::isComplete() const -> bool {
  const QString path = QDir::cleanPath(m_path->text().trimmed());
  if (path.isEmpty()) {
    return false;
  }
  return FirstRunWizard::isStore(path) || recipients() > 0;
}

auto StoreWizardPage::validatePage() -> bool {
  m_wizard->m_settings.passStore =
      QDir::fromNativeSeparators(m_path->text().trimmed());
  m_wizard->m_settings.useGit = m_useGit->isEnabled() && m_useGit->isChecked();
  return true;
}

// --------------------------------------------------------------------------

DoneWizardPage::DoneWizardPage(FirstRunWizard *wizard)
    : QWizardPage(wizard), m_wizard(wizard), m_summary(new QLabel(this)),
      m_hidePassword(new QCheckBox(tr("Hide passwords until asked"), this)),
      m_trayIcon(new QCheckBox(tr("Show an icon in the system tray"), this)) {
  setTitle(tr("Ready"));
  setSubTitle(tr("Everything else can be changed later in Settings."));
  auto *layout = new QVBoxLayout(this);
  m_summary->setWordWrap(true);
  m_summary->setTextFormat(Qt::RichText);
  layout->addWidget(m_summary);
  layout->addSpacing(12);
  m_hidePassword->setToolTip(
      tr("Show the password line as dots; Show password reveals it"));
  layout->addWidget(m_hidePassword);
  layout->addWidget(m_trayIcon);
  layout->addStretch();
  setFinalPage(true);
}

void DoneWizardPage::initializePage() {
  const AppSettings &s = m_wizard->m_settings;
  const QString store = QDir::toNativeSeparators(QDir::cleanPath(s.passStore));
  QStringList lines;
  lines << tr("Store: %1").arg(store.toHtmlEscaped());
  if (FirstRunWizard::isStore(s.passStore)) {
    lines << tr("It is already a password store and is used as it is.");
  } else if (s.useGit) {
    lines << tr("It will be set up for the ticked keys and put under Git.");
  } else {
    lines << tr("It will be set up for the ticked keys.");
  }
  lines << tr("GnuPG: %1").arg(s.gpgExecutable.toHtmlEscaped());
  lines << (s.usePass ? tr("Operations run through pass.")
                      : tr("Operations run through gpg and git directly."));
  m_summary->setText(lines.join(QStringLiteral("<br>")));
  m_hidePassword->setChecked(true);
  const bool tray = QSystemTrayIcon::isSystemTrayAvailable();
  m_trayIcon->setVisible(tray);
  m_trayIcon->setChecked(tray && s.useTrayIcon);
}

auto DoneWizardPage::validatePage() -> bool {
  m_wizard->m_settings.hidePassword = m_hidePassword->isChecked();
  m_wizard->m_settings.useTrayIcon =
      m_trayIcon->isVisible() && m_trayIcon->isChecked();
  return true;
}
