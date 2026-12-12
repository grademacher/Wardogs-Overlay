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
#include <map>
#include <tuple>
#include <string_view>
#include <unordered_map>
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
// Vehicle team search (2026-12-12): where a vehicle keeps its team. The
// player's team is a faction object (FactionData) with a tag id; a vehicle
// field holding that object, or pointing at an object that holds it or the
// tag, is a hit. hop -1: the field itself holds it; otherwise the byte offset
// inside the object the field points at. Pointers are 8-aligned, tags 4.
struct TeamHit {std::size_t offset{};int hop=-1;bool tag=false;
    friend bool operator<(const TeamHit& a,const TeamHit& b){return std::tie(a.offset,a.hop,a.tag)<std::tie(b.offset,b.hop,b.tag);}
    friend bool operator==(const TeamHit& a,const TeamHit& b){return a.offset==b.offset&&a.hop==b.hop&&a.tag==b.tag;}};
inline std::vector<TeamHit> FindTeamFields(const std::vector<std::uint8_t>& vehicle,const std::unordered_map<std::uint64_t,std::vector<std::uint8_t>>& objects,
                                           std::uint64_t faction,std::uint32_t tag){
    std::vector<TeamHit> out;
    auto scan=[&](const std::vector<std::uint8_t>& bytes,auto&& hit){
        for(std::size_t o=0;o+4<=bytes.size();o+=4){
            if(tag){std::uint32_t v;std::memcpy(&v,bytes.data()+o,4);if(v==tag)hit(o,true);}
            if(faction&&o%8==0&&o+8<=bytes.size()){std::uint64_t v;std::memcpy(&v,bytes.data()+o,8);if(v==faction)hit(o,false);}
        }};
    scan(vehicle,[&](std::size_t o,bool isTag){out.push_back({o,-1,isTag});});
    for(std::size_t o=0;o+8<=vehicle.size();o+=8){
        std::uint64_t p;std::memcpy(&p,vehicle.data()+o,8);
        if(!p||p==faction)continue;
        const auto it=objects.find(p);
        if(it==objects.end())continue;
        scan(it->second,[&](std::size_t k,bool isTag){out.push_back({o,int(k),isTag});});
    }
    return out;
}
// Fields that hit on most vehicles: the team field is at the same place on
// every vehicle of a kind (firing range: every bought vehicle is ours).
struct TeamFieldCount {TeamHit hit;int vehicles{};};
inline std::vector<TeamFieldCount> CountTeamFields(const std::vector<std::vector<TeamHit>>& perVehicle){
    std::map<TeamHit,int> counts;
    for(const auto& hits:perVehicle){std::vector<TeamHit> unique=hits;std::sort(unique.begin(),unique.end());unique.erase(std::unique(unique.begin(),unique.end()),unique.end());
        for(const auto& h:unique)++counts[h];}
    std::vector<TeamFieldCount> out;
    for(const auto& [h,n]:counts)out.push_back({h,n});
    std::stable_sort(out.begin(),out.end(),[](const auto& a,const auto& b){return a.vehicles>b.vehicles;});
    return out;
}
}
