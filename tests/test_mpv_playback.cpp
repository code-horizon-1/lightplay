#include "player/mpv_player.hpp"

#include <QCoreApplication>
#include <QDataStream>
#include <QFile>
#include <QObject>
#include <QTemporaryDir>
#include <QTimer>

#include <cstdio>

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
        std::fputs("Could not write the test WAV file\n", stderr);
        return 1;
    }

    lightplay::player::MpvPlayer player;
    QString error;
    if (!player.initialise(0, &error)) {
        std::fprintf(stderr, "%s\n", qPrintable(error));
        return 2;
    }
    // Exercise the UI's lowest setting through the real playback chain.
    lightplay::player::MpvPlayer::AudioSettings audio;
    audio.ceilingEnabled = true;
    audio.ceilingDb = -30.0;
    player.applyAudioSettings(audio);
    bool loaded = false;
    double gainSentAt = -1.0;
    QObject::connect(&player, &lightplay::player::MpvPlayer::fileLoaded,
                     &app, [&loaded] {
        loaded = true;
        std::fputs("libmpv emitted fileLoaded\n", stderr);
    });
    QObject::connect(&player, &lightplay::player::MpvPlayer::positionChanged,
                     &app, [&app, &player, &loaded, &gainSentAt](double seconds) {
        const double duration = player.durationSeconds();
        if (!loaded || seconds < 0.5 || seconds > duration ||
            duration <= 3.9 || duration >= 4.1) {
            return;
        }
        // Query track state after initial file/filter reconfiguration.
        for (const auto& track : player.tracks()) {
            if (track.type == QStringLiteral("audio") && track.selected) {
                if (gainSentAt < 0.0) {
                    if (!player.setRidingGainDb(-6.0)) {
                        std::fputs("libmpv rejected the live volume-filter command\n", stderr);
                        app.exit(5);
                        return;
                    }
                    gainSentAt = seconds;
                } else if (seconds >= gainSentAt + 0.25) {
                    std::fprintf(stderr, "libmpv advanced to %.3f / %.3f s after the gain command\n",
                                 seconds, duration);
                    app.exit(0);
                }
                return;
            }
        }
    });
    QObject::connect(&player, &lightplay::player::MpvPlayer::errorOccurred,
                     &app, [&app](const QString& message) {
        std::fprintf(stderr, "%s\n", qPrintable(message));
        app.exit(3);
    });

    QTimer::singleShot(0, &app, [&app, &player, path] {
        if (!player.openFile(path)) {
            app.exit(3);
        }
    });
    QTimer::singleShot(15000, &app, [&app, &player, &loaded] {
        const auto tracks = player.tracks();
        std::fprintf(stderr,
                     "Playback smoke timeout: loaded=%d paused=%d duration=%.3f position=%.3f tracks=%lld\n",
                     loaded ? 1 : 0, player.isPaused() ? 1 : 0,
                     player.durationSeconds(), player.positionSeconds(),
                     static_cast<long long>(tracks.size()));
        for (const auto& track : tracks) {
            std::fprintf(stderr, "track: type=%s id=%d selected=%d\n",
                         qPrintable(track.type), track.id, track.selected ? 1 : 0);
        }
        app.exit(4);
    });
    return app.exec();
}
