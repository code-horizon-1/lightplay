#include "player/mpv_player.hpp"
#include "player/scan_wav.hpp"
#include "player/sealed_duck_plan.hpp"
#include "lightplay/analysis/event_map.hpp"
#include "lightplay/analysis/realtime.hpp"
#include "../tools/experiments/duck-policy.hpp"
#include <vector>

#include <QCoreApplication>
#include <QDataStream>
#include <QFile>
#include <QFileInfo>
#include <QObject>
#include <QTemporaryDir>
#include <QTimer>
#include <QVariant>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <cstring>
#include <future>

#include <cstdio>
#ifdef Q_OS_WIN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

namespace {

bool writeFixture(const QString& path, bool measure = false, bool liveChange = false, bool intersample = false, quint32 diagnosticRate = 48000U,
                  const QString& stereoFixture = {}, bool extendedLoud = false) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        return false;
    }
    QDataStream wav(&file);
    wav.setByteOrder(QDataStream::LittleEndian);

    const quint32 sampleRate = measure ? diagnosticRate : 8000U;
    const quint16 channels = stereoFixture.isEmpty() ? quint16{1} : quint16{2};
    const quint16 blockAlign = static_cast<quint16>(channels * 2U);
    const quint32 sampleCount = sampleRate * (extendedLoud ? 9U : liveChange ? 6U : 4U);
    const quint32 dataBytes = sampleCount * blockAlign;
    wav.writeRawData("RIFF", 4);
    wav << quint32{36 + dataBytes};
    wav.writeRawData("WAVEfmt ", 8);
    wav << quint32{16} << quint16{1} << channels
        << sampleRate << quint32{sampleRate * blockAlign} << blockAlign << quint16{16};
    wav.writeRawData("data", 4);
    wav << dataBytes;
    for (quint32 i = 0; i < sampleCount; ++i) {
        // Nonzero, low-amplitude tone, synthetic and copyright-free.
        const qint16 peak = measure
            ? (i >= (liveChange ? 3U : 1U) * sampleRate &&
               i < (extendedLoud ? 8U : liveChange ? 5U : 3U) * sampleRate ? qint16{29000} : qint16{128})
            : qint16{1024};
        // Each (+,+,-,-) cycle is a 12 kHz tone sampled halfway between peaks.
        const bool positive = intersample ? i % 4 < 2 : i % 20 < 10;
        if (channels == 1) {
            wav << (positive ? peak : static_cast<qint16>(-peak));
        } else if (peak == qint16{128} || stereoFixture == QStringLiteral("quarter")) {
            const qint16 right = peak == qint16{128} ? qint16{96} : qint16{24000};
            wav << (positive ? peak : static_cast<qint16>(-peak))
                << ((i + 1U) % 4U < 2U ? right : static_cast<qint16>(-right));
        } else if (stereoFixture == QStringLiteral("transient")) {
            // Two asymmetrically timed short bursts per cycle, with quiet spaces.
            const quint32 hop = sampleRate / 50U;
            const quint32 phase = i % hop;
            const qint16 left = phase == 0U ? qint16{30000}
                              : phase == 1U ? qint16{-28500} : qint16{0};
            const qint16 right = phase == hop / 3U ? qint16{-24000}
                               : phase == hop / 3U + 1U ? qint16{29000} : qint16{0};
            wav << left << right;
        } else {
            // Different frequencies and phases in the two channels exercise
            // stereo linking without depending on copyrighted media.
            constexpr double tau = 6.2831853071795864769;
            const double n = static_cast<double>(i);
            const double l = 14000.0 * (std::sin(tau * 0.107 * n) + std::cos(tau * 0.377 * n));
            const double r = 13500.0 * (std::sin(tau * 0.181 * n + 0.5) + std::cos(tau * 0.403 * n));
            wav << static_cast<qint16>(std::lround(l))
                << static_cast<qint16>(std::lround(r));
        }
    }
    return file.flush() && wav.status() == QDataStream::Ok && file.error() == QFile::NoError;
}

bool verifyWav(const QString& path, double db, double volume, bool liveChange) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 1000000)
        return false;
    const QByteArray wav = file.readAll();
    if (wav.size() < 12 || wav.left(4) != "RIFF" || wav.mid(8, 4) != "WAVE")
        return false;
    const auto* data = reinterpret_cast<const uchar*>(wav.constData());
    bool pcm = false;
    for (qsizetype pos = 12; pos <= wav.size() - 8;) {
        const auto size = static_cast<qsizetype>(qFromLittleEndian<quint32>(data + pos + 4));
        const qsizetype start = pos + 8;
        if (size > wav.size() - start)
            return false;
        const QByteArray id = wav.mid(pos, 4);
        if (id == "fmt " && size >= 16) {
            const auto format = qFromLittleEndian<quint16>(data + start);
            pcm = (format == 1 || format == 0xfffe) &&
                qFromLittleEndian<quint16>(data + start + 2) == 1 &&
                qFromLittleEndian<quint32>(data + start + 4) == 48000 &&
                qFromLittleEndian<quint16>(data + start + 14) == 16;
        } else if (id == "data" && pcm && size >= 3 * 48000 * 2) {
            int peak = 0;
            int quietPeak = 0;
            int boostedQuietPeak = 0;
            // Diagnose slider gain separately from limiter release after loud audio.
            std::array<int, 24> quarterSecondPeaks{};
            for (qsizetype offset = 0; offset + 1 < size; offset += 2) {
                const int magnitude = std::abs(static_cast<int>(
                    qFromLittleEndian<qint16>(data + start + offset)));
                peak = std::max(peak, magnitude);
                const auto bucket = static_cast<std::size_t>(offset / (12000 * 2));
                if (liveChange && bucket < quarterSecondPeaks.size())
                    quarterSecondPeaks[bucket] = std::max(quarterSecondPeaks[bucket], magnitude);
                if (offset >= 4800 * 2 && offset < (liveChange ? 14400 : 38400) * 2)
                    quietPeak = std::max(quietPeak, magnitude);
                if (offset >= 259200 * 2 && offset < 278400 * 2)
                    boostedQuietPeak = std::max(boostedQuietPeak, magnitude);
            }
            const int expected = static_cast<int>(32768.0 * std::pow(10.0, db / 20.0));
            std::fprintf(stderr, "PCM peak at %.1f dB, volume %.0f%%: %d (target %d); quiet peak: %d\n",
                         db, volume, peak, expected, quietPeak);
            if (liveChange) {
                std::fprintf(stderr, "Live 100%% -> 130%%: quiet before=%d after=%d\n",
                             quietPeak, boostedQuietPeak);
                std::fputs("Quarter-second PCM peaks:", stderr);
                for (const int bucketPeak : quarterSecondPeaks)
                    std::fprintf(stderr, " %d", bucketPeak);
                std::fputc('\n', stderr);
                return size >= 278400 * 2 && peak <= expected + 4 && peak >= expected - 32 &&
                       quietPeak >= 124 && quietPeak <= 132 &&
                       boostedQuietPeak >= 277 && boostedQuietPeak <= 285;
            }
            return peak <= expected + 4 && peak >= expected - 32 &&
                   (volume == 100.0 ? (quietPeak >= 124 && quietPeak <= 132)
                                    : (quietPeak >= 277 && quietPeak <= 285));
        }
        pos = start + size + size % 2;
    }
    return false;
}

#ifdef Q_OS_WIN
bool reportBenchmarkUsage() {
    FILETIME started{}, exited{}, kernel{}, user{};
    PROCESS_MEMORY_COUNTERS memory{};
    memory.cb = static_cast<DWORD>(sizeof(memory));
    const auto self = GetCurrentProcess();
    if (!GetProcessTimes(self, &started, &exited, &kernel, &user) ||
        !K32GetProcessMemoryInfo(self, &memory, memory.cb))
        return false;
    const auto ticks = [](FILETIME value) {
        return (static_cast<quint64>(value.dwHighDateTime) << 32U) | value.dwLowDateTime;
    };
    const double cpuSeconds = static_cast<double>(ticks(kernel) + ticks(user)) / 10000000.0;
    std::fprintf(stderr, "LIGHTPLAY_BENCH cpu_s=%.6f peak_working_set=%llu\n",
                 cpuSeconds, static_cast<unsigned long long>(memory.PeakWorkingSetSize));
    return true;
}
#endif

