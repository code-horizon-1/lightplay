#pragma once

#include <QObject>
#include <QString>
#include <QTimer>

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
    };
    void applyAudioSettings(const AudioSettings& settings);
    // Ride the pre-analysis / realtime gain envelope (dB, <= 0 for ducking).
    void setRidingGainDb(double gainDb);

    [[nodiscard]] double positionSeconds() const;
    [[nodiscard]] double durationSeconds() const;
    [[nodiscard]] bool isPaused() const;

signals:
    void positionChanged(double seconds);
    void durationChanged(double seconds);
    void playbackFinished();
    void errorOccurred(const QString& message);

private:
    void pollEvents();
    bool command(const char* args[]);
    bool setOption(const char* name, const char* value);
    bool setPropertyDouble(const char* name, double value);
    bool setPropertyString(const char* name, const QString& value);

    QLibrary* library_ = nullptr;
    mpv_handle* handle_ = nullptr;
    QTimer pollTimer_;
    AudioSettings audioSettings_;
    double lastPosition_ = -1.0;
    double lastDuration_ = -1.0;
};

} // namespace lightplay::player
