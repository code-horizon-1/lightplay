#include "ui/main_window.hpp"
#include "ui/theme.hpp"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLocale>

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("LightPlay"));
    QApplication::setApplicationVersion(QStringLiteral("0.1.0"));
    QApplication::setOrganizationName(QStringLiteral("LightPlay"));

    // Arabic (and other RTL locales) get a mirrored layout automatically;
    // all strings go through tr() so translations can be added as .qm files.
    if (QLocale().textDirection() == Qt::RightToLeft) {
        QApplication::setLayoutDirection(Qt::RightToLeft);
    }
    QApplication::setPalette(lightplay::ui::makePalette(lightplay::ui::theme()));

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QObject::tr("Fast, lightweight Windows 10 video player with precise "
                    "audio control and a fixed sound ceiling."));
    parser.addHelpOption();
    parser.addVersionOption();
    parser.addPositionalArgument(QStringLiteral("file"),
                                 QObject::tr("Media file or stream URL to open."));
    const QCommandLineOption newInstanceOption(
        QStringLiteral("new-instance"),
        QObject::tr("Open a separate instance instead of forwarding to the "
                    "running one."));
    parser.addOption(newInstanceOption);
    parser.process(app);
    const QStringList args = parser.positionalArguments();

    // Single-instance gate: a second launch forwards its file/URL to the
    // running window (named pipe on Windows) and exits, so double-clicking
    // files never spawns extra players eating RAM/CPU. Zero background
    // cost: the pipe only wakes on a new launch attempt.
    const QString serverName =
        QStringLiteral("LightPlay-single-instance");
    if (!parser.isSet(newInstanceOption)) {
        QLocalSocket socket;
        socket.connectToServer(serverName);
        if (socket.waitForConnected(300)) {
            socket.write(args.join(QLatin1Char('\n')).toUtf8());
            socket.flush();
            socket.waitForBytesWritten(1000);
            socket.disconnectFromServer();
            return 0;
        }
    }

    lightplay::ui::MainWindow window;
    QLocalServer server;
    QLocalServer::removeServer(serverName);  // clear stale pipe after crash
    if (!parser.isSet(newInstanceOption) && server.listen(serverName)) {
        QObject::connect(&server, &QLocalServer::newConnection, &window,
                         [&server, &window] {
                             QLocalSocket* client = server.nextPendingConnection();
                             if (client == nullptr) {
                                 return;
                             }
                             client->waitForReadyRead(1000);
                             const QString payload =
                                 QString::fromUtf8(client->readAll());
                             client->disconnectFromServer();
                             client->deleteLater();
                             window.showNormal();
                             window.raise();
                             window.activateWindow();
                             const QStringList paths =
                                 payload.split(QLatin1Char('\n'),
                                               Qt::SkipEmptyParts);
                             if (!paths.isEmpty()) {
                                 window.openFiles(paths);
                             }
                         });
    }
    window.show();
    if (!args.isEmpty()) {
        window.openFiles(args);
    }
    return QApplication::exec();
}
