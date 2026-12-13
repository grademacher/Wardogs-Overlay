#pragma once
// Grenade and mortar indicator (design 2026-12-10). Throwables and mortar
// shells are new actors per throw/shot (capture 2026-12-10), told apart by
// type name. The index thread feeds the level actor list to ProjectileIndexer,
// which looks up the type of each actor once and the name of each type once;
// the motion reader then reads each indexed actor's position every frame.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "core/Reader.h"

namespace Wardogs {
// gravity/drag: the shell flight model (cm/s^2, 1/cm quadratic drag),
// fitted per shell type; other kinds leave the mortar shell's.
struct ProjectileType {std::string_view pattern;ProjectileKind kind;double gravity=Offsets::ShellGravity,drag=Offsets::ShellDrag;};
// Marked types (Garrett 2026-12-10: frag, Molotov, C4 and mortar shells; not
// smoke or signal grenades). Matched as substrings of the type name; the
// related B_Molotov_TriggerVolume_C / B_Molotov_FireField_C do not contain
// "B_Molotov_C".
inline constexpr std::array<ProjectileType,8> ProjectileTypes{{
    {"B_FragGrenade_C",ProjectileKind::Grenade},
    {"B_Molotov_C",ProjectileKind::Grenade},
    {"B_ThrowableC4_C",ProjectileKind::Grenade},
    {"BP_120x800mm_C",ProjectileKind::MortarShell},
    {"BP_122mm_C",ProjectileKind::MortarShell},  // a 122 mm shell (live 2026-12-13, its gun unknown); flight fit shared with the mortar shell
    // SPH-2 howitzer, BP_155mm_Expensive_C (range capture 2026-12-13, six
    // flights 4-39 s, 0.5-2.3 km): fitted from measured accelerations, landing
    // replay within 11 m at 10 s out and 3 m at 5 s (mortar constants: up to 500 m).
    {"BP_155mm",ProjectileKind::MortarShell,964.,5e-6},
    {"B_AT_Mine_C",ProjectileKind::Mine},   // capture 2026-12-10: static, world position at root+0x210
    {"B_Claymore_C",ProjectileKind::Mine},  // capture 2026-12-10: static, world position at root+0x210
}};
inline const ProjectileType* ClassifyProjectileType(std::string_view name){
    for(const auto& type:ProjectileTypes)if(name.find(type.pattern)!=std::string_view::npos)return &type;
    return nullptr;
}
// Names worth a log line when no table row matches them: a renamed or new
// explosive after a game update.
inline bool LooksLikeProjectile(std::string_view name){
    for(const std::string_view word:{"Grenade","Molotov","C4","Mortar","Shell","Projectile","mm_C","Mine","Claymore"})
        if(name.find(word)!=std::string_view::npos)return true;
    return false;
}
// position: mines only, read on the index thread (they don't move once
// placed); 0,0,0 until the first read. placed: mines only, not the placement
// preview shown while a player holds a mine (see ClassifyMine).
struct ProjectileEntry {std::uint64_t actor{},root{};ProjectileKind kind{};Vector position{};bool placed{},owned{},placedOnce{};std::uint64_t type{},newRoot{};
    const char* typeName{}; // the table row's pattern (static), logged to tell shells apart
};
struct ProjectileIndex {std::uint64_t world{};std::vector<ProjectileEntry> entries;};
// Address of the root's world-space position (Transform translation).
inline std::uint64_t ProjectilePositionAddress(const ProjectileEntry& e){return e.root+Offsets::ProjectileWorldTransform+offsetof(Transform,translation);}
// Farther than this is a bad read, not a projectile. Shells climb 250-500 m
// (capture 2026-12-10), so they get a wider limit: the 300 m one would hide a
// shell aimed at the player until its last ~5 s of flight.
inline constexpr double ProjectilePlausibleCm=300*100.,ShellPlausibleCm=3000*100.;
inline bool ProjectileActive(Vector position,Vector local,ProjectileKind kind=ProjectileKind::Grenade){
    if(!position.Valid()||(position.x==0&&position.y==0&&position.z==0))return false;
    return (position-local).Length()<=(kind==ProjectileKind::MortarShell?ShellPlausibleCm:ProjectilePlausibleCm);
}
// Off-screen pointer (Garrett 2026-12-10: a grenade landing right behind the
// player must still be pointed at). Screen direction (x right, y down, unit
// length) toward a point, from the camera's yaw only: up = ahead, down =
// behind. False when the point is straight above or below the camera.
inline bool OffscreenDirection(const Camera& camera,Vector target,double& x,double& y){
    constexpr double radians=3.14159265358979323846/180.;
    const double yaw=camera.rotation.y*radians,dx=target.x-camera.location.x,dy=target.y-camera.location.y;
    const double ahead=dx*std::cos(yaw)+dy*std::sin(yaw),side=-dx*std::sin(yaw)+dy*std::cos(yaw);
    const double length=std::hypot(ahead,side);
    if(!(length>1))return false;
    x=side/length;y=-ahead/length;return true;
}
// Which kinds the per-frame read takes (bit per ProjectileKind).
inline unsigned ProjectileKindMask(bool grenades,bool mortars,bool mines){
    return (grenades?1u<<unsigned(ProjectileKind::Grenade):0)|(mortars?1u<<unsigned(ProjectileKind::MortarShell):0)|(mines?1u<<unsigned(ProjectileKind::Mine):0);
}
inline constexpr unsigned AllProjectileKinds=~0u;
inline bool KindEnabled(unsigned mask,ProjectileKind kind){return (mask>>unsigned(kind))&1u;}
// Grenade and mine marks: a dot on screen within the radius, and for
// grenades an off-screen arrow within the pointer distance, which may be
// longer than the radius (review 2026-12-11).
enum class GrenadeMark : std::uint8_t {None,Dot,Pointer};
inline GrenadeMark ChooseGrenadeMark(bool mine,double meters,bool onScreen,int radius,int pointer){
    if(onScreen)return meters<=radius?GrenadeMark::Dot:GrenadeMark::None;
    return !mine&&meters<=pointer?GrenadeMark::Pointer:GrenadeMark::None;
}
// Mortar mark label (Garrett 2026-12-10: the dot's distance is hard to judge
// on its own): time to impact, then whole metres from the player to the landing.
inline std::string MortarLabel(double secondsLeft,double meters){
    char text[32];
    std::snprintf(text,sizeof(text),"%.1f s  %d m",std::max(0.,secondsLeft),int(std::lround(meters)));
    return text;
}
// Mine fields that tell a placed mine from the placement preview (firing
// range 2026-12-10 track dumps, 4 previews and 8 placed): the preview has no
// owner and reads 1, 4 at actor+0x348/0x34C; placed mines have an owner and
// read 0, 0 there. Only the full preview pattern hides a mine, so an enemy
// mine whose owner never reaches this client still shows.
struct MineFields {std::uint64_t owner{};std::uint32_t marker{},stage{};};
enum class MineState : std::uint8_t {Preview,Placed};
inline MineState ClassifyMine(const MineFields& f){
    return !f.owner&&f.marker==1&&f.stage==4?MineState::Preview:MineState::Placed;
}
// One mine's fields as read this pass (for the per-mine log line).
struct MineCheck {std::uint64_t actor{};MineFields fields{};MineState state{};Vector position{};};

class ProjectileIndexer {
public:
    using PointerOf=std::function<std::uint64_t(std::uint64_t)>; // 0 on read failure
    using NameOf=std::function<std::string(std::uint64_t type)>;  // "" on failure
    using PositionOf=std::function<bool(std::uint64_t address,Vector& out)>;
    using MineFieldsOf=std::function<bool(std::uint64_t actor,MineFields& out)>; // false on read failure
    // Feed the current actor list. Types are looked up only for actors not
    // seen before (a failed lookup is retried next call), names once per type,
    // roots only for matched actors; indexed actors have their type and root
    // read again each call, so a reused address does not keep an old kind or
    // root (review 2026-12-11; a new root counts once read twice in a row). A
    // world change clears everything first. A list much shorter than the last
    // one is a bad read and removes nothing, unless it stays that short for
    // ShortListPasses reads in a row (a real drop, e.g. end-of-round cleanup).
    // Returns true when the index changed.
    bool Update(std::uint64_t world,const std::vector<std::uint64_t>& actors,const PointerOf& typeOf,const PointerOf& rootOf,const NameOf& nameOf){
        bool changed=false;
        if(world!=index_.world){seen_.clear();types_.clear();index_={world,{}};lastCount_=0;changed=true;}
        bool shortRead=lastCount_>=ShortListMin&&actors.size()<lastCount_*ShortListShare;
        shortReads_=shortRead?shortReads_+1:0;
        if(shortReads_>=ShortListPasses){shortRead=false;shortReads_=0;}
        if(!shortRead){
            lastCount_=actors.size();
            std::unordered_set<std::uint64_t> present(actors.begin(),actors.end());
            std::erase_if(seen_,[&](const auto& e){return !present.contains(e.first);});
            const auto before=index_.entries.size();
            std::erase_if(index_.entries,[&](const auto& e){return !present.contains(e.actor);});
            changed|=index_.entries.size()!=before;
        }
        // Re-check what is indexed. A failed read decides nothing.
        for(auto it=index_.entries.begin();it!=index_.entries.end();){
            const auto type=typeOf(it->actor);
            if(type&&type!=it->type){seen_.erase(it->actor);it=index_.entries.erase(it);changed=true;continue;}
            const auto root=type?rootOf(it->actor):0;
            if(root&&root!=it->root){
                if(root==it->newRoot){const auto typeName=it->typeName;*it={it->actor,root,it->kind};it->type=type;it->typeName=typeName;changed=true;}
                else it->newRoot=root;
            }else if(root)it->newRoot=0;
            ++it;
        }
        std::unordered_set<std::uint64_t> failedNames; // one name read per type per pass
        for(const auto actor:actors){
            if(!actor||seen_.contains(actor))continue;
            const auto type=typeOf(actor);
            if(!type)continue; // retried next call
            auto known=types_.find(type);
            if(known==types_.end()){
                if(failedNames.contains(type))continue;
                const auto name=nameOf(type);
                if(name.empty()){failedNames.insert(type);continue;} // retried next call
                ++nameLookups_;
                const auto* match=ClassifyProjectileType(name);
                if(!match&&LooksLikeProjectile(name))unmatched_.push_back(name);
                known=types_.emplace(type,match).first;
            }
            if(known->second){
                const auto root=rootOf(actor);
                if(!root)continue; // retried next call
                ProjectileEntry entry{actor,root,known->second->kind};entry.type=type;entry.typeName=known->second->pattern.data();
                index_.entries.push_back(entry);changed=true;
            }
            seen_.emplace(actor,true);
        }
        return changed;
    }
    // Actors Update would look up: lets the caller batch their type reads.
    std::vector<std::uint64_t> Unseen(const std::vector<std::uint64_t>& actors) const {
        std::vector<std::uint64_t> out;
        for(const auto a:actors)if(a&&!seen_.contains(a))out.push_back(a);
        return out;
    }
    // Mine addresses to read (position, owner, preview marker): mines not read
    // yet or not placed yet, or all (refresh).
    void MineAddresses(bool all,std::vector<std::uint64_t>& out) const {
        out.clear();
        for(const auto& e:index_.entries)if(NeedsRead(e,all)){
            out.push_back(ProjectilePositionAddress(e));
            if(!e.owned){out.push_back(e.actor+Offsets::ActorOwner);out.push_back(e.actor+Offsets::MinePreviewMarker);}}
    }
    // Read mine positions, and the fields of mines without an owner (same
    // choice as MineAddresses). True when a placed mine moved or a mine became
    // placed. checks (optional) gets each mine whose fields were read.
    bool RefreshMines(const PositionOf& read,const MineFieldsOf& fieldsOf,bool all,std::vector<MineCheck>* checks=nullptr){
        bool changed=false;
        if(checks)checks->clear();
        for(auto& e:index_.entries){
            if(!NeedsRead(e,all))continue;
            Vector p{};
            if(!read(ProjectilePositionAddress(e),p)||!p.Valid()||IsZero(p))continue;
            // An unplaced mine (the placement preview) follows the player and is
            // not drawn: keep its position but don't republish for it.
            if((p-e.position).Length()>1){e.position=p;changed|=e.placed;}
            // An owner makes placed final (placing a mine spawns a new actor).
            // An ownerless mine (an enemy's, or a preview read before the game
            // set its marker) shows only after two reads in a row say placed,
            // is checked again on each refresh and is hidden when the preview
            // pattern shows. Unread fields decide nothing.
            MineFields fields;
            if(e.owned||!fieldsOf(e.actor,fields))continue;
            const auto state=ClassifyMine(fields);
            bool placed=state==MineState::Placed;
            e.owned=placed&&fields.owner;
            if(placed&&!e.owned&&!e.placed){placed=e.placedOnce;e.placedOnce=true;}
            if(!placed)e.placedOnce=state==MineState::Placed;
            if(checks)checks->push_back({e.actor,fields,state,e.position});
            if(placed!=e.placed){e.placed=placed;changed=true;}
        }
        return changed;
    }
    // Forget everything (the index was withdrawn): the next Update rebuilds
    // and reports a change.
    void Reset(){seen_.clear();types_.clear();index_={};lastCount_=0;shortReads_=0;nameLookups_=0;}
    const ProjectileIndex& Index() const {return index_;}
    std::size_t NameLookups() const {return nameLookups_;}
    // Projectile-looking type names that matched no row since the last call.
    std::vector<std::string> TakeUnmatched(){return std::exchange(unmatched_,{});}
private:
    static bool IsZero(Vector p){return p.x==0&&p.y==0&&p.z==0;}
    static bool NeedsRead(const ProjectileEntry& e,bool all){return e.kind==ProjectileKind::Mine&&(all||IsZero(e.position)||!e.placed);}
    static constexpr std::size_t ShortListMin=100;  // lists this long or longer are checked for short reads
    static constexpr double ShortListShare=.75;      // a list under this share of the last one is a bad read
    static constexpr int ShortListPasses=3;          // ...unless it stays that short this many reads in a row
    ProjectileIndex index_;std::size_t lastCount_{};int shortReads_{};
    std::unordered_map<std::uint64_t,bool> seen_;
    std::unordered_map<std::uint64_t,const ProjectileType*> types_;
    std::vector<std::string> unmatched_;
    std::size_t nameLookups_{};
};
}
