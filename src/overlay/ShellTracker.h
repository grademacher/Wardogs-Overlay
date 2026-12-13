#pragma once
// Mortar impact prediction (design 2026-12-10, section 4; model from the
// 2026-12-10 capture). Shells follow gravity plus quadratic air drag
// (Offsets::ShellGravity, Offsets::ShellDrag): a plain parabola was 10-110 m
// off 10 s before impact. Each shell's position and velocity are estimated
// from its last second of reads (quadratic least squares per axis), then
// the model is stepped forward until the shell comes down to the ground height.
// Shown marks (live 2026-12-10): shells come into network range mid-flight and
// the first second of estimates is unreliable, so a shell is shown only once
// tracked for a while and its estimates agree; the shown mark and countdown
// then ease toward each new estimate instead of snapping, and hold while the
// estimates disagree. A shell that hits ground above the player's height
// keeps moving a little and its estimates climb (live 2026-12-10: 9-460 s),
// so while the estimates run with the clock the countdown drifts slowly at
// most and a shell is done once it runs out. Steady estimates (a real flight)
// ease freely, so a countdown that started early catches up (review
// 2026-12-11). A shell whose position jumps farther than a shell can fly is a
// new shell on a reused address and starts a fresh track.
#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>
#include <vector>
#include "core/Projectiles.h"

namespace Wardogs {
class ShellTracker {
public:
    static constexpr double Window=1.0;      // seconds of samples kept per shell for the state estimate (0.5 s jittered >2 m under 30 cm noise)
    static constexpr int MinSamples=6;       // distinct positions before predicting
    static constexpr double MinSpan=0.3;     // seconds covered before predicting
    static constexpr double Step=0.02;       // model integration step, seconds
    static constexpr double MaxFlight=60.;   // give up stepping after this long
    static constexpr double MinTracked=1.5;  // seconds tracked before a shell is shown
    static constexpr double SettleWindow=.5; // seconds of estimates that must agree
    static constexpr double SettleSpread=1500; // cm: how far those estimates may spread
    static constexpr double Ease=.5;         // seconds: time constant of the shown mark's glide
    static constexpr double MaxGlide=5000;   // cm/s: fastest the shown mark moves
    static constexpr double ForgetAfter=.5;  // seconds unread before a shell is forgotten
    static constexpr double LandingSpread=1.;// seconds: how far those estimates' landing times may spread
    static constexpr double MaxDrift=.5;     // seconds per second: fastest the shown countdown drifts off the clock while estimates are unsteady
    static constexpr double SteadyRate=.5;   // seconds per second: a flying shell's landing estimates stay put; a stopped one's run with the clock
    static constexpr double MaxShellSpeed=50000; // cm/s: farther than this (plus ReuseSlack) between reads is another shell on a reused address
    static constexpr double ReuseSlack=10000;    // cm
    static constexpr double DoneMove=2000;       // cm: a finished shell that moves this far is a new shell

    std::vector<ShellImpact> Update(const std::vector<ActiveProjectile>& active,double time,double groundZ){
        std::vector<ShellImpact> out;
        for(const auto& p:active){
            if(p.kind!=ProjectileKind::MortarShell)continue;
            auto& track=tracks_[p.actor];
            if(!track.samples.empty()){
                // Gap since the last read (a still shell stores no new samples).
                const double gap=std::max(0.,time-track.lastSeen),jump=(p.position-track.samples.back().position).Length();
                if(jump>ReuseSlack+MaxShellSpeed*gap||(track.done&&jump>DoneMove))track=Track{};
            }
            if(track.samples.empty()){
                track.first=time;
                // The type's own flight model (a static table match on the
                // type the index stored, no name read).
                if(const auto* type=p.typeName?ClassifyProjectileType(p.typeName):nullptr){track.gravity=type->gravity;track.drag=type->drag;}
            }
            track.lastSeen=time;
            // A repeated read of the same game frame carries no new information
            // and would read as a stop: keep only the first time a position is seen.
            if(track.samples.empty()||!Same(track.samples.back().position,p.position))
                track.samples.push_back({time,p.position});
            while(!track.samples.empty()&&track.samples.back().time-track.samples.front().time>Window)
                track.samples.erase(track.samples.begin());
            ShellImpact raw;
            if(!Predict(track,time,groundZ,raw))continue;
            const double landing=time+raw.secondsLeft;
            track.recent.push_back({time,raw.point,landing});
            while(time-track.recent.front().time>SettleWindow)track.recent.erase(track.recent.begin());
            if(track.done)continue;
            const bool settled=time-track.first>=MinTracked&&Agree(track.recent),steady=Steady(track.recent);
            if(!track.shown){
                if(settled){track.shown=true;track.point=raw.point;track.landing=landing;}
            }else if(settled){
                const double dt=std::max(0.,time-track.lastEase),k=1-std::exp(-dt/Ease);
                Vector step=(raw.point-track.point)*k;
                const double length=step.Length(),cap=MaxGlide*dt;
                if(length>cap)step=step*(cap/length);
                track.point=track.point+step;
                const double drift=MaxDrift*dt,change=(landing-track.landing)*k;
                track.landing+=steady?change:std::clamp(change,-drift,drift);
            }
            track.lastEase=time;
            if(!track.shown)continue;
            if(track.landing<=time){
                // Out of time: done, unless steady estimates still have it
                // flying; then the countdown takes the estimate at once.
                if(!(settled&&steady&&landing-time>.5)){track.done=true;continue;}
                track.landing=landing;
            }
            out.push_back({p.actor,track.point,track.landing-time});
        }
        std::erase_if(tracks_,[&](const auto& t){return time-t.second.lastSeen>ForgetAfter;});
        return out;
    }
    void Clear(){tracks_.clear();}

private:
    struct Sample {double time{};Vector position{};};
    struct Estimate {double time{};Vector point{};double landing{};};
    struct Track {
        std::vector<Sample> samples;std::vector<Estimate> recent;
        double first{},lastSeen{},lastEase{},landing{};Vector point{};bool shown{},done{};
        double gravity=Offsets::ShellGravity,drag=Offsets::ShellDrag; // the shell type's flight model
    };
    std::unordered_map<std::uint64_t,Track> tracks_;

