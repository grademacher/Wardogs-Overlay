#pragma once
// Grenade throw arc: integrated from the camera and tested against baked map tiles.
#include "core/Equipment.h"
#include "core/MapTiles.h"
#include "core/Reader.h"
#include "overlay/ThrowTables.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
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
// Hold and throw mode are not read, so the arc shows whenever a lethal grenade
// is held: holdKnown=false. The fuse comes from the throw ability (CookTimer).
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
// Fuse left if the grenade were released now, from the throw ability's fuse and
// cook timer handle (Offsets::ThrowAbility*). Live 2026-12-15: two cooked frags
// burst 4.15 s after the handle was first seen set (60 ms poll, video at
// 10 fps); uncooked frags burst about 4.1 s after release. -1 = unknown: no
// ability found yet and no fuse seen. Between throws the ability's fuse reads 0,
// so the last fuse seen is used.
namespace CookDetail{constexpr double CookedExtra=.15,ThrownExtra=.1;}
struct CookTimer{
    std::uint64_t handle=0;double start=0,lastFuse=0;
    float Update(bool ok,std::uint64_t timerHandle,double fuse,double now){
        if(ok&&fuse>0&&fuse<30)lastFuse=fuse;
        if(!ok||!timerHandle||!(fuse>0)){handle=0;return lastFuse>0?float(lastFuse+CookDetail::ThrownExtra):-1.f;}
        if(timerHandle!=handle){handle=timerHandle;start=now;}
        return float(std::max(0.0,fuse+CookDetail::CookedExtra-(now-start)));
    }
};
// The throw ability object, reached through the pawn's action system component:
// the pawn's pointer fields lead to the component (class name ending in
// ActionSystemComponent), whose pointer fields and pointer arrays lead to the
// ability (class B_Action_ThrowExplosive_C). It exists from the pawn's first
// throw on, so the search repeats at most once a second until it is found; the
// result is kept while the pawn is the same and its class pointer still matches.
// Class names are read once per class pointer (never in the motion loop).
struct ThrowAbilityFinder{
    static constexpr std::size_t PawnScan=0x800,ComponentScan=0x1600;
    static constexpr const char* AbilityClass="B_Action_ThrowExplosive_C";
    std::uint64_t pawn=0,component=0,ability=0,abilityClass=0;
    std::size_t componentAt=0,abilityAt=0;double lastSearch=-100;
    std::string status="not searched"; // what the last search found or where it stopped
    std::vector<std::pair<std::uint64_t,bool>> componentClasses,abilityClasses; // class pointer -> matches
    template<class Read,class ClassName> std::uint64_t Find(std::uint64_t p,double now,Read&& read,ClassName&& className){
        if(p!=pawn){const auto keepC=componentClasses;const auto keepA=abilityClasses;*this=ThrowAbilityFinder{};
            componentClasses=keepC;abilityClasses=keepA;pawn=p;}
        if(!Pointer(p))return 0;
        auto classOf=[&](std::uint64_t o)->std::uint64_t{std::uint64_t c=0;return Pointer(o)&&read(o+0x10,&c,8)&&Pointer(c)?c:0;};
        auto matches=[&](std::vector<std::pair<std::uint64_t,bool>>& cache,std::uint64_t c,auto&& test){
            if(!c)return false;
            for(const auto& [k,v]:cache)if(k==c)return v;
            const auto name=className(c);
            if(name.empty())return false; // unresolved: retried next search
            const bool v=test(name);
            if(cache.size()>512)cache.clear();
            cache.push_back({c,v});return v;
        };
        auto isComponent=[](const std::string& n){constexpr std::string_view s="ActionSystemComponent";
            return n.size()>=s.size()&&n.compare(n.size()-s.size(),s.size(),s)==0;};
        auto isAbility=[](const std::string& n){return n==AbilityClass;};
        if(ability){if(classOf(ability)==abilityClass)return ability;ability=0;status="ability gone";}
        if(now-lastSearch<1)return 0;
        lastSearch=now;
        // Scan windows are read in 0x200-byte pieces: one unreadable page
        // past the object's end must not hide the rest. Unread pieces stay 0.
        auto readWords=[&](std::uint64_t at,std::vector<std::uint64_t>& words,int& missed){
            missed=0;
            for(std::size_t k=0;k<words.size();k+=0x40)
                if(!read(at+k*8,words.data()+k,std::min<std::size_t>(0x40,words.size()-k)*8)){
                    std::fill(words.begin()+std::ptrdiff_t(k),words.begin()+std::ptrdiff_t(std::min(words.size(),k+0x40)),0);++missed;}
        };
        char line[160];int missed=0;
        if(component&&!matches(componentClasses,classOf(component),isComponent))component=0;
        if(!component){
            std::vector<std::uint64_t> words(PawnScan/8);
            readWords(p,words,missed);
            int pointers=0;
            for(std::size_t i=5;i<words.size()&&!component;++i)
                if(Pointer(words[i])){++pointers;if(matches(componentClasses,classOf(words[i]),isComponent)){component=words[i];componentAt=i*8;}}
            if(!component){
                std::snprintf(line,sizeof line,"no action system component among %d pawn pointers (%d of %zu pieces unread, %zu classes named)",
                    pointers,missed,PawnScan/0x200,componentClasses.size());
                status=line;return 0;
            }
        }
        std::vector<std::uint64_t> words(ComponentScan/8);
        readWords(component,words,missed);
        int candidates=0,arrays=0;
        auto consider=[&](std::uint64_t w,std::size_t at){
            if(ability||!Pointer(w))return;
            ++candidates;
            const auto c=classOf(w);
            if(matches(abilityClasses,c,isAbility)){ability=w;abilityClass=c;abilityAt=at;}
        };
        for(std::size_t i=5;i+1<words.size()&&!ability;++i){
            consider(words[i],i*8);
            const auto count=std::int32_t(words[i+1]&0xFFFFFFFF),capacity=std::int32_t(words[i+1]>>32);
            if(!Pointer(words[i])||count<=0||count>64||capacity<count)continue;
            std::array<std::uint64_t,64> items{};
            if(!read(words[i],items.data(),std::size_t(count)*8))continue;
            ++arrays;
            for(int k=0;k<count&&!ability;++k)consider(items[k],i*8);
        }
        if(ability)std::snprintf(line,sizeof line,"found: component at pawn+0x%zX, ability at component+0x%zX",componentAt,abilityAt);
        else std::snprintf(line,sizeof line,"no throw ability among %d candidates in %d arrays of the component at pawn+0x%zX (%d of %zu pieces unread, %zu classes named)",
            candidates,arrays,componentAt,missed,ComponentScan/0x200,abilityClasses.size());
        status=line;
        return ability;
    }
};
// speed cm/s; gravity cm/s^2; drag as in ShellTracker (a=-g*z-drag*|v|*v); originCam = (forward,right,up) offset in camera axes.
// ownerVelocity (cm/s) is added to the launch velocity; damping (1/s) is the thrown body's linear damping (v*=1-damping*dt).
struct ArcParams{double speed{},pitchOffsetDeg{},gravity{},drag{};Vector originCam{};Vector ownerVelocity{};double damping{};};

