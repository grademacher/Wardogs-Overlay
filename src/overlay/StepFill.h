#pragma once
// Step fill: the game updates players away from the view axis only every few
// game frames (live 2026-12-07: every frame within ~15 degrees, 40-80 ms at
// 15-30, 120 ms beyond, 160 ms far away) and holds their positions in
// between, so a running player moves in leaps. While a moving player's
// position is held exactly, the player is drawn carrying on at the speed of
// the last leap (leap / game time since the one before, from the game's
// clock), for at most that interval plus Slack. An update later than that is
// waited for: the skeleton stays where it is (never pulled back) until
// HoldFactor times the interval has passed; only then is the player taken as
// stopped and eased back onto the read. When an update arrives the drawn
// position continues from where it was and eases onto the read (time
// constant Ease); a steady runner then moves evenly, with no lag. A player
// who stops between updates is drawn up to one leap (plus Slack) ahead, waits,
// then eases back.
// Players the game moves every frame are drawn exactly as read. Players
// without a skeleton (radar-only, unread), dead players, a gap between
// displayed frames over MaxGap, a leap over Teleport, a mesh or downed change:
// drawn as read (the latter restart the player). The whole skeleton moves
// with the position.
#include "core/Reader.h"
#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace Wardogs {
class StepFill {
public:
    static constexpr double Slack=.02;          // s past the last interval: an update up to 2 frames late
    static constexpr double HoldFactor=2.;      // wait up to this many intervals before taking a stop
    static constexpr double Ease=.03;           // s, time constant of the catch-up
    static constexpr double MaxInterval=.3;     // s between leaps; longer: the player was standing
    static constexpr double MaxSpeed=2000.;     // cm/s
    static constexpr double MaxOffset=100.;     // cm; farther: drawn as read
    static constexpr double Teleport=500.;      // cm in one leap
    static constexpr double MaxGap=.05;         // s between displayed frames
    static constexpr int Angles=4;              // 0-15, 15-30, 30-45, 45+ degrees from the view axis
    struct Angle {int frames{},filled{};double shift{};};
    struct Stats {int filled{},holds{},stops{};double shift{};Angle angles[Angles];}; // shift: sum of cm drawn off the read
    // now: display clock (s). The game's clock (frame.gameTime) times the
    // intervals between updates when known.
    void Apply(Frame& frame,double now,Stats* stats=nullptr){
        constexpr double rad=3.14159265358979323846/180.;
        ++stamp_;
        if(!frame.valid||!std::isfinite(now)){states_.clear();return;}
        const double clock=frame.gameTime>0&&std::isfinite(frame.gameTime)?frame.gameTime:now;
        const double pitch=frame.camera.rotation.x*rad,yaw=frame.camera.rotation.y*rad;
        const Vector forward{std::cos(pitch)*std::cos(yaw),std::cos(pitch)*std::sin(yaw),std::sin(pitch)};
        for(auto& p:frame.players){
            if(p.dead||!p.hasBones){states_.erase(p.pawn);continue;}
            int angle=0;
            {
                const Vector to=p.position-frame.camera.location;const double length=to.Length();
                if(length>0)angle=std::min(Angles-1,int(std::acos(std::clamp(to.Dot(forward)/length,-1.,1.))/rad/15));
            }
            if(stats)++stats->angles[angle].frames;
            const Vector raw=p.position;
            auto it=states_.find(p.pawn);
            const double dt=it!=states_.end()?now-it->second.time:0;
            if(it==states_.end()||it->second.mesh!=p.mesh||it->second.downed!=p.downed||!(dt>0&&dt<=MaxGap)||(raw-it->second.raw).Length()>Teleport){
                State fresh;fresh.raw=fresh.drawn=raw;fresh.time=fresh.changed=now;fresh.changedClock=clock;fresh.mesh=p.mesh;fresh.downed=p.downed;fresh.stamp=stamp_;
                states_[p.pawn]=fresh;
                continue;
            }
            auto& s=it->second;s.stamp=stamp_;
            const Vector previousDrawn=s.drawn;
            const double decay=std::exp(-dt/Ease);
            s.offset=s.offset*decay;
            Vector target=raw;
            const bool held=raw.x==s.raw.x&&raw.y==s.raw.y&&raw.z==s.raw.z;
            if(!held){
                // Continue from the drawn position: by the filled speed, from
                // where a late update was waited for, or as the read moved
                // (exactly 0 for a player drawn as read).
                s.offset=s.mode==Filling?previousDrawn+s.velocity*dt-raw:s.mode==Holding?previousDrawn-raw:(previousDrawn-s.raw)*decay;
                const double interval=clock-s.changedClock;
                s.hasVelocity=interval>0&&interval<=MaxInterval;
                s.velocity=s.hasVelocity?(raw-s.raw)*(1/interval):Vector{};
                if(s.velocity.Length()>MaxSpeed){s.hasVelocity=false;s.velocity={};}
                s.interval=interval;s.changed=now;s.changedClock=clock;s.raw=raw;s.mode=Raw;
            }
            else if(s.hasVelocity){
                const double since=now-s.changed;
                if(since<=s.interval+Slack){target=raw+s.velocity*since;s.mode=Filling;if(stats){++stats->filled;++stats->angles[angle].filled;}}
                else if(since<=s.interval*HoldFactor+Slack){s.offset=previousDrawn-raw;if(s.mode!=Holding&&stats)++stats->holds;s.mode=Holding;}
                else{
                    if(stats)++stats->stops;
                    s.offset=previousDrawn-raw;s.mode=Raw;s.hasVelocity=false;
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
            if(stats){stats->shift+=length;stats->angles[angle].shift+=length;}
        }
        std::erase_if(states_,[&](const auto& pair){return pair.second.stamp!=stamp_;});
    }
    void Clear(){states_.clear();}
private:
    enum Mode {Raw,Filling,Holding};
    struct State {Vector raw,drawn,velocity,offset;double time{},changed{},changedClock{},interval{};std::uint64_t mesh{};bool downed{},hasVelocity{};Mode mode{Raw};std::uint64_t stamp{};};
    std::unordered_map<std::uint64_t,State> states_;
    std::uint64_t stamp_{};
};
}
