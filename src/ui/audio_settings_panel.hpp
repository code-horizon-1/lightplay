#pragma once

#include "player/mpv_player.hpp"

#include <QWidget>

class QCheckBox;
class QSlider;
class QLabel;

namespace lightplay::ui {

// Audio settings with SEPARATE toggles, per user specification:
// levelling (anti-shouting), fixed sound ceiling, and EQ can each be
// switched on/off independently. Fine-grained control: sliders are paired
// with numeric readouts in 0.1 dB steps.
class AudioSettingsPanel : public QWidget {
    Q_OBJECT
public:
    explicit AudioSettingsPanel(QWidget* parent = nullptr);

    [[nodiscard]] player::MpvPlayer::AudioSettings settings() const;
    [[nodiscard]] bool preAnalysisEnabled() const;
    [[nodiscard]] bool realtimeEnabled() const;
    void setRealtimeEnabled(bool enabled);
    void setPreAnalysisEnabled(bool enabled);
    void setPreAnalysisStatus(const QString& text);

signals:
    void settingsChanged(const player::MpvPlayer::AudioSettings& settings);
    void preAnalysisToggled(bool enabled);
    void realtimeToggled(bool enabled);

private:
    void emitSettings();

    QCheckBox* levellingCheck_ = nullptr;
    QCheckBox* preAnalysisCheck_ = nullptr;
    QCheckBox* realtimeCheck_ = nullptr;
    QLabel* preAnalysisStatus_ = nullptr;
    QCheckBox* ceilingCheck_ = nullptr;
    QCheckBox* eqCheck_ = nullptr;
    QSlider* ceilingSlider_ = nullptr;
    QLabel* ceilingValue_ = nullptr;
    QSlider* dialogueSlider_ = nullptr;
    QLabel* dialogueValue_ = nullptr;
    QSlider* eqSliders_[10] = {};
    QSlider* bassSlider_ = nullptr;
    QLabel* bassValue_ = nullptr;
    QSlider* widenerSlider_ = nullptr;
    QLabel* widenerValue_ = nullptr;
    QSlider* exciterSlider_ = nullptr;
    QLabel* exciterValue_ = nullptr;
    QSlider* reverbSlider_ = nullptr;
    QLabel* reverbValue_ = nullptr;
};

} // namespace lightplay::ui
