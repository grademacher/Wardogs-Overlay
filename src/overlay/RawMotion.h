#pragma once
// Raw reads: the overlay draws the newest read as it is. No prediction, no
// interpolation, no playback delay. The short history kept here only fills
// two gaps in a single read:
// - radar-only players read on every 3rd capture (MotionReader tiering) are
//   restored from their last reading, so they do not blink;
// - a player whose bone array moved is unposed for that one read (the reader
//   caches the new array and reads its bones next time); it gets the previous
//   read's pose, shifted by how far it moved since. Never chained: only the
//   read immediately before counts, and only if it is at most FallbackAge old.
#include "core/Reader.h"
#include <algorithm>
#include <cmath>
#include <deque>
#include <memory>
#include <unordered_map>

namespace Wardogs {
// A capture read with the game clock just before and just after it:
// Clean - both equal, so every field came from that one game frame;
// Spanned - the game started a new frame mid-read; Unknown - a clock read failed.
enum class FrameTiming { Clean, Spanned, Unknown };
inline FrameTiming ClassifyCapture(double before,double after){
    if(!(std::isfinite(before)&&std::isfinite(after))||before<=0||after<=0)return FrameTiming::Unknown;
    return before==after?FrameTiming::Clean:FrameTiming::Spanned;
}
// Per composed frame: unposed
// players drawn with a held pose (their last posed read within PoseHold), and
// players drawn without a skeleton although they were still drawn at the read
// before (counted once per loss).
// Restored unread players keep their old position (radar) but lose a skeleton
// older than FallbackAge.
struct ComposeStats { int fallbacks{}, hidden{}; };

class RawHistory {
    struct Sample {
        double time{};Frame frame;
        std::unordered_map<std::uint64_t,std::size_t> index;
        const Player* Find(const Player& player) const {
            auto it=index.find(player.pawn);
            if(it==index.end())return nullptr;
            const auto& other=frame.players[it->second];
            return Same(other,player)&&SameSource(other.motion,player.motion)?&other:nullptr;
        }
    };
    // Immutable shared samples: copying a history for publication is cheap.
    std::deque<std::shared_ptr<const Sample>> samples_;
    static bool Same(const Player& a,const Player& b) {
        return a.pawn==b.pawn&&a.state==b.state&&a.mesh==b.mesh&&a.dead==b.dead&&a.downed==b.downed;
    }
    static bool SameSource(const std::shared_ptr<const MotionSource>& a,const std::shared_ptr<const MotionSource>& b) {
        return (!a&&!b)||(a&&b&&a->root==b->root&&a->type==b->type);
    }
public:
    // History kept behind the newest read; a read older than Expiry is not drawn;
    // a restored unread player keeps a skeleton at most FallbackAge old.
    // Unposed fallback: an unposed player whose skeleton is wanted is drawn
    // with their last posed read at most PoseHold older, moved onto the new
    // position (not across a move over HoldMaxShift cm). Live 2026-12-07: the
    // game left skeleton data invalid for runs of reads in big fights, and a
    // one-read fallback blinked those skeletons out.
    static constexpr double Window=.75,Expiry=.20,FallbackAge=.050,PoseHold=.150,HoldMaxShift=400.;
    void Clear(){samples_.clear();}
    // completedAt: when the read finished (steady clock seconds).
    void Push(Frame frame,double completedAt){
        if(!frame.valid){if(frame.resetVisual)Clear();return;}
        if(!samples_.empty()){
            const auto& back=samples_.back();
            if(frame.world!=back->frame.world||frame.local.pawn!=back->frame.local.pawn||completedAt<=back->time||completedAt-back->time>.5)Clear();
        }
        auto sample=std::make_shared<Sample>();sample->time=completedAt;sample->frame=std::move(frame);
        sample->index.reserve(sample->frame.players.size());
        for(std::size_t i=0;i<sample->frame.players.size();++i)sample->index.emplace(sample->frame.players[i].pawn,i);
        samples_.push_back(std::move(sample));
        while(samples_.size()>1&&(samples_.size()>256||completedAt-samples_.front()->time>Window))samples_.pop_front();
    }
    const Frame* Newest(double& completedAt) const {
        if(samples_.empty())return nullptr;
        completedAt=samples_.back()->time;return &samples_.back()->frame;
    }
    std::pair<std::uint64_t,std::uint64_t> Identity() const {
        return samples_.empty()?std::pair<std::uint64_t,std::uint64_t>{}:std::pair{samples_.back()->frame.world,samples_.back()->frame.local.pawn};
    }
    // The frame to draw at 'now'. False (and out=Frame{}) when there is no read
    // younger than Expiry. 'out' keeps its capacity across calls.
    bool ComposeInto(Frame& out,double now,ComposeStats* stats=nullptr) const {
        if(stats)*stats={};
        if(samples_.empty()||!std::isfinite(now)||now-samples_.back()->time>Expiry){out=Frame{};return false;}
        const Sample& newest=*samples_.back();
        out=newest.frame;
        const std::size_t n=samples_.size();
        for(auto& player:out.players){
            // Only skeletons the reader meant to draw: one that is off screen,
            // out of range or downed is simply not drawn.
            if(player.hasBones||!player.poseWanted)continue;
            // The player's last posed read, back to where the same player
            // (same pawn, mesh, life state, source) stops being listed.
            const Player* old=nullptr;double posedAt{};
            for(std::size_t back=2;back<=n;++back){
                const Sample& sample=*samples_[n-back];
                if(newest.time-sample.time>PoseHold+.1)break; // older poses could neither be held nor count as hidden
                const Player* p=sample.Find(player);
                if(!p)break;
                if(p->hasBones){old=p;posedAt=sample.time;break;}
            }
            if(!old)continue;
            const Vector shift=player.position-old->position;
            if(newest.time-posedAt<=PoseHold&&shift.Length()<=HoldMaxShift){
                for(size_t bone=0;bone<22;++bone){
                    player.boneValid[bone]=old->boneValid[bone];
                    player.bones[bone]=old->boneValid[bone]?old->bones[bone]+shift:Vector{};
                }
                player.hasBones=true;
                if(stats)++stats->fallbacks;
                continue;
            }
            // Hidden: still drawn at the read before (posed or held), not now.
            if(stats&&n>=2&&samples_[n-2]->time-posedAt<=PoseHold)++stats->hidden;
        }
        // Players listed as unread (radar-only tiering, read misses) come back
        // from their most recent reading within Window. A sample that neither
        // has nor lists the player as unread is a removal: stop there.
        for(const auto& missing:newest.frame.unreadPlayers){
            for(auto i=samples_.rbegin();i!=samples_.rend();++i){
                if(newest.time-(*i)->time>Window)break;
                if(auto found=(*i)->index.find(missing.pawn);found!=(*i)->index.end()){
                    const auto& old=(*i)->frame.players[found->second];
                    // Same actor; life state is not compared: the unread
                    // entry carries the discovery seed's, the reading is newer.
                    if(old.state==missing.state&&old.mesh==missing.mesh&&SameSource(old.motion,missing.motion)){
                        out.players.push_back(old);
                        // Position may be kept for the radar, but a skeleton
                        // older than FallbackAge is not drawn.
                        if(newest.time-(*i)->time>FallbackAge){auto& p=out.players.back();p.hasBones=false;p.boneValid={};p.bones={};}
                    }
                    break;
                }
                if(std::none_of((*i)->frame.unreadPlayers.begin(),(*i)->frame.unreadPlayers.end(),[&](const Player& p){return p.pawn==missing.pawn&&p.state==missing.state&&p.mesh==missing.mesh;}))break;
            }
        }
        return true;
    }
};
}
