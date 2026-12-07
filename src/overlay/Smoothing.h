#pragma once
// Light smoothing of drawn players, scaled with speed by design: a per-player
// alpha-beta filter in world space over displayed frames. It tracks position
// and velocity, so a player moving steadily is followed with no lag, and only
// the frame-to-frame wobble of the game's positions (a few cm per frame at a
// sprint, most visible near the screen edges) is evened out. A standing or
// slow player is barely touched.
// Limits: the drawn position is never more than MaxCorrection from the read;
// a jump beyond ResetDistance, a gap between frames over MaxGap, a mesh or
// downed change restart the filter (drawn as read); dead players are drawn as
// read. The whole skeleton moves with the position; the pose and the camera
// are not changed.
#include "core/Reader.h"
#include <cmath>
#include <unordered_map>

namespace Wardogs {
class MotionSmoother {
public:
    static constexpr double Alpha=.4,Beta=.08;        // position and velocity gains per frame
    static constexpr double MaxCorrection=7.;          // cm, about one frame of sprinting
    static constexpr double ResetDistance=100.;        // cm from the filter's prediction
    static constexpr double MaxGap=.05;                // s between displayed frames
    struct Stats {int smoothed{},capped{};double correction{};}; // correction: sum of cm moved
    void Apply(Frame& frame,double now,Stats* stats=nullptr){
        ++stamp_;
        if(!frame.valid||!std::isfinite(now)){states_.clear();return;}
        for(auto& p:frame.players){
            if(p.dead){states_.erase(p.pawn);continue;}
            const Vector raw=p.position;
            auto it=states_.find(p.pawn);
            const double dt=it!=states_.end()?now-it->second.time:0;
            if(it==states_.end()||it->second.mesh!=p.mesh||it->second.downed!=p.downed||!(dt>0&&dt<=MaxGap)){
                states_[p.pawn]=State{raw,{},now,p.mesh,p.downed,false,stamp_};
                continue;
            }
            auto& s=it->second;s.stamp=stamp_;
            if(!s.hasVelocity){s.velocity=(raw-s.position)*(1/dt);s.position=raw;s.time=now;s.hasVelocity=true;continue;}
            const Vector predicted=s.position+s.velocity*dt;
            const Vector residual=raw-predicted;
            if(residual.Length()>ResetDistance){s=State{raw,{},now,p.mesh,p.downed,false,stamp_};continue;}
            Vector estimate=predicted+residual*Alpha;
            s.velocity=s.velocity+residual*(Beta/dt);
            Vector correction=estimate-raw;
            double length=correction.Length();
            if(length>MaxCorrection){correction=correction*(MaxCorrection/length);length=MaxCorrection;if(stats)++stats->capped;}
            estimate=raw+correction;
            s.position=estimate;s.time=now;
            if(length==0)continue;
            p.position=estimate;
            for(std::size_t bone=0;bone<22;++bone)if(p.boneValid[bone])p.bones[bone]=p.bones[bone]+correction;
            if(stats){++stats->smoothed;stats->correction+=length;}
        }
        std::erase_if(states_,[&](const auto& pair){return pair.second.stamp!=stamp_;});
    }
    void Clear(){states_.clear();}
private:
    struct State {Vector position,velocity;double time{};std::uint64_t mesh{};bool downed{},hasVelocity{};std::uint64_t stamp{};};
    std::unordered_map<std::uint64_t,State> states_;
    std::uint64_t stamp_{};
};
}
