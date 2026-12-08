#pragma once
#include "core/Reader.h"
#include <functional>

namespace Wardogs {
// Only dynamic fields: no names, class discovery, inventory, map lookup or level scan.
// ReadFn must be cache-only. Exactly one scatter batch per capture: every field
// is read at addresses known before the read (seed + pose cache) and validated
// against the same batch afterwards. Failed reads are not retried.
class MotionReader {
    Reader::ReadFn read_;
    Reader::PrefetchFn prefetch_;
    std::function<double()> sampledAt_;
    std::uint64_t base_,world_{};
    // Priority pose rotation state: each pawn's last posed position and how
    // many captures ago it was posed. Aging guarantees no one starves; the
    // movement term serves visibly moving players more often. With one scatter
    // per capture it only orders who keeps their pose when PoseByteCap bites.
    struct PoseMark {Vector position{};std::uint32_t age{};};
    std::unordered_map<std::uint64_t,PoseMark> poseMarks_;
    struct PoseCandidate {std::size_t index;double priority;std::size_t bytes;};
    std::vector<PoseCandidate> poseCandidates_;
    // Pose header and the transform indices it implies, keyed by pawn. The
    // capture reads cached-index transforms in the same batch as the header and
    // only builds bones when that header still equals the cached one; a new
    // header is cached and the player stays unposed for that one capture.
    // An entry is only used while the source's bone map (poseOffset, selected
    // bones, ancestors) still implies exactly the cached indices.
    struct PoseCache { std::uint64_t mesh{}; Array array{}; std::vector<int> indices; int poseOffset=-1; };
    std::unordered_map<std::uint64_t,PoseCache> poseCache_;
    // Pawns whose last header read was implausible while cached: their next
    // plausible header counts as recovered (back to the cache) or changed.
    std::unordered_map<std::uint64_t,bool> badPending_;
    std::vector<int> indexScratch_;
    std::uint64_t captureIndex_{};
    // This reader's own last fresh observation per pawn (and of the local
    // player). Pose/health eligibility is queued on it, because the discovery
    // seed can be 10-25 s old; the seed is the fallback for unseen pawns.
    struct Seen {Vector position{};bool dead{},downed{};};
    std::unordered_map<std::uint64_t,Seen> lastSeen_;
    // Tiered radar-only reads per pawn, for the light/full rotation.
    std::unordered_map<std::uint64_t,std::uint32_t> lightCount_;
    Vector lastLocal_{};bool hasLastLocal_{};
    // Camera of the last successful capture: off-screen culling for this one.
    Camera lastCamera_{};bool hasLastCamera_{};
    // Kind of each queued range, aligned with ranges_, for the page counters.
    std::vector<std::uint8_t> kinds_;std::vector<std::uint64_t> pageScratch_;
    // Per frame.players entry: what this capture queued. Kept aligned with
    // frame.players through every removal.
    struct Plan {bool health{},pose{},cached{},skip{},light{},rootOnly{},wantPose{};}; // skip: radar-only, not read this capture; light: radar-only position + root pointer only; rootOnly: drawn player whose identity is checked by root pointer only
    std::vector<Plan> plans_;
    // Owned by this reader's worker, never published in a Frame. Keep capacity
    // across captures.
    std::vector<Reader::Range> ranges_;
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
    static void IdentityRanges(std::vector<Reader::Range>& ranges,const Player& p) {
        ranges.push_back({p.pawn+Offsets::UObjectClass,8});
        ranges.push_back({p.pawn+Offsets::ActorRootComponent,8});
        if(p.mesh) ranges.push_back({p.pawn+Offsets::MoverMesh,8});
        if(p.state) ranges.push_back({p.state+Offsets::PlayerStatePawn,8});
        ranges.push_back({p.pawn+Offsets::BleedoutState,sizeof(std::uint8_t)});
        if(p.lifeAddress) ranges.push_back({p.lifeAddress,4});
    }
    // Lighter check for a drawn player: root pointer for identity, plus the
    // life fields (bleedout byte, life tag) read on every capture.
    static void LightIdentityRanges(std::vector<Reader::Range>& ranges,const Player& p) {
        ranges.push_back({p.pawn+Offsets::ActorRootComponent,8});
        ranges.push_back({p.pawn+Offsets::BleedoutState,sizeof(std::uint8_t)});
        if(p.lifeAddress) ranges.push_back({p.lifeAddress,4});
    }
    enum class IdentityResult { Match, Missing, Changed };
    IdentityResult RootIdentity(const Player& p) const {
        if(!p.motion)return IdentityResult::Changed;
        std::uint64_t root{};
        if(!Read(p.pawn+Offsets::ActorRootComponent,root))return IdentityResult::Missing;
        return root==p.motion->root?IdentityResult::Match:IdentityResult::Changed;
    }
    // Could this player be on screen, judged on the previous capture's camera?
    // A cone around the view direction: the horizontal FOV widened for the
    // screen diagonal (up to 4:3), the body's angular size, and OnScreenMargin
    // degrees for camera turns between two reads. Players within
    // AlwaysPosedDistance (5 m) always count: their skeleton can reach into view.
    bool OnScreen(const Vector& position) const {
        if(!hasLastCamera_)return true;
        const Vector d=position-lastCamera_.location;const double distance=d.Length();
        if(distance<AlwaysPosedDistance)return true;
        constexpr double rad=3.14159265358979323846/180.;
        const double pitch=lastCamera_.rotation.x*rad,yaw=lastCamera_.rotation.y*rad;
        const Vector forward{std::cos(pitch)*std::cos(yaw),std::cos(pitch)*std::sin(yaw),std::sin(pitch)};
        const double half=std::atan(std::tan(lastCamera_.fov*.5*rad)*1.25)+std::atan(150./distance)+OnScreenMargin*rad;
        if(half>=3.14159265358979323846/2)return true;
        const double cosAngle=(forward.x*d.x+forward.y*d.y+forward.z*d.z)/distance;
        return cosAngle>=std::cos(half);
    }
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
    // Mapped bones plus, for local-space (0xA08) arrays, every ancestor needed
    // to compose them; sorted and unique.
    static void PoseIndices(const MotionSource& source,const Array& array,std::vector<int>& indices) {
        indices.clear();
        for(int index:source.selected) {
            if(index<0||index>=array.count)continue;
            indices.push_back(index);
            if(source.poseOffset==0xA08) {
                int parent=index;
                for(int depth=0;depth<1024;++depth) {
                    if(parent<0||parent>=int(source.parents.size()))break;
                    const int next=source.parents[parent];
                    if(next<0||next>=parent||next>=array.count)break;
                    indices.push_back(next);parent=next;
                }
            }
        }
        std::sort(indices.begin(),indices.end());indices.erase(std::unique(indices.begin(),indices.end()),indices.end());
    }
    void CountPages(const std::vector<Reader::Range>& ranges) {
        auto count=[&](int kind){
            pageScratch_.clear();
            for(std::size_t i=0;i<ranges.size();++i){
                const auto& r=ranges[i];
                if((kind!=PageKind::Total&&kinds_[i]!=kind)||!Pointer(r.address)||!r.size)continue;
                for(auto page=r.address>>12;page<=(r.address+r.size-1)>>12;++page)pageScratch_.push_back(page);
            }
            std::sort(pageScratch_.begin(),pageScratch_.end());
            return std::uint64_t(std::unique(pageScratch_.begin(),pageScratch_.end())-pageScratch_.begin());
        };
        for(int kind=0;kind<PageKind::Count;++kind)pages[kind]+=count(kind);
        ++pageCaptures;
    }
    // Removes players (and their aligned plans) for which drop() returns true.
    template<class Drop> void Remove(std::vector<Player>& players,Drop drop) {
        std::size_t kept=0;
        for(std::size_t i=0;i<players.size();++i) {
            if(drop(players[i]))continue;
            if(kept!=i){players[kept]=std::move(players[i]);plans_[kept]=plans_[i];}
            ++kept;
        }
        players.erase(players.begin()+static_cast<std::ptrdiff_t>(kept),players.end());plans_.resize(kept);
    }
public:
    // Upper bound on pose bytes (headers, component transforms and cached bone
    // transforms) queued in one capture. Above it the lowest-priority players
    // keep position, health and life but get no pose this capture. 1 MB: a
    // local-space (0xA08) pose with ancestors is ~5-6 KB, so 256 KB capped a
    // routine roster at ~45 posed players; 1 MB fits ~150-180 of them.
    static constexpr std::size_t PoseByteCap=1024*1024;
    // Captures where PoseByteCap dropped poses; the worker logs and resets it.
    int poseBudgetHits{};
    // Pose diagnostics for the Reader log (reset by the caller): poses wanted,
    // poses built, and wanted poses lost because the bone array's header moved
    // (the player stays unposed for that capture while the new header is cached).
    int posesWanted{},posesBuilt{},poseHeaderMoves{};
    // Why wanted poses were not built (reset by the caller): header unread,
    // header implausible, new header (moved or first seen: cached, transforms
    // next capture), no longer wanted on this capture's fresh data, component
    // transform unread/invalid/far from the player, too few valid bones; and
    // all of them by distance from the local player (under 100 m, 100-200 m,
    // 200 m and more).
    struct PoseFailures {
        int headerUnread{},headerInvalid{},headerNew{},notWanted{},component{},bones{};
        std::array<int,3> byDistance{};
        int Total() const {return headerUnread+headerInvalid+headerNew+notWanted+component+bones;}
    } poseFailures;
    // Implausible pose headers (reset by the caller): with or without a cache
    // entry (the cache is kept: a transient bad read must not cost a re-cache
    // capture), how many came back to the cached array on the pawn's next
    // header read, and the first few header values per log window.
    struct BadHeader {std::uint64_t data{},cachedData{};std::int32_t count{},capacity{},cachedCount{};};
    struct BadHeaders {
        int withCache{},noCache{},recovered{},changed{},blankBuilt{};
        std::vector<BadHeader> samples;
        static constexpr std::size_t MaxSamples=4;
    } badHeaders;
    // Players nothing draws in detail (no pose, no health: outside ESP range,
    // team-checked friendlies) only feed the radar, which smooths between
    // readings; they are read on every RadarOnlyEvery-th capture, staggered
    // per player. Their 7 descriptors each were most of a full-server read
    // (live 2026-11-26: ~60-70 radar-only of ~85 players, 5-8 ms reads), so
    // most tiered reads are light (2 descriptors, see LightFullEvery).
    // A skipped player is listed as unread, so prediction and the radar keep
    // its last reading. Counters for the Reader log (reset by the caller).
    static constexpr std::uint64_t RadarOnlyEvery=3;
    bool radarOnlyTiering=true; // off only for parity tests against the baseline reader
    int radarOnlyRead{},radarOnlySkipped{};
    // Tiered radar-only reads are light (position + the root component's owner
    // pointer, both on the component, usually one page; instead of 7 fields on
    // 3-4 pages); every LightFullEvery-th of a player's tiered reads is a full
    // identity and life check. Counters reset by the caller.
    static constexpr std::uint32_t LightFullEvery=3;
    int radarOnlyLight{},radarOnlyFull{};
    // Drawn players: two of every LightFullEvery reads check identity by the
    // root pointer only (class, mesh and PlayerState->pawn skipped); life tag,
    // bleedout, health and pose are read every capture. Off only for parity
    // tests against the baseline reader. Counters reset by the caller.
    bool drawnLightChecks=true;
    int drawnLight{},drawnFull{};
    // Off-screen culling: no pose and no health-bar read for a player outside
    // the previous capture's view (see OnScreen). Squad-panel health stays.
    // Counter: poses skipped this way, reset by the caller.
    static constexpr double OnScreenMargin=15,AlwaysPosedDistance=500;
    bool offscreenCulling=true;
    int posesCulled{};
    // Distinct 4 KB pages queued per kind, summed over captures (a page shared
    // by two kinds counts in each; Total is the union). Reset by the caller.
    struct PageKind {enum : int {Base,Identity,Position,Health,Pose,Total,Count};};
    std::array<std::uint64_t,PageKind::Count> pages{};int pageCaptures{};
    MotionReader(std::uint64_t base,Reader::ReadFn read,Reader::PrefetchFn prefetch,std::function<double()> sampledAt={}):read_(std::move(read)),prefetch_(std::move(prefetch)),sampledAt_(std::move(sampledAt)),base_(base){}
    Frame Capture(const Frame& seed,const DrawPolicy& policy) {
        if(!seed.valid||!seed.local.motion||!Pointer(seed.controller)||!Pointer(seed.cameraManager)||seed.cameraOffset<0) return {};
        if(world_!=seed.world){lastLife_.clear();poseMarks_.clear();poseCache_.clear();badPending_.clear();lastSeen_.clear();lightCount_.clear();hasLastLocal_=false;hasLastCamera_=false;world_=seed.world;}
        std::unordered_set<std::uint64_t> roster;
        for(const auto& p:seed.players)roster.insert(p.pawn);
        std::erase_if(lastLife_,[&](const auto& pair){return !roster.contains(pair.first);});
        std::erase_if(poseMarks_,[&](const auto& pair){return !roster.contains(pair.first);});
        std::erase_if(poseCache_,[&](const auto& pair){return !roster.contains(pair.first);});
        std::erase_if(badPending_,[&](const auto& pair){return !roster.contains(pair.first);});
        std::erase_if(lastSeen_,[&](const auto& pair){return !roster.contains(pair.first);});
        std::erase_if(lightCount_,[&](const auto& pair){return !roster.contains(pair.first);});
        ++captureIndex_;
        Frame frame=seed;
        frame.unreadPlayers.clear();frame.identityRejects=frame.lifeRejects=0;frame.captureTime=0;

        // ---- Queue the whole capture: one scatter batch. ----
        auto& ranges=ranges_;
        ranges={{base_+Offsets::GWorld,8},{seed.controller+Offsets::CameraManager,8},
            {seed.controller+Offsets::ControllerPawnCurrent,8},{seed.controller+Offsets::ControllerPawn,8},{seed.controller+Offsets::ControllerPawnAlt,8}};
        kinds_.clear();
        auto tag=[&](int kind){kinds_.resize(ranges.size(),std::uint8_t(kind));};
        tag(PageKind::Base);
        IdentityRanges(ranges,seed.local);tag(PageKind::Identity);
        PositionRange(ranges,*seed.local.motion);tag(PageKind::Position);
        plans_.assign(frame.players.size(),{});
        auto& candidates=poseCandidates_;candidates.clear();
        std::size_t poseBytes=0;
        // Eligibility is judged on this reader's last fresh observation, not
        // the (possibly 10-25 s old) seed. The local position is overwritten by
        // this capture's read before anything else uses it.
        if(hasLastLocal_)frame.local.position=lastLocal_;
        for(std::size_t i=0;i<frame.players.size();++i) {
            auto& p=frame.players[i];
            if(!p.motion)continue;
            const auto& source=*p.motion;
            bool wantHealth{},wantPose{};
            {
                const Seen original{p.position,p.dead,p.downed};
                if(auto seen=lastSeen_.find(p.pawn);seen!=lastSeen_.end()){p.position=seen->second.position;p.dead=seen->second.dead;p.downed=seen->second.downed;}
                wantHealth=WantsHealth(frame,p,policy);wantPose=WantsPose(frame,p,policy);
                const bool espDrawn=policy.espDrawn&&PolicyDrawable(frame,p,policy);
                if(offscreenCulling&&(wantPose||wantHealth)&&!OnScreen(p.position)){
                    if(wantPose){wantPose=false;++posesCulled;}
                    wantHealth=policy.squadPanel&&IsSquadMember(frame,p);
                }
                plans_[i].wantPose=wantPose;
                const Vector judged=p.position;
                p.position=original.position;p.dead=original.dead;p.downed=original.downed;
                bool tiered=false;
                if(radarOnlyTiering&&!wantHealth&&!wantPose&&!espDrawn&&lastSeen_.contains(p.pawn)){
                    if((captureIndex_+(p.pawn>>4))%RadarOnlyEvery!=0){plans_[i].skip=true;++radarOnlySkipped;continue;}
                    ++radarOnlyRead;
                    if(++lightCount_[p.pawn]%LightFullEvery!=0){
                        plans_[i].light=true;++radarOnlyLight;
                        // Identity from the component's owner pointer: same
                        // component as the position, usually the same page.
                        ranges.push_back({source.root+Offsets::ComponentOwner,8});tag(PageKind::Identity);
                        PositionRange(ranges,source);tag(PageKind::Position);
                        continue;
                    }
                    ++radarOnlyFull;tiered=true;
                }
                if(!tiered&&drawnLightChecks&&lastSeen_.contains(p.pawn)&&lastLife_.contains(p.pawn)){
                    if(++lightCount_[p.pawn]%LightFullEvery!=0){plans_[i].rootOnly=true;++drawnLight;}
                    else ++drawnFull;
                }
                if(plans_[i].rootOnly)LightIdentityRanges(ranges,p);else IdentityRanges(ranges,p);
                tag(PageKind::Identity);
                PositionRange(ranges,source);tag(PageKind::Position);
                if(wantPose&&source.poseOffset>=0&&source.componentTransform>=0) {
                    const auto cache=poseCache_.find(p.pawn);
                    bool cached=cache!=poseCache_.end()&&cache->second.mesh==p.mesh&&cache->second.poseOffset==source.poseOffset;
                    if(cached) {
                        // A changed bone map (selected bones or ancestors) for
                        // the same array invalidates the cached index set.
                        PoseIndices(source,cache->second.array,indexScratch_);
                        cached=indexScratch_==cache->second.indices;
                    }
                    plans_[i].cached=cached;
                    const std::size_t bytes=sizeof(Array)+sizeof(Transform)+(cached?cache->second.indices.size()*sizeof(Transform):0);
                    const auto mark=poseMarks_.find(p.pawn);
                    const double age=mark==poseMarks_.end()?1000.:double(mark->second.age);
                    const double moved=mark==poseMarks_.end()?0.:std::min((judged-mark->second.position).Length(),5000.);
                    candidates.push_back({i,age*100.+moved,bytes});
                    poseBytes+=bytes;
                }
            }
            // Inline pawn health floats (live-verified 2026-11-15). The
            // vitality component pair stays an on-demand fallback: no prefetch.
            if(wantHealth) {
                plans_[i].health=true;
                ranges.push_back({p.pawn+Offsets::PawnHealthCurrent,sizeof(float)});
                ranges.push_back({p.pawn+Offsets::PawnHealthMax,sizeof(float)});
                tag(PageKind::Health);
            }
        }
        // Bound pose volume without dropping anyone's position or life update.
        // Priority rotation: staleness (captures since a player's last pose)
        // grows without bound so a crowded view cannot starve anyone, while
        // distance moved since that pose breaks ties toward the players whose
        // skeleton lag is most visible. Never-posed players sort first. A
        // player that does not fit is skipped; smaller ones may still fit.
        if(poseBytes>PoseByteCap) {
            std::stable_sort(candidates.begin(),candidates.end(),[](const auto& a,const auto& b){return a.priority>b.priority;});
            std::size_t queued=0;
            std::size_t kept=0;
            for(const auto& c:candidates) if(queued+c.bytes<=PoseByteCap){queued+=c.bytes;candidates[kept++]=c;}
            candidates.resize(kept);
            ++poseBudgetHits;
            // Queue scatter ranges in roster order.
            std::sort(candidates.begin(),candidates.end(),[](const auto& a,const auto& b){return a.index<b.index;});
        }
        for(const auto& candidate:candidates) {
            const auto i=candidate.index;
            const auto& p=frame.players[i];const auto& source=*p.motion;
            plans_[i].pose=true;
            ranges.push_back({p.mesh+source.poseOffset,sizeof(Array)});
            ranges.push_back({p.mesh+source.componentTransform,sizeof(Transform)});
            if(!plans_[i].cached)continue;
            const auto& cache=poseCache_.find(p.pawn)->second;
            for(int index:cache.indices) ranges.push_back({cache.array.data+std::uint64_t(index)*sizeof(Transform),sizeof(Transform)});
        }
        tag(PageKind::Pose);
        // Age every mark; a player's mark resets to 0 below only once a pose
        // actually produced bones (review 2026-11-20).
        for(auto& entry:poseMarks_) ++entry.second.age;
        ranges.push_back({seed.cameraManager+seed.cameraOffset,0x60});
        // Game clock: stamps this capture with the game frame it belongs to.
        if(Pointer(seed.world))ranges.push_back({seed.world+Offsets::WorldClock,sizeof(double)});
        // Visibility check: per-player mesh LastRenderTime plus the world-time
        // anchor. Inert (no reads) until --watch-visible verifies both offsets
        // and MeshLastRenderVerified flips to true.
        if(Offsets::MeshLastRenderVerified) {
            for(const auto& p:frame.players) if(p.mesh) ranges.push_back({p.mesh+Offsets::MeshLastRenderTime,sizeof(float)});
            if(Pointer(seed.world)) ranges.push_back({seed.world+Offsets::WorldTimeSeconds,sizeof(float)});
        }
        tag(PageKind::Base);
        CountPages(ranges);
        prefetch_(ranges);ranges.clear();
        if(sampledAt_)frame.captureTime=sampledAt_();
        frame.gameTime=0;
        if(double clock{};Pointer(seed.world)&&Read(seed.world+Offsets::WorldClock,clock)&&std::isfinite(clock)&&clock>0&&clock<1e7)frame.gameTime=clock;

        // ---- Validate everything against the same batch. ----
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
        // Radar-only players not read this capture: unread, not removed.
        {std::size_t at=0;Remove(frame.players,[&](Player& p){if(!plans_[at++].skip)return false;frame.unreadPlayers.push_back(p);return true;});}
        std::size_t planAt=0;
        Remove(frame.players,[&](Player& p){
            const bool rootOnly=plans_[planAt].rootOnly;
            if(plans_[planAt++].light) {
                // Light read: the root component must still name this pawn as
                // its owner; life stays as the last full check saw it. A pawn
                // that swapped its root is caught by the next full read.
                std::uint64_t owner{};
                if(!Read(p.motion->root+Offsets::ComponentOwner,owner)){frame.unreadPlayers.push_back(p);return true;}
                if(owner!=p.pawn){++frame.identityRejects;poseCache_.erase(p.pawn);return true;}
                RestoreLife(p);
                return false;
            }
            const auto identity=rootOnly?RootIdentity(p):Identity(p);
            if(identity!=IdentityResult::Match) {
                if(identity==IdentityResult::Missing)frame.unreadPlayers.push_back(p);
                else {++frame.identityRejects;poseCache_.erase(p.pawn);}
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
        for(std::size_t i=0;i<frame.players.size();++i) {
            auto& p=frame.players[i];
            p.hasBones=false;p.boneValid={};p.bones={};p.poseWanted=plans_[i].wantPose;
            if(plans_[i].light){p.health=-1;p.rawHealth=p.rawMaxHealth=0;p.healthSource=0;continue;}
            struct Health {float current,max;} health{};
            auto valid=[](Health h){return std::isfinite(h.current)&&std::isfinite(h.max)&&h.max>0&&h.max<1e6&&h.current>=0&&h.current<=h.max*2;};
            const bool wanted=plans_[i].health;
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
        lastLocal_=frame.local.position;hasLastLocal_=true;
        Remove(frame.players,[&](Player& p){if(Position(*p.motion,p.position))return false;frame.unreadPlayers.push_back(p);return true;});
        for(const auto& p:frame.players)lastSeen_[p.pawn]={p.position,p.dead,p.downed};
        std::array<std::uint8_t,0x60> camera{};
        if(!Read(seed.cameraManager+seed.cameraOffset,camera))return failed("Camera data read failed");
        std::memcpy(&frame.camera.location,camera.data()+0x10,24);std::memcpy(&frame.camera.rotation,camera.data()+0x28,24);std::memcpy(&frame.camera.fov,camera.data()+0x40,4);
        if(!frame.camera.location.Valid()||!frame.camera.rotation.Valid(361)||std::abs(frame.camera.rotation.x)>90||!std::isfinite(frame.camera.fov)||frame.camera.fov<=1||frame.camera.fov>=160)return failed("Camera data invalid");
        lastCamera_=frame.camera;hasLastCamera_=true;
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
            auto& p=frame.players[i];
            // Fresh position and life decide whether the skeleton is still
            // meant to be drawn (e.g. it died or left range this capture).
            if(p.poseWanted&&!WantsPose(frame,p,policy))p.poseWanted=false;
            if(!plans_[i].pose)continue;
            ++posesWanted;
            const auto& source=*p.motion;
            const double meters=(p.position-frame.local.position).Length()/100.;
            auto fail=[&](int& reason){++reason;++poseFailures.byDistance[meters<100?0:meters<200?1:2];};
            Array header{};
            // An unread header proves nothing about the cache: keep it.
            if(!Read(p.mesh+source.poseOffset,header)){fail(poseFailures.headerUnread);continue;}
            auto entry=poseCache_.find(p.pawn);
            const bool cachedArray=plans_[i].cached&&entry!=poseCache_.end()&&entry->second.mesh==p.mesh;
            const bool hit=cachedArray&&header.data==entry->second.array.data&&header.count==entry->second.array.count;
            // All-zero header: live (2026-12-06) every implausible header was
            // all zero and the next read had the cached array again. Emptied
            // header: count 0 on the cached array (live 2026-12-07, in bursts in
            // big fights). The cached array's transforms are already in this
            // batch: build from them (the component and per-bone distance
            // checks still apply).
            const bool blank=cachedArray&&!header.count&&((!header.data&&!header.capacity)||header.data==entry->second.array.data);
            if(blank){
                ++badHeaders.withCache;++badHeaders.blankBuilt;badPending_[p.pawn]=true;
                if(badHeaders.samples.size()<BadHeaders::MaxSamples)
                    badHeaders.samples.push_back({0,entry->second.array.data,0,0,entry->second.array.count});
            }
            if(!hit&&!blank) {
                // Relaxed limits: count up to 2048, removed redundant capacity>4096 check.
                // Implausible: keep the cache. Live (2026-12-06) these were
                // mostly followed by the same array again; erasing cost a
                // second unposed capture to re-cache it.
                if(!Pointer(header.data)||header.count<10||header.count>2048||header.capacity<header.count) {
                    const bool kept=entry!=poseCache_.end()&&entry->second.mesh==p.mesh;
                    if(kept){++badHeaders.withCache;badPending_[p.pawn]=true;}else ++badHeaders.noCache;
                    if(badHeaders.samples.size()<BadHeaders::MaxSamples)
                        badHeaders.samples.push_back({header.data,kept?entry->second.array.data:0,header.count,header.capacity,kept?entry->second.array.count:0});
                    fail(poseFailures.headerInvalid);continue;
                }
                if(badPending_.erase(p.pawn))++badHeaders.changed;
                if(entry!=poseCache_.end()&&entry->second.mesh==p.mesh)++poseHeaderMoves;
                auto& cache=poseCache_[p.pawn];cache.mesh=p.mesh;cache.array=header;cache.poseOffset=source.poseOffset;
                PoseIndices(source,header,cache.indices);
                fail(poseFailures.headerNew);
                continue; // transforms for this header arrive next capture
            }
            if(!blank&&badPending_.erase(p.pawn))++badHeaders.recovered;
            const auto& cache=entry->second;
            // Fresh position and life: a player that died or left range this
            // capture is not posed from transforms queued on the seed.
            if(cache.indices.empty()||!p.poseWanted){fail(poseFailures.notWanted);continue;}
            // Raised translation tolerance 500->800 to tolerate fast movement.
            Transform component{};
            if(!Read(p.mesh+source.componentTransform,component)||!component.Valid()||(component.translation-p.position).Length()>800){fail(poseFailures.component);continue;}
            const auto needed=static_cast<std::size_t>(cache.indices.back()+1);
            auto& transforms=transforms_;auto& valid=transformValid_;
            transforms.resize(needed);valid.resize(needed);
            std::fill(valid.begin(),valid.end(),std::uint8_t{0});
            for(int index:cache.indices) valid[index]=Read(cache.array.data+std::uint64_t(index)*sizeof(Transform),transforms[index])&&transforms[index].Valid();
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
                point=component.Apply(point);
                if(complete&&point.Valid()&&(point-p.position).Length()<=400){p.bones[slot]=point;p.boneValid[slot]=true;}
            }
            const double spine=(p.bones[0]-p.bones[5]).Length();
            p.hasBones=p.boneValid[0]&&p.boneValid[1]&&p.boneValid[2]&&p.boneValid[5]&&spine>=15&&spine<=200;
            if(p.hasBones){poseMarks_[p.pawn]={p.position,0};++posesBuilt;}else fail(poseFailures.bones);
        }
        frame.status="Wardogs motion stream";return frame;
    }
};
}
