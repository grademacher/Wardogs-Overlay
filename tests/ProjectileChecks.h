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

// Reference flight under the game's shell model (Offsets::ShellGravity,
// Offsets::ShellDrag), integrated finely; one sample per 10 ms, launch at the
// origin, ground at z=0.
struct Flight {std::vector<Vector> at;Vector landing{};double landingTime{};};
inline Flight MakeFlight(Vector v={15000,1000,30000}){ // ~400 m range, ~18 s, like the 405 m capture shot
    Flight f;Vector p{};double t=0;const double dt=.0005;double nextSample=0;
    while(true){
        if(t>=nextSample-1e-9){f.at.push_back(p);nextSample+=.01;}
        const double speed=v.Length();
        const Vector a{-Offsets::ShellDrag*speed*v.x,-Offsets::ShellDrag*speed*v.y,-Offsets::ShellGravity-Offsets::ShellDrag*speed*v.z};
        const Vector n{p.x+v.x*dt,p.y+v.y*dt,p.z+v.z*dt};
        if(v.z<0&&n.z<=0){const double k=p.z/(p.z-n.z);f.landing={p.x+(n.x-p.x)*k,p.y+(n.y-p.y)*k,0};f.landingTime=t+dt*k;return f;}
        p=n;v={v.x+a.x*dt,v.y+a.y*dt,v.z+a.z*dt};t+=dt;
    }
}
inline const Flight& Reference(){static const Flight f=MakeFlight();return f;}
inline ActiveProjectile Shell(Vector p,ProjectileKind kind=ProjectileKind::MortarShell){
    return {0x5000,kind,p,std::numeric_limits<float>::quiet_NaN()};}
inline std::size_t SampleAt(double t){return std::size_t(std::lround(t*100));}

inline void ShellTrackerChecks(){
    const auto& f=Reference();
    Expect(f.landingTime>15&&f.landing.x>10000,"reference flight implausible");
    {   // PredictsDragFlight: 10 s before landing, from the last half second.
        ShellTracker tracker;std::vector<ShellImpact> out;const double now=f.landingTime-10;
        for(std::size_t i=SampleAt(now-1.1);i<=SampleAt(now);++i)out=tracker.Update({Shell(f.at[i])},i*.01,0);
        Expect(out.size()==1,"PredictsDragFlight: no prediction");
        Expect((out[0].point-f.landing).Length()<300&&out[0].point.z==0,"PredictsDragFlight: impact point more than 3 m off");
        Expect(std::fabs(out[0].secondsLeft-(f.landingTime-SampleAt(now)*.01))<.2,"PredictsDragFlight: time to impact off");
        Expect(out[0].actor==0x5000,"PredictsDragFlight: actor not carried");
    }
    {   // StableUnderNoise: +-30 cm per axis; over the last 10 s,
        // consecutive predictions move at most 2 m.
        ShellTracker tracker;std::mt19937 rng(7);std::uniform_real_distribution<double> noise(-30,30);
        Vector previous{};bool have=false;double worst=0;
        for(std::size_t i=SampleAt(f.landingTime-12);i+1<f.at.size();++i){
            Vector p=f.at[i];p.x+=noise(rng);p.y+=noise(rng);p.z+=noise(rng);
            const auto out=tracker.Update({Shell(p)},i*.01,0);
            if(i*.01<f.landingTime-10||i*.01>f.landingTime-.3)continue;
            Expect(out.size()==1,"StableUnderNoise: prediction missing");
            if(have)worst=std::max(worst,(out[0].point-previous).Length());
            previous=out[0].point;have=true;
        }
        Expect(worst<=200,"StableUnderNoise: prediction jumps more than 2 m between frames");
    }
    {   // NoPredictionWhileTooFewSamples
        ShellTracker tracker;std::vector<ShellImpact> out;
        for(std::size_t i=100;i<105;++i)out=tracker.Update({Shell(f.at[i])},i*.01,0);
        Expect(out.empty(),"NoPredictionWhileTooFewSamples: predicted from 5 samples");
    }
    {   // DuplicateSamplesIgnored: each game frame read three times.
        ShellTracker tracker;std::vector<ShellImpact> out;const double now=f.landingTime-10;
        for(std::size_t i=SampleAt(now-1.1);i<=SampleAt(now);++i)
            for(int k=0;k<3;++k)out=tracker.Update({Shell(f.at[i])},i*.01+k*.003,0);
        Expect(out.size()==1&&(out[0].point-f.landing).Length()<300,"DuplicateSamplesIgnored: repeated reads skew the estimate");
    }
    {   // TrackerForgetsMissingShells
        ShellTracker tracker;
        for(std::size_t i=500;i<=560;++i)tracker.Update({Shell(f.at[i])},i*.01,0);
        tracker.Update({},5.61,0);
        std::vector<ShellImpact> out;
        for(std::size_t i=562;i<567;++i)out=tracker.Update({Shell(f.at[i])},i*.01,0);
        Expect(out.empty(),"TrackerForgetsMissingShells: history kept across a missing frame");
    }
    {   // GrenadesIgnored
        ShellTracker tracker;std::vector<ShellImpact> out;
        for(std::size_t i=500;i<=560;++i)out=tracker.Update({Shell(f.at[i],ProjectileKind::Grenade)},i*.01,0);
        Expect(out.empty(),"GrenadesIgnored: grenade got an impact prediction");
    }
    {   // PastImpactDropped: descending shell already below the ground height.
        ShellTracker tracker;std::vector<ShellImpact> out;const std::size_t end=f.at.size()-1;
        for(std::size_t i=end-60;i<=end;++i)out=tracker.Update({Shell(f.at[i])},i*.01,f.at[end-80].z);
        Expect(out.empty(),"PastImpactDropped: impact in the past shown");
    }
    std::cout<<"PASS: mortar shell drag model predicts impact point and time, steady under noise, waits for samples, ignores repeated reads, grenades and past impacts, forgets missing shells\n";
}
}
