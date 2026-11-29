// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef SRC_PASSRUNQUESTION_H_
#define SRC_PASSRUNQUESTION_H_

#include <QString>
#include <QStringList>

#include <functional>

class QWidget;

/**
 * @brief The question asked before a pass run would give entries readers
 *        they do not have.
 */
namespace PassRunQuestion {
/**
 * @brief Run @p check (which lists the entries a pass run would give new
 *        readers, one gpg call each) under a wait cursor, and ask about
 *        what it finds, in plain text.
 * @param parent The parent widget.
 * @param store The store root, for naming the entries.
 * @param check Lists the entries.
 * @return Whether to go on: nothing found, or the user agreed.
 */
auto confirm(QWidget *parent, const QString &store,
             const std::function<QStringList()> &check) -> bool;
} // namespace PassRunQuestion

#endif // SRC_PASSRUNQUESTION_H_
