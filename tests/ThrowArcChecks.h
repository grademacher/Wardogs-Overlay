#pragma once
// Throw arc: integration against map tiles, fuse, ground fallback, degenerate aims.
#include "../src/overlay/ThrowArc.h"
#include "../src/overlay/ThrowArcScene.h"
#include "../src/overlay/ThrowRecorder.h"
#include <chrono>
#include <cstring>
#include <map>
#include <string>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace OptimizationTests::ThrowArcTests {
using namespace Wardogs;using namespace Wardogs::ThrowArc;using Wardogs::MapTiles::Tile;using Wardogs::MapTiles::TileSet;using Wardogs::MapTiles::Span;
inline void Expect(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}

constexpr double G=980,V=1000;
inline Camera Cam(double pitch=45,double yaw=0,Vector at={0,3200,200}){Camera c;c.location=at;c.rotation={pitch,yaw,0};c.fov=90;return c;}
inline ArcParams Plain(){ArcParams p;p.speed=V;p.pitchOffsetDeg=0;p.gravity=G;p.drag=0;p.originCam={0,0,0};return p;}
inline std::shared_ptr<Tile> FlatTile(int tx,int ty,double z=0,bool fine=false){
    auto t=std::make_shared<Tile>();t->tx=tx;t->ty=ty;t->baseZ=0;t->terrain.fill(std::uint16_t(z/MapTiles::HeightUnitCm));
    if(fine)t->fineIndex.assign(std::size_t(MapTiles::FineN)*MapTiles::FineN,0);
    return t;}
// Columns x in [x0,x1) cm, y in [100,3400) cm (the camera sits at y=3200).
inline void Fill(Tile& t,double x0,double x1,std::initializer_list<Span> s){
    for(int cy=int(100/MapTiles::FineCm);cy<int(3400/MapTiles::FineCm);cy++)for(int cx=int(x0/MapTiles::FineCm);cx<int(x1/MapTiles::FineCm);cx++){
        t.fineIndex[std::size_t(cy)*MapTiles::FineN+cx]=(std::uint32_t(s.size())<<24)|std::uint32_t(t.spans.size()+1);
        for(auto v:s)t.spans.push_back(v);}}
inline double Closed(double h){const double s=std::sqrt(.5)*V;return (s/G)*(s+std::sqrt(s*s+2*G*h));} // landing x for 45 deg from height h

