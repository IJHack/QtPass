// SPDX-FileCopyrightText: 2014 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements ConfigDialog: loading and reading the widgets
 * (applySettings(), readSettings()), the profile table with its validation
 * (validate(), problemsOf(), sharingTheKey()) and the initialisation of
 * stores for profiles added in the dialog (initializeNewProfiles()).
 */
#include "configdialog.h"
#include "appsettings.h"
#include "executor.h"
#include "gpgkeystate.h"
#include "keygendialog.h"
#include "plainmessagebox.h"
#include "profileinit.h"
#include "qtpasssettings.h"
#include "sshauthsock.h"
#include "themedicon.h"
#include "ui_configdialog.h"
#include "usersdialog.h"
#include "util.h"
#include "windowstatestore.h"
#include <QClipboard>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGuiApplication>
#include <QHash>
#include <QLabel>
#include <QListWidgetItem>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>
#include <QSystemTrayIcon>
#include <algorithm>
#include <utility>
#ifdef Q_OS_WIN
#include <windows.h>
#endif

#include "qtpasslogging.h"

ConfigDialog::ConfigDialog(QWidget *parent)
    : QDialog(parent), ui(new Ui::ConfigDialog) {
  ui->setupUi(this);

  // The .ui names the bundled SVGs as fallbacks, which shows them in the
  // one grey the files carry. These follow the palette instead.
  ui->addButton->setIcon(ThemedIcon::fromTheme(QStringLiteral("list-add"),
                                               QStringLiteral("document-new")));
  ui->deleteButton->setIcon(ThemedIcon::fromTheme(QStringLiteral("list-remove"),
                                                  QStringLiteral("edit-delete"),
                                                  ThemedIcon::Ink::Signal));

  WindowStateStore::attach(*this, QStringLiteral("configDialog"));

  // setSpecialValueText() in retranslateUi() drops the size hint without
  // telling the layout, which then sizes the box for "0" and shows "ver".
  ui->spinBoxAutoclearSeconds->updateGeometry();
  ui->spinBoxAutoclearPanelSeconds->updateGeometry();

  // The secret field names only mean something while passwords are hidden.
  connect(ui->checkBoxHidePassword, &QCheckBox::toggled, this,
          [this] { updateSecretFieldsEnabled(); });
  connect(ui->checkBoxHideSecretFields, &QCheckBox::toggled, this,
          [this] { updateSecretFieldsEnabled(); });
  connect(ui->checkBoxHideAllFields, &QCheckBox::toggled, this,
          [this] { updateSecretFieldsEnabled(); });
  connect(ui->buttonDefaultSecretFields, &QPushButton::clicked, this, [this] {
    ui->lineEditSecretFields->setText(
        AppSettings::defaultSecretFieldNames().join(QStringLiteral(", ")));
  });
  // "Seconds" says nothing next to "Never" (the spin box's 0).
  // Restoring is part of clearing: only there when the clipboard is cleared.
  connect(ui->spinBoxAutoclearSeconds, &QSpinBox::valueChanged, this,
          [this](int value) {
            ui->labelSeconds->setVisible(value > 0);
            ui->checkBoxRestoreClipboard->setVisible(value > 0);
          });
  connect(ui->spinBoxAutoclearPanelSeconds, &QSpinBox::valueChanged, this,
          [this](int value) { ui->labelPanelSeconds->setVisible(value > 0); });
  connect(
      ui->comboBoxFields, &QComboBox::currentIndexChanged, this,
      [this](int index) { ui->plainTextEditTemplate->setEnabled(index > 0); });

  const AppSettings s = QtPassSettings::load();
  applySettings(s);

  if (!QSystemTrayIcon::isSystemTrayAvailable()) {
    ui->checkBoxUseTrayIcon->setEnabled(false);
    ui->checkBoxUseTrayIcon->setToolTip(tr("System tray is not available"));
    ui->checkBoxHideOnClose->setEnabled(false);
    ui->checkBoxStartMinimized->setEnabled(false);
  }

  // Wayland has no client-side "keep above" — Qt::WindowStaysOnTopHint is
  // silently ignored there (stacking belongs to the compositor). Say so
  // instead of offering a checkbox that does nothing.
  if (QGuiApplication::platformName().startsWith(QLatin1String("wayland"))) {
    ui->checkBoxAlwaysOnTop->setEnabled(false);
    ui->checkBoxAlwaysOnTop->setToolTip(
        tr("Not available on Wayland; use your compositor's "
           "\"keep above\" window rule instead"));
  }

#if defined(Q_OS_WIN)
  // checkBoxUseOtp stays visible: OTP is generated in-process, not by the
  // Unix-only pass-otp extension.
  ui->checkBoxUseQrencode->hide();
#endif

  if (!isQrencodeAvailable(s.qrencodeExecutable)) {
    ui->checkBoxUseQrencode->setEnabled(false);
    ui->checkBoxUseQrencode->setToolTip(tr("qrencode needs to be installed"));
  }

  connect(ui->profileList, &QListWidget::currentRowChanged, this,
          &ConfigDialog::onProfileSelected);
  connect(ui->profileName, &QLineEdit::textEdited, this,
          &ConfigDialog::onProfileNameEdited);
  connect(ui->profilePath, &QLineEdit::textEdited, this,
          &ConfigDialog::onProfilePathEdited);
  connect(ui->profileSigningKey, &QLineEdit::textEdited, this,
          &ConfigDialog::onProfileSigningKeyEdited);
  for (QCheckBox *box :
       {ui->profileUseGit, ui->profileAutoPush, ui->profileAutoPull}) {
    connect(box, &QCheckBox::clicked, this, &ConfigDialog::onProfileGitToggled);
  }
  m_nameTip = ui->profileName->toolTip();
  m_pathTip = ui->profilePath->toolTip();
  m_keyTip = ui->profileSigningKey->toolTip();
  // A warning, not a problem: shown under the signing key while another
  // profile, for another store, signs with the same key (#2050).
  m_sharedKeyWarning = new QLabel(this);
  m_sharedKeyWarning->setObjectName(QStringLiteral("profileSharedKeyWarning"));
  m_sharedKeyWarning->setTextFormat(Qt::PlainText);
  m_sharedKeyWarning->setWordWrap(true);
  m_sharedKeyWarning->hide();
  {
    int row = -1;
    QFormLayout::ItemRole role = QFormLayout::FieldRole;
    ui->profileFormLayout->getWidgetPosition(ui->profileSigningKey, &row,
                                             &role);
    ui->profileFormLayout->insertRow(row + 1, QString(), m_sharedKeyWarning);
  }
  // Under the pass settings: a store pass would commit outside of.
  m_passGitWarning = new QLabel(this);
  m_passGitWarning->setObjectName(QStringLiteral("passGitWarning"));
  m_passGitWarning->setTextFormat(Qt::PlainText);
  m_passGitWarning->setWordWrap(true);
  m_passGitWarning->hide();
  ui->groupBoxPass->layout()->addWidget(m_passGitWarning);
  connect(ui->storePath, &QLineEdit::textChanged, this,
          [this] { updatePassGitWarning(); });
  connect(ui->pwgenPath, &QLineEdit::textChanged, this,
          &ConfigDialog::updatePwgenCheckbox);
  connect(ui->gitPath, &QLineEdit::textChanged, this,
          &ConfigDialog::updateGitCheckbox);
  setProfiles(QtPassSettings::getProfiles(), QtPassSettings::getProfile());

  ui->label->setText(ui->label->text() + VERSION);
  ui->comboBoxClipboard->clear();

  ui->comboBoxClipboard->addItem(tr("No clipboard"));
  ui->comboBoxClipboard->addItem(tr("Always copy to clipboard"));
  ui->comboBoxClipboard->addItem(tr("On-demand copy to clipboard"));

  int currentIndex = static_cast<int>(s.clipBoardType);
  ui->comboBoxClipboard->setCurrentIndex(currentIndex);
  on_comboBoxClipboard_activated(currentIndex);

  QClipboard *clip = QApplication::clipboard();
  if (!clip->supportsSelection()) {
    useSelection(false);
    ui->checkBoxSelection->setVisible(false);
  } else {
    useSelection(s.useSelection);
  }

  connect(ui->pageList, &QListWidget::currentRowChanged, ui->pages,
          &QStackedWidget::setCurrentIndex);
  ui->pageList->setCurrentRow(
      Util::configIsValid(s)
          ? 0
          // Programs is what needs fixing when the configuration is not valid.
          : ui->pages->indexOf(ui->pagePrograms));

  connect(this, &ConfigDialog::accepted, this, &ConfigDialog::on_accepted);
}

