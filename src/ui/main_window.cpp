#include "ui/main_window.hpp"

#include "ui/audio_settings_panel.hpp"
#include "ui/theme.hpp"
#include "ui/waveform_widget.hpp"

#include "lightplay/archive/zip_listing.hpp"
#include "lightplay/tools/encode_job.hpp"
#include "lightplay/net/ytdlp_resolver.hpp"
#include "lightplay/subtitles/opensubtitles.hpp"
#include "lightplay/subtitles/gemini_translate.hpp"
#include "lightplay/net/update_check.hpp"
#include "lightplay/security/security.hpp"
#include "lightplay/resource/budgets.hpp"

#include <QAction>
#include <QActionGroup>
#include <QCloseEvent>
#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QDir>
#include <QDesktopServices>
#include <QDialog>
#include <QDirIterator>
#include <QEvent>
#include <QEventLoop>
#include <QDockWidget>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDialog>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenuBar>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QMimeData>
#include <QProgressBar>
#include <QProgressDialog>
#include <QPushButton>
#include <QRandomGenerator>
#include <QSettings>
#include <QSlider>
#include <QSplitter>
#include <QStringConverter>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTextStream>
#include <QThread>
#include <QTimer>
#include <QUuid>
#include <QApplication>
#include <QGuiApplication>
#include <QScreen>
#include <QUrl>
#include <QVBoxLayout>

#if 0  // BISECT round2 CI
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif
#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>

namespace lightplay::ui {
namespace {

const QStringList& mediaExtensions() {
    static const QStringList extensions = {
        QStringLiteral("mkv"), QStringLiteral("mp4"), QStringLiteral("avi"),
        QStringLiteral("mov"), QStringLiteral("webm"), QStringLiteral("m4v"),
        QStringLiteral("mpg"), QStringLiteral("mpeg"), QStringLiteral("ts"),
        QStringLiteral("m2ts"), QStringLiteral("wmv"), QStringLiteral("flv"),
        QStringLiteral("3gp"), QStringLiteral("ogv"), QStringLiteral("mp3"),
        QStringLiteral("flac"), QStringLiteral("wav"), QStringLiteral("ogg"),
        QStringLiteral("opus"), QStringLiteral("m4a"), QStringLiteral("aac"),
        QStringLiteral("wma"), QStringLiteral("ape"), QStringLiteral("mka")};
    return extensions;
}

QString resumeKey(const QString& path) {
    const QByteArray hash = QCryptographicHash::hash(
        QFileInfo(path).absoluteFilePath().toUtf8(), QCryptographicHash::Sha1);
    return QString::fromLatin1(hash.toHex());
}

bool isUrl(const QString& pathOrUrl) {
    return pathOrUrl.startsWith(QStringLiteral("http://")) ||
           pathOrUrl.startsWith(QStringLiteral("https://")) ||
           pathOrUrl.startsWith(QStringLiteral("rtmp://")) ||
           pathOrUrl.startsWith(QStringLiteral("rtsp://")) ||
           pathOrUrl.startsWith(QStringLiteral("archive://"));
}

bool isZipFile(const QString& path) {
    return QFileInfo(path).suffix().compare(QStringLiteral("zip"),
                                            Qt::CaseInsensitive) == 0;
}

// mpv archive://<archive>|<entry>: the archive path must be URL-escaped
// for %, | and ~ (mpv manual / demux_libarchive mp_url_escape).
QString archiveEntryUrl(const QString& archivePath, const QString& entry) {
    // Both sides escaped; traversal/control entries rejected (core).
    return QString::fromStdString(security::archiveEntryUrl(
        QFileInfo(archivePath).absoluteFilePath().toStdString(),
        entry.toStdString()));
}


// Stream one dumped WAV segment into the analyser in bounded chunks.
// Supports PCM 16/24/32-bit int and 32-bit float, incl. WAVE_FORMAT_
// EXTENSIBLE (ao=pcm writes plain WAV; format tag read from fmt chunk).
bool feedWavSegment(
    QFile& file,
    const std::function<void(const float*, std::size_t)>& sink,
    std::size_t& channelsOut, double& sampleRateOut) {
    const auto readExact = [&file](char* dst, qint64 n) {
        return file.read(dst, n) == n;
    };
    char header[12];
    if (!readExact(header, 12) || std::memcmp(header, "RIFF", 4) != 0 ||
        std::memcmp(header + 8, "WAVE", 4) != 0) {
        return false;
    }
    int formatTag = 0;
    int channels = 0;
    int sampleRate = 0;
    int bitsPerSample = 0;
    bool haveFmt = false;
    while (!file.atEnd()) {
        char chunkHeader[8];
        if (!readExact(chunkHeader, 8)) {
            return false;
        }
        std::uint32_t chunkSize = 0;
        std::memcpy(&chunkSize, chunkHeader + 4, 4);
        if (std::memcmp(chunkHeader, "fmt ", 4) == 0) {
            QByteArray fmt = file.read(chunkSize);
            if (fmt.size() < 16) {
                return false;
            }
            std::memcpy(&formatTag, fmt.constData(), 2);
            std::memcpy(&channels, fmt.constData() + 2, 2);
            std::memcpy(&sampleRate, fmt.constData() + 4, 4);
            std::memcpy(&bitsPerSample, fmt.constData() + 14, 2);
            if (formatTag == 0xFFFE && fmt.size() >= 40) {  // extensible
                std::memcpy(&formatTag, fmt.constData() + 24, 2);
            }
            haveFmt = channels > 0 && sampleRate > 0;
            if (chunkSize % 2 == 1) {
                file.seek(file.pos() + 1);
            }
        } else if (std::memcmp(chunkHeader, "data", 4) == 0) {
            if (!haveFmt) {
                return false;
            }
            channelsOut = static_cast<std::size_t>(channels);
            sampleRateOut = static_cast<double>(sampleRate);
            const int bytesPerSample = bitsPerSample / 8;
            if (bytesPerSample <= 0) {
                return false;
            }
            const qint64 frameBytes = static_cast<qint64>(bytesPerSample) * channels;
            qint64 remaining = chunkSize;
            std::vector<float> pcm;
            pcm.reserve(262144);
            while (remaining > 0) {
                const qint64 want = std::min<qint64>(remaining, 1 << 20);
                const QByteArray raw = file.read(want - want % frameBytes);
                if (raw.isEmpty()) {
                    break;
                }
                remaining -= raw.size();
                const std::size_t frames =
                    static_cast<std::size_t>(raw.size() / frameBytes);
                pcm.resize(frames * static_cast<std::size_t>(channels));
                for (std::size_t i = 0; i < pcm.size(); ++i) {
                    const char* src = raw.constData() + i * bytesPerSample;
                    float value = 0.0f;
                    if (formatTag == 3 && bitsPerSample == 32) {
                        std::memcpy(&value, src, 4);
                    } else if (bitsPerSample == 16) {
                        std::int16_t v = 0;
                        std::memcpy(&v, src, 2);
                        value = v / 32768.0f;
                    } else if (bitsPerSample == 24) {
                        std::int32_t v = static_cast<std::uint8_t>(src[0]) |
                                         (static_cast<std::uint8_t>(src[1]) << 8) |
                                         (static_cast<std::int8_t>(src[2]) << 16);
                        value = static_cast<float>(v) / 8388608.0f;
                    } else if (bitsPerSample == 32) {
                        std::int32_t v = 0;
                        std::memcpy(&v, src, 4);
                        value = static_cast<float>(v / 2147483648.0);
                    } else {
                        return false;
                    }
                    pcm[i] = value;
                }
                sink(pcm.data(), frames);
            }
            return true;
        } else {
            file.seek(file.pos() + chunkSize + (chunkSize % 2));
        }
    }
    return false;
}

}  // namespace

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    setWindowTitle(tr("LightPlay"));
    resize(1100, 680);
    setAcceptDrops(true);
    buildUi();
    buildMenus();
    loadSettings();
    audioPanel_->setPreAnalysisEnabled(
        QSettings().value(QStringLiteral("audio/preAnalysis"), false).toBool());
    audioPanel_->setRealtimeEnabled(
        QSettings().value(QStringLiteral("audio/realtime"), false).toBool());

    connect(&player_, &player::MpvPlayer::positionChanged, this,
            [this](double seconds) {
                if (!seekSliderHeld_ && durationSeconds_ > 0.0) {
                    seekSlider_->setValue(
                        static_cast<int>(seconds / durationSeconds_ * 10000.0));
                }
                waveform_->setPositionSeconds(seconds);
                playheadSeconds_.store(seconds);
                updateRidingGain(seconds);
                updateTimeLabel();
                const qint64 now = QDateTime::currentMSecsSinceEpoch();
                if (now - lastResumeSaveMs_ > 5000) {
                    lastResumeSaveMs_ = now;
                    saveResumePosition();
                }
            });
    connect(&player_, &player::MpvPlayer::durationChanged, this,
            [this](double seconds) {
                durationSeconds_ = seconds;
                waveform_->setDurationSeconds(seconds);
                if (seconds > 0.0) {
                    maybeStartPreAnalysis();  // duration may arrive late
                    maybeStartRealtime();
                }
                updateTimeLabel();
            });
    connect(&player_, &player::MpvPlayer::pausedChanged, this,
            [this](bool paused) {
                playPauseButton_->setText(paused ? tr("Play") : tr("Pause"));
            });
#if 0  // BISECT round2 CI
    connect(qGuiApp, &QGuiApplication::screenRemoved, this,
            [this](QScreen*) {
                // Display/HDMI unplug: never leave the window off-screen.
                if (QScreen* screen = QGuiApplication::primaryScreen()) {
                    const QRect avail = screen->availableGeometry();
                    if (!avail.intersects(frameGeometry())) {
                        resize(std::min(width(), avail.width()),
                               std::min(height(), avail.height()));
                        move(avail.topLeft());
                    }
                }
                if (isFullScreen()) showNormal();
            });
#endif
    connect(&player_, &player::MpvPlayer::fileLoaded, this, [this] {
        rebuildTrackMenus();
        maybeStartPreAnalysis();
        maybeStartRealtime();
        if (pendingResumeSeconds_ > 1.0) {
            player_.seekSeconds(pendingResumeSeconds_);
            showStatus(tr("Resumed at %1").arg(formatTime(pendingResumeSeconds_)));
            pendingResumeSeconds_ = 0.0;
        }
    });
    connect(&player_, &player::MpvPlayer::playbackFinished, this, [this] {
        if (!currentPath_.isEmpty() && !isUrl(currentPath_)) {
            clearResumePosition(currentPath_);
        }
        if (suppressAutoAdvance_) {
            suppressAutoAdvance_ = false;
            return;
        }
        playNext(true);
    });
    connect(&player_, &player::MpvPlayer::errorOccurred, this,
            [this](const QString& message) {
                showAlert(QMessageBox::Warning, message);
            });
    connect(audioPanel_, &AudioSettingsPanel::settingsChanged, this,
            [this](const player::MpvPlayer::AudioSettings& settings) {
                player_.applyAudioSettings(settings);
                lastRidingGainDb_ = 0.0;  // chain rebuild resets @ride
                updateRidingGain(player_.positionSeconds());
            });
    connect(audioPanel_, &AudioSettingsPanel::preAnalysisToggled, this,
            [this](bool enabled) {
                QSettings().setValue(QStringLiteral("audio/preAnalysis"),
                                     enabled);
                if (enabled) {
                    maybeStartPreAnalysis();
                } else {
                    cancelPreAnalysis();
                    hasPreAnalysis_ = false;
                    player_.setRidingGainDb(0.0);
                    lastRidingGainDb_ = 0.0;
                    audioPanel_->setPreAnalysisStatus(QString());
                }
            });
    connect(audioPanel_, &AudioSettingsPanel::realtimeToggled, this,
            [this](bool enabled) {
                QSettings().setValue(QStringLiteral("audio/realtime"), enabled);
                if (enabled) {
                    maybeStartRealtime();
                } else {
                    cancelRealtime();
                    player_.setRidingGainDb(0.0);
                    lastRidingGainDb_ = 0.0;
                }
            });
    connect(waveform_, &WaveformWidget::seekRequested, this,
            [this](double seconds) { player_.seekSeconds(seconds); });
}

MainWindow::~MainWindow() {
    // Join the scan worker before members die: it captures `this` and
    // uses player_'s libmpv symbols. Cancellation is polled every
    // 250 ms in the dump loop, so this wait is short.
    cancelPreAnalysis(false);
    if (scanThread_ != nullptr && scanThread_->isRunning()) {
        scanThread_->wait();
    }
    cancelRealtime();
    if (realtimeThread_ != nullptr && realtimeThread_->isRunning()) {
        realtimeThread_->wait();
    }
    if (encodeCancel_ != nullptr) {
        encodeCancel_->store(true);
    }
    if (encodeThread_ != nullptr && encodeThread_->isRunning()) {
        encodeThread_->wait();
    }
    if (geminiCancel_ != nullptr) {
        geminiCancel_->store(true);
    }
    if (geminiThread_ != nullptr && geminiThread_->isRunning()) {
        geminiThread_->wait();
    }
}

bool MainWindow::isSubtitleFile(const QString& path) {
    static const QStringList extensions = {
        QStringLiteral("srt"), QStringLiteral("ass"), QStringLiteral("ssa"),
        QStringLiteral("vtt"), QStringLiteral("smi"), QStringLiteral("sub"),
        QStringLiteral("sbv"), QStringLiteral("ttml")};
    return extensions.contains(QFileInfo(path).suffix().toLower());
}

bool MainWindow::isPlaylistFile(const QString& path) {
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QStringLiteral("m3u") || suffix == QStringLiteral("m3u8") ||
           suffix == QStringLiteral("pls");
}

bool MainWindow::isMediaFile(const QString& path) {
    return mediaExtensions().contains(QFileInfo(path).suffix().toLower());
}

