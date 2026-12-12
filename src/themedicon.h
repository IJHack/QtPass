// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief ThemedIcon: the bundled fallback icons, drawn in the colours of
 *        the current palette.
 */
#ifndef SRC_THEMEDICON_H_
#define SRC_THEMEDICON_H_

#include <QIcon>
#include <QString>

/**
 * @brief The icons in `icons/`, used where the platform's icon theme has
 *        none of its own.
 * @ingroup ui
 *
 * The bundled icons are single-ink line drawings. Shown as they are in the
 * files they would have one fixed colour, which is wrong on either a light
 * or a dark theme. An icon from here takes its colour from the application
 * palette each time it is painted, so it also follows a light/dark switch
 * while %QtPass is running, without anyone setting the icon again.
 */
namespace ThemedIcon {

/**
 * @brief What colour a bundled icon is drawn in.
 */
enum class Ink {
  Text,   /**< The palette's button text colour; the default. */
  Signal, /**< SignalColor::signal(), for the delete icon. */
};

/**
 * @brief A bundled icon that follows the palette.
 * @param name File name in `icons/` without the extension, for example
 *        "edit-copy".
 * @param ink The colour to draw it in.
 * @return The icon; it yields null pixmaps when Qt's SVG image plugin is
 *         not installed, as a plain QIcon of the file would.
 */
auto bundled(const QString &name, Ink ink = Ink::Text) -> QIcon;

/**
 * @brief The platform theme's icon, or the bundled one when the theme has
 *        none.
 * @param themeName The freedesktop icon name to look up.
 * @param bundledName The fallback's file name in `icons/` without the
 *        extension.
 * @param ink The colour to draw the fallback in; a theme icon is never
 *        recoloured.
 * @return The theme's icon when it has one, else bundled(@p bundledName,
 *         @p ink).
 */
auto fromTheme(const QString &themeName, const QString &bundledName,
               Ink ink = Ink::Text) -> QIcon;

} // namespace ThemedIcon

#endif // SRC_THEMEDICON_H_