int measureOutput(QCoreApplication& app, double db, double volume, bool liveChange = false,
                  const QString& diagnosticCapture = QString(), quint32 diagnosticRate = 48000U,
                  const QString& stereoFixture = {}, const QString& benchmarkInput = {},
                  quint32 testSinkRate = 0U, int duckBenchmark = 0, bool denseDuck = false) {
    const bool benchmark = !benchmarkInput.isEmpty();
    const bool diagnostic = !diagnosticCapture.isEmpty();
    QTemporaryDir temp;
    const auto source = benchmark ? benchmarkInput : temp.filePath(QStringLiteral("ceiling-input.wav"));
    const auto capture = temp.filePath(QStringLiteral("ceiling-output.wav"));
    if (!temp.isValid() || (!benchmark &&
        !writeFixture(source, true, liveChange, diagnostic, diagnosticRate, stereoFixture)))
        return 1;

    bool switched = false;
    double lastPosition = -1.0;
    {
        lightplay::player::MpvPlayer player;
        player.setProperty("lightplay-smoke-pcm-path", QVariant(capture));
        player.setProperty("lightplay-smoke-paced-pcm", QVariant(liveChange));
        player.setProperty("lightplay-smoke-pcm-rate", QVariant(testSinkRate == 0U ? diagnosticRate : testSinkRate));
        player.setProperty("lightplay-smoke-filter-rate", QVariant(diagnosticRate));
        player.setProperty("lightplay-smoke-pcm-stereo", QVariant(!stereoFixture.isEmpty()));
        QString error;
        if (!player.initialise(0, &error)) {
            std::fprintf(stderr, "%s\n", qPrintable(error));
            return 2;
        }
        lightplay::player::MpvPlayer::AudioSettings audio;
        audio.ceilingEnabled = duckBenchmark == 0;
        audio.ceilingDb = db;
        if (duckBenchmark >= 2) {
            player.setProperty("lightplay-smoke-duck-short-circuit", QVariant(duckBenchmark == 3));
            player.setProperty("lightplay-smoke-duck-native-filter", QVariant(duckBenchmark == 4));
            player.setProperty("lightplay-smoke-duck-table", QVariant(duckBenchmark == 4));
            player.setProperty("lightplay-smoke-detected-duck-event",
                               QVariant(QVariantList{QVariant(denseDuck ? 1.0 : 10.0),
                                                     QVariant(denseDuck ? 58.0 : 11.0), QVariant(-7.0)}));
        }
        player.applyAudioSettings(audio);
        player.setVolumePercent(liveChange ? 100.0 : volume);
        if (liveChange) {
            QObject::connect(&player, &lightplay::player::MpvPlayer::positionChanged,
                             &app, [&player, &switched, &lastPosition, volume](double seconds) {
                lastPosition = seconds;
                if (!switched && seconds >= 0.65 && seconds < 2.5) {
                    switched = true;
                    std::fprintf(stderr, "Switching volume at playback position %.3f s\n", seconds);
                    player.setVolumePercent(volume);
                }
            });
        }
        QObject::connect(&player, &lightplay::player::MpvPlayer::playbackFinished,
                         &app, [&app] { app.exit(0); });
        QObject::connect(&player, &lightplay::player::MpvPlayer::errorOccurred,
                         &app, [&app](const QString& msg) {
            std::fprintf(stderr, "%s\n", qPrintable(msg));
            app.exit(3);
        });
        QTimer::singleShot(0, &player, [&app, &player, source] {
            if (!player.openFile(source))
                app.exit(3);
        });
        QTimer::singleShot(benchmark ? 50000 : 15000, &player, [&app] { app.exit(4); });
        const int result = app.exec();
        if (result != 0)
            return result;
    } // Destroy libmpv before opening its finalized WAV output.
#ifdef Q_OS_WIN
    if (benchmark && !reportBenchmarkUsage())
        return 9;
#endif
    if (liveChange && !switched) {
        std::fprintf(stderr, "No live volume change before loud interval (last position %.3f)\n", lastPosition);
        return 7;
    }
    if (diagnostic) {
        // Keep synthetic output for the independent meter; never overwrite a file.
        return QFile::copy(capture, diagnosticCapture) ? 0 : 8;
    }
    return verifyWav(capture, db, volume, liveChange) ? 0 : 6;
}


int captureTransitions(QCoreApplication& app, const QString& mode, const QString& destination) {
    QTemporaryDir temp;
    const auto source = temp.filePath(QStringLiteral("transitions-input.wav"));
    const auto capture = temp.filePath(QStringLiteral("transitions-output.wav"));
    const bool mute = mode == QStringLiteral("mute");
    // The mute-only fixture leaves ample loud audio after the unmute command
    // even if the file sink has prebuffered up to the old five-second boundary.
    if (!temp.isValid() || !writeFixture(source, true, true, true, 48000U, {}, mute))
        return 1;
    int phase = 0;
    double lastSeconds = -1.0;
    {
        lightplay::player::MpvPlayer player;
        player.setProperty("lightplay-smoke-pcm-path", QVariant(capture));
        player.setProperty("lightplay-smoke-paced-pcm", QVariant(true));
        player.setProperty("lightplay-smoke-pcm-rate", QVariant(48000U));
        player.setProperty("lightplay-smoke-filter-rate", QVariant(48000U));
        QString error;
        if (!player.initialise(0, &error)) {
            std::fprintf(stderr, "%s\n", qPrintable(error));
            return 2;
        }
        lightplay::player::MpvPlayer::AudioSettings audio;
        audio.ceilingEnabled = true;
        audio.ceilingDb = -30.0;
        player.applyAudioSettings(audio);
        player.setVolumePercent(130.0);
        QObject::connect(&player, &lightplay::player::MpvPlayer::positionChanged,
                         &app, [&](double seconds) {
            const double previous = lastSeconds;
            lastSeconds = seconds;
            if (!mute && phase < 4)
                std::fprintf(stderr, "Seek phase %d: position %.3f s\n", phase, seconds);
            if (mute) {
                if (phase == 0 && seconds >= 3.25 && seconds < 3.9) {
                    phase = 1;
                    player.setMuted(true);
                    if (!player.isMuted()) {
                        app.exit(11);
                        return;
                    }
                    std::fprintf(stderr, "Muted at position %.3f s\n", seconds);
                    // The file output clock may skip a narrow time-pos window.
                    // Schedule the second command independently; the PCM test
                    // still requires a silent gap surrounded by loud audio.
                    QTimer::singleShot(740, &player, [&] {
                        player.setMuted(false);
                        if (player.isMuted()) {
                            app.exit(12);
                            return;
                        }
                        phase = 2;
                        std::fprintf(stderr, "Unmuted at position %.3f s\n",
                                     player.positionSeconds());
                    });
                }
            } else {
                if (phase == 0 && seconds >= 0.65 && seconds < 2.6) {
                    phase = 1;
                    player.seekSeconds(3.25);
                } else if (phase == 1 && seconds >= 3.10 && seconds < 4.30 &&
                           seconds - previous >= 0.65) {
                    phase = 2;
                } else if (phase == 2 && seconds >= 3.95 && seconds < 4.80) {
                    phase = 3;
                    player.seekSeconds(0.65);
                } else if (phase == 3 && seconds >= 0.45 && seconds < 1.60 &&
                           previous - seconds >= 2.0) {
                    phase = 4;
                }
            }
        });
        QObject::connect(&player, &lightplay::player::MpvPlayer::playbackFinished,
                         &app, [&] {
            std::fprintf(stderr, "Capture transition phase: %d\n", phase);
            app.exit(phase == (mute ? 2 : 4) ? 0 : 10);
        });
        QObject::connect(&player, &lightplay::player::MpvPlayer::errorOccurred,
                         &app, [&](const QString& msg) {
            std::fprintf(stderr, "%s\n", qPrintable(msg));
            app.exit(3);
        });
        QTimer::singleShot(0, &player, [&] {
            if (!player.openFile(source))
                app.exit(3);
        });
        QTimer::singleShot(18000, &player, [&] { app.exit(4); });
        const int result = app.exec();
        if (result)
            return result;
    }
    return QFile::copy(capture, destination) ? 0 : 8;
}


int captureTrackSwitch(QCoreApplication& app, const QString& source, const QString& destination,
                       bool liveSwitch, bool guarded) {
    QTemporaryDir temp;
    if (!temp.isValid() || !QFile::exists(source))
        return 1;
    const auto capture = temp.filePath(QStringLiteral("track-output.wav"));
    int phase = 0;
    int initialId = -1;
    int otherId = -1;
    {
        lightplay::player::MpvPlayer player;
        player.setProperty("lightplay-smoke-pcm-path", QVariant(capture));
        player.setProperty("lightplay-smoke-paced-pcm", QVariant(true));
        player.setProperty("lightplay-smoke-pcm-rate", QVariant(48000U));
        player.setProperty("lightplay-smoke-pcm-stereo", QVariant(true));
        QString error;
        if (!player.initialise(0, &error)) {
            std::fprintf(stderr, "%s\n", qPrintable(error));
            return 2;
        }
        lightplay::player::MpvPlayer::AudioSettings audio;
        audio.ceilingEnabled = true;
        audio.ceilingDb = -30.0;
        player.applyAudioSettings(audio);
        player.setVolumePercent(130.0);
        bool commandSent = false;
        bool guardOpen = true;
        double guardRestoredAt = 0.0;
        const bool shortGuard = qEnvironmentVariableIntValue("LIGHTPLAY_TEST_SHORT_MUTE_GUARD") == 1;
        const double guardOffset = shortGuard
            ? std::clamp(qEnvironmentVariableIntValue("LIGHTPLAY_TEST_SHORT_GUARD_OFFSET_MS"),
                         0, 2000) / 1000.0 : 0.0;
        auto requestTrack = [&](int id) {
            commandSent = false;
            if (!guarded) {
                commandSent = true;
                player.setAudioTrack(id);
                return;
            }
            guardOpen = false;
            player.setMuted(true);
            if (!player.isMuted()) {
                app.exit(13);
                return;
            }
            // Keep the test-only hold well above the DLL's 5 ms ramp, but
            // leave more of the 350 ms PCM budget for graph reinitialization.
            QTimer::singleShot(shortGuard ? 60 : 750, Qt::PreciseTimer, &player, [&, id] {
                player.setAudioTrack(id);
                commandSent = true;
                std::fprintf(stderr, "Guarded track command sent: %d at %.3f s\n",
                             id, player.positionSeconds());
            });
        };
        auto restoreAudio = [&](bool final) {
            if (!guarded)
                return;
            QTimer::singleShot(shortGuard ? 20 : 350, Qt::PreciseTimer, &player, [&, final] {
                player.setMuted(false);
                if (player.isMuted()) {
                    app.exit(14);
                    return;
                }
                guardRestoredAt = player.positionSeconds();
                guardOpen = true;
                if (final)
                    phase = 4;
                std::fprintf(stderr, "Guarded audio restored at %.3f s\n",
                             player.positionSeconds());
            });
        };
        auto inspectTrack = [&](double seconds) {
            if (seconds < 0.75 || phase >= 4)
                return;
            const auto tracks = player.tracks();
            if (tracks.size() != 2 || tracks.at(0).type != QStringLiteral("audio") ||
                tracks.at(1).type != QStringLiteral("audio")) {
                if (guarded && phase > 0)
                    return; // Track-list properties can be transient during reinit.
                std::fprintf(stderr, "Unexpected track list at phase %d: %lld\n",
                             phase, static_cast<long long>(tracks.size()));
                app.exit(11);
                return;
            }
            const auto& first = tracks.at(0);
            const auto& second = tracks.at(1);
            if (!liveSwitch) {
                if (!first.selected || second.selected) {
                    app.exit(12);
                    return;
                }
                phase = 4;
                std::fprintf(stderr, "Fixed reference track %d observed at %.3f s\n", first.id, seconds);
                return;
            }
            if (phase == 0 && seconds >= 2.8 + guardOffset && seconds <= 5.3 + guardOffset) {
                if (!first.selected || second.selected || first.id <= 0 || second.id <= 0) {
                    app.exit(12);
                    return;
                }
                initialId = first.id;
                otherId = second.id;
                phase = 1;
                std::fprintf(stderr, "Track %d -> %d requested at %.3f s\n", initialId, otherId, seconds);
                requestTrack(otherId);
            } else if (phase == 1 && commandSent && second.selected && !first.selected && second.id == otherId) {
                phase = 2;
                std::fprintf(stderr, "Track %d observed at %.3f s\n", otherId, seconds);
                restoreAudio(false);
            } else if (phase == 2 && guardOpen && seconds >= (guarded ? std::max(8.4 + guardOffset, guardRestoredAt + 0.5) : 6.9) &&
                       seconds <= (guarded ? 20.0 : 9.4)) {
                phase = 3;
                std::fprintf(stderr, "Track %d -> %d requested at %.3f s\n", otherId, initialId, seconds);
                requestTrack(initialId);
            } else if (phase == 3 && commandSent && first.selected && !second.selected && first.id == initialId) {
                phase = guarded ? 5 : 4;
                std::fprintf(stderr, "Track %d observed at %.3f s\n", initialId, seconds);
                restoreAudio(true);
            }
        };
        QObject::connect(&player, &lightplay::player::MpvPlayer::positionChanged,
                         &app, inspectTrack);
        // Hypothesis: coarse position notifications delay unmute after track
        // selection. Observe only the in-flight selection at a faster cadence.
        QTimer selectionPoll;
        selectionPoll.setTimerType(Qt::PreciseTimer);
        selectionPoll.setInterval(25);
        if (shortGuard) {
            QObject::connect(&selectionPoll, &QTimer::timeout, &player, [&] {
                if (commandSent && (phase == 1 || phase == 3))
                    inspectTrack(player.positionSeconds());
            });
            selectionPoll.start();
        }
        QObject::connect(&player, &lightplay::player::MpvPlayer::playbackFinished,
                         &app, [&] {
            std::fprintf(stderr, "Track switch phase: %d\n", phase);
            app.exit(phase == 4 ? 0 : 10);
        });
        QObject::connect(&player, &lightplay::player::MpvPlayer::errorOccurred,
                         &app, [&](const QString& msg) {
            std::fprintf(stderr, "%s\n", qPrintable(msg));
            app.exit(3);
        });
        QTimer::singleShot(0, &player, [&] {
            if (!player.openFile(source))
                app.exit(3);
        });
        QTimer::singleShot(49000, &player, [&] { app.exit(4); });
        const int result = app.exec();
        if (result)
            return result;
    }
    return QFile::copy(capture, destination) ? 0 : 8;
}