void ConfigDialog::applySettings(const AppSettings &settings) {
  ui->passPath->setText(settings.passExecutable);
  setGitPath(settings.gitExecutable);
  ui->gpgPath->setText(settings.gpgExecutable);
  ui->storePath->setText(settings.passStore);
  ui->sshAuthSockOverride->setText(settings.sshAuthSockOverride);

  // One control each: 0 is "Never", so off and a delay are one setting.
  ui->spinBoxAutoclearSeconds->setValue(
      settings.useAutoclear ? settings.autoclearSeconds : 0);
  ui->labelSeconds->setVisible(ui->spinBoxAutoclearSeconds->value() > 0);
  ui->checkBoxRestoreClipboard->setChecked(settings.restoreClipboard);
  ui->checkBoxRestoreClipboard->setVisible(
      ui->spinBoxAutoclearSeconds->value() > 0);
  ui->spinBoxAutoclearPanelSeconds->setValue(
      settings.useAutoclearPanel ? settings.autoclearPanelSeconds : 0);
  ui->labelPanelSeconds->setVisible(ui->spinBoxAutoclearPanelSeconds->value() >
                                    0);
  ui->checkBoxHidePassword->setChecked(settings.hidePassword);
  ui->checkBoxHideSecretFields->setChecked(settings.hideSecretFields);
  ui->checkBoxHideAllFields->setChecked(settings.hideAllFields);
  ui->lineEditSecretFields->setText(
      settings.secretFieldNames.join(QStringLiteral(", ")));
  updateSecretFieldsEnabled();
  ui->checkBoxHideContent->setChecked(settings.hideContent);
  ui->checkBoxUseMonospace->setChecked(settings.useMonospace);
  ui->checkBoxDisplayAsIs->setChecked(settings.displayAsIs);
  ui->checkBoxNoLineWrapping->setChecked(settings.noLineWrapping);
  ui->checkBoxAddGPGId->setChecked(settings.addGPGId);
  ui->checkBoxHideOnClose->setChecked(settings.hideOnClose);
  ui->checkBoxStartMinimized->setChecked(settings.startMinimized);

  ui->checkBoxAvoidCapitals->setChecked(settings.avoidCapitals);
  ui->checkBoxAvoidNumbers->setChecked(settings.avoidNumbers);
  ui->checkBoxLessRandom->setChecked(settings.lessRandom);
  ui->checkBoxUseSymbols->setChecked(settings.useSymbols);
  ui->plainTextEditTemplate->setPlainText(settings.passTemplate);
  // All fields only applies while templating is on (#1766), so the two
  // switches are one choice of three.
  ui->comboBoxFields->setCurrentIndex(
      !settings.useTemplate ? 0 : (settings.templateAllFields ? 2 : 1));
  ui->plainTextEditTemplate->setEnabled(settings.useTemplate);
  ui->checkBoxAutoPull->setChecked(settings.autoPull);
  ui->checkBoxAutoPush->setChecked(settings.autoPush);
  ui->checkBoxGitUseParentRepository->setChecked(
      settings.gitUseParentRepository);
  ui->checkBoxAlwaysOnTop->setChecked(settings.alwaysOnTop);

  // Dependent helpers: set after the plain values above so the enable/disable
  // logic they trigger sees the final widget states.
  usePass(settings.usePass);
  useTrayIcon(settings.useTrayIcon);
  useGit(settings.useGit);
  useOtp(settings.useOtp);
  useGrepSearch(settings.useGrepSearch);
  useQrencode(settings.useQrencode);
  // Before usePwgen (gated on the pwgen path); otherwise readSettings() writes
  // the .ui defaults over the saved configuration on every OK.
  setPwgenPath(settings.pwgenExecutable);
  setPasswordConfiguration(settings.passwordConfiguration);
  usePwgen(settings.usePwgen);
}

