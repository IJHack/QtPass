// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later
/**
 * @file
 * @brief Implements ProcessOutputPanel; the sticky auto-scroll hysteresis is
 *        set up in the constructor, the line cap in limitLines().
 */
#include "processoutputpanel.h"
#include "processinfo.h"
#include "signalcolor.h"
#include <QHBoxLayout>
#include <QScrollBar>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextEdit>
#include <QToolButton>

ProcessOutputPanel::ProcessOutputPanel(QWidget *parent)
    : QDockWidget(tr("Process output"), parent) {
  setObjectName(QStringLiteral("processOutputDock"));
  setFeatures(QDockWidget::DockWidgetMovable |
              QDockWidget::DockWidgetFloatable);
  setAllowedAreas(Qt::BottomDockWidgetArea | Qt::TopDockWidgetArea);

  auto *contents = new QWidget(this);
  contents->setObjectName(QStringLiteral("processOutputWidget"));
  auto *layout = new QHBoxLayout(contents);
  layout->setObjectName(QStringLiteral("processOutputLayout"));
  layout->setContentsMargins(0, 0, 0, 0);
  m_clearButton = new QToolButton(contents);
  m_clearButton->setObjectName(QStringLiteral("clearOutputButton"));
  m_clearButton->setText(tr("Clear"));
  m_clearButton->setToolTip(tr("Clear output"));
  layout->addWidget(m_clearButton);
  m_edit = new QTextEdit(contents);
  m_edit->setObjectName(QStringLiteral("processOutputEdit"));
  m_edit->setReadOnly(true);
  m_edit->setAcceptRichText(false);
  // Read-only: nothing to undo, and the undo stack kept every line the cap
  // dropped alive.
  m_edit->setUndoRedoEnabled(false);
  layout->addWidget(m_edit);
  setWidget(contents);

  connect(m_clearButton, &QToolButton::clicked, this,
          &ProcessOutputPanel::clear);

  // Hysteresis: while the user is actively dragging the slider, don't
  // touch m_autoScroll on every tick — a brief overshoot at maximum
  // would silently re-arm auto-scroll without an explicit release. Only
  // commit on slider release. Wheel/keyboard scroll never sets
  // isSliderDown(), so they still update immediately.
  QScrollBar *bar = m_edit->verticalScrollBar();
  connect(bar, &QScrollBar::valueChanged, this, [this, bar]() {
    if (bar->isSliderDown())
      return;
    m_autoScroll = bar->value() >= bar->maximum();
  });
  connect(bar, &QScrollBar::sliderReleased, this,
          [this, bar]() { m_autoScroll = bar->value() >= bar->maximum(); });
}

void ProcessOutputPanel::append(const QString &output, bool isError,
                                const QString &linePrefix) {
  QStringList lines = output.split('\n', Qt::SkipEmptyParts);
  // Trim first, render after: only the last MaxLines survive limitLines(),
  // so the rest are counted but never laid out. A Git host or a store
  // writer chooses how many lines git prints; laying out every one of them
  // before the cap froze the window for seconds per hundred thousand.
  QStringList kept;
  for (QString &line : lines) {
    // Right-trim only: remove trailing CR and whitespace, preserve leading
    // indentation
    line.remove('\r');
    while (!line.isEmpty() && line.back().isSpace()) {
      line.chop(1);
    }
    if (!line.isEmpty()) {
      kept.append(line);
    }
  }
  const qsizetype skipped = qMax<qsizetype>(0, kept.size() - MaxLines);
  m_counter += static_cast<int>(skipped);
  const QColor textColor =
      isError ? SignalColor::signal() : m_edit->palette().color(QPalette::Text);
  for (qsizetype i = skipped; i < kept.size(); ++i) {
    m_counter++;
    // Apply the optional prefix per line so multi-line output stays
    // attributed to its command (e.g. all 3 lines of a `git push` show
    // "git push: ..." rather than only the first).
    const QString &line = kept.at(i);
    const QString prefixed =
        linePrefix.isEmpty() ? line : linePrefix + QStringLiteral(": ") + line;
    // white-space: pre keeps the indentation the trimming above preserved;
    // rich text would otherwise collapse it.
    m_edit->append(
        QStringLiteral(
            "<span style=\"color: %1; white-space: pre;\">%2: %3</span>")
            .arg(textColor.name(), QString::number(m_counter),
                 prefixed.toHtmlEscaped()));
  }

  limitLines();

  if (m_autoScroll) {
    m_edit->verticalScrollBar()->setValue(
        m_edit->verticalScrollBar()->maximum());
  }
}

void ProcessOutputPanel::limitLines() {
  QTextDocument *doc = m_edit->document();
  const int excess = doc->blockCount() - MaxLines;
  if (excess <= 0) {
    return;
  }
  QTextCursor cursor(doc);
  cursor.movePosition(QTextCursor::Start);
  cursor.movePosition(QTextCursor::NextBlock, QTextCursor::KeepAnchor, excess);
  cursor.removeSelectedText();
}

void ProcessOutputPanel::clear() {
  m_edit->clear();
  m_counter = 0;
  m_autoScroll = true;
}

auto ProcessOutputPanel::processName(Enums::PROCESS pid) -> QString {
  return Enums::processLabel(pid);
}

auto ProcessOutputPanel::isSensitiveProcess(Enums::PROCESS pid) -> bool {
  return Enums::processInfo(pid).secret;
}
