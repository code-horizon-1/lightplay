#include "player/mpv_player.hpp"

#include <QCoreApplication>
#include <QDataStream>
#include <QDebug>
#include <QFile>
#include <QObject>
#include <QTemporaryDir>
#include <QTimer>

namespace {

bool writeFixture(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    QDataStream wav(&file);
    wav.setByteOrder(QDataStream::LittleEndian);

    constexpr quint32 sampleRate = 8000;
    constexpr quint32 sampleCount = sampleRate * 4;
    constexpr quint32 dataBytes = sampleCount * 2;
    wav.writeRawData("RIFF", 4);
    wav << quint32{36 + dataBytes};
    wav.writeRawData("WAVEfmt ", 8);
    wav << quint32{16} << quint16{1} << quint16{1}
        << sampleRate << quint32{sampleRate * 2} << quint16{2} << quint16{16};
    wav.writeRawData("data", 4);
    wav << dataBytes;
    for (quint32 i = 0; i < sampleCount; ++i) {
        // Nonzero, low-amplitude tone, synthetic and copyright-free.
        wav << (i % 20 < 10 ? qint16{1024} : qint16{-1024});
    }
    return file.flush() && wav.status() == QDataStream::Ok && file.error() == QFile::NoError;
}

} // namespace

int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    QTemporaryDir temp;
    const auto path = temp.filePath(QStringLiteral("lightplay-ci-tone.wav"));
    if (!temp.isValid() || !writeFixture(path)) {
        qCritical() << "Could not write the test WAV file";
        return 1;
    }

    lightplay::player::MpvPlayer player;
    QString error;
    if (!player.initialise(0, &error)) {
        qCritical().noquote() << error;
        return 2;
    }
    bool loaded = false;
    bool foundAudio = false;
    QObject::connect(&player, &lightplay::player::MpvPlayer::fileLoaded,
                     &app, [&player, &loaded, &foundAudio] {
        loaded = true;
        for (const auto& track : player.tracks()) {
            if (track.type == QStringLiteral("audio") && track.selected) {
                foundAudio = true;
            }
        }
    });
    QObject::connect(&player, &lightplay::player::MpvPlayer::positionChanged,
                     &app, [&app, &player, &loaded, &foundAudio](double seconds) {
        const double duration = player.durationSeconds();
        if (loaded && foundAudio && duration > 3.9 && duration < 4.1 &&
            seconds >= 0.5 && seconds <= duration) {
            qInfo() << "libmpv loaded and played local audio:" << seconds << "s of"
                    << duration << "s";
            app.exit(0);
        }
    });
    QObject::connect(&player, &lightplay::player::MpvPlayer::errorOccurred,
                     &app, [&app](const QString& message) {
        qCritical().noquote() << message;
        app.exit(3);
    });

    QTimer::singleShot(0, &app, [&app, &player, path] {
        if (!player.openFile(path)) {
            app.exit(3);
        }
    });
    QTimer::singleShot(15000, &app, [&app, &player, &loaded, &foundAudio] {
        qCritical() << "Playback did not advance: loaded=" << loaded
                    << "selectedAudio=" << foundAudio
                    << "duration=" << player.durationSeconds()
                    << "position=" << player.positionSeconds();
        app.exit(4);
    });
    return app.exec();
}
