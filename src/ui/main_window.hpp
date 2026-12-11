#pragma once

#include "player/mpv_player.hpp"

#include <QMainWindow>
#include <QMessageBox>
#include <QStringList>

#include "lightplay/analysis/event_map.hpp"
#include "lightplay/analysis/realtime.hpp"

#include <atomic>
#include <memory>
#include <mutex>

class QAction;
class QDockWidget;
class QLabel;
class QListWidget;
class QMenu;
class QProgressBar;
class QNetworkAccessManager;
class QThread;
class QPushButton;
class QSlider;
class QWidget;

namespace lightplay::ui {

class AudioSettingsPanel;
class WaveformWidget;

// Main window: native video surface (HWND child for libmpv), transport
// controls, seek bar, playlist dock, optional waveform (hidden by
// default), and the audio settings panel. All user-visible strings go
// through tr() and the layout uses Qt's direction-aware layouts, so
// Arabic RTL works by setting the application layout direction.
//
// Feature-parity scope (user, 2026-12-11): ALL QQ Player features in
// this new clean-room build. See docs/FEATURE_PARITY.md for the honest
// done/partial/todo checklist.
class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    void openFile(const QString& pathOrUrl);
    void openFiles(const QStringList& paths);

protected:
    void showEvent(QShowEvent* event) override;
    void changeEvent(QEvent* event) override;
    void closeEvent(QCloseEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    bool nativeEvent(const QByteArray& eventType, void* message,
                     qintptr* result) override;

private:
    void buildUi();
    void buildMenus();
    void ensurePlayerInitialised();
    void updateTimeLabel();
    [[nodiscard]] static QString formatTime(double seconds);
    [[nodiscard]] static bool isSubtitleFile(const QString& path);
    [[nodiscard]] static bool isPlaylistFile(const QString& path);
    [[nodiscard]] static bool isMediaFile(const QString& path);

    // Playlist
    void addToPlaylist(const QStringList& paths, bool playFirst);
    void addFolderToPlaylist(const QString& folder, bool playFirst);
    void playPlaylistIndex(int index);
    void playNext(bool fromEndOfFile);
    void playPrevious();
    void refreshPlaylistWidget();
    void loadPlaylistFile(const QString& path);
    void savePlaylistFile(const QString& path);
    void removeSelectedPlaylistItems();
    void clearPlaylist();

    // Persistence (QSettings): recent files, resume position, volume,
    // mute, speed, window geometry, last playlist.
    void loadSettings();
    void saveSettings();
    void rememberRecent(const QString& pathOrUrl);
    void rebuildRecentMenu();
    void saveResumePosition();
    [[nodiscard]] double savedResumePosition(const QString& path) const;
    void clearResumePosition(const QString& path);

    // Dynamic menus (rebuilt when a file loads / tracks change).
    void rebuildTrackMenus();
    void fillTrackMenu(QMenu* menu, const QString& type, bool secondary);

    // Pre-analysis scan pipeline (segmented libmpv decode -> streaming
    // analyser -> cache -> riding gain + real waveform peaks).
    void maybeStartPreAnalysis();
    // Realtime mode: progressive segment scan ahead of the playhead
    // feeding RealtimePlanner (2 s look-ahead ducking, pure gain).
    void maybeStartRealtime();
    void cancelRealtime();
    // Web resolver: download-on-first-use yt-dlp (pinned + SHA-256
    // verified), then open. Direct streams/local files skip this.
    void ensureYtDlpThenOpen(const QString& url);
    // Online subtitles (OpenSubtitles, user's own API key).
    void searchOnlineSubtitles();
    // Speech -> Arabic text subtitles via Gemini (user's own key).
    void translateSpeechToArabic();
    void learnSubtitleStyle();
    // Check-only signed-update flow + in-app media library.
    void checkForUpdates();
    void showMediaLibrary();
    void cancelPreAnalysis(bool resumePlayback = true);
    bool expandZipToPlaylist(const QString& path, bool playFirst);
    void applyPreAnalysisResult(analysis::PreAnalysisResult result,
                                const QString& forPath);
    void updateRidingGain(double positionSeconds);
    [[nodiscard]] QString preAnalysisCachePath(const QString& path,
                                               int audioTrackId) const;
    bool loadPreAnalysisCache(const QString& cachePath,
                              analysis::PreAnalysisResult& out) const;
    void pruneAnalysisCache(const QString& cacheDir) const;
    void savePreAnalysisCache(const QString& cachePath,
                              const analysis::PreAnalysisResult& result) const;

    // Tools: transcode/trim/merge/GIF via second libmpv handle.
    void runEncodeTool(int preset, bool mergePlaylist);
    void toggleFullscreen();
    void toggleMiniMode();
    void applySubtitleStyle();
    void applyVideoFlip();
    void setBorderless(bool on);
    void takeScreenshot();
    void setSpeedAndRemember(double factor);
    void showStatus(const QString& message);
    // Alert with a translated OK button (Qt's own dialog buttons are
    // only translated when qtbase_<lang>.qm is shipped, which we do not).
    void showAlert(QMessageBox::Icon icon, const QString& text);

    player::MpvPlayer player_;
    QWidget* videoSurface_ = nullptr;
    WaveformWidget* waveform_ = nullptr;
    AudioSettingsPanel* audioPanel_ = nullptr;
    QDockWidget* playlistDock_ = nullptr;
    QListWidget* playlistWidget_ = nullptr;
    QPushButton* playPauseButton_ = nullptr;
    QPushButton* muteButton_ = nullptr;
    QSlider* seekSlider_ = nullptr;
    QSlider* volumeSlider_ = nullptr;
    QLabel* timeLabel_ = nullptr;
    QMenu* recentMenu_ = nullptr;
    QMenu* audioTrackMenu_ = nullptr;
    QMenu* subtitleTrackMenu_ = nullptr;
    QMenu* secondarySubtitleMenu_ = nullptr;
    QAction* subtitleVisibleAction_ = nullptr;
    QAction* deinterlaceAction_ = nullptr;
    QAction* loopFileAction_ = nullptr;
    QAction* loopPlaylistAction_ = nullptr;
    QAction* shuffleAction_ = nullptr;
    QAction* miniModeAction_ = nullptr;
    QAction* borderlessAction_ = nullptr;

    QStringList playlist_;
    QStringList recentFiles_;
    QString currentPath_;
    int currentIndex_ = -1;
    bool playerInitialised_ = false;
    bool seekSliderHeld_ = false;
    bool suppressAutoAdvance_ = false;
    bool miniMode_ = false;
    double durationSeconds_ = 0.0;
    double pendingResumeSeconds_ = 0.0;
    double subtitleDelaySeconds_ = 0.0;
    double audioDelaySeconds_ = 0.0;
    double subtitleScale_ = 1.0;
    // Subtitle style (persisted, applied on player init + on change).
    QString subtitleColor_ = QStringLiteral("#FFFFFF");
    double subtitleBorderSize_ = 3.0;
    int subtitlePosition_ = 100;
    bool subtitleBold_ = false;
    bool subtitleAssOverride_ = false;
    QString subtitleFont_;
    bool flipHorizontal_ = false;
    bool flipVertical_ = false;
    bool borderless_ = false;
    double abLoopStart_ = -1.0;
    qint64 lastResumeSaveMs_ = 0;
    QProgressBar* scanProgress_ = nullptr;
    std::shared_ptr<std::atomic<bool>> scanCancel_;
    QThread* scanThread_ = nullptr;
    QString scanPath_;
    bool scanResumeAfter_ = false;
    bool hasPreAnalysis_ = false;
    bool pendingRescan_ = false;
    analysis::PreAnalysisResult preAnalysis_;
    double lastRidingGainDb_ = 0.0;
    QString subtitleCodepage_ = QStringLiteral("auto");
    QString httpProxy_;
    std::shared_ptr<std::atomic<bool>> realtimeCancel_;
    QThread* realtimeThread_ = nullptr;
    QString realtimePath_;
    bool pendingRealtime_ = false;
    std::mutex realtimeMutex_;
    std::unique_ptr<analysis::RealtimePlanner> realtimePlanner_;
    std::atomic<double> playheadSeconds_{0.0};
    QNetworkAccessManager* network_ = nullptr;
    std::shared_ptr<std::atomic<bool>> encodeCancel_;
    QThread* encodeThread_ = nullptr;
    std::shared_ptr<std::atomic<bool>> geminiCancel_;
    QThread* geminiThread_ = nullptr;
};

} // namespace lightplay::ui
