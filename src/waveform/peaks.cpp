#include "lightplay/waveform/peaks.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace lightplay::waveform {
namespace {

constexpr char kMagic[4] = {'L', 'P', 'W', '1'};

std::int16_t toInt16(float v) noexcept {
    const float clamped = std::isfinite(v) ? std::clamp(v, -1.0f, 1.0f) : 0.0f;
    return static_cast<std::int16_t>(std::lround(clamped * 32767.0f));
}
float fromInt16(std::int16_t v) noexcept {
    return static_cast<float>(v) / 32767.0f;
}
void appendU32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>((v >> (8 * i)) & 0xFF));
    }
}
bool readU32(const std::vector<std::uint8_t>& in, std::size_t& pos, std::uint32_t& v) {
    if (pos + 4 > in.size()) {
        return false;
    }
    v = 0;
    for (int i = 0; i < 4; ++i) {
        v |= static_cast<std::uint32_t>(in[pos + i]) << (8 * i);
    }
    pos += 4;
    return true;
}

} // namespace

std::vector<PeakBucket> computePeaks(const float* interleaved, std::size_t frames,
                                     const PeaksConfig& config) {
    std::vector<PeakBucket> out;
    if (interleaved == nullptr || frames == 0 || config.channels == 0 ||
        config.channels > 64 || !std::isfinite(config.sampleRateHz) ||
        config.sampleRateHz <= 0.0 || !std::isfinite(config.bucketsPerSecond) ||
        config.bucketsPerSecond <= 0.0) {
        return out;
    }
    const double rate = std::clamp(config.sampleRateHz, 1000.0, 384000.0);
    const double bps = std::clamp(config.bucketsPerSecond, 0.1, 10000.0);
    const std::size_t bucketFrames = static_cast<std::size_t>(std::max(
        1.0, std::round(rate / bps)));
    const std::size_t buckets = (frames + bucketFrames - 1) / bucketFrames;
    out.resize(buckets);
    const double loudLinear = std::pow(10.0,
        (std::isfinite(config.loudThresholdDb)
             ? std::clamp(config.loudThresholdDb, -120.0, 0.0) : -9.0) / 20.0);

    for (std::size_t b = 0; b < buckets; ++b) {
        const std::size_t begin = b * bucketFrames;
        const std::size_t end = std::min(frames, begin + bucketFrames);
        float minSample = 0.0f;
        float maxSample = 0.0f;
        double sumSquares = 0.0;
        std::size_t count = 0;
        for (std::size_t f = begin; f < end; ++f) {
            for (std::size_t ch = 0; ch < config.channels; ++ch) {
                const float raw = interleaved[f * config.channels + ch];
                const float s = std::isfinite(raw) ? raw : 0.0f;
                minSample = std::min(minSample, s);
                maxSample = std::max(maxSample, s);
                sumSquares += static_cast<double>(s) * s;
                ++count;
            }
        }
        PeakBucket& bucket = out[b];
        bucket.minSample = minSample;
        bucket.maxSample = maxSample;
        bucket.rms = count > 0 ? static_cast<float>(std::sqrt(
                                     sumSquares / static_cast<double>(count)))
                               : 0.0f;
        bucket.loud = std::max(std::abs(minSample), std::abs(maxSample)) >= loudLinear;
    }
    return out;
}

std::vector<std::uint8_t> serialisePeaks(const std::vector<PeakBucket>& peaks,
                                         double bucketsPerSecond) {
    std::vector<std::uint8_t> out;
    out.reserve(16 + peaks.size() * 6);
    out.insert(out.end(), kMagic, kMagic + 4);
    appendU32(out, static_cast<std::uint32_t>(peaks.size()));
    const double rate = std::isfinite(bucketsPerSecond)
                            ? std::clamp(bucketsPerSecond, 0.0, 10000.0) : 50.0;
    appendU32(out, static_cast<std::uint32_t>(std::lround(rate * 100.0)));
    appendU32(out, 0);  // reserved
    for (const PeakBucket& p : peaks) {
        const std::int16_t values[3] = {toInt16(p.minSample), toInt16(p.maxSample),
                                        toInt16(p.rms)};
        for (std::int16_t v : values) {
            const auto u = static_cast<std::uint16_t>(v);
            out.push_back(static_cast<std::uint8_t>(u & 0xFF));
            out.push_back(static_cast<std::uint8_t>((u >> 8) & 0xFF));
        }
    }
    return out;
}

bool deserialisePeaks(const std::vector<std::uint8_t>& bytes,
                      std::vector<PeakBucket>& peaksOut,
                      double& bucketsPerSecondOut) {
    if (bytes.size() < 16 || std::memcmp(bytes.data(), kMagic, 4) != 0) {
        return false;
    }
    std::size_t pos = 4;
    std::uint32_t count = 0;
    std::uint32_t rateTimes100 = 0;
    std::uint32_t reserved = 0;
    if (!readU32(bytes, pos, count) || !readU32(bytes, pos, rateTimes100) ||
        !readU32(bytes, pos, reserved)) {
        return false;
    }
    if (bytes.size() != 16 + static_cast<std::size_t>(count) * 6) {
        return false;
    }
    peaksOut.resize(count);
    bucketsPerSecondOut = static_cast<double>(rateTimes100) / 100.0;
    for (std::uint32_t i = 0; i < count; ++i) {
        std::int16_t values[3];
        for (int k = 0; k < 3; ++k) {
            const std::uint16_t u = static_cast<std::uint16_t>(
                bytes[pos] | (static_cast<std::uint16_t>(bytes[pos + 1]) << 8));
            values[k] = static_cast<std::int16_t>(u);
            pos += 2;
        }
        peaksOut[i].minSample = fromInt16(values[0]);
        peaksOut[i].maxSample = fromInt16(values[1]);
        peaksOut[i].rms = fromInt16(values[2]);
        peaksOut[i].loud =
            std::max(std::abs(peaksOut[i].minSample), std::abs(peaksOut[i].maxSample)) >=
            0.355f;  // -9 dB default threshold
    }
    return true;
}

} // namespace lightplay::waveform
