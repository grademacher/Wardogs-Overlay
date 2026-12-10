#pragma once
// Grenade and mortar indicator: projectile index and mortar impact fit.
#include "../src/core/Projectiles.h"
#include "../src/overlay/ShellTracker.h"
#include <cmath>
#include <iostream>
#include <random>
#include <stdexcept>

namespace OptimizationTests::ProjectileTests {
using namespace Wardogs;
inline void Expect(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}

// Shell launched from the origin at (2000,0,3000) cm/s under 980 cm/s^2.
inline Vector Arc(double t){return {2000.*t,0.,3000.*t-490.*t*t};}
constexpr double ArcLanding=6000./980.;
inline ActiveProjectile Shell(Vector p,ProjectileKind kind=ProjectileKind::MortarShell){
    return {0x5000,kind,p,std::numeric_limits<float>::quiet_NaN()};}

inline void ShellTrackerChecks(){
    {   // PredictsCleanArc
        ShellTracker tracker;std::vector<ShellImpact> out;
        for(int i=0;i<=50;++i){const double t=1.0+i*.01;out=tracker.Update({Shell(Arc(t))},t,0);}
        Expect(out.size()==1,"PredictsCleanArc: no prediction");
        Expect(std::fabs(out[0].point.x-2000.*ArcLanding)<100&&std::fabs(out[0].point.y)<100&&out[0].point.z==0,"PredictsCleanArc: impact point off");
        Expect(std::fabs(out[0].secondsLeft-(ArcLanding-1.5))<.05,"PredictsCleanArc: time to impact off");
        Expect(out[0].actor==0x5000,"PredictsCleanArc: actor not carried");
    }
    {   // StableUnderNoise: +-30 cm per axis; once the 2 s window is full,
        // consecutive predictions move at most 2 m.
        ShellTracker tracker;std::mt19937 rng(7);std::uniform_real_distribution<double> noise(-30,30);
        Vector previous{};bool have=false;double worst=0;
        for(int i=0;i<=300;++i){
            const double t=.5+i*.01;Vector p=Arc(t);p.x+=noise(rng);p.y+=noise(rng);p.z+=noise(rng);
            const auto out=tracker.Update({Shell(p)},t,0);
            if(t<2.5)continue;
            Expect(out.size()==1,"StableUnderNoise: prediction missing once settled");
            if(have)worst=std::max(worst,(out[0].point-previous).Length());
            previous=out[0].point;have=true;
        }
        Expect(worst<=200,"StableUnderNoise: prediction jumps more than 2 m between frames");
    }
    {   // NoPredictionWhileTooFewSamples
        ShellTracker tracker;std::vector<ShellImpact> out;
        for(int i=0;i<5;++i){const double t=1.0+i*.05;out=tracker.Update({Shell(Arc(t))},t,0);}
        Expect(out.empty(),"NoPredictionWhileTooFewSamples: predicted from 5 samples");
    }
    {   // NoPredictionWithoutGravity
        ShellTracker tracker;std::vector<ShellImpact> out;
        for(int i=0;i<=50;++i){const double t=1.0+i*.01;out=tracker.Update({Shell({2000.*t,0,1000.-500.*t})},t,0);}
        Expect(out.empty(),"NoPredictionWithoutGravity: straight-line motion predicted");
    }
    {   // DuplicateSamplesIgnored: each game frame read three times.
        ShellTracker tracker;std::vector<ShellImpact> out;
        for(int i=0;i<=50;++i){const double t=1.0+i*.01;
            for(int k=0;k<3;++k)out=tracker.Update({Shell(Arc(t))},t+k*.003,0);}
        Expect(out.size()==1&&std::fabs(out[0].point.x-2000.*ArcLanding)<100,"DuplicateSamplesIgnored: repeated reads skew the fit");
    }
    {   // TrackerForgetsMissingShells
        ShellTracker tracker;
        for(int i=0;i<=50;++i){const double t=1.0+i*.01;tracker.Update({Shell(Arc(t))},t,0);}
        tracker.Update({},1.51,0);
        std::vector<ShellImpact> out;
        for(int i=0;i<5;++i){const double t=1.52+i*.05;out=tracker.Update({Shell(Arc(t))},t,0);}
        Expect(out.empty(),"TrackerForgetsMissingShells: history kept across a missing frame");
    }
    {   // GrenadesIgnored
        ShellTracker tracker;std::vector<ShellImpact> out;
        for(int i=0;i<=50;++i){const double t=1.0+i*.01;out=tracker.Update({Shell(Arc(t),ProjectileKind::Grenade)},t,0);}
        Expect(out.empty(),"GrenadesIgnored: grenade got an impact prediction");
    }
    {   // PastImpactDropped: ground crossed before the samples.
        ShellTracker tracker;std::vector<ShellImpact> out;
        for(int i=0;i<=50;++i){const double t=4.0+i*.01;out=tracker.Update({Shell(Arc(t))},t,Arc(3.0).z);}
        Expect(out.empty(),"PastImpactDropped: impact in the past shown");
    }
    std::cout<<"PASS: mortar shell fit predicts impact point and time, steady under noise, waits for samples and gravity, ignores repeated reads, grenades and past impacts, forgets missing shells\n";
}
}
