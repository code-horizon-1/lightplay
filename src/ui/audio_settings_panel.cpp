#include "ui/audio_settings_panel.hpp"

#include <QCheckBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QSlider>
#include <QVBoxLayout>

namespace lightplay::ui {
namespace {

// Sliders work in tenths of a dB for fine-grained control.
QSlider* makeDbSlider(QWidget* parent, int minTenths, int maxTenths, int valueTenths) {
    auto* slider = new QSlider(Qt::Horizontal, parent);
    // Level sliders grow to the right in every language (media-control
    // convention, matching the seek/volume sliders).
    slider->setLayoutDirection(Qt::LeftToRight);
    slider->setRange(minTenths, maxTenths);
    slider->setValue(valueTenths);
    slider->setSingleStep(1);
    slider->setPageStep(10);
    return slider;
}

QString formatDb(int tenths) {
    return QStringLiteral("%1 dB").arg(tenths / 10.0, 0, 'f', 1);
}

} // namespace

AudioSettingsPanel::AudioSettingsPanel(QWidget* parent) : QWidget(parent) {
    auto* root = new QVBoxLayout(this);

    auto* antiShouting = new QGroupBox(tr("Anti-shouting"), this);
    auto* antiLayout = new QFormLayout(antiShouting);
    levellingCheck_ = new QCheckBox(
        tr("Levelling: tame screams, shouting and fight scenes"), antiShouting);
    ceilingCheck_ = new QCheckBox(
        tr("Fixed sound ceiling: loud audio never exceeds this level"),
        antiShouting);
    ceilingCheck_->setChecked(true);
    ceilingSlider_ = makeDbSlider(antiShouting, -300, 0, -120);
    ceilingValue_ = new QLabel(formatDb(-120), antiShouting);
    auto* ceilingRow = new QHBoxLayout();
    ceilingRow->addWidget(ceilingSlider_);
    ceilingRow->addWidget(ceilingValue_);
    antiLayout->addRow(levellingCheck_);
    preAnalysisCheck_ = new QCheckBox(
        tr("Pre-analyse whole file first (no scream ever reaches you)"),
        antiShouting);
    antiLayout->addRow(preAnalysisCheck_);
    realtimeCheck_ = new QCheckBox(
        tr("Realtime mode: analyse 2 seconds ahead while playing"),
        antiShouting);
    antiLayout->addRow(realtimeCheck_);
    preAnalysisStatus_ = new QLabel(antiShouting);
    preAnalysisStatus_->setWordWrap(true);
    antiLayout->addRow(preAnalysisStatus_);
    antiLayout->addRow(ceilingCheck_);
    antiLayout->addRow(tr("Ceiling level"), ceilingRow);

    dialogueSlider_ = makeDbSlider(antiShouting, 0, 120, 0);
    dialogueValue_ = new QLabel(formatDb(0), antiShouting);
    auto* dialogueRow = new QHBoxLayout();
    dialogueRow->addWidget(dialogueSlider_);
    dialogueRow->addWidget(dialogueValue_);
    antiLayout->addRow(tr("Dialogue boost"), dialogueRow);
    root->addWidget(antiShouting);

    auto* eqGroup = new QGroupBox(tr("Equalizer"), this);
    auto* eqLayout = new QVBoxLayout(eqGroup);
    eqCheck_ = new QCheckBox(tr("Enable equalizer"), eqGroup);
    eqLayout->addWidget(eqCheck_);
    static const char* kBandLabels[10] = {"31",  "63",  "125", "250", "500",
                                          "1k",  "2k",  "4k",  "8k",  "16k"};
    // Frequency bands keep low-to-high left-to-right order in RTL too.
    auto* bandsWidget = new QWidget(eqGroup);
    bandsWidget->setLayoutDirection(Qt::LeftToRight);
    auto* bandsRow = new QHBoxLayout(bandsWidget);
    bandsRow->setContentsMargins(0, 0, 0, 0);
    for (int i = 0; i < 10; ++i) {
        auto* column = new QVBoxLayout();
        eqSliders_[i] = new QSlider(Qt::Vertical, eqGroup);
        eqSliders_[i]->setRange(-120, 120);
        eqSliders_[i]->setValue(0);
        eqSliders_[i]->setToolTip(tr("%1 Hz").arg(QString::fromLatin1(kBandLabels[i])));
        column->addWidget(eqSliders_[i], 0, Qt::AlignHCenter);
        column->addWidget(new QLabel(QString::fromLatin1(kBandLabels[i]), eqGroup),
                          0, Qt::AlignHCenter);
        bandsRow->addLayout(column);
    }
    eqLayout->addWidget(bandsWidget);
    root->addWidget(eqGroup);

    // Colouring extras (FxSound merge): optional and OFF by default;
    // levelling/ceiling stay pure gain (voice-timbre rule).
    auto* fxGroup = new QGroupBox(tr("Optional sound effects"), this);
    auto* fxLayout = new QFormLayout(fxGroup);
    bassSlider_ = makeDbSlider(fxGroup, -120, 120, 0);
    bassValue_ = new QLabel(formatDb(0), fxGroup);
    auto* bassRow = new QHBoxLayout();
    bassRow->addWidget(bassSlider_);
    bassRow->addWidget(bassValue_);
    fxLayout->addRow(tr("Bass"), bassRow);
    widenerSlider_ = makeDbSlider(fxGroup, 0, 100, 0);
    widenerValue_ = new QLabel(QStringLiteral("0%"), fxGroup);
    auto* widenerRow = new QHBoxLayout();
    widenerRow->addWidget(widenerSlider_);
    widenerRow->addWidget(widenerValue_);
    fxLayout->addRow(tr("Stereo widener"), widenerRow);
    exciterSlider_ = makeDbSlider(fxGroup, 0, 100, 0);
    exciterValue_ = new QLabel(QStringLiteral("0%"), fxGroup);
    auto* exciterRow = new QHBoxLayout();
    exciterRow->addWidget(exciterSlider_);
    exciterRow->addWidget(exciterValue_);
    fxLayout->addRow(tr("Exciter (fidelity)"), exciterRow);
    reverbSlider_ = makeDbSlider(fxGroup, 0, 100, 0);
    reverbValue_ = new QLabel(QStringLiteral("0%"), fxGroup);
    auto* reverbRow = new QHBoxLayout();
    reverbRow->addWidget(reverbSlider_);
    reverbRow->addWidget(reverbValue_);
    fxLayout->addRow(tr("Reverb (ambience)"), reverbRow);
    root->addWidget(fxGroup);
    root->addStretch(1);

    const auto onChanged = [this] { emitSettings(); };
    connect(levellingCheck_, &QCheckBox::toggled, this, onChanged);
    connect(preAnalysisCheck_, &QCheckBox::toggled, this,
            &AudioSettingsPanel::preAnalysisToggled);
    connect(realtimeCheck_, &QCheckBox::toggled, this,
            &AudioSettingsPanel::realtimeToggled);
    connect(ceilingCheck_, &QCheckBox::toggled, this, onChanged);
    connect(eqCheck_, &QCheckBox::toggled, this, onChanged);
    connect(ceilingSlider_, &QSlider::valueChanged, this, [this](int v) {
        ceilingValue_->setText(formatDb(v));
        emitSettings();
    });
    connect(dialogueSlider_, &QSlider::valueChanged, this, [this](int v) {
        dialogueValue_->setText(formatDb(v));
        emitSettings();
    });
    for (QSlider* slider : eqSliders_) {
        connect(slider, &QSlider::valueChanged, this, onChanged);
    }
    connect(bassSlider_, &QSlider::valueChanged, this, [this](int v) {
        bassValue_->setText(formatDb(v));
        emitSettings();
    });
    connect(widenerSlider_, &QSlider::valueChanged, this, [this](int v) {
        widenerValue_->setText(QStringLiteral("%1%").arg(v));
        emitSettings();
    });
    connect(exciterSlider_, &QSlider::valueChanged, this, [this](int v) {
        exciterValue_->setText(QStringLiteral("%1%").arg(v));
        emitSettings();
    });
    connect(reverbSlider_, &QSlider::valueChanged, this, [this](int v) {
        reverbValue_->setText(QStringLiteral("%1%").arg(v));
        emitSettings();
    });
}

player::MpvPlayer::AudioSettings AudioSettingsPanel::settings() const {
    player::MpvPlayer::AudioSettings settings;
    settings.levellingEnabled = levellingCheck_->isChecked();
    settings.ceilingEnabled = ceilingCheck_->isChecked();
    settings.ceilingDb = ceilingSlider_->value() / 10.0;
    settings.dialogueBoostDb = dialogueSlider_->value() / 10.0;
    settings.eqEnabled = eqCheck_->isChecked();
    settings.bassGainDb = bassSlider_->value() / 10.0;
    settings.stereoWidener = widenerSlider_->value() / 100.0;
    settings.exciterAmount = exciterSlider_->value() / 100.0;
    settings.reverbAmount = reverbSlider_->value() / 100.0;
    for (int i = 0; i < 10; ++i) {
        settings.eqGainDb[i] = eqSliders_[i]->value() / 10.0;
    }
    return settings;
}

void AudioSettingsPanel::emitSettings() { emit settingsChanged(settings()); }

} // namespace lightplay::ui

namespace lightplay::ui {
bool AudioSettingsPanel::preAnalysisEnabled() const {
    return preAnalysisCheck_->isChecked();
}
void AudioSettingsPanel::setPreAnalysisEnabled(bool enabled) {
    preAnalysisCheck_->setChecked(enabled);
}
void AudioSettingsPanel::setPreAnalysisStatus(const QString& text) {
    preAnalysisStatus_->setText(text);
}
bool AudioSettingsPanel::realtimeEnabled() const {
    return realtimeCheck_->isChecked();
}
void AudioSettingsPanel::setRealtimeEnabled(bool enabled) {
    realtimeCheck_->setChecked(enabled);
}
}  // namespace lightplay::ui
