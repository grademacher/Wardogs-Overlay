#pragma once
// Vehicle ESP.
// Vehicles are level actors: hulls (WDWheeledVehiclePawn, B_TNK_*) and guns
// (WDVehicleWeapon: tank turrets and mounted guns). The index thread feeds the
// actor list to VehicleIndexer, which names each type once, reads each model's
// bone table once (cached by skeletal asset) and keeps each part's mesh, bone
// buffers and group (the hull a gun sits on). The motion reader then reads a
// few bones per vehicle each frame: wheels for the hull, pivot and muzzle for
// a gun. Players sit in a vehicle when their root is attached to one of its
// components (root+0xF0, firing range 2026-12-11).
#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>
#include "core/Reader.h"
#include "core/VehicleSurvey.h"

namespace Wardogs {
enum class VehiclePart : std::uint8_t {Hull,Gun};
// Exact classes from the surveys: 2026-12-11 (wheeled, tanks, guns),
// 2026-12-12 WDRotaryVehicle (helicopters) and B_SPW_C, the APC (live match
// scan; its name has no vehicle word, so the guess rule would miss it).
inline std::optional<VehiclePart> ClassifyVehicleType(std::string_view name){
    if(name=="WDWheeledVehiclePawn"||name=="WDRotaryVehicle"||name.starts_with("B_TNK_")||name.starts_with("B_SPW_"))return VehiclePart::Hull;
    if(name=="WDVehicleWeapon")return VehiclePart::Gun;
    return std::nullopt;
}
// Vehicle-looking type names that no rule marks, for the log (effects are
// GC_ cues, never drawn).
inline bool VehicleLooksUnmarked(std::string_view name){
    return !ClassifyVehicleType(name)&&!name.starts_with("GC_")&&name!="WDVehicleWeaponExtension"&&name!="MDestroyedVehicle"
        &&name!="MVehicleEnvironmentSettingsActor"&&LooksLikeVehicle(name);
}
inline bool ContainsNoCase(std::string_view text,std::string_view part){
    return std::search(text.begin(),text.end(),part.begin(),part.end(),[](char a,char b){
        return std::tolower(static_cast<unsigned char>(a))==std::tolower(static_cast<unsigned char>(b));})!=text.end();
}
// Label text from the model's asset name: SK_TNK_02 -> "TNK 02".
inline std::string VehicleLabel(std::string_view asset){
    if(asset.starts_with("SK_"))asset.remove_prefix(3);
    if(asset.empty())return "Vehicle";
    std::string out(asset);std::replace(out.begin(),out.end(),'_',' ');
    return out;
}
// What is drawn of one model, picked once from its bone table.
struct VehicleModel {
    std::string label;
    int bones{};
    std::vector<int> wheels;       // wheel spin joints (hulls)
    int pivot=-1,muzzle=-1;        // gun line (guns)
    double aim=0;                  // >0: no muzzle; the line runs this far (cm) along the mesh's +X from the pivot (rocket pods)
    std::vector<int> read;         // bones read per frame: wheels, then pivot and muzzle
    Vector lo{},hi{};              // reference-pose bounds (component space): the hull box
};
inline constexpr double PodAimLength=400; // cm
// Hulls draw wheels and a box (a hull's own muzzle sockets, exhausts on the
// tank hull, are not a gun); guns draw a line from pivot to muzzle.
inline VehicleModel BuildVehicleModel(std::string_view asset,const std::vector<std::string>& names,const std::vector<Vector>& reference,VehiclePart part){
    VehicleModel m;m.label=VehicleLabel(asset);m.bones=int(names.size());
    auto first=[&](std::string_view word){
        for(int i=0;i<int(names.size());++i)if(ContainsNoCase(names[i],word))return i;
        return -1;};
    if(part==VehiclePart::Hull)
        for(int i=0;i<int(names.size());++i)if(ContainsNoCase(names[i],"wheelspin"))m.wheels.push_back(i);
    if(part==VehiclePart::Gun){
        m.muzzle=first("muzzle");
        m.pivot=first("pitch");
        if(m.pivot<0)m.pivot=first("rotation");
        if(m.pivot<0&&!names.empty())m.pivot=0;
        // No muzzle joint: the bone farthest from the pivot ends the line.
        if(m.muzzle<0&&m.pivot>=0&&reference.size()==names.size()){
            double farthest=0;
            for(int i=0;i<int(reference.size());++i)if(const double d=(reference[i]-reference[m.pivot]).Length();d>farthest){farthest=d;m.muzzle=i;}
        }
        // One bone, no line between bones (helicopter rocket pods, survey
        // 2026-12-12): fixed to the hull and facing its nose, the mesh's +X.
        if(m.muzzle<0&&m.pivot>=0)m.aim=PodAimLength;
    }
    m.read=m.wheels;
    if(m.pivot>=0){m.read.push_back(m.pivot);if(m.muzzle>=0)m.read.push_back(m.muzzle);}
    if(!reference.empty()){
        m.lo=m.hi=reference[0];
        for(const auto& p:reference){
            m.lo={std::min(m.lo.x,p.x),std::min(m.lo.y,p.y),std::min(m.lo.z,p.z)};
            m.hi={std::max(m.hi.x,p.x),std::max(m.hi.y,p.y),std::max(m.hi.z,p.z)};
        }
    }
    return m;
}
// Box corners: bit 0 picks x hi, bit 1 y hi, bit 2 z hi.
inline std::array<Vector,8> HullCorners(const Transform& world,Vector lo,Vector hi){
    std::array<Vector,8> out{};
    for(int i=0;i<8;++i)out[i]=world.Apply({i&1?hi.x:lo.x,i&2?hi.y:lo.y,i&4?hi.z:lo.z});
    return out;
}
inline constexpr int HullEdges[12][2]={{0,1},{2,3},{4,5},{6,7},{0,2},{1,3},{4,6},{5,7},{0,4},{1,5},{2,6},{3,7}};
// A live bone (component space) in world space. Turret barrels reach ~9 m
// from their mesh; a point past MaxBoneReach is a bad read.
inline constexpr double MaxBoneReach=2500;
inline bool VehiclePoint(const Transform& world,const Transform& bone,Vector& out){
    if(!BoneUsable(bone))return false;
    out=world.Apply(bone.translation);
    return out.Valid()&&(out-world.translation).Length()<=MaxBoneReach;
}
// A point moved sideways onto the hull's centerline (its +X/+Z plane): the
// rocket pods are one weapon whose mesh origin sits on one side (Garrett
// 2026-12-12: one line, on one pod), so their line starts centered.
inline Vector CenterOnHull(const Transform& hull,Vector p){
    const Vector o=hull.Apply({0,0,0}),side=hull.Apply({0,100,0})-o;
    const double n=side.Length();
    if(!(n>0))return p;
    const Vector y=side*(1/n),d=p-o;
    return p-y*(d.x*y.x+d.y*y.y+d.z*y.z);
}
// The end of an aim line: length cm from the pivot along the mesh's +X.
inline Vector AimEnd(const Transform& world,Vector pivot,double length){
    const Vector o=world.Apply({0,0,0}),x=world.Apply({100,0,0});
    const Vector d=x-o;const double n=d.Length();
    return n>0?pivot+d*(length/n):pivot;
}
// Seated players: head and spine only (Garrett 2026-12-11). Skeleton slots
// 0-5 run head to pelvis.
inline constexpr int SeatedEdges[5][2]={{0,1},{1,2},{2,3},{3,4},{4,5}};
// Empty vehicles only with the setting on; never the one the local player
// sits in (it would cover the screen); friendly ones hidden with that setting
// on (Garrett 2026-12-12). A vehicle whose team is unknown stays drawn.
inline bool DrawVehicleGroup(bool occupied,bool showEmpty,bool localInside,Relation relation=Relation::Unknown,bool hideFriendly=false){
    return !localInside&&(occupied||showEmpty)&&!(hideFriendly&&relation==Relation::Friendly);}
// A hull's team: its own WDFactionComponent (survey 2026-12-12), at a field
// that differs per class. Found once per type: the surveyed fields first, then
// every pointer in the actor's first Offsets::VehicleScanBytes whose class is
// named WDFactionComponent.
inline constexpr std::uint64_t VehicleFactionHints[]={0xBD8,0xC28,0xC38}; // WDRotaryVehicle, WDWheeledVehiclePawn, B_TNK_01_C
inline constexpr std::string_view VehicleFactionClass="WDFactionComponent";

struct VehicleEntry {
    std::uint64_t actor{},type{},root{},mesh{},asset{};
    std::uint64_t group{}; // the hull's actor (a gun on an unknown hull: its own)
    VehiclePart part{};
    std::shared_ptr<const VehicleModel> model;
    std::array<Array,2> buffers{}; // bone buffers (mesh+0x620/0x630), refreshed each pass
    std::uint64_t factionData{};   // the vehicle's faction object, 0 when unread
    std::uint32_t factionId{};     // its tag id (Offsets::FactionTag)
    int worldOffset=-1;            // mesh world transform offset
    Vector position{};bool positioned=false;
    int missing{};                 // list passes in a row without this actor
    bool guessed=false;            // a type not surveyed, kept as a hull while its model is vehicle-sized
};
// Types not surveyed whose name looks like a vehicle (the APC, never in the
// firing range, Garrett 2026-12-12) are drawn as hulls once their model
// proves vehicle-sized: this long in some direction (cm).
inline constexpr double GuessedMinSize=200;
inline bool VehicleSized(const VehicleModel& m){return std::max({m.hi.x-m.lo.x,m.hi.y-m.lo.y,m.hi.z-m.lo.z})>=GuessedMinSize;}
struct VehicleIndex {
    std::uint64_t world{};
    std::vector<VehicleEntry> entries;
    // Every part's actor, root and mesh -> its group.
    std::unordered_map<std::uint64_t,std::uint64_t> groupOf;
};
// The group a seated player belongs to: the attach parent is a vehicle
// component, or a component owned by a vehicle part (gunner seats attach to
// the gun, presumably to a component other than its root or mesh). owners
// caches component -> owner actor; needOwner asks the caller to read it.
inline std::uint64_t SeatGroup(std::uint64_t parent,const VehicleIndex& index,const std::unordered_map<std::uint64_t,std::uint64_t>& owners,bool& needOwner){
    needOwner=false;
    if(!parent)return 0;
    if(auto it=index.groupOf.find(parent);it!=index.groupOf.end())return it->second;
    auto owner=owners.find(parent);
    if(owner==owners.end()){needOwner=true;return 0;}
    if(auto it=index.groupOf.find(owner->second);it!=index.groupOf.end())return it->second;
    return 0;
}
struct VehicleReads {
    std::function<std::uint64_t(std::uint64_t address)> pointer;  // 0 on failure
    std::function<std::string(std::uint64_t object)> name;        // "" on failure
    std::function<bool(std::uint64_t asset,std::vector<std::string>& bones,std::vector<Vector>& reference)> skeleton;
    std::function<int(std::uint64_t component,Transform& world)> world; // offset used, -1 on failure
    std::function<bool(std::uint64_t address,Array& out)> array;
    std::function<std::uint32_t(std::uint64_t address)> u32;       // 0 on failure; optional
    std::function<bool(std::uint64_t address,void* out,std::size_t size)> raw; // optional (team field search)
};
class VehicleIndexer {
public:
    static constexpr int MissingPasses=3; // a vehicle leaves after this many list reads without it
    static constexpr int ModelTries=10;   // skeleton reads per asset before giving up
    static constexpr int FactionTries=5;  // team field searches per type before giving up
    // Feed the current actor list. Returns true when parts were added,
    // removed or regrouped, or a model arrived.
    bool Update(std::uint64_t world,const std::vector<std::uint64_t>& actors,const VehicleReads& r){
        bool changed=false;
        if(world!=index_.world){Reset();index_.world=world;changed=true;}
        std::unordered_set<std::uint64_t> present(actors.begin(),actors.end());
        for(auto it=index_.entries.begin();it!=index_.entries.end();){
            if(!present.contains(it->actor)){
                if(++it->missing>=MissingPasses){seen_.erase(it->actor);it=index_.entries.erase(it);changed=true;}else ++it;
                continue;
            }
            it->missing=0;
            const auto type=r.pointer(it->actor+Offsets::UObjectClass);
            if(type&&type!=it->type){seen_.erase(it->actor);it=index_.entries.erase(it);changed=true;continue;}
            changed|=Refresh(*it,r);
            ++it;
        }
        std::erase_if(seen_,[&](std::uint64_t a){return !present.contains(a);});
        std::unordered_set<std::uint64_t> failedNames;
        for(const auto actor:actors){
            if(!actor||seen_.contains(actor))continue;
            const auto type=r.pointer(actor+Offsets::UObjectClass);
            if(!type)continue; // retried next call
            auto known=types_.find(type);
            if(known==types_.end()){
                if(failedNames.contains(type))continue;
                const auto name=r.name(type);
                if(name.empty()){failedNames.insert(type);continue;}
                auto part=ClassifyVehicleType(name);
                if(!part&&VehicleLooksUnmarked(name)){unmatched_.push_back(name);part=VehiclePart::Hull;guessed_.insert(type);}
                known=types_.emplace(type,part).first;
            }
            if(known->second){
                VehicleEntry e;e.actor=actor;e.type=type;e.part=*known->second;e.guessed=guessed_.contains(type);
                Refresh(e,r);
                if(!e.root)continue; // retried next call
                index_.entries.push_back(std::move(e));changed=true;
            }
            seen_.insert(actor);
        }
        // A guessed type with a small model is not a vehicle: dropped for good.
        for(auto it=index_.entries.begin();it!=index_.entries.end();){
            if(!it->guessed||!it->model){++it;continue;}
            if(VehicleSized(*it->model)){
                if(accepted_.insert(it->type).second)acceptedNames_.push_back({r.name(it->type),it->model->label});
                ++it;continue;}
            types_[it->type]=std::nullopt;guessed_.erase(it->type);
            if(rejected_.insert(it->type).second)rejectedNames_.push_back(r.name(it->type));
            it=index_.entries.erase(it);changed=true;
        }
        std::erase_if(index_.entries,[&](const VehicleEntry& e){return e.guessed&&!types_[e.type];});
        changed|=Regroup(r);
        return changed;
    }
    std::vector<std::uint64_t> Unseen(const std::vector<std::uint64_t>& actors) const {
        std::vector<std::uint64_t> out;
        for(const auto a:actors)if(a&&!seen_.contains(a))out.push_back(a);
        return out;
    }
    void Reset(){index_={};seen_.clear();types_.clear();models_.clear();modelTries_.clear();factionField_.clear();classNames_.clear();
        guessed_.clear();accepted_.clear();rejected_.clear();acceptedNames_.clear();rejectedNames_.clear();}
    // The team field found for a type: offset, 0 while unknown or not found.
    std::uint64_t FactionField(std::uint64_t type) const {auto it=factionField_.find(type);return it==factionField_.end()?0:it->second.offset;}
    const VehicleIndex& Index() const {return index_;}
    std::vector<std::string> TakeUnmatched(){return std::exchange(unmatched_,{});}
    // Guessed types accepted (type name, model label) and rejected since the last call.
    std::vector<std::pair<std::string,std::string>> TakeAccepted(){return std::exchange(acceptedNames_,{});}
    std::vector<std::string> TakeRejected(){return std::exchange(rejectedNames_,{});}
private:
    // Root, mesh, model, bone buffers and position of one part.
    bool Refresh(VehicleEntry& e,const VehicleReads& r){
        bool changed=false;
        if(const auto root=r.pointer(e.actor+Offsets::ActorRootComponent))e.root=root;
        ReadFaction(e,r);
        // The part's mesh field; a hull's mesh may also be its root (it is on
        // wheeled vehicles and tanks; a class not surveyed, like the helicopter,
        // may keep something else in the field). The first with a model wins.
        const auto field=r.pointer(e.actor+(e.part==VehiclePart::Hull?Offsets::VehicleHullMesh:Offsets::VehicleGunMesh));
        const std::uint64_t candidates[2]={field,e.part==VehiclePart::Hull&&e.root!=field?e.root:0};
        std::uint64_t mesh=0,asset=0;std::shared_ptr<const VehicleModel> model;
        for(const auto c:candidates){
            if(!c)continue;
            auto a=r.pointer(c+Offsets::SkinnedAsset);
            if(!a)a=r.pointer(c+Offsets::SkinnedAssetFallback);
            auto m=a?(a==e.asset&&e.model&&c==e.mesh?e.model:ModelFor(a,e.part,r)):nullptr;
            if(!mesh||m){mesh=c;asset=a;model=std::move(m);}
            if(model)break;
        }
        if(mesh&&mesh!=e.mesh){e.mesh=mesh;e.worldOffset=-1;}
        if(!e.mesh)return false;
        if(asset&&(asset!=e.asset||model!=e.model)){
            e.asset=asset;
            changed=model!=e.model;e.model=std::move(model);
        }
        for(int k=0;k<2;++k){Array a{};if(r.array(e.mesh+(k?Offsets::ComponentTransformsBuffer1:Offsets::ComponentTransformsBuffer0),a))e.buffers[k]=a;}
        Transform t{};
        if(const int offset=r.world(e.mesh,t);offset>=0&&t.Valid()){e.worldOffset=offset;e.position=t.translation;e.positioned=true;}
        return changed;
    }
    bool IsFactionComponent(std::uint64_t object,const VehicleReads& r){
        const auto type=r.pointer(object+Offsets::UObjectClass);
        if(!type)return false;
        auto it=classNames_.find(type);
        if(it==classNames_.end()){auto name=r.name(type);if(name.empty())return false;it=classNames_.emplace(type,std::move(name)).first;}
        return it->second==VehicleFactionClass;
    }
    std::uint64_t FindFactionField(std::uint64_t actor,const VehicleReads& r){
        for(const auto hint:VehicleFactionHints)if(const auto p=r.pointer(actor+hint);p&&IsFactionComponent(p,r))return hint;
        if(!r.raw)return 0;
        std::vector<std::uint64_t> slots(Offsets::VehicleScanBytes/8);
        if(!r.raw(actor,slots.data(),slots.size()*8))return 0;
        for(std::size_t i=0;i<slots.size();++i)if(Pointer(slots[i])&&slots[i]!=actor&&IsFactionComponent(slots[i],r))return i*8;
        return 0;
    }
    // Hulls only: a gun takes its hull's team.
    void ReadFaction(VehicleEntry& e,const VehicleReads& r){
        if(e.part!=VehiclePart::Hull||!r.u32)return;
        auto& f=factionField_[e.type];
        if(!f.offset&&f.tries<FactionTries){++f.tries;f.offset=FindFactionField(e.actor,r);}
        if(!f.offset){e.factionData=0;e.factionId=0;return;}
        const auto component=r.pointer(e.actor+f.offset);
        e.factionData=component;
        e.factionId=component?r.u32(component+Offsets::FactionTag):0;
    }
    std::shared_ptr<const VehicleModel> ModelFor(std::uint64_t asset,VehiclePart part,const VehicleReads& r){
        if(auto it=models_.find(asset);it!=models_.end())return it->second;
        int& tries=modelTries_[asset];
        if(tries>=ModelTries)return nullptr;
        ++tries;
        std::vector<std::string> names;std::vector<Vector> reference;
        if(!r.skeleton(asset,names,reference)||names.empty()||names.size()!=reference.size())return nullptr;
        auto model=std::make_shared<const VehicleModel>(BuildVehicleModel(r.name(asset),names,reference,part));
        models_.emplace(asset,model);
        return model;
    }
    // Hulls are their own group; a gun joins the hull its root is attached
    // to (directly, or through a component the hull owns).
    bool Regroup(const VehicleReads& r){
        bool changed=false;
        index_.groupOf.clear();
        auto add=[&](const VehicleEntry& e){for(const auto k:{e.actor,e.root,e.mesh})if(k)index_.groupOf[k]=e.group;};
        for(auto& e:index_.entries)if(e.part==VehiclePart::Hull){changed|=e.group!=e.actor;e.group=e.actor;add(e);}
        for(auto& e:index_.entries)if(e.part==VehiclePart::Gun){
            std::uint64_t group=e.actor;
            if(const auto parent=e.root?r.pointer(e.root+Offsets::SceneAttachParent):0){
                if(auto it=index_.groupOf.find(parent);it!=index_.groupOf.end())group=it->second;
                else if(const auto owner=r.pointer(parent+Offsets::ComponentOwner);owner)
                    if(auto own=index_.groupOf.find(owner);own!=index_.groupOf.end())group=own->second;
            }
            changed|=e.group!=group;e.group=group;
        }
        for(const auto& e:index_.entries)if(e.part==VehiclePart::Gun)add(e);
        return changed;
    }
    VehicleIndex index_;
    std::unordered_set<std::uint64_t> seen_;
    std::unordered_map<std::uint64_t,std::optional<VehiclePart>> types_;
    std::unordered_map<std::uint64_t,std::shared_ptr<const VehicleModel>> models_;
    std::unordered_map<std::uint64_t,int> modelTries_;
    std::vector<std::string> unmatched_;
    std::unordered_set<std::uint64_t> guessed_,accepted_,rejected_;
    std::vector<std::pair<std::string,std::string>> acceptedNames_;std::vector<std::string> rejectedNames_;
    struct FactionSearch {std::uint64_t offset{};int tries{};};
    std::unordered_map<std::uint64_t,FactionSearch> factionField_; // per type
    std::unordered_map<std::uint64_t,std::string> classNames_;    // class -> name, for the team search
};
}
