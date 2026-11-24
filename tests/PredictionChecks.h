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
    std::cout<<"PASS: velocity fit, capped extrapolation, camera predictor (wrap, cut reset, angular cap)\n";
}

}
}
