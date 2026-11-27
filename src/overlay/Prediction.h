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
// How far before the newest sample a target may lie (a negative latency
// compensation, or a target snapped back to the game frame on screen).
inline constexpr double MaxBack=.050;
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
    return latest+velocity*std::clamp(target-latestTime,-MaxBack,MaxSpan);
}

// A capture read with the game clock just before and just after it:
// Clean - both equal, so every field came from that one game frame;
// Spanned - the game started a new frame mid-read, so fields may mix two
// frames and no single timestamp is right (live 2026-11-24: stamping those
// with an in-batch clock was off by a whole frame, 1-2 m at helicopter speed);
// Unknown - a clock read failed.
enum class FrameTiming { Clean, Spanned, Unknown };
inline FrameTiming ClassifyCapture(double before,double after){
    if(!(std::isfinite(before)&&std::isfinite(after))||before<=0||after<=0)return FrameTiming::Unknown;
    return before==after?FrameTiming::Clean:FrameTiming::Spanned;
}

// Predicts when the game's next frame starts, so a capture can begin just
// after it and finish inside that frame (live 2026-11-24: with ~83 players a
// capture takes 7-8 ms against ~10 ms frames, and 45-55% of unaligned
// captures spanned a frame change and were left out). Fed the start time (on
// our clock) of each game frame a capture observed; the frame length is
// learned from the gaps between them, which span one or more frames.
class FramePacer {
public:
    void Observe(double frameStart){
        if(!std::isfinite(frameStart))return;
        if(last_>0){
            const double gap=frameStart-last_;
            if(gap>.002&&gap<.1){
                gaps_[next_]=gap;next_=(next_+1)%gaps_.size();count_=std::min(count_+1,gaps_.size());
                // Base length: the smallest recent gap is one frame; every gap
                // is a whole number of frames, so average gap/frames.
                double smallest=1e9;for(std::size_t i=0;i<count_;++i)smallest=std::min(smallest,gaps_[i]);
                double sum=0;int frames=0;
                for(std::size_t i=0;i<count_;++i){const int k=std::max(1,int(std::lround(gaps_[i]/smallest)));sum+=gaps_[i];frames+=k;}
                period_=sum/frames;
            }
        }
        if(frameStart>last_)last_=frameStart;
    }
    bool Ready() const {return count_>=8&&period_>.002;}
    double Period() const {return period_;}
    double LastStart() const {return last_;}
    // The first predicted frame start at or after notBefore, plus margin.
    double NextStart(double notBefore,double margin) const {
        if(!Ready())return notBefore;
        const double frames=std::ceil((notBefore-margin-last_)/period_);
        return last_+std::max(0.,frames)*period_+margin;
    }
private:
    std::array<double,32> gaps_{};std::size_t next_{},count_{};
    double last_{},period_{};
};

// Auto capture rate: how many game frames apart captures go, chosen from what
// captures actually cost. Every game frame when a capture plus its required
// rest fits in one frame with margin, else every second (third...) frame, kept
// steady: an irregular mix of one- and two-frame gaps (100 Hz on a full server,
// live 2026-11-26: 27-32% of captures straddled a frame change and the camera
// reads were crowded out) shows as jitter. Faster only after 2 s of clear
// slack; slower at once, and for 10 s when too many captures straddle frames.
class CaptureRhythm {
public:
    static constexpr std::size_t Window=32;
    static constexpr int MaxFrames=6;
    static constexpr double Margin=.0017;   // frame-start margin plus safety, s
    // One capture: 'busy' seconds from its start until the next may begin
    // (capture including device waits, plus the required rest); 'spanned'
    // when it straddled a game frame change.
    void Add(double busy,bool spanned){
        busy_[next_]=busy;spanned_[next_]=spanned;next_=(next_+1)%Window;count_=std::min(count_+1,Window);
    }
    // Game frames per capture for frames of 'period' s, never faster than maxHz.
    int Update(double now,double period,double maxHz){
        if(!(period>.002)||count_<8)return frames_;
        const int least=std::clamp(int(std::ceil(1./std::max(maxHz,1.)/period-1e-6)),1,MaxFrames);
        std::array<double,Window> b{};std::copy_n(busy_.begin(),count_,b.begin());
        const std::size_t k=std::min(count_-1,std::size_t(std::ceil(.9*double(count_-1))));
        std::nth_element(b.begin(),b.begin()+k,b.begin()+count_);
        const double p90=b[k];
        auto fits=[&](int n,double slack){return p90+Margin<=n*period*slack;};
        int need=least;while(need<MaxFrames&&!fits(need,1.))++need;
        int straddled=0;for(std::size_t i=0;i<count_;++i)straddled+=spanned_[i]?1:0;
        if(count_==Window&&straddled>int(Window*.15)&&frames_<MaxFrames){
            need=std::max(need,frames_+1);holdUntil_=now+10.;
            spanned_.fill(false); // judge the new rhythm on its own captures
        }
        if(need>frames_){frames_=need;lowSince_=-1;}
        else if(need<frames_&&now>=holdUntil_&&frames_-1>=least&&fits(frames_-1,.8)){
            if(lowSince_<0)lowSince_=now;
            else if(now-lowSince_>=2.){--frames_;lowSince_=-1;}
        } else lowSince_=-1;
        return frames_;
    }
    int Frames() const {return frames_;}
    // Start of the next capture: 'frames' frames after the frame the last one
    // started in, plus margin; if that leaves too little rest (before
    // 'earliest'), the first frame start after 'earliest' instead.
    static double NextStart(double captureStart,double earliest,double frameStart,double period,int frames,double margin){
        if(!(period>.002)||!(frameStart>0))return earliest;
        const double own=frameStart+std::floor((captureStart-frameStart)/period+1e-9)*period;
        const double target=own+frames*period+margin;
        if(target>=earliest-1e-9)return target;
        return frameStart+std::ceil((earliest-margin-frameStart)/period-1e-9)*period+margin;
    }
private:
    std::array<double,Window> busy_{};std::array<bool,Window> spanned_{};
    std::size_t next_{},count_{};
    int frames_=1;double holdUntil_=0,lowSince_=-1;
};

