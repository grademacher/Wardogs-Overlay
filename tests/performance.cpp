#include "../src/overlay/RawMotion.h"
#include "../src/overlay/Radar.h"
#include <iostream>
#include <stdexcept>
#include <random>
#include <limits>
#include "OptimizationChecks.h"
#include "DiscoveryChecks.h"
#include "DumperChecks.h"
#include "AnchorsChecks.h"
#include "BoneChecks.h"
#include "RawChecks.h"
#include "ProjectileChecks.h"
#include "VehicleChecks.h"
#include "VehicleEspChecks.h"
#include "MapTileChecks.h"
#include "ThrowArcChecks.h"
#include "MapDataChecks.h"
#include "PakKeyChecks.h"
#include "UsmapChecks.h"

using namespace Wardogs;
static void Require(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
static bool Equal(Vector a,Vector b){return a.x==b.x&&a.y==b.y&&a.z==b.z;}
static Frame MakeFrame(int tick,int count,int mode){
    Frame frame;frame.valid=true;frame.world=1;frame.local.pawn=1;frame.camera.fov=90;
    frame.camera.location={0.,tick*2.,0.};frame.local.position=frame.camera.location;
    for(int i=0;i<count;++i){
        Player p;p.pawn=100+i;p.state=300+i;p.mesh=500+i;p.name="Player "+std::to_string(i);
        p.position={1500.+i*10,tick*2.+i*5,0};p.hasBones=true;p.boneValid.fill(true);
        for(size_t bone=0;bone<22;++bone)p.bones[bone]=p.position+Vector{0,0,90.-bone*4};
        if(mode==1){p.boneValid[(i+tick)%22]=false;p.hasBones=false;}
        if(mode==2){p.boneValid.fill(false);p.hasBones=false;}
        if(mode==3&&i%7==tick%7){frame.unreadPlayers.push_back(p);continue;}
        frame.players.push_back(std::move(p));
    }
    return frame;
}
static void RadarChecks(){
    auto point=[](double yaw,Vector position,double x,double y){
        Radar::Projection projection({1000,2000,500},yaw,100);
        double actualX{},actualY{};
        Require(projection.Project(position,actualX,actualY),"radar rejected in-range point");
        Require(std::abs(actualX-x)<1e-12&&std::abs(actualY-y)<1e-12,"radar direction or scale differs");
    };
    point(0,{11000,2000,500},0,-1); // ahead
    point(0,{1000,12000,500},1,0); // right
    point(0,{-9000,2000,500},0,1); // behind
    point(0,{1000,-8000,500},-1,0); // left
    point(90,{1000,12000,500},0,-1);
    point(180,{-9000,2000,500},0,-1);
    point(-90,{1000,-8000,500},0,-1);
    point(450,{1000,12000,500},0,-1);
    point(0,{1000,2000,50000},0,0); // horizontal range ignores elevation
    double x{},y{};
    Require(!Radar::Projection({},0,100).Project({10001,0,0},x,y),"radar range exceeded");
    Require(!Radar::Projection({},0,0).Project({},x,y),"invalid radar range accepted");
    Require(!Radar::Projection({},std::numeric_limits<double>::quiet_NaN(),100).Project({},x,y),"invalid yaw accepted");
    auto frame=MakeFrame(0,1,0);frame.local.factionId=1;auto& player=frame.players[0];player.factionId=2;
    Require(Radar::Visible(frame,player,false),"enemy filtered");
    player.factionId=1;Require(!Radar::Visible(frame,player,false),"friendly shown");
    player.factionId=0;Require(!Radar::Visible(frame,player,false),"unknown team shown");
    player.factionId=2;player.downed=true;
    Require(!Radar::Visible(frame,player,false)&&Radar::Visible(frame,player,true),"downed filter differs");
    player.dead=true;Require(!Radar::Visible(frame,player,true),"dead player shown");
    player.dead=false;player.pawn=frame.local.pawn;Require(!Radar::Visible(frame,player,true),"self shown");

    RawHistory history;Frame out;
    Require(!history.ComposeInto(out,10),"empty history exposed");
    auto a=MakeFrame(0,1,0),b=MakeFrame(1,1,0);
    history.Push(a,10);history.Push(b,10.1);
    Require(history.ComposeInto(out,10.12)&&Equal(out.players[0].position,b.players[0].position),"raw radar is not latest");
    Frame failed;history.Push(failed,10.15);
    Require(history.ComposeInto(out,10.16)&&!history.ComposeInto(out,11),"failed reads refreshed stale history");
    failed.resetVisual=true;history.Push(failed,11);
    Require(!history.ComposeInto(out,11),"reset left raw radar data");
    std::cout<<"PASS: radar rotation, range, filtering and freshness checks\n";
}
int main(){
    try{
        RadarChecks();OptimizationTests::ProjectionChecks();OptimizationTests::SinglePhaseChecks();OptimizationTests::PolicyChecks();OptimizationTests::ProjectionBenchmark();
        OptimizationTests::LifeChecks();OptimizationTests::RelationChecks();OptimizationTests::Utf8Checks();OptimizationTests::WeaponChecks();OptimizationTests::DiscoveryChecks();
        OptimizationTests::DumpTests::DumperChecks();
        OptimizationTests::AnchorsTests::AnchorsChecks();
        OptimizationTests::BoneTests::BoneChecks();
        OptimizationTests::RawTests::RawHistoryChecks();OptimizationTests::RawTests::ReadChannelChecks();OptimizationTests::RawTests::ScreenJumpsChecks();OptimizationTests::RawTests::SmoothingChecks();OptimizationTests::RawTests::WorldJumpsChecks();OptimizationTests::RawTests::StepFillChecks();
        OptimizationTests::ProjectileTests::NameMissRetryChecks();OptimizationTests::ProjectileTests::ProjectileIndexChecks();OptimizationTests::ProjectileTests::CaptureProjectileChecks();OptimizationTests::ProjectileTests::ShellTrackerChecks();
        OptimizationTests::VehicleTests::VehicleSurveyChecks();
        OptimizationTests::VehicleEspTests::VehicleEspChecks();OptimizationTests::VehicleEspTests::CaptureVehicleChecks();OptimizationTests::VehicleEspTests::CaptureSeatLabelChecks();OptimizationTests::VehicleEspTests::CaptureRadarBlipChecks();OptimizationTests::VehicleEspTests::RadarVehicleChecks();
        OptimizationTests::MapTileTests::MapTileChecks();
        OptimizationTests::ThrowArcTests::ThrowArcChecks();
        OptimizationTests::MapDataTests::MapDataChecks();
        OptimizationTests::PakKeyTests::PakKeyChecks();
        OptimizationTests::UsmapTests::UsmapChecks();
        std::cout<<"PASS: all checks\n";
        return 0;
    }catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<"\n";return 1;}
}
