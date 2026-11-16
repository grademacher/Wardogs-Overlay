#pragma once
#include "../../src/core/Reader.h"
namespace Wardogs {
inline bool BaselineProject(const Camera& c, Vector world, double width, double height, double& x, double& y) {
    if (!c.location.Valid()||!c.rotation.Valid(361)||!world.Valid()||width<=0||height<=0
        ||!std::isfinite(c.fov)||c.fov<=1||c.fov>=179) return false;
    constexpr double r=3.14159265358979323846/180;
    double p=c.rotation.x*r, yaw=c.rotation.y*r;
    Vector f{std::cos(p)*std::cos(yaw),std::cos(p)*std::sin(yaw),std::sin(p)};
    Vector right{-std::sin(yaw),std::cos(yaw),0}, up=f.Cross(right);
    // Roll rotates the screen axes too; ignoring it offsets ESP during camera tilt.
    const double roll=c.rotation.z*r;const auto flatRight=right;
    right=right*std::cos(roll)-up*std::sin(roll);
    up=flatRight*std::sin(roll)+up*std::cos(roll);
    Vector delta=world-c.location;
    double z=delta.Dot(f);
    if (z<=1) return false;
    double focal=width/(2*std::tan(c.fov*r/2));
    x=width/2+delta.Dot(right)*focal/z;
    y=height/2-delta.Dot(up)*focal/z;
    return std::isfinite(x)&&std::isfinite(y);
}
// Clip at the camera near plane before projection, then optionally at the
// viewport. A limb crossing the camera plane still has a visible segment.
inline bool BaselineProjectSegment(const Camera& c,Vector a,Vector b,double width,double height,
                           double& ax,double& ay,double& bx,double& by,bool viewport=true) {
    if(!a.Valid()||!b.Valid()||!c.location.Valid()||!c.rotation.Valid(361))return false;
    constexpr double radians=3.14159265358979323846/180.,nearPlane=1.01;
    const double pitch=c.rotation.x*radians,yaw=c.rotation.y*radians;
    const Vector forward{std::cos(pitch)*std::cos(yaw),std::cos(pitch)*std::sin(yaw),std::sin(pitch)};
    double da=(a-c.location).Dot(forward),db=(b-c.location).Dot(forward);
    if(da<nearPlane&&db<nearPlane)return false;
    if(da<nearPlane)a=a+(b-a)*((nearPlane-da)/(db-da));
    else if(db<nearPlane)b=b+(a-b)*((nearPlane-db)/(da-db));
    if(!BaselineProject(c,a,width,height,ax,ay)||!BaselineProject(c,b,width,height,bx,by))return false;
    if(!viewport)return true;
    double first=0,last=1;const double dx=bx-ax,dy=by-ay;
    auto clip=[&](double direction,double distance){
        if(std::abs(direction)<1e-12)return distance>=0;
        const double t=distance/direction;
        if(direction<0)first=std::max(first,t);else last=std::min(last,t);
        return first<=last;
    };
    if(!clip(-dx,ax)||!clip(dx,width-ax)||!clip(-dy,ay)||!clip(dy,height-ay))return false;
    bx=ax+last*dx;by=ay+last*dy;ax+=first*dx;ay+=first*dy;return true;
}

}