auto ConfigDialog::readSettings() -> AppSettings {
  // Start from the persisted settings so keys this dialog does not own
  // (window geometry, profiles, etc.) survive the save.
  AppSettings settings = QtPassSettings::load();

  settings.passExecutable = ui->passPath->text();
  settings.gitExecutable = ui->gitPath->text();
  settings.gpgExecutable = ui->gpgPath->text();
  settings.sshAuthSockOverride = ui->sshAuthSockOverride->text().trimmed();
  settings.passStore = Util::normalizeFolderPath(ui->storePath->text());
  settings.usePass = ui->radioButtonPass->isChecked();
  settings.clipBoardType =
      static_cast<Enums::ClipBoardType>(ui->comboBoxClipboard->currentIndex());
  settings.useSelection = ui->checkBoxSelection->isChecked();
  settings.autoclearSeconds = ui->spinBoxAutoclearSeconds->value();
  settings.useAutoclear = settings.autoclearSeconds > 0;
  settings.restoreClipboard = ui->checkBoxRestoreClipboard->isChecked();
  settings.autoclearPanelSeconds = ui->spinBoxAutoclearPanelSeconds->value();
  settings.useAutoclearPanel = settings.autoclearPanelSeconds > 0;
  settings.hidePassword = ui->checkBoxHidePassword->isChecked();
  settings.hideSecretFields = ui->checkBoxHideSecretFields->isChecked();
  settings.hideAllFields = ui->checkBoxHideAllFields->isChecked();
  // As written, an empty list included ("Default" puts the set back).
  settings.secretFieldNames.clear();
  const QStringList names =
      ui->lineEditSecretFields->text().split(QLatin1Char(','));
  for (const QString &name : names) {
    if (!name.trimmed().isEmpty()) {
      settings.secretFieldNames << name.trimmed();
    }
  }
  settings.hideContent = ui->checkBoxHideContent->isChecked();
  settings.useMonospace = ui->checkBoxUseMonospace->isChecked();
  settings.displayAsIs = ui->checkBoxDisplayAsIs->isChecked();
  settings.noLineWrapping = ui->checkBoxNoLineWrapping->isChecked();
  settings.addGPGId = ui->checkBoxAddGPGId->isChecked();
  // A disabled control (e.g. no system tray) keeps the persisted value
  // instead of clobbering it to false.
  if (ui->checkBoxUseTrayIcon->isEnabled()) {
    settings.useTrayIcon = ui->checkBoxUseTrayIcon->isChecked();
    // Switched off here, hide-on-close and start-minimized go off with it.
    // Their boxes are disabled now and skipped below, so a stored "on"
    // would come back the next time anything turns the tray on (the
    // first-run wizard sets useTrayIcon only), and closing would hide.
    if (!settings.useTrayIcon) {
      settings.hideOnClose = false;
      settings.startMinimized = false;
    }
  }
  if (ui->checkBoxHideOnClose->isEnabled()) {
    settings.hideOnClose = ui->checkBoxHideOnClose->isChecked();
  }
  if (ui->checkBoxStartMinimized->isEnabled()) {
    settings.startMinimized = ui->checkBoxStartMinimized->isChecked();
  }
  settings.useGit = ui->checkBoxUseGit->isChecked();
  // The backends and the auto-pull-on-start read the global keys; #1140
  // started storing these per profile as well and stopped writing the
  // globals, which left both checkboxes without effect.
  settings.autoPush = ui->checkBoxAutoPush->isChecked();
  settings.autoPull = ui->checkBoxAutoPull->isChecked();
  settings.gitUseParentRepository =
      ui->checkBoxGitUseParentRepository->isChecked();
  settings.useOtp = ui->checkBoxUseOtp->isChecked();
  settings.useGrepSearch = ui->checkBoxUseGrepSearch->isChecked();
  settings.useQrencode = ui->checkBoxUseQrencode->isChecked();
  settings.pwgenExecutable = ui->pwgenPath->text();
  settings.usePwgen = ui->checkBoxUsePwgen->isChecked();
  settings.avoidCapitals = ui->checkBoxAvoidCapitals->isChecked();
  settings.avoidNumbers = ui->checkBoxAvoidNumbers->isChecked();
  settings.lessRandom = ui->checkBoxLessRandom->isChecked();
  settings.useSymbols = ui->checkBoxUseSymbols->isChecked();
  settings.passwordConfiguration = getPasswordConfiguration();
  settings.useTemplate = ui->comboBoxFields->currentIndex() > 0;
  settings.passTemplate = ui->plainTextEditTemplate->toPlainText();
  settings.templateAllFields = ui->comboBoxFields->currentIndex() == 2;
  settings.alwaysOnTop = ui->checkBoxAlwaysOnTop->isChecked();
  settings.version = VERSION;

  return settings;
}

ConfigDialog::~ConfigDialog() = default;

void ConfigDialog::setGitPath(const QString &path) {
  ui->gitPath->setText(path);
  // setText() is silent when the text did not change.
  updateGitCheckbox();
}

// Every way to a git path ends here: loading the settings, Autodetect, the
// file dialog and typing in the field.
void ConfigDialog::updateGitCheckbox() {
  const bool hasGit = !ui->gitPath->text().isEmpty();
  if (!hasGit && ui->checkBoxUseGit->isChecked()) {
    // Replacing the path by hand passes through an empty field. Git going
    // off for good there would stop the commits without a word.
    m_gitOnBeforeEmptyPath = true;
    useGit(false);
  }
  ui->checkBoxUseGit->setEnabled(hasGit);
  if (hasGit && m_gitOnBeforeEmptyPath) {
    m_gitOnBeforeEmptyPath = false;
    useGit(true);
  }
}

void ConfigDialog::usePass(bool usePass) {
  ui->radioButtonNative->setChecked(!usePass);
  ui->radioButtonPass->setChecked(usePass);
  setGroupBoxState();
}

auto ConfigDialog::isFingerprintList(const QString &setting) -> bool {
  // 40 hex characters for OpenPGP v4 keys, 64 for v5/v6 (gpg 2.5+).
  static const QRegularExpression fingerprint(
      QStringLiteral("^(?:[0-9A-Fa-f]{40}|[0-9A-Fa-f]{64})$"));
  const QStringList keys = setting.split(QLatin1Char(' '), Qt::SkipEmptyParts);
  return std::all_of(keys.cbegin(), keys.cend(), [](const QString &key) {
    return fingerprint.match(key).hasMatch();
  });
}

// Profile names must be unique: the settings key profiles by name, so a
// duplicate would silently overwrite the other. Unique ignoring case:
// QSettings keys are case-insensitive on Windows (the registry, and INI
// files there), so "Work" and "work" were one profile, and a settings file
// can move between systems. For the same reason a name
// holds no slash: QSettings reads "/" as a group separator, and "\" as one on
// Windows, so "Work/Client" was stored a group too deep and read back as a
// profile "Work" without folder or signing key.
auto ConfigDialog::problemsOf(const ProfileEntry &entry,
                              const QHash<QString, int> &names) const
    -> ProfileProblems {
  ProfileProblems problems;
  if (entry.name.isEmpty()) {
    problems.name = tr("This field is required");
  } else if (entry.name.contains(QLatin1Char('/')) ||
             entry.name.contains(QLatin1Char('\\'))) {
    problems.name = tr("A profile name cannot contain / or \\");
  } else if (names.value(entry.name.toCaseFolded()) > 1) {
    problems.name = tr("Another profile already has this name");
  }
  if (entry.profile.path.isEmpty()) {
    problems.path = tr("This field is required");
  }
  // pass compares PASSWORD_STORE_SIGNING_KEY against the fingerprints in
  // gpg's VALIDSIG line, so anything shorter than a fingerprint would sign
  // and then never verify. Refuse it here instead of failing at first use.
  if (!isFingerprintList(entry.profile.signingKey)) {
    problems.key = tr("Full key fingerprints only (40 or 64 hexadecimal "
                      "characters), separated by spaces");
  }
  return problems;
}

