#pragma once
// Prediction primitives: velocity fit, capped extrapolation, camera predictor.
#include "../src/overlay/Prediction.h"
#include "../src/overlay/VisualMotion.h"
#include "../src/overlay/MotionDiagnostics.h"
#include "OptimizationChecks.h"

namespace OptimizationTests {
namespace PredictionTests {
using namespace Wardogs;
using OptimizationTests::Check;

inline bool Close(double a,double b,double tolerance=1e-9){return std::abs(a-b)<=tolerance;}

inline void StepStatsChecks() {
    auto frameAt=[](double x){Frame f;f.valid=true;Player p;p.pawn=7;p.state=8;p.mesh=9;p.position={x,0,0};f.players.push_back(p);return f;};
    {   // smooth motion: every step advances, ratio ~1, no repeats
        StepStats s;
        for(int i=0;i<40;++i)s.Add(frameAt(10.*i),1.0+i*.0175);
        Check(s.Steps()>30&&s.Repeats()==0,"smooth motion counted repeats");
        const auto line=s.Report();
        Check(line.find("exact repeats 0.0%")!=std::string::npos&&line.find("p50 1.00")!=std::string::npos,"smooth motion report wrong");
    }
    {   // stepped motion: the game updates every other capture
        StepStats s;
        for(int i=0;i<40;++i)s.Add(frameAt(20.*(i/2)),1.0+i*.0175);
        Check(s.Steps()>30&&s.Repeats()*2>=s.Steps()-2,"stepped motion repeats not counted");
    }
    {   // a still player is not measured
        StepStats s;
        for(int i=0;i<40;++i)s.Add(frameAt(5.),1.0+i*.0175);
        Check(s.Steps()==0&&s.Report().empty(),"still player measured");
    }
    {   // a near-idle player with occasional 10 cm corrections is not "moving"
        StepStats s;
        for(int i=0;i<40;++i)s.Add(frameAt(i%8==0?10.:0.),1.0+i*.0175);
        Check(s.Steps()==0,"idle corrections counted as moving");
    }
    {   // pelvis source reads bone 5 and skips unposed players
        StepStats s(StepStats::Source::Pelvis);
        for(int i=0;i<40;++i){
            Frame f=frameAt(0.);auto& p=f.players[0];
            p.hasBones=true;p.boneValid.fill(true);p.bones[5]={10.*i,0,90};
            s.Add(f,1.0+i*.0175);
        }
        Check(s.Steps()>30&&s.Repeats()==0,"pelvis source not measured");
        StepStats u(StepStats::Source::Pelvis);
        for(int i=0;i<40;++i)u.Add(frameAt(10.*i),1.0+i*.0175);
        Check(u.Steps()==0,"unposed player measured on pelvis");
    }
    {   // root and pose desync: root changes on even captures, pose on odd
        DesyncStats d;
        for(int i=0;i<20;++i){
            Frame f=frameAt(10.*(i/2*2));auto& p=f.players[0];
            p.hasBones=true;p.boneValid.fill(true);p.bones[5]={10.*((i+1)/2*2),0,90};
            d.Add(f,1.0+i*.0175);
        }
        Check(d.Both()==0&&d.RootOnly()>0&&d.PoseOnly()>0,"desync not detected");
        DesyncStats s;
        for(int i=0;i<20;++i){
            Frame f=frameAt(10.*i);auto& p=f.players[0];
            p.hasBones=true;p.boneValid.fill(true);p.bones[5]={10.*i,0,90};
            s.Add(f,1.0+i*.0175);
        }
        Check(s.Both()==19&&s.RootOnly()==0&&s.PoseOnly()==0,"synced updates miscounted");
    }
    std::cout<<"PASS: step statistics (smooth, stepped, still, idle corrections, pelvis, root/pose desync)\n";
}
inline void GameClockChecks() {
    {   // reads land 0-10 ms after each 10 ms game frame: the offset converges
        // to the true one (local = game + 100 s) within a millisecond
        Prediction::GameClock c;std::mt19937 random(9);
        for(int i=0;i<200;++i){
            const double game=50.0+i*.0175-std::fmod(i*.0175,.010);
            c.Observe(game,game+100.+(random()%1000)/100000.);
        }
        Check(c.Valid()&&std::abs(c.Offset()-100.)<.001,"game clock offset not converged");
        Check(std::abs(c.ToLocal(60.)-160.)<.001,"game clock mapping wrong");
    }
    {   // a jump (new world / pause) restarts the estimate
        Prediction::GameClock c;
        for(int i=0;i<10;++i)c.Observe(10.+i*.01,110.+i*.01+.002);
        c.Observe(500.,120.);
        Check(!c.Valid()&&std::abs(c.Offset()-(120.-500.))<1e-9,"game clock did not reset on a jump");
    }
    {   // old minima age out of the window
        Prediction::GameClock c;
        c.Observe(10.,110.);                       // offset 100 (lucky early read)
        for(int i=1;i<=300;++i)c.Observe(10.+i*.01,110.+i*.01+.003);
        Check(std::abs(c.Offset()-100.003)<1e-9,"stale minimum outlived the window");
    }
    {   // invalid input is ignored
        Prediction::GameClock c;c.Observe(std::numeric_limits<double>::quiet_NaN(),1.);c.Observe(0.,1.);
        Check(!c.Valid(),"invalid game time accepted");
    }
    Check(Prediction::ClassifyCapture(12.5,12.5)==Prediction::FrameTiming::Clean,"equal clocks must be clean");
    Check(Prediction::ClassifyCapture(12.5,12.51)==Prediction::FrameTiming::Spanned,"a clock change mid-read must be spanned");
    Check(Prediction::ClassifyCapture(0,12.5)==Prediction::FrameTiming::Unknown&&Prediction::ClassifyCapture(12.5,std::numeric_limits<double>::quiet_NaN())==Prediction::FrameTiming::Unknown,"failed clock reads must be unknown");
    {   // frame pacing: frames every 10.2 ms, observed 1-3 frames apart
        Prediction::FramePacer p;const double period=.0102;int k=0;const int gaps[]={2,1,3,2,2,1,2,3};
        for(int i=0;i<24;++i){k+=gaps[i%8];p.Observe(100.+k*period);}
        Check(p.Ready()&&std::abs(p.Period()-period)<1e-6,"frame length not learned from multi-frame gaps");
        const double last=100.+k*period;
        const double next=p.NextStart(last+.0155,.0005);
        Check(std::abs(next-(last+2*period+.0005))<1e-6,"next frame start wrong");
        Check(std::abs(p.NextStart(last+.0001,.0005)-(last+.0005))<1e-6,"a start just after the newest frame must be kept");
        Prediction::FramePacer empty;Check(!empty.Ready()&&empty.NextStart(5.,.001)==5.,"unready pacer must not move the start");
        Check(std::abs(p.LastStart()-last)<1e-9,"last frame start wrong");
        // Frame-matched targets: snap down to the frame in effect, also behind the newest.
        Check(std::abs(Prediction::FrameStartAtOrBefore(last+.0155,last,period)-(last+period))<1e-9,"target must snap to the frame in effect");
        Check(std::abs(Prediction::FrameStartAtOrBefore(last+period,last,period)-(last+period))<1e-9,"an exact frame start must be kept");
        Check(std::abs(Prediction::FrameStartAtOrBefore(last-.003,last,period)-(last-period))<1e-9,"a past target must snap to its own frame");
        Check(Prediction::FrameStartAtOrBefore(7.,0,period)==7.&&Prediction::FrameStartAtOrBefore(7.,last,0)==7.,"no grid must leave the target alone");
    }
    {   // captures landing exactly every second frame teach the capture loop a
        // two-frame "frame" (live 2026-11-26: 20 ms at 100 FPS, players drawn in
        // 20 ms steps); the camera reads see every frame, and their grid wins.
        const double frame=.01;
        Prediction::FramePacer captures,camera;
        for(int k=0;k<40;++k)captures.Observe(200.+2*k*frame);
        for(int k=0;k<60;++k)if(k%5!=3)camera.Observe(200.+k*frame); // a few reads skipped
        Check(captures.Ready()&&std::abs(captures.Period()-2*frame)<1e-6,"test premise: every-second-frame captures learn a two-frame period");
        Check(camera.Ready()&&std::abs(camera.Period()-frame)<1e-6,"camera reads must learn the real frame");
        int steps=0;double previous=-1;
        for(int i=0;i<20;++i){
            const double target=Prediction::FrameTarget(200.5+i*frame+.003,camera,captures.LastStart(),captures.Period());
            if(previous>=0&&std::abs(target-previous-frame)<1e-6)++steps;previous=target;
        }
        Check(steps==19,"prediction targets must step every game frame, not every capture");
        Prediction::FramePacer none;
        Check(std::abs(Prediction::FrameTarget(200.503,none,captures.LastStart(),captures.Period())-200.5)<1e-6,"without camera frames the capture grid must be used");
    }
    std::cout<<"PASS: game clock mapping (convergence, jump reset, window, invalid input, capture classification, frame pacing)\n";
}
inline void PredictionChecks() {
    GameClockChecks();
    StepStatsChecks();
    using namespace Wardogs::Prediction;
    {   // FitConstantVelocity
        std::vector<TimedPosition> s;
        for(int i=0;i<4;++i){double t=1.0-i*.01;s.push_back({t,{5000.*t,2,3}});}
        Vector v=FitVelocity(s);
        Check(Close(v.x,5000.)&&Close(v.y,0)&&Close(v.z,0),"constant velocity fit inexact");
        Check(FitVelocity(std::span<const TimedPosition>(s.data(),1)).Length()==0,"single sample must fit zero");
    }
    {   // FitIgnoresStale
        std::vector<TimedPosition> s{{1.0,{100,0,0}},{.99,{50,0,0}},{.6,{-90000,0,0}}};
        Vector v=FitVelocity(s);
        Check(Close(v.x,5000.,1e-6),"stale sample leaked into fit");
    }
    {   // ExtrapolateCapped
        Vector p=Extrapolate({0,0,0},1.0,{1000,0,0},1.3);
        Check(Close(p.x,150.),"extrapolation not capped at MaxSpan");
        Check(Close(Extrapolate({0,0,0},1.0,{1000,0,0},.98).x,-20.),"short backwards extrapolation wrong");
        Check(Close(Extrapolate({0,0,0},1.0,{1000,0,0},.9).x,-50.),"backwards extrapolation not capped at MaxBack");
        Check(Close(Extrapolate({0,0,0},1.0,{1000,0,0},1.05).x,50.),"uncapped extrapolation wrong");
    }
    {   // SpeedClamp
        std::vector<TimedPosition> s{{.01,{1000,0,0}},{0,{0,0,0}}};
        Vector v=FitVelocity(s);
        Check(Close(v.Length(),MaxSpeed,1e-6),"speed not clamped to MaxSpeed");
    }
    {   // CameraYawWrap
        CameraPredictor c;
        Camera a;a.fov=90;a.rotation={0,179,0};
        Camera b=a;b.rotation.y=-179;
        c.Add(1.0,a);c.Add(1.01,b);
        Camera p=c.Predict(1.02);
        Check(Close(p.rotation.y,-177,1e-6),"yaw wrap predicted wrongly");
        Check(p.fov==90,"fov changed");
        Check(c.resets==0,"wrap caused a reset");
    }
    {   // CameraCutResets
        CameraPredictor c;
        Camera a;a.fov=90;a.location={0,0,0};
        Camera b=a;b.location={50,0,0};
        Camera cut=a;cut.location={2050,0,0};
        c.Add(1.0,a);c.Add(1.01,b);c.Add(1.02,cut);
        Check(c.resets==1,"cut did not reset");
        Camera p=c.Predict(1.05);
        Check(p.location.x==2050,"post-cut camera was extrapolated");
        Camera none=CameraPredictor().Predict(1.0);
        Check(none.location.x==0&&none.fov==Camera{}.fov,"empty predictor must return Camera{}");
    }
    {   // CameraAngularCap
        CameraPredictor c;
        for(int i=0;i<4;++i){Camera k;k.fov=90;k.rotation={0,30.*i,0};c.Add(1.0+i*.01,k);}
        Camera p=c.Predict(1.03+.01);
        Check(Close(p.rotation.y,90+15,1e-6),"angular speed not capped");
        Check(c.capped==1,"cap not counted");
    }
    {   // pitch bounded near the look-up limit
        CameraPredictor c;
        for(int i=0;i<4;++i){Camera k;k.fov=90;k.rotation={80.+3.*i,0,0};c.Add(1.0+i*.01,k);}
        Camera p=c.Predict(1.03+.1);
        Check(p.rotation.x<=90&&p.rotation.x>=89,"predicted pitch not bounded to 90");
    }
    {   // large pitch extrapolation saturates instead of flipping hemisphere
        for(double sign:{1.,-1.}){
            CameraPredictor c;
            for(int i=0;i<4;++i){Camera k;k.fov=90;k.rotation={sign*(35.+15.*i),0,0};c.Add(1.0+i*.01,k);}
            Camera p=c.Predict(1.03+.15);
            Check(p.rotation.x==sign*90,"pitch did not saturate at 90");
        }
    }
    {   // rotation-only jump resets
        CameraPredictor c;
        Camera a;a.fov=90;Camera b=a;b.rotation.y=10;Camera cut=a;cut.rotation.y=70;
        c.Add(1.0,a);c.Add(1.01,b);c.Add(1.02,cut);
        Check(c.resets==1,"rotation-only jump did not reset");
        Camera p=c.Predict(1.05);
        Check(p.rotation.y==70&&p.location.x==0,"post-jump camera was extrapolated");
    }
    {   // exactly one sample returns it unchanged
        CameraPredictor c;
        Camera a;a.fov=77;a.location={1,2,3};a.rotation={4,5,6};
        c.Add(1.0,a);
        Camera p=c.Predict(1.1);
        Check(p.location.x==1&&p.location.y==2&&p.location.z==3&&p.rotation.x==4&&p.rotation.y==5&&p.rotation.z==6&&p.fov==77,"single sample changed");
        Check(c.capped==0,"single sample counted as capped");
    }
    {   // motion faster than MaxSpeed between samples is a boundary, never
        // extrapolated (20000 cm/s here); span cap counted, plain prediction not
        CameraPredictor c;
        for(int i=0;i<4;++i){Camera k;k.fov=90;k.location={200.*i,0,0};c.Add(1.0+i*.01,k);}
        Camera p=c.Predict(1.03+.01);
        Check(c.resets==3&&p.location.x==600,"over-MaxSpeed camera motion was extrapolated");
        Check(c.capped==0,"reset camera counted as capped");
        CameraPredictor d;
        for(int i=0;i<4;++i){Camera k;k.fov=90;k.location={10.*i,0,0};d.Add(1.0+i*.01,k);}
        d.Predict(1.03+.01);
        Check(d.capped==0,"uncapped prediction counted");
        d.Predict(1.03+.3);
        Check(d.capped==1,"span cap not counted");
    }
    {   // duplicate / non-increasing timestamps are ignored
        CameraPredictor c;
        Camera a;a.fov=90;Camera b=a;b.location={50,0,0};Camera dup=a;dup.location={90,0,0};
        c.Add(1.0,a);c.Add(1.01,b);
        c.Add(1.01,dup);c.Add(1.0105,dup);c.Add(.9,dup);
        Camera p=c.Predict(1.02);
        Check(Close(p.location.x,100,1e-6),"bad-timestamp sample altered the fit");
    }
    {   // fast vehicle at a low game frame rate: the overlay reads the camera
        // every 5 ms but the game only moves it once per 33 ms frame, so most
        // reads repeat the previous frame and the next one jumps a full frame.
        // Repeats must be ignored, not fitted, so this is never mistaken for
        // a snap and the velocity comes out right.
        CameraPredictor c;
        const double speed=7000.,frame=1/30.;
        int frames=0;
        for(int i=0;i<60;++i){
            const double t=1.0+i*.005;
            const int f=int((t-1.0)/frame);frames=f;
            Camera k;k.fov=90;k.location={speed*f*frame,0,0};k.rotation={0,10.,0};
            c.Add(t,k);
        }
        Check(c.resets==0,"repeated game frames were mistaken for a snap");
        const double latestFrameTime=1.0+frames*frame;
        const double target=1.0+59*.005+.02;
        const Camera p=c.Predict(target);
        const double truth=speed*(target-1.0);
        Check(std::abs(p.location.x-truth)<speed*frame,"aliased camera reads gave a wrong velocity");
        (void)latestFrameTime;
        // a camera that stops still settles: repeats older than the window count
        CameraPredictor s;
        for(int i=0;i<4;++i){Camera k;k.fov=90;k.location={100.*i,0,0};s.Add(1.0+i*frame,k);}
        Camera still;still.fov=90;still.location={300,0,0};
        for(int i=1;i<=30;++i)s.Add(1.0+3*frame+i*.005,still);
        const Camera q=s.Predict(1.0+3*frame+.15+.02);
        Check(q.location.x==300,"stopped camera kept extrapolating");
        // at a high game frame rate a stop is recognised within a few frames
        CameraPredictor h;const double fast=1/144.;
        for(int i=0;i<8;++i){Camera k;k.fov=90;k.location={50.*i,0,0};h.Add(1.0+i*fast,k);}
        Camera held;held.fov=90;held.location={350,0,0};
        for(int i=1;i<=4;++i)h.Add(1.0+7*fast+i*.005,held);
        Check(h.Predict(1.0+7*fast+.02+.02).location.x==350,"stop not recognised quickly at 144 FPS");
    }
    {   // a fast flick that stops (600 deg/s, game at 60 FPS, reads every 5 ms):
        // after the stop the prediction may lead by at most one game frame,
        // and once the frame has been held 1.5 frames it must sit exactly on it.
        CameraPredictor c;const double frame=1/60.,rate=600.,stop=.2;
        double firstStopped=-1,worst=0;bool settled=true;
        for(int i=0;i<120;++i){
            const double t=1.0+i*.005;const double shown=int((t-1.0)/frame)*frame;
            Camera k;k.fov=90;k.rotation={0,rate*std::min(shown,stop),0};
            c.Add(t,k);
            if(shown<stop)continue;
            if(firstStopped<0)firstStopped=t;
            const double lead=c.Predict(t).rotation.y-rate*stop;
            worst=std::max(worst,lead);
            if(t-firstStopped>1.5*frame+.005&&std::abs(lead)>1e-9)settled=false;
        }
        // One game frame, plus one 5 ms read interval of timing uncertainty
        // (frames are only seen when a read lands on them).
        Check(worst<=rate*(frame+.005),"stopped flick drifted more than one game frame");
        Check(settled,"stopped flick did not settle on the held frame");
    }
    {   // a 3 m location snap inside one 16 ms interval (seat change, camera
        // mode switch) resets instead of streaking along the snap; prediction
        // resumes once two post-snap samples exist
        CameraPredictor c;
        const double step=.016;
        for(int i=0;i<3;++i){Camera k;k.fov=90;k.location={100.*i,0,0};c.Add(1.0+i*step,k);}
        Camera snap;snap.fov=90;snap.location={200.+300.,0,0};c.Add(1.0+3*step,snap);
        Check(c.resets==1,"camera snap under JumpDistance did not reset");
        Camera p=c.Predict(1.0+3*step+.03);
        Check(p.location.x==500,"camera extrapolated across a 3 m snap");
        Camera next;next.fov=90;next.location={600.,0,0};c.Add(1.0+4*step,next);
        p=c.Predict(1.0+4*step+.016);
        Check(c.resets==1&&Close(p.location.x,600.+6250.*.016,1e-6),"camera prediction did not resume after a snap");
    }
    std::cout<<"PASS: velocity fit, capped extrapolation, camera predictor (wrap, cut/snap reset, angular cap)\n";
}

// PredictInto: players extrapolated to a display time, skeleton moved rigidly.
inline Vector BoneOffset(size_t b){return {double(b),-double(b),90.-2.*double(b)};}
inline Player MovingPlayer(double time,bool posed,double speed=2000.){
    Player p;p.pawn=100;p.state=300;p.mesh=500;
    p.position={speed*time,50,0};
    if(posed){p.hasBones=true;p.boneValid.fill(true);for(size_t b=0;b<22;++b)p.bones[b]=p.position+BoneOffset(b);}
    return p;
}
inline Frame MovingFrame(double time,bool posed){
    Frame f;f.valid=true;f.world=1;f.local.pawn=1;f.camera.fov=90;f.captureTime=time;
    f.local.position={1000.*time,0,0};
    f.camera.location=f.local.position+Vector{0,0,170}; // the camera rides on our own character
    f.players.push_back(MovingPlayer(time,posed));
    return f;
}
inline bool SamePoint(Vector a,Vector b){return (a-b).Length()<1e-6;}
inline bool BonesAtOffsets(const Player& p,double tolerance=1e-6){
    if(!p.hasBones)return false;
    for(size_t b=0;b<22;++b){
        if(!p.boneValid[b])return false;
        const Vector d=p.bones[b]-(p.position+BoneOffset(b));
        if(d.Length()>tolerance)return false;
    }
    return true;
}

inline void PredictIntoChecks() {
    const double t0=10.0,step=.01;
    const double newest=t0+5*step;
    {   // PredictConstantVelocity
        VisualMotion m;
        for(int i=0;i<=5;++i)m.Push(MovingFrame(t0+i*step,true),t0+i*step);
        Frame out;
        const auto stats=m.PredictInto(out,newest+.005,newest+.030);
        Check(out.valid&&out.players.size()==1,"constant velocity: no player");
        const auto& p=out.players[0];
        Check(Close(p.position.x,2000.*(newest+.030),1e-6)&&Close(p.position.y,50,1e-6)&&Close(p.position.z,0,1e-6),"constant velocity: position inexact");
        Check(BonesAtOffsets(p),"constant velocity: bones lost their offsets");
        Check(Close(out.local.position.x,1000.*(newest+.030),1e-6),"constant velocity: local player not predicted");
        Check(stats.players==1&&stats.capped==0&&stats.boundaries==0,"constant velocity: stats wrong");
        Check(Close(stats.newestAgeMs,5.,1e-6),"constant velocity: newestAgeMs wrong");
    }
    {   // stepped network updates: the root only changes every third capture
        // (30 ms), so two of three captures repeat it. Prediction must follow
        // the true motion on every capture, not saw-tooth around it.
        VisualMotion m;double worst=0;
        for(int i=0;i<=30;++i){
            const double t=t0+i*step;const double updated=t0+(i/3)*3*step;
            Frame f=MovingFrame(t,true);
            const Vector moved{2000.*updated,50,0};
            for(size_t b=0;b<22;++b)f.players[0].bones[b]=moved+BoneOffset(b);
            f.players[0].position=moved;
            m.Push(std::move(f),t);
            if(i<9)continue;
            Frame out;m.PredictInto(out,t+.005,t+.010);
            worst=std::max(worst,std::abs(out.players[0].position.x-2000.*(t+.010)));
        }
        // Without repeat merging the anchor lags up to two captures (40 cm).
        Check(worst<2000.*.0205,"stepped updates: prediction saw-toothed");
    }
    {   // helicopter pilot (50 m/s) whose root and skeleton update on different
        // captures: root on every third capture, the mesh pose one capture
        // later. The skeleton must track the true pelvis, not rubber-band by a
        // whole network step (1.5 m) ahead of and behind it.
        VisualMotion m;double worst=0;const double speed=5000.;
        for(int i=0;i<=40;++i){
            const double t=t0+i*step;
            const double rootAt=t0+(i/3)*3*step;
            const double poseAt=i>=1?t0+((i-1)/3)*3*step+step:t0;
            Frame f=MovingFrame(t,true);auto& p=f.players[0];
            p.position={speed*rootAt,50,0};
            for(size_t b=0;b<22;++b)p.bones[b]=Vector{speed*poseAt,50,0}+BoneOffset(b);
            m.Push(std::move(f),t);
            if(i<12)continue;
            Frame out;m.PredictInto(out,t+.005,t+.010);
            const Vector truth=Vector{speed*(t+.010),50,0}+BoneOffset(5);
            worst=std::max(worst,(out.players[0].bones[5]-truth).Length());
        }
        Check(worst<speed*.0105,"desynced root and pose rubber-banded the skeleton");
    }
    {   // co-moving pilot (live 2026-11-24 trace): pilot and camera fly together
        // at 50 m/s, the pilot 87 cm from the camera. Capture timestamps carry
        // +-4 ms noise and the camera the frame is drawn from carries its own
        // prediction error. The drawn pilot must keep its true offset from
        // that camera, because the offset (not two separate speeds) is predicted.
        VisualMotion m;std::mt19937 random(31);double worst=0;const double speed=5000.;
        const Vector seat{68,30,-45};
        for(int i=0;i<=40;++i){
            const double truthTime=t0+i*step;
            const double stamped=truthTime+(int(random()%801)-400)/100000.;
            Frame f=MovingFrame(truthTime,true);
            f.camera.location={speed*truthTime,0,0};f.local.position=f.camera.location-Vector{0,0,170};
            auto& p=f.players[0];p.position=f.camera.location+seat;
            for(size_t b=0;b<22;++b)p.bones[b]=p.position+BoneOffset(b);
            m.Push(std::move(f),std::max(stamped,t0+i*step-.004)+1e-6*i);
            if(i<8)continue;
            const double target=truthTime+.012;
            const Vector drawnCamera=Vector{speed*target+(int(random()%801)-400)/10.,0,0};
            Frame out;m.PredictInto(out,truthTime+.002,target,&drawnCamera);
            const Vector offset=out.players[0].bones[5]-out.camera.location;
            worst=std::max(worst,(offset-(seat+BoneOffset(5))).Length());
        }
        Check(worst<1.,"co-moving pilot drifted off its seat relative to the drawn camera");
    }
    {   // camera updated at a different step of the game frame (live 2026-11-24
        // trace): our character and the pilot are consistent, but on ~30% of
        // captures the camera reading is one game frame behind them. The drawn
        // pilot must still keep its true offset from the drawn camera.
        VisualMotion m;std::mt19937 random(77);double worst=0;const double speed=5000.;
        const Vector eye{0,0,170},seat{68,30,-45};
        for(int i=0;i<=40;++i){
            const double t=t0+i*step;
            Frame f=MovingFrame(t,true);
            const Vector camera{speed*t,0,0};
            f.local.position=camera-eye;
            f.camera.location=random()%10<3?camera-Vector{speed*step,0,0}:camera; // a frame behind
            auto& p=f.players[0];p.position=camera+seat;
            for(size_t b=0;b<22;++b)p.bones[b]=p.position+BoneOffset(b);
            m.Push(std::move(f),t);
            if(i<8)continue;
            const double target=t+.012;const Vector drawn{speed*target,0,0};
            Frame out;m.PredictInto(out,t+.002,target,&drawn);
            worst=std::max(worst,(out.players[0].bones[5]-out.camera.location-(seat+BoneOffset(5))).Length());
        }
        Check(worst<1.,"camera frame lag moved the pilot off its seat");
        // Same with the lag on most captures (the majority is not the truth).
        VisualMotion mostly;worst=0;
        for(int i=0;i<=40;++i){
            const double t=t0+i*step;
            Frame f=MovingFrame(t,true);
            const Vector camera{speed*t,0,0};
            f.local.position=camera-eye;
            f.camera.location=i%3!=0?camera-Vector{speed*step,0,0}:camera; // two of every three
            auto& p=f.players[0];p.position=camera+seat;
            for(size_t b=0;b<22;++b)p.bones[b]=p.position+BoneOffset(b);
            mostly.Push(std::move(f),t);
            if(i<8)continue;
            const double target=t+.012;const Vector drawn{speed*target,0,0};
            Frame out;mostly.PredictInto(out,t+.002,target,&drawn);
            worst=std::max(worst,(out.players[0].bones[5]-out.camera.location-(seat+BoneOffset(5))).Length());
        }
        Check(worst<1.,"majority camera lag moved the pilot off its seat");
    }
    {   // our own character a frame AHEAD (live 2026-11-26 helicopter trace): the
        // camera and the passenger agree, but on ~30% of captures our character
        // already moved to the next frame (offset jumps of one frame of travel,
        // 50-90 cm at 47-78 m/s). Such a capture must not move the passenger.
        VisualMotion m;std::mt19937 random(91);double worst=0;int skipped=0;const double speed=7500.;
        m.SetFrameGrid(t0,.01); // the game's 100 FPS frame grid, as the overlay learns it live
        const Vector eye{0,0,170},seat{4,-40,-45};
        for(int i=0;i<=60;++i){
            const double t=t0+i*step;
            Frame f=MovingFrame(t,true);
            const Vector camera{speed*t,0,0};
            f.camera.location=camera;
            f.local.position=camera-eye+(random()%10<3?Vector{speed*.01,0,0}:Vector{}); // a frame ahead
            auto& p=f.players[0];p.position=camera+seat;
            for(size_t b=0;b<22;++b)p.bones[b]=p.position+BoneOffset(b);
            m.Push(std::move(f),t);
            if(i<8)continue;
            const double target=t+.012;const Vector drawn{speed*target,0,0};
            Frame out;skipped+=m.PredictInto(out,t+.002,target,&drawn).inconsistent;
            worst=std::max(worst,(out.players[0].bones[5]-out.camera.location-(seat+BoneOffset(5))).Length());
        }
        Check(worst<1.,"our character a frame ahead moved the passenger off its seat");
        Check(skipped>0,"inconsistent captures were not counted");
    }
    {   // a pilot whose position runs a frame AHEAD on some captures (live
        // 2026-11-26: 28 of 2,562 captures, all 56-113 cm ahead along the
        // flight path, never behind, isolated but several per second). A lone
        // ahead update is not a line, and two in the window used to outvote
        // four good ones as "the front line"; either must not move the pilot.
        VisualMotion m;std::mt19937 random(64);double worst=0;const double speed=7500.;
        m.SetFrameGrid(t0,.01);
        const Vector eye{0,0,170},seat{54,-17,-65};
        bool previousAhead=false;
        for(int i=0;i<=120;++i){
            const double t=t0+i*step;
            Frame f=MovingFrame(t,true);
            const Vector camera{speed*t,0,0};
            f.camera.location=camera;f.local.position=camera-eye;
            // isolated, as live (30+ ms apart): one or two in a 6-update window
            const bool ahead=i>=8&&!previousAhead&&random()%100<8;previousAhead=ahead;
            auto& p=f.players[0];p.position=camera+seat+(ahead?Vector{speed*.01,0,0}:Vector{});
            for(size_t b=0;b<22;++b)p.bones[b]=p.position+BoneOffset(b);
            m.Push(std::move(f),t);
            if(i<12)continue;
            for(double hold:{.012,.03}){
                const double target=t+hold;const Vector drawn{speed*target,0,0};
                Frame out;m.PredictInto(out,t+.002,target,&drawn);
                worst=std::max(worst,(out.players[0].bones[5]-out.camera.location-(seat+BoneOffset(5))).Length());
            }
        }
        Check(worst<5.,"a pilot running a frame ahead on some captures was drawn off its seat");
    }
    {   // the same pilot in a TURNING helicopter (live 2026-11-26, after the
        // majority-line fix): the flight path curves by several cm over the
        // fit window, so no straight pair of lines fits the world positions
        // and a lone frame-off update got through (one 92 cm jump plus a
        // phantom 7 m/s). Each capture's time stamp is also off by up to
        // +-1 ms against when it was read (7 cm of travel at this speed; live
        // steps along the path were -125/-63/-139 cm per capture), so world
        // positions never sit within a couple of cm of a line. The pilot's
        // offset from us shares that error and barely moves; that is what
        // must reject it. 72 m/s on a 250 m radius, ~20 m/s^2.
        VisualMotion m;std::mt19937 random(11);double worst=0;const double speed=7200.,radius=25000.;
        m.SetFrameGrid(t0,.01);
        const Vector eye{0,0,170},seat{27,-33,-53};
        auto path=[&](double t){const double a=speed*(t-t0)/radius;return Vector{radius*std::sin(a),radius*(1-std::cos(a)),0};};
        bool previousOff=false;
        for(int i=0;i<=120;++i){
            const double t=t0+i*.02; // ~50 Hz reads, stamped
            const double read=t+(int(random()%21)-10)/10000.; // when the game state really was
            Frame f=MovingFrame(t,true);
            const Vector camera=path(read);
            f.camera.location=camera;f.local.position=camera-eye;
            const bool off=i>=8&&!previousOff&&random()%100<8;previousOff=off;
            auto& p=f.players[0];p.position=(off?path(read+.012):camera)+seat; // a frame ahead on the curve
            for(size_t b=0;b<22;++b)p.bones[b]=p.position+BoneOffset(b);
            m.Push(std::move(f),t);
            if(i<12)continue;
            for(double hold:{.012,.03}){
                const double target=t+hold;const Vector drawn=path(target);
                Frame out;m.PredictInto(out,t+.002,target,&drawn);
                worst=std::max(worst,(out.players[0].bones[5]-out.camera.location-(seat+BoneOffset(5))).Length());
            }
        }
        Check(worst<8.,"a frame-off pilot update in a turning helicopter threw the pilot off its seat");
    }
    {   // on foot, we strafe at 3 m/s past a player standing still (live
        // 2026-11-26 video: the skeleton jumped within the body). Our own
        // character's captured position is off by up to +-2 game frames of our
        // travel against the camera (+-5 cm, trace), so placing the player
        // relative to our character moved it with that noise. A still player
        // must stay put: on foot, players are predicted in world space.
        VisualMotion m;std::mt19937 random(5);double worst=0;const double speed=300.;
        m.SetFrameGrid(t0,.01);
        const Vector eye{0,0,160},standing{700,350,0};
        for(int i=0;i<=80;++i){
            const double t=t0+i*.02;
            Frame f=MovingFrame(t,true);
            const double off=(int(random()%5)-2)*.0105; // character read up to 2 frames off
            const Vector camera{0,speed*(t-t0),160};
            f.camera.location=camera;f.local.position=Vector{0,speed*(t-t0+off),0};
            // Idle sway (aiming, breathing): never an exact repeat, so the
            // player is predicted from its history like the live gunner.
            const Vector sway{std::sin(t*6.)*1.,std::cos(t*5.)*1.,0};
            auto& p=f.players[0];p.position=standing+sway;
            for(size_t b=0;b<22;++b)p.bones[b]=p.position+BoneOffset(b);
            m.Push(std::move(f),t);
            if(i<10)continue;
            for(double hold:{.012,.03}){
                const double target=t+hold;const Vector drawn{0,speed*(target-t0),160};
                Frame out;m.PredictInto(out,t+.002,target,&drawn);
                worst=std::max(worst,(out.players[0].bones[5]-(standing+BoneOffset(5))).Length());
            }
        }
        Check(worst<2.5,"our own movement on foot moved a player standing still");
    }
    {   // a seated passenger whose skeleton lags a frame on some captures and
        // whose pose goes unread for up to 60 ms at a time (live 2026-11-26: a
        // seat-mate drawn drifting 6.6 cm per frame toward the camera, a
        // phantom 3-6 m/s relative velocity from a short, irregular pose
        // history with a frame-off update in it). The drawn frame may be up to
        // 60 ms past the newest pose.
        VisualMotion m;std::mt19937 random(23);double worst=0;const double speed=7500.;
        m.SetFrameGrid(t0,.01);
        const Vector eye{0,0,170},seat{-11,72,-60};
        for(int i=0;i<=80;++i){
            const double t=t0+i*step;
            Frame f=MovingFrame(t,true);
            const Vector camera{speed*t,0,0};
            f.camera.location=camera;f.local.position=camera-eye;
            const bool behind=i>=8&&random()%10<2,unposed=i>=8&&random()%10<3;
            auto& p=f.players[0];p.position=camera+seat;
            const Vector pelvisAt=p.position-(behind?Vector{speed*.01,0,0}:Vector{});
            for(size_t b=0;b<22;++b)p.bones[b]=pelvisAt+BoneOffset(b);
            if(unposed){p.hasBones=false;p.boneValid.fill(false);}
            m.Push(std::move(f),t);
            if(i<12)continue;
            for(double hold:{.012,.04,.06}){
                const double target=t+hold;const Vector drawn{speed*target,0,0};
                Frame out;m.PredictInto(out,t+.002,target,&drawn);
                worst=std::max(worst,(out.players[0].bones[5]-out.camera.location-(seat+BoneOffset(5))).Length());
            }
        }
        Check(worst<10.,"a frame-late, sparsely posed passenger drifted off its seat");
    }
    {   // passenger updated only every other game frame (live 2026-11-24): on
        // odd frames it still holds the previous frame's position, one frame of
        // travel behind the helicopter. Captures land 1-3 frames apart, so some
        // read it stale. The drawn passenger must stay on its seat.
        VisualMotion m;double worst=0;const double speed=5000.,frame=.01;
        const Vector eye{0,0,170},seat{-33,55,-25};
        const int gaps[]={2,1,3,2,2,1,3,2,1,2,3,2};int k=0;
        for(int i=0;i<=40;++i){
            k+=i?gaps[i%12]:0;
            const double t=t0+k*frame;
            Frame f=MovingFrame(t,true);
            const Vector camera{speed*t,0,0};
            f.local.position=camera-eye;f.camera.location=camera;
            const double shownAt=t0+(k-(k%2))*frame; // even frames only
            auto& p=f.players[0];p.position=Vector{speed*shownAt,0,0}+seat;
            for(size_t b=0;b<22;++b)p.bones[b]=p.position+BoneOffset(b);
            m.Push(std::move(f),t);
            if(i<8)continue;
            const double target=t+.012;const Vector drawn{speed*target,0,0};
            Frame out;const auto stats=m.PredictInto(out,t+.002,target,&drawn);
            worst=std::max(worst,(out.players[0].bones[5]-out.camera.location-(seat+BoneOffset(5))).Length());
        }
        Check(worst<2.,"every-other-frame passenger rubber-banded");
    }
    {   // on-foot player in network steps (live 2026-11-24: the stale filter
        // dropped 6-12 good updates per frame on foot): position updates every
        // 45 ms, read every ~17 ms with jitter. Nothing may be called stale.
        VisualMotion m;std::mt19937 random(5);int stale=0;double t=t0;
        for(int i=0;i<=60;++i){
            t+=.0175+(int(random()%5)-2)/1000.;
            const double stepAt=t0+std::floor((t-t0)/.045)*.045;
            Frame f=MovingFrame(t,true);
            auto& p=f.players[0];p.position={400.*stepAt,50,0};
            for(size_t b=0;b<22;++b)p.bones[b]=p.position+BoneOffset(b);
            m.Push(std::move(f),t);
            if(i<10)continue;
            Frame out;stale+=m.PredictInto(out,t+.002,t+.012).stale;
        }
        Check(stale==0,"network-stepped updates were dropped as stale");
    }
    {   // a player who stops is not pushed along its old velocity
        VisualMotion m;
        for(int i=0;i<=5;++i)m.Push(MovingFrame(t0+i*step,true),t0+i*step);
        const Vector held=MovingPlayer(newest,true).position;
        for(int i=1;i<=8;++i){Frame f=MovingFrame(newest+i*step,true);f.players[0]=MovingPlayer(newest,true);m.Push(std::move(f),newest+i*step);}
        Frame out;const double last=newest+8*step;
        m.PredictInto(out,last+.005,last+.020);
        Check(SamePoint(out.players[0].position,held),"stopped player kept extrapolating");
        Check(BonesAtOffsets(out.players[0]),"stopped player lost bone offsets");
    }
    {   // a target in the past (negative compensation, or the game frame on
        // screen) gives the positions at that time, up to MaxBack before newest
        VisualMotion m;
        for(int i=0;i<=5;++i)m.Push(MovingFrame(t0+i*step,true),t0+i*step);
        Frame out;
        m.PredictInto(out,newest+.005,newest-.020);
        Check(out.valid&&out.players.size()==1&&Close(out.players[0].position.x,2000.*(newest-.020),1e-6),"past target not predicted back");
        Check(BonesAtOffsets(out.players[0]),"past target: bones lost their offsets");
    }
    {   // PredictRigidStalePose: only a sample 60 ms older than the newest is posed
        VisualMotion m;
        for(int i=0;i<=8;++i){const double t=t0+i*step;m.Push(MovingFrame(t,i==2),t);}
        const double last=t0+8*step;
        Frame out;
        m.PredictInto(out,last+.005,last+.030);
        Check(out.valid&&out.players.size()==1,"stale pose: no player");
        const auto& p=out.players[0];
        Check(Close(p.position.x,2000.*(last+.030),1e-6),"stale pose: position inexact");
        Check(BonesAtOffsets(p),"stale pose: bones not rigid around the predicted root");
    }
    {   // PredictTeleportIsBoundary
        VisualMotion m;
        for(int i=0;i<5;++i)m.Push(MovingFrame(t0+i*step,true),t0+i*step);
        Frame jump=MovingFrame(newest,true);
        auto& j=jump.players[0];const Vector warp{5000,0,0};
        j.position=j.position+warp;for(auto& b:j.bones)b=b+warp;
        const double jumped=j.position.x;
        m.Push(std::move(jump),newest);
        Frame out;
        const auto stats=m.PredictInto(out,newest+.005,newest+.030);
        Check(out.valid&&out.players.size()==1,"teleport: no player");
        Check(Close(out.players[0].position.x,jumped,1e-9),"teleport: velocity leaked across the jump");
        Check(BonesAtOffsets(out.players[0]),"teleport: bones lost their offsets");
        Check(stats.boundaries==1,"teleport: boundary not counted");
    }
    {   // PredictIdentityBoundary: mesh change in the newest sample
        VisualMotion m;
        for(int i=0;i<5;++i)m.Push(MovingFrame(t0+i*step,true),t0+i*step);
        Frame changed=MovingFrame(newest,true);changed.players[0].mesh=501;
        const double latest=changed.players[0].position.x;
        m.Push(std::move(changed),newest);
        Frame out;
        const auto stats=m.PredictInto(out,newest+.005,newest+.030);
        Check(out.valid&&out.players.size()==1,"identity: no player");
        Check(Close(out.players[0].position.x,latest,1e-9),"identity: velocity leaked across a mesh change");
        Check(stats.boundaries==1,"identity: boundary not counted");
    }
    {   // PredictCap: 400 ms ahead moves only 150 ms worth
        VisualMotion m;
        for(int i=0;i<=5;++i)m.Push(MovingFrame(t0+i*step,true),t0+i*step);
        Frame out;
        const auto stats=m.PredictInto(out,newest+.005,newest+.400);
        Check(out.valid&&out.players.size()==1,"cap: no player");
        Check(Close(out.players[0].position.x-2000.*newest,2000.*Prediction::MaxSpan,1e-6),"cap: displacement not limited to MaxSpan");
        Check(BonesAtOffsets(out.players[0]),"cap: bones lost their offsets");
        Check(stats.capped>0,"cap: not counted");
    }
    {   // unread miss in the newest capture: repaired and predicted from its own latest sample
        VisualMotion m;
        for(int i=0;i<5;++i)m.Push(MovingFrame(t0+i*step,true),t0+i*step);
        Frame miss=MovingFrame(newest,false);
        miss.unreadPlayers.push_back(miss.players[0]);miss.players.clear();
        m.Push(std::move(miss),newest);
        Frame out;
        const auto stats=m.PredictInto(out,newest+.005,newest+.030);
        Check(out.valid&&out.players.size()==1,"unread: player not repaired");
        Check(Close(out.players[0].position.x,2000.*(newest+.030),1e-6),"unread: position inexact");
        Check(BonesAtOffsets(out.players[0]),"unread: bones lost their offsets");
        Check(stats.boundaries==0,"unread: miss counted as a boundary");
    }
    {   // PredictExpiry
        VisualMotion m;
        for(int i=0;i<=5;++i)m.Push(MovingFrame(t0+i*step,true),t0+i*step);
        Frame out=MovingFrame(newest,true);
        m.PredictInto(out,newest+.80,newest+.83);
        Check(!out.valid&&out.players.empty(),"expiry: stale history still drawn");
    }
    {   // life-state change (downed, then dead) stops the walk
        for(int kind=0;kind<2;++kind){
            VisualMotion m;
            for(int i=0;i<5;++i)m.Push(MovingFrame(t0+i*step,true),t0+i*step);
            Frame changed=MovingFrame(newest,true);
            if(kind==0)changed.players[0].downed=true;else changed.players[0].dead=true;
            const double latest=changed.players[0].position.x;
            m.Push(std::move(changed),newest);
            Frame out;
            const auto stats=m.PredictInto(out,newest+.005,newest+.030);
            Check(out.valid&&out.players.size()==1&&Close(out.players[0].position.x,latest,1e-9),"life change: extrapolated across it");
            Check(stats.boundaries==1,"life change: boundary not counted");
        }
    }
    {   // missing (not unread) in an older sample stops the walk: nothing older
        // than the gap reaches the fit or the bones
        VisualMotion m;
        for(int i=0;i<=5;++i){
            const double t=t0+i*step;Frame f=MovingFrame(t,i<3);
            if(i<3){auto& p=f.players[0];const Vector off{-400,0,0};p.position=p.position+off;for(auto& b:p.bones)b=b+off;}
            if(i==3)f.players.clear();
            m.Push(std::move(f),t);
        }
        Frame out;
        const auto stats=m.PredictInto(out,newest+.005,newest+.030);
        Check(out.valid&&out.players.size()==1&&Close(out.players[0].position.x,2000.*(newest+.030),1e-6),"removal gap: fit crossed the gap");
        Check(!out.players[0].hasBones,"removal gap: pose from before the gap used");
        Check(stats.boundaries==0,"removal gap: two usable samples counted as boundary");
    }
    {   // motion source (root/type) change stops the walk
        VisualMotion m;
        auto a=std::make_shared<MotionSource>();a->root=1;a->type=2;
        auto b=std::make_shared<MotionSource>();b->root=3;b->type=2;
        for(int i=0;i<5;++i){Frame f=MovingFrame(t0+i*step,true);f.players[0].motion=a;m.Push(std::move(f),t0+i*step);}
        Frame changed=MovingFrame(newest,true);changed.players[0].motion=b;
        const double latest=changed.players[0].position.x;
        m.Push(std::move(changed),newest);
        Frame out;
        const auto stats=m.PredictInto(out,newest+.005,newest+.030);
        Check(out.valid&&out.players.size()==1&&Close(out.players[0].position.x,latest,1e-9),"source change: extrapolated across it");
        Check(stats.boundaries==1,"source change: boundary not counted");
    }
    {   // a posed sample older than a teleport never supplies bones
        VisualMotion m;
        for(int i=0;i<5;++i)m.Push(MovingFrame(t0+i*step,true),t0+i*step);
        Frame jump=MovingFrame(newest,false);
        jump.players[0].position=jump.players[0].position+Vector{5000,0,0};
        m.Push(std::move(jump),newest);
        Frame out;
        m.PredictInto(out,newest+.005,newest+.030);
        Check(out.valid&&out.players.size()==1&&!out.players[0].hasBones,"teleport: pre-jump pose used for bones");
        Check(std::none_of(out.players[0].boneValid.begin(),out.players[0].boneValid.end(),[](bool v){return v;}),"teleport: pre-jump bone validated");
    }
    {   // bone backfill: a bone invalid in the newest posed sample comes from the
        // next older posed sample, using that sample's own root offset
        VisualMotion m;
        for(int i=0;i<5;++i)m.Push(MovingFrame(t0+i*step,i==2),t0+i*step);
        Frame f=MovingFrame(newest,true);
        f.players[0].boneValid[7]=false;f.players[0].bones[7]={-9999,0,0};
        f.players[0].boneValid[12]=false;f.players[0].bones[12]={};
        m.Push(std::move(f),newest);
        Frame out;
        m.PredictInto(out,newest+.005,newest+.030);
        Check(out.valid&&out.players.size()==1,"backfill: no player");
        Check(BonesAtOffsets(out.players[0]),"backfill: missing bones not filled from the older pose");
    }
    {   // non-finite now/target: latest frame, unpredicted
        const double nan=std::numeric_limits<double>::quiet_NaN(),inf=std::numeric_limits<double>::infinity();
        const std::pair<double,double> cases[]{{newest+.005,nan},{newest+.005,inf},{newest+.005,-inf},{nan,newest+.030},{-inf,newest+.030}};
        for(const auto& [now,target]:cases){
            VisualMotion m;
            for(int i=0;i<=5;++i)m.Push(MovingFrame(t0+i*step,true),t0+i*step);
            Frame out;
            const auto stats=m.PredictInto(out,now,target);
            Check(out.valid&&out.players.size()==1&&out.players[0].position.x==2000.*newest&&out.local.position.x==1000.*newest,"non-finite: frame was predicted");
            Check(BonesAtOffsets(out.players[0],0),"non-finite: bones changed");
            Check(stats.players==0&&std::isfinite(stats.newestAgeMs),"non-finite: stats wrong");
        }
    }
    {   // a 3 m one-sample snap between 16 ms samples (vault snap, server
        // correction) is a boundary: no extrapolation along it; prediction
        // resumes from two post-snap samples
        const double s=.016,speed=6250.;const Vector snap{300,0,0};
        auto frame=[&](int i){
            const double t=t0+i*s;Frame f=MovingFrame(t,true);f.players[0]=MovingPlayer(t,true,speed);
            if(i>=4){auto& p=f.players[0];p.position=p.position+snap;for(auto& b:p.bones)b=b+snap;}
            return f;
        };
        VisualMotion m;
        for(int i=0;i<=4;++i)m.Push(frame(i),t0+i*s);
        const double t4=t0+4*s;
        Frame out;
        auto stats=m.PredictInto(out,t4+.005,t4+.030);
        Check(out.valid&&out.players.size()==1,"player snap: no player");
        Check(Close(out.players[0].position.x,speed*t4+300.,1e-6),"player snap: extrapolated across a 3 m snap");
        Check(BonesAtOffsets(out.players[0]),"player snap: bones lost their offsets");
        Check(stats.boundaries==1&&stats.capped==0,"player snap: boundary not counted");
        m.Push(frame(5),t0+5*s);
        const double t5=t0+5*s;
        stats=m.PredictInto(out,t5+.005,t5+.030);
        Check(Close(out.players[0].position.x,speed*(t5+.030)+300.,1e-6),"player snap: prediction did not resume");
        Check(BonesAtOffsets(out.players[0])&&stats.boundaries==0,"player snap: resumed prediction wrong");
    }
    {   // pose search window: a pose older than clamp(Interval()*1.5,.18,.35)
        // before the newest sample supplies no bones; one inside it does
        for(const auto& [posedAt,expectBones]:{std::pair{0,false},std::pair{12,true}}){
            VisualMotion m;
            for(int i=0;i<30;++i){const double t=t0+i*step;m.Push(MovingFrame(t,i==posedAt),t);}
            const double last=t0+29*step;
            Frame out;
            m.PredictInto(out,last+.005,last+.030);
            Check(out.valid&&out.players.size()==1&&Close(out.players[0].position.x,2000.*(last+.030),1e-6),"pose window: position inexact");
            Check(out.players[0].hasBones==expectBones,expectBones?"pose window: pose inside the window not used":"pose window: pose older than the window used");
            if(expectBones)Check(BonesAtOffsets(out.players[0]),"pose window: bones lost their offsets");
        }
    }
    {   // an unposed player's walk stops once the fit is full and the pose
        // window is exhausted instead of walking the whole history
        VisualMotion m;
        for(int i=0;i<60;++i){const double t=t0+i*step;m.Push(MovingFrame(t,false),t);}
        const double last=t0+59*step;
        Frame out;
        const auto stats=m.PredictInto(out,last+.005,last+.030);
        Check(out.valid&&out.players.size()==1&&Close(out.players[0].position.x,2000.*(last+.030),1e-6),"early stop: position inexact");
        Check(stats.walked>0&&stats.walked<=2*20,"early stop: unposed walk visited the whole history");
    }
    {   // raw radar (smoothing off): a radar-only player read on every 3rd
        // capture and unread in between must stay on the radar at its last
        // reading, not blink.
        VisualMotion m;Frame out;int shown=0,frames=0;
        for(int i=0;i<12;++i){
            const double t=50.+i*.02;
            Frame f=MovingFrame(t,false);
            Player far=MovingPlayer(t,false);far.pawn=777;far.state=7770;far.mesh=77700;far.position={30000,0,0};
            if(i%3==0)f.players.push_back(far);else f.unreadPlayers.push_back(far);
            m.Push(std::move(f),t);
            if(i<3)continue;
            ++frames;
            if(m.LatestInto(out,t+.001)&&std::any_of(out.players.begin(),out.players.end(),[](const Player& p){return p.pawn==777;}))++shown;
        }
        Check(shown==frames,"a radar-only player between its reads blinked off the raw radar");
        Check(!m.LatestInto(out,60.),"an expired history must give no raw radar frame");
    }
    std::cout<<"PASS: PredictInto constant velocity, rigid stale pose, teleport/snap/identity/life/source/removal boundaries, pose window, early walk stop, bone backfill, span cap, unread repair, expiry, non-finite times\n";
}

}
}
