#pragma once
// Live-test diagnostics for prediction jitter (2026-11-24). Measures how other
// players' positions actually advance between our captures: if the game
// updates them in steps (network rate) rather than every frame, consecutive
// captures repeat a position exactly and then jump a double step, which
// extrapolation turns into jitter. Runs on the root position or on the pelvis
// bone (the character mesh, which the game may smooth between updates).
// Motion-thread only; no memory reads.
#include "core/Reader.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Wardogs {
class StepStats {
public:
    enum class Source { Root, Pelvis };
    // Moving = net movement over the last four readings faster than 1 m/s and
    // longer than 15 cm (a walk covers ~23 cm across them at our capture
    // rate), so near-idle players' small corrections don't count.
    static constexpr double MovingSpeed=100.,MovingDistance=15.;
    static constexpr double MaxGap=.1;

    explicit StepStats(Source source=Source::Root):source_(source){}

    void Add(const Frame& frame,double time){
        seen_.clear();
        for(const auto& p:frame.players){
            const auto point=Point(p);
            if(!point)continue;
            seen_.insert(p.pawn);
            auto it=tracks_.find(p.pawn);
            if(it==tracks_.end()||it->second.state!=p.state||it->second.mesh!=p.mesh||it->second.dead!=p.dead){
                tracks_[p.pawn]=Fresh(p,*point,time);continue;
            }
            Track& t=it->second;
            const auto& last=t.history[(t.next+t.history.size()-1)%t.history.size()];
            const double dt=time-last.time;
            if(!(dt>0)||dt>MaxGap){t=Fresh(p,*point,time);continue;}
            if(t.count>=t.history.size()){
                // Net movement across the stored readings (oldest -> newest).
                const auto& oldest=t.history[t.next];
                const double span=last.time-oldest.time;
                const double net=(last.position-oldest.position).Length();
                if(span>0&&net>MovingDistance&&net/span>MovingSpeed){
                    const double moved=(*point-last.position).Length();
                    ++steps_;
                    if(moved==0)++repeats_;
                    ratios_.push_back(float((moved/dt)/(net/span)));
                }
            }
            t.history[t.next]={*point,time};t.next=(t.next+1)%t.history.size();
            t.count=std::min<std::size_t>(t.count+1,t.history.size());
        }
        std::erase_if(tracks_,[&](const auto& e){return !seen_.contains(e.first);});
    }
    // One summary line for the window, then resets it. Empty when no moving
    // player was measured.
    std::string Report(){
        if(!steps_)return {};
        std::sort(ratios_.begin(),ratios_.end());
        auto at=[&](double q){return ratios_[std::min(ratios_.size()-1,std::size_t(q*double(ratios_.size())))];};
        char line[200];
        std::snprintf(line,sizeof(line),"moving steps %d | exact repeats %.1f%% | speed vs recent avg p10 %.2f p50 %.2f p90 %.2f",
            steps_,100.*repeats_/steps_,at(.1),at(.5),at(.9));
        steps_=repeats_=0;ratios_.clear();
        return line;
    }
    int Steps() const {return steps_;}
    int Repeats() const {return repeats_;}
private:
    struct Reading { Vector position;double time{}; };
    struct Track {
        std::uint64_t state{},mesh{};bool dead{};
        std::array<Reading,4> history{};std::size_t next{},count{};
    };
    Track Fresh(const Player& p,Vector point,double time) const {
        Track t;t.state=p.state;t.mesh=p.mesh;t.dead=p.dead;
        t.history[0]={point,time};t.next=1;t.count=1;return t;
    }
    std::optional<Vector> Point(const Player& p) const {
        if(source_==Source::Root)return p.position;
        if(p.hasBones&&p.boneValid[5])return p.bones[5];
        return std::nullopt;
    }
    Source source_;
    std::unordered_map<std::uint64_t,Track> tracks_;
    std::unordered_set<std::uint64_t> seen_;
    std::vector<float> ratios_;
    int steps_{},repeats_{};
};
// For posed players: on captures where the root or the pelvis changed, did
// both change together, or only one? Mostly "only one" means the root and the
// mesh pose update on different captures (the cause of skeleton jitter when
// bones were placed relative to the root).
class DesyncStats {
public:
    void Add(const Frame& frame,double time){
        seen_.clear();
        for(const auto& p:frame.players){
            if(!p.hasBones||!p.boneValid[5])continue;
            seen_.insert(p.pawn);
            auto it=last_.find(p.pawn);
            if(it!=last_.end()&&it->second.state==p.state&&it->second.mesh==p.mesh&&time-it->second.time>0&&time-it->second.time<=.1){
                const bool root=!Same(p.position,it->second.root),pose=!Same(p.bones[5],it->second.pelvis);
                if(root&&pose)++both_;else if(root)++rootOnly_;else if(pose)++poseOnly_;
            }
            last_[p.pawn]={p.position,p.bones[5],time,p.state,p.mesh};
        }
        std::erase_if(last_,[&](const auto& e){return !seen_.contains(e.first);});
    }
    std::string Report(){
        const int total=both_+rootOnly_+poseOnly_;
        if(!total)return {};
        char line[160];
        std::snprintf(line,sizeof(line),"changes %d | both %.1f%% | root only %.1f%% | pose only %.1f%%",
            total,100.*both_/total,100.*rootOnly_/total,100.*poseOnly_/total);
        both_=rootOnly_=poseOnly_=0;
        return line;
    }
    int Both() const {return both_;}
    int RootOnly() const {return rootOnly_;}
    int PoseOnly() const {return poseOnly_;}
private:
    static bool Same(Vector a,Vector b){return a.x==b.x&&a.y==b.y&&a.z==b.z;}
    struct Last { Vector root,pelvis;double time{};std::uint64_t state{},mesh{}; };
    std::unordered_map<std::uint64_t,Last> last_;
    std::unordered_set<std::uint64_t> seen_;
    int both_{},rootOnly_{},poseOnly_{};
};
}
