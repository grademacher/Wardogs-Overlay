#pragma once
// Prediction primitives: velocity fit, capped extrapolation, camera predictor.
#include "../src/overlay/Prediction.h"
#include "OptimizationChecks.h"

namespace OptimizationTests {
namespace PredictionTests {
using namespace Wardogs;
using OptimizationTests::Check;

inline bool Close(double a,double b,double tolerance=1e-9){return std::abs(a-b)<=tolerance;}

inline void PredictionChecks() {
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
        Check(Close(Extrapolate({0,0,0},1.0,{1000,0,0},.9).x,0),"extrapolated backwards");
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
    {   // capped counts speed-cap and span-cap paths, not plain predictions
        CameraPredictor c;
        for(int i=0;i<4;++i){Camera k;k.fov=90;k.location={200.*i,0,0};c.Add(1.0+i*.01,k);}
        c.Predict(1.03+.01);
        Check(c.capped==1,"speed cap not counted");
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
    std::cout<<"PASS: velocity fit, capped extrapolation, camera predictor (wrap, cut reset, angular cap)\n";
}

}
}