// Launch parameters of a frag throw from the game's own throw settings (ThrowTables.h, written by
// `MapBake throw`): the throw pitch and speed follow curves of the eye pitch, the player's velocity
// is inherited, and the grenade leaves from an offset in eye axes. An unknown mode (None) is taken
// as overhand, the primary throw.
inline ArcParams ParamsFor(ThrowMode mode,double eyePitchDeg,Vector pawnVelocity={}){
    const Tables::Mode& m=mode==ThrowMode::Underhand?Tables::Underhand:Tables::Overhand;
    ArcParams prm;prm.gravity=Tables::Gravity;prm.damping=Tables::LinearDamping;prm.drag=0;
    prm.originCam={m.spawn[0],m.spawn[1],m.spawn[2]};
    double eye=std::isfinite(eyePitchDeg)?std::remainder(eyePitchDeg,360.):0;
    eye=std::clamp(eye,-90.,90.);
    const double at=eye+90;const int i=std::min(int(at),179);const double f=at-i;
    const double pitch=m.pitch[i]+(m.pitch[i+1]-m.pitch[i])*f;
    prm.speed=m.speed[i]+(m.speed[i+1]-m.speed[i])*f;
    prm.pitchOffsetDeg=pitch-eye; // ComputeArc adds this to the camera pitch
    if(pawnVelocity.Valid())prm.ownerVelocity=pawnVelocity*m.ownerInfluence;
    return prm;
}
// The local player's velocity for the throw, from positions over the last
// 0.1-0.3 s: the game moves the player less often than the overlay draws, so
// one frame's step is noisy. A gap, a bad sample or a jump faster than
// MaxCmS (a respawn or teleport) starts over at zero.
struct OwnerVelocity{
    static constexpr double Window=.3,MinSpan=.1,Gap=.25,MaxCmS=3000;
    struct Sample{Vector p;double t;};
    std::vector<Sample> samples;
    void Clear(){samples.clear();}
    Vector Update(Vector p,double t){
        if(!p.Valid(1e8)||!std::isfinite(t)){Clear();return {};}
        if(!samples.empty()){
            const auto& last=samples.back();
            if(t<last.t||t-last.t>Gap||(p-last.p).Length()>MaxCmS*std::max(t-last.t,1/60.))Clear();
            else if(t==last.t)samples.pop_back(); // the same read drawn again
        }
        samples.push_back({p,t});
        std::size_t drop=0;while(drop+1<samples.size()&&t-samples[drop].t>Window)++drop;
        samples.erase(samples.begin(),samples.begin()+std::ptrdiff_t(drop));
        const double span=t-samples.front().t;
        if(span<MinSpan)return {};
        const Vector v=(p-samples.front().p)*(1/span);
        return v.Length()<=MaxCmS?v:Vector{};
    }
};
enum class ArcEnd{Hit,Fallback,Fuse,TimeLimit};
struct Arc{std::vector<Vector> points;Vector end{};ArcEnd how=ArcEnd::TimeLimit;};