void ConfigDialog::showProblems(int row, const ProfileProblems &problems) {
  if (QListWidgetItem *item = ui->profileList->item(row)) {
    item->setBackground(problems.none() ? QBrush() : QBrush(Qt::red));
    item->setToolTip(problems.none() ? problems.sharedKey : problems.first());
  }
  if (row != m_currentEntry) {
    return;
  }
  m_sharedKeyWarning->setText(problems.sharedKey);
  m_sharedKeyWarning->setVisible(!problems.sharedKey.isEmpty());
  const auto tipOr = [](const QString &problem, const QString &tip) -> QString {
    return problem.isEmpty() ? tip : problem;
  };
  ui->profileName->setToolTip(tipOr(problems.name, m_nameTip));
  ui->profilePath->setToolTip(tipOr(problems.path, m_pathTip));
  ui->profileSigningKey->setToolTip(tipOr(problems.key, m_keyTip));
}

auto ConfigDialog::signingStores() const -> SigningStores {
  // One folder spelled two ways (through a link, another case on a
  // case-insensitive file system) is one store: compared as the file system
  // resolves it where it exists. Resolved once per validate(), not once per
  // pair of profiles.
  SigningStores resolved;
  // Keys are looked up in the keyring that signs: the configured GPG home,
  // as profiles sign with it, not whatever GNUPGHOME QtPass inherited. The
  // dialog does not edit the home, so the settings are read once, not on
  // every keystroke; the environment is built each time, as the home may
  // only appear meanwhile (a key generated from this dialog).
  if (!m_gpgSettings) {
    m_gpgSettings = QtPassSettings::load();
  }
  const QProcessEnvironment env = ProfileInit::gpgEnvironment(*m_gpgSettings);
  for (const ProfileEntry &entry : std::as_const(m_entries)) {
    const QString real = QFileInfo(entry.profile.path).canonicalFilePath();
    resolved.stores << (real.isEmpty() ? QDir::cleanPath(entry.profile.path)
                                       : real);
    resolved.keys << signerKeys(entry.profile.signingKey, env);
  }
  return resolved;
}

auto ConfigDialog::signerKeys(const QString &signingKey,
                              const QProcessEnvironment &env) const
    -> QSet<QString> {
  // Verification takes the primary or the signing subkey's fingerprint
  // from VALIDSIG, and gpg signs for a primary key with its subkey: a key
  // written as the subkey in one profile and as the primary in another is
  // one signer (#2087). Only complete IDs are asked about, so typing a key
  // does not start gpg for every prefix.
  static const QRegularExpression complete(QStringLiteral(
      "^(?:0X)?(?:[0-9A-F]{8}|[0-9A-F]{16}|[0-9A-F]{40}|[0-9A-F]{64})$"));
  const QString gpg = ui->gpgPath->text();
  QSet<QString> keys;
  const QStringList given =
      signingKey.toUpper().split(QLatin1Char(' '), Qt::SkipEmptyParts);
  for (const QString &key : given) {
    keys.insert(key);
    if (gpg.isEmpty() || !complete.match(key).hasMatch()) {
      continue;
    }
    const QString cacheKey = gpg + QLatin1Char('\n') +
                             env.value(QStringLiteral("GNUPGHOME")) +
                             QLatin1Char('\n') + key;
    auto cached = m_primaryOf.find(cacheKey);
    if (cached == m_primaryOf.end()) {
      QString out;
      // Blocking, once per key: no trustdb check, which a large keyring
      // would make slow.
      const int rc = Executor::executeBlocking(
          env, gpg,
          {QStringLiteral("--no-tty"), QStringLiteral("--batch"),
           QStringLiteral("--no-auto-check-trustdb"),
           QStringLiteral("--with-colons"),
           QStringLiteral("--with-fingerprint"),
           QStringLiteral("--with-subkey-fingerprint"),
           QStringLiteral("--list-keys"), QStringLiteral("--"), key},
          &out);
      cached = m_primaryOf.insert(
          cacheKey, rc == 0 ? primaryFingerprintOf(out, key) : QString());
    }
    if (!cached->isEmpty()) {
      keys.insert(*cached);
    }
  }
  return keys;
}

void ConfigDialog::changeEvent(QEvent *event) {
  QDialog::changeEvent(event);
  if (event->type() != QEvent::ActivationChange) {
    return;
  }
  // A key is imported somewhere else: a terminal, a key manager, or the
  // key generator this dialog opens. Whatever keyring gpg uses, the dialog
  // is in the background meanwhile, so a key gpg did not know is asked
  // about again on return.
  if (!isActiveWindow()) {
    const auto forgotten = m_primaryOf.removeIf(
        [](const std::pair<const QString &, QString &> &lookup) {
          return lookup.second.isEmpty();
        });
    m_recheckSigners = m_recheckSigners || forgotten > 0;
  } else if (m_recheckSigners) {
    m_recheckSigners = false;
    validate();
  }
}

auto ConfigDialog::sharingTheKey(int row, const SigningStores &resolved) const
    -> QStringList {
  // A list signed for one store verifies in the other when the stores share
  // a signing key; the folder line names a folder, not a store (#2050).
  QStringList others;
  const QSet<QString> &mine = resolved.keys.at(row);
  if (mine.isEmpty()) {
    return others;
  }
  for (int other = 0; other < m_entries.size(); ++other) {
    if (other == row || resolved.stores.at(other) == resolved.stores.at(row)) {
      continue;
    }
    if (resolved.keys.at(other).intersects(mine)) {
      others << m_entries.at(other).name;
    }
  }
  others.sort();
  return others;
}