int captureLiveEq(QCoreApplication& app, const QString& mode, const QString& source,
                  const QString& destination) {
    QTemporaryDir temp;
    if (!temp.isValid() || !QFile::exists(source))
        return 1;
    const auto capture = temp.filePath(QStringLiteral("eq-output.wav"));
    const bool liveGain = mode == QStringLiteral("live-gain");
    int phase = mode == QStringLiteral("live") || liveGain ? 0 : 2;
    {
        lightplay::player::MpvPlayer player;
        player.setProperty("lightplay-smoke-pcm-path", QVariant(capture));
        player.setProperty("lightplay-smoke-paced-pcm", QVariant(true));
        player.setProperty("lightplay-smoke-pcm-rate", QVariant(48000U));
        player.setProperty("lightplay-smoke-pcm-stereo", QVariant(true));
        QString error;
        if (!player.initialise(0, &error)) {
            std::fprintf(stderr, "%s\n", qPrintable(error));
            return 2;
        }
        lightplay::player::MpvPlayer::AudioSettings audio;
        audio.ceilingEnabled = true;
        audio.ceilingDb = -30.0;
        audio.eqEnabled = mode == QStringLiteral("on") || mode == QStringLiteral("on-100");
        audio.eqGainDb[6] = 12.0;
        player.applyAudioSettings(audio);
        player.setVolumePercent(mode == QStringLiteral("on-100") ? 100.0 : 130.0);
        QObject::connect(&player, &lightplay::player::MpvPlayer::positionChanged,
                         &app, [&](double seconds) {
            if ((phase == 0 && seconds >= 3.5) || (phase == 1 && seconds >= 8.5)) {
                if (seconds > (phase == 0 ? 5.1 : 10.1)) {
                    app.exit(9);
                    return;
                }
                audio.eqEnabled = phase == 0;
                ++phase;
                std::fprintf(stderr, "EQ %s requested at %.3fs\n",
                             audio.eqEnabled ? "on" : "off", seconds);
                player.applyAudioSettings(audio);
                if (liveGain) {
                    const double volume = audio.eqEnabled ? 100.0 : 130.0;
                    player.setVolumePercent(volume);
                    std::fprintf(stderr, "Gain slider set to %.0f%% at %.3fs\n", volume, seconds);
                }
            }
        });
        QObject::connect(&player, &lightplay::player::MpvPlayer::playbackFinished,
                         &app, [&] { app.exit(phase == 2 ? 0 : 10); });
        QObject::connect(&player, &lightplay::player::MpvPlayer::errorOccurred,
                         &app, [&](const QString& message) {
            std::fprintf(stderr, "%s\n", qPrintable(message));
            app.exit(3);
        });
        QTimer::singleShot(0, &player, [&] {
            if (!player.openFile(source))
                app.exit(3);
        });
        QTimer::singleShot(35000, &player, [&] { app.exit(4); });
        const auto result = app.exec();
        if (result)
            return result;
    }
    return QFile::copy(capture, destination) ? 0 : 8;
}

