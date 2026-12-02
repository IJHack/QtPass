// SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
// SPDX-License-Identifier: GPL-3.0-or-later

/**
 * @file testmessages.cpp
 * @brief Keeps the offscreen platform's "not supported" lines out of every
 *        test log.
 *
 * The offscreen platform plugin prints "This plugin does not support
 * propagateSizeHints()" (or raise(), or grabbing the keyboard) each time a
 * test shows a window: more than 450 lines in one run, none of which says
 * anything about %QtPass. They hid the warnings that do.
 *
 * Qt Test installs its own message handler when a run starts and does not
 * call the one that was there, so a handler installed before main() is
 * never asked. This one is put over Qt Test's handler at the first event
 * after the run has started, and hands every other message on to it:
 * QTest::ignoreMessage() and QTest::failOnWarning() work as before.
 */

#include <QCoreApplication>
#include <QObject>
#include <QString>
#include <QtGlobal>

#include <atomic>

namespace {

/**
 * @brief Qt's own handler, which is what is installed until a run starts.
 */
QtMessageHandler defaultHandler = nullptr;

/**
 * @brief The handler the filtered messages are handed on to.
 */
std::atomic<QtMessageHandler> nextHandler{nullptr};

/**
 * @brief Drops the offscreen platform's lines and hands on the rest.
 * @param type Severity of the message.
 * @param context Where the message was logged.
 * @param message The message text.
 */
void quietHandler(QtMsgType type, const QMessageLogContext &context,
                  const QString &message) {
  if (type == QtWarningMsg &&
      message.startsWith(QLatin1String("This plugin does not support "))) {
    return;
  }
  if (const QtMessageHandler next = nextHandler.load()) {
    next(type, context, message);
  }
}

/**
 * @brief Puts quietHandler() over Qt Test's handler once there is one.
 */
class HandlerInstaller : public QObject {
public:
  using QObject::QObject;

protected:
  /**
   * @brief Looks at which handler is installed, on each event until Qt
   *        Test's is.
   * @param watched Receiver of the event; not used.
   * @param event The event; not used.
   * @return Always false: no event is taken.
   */
  auto eventFilter(QObject *watched, QEvent *event) -> bool override {
    Q_UNUSED(watched)
    Q_UNUSED(event)
    const QtMessageHandler previous = qInstallMessageHandler(quietHandler);
    if (previous == defaultHandler) {
      // No run yet. Qt Test would keep quietHandler() as the handler to
      // restore when the run ends, with its own, by then without a logger,
      // as the next one.
      qInstallMessageHandler(nullptr);
    } else if (previous != quietHandler) {
      nextHandler.store(previous);
      QCoreApplication::instance()->removeEventFilter(this);
    }
    return false;
  }
};

} // namespace

/**
 * @brief Starts watching for the run to begin, once there is an application.
 */
static void installHandlerInstaller() {
  // Installing "no handler" returns the one in use and leaves Qt's own.
  defaultHandler = qInstallMessageHandler(nullptr);
  nextHandler.store(defaultHandler);
  QCoreApplication *app = QCoreApplication::instance();
  app->installEventFilter(new HandlerInstaller(app));
}
Q_COREAPP_STARTUP_FUNCTION(installHandlerInstaller)
