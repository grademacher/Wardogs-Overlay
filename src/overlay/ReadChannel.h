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
