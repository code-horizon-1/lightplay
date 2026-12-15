// Playback-boundary experiment only. No UI, FFmpeg or threading linkage.
#include <algorithm>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <utility>
#include <vector>

using Time = std::int64_t; // media milliseconds, not wall time
struct Window {
    Time begin, end;        // entire ramp, not only its loud plateau
    int millidb;
    bool operator==(const Window& other) const {
        return begin==other.begin && end==other.end && millidb==other.millidb;
    }
};
struct Snapshot {
    unsigned generation, revision;
    Time readyFrom, readyTo; // trusted contiguous analysed-and-sealed coverage
    std::vector<Window> windows;
};
static constexpr Time horizon=20000;
static bool intersects(Window w, Time from, Time to) {
    return w.begin<to && w.end>from;
}

class PlaybackPlans {
    unsigned generation=0, acceptedRevision=0;
    Time cursor=0;
    Snapshot active{};
    bool installed=false;
public:
    void reset(unsigned nextGeneration, Time seekTo) {
        generation=nextGeneration;
        acceptedRevision=0;
        cursor=seekTo;
        installed=false;
        active={};
    }
    bool publish(Snapshot s) {
        if (s.generation!=generation || s.revision<=acceptedRevision ||
            s.readyFrom<0 || cursor<s.readyFrom || cursor>=s.readyTo ||
            s.readyTo-s.readyFrom>horizon || s.windows.size()>128)
            return false;
        std::size_t left=0;
        for (std::size_t i=0;i<s.windows.size();++i) {
            const auto w=s.windows[i];
            if (w.begin<0 || w.end<=w.begin || w.millidb>=0 || w.millidb<-30000 ||
                !intersects(w,s.readyFrom,s.readyTo) ||
                (i && (s.windows[i-1].begin>w.begin || s.windows[i-1].end>w.end))) return false;
            while(left<i && s.windows[left].end<=w.begin) ++left;
            if(i-left+1>8) return false;
        }
        if(installed) {
            // An already sealed sample must not acquire a different ramp on
            // refresh. Compare whole windows touching the shared future.
            if(s.readyTo<active.readyTo) return false;
            const auto sharedTo=active.readyTo;
            std::vector<Window> previous, proposed;
            for(const auto w:active.windows)
                if(intersects(w,cursor,sharedTo) && cursor<sharedTo) previous.push_back(w);
            for(const auto w:s.windows)
                if(intersects(w,cursor,sharedTo) && cursor<sharedTo) proposed.push_back(w);
            if(previous!=proposed) return false;
        }
        active=std::move(s);
        acceptedRevision=active.revision;
        installed=true;
        return true;
    }
    // Renderer transaction: no partial acceptance if a block extends beyond
    // sealed analysis. Pass actual media frame timestamps in real integration.
    const Snapshot* render(unsigned g,Time from,Time to) {
        if(!installed || g!=generation || from!=cursor || to<=from || to>active.readyTo)
            return nullptr;
        cursor=to;
        return &active;
    }
};

static void check(bool x) { if(!x) throw std::runtime_error("rolling plan assertion failed"); }

int main() {
    constexpr Time length=7200000, block=20;
    std::vector<Window> truth;
    for(Time t=500;t+650<length;t+=460)
        truth.push_back({t-250,t+400,(t%3==0 ? -10000 : -7000)});
    const auto plan=[&](unsigned g,unsigned r,Time play) {
        Snapshot s{g,r,play,std::min(length,play+horizon),{}};
        for(const auto& w:truth) if(intersects(w,s.readyFrom,s.readyTo)) s.windows.push_back(w);
        return s;
    };
    PlaybackPlans p;
    p.reset(1,0);
    check(!p.render(1,0,block));
    check(p.publish(plan(1,1,0)));
    check(!p.publish(plan(1,1,0)));
    auto changed=plan(1,2,0);
    changed.windows[0].millidb=-12000;
    check(!p.publish(changed));
    auto shortCoverage=plan(1,2,0);
    --shortCoverage.readyTo;
    check(!p.publish(shortCoverage));
    unsigned revision=1,moves=0;
    for(Time t=0;t<length;t+=block) {
        if(t && t%10000==0) {
            check(p.publish(plan(1,++revision,t)));
            ++moves;
        }
        const auto* used=p.render(1,t,t+block);
        check(used!=nullptr);
        const auto it=std::upper_bound(truth.begin(),truth.end(),t,
                        [](Time f,const Window& w){return f<w.end;});
        for(auto w=it; w!=truth.end() && w->begin<t+block; ++w)
            check(std::find(used->windows.begin(),used->windows.end(),*w)!=used->windows.end());
    }
    p.reset(2,60000);
    check(!p.render(2,60000,60020));
    check(!p.publish(plan(1,revision+1,60000)));
    check(p.publish(plan(2,1,60000)));
    check(!p.render(1,60000,60020));
    check(p.render(2,60000,60020)!=nullptr);
    check(!p.render(2,60020,80001));
    check(p.render(2,60020,60040)!=nullptr);
    p.reset(3,10000);
    check(p.publish(plan(3,1,10000)));
    check(p.render(3,10000,10020)!=nullptr);
    p.reset(4,0);
    Snapshot tooDense{4,1,0,20000,std::vector<Window>(9,{0,500,-7000})};
    check(!p.publish(tooDense));
    auto oversized=plan(4,1,0); oversized.windows.resize(129,{19000,19500,-7000});
    check(!p.publish(oversized));
    std::cout<<"ROLLING_PLAN_PASS media_ms="<<length<<" windows="<<truth.size()
             <<" publications="<<moves+1<<" block_ms="<<block
             <<" stale/rewritten/partial/overlap plans rejected\n";
}
