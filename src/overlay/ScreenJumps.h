#pragma once
// Diagnostic: how unevenly drawn skeletons move on screen, by distance from
// the screen center and by whether the camera is turning. Per player with a
// drawn skeleton, over three consecutive displayed frames, the jump is the
// root's screen-space second difference: 0 for a steady path, the size of a
// stall or a double step otherwise. Perspective stretches screen motion by
// about 1/cos^2 of the angle from center, so each band also reports the jump
// scaled back by cos^2: if that is flat across bands, edges only magnify the
// same unevenness; if it grows, something really differs toward the edges.
// Each jump is also split by cause: beat (this displayed frame or the one
// before repeated or skipped a game frame) or clean (two normal game steps),
// and turned back into cm at the player (removes the stretch and the player's
// distance: a near player moves more pixels for the same step).
#include "core/Reader.h"
#include "overlay/ReadChannel.h"
#include <cmath>
#include <cstdio>
#include <string>
#include <unordered_map>

namespace Wardogs {
class ScreenJumps {
    struct Track {double x1{},y1{},x2{},y2{};std::uint64_t frame{};int n{};};
    std::unordered_map<std::uint64_t,Track> tracks_;
    Vector lastRotation_{};std::uint64_t lastFrame_{};bool hasLast_{};int lastStep_{GameFrameSteps::Kind::Unknown};
public:
    static constexpr int Bands=4;               // 0-15, 15-30, 30-45, 45+ degrees
    static constexpr double BandDegrees=15;
    static constexpr double TurnDegrees=.05;    // camera rotation per displayed frame that counts as turning
    struct Band {Spread px;double corrected{},cmSum{},beatSum{},cleanSum{};int count{},beatCount{},cleanCount{};};
    Band bands[2][Bands];                       // [0 still, 1 turning][band]
    // step: this displayed frame's GameFrameSteps::Kind.
    void Observe(std::uint64_t frameIndex,const Frame& frame,double width,double height,int step=GameFrameSteps::Kind::Unknown){
        using K=GameFrameSteps::Kind;
        constexpr double rad=3.14159265358979323846/180.;
        if(!frame.valid||!(frame.camera.fov>1&&frame.camera.fov<179)){tracks_.clear();hasLast_=false;lastStep_=K::Unknown;return;}
        const ProjectionContext projection(frame.camera,width,height);
        const double focal=width/(2*std::tan(frame.camera.fov*rad/2));
        int turning=-1; // unknown without the previous displayed frame's camera
        if(hasLast_&&frameIndex==lastFrame_+1){
            double yaw=std::fmod(frame.camera.rotation.y-lastRotation_.y,360.);
            if(yaw>180)yaw-=360;else if(yaw<-180)yaw+=360;
            turning=std::hypot(yaw,frame.camera.rotation.x-lastRotation_.x)>TurnDegrees?1:0;
        }
        const bool consecutive=hasLast_&&frameIndex==lastFrame_+1;
        const int previousStep=consecutive?lastStep_:int(K::Unknown);
        const bool beat=step==K::Repeat||step==K::Skip||previousStep==K::Repeat||previousStep==K::Skip;
        const bool clean=step==K::Step&&previousStep==K::Step;
        lastRotation_=frame.camera.rotation;lastFrame_=frameIndex;hasLast_=true;lastStep_=step;
        for(const auto& p:frame.players){
            double x{},y{};
            if(!p.hasBones||!projection.Project(p.position,x,y)){tracks_.erase(p.pawn);continue;}
            auto& t=tracks_[p.pawn];
            const bool next=t.n>0&&t.frame+1==frameIndex;
            if(next&&t.n>=2&&turning>=0){
                const double jump=std::hypot(x-2*t.x1+t.x2,y-2*t.y1+t.y2);
                const double angle=std::atan(std::hypot(x-width/2,y-height/2)/focal);
                const int band=std::min(Bands-1,int(angle/rad/BandDegrees));
                const double c=std::cos(angle);
                auto& b=bands[turning][band];
                b.px.Add(jump);b.corrected+=jump*c*c;++b.count;
                b.cmSum+=jump*c*c*(p.position-frame.camera.location).Length()/focal;
                if(beat){b.beatSum+=jump;++b.beatCount;}else if(clean){b.cleanSum+=jump;++b.cleanCount;}
            }
            t.n=next?std::min(t.n+1,2):1;
            t.x2=t.x1;t.y2=t.y1;t.x1=x;t.y1=y;t.frame=frameIndex;
        }
        std::erase_if(tracks_,[&](const auto& pair){return pair.second.frame!=frameIndex;});
    }
    std::string Text() const {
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
    void Clear(){for(auto& row:bands)for(auto& b:row)b=Band{};}
};
}
