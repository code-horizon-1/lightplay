#include "player/mpv_player.hpp"

#include "lightplay/audio/lavfi_ceiling.hpp"
#include "lightplay/extras/extras.hpp"
#include "lightplay/resource/budgets.hpp"
#include "lightplay/security/security.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLibrary>
#include <QStandardPaths>
#include <QStringList>
#ifdef LIGHTPLAY_HEADLESS_SMOKE
#include <QVariant>
#include <QtCore/qtenvironmentvariables.h>
#endif
#include <algorithm>
#ifdef LIGHTPLAY_HEADLESS_SMOKE
#include <charconv>
#include <cstdio>
#endif
#include <cmath>

// Minimal libmpv client-API declarations (function signatures only; the
// mpv client API is ISC-licensed and this is our own declaration of the
// stable C ABI, resolved at runtime from the dynamically loaded DLL).
struct mpv_handle;
struct MpvEvent {
    int eventId;
    int error;
    unsigned long long replyUserdata;
    void* data;
};
// mpv_event_end_file: reason 0 = EOF, 2 = stop, 3 = quit, 4 = error,
// 5 = redirect (loadfile replaced the file). Only EOF means "finished"
// for playlist auto-advance; treating stop/redirect as finished would
// skip tracks whenever the user opens another file.
struct MpvEventEndFile {
    int reason;
    int error;
};

namespace {
using MpvCreateFn = mpv_handle* (*)();
using MpvInitializeFn = int (*)(mpv_handle*);
using MpvTerminateDestroyFn = void (*)(mpv_handle*);
using MpvSetOptionStringFn = int (*)(mpv_handle*, const char*, const char*);
using MpvSetPropertyStringFn = int (*)(mpv_handle*, const char*, const char*);
using MpvGetPropertyFn = int (*)(mpv_handle*, const char*, int, void*);
using MpvCommandFn = int (*)(mpv_handle*, const char**);
#ifdef LIGHTPLAY_HEADLESS_SMOKE
struct MpvCommandNode {
    union { char* string; int flag; std::int64_t integer; double number; void* ptr; } value;
    int format;
};
using MpvCommandRetFn = int (*)(mpv_handle*, const char**, MpvCommandNode*);
using MpvFreeNodeFn = void (*)(MpvCommandNode*);
MpvCommandRetFn fnCommandRet = nullptr;
MpvFreeNodeFn fnFreeNode = nullptr;
#endif
using MpvWaitEventFn = MpvEvent* (*)(mpv_handle*, double);
using MpvErrorStringFn = const char* (*)(int);
using MpvGetPropertyStringFn = char* (*)(mpv_handle*, const char*);
using MpvFreeFn = void (*)(void*);

constexpr int kMpvFormatDouble = 5;
constexpr int kMpvFormatFlag = 3;
constexpr int kMpvFormatInt64 = 4;
constexpr int kMpvEventEndFile = 7;
constexpr int kMpvEventFileLoaded = 8;

MpvCreateFn fnCreate = nullptr;
MpvInitializeFn fnInitialize = nullptr;
MpvTerminateDestroyFn fnTerminateDestroy = nullptr;
MpvSetOptionStringFn fnSetOptionString = nullptr;
MpvSetPropertyStringFn fnSetPropertyString = nullptr;
MpvGetPropertyFn fnGetProperty = nullptr;
MpvCommandFn fnCommand = nullptr;
MpvWaitEventFn fnWaitEvent = nullptr;
MpvErrorStringFn fnErrorString = nullptr;
MpvGetPropertyStringFn fnGetPropertyString = nullptr;
MpvFreeFn fnFree = nullptr;

template <typename Fn>
bool resolve(QLibrary& library, const char* name, Fn& out) {
    out = reinterpret_cast<Fn>(library.resolve(name));
    return out != nullptr;
}
} // namespace

