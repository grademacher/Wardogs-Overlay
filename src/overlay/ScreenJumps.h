#pragma once
// Diagnostic: how unevenly drawn players move on screen, by distance from the
// screen center and by whether the camera is turning. Over three consecutive
// displayed frames, the jump is a point's screen-space second difference: 0
// for a steady path, the size of a stall or a double step otherwise. Two
// points per player: the position point (actor root, which pacing and the
// fallback move skeletons by) and the pelvis bone (the drawn skeleton, built
// from the mesh). Perspective stretches screen motion by about 1/cos^2 of the
// angle from center, so each band also reports the jump scaled back by
// cos^2: if that is flat across bands, edges only magnify the same
// unevenness; if it grows, something really differs toward the edges.
// Each jump is also split by cause: beat (this displayed frame or the one
// before repeated or skipped a game frame) or clean (two normal game steps),
// and turned back into cm at the player (removes the stretch and the player's
// distance: a near player moves more pixels for the same step).
// Drift: how much the pelvis's horizontal gap to the position point changes
// from one displayed frame to the next. Near 0: the mesh moves with the root.
// Several cm: the mesh is smoothed apart from the root.
#include "core/Reader.h"
#include "overlay/ReadChannel.h"
#include <cmath>
#include <cstdio>
#include <string>
#include <unordered_map>

