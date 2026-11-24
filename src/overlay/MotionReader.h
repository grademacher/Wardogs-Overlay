#pragma once
#include "core/Reader.h"

namespace Wardogs {
// Only dynamic fields: no names, class discovery, inventory, map lookup or level scan.
// ReadFn must be cache-only. Exactly three scatter phases; failed reads are not retried.
class MotionReader {
    Reader::ReadFn read_;
    Reader::PrefetchFn prefetch_;
    std::uint64_t base_,world_{};
    // Priority pose rotation state: each pawn's last posed position and how
    // many captures ago it was posed. Aging guarantees no one starves; the
    // movement term serves visibly moving players more often.
    struct PoseMark {Vector position{};std::uint32_t age{};};
    std::unordered_map<std::uint64_t,PoseMark> poseMarks_;
    struct PoseCandidate {std::size_t index;double priority;};
    std::vector<PoseCandidate> poseCandidates_;
    // Owned by this reader's worker, never published in a Frame. Keep capacity
    // across captures; reset validity and pose metadata before every reuse.
    struct Pose {Array array{};Transform component{};std::vector<int> indices;};
    std::vector<Reader::Range> ranges_;
    std::vector<char> wantHealth_;
    std::vector<Pose> poses_;
    std::vector<Transform> transforms_;
    std::vector<std::uint8_t> transformValid_;
    struct LifeSnapshot {
        std::uint64_t state{},mesh{},root{},type{};
        std::uint32_t id{};int kind=-1;bool dead{},downed{};double observedAt{};
    };
    std::unordered_map<std::uint64_t,LifeSnapshot> lastLife_;
    void RestoreLife(Player& p) const {
        auto it=lastLife_.find(p.pawn);if(it==lastLife_.end()||!p.motion)return;
        const auto& old=it->second;
        if(old.state!=p.state||old.mesh!=p.mesh||old.root!=p.motion->root||old.type!=p.motion->type)return;
        // A newer confirmed discovery (e.g. a revive) wins over cached death.
        if(p.lifeKind>=0&&p.lifeObservedAt>old.observedAt)return;
        p.lifeId=old.id;p.lifeKind=old.kind;p.dead=old.dead;p.downed=old.downed;p.lifeObservedAt=old.observedAt;
    }
    template<class T> bool Read(std::uint64_t address,T& value) const {
        value={};
        if(!Pointer(address)||!read_(address,&value,sizeof(value))) {value={};return false;}
        return true;
    }
    bool EqualPointer(std::uint64_t address,std::uint64_t expected) const {
        std::uint64_t value{};return Read(address,value)&&value==expected;
    }
    static void IdentityRanges(std::vector<Reader::Range>& ranges,const Player& p) {
        ranges.push_back({p.pawn+Offsets::UObjectClass,8});
        ranges.push_back({p.pawn+Offsets::ActorRootComponent,8});
        if(p.mesh) ranges.push_back({p.pawn+Offsets::MoverMesh,8});
        if(p.state) ranges.push_back({p.state+Offsets::PlayerStatePawn,8});
        ranges.push_back({p.pawn+Offsets::BleedoutState,sizeof(std::uint8_t)});
        if(p.lifeAddress) ranges.push_back({p.lifeAddress,4});
    }
    enum class IdentityResult { Match, Missing, Changed };
    IdentityResult Identity(const Player& p,bool checkState=true) const {
        if(!p.motion)return IdentityResult::Changed;
        bool missing=false;
        for(auto [address,expected]:std::array<std::pair<std::uint64_t,std::uint64_t>,4>{{
            {p.pawn+Offsets::ActorRootComponent,p.motion->root},
            {p.pawn+Offsets::UObjectClass,p.motion->type},
            {checkState&&p.state?p.state+Offsets::PlayerStatePawn:0,p.pawn},
            {p.pawn+Offsets::MoverMesh,p.mesh}}}) {
            if(!address||!expected)continue;
            std::uint64_t observed{};
            if(!Read(address,observed)){missing=true;continue;}
            if(observed!=expected)return IdentityResult::Changed;
        }
        return missing?IdentityResult::Missing:IdentityResult::Match;
    }
    static void PositionRange(std::vector<Reader::Range>& ranges,const MotionSource& source) {
        ranges.push_back({source.root+(source.rootTransform>=0?source.rootTransform:Offsets::SceneRelativeLocation),source.rootTransform>=0?sizeof(Transform):sizeof(Vector)});
    }
    bool Position(const MotionSource& source,Vector& position) const {
        if(source.rootTransform<0) return Read(source.root+Offsets::SceneRelativeLocation,position)&&position.Valid();
        Transform transform;
        if(!Read(source.root+source.rootTransform,transform)||!transform.Valid())return false;
        position=transform.translation;return true;
    }
public:
    MotionReader(std::uint64_t base,Reader::ReadFn read,Reader::PrefetchFn prefetch):read_(std::move(read)),prefetch_(std::move(prefetch)),base_(base){}
    Frame Capture(const Frame& seed,const DrawPolicy& policy) {
        if(!seed.valid||!seed.local.motion||!Pointer(seed.controller)||!Pointer(seed.cameraManager)||seed.cameraOffset<0) return {};
        if(world_!=seed.world){lastLife_.clear();poseMarks_.clear();world_=seed.world;}
        std::unordered_set<std::uint64_t> roster;
        for(const auto& p:seed.players)roster.insert(p.pawn);
        std::erase_if(lastLife_,[&](const auto& pair){return !roster.contains(pair.first);});
        std::erase_if(poseMarks_,[&](const auto& pair){return !roster.contains(pair.first);});
        Frame frame=seed;
        frame.unreadPlayers.clear();frame.identityRejects=frame.lifeRejects=0;
        auto& ranges=ranges_;
        ranges={{base_+Offsets::GWorld,8},{seed.controller+Offsets::CameraManager,8},
            {seed.controller+Offsets::ControllerPawnCurrent,8},{seed.controller+Offsets::ControllerPawn,8},{seed.controller+Offsets::ControllerPawnAlt,8}};
        IdentityRanges(ranges,seed.local);
        for(const auto& p:seed.players) if(p.motion) IdentityRanges(ranges,p);

        prefetch_(ranges);ranges.clear();
        auto failed=[](const char* reason,bool reset=false) {Frame invalid;invalid.resetVisual=reset;invalid.status=reason;return invalid;};
        std::uint64_t observedWorld{},observedCamera{};
        if(!Read(base_+Offsets::GWorld,observedWorld))return failed("World read failed");
        if(observedWorld!=seed.world)return failed("World changed",true);
        if(!Read(seed.controller+Offsets::CameraManager,observedCamera))return failed("Camera manager read failed");
        if(observedCamera!=seed.cameraManager)return failed("Camera manager changed",true);
        std::uint64_t currentPawn{};
        for(auto offset:{Offsets::ControllerPawnCurrent,Offsets::ControllerPawn,Offsets::ControllerPawnAlt}) {
            std::uint64_t p{};if(Read(seed.controller+offset,p)&&Pointer(p)){currentPawn=p;break;}
        }
        if(currentPawn&&currentPawn!=seed.local.pawn)return failed("Local pawn changed",true);
        if(!currentPawn)return failed("Local pawn unavailable");
        const auto localIdentity=Identity(seed.local,false);
        if(localIdentity!=IdentityResult::Match)return failed(localIdentity==IdentityResult::Changed?"Local identity changed":"Local identity read failed",localIdentity==IdentityResult::Changed);
        std::erase_if(frame.players,[&](Player& p){
            const auto identity=Identity(p);
            if(identity!=IdentityResult::Match) {
                if(identity==IdentityResult::Missing)frame.unreadPlayers.push_back(p);
                else ++frame.identityRejects;
                return true;
            }
            if(p.lifeAddress) {
                // The tag is auxiliary. A one-frame tag read miss during damage
                // must not erase an otherwise valid actor from ESP.
                std::uint32_t id{};
                if(!Read(p.lifeAddress,id)){RestoreLife(p);return false;}
                auto life=std::find(frame.lifeTags.begin(),frame.lifeTags.end(),id);
                if(id&&life!=frame.lifeTags.end()){
                    p.lifeKind=static_cast<int>(life-frame.lifeTags.begin());
                    p.lifeObservedAt=std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
                }
                else {
                    const auto seedId=p.lifeId;RestoreLife(p);
                    if(id!=seedId||id!=p.lifeId){p.lifeKind=-1;++frame.lifeRejects;}
                } // Resolve new tag names in discovery, not in the fast DMA loop.
                p.lifeId=id;
            }
            return false;
        });

        PositionRange(ranges,*seed.local.motion);
        wantHealth_.assign(frame.players.size(),0);
        for(std::size_t i=0;i<frame.players.size();++i) {
            auto& p=frame.players[i];
            PositionRange(ranges,*p.motion);
            p.hasBones=false;p.boneValid={};p.bones={};
            if(WantsPose(frame,p,policy)&&p.motion->poseOffset>=0&&p.motion->componentTransform>=0) {
                ranges.push_back({p.mesh+p.motion->poseOffset,sizeof(Array)});
                ranges.push_back({p.mesh+p.motion->componentTransform,sizeof(Transform)});
            }
            // Vitality component is structural metadata discovered by the slow
            // scan. Cache it in the seed; only its health pair is dynamic.
            // Inline pawn health floats (live-verified 2026-11-15). The
            // vitality component pair stays an on-demand fallback: no prefetch.
            if(WantsHealth(frame,p,policy)) {
                wantHealth_[i]=1;
                ranges.push_back({p.pawn+Offsets::PawnHealthCurrent,sizeof(float)});
                ranges.push_back({p.pawn+Offsets::PawnHealthMax,sizeof(float)});
            }
        }
        prefetch_(ranges);ranges.clear();
        for(std::size_t i=0;i<frame.players.size();++i) {
            auto& p=frame.players[i];
            struct Health {float current,max;} health{};
            auto valid=[](Health h){return std::isfinite(h.current)&&std::isfinite(h.max)&&h.max>0&&h.max<1e6&&h.current>=0&&h.current<=h.max*2;};
            const bool wanted=wantHealth_[i]!=0;
            bool hasHealth=wanted&&Read(p.pawn+Offsets::PawnHealthCurrent,health.current)&&Read(p.pawn+Offsets::PawnHealthMax,health.max)&&valid(health);
            p.healthSource=hasHealth?2:0;
            if(wanted&&!hasHealth&&Offsets::CurrentHealthVerified&&p.vitality) {
                const bool currentOk=Read(p.vitality+Offsets::VitalityCurrent,health.current);
                const bool maxOk=Read(p.vitality+Offsets::VitalityMax,health.max);
                hasHealth=currentOk&&maxOk&&valid(health);
                if(hasHealth)p.healthSource=1;
            }
            p.health=-1;p.rawHealth=p.rawMaxHealth=0;
            if(hasHealth){p.rawHealth=health.current;p.rawMaxHealth=health.max;}
            if(hasHealth)
                p.health=static_cast<int>(std::clamp(health.current/health.max*100.f,0.f,100.f));
            std::uint8_t bleedout{};
            const bool hasBleedout=Offsets::BleedoutByteVerified&&Read(p.pawn+Offsets::BleedoutState,bleedout);
            ResolveLife(p,hasHealth,health.current,hasBleedout?bleedout:-1);
            lastLife_[p.pawn]={p.state,p.mesh,p.motion->root,p.motion->type,p.lifeId,p.lifeKind,p.dead,p.downed,p.lifeObservedAt};
        }
        if(!Position(*seed.local.motion,frame.local.position))return failed("Local position read failed");
        std::erase_if(frame.players,[&](Player& p){if(Position(*p.motion,p.position))return false;frame.unreadPlayers.push_back(p);return true;});
        auto& poses=poses_;
        if(poses.size()<frame.players.size())poses.resize(frame.players.size());
        for(size_t i=0;i<frame.players.size();++i){
            poses[i].array={};poses[i].component={};poses[i].indices.clear();
        }
        // Bound expensive pose work without dropping anyone's position or life
        // update. Priority rotation: staleness (captures since a player's last
        // pose) grows without bound so a crowded view cannot starve anyone,
        // while distance moved since that pose breaks ties toward the players
        // whose skeleton lag is most visible. Never-posed players sort first.
        // Budget raised 32->56 (2026-11-17): pose reads are selective (mapped
        // bones + ancestors only), so the rotation gap — not DMA volume — was
        // the skeleton-lag driver. Watch the Reader scatter log if descriptors
        // or bytes balloon on crowded servers.
        constexpr std::size_t poseBudget=56;
        auto& candidates=poseCandidates_;candidates.clear();
        for(std::size_t i=0;i<frame.players.size();++i) {
            const auto& p=frame.players[i];const auto& source=*p.motion;
            if(source.poseOffset<0||!WantsPose(frame,p,policy))continue;
            if(p.dead)continue;
            const auto mark=poseMarks_.find(p.pawn);
            const double age=mark==poseMarks_.end()?1000.:double(mark->second.age);
            const double moved=mark==poseMarks_.end()?0.:std::min((p.position-mark->second.position).Length(),5000.);
            candidates.push_back({i,age*100.+moved});
        }
        if(candidates.size()>poseBudget) {
            std::partial_sort(candidates.begin(),candidates.begin()+static_cast<std::ptrdiff_t>(poseBudget),candidates.end(),[](const auto& a,const auto& b){return a.priority>b.priority;});
            candidates.resize(poseBudget);
        }
        // Queue scatter ranges in roster order, as the round-robin did.
        std::sort(candidates.begin(),candidates.end(),[](const auto& a,const auto& b){return a.index<b.index;});
        for(const auto& candidate:candidates) {
            const auto i=candidate.index;
            auto& p=frame.players[i];auto& pose=poses[i];const auto& source=*p.motion;
            // Relaxed limits: count up to 2048, removed redundant capacity>4096 check.
            // Raised translation tolerance 500->800 to tolerate fast movement.
            if(!Read(p.mesh+source.poseOffset,pose.array)||!Pointer(pose.array.data)||pose.array.count<10||pose.array.count>2048||pose.array.capacity<pose.array.count)continue;
            if(!Read(p.mesh+source.componentTransform,pose.component)||!pose.component.Valid()||(pose.component.translation-p.position).Length()>800)continue;
            for(int index:source.selected) {
                if(index<0||index>=pose.array.count)continue;
                pose.indices.push_back(index);
                if(source.poseOffset==0xA08) {
                    int parent=index;
                    for(int depth=0;depth<1024;++depth) {
                        if(parent<0||parent>=int(source.parents.size()))break;
                        const int next=source.parents[parent];
                        if(next<0||next>=parent||next>=pose.array.count)break;
                        pose.indices.push_back(next);parent=next;
                    }
                }
            }
            std::sort(pose.indices.begin(),pose.indices.end());pose.indices.erase(std::unique(pose.indices.begin(),pose.indices.end()),pose.indices.end());
            for(int index:pose.indices) ranges.push_back({pose.array.data+std::uint64_t(index)*sizeof(Transform),sizeof(Transform)});
            ranges.push_back({p.mesh+source.poseOffset,sizeof(Array)});
        }
        // Age every mark; a player's mark resets to 0 below only once a pose
        // actually produced bones (review 2026-11-20: resetting at queue time
        // sent a player whose pose read then failed to the back of the
        // rotation with no fresh skeleton).
        for(auto& entry:poseMarks_) ++entry.second.age;
        // Camera is captured in the last phase alongside the poses.
        ranges.push_back({seed.cameraManager+seed.cameraOffset,0x60});
        // Visibility check: per-player mesh LastRenderTime plus the world-time
        // anchor. Inert (no reads) until --watch-visible verifies both offsets
        // and MeshLastRenderVerified flips to true.
        if(Offsets::MeshLastRenderVerified) {
            for(const auto& p:frame.players) if(p.mesh) ranges.push_back({p.mesh+Offsets::MeshLastRenderTime,sizeof(float)});
            if(Pointer(seed.world)) ranges.push_back({seed.world+Offsets::WorldTimeSeconds,sizeof(float)});
        }
        prefetch_(ranges);
        std::array<std::uint8_t,0x60> camera{};
        if(!Read(seed.cameraManager+seed.cameraOffset,camera))return failed("Camera data read failed");
        std::memcpy(&frame.camera.location,camera.data()+0x10,24);std::memcpy(&frame.camera.rotation,camera.data()+0x28,24);std::memcpy(&frame.camera.fov,camera.data()+0x40,4);
        if(!frame.camera.location.Valid()||!frame.camera.rotation.Valid(361)||std::abs(frame.camera.rotation.x)>90||!std::isfinite(frame.camera.fov)||frame.camera.fov<=1||frame.camera.fov>=160)return failed("Camera data invalid");
        if(Offsets::MeshLastRenderVerified) {
            float worldTime{};
            const bool hasTime=Read(seed.world+Offsets::WorldTimeSeconds,worldTime)&&std::isfinite(worldTime)&&worldTime>0;
            for(auto& p:frame.players) {
                float lastRender{};
                if(!hasTime||!p.mesh||!Read(p.mesh+Offsets::MeshLastRenderTime,lastRender)||!std::isfinite(lastRender)){p.visible=-1;continue;}
                const double age=double(worldTime)-double(lastRender);
                // A mesh rendered within ~100 ms is on someone's screen now.
                if(age<-5.||age>3600.){p.visible=-1;continue;} // clock mismatch, not occlusion
                p.visible=age<=.10?1:0;
            }
        }
        for(size_t i=0;i<frame.players.size();++i) {
            auto& p=frame.players[i];const auto& pose=poses[i];const auto& source=*p.motion;
            if(pose.indices.empty())continue;
            Array currentArray{};
            if(!Read(p.mesh+source.poseOffset,currentArray)||currentArray.data!=pose.array.data||currentArray.count!=pose.array.count)continue;
            const auto needed=static_cast<std::size_t>(pose.indices.back()+1);
            auto& transforms=transforms_;auto& valid=transformValid_;
            transforms.resize(needed);valid.resize(needed);
            std::fill(valid.begin(),valid.end(),std::uint8_t{0});
            for(int index:pose.indices) valid[index]=Read(pose.array.data+std::uint64_t(index)*sizeof(Transform),transforms[index])&&transforms[index].Valid();
            for(size_t slot=0;slot<22;++slot) {
                int index=source.selected[slot];if(index<0||index>=int(needed)||!valid[index])continue;
                Vector point=transforms[index].translation;bool complete=true;
                if(source.poseOffset==0xA08) {
                    if(index>=int(source.parents.size()))continue;
                    for(int parent=source.parents[index];parent>=0;parent=source.parents[parent]) {
                        if(parent>=int(source.parents.size())||parent>=int(needed)||!valid[parent]){complete=false;break;}
                        point=transforms[parent].Apply(point);
                    }
                }
                point=pose.component.Apply(point);
                if(complete&&point.Valid()&&(point-p.position).Length()<=400){p.bones[slot]=point;p.boneValid[slot]=true;}
            }
            const double spine=(p.bones[0]-p.bones[5]).Length();
            p.hasBones=p.boneValid[0]&&p.boneValid[1]&&p.boneValid[2]&&p.boneValid[5]&&spine>=15&&spine<=200;
            if(p.hasBones)poseMarks_[p.pawn]={p.position,0};
        }
        frame.status="Wardogs motion stream";return frame;
    }
};
}