namespace lightplay::player {

MpvPlayer::MpvPlayer(QObject* parent) : QObject(parent) {
    pollTimer_.setInterval(resource::kPollPausedMs);
    connect(&pollTimer_, &QTimer::timeout, this, &MpvPlayer::pollEvents);
}

MpvPlayer::~MpvPlayer() {
    pollTimer_.stop();
    if (handle_ != nullptr && fnTerminateDestroy != nullptr) {
        fnTerminateDestroy(handle_);
        handle_ = nullptr;
    }
    delete library_;
}

bool MpvPlayer::initialise(qint64 wid, QString* errorOut) {
    if (handle_ != nullptr) {
        return true;
    }
#ifdef LIGHTPLAY_WITH_LIBMPV
    library_ = new QLibrary(this);
    // DLL search-order hijacking defence: load ONLY the libmpv beside
    // the executable by absolute path, never a bare name that Windows
    // would resolve through cwd/PATH (a planted libmpv-2.dll next to
    // a downloaded video must never execute).
#ifdef Q_OS_WIN
    library_->setFileName(QDir(QCoreApplication::applicationDirPath())
                              .filePath(QStringLiteral("libmpv-2.dll")));
#else
    library_->setFileName(QDir(QCoreApplication::applicationDirPath())
                              .filePath(QStringLiteral("libmpv.so")));
    if (!QFileInfo::exists(library_->fileName())) {
        library_->setFileName(QStringLiteral("mpv"));  // dev fallback
    }
#endif
    if (!library_->load()) {
        if (errorOut != nullptr) {
            *errorOut = tr("libmpv could not be loaded: %1").arg(library_->errorString());
        }
        return false;
    }
    const bool resolved = resolve(*library_, "mpv_create", fnCreate) &&
                          resolve(*library_, "mpv_initialize", fnInitialize) &&
                          resolve(*library_, "mpv_terminate_destroy", fnTerminateDestroy) &&
                          resolve(*library_, "mpv_set_option_string", fnSetOptionString) &&
                          resolve(*library_, "mpv_set_property_string", fnSetPropertyString) &&
                          resolve(*library_, "mpv_get_property", fnGetProperty) &&
                          resolve(*library_, "mpv_command", fnCommand) &&
                          resolve(*library_, "mpv_wait_event", fnWaitEvent) &&
                          resolve(*library_, "mpv_error_string", fnErrorString) &&
                          resolve(*library_, "mpv_get_property_string",
                                  fnGetPropertyString) &&
                          resolve(*library_, "mpv_free", fnFree);
    if (!resolved) {
        if (errorOut != nullptr) {
            *errorOut = tr("libmpv is missing required client API symbols.");
        }
        return false;
    }

#ifdef LIGHTPLAY_HEADLESS_SMOKE
    if (property("lightplay-smoke-live-duck").toBool() &&
        (!resolve(*library_, "mpv_command_ret", fnCommandRet) ||
         !resolve(*library_, "mpv_free_node_contents", fnFreeNode))) {
        if (errorOut != nullptr)
            *errorOut = QStringLiteral("Missing experimental audio readback API.");
        return false;
    }
#endif
    handle_ = fnCreate();
    if (handle_ == nullptr) {
        if (errorOut != nullptr) {
            *errorOut = tr("mpv_create failed.");
        }
        return false;
    }

    // Hardware decode first (Skylake: H.264/HEVC-8 via D3D11VA), fast
    // profile, no on-screen controller (we draw our own chrome), no
    // default key bindings (the app owns the keyboard).
#ifdef LIGHTPLAY_HEADLESS_SMOKE
    Q_UNUSED(wid);
    setOption("terminal", "yes");  // CTest captures diagnostic output.
    setOption("msg-level", property("lightplay-smoke-duck-debug").toBool() ? "all=v" : "all=warn");
    // Only the test binary can direct playback into a temporary PCM file.
    const auto capturePath = property("lightplay-smoke-pcm-path").toString().toUtf8();
    const auto requestedRate = property("lightplay-smoke-pcm-rate").toUInt();
    const auto captureRate = QByteArray::number(requestedRate == 0U ? 48000U : requestedRate);
    const bool captureStereo = property("lightplay-smoke-pcm-stereo").toBool();
    const bool audioOutputReady = capturePath.isEmpty()
        ? setOption("ao", "null")
        : (setOption("ao", "pcm") &&
           setOption("ao-pcm-file", capturePath.constData()) &&
           setOption("ao-pcm-waveheader", "yes") &&
           setOption("ao-pcm-append", "no") &&
           setOption("audio-format", "s16") &&
           setOption("audio-samplerate", captureRate.constData()) &&
           setOption("audio-channels", captureStereo ? "stereo" : "mono"));
    const auto timedCapture = property("lightplay-smoke-timed-pcm").toString().toUtf8();
    const bool timedOutputReady = timedCapture.isEmpty() ||
        (capturePath.isEmpty() && setOption("ao-null-format", "s16") &&
         setOption("audio-samplerate", "48000") && setOption("audio-channels", "mono") &&
         setOption("ao-null-lightplay-test-capture", timedCapture.constData()));
    if (!setOption("vo", "null") || !audioOutputReady || !timedOutputReady ||
        !setOption("hwdec", "no")) {
        if (errorOut != nullptr) {
            *errorOut = QStringLiteral("Could not configure headless test outputs.");
        }
        fnTerminateDestroy(handle_);
        handle_ = nullptr;
        return false;
    }
#else
    setOption("wid", QString::number(wid).toUtf8().constData());
    setOption("hwdec", "d3d11va,d3d11va-copy,no");  // explicit fallback chain
    setOption("vo", "gpu-next");
#ifdef Q_OS_WIN
    setOption("gpu-api", "d3d11");  // HDR-stable path (mpv #13899, 2024-04-16)
#endif
#endif  // LIGHTPLAY_HEADLESS_SMOKE
    // Bluetooth headset safety (2026-12-11): follow Windows default in
    // WASAPI shared mode, never exclusive by default (freeze/format
    // rejection, mpv #11600 2023-04-16), never open a microphone.
    setOption("audio-device", "auto");
    setOption("audio-exclusive", "no");
    // Network drop: reconnect with bounded delay instead of silent EOF.
    setOption("network-timeout", "10");
    setOption("stream-lavf-o",
              "reconnect=1,reconnect_streamed=1,reconnect_delay_max=5");
    setOption("cache-pause", "yes");
    setOption("cache-pause-wait", "2");
    setOption("profile", "fast");
    setOption("osc", "no");
    setOption("config", "no");  // no mpv.conf/script injection surface
    setOption("input-default-bindings", "no");
    setOption("input-vo-keyboard", "no");
#ifdef LIGHTPLAY_HEADLESS_SMOKE
    // A capture must reach EOF and close its WAV instead of pausing at the end.
    setOption("keep-open", capturePath.isEmpty() && timedCapture.isEmpty() ? "yes" : "no");
#else
    setOption("keep-open", "yes");
#endif
    setOption("sub-auto", "no");  // subtitles optional/off by default
    setOption("ytdl", "no");  // enabled ONLY with verified yt-dlp path
    // (bare ytdl=yes would run any yt-dlp found on PATH/cwd)
    // Bandwidth + RAM budget (user rule 2026-12-11): pull only the chosen
    // quality, bounded buffers, no background/prefetch downloads. mpv
    // defaults are demuxer-max-bytes=150MiB + back=75MiB of RAM cache;
    // ours caps total stream cache at 40MiB and look-ahead at 20 s, so
    // abandoning/seeking wastes at most ~20 s of the chosen stream.
    setOption("cache", "yes");
    setOption("cache-secs", "15");
    setOption("demuxer-max-bytes", "24MiB");
    setOption("demuxer-max-back-bytes", "6MiB");
    setOption("demuxer-readahead-secs", "5");
    setOption("cache-on-disk", "no");
    setOption("prefetch-playlist", "no");
    // Cap web quality at 1080p H.264 (hardware-decodable on the target
    // 6th-gen Intel; higher would burn CPU and bandwidth for nothing).
    setOption("ytdl-format",
              "bestvideo[height<=?1080][vcodec^=avc1]+bestaudio/"
              "best[height<=?1080]/best");
    setOption("audio-pitch-correction", "yes");  // rate change keeps pitch
    setOption("screenshot-format", "png");
    setOption("sub-visibility", "no");  // subtitles off until user enables

    if (fnInitialize(handle_) < 0) {
        if (errorOut != nullptr) {
            *errorOut = tr("mpv_initialize failed.");
        }
        fnTerminateDestroy(handle_);
        handle_ = nullptr;
        return false;
    }
    applyAudioSettings(audioSettings_);
    pollTimer_.start();
    return true;
#else
    Q_UNUSED(wid);
    if (errorOut != nullptr) {
        *errorOut = tr("This build was compiled without libmpv support.");
    }
    return false;
#endif
}

bool MpvPlayer::setOption(const char* name, const char* value) {
    return handle_ != nullptr && fnSetOptionString(handle_, name, value) >= 0;
}

bool MpvPlayer::setPropertyString(const char* name, const QString& value) {
    return handle_ != nullptr &&
           fnSetPropertyString(handle_, name, value.toUtf8().constData()) >= 0;
}

bool MpvPlayer::setPropertyDouble(const char* name, double value) {
    return setPropertyString(name, QString::number(value, 'f', 4));
}

bool MpvPlayer::command(const char* args[]) {
    return handle_ != nullptr && fnCommand(handle_, args) >= 0;
}

bool MpvPlayer::openFile(const QString& pathOrUrl) {
#ifdef LIGHTPLAY_HEADLESS_SMOKE
    if (testDuckHeld_) return false; // No fresh-graph barrier in this increment.
#endif
    if (!security::isSafeMediaTarget(pathOrUrl.toStdString())) {
        emit errorOccurred(tr("Could not open: %1").arg(pathOrUrl));
        return false;  // scheme/option injection rejected
    }
    if (handle_ == nullptr) {
        emit errorOccurred(tr("Player is not initialised."));
        return false;
    }
    const QByteArray utf8 = pathOrUrl.toUtf8();
    const char* args[] = {"loadfile", utf8.constData(), nullptr};
    // A gain envelope belongs to the previous file, not the new one.
    if (ridingGainDb_ != 0.0) {
        if (!setRidingGainDb(0.0)) {
            applyAudioSettings(audioSettings_);
        }
    }
#ifdef LIGHTPLAY_HEADLESS_SMOKE
    // Experiment only: install the initial envelope before loadfile can
    // decode any PCM. Normal opens still clear the previous file's gain.
    const auto initialDuck = property("lightplay-smoke-initial-duck-db");
    if (initialDuck.isValid()) {
        const double gain = initialDuck.toDouble();
        if (std::isfinite(gain) && gain >= -30.0 && gain <= 0.0) {
            ridingGainDb_ = gain;
            applyAudioSettings(audioSettings_);
        }
    }
#endif
    const bool ok = command(args);
    if (!ok) {
        emit errorOccurred(tr("Could not open: %1").arg(pathOrUrl));
    }
    return ok;
}

void MpvPlayer::play() {
#ifdef LIGHTPLAY_HEADLESS_SMOKE
    if (testDuckHeld_) return;
#endif
    setPropertyString("pause", QStringLiteral("no"));
}
void MpvPlayer::pause() { setPropertyString("pause", QStringLiteral("yes")); }
void MpvPlayer::togglePause() {
#ifdef LIGHTPLAY_HEADLESS_SMOKE
    if (testDuckHeld_) return;
#endif
    const char* args[] = {"cycle", "pause", nullptr};
    command(args);
}
void MpvPlayer::stop() {
#ifdef LIGHTPLAY_HEADLESS_SMOKE
    if (property("lightplay-smoke-live-duck").toBool())
        static_cast<void>(testHoldDuckTimeline());
#endif
    const char* args[] = {"stop", nullptr};
    command(args);
}

void MpvPlayer::seekSeconds(double seconds, bool relative) {
#ifdef LIGHTPLAY_HEADLESS_SMOKE
    if (property("lightplay-smoke-live-duck").toBool()) {
        // Hold the device before permitting a graph/source transition.
        // This trial does not yet have a verified new-generation seek barrier.
        static_cast<void>(testHoldDuckTimeline());
        return;
    }
#endif
    const QByteArray value = QByteArray::number(seconds, 'f', 3);
    const char* args[] = {"seek", value.constData(),
                          relative ? "relative" : "absolute", nullptr};
    command(args);
}

void MpvPlayer::setVolumePercent(double percent) {
    volumePercent_ = std::isfinite(percent) ? std::clamp(percent, 0.0, 130.0) : 100.0;
    if (!audioSettings_.ceilingEnabled) {
        setPropertyDouble("volume", volumePercent_);
    } else if (handle_ != nullptr && !setRidingGainDb(ridingGainDb_)) {
        // Before playback libavfilter may not have a live graph yet.
        // Set its initial gain without falling back to a downstream boost.
        applyAudioSettings(audioSettings_);
    }
}

void MpvPlayer::setSpeed(double factor) {
    setPropertyDouble("speed", std::clamp(factor, 0.1, 4.0));
}

void MpvPlayer::applyAudioSettings(const AudioSettings& settingsIn) {
    AudioSettings settings = settingsIn;
    auto clampDb = [](double v) {
        return std::isfinite(v) ? std::clamp(v, -24.0, 24.0) : 0.0;
    };
    settings.ceilingDb = std::isfinite(settings.ceilingDb)
                             ? std::clamp(settings.ceilingDb, -60.0, 0.0)
                             : -12.0;
    for (double& g : settings.eqGainDb) g = clampDb(g);
    settings.dialogueBoostDb = clampDb(settings.dialogueBoostDb);
    settings.bassGainDb = clampDb(settings.bassGainDb);
    audioSettings_ = settings;
    if (handle_ == nullptr) {
        return;
    }
    // mpv applies software volume after custom filters. Keep that at unity
    // while protected and apply the same cubic slider curve before limiting.
    if (settings.ceilingEnabled) {
        setPropertyDouble("volume", 100.0);
    }
    // EQ and effects -> riding and user gain -> ceiling limiter LAST.
    QStringList filters;
#ifdef LIGHTPLAY_HEADLESS_SMOKE
    // The WAV writer is untimed. Pace only live-switch captures so the
    // test can change volume after samples have actually reached the sink.
    if (property("lightplay-smoke-paced-pcm").toBool()) {
        filters << QStringLiteral("arealtime");
    }
    // Fixed 48 kHz fixture only. The smooth piecewise-linear scalar is
    // evaluated before buffering, equally for every channel.
    bool validWindowGain = false;
    const double fixtureGainDb = property("lightplay-smoke-duck-window-db").toDouble(&validWindowGain);
    if (validWindowGain && std::isfinite(fixtureGainDb) &&
        fixtureGainDb < 0.0 && fixtureGainDb >= -30.0) {
        const auto depth = QString::number(1.0 - std::pow(10.0, fixtureGainDb/20.0), 'g', 16);
        const auto clampUnit = [](const QString& x) {
            return QStringLiteral("((abs(%1)-abs((%1)-1)+1)*0.5)").arg(x);
        };
        const bool mediaClock = property("lightplay-smoke-duck-media-clock").toBool();
        const auto envelope = QStringLiteral("(1-%1*%2*%3)")
            .arg(depth,
                 clampUnit(mediaClock ? QStringLiteral("(t-0.25)/0.23")
                                     : QStringLiteral("(n-12000)/11040")),
                 clampUnit(mediaClock ? QStringLiteral("(1.70-t)/0.35")
                                     : QStringLiteral("(81600-n)/16800")));
        filters << QStringLiteral("aeval=exprs=val(ch)*%1:c=same").arg(envelope);
    }
    // Only for measuring one analyser-detected event before attempting any
    // production scheduler. All expression inputs are bounded numbers.
    if (property("lightplay-smoke-live-duck").toBool())
        filters << (testSeekBarrier_ > 0
            ? QStringLiteral("aeval@lp=val(ch):c=same:lp_native=1:lp_table=%1:lp_until=8000000").arg(testSeekRows_)
            : QStringLiteral("aeval@lp=val(ch):c=same:lp_native=1:lp_table=-:lp_until=3000000"));
    const bool tableMode = property("lightplay-smoke-duck-table").toBool();
    const auto detected = property("lightplay-smoke-detected-duck-event").toList();
    if (!tableMode && detected.size() == 3) {
        const double start = detected[0].toDouble();
        const double end = detected[1].toDouble();
        const double db = detected[2].toDouble();
        if (std::isfinite(start) && std::isfinite(end) && std::isfinite(db) &&
            start > 0.020 && end > start && end <= 60.0 && db < 0.0 && db >= -30.0) {
            const auto number = [](double v) { return QString::number(v, 'g', 16); };
            // Finish attack two analyser hops before the reported event.
            const double attackEnd = start - 0.020;
            const double attackStart = std::max(0.0, start - 0.250);
            const auto clampUnit = [](const QString& x) {
                return QStringLiteral("((abs(%1)-abs((%1)-1)+1)*0.5)").arg(x);
            };
            const auto enter = clampUnit(QStringLiteral("(t-%1)/%2")
                .arg(number(attackStart), number(attackEnd - attackStart)));
            const auto leave = clampUnit(QStringLiteral("(%1-t)/0.35").arg(number(end + 0.35)));
            const auto envelope = QStringLiteral("(1-%1*%2*%3)")
                .arg(number(1.0-std::pow(10.0, db/20.0)), enter, leave);
            if (property("lightplay-smoke-duck-native-filter").toBool()) {
                filters << QStringLiteral("aeval=exprs=val(ch):c=same:lp_native=1:"
                                          "lp_start=%1:lp_attack=%2:lp_hold=%3:lp_end=%4:lp_depth=%5")
                    .arg(number(attackStart), number(attackEnd), number(end),
                         number(end + 0.35), number(1.0-std::pow(10.0, db/20.0)));
            } else if (property("lightplay-smoke-duck-short-circuit").toBool()) {
                // Keep the same sample-timed ramp; skip its arithmetic only outside
                // the attack/release interval. Quote commas for FFmpeg's graph.
                filters << QStringLiteral("aeval=exprs='val(ch)*if(between(t,%1,%2),%3,1)':c=same")
                    .arg(number(attackStart), number(end + 0.35), envelope);
            } else {
                filters << QStringLiteral("aeval=exprs=val(ch)*%1:c=same").arg(envelope);
            }
        }
    }
    // Test-only reuse of the verified one-window DLL. Disjoint active
    // intervals cannot compound gains; reject the plan rather than quietly
    // composing overlapping ramps. A native table is needed before scaling.
    const auto multi = property("lightplay-smoke-native-duck-windows").toList();
    if (!tableMode && multi.size() >= 2 && multi.size() <= 4 && detected.isEmpty()) {
        QStringList nativeFilters;
        double lastRelease = 0.0;
        const auto decimal = [](double v) { return QString::number(v, 'g', 16); };
        for (const QVariant& item : multi) {
            const auto v = item.toList();
            if (v.size() != 3) break;
            const double start = v[0].toDouble(), end = v[1].toDouble(), db = v[2].toDouble();
            const double attackStart = std::max(0.0, start - 0.250);
            if (!std::isfinite(start) || !std::isfinite(end) || !std::isfinite(db) ||
                start <= 0.020 || end <= start || end > 60.0 ||
                db >= 0.0 || db < -30.0 || attackStart < lastRelease) break;
            lastRelease = end + 0.350;
            nativeFilters << QStringLiteral("aeval=exprs=val(ch):c=same:lp_native=1:"
                                           "lp_start=%1:lp_attack=%2:lp_hold=%3:lp_end=%4:lp_depth=%5")
                .arg(decimal(attackStart), decimal(start - 0.020), decimal(end),
                     decimal(lastRelease), decimal(1.0-std::pow(10.0, db/20.0)));
        }
        if (nativeFilters.size() == multi.size())
            filters.append(nativeFilters);
    }
    if (tableMode) {
        QVariantList plan = multi;
        if (plan.isEmpty() && detected.size() == 3)
            plan.append(QVariant(detected));
        if (!plan.isEmpty() && plan.size() <= 128) {
            QStringList rows;
            for (const auto& row : plan) {
                const QVariantList v = row.toList();
                if (v.size() != 3) break;
                const double begin = v[0].toDouble(), end = v[1].toDouble(), db = v[2].toDouble();
                if (!std::isfinite(begin) || !std::isfinite(end) || !std::isfinite(db) ||
                    begin <= .020 || end <= begin || end > 60.0 || db >= 0 || db < -30) break;
                rows << QStringLiteral("%1/%2/%3/%4/%5")
                    .arg(qRound64(std::max(0.0,begin-.250)*1e6)).arg(qRound64((begin-.020)*1e6))
                    .arg(qRound64(end*1e6)).arg(qRound64((end+.350)*1e6))
                    .arg(qRound64((1.0-std::pow(10.0,db/20.0))*1e9));
            }
            if (rows.size() == plan.size())
                filters << QStringLiteral("aeval=exprs=val(ch):c=same:lp_native=1:lp_table=%1")
                    .arg(rows.join(QLatin1Char('~')));
        }
    }
#endif
    if (settings.eqEnabled) {
        static constexpr int kBandFreqs[10] = {31, 63, 125, 250, 500,
                                               1000, 2000, 4000, 8000, 16000};
        for (int i = 0; i < 10; ++i) {
            if (std::abs(settings.eqGainDb[i]) > 0.01) {
                filters << QStringLiteral("equalizer=f=%1:width_type=o:width=1:g=%2")
                               .arg(kBandFreqs[i])
                               .arg(settings.eqGainDb[i], 0, 'f', 1);
            }
        }
    }
    if (std::abs(settings.dialogueBoostDb) > 0.01) {
        // Presence lift approximates dialogue emphasis for stereo; the
        // multichannel centre-boost matrix lives in lightplay_core and is
        // applied by the pre-analysis pipeline for 5.1/7.1 sources.
        filters << QStringLiteral("equalizer=f=2500:width_type=o:width=1.5:g=%1")
                       .arg(settings.dialogueBoostDb, 0, 'f', 1);
    }
    if (std::abs(settings.bassGainDb) > 0.01) {
        filters << QStringLiteral("bass=g=%1:f=100")
                       .arg(settings.bassGainDb, 0, 'f', 1);
    }
    if (settings.stereoWidener > 0.01 &&
        propertyDouble("audio-params/channel-count", 2.0) == 2.0) {
        // extrastereo m=1 is identity; m in (1,2] widens. Stereo only:
        // on 5.1 it would fail the whole af chain, so it is skipped
        // there (documented in FEATURE_PARITY).
        filters << QStringLiteral("extrastereo=m=%1")
                       .arg(1.0 + std::clamp(settings.stereoWidener, 0.0, 1.0),
                            0, 'f', 2);
    }
    if (settings.exciterAmount > 0.01) {
        // FxSound Fidelity equivalent (clean-room lavfi aexciter):
        // optional colouring, off by default, before ride+ceiling so
        // the ceiling still caps anything it adds.
        filters << QStringLiteral("aexciter=amount=%1:drive=5:freq=7500")
                       .arg(std::clamp(settings.exciterAmount, 0.0, 1.0) * 2.0,
                            0, 'f', 2);
    }
    if (settings.reverbAmount > 0.01) {
        // FxSound Ambience equivalent (lavfi aecho, short room):
        // optional colouring, off by default, before ride+ceiling.
        filters << QStringLiteral(
                       "aecho=in_gain=0.8:out_gain=%1:delays=80:decays=0.35")
                       .arg(std::clamp(settings.reverbAmount, 0.0, 1.0) * 0.5,
                            0, 'f', 2);
    }
    filters << QStringLiteral("volume=volume=%1")
                   .arg(filterGain(ridingGainDb_), 0, 'g', 16);
#ifdef LIGHTPLAY_HEADLESS_SMOKE
    const auto postMode = qgetenv("LIGHTPLAY_TEST_POST_CEILING");
    const bool ceilingAfterConverter = postMode == "30" || postMode == "12";
#else
    constexpr bool ceilingAfterConverter = false;
#endif
    if (settings.ceilingEnabled && !ceilingAfterConverter) {
        // Experiment only: verify peaks at the final PCM sink after resampling
        // back to that test sink rate. The normal app never enables this.
#ifdef LIGHTPLAY_HEADLESS_SMOKE
        const bool oversampled = qEnvironmentVariableIntValue("LIGHTPLAY_TEST_OVERSAMPLED_CEILING") == 1;
        const auto requestedRate = property("lightplay-smoke-filter-rate").toUInt();
        const auto diagnosticRate = requestedRate == 0U ? 48000U : requestedRate;
#else
        constexpr bool oversampled = false;
        constexpr auto diagnosticRate = 48000U;
#endif
        if (oversampled)
            filters << QStringLiteral("aresample=%1").arg(diagnosticRate * 4U);
        const auto ceiling = lightplay::audio::lavfiCeiling(
            // Reserve 0.55 dB in the limiter only; quiet signal has no global cut.
            settings.ceilingDb - (oversampled ? 0.55 : 0.0));
        // No automatic makeup gain. This limits sample peaks at the filter
        // output; device output and inter-sample peaks are separate checks.
        filters << QStringLiteral(
                       "alimiter=limit=%1:level_in=%2:level_out=%3:level=false:latency=1")
                       .arg(ceiling.limit, 0, 'g', 16)
                       .arg(ceiling.inputGain, 0, 'g', 16)
                       .arg(ceiling.outputGain, 0, 'g', 16);
        if (oversampled)
            filters << QStringLiteral("aresample=%1").arg(diagnosticRate);
    }
    // The label belongs to mpv's wrapper, not FFmpeg's graph grammar.
    QString wrapper = QStringLiteral("ride");
#ifdef LIGHTPLAY_HEADLESS_SMOKE
    if (property("lightplay-smoke-live-duck").toBool())
        wrapper = QString::fromLatin1(testDuckLabel());
#endif
    const QString chain = QStringLiteral("@%1:lavfi=[%2]").arg(wrapper, filters.join(QLatin1Char(',')));
    setPropertyString("af", chain);
    if (!settings.ceilingEnabled) {
        setPropertyDouble("volume", volumePercent_);
    }
}

double MpvPlayer::filterGain(double ridingDb) const {
    const double ratio = audioSettings_.ceilingEnabled ? volumePercent_ / 100.0 : 1.0;
    return std::pow(10.0, ridingDb / 20.0) * ratio * ratio * ratio;
}

bool MpvPlayer::setRidingGainDb(double gainDb) {
    if (handle_ == nullptr) {
        return false;
    }
    // Address mpv's wrapper label, then target the FFmpeg volume filter.
    // FFmpeg's volume command accepts the expression, not an option pair.
    const double safeGain = std::isfinite(gainDb)
                                ? std::clamp(gainDb, -60.0, 24.0)
                                : 0.0;
    ridingGainDb_ = safeGain;
    const QByteArray value = QByteArray::number(filterGain(safeGain), 'g', 16);
    const char* args[] = {"af-command", "ride", "volume", value.constData(),
                          "volume", nullptr};
    return command(args);
}

void MpvPlayer::setYtDlpPath(const QString& path, const QString& jsRuntime) {
    if (!path.isEmpty()) {
        setPropertyString("ytdl-path", path);
    }
    setPropertyString("ytdl", QStringLiteral("yes"));
    if (!jsRuntime.isEmpty()) {
        // yt-dlp needs an external JS runtime for full YouTube support
        // (EJS challenges); pass it through mpv's raw-options bridge.
        setPropertyString(
            "ytdl-raw-options",
            QStringLiteral("js-runtimes=%1").arg(jsRuntime));
    }
}

void MpvPlayer::setWebQualityHeight(int maxHeight) {
    const int h = std::clamp(maxHeight, 144, 1080);
    setPropertyString(
        "ytdl-format",
        QStringLiteral("bestvideo[height<=?%1][vcodec^=avc1]+bestaudio/"
                       "best[height<=?%1]/best")
            .arg(h));
}

double MpvPlayer::positionSeconds() const {
    if (handle_ == nullptr) {
        return 0.0;
    }
    double value = 0.0;
    return fnGetProperty(handle_, "time-pos", kMpvFormatDouble, &value) >= 0 ? value
                                                                             : 0.0;
}

double MpvPlayer::durationSeconds() const {
    if (handle_ == nullptr) {
        return 0.0;
    }
    double value = 0.0;
    return fnGetProperty(handle_, "duration", kMpvFormatDouble, &value) >= 0 ? value
                                                                             : 0.0;
}

bool MpvPlayer::isPaused() const {
    if (handle_ == nullptr) {
        return true;
    }
    int flag = 1;
    return fnGetProperty(handle_, "pause", kMpvFormatFlag, &flag) >= 0 && flag != 0;
}


QString MpvPlayer::propertyString(const char* name) const {
    if (handle_ == nullptr || fnGetPropertyString == nullptr) {
        return {};
    }
    char* raw = fnGetPropertyString(handle_, name);
    if (raw == nullptr) {
        return {};
    }
    const QString value = QString::fromUtf8(raw);
    fnFree(raw);
    return value;
}

double MpvPlayer::propertyDouble(const char* name, double fallback) const {
    if (handle_ == nullptr) {
        return fallback;
    }
    double value = fallback;
    return fnGetProperty(handle_, name, kMpvFormatDouble, &value) >= 0 ? value
                                                                         : fallback;
}

bool MpvPlayer::propertyFlag(const char* name, bool fallback) const {
    if (handle_ == nullptr) {
        return fallback;
    }
    int flag = fallback ? 1 : 0;
    return fnGetProperty(handle_, name, kMpvFormatFlag, &flag) >= 0 ? flag != 0
                                                                     : fallback;
}

double MpvPlayer::speed() const { return propertyDouble("speed", 1.0); }

void MpvPlayer::setMuted(bool muted) {
#ifdef LIGHTPLAY_HEADLESS_SMOKE
    if (!muted && testDuckHeld_) return;
#endif
    setPropertyString("mute", muted ? QStringLiteral("yes") : QStringLiteral("no"));
}

#ifdef LIGHTPLAY_HEADLESS_SMOKE
QByteArray MpvPlayer::testDuckLabel() const {
    return QByteArray("lpduck") + QByteArray::number(testDuckEpoch_);
}

bool MpvPlayer::testHoldDuckTimeline() {
    if (!testDuckHeld_) testWasMuted_ = isMuted();
    ++testDuckEpoch_;
    testDuckHeld_ = true;
    testSeekBarrier_ = 0;
    const bool paused = setPropertyString("pause", QStringLiteral("yes"));
    const bool muted = setPropertyString("mute", QStringLiteral("yes"));
    if (paused && muted && isPaused() && isMuted()) return true;
    const char* stopArgs[] = {"stop", nullptr};
    static_cast<void>(command(stopArgs));
    return false;
}

std::optional<experimental::DuckReceipt> MpvPlayer::testDuckReceipt() const {
    if (!property("lightplay-smoke-live-duck").toBool() || handle_ == nullptr ||
        fnCommandRet == nullptr || fnFreeNode == nullptr) return std::nullopt;
    const auto label = testDuckLabel();
    const char* args[] = {"af-command", label.constData(), "lp_table_status", "", "aeval@lp", nullptr};
    MpvCommandNode node{};
    if (fnCommandRet(handle_, args, &node) < 0) return std::nullopt;
    const QByteArray wire = node.format == 1 && node.value.string
        ? QByteArray(node.value.string) : QByteArray{};
    fnFreeNode(&node);
    const auto fields = wire.split('/');
    if (fields.size() != 3 || wire.size() > 75) return std::nullopt;
    std::int64_t val[3]{};
    for (int i = 0; i < 3; ++i) {
        const auto& f = fields.at(i);
        const auto end = f.constData() + f.size();
        const auto parsed = std::from_chars(f.constData(), end, val[i]);
        if (parsed.ec != std::errc{} || parsed.ptr != end || val[i] < 0)
            return std::nullopt;
    }
    if (val[1] > val[2]) return std::nullopt;
    return experimental::DuckReceipt{val[0], val[1], val[2]};
}

bool MpvPlayer::testRequestDuckRearm(quint64 epoch, double targetSeconds, const QString& rows) {
    if (epoch != testDuckEpoch_ || !testDuckHeld_ || testSeekBarrier_ != 0 ||
        !isPaused() || !isMuted() || !std::isfinite(targetSeconds) ||
        targetSeconds < 0.2 || targetSeconds > 0.8) return false;
    if (rows.size() > 8192 || std::any_of(rows.begin(), rows.end(), [](QChar ch) {
        return (ch < QLatin1Char('0') || ch > QLatin1Char('9')) &&
               ch != QLatin1Char('/') && ch != QLatin1Char('~');
    })) return false;
    pollEvents(); // Consume events from the original timeline before arming.
    testSeekBarrier_ = 1;
    testSeekTarget_ = targetSeconds;
    testSeekRows_ = rows.isEmpty() ? QStringLiteral("200000/350000/1800000/2300000/500000000") : rows;
    applyAudioSettings(audioSettings_); // New wrapper label and pre-sealed plan.
    const QByteArray value = QByteArray::number(targetSeconds, 'f', 3);
    const char* args[] = {"seek", value.constData(), "absolute+exact", nullptr};
    if (command(args)) return true;
    static_cast<void>(testHoldDuckTimeline());
    return false;
}

bool MpvPlayer::testTryDuckResume(quint64 epoch) {
    if (property("lightplay-smoke-duck-debug").toBool()) {
        const auto r = testDuckReceipt();
        std::fprintf(stderr, "DUCK_READY stage=%d epoch=%llu held=%d paused=%d muted=%d seeking=%d pos=%.3f seq=%lld cursor=%lld seal=%lld\n",
            testSeekBarrier_, static_cast<unsigned long long>(testDuckEpoch_),
            testDuckHeld_ ? 1 : 0, isPaused() ? 1 : 0, isMuted() ? 1 : 0,
            propertyFlag("seeking", true) ? 1 : 0, positionSeconds(),
            r ? static_cast<long long>(r->sequence) : -1LL,
            r ? static_cast<long long>(r->nextUs) : -1LL,
            r ? static_cast<long long>(r->sealUs) : -1LL);
    }
    const bool probing = testSeekBarrier_ == 4;
    if (epoch != testDuckEpoch_ || !testDuckHeld_ ||
        (testSeekBarrier_ != 3 && !probing) || !isMuted() ||
        propertyFlag("seeking", true)) return false;
    const auto native = testDuckReceipt();
    const auto position = positionSeconds();
    const auto targetUs = qRound64(testSeekTarget_ * 1000000.0);
    if (!native || native->sequence != 0 || native->sealUs != 8000000 ||
        native->nextUs < targetUs - 125000 || native->nextUs > targetUs + 650000 ||
        position > testSeekTarget_ + 0.12 || position < testSeekTarget_ - 0.32) {
        static_cast<void>(testHoldDuckTimeline());
        return false;
    }
    if (position < testSeekTarget_ - 0.04) {
        // ao-null was observed to restart paused with queued audio but
        // presentation clock ~166ms short of the request. Let that queue
        // drain while muted; held mode still blocks all public unmute paths.
        if (!probing) {
            if (!isPaused() || !setPropertyString("pause", QStringLiteral("no"))) {
                static_cast<void>(testHoldDuckTimeline());
                return false;
            }
            testSeekBarrier_ = 4;
        }
        return false;
    }
    if (!setPropertyString("pause", QStringLiteral("no")) ||
        !setPropertyString("mute", testWasMuted_ ? QStringLiteral("yes") : QStringLiteral("no"))) {
        static_cast<void>(testHoldDuckTimeline());
        return false;
    }
    testDuckHeld_ = false;
    return true;
}

bool MpvPlayer::testPublishDuck(quint64 epoch, qint64 seq, qint64 sealUs, const QString& rows) {
    if (testDuckHeld_ || epoch != testDuckEpoch_) return false;
    const auto before = testDuckReceipt();
    if (!before || seq <= 0 || before->sequence != seq - 1 ||
        sealUs <= before->sealUs || before->sealUs - before->nextUs < 250000 ||
        rows.isEmpty() || rows.size() > 8192) return false;
    const auto arg = (QStringLiteral("%1/%2|").arg(seq).arg(sealUs) + rows).toLatin1();
    const auto label = testDuckLabel();
    const char* args[] = {"af-command", label.constData(), "lp_table_replace", arg.constData(), "aeval@lp", nullptr};
    if (!command(args)) return false;
    const auto after = testDuckReceipt();
    if (after && after->sequence == seq && after->sealUs == sealUs &&
        after->nextUs >= before->nextUs) return true;
    static_cast<void>(testHoldDuckTimeline());
    return false;
}
#endif

bool MpvPlayer::isMuted() const { return propertyFlag("mute", false); }

void MpvPlayer::frameStep() {
    const char* args[] = {"frame-step", nullptr};
    command(args);
}

void MpvPlayer::frameBackStep() {
    const char* args[] = {"frame-back-step", nullptr};
    command(args);
}

void MpvPlayer::nextChapter() {
    const char* args[] = {"add", "chapter", "1", nullptr};
    command(args);
}

void MpvPlayer::previousChapter() {
    const char* args[] = {"add", "chapter", "-1", nullptr};
    command(args);
}

void MpvPlayer::setLoopFile(bool loop) {
    setPropertyString("loop-file",
                      loop ? QStringLiteral("inf") : QStringLiteral("no"));
}

void MpvPlayer::setAbLoop(double startSeconds, double endSeconds) {
    setPropertyString("ab-loop-a",
                      startSeconds < 0.0 ? QStringLiteral("no")
                                         : QString::number(startSeconds, 'f', 3));
    setPropertyString("ab-loop-b",
                      endSeconds < 0.0 ? QStringLiteral("no")
                                       : QString::number(endSeconds, 'f', 3));
}

void MpvPlayer::clearAbLoop() { setAbLoop(-1.0, -1.0); }

QVector<MpvPlayer::TrackInfo> MpvPlayer::tracks() const {
    QVector<TrackInfo> result;
    if (handle_ == nullptr) {
        return result;
    }
    long long count = 0;
    if (fnGetProperty(handle_, "track-list/count", kMpvFormatInt64, &count) < 0) {
        return result;
    }
    for (long long i = 0; i < count; ++i) {
        const QString base = QStringLiteral("track-list/%1/").arg(i);
        TrackInfo track;
        long long id = 0;
        const QByteArray idName = (base + QStringLiteral("id")).toUtf8();
        if (fnGetProperty(handle_, idName.constData(), kMpvFormatInt64, &id) >= 0) {
            track.id = static_cast<int>(id);
        }
        track.type = propertyString((base + QStringLiteral("type")).toUtf8().constData());
        track.title =
            propertyString((base + QStringLiteral("title")).toUtf8().constData());
        track.language =
            propertyString((base + QStringLiteral("lang")).toUtf8().constData());
        track.codec =
            propertyString((base + QStringLiteral("codec")).toUtf8().constData());
        track.selected =
            propertyFlag((base + QStringLiteral("selected")).toUtf8().constData(),
                         false);
        result.push_back(track);
    }
    return result;
}

namespace {
QString trackIdValue(int id) {
    return id <= 0 ? QStringLiteral("no") : QString::number(id);
}
}  // namespace

void MpvPlayer::setAudioTrack(int id) {
    setPropertyString("aid", trackIdValue(id));
}

void MpvPlayer::setSubtitleTrack(int id) {
    setPropertyString("sid", trackIdValue(id));
    if (id > 0) {
        setSubtitleVisible(true);
    }
}

void MpvPlayer::setSecondarySubtitleTrack(int id) {
    setPropertyString("secondary-sid", trackIdValue(id));
    if (id > 0) {
        setPropertyString("secondary-sub-visibility", QStringLiteral("yes"));
    }
}

void MpvPlayer::addSubtitleFile(const QString& path) {
    const QByteArray utf8 = path.toUtf8();
    const char* args[] = {"sub-add", utf8.constData(), "select", nullptr};
    if (command(args)) {
        setSubtitleVisible(true);
    }
}

void MpvPlayer::addAudioFile(const QString& path) {
    const QByteArray utf8 = path.toUtf8();
    const char* args[] = {"audio-add", utf8.constData(), "select", nullptr};
    command(args);
}

void MpvPlayer::setSubtitleVisible(bool visible) {
    setPropertyString("sub-visibility",
                      visible ? QStringLiteral("yes") : QStringLiteral("no"));
}

void MpvPlayer::setSubtitleDelaySeconds(double seconds) {
    setPropertyDouble("sub-delay", std::clamp(seconds, -60.0, 60.0));
}

void MpvPlayer::setSecondarySubtitleDelaySeconds(double seconds) {
    setPropertyDouble("secondary-sub-delay", std::clamp(seconds, -60.0, 60.0));
}

void MpvPlayer::setAudioDelaySeconds(double seconds) {
    setPropertyDouble("audio-delay", std::clamp(seconds, -10.0, 10.0));
}

void MpvPlayer::setSubtitleScale(double scale) {
    setPropertyDouble("sub-scale", std::clamp(scale, 0.1, 5.0));
}

void MpvPlayer::setSubtitleFontSize(int points) {
    setPropertyDouble("sub-font-size",
                      static_cast<double>(std::clamp(points, 8, 120)));
}

void MpvPlayer::setSubtitleColor(const QString& hexColor) {
    setPropertyString("sub-color", hexColor);
}

void MpvPlayer::setSubtitleBorderColor(const QString& hexColor) {
    setPropertyString("sub-border-color", hexColor);
}

void MpvPlayer::setSubtitleBorderSize(double size) {
    setPropertyDouble("sub-border-size", std::clamp(size, 0.0, 10.0));
}

void MpvPlayer::setSubtitleShadowOffset(double offset) {
    setPropertyDouble("sub-shadow-offset", std::clamp(offset, 0.0, 10.0));
}

void MpvPlayer::setSubtitleBold(bool bold) {
    setPropertyString("sub-bold",
                      bold ? QStringLiteral("yes") : QStringLiteral("no"));
}

void MpvPlayer::setSubtitleFont(const QString& family) {
    if (!family.isEmpty()) {
        setPropertyString("sub-font", family);
    }
}

void MpvPlayer::setSubtitlePosition(int percent) {
    setPropertyDouble("sub-pos",
                      static_cast<double>(std::clamp(percent, 0, 150)));
}

void MpvPlayer::setSubtitleAssOverride(bool force) {
    // "force" applies the user style over ASS/SSA embedded styles;
    // "no" respects the subtitle author's styling (default).
    setPropertyString("sub-ass-override",
                      force ? QStringLiteral("force") : QStringLiteral("no"));
}

void MpvPlayer::setSubtitleCodepage(const QString& codepage) {
    setPropertyString("sub-codepage",
                      codepage.isEmpty() ? QStringLiteral("auto") : codepage);
}

void MpvPlayer::setHttpProxy(const QString& proxyUrl) {
    setPropertyString("http-proxy", proxyUrl);
}

bool MpvPlayer::dumpAudioSegmentToWav(const QString& path, double startSeconds,
                                      double lengthSeconds, int audioTrackId,
                                      const QString& wavPath,
                                      const std::atomic<bool>* cancelFlag,
                                      QString* errorOut, bool preserveSourceLayout,
                                      QString* timingReceipt) {
#ifdef LIGHTPLAY_WITH_LIBMPV
    if (timingReceipt != nullptr) timingReceipt->clear();
    if (fnCreate == nullptr) {
        if (errorOut != nullptr) {
            errorOut->clear(); // caller shows translated text (worker thread: no tr())
        }
        return false;
    }
    mpv_handle* scan = fnCreate();
    if (scan == nullptr) {
        if (errorOut != nullptr) {
            errorOut->clear();
        }
        return false;
    }
    const auto setOpt = [scan](const char* name, const QByteArray& value) {
        fnSetOptionString(scan, name, value.constData());
    };
    // Decode-only handle: no video decode at all (vid=no is the big CPU
    // saving), no subtitles/scripts/osc, no cache (local file, minimal
    // RAM/internet), untimed so ao=pcm runs at decode speed.
    setOpt("vid", "no");
    setOpt("vo", "null");
    setOpt("ao", "pcm");
    setOpt("ao-pcm-file", wavPath.toUtf8());
    setOpt("ao-pcm-waveheader", "yes");
    setOpt("ao-pcm-append", "no");
    setOpt("untimed", "yes");
    // Normalise analysis format: any source (5.1, 44.1 kHz, ...) is
    // downmixed/resampled by mpv to 48 kHz stereo for the scan only;
    // playback keeps the original layout. Peak detection on the
    // downmix is conservative for dialogue-centred screams, and the
    // in-chain ceiling limiter remains the final guarantee.
    // PCM sink can retain the source layout; a mono-to-stereo remix changes
    // per-channel peak levels and is unsuitable for a source-peak planner.
    setOpt("audio-channels", preserveSourceLayout ? "auto" : "stereo");
    setOpt("audio-samplerate", "48000");
    setOpt("sub", "no");
    setOpt("osc", "no");
    setOpt("load-scripts", "no");
    setOpt("input-default-bindings", "no");
    setOpt("ytdl", "no");  // local files only; never pull the network here
    setOpt("cache", "no");
    setOpt("hr-seek", "yes");
    setOpt("start", QByteArray::number(startSeconds, 'f', 3));
    if (lengthSeconds > 0.0) {
        setOpt("end", QByteArray::number(startSeconds + lengthSeconds, 'f', 3));
    }
    if (audioTrackId > 0) {
        setOpt("aid", QByteArray::number(audioTrackId));
    }
    // The stock scan does not request this property. The experimental
    // scheduler must fail rather than guess if the module lacks timestamps.
    const bool stampEnabled = timingReceipt == nullptr ||
        fnSetOptionString(scan,"lightplay-scan-timing","yes") >= 0;
    bool ok = stampEnabled && fnInitialize(scan) >= 0;
    if (ok) {
        const QByteArray utf8 = path.toUtf8();
        const char* args[] = {"loadfile", utf8.constData(), nullptr};
        ok = fnCommand(scan, args) >= 0;
    }
    bool sawEof = false;
    bool sawError = false;
    while (ok && !sawEof && !sawError) {
        if (cancelFlag != nullptr && cancelFlag->load()) {
            break;
        }
        MpvEvent* event = fnWaitEvent(scan, 0.25);
        if (event == nullptr || event->eventId == 0) {
            continue;
        }
        if (event->eventId == kMpvEventEndFile) {
            const auto* endFile =
                static_cast<const MpvEventEndFile*>(event->data);
            if (endFile != nullptr && endFile->reason == 0) {
                sawEof = true;
            } else {
                sawError = true;
            }
        }
    }
    if (sawEof && timingReceipt != nullptr) {
        char* stamp = fnGetPropertyString(scan,"lightplay-scan-timing");
        if (stamp != nullptr) {
            *timingReceipt = QString::fromLatin1(stamp);
            fnFree(stamp);
        } else {
            sawError = true;
        }
    }
    fnTerminateDestroy(scan);
    if (!ok || sawError) {
        if (errorOut != nullptr) {
            errorOut->clear();
        }
        return false;
    }
    return sawEof;
#else
    Q_UNUSED(path);
    Q_UNUSED(startSeconds);
    Q_UNUSED(lengthSeconds);
    Q_UNUSED(audioTrackId);
    Q_UNUSED(wavPath);
    Q_UNUSED(cancelFlag);
    Q_UNUSED(preserveSourceLayout);
    Q_UNUSED(timingReceipt);
    if (errorOut != nullptr) {
        *errorOut = tr("This build was compiled without libmpv support.");
    }
    return false;
#endif
}

bool MpvPlayer::encodeFiles(const QStringList& inputs,
                            const QVector<QPair<QString, QString>>& options,
                            const std::atomic<bool>* cancelFlag,
                            const std::function<void(int)>& progress) {
#ifdef LIGHTPLAY_WITH_LIBMPV
    if (fnCreate == nullptr || inputs.isEmpty()) {
        return false;
    }
    mpv_handle* enc = fnCreate();
    if (enc == nullptr) {
        return false;
    }
    for (const auto& option : options) {
        fnSetOptionString(enc, option.first.toUtf8().constData(),
                          option.second.toUtf8().constData());
    }
    bool ok = fnInitialize(enc) >= 0;
    if (ok) {
        for (int i = 0; i < inputs.size() && ok; ++i) {
            const QByteArray utf8 = inputs.at(i).toUtf8();
            const char* args[] = {"loadfile", utf8.constData(),
                                  i == 0 ? "replace" : "append-play", nullptr};
            ok = fnCommand(enc, args) >= 0;
        }
    }
    int finished = 0;
    bool sawError = false;
    while (ok && !sawError && finished < inputs.size()) {
        if (cancelFlag != nullptr && cancelFlag->load()) {
            break;
        }
        MpvEvent* event = fnWaitEvent(enc, 0.25);
        if (progress) {
            double percent = -1.0;
            if (fnGetProperty(enc, "percent-pos", kMpvFormatDouble,
                              &percent) >= 0 &&
                percent >= 0.0) {
                const double overall =
                    (finished * 100.0 + percent) / inputs.size();
                progress(static_cast<int>(std::clamp(overall, 0.0, 100.0)));
            }
        }
        if (event == nullptr || event->eventId == 0) {
            continue;
        }
        if (event->eventId == kMpvEventEndFile) {
            const auto* endFile =
                static_cast<const MpvEventEndFile*>(event->data);
            if (endFile != nullptr && endFile->reason == 0) {
                ++finished;
            } else if (endFile != nullptr && endFile->reason == 5) {
                // redirect: next playlist entry, not an error
            } else {
                sawError = true;
            }
        }
    }
    fnTerminateDestroy(enc);
    return ok && !sawError && finished >= inputs.size();
#else
    Q_UNUSED(inputs);
    Q_UNUSED(options);
    Q_UNUSED(cancelFlag);
    Q_UNUSED(progress);
    return false;
#endif
}

void MpvPlayer::setVideoFlip(bool horizontal, bool vertical) {
    if (handle_ == nullptr) {
        return;  // state stays unset; applyVideoFlip retries after init
    }
    if (horizontal != flipHorizontal_) {
        flipHorizontal_ = horizontal;
        const char* args[] = {"vf", horizontal ? "add" : "remove",
                              horizontal ? "@lp-hflip:hflip" : "@lp-hflip",
                              nullptr};
        command(args);
    }
    if (vertical != flipVertical_) {
        flipVertical_ = vertical;
        const char* args[] = {"vf", vertical ? "add" : "remove",
                              vertical ? "@lp-vflip:vflip" : "@lp-vflip",
                              nullptr};
        command(args);
    }
}

bool MpvPlayer::toggleStatsOverlay() {
    // Built-in stats script binding (mpv etc/input.conf: I). Loaded by
    // default in libmpv; we never set load-scripts=no.
    const char* args[] = {"script-binding", "stats/display-stats-toggle",
                          nullptr};
    return command(args);
}

void MpvPlayer::setAspectRatioOverride(const QString& ratio) {
    setPropertyString("video-aspect-override", ratio);
}

void MpvPlayer::setRotationDegrees(int degrees) {
    const int normalised = ((degrees % 360) + 360) % 360;
    setPropertyString("video-rotate", QString::number(normalised));
}

int MpvPlayer::rotationDegrees() const {
    return static_cast<int>(propertyDouble("video-rotate", 0.0));
}

void MpvPlayer::setDeinterlace(bool enabled) {
    setPropertyString("deinterlace",
                      enabled ? QStringLiteral("yes") : QStringLiteral("no"));
}

void MpvPlayer::setShaderUpscaling(bool enabled) {
    if (!enabled) {
        setPropertyString("glsl-shaders", QString());
        return;
    }
    // mpv takes shader file paths; materialise the embedded clean-room
    // shader once into the cache dir (only when the user enables it).
    const QString dir =
        QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    QDir().mkpath(dir);
    const QString path = QDir(dir).filePath(QStringLiteral("lightplay-sharpen.glsl"));
    QFile file(path);
    if (file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        file.write(extras::sharpenShaderSource());
        file.close();
        setPropertyString("glsl-shaders", path);
    }
}

void MpvPlayer::setVideoAdjustment(const QString& name, int value) {
    static const QStringList kAllowed = {QStringLiteral("brightness"),
                                         QStringLiteral("contrast"),
                                         QStringLiteral("saturation"),
                                         QStringLiteral("gamma"),
                                         QStringLiteral("hue")};
    if (!kAllowed.contains(name)) {
        return;
    }
    setPropertyString(name.toUtf8().constData(),
                      QString::number(std::clamp(value, -100, 100)));
}

bool MpvPlayer::screenshotToFile(const QString& path, bool includeSubtitles) {
    const QByteArray utf8 = path.toUtf8();
    const char* args[] = {"screenshot-to-file", utf8.constData(),
                          includeSubtitles ? "subtitles" : "video", nullptr};
    return command(args);
}

void MpvPlayer::pollEvents() {
    if (handle_ == nullptr) {
        return;
    }
    while (MpvEvent* event = fnWaitEvent(handle_, 0.0)) {
        if (event->eventId == 0) {
            break;
        }
#ifdef LIGHTPLAY_HEADLESS_SMOKE
        if (testSeekBarrier_ == 1 && event->eventId == 20) testSeekBarrier_ = 2;
        if (testSeekBarrier_ == 2 && event->eventId == 21) testSeekBarrier_ = 3;
#endif
        if (event->eventId == kMpvEventEndFile) {
            const auto* endFile =
                static_cast<const MpvEventEndFile*>(event->data);
            if (endFile == nullptr || endFile->reason == 0) {
                emit playbackFinished();
            }
        }
        if (event->eventId == kMpvEventFileLoaded) {
            applyAudioSettings(audioSettings_);
            emit fileLoaded();
        }
    }
    const double position = positionSeconds();
    if (std::abs(position - lastPosition_) > 0.05) {
        lastPosition_ = position;
        emit positionChanged(position);
    }
    const bool paused = isPaused();
    if (paused != lastPaused_) {
        lastPaused_ = paused;
        emit pausedChanged(paused);
    }
    const double duration = durationSeconds();
    if (std::abs(duration - lastDuration_) > 0.05) {
        lastDuration_ = duration;
        emit durationChanged(duration);
    }
    // Resource intelligence: 4 Hz while playing, 1 Hz paused/idle,
    // 0.2 Hz minimised. Idle/paused must cost ~zero CPU.
    const int wanted = minimised_ ? resource::kPollMinimisedMs
                       : isPaused() ? resource::kPollPausedMs
                                    : resource::kPollPlayingMs;
    if (pollTimer_.interval() != wanted) {
        pollTimer_.setInterval(wanted);
    }
}

void MpvPlayer::setMinimised(bool minimised) {
    minimised_ = minimised;
    if (pollTimer_.isActive()) {
        pollTimer_.setInterval(minimised ? resource::kPollMinimisedMs
                                         : resource::kPollPausedMs);
    }
}

} // namespace lightplay::player
