#pragma once

#include <QObject>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <QVector>

#include <atomic>
#ifdef LIGHTPLAY_HEADLESS_SMOKE
#include "player/live_duck_controller.hpp"
#endif
#include <functional>
#include <utility>

class QLibrary;
struct mpv_handle;

namespace lightplay::player {

// Stock libmpv backend, loaded at runtime from libmpv-2.dll (Windows) /
// libmpv.so (Linux dev). Runtime loading is deliberate:
//  - no MSVC import library is needed for the MinGW-built DLL,
//  - the app still starts (with a clear error) if the DLL is missing,
//  - LGPL dynamic-linking obligations are satisfied by construction.
//
// Architecture note (researched 2026-12-11, evidence/12): stock libmpv has
// no audio-frame callback, so LightPlay's DSP does NOT live inside mpv.
// Pre-analysis mode rides a labelled lavfi `volume` filter from the client
// and puts `alimiter` last; the engine-independent DSP core in
// lightplay_core is the provable-ceiling implementation for Phase 2.
class MpvPlayer : public QObject {
    Q_OBJECT
public:
    explicit MpvPlayer(QObject* parent = nullptr);
    ~MpvPlayer() override;

    // Load libmpv and create the handle embedded in a native window.
    // wid is the HWND (Windows) of the video surface widget.
    bool initialise(qint64 wid, QString* errorOut = nullptr);
    [[nodiscard]] bool isInitialised() const noexcept { return handle_ != nullptr; }

    bool openFile(const QString& pathOrUrl);
    void play();
    void pause();
    void togglePause();
    void stop();
    void seekSeconds(double seconds, bool relative = false);
    void setVolumePercent(double percent);
    void setSpeed(double factor);
    [[nodiscard]] double speed() const;
    void setMuted(bool muted);
    [[nodiscard]] bool isMuted() const;

#ifdef LIGHTPLAY_HEADLESS_SMOKE
    [[nodiscard]] std::optional<experimental::DuckReceipt> testDuckReceipt() const;
    [[nodiscard]] quint64 testDuckEpoch() const noexcept { return testDuckEpoch_; }
    bool testRequestDuckRearm(quint64 epoch, double targetSeconds, const QString& rows = {});
    bool testTryDuckResume(quint64 epoch);
    bool testPublishDuck(quint64 epoch, qint64 seq, qint64 sealUs, const QString& rows);
#endif

    // Frame / chapter / loop control (QQ Player parity).
    void frameStep();
    void frameBackStep();
    void nextChapter();
    void previousChapter();
    void setLoopFile(bool loop);
    void setAbLoop(double startSeconds, double endSeconds);  // -1 clears a point
    void clearAbLoop();

    // Tracks. id <= 0 means "off" (mpv aid/sid/secondary-sid = no).
    struct TrackInfo {
        int id = 0;
        QString type;   // "audio", "sub", "video"
        QString title;
        QString language;
        QString codec;
        bool selected = false;
    };
    [[nodiscard]] QVector<TrackInfo> tracks() const;
    void setAudioTrack(int id);
    void setSubtitleTrack(int id);
    void setSecondarySubtitleTrack(int id);  // dual subtitles
    void addSubtitleFile(const QString& path);
    void addAudioFile(const QString& path);
    void setSubtitleVisible(bool visible);
    void setSubtitleDelaySeconds(double seconds);
    void setSecondarySubtitleDelaySeconds(double seconds);
    void setAudioDelaySeconds(double seconds);
    void setSubtitleScale(double scale);
    void setSubtitleFontSize(int points);
    // Subtitle styling (text subtitles; ASS needs ass-override to force).
    // Colour format: "#RRGGBB" (mpv sub-color / sub-border-color).
    void setSubtitleColor(const QString& hexColor);
    void setSubtitleBorderColor(const QString& hexColor);
    void setSubtitleBorderSize(double size);      // outline, 0..10
    void setSubtitleShadowOffset(double offset);  // 0..10
    void setSubtitleBold(bool bold);
    void setSubtitleFont(const QString& family);  // empty = mpv default
    void setSubtitlePosition(int percent);        // sub-pos, 0..150
    void setSubtitleAssOverride(bool force);
    // Subtitle charset: "auto" (uchardet) or a codepage ("cp1256",
    // "gbk", ...); "+cp1256" forces recoding. Applies to subtitles
    // loaded after the change (mpv sub-codepage).
    void setSubtitleCodepage(const QString& codepage);
    // HTTP proxy for streams ("http://host:port"); empty clears it.
    // Applies to streams opened after the change (mpv http-proxy).
    void setHttpProxy(const QString& proxyUrl);

    // Pre-analysis scan support: decode one segment [start, start+length)
    // of a local file to a WAV file with a SECOND libmpv handle
    // (vo=null, ao=pcm), so playback is never disturbed and no ffmpeg.exe
    // needs shipping - libmpv-2.dll is the only decoder in the bundle.
    // Segmented (caller uses ~60 s) so temp disk stays ~11 MB stereo
    // instead of ~1.4 GB for a whole 2 h film. audioTrackId <= 0 = auto.
    // cancelFlag (optional) is polled while decoding. Blocking: call
    // from a worker thread, never the UI thread.
    bool dumpAudioSegmentToWav(const QString& path, double startSeconds,
                               double lengthSeconds, int audioTrackId,
                               const QString& wavPath,
                               const std::atomic<bool>* cancelFlag,
                               QString* errorOut, bool preserveSourceLayout = false,
                               QString* timingReceipt = nullptr);

