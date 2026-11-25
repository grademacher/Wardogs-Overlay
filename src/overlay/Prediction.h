#pragma once
// Prediction primitives: draw players and the camera where they will be when
// the frame reaches the screen. Pure math, no I/O.
#include "core/Reader.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <span>

namespace Wardogs::Prediction {

inline constexpr double MaxSpan=.150;
inline constexpr double MaxSpeed=15000.;
inline constexpr double MaxAngularSpeed=1500.;
inline constexpr double FitWindow=.350;
inline constexpr double JumpDistance=1000.;
inline constexpr double JumpAngle=45.;

struct TimedPosition { double time{}; Vector position; };

namespace Detail {
// Unclamped least-squares slope over up to 4 samples within FitWindow of the newest.
inline Vector Slope(std::span<const TimedPosition> newestFirst){
    if(newestFirst.size()<2)return {};
    const double newest=newestFirst[0].time;
    size_t n=0;
    for(;n<newestFirst.size()&&n<4;++n)if(newest-newestFirst[n].time>FitWindow)break;
    if(n<2)return {};
    double meanT=0;Vector mean;
    for(size_t i=0;i<n;++i){meanT+=newestFirst[i].time;mean=mean+newestFirst[i].position;}
    meanT/=double(n);mean=mean*(1./double(n));
    double denominator=0;Vector numerator;
    for(size_t i=0;i<n;++i){
        double dt=newestFirst[i].time-meanT;
        denominator+=dt*dt;
        numerator=numerator+(newestFirst[i].position-mean)*dt;
    }
    if(!(denominator>0))return {};
    return numerator*(1./denominator);
}
inline double Clamp(double v,double limit){return std::clamp(v,-limit,limit);}
}

inline Vector FitVelocity(std::span<const TimedPosition> newestFirst){
    Vector v=Detail::Slope(newestFirst);
    double length=v.Length();
    if(!(length==length))return {};
    if(length>MaxSpeed)v=v*(MaxSpeed/length);
    return v;
}

inline Vector Extrapolate(Vector latest,double latestTime,Vector velocity,double target){
    return latest+velocity*std::clamp(target-latestTime,0.,MaxSpan);
}

class CameraPredictor {
public:
    int resets{};
    mutable int capped{};

    void Add(double time,const Camera& c){
        if(count>0&&!(time-lastRead>=.001))return;
        if(count>0){
            const Sample& prev=samples[0];
            lastRead=time;
            // Same game frame read again: fitting it would alias the motion
            // into zero steps followed by whole-frame jumps (false snaps and
            // a noisy velocity in fast vehicles). Only a frame held longer
            // than the game's own frame cadence is evidence of a still camera.
            const bool repeat=c.location.x==latestRaw.location.x&&c.location.y==latestRaw.location.y&&c.location.z==latestRaw.location.z
                &&c.rotation.x==latestRaw.rotation.x&&c.rotation.y==latestRaw.rotation.y&&c.rotation.z==latestRaw.rotation.z;
            if(repeat&&time-prev.since<StillAfter())return;
            // Learn the game's frame interval from gaps between new frames.
            const double gap=time-prev.since;
            if(!repeat&&gap<=StillAfter())framePeriod=std::clamp(framePeriod*.8+gap*.2,.004,.05);
            // A move faster than MaxSpeed between consecutive samples (seat
            // change, camera-mode switch) is a snap, not motion: reset rather
            // than fit it. Speed is measured from when the previous position
            // was first seen, so a held frame re-added as "still" cannot make
            // the next real frame look instantaneous.
            const double moved=(c.location-prev.camera.location).Length();
            bool jump=moved>JumpDistance||moved/std::max(time-prev.since,.001)>MaxSpeed
                ||std::abs(std::remainder(c.rotation.x-prev.raw.x,360.))>JumpAngle
                ||std::abs(std::remainder(c.rotation.y-prev.raw.y,360.))>JumpAngle
                ||std::abs(std::remainder(c.rotation.z-prev.raw.z,360.))>JumpAngle;
            if(jump){Reset();++resets;}
        }
        // Held = the same game frame re-added after the repeat window. Location
        // AND rotation must match: standing still while turning is motion.
        const bool held=count>0&&c.location.x==latestRaw.location.x&&c.location.y==latestRaw.location.y&&c.location.z==latestRaw.location.z
            &&c.rotation.x==latestRaw.rotation.x&&c.rotation.y==latestRaw.rotation.y&&c.rotation.z==latestRaw.rotation.z;
        Sample s;s.time=time;s.since=held?samples[0].since:time;s.camera=c;s.raw=c.rotation;
        if(count>0){
            const Vector& prev=samples[0].camera.rotation;
            s.camera.rotation={prev.x+std::remainder(c.rotation.x-prev.x,360.),
                               prev.y+std::remainder(c.rotation.y-prev.y,360.),
                               prev.z+std::remainder(c.rotation.z-prev.z,360.)};
        }
        for(size_t i=samples.size()-1;i>0;--i)samples[i]=samples[i-1];
        samples[0]=s;
        count=std::min<size_t>(count+1,samples.size());
        latestRaw=c;
        lastRead=time;
    }

