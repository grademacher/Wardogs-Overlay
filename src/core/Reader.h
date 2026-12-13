#pragma once

#include "core/Offsets.h"
#include "core/Target.h"
#include "core/Equipment.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <cstring>
#include <functional>
#include <string>
#include <map>
#include <cstdio>
#include <unordered_map>
#include <vector>
#include <chrono>
#include <unordered_set>
#include <memory>

// Adapted from the MIT-licensed reference/wardogs project.
// All addresses are build-specific; failed reads never become valid actors.
namespace Wardogs {
struct Vector {
    double x{}, y{}, z{};
    Vector operator+(Vector b) const { return {x+b.x,y+b.y,z+b.z}; }
    Vector operator-(Vector b) const { return {x-b.x,y-b.y,z-b.z}; }
    Vector operator*(double s) const { return {x*s,y*s,z*s}; }
    double Dot(Vector b) const { return x*b.x+y*b.y+z*b.z; }
    Vector Cross(Vector b) const { return {y*b.z-z*b.y,z*b.x-x*b.z,x*b.y-y*b.x}; }
    double Length() const { return std::sqrt(Dot(*this)); }
    bool Valid(double limit=1e8) const {
        return std::isfinite(x)&&std::isfinite(y)&&std::isfinite(z)
            &&std::abs(x)<limit&&std::abs(y)<limit&&std::abs(z)<limit;
    }
};
static_assert(sizeof(Vector)==24);
struct Quaternion { double x{},y{},z{},w{1}; };
struct Transform {
    Quaternion rotation{};
    Vector translation{};
    double pad0{};
    Vector scale{1,1,1};
    double pad1{};
    bool Valid() const {
        double n=rotation.x*rotation.x+rotation.y*rotation.y+rotation.z*rotation.z+rotation.w*rotation.w;
        return std::isfinite(n)&&n>.25&&n<4&&translation.Valid(1e8)&&scale.Valid(100)
            &&scale.x>.001&&scale.y>.001&&scale.z>.001;
    }
    Vector Apply(Vector p) const {
        p={p.x*scale.x,p.y*scale.y,p.z*scale.z};
        const double n=std::sqrt(rotation.x*rotation.x+rotation.y*rotation.y+rotation.z*rotation.z+rotation.w*rotation.w);
        Vector q{rotation.x/n,rotation.y/n,rotation.z/n};
        Vector t=q.Cross(p)*2;
        return p+t*(rotation.w/n)+q.Cross(t)+translation;
    }
};
static_assert(sizeof(Transform)==0x60);
static_assert(offsetof(Transform,translation)==0x20);
static_assert(offsetof(Transform,scale)==0x40);
struct Array { std::uint64_t data{}; std::int32_t count{}, capacity{}; };
static_assert(sizeof(Array)==16);
struct Camera { Vector location{},rotation{}; float fov{}; };
// Grenade and mortar indicator (design 2026-12-10): what a capture carries.
// Mine: placed AT mines and claymores; static once placed.
enum class ProjectileKind : std::uint8_t {Grenade,MortarShell,Mine};
// A projectile read this capture inside the plausibility distance.
struct ActiveProjectile {std::uint64_t actor{};ProjectileKind kind{};Vector position{};const char* typeName{};};
// Predicted landing of a mortar shell; secondsLeft > 0.
struct ShellImpact {std::uint64_t actor{};Vector point{};double secondsLeft{};};
// Construct once for a rendered frame; all points and segments share exactly
// the same camera basis, viewport and focal length. No memory reads occur here.
class ProjectionContext {
    Vector location_{},forward_{},right_{},up_{};
    double width_{},height_{},focal_{};
    bool valid_{};
public:
    ProjectionContext(const Camera& camera,double width,double height):
        location_(camera.location),width_(width),height_(height){
        valid_=camera.location.Valid()&&camera.rotation.Valid(361)&&
            std::isfinite(width)&&std::isfinite(height)&&width>0&&height>0&&
            std::isfinite(camera.fov)&&camera.fov>1&&camera.fov<179;
        if(!valid_)return;
        constexpr double radians=3.14159265358979323846/180.;
        const double pitch=camera.rotation.x*radians,yaw=camera.rotation.y*radians;
        forward_={std::cos(pitch)*std::cos(yaw),std::cos(pitch)*std::sin(yaw),std::sin(pitch)};
        Vector right{-std::sin(yaw),std::cos(yaw),0},up=forward_.Cross(right);
        const double roll=camera.rotation.z*radians;const auto flatRight=right;
        right_=right*std::cos(roll)-up*std::sin(roll);
        up_=flatRight*std::sin(roll)+up*std::cos(roll);
        focal_=width/(2*std::tan(camera.fov*radians/2));
    }
    bool Project(Vector world,double& x,double& y) const {
        if(!valid_||!world.Valid())return false;
        const Vector delta=world-location_;
        const double z=delta.Dot(forward_);
        if(z<=1)return false;
        x=width_/2+delta.Dot(right_)*focal_/z;
        y=height_/2-delta.Dot(up_)*focal_/z;
        return std::isfinite(x)&&std::isfinite(y);
    }
    bool ProjectSegment(Vector a,Vector b,double& ax,double& ay,double& bx,double& by,bool viewport=true) const {
        if(!valid_||!a.Valid()||!b.Valid())return false;
        constexpr double nearPlane=1.01;
        const double da=(a-location_).Dot(forward_),db=(b-location_).Dot(forward_);
        if(da<nearPlane&&db<nearPlane)return false;
        if(da<nearPlane)a=a+(b-a)*((nearPlane-da)/(db-da));
        else if(db<nearPlane)b=b+(a-b)*((nearPlane-db)/(da-db));
        if(!Project(a,ax,ay)||!Project(b,bx,by))return false;
        if(!viewport)return true;
        double first=0,last=1;const double dx=bx-ax,dy=by-ay;
        auto clip=[&](double direction,double distance){
            if(std::abs(direction)<1e-12)return distance>=0;
            const double t=distance/direction;
            if(direction<0)first=std::max(first,t);else last=std::min(last,t);
            return first<=last;
        };
        if(!clip(-dx,ax)||!clip(dx,width_-ax)||!clip(-dy,ay)||!clip(dy,height_-ay))return false;
        bx=ax+last*dx;by=ay+last*dy;ax+=first*dx;ay+=first*dy;return true;
    }
};
// Convenience wrappers for occasional callers. Hot render loops reuse a context.
inline bool Project(const Camera& camera,Vector world,double width,double height,double& x,double& y){
    return ProjectionContext(camera,width,height).Project(world,x,y);
}
inline bool ProjectSegment(const Camera& camera,Vector a,Vector b,double width,double height,
                           double& ax,double& ay,double& bx,double& by,bool viewport=true){
    return ProjectionContext(camera,width,height).ProjectSegment(a,b,ax,ay,bx,by,viewport);
}

// Indices match the existing renderer's 22 semantic bone slots, not game indices.
// Discovered by the metadata reader, then reused by the bounded motion reader.
struct MotionSource {
    std::uint64_t root{},type{};
    int rootTransform=-1,componentTransform=-1,poseOffset=-1;
    std::array<int,22> selected{};
    std::vector<int> parents;
    // Component-space reference (bind) pose of the selected bones, from the
    // skeleton asset; empty when the asset's reference pose was unreadable.
    std::array<Vector,22> reference{};bool hasReference=false;
};
// A pose array still holding the skeleton's reference pose is not animated:
// live 2026-12-09 (--watch-pose, ~30 downs) downed players' bone arrays held
// the standing reference pose for single reads or for seconds, identical to
// the centimetre across players. Drawn, that is the downed skeleton flashing
// to a standing one ~1 m up. Real animation never matches the bind pose at
// head, pelvis, hands and feet together, so require all compared slots within
// 1 cm (component space) and at least four of them.
inline constexpr std::array<int,6> ReferenceCheckSlots{0,5,8,13,16,21}; // head, pelvis, foot_l, hand_l, foot_r, hand_r
inline bool IsReferencePose(const std::array<Vector,22>& componentSpace,const std::array<bool,22>& valid,const MotionSource& source){
    if(!source.hasReference)return false;
    int compared=0;
    for(int slot:ReferenceCheckSlots){
        if(!valid[slot])continue;
        if((componentSpace[slot]-source.reference[slot]).Length()>1.)return false;
        ++compared;
    }
    return compared>=4;
}
inline constexpr std::array<int,22> FallbackBones{9,7,6,4,2,1,145,146,147,148,10,11,12,22,122,123,124,125,64,65,66,76};
// Geometric, name-independent semantic bone mapping. Wardogs skeletons share a
// fixed core (indices 0-9: root..head, a contiguous chain rising to the head);
// appendage ordering varies per character skeleton (live survey 2026-11-13:
// 356- and 448-bone families with identical cores but different limb indices,
// which is why the fixed table above renders scrambled limbs on the 448
// family). The reference pose is a standing pose, so limbs are identifiable
// structurally: legs are pelvis-child chains reaching the ground, arms are
// chest-child chains reaching lateral extrema, and the hand is the chain node
// that branches into fingers (>=3 children). +x is the character's left.
// parents/ref are the reference skeleton table (RefBoneInfo/RefBonePose
// accumulated to component space). Returns false when the topology does not
// match the expected humanoid layout; selected keeps -1 for any slot that
// could not be identified.
inline bool ClassifyBones(const std::vector<int>& parents,const std::vector<Vector>& ref,std::array<int,22>& selected) {
    selected.fill(-1);
    const int n=static_cast<int>(parents.size());
    if(n<16||static_cast<int>(ref.size())!=n)return false;
    for(int i=0;i<n;++i)if(parents[i]>=i||parents[i]<-1)return false;
    for(int i=1;i<10;++i)if(parents[i]!=i-1)return false; // fixed core chain
    if(!ref[1].Valid(1e6)||!ref[9].Valid(1e6)||ref[9].z<ref[1].z+50)return false; // standing pose
    // Fixed core slots: head, neck, chest, spine3, spine1, pelvis.
    selected[0]=9;selected[1]=7;selected[2]=6;selected[3]=4;selected[4]=2;selected[5]=1;
    std::vector<std::vector<int>> children(n);
    for(int i=0;i<n;++i)if(parents[i]>=0)children[parents[i]].push_back(i);
    auto extremum=[&](int start,bool lowest){
        int best=start;std::vector<int> stack{start};
        while(!stack.empty()){
            const int i=stack.back();stack.pop_back();
            if(lowest?ref[i].z<ref[best].z:std::abs(ref[i].x)>std::abs(ref[best].x))best=i;
            for(int c:children[i])stack.push_back(c);
        }
        return best;
    };
    auto chainFrom=[&](int tip,int stop){ // [child-of-stop ... tip]
        std::vector<int> chain;
        for(int i=tip;i>=0&&i!=stop;i=parents[i])chain.push_back(i);
        std::reverse(chain.begin(),chain.end());return chain;
    };
    // Legs: pelvis children near pelvis height whose subtree reaches the ground.
    std::vector<std::vector<int>> legs;
    for(int c:children[1]){
        if(c<10||std::abs(ref[c].x)<3||std::abs(ref[c].x)>40||std::abs(ref[c].z-ref[1].z)>25)continue;
        if(const int low=extremum(c,true);ref[low].z<25){
            auto chain=chainFrom(low,1);
            if(chain.size()>=3)legs.push_back(chain);
        }
    }
    if(legs.size()==2){
        std::sort(legs.begin(),legs.end(),[&](const auto& a,const auto& b){return ref[a[0]].x>ref[b[0]].x;}); // +x = left first
        for(int side=0;side<2;++side){
            const auto& chain=legs[side];const int base=side?14:6;
            selected[base]=chain[0];selected[base+1]=chain[1];selected[base+2]=chain[2];
            if(chain.size()>=4)selected[base+3]=chain[3];
        }
    }
    // Arms: chest children whose subtree reaches a lateral extremity.
    std::vector<std::vector<int>> arms;
    for(int c:children[6]){
        if(c<10)continue;
        if(const int tip=extremum(c,false);std::abs(ref[tip].x)>40){
            auto chain=chainFrom(tip,6);
            if(chain.size()>=3)arms.push_back(chain);
        }
    }
    if(arms.size()==2){
        std::sort(arms.begin(),arms.end(),[&](const auto& a,const auto& b){return ref[a[0]].x>ref[b[0]].x;});
        for(int side=0;side<2;++side){
            const auto& chain=arms[side];const int base=side?18:10;
            selected[base]=chain[0];
            if(chain.size()>=2)selected[base+1]=chain[1];
            if(chain.size()>=3)selected[base+2]=chain[2];
            // Hand: the last link with substantial lateral growth. Twist
            // helper bones branch off every arm link, so child-count rules
            // misfire; growth does not (uarm->larm->hand advance ~10-20 cm,
            // finger segments extend the chain by only ~2 cm each).
            int hand=-1;
            for(size_t k=1;k<chain.size();++k)
                if(std::abs(ref[chain[k]].x)-std::abs(ref[chain[k-1]].x)>5)hand=static_cast<int>(k);
            if(hand>=0&&std::abs(ref[chain[hand]].x)>=15&&std::abs(ref[chain[hand]].x)<=100)selected[base+3]=chain[hand];
        }
    }
    return true;
}
inline std::vector<int> RequiredBones(const std::array<int,22>& selected,const std::vector<int>& parents,int count,bool local) {
    std::vector<int> indices;
    for(int index:selected) {
        if(index<0||index>=count)continue;
        indices.push_back(index);
        if(local)for(int depth=0;depth<count;++depth) {
            if(index>=int(parents.size()))break;
            const int parent=parents[index];
            if(parent<0||parent>=index||parent>=count)break;
            indices.push_back(parent);index=parent;
        }
    }
    std::sort(indices.begin(),indices.end());indices.erase(std::unique(indices.begin(),indices.end()),indices.end());
    return indices;
}
// What the motion reader did about a player's skeleton on its latest capture
// (diagnostics: the F6 ESP dump). BlankHeld: the bone array's header read
// empty, drawn with the last real pose on the fresh component transform.
enum class PoseNote : std::uint8_t {None,NotWanted,OffScreen,NoSetup,OverCap,HeaderUnread,HeaderInvalid,HeaderNew,NoLongerWanted,Component,TooFewBones,Reference,Built,BlankHeld,BlankFromArray,ReferenceHeld};
inline const char* PoseNoteText(PoseNote note){
    constexpr const char* text[]={"not read","not wanted (range/team/life)","off screen","no skeleton setup yet","over the pose byte cap","header unread","header implausible","new header (bones next read)","no longer wanted","component transform bad","too few bones","reference pose","built","empty header, last pose held","empty header, from the old array","reference pose, last real pose held"};
    return text[static_cast<int>(note)];
}
struct VehicleModel;
struct Player {
    std::uint64_t pawn{},state{},mesh{};
    Vector position{};
    std::array<Vector,22> bones{};
    std::uint64_t factionData{};
    std::uint32_t factionId{};
    std::array<std::uint32_t,4> squad{};
    std::array<bool,22> boneValid{};
    std::string faction,name;
    double factionObservedAt{};
    int team=-1, health=-1;
    // Visibility check (mesh LastRenderTime vs world time): -1 unknown
    // (unverified offsets or unreadable), 0 occluded, 1 recently rendered.
    int visible=-1;
    std::string weapon;WeaponKind weaponKind=WeaponKind::Other;
    // 0 disabled, 1 inventory unavailable, 2 no held item, 3 tag read failed,
    // 4 name unresolved (empty or not an item tag), 5 unknown item tag (raw
    // label shown), 6 known item.
    int weaponStatus{};
    double playerValue=-1;
    bool downed=false,dead=false,hasBones=false;
    // Root component's attach parent (root+0xF0) and, when that is a vehicle,
    // the vehicle's group (VehicleIndex): seated players draw head and spine only.
    std::uint64_t attachParent{},seatedIn{};
    // Seat labels (2026-12-12): the hands field (PawnHandsOnControls; -1
    // unread), the vehicle gun this player operates, and riding in the APC.
    int hands=-1;
    std::shared_ptr<const VehicleModel> operating;
    std::uint64_t operatingGroup{}; // the operated gun's group (its vehicle, or the placed weapon)
    bool inApc=false;
    // The motion reader meant to draw this player's skeleton this capture
    // (in range, on screen, alive), whether or not the pose was built.
    bool poseWanted=false;
    PoseNote poseNote=PoseNote::None;
    // Kept from the previous roster scan because this scan's read of the
    // player failed (Reader::Read retain); diagnostics only.
    bool retained=false;
    std::shared_ptr<const MotionSource> motion;
    std::uint64_t lifeAddress{};
    std::uint64_t vitality{};
    int healthSource{}; // 0 unavailable, 1 vitality component, 2 inline fallback
    float rawHealth{},rawMaxHealth{};
    int bleedoutState=-1;
    std::uint32_t lifeId{};
    int lifeKind=-1; // unknown, or Alive=0 / Critical=1 / Dead=2
    double lifeObservedAt{}; // capture time of confirmed tag, never renewed by read failures
};
enum class BleedoutState : std::uint8_t { BleedingOut=0,HoldingOn=1,GivingUp=2,Max=3 };
inline void ResolveLife(Player& p,bool hasHealth,float current,int bleedout) {
    // The replicated vitality tag distinguishes alive / critical / dead.
    // Bleedout describes a substate and zero is also the default on live pawns.
    // It cannot override a recognized vitality tag or prove death on its own.
    p.bleedoutState=bleedout;
    if(p.lifeKind==0) {p.dead=false;p.downed=false;}
    else if(p.lifeKind==1) {p.dead=false;p.downed=true;}
    else if(p.lifeKind==2) {p.dead=true;p.downed=false;}
    else if(bleedout==static_cast<int>(BleedoutState::GivingUp)) {p.dead=true;p.downed=false;}
    else if(bleedout==static_cast<int>(BleedoutState::HoldingOn)) {p.dead=false;p.downed=true;}
    else if(bleedout==static_cast<int>(BleedoutState::BleedingOut)) {
        if(hasHealth&&current>0.01f) {p.dead=false;p.downed=false;}
    }
    // An unknown/unreadable byte (-1) or an unrecognized value must NOT
    // re-resolve from health alone: downed players can carry positive bleedout
    // HP, and flipping them "alive" on a transient byte miss was the observed
    // ESP/radar flicker. Only a positively read byte or tag contradicts the
    // previous state; genuine revives flip the byte to BleedingOut.
    if(p.dead)p.health=0;
}
enum class Relation { Unknown, Friendly, Enemy };
inline double DiscoveryCooldownMs(double workMs);
inline double DiscoveryBudgetMs(double workMs) {
    // Keep a successful roster usable through the next longer discovery cycle.
    // Dynamic positions still refresh separately and stale visual samples expire.
    return std::isfinite(workMs)?std::clamp(workMs*2.0+DiscoveryCooldownMs(workMs)+2000.0,12000.0,42000.0):12000.0;
}
// Metadata scans touch the whole roster and are the expensive path on 100-player
// servers. Give the DMA a long idle window after each completed scan; the fast
// motion stream continues independently during this cooldown.
inline double DiscoveryCooldownMs(double workMs) {return std::clamp(workMs*2.5,10000.0,25000.0);}
// The motion stream is the hot path. Give the DMA a real gap after heavy
// captures so it never pins the PCIe bus, and let light captures run faster
// without adding artificial latency spikes.
inline double MotionCooldownMs(double workMs,bool successful=true) {
    // Successful captures idle half their work time (<=67% transfer duty).
    // Relaxed from equal-idle (50% duty) 2026-11-18: a 15-minute live session
    // at the 60 Hz setting showed zero transport errors with work 9-11 ms,
    // where the old rule capped effective rate at ~50 Hz. Failure backoff is
    // unchanged — actual errors still get a long cooldown.
    return successful?std::clamp(workMs*0.5,1.0,75.0):std::clamp(workMs*3.0,50.0,250.0);
}

inline Relation TeamRelation(const Player& a,const Player& b) {
    if(a.squad!=std::array<std::uint32_t,4>{} && a.squad==b.squad) return Relation::Friendly;
    if(a.factionData && a.factionData==b.factionData) return Relation::Friendly;
    if(a.factionId && b.factionId) return a.factionId==b.factionId?Relation::Friendly:Relation::Enemy;
    if(!a.faction.empty()&&!b.faction.empty()) return a.faction==b.faction?Relation::Friendly:Relation::Enemy;
    if(a.team>=0&&b.team>=0) return a.team==b.team?Relation::Friendly:Relation::Enemy;
    return Relation::Unknown;
}
// A vehicle part read this capture (vehicle ESP, design 2026-12-11; see
// core/Vehicles.h). points: the model's per-frame bones in world space, in
// VehicleModel::read order; pointValid marks the ones read well.
struct VehicleView {
    std::uint64_t actor{},group{};
    bool gun=false;
    Transform world{};
    std::shared_ptr<const VehicleModel> model;
    std::vector<Vector> points;std::vector<bool> pointValid;
    bool occupied=false,localInside=false;
    Vector aim{};bool aimValid=false; // guns aimed by a joint's axis (model aimBone): the world direction this capture
    bool manned=false; // a gun someone operates this capture: its line draws only then (Garrett 2026-12-13)
    std::shared_ptr<const std::string> label;              // the group's label (index thread), null until named
    std::uint64_t factionData{};std::uint32_t factionId{}; // the vehicle's own team (group's hull), 0 when unread
    Relation occupants=Relation::Unknown;                 // from the players inside: Enemy if any is
};
// A vehicle's team (2026-12-12): the players inside decide when there are
// any (a stolen vehicle belongs to whoever is in it), else its own team.
inline Relation VehicleRelation(const Player& local,Relation occupants,std::uint64_t factionData,std::uint32_t factionId){
    if(occupants!=Relation::Unknown)return occupants;
    if(local.factionData&&factionData==local.factionData)return Relation::Friendly;
    if(local.factionId&&factionId)return local.factionId==factionId?Relation::Friendly:Relation::Enemy;
    return Relation::Unknown;
}
inline Relation VehicleRelation(const Player& local,const VehicleView& v){return VehicleRelation(local,v.occupants,v.factionData,v.factionId);}
// A hull beyond the part range on the radar (design 2026-12-13): its
// position from the vehicle index (10 Hz), nothing read for it per frame.
struct VehicleBlip {
    std::uint64_t group{};Vector position{};
    bool occupied=false,localInside=false;
    std::uint64_t factionData{};std::uint32_t factionId{};
    Relation occupants=Relation::Unknown;
};
struct Frame {
    std::uint64_t world{};
    Camera camera{};
    Player local{};
    std::vector<Player> players;
    // Only read failures, never confirmed removals or unknown life transitions.
    std::vector<Player> unreadPlayers;
    int identityRejects{},lifeRejects{};
    // Steady-clock seconds (as Seconds()) at the midpoint of the capture's
    // scatter read; 0 when unknown. The interpolation buffer stamps samples with it.
    double captureTime{};
    // Game world clock (Offsets::WorldClock) read in the same capture: the
    // game frame the positions belong to. 0 when unread or implausible.
    double gameTime{};
    int slots{};
    bool valid=false;
    bool resetVisual=false; // positively observed world/possession change
    std::string status="Waiting for Wardogs world";
    std::uint64_t controller{},cameraManager{};
    int cameraOffset=-1;
    std::array<std::uint32_t,3> lifeTags{}; // alive, critical, dead
    // Local squad component's member array (PlayerState pointers, provisional).
    // Robust squad signal for matchmade squads, whose shared-Guid behaviour is
    // unverified; pre-made squads also match by Guid (Player.squad).
    std::vector<std::uint64_t> squadMemberStates;
    // Grenades and mortar shells read this capture (index from the projectile
    // thread), and mortar landing predictions made from them (motion thread).
    std::vector<ActiveProjectile> projectiles;
    std::vector<ShellImpact> shellImpacts;
    std::vector<VehicleView> vehicles;
    std::vector<VehicleBlip> vehicleBlips; // hulls beyond the part range (radar), from the index
};
// What the ESP will actually draw. Readers use it to skip poses and health for
// players that would be filtered out anyway.
struct DrawPolicy {
    bool bones=false;double boneDistance=0;bool teamCheck=true,squadOnEsp=true,showDowned=false,healthBars=false,squadPanel=false;
    bool espDrawn=false; // ESP draws players at all (boxes, labels), not only skeleton/health
};
// Squad membership: shared Guid (pre-made squads, verified 2026-11-15) or
// presence in the local squad component's member-state array (matchmade
// squads, provisional signal logged via the 'squad N' metric).
inline bool IsSquadMember(const Frame& frame,const Player& p){
    const std::array<std::uint32_t,4> zero{};
    if(frame.local.squad!=zero&&p.squad==frame.local.squad)return true;
    return std::find(frame.squadMemberStates.begin(),frame.squadMemberStates.end(),p.state)!=frame.squadMemberStates.end();
}
inline bool PolicyDrawable(const Frame& frame,const Player& p,const DrawPolicy& policy) {
    if(p.dead||(p.downed&&!policy.showDowned))return false;
    if((p.position-frame.local.position).Length()/100>policy.boneDistance)return false;
    return !policy.teamCheck||TeamRelation(frame.local,p)==Relation::Enemy||(policy.squadOnEsp&&IsSquadMember(frame,p));
}
inline bool WantsPose(const Frame& frame,const Player& p,const DrawPolicy& policy) {
    return policy.bones&&PolicyDrawable(frame,p,policy);
}
inline bool WantsHealth(const Frame& frame,const Player& p,const DrawPolicy& policy) {
    return (policy.healthBars&&PolicyDrawable(frame,p,policy))||(policy.squadPanel&&IsSquadMember(frame,p));
}
// True when the new policy can make a player newly wanted that earlier
// captures skipped; shrinking the set needs no rescan.
inline bool PolicyNeedsRescan(const DrawPolicy& before,const DrawPolicy& after) {
    return before.teamCheck!=after.teamCheck||before.squadOnEsp!=after.squadOnEsp||before.showDowned!=after.showDowned||
        before.bones!=after.bones||after.boneDistance>before.boneDistance;
}
inline bool Pointer(std::uint64_t p) { return p>=0x10000&&p<0x0000800000000000ULL; }
inline void AppendUtf8(std::string& out,std::uint32_t c) {
    if (c<0x80) out.push_back(static_cast<char>(c));
    else if (c<0x800) { out.push_back(char(0xC0|(c>>6)));out.push_back(char(0x80|(c&63))); }
    else if(c<0x10000) { out.push_back(char(0xE0|(c>>12)));out.push_back(char(0x80|((c>>6)&63)));out.push_back(char(0x80|(c&63))); }
    else { out.push_back(char(0xF0|(c>>18)));out.push_back(char(0x80|((c>>12)&63)));out.push_back(char(0x80|((c>>6)&63)));out.push_back(char(0x80|(c&63))); }
}
inline std::string Utf8(const std::vector<char16_t>& chars) {
    std::string out;
    for (std::size_t i=0;i<chars.size()&&chars[i];++i) {
        std::uint32_t c=chars[i];
        if (c>=0xD800&&c<=0xDBFF) {
            if(i+1>=chars.size()||chars[i+1]<0xDC00||chars[i+1]>0xDFFF) return {};
            c=0x10000+((c-0xD800)<<10)+(chars[++i]-0xDC00);
        } else if(c>=0xDC00&&c<=0xDFFF) return {};
        if(c>=32) AppendUtf8(out,c);
    }
    return out;
}
class Reader {
public:
    struct Range {std::uint64_t address;std::size_t size;};
    using ReadFn=std::function<bool(std::uint64_t,void*,std::size_t)>;
    using PrefetchFn=std::function<void(const std::vector<Range>&)>;
    Reader(std::uint64_t base,ReadFn read,PrefetchFn prefetch={}):base_(base),read_(std::move(read)),prefetch_(std::move(prefetch)){}
    // Name resolution normally uses the compiled-in GNames RVA. --find-anchors
    // overrides it at runtime while validating candidate pools; the cache must
    // be dropped because every resolved id came from the old anchor. A
    // discovered layout index goes first in decode order; -1 keeps the
    // default order.
    void SetGNamesAnchor(std::uint64_t rva,int layout=-1) { gnamesRva_=rva; gnamesLayout_=layout; names_.clear(); nameMisses_.clear(); }
    // Bulk read for section scanning. Same failure contract as Read: partial
    // transfers report failure rather than handing back torn data.
    bool ReadRaw(std::uint64_t address,void* destination,std::size_t length) const {
        return Pointer(address)&&length>0&&length<=64ull*1024*1024&&read_(address,destination,length);
    }
    template<class T> bool Read(std::uint64_t address,T& value) const {
        value={};
        const bool complete=Pointer(address)&&read_(address,&value,sizeof(value));
        if(!complete) value={};
        return complete;
    }
    std::uint64_t Ptr(std::uint64_t address) const {
        std::uint64_t p{};return Read(address,p)&&Pointer(p)?p:0;
    }
    std::vector<std::uint64_t> Pointers(std::uint64_t address,int max) const {
        Array a{};
        if(!Read(address,a)||!Pointer(a.data)||a.count<=0||a.count>max||a.capacity<a.count||a.capacity>max*4) return {};
        std::vector<std::uint64_t> result(a.count);
        if(!read_(a.data,result.data(),result.size()*8)) return {};
        return result;
    }
    std::string PlayerName(std::uint64_t state) const {
        // Wardogs has a replicated public-name FString in addition to the
        // engine name. Do not substitute platform IDs or clan tags for names.
        for(auto offset:{Offsets::PlayerPublicName,Offsets::PlayerName}) {
            Array text{};
            if(!Read(state+offset,text)||!Pointer(text.data)||text.count<2||text.count>128||text.capacity<text.count||text.capacity>1024)continue;
            std::vector<char16_t> chars(text.count);
            if(!read_(text.data,chars.data(),chars.size()*sizeof(char16_t))||chars.back()!=0)continue;
            auto name=Utf8(chars);
            if(!name.empty())return name;
        }
        return {};
    }
    // Seconds a failed name read is not retried. The projectile index thread
    // sets it short: a type it misses must be retried on its next pass.
    double nameMissHold=30.;
    std::string Name(std::uint32_t id) {
        if(auto it=names_.find(id);it!=names_.end()) return it->second;
        if((id>>16)>8191) return {};
        // Negative cache (review 2026-11-20): an unresolvable id used to be
        // re-decoded through all four layouts on every call. Misses expire
        // after 30 s so a briefly unreadable pool page can't stick.
        const double now=std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        if(auto miss=nameMisses_.find(id);miss!=nameMisses_.end()){
            if(now-miss->second<nameMissHold) return {};
            nameMisses_.erase(miss);
        }
        // A discovered layout preference decodes first; the rest stay as
        // fallback because a single id can occasionally decode by luck.
        std::array<int,4> order{};int n=0;
        if(gnamesLayout_>=0&&gnamesLayout_<4) order[n++]=gnamesLayout_;
        for(int i=0;i<4;++i) if(i!=gnamesLayout_) order[n++]=i;
        std::string text;
        for(int which:order) {
            text=NameDecode(id,which);
            if(!text.empty()) break;
        }
        if(names_.size()>16384) names_.clear();
        if(!text.empty()) names_[id]=text;
        else {if(nameMisses_.size()>4096)nameMisses_.clear();nameMisses_[id]=now;}
        return text;
    }
    // Decode through one specific pool layout (anchor discovery/diagnostics;
    // uncached). The supplied builds use different pool layouts.
    std::string NameVia(std::uint32_t id,int layout) {
        if((id>>16)>8191) return {};
        return NameDecode(id,layout);
    }

