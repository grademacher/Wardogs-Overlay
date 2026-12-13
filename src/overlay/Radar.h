#pragma once
#include <vector>
#include "core/Reader.h"
#include "core/Vehicles.h"

namespace Wardogs::Radar {
// Horizontal distances in metres; output coordinates are normalized to the
// radar radius. Camera-forward maps up and camera-right maps right.
class Projection {
    Vector origin_{};
    double cosine_{},sine_{},rangeUnits_{};
    bool valid_{};
public:
    Projection(Vector origin,double yawDegrees,double rangeMetres):origin_(origin){
        valid_=origin.Valid()&&std::isfinite(yawDegrees)&&std::isfinite(rangeMetres)&&rangeMetres>0&&rangeMetres<=1000;
        if(!valid_)return;
        const double yaw=std::remainder(yawDegrees,360.)*3.141592653589793/180.;
        cosine_=std::cos(yaw);sine_=std::sin(yaw);rangeUnits_=rangeMetres*100.;
    }
    bool Project(Vector position,double& right,double& down) const {
        if(!valid_||!position.Valid())return false;
        const double dx=position.x-origin_.x,dy=position.y-origin_.y;
        if(std::hypot(dx,dy)>rangeUnits_)return false;
        right=(-dx*sine_+dy*cosine_)/rangeUnits_;
        down=-(dx*cosine_+dy*sine_)/rangeUnits_;
        return std::isfinite(right)&&std::isfinite(down);
    }
};
// Vehicle squares (design 2026-12-13): hull views within Vehicle range
// (metres; 0: no views, the ESP is off), then the hulls beyond it from the
// index, all under the vehicle filters. Guns are never drawn.
struct VehicleBlipFilter {bool showEmpty=false,hideFriendly=true;double vehicleRange=0;};
struct RadarVehicle {std::uint64_t group{};Vector position{};};
inline std::vector<RadarVehicle> VehicleBlipPositions(const Frame& frame,const VehicleBlipFilter& filter){
    std::vector<RadarVehicle> out;
    for(const auto& v:frame.vehicles){
        if(v.gun||!v.model||v.actor!=v.group)continue;
        if(!DrawVehicleGroup(v.occupied,filter.showEmpty,v.localInside,VehicleRelation(frame.local,v),filter.hideFriendly))continue;
        if((v.world.translation-frame.local.position).Length()/100.>filter.vehicleRange)continue;
        out.push_back({v.group,v.world.translation});
    }
    for(const auto& b:frame.vehicleBlips){
        if(!DrawVehicleGroup(b.occupied,filter.showEmpty,b.localInside,VehicleRelation(frame.local,b.occupants,b.factionData,b.factionId),filter.hideFriendly))continue;
        out.push_back({b.group,b.position});
    }
    return out;
}
inline bool Visible(const Frame& frame,const Player& player,bool showDowned){
    return frame.valid&&player.pawn!=frame.local.pawn&&!player.dead&&
        (showDowned||!player.downed)&&TeamRelation(frame.local,player)==Relation::Enemy;
}
}
