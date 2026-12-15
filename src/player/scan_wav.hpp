#pragma once

#include <QByteArray>
#include <QIODevice>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstddef>

namespace lightplay::player {

// This is the private format written by the local analysis decoder, not a
// general-purpose media importer. Validate shape before calling the sink.
template<class Sink>
[[nodiscard]] bool feedScanWav(QIODevice& file, quint16 expectedChannels,
                               quint32 maxFrames, const std::atomic<bool>& stop,
                               Sink&& sink) {
    constexpr qint64 headerBudget = 64 * 1024;
    if (expectedChannels < 1 || expectedChannels > 2 || maxFrames == 0 ||
        maxFrames > 64 * 48000 || stop.load() || file.isSequential() ||
        file.pos() != 0 || file.size() < 44 ||
        file.size() > headerBudget + qint64{maxFrames} * expectedChannels * 4)
        return false;
    const auto header = file.read(12);
    if (header.size() != 12 || !header.startsWith("RIFF") || header.mid(8,4) != "WAVE" ||
        qFromLittleEndian<quint32>(header.constData()+4) + 8LL != file.size())
        return false;

    quint16 format = 0, sampleBytes = 0, frameBytes = 0;
    while (!stop.load() && file.pos() + 8 <= file.size() && file.pos() <= headerBudget) {
        const auto chunk = file.read(8);
        if (chunk.size() != 8) return false;
        const qint64 size = qFromLittleEndian<quint32>(chunk.constData()+4);
        const qint64 next = file.pos() + size + size%2;
        if (next > file.size()) return false;
        if (chunk.startsWith("fmt ")) {
            if (format != 0 || size < 16 || size > 256) return false;
            const auto fmt = file.read(size);
            if (fmt.size() != size) return false;
            const auto* data = fmt.constData();
            format = qFromLittleEndian<quint16>(data);
            const auto channels = qFromLittleEndian<quint16>(data+2);
            const auto rate = qFromLittleEndian<quint32>(data+4);
            const auto byteRate = qFromLittleEndian<quint32>(data+8);
            frameBytes = qFromLittleEndian<quint16>(data+12);
            const auto bits = qFromLittleEndian<quint16>(data+14);
            if (format == 0xfffe) {
                constexpr char pcmGuidTail[] = "\0\0\0\0\x10\0\x80\0\0\xaa\0\x38\x9b\x71";
                if (size < 40 || qFromLittleEndian<quint16>(data+16) < 22 ||
                    qFromLittleEndian<quint16>(data+18) != bits ||
                    fmt.mid(26,14) != QByteArray(pcmGuidTail,14)) return false;
                format = qFromLittleEndian<quint16>(data+24);
            }
            if (!((format == 1 && (bits == 16 || bits == 24 || bits == 32)) ||
                  (format == 3 && bits == 32))) return false;
            sampleBytes = static_cast<quint16>(bits/8);
            if (channels != expectedChannels || rate != 48000 ||
                frameBytes != sampleBytes * channels || byteRate != rate * frameBytes)
                return false;
        } else if (chunk.startsWith("data")) {
            if (format == 0 || size == 0 || size % frameBytes != 0 ||
                size/frameBytes > maxFrames) return false;
            const auto count = static_cast<quint32>(size/frameBytes);
            std::array<float, 960> pcm{};
            for (quint32 first = 0; first < count; first += 480) {
                if (stop.load()) return false;
                const auto frames = std::min<quint32>(480, count-first);
                const auto raw = file.read(frames*frameBytes);
                if (raw.size() != frames*frameBytes) return false;
                for (quint32 i=0; i<frames*expectedChannels; ++i) {
                    const auto* p = raw.constData() + i*sampleBytes;
                    auto& v = pcm[i];
                    if (format == 3) {
                        v = std::bit_cast<float>(qFromLittleEndian<quint32>(p));
                        if (!std::isfinite(v)) return false;
                    } else if (sampleBytes == 2) {
                        v = static_cast<float>(qFromLittleEndian<qint16>(p))/32768.F;
                    } else if (sampleBytes == 3) {
                        const int x = static_cast<unsigned char>(p[0]) |
                                     (static_cast<unsigned char>(p[1]) << 8) |
                                     (static_cast<unsigned char>(p[2]) << 16);
                        v = static_cast<float>(x >= 0x800000 ? x-0x1000000 : x)/8388608.F;
                    } else {
                        v = static_cast<float>(qFromLittleEndian<qint32>(p)/2147483648.0);
                    }
                }
                if (stop.load()) return false;
                sink(pcm.data(),static_cast<std::size_t>(frames));
            }
            return !stop.load();
        }
        if (!file.seek(next)) return false;
    }
    return false;
}

} // namespace lightplay::player