    bool Position(std::uint64_t pawn,Vector& out,MotionSource* source=nullptr) const {
        auto root=Ptr(pawn+Offsets::ActorRootComponent);
        if(!root) return false;
        if(source) {source->root=root;source->type=Ptr(pawn+Offsets::UObjectClass);}
        Transform t{};
        for(auto offset:{0x1D0,0x1E0,0x210})
            if(Read(root+offset,t)&&t.Valid()) {out=t.translation;if(source) source->rootTransform=offset;return true;}
        return Read(root+Offsets::SceneRelativeLocation,out)&&out.Valid();
    }
    Frame Capture(const DrawPolicy& policy,bool playerNames=false,bool weapons=false) {
        const bool bones=policy.bones;const double boneDistance=policy.boneDistance;
        captureStarted_=std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        Frame frame;
        std::uint64_t world{};
        if(!Read(base_+Offsets::GWorld,world)){frame.status="World read unavailable";return frame;}
        if(world&&!Pointer(world)){frame.status="World pointer invalid";return frame;}
        frame.world=world;
        if(world!=world_) {lifeTags_={};lifeProbed_.clear();finalDeaths_.clear();previousPlayers_.clear();previousLocal_={};names_.clear();nameMisses_.clear();maps_.clear();world_=world;}
        if(!world) return frame;

        auto controller=Controller(world);
        frame.controller=controller;
        if(!controller) {frame.status="Waiting for local controller";return frame;}
        auto pawn=Ptr(controller+Offsets::ControllerPawnCurrent);
        if(!pawn) pawn=Ptr(controller+Offsets::ControllerPawn);
        if(!pawn) pawn=Ptr(controller+Offsets::ControllerPawnAlt);
        if(!pawn) {frame.status="Waiting for local pawn";return frame;}
        frame.local.pawn=pawn;
        frame.local.state=Ptr(pawn+Offsets::PawnPlayerState);
        if(!frame.local.state) frame.local.state=Ptr(controller+Offsets::ControllerPlayerState);
        auto localMotion=std::make_shared<MotionSource>();
        if(!Position(pawn,frame.local.position,localMotion.get())) {frame.status="Local position unavailable";return frame;}
        frame.local.motion=localMotion;
        Metadata(frame.local);
        // Squad membership for matchmade squads: the Guid at +0x140 is shared
        // in pre-made squads (verified 2026-11-15), but random squads may not
        // share it. The local squad component's member array is the
        // roster-independent signal — carries to the render side via Frame.
        if(Offsets::SquadOffsetsVerified&&frame.local.state){
            if(auto squad=Ptr(frame.local.state+Offsets::PlayerStateSquad)){
                Array members{};
                if(Read(squad+Offsets::SquadMembers,members)&&Pointer(members.data)&&members.count>0&&members.count<=16){
                    std::vector<std::uint64_t> states(members.count);
                    if(ReadRaw(members.data,states.data(),states.size()*8))
                        frame.squadMemberStates=std::move(states);
                }
            }
        }
        if(previousLocal_.pawn==frame.local.pawn&&previousLocal_.state==frame.local.state)CarryFaction(frame.local,previousLocal_);
        previousLocal_=frame.local;
        auto gameState=Ptr(world+Offsets::WorldGameState);
        if(!gameState) {frame.status="Waiting for GameState";return frame;}
        Array stateArray{};
        if(!Read(gameState+Offsets::GameStatePlayerArray,stateArray)||stateArray.count<0||stateArray.count>2048||
           stateArray.capacity<stateArray.count||stateArray.capacity>8192||
           (stateArray.count&&!Pointer(stateArray.data))) {
            frame.status="Player array header unavailable";return frame;
        }
        std::vector<std::uint64_t> states(stateArray.count);
        if(!states.empty()&&!read_(stateArray.data,states.data(),states.size()*8)) {
            frame.status="Player array contents unavailable";return frame;
        }
        frame.slots=static_cast<int>(states.size());
        if(prefetch_) {
            std::vector<Range> ranges;
            // Same filter as the ESP for pose prefetch, judged on the last scan's
            // faction/life/squad. No usable previous entry: prefetch anyway (a
            // stale miss only costs an on-demand read).
            auto wantsPose=[&](std::uint64_t state,std::uint64_t actor,const Vector* position){
                const auto it=previousPlayers_.find(state);
                if(it==previousPlayers_.end()||it->second.player.pawn!=actor||captureStarted_-it->second.time>5) return true;
                Player cached=it->second.player;
                if(position) cached.position=*position;
                return WantsPose(frame,cached,policy);
            };
            for(auto state:states) if(Pointer(state)) ranges.push_back({state,0x600});
            prefetch_(ranges);ranges.clear();
            for(auto state:states) if(Pointer(state)) {
                if(auto actor=Ptr(state+Offsets::PlayerStatePawn)) ranges.push_back({actor,0x900});
                if(playerNames)for(auto offset:{Offsets::PlayerPublicName,Offsets::PlayerName}){Array text{};if(Read(state+offset,text)&&Pointer(text.data)&&text.count>0&&text.count<=128&&text.capacity>=text.count&&text.capacity<=1024)ranges.push_back({text.data,std::size_t(text.count)*2});}
            }
            prefetch_(ranges);ranges.clear();
            if(auto manager=Ptr(controller+Offsets::CameraManager)) ranges.push_back({manager+Offsets::CurrentCameraCache,0x60});
            for(auto state:states) if(Pointer(state)) {
                auto actor=Ptr(state+Offsets::PlayerStatePawn);
                if(!actor) continue;
                if(weapons)if(auto inventory=Ptr(actor+Offsets::PlayerInventory))ranges.push_back({inventory+Offsets::InventoryHeldItem,8});
                if(auto root=Ptr(actor+Offsets::ActorRootComponent)) ranges.push_back({root,0x280});
                if constexpr (Offsets::CurrentHealthVerified) if(auto vitality=Ptr(actor+Offsets::VitalityComponent)) ranges.push_back({vitality,0x180});
                if(auto faction=Ptr(state+Offsets::PlayerStateFactionComponent)) ranges.push_back({faction,0x140});
                if(bones&&wantsPose(state,actor,nullptr)) if(auto mesh=Ptr(actor+Offsets::MoverMesh)) ranges.push_back({mesh,0xA40});
            }
            prefetch_(ranges);
            ranges.clear();
            if(weapons)for(auto state:states)if(Pointer(state)){
                auto actor=Ptr(state+Offsets::PlayerStatePawn);
                auto inventory=actor?Ptr(actor+Offsets::PlayerInventory):0;
                auto held=inventory?Ptr(inventory+Offsets::InventoryHeldItem):0;
                if(held)ranges.push_back({held+Offsets::HeldItemId,8});
            }
            // Read the preferred pose arrays in one scatter batch, not one
            // synchronous DMA round trip for every individual player's bones.
            if(bones) for(auto state:states) if(Pointer(state)) {
                auto actor=Ptr(state+Offsets::PlayerStatePawn);
                auto mesh=actor?Ptr(actor+Offsets::MoverMesh):0;
                Vector position;
                if(!mesh||!Position(actor,position)||(position-frame.local.position).Length()/100>boneDistance||!wantsPose(state,actor,&position)) continue;
                for(auto offset:{0xA18,0x630,0x620,0xA08}) {
                    Array pose;
                    if(Read(mesh+offset,pose)&&Pointer(pose.data)&&pose.count>=10&&pose.count<=1024&&pose.capacity>=pose.count) {
                        auto map=Map(mesh);
                        if(offset==0xA08&&!map)continue;
                        const auto indices=RequiredBones(map?map->selected:FallbackBones,map?map->parents:std::vector<int>{},pose.count,offset==0xA08);
                        for(int index:indices)ranges.push_back({pose.data+std::uint64_t(index)*sizeof(Transform),sizeof(Transform)});
                        break;
                    }
                }
            }
            prefetch_(ranges);
        }
        if(!ReadCamera(controller,frame.camera,&frame.cameraManager,&frame.cameraOffset)) {frame.status="Camera unavailable: verify Wardogs build offsets";return frame;}
        const std::unordered_set<std::uint64_t> present(states.begin(),states.end());
        std::erase_if(previousPlayers_,[&](const auto& entry){return !present.contains(entry.first)||captureStarted_-entry.second.time>5;});
        auto retain=[&](std::uint64_t state){
            auto it=previousPlayers_.find(state);
            if(it!=previousPlayers_.end()&&it->second.player.pawn!=pawn){frame.players.push_back(it->second.player);frame.players.back().retained=true;}
        };
        for(auto state:states) {
            if(!Pointer(state)) continue;
            Player player{};player.state=state;
            if(!Read(state+Offsets::PlayerStatePawn,player.pawn)){retain(state);continue;}
            if(!Pointer(player.pawn)||player.pawn==pawn){previousPlayers_.erase(state);continue;}
            auto previous=previousPlayers_.find(state);
            if(previous!=previousPlayers_.end()&&previous->second.player.pawn!=player.pawn)previousPlayers_.erase(previous);
            std::uint64_t type{};
            if(!Read(player.pawn+Offsets::UObjectClass,type)){retain(state);continue;}
            if(!Pointer(type)){previousPlayers_.erase(state);continue;}
            // GameState.PlayerArray already contains player states. Do not
            // require a hard-coded player UClass index; that index is build
            // dependent and can make the entire roster disappear.
            auto motion=std::make_shared<MotionSource>();
            if(!Position(player.pawn,player.position,motion.get())){retain(state);continue;}
            Metadata(player);

            if(!Read(player.pawn+Offsets::MoverMesh,player.mesh)){
                auto old=previousPlayers_.find(state);
                player.mesh=old==previousPlayers_.end()?0:old->second.player.mesh;
            }
            if(!Pointer(player.mesh))player.mesh=0;
            if(playerNames)player.name=PlayerName(state);
            if(weapons){
                player.weaponStatus=1;
                auto inventory=Ptr(player.pawn+Offsets::PlayerInventory);
                auto held=inventory?Ptr(inventory+Offsets::InventoryHeldItem):0;
                if(inventory)player.weaponStatus=2;
                if(held){
                    std::uint32_t id{};player.weaponStatus=3;
                    if(Read(held+Offsets::HeldItemId,id)&&id){
                        // Discovery cadence only; Name() caches. No class-name
                        // fallback: every held item's class is WDItem (2026-12-12).
                        const auto tag=Name(id);
                        auto item=DescribeItem(tag);
                        // Empty label: the id decoded to nothing, to a name
                        // outside the item namespace, or to a bare prefix.
                        if(item.label.empty())player.weaponStatus=4;
                        else {
                            player.weapon=std::move(item.label);player.weaponKind=item.kind;
                            player.weaponStatus=item.known?6:5;
                        }
                    }
                }
            }
            if(auto it=previousPlayers_.find(state);it!=previousPlayers_.end()){
                const auto& old=it->second.player;
                if(old.mesh==player.mesh&&old.motion&&old.motion->root==motion->root&&old.motion->type==motion->type){
                    if(playerNames&&player.name.empty())player.name=old.name;
                    CarryFaction(player,old);
                }
            }
            // Skeleton setup also for players up to SetupMargin beyond skeleton
            // range that have none yet, so a player walking into range between
            // roster scans (1.5-5 s apart) is posed at once instead of after
            // the next scan. A setup is carried to later scans, so this costs
            // one setup per player.
            bool hadSetup=false;
            if(auto it=previousPlayers_.find(state);it!=previousPlayers_.end()){
                const auto& old=it->second.player;
                hadSetup=old.mesh==player.mesh&&old.motion&&old.motion->root==motion->root&&old.motion->poseOffset>=0;
            }
            DrawPolicy setupPolicy=policy;setupPolicy.boneDistance+=SetupMargin;
            if(player.mesh&&(WantsPose(frame,player,policy)||(!hadSetup&&WantsPose(frame,player,setupPolicy))))
                player.hasBones=Skeleton(player,motion.get());
            // Carried also while skeletons are off (F6 hides the ESP): live
            // 2026-12-09 every player was 'no skeleton setup yet' right after
            // F6 turned the ESP back on, until the next roster scan.
            if(!player.hasBones)if(auto it=previousPlayers_.find(state);it!=previousPlayers_.end()){
                const auto& old=it->second.player;
                // Only a setup over none: a setup this scan kept for a player
                // whose arrays all hold the reference pose must not be wiped
                // by an older scan's empty one (live 2026-12-09: on-screen
                // downed players stayed 'no skeleton setup yet').
                if(old.mesh==player.mesh&&old.motion&&old.motion->root==motion->root&&old.motion->type==motion->type&&motion->poseOffset<0&&old.motion->poseOffset>=0){
                    motion->poseOffset=old.motion->poseOffset;motion->componentTransform=old.motion->componentTransform;
                    motion->selected=old.motion->selected;motion->parents=old.motion->parents;
                    motion->reference=old.motion->reference;motion->hasReference=old.motion->hasReference;
                }
            }
            player.motion=motion;
            previousPlayers_[state]={player,captureStarted_};
            frame.players.push_back(std::move(player));
        }
        frame.lifeTags=lifeTags_;
        frame.valid=true;frame.status="Wardogs connected";
        return frame;
    }
private:
    std::uint64_t base_,world_{};
    std::uint64_t gnamesRva_=Offsets::GNames;
    int gnamesLayout_=-1;
    // Single-layout decode. Accepts only complete, printable-ASCII entries: a
    // wrong pool layout often decodes misaligned entries into printable
    // CJK/wide garbage, and rejecting non-ASCII lets Name() fall through to
    // the layout that decodes real (ASCII) engine names instead of stopping
    // at junk.
    std::string NameDecode(std::uint32_t id,int which) {
        struct Layout {int table,stride,header,data;};
        // Layout #0 is live-verified on the current build (2026-11-15, manual
        // block decode): custom FNameEntry format [8-byte hash][4-byte header:
        // len<<6][name], entries 8-aligned, id = byte offset / 8, block
        // pointers from pool+0x10. It MUST be tried first: the 516586 layout
        // (table at NamePoolBlocks=0x20) reads real blocks too and decodes
        // plausible-but-wrong names, so an unordered first-match fallback
        // silently returns garbage for some ids (dump owners, 'd', etc.).
        static const Layout layouts[4]{{0x10,8,8,0xC},{int(Offsets::NamePoolBlocks),8,8,0xC},{0,1,0,2},{0x10,2,0,2}};
        if(which<0||which>=4) return {};
        const auto& layout=layouts[which];
        auto block=Ptr(base_+gnamesRva_+layout.table+std::uint64_t(id>>16)*8);
        if(!block) return {};
        auto entry=block+std::uint64_t(id&0xFFFF)*layout.stride;
        std::uint16_t header{};
        if(!Read(entry+layout.header,header)) return {};
        std::uint8_t flag{};
        const bool fixedLength=layout.stride==8&&layout.header==8&&Read(entry+10,flag)&&flag==2;
        const int length=fixedLength?22:header>>6;
        if(length<=0||length>512) return {};
        std::string candidate;
        if(header&1) {
            std::vector<char16_t> data(length);
            if(!read_(entry+layout.data,data.data(),length*2)) return {};
            candidate=Utf8(data);
        } else {
            candidate.resize(length);
            if(!read_(entry+layout.data,candidate.data(),length)) return {};
        }
        if(candidate.empty()||std::any_of(candidate.begin(),candidate.end(),[](unsigned char c){return c<32||c>126;})) return {};
        return candidate;
    }
    double captureStarted_{};
    ReadFn read_;
    PrefetchFn prefetch_;
    std::array<std::uint32_t,3> lifeTags_{};
    std::unordered_set<std::uint32_t> lifeProbed_; // anchor ids already probed for neighbor life tags (per world)
public:
    int lifeNeighborProbes_{}; // diagnostics: neighbor probes run
    int referencePoses{}; // diagnostics: discovery skeletons skipped as the unanimated reference pose
private:
    std::unordered_map<std::uint64_t,bool> finalDeaths_;
    Player previousLocal_;
    void CarryFaction(Player& p,const Player& old) const {
        if(!p.factionId&&p.faction.empty()&&p.team<0&&(!p.factionData||p.factionData==old.factionData)&&old.factionObservedAt>0&&captureStarted_-old.factionObservedAt<=3){
            p.factionData=old.factionData;p.factionId=old.factionId;p.faction=old.faction;p.team=old.team;p.squad=old.squad;p.factionObservedAt=old.factionObservedAt;
        }
    }
    struct PreviousPlayer {Player player;double time;};
    std::unordered_map<std::uint64_t,PreviousPlayer> previousPlayers_;
    struct BoneMap {std::vector<int> parents;std::array<int,22> selected;std::array<Vector,22> reference{};bool hasReference=false;};
    std::unordered_map<std::uint32_t,std::string> names_;
    std::unordered_map<std::uint32_t,double> nameMisses_;
    std::unordered_map<std::uint64_t,BoneMap> maps_;