void ConfigDialog::validate() {
  QHash<QString, int> names;
  for (const ProfileEntry &entry : std::as_const(m_entries)) {
    names[entry.name.toCaseFolded()]++;
  }
  bool status = true;
  const SigningStores resolved = signingStores();
  for (int row = 0; row < m_entries.size(); ++row) {
    ProfileProblems problems = problemsOf(m_entries.at(row), names);
    if (const QStringList others = sharingTheKey(row, resolved);
        !others.isEmpty()) {
      problems.sharedKey =
          tr("%1 signs with the same key for another store. A recipient "
             "list signed for one of these stores is accepted in the other: "
             "use a separate signing key for each store whose recipients "
             "differ.")
              .arg(others.join(QStringLiteral(", ")));
    }
    showProblems(row, problems);
    status = status && problems.none();
  }
  ui->buttonBox->button(QDialogButtonBox::Ok)->setEnabled(status);
  updatePassGitWarning();
}

void ConfigDialog::updatePassGitWarning() {
  // Built after the first applySettings(); setProfiles() fills it then.
  if (m_passGitWarning == nullptr) {
    return;
  }
  QStringList warnings;
  if (ui->radioButtonPass->isChecked()) {
    QStringList stores{ui->storePath->text()};
    for (const ProfileEntry &entry : std::as_const(m_entries)) {
      stores << entry.profile.path;
    }
    stores.removeDuplicates();
    for (const QString &store : std::as_const(stores)) {
      const QString repository = Util::repositoryPassClimbsTo(store);
      if (!repository.isEmpty()) {
        warnings << tr("pass commits changes in %1 to the Git repository in "
                       "%2: with a colon in the store's path, pass cannot "
                       "keep Git to the store. Run \"git init\" in the store, "
                       "or use native Git/GPG.")
                        .arg(QDir::toNativeSeparators(store),
                             QDir::toNativeSeparators(repository));
      }
    }
  }
  m_passGitWarning->setText(warnings.join(QStringLiteral("\n\n")));
  m_passGitWarning->setVisible(!warnings.isEmpty());
}

void ConfigDialog::warnAboutSshAuthSockOverride() {
  const QString override = ui->sshAuthSockOverride->text().trimmed();
  if (override.isEmpty()) {
    return;
  }
  QString reason;
  switch (SshAuthSock::overrideStatus(override)) {
  case SshAuthSock::OverrideStatus::Valid:
    return;
  case SshAuthSock::OverrideStatus::DoesNotExist:
    reason = tr("The path does not exist.");
    break;
  case SshAuthSock::OverrideStatus::NotReadable:
    reason = tr("The path is not readable.");
    break;
  case SshAuthSock::OverrideStatus::NotUnixDomainSocket:
    reason = tr("The path is not a Unix domain socket.");
    break;
  }
  PlainMessageBox::warning(
      this, tr("Potentially invalid SSH_AUTH_SOCK override"),
      tr("The SSH_AUTH_SOCK override value may be invalid.\n\n%1\n\n"
         "The value will still be saved as entered.")
          .arg(reason));
}

void ConfigDialog::followActiveProfile(const Profiles &profiles) {
  // As MainWindow::on_profileBox_currentTextChanged does when switching.
  AppSettings s = QtPassSettings::load();
  const QString wasActive = s.activeProfile;
  QString nowActive;
  for (const ProfileEntry &entry : std::as_const(m_entries)) {
    if (!wasActive.isEmpty() && entry.originalName == wasActive) {
      nowActive = entry.name;
    }
  }
  s.activeProfile = nowActive;
  const auto active = profiles.constFind(nowActive);
  if (active != profiles.constEnd()) {
    // Not the profile's Git flags: those stay the profile's, and the Git
    // page's values stay what the page says (QtPassSettings::loadEffective()).
    // The signing key the active profile carries must become the live setting
    // the backends check .gpg-id signatures against, as
    // MainWindow::on_profileBox_currentTextChanged does when switching. Without
    // this, a key entered for the profile in use is saved but never applied, so
    // QtPass keeps accepting unsigned (or badly signed) .gpg-id lists.
    s.passSigningKey = active->signingKey;
  }
  // A store typed in the store field that is another profile's opens as
  // that profile, with its signing key; one inside a signed profile's store
  // takes that key.
  QtPassSettings::takeProfileOfStore(s, profiles);
  QtPassSettings::save(s);
}

void ConfigDialog::on_accepted() {
  warnAboutSshAuthSockOverride();
  const Profiles existingProfiles = QtPassSettings::getProfiles();
  // Persist via the facade, which also invalidates the cached Pass backend so
  // a changed "use pass" mode takes effect.
  QtPassSettings::save(readSettings());
  // Profiles are not part of AppSettings yet, so persist them separately.
  const Profiles profiles = getProfiles();
  QtPassSettings::setProfiles(profiles);
  followActiveProfile(profiles);
  initializeNewProfiles(existingProfiles);
}

void ConfigDialog::on_autodetectButton_clicked() {
  QString pass = Util::findBinaryInPath("pass");
  if (!pass.isEmpty()) {
    ui->passPath->setText(pass);
  }
  usePass(!pass.isEmpty());
  QString gpg = Util::findBinaryInPath("gpg2");
  if (gpg.isEmpty()) {
    gpg = Util::findBinaryInPath("gpg");
  }
  if (!gpg.isEmpty()) {
    ui->gpgPath->setText(gpg);
  }
  QString git = Util::findBinaryInPath("git");
  if (!git.isEmpty()) {
    setGitPath(git);
  }
  QString pwgen = Util::findBinaryInPath("pwgen");
  if (!pwgen.isEmpty()) {
    setPwgenPath(pwgen);
  }
}

void ConfigDialog::on_radioButtonNative_clicked() { setGroupBoxState(); }

void ConfigDialog::on_radioButtonPass_clicked() { setGroupBoxState(); }

void ConfigDialog::setGroupBoxState() {
  bool state = ui->radioButtonPass->isChecked();
  ui->groupBoxNative->setEnabled(!state);
  ui->groupBoxPass->setEnabled(state);
  updatePassGitWarning();
  on_checkBoxUseGit_clicked();
  if (state) {
    ui->spinBoxPasswordLength->setEnabled(false);
    ui->checkBoxUsePwgen->setEnabled(false);
    ui->checkBoxAvoidCapitals->setEnabled(false);
    ui->checkBoxUseSymbols->setEnabled(false);
    ui->checkBoxLessRandom->setEnabled(false);
    ui->checkBoxAvoidNumbers->setEnabled(false);
    ui->labelPasswordChars->setEnabled(false);
    ui->passwordCharTemplateSelector->setEnabled(false);
    ui->lineEditPasswordChars->setEnabled(false);
  } else {
    // native mode: restore pwgen/charset state from existing handlers
    ui->spinBoxPasswordLength->setEnabled(true);
    updatePwgenCheckbox();
  }
}