void MainWindow::buildUi() {
    auto* central = new QWidget(this);
    auto* root = new QVBoxLayout(central);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    auto* splitter = new QSplitter(Qt::Horizontal, central);
    videoSurface_ = new QWidget(splitter);
    videoSurface_->setAttribute(Qt::WA_NativeWindow);
    videoSurface_->setAttribute(Qt::WA_DontCreateNativeAncestors);
    QPalette videoPalette = videoSurface_->palette();
    videoPalette.setColor(QPalette::Window, Qt::black);
    videoSurface_->setPalette(videoPalette);
    videoSurface_->setAutoFillBackground(true);
    videoSurface_->setMinimumSize(480, 270);

    audioPanel_ = new AudioSettingsPanel(splitter);
    audioPanel_->setMaximumWidth(340);
    splitter->addWidget(videoSurface_);
    splitter->addWidget(audioPanel_);
    splitter->setStretchFactor(0, 1);
    root->addWidget(splitter, 1);

    waveform_ = new WaveformWidget(central);
    waveform_->setVisible(false);  // optional, off by default
    root->addWidget(waveform_);

    // Transport bar. Media controls keep left-to-right order even in an
    // RTL interface (professional-player convention: seek/volume grow
    // to the right, previous/play/next keep their spatial meaning, and
    // the time readout stays LTR). Menus, docks and panels mirror.
    auto* transport = new QWidget(central);
    transport->setLayoutDirection(Qt::LeftToRight);
    auto* transportLayout = new QHBoxLayout(transport);
    auto* previousButton = new QPushButton(tr("|<"), transport);
    previousButton->setToolTip(tr("Previous in playlist"));
    playPauseButton_ = new QPushButton(tr("Play"), transport);
    auto* stopButton = new QPushButton(tr("Stop"), transport);
    auto* nextButton = new QPushButton(tr(">|"), transport);
    nextButton->setToolTip(tr("Next in playlist"));
    auto* backButton = new QPushButton(tr("-10s"), transport);
    auto* forwardButton = new QPushButton(tr("+10s"), transport);
    seekSlider_ = new QSlider(Qt::Horizontal, transport);
    seekSlider_->setLayoutDirection(Qt::LeftToRight);
    seekSlider_->setRange(0, 10000);
    timeLabel_ = new QLabel(QStringLiteral("00:00 / 00:00"), transport);
    muteButton_ = new QPushButton(tr("Mute"), transport);
    volumeSlider_ = new QSlider(Qt::Horizontal, transport);
    volumeSlider_->setLayoutDirection(Qt::LeftToRight);
    volumeSlider_->setRange(0, 130);
    volumeSlider_->setValue(100);
    volumeSlider_->setMaximumWidth(120);
    volumeSlider_->setToolTip(tr("Volume"));
    auto* fullscreenButton = new QPushButton(tr("Full"), transport);
    fullscreenButton->setToolTip(tr("Fullscreen (F)"));

    transportLayout->addWidget(previousButton);
    transportLayout->addWidget(playPauseButton_);
    transportLayout->addWidget(stopButton);
    transportLayout->addWidget(nextButton);
    transportLayout->addWidget(backButton);
    transportLayout->addWidget(forwardButton);
    transportLayout->addWidget(seekSlider_, 1);
    transportLayout->addWidget(timeLabel_);
    transportLayout->addWidget(muteButton_);
    transportLayout->addWidget(volumeSlider_);
    transportLayout->addWidget(fullscreenButton);
    root->addWidget(transport);
    setCentralWidget(central);

    connect(previousButton, &QPushButton::clicked, this,
            [this] { playPrevious(); });
    connect(nextButton, &QPushButton::clicked, this, [this] { playNext(false); });
    connect(playPauseButton_, &QPushButton::clicked, this, [this] {
        ensurePlayerInitialised();
        if (currentPath_.isEmpty() && !playlist_.isEmpty()) {
            playPlaylistIndex(0);
            return;
        }
        player_.togglePause();
    });
    connect(stopButton, &QPushButton::clicked, this, [this] {
        suppressAutoAdvance_ = true;
        saveResumePosition();
        player_.stop();
    });
    connect(backButton, &QPushButton::clicked, this,
            [this] { player_.seekSeconds(-10.0, true); });
    connect(forwardButton, &QPushButton::clicked, this,
            [this] { player_.seekSeconds(10.0, true); });
    connect(seekSlider_, &QSlider::sliderPressed, this,
            [this] { seekSliderHeld_ = true; });
    connect(seekSlider_, &QSlider::sliderReleased, this, [this] {
        seekSliderHeld_ = false;
        if (durationSeconds_ > 0.0) {
            player_.seekSeconds(seekSlider_->value() / 10000.0 * durationSeconds_);
        }
    });
    connect(volumeSlider_, &QSlider::valueChanged, this, [this](int value) {
        player_.setVolumePercent(static_cast<double>(value));
        QSettings().setValue(QStringLiteral("player/volume"), value);
    });
    connect(muteButton_, &QPushButton::clicked, this, [this] {
        const bool muted = !player_.isMuted();
        player_.setMuted(muted);
        muteButton_->setText(muted ? tr("Unmute") : tr("Mute"));
        QSettings().setValue(QStringLiteral("player/muted"), muted);
    });
    connect(fullscreenButton, &QPushButton::clicked, this,
            [this] { toggleFullscreen(); });

    // Playlist dock (right side; toggleable, QQ-Player-style list).
    playlistDock_ = new QDockWidget(tr("Playlist"), this);
    playlistDock_->setObjectName(QStringLiteral("playlistDock"));
    auto* dockBody = new QWidget(playlistDock_);
    auto* dockLayout = new QVBoxLayout(dockBody);
    playlistWidget_ = new QListWidget(dockBody);
    playlistWidget_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    dockLayout->addWidget(playlistWidget_, 1);
    auto* dockButtons = new QHBoxLayout();
    auto* addFilesButton = new QPushButton(tr("Add files"), dockBody);
    auto* addFolderButton = new QPushButton(tr("Add folder"), dockBody);
    auto* removeButton = new QPushButton(tr("Remove"), dockBody);
    auto* clearButton = new QPushButton(tr("Clear"), dockBody);
    dockButtons->addWidget(addFilesButton);
    dockButtons->addWidget(addFolderButton);
    dockButtons->addWidget(removeButton);
    dockButtons->addWidget(clearButton);
    dockLayout->addLayout(dockButtons);
    playlistDock_->setWidget(dockBody);
    addDockWidget(Qt::RightDockWidgetArea, playlistDock_);

    connect(playlistWidget_, &QListWidget::itemDoubleClicked, this,
            [this](QListWidgetItem* item) {
                playPlaylistIndex(playlistWidget_->row(item));
            });
    connect(addFilesButton, &QPushButton::clicked, this, [this] {
        const QStringList paths = QFileDialog::getOpenFileNames(
            this, tr("Add media files"), QString(),
            tr("Media files (*.mkv *.mp4 *.avi *.mov *.webm *.mp3 *.flac "
               "*.wav *.m3u *.m3u8 *.pls *.zip *.rar *.7z);;All files (*)"));
        addToPlaylist(paths, false);
    });
    connect(addFolderButton, &QPushButton::clicked, this, [this] {
        const QString folder =
            QFileDialog::getExistingDirectory(this, tr("Add folder"));
        if (!folder.isEmpty()) {
            addFolderToPlaylist(folder, false);
        }
    });
    connect(removeButton, &QPushButton::clicked, this,
            [this] { removeSelectedPlaylistItems(); });
    connect(clearButton, &QPushButton::clicked, this,
            [this] { clearPlaylist(); });

    scanProgress_ = new QProgressBar(this);
    scanProgress_->setRange(0, 100);
    scanProgress_->setMaximumWidth(220);
    scanProgress_->setVisible(false);
    statusBar()->addPermanentWidget(scanProgress_);
    statusBar()->showMessage(tr("Ready"));
}

