#include "ui/arabic_translator.hpp"
#include "ui/main_window.hpp"
#include "ui/theme.hpp"

#include <QApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QSettings>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QLocalServer>
#include <QLocalSocket>
#include <QUrl>

int main(int argc, char* argv[]) {
    QApplication app(argc, argv);
    QApplication::setApplicationName(QStringLiteral("LightPlay"));
    QApplication::setApplicationVersion(QStringLiteral("0.1.0"));
    QApplication::setOrganizationName(QStringLiteral("LightPlay"));
    // Portable mode: a portable.txt beside the exe keeps settings in
    // lightplay.ini next to it (no registry, nothing resident).
    const QString exeDir = QCoreApplication::applicationDirPath();
    if (QFile::exists(QDir(exeDir).filePath(QStringLiteral("portable.txt")))) {
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, exeDir);
    }

    // Language: Arabic (embedded translation, full RTL mirroring) when
    // the system locale is Arabic or the user picked it in the Language
    // menu; English otherwise. Installed before any window is built so
    // every tr() string and the layout direction agree from the start.
    if (lightplay::ui::arabicUiSelected()) {
        auto* translator = new lightplay::ui::ArabicTranslator(&app);
        QApplication::installTranslator(translator);
    }
    QApplication::setLayoutDirection(
        lightplay::ui::rtlLayoutSelected() ? Qt::RightToLeft
                                           : Qt::LeftToRight);
    lightplay::ui::setLightTheme(
        QSettings().value(QStringLiteral("ui/theme"), QStringLiteral("dark"))
                .toString() == QStringLiteral("light"));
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
        QStringList opened = args;
        for (QString& arg : opened) {
            if (arg.startsWith(QStringLiteral("lightplay://"))) {
                arg = QUrl::fromPercentEncoding(
                    arg.mid(12).toUtf8());
            }
        }
        window.openFiles(opened);
    }
    return QApplication::exec();
}