    std::uint64_t Controller(std::uint64_t world) const {
        std::vector<std::uint64_t> instances{Ptr(world+Offsets::GameInstance)};
        if(auto engine=Ptr(base_+Offsets::GEngine)) {
            instances.push_back(Ptr(engine+Offsets::GameInstance));
            instances.push_back(Ptr(engine+Offsets::GameInstanceAlt));
        }
        for(auto instance:instances) if(instance)
            for(auto local:Pointers(instance+Offsets::LocalPlayers,16))
                if(auto controller=Ptr(local+Offsets::LocalPlayerController)) return controller;
        return 0;
    }
    bool ReadCamera(std::uint64_t controller,Camera& camera,std::uint64_t* managerOut=nullptr,int* offsetOut=nullptr) const {
        auto manager=Ptr(controller+Offsets::CameraManager);
        if(!manager) return false;
        for(auto offset:{0x1560,0x1E40,0x350,0xC40}) {
            std::array<std::uint8_t,0x60> raw{};
            if(!Read(manager+offset,raw)) continue;
            Camera candidate{};
            std::memcpy(&candidate.location,raw.data()+0x10,24);
            std::memcpy(&candidate.rotation,raw.data()+0x28,24);
            std::memcpy(&candidate.fov,raw.data()+0x40,4);
            if(candidate.location.Valid()&&candidate.rotation.Valid(361)&&std::abs(candidate.rotation.x)<=90
                &&std::isfinite(candidate.fov)&&candidate.fov>1&&candidate.fov<160) {camera=candidate;if(managerOut)*managerOut=manager;if(offsetOut)*offsetOut=offset;return true;}
        }
        return false;
    }
    // The vitality tags are registered together, so their name ids sit close
    // in the pool (live 2026-11-15: Critical 0x21E5E, Dead 0x21E64, Alive
    // 0x21E69). Until now the Critical id was learned only once a downed
    // player was read by name, so the first downed players of a match went
    // unrecognized in the motion stream and were drawn as alive. Probe the
    // ids around a recognized one by name, once per anchor id per world.
    static constexpr std::uint32_t LifeNeighborRadius=64;
    void LearnLifeNeighbors(std::uint32_t anchor) {
        if((lifeTags_[0]&&lifeTags_[1]&&lifeTags_[2])||!lifeProbed_.insert(anchor).second) return;
        const std::uint32_t low=anchor&0xFFFF,block=anchor&~0xFFFFu;
        const std::uint32_t first=low>LifeNeighborRadius?low-LifeNeighborRadius:0;
        const std::uint32_t last=std::min<std::uint32_t>(low+LifeNeighborRadius,0xFFFF);
        constexpr std::array<const char*,3> names{"State.Player.Vitality.Alive","State.Player.Vitality.Critical","State.Player.Vitality.Dead"};
        for(std::uint32_t offset=first;offset<=last;++offset) {
            const std::uint32_t id=block|offset;
            if(id==anchor) continue;
            const auto text=Name(id);
            for(std::size_t kind=0;kind<names.size();++kind)
                if(!lifeTags_[kind]&&text==names[kind]) lifeTags_[kind]=id;
            if(lifeTags_[0]&&lifeTags_[1]&&lifeTags_[2]) break;
        }
        ++lifeNeighborProbes_;
    }
    std::string Tag(std::uint64_t address) {
        std::uint32_t id{};return Read(address,id)?Name(id):std::string{};
    }
    void Faction(Player& p,std::uint64_t component,std::uint64_t directComponent=0) {
        if(!component&&!directComponent) return;
        auto faction=component?Ptr(component+Offsets::FactionComponentFaction):0;
        // Live finding 2026-11-19: the reflected WDPlayerStateSession::
        // FactionComponent (state+0x5F0) points directly at the same component
        // the 0x240 chain reaches via +0x80 — use it when the primary hop fails.
        if(!faction)faction=directComponent;
        // Post-season the faction object holds the tag id directly
        // (FactionData==0); on older layouts it sits one hop deeper.
        const auto data=faction?(Offsets::FactionData?Ptr(faction+Offsets::FactionData):faction):0;
        p.factionData=data;
        if(Offsets::GenericTeamIdVerified) {
            std::uint8_t team=255;
            if(data&&Read(data+Offsets::GenericTeamId,team)&&team<=32) p.team=team;
        }
        std::uint32_t id{};
        if(data) Read(data+Offsets::FactionTag,id);
        if(!id) Read(component+Offsets::FactionComponentTag,id);
        if(!id) Read(component+Offsets::FactionComponentTagAlt,id);
        p.factionId=id;
        if(id) p.faction=Name(id); // decorative; stays unresolved while the name pool is unreachable
        if(p.faction=="None") {p.faction.clear();p.factionId=0;}
    }



