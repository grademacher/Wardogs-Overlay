#pragma once
// Vehicle survey analysis (design 2026-12-11): which types look like
// vehicles, which bones move while one is driven, and which fields change
// when the local player gets in and out (seat detection). Used by
// WardogsTools --dump-vehicles; pure functions, no reads.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <vector>
#include "core/Reader.h"

namespace Wardogs {
// Survey flag only: a false positive costs a few log lines, a miss hides a
// vehicle class, so the list leans wide. Case-sensitive; "Car_" rather than
// "Car" so Character/Cargo/Card don't match.
inline bool LooksLikeVehicle(std::string_view name){
    for(const std::string_view word:{"Vehicle","Tank","Truck","Jeep","APC","IFV","Heli","Boat","Quad","Buggy","Humvee","BTR","BMP","Car_","Wheeled","Tracked"})
        if(name.find(word)!=std::string_view::npos)return true;
    return false;
}
// Angle between two rotations in degrees, 0..180 (q and -q are the same).
inline double QuatAngleDeg(Quaternion a,Quaternion b){
    const double na=std::sqrt(a.x*a.x+a.y*a.y+a.z*a.z+a.w*a.w),nb=std::sqrt(b.x*b.x+b.y*b.y+b.z*b.z+b.w*b.w);
    if(!(na>0)||!(nb>0))return 0;
    const double dot=std::min(1.,std::abs((a.x*b.x+a.y*b.y+a.z*b.z+a.w*b.w)/(na*nb)));
    return 2*std::acos(dot)*180/3.14159265358979323846;
}
// A bone read worth comparing: finite translation, a rotation of sane
// length. Scale may be 0 (vehicles hide damage parts and alternate turrets
// that way), so this is looser than Transform::Valid.
inline bool BoneUsable(const Transform& t){
    const auto& r=t.rotation;
    const double n=r.x*r.x+r.y*r.y+r.z*r.z+r.w*r.w;
    return std::isfinite(n)&&n>.25&&n<4&&t.translation.Valid(1e8)
        &&std::isfinite(t.scale.x)&&std::isfinite(t.scale.y)&&std::isfinite(t.scale.z);
}
// Largest move and turn of each bone against a baseline pose. Wheels spin in
// place, so the turn matters as much as the move.
struct BoneMotion {double moveCm{},turnDeg{};};
inline void AccumulateBoneMotion(const std::vector<Transform>& first,const std::vector<Transform>& now,std::vector<BoneMotion>& max){
    if(max.size()!=first.size())max.assign(first.size(),{});
    if(now.size()!=first.size())return;
    for(std::size_t i=0;i<first.size();++i){
        if(!BoneUsable(first[i])||!BoneUsable(now[i]))continue;
        max[i].moveCm=std::max(max[i].moveCm,(now[i].translation-first[i].translation).Length());
        max[i].turnDeg=std::max(max[i].turnDeg,QuatAngleDeg(first[i].rotation,now[i].rotation));
    }
}
// What the seat capture compares against. The player's own items (a held
// weapon is a skeletal actor at 0 m) must never win: the vehicle the
// controller possesses is taken when it is a candidate, otherwise the
// nearest vehicle-sized candidate the player doesn't own; 0 when none.
struct SeatCandidate {std::uint64_t actor{};double distanceCm{};bool ownedByPlayer{},vehicleSized{};};
inline std::uint64_t ChooseSeatVehicle(std::uint64_t possessed,const std::vector<SeatCandidate>& candidates){
    for(const auto& c:candidates)if(possessed&&c.actor==possessed)return c.actor;
    std::uint64_t best=0;double bestDistance=0;
    for(const auto& c:candidates)
        if(!c.ownedByPlayer&&c.vehicleSized&&(!best||c.distanceCm<bestDistance)){best=c.actor;bestDistance=c.distanceCm;}
    return best;
}
// One object's bytes captured a second after a get-in (seated) or get-out
// (standing) mark.
struct SeatSample {bool seated{};std::vector<std::uint8_t> slab;};
// pointsAtTarget: holds the target in every seated capture and in no
// standing one. Otherwise a field whose value is steady within each state
// and differs between them (a seat flag or index).
struct SeatField {std::size_t offset{};bool pointsAtTarget{};std::uint64_t seatedValue{},standingValue{};};
inline std::vector<SeatField> SeatFields(const std::vector<SeatSample>& samples,std::uint64_t target){
    std::size_t seated=0,standing=0,size=SIZE_MAX;
    for(const auto& s:samples){(s.seated?seated:standing)++;size=std::min(size,s.slab.size());}
    std::vector<SeatField> out;
    if(seated<2||standing<2)return out;
    for(std::size_t o=0;o+8<=size;o+=8){
        bool pointer=true,steady=true,haveIn=false,haveOut=false;
        std::uint64_t in{},outValue{};
        for(const auto& s:samples){
            std::uint64_t v;std::memcpy(&v,s.slab.data()+o,8);
            if(s.seated){pointer&=v==target;if(haveIn&&v!=in)steady=false;in=v;haveIn=true;}
            else{pointer&=v!=target;if(haveOut&&v!=outValue)steady=false;outValue=v;haveOut=true;}
        }
        if(pointer&&target)out.push_back({o,true,in,outValue});
        else if(steady&&in!=outValue)out.push_back({o,false,in,outValue});
    }
    std::stable_sort(out.begin(),out.end(),[](const SeatField& a,const SeatField& b){return a.pointsAtTarget>b.pointsAtTarget;});
    return out;
}
}
