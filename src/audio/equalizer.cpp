#include "lightplay/audio/equalizer.hpp"

#include <cmath>

namespace lightplay::audio {

Equalizer::Equalizer(double sampleRateHz, std::size_t channels)
    : sampleRateHz_(sampleRateHz), channels_(channels) {
    setBands(defaultTenBands());
}

void Equalizer::setSampleRate(double sampleRateHz) {
    sampleRateHz_ = sampleRateHz;
    rebuild(true);
}

void Equalizer::setChannels(std::size_t channels) {
    channels_ = channels;
    rebuild(true);
}

void Equalizer::setBands(const std::vector<EqBand>& bands) {
    bands_ = bands;
    rebuild(true);
}

void Equalizer::setBandGain(std::size_t index, double gainDb) {
    if (index >= bands_.size()) {
        return;
    }
    bands_[index].gainDb = gainDb;
    sections_[index].setTargetCoefficients(designBiquad(
        bands_[index].type, sampleRateHz_, bands_[index].frequencyHz,
        bands_[index].q, bands_[index].gainDb));
}

void Equalizer::reset() noexcept {
    for (auto& section : sections_) {
        section.reset();
    }
}

void Equalizer::rebuild(bool snap) {
    sections_.clear();
    sections_.reserve(bands_.size());
    for (const EqBand& band : bands_) {
        Biquad section(channels_);
        section.setTargetCoefficients(designBiquad(band.type, sampleRateHz_,
                                                   band.frequencyHz, band.q,
                                                   band.gainDb));
        if (snap) {
            section.snapToTarget();
        }
        sections_.push_back(section);
    }
}

void Equalizer::process(float* interleaved, std::size_t frames) noexcept {
    if (!enabled_ || interleaved == nullptr) {
        return;
    }
    for (auto& section : sections_) {
        section.process(interleaved, frames);
    }
}

std::vector<EqBand> Equalizer::defaultTenBands() {
    const double freqs[] = {31.5, 63, 125, 250, 500, 1000, 2000, 4000, 8000, 16000};
    std::vector<EqBand> bands;
    bands.reserve(10);
    for (int i = 0; i < 10; ++i) {
        EqBand band;
        band.frequencyHz = freqs[i];
        band.q = 1.41;
        band.type = (i == 0) ? FilterType::LowShelf
                             : (i == 9 ? FilterType::HighShelf : FilterType::Peaking);
        bands.push_back(band);
    }
    return bands;
}

} // namespace lightplay::audio
