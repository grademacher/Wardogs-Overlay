#pragma once
#include "core/Reader.h"
#include "overlay/Prediction.h"
#include <deque>
#include <memory>
#include <iterator>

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
struct PredictStats { int players{}, capped{}, boundaries{}; double newestAgeMs{}; int walked{}; };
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
    PredictStats PredictInto(Frame& out,double now,double target) const {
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
        auto predict=[&](Player& player,auto&& lookup)->bool {
            std::array<Prediction::TimedPosition,4> fit{};size_t count=0;
            // posed: newest posed sample on the walk; backfill: the next older
            // posed sample, which supplies bones the newest pose lacks.
            const Player* posed=nullptr;const Player* backfill=nullptr;bool boundary=false;
            // Other players' root positions update at the game's network rate
            // (~20-25 Hz, live 2026-11-24), slower than our captures, so most
            // captures repeat the last update exactly. Repeats merge into one
            // fit entry timestamped when that position was first seen; fitting
            // them would alternate stale anchors and double steps (jitter).
            double newestSeen=-1;
            for(auto it=samples_.rbegin();it!=samples_.rend();++it) {
                const Sample& sample=**it;
                // Stop once the fit is full (or the walk is past FitWindow) and
                // the pose search has nothing left to find.
                const bool poseOpen=newestTime-sample.time<=poseWindow;
                if(count&&(count==fit.size()||fit[0].time-sample.time>Prediction::FitWindow)&&(backfill||!poseOpen))break;
                ++stats.walked;
                bool missed=false;
                const Player* found=lookup(sample,missed);
                if(!found){if(missed)continue;boundary=true;break;}
                if(!SameSource(found->motion,player.motion)){boundary=true;break;}
                if(newestSeen<0)newestSeen=sample.time;
                const bool repeat=count&&SamePosition(found->position,fit[count-1].position);
                if(count&&!repeat) {
                    // Jumps, and snaps faster than MaxSpeed between consecutive
                    // updates (seat change, vault snap, server correction), are
                    // boundaries rather than motion to extrapolate. The newer
                    // update's time is when it was first seen.
                    const double moved=(found->position-fit[count-1].position).Length();
                    if(moved>Prediction::JumpDistance||moved>Prediction::MaxSpeed*(fit[count-1].time-sample.time)){boundary=true;break;}
                }
                if(count&&fit[0].time-sample.time>.75)break;
                if(repeat)fit[count-1].time=sample.time;
                else if(count<fit.size())fit[count++]={sample.time,found->position};
                if(found->hasBones&&poseOpen) {
                    if(!posed) {
                        posed=found;
                        // A complete newest pose needs no backfill.
                        if(std::all_of(posed->boneValid.begin(),posed->boneValid.end(),[](bool b){return b;}))backfill=posed;
                    } else if(!backfill) backfill=found;
                }
            }
            if(!count)return boundary;
            const Prediction::TimedPosition& newestOwn=fit[0];
            // A fit that would need clamping to MaxSpeed is not trusted: hold
            // the root still instead of pushing it along a snap.
            Vector velocity=Prediction::Detail::Slope({fit.data(),count});
            const bool untrusted=!(velocity.Length()<=Prediction::MaxSpeed);
            if(untrusted)velocity={};
            // Held clearly longer than this player's own update interval: it
            // has stopped, so do not keep pushing it along its old velocity.
            if(count>=2) {
                const double interval=(fit[0].time-fit[count-1].time)/double(count-1);
                if(newestSeen-fit[0].time>std::max(interval*1.5,HoldStill))velocity={};
            }
            if(&player!=&out.local&&(target-newestOwn.time>Prediction::MaxSpan||untrusted))++stats.capped;
            const Vector root=Prediction::Extrapolate(newestOwn.position,newestOwn.time,velocity,target);
            if(posed) {
                for(size_t bone=0;bone<22;++bone) {
                    const Player* source=posed->boneValid[bone]?posed:(backfill&&backfill->boneValid[bone]?backfill:nullptr);
                    player.boneValid[bone]=source!=nullptr;
                    player.bones[bone]=source?root+(source->bones[bone]-source->position):Vector{};
                }
            } else {
                const Vector shift=root-player.position;
                for(size_t bone=0;bone<22;++bone)if(player.boneValid[bone])player.bones[bone]=player.bones[bone]+shift;
            }
            player.position=root;
            player.hasBones=player.boneValid[0]&&player.boneValid[1]&&player.boneValid[2]&&player.boneValid[5];
            return boundary&&count<2;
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
