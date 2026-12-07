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
// Game-time pacing, not prediction: reads land at uneven points of the game's
// own clock (a repeat, a skip, or simply 6 ms of game time one frame and 14 the
// next), so a running player covers uneven distances per displayed frame. Each
// player is drawn where it is at a steady game time - the newest read's
// completion time plus the median recent game-clock offset - moved from the
// read by its last game step's velocity. At most PaceMax of game time and
// PaceShiftMax of distance; the camera and the pose itself are not changed.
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
// Per composed frame: players moved by game-time pacing (and the total game
// time they were moved by, either way), unposed
// players drawn with the previous read's pose, and
// players drawn without a skeleton although they were drawn with one a read or
// two ago.
// Restored unread players keep their old position (radar) but lose a skeleton
// older than FallbackAge.
struct ComposeStats { int fallbacks{}, hidden{}, paced{}; double pacedSeconds{}; };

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
    void Pace(Frame& out,const Sample& newest,ComposeStats* stats) const {
        const double game=newest.frame.gameTime;
        if(!(std::isfinite(game)&&game>0))return;
        double offsets[PaceSamples];std::size_t n=0;
        for(auto i=samples_.rbegin();i!=samples_.rend()&&n<PaceSamples;++i){
            const double g=(*i)->frame.gameTime;
            if(std::isfinite(g)&&g>0)offsets[n++]=g-(*i)->time;
        }
        if(n<PaceMinSamples)return;
        std::nth_element(offsets,offsets+n/2,offsets+n);
        const double dt=newest.time+offsets[n/2]-game;
        if(!(std::abs(dt)<=PaceMax)||dt==0)return;
        // Velocity from the most recent read of an earlier game frame.
        const Sample* reference=nullptr;
        for(auto i=samples_.rbegin()+1;i!=samples_.rend();++i){
            const double g=(*i)->frame.gameTime;
            if(!(std::isfinite(g)&&g>0)||game-g>PaceStepMax)break;
            if(g<game){reference=i->get();break;}
        }
        if(!reference)return;
        const double step=game-reference->frame.gameTime;
        for(auto& player:out.players){
            if(player.dead)continue;
            const Player* old=reference->Find(player);
            if(!old)continue;
            const Vector shift=(player.position-old->position)*(dt/step);
            const double length=shift.Length();
            if(length==0||length>PaceShiftMax)continue;
            player.position=player.position+shift;
            for(size_t bone=0;bone<22;++bone)if(player.boneValid[bone])player.bones[bone]=player.bones[bone]+shift;
            if(stats){++stats->paced;stats->pacedSeconds+=std::abs(dt);}
        }
    }
public:
    // History kept behind the newest read; a read older than Expiry is not drawn;
    // the unposed fallback uses a preceding read at most FallbackAge older.
    static constexpr double Window=.75,Expiry=.20,FallbackAge=.050;
    // Pacing: clock samples used (median), fewest needed, most game time a
    // player is moved (either way), oldest game step a velocity comes from,
    // largest move in cm (farther is a teleport or respawn, not movement).
    static constexpr std::size_t PaceSamples=25,PaceMinSamples=8;
    static constexpr double PaceMax=.025,PaceStepMax=.10,PaceShiftMax=100.;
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
    bool ComposeInto(Frame& out,double now,ComposeStats* stats=nullptr,bool pace=true) const {
        if(stats)*stats={};
        if(samples_.empty()||!std::isfinite(now)||now-samples_.back()->time>Expiry){out=Frame{};return false;}
        const Sample& newest=*samples_.back();
        out=newest.frame;
        const Sample* previous=samples_.size()>=2?samples_[samples_.size()-2].get():nullptr;
        if(previous&&newest.time-previous->time>FallbackAge)previous=nullptr;
        for(auto& player:out.players){
            // Only skeletons the reader meant to draw: one that is off screen,
            // out of range or downed is simply not drawn.
            if(player.hasBones||!player.poseWanted)continue;
            const Player* old=previous?previous->Find(player):nullptr;
            if(old&&old->hasBones){
                const Vector shift=player.position-old->position;
                for(size_t bone=0;bone<22;++bone){
                    player.boneValid[bone]=old->boneValid[bone];
                    player.bones[bone]=old->boneValid[bone]?old->bones[bone]+shift:Vector{};
                }
                player.hasBones=true;
                if(stats)++stats->fallbacks;
                continue;
            }
            // Hidden: drawn one or two reads ago (posed, or by the fallback
            // from the read before), not now.
            if(stats){
                const std::size_t n=samples_.size();
                for(std::size_t back=2;back<=3&&back<=n;++back)
                    if(const auto* p=samples_[n-back]->Find(player);p&&p->hasBones){++stats->hidden;break;}
            }
        }
        if(pace)Pace(out,newest,stats);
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