namespace Wardogs {
class ScreenJumps {
public:
    static constexpr int Bands=4;               // 0-15, 15-30, 30-45, 45+ degrees
    static constexpr double BandDegrees=15;
    static constexpr double TurnDegrees=.05;    // camera rotation per displayed frame that counts as turning
    static constexpr std::size_t Pelvis=5;      // bone slot
    struct Band {Spread px;double corrected{},cmSum{},beatSum{},cleanSum{};int count{},beatCount{},cleanCount{};};
    Band bands[2][Bands];                       // position point: [0 still, 1 turning][band]
    Band pelvisBands[2][Bands];                 // pelvis bone, same layout
    Spread drift;double driftSum{};             // cm per displayed frame
    double gapSum{};int gapCount{};             // horizontal pelvis-to-position gap, cm
private:
    struct Series {double x1{},y1{},x2{},y2{};int n{};};
    struct Track {Series root,pelvis;double gapX{},gapY{};bool hasGap{};std::uint64_t frame{};};
    std::unordered_map<std::uint64_t,Track> tracks_;
    Vector lastRotation_{};std::uint64_t lastFrame_{};bool hasLast_{};int lastStep_{GameFrameSteps::Kind::Unknown};
    struct Context {double width,height,focal;int turning;bool beat,clean;Vector camera;};
    static void Measure(Series& s,bool next,bool ok,double x,double y,Vector world,const Context& c,Band (&bands)[2][Bands]){
        constexpr double rad=3.14159265358979323846/180.;
        if(!ok){s=Series{};return;}
        if(next&&s.n>=2&&c.turning>=0){
            const double jump=std::hypot(x-2*s.x1+s.x2,y-2*s.y1+s.y2);
            const double angle=std::atan(std::hypot(x-c.width/2,y-c.height/2)/c.focal);
            const int band=std::min(Bands-1,int(angle/rad/BandDegrees));
            const double cos=std::cos(angle);
            auto& b=bands[c.turning][band];
            b.px.Add(jump);b.corrected+=jump*cos*cos;++b.count;
            b.cmSum+=jump*cos*cos*(world-c.camera).Length()/c.focal;
            if(c.beat){b.beatSum+=jump;++b.beatCount;}else if(c.clean){b.cleanSum+=jump;++b.cleanCount;}
        }
        s.n=next?std::min(s.n+1,2):1;
        s.x2=s.x1;s.y2=s.y1;s.x1=x;s.y1=y;
    }
    static std::string BandsText(const Band (&bands)[2][Bands]){
        std::string text;
        for(int row=0;row<2;++row){
            text+=row?" | turning:":"still:";
            for(int band=0;band<Bands;++band){
                const auto& b=bands[row][band];
                const std::string label=std::to_string(int(band*BandDegrees))+(band==Bands-1?"+":"-"+std::to_string(int((band+1)*BandDegrees)));
                char one[320];
                if(b.count)std::snprintf(one,sizeof(one)," %s deg %s [edge-corrected avg %.1f, at the player avg %.1f cm] (%d; beat %d avg %.1f px, clean %d avg %.1f px)",
                    label.c_str(),b.px.Text("px").c_str(),b.corrected/b.count,b.cmSum/b.count,b.count,
                    b.beatCount,b.beatCount?b.beatSum/b.beatCount:0.,b.cleanCount,b.cleanCount?b.cleanSum/b.cleanCount:0.);
                else std::snprintf(one,sizeof(one)," %s deg none",label.c_str());
                text+=one;
                if(band<Bands-1)text+=",";
            }
        }
        return text;
    }
public:
    // step: this displayed frame's GameFrameSteps::Kind.
    void Observe(std::uint64_t frameIndex,const Frame& frame,double width,double height,int step=GameFrameSteps::Kind::Unknown){
        using K=GameFrameSteps::Kind;
        constexpr double rad=3.14159265358979323846/180.;
        if(!frame.valid||!(frame.camera.fov>1&&frame.camera.fov<179)){tracks_.clear();hasLast_=false;lastStep_=K::Unknown;return;}
        const ProjectionContext projection(frame.camera,width,height);
        const bool consecutive=hasLast_&&frameIndex==lastFrame_+1;
        Context c{width,height,width/(2*std::tan(frame.camera.fov*rad/2)),-1,false,false,frame.camera.location};
        if(consecutive){
            double yaw=std::fmod(frame.camera.rotation.y-lastRotation_.y,360.);
            if(yaw>180)yaw-=360;else if(yaw<-180)yaw+=360;
            c.turning=std::hypot(yaw,frame.camera.rotation.x-lastRotation_.x)>TurnDegrees?1:0;
        }
        const int previousStep=consecutive?lastStep_:int(K::Unknown);
        c.beat=step==K::Repeat||step==K::Skip||previousStep==K::Repeat||previousStep==K::Skip;
        c.clean=step==K::Step&&previousStep==K::Step;
        lastRotation_=frame.camera.rotation;lastFrame_=frameIndex;hasLast_=true;lastStep_=step;
        for(const auto& p:frame.players){
            double x{},y{};
            if(!p.hasBones||!projection.Project(p.position,x,y)){tracks_.erase(p.pawn);continue;}
            auto& t=tracks_[p.pawn];
            const bool next=t.frame+1==frameIndex&&t.root.n>0;
            Measure(t.root,next,true,x,y,p.position,c,bands);
            double px{},py{};
            const bool pelvis=p.boneValid[Pelvis]&&projection.Project(p.bones[Pelvis],px,py);
            Measure(t.pelvis,next&&t.pelvis.n>0,pelvis,px,py,p.bones[Pelvis],c,pelvisBands);
            if(pelvis){
                const double gx=p.bones[Pelvis].x-p.position.x,gy=p.bones[Pelvis].y-p.position.y;
                gapSum+=std::hypot(gx,gy);++gapCount;
                if(next&&t.hasGap){const double d=std::hypot(gx-t.gapX,gy-t.gapY);drift.Add(d);driftSum+=d;}
                t.gapX=gx;t.gapY=gy;t.hasGap=true;
            }
            else t.hasGap=false;
            t.frame=frameIndex;
        }
        std::erase_if(tracks_,[&](const auto& pair){return pair.second.frame!=frameIndex;});
    }
    std::string Text() const {return BandsText(bands);}
    std::string PelvisText() const {return BandsText(pelvisBands);}
    std::string DriftText() const {
        if(!drift.Count())return "none";
        char text[160];
        std::snprintf(text,sizeof(text),"%s per displayed frame (%zu) | horizontal gap avg %.1f cm",drift.Text("cm").c_str(),drift.Count(),gapCount?gapSum/gapCount:0.);
        return text;
    }
    void Clear(){
        for(auto& row:bands)for(auto& b:row)b=Band{};
        for(auto& row:pelvisBands)for(auto& b:row)b=Band{};
        drift.Clear();driftSum=0;gapSum=0;gapCount=0;
    }
};
}
