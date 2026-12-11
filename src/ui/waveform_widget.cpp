#include "ui/waveform_widget.hpp"

#include "ui/theme.hpp"

#include <QMouseEvent>
#include <QPainter>
#include <algorithm>
#include <cmath>

namespace lightplay::ui {

WaveformWidget::WaveformWidget(QWidget* parent) : QWidget(parent) {
    setMinimumHeight(64);
    setCursor(Qt::PointingHandCursor);
    setToolTip(tr("Audio waveform. Orange/red peaks are loud sections "
                  "(screams, gunshots). Click to seek."));
}

void WaveformWidget::setPeaks(std::vector<waveform::PeakBucket> peaks,
                              double bucketsPerSecond) {
    peaks_ = std::move(peaks);
    bucketsPerSecond_ = bucketsPerSecond;
    update();
}

void WaveformWidget::setPositionSeconds(double seconds) {
    positionSeconds_ = seconds;
    update();
}

void WaveformWidget::setDurationSeconds(double seconds) {
    durationSeconds_ = seconds;
    update();
}

void WaveformWidget::clear() {
    peaks_.clear();
    positionSeconds_ = 0.0;
    durationSeconds_ = 0.0;
    update();
}

void WaveformWidget::paintEvent(QPaintEvent* /*event*/) {
    // Timeline is painted in absolute left-to-right coordinates (start
    // at the left) in both LTR and RTL interfaces, matching the seek
    // bar; mousePressEvent uses the same mapping, so they never drift.
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing, false);
    const ThemeTokens& tokens = theme();
    painter.fillRect(rect(), tokens.surface);

    if (peaks_.empty() || durationSeconds_ <= 0.0) {
        painter.setPen(tokens.textSecondary);
        painter.drawText(rect(), Qt::AlignCenter,
                         tr("Waveform appears here when enabled"));
        return;
    }

    const double widthPx = static_cast<double>(width());
    const double heightPx = static_cast<double>(height());
    const double midY = heightPx * 0.5;
    const double bucketsPerPixel =
        static_cast<double>(peaks_.size()) / std::max(1.0, widthPx);

    for (int x = 0; x < width(); ++x) {
        const std::size_t begin =
            static_cast<std::size_t>(static_cast<double>(x) * bucketsPerPixel);
        const std::size_t end = std::min(
            peaks_.size(),
            begin + static_cast<std::size_t>(std::ceil(bucketsPerPixel)) + 1);
        float minSample = 0.0f;
        float maxSample = 0.0f;
        bool loud = false;
        for (std::size_t i = begin; i < end; ++i) {
            minSample = std::min(minSample, peaks_[i].minSample);
            maxSample = std::max(maxSample, peaks_[i].maxSample);
            loud = loud || peaks_[i].loud;
        }
        const double peak = std::max(std::abs(minSample), std::abs(maxSample));
        QColor colour = tokens.waveform;
        if (loud) {
            colour = peak > 0.89 ? tokens.dangerPeak : tokens.loudPeak;
        }
        painter.setPen(colour);
        const int yTop = static_cast<int>(midY - maxSample * midY);
        const int yBottom = static_cast<int>(midY - minSample * midY);
        painter.drawLine(x, yTop, x, std::max(yTop + 1, yBottom));
    }

    // Playhead.
    const double fraction =
        std::clamp(positionSeconds_ / durationSeconds_, 0.0, 1.0);
    const int playheadX = static_cast<int>(fraction * widthPx);
    painter.setPen(QPen(tokens.accent, 2));
    painter.drawLine(playheadX, 0, playheadX, height());
}

void WaveformWidget::mousePressEvent(QMouseEvent* event) {
    if (durationSeconds_ > 0.0 && width() > 0) {
        const double fraction =
            std::clamp(static_cast<double>(event->position().x()) / width(), 0.0, 1.0);
        emit seekRequested(fraction * durationSeconds_);
    }
    QWidget::mousePressEvent(event);
}

} // namespace lightplay::ui