namespace Detail{
constexpr double SubStep=.002,StepCm=25,BisectCm=2,Rad=3.14159265358979323846/180.;
}

// Where the grenade leaves and how fast: origin and launch velocity in world space.
inline void Launch(const Camera& cam,const ArcParams& prm,Vector& p,Vector& v){
    using Detail::Rad;
    const double pitch=cam.rotation.x*Rad,yaw=cam.rotation.y*Rad,launch=(cam.rotation.x+prm.pitchOffsetDeg)*Rad;
    const Vector fwd{std::cos(pitch)*std::cos(yaw),std::cos(pitch)*std::sin(yaw),std::sin(pitch)};
    const Vector right{-std::sin(yaw),std::cos(yaw),0};
    const Vector up{-std::sin(pitch)*std::cos(yaw),-std::sin(pitch)*std::sin(yaw),std::cos(pitch)};
    p=cam.location+fwd*prm.originCam.x+right*prm.originCam.y+up*prm.originCam.z;
    v=Vector{std::cos(launch)*std::cos(yaw),std::cos(launch)*std::sin(yaw),std::sin(launch)}*prm.speed+prm.ownerVelocity;
}
// One integration step, as ComputeArc moves the grenade.
inline void FlightStep(const ArcParams& prm,Vector& p,Vector& v,double dt){
    const double sp=v.Length();
    v={v.x-prm.drag*sp*v.x*dt,v.y-prm.drag*sp*v.y*dt,v.z-(prm.gravity+prm.drag*sp*v.z)*dt};
    if(prm.damping>0)v=v*std::max(0.,1-prm.damping*dt);
    p=p+v*dt;
}

inline Arc ComputeArc(const Camera& cam,const ArcParams& prm,const MapTiles::TileSet& tiles,double groundZ,float fuseLeft,double maxSeconds=6.0){
    using namespace Detail;using Hit=MapTiles::TileSet::Hit;
    Arc arc;
    Vector p,v;Launch(cam,prm,p,v);
    if(!p.Valid()||!v.Valid()||!std::isfinite(prm.gravity)||!std::isfinite(prm.drag)||!std::isfinite(prm.damping)||!std::isfinite(maxSeconds))return arc;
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
        FlightStep(prm,p,v,dt);t+=dt;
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
