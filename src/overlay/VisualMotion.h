#pragma once
#include "core/Reader.h"
#include "overlay/Prediction.h"
#include <deque>
#include <memory>
#include <iterator>
#include <limits>

// Render-only smoothing. Positions interpolate between real capture samples
// only — no prediction, no resurrecting missing actors, and no feeding
// held/interpolated bones into the input path. Bones may additionally
// extrapolate <=150 ms (displacement-capped) from the last two posed samples
// while waiting for the next pose under the reader's budget rotation.
namespace Wardogs {
// players: roster players predicted; capped: span > MaxSpan, or a fit over
// MaxSpeed (held at zero velocity); boundaries: walk stopped at a teleport,
// snap or identity boundary with fewer than 2 usable samples; newestAgeMs:
// now - newest sample; walked: history samples visited by all walks (local
// player included).
// fromLocal/eye: whether players were placed relative to our own character,
// and the median camera-minus-character offset used.
struct PredictStats { int players{}, capped{}, boundaries{}; double newestAgeMs{}; int walked{}; bool fromLocal{}; Vector eye; int stale{}; int inconsistent{}; }; // stale: updates left out as a frame behind their path
// Live-test trace of one player's prediction internals (2026-11-24 helicopter
// rubber-banding hunt). Filled only for the pawn PredictInto is asked to trace.
struct PlayerTrace {
    bool found{},posed{},anchored{},boundary{},pelvisBroken{},untrusted{};
    int rootUpdates{},pelvisUpdates{};
    double rootTime{},pelvisTime{},rootSeen{},pelvisSeen{}; // newest update's first-seen and newest sample times
    Vector rawRoot,rawPelvis,rootVelocity,pelvisVelocity,pelvisSlope,predictedRoot,predictedPelvis;
    // Which captures the drawn skeleton came from (0 = none) and the life state
    // drawn: a downed player drawn standing (live 2026-11-26) shows as a pose
    // time from before it went down, or as a downed flag that flickers.
    double posedTime{},backfillTime{};bool downed{},dead{};
};
class PlaybackClock {
    double target_{},last_{};std::uint64_t world_{},pawn_{};
public:
    double Advance(double now,double delay,std::uint64_t world,std::uint64_t pawn) {
        const double desired=now-delay;
        if(!last_||now<=last_||now-last_>.5||world!=world_||pawn!=pawn_) target_=desired;
        else {
            const double dt=now-last_;
            // A larger jitter buffer must not stop the playback clock dead.
            // Gradually change its speed while keeping forward motion.
            const double error=desired-(target_+dt);
            target_+=dt*std::clamp(1.0+error*3.0,.80,1.15);
        }
        last_=now;world_=world;pawn_=pawn;return target_;
    }
};
class VisualMotion {
    struct Sample {
        double time;Frame frame;
        std::unordered_map<std::uint64_t,std::size_t> index;
        const Player* Find(const Player& player) const {
            auto it=index.find(player.pawn);
            if(it==index.end()) return nullptr;
            const auto& other=frame.players[it->second];
            return Same(other,player)?&other:nullptr;
        }
    };
    // Immutable shared samples make copying history cheap and permit interpolation
    // outside the publication mutex without racing the reader.
    std::deque<std::shared_ptr<const Sample>> samples_;
    double interval_{};
    double clockOffset_=std::numeric_limits<double>::quiet_NaN();
    double frameStart_{},framePeriod_{};
    void UpdateInterval() {
        // Timing changes only when history changes, not on every rendered frame
        // or every attempt to repair a player's bones. Preserve the old window
        // and percentile calculation exactly, without a heap allocation.
        std::array<double,16> intervals{};
        size_t count=0;
        for(size_t i=samples_.size()>16?samples_.size()-16:1;i<samples_.size();++i){
            const double dt=samples_[i]->time-samples_[i-1]->time;
            if(dt>0&&dt<=.5)intervals[count++]=dt;
        }
        std::sort(intervals.begin(),intervals.begin()+count);
        interval_=count?intervals[size_t((count-1)*.9)]:0;
    }
    static Vector Lerp(Vector a,Vector b,double t) {return a+(b-a)*t;}
    static double Angle(double a,double b,double t) {return a+std::remainder(b-a,360.0)*t;}
    static bool Same(const Player& a,const Player& b) {
        return a.pawn==b.pawn&&a.state==b.state&&a.mesh==b.mesh&&a.dead==b.dead&&a.downed==b.downed;
    }
    static bool SameSource(const std::shared_ptr<const MotionSource>& a,const std::shared_ptr<const MotionSource>& b) {
        return (!a&&!b)||(a&&b&&a->root==b->root&&a->type==b->type);
    }
    // Exactly the same position: the game has not updated it between captures.
    static bool SamePosition(Vector a,Vector b) {return a.x==b.x&&a.y==b.y&&a.z==b.z;}
    // A player's newest position held longer than this (and 1.5x its own
    // update interval) is treated as stopped.
    static constexpr double HoldStill=.030;
    // Newest captures whose camera-to-character offset is median-filtered.
    static constexpr std::size_t EyeSamples=7;
    static constexpr double OnFootSpeed=800.; // our own speed (cm/s) below which players are predicted in world space
    // Distinct updates kept per point (the velocity fit uses the newest 4 of
    // the fresh ones; the stale filter judges all 6: with only 4 it misjudged
    // a helicopter passenger on ~2% of frames, live 2026-11-24).
    static constexpr std::size_t HistoryUpdates=6;
    // A position held longer than this across captures arrived in a network
    // step (on foot); every-other-frame staleness holds at most about a frame.
    static constexpr double SteppedHold=.025;
    // One point's recent history for prediction, built walking newest->oldest.
    // Other players' positions update at the game's network rate (~20-25 Hz,
    // live 2026-11-24), slower than our captures, so most captures repeat the
    // last update exactly: repeats merge into one entry timestamped when that
    // position was first seen (fitting them would alternate stale anchors and
    // double steps). The root and the skeleton (pelvis) each keep their own,
    // because they update on different captures (live 2026-11-24).
    struct MergedFit {
        std::array<Prediction::TimedPosition,HistoryUpdates> fit{};std::size_t count=0;double newestSeen=-1;
        // False at a boundary: a jump, or a snap faster than MaxSpeed between
        // consecutive updates (seat change, vault snap, server correction).
        // Update speed is distance over the gap between the two updates'
        // first sightings, known once an even older update (or the end of the
        // walk) closes the older one. Dividing by the capture interval instead
        // made a 50 m/s helicopter's normal network step look like a snap.
        // relative: the same point minus that capture's own camera location.
        // Both come from one clean game frame, so their difference is exact;
        // predicting it directly keeps co-moving players (a pilot beside you)
        // locked, where predicting player and camera separately let two noisy
        // speed estimates disagree by 30 cm-1.5 m at helicopter speed (trace,
        // live 2026-11-24). A repeat keeps the oldest sighting's offset, as it
        // keeps the oldest sighting's time.
        std::array<Prediction::TimedPosition,HistoryUpdates> rel{};
        // Newest sighting of each update (walking newest->oldest, the first
        // one met); with the first sighting in fit[].time this is how long the
        // game held that position across our captures.
        std::array<double,HistoryUpdates> lastSeen{};
        bool Add(double time,Vector position,Vector relative){
            if(newestSeen<0)newestSeen=time;
            if(count&&SamePosition(position,fit[count-1].position)){fit[count-1].time=time;rel[count-1]={time,relative};return true;}
            if(!Finish())return false;
            if(count&&(relative-rel[count-1].position).Length()>Prediction::JumpDistance)return false;
            if(count<fit.size()){rel[count]={time,relative};lastSeen[count]=time;fit[count++]={time,position};}
            return true;
        }
        // Arrived in network steps: some update was held across captures for
        // longer than a frame or two. The stale filter does not apply (the
        // irregular first-sighting times of stepped updates mimic staleness).
        bool Stepped() const {
            for(std::size_t i=0;i<count;++i)if(lastSeen[i]-fit[i].time>SteppedHold)return true;
            return false;
        }
        // Validates the newest pair whose older update is closed; drops the
        // older one and returns false when it was a snap. Judged on the
        // camera-relative offset (what moves on screen): a seat change or a
        // camera cut is a snap, a co-passenger flying with you at 50 m/s is not
        // (judging world speed tripped on timestamp noise at vehicle speed).
        bool Finish(){
            if(count<2)return true;
            const auto& newer=rel[count-2];const auto& older=rel[count-1];
            const double gap=newer.time-older.time;
            if(gap>0&&(newer.position-older.position).Length()<=Prediction::MaxSpeed*gap)return true;
            --count;return false;
        }
        // Held clearly longer than its own update interval: it has stopped.
        bool Held() const {
            if(count<2)return false;
            const double interval=(fit[0].time-fit[count-1].time)/double(count-1);
            return newestSeen-fit[0].time>std::max(interval*1.5,HoldStill);
        }
        // Where to draw this point at 'target', given where the camera will be
        // ('camera': the camera location the frame is projected from). A moving
        // point is predicted as camera + its offset from the camera; a stopped,
        // single-update or untrusted one stays at its newest world position.
        Vector PredictAt(double target,Vector camera,bool& untrusted,bool& relative,int* stale=nullptr) const {
            untrusted=false;relative=false;
            if(count<2||Held())return fit[0].position;
            // Stale updates: some actors are updated only every other game
            // frame (live 2026-11-24: a helicopter passenger held its previous
            // position on alternate frames, one frame of travel behind the
            // helicopter). Fresh updates lie on the point's real path; stale
            // ones lie on the same path one frame (3-25 ms) behind. So the
            // speed is the one that puts every update on one of two parallel
            // lines (a fitted line through all of them is tilted by the stale
            // ones). If some speed puts every update on one line, nothing is
            // stale. The line holding more updates is the real path: a
            // minority behind it is stale, a minority AHEAD of it ran a frame
            // early (live 2026-11-26: a pilot riding a network-smoothed
            // helicopter was a frame ahead on ~1% of captures, never behind; a
            // lone ahead update was never filtered and two outvoted four good
            // ones). A tie goes to the front line (alternate-frame staleness).
            std::array<Prediction::TimedPosition,HistoryUpdates> kept=rel;std::size_t n=count;
            // Riding with us at vehicle speed: the offset from our reference
            // barely moves, while world positions scatter by several cm (time
            // stamps off by ~1 ms are 7 cm at 72 m/s, and a turning path
            // curves), so the line test below finds no lines and filters
            // nothing (live 2026-11-26: one 92 cm frame-off pilot update got
            // through after the majority-line fix). When all but at most two
            // offsets sit within 15 cm of their median, the rest are frame-off
            // updates. Only above 15 m/s: on foot a player starting to move
            // must never be held back as an outlier.
            bool coMoving=false;
            if(count>=4&&Prediction::Detail::Slope({fit.data(),count}).Length()>1500.){
                std::array<double,HistoryUpdates> xs{},ys{},zs{};
                for(std::size_t q=0;q<count;++q){xs[q]=rel[q].position.x;ys[q]=rel[q].position.y;zs[q]=rel[q].position.z;}
                auto middle=[&](std::array<double,HistoryUpdates>& v){std::nth_element(v.begin(),v.begin()+count/2,v.begin()+count);return v[count/2];};
                const Vector median{middle(xs),middle(ys),middle(zs)};
                std::size_t inliers=0;for(std::size_t q=0;q<count;++q)if((rel[q].position-median).Length()<=15.)++inliers;
                if(inliers>=3&&inliers+2>=count){
                    coMoving=true;
                    if(inliers<count){
                        std::size_t m=0;for(std::size_t q=0;q<count;++q)if((rel[q].position-median).Length()<=15.)kept[m++]=rel[q];
                        n=m;if(stale)*stale+=int(count-m);
                    }
                }
            }
            if(!coMoving&&count>=3&&!Stepped()){
                const Vector travel=Prediction::Detail::Slope({fit.data(),count});
                const double speed=travel.Length();
                if(speed>100.){
                    const Vector forward=travel*(1./speed);
                    constexpr double OnLine=2.,Behind=5.,MinLag=.003,MaxLag=.025;
                    std::array<double,HistoryUpdates> s{};for(std::size_t i=0;i<count;++i)s[i]=fit[i].position.Dot(forward);
                    bool oneLine=false;int bestFresh=0;std::array<bool,HistoryUpdates> fresh{}; // fresh: on the real path
                    for(std::size_t i=0;i<count&&!oneLine;++i)for(std::size_t j=i+1;j<count&&!oneLine;++j){
                        const double dt=fit[j].time-fit[i].time;if(std::abs(dt)<1e-6)continue;
                        const double rate=(s[j]-s[i])/dt;if(rate<=0)continue;
                        // Intercept of each update on a line of this speed.
                        std::array<double,HistoryUpdates> c{};double top=-1e300;
                        for(std::size_t q=0;q<count;++q){c[q]=s[q]-rate*fit[q].time;top=std::max(top,c[q]);}
                        std::array<bool,HistoryUpdates> on{};int up=0;double lowTop=-1e300,lowBottom=1e300;
                        for(std::size_t q=0;q<count;++q){
                            if(c[q]>=top-OnLine){on[q]=true;++up;}
                            else {lowTop=std::max(lowTop,c[q]);lowBottom=std::min(lowBottom,c[q]);}
                        }
                        if(up==int(count)){oneLine=true;break;}
                        const double gap=top-lowTop,lag=gap/rate;
                        if(lowTop-lowBottom>OnLine||gap<Behind||lag<MinLag||lag>MaxLag)continue;
                        const int low=int(count)-up;
                        const bool frontReal=up>=low;
                        const int real=frontReal?up:low;
                        // The pair setting this speed must lie on the real path.
                        if(real<2||on[i]!=frontReal||on[j]!=frontReal)continue;
                        if(real>bestFresh){bestFresh=real;for(std::size_t q=0;q<count;++q)fresh[q]=on[q]==frontReal;}
                    }
                    if(!oneLine&&bestFresh>=2){
                        std::size_t m=0;for(std::size_t q=0;q<count;++q)if(fresh[q])kept[m++]=rel[q];
                        n=m;if(stale)*stale+=int(count-m);
                    }
                }
            }
            const Vector offset=Prediction::Detail::Slope({kept.data(),n});
            if(!(offset.Length()<=Prediction::MaxSpeed)){untrusted=true;return fit[0].position;}
            relative=true;
            return camera+Prediction::Extrapolate(kept[0].position,kept[0].time,offset,target);
        }
        bool Full(double time) const {return count&&(count==fit.size()||fit[0].time-time>Prediction::FitWindow);}
        // Velocity of the newest update; zero when the fit would need clamping
        // to MaxSpeed (untrusted) or the point has been held clearly longer
        // than its own update interval (stopped).
        Vector Velocity(bool& untrusted) const {
            Vector velocity=Prediction::Detail::Slope({fit.data(),count});
            untrusted=!(velocity.Length()<=Prediction::MaxSpeed);
            if(untrusted)return {};
            if(count>=2){
                const double interval=(fit[0].time-fit[count-1].time)/double(count-1);
                if(newestSeen-fit[0].time>std::max(interval*1.5,HoldStill))return {};
            }
            return velocity;
        }
    };
    // Adaptive expiry shared by Latest, SampleInto and PredictInto.
    double AdaptiveExpiry() const {return std::clamp(interval_*4,.35,.75);}
    // Repair explicit per-actor read failures from ORIGINAL samples only.
    // A successful frame omitting an actor is a removal, not a read failure.
    void RepairUnread(Frame& out,const Sample& latest,double now,double window) const {
        for(const auto& missing:latest.frame.unreadPlayers) {
            for(auto i=samples_.rbegin();i!=samples_.rend();++i) {
                if(now-(*i)->time>window)break;
                auto found=(*i)->index.find(missing.pawn);
                if(found!=(*i)->index.end()) {
                    const auto& old=(*i)->frame.players[found->second];
                    if(Same(old,missing)&&SameSource(old.motion,missing.motion))out.players.push_back(old);
                    break;
                }
                if(std::none_of((*i)->frame.unreadPlayers.begin(),(*i)->frame.unreadPlayers.end(),[&](const Player& p){return p.pawn==missing.pawn&&p.state==missing.state&&p.mesh==missing.mesh;}))break;
            }
        }
    }
public:
    void Clear() {samples_.clear();interval_=0;}
    void Push(Frame frame,double time) {
        // A failed read is not a new sample and must not renew its timestamp.
        // SampleAt expires the last successful sample even under repeated misses.
        if(!frame.valid) {if(frame.resetVisual)Clear();return;}
        if(!samples_.empty()&&(frame.world!=samples_.back()->frame.world||frame.local.pawn!=samples_.back()->frame.local.pawn||time<=samples_.back()->time||time-samples_.back()->time>.5)) Clear();
        auto sample=std::make_shared<Sample>();sample->time=time;sample->frame=std::move(frame);
        sample->index.reserve(sample->frame.players.size());
        for(std::size_t i=0;i<sample->frame.players.size();++i) sample->index.emplace(sample->frame.players[i].pawn,i);
        samples_.push_back(std::move(sample));
        while(samples_.size()>128 || (!samples_.empty()&&time-samples_.front()->time>1.0)) samples_.pop_front();
        UpdateInterval();
    }
    double Interval() const {return interval_;}
    // Game clock -> steady clock offset used to stamp the samples (NaN while
    // not established). The render thread stamps live camera reads with it so
    // camera and players share one time base.
    void SetClockOffset(double offset) {clockOffset_=offset;}
    double ClockOffset() const {return clockOffset_;}
    // Game frame grid (newest observed frame start on our clock, frame length;
    // 0 while unknown) for predicting to the game frame on screen.
    void SetFrameGrid(double lastStart,double period) {frameStart_=lastStart;framePeriod_=period;}
    double FrameStartAtOrBefore(double t) const {return Prediction::FrameStartAtOrBefore(t,frameStart_,framePeriod_);}
    void FrameGrid(double& start,double& period) const {start=frameStart_;period=framePeriod_;}
    // Newest capture and its sample time (nullptr when empty). The camera
    // block read in every capture also feeds the render-side camera predictor.
    const Frame* Newest(double& time) const {
        if(samples_.empty())return nullptr;
        time=samples_.back()->time;return &samples_.back()->frame;
    }
    // Borrow only while this immutable render snapshot remains alive. No
    // interpolation or recovery of missing players is performed for raw radar.
    const Frame* Latest(double now) const {
        if(!std::isfinite(now)||samples_.empty())return nullptr;
        const double age=now-samples_.back()->time;
        if(age<0||age>AdaptiveExpiry())return nullptr;
        return &samples_.back()->frame;
    }
    // The newest frame for the raw (unsmoothed) radar, with players listed as
    // unread restored from their last reading: radar-only players are read on
    // every 3rd capture only (MotionReader), and must not blink in between.
    // False when there is no live history. 'out' keeps its capacity.
    bool LatestInto(Frame& out,double now) const {
        const auto* latest=Latest(now);
        if(!latest)return false;
        out=*latest;
        RepairUnread(out,*samples_.back(),now,AdaptiveExpiry());
        return true;
    }
    double Delay(double minimum,bool adaptive) const {
        minimum=std::clamp(minimum,0.0,.06);
        return adaptive?std::max(minimum,std::min(.45,Interval()*1.15+.002)):minimum;
    }
    std::pair<std::uint64_t,std::uint64_t> Identity() const {
        return samples_.empty()?std::pair<std::uint64_t,std::uint64_t>{}:std::pair{samples_.back()->frame.world,samples_.back()->frame.local.pawn};
    }
    // Reusable-output variant for the render loop: assigning into a caller-owned
    // frame retains roster/bone vector capacity across frames instead of
    // allocating a fresh ~100-player frame every rendered frame. Every path
    // fully overwrites 'out'; the expiry path matches Frame{} exactly.
    void SampleInto(Frame& out,double now,double delay,bool adaptive=false,double playbackTime=-1) const {
        // Increased expiry: when DMA stalls for a short moment we still want
        // to show the last known positions rather than blanking ESP entirely.
        const double expiry=adaptive?AdaptiveExpiry():.20;
        if(samples_.empty()||now-samples_.back()->time>expiry){out=Frame{};return;}
        out=samples_.back()->frame;
        RepairUnread(out,*samples_.back(),now,adaptive?expiry:.25);

        // Repair transient bone misses on currently present, fresh actors.
        // Extended search window .08->.18: when DMA stalls briefly we can
        // back-fill missing bones from slightly older samples.
        for(auto& player:out.players) if(!std::all_of(player.boneValid.begin(),player.boneValid.end(),[](bool b){return b;})) {
            for(auto i=samples_.rbegin();i!=samples_.rend();++i) {
                if(now-(*i)->time>(adaptive?std::clamp(Interval()*1.5,.18,.35):.18)) break;
                auto old=(*i)->Find(player);
                if(!old) break;
                auto delta=player.position-old->position;
                if(delta.Length()>350) break;
                for(size_t bone=0;bone<22;++bone) if(!player.boneValid[bone]&&old->boneValid[bone]) {
                    player.bones[bone]=old->bones[bone]+delta;player.boneValid[bone]=true;
                }
                if(std::all_of(player.boneValid.begin(),player.boneValid.end(),[](bool b){return b;})) break;
            }
            player.hasBones=player.boneValid[0]&&player.boneValid[1]&&player.boneValid[2]&&player.boneValid[5];
        }
        delay=Delay(delay,adaptive);
        if(delay<=0||samples_.size()<2) return;
        const double target=playbackTime>=0?playbackTime:now-delay;
        auto beforeIt=samples_.begin(),afterIt=std::prev(samples_.end());
        for(auto it=samples_.begin();it!=samples_.end();++it) {
            if((*it)->time<=target) beforeIt=it;
            if((*it)->time>=target) {afterIt=it;break;}
        }
        const Sample* before=beforeIt->get();const Sample* after=afterIt->get();
        const double dt=after->time-before->time;
        if(dt<=0||dt>(adaptive?.5:.1)) return;
        const auto& a=before->frame;const auto& b=after->frame;
        // Teleports and camera cuts must snap rather than streak across the screen.
        if((b.camera.location-a.camera.location).Length()>1000 ||
            std::abs(std::remainder(b.camera.rotation.y-a.camera.rotation.y,360.0))>45 ||
            std::abs(b.camera.rotation.x-a.camera.rotation.x)>45 || std::abs(b.camera.fov-a.camera.fov)>20) return;
        const double t=std::clamp((target-before->time)/dt,0.0,1.0);
        // Camera and actors must share the playback timestamp. Combining a
        // stepped latest camera with interpolated actors makes projected ESP
        // jump on every capture even when world-space motion is smooth.
        {
            out.camera.location=Lerp(a.camera.location,b.camera.location,t);
            out.camera.rotation={Angle(a.camera.rotation.x,b.camera.rotation.x,t),Angle(a.camera.rotation.y,b.camera.rotation.y,t),Angle(a.camera.rotation.z,b.camera.rotation.z,t)};
            out.camera.fov=float(a.camera.fov+(b.camera.fov-a.camera.fov)*t);
            out.local.position=Lerp(a.local.position,b.local.position,t);
        }
        for(auto& player:out.players) {
            // A single actor's failed sample must not bypass interpolation and
            // jump straight to its latest position. Bridge explicit read misses
            // only; removals and identity/life changes remain hard boundaries.
            auto endpoint=[&](auto start,bool backwards)->const Sample* {
                auto it=start;
                while(it!=samples_.end()){
                    const auto& sample=**it;
                    if(std::abs(sample.time-(*start)->time)>(adaptive?.35:.1))return nullptr;
                    if(auto found=sample.Find(player))return SameSource(found->motion,player.motion)?&sample:nullptr;
                    const bool missed=std::any_of(sample.frame.unreadPlayers.begin(),sample.frame.unreadPlayers.end(),[&](const Player& missing){return Same(missing,player)&&SameSource(missing.motion,player.motion);});
                    if(!missed)return nullptr;
                    if(backwards){if(it==samples_.begin())break;--it;}else ++it;
                }
                return nullptr;
            };
            const auto ps=endpoint(beforeIt,true),qs=endpoint(afterIt,false);
            if(!ps||!qs)continue;
            auto p=ps->Find(player),q=qs->Find(player);
            const double playerDt=qs->time-ps->time;
            if(playerDt<=0||playerDt>(adaptive?.5:.1)||(q->position-p->position).Length()>1000)continue;
            const double playerT=std::clamp((target-ps->time)/playerDt,0.,1.);
            auto root=Lerp(p->position,q->position,playerT);
            auto shift=root-player.position;
            // Pose-aware bone endpoints. The reader re-poses players on a budget
            // rotation, so the capture samples bracketing the playback target
            // usually lack this player's bones; requiring them there leaves the
            // skeleton rigidly following the root. Walk to this player's own
            // posed samples on each side of the target instead, bridging read
            // misses and unposed captures; removals and identity/life changes
            // remain hard boundaries. Returns samples_.end() when none.
            auto posedEndpoint=[&](auto start,bool backwards){
                auto it=start;
                for(int steps=0;steps<48;++steps) {
                    const auto& sample=**it;
                    if(std::abs(sample.time-(*start)->time)>(adaptive?.75:.3))return samples_.end();
                    if(auto found=sample.Find(player)) {
                        if(!SameSource(found->motion,player.motion))return samples_.end();
                        if(found->hasBones)return it;
                    } else {
                        const bool missed=std::any_of(sample.frame.unreadPlayers.begin(),sample.frame.unreadPlayers.end(),[&](const Player& missing){return Same(missing,player)&&SameSource(missing.motion,player.motion);});
                        if(!missed)return samples_.end();
                    }
                    if(backwards){if(it==samples_.begin())break;--it;}else{++it;if(it==samples_.end())break;}
                }
                return samples_.end();
            };
            const auto boneBeforeIt=posedEndpoint(beforeIt,true),boneAfterIt=posedEndpoint(afterIt,false);
            const Sample* boneBefore=boneBeforeIt!=samples_.end()?boneBeforeIt->get():nullptr;
            const Sample* boneAfter=boneAfterIt!=samples_.end()?boneAfterIt->get():nullptr;
            const Player* bp=boneBefore?boneBefore->Find(player):nullptr;
            const Player* bq=boneAfter?boneAfter->Find(player):nullptr;
            const double boneDt=(boneBefore&&boneAfter)?boneAfter->time-boneBefore->time:0;
            const bool boneLerp=bp&&bq&&boneDt>0&&boneDt<=(adaptive?1.:.35)&&(bq->position-bp->position).Length()<=1000;
            const double boneT=boneLerp?std::clamp((target-boneBefore->time)/boneDt,0.,1.):0;
            // No newer posed sample captured yet: extrapolate bone velocity from
            // the last two posed samples, capped at 150 ms / 150 cm per bone so
            // a direction change can only overshoot briefly. Positions never
            // extrapolate — bones only, and only until the next pose arrives.
            const Sample* bonePrev=nullptr;const Player* pp=nullptr;
            if(!boneLerp&&boneBeforeIt!=samples_.end()&&boneBeforeIt!=samples_.begin()) {
                auto prevStart=boneBeforeIt;--prevStart;
                const auto bonePrevIt=posedEndpoint(prevStart,true);
                if(bonePrevIt!=samples_.end()){bonePrev=bonePrevIt->get();pp=bonePrev->Find(player);}
            }
            const double extDt=(bonePrev&&boneBefore)?boneBefore->time-bonePrev->time:0;
            const bool boneExtra=bp&&pp&&extDt>0&&extDt<=1.&&(bp->position-pp->position).Length()<=1000;
            const double extT=boneExtra?std::clamp(target-boneBefore->time,0.,.15):0;
            for(size_t bone=0;bone<22;++bone) {
                if(boneLerp&&bp->boneValid[bone]&&bq->boneValid[bone]&&(bq->bones[bone]-bp->bones[bone]).Length()<1200) {
                    player.bones[bone]=Lerp(bp->bones[bone],bq->bones[bone],boneT);player.boneValid[bone]=true;
                } else if(boneExtra&&bp->boneValid[bone]&&pp->boneValid[bone]&&(bp->bones[bone]-pp->bones[bone]).Length()<1200) {
                    const auto step=(bp->bones[bone]-pp->bones[bone])*(extT/extDt);
                    if(step.Length()<150){player.bones[bone]=bp->bones[bone]+step;player.boneValid[bone]=true;}
                    else if(player.boneValid[bone])player.bones[bone]=player.bones[bone]+shift;
                } else if(player.boneValid[bone]) player.bones[bone]=player.bones[bone]+shift;
            }
            player.position=root;
            // Interpolation/extrapolation can validate bones the latest sample
            // lacked; keep hasBones consistent with boneValid (review 2026-11-20).
            player.hasBones=player.boneValid[0]&&player.boneValid[1]&&player.boneValid[2]&&player.boneValid[5];
        }
    }
    // Prediction mode: extrapolate every player (and the local player) to
    // 'target' from its own recent captures and move the skeleton rigidly with
    // the predicted root. Expiry and unread-player repair match
    // SampleInto(out,now,0,true). Camera stays the latest sample's (the caller
    // predicts it separately). target <= the newest sample gives the newest
    // positions; nothing extrapolates backwards. Allocation-free beyond 'out'.
    // camera: the camera location the frame will be projected from (the
    // predicted live camera). Moving players are placed relative to it; when
    // omitted, the newest capture's own camera is used and left in out.camera.
    PredictStats PredictInto(Frame& out,double now,double target,const Vector* camera=nullptr,std::uint64_t tracePawn=0,PlayerTrace* trace=nullptr) const {
        if(trace)*trace={};
        PredictStats stats;
        const double expiry=AdaptiveExpiry();
        if(samples_.empty()||now-samples_.back()->time>expiry){out=Frame{};return stats;}
        out=samples_.back()->frame;
        RepairUnread(out,*samples_.back(),now,expiry);
        // Non-finite times: the latest frame, repaired but unpredicted.
        if(!std::isfinite(now)||!std::isfinite(target))return stats;
        stats.newestAgeMs=(now-samples_.back()->time)*1000.;
        // Walk newest->oldest through this player's own captures, bridging
        // explicit read misses only. Removals, identity/life/source changes,
        // jumps > JumpDistance and steps faster than MaxSpeed end the walk.
        // Poses (and backfill) come only from the same window SampleInto's
        // adaptive bone repair uses, measured from the newest sample, so the
        // rigid offsets are never older than it. Returns true at a boundary.
        const double newestTime=samples_.back()->time;
        const double poseWindow=std::clamp(Interval()*1.5,.18,.35);
        // Without a predicted live camera, extrapolate the captures' own camera
        // readings to the target (and draw from that camera).
        Vector viewCamera=samples_.back()->frame.camera.location;
        if(camera)viewCamera=*camera;
        else {
            std::array<Prediction::TimedPosition,4> cams{};std::size_t k=0;
            for(auto it=samples_.rbegin();it!=samples_.rend()&&k<cams.size();++it)cams[k++]={(*it)->time,(*it)->frame.camera.location};
            const Vector v=Prediction::Detail::Slope({cams.data(),k});
            if(v.Length()<=Prediction::MaxSpeed)viewCamera=Prediction::Extrapolate(viewCamera,newestTime,v,target);
        }
        out.camera.location=viewCamera;
        // Reference point for player offsets. Within one game frame the game
        // updates the camera at a different step from the actors: in a live
        // helicopter trace (2026-11-24) the camera in a clean capture was a
        // whole frame ahead of or behind the passengers on ~25% of captures
        // (offset jumps of exactly one frame of travel along the flight path).
        // Our own character moves in the same step as other actors, so offsets
        // are taken from it, and the camera's offset from it (eye height and
        // head position) is the middle value of the newest captures, which a
        // one-frame camera glitch cannot move. Falls back to the camera when
        // fewer than 3 captures carry a valid local position.
        // A glitched capture's camera sits a frame BEHIND the actors along the
        // direction of travel (the game updates the camera after them), so the
        // true offset is the forward-most cluster along our own velocity, not
        // the majority; when we are not moving the clusters coincide.
        Vector eye{},eyeForward{};bool fromLocal=false,worldSpace=false;double eyeTolerance=0;
        {
            std::array<Vector,EyeSamples> offsets{};std::array<Prediction::TimedPosition,EyeSamples> locals{};std::size_t k=0;
            for(auto it=samples_.rbegin();it!=samples_.rend()&&k<offsets.size();++it){
                const auto& f=(*it)->frame;
                if(f.local.position.Valid()&&f.camera.location.Valid()){offsets[k]=f.camera.location-f.local.position;locals[k++]={(*it)->time,f.local.position};}
            }
            if(k>=3){
                const Vector velocity=Prediction::Detail::Slope({locals.data(),std::min<std::size_t>(k,4)});
                const double speed=velocity.Length();
                const Vector forward=speed>1?velocity*(1./speed):Vector{};
                double top=-1e300,bottom=1e300;
                for(std::size_t i=0;i<k;++i){const double s=offsets[i].Dot(forward);top=std::max(top,s);bottom=std::min(bottom,s);}
                // Split only when the spread is a real camera step (>5 cm).
                const double cut=top-bottom>5.?(top+bottom)/2.:-1e300;
                std::array<double,EyeSamples> xs{},ys{},zs{};std::size_t n=0;
                for(std::size_t i=0;i<k;++i)if(offsets[i].Dot(forward)>=cut){xs[n]=offsets[i].x;ys[n]=offsets[i].y;zs[n]=offsets[i].z;++n;}
                auto middle=[&](std::array<double,EyeSamples>& v){std::nth_element(v.begin(),v.begin()+n/2,v.begin()+n);return v[n/2];};
                eye={middle(xs),middle(ys),middle(zs)};
                fromLocal=true;
                // 0.3 of a game frame of our own travel, at least 5 cm (head bob
                // and stance changes move the eye offset by less). Well under
                // half a frame: a newest character position a frame ahead also
                // inflates the fitted speed this is scaled by.
                // Below that floor a frame of travel is too small to see: off.
                const double frame=speed*(framePeriod_>.002?framePeriod_:1/60.);
                eyeTolerance=frame>5.?std::max(5.,.3*frame):0.;
                eyeForward=forward;
                // On foot, players are predicted in world space. Offsets from
                // our character exist for vehicles (a passenger beside us at
                // 70 m/s); on foot they only add our own timing noise: our
                // character's captured position is off by up to +-2 game frames
                // of our travel against the camera (+-5 cm while strafing, live
                // 2026-11-26), which moved even a player standing still. The
                // live camera is precise, and a still player's world position
                // is exactly still.
                if(speed<OnFootSpeed){worldSpace=true;fromLocal=false;eyeTolerance=0;}
            }
        }
        stats.fromLocal=fromLocal;stats.eye=eye;
        // A capture whose camera-to-character offset is off the eye offset is
        // internally inconsistent: its camera or our character is a frame off
        // (live 2026-11-26 helicopter trace: our character a frame AHEAD of the
        // camera and passengers on some captures, so every offset taken from it
        // jumped by one frame of travel). Such captures are left out of the
        // offset fits, like a missed read. Only the part along our direction
        // of travel counts: a frame glitch lies along it, while crouching,
        // going prone and head bob move the eye offset sideways or vertically.
        auto consistent=[&](const Sample& sample){
            if(!fromLocal||eyeTolerance<=0)return true;
            const auto& f=sample.frame;
            if(!f.local.position.Valid()||!f.camera.location.Valid())return true;
            return std::abs((f.camera.location-f.local.position-eye).Dot(eyeForward))<=eyeTolerance;
        };
        {std::size_t k=0;for(auto it=samples_.rbegin();it!=samples_.rend()&&k<EyeSamples;++it,++k)if(!consistent(**it))++stats.inconsistent;}
        // Players are drawn at drawOrigin + predicted offset from the reference.
        // World space: origin and references are zero, so "offsets" are world
        // positions and the prediction is the player's own world path.
        const Vector drawOrigin=worldSpace?Vector{}:fromLocal?viewCamera-eye:viewCamera;
        auto referenceOf=[&](const Sample& sample){return worldSpace?Vector{}:fromLocal?sample.frame.local.position:sample.frame.camera.location;};
        auto predict=[&](Player& player,auto&& lookup)->bool {
            MergedFit root,pelvis;bool pelvisBroken=false;
            // posed: newest posed sample on the walk; backfill: the next older
            // posed sample, which supplies bones the newest pose lacks.
            const Player* posed=nullptr;const Player* backfill=nullptr;bool boundary=false;double posedAt=0,backfillAt=0;
            for(auto it=samples_.rbegin();it!=samples_.rend();++it) {
                const Sample& sample=**it;
                // Stop once both fits are full (or past FitWindow) and the pose
                // search has nothing left to find.
                const bool poseOpen=newestTime-sample.time<=poseWindow;
                const bool pelvisDone=pelvisBroken||pelvis.Full(sample.time)||(!pelvis.count&&!poseOpen);
                if(root.Full(sample.time)&&pelvisDone&&(backfill||!poseOpen))break;
                ++stats.walked;
                if(!consistent(sample))continue;
                bool missed=false;
                const Player* found=lookup(sample,missed);
                if(!found){if(missed)continue;boundary=true;break;}
                if(!SameSource(found->motion,player.motion)){boundary=true;break;}
                if(root.count&&root.fit[0].time-sample.time>.75)break;
                const Vector seenFrom=referenceOf(sample);
                if(!root.Add(sample.time,found->position,found->position-seenFrom)){boundary=true;break;}
                // The skeleton's own history: posed samples' pelvis within the
                // fit window. A pelvis boundary ends only the pelvis history.
                if(!pelvisBroken&&found->hasBones&&found->boneValid[5]&&!(pelvis.count&&pelvis.fit[0].time-sample.time>Prediction::FitWindow))
                    pelvisBroken=!pelvis.Add(sample.time,found->bones[5],found->bones[5]-seenFrom);
                if(found->hasBones&&poseOpen) {
                    if(!posed) {
                        posed=found;posedAt=sample.time;
                        // A complete newest pose needs no backfill.
                        if(std::all_of(posed->boneValid.begin(),posed->boneValid.end(),[](bool b){return b;})){backfill=posed;backfillAt=sample.time;}
                    } else if(!backfill){backfill=found;backfillAt=sample.time;}
                }
            }
            if(!root.Finish())boundary=true;
            pelvis.Finish();
            if(!root.count)return boundary;
            bool untrusted=false,rootRelative=false;
            const Vector predictedRoot=root.PredictAt(target,drawOrigin,untrusted,rootRelative,&stats.stale);
            // Capped counts moving players only: a stationary player's newest
            // position is naturally older than MaxSpan.
            if(&player!=&out.local&&((rootRelative&&target-root.fit[0].time>Prediction::MaxSpan)||untrusted))++stats.capped;
            if(posed) {
                // The skeleton follows its own pelvis history, so a root update
                // landing on a different capture cannot drag the bones back and
                // forth (the rubber-banding seen on a helicopter pilot).
                // Needs two pelvis updates for a velocity; a lone (e.g. stale)
                // pose keeps moving rigidly with the predicted root instead.
                const bool anchored=posed->boneValid[5]&&pelvis.count>=2&&SamePosition(pelvis.fit[0].position,posed->bones[5]);
                Vector anchor{};
                if(anchored){bool u=false,r=false;anchor=pelvis.PredictAt(target,drawOrigin,u,r,&stats.stale);}
                for(size_t bone=0;bone<22;++bone) {
                    const Player* source=posed->boneValid[bone]?posed:(backfill&&backfill->boneValid[bone]?backfill:nullptr);
                    player.boneValid[bone]=source!=nullptr;
                    if(!source){player.bones[bone]={};continue;}
                    player.bones[bone]=anchored&&source->boneValid[5]?anchor+(source->bones[bone]-source->bones[5])
                                                                       :predictedRoot+(source->bones[bone]-source->position);
                }
            } else {
                const Vector shift=predictedRoot-player.position;
                for(size_t bone=0;bone<22;++bone)if(player.boneValid[bone])player.bones[bone]=player.bones[bone]+shift;
            }
            player.position=predictedRoot;
            player.hasBones=player.boneValid[0]&&player.boneValid[1]&&player.boneValid[2]&&player.boneValid[5];
            if(trace&&tracePawn&&&player!=&out.local&&player.pawn==tracePawn){
                auto& t=*trace;t.found=true;t.posed=posed!=nullptr;t.posedTime=posedAt;t.backfillTime=backfillAt;t.downed=player.downed;t.dead=player.dead;t.boundary=boundary;t.pelvisBroken=pelvisBroken;t.untrusted=untrusted;
                t.anchored=posed&&posed->boneValid[5]&&pelvis.count>=2&&SamePosition(pelvis.fit[0].position,posed->bones[5]);
                t.rootUpdates=int(root.count);t.pelvisUpdates=int(pelvis.count);
                t.rootTime=root.fit[0].time;t.rootSeen=root.newestSeen;t.rawRoot=root.fit[0].position;
                t.rootVelocity=Prediction::Detail::Slope({root.fit.data(),root.count});t.predictedRoot=predictedRoot;t.predictedPelvis=player.boneValid[5]?player.bones[5]:Vector{};
                if(pelvis.count){
                    // pelvisVelocity: velocity of the camera-relative offset
                    // actually extrapolated; pelvisSlope: world velocity.
                    t.pelvisTime=pelvis.fit[0].time;t.pelvisSeen=pelvis.newestSeen;t.rawPelvis=pelvis.fit[0].position;
                    t.pelvisVelocity=pelvis.Held()?Vector{}:Prediction::Detail::Slope({pelvis.rel.data(),pelvis.count});
                    t.pelvisSlope=Prediction::Detail::Slope({pelvis.fit.data(),pelvis.count});
                }
            }
            return boundary&&root.count<2;
        };
        predict(out.local,[&](const Sample& sample,bool&)->const Player* {
            return Same(sample.frame.local,out.local)?&sample.frame.local:nullptr;
        });
        for(auto& player:out.players) {
            const bool boundary=predict(player,[&](const Sample& sample,bool& missed)->const Player* {
                if(auto found=sample.Find(player))return found;
                missed=std::any_of(sample.frame.unreadPlayers.begin(),sample.frame.unreadPlayers.end(),[&](const Player& m){return Same(m,player)&&SameSource(m.motion,player.motion);});
                return nullptr;
            });
            if(boundary)++stats.boundaries;
            ++stats.players;
        }
        return stats;
    }
    Frame SampleAt(double now,double delay,bool adaptive=false,double playbackTime=-1) const {
        Frame out;SampleInto(out,now,delay,adaptive,playbackTime);return out;
    }
};
}
