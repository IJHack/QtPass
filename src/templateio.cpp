// SPDX-FileCopyrightText: 2014 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements TemplateIO; template files are read through
 * readTemplateFile(), which refuses anything but a small regular file.
 */
#include "templateio.h"
#include "filecontent.h"
#include "util.h"

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStringConverter>
#include <QTextStream>
#include <algorithm>
#include <optional>
#include <utility>

namespace {

/// The template files are a few lines each; anything larger is not one.
constexpr qint64 kMaxTemplateFileBytes = qint64{64} * 1024;

/**
 * Reads a template file of the store. Store contents are written by whoever
 * shares the store, so it has to be the regular file it claims to be (not a
 * link to a device or a FIFO, which would never end) and of a template
 * file's size, as read from the open handle: a file that grows after the
 * open is cut off at the limit there, not read on.
 * @return The contents, or nothing when the file is absent, not a regular
 *         file or too large.
 */
auto readTemplateFile(const QString &path) -> std::optional<QString> {
  QFile file;
  if (!Util::openRegularFile(path, file)) {
    return std::nullopt;
  }
  const QByteArray bytes = file.read(kMaxTemplateFileBytes + 1);
  if (bytes.size() > kMaxTemplateFileBytes) {
    qWarning() << "Ignoring" << path << "; a template file is at most"
               << kMaxTemplateFileBytes << "bytes";
    return std::nullopt;
  }
  // QTextStream skipped a UTF-8 byte order mark (older Notepad writes one);
  // fromUtf8() keeps it as U+FEFF, which trimmed() leaves in place.
  const QByteArray bom("\xEF\xBB\xBF");
  return QString::fromUtf8(bytes.startsWith(bom) ? bytes.mid(bom.size())
                                                 : bytes);
}

/// The name of a `[section]` header line; nothing for any other line, and
/// an empty name for `[]`.
auto sectionHeader(const QString &line) -> std::optional<QString> {
  if (!line.startsWith('[') || !line.endsWith(']')) {
    return std::nullopt;
  }
  return line.mid(1, line.length() - 2).trimmed();
}

/// The first line of @p dir's .default_template, when it names a template.
auto defaultTemplateIn(const QDir &dir) -> QString {
  const std::optional<QString> contents =
      readTemplateFile(dir.filePath(".default_template"));
  if (!contents) {
    return {};
  }
  const QString name = contents->section(QLatin1Char('\n'), 0, 0).trimmed();
  return name.startsWith('#') ? QString() : name;
}

} // namespace

auto TemplateIO::readTemplates(const QString &storePath)
    -> QHash<QString, QStringList> {
  QHash<QString, QStringList> result;
  std::optional<QString> contents =
      readTemplateFile(QDir(storePath).filePath(".templates"));
  if (!contents) {
    return result;
  }
  QTextStream in(&*contents, QIODevice::ReadOnly);
  // No section before the first header, nor for an empty `[]`: fields there
  // belong to nothing and are dropped.
  std::optional<QString> section;
  QStringList fields;
  const auto flush = [&] {
    if (section) {
      result.insert(*section, fields);
    }
    fields.clear();
  };
  while (!in.atEnd()) {
    const QString line = in.readLine().trimmed();
    if (const std::optional<QString> header = sectionHeader(line)) {
      flush();
      section = header->isEmpty() ? std::nullopt : header;
      if (!section) {
        qWarning()
            << "Empty template section in .templates file, ignoring fields";
      }
    } else if (section && !line.isEmpty() && !line.startsWith('#')) {
      fields.append(line);
    }
  }
  flush();
  return result;
}

auto TemplateIO::secretFieldsIn(const QString &templateText) -> QStringList {
  static const QRegularExpression marker(
      QStringLiteral("^#\\s*secret\\s*:(.*)$"),
      QRegularExpression::CaseInsensitiveOption);
  QStringList names;
  const QStringList lines = templateText.split(QLatin1Char('\n'));
  for (const QString &line : lines) {
    const QRegularExpressionMatch match = marker.match(line.trimmed());
    if (!match.hasMatch()) {
      continue;
    }
    const QStringList listed = match.captured(1).split(QLatin1Char(','));
    for (const QString &name : listed) {
      // Up to its first colon, as an entry line is read: "Card: PIN: 4821"
      // is the field "Card", so "# secret: Card: PIN" marks "Card".
      const QString trimmed = name.section(QLatin1Char(':'), 0, 0).trimmed();
      if (!trimmed.isEmpty()) {
        names << trimmed;
      }
    }
  }
  return names;
}

auto TemplateIO::readSecretFields(const QString &storePath) -> QStringList {
  const std::optional<QString> contents =
      readTemplateFile(QDir(storePath).filePath(".templates"));
  return contents ? secretFieldsIn(*contents) : QStringList();
}

auto TemplateIO::fieldsIn(const QString &templateText) -> QStringList {
  // Every field becomes a row of widgets in the password dialog, built with
  // a focus chain that grows quadratically: a store's 64 KiB .templates of
  // one-letter lines froze Add password for half a minute. A template gets
  // as many fields as an entry may have.
  QStringList fields;
  int named = 0;
  const QStringList lines = templateText.split(QLatin1Char('\n'));
  for (const QString &line : lines) {
    if (line.trimmed().startsWith(QLatin1Char('#'))) {
      continue;
    }
    // Counted as setTemplate() builds rows: for every line not empty, a
    // line of blanks too.
    if (!line.isEmpty()) {
      if (named == FileContent::kMaxNamedFields) {
        qWarning() << "Template has more than" << FileContent::kMaxNamedFields
                   << "fields; ignoring the rest";
        break;
      }
      ++named;
    }
    fields.append(line);
  }
  return fields;
}

auto TemplateIO::writeTemplates(const QString &storePath,
                                const QHash<QString, QStringList> &templates)
    -> bool {
  QSaveFile saveFile(QDir(storePath).filePath(".templates"));
  if (!saveFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
    return false;
  }
  QTextStream out(&saveFile);
  out.setEncoding(QStringConverter::Utf8);
  out << "# QtPass templates configuration\n";
  out << "# Format: INI-style with [template_name] sections,\n";
  out << "# followed by field names (one per line)\n\n";

  QStringList sortedKeys = templates.keys();
  std::sort(sortedKeys.begin(), sortedKeys.end());
  for (const QString &key : std::as_const(sortedKeys)) {
    out << "[" << key << "]\n";
    for (const QString &field : templates.value(key)) {
      out << field << "\n";
    }
    out << "\n";
  }
  out.flush();
  if (out.status() != QTextStream::Ok) {
    return false;
  }
  return saveFile.commit();
}

auto TemplateIO::getFolderTemplate(const QString &folderPath,
                                   const QString &storePath) -> QString {
  const QString store = QDir::cleanPath(QDir(storePath).absolutePath());
  // Only the store root and its descendants are probed for
  // .default_template; a path outside the store opens nothing.
  const auto inStore = [&store](const QString &path) {
    return path == store ||
           (path.startsWith(store) && path.length() > store.length() &&
            path.at(store.length()) == QChar('/'));
  };
  QDir dir(folderPath);
  while (inStore(QDir::cleanPath(dir.absolutePath()))) {
    const QString name = defaultTemplateIn(dir);
    if (!name.isEmpty()) {
      return name;
    }
    if (QDir::cleanPath(dir.absolutePath()) == store || !dir.cdUp()) {
      break;
    }
  }
  return {};
}