void MainWindow::buildMenus() {
    {
        QSettings settings;
        subtitleColor_ = settings
                             .value(QStringLiteral("subtitle/color"),
                                    QStringLiteral("#FFFFFF"))
                             .toString();
        subtitleBorderSize_ =
            settings.value(QStringLiteral("subtitle/borderSize"), 3.0)
                .toDouble();
        subtitlePosition_ =
            settings.value(QStringLiteral("subtitle/position"), 100).toInt();
        subtitleBold_ =
            settings.value(QStringLiteral("subtitle/bold"), false).toBool();
        subtitleAssOverride_ =
            settings.value(QStringLiteral("subtitle/assOverride"), false)
                .toBool();
        subtitleFont_ =
            settings.value(QStringLiteral("subtitle/font")).toString();
        subtitleScale_ =
            settings.value(QStringLiteral("subtitle/scale"), 1.0).toDouble();
        flipHorizontal_ =
            settings.value(QStringLiteral("video/flipHorizontal"), false)
                .toBool();
        flipVertical_ =
            settings.value(QStringLiteral("video/flipVertical"), false)
                .toBool();
        subtitleCodepage_ =
            settings.value(QStringLiteral("subtitle/codepage"),
                           QStringLiteral("auto"))
                .toString();
        httpProxy_ =
            settings.value(QStringLiteral("network/httpProxy")).toString();
    }
    QMenu* fileMenu = menuBar()->addMenu(tr("&File"));
    QAction* openAction = fileMenu->addAction(tr("&Open file(s)..."));
    openAction->setShortcut(QKeySequence::Open);
    connect(openAction, &QAction::triggered, this, [this] {
        const QStringList paths = QFileDialog::getOpenFileNames(
            this, tr("Open media file"), QString(),
            tr("Media files (*.mkv *.mp4 *.avi *.mov *.webm *.mp3 *.flac "
               "*.wav);;Playlists (*.m3u *.m3u8 *.pls);;All files (*)"));
        openFiles(paths);
    });
    QAction* openFolderAction = fileMenu->addAction(tr("Open &folder..."));
    connect(openFolderAction, &QAction::triggered, this, [this] {
        const QString folder =
            QFileDialog::getExistingDirectory(this, tr("Open folder"));
        if (!folder.isEmpty()) {
            addFolderToPlaylist(folder, true);
        }
    });
    QAction* openUrlAction = fileMenu->addAction(tr("Open &URL / stream..."));
    connect(openUrlAction, &QAction::triggered, this, [this] {
        bool ok = false;
        const QString url = QInputDialog::getText(
            this, tr("Open URL"), tr("Stream or page URL:"), QLineEdit::Normal,
            QSettings().value(QStringLiteral("player/lastUrl")).toString(),
            &ok);
        if (ok && !url.trimmed().isEmpty()) {
            QSettings().setValue(QStringLiteral("player/lastUrl"),
                                 url.trimmed());
            openFile(url.trimmed());
        }
    });
    recentMenu_ = fileMenu->addMenu(tr("Recent files"));
    fileMenu->addSeparator();
    QAction* loadPlaylistAction = fileMenu->addAction(tr("Load playlist..."));
    connect(loadPlaylistAction, &QAction::triggered, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("Load playlist"), QString(),
            tr("Playlists (*.m3u *.m3u8 *.pls);;All files (*)"));
        if (!path.isEmpty()) {
            loadPlaylistFile(path);
        }
    });
    QAction* savePlaylistAction = fileMenu->addAction(tr("Save playlist..."));
    connect(savePlaylistAction, &QAction::triggered, this, [this] {
        const QString path = QFileDialog::getSaveFileName(
            this, tr("Save playlist"), QStringLiteral("playlist.m3u8"),
            tr("M3U playlist (*.m3u8 *.m3u)"));
        if (!path.isEmpty()) {
            savePlaylistFile(path);
        }
    });
    fileMenu->addSeparator();
    QAction* screenshotAction = fileMenu->addAction(tr("Take screenshot"));
    screenshotAction->setShortcut(Qt::Key_S);
    connect(screenshotAction, &QAction::triggered, this,
            [this] { takeScreenshot(); });
    fileMenu->addSeparator();
    QAction* proxyAction = fileMenu->addAction(tr("Proxy settings..."));
    connect(proxyAction, &QAction::triggered, this, [this] {
        bool ok = false;
        const QString proxy = QInputDialog::getText(
            this, tr("Proxy settings"),
            tr("HTTP proxy URL (empty = no proxy):"), QLineEdit::Normal,
            httpProxy_, &ok);
        if (!ok) {
            return;
        }
        const QString trimmed = proxy.trimmed();
        if (!security::validProxyUrl(trimmed.toStdString())) {
            showAlert(QMessageBox::Warning,
                      tr("Proxy must start with http://, https:// or socks5://"));
            return;
        }
        httpProxy_ = trimmed;
        QSettings().setValue(QStringLiteral("network/httpProxy"), httpProxy_);
        ensurePlayerInitialised();
        player_.setHttpProxy(httpProxy_);
        showStatus(httpProxy_.isEmpty()
                       ? tr("Proxy off")
                       : tr("Proxy set (applies to newly opened streams)"));
    });
    fileMenu->addSeparator();
    QAction* quitAction = fileMenu->addAction(tr("&Quit"));
    quitAction->setShortcut(QKeySequence::Quit);
    connect(quitAction, &QAction::triggered, this, &QWidget::close);

    QMenu* playbackMenu = menuBar()->addMenu(tr("&Playback"));
    QAction* playPauseAction = playbackMenu->addAction(tr("Play / pause"));
    connect(playPauseAction, &QAction::triggered, this, [this] {
        ensurePlayerInitialised();
        player_.togglePause();
    });
    QAction* nextAction = playbackMenu->addAction(tr("Next"));
    nextAction->setShortcut(Qt::Key_PageDown);
    connect(nextAction, &QAction::triggered, this, [this] { playNext(false); });
    QAction* previousAction = playbackMenu->addAction(tr("Previous"));
    previousAction->setShortcut(Qt::Key_PageUp);
    connect(previousAction, &QAction::triggered, this,
            [this] { playPrevious(); });
    playbackMenu->addSeparator();
    QMenu* speedMenu = playbackMenu->addMenu(tr("Playback speed"));
    auto* speedGroup = new QActionGroup(this);
    speedGroup->setExclusive(true);
    const double speeds[] = {0.25, 0.5, 0.75, 1.0, 1.25, 1.5, 2.0, 3.0, 4.0};
    for (const double speed : speeds) {
        QAction* action = speedMenu->addAction(
            tr("%1x").arg(speed, 0, 'g', 3));
        action->setCheckable(true);
        action->setChecked(speed == 1.0);
        action->setData(speed);
        speedGroup->addAction(action);
        connect(action, &QAction::triggered, this,
                [this, speed] { setSpeedAndRemember(speed); });
    }
    playbackMenu->addSeparator();
    QAction* frameStepAction = playbackMenu->addAction(tr("Frame step"));
    frameStepAction->setShortcut(Qt::Key_Period);
    connect(frameStepAction, &QAction::triggered, this,
            [this] { player_.frameStep(); });
    QAction* frameBackAction = playbackMenu->addAction(tr("Frame step back"));
    frameBackAction->setShortcut(Qt::Key_Comma);
    connect(frameBackAction, &QAction::triggered, this,
            [this] { player_.frameBackStep(); });
    QAction* nextChapterAction = playbackMenu->addAction(tr("Next chapter"));
    connect(nextChapterAction, &QAction::triggered, this,
            [this] { player_.nextChapter(); });
    QAction* previousChapterAction =
        playbackMenu->addAction(tr("Previous chapter"));
    connect(previousChapterAction, &QAction::triggered, this,
            [this] { player_.previousChapter(); });
    playbackMenu->addSeparator();
    QAction* abLoopAction = playbackMenu->addAction(tr("A-B loop: set point"));
    abLoopAction->setShortcut(Qt::Key_L);
    connect(abLoopAction, &QAction::triggered, this, [this] {
        const double position = player_.positionSeconds();
        if (abLoopStart_ < 0.0) {
            abLoopStart_ = position;
            player_.setAbLoop(abLoopStart_, -1.0);
            showStatus(tr("A-B loop start: %1").arg(formatTime(position)));
        } else {
            player_.setAbLoop(abLoopStart_, position);
            showStatus(tr("A-B loop: %1 - %2")
                           .arg(formatTime(abLoopStart_), formatTime(position)));
            abLoopStart_ = -1.0;
        }
    });
    QAction* clearAbAction = playbackMenu->addAction(tr("A-B loop: clear"));
    connect(clearAbAction, &QAction::triggered, this, [this] {
        abLoopStart_ = -1.0;
        player_.clearAbLoop();
    });
    loopFileAction_ = playbackMenu->addAction(tr("Loop current file"));
    loopFileAction_->setCheckable(true);
    connect(loopFileAction_, &QAction::toggled, this,
            [this](bool on) { player_.setLoopFile(on); });
    loopPlaylistAction_ = playbackMenu->addAction(tr("Loop playlist"));
    loopPlaylistAction_->setCheckable(true);
    shuffleAction_ = playbackMenu->addAction(tr("Shuffle playlist"));
    shuffleAction_->setCheckable(true);

    QMenu* audioMenu = menuBar()->addMenu(tr("&Audio"));
    audioTrackMenu_ = audioMenu->addMenu(tr("Audio track"));
    QAction* muteAction = audioMenu->addAction(tr("Mute"));
    muteAction->setShortcut(Qt::Key_M);
    connect(muteAction, &QAction::triggered, this,
            [this] { muteButton_->click(); });
    audioMenu->addSeparator();
    QAction* audioDelayPlus = audioMenu->addAction(tr("Audio delay +0.1 s"));
    connect(audioDelayPlus, &QAction::triggered, this, [this] {
        audioDelaySeconds_ += 0.1;
        player_.setAudioDelaySeconds(audioDelaySeconds_);
        showStatus(tr("Audio delay: %1 s").arg(audioDelaySeconds_, 0, 'f', 1));
    });
    QAction* audioDelayMinus = audioMenu->addAction(tr("Audio delay -0.1 s"));
    connect(audioDelayMinus, &QAction::triggered, this, [this] {
        audioDelaySeconds_ -= 0.1;
        player_.setAudioDelaySeconds(audioDelaySeconds_);
        showStatus(tr("Audio delay: %1 s").arg(audioDelaySeconds_, 0, 'f', 1));
    });
    QAction* audioDelayReset = audioMenu->addAction(tr("Audio delay reset"));
    connect(audioDelayReset, &QAction::triggered, this, [this] {
        audioDelaySeconds_ = 0.0;
        player_.setAudioDelaySeconds(0.0);
    });

    QMenu* subtitleMenu = menuBar()->addMenu(tr("&Subtitles"));
    subtitleTrackMenu_ = subtitleMenu->addMenu(tr("Subtitle track"));
    secondarySubtitleMenu_ = subtitleMenu->addMenu(tr("Second subtitle track"));
    subtitleVisibleAction_ = subtitleMenu->addAction(tr("Show subtitles"));
    subtitleVisibleAction_->setCheckable(true);
    subtitleVisibleAction_->setChecked(false);  // off by default (user spec)
    subtitleVisibleAction_->setShortcut(Qt::Key_V);
    connect(subtitleVisibleAction_, &QAction::toggled, this,
            [this](bool visible) { player_.setSubtitleVisible(visible); });
    QAction* loadSubtitleAction =
        subtitleMenu->addAction(tr("Load subtitle file..."));
    connect(loadSubtitleAction, &QAction::triggered, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("Load subtitle file"), QString(),
            tr("Subtitles (*.srt *.ass *.ssa *.vtt *.smi *.sub);;All files (*)"));
        if (!path.isEmpty()) {
            ensurePlayerInitialised();
            player_.addSubtitleFile(path);
            subtitleVisibleAction_->setChecked(true);
            QTimer::singleShot(400, this, [this] { rebuildTrackMenus(); });
        }
    });
    QAction* onlineSubsAction =
        subtitleMenu->addAction(tr("Search subtitles online..."));
    connect(onlineSubsAction, &QAction::triggered, this,
            [this] { searchOnlineSubtitles(); });
    QAction* geminiAction = subtitleMenu->addAction(
        tr("Translate speech to Arabic subtitles (Gemini)..."));
    connect(geminiAction, &QAction::triggered, this,
            [this] { translateSpeechToArabic(); });
    QAction* styleAction = subtitleMenu->addAction(
        tr("Learn subtitle style from OCR/SRT file..."));
    connect(styleAction, &QAction::triggered, this,
            [this] { learnSubtitleStyle(); });
    subtitleMenu->addSeparator();
    QAction* subDelayPlus = subtitleMenu->addAction(tr("Subtitle delay +0.1 s"));
    subDelayPlus->setShortcut(Qt::Key_X);
    connect(subDelayPlus, &QAction::triggered, this, [this] {
        subtitleDelaySeconds_ += 0.1;
        player_.setSubtitleDelaySeconds(subtitleDelaySeconds_);
        showStatus(
            tr("Subtitle delay: %1 s").arg(subtitleDelaySeconds_, 0, 'f', 1));
    });
    QAction* subDelayMinus = subtitleMenu->addAction(tr("Subtitle delay -0.1 s"));
    subDelayMinus->setShortcut(Qt::Key_Z);
    connect(subDelayMinus, &QAction::triggered, this, [this] {
        subtitleDelaySeconds_ -= 0.1;
        player_.setSubtitleDelaySeconds(subtitleDelaySeconds_);
        showStatus(
            tr("Subtitle delay: %1 s").arg(subtitleDelaySeconds_, 0, 'f', 1));
    });
    QAction* subDelayReset = subtitleMenu->addAction(tr("Subtitle delay reset"));
    connect(subDelayReset, &QAction::triggered, this, [this] {
        subtitleDelaySeconds_ = 0.0;
        player_.setSubtitleDelaySeconds(0.0);
    });
    QAction* subBigger = subtitleMenu->addAction(tr("Subtitle size +"));
    connect(subBigger, &QAction::triggered, this, [this] {
        subtitleScale_ = std::min(5.0, subtitleScale_ + 0.1);
        player_.setSubtitleScale(subtitleScale_);
    });
    QAction* subSmaller = subtitleMenu->addAction(tr("Subtitle size -"));
    connect(subSmaller, &QAction::triggered, this, [this] {
        subtitleScale_ = std::max(0.1, subtitleScale_ - 0.1);
        QSettings().setValue(QStringLiteral("subtitle/scale"),
                             subtitleScale_);
        player_.setSubtitleScale(subtitleScale_);
    });
    subtitleMenu->addSeparator();
    QMenu* subStyleMenu = subtitleMenu->addMenu(tr("Subtitle style"));
    QMenu* subColourMenu = subStyleMenu->addMenu(tr("Text colour"));
    auto* subColourGroup = new QActionGroup(this);
    subColourGroup->setExclusive(true);
    const QVector<QPair<QString, QString>> subColours = {
        {tr("White"), QStringLiteral("#FFFFFF")},
        {tr("Yellow"), QStringLiteral("#FFFF00")},
        {tr("Cyan"), QStringLiteral("#00FFFF")},
        {tr("Green"), QStringLiteral("#00FF00")},
        {tr("Orange"), QStringLiteral("#FFA500")}};
    for (const auto& colour : subColours) {
        QAction* action = subColourMenu->addAction(colour.first);
        action->setCheckable(true);
        action->setChecked(colour.second == subtitleColor_);
        subColourGroup->addAction(action);
        const QString hex = colour.second;
        connect(action, &QAction::triggered, this, [this, hex] {
            subtitleColor_ = hex;
            QSettings().setValue(QStringLiteral("subtitle/color"), hex);
            applySubtitleStyle();
        });
    }
    QAction* subOutlinePlus =
        subStyleMenu->addAction(tr("Outline thicker"));
    connect(subOutlinePlus, &QAction::triggered, this, [this] {
        subtitleBorderSize_ = std::min(10.0, subtitleBorderSize_ + 0.5);
        QSettings().setValue(QStringLiteral("subtitle/borderSize"),
                             subtitleBorderSize_);
        applySubtitleStyle();
        showStatus(tr("Subtitle outline: %1").arg(subtitleBorderSize_));
    });
    QAction* subOutlineMinus =
        subStyleMenu->addAction(tr("Outline thinner"));
    connect(subOutlineMinus, &QAction::triggered, this, [this] {
        subtitleBorderSize_ = std::max(0.0, subtitleBorderSize_ - 0.5);
        QSettings().setValue(QStringLiteral("subtitle/borderSize"),
                             subtitleBorderSize_);
        applySubtitleStyle();
        showStatus(tr("Subtitle outline: %1").arg(subtitleBorderSize_));
    });
    QAction* subPosUp = subStyleMenu->addAction(tr("Move subtitles up"));
    connect(subPosUp, &QAction::triggered, this, [this] {
        subtitlePosition_ = std::max(0, subtitlePosition_ - 2);
        QSettings().setValue(QStringLiteral("subtitle/position"),
                             subtitlePosition_);
        applySubtitleStyle();
    });
    QAction* subPosDown =
        subStyleMenu->addAction(tr("Move subtitles down"));
    connect(subPosDown, &QAction::triggered, this, [this] {
        subtitlePosition_ = std::min(150, subtitlePosition_ + 2);
        QSettings().setValue(QStringLiteral("subtitle/position"),
                             subtitlePosition_);
        applySubtitleStyle();
    });
    QAction* subBoldAction = subStyleMenu->addAction(tr("Bold text"));
    subBoldAction->setCheckable(true);
    subBoldAction->setChecked(subtitleBold_);
    connect(subBoldAction, &QAction::toggled, this, [this](bool on) {
        subtitleBold_ = on;
        QSettings().setValue(QStringLiteral("subtitle/bold"), on);
        applySubtitleStyle();
    });
    QAction* subFontAction = subStyleMenu->addAction(tr("Font..."));
    connect(subFontAction, &QAction::triggered, this, [this] {
        bool ok = false;
        const QFont font = QFontDialog::getFont(&ok, QFont(), this,
                                                tr("Subtitle font"));
        if (ok) {
            subtitleFont_ = font.family();
            QSettings().setValue(QStringLiteral("subtitle/font"),
                                 subtitleFont_);
            applySubtitleStyle();
            showStatus(tr("Subtitle font: %1").arg(subtitleFont_));
        }
    });
    QAction* subAssAction =
        subStyleMenu->addAction(tr("Apply style to ASS subtitles"));
    subAssAction->setCheckable(true);
    subAssAction->setChecked(subtitleAssOverride_);
    connect(subAssAction, &QAction::toggled, this, [this](bool on) {
        subtitleAssOverride_ = on;
        QSettings().setValue(QStringLiteral("subtitle/assOverride"), on);
        applySubtitleStyle();
    });
    QAction* subStyleReset = subStyleMenu->addAction(tr("Reset style"));
    connect(subStyleReset, &QAction::triggered, this, [this] {
        subtitleColor_ = QStringLiteral("#FFFFFF");
        subtitleBorderSize_ = 3.0;
        subtitlePosition_ = 100;
        subtitleBold_ = false;
        subtitleAssOverride_ = false;
        subtitleFont_.clear();
        subtitleScale_ = 1.0;
        QSettings settings;
        settings.remove(QStringLiteral("subtitle/color"));
        settings.remove(QStringLiteral("subtitle/borderSize"));
        settings.remove(QStringLiteral("subtitle/position"));
        settings.remove(QStringLiteral("subtitle/bold"));
        settings.remove(QStringLiteral("subtitle/assOverride"));
        settings.remove(QStringLiteral("subtitle/font"));
        settings.remove(QStringLiteral("subtitle/scale"));
        applySubtitleStyle();
        showStatus(tr("Subtitle style reset"));
    });

    QMenu* subEncodingMenu = subtitleMenu->addMenu(tr("Subtitle encoding"));
    auto* subEncodingGroup = new QActionGroup(this);
    subEncodingGroup->setExclusive(true);
    const QVector<QPair<QString, QString>> subEncodings = {
        {QStringLiteral("auto"), tr("Auto-detect")},
        {QStringLiteral("utf-8"), QStringLiteral("UTF-8")},
        {QStringLiteral("cp1256"), tr("Windows-1256 (Arabic)")},
        {QStringLiteral("+cp1256"), tr("Force Windows-1256 (Arabic)")},
        {QStringLiteral("gbk"), QStringLiteral("GBK")},
        {QStringLiteral("big5"), QStringLiteral("Big5")},
        {QStringLiteral("shift_jis"), QStringLiteral("Shift-JIS")},
        {QStringLiteral("cp1252"), QStringLiteral("Windows-1252")},
        {QStringLiteral("koi8-r"), QStringLiteral("KOI8-R")}};
    for (const auto& encoding : subEncodings) {
        QAction* action = subEncodingMenu->addAction(encoding.second);
        action->setCheckable(true);
        action->setChecked(encoding.first == subtitleCodepage_);
        subEncodingGroup->addAction(action);
        const QString codepage = encoding.first;
        connect(action, &QAction::triggered, this, [this, codepage] {
            subtitleCodepage_ = codepage;
            QSettings().setValue(QStringLiteral("subtitle/codepage"), codepage);
            ensurePlayerInitialised();
            player_.setSubtitleCodepage(codepage);
            showStatus(tr("Subtitle encoding: %1 (reload subtitle to apply)")
                           .arg(codepage));
        });
    }

    QMenu* videoMenu = menuBar()->addMenu(tr("&Video"));
    QMenu* aspectMenu = videoMenu->addMenu(tr("Aspect ratio"));
    auto* aspectGroup = new QActionGroup(this);
    aspectGroup->setExclusive(true);
    const QStringList aspects = {QStringLiteral("no"), QStringLiteral("16:9"),
                                 QStringLiteral("4:3"), QStringLiteral("21:9"),
                                 QStringLiteral("2.35:1"), QStringLiteral("1:1")};
    for (const QString& aspect : aspects) {
        QAction* action = aspectMenu->addAction(
            aspect == QStringLiteral("no") ? tr("Default") : aspect);
        action->setCheckable(true);
        action->setChecked(aspect == QStringLiteral("no"));
        aspectGroup->addAction(action);
        connect(action, &QAction::triggered, this,
                [this, aspect] { player_.setAspectRatioOverride(aspect); });
    }
    QAction* rotateAction = videoMenu->addAction(tr("Rotate 90 degrees"));
    rotateAction->setShortcut(Qt::Key_R);
    connect(rotateAction, &QAction::triggered, this, [this] {
        player_.setRotationDegrees(player_.rotationDegrees() + 90);
    });
    QAction* rotateResetAction = videoMenu->addAction(tr("Reset rotation"));
    connect(rotateResetAction, &QAction::triggered, this,
            [this] { player_.setRotationDegrees(0); });
    deinterlaceAction_ = videoMenu->addAction(tr("Deinterlace"));
    deinterlaceAction_->setCheckable(true);
    deinterlaceAction_->setShortcut(Qt::Key_D);
    connect(deinterlaceAction_, &QAction::toggled, this,
            [this](bool on) { player_.setDeinterlace(on); });
    QAction* flipHAction = videoMenu->addAction(tr("Flip horizontal (mirror)"));
    flipHAction->setCheckable(true);
    flipHAction->setChecked(flipHorizontal_);
    connect(flipHAction, &QAction::toggled, this, [this](bool on) {
        flipHorizontal_ = on;
        QSettings().setValue(QStringLiteral("video/flipHorizontal"), on);
        applyVideoFlip();
        if (on) {
            showStatus(tr("Mirror on (uses extra CPU while active)"));
        }
    });
    QAction* flipVAction = videoMenu->addAction(tr("Flip vertical"));
    flipVAction->setCheckable(true);
    flipVAction->setChecked(flipVertical_);
    connect(flipVAction, &QAction::toggled, this, [this](bool on) {
        flipVertical_ = on;
        QSettings().setValue(QStringLiteral("video/flipVertical"), on);
        applyVideoFlip();
    });
    QAction* shaderAction =
        videoMenu->addAction(tr("Sharpen / upscale shader (GPU, optional)"));
    shaderAction->setCheckable(true);
    shaderAction->setChecked(
        QSettings().value(QStringLiteral("video/shaderUpscaling"), false).toBool());
    connect(shaderAction, &QAction::toggled, this, [this](bool on) {
        QSettings().setValue(QStringLiteral("video/shaderUpscaling"), on);
        ensurePlayerInitialised();
        player_.setShaderUpscaling(on);
        if (on) {
            showStatus(tr("Shader on (uses GPU while active)"));
        }
    });
    videoMenu->addSeparator();
    const QVector<QPair<QString, QString>> adjustments = {
        {QStringLiteral("brightness"), tr("Brightness")},
        {QStringLiteral("contrast"), tr("Contrast")},
        {QStringLiteral("saturation"), tr("Saturation")},
        {QStringLiteral("gamma"), tr("Gamma")}};
    for (const auto& adjustment : adjustments) {
        const QString name = adjustment.first;
        const QString label = adjustment.second;
        QAction* plus = videoMenu->addAction(tr("%1 +5").arg(label));
        connect(plus, &QAction::triggered, this, [this, name, label] {
            QSettings settings;
            const QString key = QStringLiteral("video/") + name;
            const int value = std::min(100, settings.value(key, 0).toInt() + 5);
            settings.setValue(key, value);
            player_.setVideoAdjustment(name, value);
            showStatus(tr("%1: %2").arg(label).arg(value));
        });
        QAction* minus = videoMenu->addAction(tr("%1 -5").arg(label));
        connect(minus, &QAction::triggered, this, [this, name, label] {
            QSettings settings;
            const QString key = QStringLiteral("video/") + name;
            const int value = std::max(-100, settings.value(key, 0).toInt() - 5);
            settings.setValue(key, value);
            player_.setVideoAdjustment(name, value);
            showStatus(tr("%1: %2").arg(label).arg(value));
        });
    }
    QAction* resetAdjustments =
        videoMenu->addAction(tr("Reset video adjustments"));
    connect(resetAdjustments, &QAction::triggered, this, [this, adjustments] {
        QSettings settings;
        for (const auto& adjustment : adjustments) {
            settings.setValue(QStringLiteral("video/") + adjustment.first, 0);
            player_.setVideoAdjustment(adjustment.first, 0);
        }
    });

    QMenu* toolsMenu = menuBar()->addMenu(tr("&Tools"));
    const QVector<QPair<QString, int>> encodeActions = {
        {tr("Convert to MP4 (H.264)..."), 0},
        {tr("Convert to MKV (H.265)..."), 1},
        {tr("Convert to WebM (VP9)..."), 2},
        {tr("Extract audio as MP3..."), 3},
        {tr("Make GIF clip..."), 4},
        {tr("Trim clip (fast, keyframe cut)..."), 5}};
    for (const auto& item : encodeActions) {
        QAction* action = toolsMenu->addAction(item.first);
        const int preset = item.second;
        connect(action, &QAction::triggered, this,
                [this, preset] { runEncodeTool(preset, false); });
    }
    toolsMenu->addSeparator();
    QAction* mergeAction =
        toolsMenu->addAction(tr("Merge playlist files into one MKV..."));
    connect(mergeAction, &QAction::triggered, this,
            [this] { runEncodeTool(1, true); });

    QMenu* viewMenu = menuBar()->addMenu(tr("&View"));
    QAction* fullscreenAction = viewMenu->addAction(tr("Fullscreen"));
    fullscreenAction->setShortcut(Qt::Key_F);
    connect(fullscreenAction, &QAction::triggered, this,
            [this] { toggleFullscreen(); });
    miniModeAction_ = viewMenu->addAction(tr("Mini mode"));
    miniModeAction_->setCheckable(true);
    connect(miniModeAction_, &QAction::toggled, this,
            [this](bool on) {
                if (on != miniMode_) {
                    toggleMiniMode();
                }
            });
    QAction* alwaysOnTopAction = viewMenu->addAction(tr("Always on top"));
    alwaysOnTopAction->setCheckable(true);
    connect(alwaysOnTopAction, &QAction::toggled, this, [this](bool on) {
        setWindowFlag(Qt::WindowStaysOnTopHint, on);
        show();
    });
    QAction* statsAction = viewMenu->addAction(tr("Playback statistics"));
    statsAction->setShortcut(Qt::Key_I);
    connect(statsAction, &QAction::triggered, this, [this] {
        ensurePlayerInitialised();
        player_.toggleStatsOverlay();
    });
    QMenu* opacityMenu = viewMenu->addMenu(tr("Window opacity"));
    auto* opacityGroup = new QActionGroup(this);
    opacityGroup->setExclusive(true);
    const double savedOpacity =
        QSettings().value(QStringLiteral("view/opacity"), 1.0).toDouble();
    for (const int percent : {100, 90, 80, 70}) {
        QAction* action =
            opacityMenu->addAction(tr("%1%").arg(percent));
        action->setCheckable(true);
        action->setChecked(
            percent == static_cast<int>(savedOpacity * 100.0 + 0.5));
        opacityGroup->addAction(action);
        connect(action, &QAction::triggered, this, [this, percent] {
            const double opacity = percent / 100.0;
            setWindowOpacity(opacity);
            QSettings().setValue(QStringLiteral("view/opacity"), opacity);
        });
    }
    borderlessAction_ = viewMenu->addAction(tr("Borderless window"));
    borderlessAction_->setCheckable(true);
    connect(borderlessAction_, &QAction::toggled, this,
            [this](bool on) { setBorderless(on); });
    viewMenu->addSeparator();
    viewMenu->addAction(playlistDock_->toggleViewAction());
    QAction* audioPanelAction = viewMenu->addAction(tr("Audio settings panel"));
    audioPanelAction->setCheckable(true);
    audioPanelAction->setChecked(true);
    connect(audioPanelAction, &QAction::toggled, this,
            [this](bool visible) { audioPanel_->setVisible(visible); });
    QAction* waveformAction = viewMenu->addAction(tr("Show audio &waveform"));
    waveformAction->setCheckable(true);
    waveformAction->setChecked(false);  // optional, off by default
    connect(waveformAction, &QAction::toggled, this, [this](bool visible) {
        waveform_->setVisible(visible);
        if (visible && !hasPreAnalysis_) {
            showStatus(tr("Enable pre-analysis to see the real waveform"));
            maybeStartPreAnalysis();
        }
    });
    viewMenu->addSeparator();
    QMenu* languageMenu = viewMenu->addMenu(tr("Language"));
    auto* languageGroup = new QActionGroup(this);
    languageGroup->setExclusive(true);
    const QString savedLanguage =
        QSettings().value(QStringLiteral("ui/language"),
                          QStringLiteral("auto"))
            .toString();
    const QVector<QPair<QString, QString>> languages = {
        {QStringLiteral("auto"), tr("Auto (system)")},
        {QStringLiteral("en"), QStringLiteral("English")},
        {QStringLiteral("ar"), QStringLiteral("العربية")}};
    for (const auto& language : languages) {
        QAction* action = languageMenu->addAction(language.second);
        action->setCheckable(true);
        action->setChecked(language.first == savedLanguage);
        languageGroup->addAction(action);
        const QString code = language.first;
        connect(action, &QAction::triggered, this, [this, code] {
            QSettings settings;
            if (settings.value(QStringLiteral("ui/language"),
                               QStringLiteral("auto"))
                    .toString() == code) {
                return;
            }
            settings.setValue(QStringLiteral("ui/language"), code);
            // Layout direction + translator are applied at startup, so a
            // restart keeps every widget consistent (no half-mirrored UI).
            showAlert(QMessageBox::Information,
                      tr("Language will change after restarting LightPlay."));
        });
    }

    QMenu* themeMenu = viewMenu->addMenu(tr("Theme"));
    auto* themeGroup = new QActionGroup(this);
    themeGroup->setExclusive(true);
    const bool savedLight = lightTheme();
    for (const auto& item : {QPair<QString, QString>{QStringLiteral("dark"), tr("Dark")},
                             QPair<QString, QString>{QStringLiteral("light"), tr("Light")}}) {
        QAction* action = themeMenu->addAction(item.second);
        action->setCheckable(true);
        action->setChecked((item.first == QStringLiteral("light")) == savedLight);
        themeGroup->addAction(action);
        const QString code = item.first;
        connect(action, &QAction::triggered, this, [this, code] {
            const bool light = code == QStringLiteral("light");
            setLightTheme(light);
            QApplication::setPalette(makePalette(theme()));
            waveform_->update();
            QSettings().setValue(QStringLiteral("ui/theme"), code);
        });
    }

    QAction* libraryAction = viewMenu->addAction(tr("Media library..."));
    connect(libraryAction, &QAction::triggered, this,
            [this] { showMediaLibrary(); });

    QMenu* helpMenu = menuBar()->addMenu(tr("&Help"));
    QAction* crashAction = helpMenu->addAction(
        tr("Save local crash dump (opt-in, never uploaded)"));
    crashAction->setCheckable(true);
    crashAction->setChecked(
        QSettings().value(QStringLiteral("privacy/crashDumps"), false).toBool());
    connect(crashAction, &QAction::toggled, this, [this](bool on) {
        QSettings().setValue(QStringLiteral("privacy/crashDumps"), on);
        showStatus(tr("Crash dump setting applies after restarting LightPlay."));
    });
    QAction* splashAction = helpMenu->addAction(tr("Show splash screen at startup"));
    splashAction->setCheckable(true);
    splashAction->setChecked(
        QSettings().value(QStringLiteral("ui/splash"), true).toBool());
    connect(splashAction, &QAction::toggled, this, [](bool on) {
        QSettings().setValue(QStringLiteral("ui/splash"), on);
    });
    QAction* updateAction = helpMenu->addAction(tr("Check for updates..."));
    connect(updateAction, &QAction::triggered, this,
            [this] { checkForUpdates(); });

    rebuildTrackMenus();
    rebuildRecentMenu();
}