    // Transcode/trim/merge/GIF on a SECOND handle in mpv encoding
    // mode (options built+validated by lightplay_core encode_job).
    // Blocking: worker thread only. progress(0..100) may be empty;
    // cancelFlag polled. Inputs encode sequentially (merge). Returns
    // true only on clean EOF of every input.
    bool encodeFiles(const QStringList& inputs,
                     const QVector<QPair<QString, QString>>& options,
                     const std::atomic<bool>* cancelFlag,
                     const std::function<void(int)>& progress);

    // Video adjustments.
    void setAspectRatioOverride(const QString& ratio);  // "no", "16:9", ...
    void setRotationDegrees(int degrees);               // 0/90/180/270
    [[nodiscard]] int rotationDegrees() const;
    void setDeinterlace(bool enabled);
    // Optional clean-room sharpen/upscale GLSL shader, OFF by default
    // (zero cost when off; GPU-only when on).
    void setShaderUpscaling(bool enabled);
    // Mirror flip via labelled lavfi hflip/vflip filters. NOTE: a video
    // filter forces frame download from the GPU, so flip is the one
    // documented exception to the CPU<1% budget while it is on; it is
    // off by default and costs nothing when off.
    void setVideoFlip(bool horizontal, bool vertical);
    // Built-in mpv stats overlay (codec, fps, dropped frames, hwdec).
    bool toggleStatsOverlay();
    // brightness/contrast/saturation/gamma/hue, each -100..100.
    void setVideoAdjustment(const QString& name, int value);
    bool screenshotToFile(const QString& path, bool includeSubtitles = true);

    // Audio chain inside mpv (v1): EQ bands + dialogue downmix are lavfi
    // strings; gain riding updates the labelled volume filter; the ceiling
    // limiter is always the final filter. Rebuilding the chain resets
    // filter state, so callers apply changes at file-open / toggle time,
    // not per slider tick (EQ uses af-command for live updates).
    struct AudioSettings {
        bool levellingEnabled = false;
        bool ceilingEnabled = true;
        double ceilingDb = -12.0;
        bool eqEnabled = false;
        double eqGainDb[10] = {};
        double dialogueBoostDb = 0.0;
        // FxSound-style colouring extras: optional, OFF (0) by default,
        // never touch levelling/ceiling (pure-gain timbre rule).
        double bassGainDb = 0.0;
        double stereoWidener = 0.0;  // 0..1, stereo sources only
        double exciterAmount = 0.0;  // 0..1, lavfi aexciter
        double reverbAmount = 0.0;   // 0..1, lavfi aecho (ambience)
    };
    void applyAudioSettings(const AudioSettings& settings);
    // Ride the pre-analysis / realtime gain envelope (dB, <= 0 for ducking).
    bool setRidingGainDb(double gainDb);

    // Web resolver tier: point mpv's ytdl hook at the verified,
    // download-on-first-use yt-dlp binary and cap quality (bandwidth
    // budget). jsRuntime is "deno"/"node"/"quickjs" when detected on
    // PATH (full YouTube support), empty otherwise.
    void setYtDlpPath(const QString& path, const QString& jsRuntime);
    void setWebQualityHeight(int maxHeight);

    void setMinimised(bool minimised);  // throttles event polling
    [[nodiscard]] double positionSeconds() const;
    [[nodiscard]] double durationSeconds() const;
    [[nodiscard]] bool isPaused() const;

signals:
    void positionChanged(double seconds);
    void durationChanged(double seconds);
    void playbackFinished();
    void fileLoaded();
    void pausedChanged(bool paused);
    void errorOccurred(const QString& message);

private:
#ifdef LIGHTPLAY_HEADLESS_SMOKE
    bool testHoldDuckTimeline();
    quint64 testDuckEpoch_ = 1;
    bool testDuckHeld_ = false;
    bool testWasMuted_ = false;
    int testSeekBarrier_ = 0;
    double testSeekTarget_ = 0.0;
    QString testSeekRows_;
    [[nodiscard]] QByteArray testDuckLabel() const;
#endif
    void pollEvents();
    bool command(const char* args[]);
    bool setOption(const char* name, const char* value);
    bool setPropertyDouble(const char* name, double value);
    bool setPropertyString(const char* name, const QString& value);
    [[nodiscard]] QString propertyString(const char* name) const;
    [[nodiscard]] double propertyDouble(const char* name, double fallback) const;
    [[nodiscard]] bool propertyFlag(const char* name, bool fallback) const;

    QLibrary* library_ = nullptr;
    mpv_handle* handle_ = nullptr;
    QTimer pollTimer_;
    AudioSettings audioSettings_;
    double volumePercent_ = 100.0;
    double ridingGainDb_ = 0.0;
    [[nodiscard]] double filterGain(double ridingDb) const;
    bool flipHorizontal_ = false;
    bool flipVertical_ = false;
    double lastPosition_ = -1.0;
    double lastDuration_ = -1.0;
    bool lastPaused_ = true;
    bool minimised_ = false;
};

} // namespace lightplay::player