// The start of the game frame in effect at time t, on a grid of frames of
// 'period' through 'frameStart'. The game image steps once per frame, so the
// overlay predicts for that frame's start rather than a continuous t (gliding
// between frames while the game image steps showed as snapping when panning,
// live 2026-11-24). Returns t unchanged without a grid.
inline double FrameStartAtOrBefore(double t,double frameStart,double period){
    if(!(period>.002)||!(frameStart>0)||!std::isfinite(t))return t;
    return frameStart+std::floor((t-frameStart)/period+1e-9)*period;
}

// Maps the game's world clock onto our steady clock (Seconds()). Each
// observation pairs a game time G with a local time L by which that value had
// certainly been read: L - G = (frame start -> read) + (read -> L) is never
// below the true offset, so the minimum over the last Window seconds is the
// tightest estimate. A difference far from it (pause, new world, clock reset)
// restarts the estimate.
class GameClock {
public:
    static constexpr double Window=2.0,Jump=.5;
    static constexpr std::size_t MinObservations=5;
    void Observe(double game,double local){
        if(!std::isfinite(game)||!std::isfinite(local)||game<=0)return;
        const double diff=local-game;
        if(count_&&std::abs(diff-offset_)>Jump)Reset();
        history_[next_]={local,diff};next_=(next_+1)%history_.size();
        count_=std::min(count_+1,history_.size());
        offset_=diff;
        for(std::size_t i=0;i<count_;++i){
            const auto& h=history_[i];
            if(local-h.local<=Window)offset_=std::min(offset_,h.diff);
        }
    }
    bool Valid() const {return count_>=MinObservations;}
    double Offset() const {return offset_;}
    double ToLocal(double game) const {return game+offset_;}
    void Reset(){count_=next_=0;offset_=0;}
private:
    struct Observation {double local{},diff{};};
    std::array<Observation,256> history_{};
    std::size_t count_{},next_{};
    double offset_{};
};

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
        lastSpan=0;lastStill=false;lastVelocity={};lastAngular={};
        if(count==0)return Camera{};
        if(count<2)return latestRaw;
        // The game has shown the same frame for longer than its own frame
        // cadence: the camera is still, so there is nothing to extrapolate.
        if(lastRead-samples[0].since>=StillAfter()){lastStill=true;return latestRaw;}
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
        lastVelocity=velocity;lastAngular=limited;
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
    // Trace diagnostics from the last Predict: still-camera shortcut taken,
    // and the location velocity / angular rate it extrapolated with.
    bool LastStill() const {return lastStill;}
    Vector LastVelocity() const {return lastVelocity;}
    Vector LastAngular() const {return lastAngular;}
    const Camera& LatestRaw() const {return latestRaw;}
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
    mutable bool lastStill{};mutable Vector lastVelocity,lastAngular; // trace diagnostics
    double framePeriod=1/60.;   // learned game frame interval
};

}
