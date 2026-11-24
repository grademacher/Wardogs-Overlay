#pragma once
#include "../src/overlay/MotionReader.h"
#include "fixtures/BaselineMotionReader.h"
#include "fixtures/BaselineProjection.h"
#include <map>
#include <random>
#include <iostream>
#include <stdexcept>

namespace OptimizationTests {
using namespace Wardogs;
inline void Check(bool condition,const char* message){if(!condition)throw std::runtime_error(message);}
inline bool Near(double a,double b){return std::abs(a-b)<=1e-7*std::max({1.,std::abs(a),std::abs(b)});}
inline void ProjectionChecks(){
    std::mt19937 random(42157);
    auto value=[&](double scale){return (double(random()%200001)/100000.-1)*scale;};
    size_t cases=0;
    for(int i=0;i<20000;++i){
        Camera camera;camera.location={value(10000),value(10000),value(10000)};
        camera.rotation={value(89),value(359),value(180)};camera.fov=float(2+random()%176);
        double width=640+random()%4000,height=480+random()%2200;
        if(i%11==0){camera={};camera.fov=90;}
        Vector a=camera.location+Vector{value(20000),value(20000),value(20000)};
        Vector b=camera.location+Vector{value(20000),value(20000),value(20000)};
        if(i%11==0){a={.5,-10,1};b={100,10,-1};}
        if(i%41==0)camera.fov=0;
        if(i%43==0)width=0;
        if(i%47==0)a.x=std::numeric_limits<double>::quiet_NaN();
        if(i%53==0)camera.rotation.z=std::numeric_limits<double>::infinity();
        ProjectionContext projection(camera,width,height);
        double x{},y{},oldX{},oldY{};
        const bool old=BaselineProject(camera,a,width,height,oldX,oldY),current=projection.Project(a,x,y);
        Check(old==current,"point projection validity changed");
        if(old)Check(Near(x,oldX)&&Near(y,oldY),"point projection changed");
        ++cases;
        for(bool clip:{false,true}){
            double ax{},ay{},bx{},by{},oax{},oay{},obx{},oby{};
            const bool was=BaselineProjectSegment(camera,a,b,width,height,oax,oay,obx,oby,clip);
            const bool now=projection.ProjectSegment(a,b,ax,ay,bx,by,clip);
            Check(was==now,"segment visibility changed");
            if(was)Check(Near(ax,oax)&&Near(ay,oay)&&Near(bx,obx)&&Near(by,oby),"segment clipping changed");
            ++cases;
        }
    }
    std::cout<<"PASS: "<<cases<<" cached projection comparisons (roll/FOV/clipping/invalid input)\n";
}

// Fake memory records requested ranges and deliberately fails after partially
// writing a destination. Both readers must produce identical valid/missing data.
struct Memory {
    std::map<std::uint64_t,std::vector<std::uint8_t>> data;
    std::vector<std::vector<Reader::Range>> batches;
    std::uint64_t failAddress{};int failPhase{};
    double completedAt{}; // injected scatter completion clock (Frame::captureTime)
    template<class T> void Put(std::uint64_t address,const T& value){
        auto& bytes=data[address];bytes.resize(sizeof(value));std::memcpy(bytes.data(),&value,sizeof(value));
    }
    bool Read(std::uint64_t address,void* destination,size_t size){
        if(address==failAddress&&(!failPhase||int(batches.size())==failPhase)){
            if(size)std::memset(destination,0x7f,size/2);return false;
        }
        auto it=data.upper_bound(address);if(it==data.begin())return false;--it;
        const auto offset=address-it->first;
        if(offset>it->second.size()||size>it->second.size()-offset)return false;
        std::memcpy(destination,it->second.data()+offset,size);return true;
    }
};
inline void CompareFrames(const Frame& a,const Frame& b){
    auto vec=[](Vector p,Vector q){return p.x==q.x&&p.y==q.y&&p.z==q.z;};
    Check(a.valid==b.valid&&a.resetVisual==b.resetVisual&&a.status==b.status,"capture state changed");
    Check(a.identityRejects==b.identityRejects&&a.lifeRejects==b.lifeRejects,"capture rejection changed");
    Check(vec(a.camera.location,b.camera.location)&&vec(a.camera.rotation,b.camera.rotation)&&a.camera.fov==b.camera.fov,"capture camera changed");
    Check(vec(a.local.position,b.local.position),"local capture changed");
    auto players=[&](const auto& p,const auto& q){
        Check(p.size()==q.size(),"captured roster changed");
        for(size_t i=0;i<p.size();++i){
            Check(p[i].pawn==q[i].pawn&&vec(p[i].position,q[i].position)&&p[i].boneValid==q[i].boneValid&&p[i].hasBones==q[i].hasBones,"stale or changed pose");
            Check(p[i].health==q[i].health&&p[i].dead==q[i].dead&&p[i].downed==q[i].downed,"life state changed");
            for(size_t j=0;j<22;++j)Check(vec(p[i].bones[j],q[i].bones[j]),"bone data changed");
        }
    };
    players(a.players,b.players);players(a.unreadPlayers,b.unreadPlayers);
}
// Builds a seed of `count` players (plus the local player) whose pose array
// sits at pawn+0x8000 with 22 transforms; every Capture reads the same scene.
inline Frame MotionScene(Memory& memory,int count,std::uint64_t base){
    Frame seed;seed.valid=true;seed.world=0x20000000;
    seed.controller=0x30000000;seed.cameraManager=0x40000000;seed.cameraOffset=0x1560;
    auto add=[&](int i){
        Player p;p.pawn=0x50000000+std::uint64_t(i)*0x10000;p.state=p.pawn+0x2000;p.mesh=p.pawn+0x4000;
        p.position={1500.+i*5.,0,0};p.lifeKind=0;
        auto source=std::make_shared<MotionSource>();source->root=p.pawn+0x6000;source->type=0x60000000;
        source->poseOffset=0x630;source->componentTransform=0x200;
        for(int j=0;j<22;++j)source->selected[j]=j;
        p.motion=source;
        memory.Put(p.pawn+Offsets::ActorRootComponent,source->root);
        memory.Put(p.pawn+Offsets::UObjectClass,source->type);
        memory.Put(p.pawn+Offsets::MoverMesh,p.mesh);
        memory.Put(p.state+Offsets::PlayerStatePawn,p.pawn);
        memory.Put(p.pawn+Offsets::BleedoutState,std::uint8_t{0});
        memory.Put(source->root+Offsets::SceneRelativeLocation,p.position);
        const Array array{p.pawn+0x8000,22,22};memory.Put(p.mesh+source->poseOffset,array);
        Transform component;component.translation=p.position;memory.Put(p.mesh+source->componentTransform,component);
        for(int j=0;j<22;++j){Transform bone;bone.translation={0,0,90.-j*5.};memory.Put(array.data+j*sizeof(Transform),bone);}
        return p;
    };
    seed.local=add(0);for(int i=1;i<=count;++i)seed.players.push_back(add(i));
    memory.Put(base+Offsets::GWorld,seed.world);
    memory.Put(seed.controller+Offsets::CameraManager,seed.cameraManager);
    for(auto offset:{Offsets::ControllerPawnCurrent,Offsets::ControllerPawn,Offsets::ControllerPawnAlt})memory.Put(seed.controller+offset,seed.local.pawn);
    std::array<std::uint8_t,0x60> camera{};float fov=90;
    std::memcpy(camera.data()+0x40,&fov,sizeof(fov));memory.Put(seed.cameraManager+seed.cameraOffset,camera);
    return seed;
}
// Compatibility policy (ruling R1) under which the baseline and the policy-gated
// reader request the same poses and health.
inline DrawPolicy CompatibilityPolicy(bool bones){
    DrawPolicy policy;policy.teamCheck=false;policy.healthBars=true;policy.showDowned=true;
    policy.squadPanel=false;policy.squadOnEsp=true;policy.bones=bones;policy.boneDistance=1000;
    return policy;
}
inline Frame WithoutBones(Frame frame){
    for(auto* list:{&frame.players,&frame.unreadPlayers})for(auto& p:*list){p.hasBones=false;p.boneValid={};p.bones={};}
    return frame;
}
inline void SinglePhaseChecks(){
    constexpr std::uint64_t base=0x10000000;
    // Baseline parity. Rosters stay <=50 so the baseline's 56-pose budget never
    // bites. The first capture after a cache reset (start, world change) warms
    // the pose cache: same positions/health/life as the baseline, no bones.
    int compared=0;
    for(int count:{1,12,50}){
        Memory original,optimized;const Frame seed=MotionScene(original,count,base);optimized.data=original.data;
        BaselineMotionReader old(base,[&](auto a,auto p,auto n){return original.Read(a,p,n);},[&](const auto& ranges){original.batches.push_back(ranges);});
        MotionReader current(base,[&](auto a,auto p,auto n){return optimized.Read(a,p,n);},[&](const auto& ranges){optimized.batches.push_back(ranges);},[&]{return optimized.completedAt;});
        bool cold=true;
        for(int i=0;i<72;++i){
            auto input=seed;
            original.batches.clear();optimized.batches.clear();original.failAddress=0;original.failPhase=0;
            const auto& player=input.players[0];
            switch(i%9){
                case 1:original.failAddress=player.pawn+0x8000;break;
                case 2:original.failAddress=player.mesh+0x200;break;
                case 3:original.failAddress=player.mesh+0x630;original.failPhase=3;break;
                case 4:original.failAddress=player.motion->root+Offsets::SceneRelativeLocation;break;
                case 5:original.failAddress=base+Offsets::GWorld;break;
                case 6:++input.world;break;
                // 7: fault-free, so the capture after a world change warms every pose.
                case 8:original.failAddress=player.pawn+Offsets::UObjectClass;break;
            }
            // The baseline's phase-3 header re-read is this reader's only batch.
            optimized.failAddress=original.failAddress;optimized.failPhase=original.failPhase?1:0;
            optimized.completedAt=1000.+i;
            const bool bones=i%9!=4;
            const auto before=old.Capture(input,bones,1000),after=current.Capture(input,CompatibilityPolicy(bones));
            Check(optimized.batches.size()==1,"scatter phase count: capture must issue exactly one prefetch batch");
            if(after.valid)Check(after.captureTime==optimized.completedAt,"captureTime must equal the scatter completion time");
            if(cold&&after.valid){
                CompareFrames(WithoutBones(before),after);
                Check(std::none_of(after.players.begin(),after.players.end(),[](const auto& p){return p.hasBones;}),"first capture after a cache reset must be unposed");
                cold=false;
            }else{
                CompareFrames(before,after);++compared;
            }
            if(i%9==6)cold=true; // world change clears the pose cache
            if(i%9==0&&i>0){
                Check(after.valid&&!after.players.empty(),"mock failed to produce healthy capture");
                Check(std::all_of(after.players.begin(),after.players.end(),[](const auto& p){return p.hasBones;}),"mock failed to exercise skeleton reads");
            }
        }
    }
    // Header change: a moved pose array leaves only that player unposed for one
    // capture; the next capture builds bones from the new array.
    auto posed=[](const Frame& f){return std::count_if(f.players.begin(),f.players.end(),[](const auto& p){return p.hasBones;});};
    const auto policy=CompatibilityPolicy(true);
    {
        Memory memory;const Frame seed=MotionScene(memory,12,base);
        MotionReader reader(base,[&](auto a,auto p,auto n){return memory.Read(a,p,n);},[&](const auto& ranges){memory.batches.push_back(ranges);});
        Check(posed(reader.Capture(seed,policy))==0,"first capture must warm the pose cache unposed");
        Check(posed(reader.Capture(seed,policy))==12,"warm pose cache must pose everyone");
        const auto& moved=seed.players[4];
        const Array array{moved.pawn+0xA000,22,22};memory.Put(moved.mesh+moved.motion->poseOffset,array);
        for(int j=0;j<22;++j){Transform bone;bone.translation={0,0,95.-j*5.};memory.Put(array.data+j*sizeof(Transform),bone);}
        const auto changed=reader.Capture(seed,policy);
        Check(changed.valid&&changed.players.size()==12&&posed(changed)==11&&!changed.players[4].hasBones,"header change must unpose exactly that player for one capture");
        Check(changed.captureTime==0,"captureTime must be 0 without a completion clock");
        const auto rebuilt=reader.Capture(seed,policy);
        Check(posed(rebuilt)==12,"header change must re-pose on the next capture");
        Check(rebuilt.players[4].bones[0].z==95.&&rebuilt.players[3].bones[0].z==90.,"bones must come from the new pose array");
    }
    // Identity change: a rejected pawn loses its pose cache, so it is unposed
    // again for one capture after the old identity comes back.
    {
        Memory memory;const Frame seed=MotionScene(memory,12,base);
        MotionReader reader(base,[&](auto a,auto p,auto n){return memory.Read(a,p,n);},[&](const auto& ranges){memory.batches.push_back(ranges);});
        reader.Capture(seed,policy);
        Check(posed(reader.Capture(seed,policy))==12,"warm pose cache must pose everyone");
        const auto& target=seed.players[6];
        memory.Put(target.pawn+Offsets::ActorRootComponent,target.motion->root+0x100);
        const auto rejected=reader.Capture(seed,policy);
        Check(rejected.identityRejects==1&&rejected.players.size()==11&&std::none_of(rejected.players.begin(),rejected.players.end(),[&](const auto& p){return p.pawn==target.pawn;}),"identity change must reject the player");
        memory.Put(target.pawn+Offsets::ActorRootComponent,target.motion->root);
        const auto restored=reader.Capture(seed,policy);
        Check(restored.players.size()==12&&!restored.players[6].hasBones&&posed(restored)==11,"identity change must drop that player's pose cache");
        Check(posed(reader.Capture(seed,policy))==12,"restored identity must re-pose on the next capture");
    }
    // Byte cap: 130 warm poses (~2.2 KB each) exceed PoseByteCap. The capture
    // counts one hit and the rotation serves the dropped players next.
    {
        Memory memory;const Frame seed=MotionScene(memory,130,base);
        MotionReader reader(base,[&](auto a,auto p,auto n){return memory.Read(a,p,n);},[&](const auto& ranges){memory.batches.push_back(ranges);});
        reader.Capture(seed,policy);
        Check(reader.poseBudgetHits==0,"pose headers alone must fit the byte cap");
        const auto capped=reader.Capture(seed,policy);
        Check(reader.poseBudgetHits==1&&posed(capped)>0&&posed(capped)<130,"byte cap must drop some poses and count one hit");
        const auto next=reader.Capture(seed,policy);
        for(std::size_t i=0;i<130;++i)Check(capped.players[i].hasBones||next.players[i].hasBones,"pose rotation must serve players dropped by the byte cap");
    }
    std::cout<<"PASS: single-scatter captures ("<<compared<<" match baseline incl. partial failures, disabled bones and world resets; header and identity changes revalidate the pose cache)\n";
}
inline void PolicyChecks(){
    DrawPolicy all;all.bones=true;all.boneDistance=100;all.teamCheck=true;all.squadOnEsp=true;all.showDowned=false;all.healthBars=true;all.squadPanel=false;
    Frame frame;frame.local.factionId=1;frame.local.position={0,0,0};
    auto make=[&](std::uint32_t faction,double meters){Player p;p.factionId=faction;p.state=0x1000+faction;p.position={meters*100,0,0};return p;};
    const Player enemy=make(2,50);
    Check(WantsPose(frame,enemy,all)&&WantsHealth(frame,enemy,all),"enemy in range must get pose and health");
    const Player friendly=make(1,50);
    Check(!WantsPose(frame,friendly,all)&&!WantsHealth(frame,friendly,all),"friendly with team check must get neither");
    Player squad=friendly;frame.squadMemberStates={squad.state};
    Check(IsSquadMember(frame,squad),"squad member not recognized");
    Check(WantsPose(frame,squad,all)&&WantsHealth(frame,squad,all),"squad member with squadOnEsp must be drawn");
    auto noSquadEsp=all;noSquadEsp.squadOnEsp=false;
    Check(!WantsPose(frame,squad,noSquadEsp)&&!WantsHealth(frame,squad,noSquadEsp),"squad member without squadOnEsp must be skipped");
    auto panel=noSquadEsp;panel.squadPanel=true;
    Check(!WantsPose(frame,squad,panel)&&WantsHealth(frame,squad,panel),"squad panel must want health only");
    auto noBars=all;noBars.healthBars=false;
    Check(WantsPose(frame,enemy,noBars)&&!WantsHealth(frame,enemy,noBars),"health bars off must skip health");
    auto noBones=all;noBones.bones=false;
    Check(!WantsPose(frame,enemy,noBones)&&WantsHealth(frame,enemy,noBones),"bones off must skip pose only");
    const Player far=make(2,150);
    Check(!WantsPose(frame,far,all)&&!WantsHealth(frame,far,all),"enemy beyond boneDistance must get neither");
    Player downed=make(2,50);downed.downed=true;
    Check(!WantsPose(frame,downed,all),"downed enemy without showDowned must have no pose");
    auto showDowned=all;showDowned.showDowned=true;
    Check(WantsPose(frame,downed,showDowned),"downed enemy with showDowned must have pose");
    Player dead=make(2,50);dead.dead=true;
    Check(!WantsPose(frame,dead,showDowned)&&!WantsHealth(frame,dead,showDowned),"dead enemy must get neither");
    auto toggled=all;toggled.teamCheck=false;
    Check(PolicyNeedsRescan(all,toggled),"toggling teamCheck must rescan");
    toggled=all;toggled.boneDistance=50;
    Check(!PolicyNeedsRescan(all,toggled),"lowering boneDistance must not rescan");
    toggled.boneDistance=200;
    Check(PolicyNeedsRescan(all,toggled),"raising boneDistance must rescan");
    toggled=all;toggled.bones=false;Check(PolicyNeedsRescan(all,toggled),"toggling bones must rescan");
    toggled=all;toggled.showDowned=true;Check(PolicyNeedsRescan(all,toggled),"toggling showDowned must rescan");
    toggled=all;toggled.squadOnEsp=false;Check(PolicyNeedsRescan(all,toggled),"toggling squadOnEsp must rescan");
    toggled=all;toggled.healthBars=false;Check(!PolicyNeedsRescan(all,toggled),"healthBars must not rescan");

    // Capture over fake memory: 10 enemies + 10 friendlies, team check on.
    constexpr std::uint64_t base=0x10000000;
    Memory memory;Frame seed;seed.valid=true;seed.world=0x20000000;
    seed.controller=0x30000000;seed.cameraManager=0x40000000;seed.cameraOffset=0x1560;
    auto add=[&](int i,std::uint32_t faction){
        Player p;p.pawn=0x50000000+std::uint64_t(i)*0x10000;p.state=p.pawn+0x2000;p.mesh=p.pawn+0x4000;
        p.factionId=faction;p.position={1500.+i*5.,0,0};p.lifeKind=0;
        auto source=std::make_shared<MotionSource>();source->root=p.pawn+0x6000;source->type=0x60000000;
        source->poseOffset=0x630;source->componentTransform=0x200;
        for(int j=0;j<22;++j)source->selected[j]=j;
        p.motion=source;
        memory.Put(p.pawn+Offsets::ActorRootComponent,source->root);
        memory.Put(p.pawn+Offsets::UObjectClass,source->type);
        memory.Put(p.pawn+Offsets::MoverMesh,p.mesh);
        memory.Put(p.state+Offsets::PlayerStatePawn,p.pawn);
        memory.Put(p.pawn+Offsets::BleedoutState,std::uint8_t{0});
        memory.Put(p.pawn+Offsets::PawnHealthCurrent,100.f);memory.Put(p.pawn+Offsets::PawnHealthMax,100.f);
        memory.Put(source->root+Offsets::SceneRelativeLocation,p.position);
        const Array array{p.pawn+0x8000,22,22};memory.Put(p.mesh+source->poseOffset,array);
        Transform component;component.translation=p.position;memory.Put(p.mesh+source->componentTransform,component);
        for(int j=0;j<22;++j){Transform bone;bone.translation={0,0,90.-j*5.};memory.Put(array.data+j*sizeof(Transform),bone);}
        return p;
    };
    seed.local=add(0,1);
    for(int i=1;i<=10;++i)seed.players.push_back(add(i,2));
    for(int i=11;i<=20;++i)seed.players.push_back(add(i,1));
    memory.Put(base+Offsets::GWorld,seed.world);
    memory.Put(seed.controller+Offsets::CameraManager,seed.cameraManager);
    for(auto offset:{Offsets::ControllerPawnCurrent,Offsets::ControllerPawn,Offsets::ControllerPawnAlt})memory.Put(seed.controller+offset,seed.local.pawn);
    std::array<std::uint8_t,0x60> camera{};float fov=90;
    std::memcpy(camera.data()+0x40,&fov,sizeof(fov));memory.Put(seed.cameraManager+seed.cameraOffset,camera);
    MotionReader reader(base,[&](auto a,auto p,auto n){return memory.Read(a,p,n);},[&](const auto& ranges){memory.batches.push_back(ranges);});
    reader.Capture(seed,all); // the first capture only warms the pose cache
    const auto result=reader.Capture(seed,all);
    Check(result.valid&&result.players.size()==20,"policy capture failed");
    auto touches=[&](std::uint64_t offset,std::uint64_t size){
        for(const auto& batch:memory.batches)for(const auto& r:batch)
            if(r.address<offset+size&&offset<r.address+r.size)return true;
        return false;
    };
    for(const auto& p:seed.players){
        const bool enemyPlayer=p.factionId==2;
        const bool pose=touches(p.mesh+0x630,8)||touches(p.mesh+0x200,8)||touches(p.pawn+0x8000,22*sizeof(Transform));
        const bool health=touches(p.pawn+Offsets::PawnHealthCurrent,4)||touches(p.pawn+Offsets::PawnHealthMax,4);
        Check(pose==enemyPlayer,"pose ranges must cover exactly the enemies");
        Check(health==enemyPlayer,"health ranges must cover exactly the enemies");
    }
    for(const auto& p:result.players){
        if(p.factionId==2)Check(p.hasBones&&p.health==100,"enemy lost pose or health");
        else Check(!p.hasBones&&p.health==-1&&p.healthSource==0&&p.rawHealth==0&&p.rawMaxHealth==0,"friendly was given pose or health");
    }
    std::cout<<"PASS: draw policy gates poses and health, and the motion reader reads neither for undrawn friendlies\n";
}
inline void ProjectionBenchmark(){
    auto run=[](bool cached){
        double checksum=0;const auto begin=std::chrono::steady_clock::now();
        for(int frame=0;frame<600;++frame){
            Camera camera;camera.fov=90;camera.rotation={5.,frame*.02,2.};
            ProjectionContext projection(camera,1920,1080);
            for(int player=0;player<100;++player)for(int edge=0;edge<21;++edge){
                Vector a{1500.+player*7,-500.+player*10,90.-edge*4.},b=a+Vector{0,3,-4};
                double ax{},ay{},bx{},by{};
                const bool shown=cached?projection.ProjectSegment(a,b,ax,ay,bx,by):BaselineProjectSegment(camera,a,b,1920,1080,ax,ay,bx,by);
                if(shown)checksum+=ax+ay+bx+by;
            }
        }
        return std::pair{std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-begin).count(),checksum};
    };
    for(int trial=0;trial<3;++trial){
        std::pair<double,double> baseline,cached;
        if(trial%2){cached=run(true);baseline=run(false);}else{baseline=run(false);cached=run(true);}
        Check(Near(baseline.second,cached.second),"projection benchmark output changed");
        std::cout<<"projection trial="<<trial<<" baseline_ms="<<baseline.first<<" cached_ms="<<cached.first<<" matching_checksum="<<cached.second<<"\n";
    }
}
}
