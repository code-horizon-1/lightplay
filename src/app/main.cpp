#include "ui/main_window.hpp"
#include "ui/theme.hpp"

#include <QApplication>
#include <QCommandLineParser>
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
    parser.process(app);

    lightplay::ui::MainWindow window;
    window.show();
    const QStringList args = parser.positionalArguments();
    if (!args.isEmpty()) {
        window.openFile(args.first());
    }
    return QApplication::exec();
}
