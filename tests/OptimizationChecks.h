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
    double sampledAt{}; // injected scatter sample clock (Frame::captureTime)
    // Strict mode models MotionMemory: a read outside every range of the latest
    // batch fails and is counted, so a field the capture forgot to queue (or
    // queued in another batch) is a test failure, not a silent fake success.
    // Exempt ranges cover on-demand fallbacks (vitality) that are never queued.
    bool strict{};int strayReads{};
    std::vector<Reader::Range> exempt;
    template<class T> void Put(std::uint64_t address,const T& value){
        auto& bytes=data[address];bytes.resize(sizeof(value));std::memcpy(bytes.data(),&value,sizeof(value));
    }
    bool Read(std::uint64_t address,void* destination,size_t size){
        if(strict){
            auto inside=[&](const Reader::Range& r){return address>=r.address&&address+size<=r.address+r.size;};
            const bool queued=!batches.empty()&&std::any_of(batches.back().begin(),batches.back().end(),inside);
            if(!queued&&std::none_of(exempt.begin(),exempt.end(),inside)){++strayReads;return false;}
        }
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
        memory.Put(source->root+Offsets::ComponentOwner,p.pawn);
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
// One strict fake memory + reader. Capture() asserts the single-batch contract:
// exactly one prefetch and no read outside it.
struct MotionRig {
    Memory memory;Frame seed;MotionReader reader;
    MotionRig(int count,std::uint64_t base):seed(MotionScene(memory,count,base)),
        reader(base,[this](auto a,auto p,auto n){return memory.Read(a,p,n);},[this](const auto& ranges){memory.batches.push_back(ranges);}){memory.strict=true;reader.radarOnlyTiering=false;reader.drawnLightChecks=false;}
    Frame Capture(const Frame& input,const DrawPolicy& policy){
        memory.batches.clear();auto frame=reader.Capture(input,policy);
        Check(memory.batches.size()==1,"scatter phase count: capture must issue exactly one prefetch batch");
        Check(memory.strayReads==0,"capture read a field outside its single batch");
        return frame;
    }
    bool Queued(std::uint64_t address) const {
        return std::any_of(memory.batches.back().begin(),memory.batches.back().end(),[&](const auto& r){return r.address==address;});
    }
};
inline void SinglePhaseChecks(){
    constexpr std::uint64_t base=0x10000000;
    // Fault schedule shared by both baseline loops. 7 is fault-free so the
    // capture after a world change (6) warms every pose.
    auto fault=[&](int i,Memory& original,Frame& input){
        original.failAddress=0;original.failPhase=0;
        const auto& player=input.players[0];
        switch(i%9){
            case 1:original.failAddress=player.pawn+0x8000;break;
            case 2:original.failAddress=player.mesh+0x200;break;
            case 3:original.failAddress=player.mesh+0x630;original.failPhase=3;break;
            case 4:original.failAddress=player.motion->root+Offsets::SceneRelativeLocation;break;
            case 5:original.failAddress=base+Offsets::GWorld;break;
            case 6:++input.world;break;
            case 8:original.failAddress=player.pawn+Offsets::UObjectClass;break;
        }
    };
    // Baseline parity. Rosters stay <=50 so the baseline's 56-pose budget never
    // bites. The first capture after a cache reset (start, world change) warms
    // the pose cache: same positions/health/life as the baseline, no bones.
    int compared=0,rosterCompared=0;
    for(int count:{1,12,50}){
        Memory original,optimized;const Frame seed=MotionScene(original,count,base);optimized.data=original.data;optimized.strict=true;
        BaselineMotionReader old(base,[&](auto a,auto p,auto n){return original.Read(a,p,n);},[&](const auto& ranges){original.batches.push_back(ranges);});
        MotionReader current(base,[&](auto a,auto p,auto n){return optimized.Read(a,p,n);},[&](const auto& ranges){optimized.batches.push_back(ranges);},[&]{return optimized.sampledAt;});current.radarOnlyTiering=false;current.drawnLightChecks=false;
        bool cold=true;
        for(int i=0;i<72;++i){
            auto input=seed;
            original.batches.clear();optimized.batches.clear();
            fault(i,original,input);
            // The baseline's phase-3 header re-read is this reader's only batch.
            optimized.failAddress=original.failAddress;optimized.failPhase=original.failPhase?1:0;
            optimized.sampledAt=1000.+i;
            const bool bones=i%9!=4;
            const auto before=old.Capture(input,bones,1000),after=current.Capture(input,CompatibilityPolicy(bones));
            Check(optimized.batches.size()==1,"scatter phase count: capture must issue exactly one prefetch batch");
            Check(optimized.strayReads==0,"capture read a field outside its single batch");
            if(after.valid)Check(after.captureTime==optimized.sampledAt,"captureTime must equal the scatter sample time");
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
    // Roster changes (1/12/50 per capture). Re-added players are cold for one
    // capture, so a growing roster compares without bones; position, health,
    // life, rejects and status always match, and a shrinking roster matches
    // exactly (its players kept their cache).
    {
        Memory original,optimized;const Frame seed=MotionScene(original,50,base);optimized.data=original.data;optimized.strict=true;
        BaselineMotionReader old(base,[&](auto a,auto p,auto n){return original.Read(a,p,n);},[&](const auto& ranges){original.batches.push_back(ranges);});
        MotionReader current(base,[&](auto a,auto p,auto n){return optimized.Read(a,p,n);},[&](const auto& ranges){optimized.batches.push_back(ranges);});current.radarOnlyTiering=false;current.drawnLightChecks=false;
        bool cold=true;std::size_t previous=0;
        for(int i=0;i<180;++i){
            auto input=seed;input.players.resize(i%3==0?1:(i%3==1?12:50));
            original.batches.clear();optimized.batches.clear();
            fault(i,original,input);
            optimized.failAddress=original.failAddress;optimized.failPhase=original.failPhase?1:0;
            const bool bones=i%9!=4;
            const auto before=old.Capture(input,bones,1000),after=current.Capture(input,CompatibilityPolicy(bones));
            Check(optimized.batches.size()==1&&optimized.strayReads==0,"roster-change capture broke the single-batch contract");
            if(!cold&&input.players.size()<=previous){CompareFrames(before,after);++rosterCompared;}
            else CompareFrames(WithoutBones(before),WithoutBones(after));
            if(after.valid)cold=false;
            if(i%9==6)cold=true;
            previous=input.players.size();
        }
    }
    auto posed=[](const Frame& f){return std::count_if(f.players.begin(),f.players.end(),[](const auto& p){return p.hasBones;});};
    auto find=[](const Frame& f,std::uint64_t pawn)->const Player*{
        for(const auto& p:f.players)if(p.pawn==pawn)return &p;
        return nullptr;
    };
    const auto policy=CompatibilityPolicy(true);
    // Header change: a moved pose array leaves only that player unposed for one
    // capture; the next capture builds bones from the new array.
    {
        MotionRig rig(12,base);
        Check(posed(rig.Capture(rig.seed,policy))==0,"first capture must warm the pose cache unposed");
        Check(posed(rig.Capture(rig.seed,policy))==12,"warm pose cache must pose everyone");
        const auto& moved=rig.seed.players[4];
        const Array array{moved.pawn+0xA000,22,22};rig.memory.Put(moved.mesh+moved.motion->poseOffset,array);
        for(int j=0;j<22;++j){Transform bone;bone.translation={0,0,95.-j*5.};rig.memory.Put(array.data+j*sizeof(Transform),bone);}
        rig.reader.poseFailures={};
        const auto changed=rig.Capture(rig.seed,policy);
        Check(changed.valid&&changed.players.size()==12&&posed(changed)==11&&!changed.players[4].hasBones,"header change must unpose exactly that player for one capture");
        Check(rig.reader.poseFailures.headerNew==1&&rig.reader.poseFailures.Total()==1,"PoseFailures: a moved header must count as one new-header failure");
        // Component transform far from the player: counted as a component failure.
        const auto& far=rig.seed.players[6];
        Transform away;away.translation=far.position+Vector{5000,0,0};rig.memory.Put(far.mesh+far.motion->componentTransform,away);
        rig.reader.poseFailures={};
        Check(!rig.Capture(rig.seed,policy).players[6].hasBones&&rig.reader.poseFailures.component==1,"PoseFailures: a far component transform must count as a component failure");
        Transform home;home.translation=far.position;rig.memory.Put(far.mesh+far.motion->componentTransform,home);
        Check(std::all_of(changed.players.begin(),changed.players.end(),[](const Player& p){return p.poseWanted;}),"PoseWanted: an unposed player whose skeleton is drawn must stay pose-wanted");
        Check(changed.captureTime==0,"captureTime must be 0 without a sample clock");
        const auto rebuilt=rig.Capture(rig.seed,policy);
        Check(posed(rebuilt)==12,"header change must re-pose on the next capture");
        Check(rebuilt.players[4].bones[0].z==95.&&rebuilt.players[3].bones[0].z==90.,"bones must come from the new pose array");
    }
    // Implausible header: a transient bad read keeps the cached array, so the
    // player is unposed for that capture only and posed again on the next one
    // (no re-cache capture). Recorded with its values for the log.
    {
        MotionRig rig(12,base);
        rig.Capture(rig.seed,policy);
        Check(posed(rig.Capture(rig.seed,policy))==12,"BadHeader: warm pose cache must pose everyone");
        const auto& bad=rig.seed.players[4];
        const auto at=bad.mesh+bad.motion->poseOffset;
        Array good{};rig.memory.Read(at,&good,sizeof(good));
        rig.memory.Put(at,Array{good.data,3,good.capacity});
        rig.reader.poseFailures={};rig.reader.badHeaders={};
        const auto broken=rig.Capture(rig.seed,policy);
        Check(posed(broken)==11&&!broken.players[4].hasBones&&rig.reader.poseFailures.headerInvalid==1,"BadHeader: an implausible header must unpose only that player");
        Check(rig.reader.badHeaders.withCache==1&&rig.reader.badHeaders.samples.size()==1&&rig.reader.badHeaders.samples[0].cachedData==good.data&&rig.reader.badHeaders.samples[0].count==3,"BadHeader: the implausible header must be recorded with the cached values");
        rig.memory.Put(at,good);
        rig.reader.poseFailures={};
        const auto back=rig.Capture(rig.seed,policy);
        Check(posed(back)==12&&rig.reader.poseFailures.Total()==0,"BadHeader: a header back to the cached one must pose on the next capture without re-caching");
        Check(rig.reader.badHeaders.recovered==1,"BadHeader: a header back to the cached one must count as recovered");
        // All-zero header (live 2026-12-06: every implausible header, always
        // followed by the cached array again): bones come from the cached
        // array's transforms already in the batch.
        rig.memory.Put(at,Array{0,0,0});
        rig.reader.poseFailures={};rig.reader.badHeaders={};
        const auto blank=rig.Capture(rig.seed,policy);
        Check(posed(blank)==12&&blank.players[4].hasBones&&rig.reader.poseFailures.Total()==0,"BadHeader: an all-zero header with a cached array must still pose the player");
        Check(rig.reader.badHeaders.blankBuilt==1&&rig.reader.badHeaders.withCache==1,"BadHeader: a pose built through an all-zero header must be counted");
        rig.memory.Put(at,good);
        Check(posed(rig.Capture(rig.seed,policy))==12&&rig.reader.badHeaders.recovered==1,"BadHeader: the cached array after an all-zero header must pose and count as recovered");
        // Emptied header (live 2026-12-07: count 0, same array, capacity kept):
        // posed from the cached array like an all-zero header.
        rig.memory.Put(at,Array{good.data,0,good.capacity});
        rig.reader.poseFailures={};rig.reader.badHeaders={};
        const auto emptied=rig.Capture(rig.seed,policy);
        Check(posed(emptied)==12&&emptied.players[4].hasBones&&rig.reader.poseFailures.Total()==0,"BadHeader: an emptied header on the cached array must still pose the player");
        Check(rig.reader.badHeaders.blankBuilt==1,"BadHeader: a pose built through an emptied header must be counted");
        Check(emptied.players[4].poseNote==PoseNote::BlankHeld&&emptied.players[3].poseNote==PoseNote::Built,"BadHeader: an emptied header with a known pose must be noted as held");
        // The old array's memory moved on (live 2026-12-09: downed skeletons
        // flickered to a slightly different pose on empty headers): the last
        // real pose is drawn, on this read's component transform, and the old
        // array's gap from it is logged.
        {
            auto shift=[&](double dz){for(int j=0;j<22;++j){Transform bone;rig.memory.Read(good.data+j*sizeof(Transform),&bone,sizeof(bone));bone.translation.z+=dz;rig.memory.Put(good.data+j*sizeof(Transform),bone);}};
            const auto& who=rig.seed.players[4];
            Transform component;rig.memory.Read(who.mesh+who.motion->componentTransform,&component,sizeof(component));
            shift(30);
            Transform moved=component;moved.translation.x+=50;rig.memory.Put(who.mesh+who.motion->componentTransform,moved);
            rig.reader.blankGap={};
            const auto stale=rig.Capture(rig.seed,policy);
            Check(stale.players[4].hasBones&&stale.players[4].bones[0].z==emptied.players[4].bones[0].z&&stale.players[4].bones[0].x==emptied.players[4].bones[0].x+50,
                "BadHeader: an emptied header must draw the last real pose on the fresh component transform, not the old array");
            Check(rig.reader.blankGap.buckets[0][3]==1,"BadHeader: the old array's gap from the last real pose must be logged");
            shift(-30);rig.memory.Put(who.mesh+who.motion->componentTransform,component);
        }
        // Flicker count: one read off the poses around it and back again.
        {
            rig.memory.Put(at,good);
            rig.Capture(rig.seed,policy);rig.Capture(rig.seed,policy);
            rig.reader.poseFlicker={};
            for(int j=0;j<22;++j){Transform bone;bone.translation={0,0,90.-j*5.+20};rig.memory.Put(good.data+j*sizeof(Transform),bone);}
            rig.Capture(rig.seed,policy);
            for(int j=0;j<22;++j){Transform bone;bone.translation={0,0,90.-j*5.};rig.memory.Put(good.data+j*sizeof(Transform),bone);}
            rig.Capture(rig.seed,policy);
            Check(rig.reader.poseFlicker.flickers[0]==1&&rig.reader.poseFlicker.blank[0]==0&&rig.reader.poseFlicker.largest[0]==20,"Flicker: a pose that leaves and comes back on the next read must count once");
            rig.Capture(rig.seed,policy);
            Check(rig.reader.poseFlicker.flickers[0]==1,"Flicker: steady poses must not count");
        }
        // Double-buffered pose (live 2026-12-09): drawn from the buffer the
        // game's current-read index names; the other buffer is cached on first
        // sight (main buffer drawn meanwhile), a bad index draws the main one.
        {
            const auto& who=rig.seed.players[4];
            const std::uint64_t other=who.pawn+0x9000,index=who.mesh+Offsets::CurrentReadComponentTransforms;
            for(int j=0;j<22;++j){Transform bone;bone.translation={0,0,90.-j*5.+12};rig.memory.Put(other+j*sizeof(Transform),bone);}
            rig.memory.Put(who.mesh+Offsets::ComponentTransformsBuffer0,Array{other,22,22});
            rig.memory.Put(index,std::int32_t{0});
            rig.reader.bufferChoice={};
            const auto first=rig.Capture(rig.seed,policy);
            Check(first.players[4].hasBones&&first.players[4].bones[0].z==90.&&rig.reader.bufferChoice.otherNew==1,"Buffer: a new other buffer must be cached and the main one drawn meanwhile");
            const auto second=rig.Capture(rig.seed,policy);
            Check(second.players[4].hasBones&&second.players[4].bones[0].z==102.&&rig.reader.bufferChoice.other==1,"Buffer: the buffer the index names must be drawn");
            // The named buffer jumps far off the last pose for one read while
            // the other one sits on it: the other one is drawn.
            {
                auto fill=[&](std::uint64_t data,double dz){for(int j=0;j<22;++j){Transform bone;bone.translation={0,0,90.-j*5.+dz};rig.memory.Put(data+j*sizeof(Transform),bone);}};
                fill(good.data,12);fill(other,150);
                const auto jumped=rig.Capture(rig.seed,policy);
                Check(jumped.players[4].bones[0].z==102.&&rig.reader.bufferChoice.swapped[0]==1,"Buffer: a one-read jump of the named buffer must draw the other buffer");
                const auto again=rig.Capture(rig.seed,policy);
                Check(again.players[4].bones[0].z==102.&&rig.reader.bufferChoice.swapped[0]==2,"Buffer: a second read off must still draw the other buffer");
                const auto lasting=rig.Capture(rig.seed,policy);
                Check(lasting.players[4].bones[0].z==240.&&rig.reader.bufferChoice.runLimit==1,"Buffer: a named buffer off for longer than the swap run must be drawn");
                fill(other,0);
                const auto moved=rig.Capture(rig.seed,policy);
                Check(moved.players[4].bones[0].z==90.&&rig.reader.bufferChoice.bothMoved[0]==1,"Buffer: both buffers far off must draw the named one");
                fill(good.data,0);fill(other,12);
                rig.Capture(rig.seed,policy);
            }
            rig.memory.Put(index,std::int32_t{1});
            const int before=rig.reader.bufferChoice.indexBad; // the other players have no index set
            const auto third=rig.Capture(rig.seed,policy);
            const int perCapture=rig.reader.bufferChoice.indexBad-before;
            Check(third.players[4].bones[0].z==90.,"Buffer: index 1 must draw the 0x630 buffer");
            rig.memory.Put(index,std::int32_t{7});
            const int bad=rig.reader.bufferChoice.indexBad;
            const auto fourth=rig.Capture(rig.seed,policy);
            Check(fourth.players[4].bones[0].z==90.&&rig.reader.bufferChoice.indexBad==bad+perCapture+1,"Buffer: an index other than 0/1 must draw the main buffer");
            // Main buffer emptied while the index names the other one: drawn
            // from the other one, not held.
            rig.memory.Put(index,std::int32_t{0});
            rig.memory.Put(at,Array{good.data,0,good.capacity});
            const auto fifth=rig.Capture(rig.seed,policy);
            Check(fifth.players[4].bones[0].z==102.&&fifth.players[4].poseNote==PoseNote::Built,"Buffer: an emptied main buffer must not hold the pose when the index names the other");
            rig.memory.Put(at,good);
            rig.memory.Put(who.mesh+Offsets::ComponentTransformsBuffer0,Array{0,0,0});
            rig.memory.Put(index,std::int32_t{1});
            rig.Capture(rig.seed,policy);
        }
        // Emptied header on another array: not the cached one, not posed.
        rig.memory.Put(at,Array{good.data+0x10000,0,good.capacity});
        rig.reader.poseFailures={};rig.reader.badHeaders={};
        const auto elsewhere=rig.Capture(rig.seed,policy);
        Check(!elsewhere.players[4].hasBones&&rig.reader.poseFailures.headerInvalid==1,"BadHeader: an emptied header on another array must not pose");
        Check(rig.reader.poseFailures.byDistance[0]+rig.reader.poseFailures.byDistance[1]+rig.reader.poseFailures.byDistance[2]==rig.reader.poseFailures.Total(),"BadHeader: every skipped skeleton must be counted in one distance band");
        rig.memory.Put(at,good);
        rig.Capture(rig.seed,policy);
        // Without a cache entry it is still counted (no cache to keep).
        MotionRig cold(12,base);cold.memory.Put(cold.seed.players[4].mesh+cold.seed.players[4].motion->poseOffset,Array{0,0,0});
        cold.Capture(cold.seed,policy);
        Check(cold.reader.badHeaders.noCache==1&&cold.reader.badHeaders.withCache==0,"BadHeader: an implausible header without a cache entry must count as no-cache");
    }
    // Game clock: read in the same single batch and carried on the frame
    // (game-frame step diagnostics); 0 when unreadable or implausible.
    {
        MotionRig rig(12,base);
        Check(rig.Capture(rig.seed,policy).gameTime==0,"unreadable game clock must give gameTime 0");
        rig.memory.Put(rig.seed.world+Offsets::WorldClock,123.25);
        const auto timed=rig.Capture(rig.seed,policy);
        Check(rig.Queued(rig.seed.world+Offsets::WorldClock)&&timed.valid&&timed.gameTime==123.25,"game clock not read in the capture batch");
        rig.memory.Put(rig.seed.world+Offsets::WorldClock,std::numeric_limits<double>::quiet_NaN());
        Check(rig.Capture(rig.seed,policy).gameTime==0,"implausible game clock accepted");
    }
    // Identity change: a rejected pawn loses its pose cache, so it is unposed
    // again for one capture after the old identity comes back.
    {
        MotionRig rig(12,base);
        rig.Capture(rig.seed,policy);
        Check(posed(rig.Capture(rig.seed,policy))==12,"warm pose cache must pose everyone");
        const auto& target=rig.seed.players[6];
        rig.memory.Put(target.pawn+Offsets::ActorRootComponent,target.motion->root+0x100);
        const auto rejected=rig.Capture(rig.seed,policy);
        Check(rejected.identityRejects==1&&rejected.players.size()==11&&!find(rejected,target.pawn),"identity change must reject the player");
        rig.memory.Put(target.pawn+Offsets::ActorRootComponent,target.motion->root);
        const auto restored=rig.Capture(rig.seed,policy);
        Check(restored.players.size()==12&&!restored.players[6].hasBones&&posed(restored)==11,"identity change must drop that player's pose cache");
        Check(posed(rig.Capture(rig.seed,policy))==12,"restored identity must re-pose on the next capture");
    }
    // Seed mesh change: the cache entry for the old mesh is not used; one
    // unposed capture, then bones from the new mesh's pose.
    {
        MotionRig rig(12,base);
        rig.Capture(rig.seed,policy);
        Check(posed(rig.Capture(rig.seed,policy))==12,"warm pose cache must pose everyone");
        Frame remeshed=rig.seed;auto& p=remeshed.players[2];
        p.mesh=p.pawn+0xC000;rig.memory.Put(p.pawn+Offsets::MoverMesh,p.mesh);
        const Array array{p.pawn+0x8000,22,22};rig.memory.Put(p.mesh+p.motion->poseOffset,array);
        Transform component;component.translation=p.position;rig.memory.Put(p.mesh+p.motion->componentTransform,component);
        const auto first=rig.Capture(remeshed,policy);
        Check(first.identityRejects==0&&posed(first)==11&&!first.players[2].hasBones,"mesh change must not reuse the old mesh's pose cache");
        Check(rig.Queued(p.mesh+p.motion->poseOffset)&&!rig.Queued(array.data),"mesh change must re-read the header without cached transforms");
        Check(posed(rig.Capture(remeshed,policy))==12,"mesh change must re-pose on the next capture");
    }
    // Bone map change for the same mesh and array: the cached index set no
    // longer covers the selected bones, so the entry is rebuilt.
    {
        MotionRig rig(12,base);
        Frame before=rig.seed;
        auto narrow=std::make_shared<MotionSource>(*before.players[3].motion);narrow->selected[21]=5;before.players[3].motion=narrow;
        rig.Capture(before,policy);
        const auto warm=rig.Capture(before,policy);
        Check(posed(warm)==12&&warm.players[3].bones[21].z==warm.players[3].bones[5].z,"narrow bone map must pose from its own indices");
        Frame after=rig.seed; // discovery resolved slot 21 to bone 21 (not cached)
        const auto changed=rig.Capture(after,policy);
        Check(posed(changed)==11&&!changed.players[3].hasBones,"bone map change must invalidate the cached indices for one capture");
        const auto rebuilt=rig.Capture(after,policy);
        Check(posed(rebuilt)==12&&rebuilt.players[3].boneValid[21]&&rebuilt.players[3].bones[21].z==90.-21*5.,"bone map change must pose with the new indices");
    }
    // Fresh eligibility: a player the seed places out of bone range, but whom
    // this reader saw come back into range, is posed within two captures.
    {
        MotionRig rig(12,base);
        auto nearPolicy=policy;nearPolicy.boneDistance=20;
        rig.Capture(rig.seed,nearPolicy);
        Check(posed(rig.Capture(rig.seed,nearPolicy))==12,"warm pose cache must pose everyone");
        auto& target=rig.seed.players[7];
        const Vector near=target.position,far=near+Vector{5000,0,0};
        rig.memory.Put(target.motion->root+Offsets::SceneRelativeLocation,far);
        Check(!rig.Capture(rig.seed,nearPolicy).players[7].hasBones,"out-of-range player must not be posed");
        Frame stale=rig.seed;stale.players[7].position=far; // discovery saw it far away
        rig.Capture(stale,nearPolicy);
        Check(!rig.Queued(target.mesh+target.motion->poseOffset),"player last seen out of range must not queue a pose");
        rig.memory.Put(target.motion->root+Offsets::SceneRelativeLocation,near);
        const auto seen=rig.Capture(stale,nearPolicy);
        const auto served=rig.Capture(stale,nearPolicy);
        Check(seen.players[7].hasBones||served.players[7].hasBones,"player back in range must be posed within two captures despite a stale seed");
    }
    // Fresh eligibility: a player the seed records as dead who has revived is
    // posed within two captures of the revive being observed.
    {
        MotionRig rig(12,base);
        Frame alive=rig.seed;alive.lifeTags={11,22,33};
        auto& target=alive.players[8];target.lifeAddress=target.pawn+0x9000;target.lifeId=11;target.lifeKind=0;
        rig.memory.Put(target.lifeAddress,std::uint32_t{11});
        rig.Capture(alive,policy);
        Check(posed(rig.Capture(alive,policy))==12,"warm pose cache must pose everyone");
        rig.memory.Put(target.lifeAddress,std::uint32_t{33});
        Check(find(rig.Capture(alive,policy),target.pawn)->dead,"dead tag must kill the player");
        Frame dead=alive;auto& corpse=dead.players[8];corpse.dead=true;corpse.lifeKind=2;corpse.lifeId=33; // discovery saw the death
        Check(!find(rig.Capture(dead,policy),target.pawn)->hasBones,"dead player must not be posed");
        rig.memory.Put(target.lifeAddress,std::uint32_t{11});
        const auto revived=rig.Capture(dead,policy);
        Check(!find(revived,target.pawn)->dead,"revive must be observed");
        const auto served=rig.Capture(dead,policy);
        Check(find(revived,target.pawn)->hasBones||find(served,target.pawn)->hasBones,"revived player must be posed within two captures despite a dead seed");
    }
    // Byte cap: 1 MB holds ~470 warm poses (~2.2 KB each), so 130 (and a
    // 5-6 KB local-space roster of ~150) fit; 500 exceed it. The capture counts
    // one hit and the rotation serves the dropped players next.
    {
        MotionRig rig(130,base);
        rig.Capture(rig.seed,policy);
        Check(posed(rig.Capture(rig.seed,policy))==130&&rig.reader.poseBudgetHits==0,"130 warm poses must fit the byte cap");
        Check(MotionReader::PoseByteCap>=150*6*1024,"byte cap must fit ~150 local-space poses");
    }
    {
        constexpr int many=500;
        MotionRig rig(many,base);
        rig.Capture(rig.seed,policy);
        Check(rig.reader.poseBudgetHits==0,"pose headers alone must fit the byte cap");
        const auto capped=rig.Capture(rig.seed,policy);
        Check(rig.reader.poseBudgetHits==1&&posed(capped)>0&&posed(capped)<many,"byte cap must drop some poses and count one hit");
        const auto next=rig.Capture(rig.seed,policy);
        for(std::size_t i=0;i<many;++i)Check(capped.players[i].hasBones||next.players[i].hasBones,"pose rotation must serve players dropped by the byte cap");
    }
    // Radar-only tiering: players nothing draws in detail are read on every
    // 3rd capture, staggered; skipped ones are unread (kept), not removed, and
    // none of their fields are queued. Never-seen players and drawn players
    // are read every capture.
    {
        MotionRig rig(12,base);rig.reader.radarOnlyTiering=true;
        DrawPolicy radarOnly=CompatibilityPolicy(false);radarOnly.healthBars=false;
        const auto first=rig.Capture(rig.seed,radarOnly);
        Check(first.valid&&first.players.size()==12&&first.unreadPlayers.empty(),"never-seen radar-only players must all be read on their first capture");
        std::map<std::uint64_t,int> reads;
        for(int c=0;c<6;++c){
            const auto f=rig.Capture(rig.seed,radarOnly);
            Check(f.valid&&f.players.size()+f.unreadPlayers.size()==12,"a skipped radar-only player must be listed as unread, not removed");
            Check(!f.players.empty()&&!f.unreadPlayers.empty(),"radar-only reads must be staggered across captures");
            for(const auto& p:f.players)++reads[p.pawn];
            for(const auto& p:f.unreadPlayers)Check(!rig.Queued(p.pawn+Offsets::UObjectClass)&&!rig.Queued(p.motion->root+(p.motion->rootTransform>=0?p.motion->rootTransform:Offsets::SceneRelativeLocation)),"a skipped radar-only player was still read");
        }
        for(const auto& p:rig.seed.players)Check(reads[p.pawn]==2,"each radar-only player must be read on every 3rd capture");
        Check(rig.reader.radarOnlyRead>0&&rig.reader.radarOnlySkipped>0,"radar-only counters not kept");
        const auto drawn=CompatibilityPolicy(true);
        for(int c=0;c<3;++c){const auto f=rig.Capture(rig.seed,drawn);Check(f.valid&&f.players.size()==12&&f.unreadPlayers.empty(),"drawn players must be read every capture");}
    }
    // Players the ESP draws (boxes) are never tiered, even with skeleton and
    // health bars off.
    {
        MotionRig rig(12,base);rig.reader.radarOnlyTiering=true;
        DrawPolicy boxes=CompatibilityPolicy(false);boxes.healthBars=false;boxes.espDrawn=true;
        for(int c=0;c<4;++c){const auto f=rig.Capture(rig.seed,boxes);Check(f.valid&&f.players.size()==12&&f.unreadPlayers.empty(),"ESP-drawn players must be read every capture");}
    }
    // Light radar-only reads: a tiered read queues only the position and the
    // root component's owner pointer (same component, so no pawn page); every
    // LightFullEvery-th tiered read is a full identity and life check.
    {
        MotionRig rig(12,base);rig.reader.radarOnlyTiering=true;
        DrawPolicy radarOnly=CompatibilityPolicy(false);radarOnly.healthBars=false;
        rig.Capture(rig.seed,radarOnly);
        std::map<std::uint64_t,int> full,light;
        for(int c=0;c<9;++c){
            const auto f=rig.Capture(rig.seed,radarOnly);
            Check(f.valid,"light capture failed");
            for(const auto& p:f.players){
                if(rig.Queued(p.pawn+Offsets::UObjectClass)){Check(rig.Queued(p.pawn+Offsets::ActorRootComponent),"full read: root pointer missing");++full[p.pawn];continue;}
                ++light[p.pawn];
                Check(rig.Queued(p.motion->root+Offsets::ComponentOwner)&&!rig.Queued(p.pawn+Offsets::ActorRootComponent),"light reads check the component's owner, not the pawn's root pointer");
                Check(!rig.Queued(p.state+Offsets::PlayerStatePawn)&&!rig.Queued(p.pawn+Offsets::BleedoutState)&&!rig.Queued(p.pawn+Offsets::MoverMesh),"light reads queue 2 fields: identity field queued");
            }
        }
        for(const auto& p:rig.seed.players)Check(full[p.pawn]==1&&light[p.pawn]==2,"light reads queue 2 fields: each player needs 1 full and 2 light reads in 9 captures");
        Check(rig.reader.radarOnlyLight>0&&rig.reader.radarOnlyFull>0,"light/full counters not kept");
    }
    {
        MotionRig rig(6,base);rig.reader.radarOnlyTiering=true;
        DrawPolicy radarOnly=CompatibilityPolicy(false);radarOnly.healthBars=false;
        rig.Capture(rig.seed,radarOnly);
        const auto& target=rig.seed.players[2];
        auto rejectedWithin=[&](int captures){
            for(int c=0;c<captures;++c){
                const auto f=rig.Capture(rig.seed,radarOnly);
                const bool listed=std::any_of(f.players.begin(),f.players.end(),[&](const Player& p){return p.pawn==target.pawn;})||
                    std::any_of(f.unreadPlayers.begin(),f.unreadPlayers.end(),[&](const Player& p){return p.pawn==target.pawn;});
                if(!listed){Check(f.identityRejects>=1,"light read rejection: no identity reject counted");return true;}
            }
            return false;
        };
        // The component no longer belongs to this pawn: the first tiered
        // (light) read rejects it.
        rig.memory.Put(target.motion->root+Offsets::ComponentOwner,std::uint64_t{0x7A000000});
        Check(rejectedWithin(3),"light read catches a changed component owner: player still listed");
        // The pawn's root pointer changed but the old component still names it:
        // the next full read rejects it.
        MotionRig other(6,base);other.reader.radarOnlyTiering=true;
        other.Capture(other.seed,radarOnly);
        const auto& moved=other.seed.players[2];
        other.memory.Put(moved.pawn+Offsets::ActorRootComponent,std::uint64_t{0x7A000000});
        bool caught=false;
        for(int c=0;c<9&&!caught;++c){
            const auto f=other.Capture(other.seed,radarOnly);
            caught=std::none_of(f.players.begin(),f.players.end(),[&](const Player& p){return p.pawn==moved.pawn;})&&
                std::none_of(f.unreadPlayers.begin(),f.unreadPlayers.end(),[&](const Player& p){return p.pawn==moved.pawn;});
        }
        Check(caught,"full read catches a changed pawn root within 9 captures");
    }
    {
        MotionRig rig(6,base);rig.reader.radarOnlyTiering=true;
        DrawPolicy radarOnly=CompatibilityPolicy(false);radarOnly.healthBars=false;
        constexpr std::uint32_t alive=0x111,downed=0x222;
        rig.seed.lifeTags={alive,downed};
        auto& target=rig.seed.players[3];target.lifeAddress=target.state+0x900;target.lifeId=downed;target.lifeKind=-1;
        rig.memory.Put(target.lifeAddress,downed);
        const auto first=rig.Capture(rig.seed,radarOnly);
        const auto found=[&](const Frame& f)->const Player*{for(const auto& p:f.players)if(p.pawn==target.pawn)return &p;return nullptr;};
        Check(found(first)&&found(first)->downed,"life fixture: full read must mark the player downed");
        rig.memory.Put(target.lifeAddress,alive);
        bool sawLight=false;
        for(int c=0;c<9;++c){
            const auto f=rig.Capture(rig.seed,radarOnly);
            const auto* p=found(f);if(!p)continue;
            if(rig.Queued(target.pawn+Offsets::UObjectClass))break; // the next full read may revive it
            sawLight=true;Check(p->downed,"light read keeps life: downed state lost on a light read");
        }
        Check(sawLight,"light read keeps life: no light read observed");
    }
    // Reference-pose rejection (downed snap-back, live 2026-12-09): a pose
    // array still holding the skeleton's bind pose is not animated and must
    // not be drawn; a real pose next to it still is.
    {
        Check(!IsReferencePose({},{},MotionSource{}),"no reference: never a reference pose");
        MotionSource ref;ref.hasReference=true;
        std::array<Vector,22> pose{};std::array<bool,22> valid{};
        for(int slot=0;slot<22;++slot){ref.reference[slot]={1,2,90.-slot*5.};pose[slot]=ref.reference[slot];valid[slot]=true;}
        Check(IsReferencePose(pose,valid,ref),"exact bind pose must be recognized");
        auto moved=pose;moved[13].x+=5;
        Check(!IsReferencePose(moved,valid,ref),"one hand 5 cm off the bind pose is animation");
        auto few=valid;few[8]=few[13]=few[16]=false;
        Check(!IsReferencePose(pose,few,ref),"fewer than four compared slots must not reject a pose");

        MotionRig rig(4,base);
        auto& target=rig.seed.players[2];
        auto source=std::make_shared<MotionSource>(*target.motion);
        source->hasReference=true;
        for(int j=0;j<22;++j)source->reference[j]={0,0,90.-j*5.}; // the scene's pose is this bind pose
        target.motion=source;
        // The target is downed: the reference pose is a standing skeleton,
        // wrong for a downed player. An alive player in the reference pose
        // (the game does not animate it) is drawn standing.
        constexpr std::uint32_t aliveTag=0x111,downedTag=0x222;
        rig.seed.lifeTags={aliveTag,downedTag};
        target.lifeAddress=target.state+0x900;target.lifeId=downedTag;target.lifeKind=-1;
        rig.memory.Put(target.lifeAddress,downedTag);
        auto& standing=rig.seed.players[0];
        auto still=std::make_shared<MotionSource>(*standing.motion);
        still->hasReference=true;
        for(int j=0;j<22;++j)still->reference[j]={0,0,90.-j*5.};
        standing.motion=still;
        auto& animated=rig.seed.players[1];
        auto other=std::make_shared<MotionSource>(*animated.motion);
        other->hasReference=true;
        for(int j=0;j<22;++j)other->reference[j]={0,3,90.-j*5.}; // 3 cm off everywhere: animated
        animated.motion=other;
        auto policy=CompatibilityPolicy(true);policy.showDowned=true;
        rig.Capture(rig.seed,policy); // warms the pose cache
        rig.reader.poseFailures={};
        const auto f=rig.Capture(rig.seed,policy);
        const auto find=[&](std::uint64_t pawn)->const Player*{for(const auto& p:f.players)if(p.pawn==pawn)return &p;return nullptr;};
        Check(find(target.pawn)&&find(target.pawn)->downed&&!find(target.pawn)->hasBones,"downed bind-pose skeleton must not be drawn");
        Check(find(standing.pawn)&&find(standing.pawn)->hasBones,"alive bind-pose skeleton must be drawn (standing)");
        Check(find(animated.pawn)&&find(animated.pawn)->hasBones,"animated skeleton next to the bind pose must still be drawn");
        Check(rig.reader.poseFailures.reference==1&&rig.reader.poseFailures.referenceDowned==1,"reference-pose rejection must be counted");
        // Seen animated, then the game stops animating the downed player: the
        // last real pose is drawn, not the reference pose and not nothing.
        {
            auto put=[&](double dz){for(int j=0;j<22;++j){Transform bone;bone.translation={0,0,90.-j*5.+dz};rig.memory.Put(target.pawn+0x8000+j*sizeof(Transform),bone);}};
            put(20);
            const auto lying=rig.Capture(rig.seed,policy);
            const Player* a=nullptr;for(const auto& p:lying.players)if(p.pawn==target.pawn)a=&p;
            Check(a&&a->hasBones&&a->bones[0].z==110.,"animated downed pose must be drawn");
            put(0);rig.reader.poseFailures={};
            const auto frozen=rig.Capture(rig.seed,policy);
            const Player* b=nullptr;for(const auto& p:frozen.players)if(p.pawn==target.pawn)b=&p;
            Check(b&&b->hasBones&&b->bones[0].z==110.&&b->poseNote==PoseNote::ReferenceHeld&&rig.reader.poseFailures.referenceHeld==1,"downed reference pose after a real one must draw the last real pose");
        }
    }
    // Off-screen culling: a player outside the previous read's camera view
    // (with margin) gets no pose and no health-bar read; position is still
    // read. The pose cache survives, so a player back in view is posed in
    // that same capture. Players within 5 m are always posed.
    {
        MotionRig rig(12,base);
        auto setYaw=[&](float yaw){
            std::array<std::uint8_t,0x60> camera{};float fov=90;double rotation[3]={0,yaw,0};
            std::memcpy(camera.data()+0x28,rotation,24);std::memcpy(camera.data()+0x40,&fov,sizeof(fov));
            rig.memory.Put(rig.seed.cameraManager+rig.seed.cameraOffset,camera);
        };
        rig.Capture(rig.seed,policy);
        Check(posed(rig.Capture(rig.seed,policy))==12,"OffscreenCulling: warm pose cache must pose everyone in view");
        setYaw(180);
        Check(posed(rig.Capture(rig.seed,policy))==12,"OffscreenCulling: culling must use the previous read's camera");
        const auto behind=rig.Capture(rig.seed,policy);
        Check(behind.valid&&behind.players.size()==12&&posed(behind)==0,"OffscreenCulling: players behind the camera were posed");
        Check(std::none_of(behind.players.begin(),behind.players.end(),[](const Player& p){return p.poseWanted;}),"PoseWanted: an off-screen player must not be pose-wanted");
        for(const auto& p:rig.seed.players){
            Check(!rig.Queued(p.mesh+p.motion->poseOffset)&&!rig.Queued(p.pawn+Offsets::PawnHealthCurrent),"OffscreenCulling: pose or health queued for an off-screen player");
            Check(rig.Queued(p.motion->root+Offsets::SceneRelativeLocation),"OffscreenCulling: off-screen player's position not read");
        }
        Check(rig.reader.posesCulled>0,"OffscreenCulling: culled poses not counted");
        setYaw(0);
        rig.Capture(rig.seed,policy);
        Check(posed(rig.Capture(rig.seed,policy))==12,"OffscreenCulling: player back in view not posed in that capture");
        // A player 1 m behind the camera is still posed.
        const auto& close=rig.seed.players[5];
        rig.memory.Put(close.motion->root+Offsets::SceneRelativeLocation,Vector{-100,0,0});
        Transform component;component.translation={-100,0,0};rig.memory.Put(close.mesh+close.motion->componentTransform,component);
        rig.Capture(rig.seed,policy);
        Check(find(rig.Capture(rig.seed,policy),close.pawn)->hasBones,"OffscreenCulling: a player within 5 m must always be posed");
    }
    // Lighter checks for drawn players: two of every three reads check only
    // the root-component pointer (no class, mesh or PlayerState->pawn); life
    // tag, bleedout, health and pose are read every capture.
    {
        MotionRig rig(12,base);rig.reader.drawnLightChecks=true;
        Frame tagged=rig.seed;tagged.lifeTags={0x111};
        for(auto& p:tagged.players){p.lifeAddress=p.state+0x900;p.lifeId=0x111;rig.memory.Put(p.lifeAddress,std::uint32_t{0x111});}
        rig.Capture(tagged,policy);
        std::map<std::uint64_t,int> full,light;
        for(int c=0;c<9;++c){
            const auto f=rig.Capture(tagged,policy);
            Check(f.valid&&f.players.size()==12&&posed(f)==12,"DrawnLightChecks: drawn players must be read and posed every capture");
            for(const auto& p:tagged.players){
                Check(rig.Queued(p.pawn+Offsets::ActorRootComponent)&&rig.Queued(p.lifeAddress)&&rig.Queued(p.pawn+Offsets::BleedoutState)&&rig.Queued(p.pawn+Offsets::PawnHealthCurrent),"DrawnLightChecks: root, life tag, bleedout or health missing");
                const bool isFull=rig.Queued(p.pawn+Offsets::UObjectClass);
                Check(isFull==rig.Queued(p.state+Offsets::PlayerStatePawn)&&isFull==rig.Queued(p.pawn+Offsets::MoverMesh),"DrawnLightChecks: partial identity check");
                ++(isFull?full:light)[p.pawn];
            }
        }
        for(const auto& p:tagged.players)Check(full[p.pawn]==3&&light[p.pawn]==6,"DrawnLightChecks: each drawn player needs 3 full and 6 light checks in 9 captures");
        Check(rig.reader.drawnLight>0&&rig.reader.drawnFull>0,"DrawnLightChecks: counters not kept");
        // A changed root is caught on any read; a changed class within 3.
        const auto& moved=tagged.players[4];
        rig.memory.Put(moved.pawn+Offsets::ActorRootComponent,std::uint64_t{0x7A000000});
        const auto rejected=rig.Capture(tagged,policy);
        Check(!find(rejected,moved.pawn)&&rejected.identityRejects==1,"DrawnLightChecks: changed root not rejected on a light read");
        rig.memory.Put(moved.pawn+Offsets::ActorRootComponent,moved.motion->root);
        const auto& retyped=tagged.players[7];
        rig.memory.Put(retyped.pawn+Offsets::UObjectClass,std::uint64_t{0x61000000});
        bool caught=false;
        for(int c=0;c<3&&!caught;++c)caught=!find(rig.Capture(tagged,policy),retyped.pawn);
        Check(caught,"DrawnLightChecks: changed class not caught within 3 captures");
    }
    // Pages touched per capture, by kind: 12 warm posed players each touch
    // their mesh page and bone-array page (24 pose pages), and 12 + local
    // root pages for position.
    {
        MotionRig rig(12,base);
        rig.Capture(rig.seed,policy);
        rig.reader.pages={};rig.reader.pageCaptures=0;
        rig.Capture(rig.seed,policy);
        using K=MotionReader::PageKind;
        Check(rig.reader.pageCaptures==1,"PagesByKind: capture not counted");
        Check(rig.reader.pages[K::Pose]==24&&rig.reader.pages[K::Position]==13,"PagesByKind: pose or position pages wrong");
        Check(rig.reader.pages[K::Identity]>0&&rig.reader.pages[K::Health]>0&&rig.reader.pages[K::Base]>0,"PagesByKind: kind missing");
        Check(rig.reader.pages[K::Total]<=rig.reader.pages[K::Base]+rig.reader.pages[K::Identity]+rig.reader.pages[K::Position]+rig.reader.pages[K::Health]+rig.reader.pages[K::Pose]&&rig.reader.pages[K::Total]>=rig.reader.pages[K::Pose],"PagesByKind: total is not the union");
    }
    std::cout<<"PASS: single-scatter captures ("<<compared<<" match baseline incl. partial failures, disabled bones and world resets; "<<rosterCompared
        <<" exact + rest bone-less across roster changes; no read outside the batch; header, identity, mesh and bone-map changes revalidate the pose cache; eligibility follows fresh position and life)\n";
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
    MotionReader reader(base,[&](auto a,auto p,auto n){return memory.Read(a,p,n);},[&](const auto& ranges){memory.batches.push_back(ranges);});reader.radarOnlyTiering=false;reader.drawnLightChecks=false;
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