    Camera Predict(double target) const {
        lastSpan=0;
        if(count==0)return Camera{};
        if(count<2)return latestRaw;
        // The game has shown the same frame for longer than its own frame
        // cadence: the camera is still, so there is nothing to extrapolate.
        if(lastRead-samples[0].since>=StillAfter())return latestRaw;
        std::array<TimedPosition,4> location,rotation;
        for(size_t i=0;i<count;++i){
            location[i]={samples[i].time,samples[i].camera.location};
            rotation[i]={samples[i].time,samples[i].camera.rotation};
        }
        const double latestTime=samples[0].time;
        bool clamped=target-latestTime>MaxSpan;
        Vector velocity=Detail::Slope({location.data(),count});
        // A fit that would need clamping to MaxSpeed is not trusted: hold the
        // location still (Add already resets on per-step over-speed moves).
        if(!(velocity.Length()<=MaxSpeed)){velocity={};clamped=true;}
        Vector angular=Detail::Slope({rotation.data(),count});
        Vector limited{Detail::Clamp(angular.x,MaxAngularSpeed),Detail::Clamp(angular.y,MaxAngularSpeed),Detail::Clamp(angular.z,MaxAngularSpeed)};
        if(limited.x!=angular.x||limited.y!=angular.y||limited.z!=angular.z)clamped=true;
        if(clamped)++capped;
        // The game shows a new frame at most once per frame interval, and our
        // reads since the newest frame have kept seeing it: the screen cannot
        // be more than one frame past it, plus however long ago we last read.
        // (Extrapolating further is the drift that follows a stopped flick.)
        const double effective=std::min(target,latestTime+framePeriod+std::max(0.,target-lastRead));
        lastSpan=std::clamp(effective-latestTime,0.,MaxSpan);
        Camera out=latestRaw;
        out.location=Extrapolate(samples[0].camera.location,latestTime,velocity,effective);
        Vector r=Extrapolate(samples[0].camera.rotation,latestTime,limited,effective);
        out.rotation={std::clamp(r.x,-90.,90.),std::remainder(r.y,360.),std::remainder(r.z,360.)};
        return out;
    }

    void Reset(){count=0;latestRaw=Camera{};}
    // Diagnostics: newest stored sample time (0 when empty) and the learned
    // game frame interval.
    double LatestTime() const {return count?samples[0].time:0;}
    double FramePeriod() const {return framePeriod;}
    // Time of the newest reading accepted (repeats included); 0 when empty.
    double LastRead() const {return count?lastRead:0;}
    // Seconds the last Predict pushed the camera past its newest sample.
    double LastSpan() const {return lastSpan;}
    // 1.5x the learned game frame interval, bounded to 8..80 ms: a frame held
    // that long means the camera stopped (one late frame does not trip it).
    double StillAfter() const {return std::clamp(framePeriod*1.5,.008,.080);}

private:
    struct Sample { double time{}; double since{}; Camera camera; Vector raw; };
    std::array<Sample,4> samples{};
    size_t count{};
    Camera latestRaw{};
    double lastRead{};          // time of the newest read, repeats included
    mutable double lastSpan{};  // diagnostics for the Freshness log
    double framePeriod=1/60.;   // learned game frame interval
};

}