inline void ArcFlatGround(){
    TileSet ts;ts.Add(FlatTile(0,0));
    const auto a=ComputeArc(Cam(),Plain(),ts,-1e9,-1);
    Expect(a.how==ArcEnd::Hit,"flat ground should end with Hit");
    const double want=Closed(200);
    Expect(std::fabs(a.end.x-want)<want*.01,"landing distance off by more than 1%");
    Expect(std::fabs(a.end.z)<5,"landing height not at the ground");
}
inline void ArcHitsWall(){
    auto t=FlatTile(0,0,0,true);Fill(*t,1000,1100,{{0,250}});TileSet ts;ts.Add(t);
    const auto a=ComputeArc(Cam(),Plain(),ts,-1e9,-1);
    Expect(a.how==ArcEnd::Hit,"wall should be a Hit");
    Expect(std::fabs(a.end.x-1000)<=2.5,"end not at the wall face");
}
inline void ArcThroughWindow(){
    auto t=FlatTile(0,0,0,true);Fill(*t,1000,1025,{{0,75},{150,250}}); // open between 150 and 300 cm; arc is at about 220 cm
    TileSet ts;ts.Add(t);
    const auto a=ComputeArc(Cam(),Plain(),ts,-1e9,-1);
    Expect(a.how==ArcEnd::Hit&&a.end.x>1025,"arc should pass the window and land beyond");
}
inline void ArcLandsOnRoof(){
    auto t=FlatTile(0,0,0,true);Fill(*t,500,1500,{{125,150}}); // roof 250..300 cm
    TileSet ts;ts.Add(t);
    const auto a=ComputeArc(Cam(),Plain(),ts,-1e9,-1);
    Expect(a.how==ArcEnd::Hit&&std::fabs(a.end.z-300)<=3,"end should be on the roof top");
    Expect(a.end.x>500&&a.end.x<1500,"landing not over the roof");
}
inline void ArcFuseEndsInAir(){
    TileSet ts;ts.Add(FlatTile(0,0));
    const auto a=ComputeArc(Cam(),Plain(),ts,-1e9,.5f);
    Expect(a.how==ArcEnd::Fuse,"fuse should end the arc");
    const double s=std::sqrt(.5)*V,t=.5;
    Expect(std::fabs(a.end.x-s*t)<2&&std::fabs(a.end.z-(200+s*t-.5*G*t*t))<2&&std::fabs(a.end.y-3200)<1e-6,"fuse end not at the 0.5 s position");
    Expect(a.points.size()>=2&&a.points.size()<=65,"point count");
}
inline void ArcFallsBackOnMissingTile(){
    TileSet ts;
    const auto a=ComputeArc(Cam(),Plain(),ts,0,-1);
    Expect(a.how==ArcEnd::Fallback,"missing tiles should fall back");
    const double want=Closed(200);
    Expect(std::fabs(a.end.x-want)<want*.01&&std::fabs(a.end.z)<1e-6,"fallback landing wrong");
    // a loaded tile after a missing one resumes normal testing: tile 1 is a 600 cm plateau
    TileSet two;two.Add(FlatTile(1,0,600));
    auto c=Cam(0,0,{6000,3200,1000});
    const auto b=ComputeArc(c,Plain(),two,-1e9,-1);
    Expect(b.how==ArcEnd::Hit&&b.end.x>=6400,"should hit the loaded tile after a missing one");
}
inline void ArcVerticalAndNoHit(){
    TileSet ts;const double nan=std::numeric_limits<double>::quiet_NaN();
    for(double pitch:{89.,-89.,90.,-90.}){
        const auto a=ComputeArc(Cam(pitch),Plain(),ts,-1e9,-1);
        Expect(a.how==ArcEnd::TimeLimit,"no data should reach the time limit");
        Expect(a.points.size()<=65&&!a.points.empty(),"point count");
        for(auto p:a.points)Expect(p.Valid(),"non-finite point");
        Expect(a.end.Valid()&&a.points.back().x==a.end.x&&a.points.back().z==a.end.z,"end point");
    }
    const auto d=ComputeArc(Cam(45,0,{0,0,100000}),Plain(),ts,-1e9,-1); // over a 1 km drop
    Expect(d.how==ArcEnd::TimeLimit&&d.points.size()<=65,"1 km drop");
    const auto n=ComputeArc(Cam(nan),Plain(),ts,nan,-1);
    Expect(n.points.size()<=65&&n.end.Valid(),"NaN camera must not produce points");
    const auto f=ComputeArc(Cam(),Plain(),ts,-1e9,-1,0);
    Expect(f.how==ArcEnd::TimeLimit&&f.points.size()<=65,"zero time limit");
}
inline void ArcDrag(){
    TileSet ts;ts.Add(FlatTile(0,0));auto p=Plain();p.drag=.0005;
    const auto a=ComputeArc(Cam(),p,ts,-1e9,-1),b=ComputeArc(Cam(),Plain(),ts,-1e9,-1);
    Expect(a.how==ArcEnd::Hit&&a.end.x<b.end.x*.95,"drag should shorten the throw");
}
// Frag throw parameters from the game's throw settings (ThrowTables.h): values at the curves' keys.
inline bool Near(double a,double b,double tol=.01){return std::fabs(a-b)<=tol;}
inline void ParamsForMatchesGameCurves(){
    auto o=ParamsFor(ThrowMode::Overhand,0);
    Expect(Near(o.speed,2200)&&Near(o.pitchOffsetDeg,5),"overhand at eye pitch 0: 2200 cm/s, 5 deg up");
    Expect(Near(o.gravity,1440)&&Near(o.damping,.02,1e-6)&&o.drag==0,"gravity 1440 (measured live), linear damping 0.02, no drag");
    Expect(o.originCam.x==40&&o.originCam.y==0&&o.originCam.z==0,"overhand leaves 40 cm ahead of the eye");
    Expect(Near(ParamsFor(ThrowMode::Overhand,45).speed,2750),"overhand at 45: 2750 cm/s");
    Expect(Near(ParamsFor(ThrowMode::Overhand,15).pitchOffsetDeg,12.5),"overhand at 15: thrown at 27.5");
    Expect(Near(ParamsFor(ThrowMode::Overhand,-90).pitchOffsetDeg,15),"overhand straight down: thrown at -75");
    Expect(Near(ParamsFor(ThrowMode::Overhand,90).pitchOffsetDeg,0),"overhand straight up: clamped to 90");
    const auto wrapped=ParamsFor(ThrowMode::Overhand,350),neg=ParamsFor(ThrowMode::Overhand,-10);
    Expect(Near(wrapped.speed,neg.speed)&&Near(wrapped.pitchOffsetDeg,neg.pitchOffsetDeg),"pitch 350 is -10");
    const auto none=ParamsFor(ThrowMode::None,20),over=ParamsFor(ThrowMode::Overhand,20);
    Expect(none.speed==over.speed&&none.pitchOffsetDeg==over.pitchOffsetDeg,"an unknown mode is overhand");
    auto u=ParamsFor(ThrowMode::Underhand,0);
    Expect(Near(u.speed,1400)&&Near(u.pitchOffsetDeg,7.5)&&u.originCam.x==40&&u.originCam.z==-10,"underhand at 0: 1400 cm/s, 7.5 deg, 10 cm low");
    Expect(Near(ParamsFor(ThrowMode::Underhand,-45).speed,1000)&&Near(ParamsFor(ThrowMode::Underhand,-90).speed,800),"underhand speed curve");
    const auto bad=ParamsFor(ThrowMode::Overhand,std::numeric_limits<double>::quiet_NaN(),{std::numeric_limits<double>::quiet_NaN(),0,0});
    Expect(std::isfinite(bad.speed)&&std::isfinite(bad.pitchOffsetDeg)&&bad.ownerVelocity.Valid(),"NaN input stays finite");
    // the launch point is the eye plus the spawn offset in eye axes
    TileSet ts;ts.Add(FlatTile(0,0));
    const auto a=ComputeArc(Cam(0,0),o,ts,-1e9,-1);
    Expect(!a.points.empty()&&Near(a.points.front().x,40,1e-6)&&Near(a.points.front().z,200,1e-6),"launch point 40 cm ahead");
}
inline void ArcInheritsPlayerVelocity(){
    TileSet ts;ts.Add(FlatTile(0,0));
    const auto still=ComputeArc(Cam(0,0),ParamsFor(ThrowMode::Overhand,0),ts,-1e9,-1);
    const auto moving=ComputeArc(Cam(0,0),ParamsFor(ThrowMode::Overhand,0,{440,0,0}),ts,-1e9,-1);
    Expect(still.how==ArcEnd::Hit&&moving.how==ArcEnd::Hit&&moving.end.x>still.end.x*1.1,"walking forward should carry the throw further");
}
inline void ArcDampingMatchesClosedForm(){
    TileSet ts;auto p=Plain();p.gravity=0;p.damping=.02;
    const auto a=ComputeArc(Cam(0,0),p,ts,-1e9,1.f);
    const double want=V*(1-std::exp(-.02))/.02;
    Expect(a.how==ArcEnd::Fuse&&Near(a.end.x,want,1),"damped flight distance at 1 s");
}
inline void OwnerVelocityFromPositions(){
    OwnerVelocity e;Vector v{};
    // 440 cm/s along x, moved every 2nd frame (the game updates slower than the overlay draws)
    for(int f=0;f<=30;f++){const double t=f/60.;const int step=f/2*2;v=e.Update({440.*step/60.,0,0},t);}
    Expect(Near(v.x,440,40)&&Near(v.y,0,1e-9),"steady walk should give about 440 cm/s");
    Expect(e.Update({440.*30/60.+5000,0,0},31/60.).Length()==0,"a teleport should start over at zero");
    OwnerVelocity f;f.Update({0,0,0},1);
    Expect(f.Update({100,0,0},1.05).Length()==0,"under 0.1 s of history gives no velocity");
    Expect(f.Update({200,0,0},1.6).Length()==0,"a gap should start over");
    Expect(f.Update({0,0,0},std::numeric_limits<double>::quiet_NaN()).Length()==0,"NaN time gives zero");
}
inline void SyntheticSceneEnds(){
    const auto set=Scene::Build();
    const auto why=Scene::SceneChecks(*set);
    if(!why.empty())throw std::runtime_error("self-test scene: "+why);
}
// A throw as the overlay sees it: aim at 60 Hz for 1 s (walking at `walk`),
// release at t=1, the grenade first seen `late` s later, then read every
// game tick (1/60 s) up to a tick late; one bounce on flat ground at z=0,
// then it rests. Returns what the recorder reports.
inline std::vector<ThrowReport> SimulateThrow(ThrowRecorder& rec,ThrowMode mode,double pitch,double late,Vector walk={},Vector seenOffset={},double burstAt=-1){
    TileSet ts;ts.Add(FlatTile(0,0));
    const Vector start{100,3200,200};const double tick=1/60.;
    auto camAt=[&](double t){return Cam(pitch,0,start+walk*t);};
    std::vector<ThrowReport> out;
    unsigned lcg=12345;auto jitter=[&]{lcg=lcg*1103515245u+12345u;return tick*double((lcg>>8)&0xFFFF)/65536.;};
    for(int f=0;f<60;f++){const double t=f*tick;rec.Aim(t+jitter(),camAt(t),walk,0);(void)rec.Observe(t,{},ts);}
    // Truth: the overlay's own flight model, then a bounce and a rest.
    Vector p,v;Launch(camAt(1),ParamsFor(mode,pitch,walk),p,v);
    const auto prm=ParamsFor(mode,pitch,walk);
    std::vector<Vector> ticks;bool bounced=false;
    for(int i=0;i<int(7/tick);i++){
        // A cooked grenade bursts: it stays frozen where it burst, then is removed.
        if(burstAt>0&&i*tick>=burstAt){if(i*tick>=burstAt+2)break;ticks.push_back(ticks.empty()?p:ticks.back());continue;}
        for(int k=0;k<8;k++){
            FlightStep(prm,p,v,tick/8);
            if(p.z<=0){if(!bounced){bounced=true;p.z=0;v={v.x*.4,v.y*.4,-v.z*.3};}else{p.z=0;v={};}}
        }
        ticks.push_back(p);
    }
    for(std::size_t i=0;i<ticks.size()&&out.empty();i++){
        const double t=1+(i+1)*tick;
        std::vector<ActiveProjectile> g;
        if(t>=1+late)g.push_back({0x77,ProjectileKind::Grenade,ticks[i]+seenOffset,"B_FragGrenade_C"});
        out=rec.Observe(t+jitter(),g,ts);
    }
    return out;
}
inline void RecorderMatchesOverhand(){
    ThrowRecorder rec;const auto r=SimulateThrow(rec,ThrowMode::Overhand,20,.25);
    if(r.size()!=1||!r[0].analysed){std::string m="overhand throw should be reported and analysed: "+std::to_string(r.size())+" reports";for(const auto& x:r)for(const auto& l:x.Lines())m+=" | "+l;throw std::runtime_error(m);}
    const auto& t=r[0];
    Expect(t.mode==ThrowMode::Overhand&&t.rmsOver<10&&t.rmsUnder>t.rmsOver*3,"overhand should fit overhand, clearly better than underhand");
    Expect(t.bounced&&t.missH<40&&std::fabs(t.missZ)<15,"drawn landing should match the first bounce");
    Expect(std::fabs(t.speed/t.speedPredicted-1)<.03&&std::fabs(t.pitch-t.pitchPredicted)<1.5,"fitted launch speed and pitch should match");
    Expect(t.startOff<15&&std::fabs(t.gravity-Tables::Gravity)<Tables::Gravity*.1,"start point and gravity should match");
    Expect(t.rested&&!t.burst&&t.Lines().size()>=5,"rest (not a burst) and log lines");
}
// A cooked grenade that bursts in the air is logged as a burst on its flight, not as a rest.
inline void RecorderReportsAirBurst(){
    ThrowRecorder rec;const auto r=SimulateThrow(rec,ThrowMode::Overhand,30,.05,{},{},1.2);
    if(r.size()!=1||!r[0].analysed)throw std::runtime_error("air burst: one analysed report expected, got "+std::to_string(r.size()));
    const auto& t=r[0];
    Expect(t.burst&&!t.bounced&&t.burstSpeed>RecorderDetail::BurstCmS,"a grenade frozen mid-flight should be reported as an air burst");
    Expect(t.burstOffPath>=0&&t.burstOffPath<40,"the burst point should lie on the overhand flight");
    bool line=false;for(const auto& l:t.Lines())line=line||l.find("burst in the air")!=std::string::npos;
    Expect(line,"the log should say the grenade burst in the air");
}
inline void RecorderMatchesUnderhandAndWalking(){
    ThrowRecorder a;const auto u=SimulateThrow(a,ThrowMode::Underhand,-20,.15);
    if(!(u.size()==1&&u[0].analysed&&u[0].mode==ThrowMode::Underhand&&u[0].missFittedH<40)){
        std::string m="underhand throw should fit underhand and its prediction: "+std::to_string(u.size())+" reports";for(const auto& x:u)for(const auto& l:x.Lines())m+=" | "+l;throw std::runtime_error(m);}
    ThrowRecorder b;const auto w=SimulateThrow(b,ThrowMode::Overhand,10,.2,{440,0,0});
    Expect(w.size()==1&&w[0].analysed&&w[0].rmsOver<10&&w[0].missH<40,"walking throw should fit with the inherited velocity");
}
inline void RecorderIgnoresOtherGrenades(){
    ThrowRecorder rec;const auto r=SimulateThrow(rec,ThrowMode::Overhand,20,.2,{},{3000,0,0}); // first seen 30 m off
    Expect(r.empty()&&rec.Count()==0,"a grenade far from your throw should not be followed");
    ThrowRecorder stale;TileSet ts;stale.Aim(0,Cam(),{},0);
    Expect(stale.Observe(2,{{0x5,ProjectileKind::Grenade,{150,3200,200},nullptr}},ts).empty()&&stale.Observe(10,{},ts).empty()&&stale.Count()==0,"a grenade long after the last aim should not be followed");
}
inline void SurfaceUnderFeet(){
    auto t=FlatTile(0,0,0,true);Fill(*t,1000,1100,{{145,150}}); // a floor 290..300 cm over the columns x 1000-1100
    TileSet ts;ts.Add(t);double z=0;
    Expect(SurfaceBelow(ts,{500,3200,0},z)&&std::fabs(z)<=2,"ground under the feet");
    Expect(SurfaceBelow(ts,{1050,3200,300},z)&&std::fabs(z-300)<=2,"upper floor under the feet");
    Expect(!SurfaceBelow(ts,{-500,3200,0},z),"no data: no surface");
}
inline void ArcBenchmark(){
    TileSet ts;for(int i=0;i<3;i++)for(int j=0;j<3;j++)ts.Add(FlatTile(i,j,0,true));
    double sink=0;const int N=10000;
    const auto t0=std::chrono::steady_clock::now();
    for(int i=0;i<N;i++){const auto a=ComputeArc(Cam(30+(i%30),i%360,{9600,9600,200}),Plain(),ts,0,3.f);sink+=a.end.x+double(a.points.size());}
    const double mean=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t0).count()/N;
    std::cout<<"ThrowArc benchmark: mean "<<mean<<" us per arc (checksum "<<sink<<")\n";
    Expect(mean<50,"arc mean above 50 us");
}
// Grenade in hand from the 60 ms held-item poll: decoded once per id, hidden on any failed read.
inline void HeldGrenadePollDecodesOnChange(){
    HeldGrenadePoll poll;int calls=0;
    auto name=[&](std::uint32_t id){calls++;return std::string(id==7?"Id.Item.M67Grenade":"Id.Item.M4A1");};
    auto s=poll.Update(true,7,10.,name);
    Expect(s.grenadeInHand&&!s.holdKnown&&s.fuseLeft<0&&s.stamp==10.,"frag in hand must publish grenadeInHand with hold unknown");
    Expect(ShouldDrawArc(s,10.1,true),"hold unknown with a grenade in hand must draw");
    poll.Update(true,7,10.06,name);poll.Update(true,7,10.12,name);
    Expect(calls==1,"the tag must be decoded only when the held id changes");
    s=poll.Update(true,9,10.18,name);
    Expect(!s.grenadeInHand&&calls==2,"swapping to a rifle must hide the arc after one decode");
    Expect(!ShouldDrawArc(s,10.2,true),"no arc without a grenade");
}
inline void HeldGrenadePollFailureHidesArc(){
    HeldGrenadePoll poll;int calls=0;
    auto name=[&](std::uint32_t){calls++;return std::string("Id.Item.M67Grenade");};
    poll.Update(true,7,1.,name);
    auto s=poll.Update(false,0,1.06,name);
    Expect(!s.grenadeInHand,"a failed held-item read must hide the arc, not keep the last state");
    s=poll.Update(true,0,1.12,name);
    Expect(!s.grenadeInHand,"an empty hand must hide the arc");
    s=poll.Update(true,7,1.18,name);
    Expect(s.grenadeInHand&&calls==2,"the same grenade after a failed read must be decoded again");
    Expect(!ShouldDrawArc(s,1.18+0.5,true),"a stale poll must not draw");
    Expect(!ShouldDrawArc(s,1.2,false),"preview off must not draw");
}
// Fuse left from the throw ability: the last fuse seen between throws, the cook counting it down.
inline void CookTimerCountsDown(){
    CookTimer c;
    Expect(c.Update(false,0,0,1.)<0,"no ability and no fuse seen: unknown");
    Expect(std::fabs(c.Update(true,0,4.,2.)-4.1f)<1e-4,"held, not cooked: the full fuse from release");
    Expect(std::fabs(c.Update(true,0,0,3.)-4.1f)<1e-4,"between throws the last fuse seen is used");
    Expect(std::fabs(c.Update(true,0xB1,4.,10.)-4.15f)<1e-4,"cook start: fuse plus the measured 0.15 s");
    Expect(std::fabs(c.Update(true,0xB1,4.,12.)-2.15f)<1e-4,"two seconds of cook take two seconds off");
    Expect(c.Update(true,0xB1,4.,20.)==0.f,"a cook past the fuse clamps at zero");
    Expect(std::fabs(c.Update(true,0x163,4.,30.)-4.15f)<1e-4,"a new cook timer handle restarts the count");
    Expect(std::fabs(c.Update(false,0,0,31.)-4.1f)<1e-4,"a failed read falls back to the last fuse, not the cook");
}
// The throw ability through the pawn's action system component, over fake memory.
inline void ThrowAbilityFinderFollowsComponent(){
    std::map<std::uint64_t,std::uint64_t> mem; // 8-byte words
    const std::uint64_t pawn=0x100000,comp=0x200000,ability=0x300000,arr=0x400000,other=0x500000;
    const std::uint64_t compClass=0x600000,abilityClass=0x610000,otherClass=0x620000;
    mem[pawn+0x3A8]=comp;mem[pawn+0x60]=other;
    mem[comp+0x10]=compClass;mem[other+0x10]=otherClass;mem[ability+0x10]=abilityClass;
    mem[comp+0x730]=arr;mem[comp+0x738]=(std::uint64_t(4)<<32)|3; // TArray: 3 of 4
    mem[arr]=other;mem[arr+8]=0x1234;mem[arr+16]=ability;
    int reads=0,names=0;std::uint64_t badFrom=0,badTo=0; // an unreadable stretch
    auto read=[&](std::uint64_t a,void* d,std::size_t n){
        ++reads;if(a<badTo&&a+n>badFrom)return false;auto* out=static_cast<std::uint8_t*>(d);
        for(std::size_t k=0;k<n;k+=8){const auto it=mem.find(a+k);const std::uint64_t w=it==mem.end()?0:it->second;std::memcpy(out+k,&w,std::min<std::size_t>(8,n-k));}
        return true;};
    auto className=[&](std::uint64_t c)->std::string{++names;
        return c==compClass?"BHActionSystemComponent":c==abilityClass?"B_Action_ThrowExplosive_C":"WDInventoryComponent";};
    ThrowAbilityFinder f;
    Expect(f.Find(pawn,1.,read,className)==ability&&f.componentAt==0x3A8&&f.abilityAt==0x730,"the ability is found through the component's array");
    const int namesAfter=names;reads=0;
    Expect(f.Find(pawn,1.06,read,className)==ability&&reads==1&&names==namesAfter,"a found ability costs one class read per poll, no names");
    mem[ability+0x10]=0;
    Expect(f.Find(pawn,1.12,read,className)==0,"a freed ability is dropped");
    Expect(f.Find(pawn,1.5,read,className)==0,"the search repeats at most once a second");
    mem[ability+0x10]=abilityClass;
    Expect(f.Find(pawn,2.2,read,className)==ability&&names==namesAfter,"found again a second later with class names cached");
    Expect(f.Find(0,2.3,read,className)==0,"no pawn, no ability");
    ThrowAbilityFinder g;badFrom=comp+0x1400;badTo=comp+0x1600;
    Expect(g.Find(pawn,5.,read,className)==ability,"an unreadable page past the component's end must not hide the ability");
    Expect(g.status.starts_with("found"),"the status should say found");
    mem[comp+0x730]=0;ThrowAbilityFinder h;
    Expect(h.Find(pawn,6.,read,className)==0&&h.status.find("no throw ability")!=std::string::npos,"a missing ability should be reported in the status");
}
inline void HeldGrenadePollRetriesEmptyName(){
    HeldGrenadePoll poll;int calls=0;
    auto name=[&](std::uint32_t){return ++calls<2?std::string():std::string("Id.Item.M67Grenade");};
    auto s=poll.Update(true,7,1.,name);
    Expect(!s.grenadeInHand,"an unresolved tag is not a grenade");
    s=poll.Update(true,7,1.06,name);
    Expect(s.grenadeInHand&&calls==2,"an unresolved tag must be retried on the next poll");
}
inline void ThrowArcChecks(){
    HeldGrenadePollDecodesOnChange();HeldGrenadePollFailureHidesArc();HeldGrenadePollRetriesEmptyName();CookTimerCountsDown();ThrowAbilityFinderFollowsComponent();
    ArcFlatGround();ArcHitsWall();ArcThroughWindow();ArcLandsOnRoof();ArcFuseEndsInAir();ArcFallsBackOnMissingTile();ArcVerticalAndNoHit();ArcDrag();
    ParamsForMatchesGameCurves();ArcInheritsPlayerVelocity();ArcDampingMatchesClosedForm();OwnerVelocityFromPositions();SyntheticSceneEnds();RecorderMatchesOverhand();RecorderMatchesUnderhandAndWalking();RecorderIgnoresOtherGrenades();RecorderReportsAirBurst();SurfaceUnderFeet();ArcBenchmark();
    std::cout<<"PASS: throw arc checks\n";
}
}
