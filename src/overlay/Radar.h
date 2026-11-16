#pragma once
#include "core/Reader.h"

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
inline bool Visible(const Frame& frame,const Player& player,bool showDowned){
    return frame.valid&&player.pawn!=frame.local.pawn&&!player.dead&&
        (showDowned||!player.downed)&&TeamRelation(frame.local,player)==Relation::Enemy;
}
}
