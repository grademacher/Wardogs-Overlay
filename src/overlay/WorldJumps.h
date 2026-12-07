#pragma once
// Diagnostic: how unevenly players move in the game world, from the composed
// read before smoothing, by distance from the camera. Over three consecutive
// displayed frames, the jump is the position's second difference in cm: 0 for
// a steady path, one step for a stall or a double step, larger for a snap.
// Only moving players count (over 1 m/s). A big jump (over BigJump) starts an
// event; the next frame's jump back is part of the same snap. The time
// between one player's events shows whether snaps come on a schedule (as
// network updates of distant players would) or at random.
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
    static constexpr int Bands=4;               // 0-25, 25-50, 50-100, 100+ m
    static constexpr double BigJump=15.;        // cm
    static constexpr double Moving=100.;        // cm/s
    static constexpr double Teleport=500.;      // cm in one displayed frame
    struct Band {Spread jump;double moving{};int events{};std::vector<double> apart;}; // moving: s; apart: ms
    Band bands[Bands];
    static int BandOf(double cm){return cm<2500?0:cm<5000?1:cm<10000?2:3;}
    void Observe(std::uint64_t frameIndex,const Frame& frame,double now){
        if(!frame.valid){tracks_.clear();return;}
        for(const auto& p:frame.players){
            if(p.dead){tracks_.erase(p.pawn);continue;}
            auto& t=tracks_[p.pawn];
            const bool next=t.n>0&&t.frame+1==frameIndex&&t.mesh==p.mesh&&t.downed==p.downed&&(p.position-t.p1).Length()<=Teleport;
            if(!next)t=Track{};
            t.mesh=p.mesh;t.downed=p.downed;t.frame=frameIndex;
            if(next){
                const double dt=now-t.time;
                const bool moving=dt>0&&(p.position-t.p1).Length()/dt>Moving;
                auto& b=bands[BandOf((p.position-frame.camera.location).Length())];
                if(moving)b.moving+=dt;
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
    std::string Text() const {
        static const char* labels[Bands]={"0-25 m","25-50 m","50-100 m","100+ m"};
        std::string text;
        for(int i=0;i<Bands;++i){
            const auto& b=bands[i];
            char one[320];
            if(!b.jump.Count())std::snprintf(one,sizeof(one),"%s none",labels[i]);
            else{
                char apart[96]="none";
                if(!b.apart.empty()){
                    auto sorted=b.apart;std::sort(sorted.begin(),sorted.end());
                    auto at=[&](double q){return sorted[std::min(sorted.size()-1,std::size_t(sorted.size()*q))];};
                    std::snprintf(apart,sizeof(apart),"p25 %.0f median %.0f p75 %.0f ms (%zu)",at(.25),at(.5),at(.75),sorted.size());
                }
                std::snprintf(one,sizeof(one),"%s: moving %.1f s, jump %s, big (>%.0f cm) %d = %.1f per moving s, apart %s",
                    labels[i],b.moving,b.jump.Text("cm").c_str(),BigJump,b.events,b.moving>0?b.events/b.moving:0.,apart);
            }
            text+=one;
            if(i<Bands-1)text+=" | ";
        }
        return text;
    }
    void Clear(){for(auto& b:bands)b=Band{};}
private:
    struct Track {Vector p1,p2;double time{},eventTime{};std::uint64_t frame{},mesh{};int n{};bool downed{},lastBig{},hasEvent{};};
    std::unordered_map<std::uint64_t,Track> tracks_;
};
}
