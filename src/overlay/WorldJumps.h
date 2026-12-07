#pragma once
// Diagnostic: how unevenly players move in the game world, from the composed
// read before step fill and smoothing, by angle from the view axis and by
// distance from the camera. Over three consecutive displayed frames, the jump
// is the position's second difference in cm: 0 for a steady path, one step
// for a stall or a double step, larger for a snap or a leap after held frames.
// Only posed players (read this capture; unread and radar-only ones lose
// their pose) that are moving count: the last change of position was over
// 1 m/s, within MaxStill. Held: the position did not change at all from the
// frame before while moving (the game holding it between updates). A big
// jump (over BigJump) starts an event; the next frame's jump back is part of
// the same one. The time between one player's events shows whether leaps come
// on a schedule.
// A displayed-frame gap, a move over Teleport, a mesh, downed or dead change
// restart a player's track.
#include "core/Reader.h"
#include "overlay/ReadChannel.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <unordered_map>
#include <vector>

namespace Wardogs {
class WorldJumps {
public:
    static constexpr int Angles=4;              // 0-15, 15-30, 30-45, 45+ degrees from the view axis
    static constexpr int Bands=4;               // 0-25, 25-50, 50-100, 100+ m
    static constexpr double BigJump=15.;        // cm
    static constexpr double Moving=100.;        // cm/s over the last change
    static constexpr double MaxStill=.3;        // s since the last change that still counts as moving
    static constexpr double Teleport=500.;      // cm in one displayed frame
    struct Band {Spread jump;double moving{};int events{},held{};std::vector<double> apart;}; // moving: s; apart: ms
    Band cells[Angles][Bands];
    static int BandOf(double cm){return cm<2500?0:cm<5000?1:cm<10000?2:3;}
    static int AngleOf(double degrees){return std::min(Angles-1,int(degrees/15));}
    void Observe(std::uint64_t frameIndex,const Frame& frame,double now){
        constexpr double rad=3.14159265358979323846/180.;
        if(!frame.valid){tracks_.clear();return;}
        const double pitch=frame.camera.rotation.x*rad,yaw=frame.camera.rotation.y*rad;
        const Vector forward{std::cos(pitch)*std::cos(yaw),std::cos(pitch)*std::sin(yaw),std::sin(pitch)};
        for(const auto& p:frame.players){
            if(p.dead||!p.hasBones){tracks_.erase(p.pawn);continue;}
            auto& t=tracks_[p.pawn];
            const bool next=t.n>0&&t.frame+1==frameIndex&&t.mesh==p.mesh&&t.downed==p.downed&&(p.position-t.p1).Length()<=Teleport;
            if(!next){t=Track{};t.changed=now;}
            t.mesh=p.mesh;t.downed=p.downed;t.frame=frameIndex;
            if(next){
                const double dt=now-t.time;
                const bool held=p.position.x==t.p1.x&&p.position.y==t.p1.y&&p.position.z==t.p1.z;
                if(!held){const double interval=now-t.changed;t.speed=interval>0?(p.position-t.p1).Length()/interval:0;t.changed=now;}
                const bool moving=dt>0&&t.speed>Moving&&now-t.changed<=MaxStill;
                const Vector toPlayer=p.position-frame.camera.location;
                const double distance=toPlayer.Length();
                const double angle=distance>0?std::acos(std::clamp(toPlayer.Dot(forward)/distance,-1.,1.))/rad:0;
                auto& b=cells[AngleOf(angle)][BandOf(distance)];
                if(moving){b.moving+=dt;if(held)++b.held;}
                if(moving&&t.n>=2){
                    const double jump=(p.position-t.p1*2+t.p2).Length();
                    b.jump.Add(jump);
                    const bool big=jump>BigJump;
                    if(big&&!t.lastBig){
                        ++b.events;
                        if(t.hasEvent)b.apart.push_back((now-t.eventTime)*1000.);
                        t.eventTime=now;t.hasEvent=true;
                    }
                    t.lastBig=big;
                }
                else t.lastBig=false;
            }
            t.p2=t.p1;t.p1=p.position;t.time=now;t.n=std::min(t.n+1,2);
        }
        std::erase_if(tracks_,[&](const auto& pair){return pair.second.frame!=frameIndex;});
    }
    // One angle row: each distance band's moving time, held share of moving
    // frames, jump spread, big jumps and their spacing.
    std::string RowText(int angle) const {
        static const char* labels[Bands]={"0-25 m","25-50 m","50-100 m","100+ m"};
        std::string text=std::to_string(angle*15)+(angle==Angles-1?"+ deg:":"-"+std::to_string((angle+1)*15)+" deg:");
        for(int i=0;i<Bands;++i){
            const auto& b=cells[angle][i];
            char one[320];
            if(!b.jump.Count())std::snprintf(one,sizeof(one)," %s none",labels[i]);
            else{
                char apart[96]="none";
                if(!b.apart.empty()){
                    auto sorted=b.apart;std::sort(sorted.begin(),sorted.end());
                    auto at=[&](double q){return sorted[std::min(sorted.size()-1,std::size_t(sorted.size()*q))];};
                    std::snprintf(apart,sizeof(apart),"p25 %.0f median %.0f p75 %.0f ms (%zu)",at(.25),at(.5),at(.75),sorted.size());
                }
                std::snprintf(one,sizeof(one)," %s: moving %.1f s, held %.0f%%, jump %s, big (>%.0f cm) %d, apart %s",
                    labels[i],b.moving,b.jump.Count()?100.*b.held/b.jump.Count():0.,b.jump.Text("cm").c_str(),BigJump,b.events,apart);
            }
            text+=one;
            if(i<Bands-1)text+=" |";
        }
        return text;
    }
    std::string Text() const {std::string text;for(int a=0;a<Angles;++a){if(a)text+=" || ";text+=RowText(a);}return text;}
    void Clear(){for(auto& row:cells)for(auto& b:row)b=Band{};}
private:
    struct Track {Vector p1,p2;double time{},changed{},speed{},eventTime{};std::uint64_t frame{},mesh{};int n{};bool downed{},lastBig{},hasEvent{};};
    std::unordered_map<std::uint64_t,Track> tracks_;
};
}
