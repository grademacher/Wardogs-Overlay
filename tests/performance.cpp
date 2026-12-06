#include "../src/overlay/VisualMotion.h"
#include "../src/overlay/Radar.h"
#include "fixtures/BaselineVisualMotion.h"
#include <iostream>
#include <stdexcept>
#include <random>
#include <limits>
#include "OptimizationChecks.h"
#include "DiscoveryChecks.h"
#include "DumperChecks.h"
#include "AnchorsChecks.h"
#include "BoneChecks.h"
#include "PredictionChecks.h"
#include "RawChecks.h"

using namespace Wardogs;
static void Require(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
static bool Equal(Vector a,Vector b){return a.x==b.x&&a.y==b.y&&a.z==b.z;}
static void EqualFrame(const Frame& a,const Frame& b){
    Require(a.valid==b.valid&&a.resetVisual==b.resetVisual&&a.world==b.world&&a.status==b.status,"frame state differs");
    Require(Equal(a.camera.location,b.camera.location)&&Equal(a.camera.rotation,b.camera.rotation)&&a.camera.fov==b.camera.fov,"camera differs");
    Require(Equal(a.local.position,b.local.position)&&a.local.pawn==b.local.pawn,"local player differs");
    Require(a.players.size()==b.players.size()&&a.unreadPlayers.size()==b.unreadPlayers.size(),"roster differs");
    for(size_t i=0;i<a.players.size();++i){
        const auto& p=a.players[i];const auto& q=b.players[i];
        Require(p.pawn==q.pawn&&p.state==q.state&&p.mesh==q.mesh&&p.dead==q.dead&&p.downed==q.downed&&p.motion==q.motion,"player identity differs");
        Require(Equal(p.position,q.position)&&p.hasBones==q.hasBones&&p.boneValid==q.boneValid,"player geometry differs");
        for(size_t j=0;j<22;++j)Require(Equal(p.bones[j],q.bones[j]),"bone differs");
    }
}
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
static void Differential(){
    BaselineVisualMotion baseline;VisualMotion current;std::mt19937 rng(7281);double time=10;
    for(int tick=0;tick<1800;++tick){
        time+=(1+rng()%80)/1000.;
        auto frame=MakeFrame(tick,1+rng()%100,tick%4);
        // Include identity changes, explicit resets, stalls, backward timestamps,
        // dead actors, omitted actors, missing bones, and failed captures.
        frame.world=1+tick/137;frame.local.pawn=1+tick/89;
        if(tick%37==0)frame.valid=false;
        if(tick%103==0){frame.valid=false;frame.resetVisual=true;}
        if(tick%71==0)time+=.7;
        if(tick%83==0)time-=.12;
        if(tick%13==0)for(auto& p:frame.players)p.dead=(p.pawn%5==0);
        baseline.Push(frame,time);current.Push(frame,time);
        Require(baseline.Interval()==current.Interval(),"interval differs");
        Require(baseline.Identity()==current.Identity(),"identity differs");
        for(bool adaptive:{false,true})for(double offset:{-.1,0.,.025,.18,.6,1.}){
            Require(baseline.Delay(.025,adaptive)==current.Delay(.025,adaptive),"delay differs");
            EqualFrame(baseline.SampleAt(time+offset,.025,adaptive),current.SampleAt(time+offset,.025,adaptive));
            EqualFrame(baseline.SampleAt(time+offset,.025,adaptive,time-.05),current.SampleAt(time+offset,.025,adaptive,time-.05));
        }
        if(tick%97==0){
            auto saved=current;auto reference=baseline;
            current.Clear();baseline.Clear();
            Require(current.Interval()==0&&current.Identity()==baseline.Identity(),"clear differs");
            EqualFrame(reference.SampleAt(time,.025,true),saved.SampleAt(time,.025,true));
        }
    }
    std::cout<<"PASS: 43,200 differential samples plus timing, identity, clear, and copy checks\n";
}
// Pose-aware bone interpolation: the reader re-poses players on a budget
// rotation, so most capture samples lack a given player's bones. Bones must
// interpolate between the player's own posed samples around the playback
// target rather than rigidly following the root position.
static void PoseInterpolationChecks(){
    auto make=[](int tick,bool posed){
        Frame frame;frame.valid=true;frame.world=1;frame.local.pawn=1;frame.camera.fov=90;
        frame.camera.location={0,0,0};frame.local.position={0,0,0};
        Player p;p.pawn=100;p.state=300;p.mesh=500;
        p.position={tick==0?0.:tick==1?10.:tick==2?40.:150.,0,0};
        if(posed){p.hasBones=true;p.boneValid.fill(true);
            for(size_t b=0;b<22;++b)p.bones[b]=p.position+Vector{0,0,90.-b*2};}
        frame.players.push_back(std::move(p));return frame;
    };
    auto near=[](double a,double b){return std::abs(a-b)<1e-6;};
    {   // Both posed endpoints exist: bones lerp across the unposed captures.
        VisualMotion history;
        history.Push(make(0,true),10.00);history.Push(make(1,false),10.05);
        history.Push(make(2,false),10.10);history.Push(make(3,true),10.15);
        const auto frame=history.SampleAt(10.16,.02,true,10.075);
        Require(frame.valid&&frame.players.size()==1,"posed interpolation produced no player");
        const auto& p=frame.players[0];
        Require(near(p.position.x,25),"root did not follow capture interpolation");
        Require(p.boneValid[0],"posed interpolation dropped a bone");
        Require(near(p.bones[0].x,75)&&near(p.bones[0].z,90),"bones did not interpolate between posed samples");
    }
    {   // Single past posed sample (no velocity): hold the latest pose shifted
        // by the root.
        VisualMotion history;
        history.Push(make(0,true),10.00);history.Push(make(1,false),10.05);
        history.Push(make(2,false),10.10);history.Push(make(3,false),10.15);
        const auto frame=history.SampleAt(10.16,.02,true,10.075);
        Require(frame.valid&&frame.players.size()==1,"pose fallback produced no player");
        const auto& p=frame.players[0];
        Require(near(p.position.x,25),"fallback root did not follow capture interpolation");
        Require(p.boneValid[0],"pose fallback dropped a held bone");
        Require(near(p.bones[0].x,25),"fallback did not hold the latest pose shifted by root");
    }
    {   // Two past posed samples but none at/after the target: extrapolate bone
        // velocity (capped) instead of holding. Posed ticks move 0->10 while
        // the root sprints on to 150; bones must follow the bone velocity (25),
        // not the root-shifted stale pose (95).
        VisualMotion history;
        history.Push(make(0,true),10.00);history.Push(make(1,true),10.05);
        history.Push(make(2,false),10.10);history.Push(make(3,false),10.15);
        const auto frame=history.SampleAt(10.16,.02,true,10.125);
        Require(frame.valid&&frame.players.size()==1,"bone extrapolation produced no player");
        const auto& p=frame.players[0];
        Require(near(p.position.x,95),"extrapolation root did not follow capture interpolation");
        Require(p.boneValid[0],"bone extrapolation dropped a bone");
        Require(near(p.bones[0].x,25)&&near(p.bones[0].z,90),"bones did not extrapolate from posed velocity");
    }
    std::cout<<"PASS: bones interpolate across unposed captures, hold without velocity, and extrapolate briefly from posed velocity\n";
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

    VisualMotion history;
    Require(!history.Latest(10),"empty history exposed");
    auto a=MakeFrame(0,1,0),b=MakeFrame(1,1,0);
    history.Push(a,10);history.Push(b,10.1);
    const auto* latest=history.Latest(10.12);
    Require(latest&&Equal(latest->players[0].position,b.players[0].position),"raw radar is not latest");
    const auto smooth=history.SampleAt(10.12,.025,true,10.05);
    Require(smooth.valid&&!Equal(smooth.players[0].position,latest->players[0].position),"radar modes do not differ");
    Frame failed;history.Push(failed,10.15);
    Require(history.Latest(10.16)!=nullptr&&!history.Latest(11),"failed reads refreshed stale history");
    failed.resetVisual=true;history.Push(failed,11);
    Require(!history.Latest(11),"reset left raw radar data");
    std::cout<<"PASS: radar rotation, range, filtering, smoothing selection and freshness checks\n";
}
// SampleInto must produce identical output to the frozen baseline while the
// caller-owned frame retains its capacity across hundreds of reuses.
static void ReuseChecks(){
    BaselineVisualMotion baseline;VisualMotion current;double time=10;Frame out;
    for(int tick=0;tick<400;++tick){
        time+=(1+tick%50)/1000.+.02;
        auto frame=MakeFrame(tick,1+tick%100,tick%4);
        baseline.Push(frame,time);current.Push(frame,time);
        for(double offset:{-.05,0.,.1,.5}){
            current.SampleInto(out,time+offset,.025,true);
            EqualFrame(baseline.SampleAt(time+offset,.025,true),out);
        }
    }
    size_t capacity=0;
    for(int tick=400;tick<600;++tick){
        time+=.033;auto frame=MakeFrame(tick,100,0);
        baseline.Push(frame,time);current.Push(frame,time);
        current.SampleInto(out,time,.025,true);
        if(!capacity)capacity=out.players.capacity();
        else Require(out.players.capacity()==capacity,"reused frame lost or regrew capacity");
        EqualFrame(baseline.SampleAt(time,.025,true),out);
    }
    std::cout<<"PASS: reusable SampleInto output matches baseline and retains capacity\n";
}
template<class History> static double Benchmark(int mode){
    History history;double checksum=0;
    const auto begin=std::chrono::steady_clock::now();
    for(int tick=0;tick<2400;++tick){
        const double now=10+tick/120.;
        if(tick%4==0)history.Push(MakeFrame(tick,100,mode),now);
        const auto frame=history.SampleAt(now,.025,true,now-history.Delay(.025,true));
        if(!frame.players.empty())checksum+=frame.players[0].position.y;
    }
    const auto ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();
    std::cout<<" checksum="<<checksum;
    return ms;
}
static void ReuseBenchmark(){
    VisualMotion history;
    for(int tick=0;tick<600;++tick)history.Push(MakeFrame(tick,100,tick%4),10+tick/30.);
    const double now=10+600/30.;
    double checksum=0;
    auto begin=std::chrono::steady_clock::now();
    for(int i=0;i<2400;++i){const auto f=history.SampleAt(now,.025,true,now-history.Delay(.025,true));if(!f.players.empty())checksum+=f.players[0].position.y;}
    const auto fresh=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();
    Frame out;begin=std::chrono::steady_clock::now();
    for(int i=0;i<2400;++i){history.SampleInto(out,now,.025,true,now-history.Delay(.025,true));if(!out.players.empty())checksum+=out.players[0].position.y;}
    const auto reused=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count();
    std::cout<<"reuse benchmark: fresh_frame_ms="<<fresh<<" reused_frame_ms="<<reused<<" checksum="<<checksum<<"\n";
}
int main(){
    try{
        Differential();PoseInterpolationChecks();RadarChecks();OptimizationTests::ProjectionChecks();OptimizationTests::SinglePhaseChecks();OptimizationTests::PolicyChecks();OptimizationTests::ProjectionBenchmark();
        OptimizationTests::LifeChecks();OptimizationTests::RelationChecks();OptimizationTests::Utf8Checks();OptimizationTests::WeaponChecks();OptimizationTests::DiscoveryChecks();
        OptimizationTests::DumpTests::DumperChecks();
        OptimizationTests::AnchorsTests::AnchorsChecks();
        OptimizationTests::BoneTests::BoneChecks();
        OptimizationTests::RawTests::RawHistoryChecks();OptimizationTests::RawTests::ReadChannelChecks();
        OptimizationTests::PredictionTests::PredictionChecks();
        OptimizationTests::PredictionTests::PredictIntoChecks();
        ReuseChecks();ReuseBenchmark();
        for(int mode=0;mode<4;++mode)for(int trial=0;trial<3;++trial){
            std::cout<<"\nmode="<<mode<<" trial="<<trial;
            double oldMs{},newMs{};
            if(trial%2){newMs=Benchmark<VisualMotion>(mode);oldMs=Benchmark<BaselineVisualMotion>(mode);}
            else {oldMs=Benchmark<BaselineVisualMotion>(mode);newMs=Benchmark<VisualMotion>(mode);}
            std::cout<<" baseline_ms="<<oldMs<<" optimized_ms="<<newMs<<"\n";
        }
        return 0;
    }catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<"\n";return 1;}
}