auto ConfigDialog::selectExecutable() -> QString {
  QFileDialog dialog(this);
  dialog.setFileMode(QFileDialog::ExistingFile);
  dialog.setOption(QFileDialog::ReadOnly);
  if (dialog.exec()) {
    return dialog.selectedFiles().constFirst();
  }

  return {};
}

auto ConfigDialog::selectFolder() -> QString {
  QFileDialog dialog(this);
  dialog.setFileMode(QFileDialog::Directory);
  dialog.setFilter(QDir::NoFilter);
  dialog.setOption(QFileDialog::ShowDirsOnly);
  if (dialog.exec()) {
    return dialog.selectedFiles().constFirst();
  }

  return {};
}

void ConfigDialog::on_toolButtonGit_clicked() {
  QString git = selectExecutable();
  if (!git.isEmpty()) {
    setGitPath(git);
  }
}

void ConfigDialog::on_toolButtonGpg_clicked() {
  QString gpg = selectExecutable();
  if (!gpg.isEmpty()) {
    ui->gpgPath->setText(gpg);
  }
}

void ConfigDialog::on_pushButtonGenerateKey_clicked() {
  KeygenDialog d(ui->gpgPath->text(), QtPassSettings::getPass(), this);
  d.exec();
}

void ConfigDialog::on_toolButtonPass_clicked() {
  QString pass = selectExecutable();
  if (!pass.isEmpty()) {
    ui->passPath->setText(pass);
  }
}

void ConfigDialog::on_toolButtonStore_clicked() {
  QString store = selectFolder();
  if (!store.isEmpty()) {
    ui->storePath->setText(store);
  }
}

// index 0 is "No clipboard".
void ConfigDialog::on_comboBoxClipboard_activated(int index) {
  bool state = index > 0;

  ui->checkBoxSelection->setEnabled(state);
  ui->checkBoxHidePassword->setEnabled(state);
  updateSecretFieldsEnabled();
  ui->checkBoxHideContent->setEnabled(state);
  ui->labelAutoclear->setEnabled(state);
  ui->spinBoxAutoclearSeconds->setEnabled(state);
  ui->labelSeconds->setEnabled(state);
  ui->checkBoxRestoreClipboard->setEnabled(state);
}

void ConfigDialog::updateSecretFieldsEnabled() {
  // Each control only while the one it depends on is on: other secrets and
  // every field only while passwords are hidden; the secret words only while
  // other secrets are, and not when every field is hidden anyway.
  const bool hiding = ui->checkBoxHidePassword->isEnabled() &&
                      ui->checkBoxHidePassword->isChecked();
  ui->checkBoxHideAllFields->setEnabled(hiding);
  const bool all = hiding && ui->checkBoxHideAllFields->isChecked();
  ui->checkBoxHideSecretFields->setEnabled(hiding && !all);
  const bool words =
      hiding && !all && ui->checkBoxHideSecretFields->isChecked();
  ui->lineEditSecretFields->setEnabled(words);
  ui->buttonDefaultSecretFields->setEnabled(words);
}

void ConfigDialog::useSelection(bool useSelection) {
  ui->checkBoxSelection->setChecked(useSelection);
  on_checkBoxSelection_clicked();
}

void ConfigDialog::on_checkBoxSelection_clicked() {
  on_comboBoxClipboard_activated(ui->comboBoxClipboard->currentIndex());
}

void ConfigDialog::setProfiles(Profiles profiles,
                               const QString &currentProfile) {
  // remove weird "" key value pairs
  profiles.remove(QString());

  m_entries.clear();
  ui->profileList->clear();
  int currentRow = -1;
  for (auto i = profiles.cbegin(); i != profiles.cend(); ++i) {
    if (i.key() == currentProfile) {
      currentRow = static_cast<int>(m_entries.size());
    }
    m_entries.append({i.key(), i.value(), i.key()});
    ui->profileList->addItem(i.key());
  }
  ui->profileList->setCurrentRow(currentRow);
  if (currentRow < 0) {
    loadProfileForm(-1);
  }
  validate();
}

auto ConfigDialog::currentEntry() -> ProfileEntry * {
  if (m_currentEntry < 0 || m_currentEntry >= m_entries.size()) {
    return nullptr;
  }
  return &m_entries[m_currentEntry];
}

// The Git boxes show the profile's own flags, else the global ones; only a
// click on a box makes the value the profile's own.
void ConfigDialog::loadProfileForm(int row) {
  m_currentEntry = (row >= 0 && row < m_entries.size()) ? row : -1;
  const ProfileEntry *entry = currentEntry();
  m_loadingForm = true;
  ui->profileForm->setEnabled(entry != nullptr);
  ui->deleteButton->setEnabled(entry != nullptr);
  ui->profileName->setText(entry ? entry->name : QString());
  ui->profilePath->setText(entry ? entry->profile.path : QString());
  ui->profileSigningKey->setText(entry ? entry->profile.signingKey : QString());
  const bool useGit =
      entry && entry->profile.useGit.value_or(ui->checkBoxUseGit->isChecked());
  ui->profileUseGit->setChecked(useGit);
  ui->profileAutoPush->setChecked(
      entry &&
      entry->profile.autoPush.value_or(ui->checkBoxAutoPush->isChecked()));
  ui->profileAutoPull->setChecked(
      entry &&
      entry->profile.autoPull.value_or(ui->checkBoxAutoPull->isChecked()));
  ui->profileAutoPush->setEnabled(useGit);
  ui->profileAutoPull->setEnabled(useGit);
  m_loadingForm = false;
  updateProfileStatus();
  validate();
}

auto ConfigDialog::getProfiles() -> Profiles {
  Profiles profiles;
  for (const ProfileEntry &entry : std::as_const(m_entries)) {
    profiles.insert(entry.name, entry.profile);
  }
  return profiles;
}