    static bool Same(Vector a,Vector b){return a.x==b.x&&a.y==b.y&&a.z==b.z;}
    // The last SettleWindow of estimates all within SettleSpread and LandingSpread of the newest.
    static bool Agree(const std::vector<Estimate>& recent){
        if(recent.empty()||recent.back().time-recent.front().time<SettleWindow*.8)return false;
        for(const auto& e:recent)
            if((e.point-recent.back().point).Length()>SettleSpread||std::fabs(e.landing-recent.back().landing)>LandingSpread)return false;
        return true;
    }
    // Landing estimates that stay put (a flying shell), not ones that run
    // with the clock (a shell sitting on the ground).
    static bool Steady(const std::vector<Estimate>& recent){
        if(recent.size()<2)return false;
        const double span=recent.back().time-recent.front().time;
        return span>.2&&std::fabs(recent.back().landing-recent.front().landing)<SteadyRate*span;
    }
    // Least squares of v against tau, degree 1 or 2: returns {c0,c1,c2}.
    template<class Get> static bool Fit(const std::vector<Sample>& s,double t0,int degree,Get get,std::array<double,3>& coef){
        const int n=degree+1;
        double m[3][4]{};
        for(const auto& sample:s){
            const double tau=sample.time-t0,v=get(sample.position);
            const double pw[3]={1.,tau,tau*tau};
            for(int r=0;r<n;++r){for(int c=0;c<n;++c)m[r][c]+=pw[r]*pw[c];m[r][n]+=pw[r]*v;}
        }
        for(int col=0;col<n;++col){
            int pivot=col;
            for(int r=col+1;r<n;++r)if(std::fabs(m[r][col])>std::fabs(m[pivot][col]))pivot=r;
            if(std::fabs(m[pivot][col])<1e-12)return false;
            if(pivot!=col)for(int c=0;c<=n;++c)std::swap(m[pivot][c],m[col][c]);
            for(int r=0;r<n;++r){
                if(r==col)continue;
                const double f=m[r][col]/m[col][col];
                for(int c=col;c<=n;++c)m[r][c]-=f*m[col][c];
            }
        }
        coef={0,0,0};
        for(int r=0;r<n;++r)coef[r]=m[r][n]/m[r][r];
        return true;
    }
    static bool Predict(const Track& track,double time,double groundZ,ShellImpact& impact){
        const auto& s=track.samples;
        if(int(s.size())<MinSamples||s.back().time-s.front().time<MinSpan)return false;
        const double t0=s.back().time;
        std::array<double,3> x{},y{},z{};
        if(!Fit(s,t0,2,[](Vector v){return v.x;},x)||!Fit(s,t0,2,[](Vector v){return v.y;},y)||!Fit(s,t0,2,[](Vector v){return v.z;},z))return false;
        Vector p{x[0],y[0],z[0]},v{x[1],y[1],z[1]};
        if(!p.Valid()||!std::isfinite(v.x)||!std::isfinite(v.y)||!std::isfinite(v.z))return false;
        double tau=0;
        while(tau<MaxFlight){
            const double speed=v.Length();
            const double k=track.drag;
            const Vector a{-k*speed*v.x,-k*speed*v.y,-track.gravity-k*speed*v.z};
            const Vector n{p.x+v.x*Step+.5*a.x*Step*Step,p.y+v.y*Step+.5*a.y*Step*Step,p.z+v.z*Step+.5*a.z*Step*Step};
            const double vz=v.z+a.z*Step;
            if(vz<0&&n.z<=groundZ){
                const double f=p.z==n.z?0.:(p.z-groundZ)/(p.z-n.z);
                const double left=tau+Step*f-(time-t0);
                if(!(left>0)||!std::isfinite(left))return false; // already at or below the ground
                impact.point={p.x+(n.x-p.x)*f,p.y+(n.y-p.y)*f,groundZ};
                impact.secondsLeft=left;
                return true;
            }
            p=n;v={v.x+a.x*Step,v.y+a.y*Step,vz};tau+=Step;
        }
        return false;
    }
};
}
