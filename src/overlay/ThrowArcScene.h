#pragma once
// A small synthetic map for the overlay self-test and the C++ checks: flat
// ground at z=-60 (the self-test camera sits at the origin, 60 cm above it),
// and one lane per obstacle along +x, each a 2 m wide strip at its own y:
// a solid wall, a wall with a window at the throw's height, a roof, and a
// placed structure. SceneChecks throws a real overhand frag down each lane.
#include "overlay/ThrowArc.h"
#include <memory>
#include <string>

namespace Wardogs::ThrowArc::Scene {
constexpr double GroundZ=-60;
constexpr double WallY=1000,WindowY=2000,RoofY=3000,BoxY=4000,MissingY=-20000;
constexpr double WallX=600,RoofX0=400,RoofX1=2000,BoxX=800;

namespace Detail{
// Span heights in 2 cm units above the ground.
inline std::uint16_t U(double z){return std::uint16_t((z-GroundZ)/MapTiles::HeightUnitCm);}
inline void Fill(MapTiles::Tile& t,double x0,double x1,double y0,double y1,std::initializer_list<MapTiles::Span> s){
    using namespace MapTiles;
    for(int cy=int(y0/FineCm);cy<int(y1/FineCm);cy++)for(int cx=int(x0/FineCm);cx<int(x1/FineCm);cx++){
        t.fineIndex[std::size_t(cy)*FineN+cx]=(std::uint32_t(s.size())<<24)|std::uint32_t(t.spans.size()+1);
        for(auto v:s)t.spans.push_back(v);}
}
// Closed box mesh, x/y -100..100, z 0..400 cm.
inline std::shared_ptr<const MapTiles::BuildableMesh> Box(){
    auto m=std::make_shared<MapTiles::BuildableMesh>();
    const float x0=-100,x1=100,y0=-100,y1=100,z0=0,z1=400;
    const float c[8][3]={{x0,y0,z0},{x1,y0,z0},{x1,y1,z0},{x0,y1,z0},{x0,y0,z1},{x1,y0,z1},{x1,y1,z1},{x0,y1,z1}};
    const int f[12][3]={{0,2,1},{0,3,2},{4,5,6},{4,6,7},{0,1,5},{0,5,4},{1,2,6},{1,6,5},{2,3,7},{2,7,6},{3,0,4},{3,4,7}};
    for(const auto& tri:f)for(int k:tri)for(int a=0;a<3;a++)m->tris.push_back(c[k][a]);
    m->Bounds();return m;
}
}

// Tiles (0,0) and its three neighbours toward the origin, so a camera at the
// origin stands inside loaded data; nothing is loaded around MissingY.
inline std::shared_ptr<const MapTiles::TileSet> Build(){
    using namespace MapTiles;using Detail::U;
    auto set=std::make_shared<TileSet>();
    for(int tx:{-1,0})for(int ty:{-1,0}){
        auto t=std::make_shared<Tile>();t->tx=tx;t->ty=ty;t->baseZ=float(GroundZ);
        if(tx==0&&ty==0){
            t->fineIndex.assign(std::size_t(FineN)*FineN,0);
            Detail::Fill(*t,WallX,WallX+100,WallY-100,WallY+100,{{0,U(400)}});
            // An overhand throw from the origin is about 16 cm high at the wall: open from -20 to 60 cm.
            Detail::Fill(*t,WallX,WallX+100,WindowY-100,WindowY+100,{{0,U(-20)},{U(60),U(400)}});
            Detail::Fill(*t,RoofX0,RoofX1,RoofY-100,RoofY+100,{{U(-10),U(0)}}); // roof top at z=0
        }
        set->Add(std::move(t));
    }
    Transform at{};at.translation={BoxX,BoxY,GroundZ};
    set->AddBuildable(Detail::Box(),at);
    return set;
}
inline Camera CameraAt(double y,double pitch=0){Camera c;c.location={0,y,0};c.rotation={pitch,0,0};c.fov=90;return c;}

// Each lane's throw ends the way the Task 6 checks expect; returns the first
// mismatch, empty when all pass.
inline std::string SceneChecks(const MapTiles::TileSet& set){
    const ArcParams prm=ParamsFor(ThrowMode::Overhand,0);
    auto throwAt=[&](double y,float fuse=-1){return ComputeArc(CameraAt(y),prm,set,GroundZ,fuse);};
    auto within=[](double a,double b,double tol){return std::fabs(a-b)<=tol;};
    if(const auto a=throwAt(0);a.how!=ArcEnd::Hit||!within(a.end.z,GroundZ,3)||a.end.x<1000||a.end.x>1600)return "flat ground: no landing 10-16 m out";
    if(const auto a=throwAt(WallY);a.how!=ArcEnd::Hit||!within(a.end.x,WallX,3))return "wall: arc does not stop at the wall face";
    if(const auto a=throwAt(WindowY);a.how!=ArcEnd::Hit||a.end.x<=WallX+100)return "window: arc does not pass the window";
    if(const auto a=throwAt(RoofY);a.how!=ArcEnd::Hit||!within(a.end.z,0,3)||a.end.x<RoofX0||a.end.x>RoofX1)return "roof: arc does not land on the roof";
    if(const auto a=throwAt(BoxY);a.how!=ArcEnd::Hit||!within(a.end.x,BoxX-100,3))return "structure: arc does not stop at the placed structure";
    if(const auto a=throwAt(0,.3f);a.how!=ArcEnd::Fuse)return "fuse: arc does not end in the air";
    if(const auto a=throwAt(MissingY);a.how!=ArcEnd::Fallback||!within(a.end.z,GroundZ,1e-6))return "no data: arc does not fall back to the ground height";
    return {};
}
}
