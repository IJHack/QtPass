// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief The one red %QtPass signals with: error text, warnings and the
 *        delete and warning icons.
 */
#ifndef SRC_SIGNALCOLOR_H_
#define SRC_SIGNALCOLOR_H_

#include <QColor>

/**
 * @brief The colour of everything that signals: error lines, warning
 *        banners and the bundled delete and warning icons.
 * @ingroup ui
 *
 * QPalette has no role for an error or a destructive action, so this is a
 * fixed colour. Plain red keeps at least 3:1 against both the light and the
 * dark window colours of the platforms %QtPass runs on, which a darker red
 * does not on dark themes. Kept in one place so the icon and the text can
 * not drift apart.
 */
namespace SignalColor {
/**
 * @brief The signal red.
 * @return Qt::red as a QColor.
 */
inline auto signal() -> QColor { return {Qt::red}; }
} // namespace SignalColor

#endif // SRC_SIGNALCOLOR_H_
