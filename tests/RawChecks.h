#pragma once
// Raw-reads overlay: what gets drawn (RawHistory).
#include "../src/overlay/RawMotion.h"
#include "../src/overlay/ReadChannel.h"
#include "../src/overlay/EspBox.h"
#include "../src/overlay/ScreenJumps.h"
#include "../src/overlay/Smoothing.h"
#include "../src/overlay/WorldJumps.h"
#include "../src/overlay/StepFill.h"
#include <thread>
#include <iostream>
#include <stdexcept>

namespace OptimizationTests::RawTests {
using namespace Wardogs;
inline void Expect(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
inline bool Same(Vector a,Vector b){return a.x==b.x&&a.y==b.y&&a.z==b.z;}
inline bool Near(Vector a,Vector b){return (a-b).Length()<.001;}
inline Player Posed(std::uint64_t pawn,Vector position,bool bones=true){
    Player p;p.pawn=pawn;p.state=pawn+200;p.mesh=pawn+400;p.position=position;p.poseWanted=true;
    if(bones){p.hasBones=true;p.boneValid.fill(true);for(size_t b=0;b<22;++b)p.bones[b]=position+Vector{0,0,90.-b*4};}
    return p;
}
inline Frame Read(std::vector<Player> players,std::vector<Player> unread={}){
    Frame f;f.valid=true;f.world=1;f.local.pawn=1;f.camera.fov=90;f.players=std::move(players);f.unreadPlayers=std::move(unread);return f;
}
inline const Player* Find(const Frame& f,std::uint64_t pawn){for(const auto& p:f.players)if(p.pawn==pawn)return &p;return nullptr;}

inline void RawHistoryChecks(){
    {   // ComposeIsNewestVerbatim
        RawHistory h;Frame out;
        h.Push(Read({Posed(100,{100,0,0})}),10);h.Push(Read({Posed(100,{120,0,0})}),10.01);
        Expect(h.ComposeInto(out,10.012),"ComposeIsNewestVerbatim: compose failed");
        const auto* p=Find(out,100);
        Expect(p&&Same(p->position,{120,0,0})&&Same(p->bones[0],{120,0,90}),"ComposeIsNewestVerbatim: not the newest read");
    }
    {   // UnreadRestored
        RawHistory h;Frame out;
        h.Push(Read({Posed(100,{100,0,0}),Posed(101,{500,0,0})}),10);
        h.Push(Read({Posed(100,{110,0,0})},{Posed(101,{999,0,0})}),10.02);
        Expect(h.ComposeInto(out,10.021),"UnreadRestored: compose failed");
        const auto* p=Find(out,101);
        Expect(p&&Same(p->position,{500,0,0}),"UnreadRestored: unread player not restored from its last reading");
    }
    {   // UnposedFallbackShifts
        RawHistory h;Frame out;ComposeStats stats;
        h.Push(Read({Posed(100,{100,0,0})}),10);
        h.Push(Read({Posed(100,{110,0,0},false)}),10.01);
        Expect(h.ComposeInto(out,10.011,&stats),"UnposedFallbackShifts: compose failed");
        const auto* p=Find(out,100);
        Expect(p&&p->hasBones&&p->boneValid[0]&&Same(p->bones[0],{110,0,90}),"UnposedFallbackShifts: previous pose not shifted onto the new position");
        Expect(Same(p->position,{110,0,0}),"UnposedFallbackShifts: position must stay the read one");
        Expect(stats.fallbacks==1&&stats.hidden==0,"UnposedFallbackShifts: fallback not counted");
    }
    {   // UnposedFallbackHolds: the last pose is held across unposed reads for
        // up to PoseHold, shifted onto the newest position.
        RawHistory h;Frame out;ComposeStats stats;
        h.Push(Read({Posed(100,{100,0,0})}),10);
        h.Push(Read({Posed(100,{110,0,0},false)}),10.05);
        h.Push(Read({Posed(100,{120,0,0},false)}),10.10);
        Expect(h.ComposeInto(out,10.101,&stats),"UnposedFallbackHolds: compose failed");
        const auto* p=Find(out,100);
        Expect(p&&p->hasBones&&Same(p->bones[0],{120,0,90}),"UnposedFallbackHolds: pose not held across two unposed reads");
        Expect(stats.fallbacks==1&&stats.hidden==0,"UnposedFallbackHolds: held pose not counted");
        RawHistory old;Frame o2;ComposeStats s2;
        old.Push(Read({Posed(100,{100,0,0})}),10);
        old.Push(Read({Posed(100,{110,0,0},false)}),10.16);
        Expect(old.ComposeInto(o2,10.161,&s2)&&!Find(o2,100)->hasBones,"UnposedFallbackHolds: pose older than 150 ms used");
        Expect(s2.fallbacks==0&&s2.hidden==1,"UnposedFallbackHolds: hidden skeleton not counted");
        RawHistory jump;Frame o3;
        jump.Push(Read({Posed(100,{100,0,0})}),10);
        jump.Push(Read({Posed(100,{700,0,0},false)}),10.01);
        Expect(jump.ComposeInto(o3,10.011)&&!Find(o3,100)->hasBones,"UnposedFallbackHolds: pose held across a teleport");
    }
    {   // ExpiryAndReset
        RawHistory h;Frame out;
        h.Push(Read({Posed(100,{100,0,0})}),10);
        Expect(h.ComposeInto(out,10.19),"ExpiryAndReset: fresh read expired");
        Expect(!h.ComposeInto(out,10.21)&&!out.valid,"ExpiryAndReset: stale read drawn");
        Frame failed;h.Push(failed,10.15);
        Expect(h.ComposeInto(out,10.19)&&!h.ComposeInto(out,10.21),"ExpiryAndReset: failed read renewed the age");
        failed.resetVisual=true;h.Push(failed,10.16);
        Expect(!h.ComposeInto(out,10.17),"ExpiryAndReset: reset kept history");
        h.Push(Read({Posed(100,{100,0,0})}),11);
        auto other=Read({Posed(101,{500,0,0})});other.world=2;h.Push(other,11.01);
        h.Push(Read({Posed(100,{110,0,0},false)},{}),11.02); // world 1 again: history restarts, no fallback from world 2
        double t{};Expect(h.Newest(t)&&t==11.02&&h.Identity().first==1,"ExpiryAndReset: newest/identity wrong");
        ComposeStats stats;Expect(h.ComposeInto(out,11.021,&stats)&&stats.fallbacks==0,"ExpiryAndReset: world change kept old samples");
    }
    {   // RestoredUnreadDropsOldSkeleton: a drawn player missing its reads is
        // restored at its last position, but a skeleton older than FallbackAge is not drawn.
        RawHistory h;Frame out;
        h.Push(Read({Posed(100,{100,0,0}),Posed(101,{500,0,0})}),10);
        h.Push(Read({Posed(100,{110,0,0})},{Posed(101,{500,0,0})}),10.02);
        Expect(h.ComposeInto(out,10.021)&&Find(out,101)&&Find(out,101)->hasBones,"RestoredUnreadDropsOldSkeleton: recent restored skeleton dropped");
        for(int i=2;i<=6;++i)h.Push(Read({Posed(100,{110.+i,0,0})},{Posed(101,{500,0,0})}),10+i*.02);
        Expect(h.ComposeInto(out,10.121),"RestoredUnreadDropsOldSkeleton: compose failed");
        const auto* p=Find(out,101);
        Expect(p&&Same(p->position,{500,0,0}),"RestoredUnreadDropsOldSkeleton: player not restored");
        Expect(!p->hasBones&&std::none_of(p->boneValid.begin(),p->boneValid.end(),[](bool b){return b;}),"RestoredUnreadDropsOldSkeleton: skeleton older than 50 ms drawn");
    }
    {   // HiddenCountsOnlyNewLosses: a skeleton counts as hidden only while it
        // was drawn one or two reads ago, not for every read inside the window.
        RawHistory h;Frame out;ComposeStats stats;
        h.Push(Read({Posed(100,{100,0,0})}),10);
        int hidden=0;
        for(int i=1;i<=5;++i){
            h.Push(Read({Posed(100,{100.+i,0,0},false)}),10+i*.04);
            Expect(h.ComposeInto(out,10+i*.04+.001,&stats),"HiddenCountsOnlyNewLosses: compose failed");
            Expect(Find(out,100)->hasBones==(i<=3),"HiddenCountsOnlyNewLosses: pose held for the wrong reads");
            hidden+=stats.hidden;
        }
        Expect(hidden==1,"HiddenCountsOnlyNewLosses: a lost skeleton must count as hidden exactly once");
    }
    {   // UnreadRestoredKeepsReadLifeState: the unread entry carries the old
        // discovery seed's life state; the last reading's state wins.
        RawHistory h;Frame out;
        auto downed=Posed(101,{500,0,0});downed.downed=true;
        h.Push(Read({Posed(100,{100,0,0}),downed}),10);
        h.Push(Read({Posed(100,{110,0,0})},{Posed(101,{999,0,0})}),10.01);
        Expect(h.ComposeInto(out,10.011),"UnreadRestoredKeepsReadLifeState: compose failed");
        const auto* p=Find(out,101);
        Expect(p&&p->downed&&Same(p->position,{500,0,0}),"UnreadRestoredKeepsReadLifeState: player whose seed life state is stale blinked out");
    }
    {   // UnwantedPoseNoFallback: a player whose skeleton is not meant to be
        // drawn (off-screen, out of range, downed) gets no fallback and is not
        // counted as hidden.
        RawHistory h;Frame out;ComposeStats stats;
        h.Push(Read({Posed(100,{100,0,0})}),10);
        auto culled=Posed(100,{110,0,0},false);culled.poseWanted=false;
        h.Push(Read({culled}),10.01);
        Expect(h.ComposeInto(out,10.011,&stats)&&!Find(out,100)->hasBones,"UnwantedPoseNoFallback: unwanted skeleton drawn by the fallback");
        Expect(stats.fallbacks==0&&stats.hidden==0,"UnwantedPoseNoFallback: unwanted skeleton counted");
    }
    {   // ClassifyCapture
        Expect(ClassifyCapture(5,5)==FrameTiming::Clean&&ClassifyCapture(5,5.01)==FrameTiming::Spanned&&ClassifyCapture(0,5)==FrameTiming::Unknown,"ClassifyCapture differs");
    }
    std::cout<<"PASS: raw history draws the newest read, restores unread players, holds the last pose up to 150 ms for unposed skeletons, expires and resets\n";
}
inline void ScreenJumpsChecks(){
    // Camera at the origin facing +x, fov 90 on a 1000x1000 screen: focal 500,
    // a point (1000,y,0) projects to x=500+y/2.
    auto at=[](std::vector<double> ys,double yaw=0){
        Frame f=Read({});f.camera.fov=90;f.camera.rotation={0,yaw,0};
        for(std::size_t i=0;i<ys.size();++i)f.players.push_back(Posed(100+i,{1000,ys[i],0}));
        return f;
    };
    const double edge=1000*std::tan(40*3.14159265358979323846/180);
    {   // SteadyPathNoJump: constant screen velocity measures ~0, in the still row
        ScreenJumps j;
        for(int i=0;i<4;++i)j.Observe(i,at({10.*i}),1000,1000);
        const auto& b=j.bands[0][0];
        Expect(b.count==2&&b.px.Count()==2&&b.corrected<1e-6,"ScreenJumps: a steady path measured as jumpy");
    }
    {   // StallMeasured: a stall then a double step (game-frame repeat) is a jump
        ScreenJumps j;
        const double ys[]={0,20,20,60};
        for(int i=0;i<4;++i)j.Observe(i,at({ys[i]}),1000,1000);
        // screen x: 500,510,510,530 -> second differences 10 then 20
        Expect(j.bands[0][0].count==2&&std::abs(j.bands[0][0].corrected-30)<.2,"ScreenJumps: a stall and double step not measured");
    }
    {   // EdgeBand: 40 degrees off center lands in the 30-45 band; the
        // corrected value scales the jump by cos^2 of the angle
        ScreenJumps j;
        const double ys[]={edge,edge,edge+20};
        for(int i=0;i<3;++i)j.Observe(i,at({ys[i]}),1000,1000);
        Expect(j.bands[0][2].count==1&&j.bands[0][0].count==0,"ScreenJumps: edge player in the wrong band");
        const double c=std::cos(std::atan((edge+20)/1000)); // angle at the newest position
        Expect(std::abs(j.bands[0][2].corrected-10*c*c)<.05,"ScreenJumps: edge correction differs");
    }
    {   // TurningRow: camera yaw changing more than TurnDegrees per frame
        ScreenJumps j;
        for(int i=0;i<3;++i)j.Observe(i,at({0},i*1.),1000,1000);
        Expect(j.bands[1][0].count==1&&j.bands[0][0].count==0,"ScreenJumps: a turning camera counted as still");
    }
    {   // CauseAndDistance: a jump on a displayed frame that, or whose
        // predecessor, repeated or skipped a game frame counts as a beat jump;
        // between two normal steps as clean. The distance measure turns the
        // jump back into cm at the player (10 px at 1000 cm, focal 500: 20 cm).
        using K=GameFrameSteps::Kind;
        ScreenJumps j;
        const double ys[]={0,20,20,60,100,140};
        const int kinds[]={K::Step,K::Step,K::Repeat,K::Skip,K::Step,K::Step};
        for(int i=0;i<6;++i)j.Observe(i,at({ys[i]}),1000,1000,kinds[i]);
        const auto& b=j.bands[0][0];
        Expect(b.beatCount==3&&b.cleanCount==1,"ScreenJumps: jumps not split by game step (repeat, skip, the frame after, then clean)");
        Expect(std::abs(b.beatSum-(10+20+0))<.01&&b.cleanSum<.01,"ScreenJumps: beat and clean jump sizes differ");
        Expect(std::abs(b.cmSum-(10+20)*2)<.3,"ScreenJumps: distance measure differs");
        ScreenJumps u;for(int i=0;i<3;++i)u.Observe(i,at({ys[i]}),1000,1000);
        Expect(u.bands[0][0].count==1&&u.bands[0][0].beatCount==0&&u.bands[0][0].cleanCount==0,"ScreenJumps: an unknown game step attributed");
    }
    {   // PelvisAndDrift: the drawn skeleton (pelvis bone) is measured on its
        // own, and the frame-to-frame change of its horizontal gap to the
        // position point is reported in cm. Here the position point runs
        // evenly while the pelvis wobbles 4 cm sideways every other frame.
        ScreenJumps j;
        for(int i=0;i<6;++i){
            auto f=at({10.*i});
            f.players[0].bones[5]=f.players[0].position+Vector{0,i%2?4.:0.,70};
            j.Observe(i,f,1000,1000,GameFrameSteps::Kind::Step);
        }
        Expect(j.bands[0][0].count==4&&j.bands[0][0].corrected<1e-6,"ScreenJumps: the position point's even path measured as jumpy");
        Expect(j.pelvisBands[0][0].count==4&&j.pelvisBands[0][0].corrected>1,"ScreenJumps: pelvis jumps not measured");
        Expect(j.drift.Count()==5&&std::abs(j.driftSum/j.drift.Count()-4)<1e-9,"ScreenJumps: pelvis drift from the position point not measured");
        Expect(std::abs(j.gapSum/j.gapCount-2)<1e-9&&j.gapCount==6,"ScreenJumps: average horizontal gap differs");
        // An invalid pelvis: no pelvis measure, no drift.
        ScreenJumps k;
        for(int i=0;i<4;++i){auto f=at({10.*i});f.players[0].boneValid[5]=false;k.Observe(i,f,1000,1000);}
        Expect(k.pelvisBands[0][0].count==0&&k.drift.Count()==0&&k.bands[0][0].count==2,"ScreenJumps: invalid pelvis measured");
        Expect(j.DriftText().find("cm")!=std::string::npos,"ScreenJumps: drift text empty");
        j.Clear();Expect(j.pelvisBands[0][0].count==0&&j.drift.Count()==0&&j.gapCount==0,"ScreenJumps: clear kept pelvis or drift");
    }
    {   // GapsReset: a missed displayed frame or a lost skeleton restarts the track
        ScreenJumps j;
        j.Observe(0,at({0}),1000,1000);j.Observe(1,at({10}),1000,1000);j.Observe(3,at({20}),1000,1000);j.Observe(4,at({30}),1000,1000);
        Expect(j.bands[0][0].count==0,"ScreenJumps: measured across a missed frame");
        auto bare=at({40});bare.players[0].hasBones=false;
        j.Observe(5,bare,1000,1000);j.Observe(6,at({50}),1000,1000);j.Observe(7,at({60}),1000,1000);
        Expect(j.bands[0][0].count==0,"ScreenJumps: measured across a lost skeleton");
        Expect(!j.Text().empty(),"ScreenJumps: empty text");
        j.Clear();Expect(j.bands[0][0].px.Count()==0,"ScreenJumps: clear kept samples");
    }
    std::cout<<"PASS: screen jump meter measures off-path jumps by distance from center, still vs turning"<<std::endl;
}
inline void WorldJumpsChecks(){
    // One player along x (straight ahead: the camera at the origin looks
    // along +x), a displayed frame every 10 ms. game: the game updates the
    // position every that many displayed frames.
    auto run=[](WorldJumps& w,const std::vector<double>& xs,Vector offset,std::uint64_t first=1){
        for(std::size_t i=0;i<xs.size();++i){
            Frame f=Read({Posed(100,offset+Vector{xs[i],0,0})});
            w.Observe(first+i,f,10+i*.01);
        }
    };
    auto stairs=[](int frames,int every,double speed){
        std::vector<double> xs;for(int i=0;i<frames;++i)xs.push_back(speed*.01*(i/every*every));return xs;
    };
    {   // SteadySprintNoJumps: 650 cm/s at 10 m, moving time in the 0-25 m cell
        WorldJumps w;std::vector<double> xs;for(int i=0;i<101;++i)xs.push_back(6.5*i);
        run(w,xs,{1000,0,0});
        const auto& c=w.cells[0][0];
        Expect(c.events==0,"WorldJumps: a steady sprint counted big jumps");
        Expect(c.jump.Count()>90,"WorldJumps: steady sprint jumps not measured");
        Expect(std::abs(c.moving-.99)<.02,"WorldJumps: moving time wrong");
        Expect(c.held==0,"WorldJumps: a steady sprint counted held frames");
        for(int a=0;a<WorldJumps::Angles;++a)for(int d=0;d<WorldJumps::Bands;++d)
            if(a||d)Expect(w.cells[a][d].jump.Count()==0,"WorldJumps: wrong cell");
    }
    {   // PeriodicSnaps: at 120 m, a 30 cm snap every 100 ms is one event each
        // (not two), 100 ms apart, in the 100+ m cell
        WorldJumps w;std::vector<double> xs;double offset=0;
        for(int i=0;i<201;++i){if(i%10==5)offset+=30;xs.push_back(6.5*i+offset);}
        run(w,xs,{12000,0,0});
        const auto& c=w.cells[0][3];
        Expect(c.events==20,"WorldJumps: snaps not counted once each");
        Expect(c.apart.size()==19,"WorldJumps: intervals not counted");
        for(double ms:c.apart)Expect(std::abs(ms-100)<.5,"WorldJumps: interval not 100 ms");
        Expect(w.Text().find("100+ m")!=std::string::npos,"WorldJumps: text lacks the band");
    }
    {   // StairSteps: the game moves a sprinting player every 8th frame (52 cm
        // leaps) at 30 m: one event per leap, 80 ms apart, the frames between
        // counted as held while moving, in the 25-50 m cell
        WorldJumps w;run(w,stairs(161,8,650),{3000,0,0});
        const auto& c=w.cells[0][1];
        Expect(c.events>=18,"WorldJumps: stair steps not counted");
        for(double ms:c.apart)Expect(std::abs(ms-80)<.5,"WorldJumps: stair interval not 80 ms");
        Expect(c.moving>1.3,"WorldJumps: held frames of a stepping player not counted as moving");
        Expect(c.held>=c.jump.Count()*6/8,"WorldJumps: held frames not counted");
    }
    {   // AngleSplit: a player 50 degrees off the view axis lands in the 45+ row
        WorldJumps w;run(w,stairs(81,4,650),{1000,1000*std::tan(50*3.14159265358979323846/180),0});
        Expect(w.cells[3][0].events>0&&w.cells[0][0].jump.Count()==0,"WorldJumps: angle band wrong");
        Expect(w.Text().find("45+ deg")!=std::string::npos,"WorldJumps: text lacks the angle row");
    }
    {   // GapsTeleportsUnposedIgnored; standing is not moving
        WorldJumps w;std::vector<double> xs;for(int i=0;i<20;++i)xs.push_back(6.5*i);
        run(w,xs,{1000,0,0});
        run(w,{200,206.5,213},{1000,0,0},30);       // displayed-frame gap: restart
        Frame t=Read({Posed(100,{1000+5000,0,0})});w.Observe(33,t,11);
        Frame u=Read({Posed(100,{1000+5006.5,0,0})});w.Observe(34,u,11.01);
        Expect(w.cells[0][0].events==0,"WorldJumps: a gap or teleport counted as a jump");
        WorldJumps unposed;
        for(int i=0;i<40;++i){Frame f=Read({Posed(100,{1000+30.*(i/3),0,0},false)});unposed.Observe(1+i,f,10+i*.01);}
        Expect(unposed.cells[0][0].jump.Count()==0,"WorldJumps: an unposed (unread or radar-only) player was measured");
        WorldJumps still;run(still,std::vector<double>(50,0.),{1000,0,0});
        Expect(still.cells[0][0].moving==0&&still.cells[0][0].jump.Count()==0,"WorldJumps: a standing player counted as moving");
        w.Clear();Expect(w.cells[0][0].jump.Count()==0&&w.cells[0][0].moving==0,"WorldJumps: not cleared");
    }
    std::cout<<"PASS: world jumps measure posed moving players by screen angle and distance, count each snap or stair step once with its spacing and the held frames, skip gaps, teleports and standing players"<<std::endl;
}
inline void StepFillChecks(){
    // One player along x, a displayed frame every 10 ms; returns the drawn x.
    auto run=[](StepFill& s,const std::vector<double>& xs,StepFill::Stats* total=nullptr,std::vector<Player>* drawn=nullptr){
        std::vector<double> out;
        for(std::size_t i=0;i<xs.size();++i){
            Frame f=Read({Posed(100,{xs[i],0,0})});
            StepFill::Stats stats;s.Apply(f,10+i*.01,&stats);
            out.push_back(f.players[0].position.x);
            if(drawn)drawn->push_back(f.players[0]);
            if(total){total->filled+=stats.filled;total->stops+=stats.stops;total->shift+=stats.shift;}
        }
        return out;
    };
    auto stairs=[](int frames,int every,double speed){
        std::vector<double> xs;for(int i=0;i<frames;++i)xs.push_back(100+speed*.01*(i/every*every));return xs;
    };
    {   // EveryFrameUntouched: a player the game moves every frame is drawn as read
        StepFill s;std::vector<double> xs;for(int i=0;i<60;++i)xs.push_back(100+6.5*i);
        const auto out=run(s,xs);
        for(int i=0;i<60;++i)Expect(out[i]==xs[i],"StepFill: a player updated every frame was moved");
    }
    {   // StairStepsEven: every 8th frame a 52 cm leap; drawn steps even after
        // the first two leaps, and never ahead of the read by more than a leap
        StepFill s;const auto xs=stairs(200,8,650);StepFill::Stats total;std::vector<Player> drawn;
        const auto out=run(s,xs,&total,&drawn);
        for(int i=40;i<200;++i)Expect(std::abs(out[i]-out[i-1]-6.5)<.5,"StepFill: stair steps not evened");
        for(int i=0;i<200;++i)Expect(out[i]-xs[i]<=52+1e-6&&out[i]-xs[i]>=-52-1e-6,"StepFill: drawn too far from the read");
        Expect(total.filled>100&&total.shift>0,"StepFill: stats not counted");
        Expect(Near(drawn.back().bones[0],drawn.back().position+Vector{0,0,90}),"StepFill: skeleton not moved with the player");
    }
    {   // StopEases: after a stop the overshoot is at most one leap and the
        // slack, the skeleton waits, then eases back onto the player without a snap
        StepFill s;auto xs=stairs(80,8,650);for(int i=0;i<60;++i)xs.push_back(xs.back());
        StepFill::Stats total;const auto out=run(s,xs,&total);
        for(std::size_t i=0;i<xs.size();++i)Expect(out[i]-xs[i]<=650*(.08+StepFill::Slack)+.5,"StepFill: stop overshoot above one leap");
        for(std::size_t i=83;i<=87;++i)Expect(out[i]>=out[i-1]-1e-9,"StepFill: eased back before the stop was sure");
        for(std::size_t i=81;i<xs.size();++i)Expect(std::abs(out[i]-out[i-1])<=20,"StepFill: snapped back after a stop");
        Expect(std::abs(out.back()-xs.back())<.5,"StepFill: did not settle after a stop");
        Expect(total.stops>=1,"StepFill: stop not counted");
    }
    {   // LateUpdateHolds: leaps every 12 frames, one arriving 4 frames late:
        // the skeleton waits for it and never moves backward; no stop counted
        StepFill s;std::vector<double> xs;double x=100;int next=12;
        for(int i=0;i<160;++i){if(i==next){x=100+6.5*i;next+=(next==60?16:12);}xs.push_back(x);}
        StepFill::Stats total;const auto out=run(s,xs,&total);
        for(int i=30;i<160;++i)Expect(out[i]>=out[i-1]-1e-9,"StepFill: rubber-banded on a late update");
        Expect(total.stops==0,"StepFill: a late update counted as a stop");
    }
    {   // GameClockBeats: display frames every 10 ms, the game's clock with
        // a repeated and a skipped game frame now and then; the game moves the
        // player every 8 game frames: steps stay even (within 4 cm).
        StepFill s;std::vector<double> out;double game=100;
        for(int i=0;i<200;++i){
            game+=(i%17==5)?0:(i%17==6)?.02:.01;
            const int gameFrame=int(std::lround((game-100)/.01));
            Frame f=Read({Posed(100,{100+6.5*(gameFrame/8*8),0,0})});f.gameTime=game;
            s.Apply(f,10+i*.01);out.push_back(f.players[0].position.x);
        }
        for(int i=40;i<200;++i)Expect(std::abs(out[i]-out[i-1]-6.5)<=4.,"StepFill: uneven steps when the game clock repeats and skips frames");
    }
    {   // UnposedAndAngleStats: a player without a skeleton (radar-only) is
        // drawn as read; stats split by angle from the view axis
        StepFill s;StepFill::Stats total;
        for(int i=0;i<40;++i){Frame f=Read({Posed(100,{100+6.5*(i/8*8),0,0},false)});s.Apply(f,10+i*.01,&total);
            Expect(f.players[0].position.x==100+6.5*(i/8*8),"StepFill: an unposed player was filled");}
        StepFill a;StepFill::Stats angled;const double side=1000*std::tan(50*3.14159265358979323846/180);
        for(int i=0;i<80;++i){Frame f=Read({Posed(100,{1000,side+6.5*(i/8*8),0})});a.Apply(f,10+i*.01,&angled);}
        Expect(angled.angles[3].frames==80&&angled.angles[3].filled>40&&angled.angles[0].frames==0,"StepFill: angle stats wrong");
    }
    {   // TeleportGapDeathReset: drawn as read
        StepFill s;auto xs=stairs(40,4,650);xs.push_back(xs.back());xs.push_back(9000);
        auto out=run(s,xs);Expect(out.back()==9000,"StepFill: a teleport was filled");
        Frame g=Read({Posed(100,{9000,0,0})});s.Apply(g,10+42*.01+.5);
        Expect(g.players[0].position.x==9000,"StepFill: filled across a time gap");
        StepFill d;run(d,stairs(40,4,650));
        Frame dead=Read({Posed(100,{100+6.5*36,0,0})});dead.players[0].dead=true;d.Apply(dead,10.40);
        Expect(dead.players[0].position.x==100+6.5*36,"StepFill: a dead player was filled");
        Frame downed=Read({Posed(100,{100+6.5*36,0,0})});downed.players[0].downed=true;d.Apply(downed,10.41);
        Expect(downed.players[0].position.x==100+6.5*36,"StepFill: a newly downed player was filled");
        d.Clear();
    }
    std::cout<<"PASS: step fill evens a player the game moves in steps, leaves every-frame players alone, overshoots at most a step on a stop and eases back, resets on teleports, gaps and life changes"<<std::endl;
}
inline void SmoothingChecks(){
    // One player along x, a displayed frame every 10 ms; returns the drawn x
    // per frame. Sprint: 650 cm/s = 6.5 cm per frame.
    auto run=[](MotionSmoother& m,const std::vector<double>& xs,std::vector<Player>* drawn=nullptr,MotionSmoother::Stats* total=nullptr){
        std::vector<double> out;
        for(std::size_t i=0;i<xs.size();++i){
            Frame f=Read({Posed(100,{xs[i],0,0})});
            MotionSmoother::Stats stats;m.Apply(f,10+i*.01,&stats);
            out.push_back(f.players[0].position.x);
            if(drawn)drawn->push_back(f.players[0]);
            if(total){total->smoothed+=stats.smoothed;total->capped+=stats.capped;total->correction+=stats.correction;}
        }
        return out;
    };
    {   // StandingUnchanged
        MotionSmoother m;const auto out=run(m,std::vector<double>(20,500.));
        for(double x:out)Expect(x==500,"Smoothing: a standing player was moved");
    }
    {   // SteadySprintNoLag: constant velocity is tracked with no lag
        MotionSmoother m;std::vector<double> xs;for(int i=0;i<60;++i)xs.push_back(100+6.5*i);
        const auto out=run(m,xs);
        for(int i=0;i<60;++i)Expect(std::abs(out[i]-xs[i])<=MotionSmoother::MaxCorrection+1e-9,"Smoothing: correction above the cap");
        for(int i=30;i<60;++i)Expect(std::abs(out[i]-xs[i])<.1,"Smoothing: a steady sprint lags");
    }
    {   // JitterReduced: +-3 cm wobble on a sprint, drawn path evener
        MotionSmoother m;std::vector<double> xs;for(int i=0;i<80;++i)xs.push_back(100+6.5*i+(i%2?3:-3));
        std::vector<Player> drawn;MotionSmoother::Stats total;const auto out=run(m,xs,&drawn,&total);
        double raw=0,smooth=0;
        for(int i=30;i<80;++i){raw+=std::abs(xs[i]-2*xs[i-1]+xs[i-2]);smooth+=std::abs(out[i]-2*out[i-1]+out[i-2]);}
        Expect(smooth<=raw*.6,"Smoothing: sprint wobble not reduced");
        Expect(Near(drawn.back().bones[0],drawn.back().position+Vector{0,0,90}),"Smoothing: skeleton not moved with the player");
        Expect(total.smoothed>0&&total.correction>0,"Smoothing: stats not counted");
    }
    {   // StopCapped: an abrupt stop never puts the skeleton more than the cap
        // away, and it settles on the player
        MotionSmoother m;std::vector<double> xs;for(int i=0;i<40;++i)xs.push_back(100+6.5*i);
        for(int i=0;i<40;++i)xs.push_back(xs[39]);
        MotionSmoother::Stats total;const auto out=run(m,xs,nullptr,&total);
        for(std::size_t i=0;i<xs.size();++i)Expect(std::abs(out[i]-xs[i])<=MotionSmoother::MaxCorrection+1e-9,"Smoothing: stop overshoot above the cap");
        Expect(std::abs(out.back()-xs.back())<.1,"Smoothing: did not settle after a stop");
    }
    {   // TeleportResets and GapResets: drawn as read
        MotionSmoother m;std::vector<double> xs;for(int i=0;i<20;++i)xs.push_back(100+6.5*i);
        xs.push_back(5000);
        const auto out=run(m,xs);Expect(out.back()==5000,"Smoothing: a teleport was smoothed");
        Frame f=Read({Posed(100,{5100,0,0})});m.Apply(f,10+20*.01+.2);
        Expect(f.players[0].position.x==5100,"Smoothing: smoothed across a time gap");
    }
    {   // DeadAndDownedReset: dead players are drawn as read; a life-state
        // change restarts the filter
        MotionSmoother m;std::vector<double> xs;for(int i=0;i<20;++i)xs.push_back(100+6.5*i+(i%2?3:-3));
        run(m,xs);
        Frame f=Read({Posed(100,{240,0,0})});f.players[0].downed=true;m.Apply(f,10.20);
        Expect(f.players[0].position.x==240,"Smoothing: a newly downed player was smoothed");
        Frame d=Read({Posed(100,{241,0,0})});d.players[0].dead=true;m.Apply(d,10.21);
        Expect(d.players[0].position.x==241,"Smoothing: a dead player was smoothed");
        m.Clear();
    }
    std::cout<<"PASS: smoothing tracks steady sprints without lag, evens wobble, caps corrections, resets on teleports, gaps and life changes"<<std::endl;
}
inline void ReadChannelChecks(){
    using namespace std::chrono;
    auto history=std::make_shared<const RawHistory>();
    {   // TriggersCoalesce
        ReadChannel c;c.Trigger(1);c.Trigger(2);c.Trigger(3);
        const auto first=c.WaitTrigger(0);
        Expect(first&&*first==3,"TriggersCoalesce: newest trigger not taken");
        Expect(!c.WaitTrigger(0),"TriggersCoalesce: triggers queued instead of coalesced");
        Expect(c.TakeCoalesced()==2&&c.TakeCoalesced()==0,"TriggersCoalesce: coalesced count wrong");
    }
    {   // LateReadDrawsPrevious
        ReadChannel c;c.Publish({history,1,10,3});c.Trigger(2);
        Expect(!c.WaitFor(2,steady_clock::now()+milliseconds(5))&&c.Latest().frameId==1,"LateReadDrawsPrevious: missed deadline did not keep the previous read");
        std::thread worker([&]{std::this_thread::sleep_for(milliseconds(20));c.Publish({history,2,11,3});});
        Expect(c.WaitFor(2,steady_clock::now()+milliseconds(500))&&c.Latest().frameId==2,"LateReadDrawsPrevious: late read not delivered");
        worker.join();
        Expect(c.WaitFor(1,steady_clock::now()),"LateReadDrawsPrevious: an older frame id must count as delivered");
    }
    {   // OlderPublishIgnored
        ReadChannel c;c.Publish({history,5,10,1});c.Publish({history,4,11,1});
        Expect(c.Latest().frameId==5,"OlderPublishIgnored: older read replaced a newer one");
    }
    {   // StopWakes
        ReadChannel c;bool woke=false;
        std::thread worker([&]{woke=!c.WaitTrigger(10).has_value();});
        std::this_thread::sleep_for(milliseconds(10));
        const auto stopAt=steady_clock::now();c.Stop();worker.join();
        Expect(woke&&steady_clock::now()-stopAt<milliseconds(50),"StopWakes: worker not woken by Stop");
        Expect(!c.WaitTrigger(1),"StopWakes: trigger wait after Stop must return at once");
    }
    {   // FramePeriodTracksCadence
        FrameCadence cadence;
        Expect(cadence.Period(1/60.)==1/60.,"FramePeriodTracksCadence: empty cadence must use the fallback");
        for(int i=0;i<40;++i)cadence.Observe(i%10==0?2/144.:1/144.);
        Expect(std::abs(cadence.Period(1/60.)-1/144.)<1e-9,"FramePeriodTracksCadence: faster monitor than DWM rate not followed");
        FrameCadence slow;for(int i=0;i<40;++i)slow.Observe(1/30.);
        Expect(slow.Period(1/60.)==1/60.,"FramePeriodTracksCadence: period must not exceed the DWM rate");
        FrameCadence junk;for(int i=0;i<40;++i)junk.Observe(i%2?.5:-1.);
        Expect(junk.Period(1/60.)==1/60.,"FramePeriodTracksCadence: stalls and bad deltas must be ignored");
    }
    {   // GameFrameStepsCount: same clock = repeat, next game frame = step,
        // more than 1.5 game frames = skip; game frame from the shortest steps.
        GameFrameSteps g;
        double clock=100;g.Observe(clock);
        for(int i=0;i<20;++i){clock+=.010;g.Observe(clock);}
        Expect(g.steps==20&&g.repeats==0&&g.skips==0,"GameFrameStepsCount: single steps miscounted");
        Expect(std::abs(g.FramePeriod()-.010)<1e-9,"GameFrameStepsCount: game frame period wrong");
        using K=GameFrameSteps::Kind;
        g.Observe(clock);Expect(g.last==K::Repeat,"GameFrameStepsCount: last kind not repeat");
        g.Observe(clock+.020);Expect(g.last==K::Skip,"GameFrameStepsCount: last kind not skip");
        g.Observe(clock+.020+.011);Expect(g.last==K::Step,"GameFrameStepsCount: last kind not step");
        Expect(g.repeats==1&&g.skips==1&&g.steps==21,"GameFrameStepsCount: repeat or skip missed");
        g.Observe(0);Expect(g.last==K::Unknown,"GameFrameStepsCount: last kind not unknown");g.Observe(5);g.Observe(4);
        Expect(g.unknown==2,"GameFrameStepsCount: unread clock or backwards step must be unknown");
        g.ClearCounts();Expect(g.repeats+g.steps+g.skips+g.unknown==0,"GameFrameStepsCount: clear failed");
    }
    {   // NextRefreshTiming: time from now to the next vblank, given the last
        // vblank and the refresh period (QPC ticks).
        Expect(UntilNextRefresh(1050,1000,100)==50,"NextRefreshTiming: inside a period");
        Expect(UntilNextRefresh(1250,1000,100)==50,"NextRefreshTiming: vblank sample several periods old");
        Expect(UntilNextRefresh(1100,1000,100)==100,"NextRefreshTiming: exactly on a vblank must wait a full period");
        Expect(UntilNextRefresh(990,1000,100)==10,"NextRefreshTiming: vblank sample in the future");
        Expect(UntilNextRefresh(1050,1000,0)==0,"NextRefreshTiming: no period must give 0");
    }
    {   // BoxFitsSkeleton: the box follows the skeleton's screen extent, padded,
        // and keeps body proportions for side-on standing and prone players.
        const auto standing=FitBox(0,0,10,100);
        Expect(standing.Height()>=100&&standing.top<0&&std::abs(standing.Width()-standing.Height()*.45f)<.01f,"BoxFitsSkeleton: narrow standing skeleton must get a body-width box");
        const auto prone=FitBox(0,0,100,4);
        Expect(prone.Width()>=100&&prone.Width()>prone.Height()&&std::abs(prone.Height()-prone.Width()*.25f)<.01f,"BoxFitsSkeleton: prone skeleton must get a wide, low box");
        const auto wide=FitBox(0,0,60,100);
        Expect(wide.left<0&&wide.right>60&&wide.Width()>.45f*wide.Height(),"BoxFitsSkeleton: a wide skeleton (arms out) must keep its own width");
    }
    {   // SpreadText
        Spread s;for(int i=1;i<=100;++i)s.Add(i);
        const auto text=s.Text("ms");
        Expect(text.find("avg 50.5")!=std::string::npos&&text.find("p95 96.0")!=std::string::npos&&text.find("max 100.0")!=std::string::npos,"SpreadText: wrong summary");
        s.Clear();Expect(s.Text("ms").empty()&&s.Count()==0,"SpreadText: clear failed");
    }
    std::cout<<"PASS: read channel coalesces triggers, draws the previous read on a missed deadline, ignores older reads, stops cleanly\n";
}
}
