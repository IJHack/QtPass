// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#include "passrunquestion.h"

#include <QApplication>
#include <QCoreApplication>
#include <QDir>
#include <QMessageBox>

auto PassRunQuestion::confirm(QWidget *parent, const QString &store,
                              const std::function<QStringList()> &check)
    -> bool {
  QApplication::setOverrideCursor(Qt::WaitCursor);
  const QStringList entries = check();
  QApplication::restoreOverrideCursor();
  if (entries.isEmpty()) {
    return true;
  }
  QStringList names;
  for (const QString &entry : entries) {
    names << QDir(store).relativeFilePath(entry);
  }
  names.sort();
  constexpr int kMaxListed = 15;
  QStringList listed = names.mid(0, kMaxListed);
  if (names.size() > kMaxListed) {
    listed << QCoreApplication::translate(
        "PassRunQuestion", "... and %n more", nullptr,
        static_cast<int>(names.size() - kMaxListed));
  }
  // Plain text: entry names come from the store, which others can write.
  QMessageBox box(
      QMessageBox::Question,
      QCoreApplication::translate("PassRunQuestion",
                                  "Give these entries new readers?"),
      QCoreApplication::translate(
          "PassRunQuestion",
          "pass re-encrypts every entry here, and these would become "
          "readable by someone on their recipient list who cannot read them "
          "now:\n\n%1\n\nAn entry copied in from another folder can end up "
          "here this way. Go on anyway?")
          .arg(listed.join(QLatin1Char('\n'))),
      QMessageBox::Yes | QMessageBox::No, parent);
  box.setTextFormat(Qt::PlainText);
  box.setDefaultButton(QMessageBox::No);
  return box.exec() == QMessageBox::Yes;
}
