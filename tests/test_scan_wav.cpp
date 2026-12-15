#include "player/scan_wav.hpp"

#include <QBuffer>
#include <QDataStream>

#include <cstdio>

namespace {
QByteArray wav(quint16 channels, quint16 bits, quint16 tag, const QByteArray& data) {
    QByteArray bytes;
    QDataStream s(&bytes,QIODevice::WriteOnly);
    s.setByteOrder(QDataStream::LittleEndian);
    const auto frameBytes = static_cast<quint16>(channels*(bits/8));
    s.writeRawData("RIFF",4);
    s << quint32(36 + data.size() + data.size()%2);
    s.writeRawData("WAVEfmt ",8);
    s << quint32{16} << tag << channels << quint32{48000}
      << quint32{48000} * frameBytes << frameBytes << bits;
    s.writeRawData("data",4);
    s << quint32(data.size());
    s.writeRawData(data.constData(),static_cast<int>(data.size()));
    if (data.size()%2) s << quint8{0};
    return bytes;
}

struct Result {
    bool ok{};
    std::size_t frames{};
    float sample{};
    float second{};
    int callbacks{};
};
Result read(QByteArray bytes, quint16 channels = 2, quint32 maxFrames = 1000,
            bool stopInitially = false, bool stopAfterFirst = false) {
    QBuffer file(&bytes);
    if (!file.open(QIODevice::ReadOnly)) return {};
    std::atomic<bool> stop{stopInitially};
    Result r;
    r.ok = lightplay::player::feedScanWav(file,channels,maxFrames,stop,
        [&](const float* block,std::size_t frames) {
            r.frames+=frames;
            if (r.callbacks++==0) {
                r.sample=block[0];
                r.second=channels>1 ? block[1] : 0.F;
            }
            if (stopAfterFirst) stop.store(true);
        });
    return r;
}
}

int main() {
    int failed = 0;
    const auto check = [&](bool ok, const char* name) {
        std::printf("%s %s\n",ok ? "PASS" : "FAIL",name);
        if (!ok) ++failed;
    };
    const auto sample = [](const char* raw, qsizetype n) { return QByteArray(raw,n); };
    QByteArray stereoData(4*1000,'\0');
    stereoData[1]=0x40;
    stereoData[3]=static_cast<char>(0xc0);
    const auto stereo=wav(2,16,1,stereoData);
    const auto decoded=read(stereo);
    check(decoded.ok && decoded.frames==1000 && decoded.callbacks==3 &&
          decoded.sample==0.5F && decoded.second==-0.5F,"stereo pcm chunks");
    const auto mono=read(wav(1,24,1,sample("\0\0\x80",3)),1);
    check(mono.ok && mono.sample==-1.F && mono.frames==1,"mono signed 24-bit with padding");
    const auto signed32=read(wav(1,32,1,sample("\0\0\0\xc0",4)),1);
    check(signed32.ok && signed32.sample==-0.5F,"mono signed 32-bit PCM");
    const auto floating=read(wav(1,32,3,sample("\0\0\0\x3f",4)),1);
    check(floating.ok && floating.sample==0.5F,"mono IEEE float");
    const auto nonfinite=read(wav(1,32,3,sample("\0\0\xc0\x7f",4)),1);
    check(!nonfinite.ok && nonfinite.callbacks==0,"rejected float");
    const auto mismatched=read(stereo,1);
    check(!mismatched.ok && mismatched.callbacks==0,"layout mismatch");
    auto wrongRate=stereo;
    wrongRate[24]=0;
    wrongRate[25]=static_cast<char>(0x7d); // 32 kHz is not the scan format
    const auto rejectedRate=read(wrongRate);
    check(!rejectedRate.ok && rejectedRate.callbacks==0,"sample rate mismatch");
    check(!read(stereo,2,999).ok && read(stereo,2,999).callbacks==0,"frame budget");
    check(!read(stereo.chopped(1)).ok && read(stereo.chopped(1)).callbacks==0,"truncated data");
    check(!read(stereo,2,1000,true).ok && read(stereo,2,1000,true).frames==0,"cancel before read");
    const auto cancelled=read(stereo,2,1000,false,true);
    check(!cancelled.ok && cancelled.frames==480 && cancelled.callbacks==1,"cancel between chunks");
    return failed ? 1 : 0;
}