    void Metadata(Player& p) {
        if(p.state) {

            Faction(p,Ptr(p.state+Offsets::PlayerStateFactionComponent),Ptr(p.state+Offsets::PlayerStateFactionComponentAlt));
            if(p.factionId||!p.faction.empty()||p.team>=0)p.factionObservedAt=captureStarted_;
            if(Offsets::SquadOffsetsVerified)
                if(auto squad=Ptr(p.state+Offsets::PlayerStateSquad)) Read(squad+Offsets::SquadId,p.squad);
        }

        auto vitality=Ptr(p.pawn+Offsets::VitalityComponent);
        p.vitality=vitality;
        struct Health {float current,max;} h{};
        auto validHealth=[](Health h){return std::isfinite(h.current)&&std::isfinite(h.max)&&h.current>=0&&h.max>0&&h.max<1e6&&h.current<=h.max*2;};
        bool hasHealth=Read(p.pawn+Offsets::PawnHealthCurrent,h.current)&&Read(p.pawn+Offsets::PawnHealthMax,h.max)&&validHealth(h);
        p.healthSource=hasHealth?2:0; // inline pawn floats (live-verified 2026-11-15): one less pointer hop; vitality component is the fallback
        if(!hasHealth&&Offsets::CurrentHealthVerified&&vitality&&Read(vitality+Offsets::VitalityCurrent,h.current)&&Read(vitality+Offsets::VitalityMax,h.max)&&validHealth(h)){hasHealth=true;p.healthSource=1;}
        p.health=-1;p.rawHealth=p.rawMaxHealth=0;
        // CurrentDeathState+0x10/0x14 are bleedout time and fall alpha, not HP.
        if(hasHealth){p.rawHealth=h.current;p.rawMaxHealth=h.max;}
        if(hasHealth)
            p.health=static_cast<int>(std::clamp(h.current/h.max*100.f,0.f,100.f));
        std::uint8_t bleedout{};
        const bool hasBleedout=Offsets::BleedoutByteVerified&&Read(p.pawn+Offsets::PawnVitalityState+Offsets::VitalityStateBleedoutByte,bleedout);
        // The PlayerState tag is the only life-tag source. The pawn-side
        // fallback (Offsets::PawnLifeTag, pawn+0x80C) was removed 2026-11-20:
        // --probe-life read it as 0 in all 12,437 samples (alive, critical and
        // dead players) — it is the vitality struct's start, not a tag.
        std::string life;
        auto recognized=[](const std::string& tag){return tag=="State.Player.Vitality.Dead"||tag=="State.Player.Vitality.Critical"||tag=="State.Player.Vitality.Alive";};
        if(p.state) life=Tag(p.state+Offsets::PlayerStateLifeTag);
        // Retain the tag's address for fast change detection in the motion stream.
        p.lifeAddress=p.state?p.state+Offsets::PlayerStateLifeTag:0;
        if(p.lifeAddress)Read(p.lifeAddress,p.lifeId);
        if(p.lifeId&&recognized(life)){
            lifeTags_[life=="State.Player.Vitality.Alive"?0:life=="State.Player.Vitality.Critical"?1:2]=p.lifeId;
            LearnLifeNeighbors(p.lifeId);
        }
        // Name-independent tag learning: the bleedout byte plus health
        // positively identify the state a raw tag id accompanied, so remember
        // the association. The motion stream then classifies by id alone
        // (frame.lifeTags), which keeps working through byte-read misses and
        // needs no name pool. Vitality tag ids are per-state globals, so every
        // player confirms the same mapping.
        if(p.lifeId&&hasBleedout){
            const int learned=bleedout==static_cast<std::uint8_t>(BleedoutState::HoldingOn)?1:
                bleedout==static_cast<std::uint8_t>(BleedoutState::GivingUp)?2:
                bleedout==static_cast<std::uint8_t>(BleedoutState::BleedingOut)&&hasHealth&&h.current>0.01f?0:-1;
            if(learned>=0){
                // Learn only unseen ids; never relabel. Tag ids are per-state
                // globals shared by the whole roster, so a mid-transition read
                // (byte flipped, tag not yet updated) must not move an id and
                // misclassify every player in that state.
                if(std::find(lifeTags_.begin(),lifeTags_.end(),p.lifeId)==lifeTags_.end())
                    lifeTags_[learned]=p.lifeId;
            }
        }
        p.lifeKind=life=="State.Player.Vitality.Dead"?2:life=="State.Player.Vitality.Critical"?1:life=="State.Player.Vitality.Alive"?0:-1;
        if(p.lifeKind<0&&p.lifeId){
            const auto learned=std::find(lifeTags_.begin(),lifeTags_.end(),p.lifeId);
            if(learned!=lifeTags_.end())p.lifeKind=static_cast<int>(learned-lifeTags_.begin());
        }
        if(p.lifeKind>=0)p.lifeObservedAt=captureStarted_;
        if(auto it=finalDeaths_.find(p.pawn);it!=finalDeaths_.end())p.dead=it->second;
        ResolveLife(p,hasHealth,h.current,hasBleedout?bleedout:-1);
        finalDeaths_[p.pawn]=p.dead;
    }
    const BoneMap* Map(std::uint64_t mesh) {
        auto asset=Ptr(mesh+Offsets::SkinnedAsset);
        if(!asset) asset=Ptr(mesh+0x5A8);
        if(!asset) return nullptr;
        if(auto it=maps_.find(asset);it!=maps_.end()) return &it->second;
        Array a{};
        if(!Read(asset+Offsets::RawRefBoneInfo,a)||!Pointer(a.data)||a.count<16||a.count>1024||a.capacity<a.count) return nullptr;
        struct Info {std::uint32_t name,number;std::int32_t parent;};
        static_assert(sizeof(Info)==12);
        std::vector<Info> infos(a.count);
        if(!read_(a.data,infos.data(),infos.size()*sizeof(Info))) return nullptr;
        BoneMap map;map.selected.fill(-1);
        std::vector<Vector> referenceComponent; // reference pose in component space, for either mapping path
        // Preferred path: geometric classification from the reference pose.
        // Name-independent and adapts to every skeleton variant (the 356/448
        // families share a core but order limbs differently). RefBonePose sits
        // immediately after RefBoneInfo in FReferenceSkeleton.
        {
            Array refPose{};
            if(Read(asset+Offsets::RawRefBoneInfo+0x10,refPose)&&Pointer(refPose.data)
                &&refPose.count==a.count&&refPose.capacity>=refPose.count){
                std::vector<Transform> local(refPose.count);
                if(read_(refPose.data,local.data(),local.size()*sizeof(Transform))){
                    std::vector<Vector> component(a.count);bool ok=true;
                    for(int i=0;i<a.count&&ok;++i){
                        if(infos[i].parent>=i||infos[i].parent<-1){ok=false;break;}
                        map.parents.push_back(infos[i].parent);
                        Vector p=local[i].translation;
                        for(int parent=infos[i].parent;parent>=0;parent=infos[parent].parent)
                            p=local[parent].Apply(p);
                        component[i]=p;
                    }
                    if(ok)referenceComponent=component;
                    if(ok&&ClassifyBones(map.parents,component,map.selected)){
                        for(int slot=0;slot<22;++slot)if(map.selected[slot]>=0&&map.selected[slot]<a.count)map.reference[slot]=component[map.selected[slot]];
                        map.hasReference=true;
                        if(maps_.size()>256) maps_.clear();
                        return &maps_.emplace(asset,std::move(map)).first->second;
                    }
                    map.parents.clear();
                }
            }
        }
        std::unordered_map<std::string,int> lookup;
        for(int i=0;i<a.count;++i) {
            if(infos[i].parent>=i||infos[i].parent< -1) return nullptr;
            map.parents.push_back(infos[i].parent);
            auto name=Name(infos[i].name);
            for(char& c:name) {if(c>='A'&&c<='Z') c=char(c-'A'+'a');if(c=='-'||c==' ') c='_';}
            lookup.emplace(name,i);
        }
        const std::array<std::vector<std::string>,22> aliases{{
            {"head","head_01","head_m","ik_head","b_head","head_end"},{"neck_01","neck01","neck"},{"spine_05","spine_04","spine_03"},
            {"spine_03","spine03","spine_3"},{"spine_01","spine01","spine_1"},{"pelvis","hips","hip","pelvis_01"},
            {"thigh_l","thighleft"},{"calf_l","calfleft"},{"foot_l","footleft"},{"ball_l","foot_l"},
            {"clavicle_l","clavicleleft"},{"upperarm_l","upper_arm_l"},{"lowerarm_l","forearm_l"},{"hand_l","handleft"},
            {"thigh_r","thighright"},{"calf_r","calfright"},{"foot_r","footright"},{"ball_r","foot_r"},
            {"clavicle_r","clavicleright"},{"upperarm_r","upper_arm_r"},{"lowerarm_r","forearm_r"},{"hand_r","handright"}
        }};
        for(std::size_t i=0;i<aliases.size();++i) for(const auto& name:aliases[i])
            if(auto it=lookup.find(name);it!=lookup.end()) {map.selected[i]=it->second;break;}
        if(map.selected[0]<0||map.selected[1]<0||map.selected[2]<0||map.selected[5]<0) return nullptr;
        if(referenceComponent.size()==std::size_t(a.count)){
            for(int slot=0;slot<22;++slot)if(map.selected[slot]>=0&&map.selected[slot]<a.count)map.reference[slot]=referenceComponent[map.selected[slot]];
            map.hasReference=true;
        }
        if(maps_.size()>256) maps_.clear();
        return &maps_.emplace(asset,std::move(map)).first->second;
    }
    // Why the last Skeleton() call found no pose, per array tried (e.g.
    // "0xA18 header 0/0, 0x630 bones 2 of 4 spine 0 cm"), and how often each
    // such outcome happened since the caller last cleared the counts
    // (2026-12-09: on-screen players stayed without a skeleton setup).
public:
    static constexpr double SetupMargin=150; // m beyond skeleton range, see Capture
    std::string skeletonMiss;
    std::map<std::string,int> skeletonMisses;
private:
    bool Skeleton(Player& p,MotionSource* source=nullptr) {
        std::string why;
        auto miss=[&](std::string text){skeletonMiss=std::move(text);++skeletonMisses[skeletonMiss];if(skeletonMisses.size()>64)skeletonMisses.clear();};
        auto map=Map(p.mesh);
        if(!map)why="no bone map, ";
        // Fixed semantic indices are explicitly supplied in some-offsets.txt.
        // Only use them for component-space arrays; local-space needs real parents.
        const auto& fallback=FallbackBones;
        Transform component{};bool componentValid=false;
        for(auto offset:{0x1D0,0x1E0,0x210})
            if(Read(p.mesh+offset,component)&&component.Valid()&&(component.translation-p.position).Length()<500) {componentValid=true;if(source)source->componentTransform=offset;break;}
        if(!componentValid){miss(why+"component transform unread or not at the player");return false;}
        int referenceOffset=-1; // first array that is a plausible pose but still the reference pose
        std::array<int,22> referenceSelected{};
        for(auto offset:{0xA18,0x630,0x620,0xA08}) {
            if(offset==0xA08&&!map) continue;
            Array array{};
            char tag[96];
            if(!Read(p.mesh+offset,array)||!Pointer(array.data)||array.count<10||array.count>1024||array.capacity<array.count){
                std::snprintf(tag,sizeof tag,"0x%X header%s, ",offset,array.count?" bad":" empty");why+=tag;continue;}
            if(!map&&array.count<149){std::snprintf(tag,sizeof tag,"0x%X %d bones without a map, ",offset,array.count);why+=tag;continue;}
            std::vector<Transform> transforms(array.count);
            std::vector<bool> readOk(array.count);
            const auto& selected=map?map->selected:fallback;
            auto required=RequiredBones(selected,map?map->parents:std::vector<int>{},array.count,offset==0xA08);
            if(prefetch_) {
                std::vector<Range> ranges;
                for(int index:required)ranges.push_back({array.data+std::uint64_t(index)*sizeof(Transform),sizeof(Transform)});
                prefetch_(ranges);
            }
            for(int index:required)readOk[index]=Read(array.data+std::uint64_t(index)*sizeof(Transform),transforms[index]);
            p.bones={};p.boneValid={};
            std::array<Vector,22> componentSpace{};
            for(std::size_t slot=0;slot<selected.size();++slot) {
                int index=selected[slot];
                if(index<0||index>=array.count||!readOk[index]||!transforms[index].Valid()) continue;
                Vector point=transforms[index].translation;
                bool valid=true;
                if(offset==0xA08) {
                    for(int parent=map->parents[index];parent>=0;parent=map->parents[parent]) {
                        if(parent>=array.count||!readOk[parent]||!transforms[parent].Valid()) {valid=false;break;}
                        point=transforms[parent].Apply(point);
                    }
                }
                const Vector local=point;
                point=component.Apply(point);
                if(!valid||!point.Valid()||(point-p.position).Length()>400) continue;
                p.bones[slot]=point;p.boneValid[slot]=true;componentSpace[slot]=local;
            }
            double spine=(p.bones[0]-p.bones[5]).Length();
            if(p.boneValid[0]&&p.boneValid[1]&&p.boneValid[2]&&p.boneValid[5]&&spine>=15&&spine<=200) {
                MotionSource reference;
                if(map){reference.reference=map->reference;reference.hasReference=map->hasReference;}
                // Not animated (still the bind pose): try the next array.
                if(IsReferencePose(componentSpace,p.boneValid,reference)){
                    ++referencePoses;{char r[32];std::snprintf(r,sizeof r,"0x%X reference pose, ",offset);why+=r;}
                    if(referenceOffset<0){referenceOffset=offset;referenceSelected=selected;}
                    continue;
                }
                if(source) {source->poseOffset=offset;source->selected=selected;if(offset==0xA08)source->parents=map->parents;
                    source->reference=reference.reference;source->hasReference=reference.hasReference;}
                return true;
            }
            const int core=int(p.boneValid[0])+p.boneValid[1]+p.boneValid[2]+p.boneValid[5];
            char result[96];std::snprintf(result,sizeof result,"0x%X %d of 4 core bones%s, ",offset,core,core==4?" but spine length off":"");why+=result;
        }
        // Every plausible array is still the reference pose (e.g. a downed
        // player the game has not animated yet): not drawn now, but keep the
        // bone setup so the motion stream poses the player as soon as the
        // array animates, instead of waiting for the next roster scan.
        if(source&&referenceOffset>=0&&map){
            source->poseOffset=referenceOffset;source->selected=referenceSelected;
            if(referenceOffset==0xA08)source->parents=map->parents;
            source->reference=map->reference;source->hasReference=map->hasReference;
        }
        if(why.size()>=2)why.resize(why.size()-2);
        miss(why.empty()?"no array":why);
        p.bones={};p.boneValid={};return false;
    }
};
}
