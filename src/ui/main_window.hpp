#pragma once

#include "player/mpv_player.hpp"

#include <QMainWindow>

class QLabel;
class QPushButton;
class QSlider;
class QWidget;

namespace lightplay::ui {

class AudioSettingsPanel;
class WaveformWidget;

// Main window: native video surface (HWND child for libmpv), transport
// controls, seek bar, optional waveform (hidden by default), and the
// audio settings panel. All user-visible strings go through tr() and the
// layout uses Qt's direction-aware layouts, so Arabic RTL works by
// setting the application layout direction.
class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(QWidget* parent = nullptr);

    void openFile(const QString& pathOrUrl);

protected:
    void showEvent(QShowEvent* event) override;
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    void buildUi();
    void ensurePlayerInitialised();
    void updateTimeLabel();
    [[nodiscard]] static QString formatTime(double seconds);

    player::MpvPlayer player_;
    QWidget* videoSurface_ = nullptr;
    WaveformWidget* waveform_ = nullptr;
    AudioSettingsPanel* audioPanel_ = nullptr;
    QPushButton* playPauseButton_ = nullptr;
    QSlider* seekSlider_ = nullptr;
    QSlider* volumeSlider_ = nullptr;
    QLabel* timeLabel_ = nullptr;
    bool playerInitialised_ = false;
    bool seekSliderHeld_ = false;
    double durationSeconds_ = 0.0;
};

} // namespace lightplay::ui
