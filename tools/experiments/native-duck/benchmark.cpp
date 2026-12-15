// Standalone experiment only: no mpv or production linkage.
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

using Frame = std::int64_t;
struct Window { Frame start, attack, hold, end; float scale; };

class Envelope {
    static constexpr std::size_t maxWindows = 8192, maxOverlap = 8;
    std::vector<Window> windows;
    static float gain(const Window& w, Frame f) noexcept {
        if (f < w.attack) {
            return 1.0f - (1.0f-w.scale)*float(f-w.start)/float(w.attack-w.start);
        }
        if (f <= w.hold) return w.scale;
        return 1.0f - (1.0f-w.scale)*float(w.end-f)/float(w.end-w.hold);
    }
public:
    explicit Envelope(std::vector<Window> v) : windows(std::move(v)) {
        if (windows.size() > maxWindows) throw std::invalid_argument("window limit");
        std::size_t left=0;
        for (std::size_t i=0; i<windows.size(); ++i) {
            const auto& w=windows[i];
            if (w.start < 0 || !(w.start < w.attack && w.attack <= w.hold && w.hold < w.end) ||
                !std::isfinite(w.scale) || w.scale < 0 || w.scale > 1 ||
                (i && (windows[i-1].start > w.start || windows[i-1].end > w.end)))
                throw std::invalid_argument("unsorted or invalid window");
            while (left<i && windows[left].end<=w.start) ++left;
            if (i-left+1>maxOverlap) throw std::invalid_argument("overlap limit");
        }
    }
    // An absolute media-frame index, never a counter since playback began.
    // Every call may follow a seek. The caller must supply an interleaved
    // buffer large enough for frames * channels.
    void process(Frame first, float* pcm, std::size_t frames, std::size_t channels) const {
        if (first<0 || !channels || channels>32 || (!pcm && frames) ||
            frames>std::size_t(std::numeric_limits<Frame>::max()-first) ||
            frames>std::numeric_limits<std::size_t>::max()/channels)
            throw std::invalid_argument("invalid media frame range");
        if (!frames || windows.empty()) return;
        const Frame stop=first+static_cast<Frame>(frames);
        auto left=std::upper_bound(windows.begin(),windows.end(),first,
                    [](Frame f,const Window& w){return f<w.end;});
        if (left==windows.end() || left->start>=stop) return;
        auto right=left;
        for (Frame f=first;f<stop;) {
            while (left!=right && left->end<=f) ++left;
            while (right!=windows.end() && right->start<=f) ++right;
            if (left==right) {
                if (right==windows.end() || right->start>=stop) break;
                f=right->start;
                continue;
            }
            float g=1.0f;
            for (auto i=left;i!=right;++i) g=std::min(g,gain(*i,f));
            if (g<1.0f) {
                auto* row=pcm+std::size_t(f-first)*channels;
                for (std::size_t ch=0;ch<channels;++ch) row[ch]*=g;
            }
            ++f;
        }
    }
};

void check(bool v) { if (!v) throw std::runtime_error("failed native envelope check"); }

double reference(const std::vector<Window>& windows, Frame f) {
    double g=1;
    for (const auto& w:windows) {
        if (f<w.start || f>=w.end) continue;
        const double a=std::clamp(double(f-w.start)/double(w.attack-w.start),0.0,1.0);
        const double b=std::clamp(double(w.end-f)/double(w.end-w.hold),0.0,1.0);
        g=std::min(g,1.0-(1.0-w.scale)*std::min(a,b));
    }
    return g;
}

void verify() {
    const std::vector<Window> plan{{600,840,1150,1800,0.45f},{1200,1460,2000,2450,0.25f},
                                   {10000,10400,10400,10999,0.60f}};
    const Envelope env(plan);
    // Includes discontinuous forward/backward seeks, overlap, 1/2/6 channels,
    // very short blocks, and unity spans between windows.
    for(auto ch : {1u,2u,6u}) for(auto start:{0,715,10400,1190,1450,10999,600,0})
        for(auto n:{1u,17u,512u,2200u}) {
            std::vector<float> pcm(n*ch);
            for(std::size_t i=0;i<pcm.size();++i) pcm[i]=i%2?-.73f:.31f;
            const auto before=pcm;
            env.process(start,pcm.data(),n,ch);
            for(std::size_t f=0;f<n;++f)
                for(std::size_t c=0;c<ch;++c)
                    check(std::abs(pcm[f*ch+c]-before[f*ch+c]*reference(plan,start+f))<1e-6);
        }
    auto rejects=[](std::vector<Window> w) {
        try { (void)Envelope(std::move(w)); } catch(const std::invalid_argument&) { return true; }
        return false;
    };
    check(rejects(std::vector<Window>(9,Window{0,1,2,3,.5f})));
    check(rejects(std::vector<Window>(8193,Window{0,1,2,3,.5f})));
    check(rejects({{0,1,2,3,std::numeric_limits<float>::quiet_NaN()}}));
    check(rejects({{0,1,10,15,.5f},{7,8,9,10,.5f}}));
    check(rejects({{2,2,10,15,.5f}}));
    std::cout<<"NATIVE_DUCK_CORRECTNESS overlap/minimum, no quiet boost, forward and backward seeks, bounds: PASS\n";
}

void bench(int rate, int kind) {
    constexpr int seconds=60, block=1024;
    const Frame count=Frame(rate)*seconds;
    std::vector<Window> plan;
    if(kind==0) plan.push_back({rate*10-12000,rate*10,rate*11,rate*11+16800,.446684f});
    if(kind==1) plan.push_back({12000,rate,rate*58,rate*58+16800,.446684f});
    if(kind==2) {
        for(Frame i=0;i+rate<count;i+=rate/2)
            plan.push_back({i,i+rate/8,i+rate/2,i+3*rate/4,.446684f});
    }
    const Envelope env(plan);
    std::vector<float> pcm(count*2);
    std::array<double,9> ms{};
    volatile float observable=0;
    for(auto& sample:ms) {
        std::fill(pcm.begin(),pcm.end(),0.5f);
        const auto start=std::chrono::steady_clock::now();
        for(Frame f=0;f<count;f+=block)
            env.process(f,pcm.data()+f*2,std::size_t(std::min<Frame>(block,count-f)),2);
        sample=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count();
        observable=pcm[std::size_t(rate)*20];
        check(observable<.24f);
    }
    std::sort(ms.begin(),ms.end());
    std::cout<<"NATIVE_DUCK_BENCH rate="<<rate<<" workload="<<kind
             <<" windows="<<plan.size()<<" wall_ms="<<ms[4]<<" min_ms="<<ms.front()
             <<" max_ms="<<ms.back()<<" audio_seconds=60\n";
}

int main() {
    verify();
    for(int rate:{48000,96000}) for(int kind:{0,1,2}) bench(rate,kind);
}
