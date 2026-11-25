#pragma once
// Live-test diagnostics for prediction jitter (2026-11-24). Measures how other
// players' root positions actually advance between our captures: if the game
// updates them in steps (network rate) rather than every frame, consecutive
// captures repeat a position exactly and then jump a double step, which
// extrapolation turns into jitter. Motion-thread only; no memory reads.
#include "core/Reader.h"
#include <algorithm>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Wardogs {
class StepStats {
public:
    // A player counts as moving when its average speed over its last four
    // steps exceeds this (1 m/s); only moving players' steps are measured.
    static constexpr double MovingSpeed=100.;
    static constexpr double MaxGap=.1;

    void Add(const Frame& frame,double time){
        seen_.clear();
        for(const auto& p:frame.players){
            seen_.insert(p.pawn);
            auto it=tracks_.find(p.pawn);
            if(it==tracks_.end()||it->second.state!=p.state||it->second.mesh!=p.mesh||it->second.dead!=p.dead){
                tracks_[p.pawn]=Track{p.position,time,p.state,p.mesh,p.dead};continue;
            }
            Track& t=it->second;
            const double dt=time-t.time;
            if(!(dt>0)||dt>MaxGap){t=Track{p.position,time,p.state,p.mesh,p.dead};continue;}
            const double moved=(p.position-t.position).Length();
            const double speed=moved/dt;
            const double average=t.count?t.sum/t.count:0;
            if(t.count>=2&&average>MovingSpeed){
                ++steps_;
                if(moved==0)++repeats_;
                ratios_.push_back(float(speed/average));
            }
            t.speeds[t.next]=speed;t.next=(t.next+1)%t.speeds.size();
            t.count=std::min<int>(t.count+1,int(t.speeds.size()));
            t.sum=0;for(int i=0;i<t.count;++i)t.sum+=t.speeds[i];
            t.position=p.position;t.time=time;
        }
        std::erase_if(tracks_,[&](const auto& e){return !seen_.contains(e.first);});
    }
    // One summary line for the window, then resets it. Empty when no moving
    // player was measured.
    std::string Report(){
        if(!steps_)return {};
        std::sort(ratios_.begin(),ratios_.end());
        auto at=[&](double q){return ratios_[std::min(ratios_.size()-1,std::size_t(q*double(ratios_.size())))];};
        char line[200];
        std::snprintf(line,sizeof(line),"moving steps %d | exact repeats %.1f%% | speed vs recent avg p10 %.2f p50 %.2f p90 %.2f",
            steps_,100.*repeats_/steps_,at(.1),at(.5),at(.9));
        steps_=repeats_=0;ratios_.clear();
        return line;
    }
    int Steps() const {return steps_;}
    int Repeats() const {return repeats_;}
private:
    struct Track {
        Vector position;double time{};std::uint64_t state{},mesh{};bool dead{};
        std::array<double,4> speeds{};int next{},count{};double sum{};
    };
    std::unordered_map<std::uint64_t,Track> tracks_;
    std::unordered_set<std::uint64_t> seen_;
    std::vector<float> ratios_;
    int steps_{},repeats_{};
};
}
