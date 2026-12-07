#pragma once
// Raw-reads overlay: what gets drawn (RawHistory).
#include "../src/overlay/RawMotion.h"
#include "../src/overlay/ReadChannel.h"
#include "../src/overlay/EspBox.h"
#include "../src/overlay/ScreenJumps.h"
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
    {   // UnposedFallbackOneReadOnly
        RawHistory h;Frame out;ComposeStats stats;
        h.Push(Read({Posed(100,{100,0,0})}),10);
        h.Push(Read({Posed(100,{110,0,0},false)}),10.01);
        h.Push(Read({Posed(100,{120,0,0},false)}),10.02);
        Expect(h.ComposeInto(out,10.021,&stats),"UnposedFallbackOneReadOnly: compose failed");
        Expect(Find(out,100)&&!Find(out,100)->hasBones,"UnposedFallbackOneReadOnly: fallback chained across two unposed reads");
        Expect(stats.fallbacks==0&&stats.hidden==1,"UnposedFallbackOneReadOnly: hidden skeleton not counted");
        RawHistory old;Frame o2;
        old.Push(Read({Posed(100,{100,0,0})}),10);
        old.Push(Read({Posed(100,{110,0,0},false)}),10.06);
        Expect(old.ComposeInto(o2,10.061)&&!Find(o2,100)->hasBones,"UnposedFallbackOneReadOnly: pose older than 50 ms used");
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
        for(int i=1;i<=3;++i)h.Push(Read({Posed(100,{100.+i,0,0},false)}),10+i*.01);
        Expect(h.ComposeInto(out,10.031,&stats)&&stats.hidden==0,"HiddenCountsOnlyNewLosses: long-gone skeleton still counted as hidden");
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
    {   // GameTimePacing: each player is drawn where it is at a steady game
        // time (the newest read's completion time plus the median recent
        // game-clock offset), moved from the read by its last game step's
        // velocity. Uneven game steps between reads come out even.
        // Player 100 runs at 1000 cm/s along x; reads every 10 ms.
        auto read=[](double game,std::vector<Player> players){auto f=Read(std::move(players));f.gameTime=game;return f;};
        auto run=[&](RawHistory& h,const std::vector<double>& games,std::vector<double>* drawn,bool pace=true,ComposeStats* last=nullptr){
            Frame out;
            for(std::size_t i=0;i<games.size();++i){
                const double t=10+i*.01;
                h.Push(read(games[i],{Posed(100,{100+1000*(games[i]-1),0,0}),Posed(101,{500,0,0})}),t);
                ComposeStats stats;
                Expect(h.ComposeInto(out,t+.001,&stats,pace),"GameTimePacing: compose failed");
                if(drawn)drawn->push_back(Find(out,100)->position.x);
                if(last)*last=stats;
            }
            return out;
        };
        {   // UnevenStepsEven: game time per read wobbles by up to 3 ms
            const double wobble[]={0,.003,-.002,.001,-.003,.002,0,-.001};
            std::vector<double> games;for(int i=0;i<40;++i)games.push_back(1+i*.01+wobble[i%8]);
            RawHistory h;std::vector<double> drawn;ComposeStats stats;run(h,games,&drawn,true,&stats);
            double raw=0,paced=0;
            for(int i=20;i<40;++i){raw=std::max(raw,std::abs(1000*(games[i]-games[i-1])-10));paced=std::max(paced,std::abs(drawn[i]-drawn[i-1]-10));}
            Expect(raw>=4&&paced<.5,"GameTimePacing: uneven game steps not drawn evenly");
            Expect(stats.paced>=1,"GameTimePacing: paced players not counted");
        }
        {   // RepeatMovedOn: a repeated game frame is drawn one step on, and a
            // standing player is not moved
            std::vector<double> games;for(int i=0;i<20;++i)games.push_back(1+i*.01);
            games.push_back(games.back());
            RawHistory h;std::vector<double> drawn;const auto out=run(h,games,&drawn);
            Expect(std::abs(drawn.back()-drawn[drawn.size()-2]-10)<.5,"GameTimePacing: repeated game frame not moved on");
            const auto* p=Find(out,100);
            Expect(Near(p->bones[0],p->position+Vector{0,0,90}),"GameTimePacing: skeleton not moved with the player");
            Expect(Same(Find(out,101)->position,{500,0,0}),"GameTimePacing: standing player moved");
        }
        {   // Off: pacing disabled, too little clock history, or a teleport
            std::vector<double> games;for(int i=0;i<20;++i)games.push_back(1+i*.01);
            games.push_back(games.back());
            RawHistory h;std::vector<double> drawn;run(h,games,&drawn,false);
            Expect(std::abs(drawn.back()-drawn[drawn.size()-2])<1e-9,"GameTimePacing: moved with pacing off");
            RawHistory s;std::vector<double> few;run(s,{1,1.01,1.01},&few);
            Expect(std::abs(few[2]-few[1])<1e-9,"GameTimePacing: moved without enough clock history");
            RawHistory t;Frame out;
            for(int i=0;i<20;++i)t.Push(read(1+i*.01,{Posed(100,{100.+i*10,0,0})}),10+i*.01);
            t.Push(read(1.20,{Posed(100,{9000,0,0})}),10.20);t.Push(read(1.20,{Posed(100,{9000,0,0})}),10.21);
            Expect(t.ComposeInto(out,10.211)&&Same(Find(out,100)->position,{9000,0,0}),"GameTimePacing: a teleport was paced");
        }
        {   // DeadNotMoved
            RawHistory h;Frame out;
            for(int i=0;i<20;++i){auto p=Posed(100,{100.+i*10,0,0});p.dead=true;p.hasBones=false;h.Push(read(1+i*.01,{p}),10+i*.01);}
            auto p=Posed(100,{290,0,0});p.dead=true;p.hasBones=false;h.Push(read(1.19,{p}),10.20);
            Expect(h.ComposeInto(out,10.201)&&Same(Find(out,100)->position,{290,0,0}),"GameTimePacing: dead player moved");
        }
    }
    {   // ClassifyCapture
        Expect(ClassifyCapture(5,5)==FrameTiming::Clean&&ClassifyCapture(5,5.01)==FrameTiming::Spanned&&ClassifyCapture(0,5)==FrameTiming::Unknown,"ClassifyCapture differs");
    }
    std::cout<<"PASS: raw history draws the newest read, restores unread players, falls back one read for unposed skeletons, paces players on a steady game time, expires and resets\n";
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
