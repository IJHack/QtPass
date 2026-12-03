// SPDX-FileCopyrightText: 2016 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements PassBackendFactory. The backends are held through
 * pointers and constructed on first use, so nothing depends on the
 * initialisation order of globals.
 */

#include "passbackendfactory.h"
#include "appsettings.h"
#include "pass.h"
#include "qtpasssettings.h"
#include "util.h"

#include <QDebug>
#include <QDir>

Pass *PassBackendFactory::pass = nullptr;
QScopedPointer<RealPass> PassBackendFactory::realPass;
QScopedPointer<ImitatePass> PassBackendFactory::imitatePass;

auto PassBackendFactory::getPass() -> Pass * {
  if (!pass) {
    // With the active profile's Git flags: what the backend runs with.
    AppSettings s = QtPassSettings::loadEffective();
    // Ensure store directory exists (first-run side effect — load() normalises
    // the path but does not create the directory).
    if (!QDir(s.passStore).exists() && !Util::mkpathForStore(s.passStore)) {
      qWarning() << "Failed to create password store directory:" << s.passStore;
    }
    if (s.usePass) {
      pass = getRealPass();
    } else {
      pass = getImitatePass();
    }
    if (pass) {
      pass->init(s);
    }
  }
  return pass;
}

auto PassBackendFactory::getRealPass() -> RealPass * {
  if (realPass.isNull()) {
    realPass.reset(new RealPass());
  }
  return realPass.data();
}

auto PassBackendFactory::getImitatePass() -> ImitatePass * {
  if (imitatePass.isNull()) {
    imitatePass.reset(new ImitatePass());
    AppSettings s = QtPassSettings::loadEffective();
    imitatePass->init(s);
  }
  return imitatePass.data();
}

auto PassBackendFactory::isIdle() -> bool {
  return (realPass.isNull() || realPass->isIdle()) &&
         (imitatePass.isNull() || imitatePass->isIdle());
}

void PassBackendFactory::invalidate() { pass = nullptr; }
