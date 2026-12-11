#pragma once

#include "lightplay/waveform/peaks.hpp"

#include <QWidget>
#include <vector>

namespace lightplay::ui {

// Optional waveform view (off by default; zero cost when hidden because
// peaks are only computed when the user enables it). Loud buckets are
// painted orange/red so scream and gunshot peaks are visible at a glance.
// Click seeks.
class WaveformWidget : public QWidget {
    Q_OBJECT
public:
    explicit WaveformWidget(QWidget* parent = nullptr);

    void setPeaks(std::vector<waveform::PeakBucket> peaks, double bucketsPerSecond);
    void setPositionSeconds(double seconds);
    void setDurationSeconds(double seconds);
    void clear();

signals:
    void seekRequested(double seconds);

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;

private:
    std::vector<waveform::PeakBucket> peaks_;
    double bucketsPerSecond_ = 50.0;
    double positionSeconds_ = 0.0;
    double durationSeconds_ = 0.0;
};

} // namespace lightplay::ui
