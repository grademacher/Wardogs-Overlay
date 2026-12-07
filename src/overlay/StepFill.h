#pragma once
// Step fill: the game updates some players' positions only every few game
// frames (live 2026-12-07: every 40, 80 or 120 ms, longer farther away) and
// holds them in between, so a running player moves in leaps. While a moving
// player's position is held exactly, the player is drawn carrying on at the
// speed of the last leap (leap / time since the one before), for at most that
// time plus Slack. When the next leap arrives the drawn position continues
// from where it was and eases onto the read (time constant Ease); a steady
// runner then moves evenly, with no lag. A player who stops between leaps is
// drawn up to one leap ahead, then eases back onto the read.
// Players the game moves every frame are drawn exactly as read. A gap between
// displayed frames over MaxGap, a leap over Teleport, a mesh or downed change
// restart a player (drawn as read); dead players are drawn as read. The whole
// skeleton moves with the position.
#include "core/Reader.h"
#include <cmath>
#include <unordered_map>

namespace Wardogs {
class StepFill {
public:
    static constexpr double Slack=.01;          // s past the last leap's interval
    static constexpr double Ease=.03;           // s, time constant of the catch-up
    static constexpr double MaxInterval=.3;     // s between leaps; longer: the player was standing
    static constexpr double MaxSpeed=2000.;     // cm/s
    static constexpr double MaxOffset=100.;     // cm; farther: drawn as read
    static constexpr double Teleport=500.;      // cm in one leap
    static constexpr double MaxGap=.05;         // s between displayed frames
    struct Stats {int filled{},stops{};double shift{};}; // shift: sum of cm drawn off the read
    void Apply(Frame& frame,double now,Stats* stats=nullptr){
        ++stamp_;
        if(!frame.valid||!std::isfinite(now)){states_.clear();return;}
        for(auto& p:frame.players){
            if(p.dead){states_.erase(p.pawn);continue;}
            const Vector raw=p.position;
            auto it=states_.find(p.pawn);
            const double dt=it!=states_.end()?now-it->second.time:0;
            if(it==states_.end()||it->second.mesh!=p.mesh||it->second.downed!=p.downed||!(dt>0&&dt<=MaxGap)||(raw-it->second.raw).Length()>Teleport){
                states_[p.pawn]=State{raw,raw,{},{},now,now,0,p.mesh,p.downed,false,false,stamp_};
                continue;
            }
            auto& s=it->second;s.stamp=stamp_;
            const Vector previousDrawn=s.drawn;
            const double decay=std::exp(-dt/Ease);
            s.offset=s.offset*decay;
            Vector target=raw;
            const bool held=raw.x==s.raw.x&&raw.y==s.raw.y&&raw.z==s.raw.z;
            if(!held){
                // Continue from the drawn position: by the filled speed, or as
                // the read moved (exactly 0 for a player drawn as read).
                s.offset=s.filling?previousDrawn+s.velocity*dt-raw:(previousDrawn-s.raw)*decay;
                const double interval=now-s.changed;
                s.velocity=(raw-s.raw)*(1/interval);
                s.hasVelocity=interval<=MaxInterval&&s.velocity.Length()<=MaxSpeed;
                s.interval=interval;s.changed=now;s.raw=raw;s.filling=false;
            }
            else if(s.hasVelocity){
                const double since=now-s.changed;
                if(since<=s.interval+Slack){target=raw+s.velocity*since;s.filling=true;if(stats)++stats->filled;}
                else{
                    if(s.filling&&stats)++stats->stops;
                    if(s.filling)s.offset=previousDrawn-raw;
                    s.filling=false;s.hasVelocity=false;
                }
            }
            if(s.offset.Length()>MaxOffset)s.offset={};
            const Vector drawn=target+s.offset;
            s.drawn=drawn;s.time=now;
            const Vector shift=drawn-raw;
            const double length=shift.Length();
            if(length==0)continue;
            p.position=drawn;
            for(std::size_t bone=0;bone<22;++bone)if(p.boneValid[bone])p.bones[bone]=p.bones[bone]+shift;
            if(stats)stats->shift+=length;
        }
        std::erase_if(states_,[&](const auto& pair){return pair.second.stamp!=stamp_;});
    }
    void Clear(){states_.clear();}
private:
    struct State {Vector raw,drawn,velocity,offset;double time{},changed{},interval{};std::uint64_t mesh{};bool downed{},hasVelocity{},filling{};std::uint64_t stamp{};};
    std::unordered_map<std::uint64_t,State> states_;
    std::uint64_t stamp_{};
};
}
