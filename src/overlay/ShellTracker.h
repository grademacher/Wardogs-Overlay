#pragma once
// Mortar impact prediction (design 2026-12-10, section 4; model from the
// 2026-12-10 capture). Shells follow gravity plus quadratic air drag
// (Offsets::ShellGravity, Offsets::ShellDrag): a plain parabola was 10-110 m
// off 10 s before impact. Each shell's position and velocity are estimated
// from its last second of reads (quadratic least squares per axis), then
// the model is stepped forward until the shell comes down to the ground height.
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

    std::vector<ShellImpact> Update(const std::vector<ActiveProjectile>& active,double time,double groundZ){
        std::vector<ShellImpact> out;
        std::unordered_map<std::uint64_t,Track> next;
        for(const auto& p:active){
            if(p.kind!=ProjectileKind::MortarShell)continue;
            Track track;
            if(auto it=tracks_.find(p.actor);it!=tracks_.end())track=std::move(it->second);
            // A repeated read of the same game frame carries no new information
            // and would read as a stop: keep only the first time a position is seen.
            if(track.samples.empty()||!Same(track.samples.back().position,p.position))
                track.samples.push_back({time,p.position});
            while(!track.samples.empty()&&track.samples.back().time-track.samples.front().time>Window)
                track.samples.erase(track.samples.begin());
            ShellImpact impact;
            if(Predict(track,time,groundZ,impact)){impact.actor=p.actor;out.push_back(impact);}
            next.emplace(p.actor,std::move(track));
        }
        tracks_=std::move(next);
        return out;
    }
    void Clear(){tracks_.clear();}

private:
    struct Sample {double time{};Vector position{};};
    struct Track {std::vector<Sample> samples;};
    std::unordered_map<std::uint64_t,Track> tracks_;

    static bool Same(Vector a,Vector b){return a.x==b.x&&a.y==b.y&&a.z==b.z;}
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
            const Vector a{-Offsets::ShellDrag*speed*v.x,-Offsets::ShellDrag*speed*v.y,-Offsets::ShellGravity-Offsets::ShellDrag*speed*v.z};
            const Vector n{p.x+v.x*Step+.5*a.x*Step*Step,p.y+v.y*Step+.5*a.y*Step*Step,p.z+v.z*Step+.5*a.z*Step*Step};
            const double vz=v.z+a.z*Step;
            if(vz<0&&n.z<=groundZ){
                const double k=p.z==n.z?0.:(p.z-groundZ)/(p.z-n.z);
                const double left=tau+Step*k-(time-t0);
                if(!(left>0)||!std::isfinite(left))return false; // already at or below the ground
                impact.point={p.x+(n.x-p.x)*k,p.y+(n.y-p.y)*k,groundZ};
                impact.secondsLeft=left;
                return true;
            }
            p=n;v={v.x+a.x*Step,v.y+a.y*Step,vz};tau+=Step;
        }
        return false;
    }
};
}
