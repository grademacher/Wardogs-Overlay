#pragma once
// Grenade and mortar indicator (design 2026-12-10). Throwables and mortar
// shells are new actors per throw/shot (capture 2026-12-10), told apart by
// type name. The index thread feeds the level actor list to ProjectileIndexer,
// which looks up the type of each actor once and the name of each type once;
// the motion reader then reads each indexed actor's position every frame.
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "core/Reader.h"

namespace Wardogs {
struct ProjectileType {std::string_view pattern;ProjectileKind kind;};
// Marked types (Garrett 2026-12-10: frag, Molotov, C4 and mortar shells; not
// smoke or signal grenades). Matched as substrings of the type name; the
// related B_Molotov_TriggerVolume_C / B_Molotov_FireField_C do not contain
// "B_Molotov_C".
inline constexpr std::array<ProjectileType,6> ProjectileTypes{{
    {"B_FragGrenade_C",ProjectileKind::Grenade},
    {"B_Molotov_C",ProjectileKind::Grenade},
    {"B_ThrowableC4_C",ProjectileKind::Grenade},
    {"BP_120x800mm_C",ProjectileKind::MortarShell},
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
struct ProjectileEntry {std::uint64_t actor{},root{};ProjectileKind kind{};Vector position{};bool placed{};};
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
// A ring on flat ground as screen segments {ax,ay,bx,by}, clipped at the
// camera's near plane and the viewport: a shell landing beside the player
// still gets the part of its ring in view.
inline std::vector<std::array<double,4>> GroundRing(const ProjectionContext& projection,Vector center,double radius,int points=32){
    std::vector<std::array<double,4>> out;
    auto at=[&](int i){const double a=2*3.14159265358979*i/points;return Vector{center.x+radius*std::cos(a),center.y+radius*std::sin(a),center.z};};
    for(int i=0;i<points;++i){
        std::array<double,4> s{};
        if(projection.ProjectSegment(at(i),at(i+1),s[0],s[1],s[2],s[3]))out.push_back(s);
    }
    return out;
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
    // roots only for matched actors. A world change clears everything first.
    // Returns true when the index changed.
    bool Update(std::uint64_t world,const std::vector<std::uint64_t>& actors,const PointerOf& typeOf,const PointerOf& rootOf,const NameOf& nameOf){
        bool changed=false;
        if(world!=index_.world){seen_.clear();types_.clear();index_={world,{}};changed=true;}
        std::unordered_set<std::uint64_t> present(actors.begin(),actors.end());
        std::erase_if(seen_,[&](const auto& e){return !present.contains(e.first);});
        std::unordered_set<std::uint64_t> failedNames; // one name read per type per pass
        const auto before=index_.entries.size();
        std::erase_if(index_.entries,[&](const auto& e){return !present.contains(e.actor);});
        changed|=index_.entries.size()!=before;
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
                index_.entries.push_back({actor,root,known->second->kind});changed=true;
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
            out.push_back(ProjectilePositionAddress(e));out.push_back(e.actor+Offsets::ActorOwner);out.push_back(e.actor+Offsets::MinePreviewMarker);}
    }
    // Read mine positions, and the fields of mines not placed yet (same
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
            // Placed only ever turns on: placing a mine spawns a new actor, so a
            // failed read later must not hide a placed one. Unread fields
            // decide nothing; the mine is checked again next pass.
            MineFields fields;
            if(e.placed||!fieldsOf(e.actor,fields))continue;
            const auto state=ClassifyMine(fields);
            if(checks)checks->push_back({e.actor,fields,state,e.position});
            if(state==MineState::Placed){e.placed=true;changed=true;}
        }
        return changed;
    }
    // Forget everything (the index was withdrawn): the next Update rebuilds
    // and reports a change.
    void Reset(){seen_.clear();types_.clear();index_={};}
    const ProjectileIndex& Index() const {return index_;}
    std::size_t NameLookups() const {return nameLookups_;}
    // Projectile-looking type names that matched no row since the last call.
    std::vector<std::string> TakeUnmatched(){return std::exchange(unmatched_,{});}
private:
    static bool IsZero(Vector p){return p.x==0&&p.y==0&&p.z==0;}
    static bool NeedsRead(const ProjectileEntry& e,bool all){return e.kind==ProjectileKind::Mine&&(all||IsZero(e.position)||!e.placed);}
    ProjectileIndex index_;
    std::unordered_map<std::uint64_t,bool> seen_;
    std::unordered_map<std::uint64_t,const ProjectileType*> types_;
    std::vector<std::string> unmatched_;
    std::size_t nameLookups_{};
};
}