auto ConfigDialog::ensureProfileFolder(const QString &path) -> bool {
  if (QDir(path).exists()) {
    return true;
  }
  if (QMessageBox::question(
          this, tr("Create profile directory?"),
          tr("Would you like to create a password store at %1?").arg(path),
          QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) {
    return false;
  }
  if (!Util::mkpathForStore(path)) {
    PlainMessageBox::warning(
        this, tr("Error"),
        tr("Could not create profile directory: %1").arg(path));
    return false;
  }
  return true;
}

void ConfigDialog::initialiseProfileStore(const QString &name,
                                          const Profile &profile,
                                          const QString &path) {
  // Only the recipients come through the active backend. passStore is the
  // profile, or getGpgIdPath() would pre-tick the active store's recipients;
  // signing keys are per profile, exactly as the profile switch applies them
  // (MainWindow::on_profileBox_currentTextChanged).
  const AppSettings settings = QtPassSettings::load();
  AppSettings profileSettings = settings;
  profileSettings.passStore = Util::normalizeFolderPath(path);
  profileSettings.passSigningKey = profile.signingKey;
  // needsInit() found no .gpg-id: nothing to preselect, and none that
  // appears meanwhile is taken (it would be read under the active
  // profile's signing policy).
  UsersDialog usersDialog(QtPassSettings::getPass(), profileSettings,
                          profileSettings.passStore,
                          UsersDialog::Preselect::Nothing, this);
  usersDialog.setInitOnAccept(false);
  usersDialog.setWindowTitle(tr("Select recipients for %1").arg(name));
  if (usersDialog.exec() != QDialog::Accepted) {
    return;
  }
  QString note;
  const bool ok = ProfileInit::initialise(
      path, usersDialog.selectedUsers(), profileSettings,
      profile.useGit.value_or(settings.useGit), &note);
  if (!ok) {
    // ProfileInit writes .gpg-id before it signs and commits. Left behind,
    // needsInit() would find a store that looks finished, and saving the
    // profile again would never retry; the wizard takes it back the same
    // way.
    QFile::remove(QDir(path).filePath(QStringLiteral(".gpg-id")));
    QFile::remove(QDir(path).filePath(QStringLiteral(".gpg-id.sig")));
    PlainMessageBox::warning(
        this, tr("Could not initialise profile %1").arg(name), note);
  } else if (!note.isEmpty()) {
    PlainMessageBox::show(this, QMessageBox::Information,
                          tr("Profile %1").arg(name), note);
  }
}

void ConfigDialog::initializeNewProfiles(const Profiles &existingProfiles) {
  const Profiles newProfiles = getProfiles();
  // QMap iterates in name order.
  for (auto it = newProfiles.cbegin(); it != newProfiles.cend(); ++it) {
    const QString path = QDir::cleanPath(it.value().path);
    // A store that was already a profile when the dialog opened, under this
    // or another name: a rename is not a new store.
    const bool known = std::any_of(
        existingProfiles.cbegin(), existingProfiles.cend(),
        [&it](const Profile &old) { return old.path == it.value().path; });
    // needsInit is false for a missing folder, so it is created first.
    if (!known && ensureProfileFolder(path) && ProfileInit::needsInit(path)) {
      initialiseProfileStore(it.key(), it.value(), path);
    }
  }
}

void ConfigDialog::on_addButton_clicked() {
  ProfileEntry entry;
  entry.name = tr("New profile");
  entry.profile.path = ui->storePath->text();
  m_entries.append(entry);
  ui->profileList->addItem(entry.name);
  ui->profileList->setCurrentRow(static_cast<int>(m_entries.size()) - 1);
  ui->profileName->setFocus();
  ui->profileName->selectAll();
  validate();
}

void ConfigDialog::on_profilePathBrowse_clicked() {
  const QString dir = selectFolder();
  if (!dir.isEmpty()) {
    ui->profilePath->setText(dir);
    onProfilePathEdited(dir);
  }
}

void ConfigDialog::on_deleteButton_clicked() {
  const int row = ui->profileList->currentRow();
  if (row < 0 || row >= m_entries.size()) {
    QMessageBox::warning(this, tr("No profile selected"),
                         tr("No profile selected to delete"));
    return;
  }
  m_entries.removeAt(row);
  delete ui->profileList->takeItem(row);
  // The list moved its current row while the row was being removed, so
  // currentRowChanged carried the old numbering: the form named the profile
  // after the one now highlighted, and edits (a signing key) went there.
  // Load it from the row the list shows now.
  loadProfileForm(ui->profileList->currentRow());
}

void ConfigDialog::criticalMessage(const QString &title, const QString &text) {
  QMessageBox::critical(this, title, text, QMessageBox::Ok, QMessageBox::Ok);
}

// Looks on Util's PATH (with the macOS and Windows additions) without a
// subprocess; a hit is stored for the QR display, a miss leaves the setting.
auto ConfigDialog::isQrencodeAvailable(const QString &configuredPath) -> bool {
#ifdef Q_OS_WIN
  Q_UNUSED(configuredPath);
  return false;
#else
  if (!configuredPath.isEmpty()) {
    const QFileInfo configured(configuredPath);
    if (configured.isFile() && configured.isExecutable()) {
      return true;
    }
  }
  const QString found = Util::findBinaryInPath(QStringLiteral("qrencode"));
  if (found.isEmpty()) {
    return false;
  }
  QtPassSettings::setQrencodeExecutable(found);
  return true;
#endif
}

void ConfigDialog::useTrayIcon(bool useSystray) {
  if (QSystemTrayIcon::isSystemTrayAvailable()) {
    ui->checkBoxUseTrayIcon->setChecked(useSystray);
    ui->checkBoxHideOnClose->setEnabled(useSystray);
    ui->checkBoxStartMinimized->setEnabled(useSystray);

    if (!useSystray) {
      ui->checkBoxHideOnClose->setChecked(false);
      ui->checkBoxStartMinimized->setChecked(false);
    }
  }
}

void ConfigDialog::on_checkBoxUseTrayIcon_clicked() {
  bool state = ui->checkBoxUseTrayIcon->isChecked();
  ui->checkBoxHideOnClose->setEnabled(state);
  ui->checkBoxStartMinimized->setEnabled(state);
}

void ConfigDialog::useGit(bool useGit) {
  // Without a git path the checkbox is disabled; ticked as well, it could
  // not be unticked.
  if (ui->gitPath->text().isEmpty()) {
    useGit = false;
  }
  ui->checkBoxUseGit->setChecked(useGit);
  on_checkBoxUseGit_clicked();
}

void ConfigDialog::useOtp(bool useOtp) {
  ui->checkBoxUseOtp->setChecked(useOtp);
}

void ConfigDialog::useGrepSearch(bool useGrepSearch) {
  ui->checkBoxUseGrepSearch->setChecked(useGrepSearch);
}

void ConfigDialog::useQrencode(bool useQrencode) {
  ui->checkBoxUseQrencode->setChecked(useQrencode);
}

void ConfigDialog::on_checkBoxUseGit_clicked() {
  ui->checkBoxAddGPGId->setEnabled(ui->checkBoxUseGit->isChecked());
  ui->checkBoxAutoPull->setEnabled(ui->checkBoxUseGit->isChecked());
  ui->checkBoxAutoPush->setEnabled(ui->checkBoxUseGit->isChecked());
  // pass always stops git at the store's parent itself, so the choice only
  // means something in native mode.
  ui->checkBoxGitUseParentRepository->setEnabled(
      ui->checkBoxUseGit->isChecked() && !ui->radioButtonPass->isChecked());
}

void ConfigDialog::on_toolButtonPwgen_clicked() {
  QString pwgen = selectExecutable();
  if (!pwgen.isEmpty()) {
    setPwgenPath(pwgen);
  }
}

void ConfigDialog::setPwgenPath(const QString &pwgen) {
  ui->pwgenPath->setText(pwgen);
  // setText() is silent when the text did not change.
  updatePwgenCheckbox();
}

// Every way to a pwgen path ends here: loading the settings (where the backend
// step runs while the path is still empty), Autodetect, the file dialog and
// typing in the field.
void ConfigDialog::updatePwgenCheckbox() {
  const bool hasPwgen = !ui->pwgenPath->text().isEmpty();
  if (!hasPwgen) {
    ui->checkBoxUsePwgen->setChecked(false);
  }
  ui->checkBoxUsePwgen->setEnabled(hasPwgen &&
                                   !ui->radioButtonPass->isChecked());
  on_checkBoxUsePwgen_clicked();
}

void ConfigDialog::on_checkBoxUsePwgen_clicked() {
  if (ui->radioButtonPass->isChecked())
    return;
  bool usePwgen = ui->checkBoxUsePwgen->isChecked();
  ui->checkBoxAvoidCapitals->setEnabled(usePwgen);
  ui->checkBoxAvoidNumbers->setEnabled(usePwgen);
  ui->checkBoxLessRandom->setEnabled(usePwgen);
  ui->checkBoxUseSymbols->setEnabled(usePwgen);
  // Only the custom set is editable; a builtin one is saved as it is.
  ui->lineEditPasswordChars->setEnabled(
      !usePwgen && ui->passwordCharTemplateSelector->currentIndex() ==
                       PasswordConfiguration::CUSTOM);
  ui->labelPasswordChars->setEnabled(!usePwgen);
  ui->passwordCharTemplateSelector->setEnabled(!usePwgen);
}

void ConfigDialog::usePwgen(bool usePwgen) {
  if (ui->pwgenPath->text().isEmpty()) {
    usePwgen = false;
  }
  ui->checkBoxUsePwgen->setChecked(usePwgen);
  on_checkBoxUsePwgen_clicked();
}

void ConfigDialog::setPasswordConfiguration(
    const PasswordConfiguration &config) {
  // Retain the custom charset so it survives even when a builtin set is the
  // active selection (the line edit then shows the builtin's characters).
  m_customPasswordChars = config.Characters[PasswordConfiguration::CUSTOM];
  ui->spinBoxPasswordLength->setValue(config.length);
  ui->passwordCharTemplateSelector->setCurrentIndex(config.selected);
  if (config.selected != PasswordConfiguration::CUSTOM) {
    ui->lineEditPasswordChars->setEnabled(false);
  }
  ui->lineEditPasswordChars->setText(config.Characters[config.selected]);
}

auto ConfigDialog::getPasswordConfiguration() -> PasswordConfiguration {
  PasswordConfiguration config;
  config.length = ui->spinBoxPasswordLength->value();
  config.selected = static_cast<PasswordConfiguration::CharacterSet>(
      ui->passwordCharTemplateSelector->currentIndex());
  // For a builtin selection the line edit shows the builtin's characters;
  // reading it would overwrite the saved custom charset.
  if (config.selected == PasswordConfiguration::CUSTOM) {
    config.Characters[PasswordConfiguration::CUSTOM] =
        ui->lineEditPasswordChars->text();
  } else {
    config.Characters[PasswordConfiguration::CUSTOM] = m_customPasswordChars;
  }
  return config;
}

void ConfigDialog::on_passwordCharTemplateSelector_activated(int index) {
  ui->lineEditPasswordChars->setText(
      QtPassSettings::getPasswordConfiguration().Characters[index]);
  if (index == PasswordConfiguration::CUSTOM) {
    ui->lineEditPasswordChars->setEnabled(true);
  } else {
    ui->lineEditPasswordChars->setEnabled(false);
  }
}

void ConfigDialog::onProfileSelected(int row) { loadProfileForm(row); }

void ConfigDialog::onProfileNameEdited(const QString &name) {
  ProfileEntry *entry = currentEntry();
  if (m_loadingForm || entry == nullptr) {
    return;
  }
  entry->name = name;
  if (QListWidgetItem *item = ui->profileList->item(m_currentEntry)) {
    item->setText(name);
  }
  validate();
  updateProfileStatus();
}

void ConfigDialog::onProfilePathEdited(const QString &path) {
  ProfileEntry *entry = currentEntry();
  if (m_loadingForm || entry == nullptr) {
    return;
  }
  entry->profile.path = path;
  validate();
  updateProfileStatus();
}

void ConfigDialog::onProfileSigningKeyEdited(const QString &key) {
  ProfileEntry *entry = currentEntry();
  if (m_loadingForm || entry == nullptr) {
    return;
  }
  entry->profile.signingKey = key;
  validate();
}

// A Git box was clicked: the profile now has its own flags.
void ConfigDialog::onProfileGitToggled() {
  ProfileEntry *entry = currentEntry();
  if (m_loadingForm || entry == nullptr) {
    return;
  }
  entry->profile.useGit = ui->profileUseGit->isChecked();
  entry->profile.autoPush = ui->profileAutoPush->isChecked();
  entry->profile.autoPull = ui->profileAutoPull->isChecked();
  ui->profileAutoPush->setEnabled(ui->profileUseGit->isChecked());
  ui->profileAutoPull->setEnabled(ui->profileUseGit->isChecked());
}

void ConfigDialog::updateProfileStatus() {
  const ProfileEntry *entry = currentEntry();
  if (entry == nullptr) {
    ui->statusLabel->setText(QString());
    return;
  }

  QString statusMessage;
  if (!entry->name.isEmpty() && !entry->profile.path.isEmpty()) {
    const QString path = QDir::cleanPath(entry->profile.path);
    if (!QDir(path).exists()) {
      statusMessage = tr("New profile: %1 at %2").arg(entry->name, path);
    } else {
      statusMessage = tr("Profile: %1 at %2").arg(entry->name, path);
    }
  } else {
    statusMessage = tr("Fill in all required fields");
  }

  ui->statusLabel->setText(statusMessage);
}
