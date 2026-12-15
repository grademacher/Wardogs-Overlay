#pragma once
// Grenade throw arc: integrated from the camera and tested against baked map tiles.
#include "core/Equipment.h"
#include "core/MapTiles.h"
#include "core/Reader.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace Wardogs::ThrowArc {
enum class ThrowMode:std::uint8_t{None,Overhand,Underhand};
// What the poll knows about the held grenade; ShouldDrawArc (a later task) reads it.
struct ThrowState{bool grenadeInHand=false;ThrowMode mode=ThrowMode::None;bool holdKnown=true;float fuseLeft=-1;double stamp=0;};
// Draw only on a fresh poll with a grenade in hand; an unknown hold state still draws, a known no-throw does not.
inline bool ShouldDrawArc(const ThrowState& s,double now,bool enabled){
    if(!enabled||!s.grenadeInHand||now-s.stamp>0.3)return false;
    return !s.holdKnown||s.mode!=ThrowMode::None;
}
// Grenade in hand, from the local player's held item id polled every 60 ms.
// The tag is decoded only when the id changes (an unresolved tag is retried).
// Hold, throw mode and the cook timer are not visible over DMA (2026-12-13),
// so the arc shows whenever a lethal grenade is held: holdKnown=false, no fuse.
struct HeldGrenadePoll{
    std::uint32_t lastId=0;bool lethal=false;
    template<class NameFn> ThrowState Update(bool readOk,std::uint32_t id,double now,NameFn&& name){
        ThrowState s;s.holdKnown=false;s.stamp=now;
        if(!readOk||!id){lastId=0;lethal=false;return s;}
        if(id!=lastId){
            const std::string tag=name(id);
            lethal=IsLethalGrenadeTag(tag);lastId=tag.empty()?0:id;
        }
        s.grenadeInHand=lethal;return s;
    }
};
// speed cm/s; gravity cm/s^2; drag as in ShellTracker (a=-g*z-drag*|v|*v); originCam = (forward,right,up) offset in camera axes.
struct ArcParams{double speed{},pitchOffsetDeg{},gravity{},drag{};Vector originCam{};};
enum class ArcEnd{Hit,Fallback,Fuse,TimeLimit};
struct Arc{std::vector<Vector> points;Vector end{};ArcEnd how=ArcEnd::TimeLimit;};

namespace Detail{
constexpr double SubStep=.002,StepCm=25,BisectCm=2,Rad=3.14159265358979323846/180.;
}

inline Arc ComputeArc(const Camera& cam,const ArcParams& prm,const MapTiles::TileSet& tiles,double groundZ,float fuseLeft,double maxSeconds=6.0){
    using namespace Detail;using Hit=MapTiles::TileSet::Hit;
    Arc arc;
    const double pitch=cam.rotation.x*Rad,yaw=cam.rotation.y*Rad,launch=(cam.rotation.x+prm.pitchOffsetDeg)*Rad;
    const Vector fwd{std::cos(pitch)*std::cos(yaw),std::cos(pitch)*std::sin(yaw),std::sin(pitch)};
    const Vector right{-std::sin(yaw),std::cos(yaw),0};
    const Vector up{-std::sin(pitch)*std::cos(yaw),-std::sin(pitch)*std::sin(yaw),std::cos(pitch)};
    Vector p=cam.location+fwd*prm.originCam.x+right*prm.originCam.y+up*prm.originCam.z;
    Vector v=Vector{std::cos(launch)*std::cos(yaw),std::cos(launch)*std::sin(yaw),std::sin(launch)}*prm.speed;
    if(!p.Valid()||!v.Valid()||!std::isfinite(prm.gravity)||!std::isfinite(prm.drag)||!std::isfinite(maxSeconds))return arc;
    double tEnd=std::max(maxSeconds,0.);ArcEnd natural=ArcEnd::TimeLimit;
    if(fuseLeft>=0&&double(fuseLeft)<=tEnd){tEnd=fuseLeft;natural=ArcEnd::Fuse;}
    std::vector<Vector> all;all.reserve(512);all.push_back(p);
    Vector last=p;double t=0;
    auto finish=[&](Vector end,ArcEnd how){
        const std::size_t n=all.size();
        if(n<=64)arc.points=all;
        else{arc.points.reserve(65);for(std::size_t i=0;i<64;i++)arc.points.push_back(all[i*(n-1)/63]);}
        arc.points.push_back(end);arc.end=end;arc.how=how;return arc;};
    while(t<tEnd){
        const double dt=std::min(SubStep,tEnd-t);
        const double sp=v.Length();
        v={v.x-prm.drag*sp*v.x*dt,v.y-prm.drag*sp*v.y*dt,v.z-(prm.gravity+prm.drag*sp*v.z)*dt};
        p=p+v*dt;t+=dt;
        if(!p.Valid())return finish(last,ArcEnd::TimeLimit);
        const bool final=tEnd-t<=1e-12;
        if(!final&&(p-last).Length()<StepCm)continue;
        const Hit h=tiles.Probe(p);
        if(h==Hit::Solid){
            Vector lo=last,hi=p;
            while((hi-lo).Length()>BisectCm){
                const Vector m=(lo+hi)*.5;
                if(tiles.Probe(m)==Hit::Solid)hi=m;else lo=m;
            }
            return finish(lo,ArcEnd::Hit);
        }
        if(h==Hit::Missing&&p.z<=groundZ){
            Vector e=p;
            if(last.z>groundZ){const double f=(last.z-groundZ)/(last.z-p.z);e=last+(p-last)*f;e.z=groundZ;}
            return finish(e,ArcEnd::Fallback);
        }
        if(final)return finish(p,natural);
        all.push_back(p);last=p;
    }
    return finish(last,natural); // tEnd == 0
}
}