void MainWindow::runEncodeTool(int preset, bool mergePlaylist) {
    ensurePlayerInitialised();
    if (!playerInitialised_) {
        return;
    }
    if (encodeThread_ != nullptr) {
        showStatus(tr("A conversion is already running"));
        return;
    }
    QStringList inputs;
    if (mergePlaylist) {
        for (const QString& path : playlist_) {
            if (!isUrl(path) && isMediaFile(path)) {
                inputs.append(path);
            }
        }
        if (inputs.size() < 2) {
            showAlert(QMessageBox::Warning,
                      tr("Add at least two local files to the playlist first."));
            return;
        }
    } else {
        if (currentPath_.isEmpty() || isUrl(currentPath_)) {
            showAlert(QMessageBox::Warning,
                      tr("Open a local file first."));
            return;
        }
        inputs.append(currentPath_);
    }
    tools::EncodeJob job;
    job.preset = static_cast<tools::EncodePreset>(preset);
    for (const QString& input : inputs) {
        job.inputs.push_back(input.toStdString());
    }
    // Trim bounds for single-file tools (GIF requires a bounded clip).
    if (!mergePlaylist && preset != 3) {
        bool okStart = false;
        const double start = QInputDialog::getDouble(
            this, tr("Trim"), tr("Start (seconds):"),
            std::max(0.0, player_.positionSeconds()), 0.0, 86400.0, 1,
            &okStart);
        if (!okStart) {
            return;
        }
        bool okEnd = false;
        const double defaultEnd =
            preset == 4 ? start + 8.0
                        : (durationSeconds_ > start ? durationSeconds_ : 0.0);
        const double end = QInputDialog::getDouble(
            this, tr("Trim"), tr("End (seconds, 0 = to the end):"),
            defaultEnd, 0.0, 86400.0, 1, &okEnd);
        if (!okEnd) {
            return;
        }
        job.startSeconds = start;
        job.endSeconds = end > 0.0 ? end : -1.0;
    }
    const QString extension =
        QString::fromLatin1(tools::presetExtension(job.preset));
    const QString suggested =
        QFileInfo(inputs.first()).completeBaseName() +
        (mergePlaylist ? QStringLiteral("-merged") : QStringLiteral("-converted")) +
        extension;
    const QString output = QFileDialog::getSaveFileName(
        this, tr("Save converted file"), suggested,
        tr("Media files (*%1)").arg(extension));
    if (output.isEmpty()) {
        return;
    }
    job.outputPath = output.toStdString();
    const tools::EncodePlan plan = tools::planEncodeJob(job);
    if (!plan.valid) {
        showAlert(QMessageBox::Warning,
                  tr("This conversion is not possible: %1")
                      .arg(QString::fromStdString(plan.error)));
        return;
    }
    QVector<QPair<QString, QString>> options;
    for (const auto& option : plan.options) {
        options.append({QString::fromStdString(option.first),
                        QString::fromStdString(option.second)});
    }
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    encodeCancel_ = cancel;
    auto* progress = new QProgressDialog(
        tr("Converting... %1%").arg(0), tr("Cancel"), 0, 100, this);
    progress->setWindowModality(Qt::WindowModal);
    progress->setAutoClose(false);
    connect(progress, &QProgressDialog::canceled, this,
            [cancel] { cancel->store(true); });
    progress->show();
    encodeThread_ = QThread::create(
        [this, inputs, options, cancel, progress, output] {
            const bool ok = player_.encodeFiles(
                inputs, options, cancel.get(), [this, progress](int percent) {
                    QMetaObject::invokeMethod(
                        this,
                        [progress, percent] {
                            progress->setValue(percent);
                            progress->setLabelText(
                                tr("Converting... %1%").arg(percent));
                        },
                        Qt::QueuedConnection);
                });
            QMetaObject::invokeMethod(
                this,
                [this, progress, ok, cancel, output] {
                    progress->close();
                    progress->deleteLater();
                    encodeThread_->wait();
                    encodeThread_->deleteLater();
                    encodeThread_ = nullptr;
                    encodeCancel_.reset();
                    if (ok) {
                        showStatus(tr("Conversion finished: %1").arg(output));
                    } else if (cancel->load()) {
                        QFile::remove(output);
                        showStatus(tr("Conversion cancelled"));
                    } else {
                        showAlert(QMessageBox::Warning,
                                  tr("Conversion failed. The encoder for this "
                                     "format may be missing in this build."));
                    }
                },
                Qt::QueuedConnection);
        });
    encodeThread_->start();
}

void MainWindow::ensurePlayerInitialised() {
    if (playerInitialised_) {
        return;
    }
    QString error;
    const qint64 wid = static_cast<qint64>(videoSurface_->winId());
    playerInitialised_ = player_.initialise(wid, &error);
    if (!playerInitialised_) {
        showAlert(QMessageBox::Critical,
                  tr("The playback engine could not start.\n%1").arg(error));
        return;
    }
    player_.applyAudioSettings(audioPanel_->settings());
    QSettings settings;
    player_.setVolumePercent(
        static_cast<double>(settings.value(QStringLiteral("player/volume"), 100)
                                .toInt()));
    const bool muted =
        settings.value(QStringLiteral("player/muted"), false).toBool();
    player_.setMuted(muted);
    muteButton_->setText(muted ? tr("Unmute") : tr("Mute"));
    player_.setSpeed(
        settings.value(QStringLiteral("player/speed"), 1.0).toDouble());
    player_.setSubtitleVisible(false);  // subtitles off by default
    player_.setHttpProxy(httpProxy_);
    player_.setSubtitleCodepage(subtitleCodepage_);
    if (settings.value(QStringLiteral("video/shaderUpscaling"), false).toBool()) {
        player_.setShaderUpscaling(true);
    }
    applySubtitleStyle();
    applyVideoFlip();
}

void MainWindow::openFile(const QString& pathOrUrl) {
    if (isZipFile(pathOrUrl)) {
        playlist_.clear();
        expandZipToPlaylist(pathOrUrl, true);
        return;
    }
    if (isPlaylistFile(pathOrUrl)) {
        loadPlaylistFile(pathOrUrl);
        return;
    }
    if (isSubtitleFile(pathOrUrl) && !currentPath_.isEmpty()) {
        ensurePlayerInitialised();
        player_.addSubtitleFile(pathOrUrl);
        subtitleVisibleAction_->setChecked(true);
        QTimer::singleShot(400, this, [this] { rebuildTrackMenus(); });
        return;
    }
    saveResumePosition();
    ensurePlayerInitialised();
    if (!playerInitialised_) {
        return;
    }
    cancelPreAnalysis();
    cancelRealtime();
    hasPreAnalysis_ = false;
    waveform_->clear();
    if (net::needsResolver(pathOrUrl.toStdString())) {
        ensureYtDlpThenOpen(pathOrUrl);
        return;
    }
    currentPath_ = pathOrUrl;
    pendingResumeSeconds_ =
        isUrl(pathOrUrl) ? 0.0 : savedResumePosition(pathOrUrl);
    if (player_.openFile(pathOrUrl)) {
        setWindowTitle(tr("LightPlay — %1")
                           .arg(QFileInfo(pathOrUrl).fileName().isEmpty()
                                    ? pathOrUrl
                                    : QFileInfo(pathOrUrl).fileName()));
        rememberRecent(pathOrUrl);
        showStatus(tr("Playing: %1").arg(pathOrUrl));
    }
}

void MainWindow::openFiles(const QStringList& paths) {
    if (paths.isEmpty()) {
        return;
    }
    if (paths.size() == 1) {
        const QFileInfo info(paths.first());
        if (info.isDir()) {
            addFolderToPlaylist(paths.first(), true);
            return;
        }
        openFile(paths.first());
        if (isMediaFile(paths.first()) && !isZipFile(paths.first())) {
            playlist_ = paths;
            currentIndex_ = 0;
            refreshPlaylistWidget();
        }
        return;
    }
    addToPlaylist(paths, true);
}

bool MainWindow::expandZipToPlaylist(const QString& path, bool playFirst) {
    // Archive-as-playlist (QQ Player shipped UNRAR): list the ZIP
    // central directory in core (bounded RAM, nothing extracted) and
    // play entries via libmpv archive:// (libarchive inside mpv).
    // RAR/7z archives open directly in mpv, which expands them itself.
    std::vector<archive::ZipEntry> entries;
    if (!archive::listZipEntries(std::filesystem::path(path.toStdWString()),
                                 entries)) {
        showStatus(tr("No playable media found in archive: %1").arg(path));
        return false;
    }
    QStringList urls;
    bool skippedEncrypted = false;
    for (const auto& entry : entries) {
        if (entry.isDirectory) continue;
        const QString name = QString::fromUtf8(entry.name);
        if (!isMediaFile(name)) continue;
        if (entry.encrypted) { skippedEncrypted = true; continue; }
        urls.append(archiveEntryUrl(path, name));
    }
    if (urls.isEmpty()) {
        showStatus(tr("No playable media found in archive: %1").arg(path));
        return false;
    }
    const int firstNewIndex = static_cast<int>(playlist_.size());
    playlist_.append(urls);
    refreshPlaylistWidget();
    showStatus(tr("Archive: %1 media file(s) added").arg(urls.size()));
    if (skippedEncrypted) {
        showStatus(tr("Encrypted archive entries are skipped"));
    }
    if (playFirst) {
        playPlaylistIndex(firstNewIndex);
    }
    saveSettings();
    return true;
}

void MainWindow::addToPlaylist(const QStringList& paths, bool playFirst) {
    const int firstNewIndex = static_cast<int>(playlist_.size());
    for (const QString& path : paths) {
        if (isPlaylistFile(path)) {
            loadPlaylistFile(path);
        } else if (isZipFile(path)) {
            expandZipToPlaylist(path, false);
        } else if (QFileInfo(path).isDir()) {
            addFolderToPlaylist(path, false);
        } else {
            playlist_.append(path);
        }
    }
    refreshPlaylistWidget();
    if (playFirst && firstNewIndex < playlist_.size()) {
        playPlaylistIndex(firstNewIndex);
    }
    saveSettings();
}

void MainWindow::addFolderToPlaylist(const QString& folder, bool playFirst) {
    QStringList found;
    QDirIterator iterator(folder, QDir::Files,
                          QDirIterator::Subdirectories);
    while (iterator.hasNext() &&
           found.size() < static_cast<int>(resource::kFolderScanMaxEntries)) {
        const QString path = iterator.next();
        if (isMediaFile(path)) {
            found.append(path);
        }
    }
    found.sort(Qt::CaseInsensitive);
    if (found.isEmpty()) {
        showStatus(tr("No media files found in %1").arg(folder));
        return;
    }
    const int firstNewIndex = static_cast<int>(playlist_.size());
    playlist_.append(found);
    refreshPlaylistWidget();
    showStatus(tr("Added %1 files from folder").arg(found.size()));
    if (playFirst) {
        playPlaylistIndex(firstNewIndex);
    }
    saveSettings();
}

void MainWindow::playPlaylistIndex(int index) {
    if (index < 0 || index >= playlist_.size()) {
        return;
    }
    currentIndex_ = index;
    refreshPlaylistWidget();
    openFile(playlist_.at(index));
}