// Isolated startup pre-arm test. This fixed test envelope is not UI wiring.
int captureDuckStartup(QCoreApplication& app, const QString& mode, const QString& destination) {
    using namespace lightplay::analysis;
    using namespace lightplay::experiments;
    constexpr quint32 rate = 48000, frames = rate * 6;
    constexpr double tau = 6.2831853071795864769;
    QTemporaryDir temp;
    if (!temp.isValid())
        return 1;
    const bool generated = mode.startsWith(QStringLiteral("det-"));
    const bool table = mode.startsWith(QStringLiteral("table-"));
    const bool multi = table || mode.startsWith(QStringLiteral("multi-"));
    const double stimulusStart = generated ? (mode.endsWith(QStringLiteral("-b")) ? 3.15 : 1.85) : 0.50;
    const double stimulusEnd = stimulusStart + 0.85;
    const auto source = temp.filePath(QStringLiteral("duck-input.wav"));
    const auto capture = temp.filePath(QStringLiteral("duck-output.wav"));
    std::vector<float> samples;
    samples.reserve(frames * 2);
    {
        QFile file(source);
        if (!file.open(QIODevice::WriteOnly))
            return 2;
        QDataStream out(&file);
        out.setByteOrder(QDataStream::LittleEndian);
        out.writeRawData("RIFF", 4);
        out << quint32{36 + frames*4};
        out.writeRawData("WAVEfmt ", 8);
        out << quint32{16} << quint16{1} << quint16{2} << rate << quint32{rate*4}
            << quint16{4} << quint16{16};
        out.writeRawData("data", 4);
        out << quint32{frames*4};
        for (quint32 i = 0; i < frames; ++i) {
            const double t = static_cast<double>(i) / rate;
            const bool loud = t >= stimulusStart && t < stimulusEnd;
            const bool second = multi && t >= (table ? 1.84 : 3.55) && t < (table ? 2.14 : 3.85);
            const double level = second ? 26029.0 : loud ? 18427.0 : 1024.0;
            const double hz = second ? 1200.0 : loud ? 900.0 : 220.0;
            for (double sign : {1.0, -1.0}) {
                const auto v = static_cast<qint16>(std::lround(sign * level * std::sin(tau * hz * t)));
                out << v;
                samples.push_back(static_cast<float>(v) / 32768.0f);
            }
        }
        if (!file.flush() || out.status() != QDataStream::Ok)
            return 2;
    }
    const bool ahead = mode == QStringLiteral("ahead");
    const bool seek = mode.startsWith(QStringLiteral("seek-"));
    const bool backward = mode.startsWith(QStringLiteral("back-"));
    const bool nativeSeek = (seek || backward) && mode.endsWith(QStringLiteral("-native"));
    const bool baseline = mode == QStringLiteral("off") || mode == QStringLiteral("seek-off") ||
                          mode == QStringLiteral("back-off") || mode.startsWith(QStringLiteral("det-off-")) ||
                          mode == QStringLiteral("multi-off") || mode == QStringLiteral("table-off");
    const bool late = mode == QStringLiteral("whole-late");
    const bool window = mode == QStringLiteral("window") || ((seek || backward) && !baseline);
    const double target = *duckTargetDb(DuckStrength::standard);
    double gain = 0.0;
    QVariantList detected, windows;
    if (!ahead && !baseline) {
        StreamingAnalyser whole(EventMapConfig{});
        whole.addChunk(samples.data(), frames);
        const auto result = whole.finalise(target, false);
        if (multi) {
            if (result.map.events.size() != 2) {
                std::fprintf(stderr, "Expected two analysis events, got %zu\n", result.map.events.size());
                return 16;
            }
            for (const auto& event : result.map.events) {
                const double cut = std::min(0.0, target - event.peakDb);
                std::fprintf(stderr, "Multi event %.4f -> %.4fs gain %.3fdB\n",
                             event.startSeconds, event.endSeconds, cut);
                windows.push_back(QVariant(QVariantList{QVariant(event.startSeconds),
                                                        QVariant(event.endSeconds), QVariant(cut)}));
                if (windows.size() == 1)
                    gain = cut;
            }
        } else if (generated || nativeSeek) {
            if (result.map.events.size() != 1)
                return 16;
            const auto& event = result.map.events.front();
            gain = std::min(0.0, target - event.peakDb);
            std::fprintf(stderr, "Detected event %.4f -> %.4fs, gain %.3fdB\n",
                         event.startSeconds, event.endSeconds, gain);
            detected = {QVariant(event.startSeconds), QVariant(event.endSeconds), QVariant(gain)};
        } else {
            gain = result.gainCurve.gainDbAt(0.70);
        }
    }
    bool started = false, restored = baseline || window || generated || multi;
    int backwardPhase = 0;
    {
        lightplay::player::MpvPlayer player;
        player.setProperty("lightplay-smoke-pcm-path", QVariant(capture));
        player.setProperty("lightplay-smoke-paced-pcm", QVariant(true));
        player.setProperty("lightplay-smoke-pcm-rate", QVariant(rate));
        player.setProperty("lightplay-smoke-pcm-stereo", QVariant(true));
        QString error;
        if (!player.initialise(0, &error)) {
            std::fprintf(stderr, "%s\n", qPrintable(error));
            return 2;
        }
        lightplay::player::MpvPlayer::AudioSettings audio;
        audio.ceilingEnabled = false;
        player.applyAudioSettings(audio);
        player.setVolumePercent(100.0);
        auto arm = [&] {
            if (!player.isPaused() || player.positionSeconds() > 0.10 ||
                (!baseline && (gain < -7.25 || gain > -6.75))) {
                app.exit(11);
                return;
            }
            if (late && !player.setRidingGainDb(gain)) {
                // A paused graph may not yet handle commands. Rebuild with the
                // stored initial riding gain; output capture decides pass/fail.
                player.applyAudioSettings(audio);
                std::fputs("Paused filter not ready; seeded gain via graph rebuild\n", stderr);
            }
            std::fprintf(stderr, "%s play released with initial %.3fdB gain at %.3fs\n",
                         qPrintable(mode), gain, player.positionSeconds());
            if (seek) {
                player.seekSeconds(0.400);
            } else {
                started = true;
                player.play();
            }
        };
        auto openPrepared = [&] {
            if (multi && !baseline) {
                player.setProperty("lightplay-smoke-duck-table", QVariant(table));
                player.setProperty("lightplay-smoke-native-duck-windows", QVariant(windows));
                player.applyAudioSettings(audio);
            } else if ((generated || nativeSeek) && !baseline) {
                player.setProperty("lightplay-smoke-duck-native-filter", QVariant(true));
                player.setProperty("lightplay-smoke-detected-duck-event", QVariant(detected));
                player.applyAudioSettings(audio);
            } else if (window) {
                player.setProperty("lightplay-smoke-duck-media-clock", QVariant(mode.endsWith(QStringLiteral("-pts"))));
                player.setProperty("lightplay-smoke-duck-window-db", QVariant(gain));
                player.applyAudioSettings(audio);
            } else if (!baseline && !late) {
                player.setProperty("lightplay-smoke-initial-duck-db", QVariant(gain));
            }
            if (!player.openFile(source))
                app.exit(3);
        };
        QObject::connect(&player, &lightplay::player::MpvPlayer::fileLoaded, &app, arm);
        QObject::connect(&player, &lightplay::player::MpvPlayer::positionChanged, &app,
                         [&](double position) {
            if (seek && !started && position >= 0.395 && position <= 0.405 && player.isPaused()) {
                started = true;
                std::fprintf(stderr, "Paused seek confirmed at %.3fs\n", position);
                player.play();
            }
            if (backward && started) {
                if (backwardPhase == 0 && position >= 2.40 && position < 3.00) {
                    backwardPhase = 1;
                    std::fprintf(stderr, "Backward seek issued at %.3fs\n", position);
                    player.seekSeconds(0.400);
                } else if (backwardPhase == 1 && position >= 0.395 && position <= 0.58) {
                    backwardPhase = 2;
                    std::fprintf(stderr, "Backward seek observed at %.3fs\n", position);
                }
            }
            if (!restored && started && position >= 2.25) {
                restored = player.setRidingGainDb(0.0);
                if (!restored)
                    app.exit(13);
                std::fprintf(stderr, "Quiet gain restored at %.3fs\n", position);
            }
        });
        QObject::connect(&player, &lightplay::player::MpvPlayer::playbackFinished, &app,
                         [&] { app.exit(started && restored && (!backward || backwardPhase == 2) ? 0 : 14); });
        QObject::connect(&player, &lightplay::player::MpvPlayer::errorOccurred, &app,
                         [&](const QString& message) {
            std::fprintf(stderr, "%s\n", qPrintable(message));
            app.exit(3);
        });
        QTimer::singleShot(0, &player, [&] {
            player.pause();
            if (!ahead) {
                openPrepared();
                return;
            }
            if (scanCoverage(true, 0.0, 6.0, 0.0, 0.0) != ScanCoverage::hold ||
                !player.isPaused()) {
                app.exit(12);
                return;
            }
            QTimer::singleShot(160, &player, [&] {
                RealtimeConfig config;
                config.ceilingDb = target;
                RealtimePlanner planner(config);
                planner.addChunk(samples.data(), rate * 2, 0.0);
                if (scanCoverage(true, 0.0, 6.0, 0.0, planner.analysedUntilSeconds())
                        != ScanCoverage::ready) {
                    app.exit(12);
                    return;
                }
                gain = planner.gainDbAt(0.70);
                openPrepared();
            });
        });
        QTimer::singleShot(22000, &player, [&] { app.exit(4); });
        const auto result = app.exec();
        if (result)
            return result;
    }
    return QFile::copy(capture, destination) ? 0 : 8;
}

} // namespace


