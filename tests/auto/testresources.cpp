// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file testresources.cpp
 * @brief Registers the application's resources in every test binary.
 *
 * resources.qrc is compiled into libqtpass.a, but nothing in a static
 * library runs unless it is referenced. Without this, each widget a test
 * builds asked for icons that were not there: thousands of "qt.svg: Cannot
 * open file ':/icons/...'" lines in a run, which hid the warnings that
 * matter, and tests that never saw the real icons.
 */

#include <QCoreApplication>
#include <QtGlobal>

/**
 * @brief Registers resources.qrc before main() runs. Not in a namespace:
 *        Q_INIT_RESOURCE may not be used inside one.
 */
static void registerQtPassResources() { Q_INIT_RESOURCE(resources); }
Q_CONSTRUCTOR_FUNCTION(registerQtPassResources)