void MainWindow::playNext(bool fromEndOfFile) {
    if (playlist_.isEmpty()) {
        return;
    }
    if (shuffleAction_ != nullptr && shuffleAction_->isChecked() &&
        playlist_.size() > 1) {
        int next = currentIndex_;
        while (next == currentIndex_) {
            next = static_cast<int>(QRandomGenerator::global()->bounded(
                static_cast<quint32>(playlist_.size())));
        }
        playPlaylistIndex(next);
        return;
    }
    const int next = currentIndex_ + 1;
    if (next < playlist_.size()) {
        playPlaylistIndex(next);
    } else if (loopPlaylistAction_ != nullptr &&
               loopPlaylistAction_->isChecked()) {
        playPlaylistIndex(0);
    } else if (fromEndOfFile) {
        showStatus(tr("End of playlist"));
        playPauseButton_->setText(tr("Play"));
    }
}

void MainWindow::playPrevious() {
    if (playlist_.isEmpty()) {
        return;
    }
    if (player_.positionSeconds() > 3.0) {
        player_.seekSeconds(0.0);
        return;
    }
    const int previous = currentIndex_ - 1;
    if (previous >= 0) {
        playPlaylistIndex(previous);
    } else if (loopPlaylistAction_ != nullptr &&
               loopPlaylistAction_->isChecked()) {
        playPlaylistIndex(static_cast<int>(playlist_.size()) - 1);
    }
}

void MainWindow::refreshPlaylistWidget() {
    playlistWidget_->clear();
    for (int i = 0; i < playlist_.size(); ++i) {
        const QString& path = playlist_.at(i);
        QString label = QFileInfo(path).fileName();
        if (label.isEmpty()) {
            label = path;
        }
        if (i == currentIndex_) {
            label = QStringLiteral("> ") + label;
        }
        auto* item = new QListWidgetItem(label, playlistWidget_);
        item->setToolTip(path);
        item->setData(Qt::UserRole, path);
    }
    if (currentIndex_ >= 0 && currentIndex_ < playlistWidget_->count()) {
        playlistWidget_->setCurrentRow(currentIndex_);
    }
}

void MainWindow::loadPlaylistFile(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        showAlert(QMessageBox::Warning, tr("Could not read playlist: %1").arg(path));
        return;
    }
    if (file.size() > static_cast<qint64>(resource::kPlaylistFileMaxBytes)) {
        showAlert(QMessageBox::Warning, tr("Could not read playlist: %1").arg(path));
        return;  // hostile/huge playlist cap
    }
    const QDir baseDir = QFileInfo(path).absoluteDir();
    QStringList entries;
    // Core bounded parser: comments/#EXTVLCOPT ignored, unsafe
    // schemes (lavfi:/fd:/file:/...) dropped, entry/line caps.
    for (const std::string& raw : security::parsePlaylist(
             file.readAll().toStdString(), resource::kPlaylistMaxEntries)) {
        QString entry = QString::fromStdString(raw);
        if (!isUrl(entry) && QFileInfo(entry).isRelative()) {
            entry = baseDir.absoluteFilePath(entry);
        }
        entries.append(entry);
    }
    if (entries.isEmpty()) {
        showStatus(tr("Playlist is empty: %1").arg(path));
        return;
    }
    playlist_ = entries;
    refreshPlaylistWidget();
    playPlaylistIndex(0);
}

void MainWindow::savePlaylistFile(const QString& path) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        showAlert(QMessageBox::Warning, tr("Could not write playlist: %1").arg(path));
        return;
    }
    QTextStream stream(&file);
    stream.setEncoding(QStringConverter::Utf8);
    stream << "#EXTM3U\n";
    for (const QString& entry : playlist_) {
        if (security::hasControlChars(entry.toStdString())) {
            continue;  // newline would inject extra playlist entries
        }
        stream << "#EXTINF:-1," << QFileInfo(entry).fileName() << "\n"
               << entry << "\n";
    }
    showStatus(tr("Playlist saved: %1").arg(path));
}

void MainWindow::removeSelectedPlaylistItems() {
    const QList<QListWidgetItem*> selected = playlistWidget_->selectedItems();
    QList<int> rows;
    for (const QListWidgetItem* item : selected) {
        rows.append(playlistWidget_->row(item));
    }
    std::sort(rows.begin(), rows.end(), std::greater<int>());
    for (const int row : rows) {
        if (row >= 0 && row < playlist_.size()) {
            playlist_.removeAt(row);
            if (row < currentIndex_) {
                --currentIndex_;
            }
        }
    }
    refreshPlaylistWidget();
    saveSettings();
}

void MainWindow::clearPlaylist() {
    playlist_.clear();
    currentIndex_ = -1;
    refreshPlaylistWidget();
    saveSettings();
}

void MainWindow::loadSettings() {
    QSettings settings;
    const QByteArray geometry =
        settings.value(QStringLiteral("window/geometry")).toByteArray();
    if (!geometry.isEmpty()) {
        restoreGeometry(geometry);
    }
    const QByteArray state =
        settings.value(QStringLiteral("window/state")).toByteArray();
    if (!state.isEmpty()) {
        restoreState(state);
    }
    volumeSlider_->setValue(
        settings.value(QStringLiteral("player/volume"), 100).toInt());
    recentFiles_ =
        settings.value(QStringLiteral("recent/files")).toStringList();
    setWindowOpacity(
        settings.value(QStringLiteral("view/opacity"), 1.0).toDouble());
    if (settings.value(QStringLiteral("view/borderless"), false).toBool() &&
        borderlessAction_ != nullptr) {
        borderlessAction_->setChecked(true);  // triggers setBorderless
    }
    playlist_ = settings.value(QStringLiteral("playlist/last")).toStringList();
    currentIndex_ = -1;
    refreshPlaylistWidget();
    rebuildRecentMenu();
}

void MainWindow::saveSettings() {
    QSettings settings;
    settings.setValue(QStringLiteral("window/geometry"), saveGeometry());
    settings.setValue(QStringLiteral("window/state"), saveState());
    settings.setValue(QStringLiteral("playlist/last"), playlist_);
    settings.setValue(QStringLiteral("recent/files"), recentFiles_);
}

void MainWindow::rememberRecent(const QString& pathOrUrl) {
    recentFiles_.removeAll(pathOrUrl);
    recentFiles_.prepend(pathOrUrl);
    while (recentFiles_.size() > 15) {
        recentFiles_.removeLast();
    }
    rebuildRecentMenu();
    QSettings().setValue(QStringLiteral("recent/files"), recentFiles_);
}

void MainWindow::rebuildRecentMenu() {
    if (recentMenu_ == nullptr) {
        return;
    }
    recentMenu_->clear();
    if (recentFiles_.isEmpty()) {
        QAction* empty = recentMenu_->addAction(tr("(empty)"));
        empty->setEnabled(false);
        return;
    }
    for (const QString& path : recentFiles_) {
        QAction* action = recentMenu_->addAction(
            QFileInfo(path).fileName().isEmpty() ? path
                                                 : QFileInfo(path).fileName());
        action->setToolTip(path);
        connect(action, &QAction::triggered, this,
                [this, path] { openFile(path); });
    }
    recentMenu_->addSeparator();
    QAction* clearAction = recentMenu_->addAction(tr("Clear recent files"));
    connect(clearAction, &QAction::triggered, this, [this] {
        recentFiles_.clear();
        rebuildRecentMenu();
        QSettings().setValue(QStringLiteral("recent/files"), recentFiles_);
    });
}

void MainWindow::saveResumePosition() {
    if (currentPath_.isEmpty() || isUrl(currentPath_) ||
        !playerInitialised_) {
        return;
    }
    const double position = player_.positionSeconds();
    if (position < 5.0) {
        return;
    }
    if (durationSeconds_ > 0.0 && position > durationSeconds_ - 10.0) {
        clearResumePosition(currentPath_);
        return;
    }
    QSettings settings;
    settings.setValue(QStringLiteral("resume/") + resumeKey(currentPath_),
                      position);
}

double MainWindow::savedResumePosition(const QString& path) const {
    return QSettings()
        .value(QStringLiteral("resume/") + resumeKey(path), 0.0)
        .toDouble();
}

void MainWindow::clearResumePosition(const QString& path) {
    QSettings().remove(QStringLiteral("resume/") + resumeKey(path));
}

void MainWindow::fillTrackMenu(QMenu* menu, const QString& type,
                               bool secondary) {
    menu->clear();
    for (QActionGroup* oldGroup : menu->findChildren<QActionGroup*>()) {
        delete oldGroup;
    }
    auto* group = new QActionGroup(menu);
    group->setExclusive(true);
    QAction* offAction = menu->addAction(tr("Off"));
    offAction->setCheckable(true);
    group->addAction(offAction);
    connect(offAction, &QAction::triggered, this, [this, type, secondary] {
        if (type == QStringLiteral("audio")) {
            player_.setAudioTrack(0);
        } else if (secondary) {
            player_.setSecondarySubtitleTrack(0);
        } else {
            player_.setSubtitleTrack(0);
        }
    });
    bool anySelected = false;
    for (const player::MpvPlayer::TrackInfo& track : player_.tracks()) {
        if (track.type != type) {
            continue;
        }
        QString label = tr("Track %1").arg(track.id);
        if (!track.language.isEmpty()) {
            label += QStringLiteral(" [") + track.language + QLatin1Char(']');
        }
        if (!track.title.isEmpty()) {
            label += QStringLiteral(" - ") + track.title;
        }
        if (!track.codec.isEmpty()) {
            label += QStringLiteral(" (") + track.codec + QLatin1Char(')');
        }
        QAction* action = menu->addAction(label);
        action->setCheckable(true);
        action->setChecked(track.selected && !secondary);
        if (track.selected) {
            anySelected = true;
        }
        group->addAction(action);
        const int trackId = track.id;
        connect(action, &QAction::triggered, this,
                [this, type, secondary, trackId] {
                    if (type == QStringLiteral("audio")) {
                        player_.setAudioTrack(trackId);
                    } else if (secondary) {
                        player_.setSecondarySubtitleTrack(trackId);
                        subtitleVisibleAction_->setChecked(true);
                    } else {
                        player_.setSubtitleTrack(trackId);
                        subtitleVisibleAction_->setChecked(true);
                    }
                });
    }
    if (!anySelected || secondary) {
        offAction->setChecked(true);
    }
}

void MainWindow::rebuildTrackMenus() {
    if (audioTrackMenu_ == nullptr) {
        return;
    }
    fillTrackMenu(audioTrackMenu_, QStringLiteral("audio"), false);
    fillTrackMenu(subtitleTrackMenu_, QStringLiteral("sub"), false);
    fillTrackMenu(secondarySubtitleMenu_, QStringLiteral("sub"), true);
}

void MainWindow::toggleFullscreen() {
    if (isFullScreen()) {
        showNormal();
    } else {
        showFullScreen();
    }
}

void MainWindow::toggleMiniMode() {
    miniMode_ = !miniMode_;
    menuBar()->setVisible(!miniMode_);
    playlistDock_->setVisible(!miniMode_);
    audioPanel_->setVisible(!miniMode_);
    if (miniMode_) {
        resize(480, 320);
        showStatus(tr("Mini mode (View menu or Esc to exit)"));
    } else {
        resize(1100, 680);
    }
    if (miniModeAction_ != nullptr) {
        miniModeAction_->setChecked(miniMode_);
    }
}

void MainWindow::applySubtitleStyle() {
    player_.setSubtitleColor(subtitleColor_);
    player_.setSubtitleBorderColor(QStringLiteral("#000000"));
    player_.setSubtitleBorderSize(subtitleBorderSize_);
    player_.setSubtitleShadowOffset(1.0);
    player_.setSubtitleBold(subtitleBold_);
    player_.setSubtitleFont(subtitleFont_);
    player_.setSubtitlePosition(subtitlePosition_);
    player_.setSubtitleScale(subtitleScale_);
    player_.setSubtitleAssOverride(subtitleAssOverride_);
}

void MainWindow::applyVideoFlip() {
    player_.setVideoFlip(flipHorizontal_, flipVertical_);
}

void MainWindow::setBorderless(bool on) {
    borderless_ = on;
    QSettings().setValue(QStringLiteral("view/borderless"), on);
    setWindowFlag(Qt::FramelessWindowHint, on);
    show();  // flag changes need a re-show to take effect
}

void MainWindow::takeScreenshot() {
    ensurePlayerInitialised();
    QString pictures =
        QStandardPaths::writableLocation(QStandardPaths::PicturesLocation);
    if (pictures.isEmpty()) {
        pictures = QDir::homePath();
    }
    const QString suggested =
        QDir(pictures).absoluteFilePath(
            QStringLiteral("LightPlay_%1.png")
                .arg(QDateTime::currentDateTime().toString(
                    QStringLiteral("yyyyMMdd_hhmmss"))));
    const QString path = QFileDialog::getSaveFileName(
        this, tr("Save screenshot"), suggested,
        tr("PNG image (*.png);;JPEG image (*.jpg)"));
    if (path.isEmpty()) {
        return;
    }
    if (player_.screenshotToFile(path, true)) {
        showStatus(tr("Screenshot saved: %1").arg(path));
    } else {
        showAlert(QMessageBox::Warning, tr("Screenshot failed (no video?)."));
    }
}

void MainWindow::setSpeedAndRemember(double factor) {
    ensurePlayerInitialised();
    player_.setSpeed(factor);
    QSettings().setValue(QStringLiteral("player/speed"), factor);
    showStatus(tr("Speed: %1x").arg(factor, 0, 'g', 3));
}

void MainWindow::showStatus(const QString& message) {
    statusBar()->showMessage(message, 5000);
}

void MainWindow::showAlert(QMessageBox::Icon icon, const QString& text) {
    QMessageBox box(icon, tr("LightPlay"), text, QMessageBox::NoButton, this);
    box.addButton(tr("OK"), QMessageBox::AcceptRole);
    box.exec();
}

void MainWindow::showEvent(QShowEvent* event) {
    QMainWindow::showEvent(event);
    ensurePlayerInitialised();
}

void MainWindow::changeEvent(QEvent* event) {
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::WindowStateChange) {
        // Minimised: throttle polling to 0.2 Hz, skip waveform work.
        player_.setMinimised(isMinimized());
    }
}

bool MainWindow::nativeEvent(const QByteArray& eventType, void* message,
                             qintptr* result) {
#if 0  // BISECT round2 CI
    // Sleep/hibernate: pause + save before suspend; on wake stay paused
    // (never blast audio, Bluetooth endpoint may have changed).
    if (eventType == "windows_generic_MSG" && message != nullptr) {
        const auto* msg = static_cast<const MSG*>(message);
        if (msg->message == WM_POWERBROADCAST) {
            if (msg->wParam == PBT_APMSUSPEND) {
                player_.pause();
                saveResumePosition();
                saveSettings();
            } else if (msg->wParam == PBT_APMRESUMEAUTOMATIC ||
                       msg->wParam == PBT_APMRESUMESUSPEND) {
                player_.pause();
                showStatus(tr("Resumed from sleep - press Play to continue"));
            }
        }
    }
#else
    Q_UNUSED(eventType); Q_UNUSED(message);
#endif
    return QMainWindow::nativeEvent(eventType, message, result);
}

void MainWindow::closeEvent(QCloseEvent* event) {
    cancelPreAnalysis(false);
    saveResumePosition();
    saveSettings();
    QMainWindow::closeEvent(event);
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
    }
}

void MainWindow::dropEvent(QDropEvent* event) {
    QStringList paths;
    for (const QUrl& url : event->mimeData()->urls()) {
        paths.append(url.isLocalFile() ? url.toLocalFile() : url.toString());
    }
    if (!paths.isEmpty()) {
        openFiles(paths);
        event->acceptProposedAction();
    }
}

void MainWindow::keyPressEvent(QKeyEvent* event) {
    switch (event->key()) {
    case Qt::Key_Space:
        ensurePlayerInitialised();
        player_.togglePause();
        break;
    case Qt::Key_Left:
        player_.seekSeconds(-5.0, true);
        break;
    case Qt::Key_Right:
        player_.seekSeconds(5.0, true);
        break;
    case Qt::Key_Up:
        volumeSlider_->setValue(std::min(130, volumeSlider_->value() + 5));
        break;
    case Qt::Key_Down:
        volumeSlider_->setValue(std::max(0, volumeSlider_->value() - 5));
        break;
    case Qt::Key_Escape:
        if (isFullScreen()) {
            showNormal();
        } else if (miniMode_) {
            toggleMiniMode();
        } else {
            QMainWindow::keyPressEvent(event);
            return;
        }
        break;
    case Qt::Key_BracketLeft:
        setSpeedAndRemember(std::max(0.25, player_.speed() / 1.1));
        break;
    case Qt::Key_BracketRight:
        setSpeedAndRemember(std::min(4.0, player_.speed() * 1.1));
        break;
    default:
        QMainWindow::keyPressEvent(event);
        return;
    }
    event->accept();
}