int main(int argc, char* argv[]) {
    QCoreApplication app(argc, argv);
    const auto args = app.arguments();

    const bool requireTiming=args.size()==2 && args.at(1)==QStringLiteral("--test-duck-boundary-native-timing");
    if (requireTiming || (args.size() == 2 && args.at(1) == QStringLiteral("--test-duck-boundary-context"))) {
        using namespace lightplay::analysis;
        constexpr quint32 rate=48000, frames=rate*12;
        constexpr double target=-18.0;
        const auto fixtureSample=[](quint32 i) {
            const double time=static_cast<double>(i)/rate;
            const double amplitude=i>=285600 && i<288000 ? 8200.0 :
                                   i>=288000 && i<301440 ? 14000.0 : 500.0;
            return static_cast<qint16>(std::lround(amplitude*std::sin(6.283185307179586*701.0*time)));
        };
        QTemporaryDir dir;
        if (!dir.isValid()) return 91;
        const auto source=dir.filePath(QStringLiteral("boundary.wav"));
        {
            QFile f(source);
            if (!f.open(QIODevice::WriteOnly)) return 91;
            QDataStream out(&f);
            out.setByteOrder(QDataStream::LittleEndian);
            out.writeRawData("RIFF",4); out << quint32{36+frames*2};
            out.writeRawData("WAVEfmt ",8);
            out << quint32{16} << quint16{1} << quint16{1} << rate
                << quint32{rate*2} << quint16{2} << quint16{16};
            out.writeRawData("data",4); out << quint32{frames*2};
            for (quint32 i=0; i<frames; ++i) out << fixtureSample(i);
            if (!f.flush() || out.status()!=QDataStream::Ok) return 91;
        }
        // Analyse the signal itself. The independent output ceiling must not
        // mask a boundary error in this diagnostic.
        qunsetenv("LIGHTPLAY_TEST_POST_CEILING");
        lightplay::player::MpvPlayer player;
        if (!player.initialise(0)) return 92;
        struct Reading { double begin{}, end{}, peak{}; };
        std::atomic<bool> stop{false};
        const auto analyse=[&](double from, double length, quint32 fixtureCount, const QString& id, quint32 documentedPreroll=0) -> std::optional<Reading> {
            const auto scratch=dir.filePath(id+QStringLiteral(".wav"));
            QString timing;
            if (!player.dumpAudioSegmentToWav(source,from,length,0,scratch,&stop,nullptr,true,
                                               requireTiming ? &timing : nullptr)) {
                std::fprintf(stderr,"SCAN_TIMING_UNAVAILABLE id=%s\n",qPrintable(id));
                return std::nullopt;
            }
            EventMapConfig config{};
            config.channels=1;
            StreamingAnalyser detector(config);
            const auto expected=static_cast<quint32>(std::llround(length*rate));
            const auto first=static_cast<quint32>(std::llround(from*rate));
            quint32 fed=0;
            int maxSampleDelta=0;
            quint32 preroll=documentedPreroll;
            if (requireTiming) {
                const auto fields=timing.split(QLatin1Char('/'));
                if (fields.size()!=5 || fields.at(0)!=QStringLiteral("1")) return std::nullopt;
                bool timeOk=false, sizeOk=false;
                const auto firstNs=fields.at(1).toLongLong(&timeOk);
                const auto count=fields.at(4).toUInt(&sizeOk);
                if (!timeOk || !sizeOk || firstNs<0 || firstNs>12000000000LL ||
                    fields.at(2)!=QStringLiteral("48000") || fields.at(3)!=QStringLiteral("1"))
                    return std::nullopt;
                const auto firstSample=qRound64(static_cast<double>(firstNs)*rate/1e9);
                std::printf("SCAN_TIMING_RECEIPT id=%s ns=%lld first_sample=%lld frames=%u\n",
                    qPrintable(id),static_cast<long long>(firstNs),static_cast<long long>(firstSample),count);
                if (firstSample>first || first-firstSample>1) return std::nullopt;
                preroll=static_cast<quint32>(first-firstSample);
                if (preroll!=documentedPreroll || count!=fixtureCount+preroll) return std::nullopt;
            }
            QFile wav(scratch);
            if (!wav.open(QIODevice::ReadOnly)) return std::nullopt;
            const auto prefix=wav.peek(1024);
            const auto dataHeader=prefix.indexOf("data",12);
            const auto declaredData=dataHeader>=0 && dataHeader+8<=prefix.size()
                ? qFromLittleEndian<quint32>(prefix.constData()+dataHeader+4) : 0U;
            std::printf("BOUNDARY_WAV_HEADER id=%s bytes=%lld data_bytes=%u head=%s\n",
                qPrintable(id),static_cast<long long>(wav.size()),declaredData,
                prefix.left(96).toHex().constData());
            if (!lightplay::player::feedScanWav(wav,1,expected+preroll,stop,
                    [&](const float* pcm,std::size_t n) {
                        for (std::size_t j=0; j<n; ++j) {
                            const auto absolute=first+fed+static_cast<quint32>(j)-preroll;
                            const int got=static_cast<int>(std::lround(pcm[j]*32768.F));
                            if (absolute>=frames) {
                                maxSampleDelta=65536;
                            } else {
                                maxSampleDelta=std::max(maxSampleDelta,
                                    std::abs(got-static_cast<int>(fixtureSample(absolute))));
                            }
                        }
                        const auto skip=fed<preroll
                            ? std::min<std::size_t>(n,preroll-fed) : 0U;
                        fed+=static_cast<quint32>(n);
                        if (n>skip) detector.addChunk(pcm+skip,n-skip);
                    }) || fed!=fixtureCount+preroll || maxSampleDelta>1) {
                std::fprintf(stderr,"BOUNDARY_DECODE_FAIL id=%s fixture_count=%u got=%u max_sample_delta=%d\n",
                             qPrintable(id),fixtureCount,fed,maxSampleDelta);
                return std::nullopt;
            }
            wav.close();
            if (!QFile::remove(scratch)) return std::nullopt;
            const auto result=detector.finalise(target,false);
            if (result.map.events.size()!=1) {
                std::fprintf(stderr,"BOUNDARY_PLAN_FAIL id=%s events=%zu\n",qPrintable(id),result.map.events.size());
                return std::nullopt;
            }
            const auto& event=result.map.events.front();
            const Reading reading{from+event.startSeconds, from+event.endSeconds,event.peakDb};
            std::printf("BOUNDARY_PLAN id=%s frames=%u preroll=%u sample_delta=%d start=%.4f end=%.4f peak=%.3f correction=%.3f\n",
                qPrintable(id),fed-preroll,preroll,maxSampleDelta,reading.begin,reading.end,reading.peak,target-reading.peak);
            return reading;
        };
        Reading reference{}, overlap{}, seamFirst{}, seamSecond{};
        auto task=std::async(std::launch::async,[&]() -> int {
            // The earlier run showed the pinned decoder's left/context
            // end excludes one sample. Verify every returned sample against
            // its absolute source index so an offset cannot pass as closure.
            const auto whole=analyse(0,12,576000,QStringLiteral("whole"));
            const auto left=analyse(0,6,287999,QStringLiteral("left"));
            const auto right=analyse(6,6,288000,QStringLiteral("right"));
            const auto context=analyse(5.5,1.5,71999,QStringLiteral("context"));
            const auto firstBatch=analyse(2,5,239999,QStringLiteral("first_batch"));
            // This pinned decoder returned sample 239999 before requested
            // sample 240000. Align this specific fixture by matching every
            // sample, not by assuming real WAV dumps always start on target.
            const auto secondBatch=analyse(5,7,336000,QStringLiteral("second_batch"),1);
            if (!whole || !left || !right || !context || !firstBatch || !secondBatch) return 93;
            seamFirst=*firstBatch;
            seamSecond=*secondBatch;
            const auto correctionGap=whole->peak-left->peak;
            if (std::abs(whole->begin-5.950)>.021 || std::abs(whole->end-6.280)>.021 ||
                std::abs(correctionGap-4.647)>.15 || std::abs(right->peak-whole->peak)>.1 ||
                std::abs(context->peak-whole->peak)>.1 ||
                std::abs(context->begin-whole->begin)>.021 || std::abs(context->end-whole->end)>.021)
                return 94;
            reference=*whole;
            overlap=*context;
            std::printf("BOUNDARY_CONTEXT_DIAGNOSTIC_PASS partition_delta_db=%.3f context_delta_db=%.3f\n",
                correctionGap,whole->peak-context->peak);
            return 0;
        });
        QTimer check;
        check.setInterval(25);
        QObject::connect(&check,&QTimer::timeout,&app,[&] {
            if (task.wait_for(std::chrono::milliseconds{0})==std::future_status::ready)
                app.exit(task.get());
        });
        QTimer scanDeadline;
        scanDeadline.setSingleShot(true);
        QObject::connect(&scanDeadline,&QTimer::timeout,&app,[&] { stop.store(true); app.exit(95); });
        scanDeadline.start(16000);
        check.start();
        const int scanStatus=app.exec();
        scanDeadline.stop();
        check.stop();
        stop.store(true);
        if (task.valid()) task.wait();
        if (scanStatus!=0) return scanStatus;

        struct Ramp {
            qint64 start{}, attack{}, hold{}, end{}, depth{};
            QString wire() const {
                return QStringLiteral("%1/%2/%3/%4/%5").arg(start).arg(attack)
                    .arg(hold).arg(end).arg(depth);
            }
            double gain(double us) const {
                const double share=us<=start || us>=end ? 0.0 :
                    us<attack ? (us-start)/(attack-start) :
                    us<=hold ? 1.0 : (end-us)/(end-hold);
                return 1.0-share*(static_cast<double>(depth)/1e9);
            }
        };
        const auto ramp=[&](const Reading& reading) {
            return Ramp{qRound64((reading.begin-.250)*1e6),qRound64((reading.begin-.020)*1e6),
                        qRound64(reading.end*1e6),qRound64((reading.end+.350)*1e6),
                        qRound64((1.0-std::pow(10.0,(target-reading.peak)/20.0))*1e9)};
        };
        const auto golden=ramp(reference);
        const auto rolling=ramp(overlap);
        const auto row=rolling.wire();
        if (rolling.start>=6000000 || rolling.end<=6000000 || row!=golden.wire()) return 96;
        namespace plan = lightplay::player::duck;
        const auto asEvent=[&](const Reading& r) {
            return plan::Event{qRound64(r.begin*1e6),qRound64(r.end*1e6),ramp(r).depth};
        };
        const std::array event1{asEvent(seamFirst)};
        const std::array event2{asEvent(seamSecond)};
        const std::array openEvent{plan::Event{5950000,6050000,event1.front().depthPpb}};
        const auto provisional=plan::planSealedWindow(
            1360000,3000000,6000000,2000000,6250000,false,openEvent,{});
        const auto hold=plan::planSealedWindow(
            4800000,5800000,6100000,5000000,6400000,false,openEvent,{});
        if (!provisional.publish || provisional.seal!=5700000 || provisional.count!=0 ||
            hold.publish || hold.seal!=5800000) return 102;
        std::printf("BOUNDARY_POLICY_DEFER safe_prefix=%lld held_seal=%lld\n",
            static_cast<long long>(provisional.seal),static_cast<long long>(hold.seal));
        plan::Decision committed{3000000};
        const auto capture=dir.filePath(QStringLiteral("seam.pcm"));
        lightplay::player::MpvPlayer playback;
        playback.setProperty("lightplay-smoke-live-duck",true);
        playback.setProperty("lightplay-smoke-timed-pcm",capture);
        if (!playback.initialise(0)) return 97;
        playback.applyAudioSettings({});
        if (!playback.openFile(source)) return 97;
        const auto generation=playback.testDuckEpoch();
        int publishes=0;
        QTimer poll, drain;
        poll.setInterval(25);
        drain.setInterval(25);
        int drainChecks=0;
        QObject::connect(&poll,&QTimer::timeout,&app,[&] {
            if (publishes==2) return;
            const auto receipt=playback.testDuckReceipt();
            const qint64 oldSeal=publishes==0 ? 3000000 : 6000000;
            const qint64 newSeal=publishes==0 ? 6000000 : 12000000;
            if (!receipt || receipt->nextUs<oldSeal-1700000) return;
            const auto prior=std::span(committed.rows.data(),committed.count);
            const auto planned=plan::planSealedWindow(
                receipt->nextUs,oldSeal,newSeal,publishes==0 ? 2000000 : 5000000,
                publishes==0 ? 6999979 : 12000000,publishes==1,
                publishes==0 ? std::span<const plan::Event>(event1)
                             : std::span<const plan::Event>(event2),prior);
            if (!planned.publish || planned.seal!=newSeal || planned.count!=1) {
                std::fprintf(stderr,"BOUNDARY_POLICY_FAIL seq=%d seal=%lld count=%zu\n",
                             publishes+1,static_cast<long long>(planned.seal),planned.count);
                app.exit(103); return;
            }
            const auto& r=planned.rows[0];
            const auto wire=Ramp{r.begin,r.attack,r.hold,r.end,r.depthPpb}.wire();
            if (publishes==1) {
                auto changed=event2;
                ++changed[0].depthPpb;
                if (plan::planSealedWindow(receipt->nextUs,oldSeal,newSeal,5000000,12000000,
                                           true,changed,prior).publish) {
                    app.exit(104); return;
                }
                std::printf("BOUNDARY_POLICY_REVISED_ROW_REJECTED\n");
            }
            if (wire!=row || receipt->sealUs!=oldSeal || receipt->sequence!=publishes ||
                receipt->nextUs>=oldSeal-500000 ||
                !playback.testPublishDuck(generation,publishes+1,planned.seal,wire)) {
                app.exit(98); return;
            }
            committed=planned;
            ++publishes;
            std::printf("BOUNDARY_PCM_COMMIT seq=%d cursor=%lld seal=%lld row=%s\n",
                publishes,static_cast<long long>(receipt->nextUs),
                static_cast<long long>(newSeal),qPrintable(row));
        });
        QObject::connect(&playback,&lightplay::player::MpvPlayer::playbackFinished,&app,[&] {
            poll.stop();
            drain.start();
        });
        QObject::connect(&drain,&QTimer::timeout,&app,[&] {
            if (++drainChecks<40 && QFileInfo(capture).size()<qint64{frames}*2) return;
            drain.stop();
            QFile f(capture);
            if (publishes!=2 || playback.testDuckEpoch()!=generation || !f.open(QIODevice::ReadOnly) ||
                f.size()!=qint64{frames}*2) {
                std::fprintf(stderr,"BOUNDARY_PCM_LENGTH publishes=%d bytes=%lld\n",
                    publishes,static_cast<long long>(QFileInfo(capture).size()));
                app.exit(99); return;
            }
            int maxError=0, firstPeak=0, secondPeak=0, quietBefore=0, quietAfter=0;
            for (quint32 first=0; first<frames; first+=480) {
                const auto n=std::min<quint32>(480,frames-first);
                const auto raw=f.read(n*2);
                if (raw.size()!=n*2) { app.exit(99); return; }
                for (quint32 i=0; i<n; ++i) {
                    const quint32 offset=first+i;
                    const auto at=offset*1e6/rate;
                    const int actual=qFromLittleEndian<qint16>(raw.constData()+i*2);
                    const int expected=static_cast<int>(std::lround(fixtureSample(offset)*golden.gain(at)));
                    maxError=std::max(maxError,std::abs(actual-expected));
                    if (offset>=285600 && offset<288000) firstPeak=std::max(firstPeak,std::abs(actual));
                    if (offset>=288000 && offset<301440) secondPeak=std::max(secondPeak,std::abs(actual));
                    if (at<golden.start) quietBefore=std::max(quietBefore,std::abs(actual));
                    if (at>golden.end) quietAfter=std::max(quietAfter,std::abs(actual));
                }
            }
            std::printf("BOUNDARY_PCM_MATCH frames=%u max_error=%d left_peak=%d right_peak=%d quiet_pre=%d quiet_post=%d\n",
                frames,maxError,firstPeak,secondPeak,quietBefore,quietAfter);
            app.exit(maxError<=1 && std::abs(firstPeak-2416)<=2 && std::abs(secondPeak-4125)<=2 &&
                     quietBefore==500 && quietAfter==500 ? 0 : 100);
        });
        QTimer::singleShot(21000,&app,[&] { app.exit(101); });
        poll.start();
        return app.exec();
    }

    if (args.size() == 2 && args.at(1) == QStringLiteral("--test-live-duck-rolling-analyzed")) {
        using namespace lightplay::analysis;
        constexpr quint32 rate=48000, frames=rate*20, span=rate*6;
        constexpr double target=-18.0;
        QTemporaryDir dir;
        const auto source=dir.filePath(QStringLiteral("rolling.wav"));
        const auto capture=dir.filePath(QStringLiteral("rolling.pcm"));
        if (!dir.isValid()) return 41;
        {
            QFile f(source);
            if (!f.open(QIODevice::WriteOnly)) return 41;
            QDataStream out(&f);
            out.setByteOrder(QDataStream::LittleEndian);
            out.writeRawData("RIFF",4); out << quint32{36+frames*2};
            out.writeRawData("WAVEfmt ",8);
            out << quint32{16} << quint16{1} << quint16{1} << rate << quint32{rate*2} << quint16{2} << quint16{16};
            out.writeRawData("data",4); out << quint32{frames*2};
            for (quint32 i=0; i<frames; ++i) {
                const double t=static_cast<double>(i)/rate;
                const bool loud=(t>=4.1 && t<5.1)||(t>=10.1 && t<11.1)||(t>=16.1 && t<17.1);
                const auto v=static_cast<qint16>(std::lround((loud ? 14000.0 : 500.0) *
                    std::sin(6.283185307179586*701.0*t)));
                out << v;
            }
            if (!f.flush() || out.status()!=QDataStream::Ok) return 41;
        }
        // Do not let the test-only global post ceiling limit the separate analyser.
        qunsetenv("LIGHTPLAY_TEST_POST_CEILING");
        lightplay::player::MpvPlayer player;
        player.setProperty("lightplay-smoke-live-duck",true);
        player.setProperty("lightplay-smoke-timed-pcm",capture);
        if (!player.initialise(0)) return 42;
        lightplay::player::MpvPlayer::AudioSettings audio;
        audio.ceilingEnabled = true;
        audio.ceilingDb = -12.0;
        player.applyAudioSettings(audio);
        if (!player.openFile(source)) return 42;
        const auto generation=player.testDuckEpoch();
        int published=0;
        quint32 decodedFrames=0;
        EventMapConfig config{};
        config.channels=1;
        using ScanResult = decltype(std::declval<StreamingAnalyser&>().finalise(-18.0,false));
        struct Reply { bool ok{}; quint32 frames{}; ScanResult result; };
        std::atomic<bool> cancelled{false};
        std::future<Reply> work;
        QTimer poll;
        poll.setInterval(25);
        QObject::connect(&poll,&QTimer::timeout,&app,[&] {
            if (published==3) return;
            const auto native=player.testDuckReceipt();
            const std::int64_t startUs=3000000+6000000*published;
            if (!native || native->nextUs < startUs-2500000) return;
            if (native->sealUs!=startUs || native->sequence!=published ||
                native->nextUs>=startUs-500000) {
                std::fprintf(stderr,"Rolling deadline/state missed: %d cursor=%lld seal=%lld\n",published,
                    static_cast<long long>(native->nextUs),static_cast<long long>(native->sealUs));
                app.exit(43); return;
            }
            if (!work.valid()) {
                const auto scratch=dir.filePath(QStringLiteral("scan-%1.wav").arg(published));
                work=std::async(std::launch::async,[&, scratch, startUs] {
                    Reply reply{};
                    const auto available=frames-static_cast<quint32>(startUs/1000000)*rate;
                    const auto want=std::min<quint32>(span,available);
                    if (player.dumpAudioSegmentToWav(source,startUs/1e6,want/double(rate),0,scratch,&cancelled,nullptr,true)) {
                        StreamingAnalyser scan(config);
                        QFile wav(scratch);
                        if (wav.open(QIODevice::ReadOnly) &&
                            lightplay::player::feedScanWav(wav,1,want,cancelled,
                                [&](const float* pcm,std::size_t framesRead) {
                                    reply.frames+=static_cast<quint32>(framesRead);
                                    scan.addChunk(pcm,framesRead);
                                }) && reply.frames==want) {
                            reply.result=scan.finalise(target,false);
                            reply.ok=true;
                        }
                    }
                    if (QFile::exists(scratch) && !QFile::remove(scratch)) reply.ok=false;
                    return reply;
                });
                return;
            }
            if (work.wait_for(std::chrono::milliseconds(0))!=std::future_status::ready ||
                native->nextUs<startUs-1700000) return;
            const auto reply=work.get();
            if (!reply.ok) {
                std::fprintf(stderr,"Bounded decoder failed: slice=%d frames=%u\n",published,reply.frames);
                app.exit(44); return;
            }
            decodedFrames+=reply.frames;
            const auto& result=reply.result;
            if (result.map.events.size()!=1) {
                std::fprintf(stderr,"Rolling slice %d returned %zu events\n",published,result.map.events.size());
                app.exit(44); return;
            }
            const auto& e=result.map.events.front();
            const auto g=std::pow(10.0,std::min(0.0,target-e.peakDb)/20.0);
            std::printf("BOUNDED_DUCK_SCAN frames=%u peakDb=%.3f start=%.4f end=%.4f\n",reply.frames,e.peakDb,e.startSeconds,e.endSeconds);
            if (std::abs(e.peakDb-20*std::log10(14000.0/32768.0))>0.1 ||
                e.startSeconds<0.95 || e.startSeconds>1.23 || e.endSeconds<1.95 ||
                e.endSeconds>2.23 || std::abs(14000*g-4125)>125) {
                app.exit(45); return;
            }
            const auto rows=QStringLiteral("%1/%2/%3/%4/%5")
                .arg(startUs+qRound64((e.startSeconds-.250)*1e6))
                .arg(startUs+qRound64((e.startSeconds-.020)*1e6))
                .arg(startUs+qRound64(e.endSeconds*1e6))
                .arg(startUs+qRound64((e.endSeconds+.350)*1e6))
                .arg(qRound64((1-g)*1e9));
            if (!player.testPublishDuck(generation,published+1,startUs+6000000,rows)) {
                app.exit(46); return;
            }
            ++published;
            std::printf("ROLLING_ANALYZED_UPDATE seq=%d cursor=%lld prior_seal=%lld event=%.3f..%.3f\n",
                published,static_cast<long long>(native->nextUs), static_cast<long long>(startUs),
                startUs/1e6+e.startSeconds,startUs/1e6+e.endSeconds);
        });
        QTimer drainPoll;
        drainPoll.setInterval(25);
        int drainChecks=0;
        QObject::connect(&player,&lightplay::player::MpvPlayer::playbackFinished,&app,[&] {
            poll.stop();
            drainPoll.start();
        });
        QObject::connect(&drainPoll,&QTimer::timeout,&app,[&] {
            // The playback-finished event can precede the timed sink's final writes.
            // Allow those writes, but still require exactly the expected byte count.
            if (++drainChecks < 40 && QFileInfo(capture).size() < static_cast<qint64>(frames)*2) return;
            drainPoll.stop();
            QFile f(capture);
            if (published!=3 || player.testDuckEpoch()!=generation || !f.open(QIODevice::ReadOnly)) {
                app.exit(47); return;
            }
            const auto raw=f.readAll();
            if (raw.size()!=static_cast<qsizetype>(frames)*2) {
                std::fprintf(stderr,"Rolling PCM length %lld != %lld\n",
                    static_cast<long long>(raw.size()),static_cast<long long>(frames)*2);
                app.exit(48); return;
            }
            auto peak=[&](double a,double b) {
                int p=0;
                for (int i=static_cast<int>(a*rate); i<static_cast<int>(b*rate); ++i) {
                    const int u=static_cast<unsigned char>(raw.at(i*2))+
                        256*static_cast<unsigned char>(raw.at(i*2+1));
                    p=std::max(p,std::abs(u>=32768 ? u-65536:u));
                }
                return p;
            };
            const int maximum=peak(0,20);
            if (maximum>8232) { app.exit(49); return; }
            for (int j=0;j<3;++j) {
                const double t=4.1+6*j;
                const int onset=peak(t,t+.02), sustained=peak(t+.1,t+.7), quiet=peak(t+2,t+2.4);
                std::printf("ROLLING_ANALYZED_PCM segment=%d onset=%d sustained=%d quiet=%d\n",j+1,onset,sustained,quiet);
                if (std::abs(onset-4125)>125 || std::abs(sustained-4125)>125 || std::abs(quiet-500)>2) {
                    app.exit(50); return;
                }
            }
            std::printf("MPV_APP_DUCK_ROLLING_ANALYZED_PASS updates=%d frames=%u peak=%d decoded_frames=%u\n",published,frames,maximum,decodedFrames);
            app.exit(0);
        });
        QTimer::singleShot(30000,&app,[&] { app.exit(51); });
        poll.start();
        const int status=app.exec();
        // If a scan is active on error/deadline, ask it to stop and join it
        // before destroying the player, test files or cancellation flag.
        cancelled.store(true);
        if (work.valid()) work.wait();
        return status;
    }

    if (args.size() == 2 && (args.at(1) == QStringLiteral("--test-live-duck-hold") ||
                             args.at(1) == QStringLiteral("--test-live-duck-rearm") ||
                             args.at(1) == QStringLiteral("--test-live-duck-pcm") ||
                             args.at(1) == QStringLiteral("--test-live-duck-cancel-pending") ||
                             args.at(1) == QStringLiteral("--test-live-duck-analyzed"))) {
        const bool analyzed = args.at(1) == QStringLiteral("--test-live-duck-analyzed");
        const bool cancelPending = args.at(1) == QStringLiteral("--test-live-duck-cancel-pending");
        const bool pcm = analyzed || cancelPending || args.at(1) == QStringLiteral("--test-live-duck-pcm");
        const bool rearm = pcm || args.at(1) == QStringLiteral("--test-live-duck-rearm");
        QTemporaryDir dir;
        const auto input = dir.filePath(QStringLiteral("hold-input.wav"));
        const auto capture = dir.filePath(QStringLiteral("seek-output.pcm"));
        if (!dir.isValid()) return 21;
        QString rearmRows;
        double expectedPeak = 7000.0;
        if (pcm) {
            QFile file(input);
            if (!file.open(QIODevice::WriteOnly)) return 21;
            QDataStream out(&file);
            out.setByteOrder(QDataStream::LittleEndian);
            constexpr quint32 rate = 48000, frames = rate * 6;
            out.writeRawData("RIFF",4); out << quint32{36+frames*2};
            out.writeRawData("WAVEfmt ",8);
            out << quint32{16} << quint16{1} << quint16{1} << rate << quint32{rate*2} << quint16{2} << quint16{16};
            out.writeRawData("data",4); out << quint32{frames*2};
            std::vector<float> mono;
            if (analyzed) mono.reserve(frames);
            for (quint32 i = 0; i < frames; ++i) {
                const double t = static_cast<double>(i) / rate;
                const double amp = analyzed && (t < 0.40 || t > 1.85) ? 500.0 : 14000.0;
                const auto value = static_cast<qint16>(std::lround(amp * std::sin(6.283185307179586 * 701.0 * t)));
                out << value;
                if (analyzed) mono.push_back(value / 32768.0F);
            }
            if (analyzed) {
                using namespace lightplay::analysis;
                constexpr double target = -18.0;
                EventMapConfig monoConfig{};
                monoConfig.channels=1;
                StreamingAnalyser scanner(monoConfig);
                for (quint32 j = 0; j < frames; j += 480)
                    scanner.addChunk(mono.data()+j, 480);
                const auto result = scanner.finalise(target, false);
                if (result.map.events.size() != 1) {
                    std::fprintf(stderr,"Analyzer returned %zu events\n", result.map.events.size());
                    return 36;
                }
                const auto& e = result.map.events.front();
                const auto g = std::pow(10.0,std::min(0.0,target-e.peakDb)/20.0);
                expectedPeak = g*14000.0;
                if (e.startSeconds < 0.25 || e.startSeconds > 0.55 ||
                    e.endSeconds < 1.65 || e.endSeconds > 2.1 ||
                    expectedPeak < 3500 || expectedPeak > 5000) return 37;
                rearmRows = QStringLiteral("%1/%2/%3/%4/%5")
                    .arg(qRound64(std::max(0.0,e.startSeconds-.250)*1e6))
                    .arg(qRound64((e.startSeconds-.020)*1e6))
                    .arg(qRound64(e.endSeconds*1e6)).arg(qRound64((e.endSeconds+.350)*1e6))
                    .arg(qRound64((1-g)*1e9));
                std::printf("ANALYZED_REARM_PLAN start=%.4f end=%.4f expected_peak=%.2f\n",
                            e.startSeconds,e.endSeconds,expectedPeak);
            }
            if (!file.flush() || out.status() != QDataStream::Ok) return 21;
        } else if (!writeFixture(input, true, true)) return 21;
        lightplay::player::MpvPlayer player;
        player.setProperty("lightplay-smoke-live-duck", true);
        player.setProperty("lightplay-smoke-duck-debug", rearm);
        if (pcm) player.setProperty("lightplay-smoke-timed-pcm", capture);
        QString error;
        if (!player.initialise(0, &error)) {
            std::fprintf(stderr, "%s\n", qPrintable(error));
            return 22;
        }
        player.applyAudioSettings({});
        if (!player.openFile(input)) return 23;
        const auto epoch = player.testDuckEpoch();
        QTimer poll;
        quint64 rearmEpoch = 0;
        qint64 heldAtBytes = 0, resumedAtBytes = 0;
        bool resumed = false;
        poll.setInterval(25);
        QObject::connect(&poll, &QTimer::timeout, &app, [&] {
            if (resumed) {
                if (player.positionSeconds() < 1.35) return;
                poll.stop();
                player.stop();
                QFile f(capture);
                if (!f.open(QIODevice::ReadOnly)) { app.exit(31); return; }
                const auto raw = f.readAll();
                if (raw.size()%2 != 0 || heldAtBytes < 48000 ||
                    resumedAtBytes <= heldAtBytes || raw.size()-resumedAtBytes < 30000) {
                    std::fprintf(stderr,"Short PCM spans: hold=%lld resume=%lld end=%lld\n",
                        static_cast<long long>(heldAtBytes),static_cast<long long>(resumedAtBytes),static_cast<long long>(raw.size()));
                    app.exit(32); return;
                }
                int totalPeak=0, beforePeak=0, afterPeak=0, zeros=0, longest=0;
                for (qsizetype i=0; i+1<raw.size(); i+=2) {
                    const int u = static_cast<unsigned char>(raw.at(i)) +
                         256*static_cast<unsigned char>(raw.at(i+1));
                    const int peak = std::abs(u >= 32768 ? u-65536 : u);
                    totalPeak = std::max(totalPeak,peak);
                    if (i >= 16000 && i < heldAtBytes-8000) beforePeak=std::max(beforePeak,peak);
                    if (i >= resumedAtBytes+24000) afterPeak=std::max(afterPeak,peak);
                    if (i >= heldAtBytes && i < resumedAtBytes) {
                        zeros = peak <= 1 ? zeros+1 : 0;
                        longest=std::max(longest,zeros);
                    }
                }
                std::printf("DUCK_PCM_MEASURE total=%d before=%d after=%d mute_frames=%d\n",totalPeak,beforePeak,afterPeak,longest);
                if (totalPeak > 8232 || beforePeak < 7350 || std::abs(afterPeak-expectedPeak) > (analyzed ? 125.0 : 100.0) || longest < 128 || player.testTryDuckResume(rearmEpoch)) {
                    app.exit(33); return;
                }
                std::puts(analyzed ? "MPV_APP_DUCK_ANALYZED_PASS" : "MPV_APP_DUCK_PCM_PASS");
                app.exit(0);
                return;
            }
            if (rearmEpoch != 0) {
                const qint64 written = pcm ? QFileInfo(capture).size() : 0;
                if (!player.testTryDuckResume(rearmEpoch)) return;
                poll.stop();
                if (player.isPaused() || player.isMuted() ||
                    player.testPublishDuck(epoch, 2, 9000000, QStringLiteral("-"))) {
                    app.exit(28);
                    return;
                }
                if (pcm) {
                    resumedAtBytes = written;
                    resumed = true;
                    poll.start();
                    return;
                }
                player.stop();
                if (player.testTryDuckResume(rearmEpoch)) {
                    app.exit(29);
                    return;
                }
                std::puts("MPV_APP_DUCK_REARM_PASS backward_seek=1 new_graph=1 native_receipt=1 old_epoch_rejected=1 stop_retires=1");
                app.exit(0);
                return;
            }
            if (rearm && player.positionSeconds() < 0.90) return;
            const auto initial = player.testDuckReceipt();
            if (!initial || initial->nextUs == 0) return;
            poll.stop();
            if (initial->sequence != 0 || initial->sealUs != 3000000 ||
                !player.testPublishDuck(epoch, 1, 8000000,
                                        QStringLiteral("3100000/3400000/3700000/4000000/500000000"))) {
                std::fprintf(stderr, "Native publication failed before hold\n");
                app.exit(24);
                return;
            }
            player.seekSeconds(0.50);
            if (pcm) heldAtBytes = QFileInfo(capture).size();
            if (player.testDuckEpoch() == epoch || !player.isPaused() || !player.isMuted() ||
                player.testPublishDuck(epoch, 2, 9000000, QStringLiteral("-"))) {
                app.exit(25);
                return;
            }
            player.play();
            player.togglePause();
            player.setMuted(false);
            if (!player.isPaused() || !player.isMuted()) {
                app.exit(26);
                return;
            }
            if (rearm) {
                rearmEpoch = player.testDuckEpoch();
                if (player.testTryDuckResume(rearmEpoch) ||
                    !player.testRequestDuckRearm(rearmEpoch, 0.5, rearmRows)) app.exit(30);
                else if (cancelPending) {
                    // No application event-poll can run between the seek request
                    // and cancellation, so no new generation has been acknowledged.
                    player.stop();
                    player.play();
                    player.togglePause();
                    player.setMuted(false);
                    if (player.testDuckEpoch() == rearmEpoch || !player.isPaused() ||
                        !player.isMuted() || player.testTryDuckResume(rearmEpoch) ||
                        player.testPublishDuck(rearmEpoch,1,9000000,QStringLiteral("-")) ||
                        player.openFile(input) || heldAtBytes < 48000) {
                        app.exit(34);
                        return;
                    }
                    QTimer::singleShot(300, &app, [&] {
                        const auto settledBytes = QFileInfo(capture).size();
                        QTimer::singleShot(450, &app, [&,settledBytes] {
                            if (settledBytes < heldAtBytes || QFileInfo(capture).size() != settledBytes ||
                                !player.isPaused() || !player.isMuted() || player.testDuckReceipt() ||
                                player.testTryDuckResume(rearmEpoch)) {
                                app.exit(35);
                                return;
                            }
                            std::printf("MPV_APP_DUCK_CANCEL_PENDING_PASS active_pcm_before=%lld stable_pcm_after=%lld stale_epoch_blocked=1\n",
                                static_cast<long long>(heldAtBytes), static_cast<long long>(settledBytes));
                            app.exit(0);
                        });
                    });
                } else poll.start();
                return;
            }
            player.stop();
            std::puts("MPV_APP_DUCK_HOLD_PASS native_readback=1 publication=1 seek_held=1 stale_rejected=1 reactivation_blocked=1");
            app.exit(0);
        });
        QTimer::singleShot(6000, &app, [&] {
            std::fprintf(stderr, "Rearm test timeout: epoch=%llu rearm_epoch=%llu pos=%.3f paused=%d muted=%d\n",
                static_cast<unsigned long long>(player.testDuckEpoch()),
                static_cast<unsigned long long>(rearmEpoch), player.positionSeconds(),
                player.isPaused() ? 1 : 0, player.isMuted() ? 1 : 0);
            app.exit(27);
        });
        poll.start();
        return app.exec();
    }

    if (args.size() == 4 && args.at(1) == QStringLiteral("--capture-duck-startup")) {
        const auto mode = args.at(2);
        if ((mode != QStringLiteral("off") && mode != QStringLiteral("whole") &&
             mode != QStringLiteral("ahead") && mode != QStringLiteral("whole-late") &&
             mode != QStringLiteral("window") && mode != QStringLiteral("seek-off") &&
             mode != QStringLiteral("seek-count") && mode != QStringLiteral("seek-pts") &&
             mode != QStringLiteral("back-off") && mode != QStringLiteral("back-count") &&
             mode != QStringLiteral("back-pts") && mode != QStringLiteral("det-off-a") &&
             mode != QStringLiteral("det-pts-a") && mode != QStringLiteral("det-off-b") &&
             mode != QStringLiteral("det-pts-b") && mode != QStringLiteral("seek-native") &&
             mode != QStringLiteral("back-native") && mode != QStringLiteral("multi-off") &&
             mode != QStringLiteral("multi-pts") && mode != QStringLiteral("table-off") &&
             mode != QStringLiteral("table-pts")) || args.at(3).isEmpty() ||
            !qgetenv("LIGHTPLAY_TEST_POST_CEILING").isEmpty())
            return 1;
        return captureDuckStartup(app, mode, args.at(3));
    }
    if (args.size() == 5 && args.at(1) == QStringLiteral("--capture-live-eq")) {
        const auto mode = args.at(2);
        if ((mode != QStringLiteral("on") && mode != QStringLiteral("off") && mode != QStringLiteral("live") &&
             mode != QStringLiteral("live-gain") && mode != QStringLiteral("on-100")) ||
            args.at(3).isEmpty() || args.at(4).isEmpty() || qgetenv("LIGHTPLAY_TEST_POST_CEILING") != "30")
            return 1;
        return captureLiveEq(app, mode, args.at(3), args.at(4));
    }
    if (args.size() == 4 && (args.at(1) == QStringLiteral("--capture-ceiling-track-switch") ||
                             args.at(1) == QStringLiteral("--capture-ceiling-track-baseline") ||
                             args.at(1) == QStringLiteral("--capture-ceiling-track-guarded"))) {
        if (args.at(2).isEmpty() || args.at(3).isEmpty() ||
            qgetenv("LIGHTPLAY_TEST_POST_CEILING") != "30")
            return 1;
        return captureTrackSwitch(app, args.at(2), args.at(3),
                                  args.at(1) != QStringLiteral("--capture-ceiling-track-baseline"),
                                  args.at(1) == QStringLiteral("--capture-ceiling-track-guarded"));
    }
    if (args.size() == 4 && args.at(1) == QStringLiteral("--capture-ceiling-transition")) {
        const auto mode = args.at(2);
        if ((mode != QStringLiteral("mute") && mode != QStringLiteral("seek")) ||
            args.at(3).isEmpty() || qgetenv("LIGHTPLAY_TEST_POST_CEILING") != "30")
            return 1;
        return captureTransitions(app, mode, args.at(3));
    }
#ifdef Q_OS_WIN
    if ((args.size() == 6 || args.size() == 7) && args.at(1) == QStringLiteral("--benchmark-duck")) {
        bool valid = false;
        const auto rate = args.at(4).toUInt(&valid);
        const auto mode = args.at(5);
        const bool dense = args.size() == 7 && args.at(6) == QStringLiteral("dense");
        if ((args.size() == 7 && !dense) || !valid || (rate != 48000U && rate != 96000U) || args.at(2).isEmpty() ||
            args.at(3).isEmpty() || (mode != QStringLiteral("off") && mode != QStringLiteral("window") && mode != QStringLiteral("gated") && mode != QStringLiteral("native")))
            return 1;
        return measureOutput(app, -30.0, 100.0, false, args.at(3), rate,
                             QStringLiteral("benchmark"), args.at(2), 0U,
                             mode == QStringLiteral("off") ? 1 : mode == QStringLiteral("window") ? 2 : mode == QStringLiteral("gated") ? 3 : 4, dense);
    }
    if (args.size() == 5 && args.at(1) == QStringLiteral("--benchmark-ceiling")) {
        bool validRate = false;
        const auto rate = args.at(4).toUInt(&validRate);
        if (!validRate || (rate != 48000U && rate != 96000U) ||
            args.at(2).isEmpty() || args.at(3).isEmpty())
            return 1;
        return measureOutput(app, -30.0, 100.0, false, args.at(3), rate,
                             QStringLiteral("benchmark"), args.at(2));
    }
#endif
    if ((args.size() == 6 || args.size() == 8 || args.size() == 9) &&
        args.at(1) == QStringLiteral("--capture-true-peak")) {
        bool valid = false;
        const double db = args.at(2).toDouble(&valid);
        if (!valid || (db != -30.0 && db != -12.0) ||
            (args.at(3) != QStringLiteral("100") && args.at(3) != QStringLiteral("130")) ||
            (args.at(4) != QStringLiteral("fixed") && args.at(4) != QStringLiteral("live")) ||
            args.at(5).isEmpty())
            return 1;
        const auto volume = args.at(3).toDouble();
        const bool live = args.at(4) == QStringLiteral("live");
        if (live && volume != 130.0)
            return 1;
        if (args.size() == 6)
            return measureOutput(app, db, volume, live, args.at(5));
        bool validRate = false;
        const auto rate = args.at(6).toUInt(&validRate);
        const auto fixture = args.at(7);
        if (!validRate || (rate != 44100U && rate != 48000U && rate != 96000U) ||
            (fixture != QStringLiteral("quarter") && fixture != QStringLiteral("mixed") &&
             fixture != QStringLiteral("transient")))
            return 1;
        if (args.size() == 8)
            return measureOutput(app, db, volume, live, args.at(5), rate, fixture);
        const auto sinkRate = args.at(8).toUInt(&validRate);
        if (!validRate || (sinkRate != 44100U && sinkRate != 48000U && sinkRate != 96000U))
            return 1;
        return measureOutput(app, db, volume, live, args.at(5), rate, fixture, {}, sinkRate);
    }
    if ((app.arguments().size() == 3 || app.arguments().size() == 4) &&
        app.arguments().at(1) == QStringLiteral("--measure-ceiling")) {
        bool valid = false;
        const double db = app.arguments().at(2).toDouble(&valid);
        bool validVolume = true;
        const double volume = app.arguments().size() == 4
            ? app.arguments().at(3).toDouble(&validVolume) : 100.0;
        if (!valid || !validVolume || db < -30.0 || db > -3.0 ||
            (volume != 100.0 && volume != 130.0))
            return 1;
        const int fixedResult = measureOutput(app, db, volume);
        if (fixedResult != 0 || volume != 130.0)
            return fixedResult;
        return measureOutput(app, db, volume, true);
    }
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
