#include "ui/main_window.hpp"

#include "ui/audio_settings_panel.hpp"
#include "ui/theme.hpp"
#include "ui/waveform_widget.hpp"

#include <QAction>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPushButton>
#include <QSlider>
#include <QSplitter>
#include <QVBoxLayout>

namespace lightplay::ui {

MainWindow::MainWindow(QWidget* parent) : QMainWindow(parent) {
    setWindowTitle(tr("LightPlay"));
    resize(1100, 680);
    setAcceptDrops(true);
    buildUi();

    connect(&player_, &player::MpvPlayer::positionChanged, this,
            [this](double seconds) {
                if (!seekSliderHeld_ && durationSeconds_ > 0.0) {
                    seekSlider_->setValue(
                        static_cast<int>(seconds / durationSeconds_ * 10000.0));
                }
                waveform_->setPositionSeconds(seconds);
                updateTimeLabel();
            });
    connect(&player_, &player::MpvPlayer::durationChanged, this,
            [this](double seconds) {
                durationSeconds_ = seconds;
                waveform_->setDurationSeconds(seconds);
                updateTimeLabel();
            });
    connect(&player_, &player::MpvPlayer::errorOccurred, this,
            [this](const QString& message) {
                QMessageBox::warning(this, tr("LightPlay"), message);
            });
    connect(audioPanel_, &AudioSettingsPanel::settingsChanged, this,
            [this](const player::MpvPlayer::AudioSettings& settings) {
                player_.applyAudioSettings(settings);
            });
    connect(waveform_, &WaveformWidget::seekRequested, this,
            [this](double seconds) { player_.seekSeconds(seconds); });
}

void MainWindow::buildUi() {
    // Menus (all strings via tr() for Arabic translation).
    QMenu* fileMenu = menuBar()->addMenu(tr("&File"));
    QAction* openAction = fileMenu->addAction(tr("&Open file..."));
    openAction->setShortcut(QKeySequence::Open);
    connect(openAction, &QAction::triggered, this, [this] {
        const QString path = QFileDialog::getOpenFileName(
            this, tr("Open media file"), QString(),
            tr("Media files (*.mkv *.mp4 *.avi *.mov *.webm *.mp3 *.flac *.wav);;"
               "All files (*)"));
        if (!path.isEmpty()) {
            openFile(path);
        }
    });
    QAction* openUrlAction = fileMenu->addAction(tr("Open &URL / stream..."));
    connect(openUrlAction, &QAction::triggered, this, [this] {
        bool ok = false;
        const QString url = QInputDialog::getText(
            this, tr("Open URL"), tr("Stream or page URL:"), QLineEdit::Normal,
            QString(), &ok);
        if (ok && !url.trimmed().isEmpty()) {
            openFile(url.trimmed());
        }
    });
    fileMenu->addSeparator();
    QAction* quitAction = fileMenu->addAction(tr("&Quit"));
    quitAction->setShortcut(QKeySequence::Quit);
    connect(quitAction, &QAction::triggered, this, &QWidget::close);

    QMenu* viewMenu = menuBar()->addMenu(tr("&View"));
    QAction* waveformAction = viewMenu->addAction(tr("Show audio &waveform"));
    waveformAction->setCheckable(true);
    waveformAction->setChecked(false);  // optional, off by default
    connect(waveformAction, &QAction::toggled, this,
            [this](bool visible) { waveform_->setVisible(visible); });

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
    waveform_->setVisible(false);
    root->addWidget(waveform_);

    // Transport bar.
    auto* transport = new QWidget(central);
    auto* transportLayout = new QHBoxLayout(transport);
    playPauseButton_ = new QPushButton(tr("Play"), transport);
    auto* stopButton = new QPushButton(tr("Stop"), transport);
    auto* backButton = new QPushButton(tr("-10s"), transport);
    auto* forwardButton = new QPushButton(tr("+10s"), transport);
    seekSlider_ = new QSlider(Qt::Horizontal, transport);
    seekSlider_->setRange(0, 10000);
    timeLabel_ = new QLabel(QStringLiteral("00:00 / 00:00"), transport);
    volumeSlider_ = new QSlider(Qt::Horizontal, transport);
    volumeSlider_->setRange(0, 130);
    volumeSlider_->setValue(100);
    volumeSlider_->setMaximumWidth(120);
    volumeSlider_->setToolTip(tr("Volume"));

    transportLayout->addWidget(playPauseButton_);
    transportLayout->addWidget(stopButton);
    transportLayout->addWidget(backButton);
    transportLayout->addWidget(forwardButton);
    transportLayout->addWidget(seekSlider_, 1);
    transportLayout->addWidget(timeLabel_);
    transportLayout->addWidget(new QLabel(tr("Vol"), transport));
    transportLayout->addWidget(volumeSlider_);
    root->addWidget(transport);
    setCentralWidget(central);

    connect(playPauseButton_, &QPushButton::clicked, this, [this] {
        ensurePlayerInitialised();
        player_.togglePause();
        playPauseButton_->setText(player_.isPaused() ? tr("Play") : tr("Pause"));
    });
    connect(stopButton, &QPushButton::clicked, this, [this] {
        player_.stop();
        playPauseButton_->setText(tr("Play"));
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
    connect(volumeSlider_, &QSlider::valueChanged, this,
            [this](int value) { player_.setVolumePercent(value); });
}

void MainWindow::ensurePlayerInitialised() {
    if (playerInitialised_) {
        return;
    }
    QString error;
    const qint64 wid = static_cast<qint64>(videoSurface_->winId());
    playerInitialised_ = player_.initialise(wid, &error);
    if (!playerInitialised_) {
        QMessageBox::critical(
            this, tr("LightPlay"),
            tr("The playback engine could not start.\n%1").arg(error));
    } else {
        player_.applyAudioSettings(audioPanel_->settings());
    }
}

void MainWindow::openFile(const QString& pathOrUrl) {
    ensurePlayerInitialised();
    if (playerInitialised_ && player_.openFile(pathOrUrl)) {
        playPauseButton_->setText(tr("Pause"));
        setWindowTitle(tr("LightPlay — %1").arg(pathOrUrl));
    }
}

void MainWindow::showEvent(QShowEvent* event) {
    QMainWindow::showEvent(event);
    ensurePlayerInitialised();
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
    }
}

void MainWindow::dropEvent(QDropEvent* event) {
    const QList<QUrl> urls = event->mimeData()->urls();
    if (!urls.isEmpty()) {
        openFile(urls.first().isLocalFile() ? urls.first().toLocalFile()
                                            : urls.first().toString());
        event->acceptProposedAction();
    }
}

void MainWindow::keyPressEvent(QKeyEvent* event) {
    switch (event->key()) {
    case Qt::Key_Space:
        player_.togglePause();
        break;
    case Qt::Key_Left:
        player_.seekSeconds(-5.0, true);
        break;
    case Qt::Key_Right:
        player_.seekSeconds(5.0, true);
        break;
    case Qt::Key_F:
        setWindowState(windowState() ^ Qt::WindowFullScreen);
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

} // namespace lightplay::ui