QString MainWindow::formatTime(double seconds) {
    if (!(seconds > 0.0)) {
        return QStringLiteral("00:00");
    }
    const int total = static_cast<int>(seconds);
    const int h = total / 3600;
    const int m = (total % 3600) / 60;
    const int s = total % 60;
    if (h > 0) {
        return QStringLiteral("%1:%2:%3")
            .arg(h)
            .arg(m, 2, 10, QLatin1Char('0'))
            .arg(s, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1:%2").arg(m, 2, 10, QLatin1Char('0')).arg(
        s, 2, 10, QLatin1Char('0'));
}

void MainWindow::updateTimeLabel() {
    timeLabel_->setText(QStringLiteral("%1 / %2")
                            .arg(formatTime(player_.positionSeconds()),
                                 formatTime(durationSeconds_)));
}


// --- Pre-analysis scan pipeline -------------------------------------------
// Research summary (2026-12-11): the shipped bundle contains only
// libmpv-2.dll (no ffmpeg.exe). Stock libmpv decodes audio to a WAV via
// a second handle with vo=null + ao=pcm + ao-pcm-file (mpv manual, AO
// drivers; ao-pcm-file/ao-pcm-waveheader options). Whole-file WAV would
// be ~1.4 GB temp disk for 2 h, so we dump 60 s segments (~11 MB
// stereo), stream each into StreamingAnalyser in <=1 MB reads, and
// delete it. RAM: analyser state ~5.8 MB/2 h + one segment buffer,
// far under the 64 MB gate. Results cache on disk keyed by
// path+size+mtime+ceiling+levelling, so replay is instant.

QString MainWindow::preAnalysisCachePath(const QString& path,
                                         int audioTrackId) const {
    const QFileInfo info(path);
    const auto settings = audioPanel_->settings();
    // Key must cover everything the curve depends on: file identity,
    // chosen audio track (multi-track files!), ceiling on/off + level,
    // levelling. (Audit fix: track/ceilingEnabled were missing.)
    const QString key = QStringLiteral("%1|%2|%3|%4|%5|%6|%7")
                            .arg(info.absoluteFilePath())
                            .arg(info.size())
                            .arg(info.lastModified().toMSecsSinceEpoch())
                            .arg(audioTrackId)
                            .arg(settings.ceilingEnabled ? 1 : 0)
                            .arg(settings.ceilingDb, 0, 'f', 1)
                            .arg(settings.levellingEnabled ? 1 : 0);
    const QString hash = QString::fromLatin1(
        QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha1)
            .toHex());
    QString dir = QStandardPaths::writableLocation(
        QStandardPaths::CacheLocation);
    if (dir.isEmpty()) {
        dir = QDir::tempPath();
    }
    dir += QStringLiteral("/lightplay-analysis");
    QDir().mkpath(dir);
    return dir + QLatin1Char('/') + hash + QStringLiteral(".bin");
}

bool MainWindow::loadPreAnalysisCache(
    const QString& cachePath, analysis::PreAnalysisResult& out) const {
    QFile file(cachePath);
    if (!file.open(QIODevice::ReadOnly) ||
        file.size() > static_cast<qint64>(
                          resource::kAnalysisCacheFileMaxBytes)) {
        return false;  // hostile cache size cap
    }
    QDataStream in(&file);
    in.setVersion(QDataStream::Qt_6_0);
    quint32 magic = 0;
    quint32 version = 0;
    in >> magic >> version;
    if (magic != 0x4C504131u || version != 2) {  // "LPA1" v2 (audit key)
        return false;
    }
    double duration = 0.0;
    double dialogue = 0.0;
    double peak = 0.0;
    quint32 eventCount = 0;
    in >> duration >> dialogue >> peak >> eventCount;
    if (in.status() != QDataStream::Ok ||
        !std::isfinite(duration) || duration <= 0.0 ||
        duration > 7.0 * 86400.0 || !std::isfinite(dialogue) ||
        !std::isfinite(peak) || eventCount > 200000u) {
        return false;  // corrupt/hostile cache must never drive gain
    }
    out = analysis::PreAnalysisResult{};
    out.durationSeconds = duration;
    out.map.dialogueLevelDb = dialogue;
    out.map.programmePeakDb = peak;
    for (quint32 i = 0; i < eventCount; ++i) {
        analysis::LoudEvent event;
        quint8 kind = 0;
        in >> event.startSeconds >> event.endSeconds >> event.peakDb >>
            event.loudnessDb >> kind;
        event.kind = kind == 1 ? analysis::EventKind::Transient
                               : analysis::EventKind::SustainedLoud;
        if (!std::isfinite(event.startSeconds) ||
            !std::isfinite(event.endSeconds) ||
            event.endSeconds < event.startSeconds ||
            !std::isfinite(event.peakDb) ||
            !std::isfinite(event.loudnessDb)) {
            return false;
        }
        out.map.events.push_back(event);
    }
    double hopMs = 10.0;
    quint32 gainCount = 0;
    in >> hopMs >> gainCount;
    if (in.status() != QDataStream::Ok ||
        !security::validCacheCounts(duration, hopMs, eventCount,
                                    gainCount, 0)) {
        return false;  // counts must match duration (allocation gate)
    }
    out.gainCurve.hopMs = hopMs;
    out.gainCurve.gainDb.resize(gainCount);
    for (quint32 i = 0; i < gainCount; ++i) {
        in >> out.gainCurve.gainDb[i];
        if (!std::isfinite(out.gainCurve.gainDb[i]) ||
            out.gainCurve.gainDb[i] > 24.0f ||
            out.gainCurve.gainDb[i] < -60.0f) {
            return false;
        }
    }
    quint32 peakCount = 0;
    in >> peakCount;
    if (in.status() != QDataStream::Ok ||
        !security::validCacheCounts(duration, hopMs, eventCount,
                                    gainCount, peakCount)) {
        return false;
    }
    out.peaks.resize(peakCount);
    for (quint32 i = 0; i < peakCount; ++i) {
        auto& bucket = out.peaks[i];
        in >> bucket.minSample >> bucket.maxSample >> bucket.rms >>
            bucket.loud;
        if (!std::isfinite(bucket.minSample) ||
            !std::isfinite(bucket.maxSample) || !std::isfinite(bucket.rms)) {
            return false;
        }
    }
    return in.status() == QDataStream::Ok;
}

void MainWindow::savePreAnalysisCache(
    const QString& cachePath, const analysis::PreAnalysisResult& result) const {
    QFile file(cachePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return;
    }
    QDataStream out(&file);
    out.setVersion(QDataStream::Qt_6_0);
    out << quint32(0x4C504131u) << quint32(2) << result.durationSeconds
        << result.map.dialogueLevelDb << result.map.programmePeakDb
        << quint32(result.map.events.size());
    for (const auto& event : result.map.events) {
        out << event.startSeconds << event.endSeconds << event.peakDb
            << event.loudnessDb
            << quint8(event.kind == analysis::EventKind::Transient ? 1 : 0);
    }
    out << result.gainCurve.hopMs << quint32(result.gainCurve.gainDb.size());
    for (float gain : result.gainCurve.gainDb) {
        out << gain;
    }
    out << quint32(result.peaks.size());
    for (const auto& bucket : result.peaks) {
        out << bucket.minSample << bucket.maxSample << bucket.rms
            << bucket.loud;
    }
    file.close();
    pruneAnalysisCache(QFileInfo(cachePath).absolutePath());
}

// Disk-cache budget (user rule: never large cache storage): total
// analysis cache <= 64 MiB and <= 32 files, LRU (oldest mtime first).
// Recompute is cheap (~2000x realtime), so eviction costs little.
void MainWindow::pruneAnalysisCache(const QString& cacheDir) const {
    QDir dir(cacheDir);
    QFileInfoList files = dir.entryInfoList(
        QStringList{QStringLiteral("*.bin")}, QDir::Files, QDir::Time);
    // QDir::Time is newest first; reverse to oldest first for LRU.
    std::reverse(files.begin(), files.end());
    std::vector<std::uint64_t> sizes;
    for (const QFileInfo& f : files) {
        sizes.push_back(static_cast<std::uint64_t>(f.size()));
    }
    const std::size_t evict = resource::lruEvictCount(
        sizes.data(), sizes.size(), resource::kDiskCacheTotalBytes,
        resource::kDiskCacheMaxFiles);
    for (std::size_t i = 0; i < evict; ++i) {
        QFile::remove(files.at(static_cast<int>(i)).absoluteFilePath());
    }
}

void MainWindow::cancelPreAnalysis(bool resumePlayback) {
    if (scanCancel_ != nullptr) {
        scanCancel_->store(true);
        scanCancel_.reset();
    }
    if (scanProgress_ != nullptr) {
        scanProgress_->setVisible(false);
    }
    // We paused playback for the scan; cancelling (toggle off, file
    // change) must not leave the user stuck paused. Close/destructor
    // pass resumePlayback=false.
    if (scanResumeAfter_) {
        scanResumeAfter_ = false;
        if (resumePlayback) {
            player_.play();
        }
    }
}

void MainWindow::applyPreAnalysisResult(analysis::PreAnalysisResult result,
                                        const QString& forPath) {
    if (forPath != currentPath_) {
        return;  // user already moved to another file
    }
    preAnalysis_ = std::move(result);
    hasPreAnalysis_ = true;
    waveform_->setPeaks(preAnalysis_.peaks, 50.0);
    waveform_->setDurationSeconds(
        durationSeconds_ > 0.0 ? durationSeconds_
                               : preAnalysis_.durationSeconds);
    lastRidingGainDb_ = 0.0;
    updateRidingGain(player_.positionSeconds());
    audioPanel_->setPreAnalysisStatus(
        tr("Pre-analysis ready: %1 loud section(s) tamed")
            .arg(static_cast<int>(preAnalysis_.map.events.size())));
    showStatus(tr("Pre-analysis ready: %1 loud section(s) tamed")
                   .arg(static_cast<int>(preAnalysis_.map.events.size())));
    if (scanResumeAfter_) {
        scanResumeAfter_ = false;
        player_.play();
    }
}

void MainWindow::updateRidingGain(double positionSeconds) {
    if (!hasPreAnalysis_ || !audioPanel_->preAnalysisEnabled()) {
        if (audioPanel_->realtimeEnabled()) {
            std::lock_guard<std::mutex> lock(realtimeMutex_);
            if (realtimePlanner_ != nullptr &&
                realtimePlanner_->analysedUntilSeconds() > positionSeconds) {
                const double gain =
                    realtimePlanner_->gainDbAt(positionSeconds);
                if (std::abs(gain - lastRidingGainDb_) >= 0.05) {
                    lastRidingGainDb_ = gain;
                    player_.setRidingGainDb(gain);  // pure gain
                }
            }
        }
        return;
    }
    const double gain = preAnalysis_.gainCurve.gainDbAt(positionSeconds);
    if (std::abs(gain - lastRidingGainDb_) >= 0.05) {
        lastRidingGainDb_ = gain;
        player_.setRidingGainDb(gain);  // pure gain: timbre untouched
    }
}

