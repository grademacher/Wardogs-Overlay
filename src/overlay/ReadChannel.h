#pragma once
// Frame-paced reads: the render loop triggers one motion read per displayed
// frame and waits for it up to a deadline; the motion worker takes triggers
// and publishes each read. A trigger that arrives while one is still pending
// replaces it (never a queue). A late read is still published and drawn on the
// next frame; the frame that missed it draws the previous read.
#include "overlay/RawMotion.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace Wardogs {
struct Published {
    std::shared_ptr<const RawHistory> history;
    std::uint64_t frameId{};  // the render frame whose trigger started this read
    double completedAt{};     // steady-clock seconds when the read finished
    double readMs{};          // capture wall time
};
class ReadChannel {
    mutable std::mutex mutex_;
    std::condition_variable triggered_,published_;
    std::optional<std::uint64_t> pending_;
    Published latest_{std::make_shared<const RawHistory>()};
    bool stopped_{};
    int coalesced_{};
public:
    void Trigger(std::uint64_t frameId){
        {std::lock_guard lock(mutex_);if(pending_)++coalesced_;pending_=frameId;}
        triggered_.notify_one();
    }
    std::optional<std::uint64_t> WaitTrigger(double timeoutSeconds){
        std::unique_lock lock(mutex_);
        triggered_.wait_for(lock,std::chrono::duration<double>(std::max(0.,timeoutSeconds)),[&]{return stopped_||pending_.has_value();});
        if(stopped_||!pending_)return std::nullopt;
        const auto id=*pending_;pending_.reset();return id;
    }
    void Publish(Published p){
        {
            std::lock_guard lock(mutex_);
            if(latest_.frameId>p.frameId)return;
            if(!p.history)p.history=std::make_shared<const RawHistory>();
            latest_=std::move(p);
        }
        published_.notify_all();
    }
    // True once a read for frameId (or a later frame) is published.
    bool WaitFor(std::uint64_t frameId,std::chrono::steady_clock::time_point deadline){
        std::unique_lock lock(mutex_);
        return published_.wait_until(lock,deadline,[&]{return stopped_||latest_.frameId>=frameId;})&&latest_.frameId>=frameId;
    }
    Published Latest() const {std::lock_guard lock(mutex_);return latest_;}
    void Stop(){
        {std::lock_guard lock(mutex_);stopped_=true;}
        triggered_.notify_all();published_.notify_all();
    }
    int TakeCoalesced(){std::lock_guard lock(mutex_);const int n=coalesced_;coalesced_=0;return n;}
};
// The display period the overlay actually runs at, from the gaps between
// swap-chain waits: the median of the last 32 (stalls and missed vsyncs are
// outliers), never longer than the DWM rate given as fallback. DWM reports one
// global rate, which can be slower than the overlay's own monitor; a deadline
// from it would then hold frames past vsync.
class FrameCadence {
    std::array<double,32> gaps_{};std::size_t next_{},count_{};
public:
    void Observe(double gap){
        if(!(gap>.002&&gap<=.1))return;
        gaps_[next_]=gap;next_=(next_+1)%gaps_.size();count_=std::min(count_+1,gaps_.size());
    }
    double Period(double fallback) const {
        if(count_<8)return fallback;
        auto sorted=gaps_;std::sort(sorted.begin(),sorted.begin()+count_);
        return std::min(sorted[count_/2],fallback);
    }
};
// Game frames between displayed frames, from the game clock each drawn read
// carries. Repeat: the same game frame drawn again (a moving player stalls on
// screen); Step: the next game frame; Skip: more than 1.5 game frames passed
// (a moving player jumps). One game frame is estimated as the 20th percentile
// of recent nonzero steps, so frequent skips do not inflate it.
class GameFrameSteps {
    double last_{};std::array<double,64> deltas_{};std::size_t next_{},count_{};
public:
    int repeats{},steps{},skips{},unknown{};
    // What the latest observation was (Unknown also when there was nothing
    // to compare).
    struct Kind {enum:int{Unknown=-1,Repeat,Step,Skip};};
    int last{Kind::Unknown};
    // Returns the game time since the previous observation in seconds, or -1
    // when there is nothing to compare.
    double Observe(double clock){
        last=Kind::Unknown;
        if(!(std::isfinite(clock)&&clock>0)){++unknown;last_=0;return -1;}
        if(last_<=0){last_=clock;return -1;}
        const double step=clock-last_;last_=clock;
        if(step==0){++repeats;last=Kind::Repeat;return 0;}
        if(step<0||step>1){++unknown;return -1;} // world change or a long gap
        const double frame=FramePeriod();
        deltas_[next_]=step;next_=(next_+1)%deltas_.size();count_=std::min(count_+1,deltas_.size());
        if(frame>0&&step>frame*1.5){++skips;last=Kind::Skip;}else{++steps;last=Kind::Step;}
        return step;
    }
    // Estimated game frame time in seconds; 0 until 8 steps were seen.
    double FramePeriod() const {
        if(count_<8)return 0;
        auto sorted=deltas_;std::sort(sorted.begin(),sorted.begin()+count_);
        return sorted[count_/5];
    }
    void ClearCounts(){repeats=steps=skips=unknown=0;}
};
// QPC ticks from 'now' to the next vblank, given any past or future vblank
// time and the refresh period. Exactly on a vblank: the next one.
inline long long UntilNextRefresh(long long now,long long vblank,long long period){
    if(period<=0)return 0;
    long long phase=(now-vblank)%period;if(phase<0)phase+=period;
    return period-phase;
}
// Summary of a sample window for the 15 s log lines.
class Spread {
    std::vector<float> values_;
public:
    void Add(double v){values_.push_back(float(v));}
    void Clear(){values_.clear();}
    std::size_t Count() const {return values_.size();}
    std::string Text(const char* unit) const {
        if(values_.empty())return {};
        auto sorted=values_;std::sort(sorted.begin(),sorted.end());
        double sum=0;for(float v:sorted)sum+=v;
        char text[96];
        std::snprintf(text,sizeof(text),"avg %.1f p95 %.1f max %.1f %s",sum/sorted.size(),
            double(sorted[std::min(sorted.size()-1,std::size_t(sorted.size()*.95))]),double(sorted.back()),unit);
        return text;
    }
};
}