void MainWindow::maybeStartPreAnalysis() {
    if (!audioPanel_->preAnalysisEnabled() || currentPath_.isEmpty() ||
        isUrl(currentPath_) || !isMediaFile(currentPath_) ||
        hasPreAnalysis_) {
        return;  // local media files only (no streams/archives)
    }
    if (scanThread_ != nullptr && scanThread_->isRunning()) {
        // Audit fix: cancelPreAnalysis() resets scanCancel_ at once, so
        // without this guard a fast file-change/toggle started a second
        // concurrent scan (same temp WAV, destructor joining only the
        // newest thread -> use-after-free). One scan at a time; retry
        // when it finishes.
        pendingRescan_ = true;
        return;
    }
    if (scanCancel_ != nullptr) {
        return;
    }
    const QString path = currentPath_;
    int audioTrackId = 0;
    for (const auto& track : player_.tracks()) {
        if (track.type == QStringLiteral("audio") && track.selected) {
            audioTrackId = track.id;
        }
    }
    const QString cachePath = preAnalysisCachePath(path, audioTrackId);
    analysis::PreAnalysisResult cached;
    if (loadPreAnalysisCache(cachePath, cached)) {
        applyPreAnalysisResult(std::move(cached), path);
        return;
    }
    const double duration = player_.durationSeconds();
    if (!(duration > 0.0)) {
        audioPanel_->setPreAnalysisStatus(
            tr("Pre-analysis needs a local file with known duration"));
        return;
    }
    const auto settings = audioPanel_->settings();
    const double ceilingDb = settings.ceilingEnabled ? settings.ceilingDb
                                                      : -1.0;
    const bool levelling = settings.levellingEnabled;
    // Analyse first, then play comfortably (user spec): pause during the
    // scan unless the user had already paused.
    scanResumeAfter_ = !player_.isPaused();
    if (scanResumeAfter_) {
        player_.pause();
    }
    scanPath_ = path;
    scanCancel_ = std::make_shared<std::atomic<bool>>(false);
    const auto cancel = scanCancel_;
    scanProgress_->setValue(0);
    scanProgress_->setVisible(true);
    audioPanel_->setPreAnalysisStatus(tr("Analysing audio... %1%").arg(0));

    // Error strings are translated HERE on the GUI thread: tr() /
    // QTranslator lookup is not documented thread-safe for the worker.
    const QString scanFailedText = tr("Audio scan failed for: %1").arg(path);
    auto* thread = QThread::create(
        [this, path, cachePath, duration, audioTrackId, ceilingDb, levelling,
         cancel, scanFailedText] {
            analysis::EventMapConfig config;
            bool analyserReady = false;
            std::unique_ptr<analysis::StreamingAnalyser> analyser;
            QString error;
            const double segmentSeconds = 60.0;
            const QString wavPath =
                QDir::tempPath() + QStringLiteral("/lightplay-scan-") +
                QUuid::createUuid().toString(QUuid::WithoutBraces) +
                QStringLiteral(".wav");  // unique: no cross-instance clash
            for (double start = 0.0; start < duration; start += segmentSeconds) {
                if (cancel->load()) {
                    break;
                }
                const double length = std::min(segmentSeconds, duration - start);
                if (!player_.dumpAudioSegmentToWav(path, start, length,
                                                   audioTrackId, wavPath,
                                                   cancel.get(), &error)) {
                    if (error.isEmpty() && !cancel->load()) {
                        error = scanFailedText;
                    }
                    break;
                }
                QFile wav(wavPath);
                std::size_t channels = 0;
                double sampleRate = 0.0;
                bool fed = false;
                if (wav.open(QIODevice::ReadOnly)) {
                    if (!analyserReady) {
                        // Dump is normalised to 48 kHz stereo by mpv
                        // (audio-channels/audio-samplerate in the scan
                        // handle), whatever the source layout is.
                        config.channels = 2;
                        config.sampleRateHz = 48000.0;
                        analyser =
                            std::make_unique<analysis::StreamingAnalyser>(config);
                        analyserReady = true;
                    }
                    fed = feedWavSegment(
                        wav,
                        [&analyser](const float* pcm, std::size_t frames) {
                            analyser->addChunk(pcm, frames);
                        },
                        channels, sampleRate);
                    wav.close();
                }
                QFile::remove(wavPath);
                if (!fed) {
                    error = scanFailedText;
                    break;
                }
                if (channels != config.channels ||
                    sampleRate != config.sampleRateHz) {
                    // Safety net: dump should always be 48 kHz stereo;
                    // if a future mpv changes that, fail loudly instead
                    // of analysing with skewed timing/energy.
                    error = scanFailedText;  // format mismatch: fail loudly
                    break;
                }
                const int percent = static_cast<int>(
                    std::min(100.0, (start + length) / duration * 100.0));
                QMetaObject::invokeMethod(
                    this,
                    [this, percent, path] {
                        if (scanPath_ == path) {
                            scanProgress_->setValue(percent);
                            audioPanel_->setPreAnalysisStatus(
                                tr("Analysing audio... %1%").arg(percent));
                        }
                    },
                    Qt::QueuedConnection);
            }
            const bool cancelled = cancel->load();
            QMetaObject::invokeMethod(
                this,
                [this, path, cachePath, ceilingDb, levelling, cancelled,
                 error, analyser = std::move(analyser)]() mutable {
                    if (scanPath_ == path) {
                        scanCancel_.reset();
                        scanProgress_->setVisible(false);
                    }
                    if (cancelled || path != currentPath_) {
                        return;
                    }
                    if (!error.isEmpty() || analyser == nullptr) {
                        audioPanel_->setPreAnalysisStatus(error);
                        showStatus(error);
                        if (scanResumeAfter_) {
                            scanResumeAfter_ = false;
                            player_.play();
                        }
                        return;
                    }
                    auto result = analyser->finalise(ceilingDb, levelling);
                    savePreAnalysisCache(cachePath, result);
                    applyPreAnalysisResult(std::move(result), path);
                },
                Qt::QueuedConnection);
        });
    scanThread_ = thread;
    connect(thread, &QThread::finished, this, [this, thread] {
        if (scanThread_ == thread) {
            scanThread_ = nullptr;
        }
        if (pendingRescan_) {
            pendingRescan_ = false;
            maybeStartPreAnalysis();  // file changed during the scan
        }
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}


// --- Realtime mode (progressive analysis ahead of the playhead) -------
// Research (2026-12-11): libmpv has no audio-frame callback and cannot
// delay only audio 2 s without breaking A/V sync, so realtime mode
// scans segments ahead with the second decode handle (decode runs far
// faster than realtime) and rides pure gain from RealtimePlanner.
// Live streams cannot be analysed ahead (the future does not exist
// yet, and a second pull would double bandwidth): the fixed ceiling
// limiter is the protection there, stated in the UI status.

void MainWindow::cancelRealtime() {
    if (realtimeCancel_ != nullptr) {
        realtimeCancel_->store(true);
        realtimeCancel_.reset();
    }
    std::lock_guard<std::mutex> lock(realtimeMutex_);
    realtimePlanner_.reset();
}

void MainWindow::maybeStartRealtime() {
    if (!audioPanel_->realtimeEnabled() || currentPath_.isEmpty()) {
        return;
    }
    if (audioPanel_->preAnalysisEnabled()) {
        return;  // whole-file pre-analysis already covers everything
    }
    if (isUrl(currentPath_) || !isMediaFile(currentPath_)) {
        audioPanel_->setPreAnalysisStatus(
            tr("Realtime mode needs a local file; live streams are protected by the fixed ceiling only"));
        return;
    }
    if (realtimeThread_ != nullptr && realtimeThread_->isRunning()) {
        pendingRealtime_ = true;
        return;
    }
    const double duration = player_.durationSeconds();
    if (!(duration > 0.0)) {
        return;  // durationChanged retries
    }
    const QString path = currentPath_;
    int audioTrackId = 0;
    for (const auto& track : player_.tracks()) {
        if (track.type == QStringLiteral("audio") && track.selected) {
            audioTrackId = track.id;
        }
    }
    const auto settings = audioPanel_->settings();
    analysis::RealtimeConfig config;
    config.ceilingDb = settings.ceilingEnabled ? settings.ceilingDb : -1.0;
    {
        std::lock_guard<std::mutex> lock(realtimeMutex_);
        realtimePlanner_ =
            std::make_unique<analysis::RealtimePlanner>(config);
    }
    realtimePath_ = path;
    realtimeCancel_ = std::make_shared<std::atomic<bool>>(false);
    const auto cancel = realtimeCancel_;
    const double startAt = std::max(0.0, player_.positionSeconds() - 1.0);
    audioPanel_->setPreAnalysisStatus(
        tr("Realtime mode: analysing ahead of playback"));
    auto* thread = QThread::create(
        [this, path, duration, audioTrackId, cancel, startAt] {
            const double segmentSeconds = 10.0;
            const QString wavPath =
                QDir::tempPath() + QStringLiteral("/lightplay-rt-") +
                QUuid::createUuid().toString(QUuid::WithoutBraces) +
                QStringLiteral(".wav");
            for (double start = startAt; start < duration && !cancel->load();
                 start += segmentSeconds) {
                // Throttle: stay at most ~60 s ahead of the playhead
                // (CPU/RAM budget; the planner ring is 30 s anyway).
                while (!cancel->load() &&
                       start > playheadSeconds_.load() + 60.0) {
                    QThread::msleep(250);
                }
                if (cancel->load()) {
                    break;
                }
                const double length =
                    std::min(segmentSeconds, duration - start);
                QString error;
                if (!player_.dumpAudioSegmentToWav(path, start, length,
                                                   audioTrackId, wavPath,
                                                   cancel.get(), &error)) {
                    break;
                }
                QFile wav(wavPath);
                std::size_t channels = 0;
                double sampleRate = 0.0;
                bool fed = false;
                if (wav.open(QIODevice::ReadOnly)) {
                    double fedSeconds = 0.0;
                    fed = feedWavSegment(
                        wav,
                        [this, start, &fedSeconds](const float* pcm,
                                                   std::size_t frames) {
                            std::lock_guard<std::mutex> lock(realtimeMutex_);
                            if (realtimePlanner_ != nullptr) {
                                realtimePlanner_->addChunk(
                                    pcm, frames, start + fedSeconds);
                            }
                            fedSeconds +=
                                static_cast<double>(frames) / 48000.0;
                        },
                        channels, sampleRate);
                    wav.close();
                }
                QFile::remove(wavPath);
                if (!fed || channels != 2 || sampleRate != 48000.0) {
                    break;  // fail quiet: ceiling limiter still protects
                }
            }
            QFile::remove(wavPath);
        });
    realtimeThread_ = thread;
    connect(thread, &QThread::finished, this, [this, thread] {
        if (realtimeThread_ == thread) {
            realtimeThread_ = nullptr;
        }
        if (pendingRealtime_) {
            pendingRealtime_ = false;
            maybeStartRealtime();
        }
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

// --- Web resolver tier: yt-dlp download-on-first-use ------------------
// Pinned stable version + SHA-256 (core net::ytDlpPin). Downloaded
// only when the user opens a page URL that needs resolving, verified
// before first run, stored under AppData/tools. A hash mismatch
// deletes the file and refuses to run it. JS runtime (deno/node/
// quickjs) is detected on PATH, never downloaded unpinned.

void MainWindow::ensureYtDlpThenOpen(const QString& url) {
    const auto pin = net::ytDlpPin();
    QString dir = QStandardPaths::writableLocation(
        QStandardPaths::AppDataLocation);
    if (dir.isEmpty()) {
        dir = QDir::tempPath();
    }
    dir += QStringLiteral("/tools");
    QDir().mkpath(dir);
    const QString exePath = dir + QStringLiteral("/yt-dlp.exe");
    const auto hashOf = [](const QString& path) {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly)) {
            return QString();
        }
        QCryptographicHash hash(QCryptographicHash::Sha256);
        if (!hash.addData(&file)) {
            return QString();
        }
        return QString::fromLatin1(hash.result().toHex());
    };
    const auto openNow = [this, url, exePath] {
        QString jsRuntime;
        for (const char* name : {"deno", "node", "qjs", "quickjs"}) {
            if (!QStandardPaths::findExecutable(QString::fromLatin1(name))
                     .isEmpty()) {
                jsRuntime = QString::fromLatin1(
                    std::strcmp(name, "qjs") == 0 ? "quickjs" : name);
                break;
            }
        }
        ensurePlayerInitialised();
        player_.setYtDlpPath(exePath, jsRuntime);
        player_.setWebQualityHeight(
            QSettings().value(QStringLiteral("network/webQualityHeight"),
                              1080).toInt());
        currentPath_ = url;
        pendingResumeSeconds_ = 0.0;
        if (player_.openFile(url)) {
            rememberRecent(url);
            showStatus(tr("Playing: %1").arg(url));
        }
    };
    if (QFileInfo::exists(exePath) &&
        net::sha256Matches(hashOf(exePath).toStdString(), pin.sha256Hex)) {
        openNow();
        return;
    }
    if (network_ == nullptr) {
        network_ = new QNetworkAccessManager(this);
    }
    showStatus(tr("Downloading yt-dlp %1 for web streams (one time)...")
                   .arg(QString::fromLatin1(pin.version.data(),
                                            static_cast<int>(pin.version.size()))));
    QNetworkRequest request{QUrl(QString::fromLatin1(
        pin.downloadUrl.data(), static_cast<int>(pin.downloadUrl.size())))};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    QNetworkReply* reply = network_->get(request);
    connect(reply, &QNetworkReply::finished, this,
            [this, reply, exePath, url, hashOf, openNow] {
                reply->deleteLater();
                const auto pin2 = net::ytDlpPin();
                if (reply->error() != QNetworkReply::NoError) {
                    showAlert(QMessageBox::Warning,
                              tr("Could not download yt-dlp: %1")
                                  .arg(reply->errorString()));
                    return;
                }
                const QByteArray payload = reply->readAll();
                if (payload.size() > static_cast<qint64>(
                                         resource::kYtDlpDownloadMaxBytes)) {
                    showAlert(QMessageBox::Warning,
                              tr("yt-dlp download failed SHA-256 verification and was deleted."));
                    return;  // oversized download: never written/run
                }
                const QString partPath = exePath + QStringLiteral(".part");
                QFile part(partPath);
                if (!part.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
                    part.write(payload) < 0) {
                    showAlert(QMessageBox::Warning,
                              tr("Could not save yt-dlp download."));
                    return;
                }
                part.close();
                if (!net::sha256Matches(hashOf(partPath).toStdString(),
                                        pin2.sha256Hex)) {
                    QFile::remove(partPath);  // never run unverified code
                    showAlert(QMessageBox::Warning,
                              tr("yt-dlp download failed SHA-256 verification and was deleted."));
                    return;
                }
                QFile::remove(exePath);
                if (!QFile::rename(partPath, exePath)) {
                    showAlert(QMessageBox::Warning,
                              tr("Could not save yt-dlp download."));
                    return;
                }
                showStatus(tr("yt-dlp %1 verified and ready")
                               .arg(QString::fromLatin1(
                                   pin2.version.data(),
                                   static_cast<int>(pin2.version.size()))));
                openNow();
            });
}

// --- Online subtitles (OpenSubtitles API v1, user's own key) ---------

void MainWindow::searchOnlineSubtitles() {
    if (currentPath_.isEmpty() || isUrl(currentPath_)) {
        showAlert(QMessageBox::Information,
                  tr("Open a local video file first, then search for its subtitles online."));
        return;
    }
    QSettings settings;
    QString apiKey =
        settings.value(QStringLiteral("subtitles/openSubtitlesApiKey"))
            .toString();
    if (apiKey.isEmpty()) {
        bool ok = false;
        apiKey = QInputDialog::getText(
            this, tr("OpenSubtitles API key"),
            tr("Paste your free OpenSubtitles API consumer key (opensubtitles.com, API consumers page). It is stored only in LightPlay settings."),
            QLineEdit::Normal, QString(), &ok);
        if (!ok || apiKey.trimmed().isEmpty()) {
            return;
        }
        apiKey = apiKey.trimmed();
        if (!security::validApiKey(apiKey.toStdString())) {
            return;  // header-injection / junk key rejected
        }
        settings.setValue(QStringLiteral("subtitles/openSubtitlesApiKey"),
                          apiKey);
    }
    // Moviehash of the exact file (head+tail 64 KiB) + title query.
    std::string hash;
    QFile file(currentPath_);
    const qint64 size = QFileInfo(currentPath_).size();
    if (file.open(QIODevice::ReadOnly) && size >= 131072) {
        const QByteArray head = file.read(65536);
        file.seek(size - 65536);
        const QByteArray tail = file.read(65536);
        hash = subtitles::movieHash(
            static_cast<std::uint64_t>(size),
            reinterpret_cast<const std::uint8_t*>(head.constData()),
            static_cast<std::size_t>(head.size()),
            reinterpret_cast<const std::uint8_t*>(tail.constData()),
            static_cast<std::size_t>(tail.size()));
    }
    const QString title = QFileInfo(currentPath_).completeBaseName();
    const std::string url = subtitles::searchUrl(
        title.toStdString(), "ar,en", hash);
    if (url.empty()) {
        return;
    }
    if (network_ == nullptr) {
        network_ = new QNetworkAccessManager(this);
    }
    showStatus(tr("Searching subtitles online..."));
    QNetworkRequest request{QUrl(QString::fromStdString(url))};
    request.setRawHeader("Api-Key", apiKey.toUtf8());
    request.setRawHeader(
        "User-Agent",
        QByteArray(subtitles::kOpenSubtitlesUserAgent.data(),
                   static_cast<int>(subtitles::kOpenSubtitlesUserAgent.size())));
    request.setRawHeader("Accept", "application/json");
    QNetworkReply* reply = network_->get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply, apiKey] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            showAlert(QMessageBox::Warning,
                      tr("Subtitle search failed: %1")
                          .arg(reply->errorString()));
            return;
        }
        const QJsonDocument doc =
            QJsonDocument::fromJson(reply->readAll());
        const QJsonArray data = doc.object().value("data").toArray();
        QStringList labels;
        QVector<qint64> fileIds;
        for (const QJsonValue& item : data) {
            const QJsonObject attrs =
                item.toObject().value("attributes").toObject();
            const QJsonArray files = attrs.value("files").toArray();
            if (files.isEmpty()) {
                continue;
            }
            const qint64 fileId = static_cast<qint64>(
                files.first().toObject().value("file_id").toDouble());
            if (fileId <= 0) {
                continue;
            }
            labels << QStringLiteral("%1 [%2] (%3 downloads)")
                          .arg(attrs.value("release").toString())
                          .arg(attrs.value("language").toString())
                          .arg(attrs.value("download_count").toInt());
            fileIds.push_back(fileId);
            if (labels.size() >= 30) {
                break;
            }
        }
        if (labels.isEmpty()) {
            showAlert(QMessageBox::Information,
                      tr("No online subtitles found for this file."));
            return;
        }
        bool ok = false;
        const QString chosen = QInputDialog::getItem(
            this, tr("Online subtitles"), tr("Choose a subtitle:"),
            labels, 0, false, &ok);
        if (!ok) {
            return;
        }
        const qint64 fileId = fileIds.at(labels.indexOf(chosen));
        QNetworkRequest dlRequest{QUrl(
            QString::fromLatin1(subtitles::kOpenSubtitlesBaseUrl.data(),
                                static_cast<int>(
                                    subtitles::kOpenSubtitlesBaseUrl.size())) +
            QStringLiteral("/download"))};
        dlRequest.setRawHeader("Api-Key", apiKey.toUtf8());
        dlRequest.setRawHeader(
            "User-Agent",
            QByteArray(subtitles::kOpenSubtitlesUserAgent.data(),
                       static_cast<int>(
                           subtitles::kOpenSubtitlesUserAgent.size())));
        dlRequest.setHeader(QNetworkRequest::ContentTypeHeader,
                            QStringLiteral("application/json"));
        QNetworkReply* dlReply = network_->post(
            dlRequest,
            QJsonDocument(QJsonObject{{"file_id", fileId}}).toJson());
        connect(dlReply, &QNetworkReply::finished, this,
                [this, dlReply] {
                    dlReply->deleteLater();
                    if (dlReply->error() != QNetworkReply::NoError) {
                        showAlert(QMessageBox::Warning,
                                  tr("Subtitle download failed: %1")
                                      .arg(dlReply->errorString()));
                        return;
                    }
                    const QString link =
                        QJsonDocument::fromJson(dlReply->readAll())
                            .object()
                            .value("link")
                            .toString();
                    if (!security::isHttpsUrl(link.toStdString())) {
                        showAlert(QMessageBox::Warning,
                                  tr("Subtitle download failed: %1")
                                      .arg(tr("no download link")));
                        return;  // server-supplied link: HTTPS only
                    }
                    if (link.isEmpty()) {
                        showAlert(QMessageBox::Warning,
                                  tr("Subtitle download failed: %1")
                                      .arg(tr("no download link")));
                        return;
                    }
                    QNetworkReply* fileReply =
                        network_->get(QNetworkRequest{QUrl(link)});
                    connect(fileReply, &QNetworkReply::finished, this,
                            [this, fileReply] {
                                fileReply->deleteLater();
                                if (fileReply->error() !=
                                    QNetworkReply::NoError) {
                                    showAlert(
                                        QMessageBox::Warning,
                                        tr("Subtitle download failed: %1")
                                            .arg(fileReply->errorString()));
                                    return;
                                }
                                const QString subPath =
                                    QDir::tempPath() +
                                    QStringLiteral("/lightplay-online-") +
                                    QUuid::createUuid().toString(
                                        QUuid::WithoutBraces) +
                                    QStringLiteral(".srt");
                                const QByteArray subData =
                                    fileReply->readAll();
                                if (subData.size() > static_cast<qint64>(
                                        resource::kSubtitleDownloadMaxBytes)) {
                                    return;  // subtitle size cap
                                }
                                QFile out(subPath);
                                if (!out.open(QIODevice::WriteOnly) ||
                                    out.write(subData) < 0) {
                                    return;
                                }
                                out.close();
                                ensurePlayerInitialised();
                                player_.addSubtitleFile(subPath);
                                subtitleVisibleAction_->setChecked(true);
                                showStatus(tr("Online subtitle loaded"));
                            });
                });
    });
}

void MainWindow::learnSubtitleStyle() {
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Learn subtitle style"), QString(),
        tr("Subtitle style examples (*.srt *.txt);;All files (*)"));
    if (path.isEmpty()) {
        return;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        showAlert(QMessageBox::Warning,
                  tr("Could not read the style example file."));
        return;
    }
    // Bounded: style examples are few-shot text, never a whole library.
    const QByteArray data = file.read(256 * 1024);
    const auto profile = subtitles::styleProfileFromExamples(
        std::string_view(data.constData(),
                         static_cast<std::size_t>(data.size())));
    if (profile.examples == 0) {
        showAlert(QMessageBox::Warning,
                  tr("No subtitle lines found in that file."));
        return;
    }
    QSettings().setValue(QStringLiteral("subtitles/styleExamples"),
                         QString::fromUtf8(data));
    showStatus(tr("Subtitle style learned from %1 example lines")
                   .arg(static_cast<qulonglong>(profile.examples)));
}

void MainWindow::translateSpeechToArabic() {
    ensurePlayerInitialised();
    if (!playerInitialised_ || currentPath_.isEmpty() || isUrl(currentPath_)) {
        showAlert(QMessageBox::Information,
                  tr("Open a local video file first, then translate its speech to Arabic subtitles."));
        return;
    }
    if (geminiThread_ != nullptr) {
        showStatus(tr("Arabic subtitle translation is already running"));
        return;
    }
    const double duration = player_.durationSeconds();
    if (!(duration > 0.0)) {
        showAlert(QMessageBox::Information,
                  tr("Translation needs a file with known duration."));
        return;
    }
    QSettings settings;
    QString apiKey =
        settings.value(QStringLiteral("subtitles/geminiApiKey")).toString();
    if (apiKey.isEmpty()) {
        bool ok = false;
        apiKey = QInputDialog::getText(
            this, tr("Gemini API key"),
            tr("Paste your Google AI Studio Gemini API key. It is stored only in LightPlay settings and sent only to Google."),
            QLineEdit::Password, QString(), &ok);
        if (!ok || apiKey.trimmed().isEmpty()) {
            return;
        }
        apiKey = apiKey.trimmed();
        if (!security::validApiKey(apiKey.toStdString())) {
            return;  // header-injection / junk key rejected
        }
        settings.setValue(QStringLiteral("subtitles/geminiApiKey"), apiKey);
    }
    QString model = settings
                        .value(QStringLiteral("subtitles/geminiModel"),
                               QString::fromLatin1(
                                   subtitles::kGeminiDefaultModel.data(),
                                   static_cast<int>(
                                       subtitles::kGeminiDefaultModel.size())))
                        .toString();
    if (!subtitles::validGeminiModel(model.toStdString())) {
        model = QString::fromLatin1(
            subtitles::kGeminiDefaultModel.data(),
            static_cast<int>(subtitles::kGeminiDefaultModel.size()));
    }
    const double uploadMb = subtitles::estimatedUploadMegabytes(duration);
    const auto answer = QMessageBox::question(
        this, tr("Translate speech to Arabic subtitles"),
        tr("Send this file's audio (16 kHz mono, about %1 MB upload) to Google Gemini and create Arabic text subtitles? This uses your Gemini quota.")
            .arg(uploadMb, 0, 'f', 1));
    if (answer != QMessageBox::Yes) {
        return;
    }
    const QString styleText =
        settings.value(QStringLiteral("subtitles/styleExamples")).toString();
    const QString path = currentPath_;
    const QString outputPath =
        QFileInfo(path).absolutePath() + QStringLiteral("/") +
        QFileInfo(path).completeBaseName() + QStringLiteral(".ar.srt");
    auto cancel = std::make_shared<std::atomic<bool>>(false);
    geminiCancel_ = cancel;
    // All user-visible strings are translated here on the UI thread;
    // the worker only formats numbers into them.
    const QString progressText =
        tr("Translating speech to Arabic subtitles... %1%");
    const QString doneText = tr("Arabic subtitles saved and loaded: %1");
    const QString failedText = tr("Gemini translation failed: %1");
    const QString cancelledText = tr("Arabic subtitle translation cancelled");
    showStatus(progressText.arg(0));
    geminiThread_ = QThread::create(
        [this, path, outputPath, duration, apiKey, model, styleText, cancel,
         progressText, doneText, failedText, cancelledText] {
            QString error;
            std::vector<subtitles::SubtitleCue> allCues;
            const auto style = subtitles::styleProfileFromExamples(
                styleText.toStdString());
            const auto chunks = subtitles::planChunks(duration);
            QNetworkAccessManager network;
            for (std::size_t ci = 0; ci < chunks.size() && error.isEmpty();
                 ++ci) {
                if (cancel->load()) {
                    error = cancelledText;
                    break;
                }
                // Decode this chunk in 60 s sub-segments (bounded temp
                // disk), downmix/resample each to 16 kHz mono, append.
                std::vector<std::uint8_t> pcm;
                const double chunkStart = chunks[ci].startSeconds;
                const double chunkLen = chunks[ci].lengthSeconds;
                for (double sub = 0.0; sub < chunkLen && error.isEmpty();
                     sub += 60.0) {
                    if (cancel->load()) {
                        error = cancelledText;
                        break;
                    }
                    const QString wavPath =
                        QDir::tempPath() + QStringLiteral("/lightplay-gemini-") +
                        QUuid::createUuid().toString(QUuid::WithoutBraces) +
                        QStringLiteral(".wav");
                    QString dumpError;
                    const bool dumped = player_.dumpAudioSegmentToWav(
                        path, chunkStart + sub,
                        std::min(60.0, chunkLen - sub), 0, wavPath,
                        cancel.get(), &dumpError);
                    QByteArray wavBytes;
                    if (dumped) {
                        QFile wavFile(wavPath);
                        if (wavFile.open(QIODevice::ReadOnly)) {
                            wavBytes = wavFile.readAll();
                        }
                    }
                    QFile::remove(wavPath);
                    if (!dumped || wavBytes.isEmpty()) {
                        error = dumpError.isEmpty()
                                    ? QStringLiteral("audio decode")
                                    : dumpError;
                        break;
                    }
                    auto mono = subtitles::wavToMono16k(
                        reinterpret_cast<const std::uint8_t*>(
                            wavBytes.constData()),
                        static_cast<std::size_t>(wavBytes.size()));
                    if (mono.size() <= 44) {
                        error = QStringLiteral("audio convert");
                        break;
                    }
                    pcm.insert(pcm.end(), mono.begin() + 44, mono.end());
                }
                if (!error.isEmpty()) {
                    break;
                }
                // Wrap accumulated PCM in a 16 kHz mono WAV header.
                std::vector<std::uint8_t> wav(44 + pcm.size());
                auto put32 = [&wav](std::size_t at, std::uint32_t v) {
                    for (int i = 0; i < 4; ++i)
                        wav[at + i] = std::uint8_t(v >> (8 * i));
                };
                auto put16 = [&wav](std::size_t at, std::uint16_t v) {
                    wav[at] = std::uint8_t(v);
                    wav[at + 1] = std::uint8_t(v >> 8);
                };
                std::memcpy(wav.data(), "RIFF", 4);
                put32(4, static_cast<std::uint32_t>(36 + pcm.size()));
                std::memcpy(wav.data() + 8, "WAVEfmt ", 8);
                put32(16, 16); put16(20, 1); put16(22, 1);
                put32(24, 16000); put32(28, 32000); put16(32, 2);
                put16(34, 16);
                std::memcpy(wav.data() + 36, "data", 4);
                put32(40, static_cast<std::uint32_t>(pcm.size()));
                std::memcpy(wav.data() + 44, pcm.data(), pcm.size());
                const std::string prompt =
                    subtitles::buildGeminiPrompt(chunkLen, style);
                const std::string body = subtitles::buildGeminiRequestJson(
                    prompt, wav.data(), wav.size());
                QNetworkRequest request{QUrl(QString::fromStdString(
                    subtitles::geminiEndpoint(model.toStdString())))};
                request.setRawHeader("x-goog-api-key", apiKey.toUtf8());
                request.setHeader(QNetworkRequest::ContentTypeHeader,
                                  QStringLiteral("application/json"));
                request.setTransferTimeout(300000);
                QNetworkReply* reply = network.post(
                    request, QByteArray(body.data(),
                                        static_cast<int>(body.size())));
                QEventLoop loop;
                QTimer cancelTimer;
                cancelTimer.setInterval(250);
                QObject::connect(&cancelTimer, &QTimer::timeout, &loop,
                                 [cancel, reply] {
                                     if (cancel->load()) {
                                         reply->abort();
                                     }
                                 });
                QObject::connect(reply, &QNetworkReply::finished, &loop,
                                 &QEventLoop::quit);
                cancelTimer.start();
                loop.exec();
                cancelTimer.stop();
                const QByteArray response = reply->readAll();
                const QNetworkReply::NetworkError netError = reply->error();
                const QString netErrorText = reply->errorString();
                reply->deleteLater();
                if (cancel->load()) {
                    error = cancelledText;
                    break;
                }
                if (netError != QNetworkReply::NoError) {
                    error = netErrorText;
                    break;
                }
                // Extract model text from generateContent response.
                QString modelText;
                const QJsonDocument doc = QJsonDocument::fromJson(response);
                const QJsonArray candidates =
                    doc.object().value("candidates").toArray();
                if (!candidates.isEmpty()) {
                    const QJsonArray parts = candidates.first()
                                                 .toObject()
                                                 .value("content")
                                                 .toObject()
                                                 .value("parts")
                                                 .toArray();
                    for (const QJsonValue& part : parts) {
                        modelText +=
                            part.toObject().value("text").toString();
                    }
                }
                if (modelText.isEmpty()) {
                    error = QStringLiteral("empty Gemini response");
                    break;
                }
                auto cues = subtitles::parseCuesJson(modelText.toStdString());
                const double keepFrom =
                    ci == 0 ? 0.0
                            : chunkStart +
                                  subtitles::kGeminiChunkOverlapSeconds;
                auto repaired = subtitles::repairCues(cues, chunkStart,
                                                      duration, keepFrom);
                allCues.insert(allCues.end(), repaired.begin(),
                               repaired.end());
                const int percent = static_cast<int>(
                    (ci + 1) * 100 / std::max<std::size_t>(chunks.size(), 1));
                QMetaObject::invokeMethod(
                    this,
                    [this, progressText, percent] {
                        showStatus(progressText.arg(percent));
                    },
                    Qt::QueuedConnection);
            }
            QString savedPath;
            if (error.isEmpty()) {
                if (allCues.empty()) {
                    error = QStringLiteral("no speech found");
                } else {
                    QFile out(outputPath);
                    const std::string srt = subtitles::renderSrt(allCues);
                    if (out.open(QIODevice::WriteOnly) &&
                        out.write(srt.data(),
                                  static_cast<qint64>(srt.size())) >= 0) {
                        savedPath = outputPath;
                    } else {
                        error = outputPath;
                    }
                }
            }
            QMetaObject::invokeMethod(
                this,
                [this, savedPath, error, doneText, failedText] {
                    if (geminiThread_ != nullptr) {
                        geminiThread_->wait();
                        geminiThread_->deleteLater();
                        geminiThread_ = nullptr;
                        geminiCancel_.reset();
                    }
                    if (!savedPath.isEmpty()) {
                        ensurePlayerInitialised();
                        player_.addSubtitleFile(savedPath);
                        subtitleVisibleAction_->setChecked(true);
                        showStatus(doneText.arg(savedPath));
                    } else {
                        showAlert(QMessageBox::Warning,
                                  failedText.arg(error));
                    }
                },
                Qt::QueuedConnection);
        });
    geminiThread_->start();
}

void MainWindow::checkForUpdates() {
    // Check-only until WinSparkle EdDSA keys + SignPath approval exist
    // (docs/UPDATES_AND_AI.md): never download/run an unverifiable
    // installer. Explicit action only, no background checks.
    const QString appcastUrl =
        QSettings()
            .value(QStringLiteral("updates/appcastUrl"),
                   QStringLiteral(
                       "https://github.com/code-horizon-1/lightplay/releases/latest/download/appcast.xml"))
            .toString();
    if (network_ == nullptr) {
        network_ = new QNetworkAccessManager(this);
    }
    if (!security::isHttpsUrl(appcastUrl.toStdString())) {
        showAlert(QMessageBox::Information,
                  tr("No update feed is published yet, or the check failed: %1")
                      .arg(tr("update feed must be HTTPS")));
        return;  // MITM/downgrade defence
    }
    showStatus(tr("Checking for updates..."));
    QNetworkRequest request{QUrl(appcastUrl)};
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setTransferTimeout(30000);
    QNetworkReply* reply = network_->get(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        reply->deleteLater();
        if (reply->error() != QNetworkReply::NoError) {
            showAlert(QMessageBox::Information,
                      tr("No update feed is published yet, or the check failed: %1")
                          .arg(reply->errorString()));
            return;
        }
        const QByteArray xml = reply->readAll();
        if (xml.size() > static_cast<qint64>(resource::kAppcastMaxBytes)) {
            return;
        }
        const auto item = net::parseAppcast(std::string_view(
            xml.constData(), static_cast<std::size_t>(xml.size())));
        const QString current = QStringLiteral("0.1.0");
        if (!net::isUpdateAvailable(current.toStdString(), item)) {
            showAlert(QMessageBox::Information,
                      tr("LightPlay %1 is up to date.").arg(current));
            return;
        }
        const QString signatureNote =
            item.edSignature.empty()
                ? tr("This update has no EdDSA signature in the feed, so LightPlay will not install it automatically.")
                : tr("This update carries an EdDSA signature; signed auto-install arrives with the WinSparkle integration.");
        const auto answer = QMessageBox::question(
            this, tr("Update available"),
            tr("LightPlay %1 is available. %2\nOpen the download page?")
                .arg(QString::fromStdString(item.version), signatureNote));
        if (answer == QMessageBox::Yes) {
            QDesktopServices::openUrl(
                QUrl(QString::fromStdString(item.url)));
        }
    });
}

void MainWindow::showMediaLibrary() {
    auto* dialog = new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(tr("Media library"));
    dialog->resize(720, 480);
    auto* layout = new QVBoxLayout(dialog);
    auto* search = new QLineEdit(dialog);
    search->setPlaceholderText(tr("Search media..."));
    auto* list = new QListWidget(dialog);
    auto* addFolder = new QPushButton(tr("Add folder..."), dialog);
    layout->addWidget(search);
    layout->addWidget(list);
    layout->addWidget(addFolder);
    auto paths = std::make_shared<QStringList>();
    for (const QString& p : playlist_) {
        if (!isUrl(p)) paths->append(p);
    }
    for (const QString& p : recentFiles_) {
        if (!isUrl(p)) paths->append(p);
    }
    auto refresh = [list, paths, search] {
        std::vector<std::string> all;
        for (const QString& p : *paths) all.push_back(p.toStdString());
        const auto filtered =
            net::filterLibrary(all, search->text().toStdString());
        list->clear();
        for (const std::string& p : filtered) {
            auto* item = new QListWidgetItem(
                QFileInfo(QString::fromStdString(p)).fileName(), list);
            item->setData(Qt::UserRole, QString::fromStdString(p));
            item->setToolTip(QString::fromStdString(p));
        }
    };
    refresh();
    connect(search, &QLineEdit::textChanged, dialog,
            [refresh](const QString&) { refresh(); });
    connect(addFolder, &QPushButton::clicked, dialog,
            [this, dialog, paths, refresh] {
                const QString folder = QFileDialog::getExistingDirectory(
                    dialog, tr("Add folder to media library"));
                if (folder.isEmpty()) {
                    return;
                }
                QDirIterator it(folder, QDir::Files,
                                QDirIterator::Subdirectories);
                int added = 0;
                while (it.hasNext() && added < 5000) {
                    const QString p = it.next();
                    if (net::isLibraryMediaPath(p.toStdString())) {
                        paths->append(p);
                        ++added;
                    }
                }
                refresh();
            });
    connect(list, &QListWidget::itemDoubleClicked, dialog,
            [this, dialog](QListWidgetItem* item) {
                const QString p =
                    item->data(Qt::UserRole).toString();
                dialog->close();
                openFile(p);
            });
    dialog->show();
}

} // namespace lightplay::ui
