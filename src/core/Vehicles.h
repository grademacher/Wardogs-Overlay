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
#include <climits>
#include <map>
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
// scan; its name has no vehicle word). New vehicles are added here after a survey.
inline std::optional<VehiclePart> ClassifyVehicleType(std::string_view name){
    if(name=="WDWheeledVehiclePawn"||name=="WDRotaryVehicle"||name.starts_with("B_TNK_")||name.starts_with("B_SPW_"))return VehiclePart::Hull;
    if(name=="WDVehicleWeapon")return VehiclePart::Gun;
    return std::nullopt;
}
// Vehicle-looking type names that no rule marks, logged once so a new vehicle
// can be surveyed (not drawn: Garrett 2026-12-12). Effects are GC_ cues; built fortifications and
// stationary pieces (B_Buildable_*, *StationaryVehicle*: match 2026-12-12,
// "QuadWall" matched "Quad") are many and never vehicles.
inline bool VehicleLooksUnmarked(std::string_view name){
    return !ClassifyVehicleType(name)&&!name.starts_with("GC_")&&!name.starts_with("B_Buildable")&&name.find("StationaryVehicle")==std::string_view::npos
        &&name!="WDVehicleWeaponExtension"&&name!="MDestroyedVehicle"&&name!="MVehicleEnvironmentSettingsActor"&&LooksLikeVehicle(name);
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
// Clear names (design 2026-12-12, firing-range seat probes): bodies, and the
// guns gunners and placed-weapon operators show. Matched on the exact asset
// name, case ignored; looked up on the index thread only.
namespace VehicleNames {
inline constexpr bool EqualNoCase(std::string_view a,std::string_view b){
    if(a.size()!=b.size())return false;
    for(std::size_t i=0;i<a.size();++i){
        const char x=a[i]>='A'&&a[i]<='Z'?char(a[i]-'A'+'a'):a[i],y=b[i]>='A'&&b[i]<='Z'?char(b[i]-'A'+'a'):b[i];
        if(x!=y)return false;
    }
    return true;
}
// In priority order: when one player owns several guns, or a body's variant
// suffix has a choice, the first row wins.
struct Gun {std::string_view asset,label;};
inline constexpr std::array<Gun,15> guns{{
    {"SK_Deployable_Mortar","L81 Mortar"},{"SK_Phalanx_CIWS","C-RAM"},{"SK_Mistral_Anti_Aircraft","Talon SAM"},{"SK_STN_05","Stingray"},
    {"SK_TNK_02_Turret","Howitzer"},{"SK_TNK_01_Turret","Cannon"},{"SK_TNK_04_Turret","Cannon"},{"SK_TNK_03_Turret","AA cannon"},
    {"SK_Helicopter_Turret","30mm"},{"SKM_ROT_02_MisslePods_01a","Rockets"},{"SKM_ROT_03_MissilePods_01a","Rockets"},
    {"SK_Littlebird_Turrets","Minigun"},{"_PassengerGun_","Minigun"}, // any *_PassengerGun_* (Humvee, Lakota door guns)
    {"SK_M249_Mounted","M249"},{"SK_Browning_Mounted","Browning"}}};
inline constexpr std::size_t PassengerGunRow=12;
// Bodies; variants: gun labels appended in parentheses for armed versions
// that share the body. The tank base is named by its turret.
struct Body {std::string_view asset,name;std::array<std::string_view,2> variants;};
inline constexpr std::array<Body,16> bodies{{
    {"SK_WHL_01","Quad",{}},{"SK_WHL_06","Buggy",{}},{"SK_WHL_08_Default","Jeep",{}},{"SK_WHL_08_MG","Jeep (Browning)",{}},
    {"SK_WHL_02_SUV","SUV",{}},{"SK_WHL_02_Pickup","Pickup",{}},{"SK_Humvee","Humvee",{"M249","Minigun"}},
    {"SK_WHL_07","Ural",{}},{"SK_WHL_07_Battle","Ural Defender",{"M249",""}},{"SK_TNK_02","SPH-2",{}},
    {"SK_TNK_Base","",{}},{"SK_TNK_04","T-72B3",{}},{"SK_ROT_03","MH-6",{"Minigun","Rockets"}},
    {"SK_ROT_04","Lakota",{"Minigun",""}},{"SK_ROT_02","Havoc",{}},{"SK_SPW_Base","APC",{}}}};
struct Turret {std::string_view asset,name;};
inline constexpr std::array<Turret,2> tankBase{{{"SK_TNK_03_Turret","Gepard"},{"SK_TNK_01_Turret","L2A6"}}};
inline constexpr bool Unique(){
    for(std::size_t i=0;i<guns.size();++i)for(std::size_t j=i+1;j<guns.size();++j)if(EqualNoCase(guns[i].asset,guns[j].asset))return false;
    for(std::size_t i=0;i<bodies.size();++i)for(std::size_t j=i+1;j<bodies.size();++j)if(EqualNoCase(bodies[i].asset,bodies[j].asset))return false;
    return true;
}
static_assert(Unique(),"vehicle name tables: an asset is listed twice");
static_assert(guns[PassengerGunRow].asset=="_PassengerGun_");
}
// The gun's row in the priority order, INT_MAX when unknown.
inline int GunOrder(std::string_view asset){
    for(std::size_t i=0;i<VehicleNames::guns.size();++i)
        if(i==VehicleNames::PassengerGunRow?ContainsNoCase(asset,VehicleNames::guns[i].asset):VehicleNames::EqualNoCase(asset,VehicleNames::guns[i].asset))return int(i);
    return INT_MAX;
}
// What a gunner or operator of this gun shows; empty when unknown.
inline std::string_view GunLabel(std::string_view asset){
    const int row=GunOrder(asset);
    return row==INT_MAX?std::string_view{}:VehicleNames::guns[std::size_t(row)].label;
}
// A hull's label: its body's name, the tank base by its turret, and armed
// variants with their gun; unknown bodies keep the code label.
inline std::string HullLabel(std::string_view body,const std::vector<std::string_view>& guns){
    const auto it=std::find_if(VehicleNames::bodies.begin(),VehicleNames::bodies.end(),[&](const auto& b){return VehicleNames::EqualNoCase(b.asset,body);});
    if(it==VehicleNames::bodies.end())return VehicleLabel(body);
    if(it->name.empty()){
        for(const auto& t:VehicleNames::tankBase)
            for(const auto g:guns)if(VehicleNames::EqualNoCase(g,t.asset))return std::string(t.name);
        return VehicleLabel(body);
    }
    std::string out(it->name);
    int best=INT_MAX;std::string_view suffix;
    for(const auto g:guns){
        const auto label=GunLabel(g);
        if(label.empty()||std::find(it->variants.begin(),it->variants.end(),label)==it->variants.end())continue;
        if(const int order=GunOrder(g);order<best){best=order;suffix=label;}
    }
    if(!suffix.empty()){out+=" (";out+=suffix;out+=')';}
    return out;
}
// Whether HullLabel found a full name: a known body, the tank base with a
// known turret, and every gun on it known (else the label fell back or may
// miss a variant suffix, and is logged once).
inline bool HullNamed(std::string_view body,const std::vector<std::string_view>& guns){
    const auto it=std::find_if(VehicleNames::bodies.begin(),VehicleNames::bodies.end(),[&](const auto& b){return VehicleNames::EqualNoCase(b.asset,body);});
    if(it==VehicleNames::bodies.end())return false;
    for(const auto g:guns)if(GunLabel(g).empty())return false;
    if(!it->name.empty())return true;
    return std::any_of(VehicleNames::tankBase.begin(),VehicleNames::tankBase.end(),[&](const auto& t){
        return std::any_of(guns.begin(),guns.end(),[&](std::string_view g){return VehicleNames::EqualNoCase(g,t.asset);});});
}
// In either table: models missing from both are logged once.
inline bool VehicleNamed(std::string_view asset){
    return !GunLabel(asset).empty()||std::any_of(VehicleNames::bodies.begin(),VehicleNames::bodies.end(),[&](const auto& b){return VehicleNames::EqualNoCase(b.asset,asset);});
}
// The APC (B_SPW_C): enclosed, so its riders show no weapon label.
inline bool IsApcType(std::string_view className){return className.starts_with("B_SPW_");}
// What is drawn of one model, picked once from its bone table.
struct VehicleModel {
    std::string label;
    std::string asset;             // the model's asset name (SK_...)
    std::string gunLabel;          // guns: the gunner's label (table name, else label)
    bool centerLine=false;         // guns: draw the line on the hull's centerline (one gun piece across both sides)
    int bones{};
    std::vector<int> wheels;       // wheel spin joints (hulls)
    int pivot=-1,muzzle=-1;        // gun line (guns)
    bool throughLine=false;        // the line starts at the muzzle joint and runs on along pivot->muzzle (a barrel or tube joint, not its end)
    double tubeLift=0;             // degrees the tube points above pivot->muzzle (a clamp off the tube's axis: MortarTubeLift)
    int aimBone=-1;                // >=0: the line runs from this joint (the muzzle) along its own aimAxis, not pivot->muzzle
    Vector aimAxis{};              // in the joint's frame (survey 2026-12-13: the C-RAM's joint line sat ~9 deg below its barrel)
    double aim=0;                  // >0: no muzzle; the line runs this far (cm) along the mesh's +X from the pivot (rocket pods)
    std::vector<int> read;         // bones read per frame: wheels, then pivot and muzzle
    Vector lo{},hi{};              // reference-pose bounds (component space): the hull box
};
inline constexpr double PodAimLength=400; // cm
// The mortar and Stingray tube points this far above base->bipod clamp, the
// clamp ~20 cm in front of the tube. Fitted 2026-12-13 from the game's range
// readout (290 m and 684 m at base->clamp 64.2 and 33.4 deg) with the shell
// flight model (ShellGravity, ShellDrag): both within 2 m.
inline constexpr double MortarTubeLift=8.8;
// Hulls draw wheels and a box (a hull's own muzzle sockets, exhausts on the
// tank hull, are not a gun); guns draw a line from pivot to muzzle.
inline VehicleModel BuildVehicleModel(std::string_view asset,const std::vector<std::string>& names,const std::vector<Vector>& reference,VehiclePart part){
    VehicleModel m;m.label=VehicleLabel(asset);m.asset=asset;m.bones=int(names.size());
    if(part==VehiclePart::Gun){
        const auto named=GunLabel(asset);
        m.gunLabel=named.empty()?m.label:std::string(named);
        // Both Little Bird miniguns are one gun piece (2026-12-12): one line, centered.
        m.centerLine=VehicleNames::EqualNoCase(asset,"SK_Littlebird_Turrets");
    }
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
        // No muzzle joint, but one on the barrel (C-RAM's turretBarrel_J) or
        // the tube's bipod clamp (mortar, Stingray; survey 2026-12-13): the
        // line runs on along the barrel from that joint.
        if(m.muzzle<0&&m.pivot>=0){
            const int barrel=first("barrel");int on=barrel;if(on<0)on=first("bipod");
            if(on>=0&&on!=m.pivot){m.muzzle=on;m.throughLine=true;}
            // A barrel joint's +X is the barrel (C-RAM, survey 2026-12-13);
            // the bipod clamp sits off the tube's axis, so no axis there.
            if(on==barrel&&on>=0&&on!=m.pivot){m.aimBone=on;m.aimAxis={1,0,0};}
            else if(on>=0&&on!=m.pivot)m.tubeLift=MortarTubeLift;
        }
        // A launcher joint (Talon SAM: root, base, launcher; no pitch joint):
        // its +X is the tube, the line runs from it.
        if(m.muzzle<0)if(const int tube=first("launcher");tube>=0&&tube!=m.pivot){m.muzzle=tube;m.throughLine=true;m.aimBone=tube;m.aimAxis={1,0,0};}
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
// When the vehicle index runs and the capture gets it (seats), and how far
// vehicle parts are read per frame (design 2026-12-13): radar vehicles need
// the index with the ESP off too; parts are read only for the ESP.
inline bool WantVehicleIndex(bool esp,bool vehicles,bool weapon,bool vehicleRadar){return (esp&&(vehicles||weapon))||(vehicles&&vehicleRadar);}
inline double VehiclePartRange(bool esp,bool vehicles,int rangeMetres){return esp&&vehicles?rangeMetres*100.:0.;}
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
// A vehicle gun's line runs at least this far from its pivot, past the body
// (Garrett 2026-12-13: short lines were hard to see on a flying Little Bird).
inline constexpr double MinGunLine=600;
inline Vector ExtendGunLine(Vector start,Vector end,double minLength){
    const Vector d=end-start;const double n=d.Length();
    return n>0&&n<minLength?start+d*(minLength/n):end;
}
// A gun line's two ends from its pivot and muzzle points: as read, or for a
// through line from the muzzle joint on along the barrel, length cm.
inline std::pair<Vector,Vector> GunLineEnds(const VehicleModel& m,Vector pivot,Vector muzzle,double length){
    if(!m.throughLine)return {pivot,muzzle};
    const Vector d=muzzle-pivot;const double n=d.Length();
    // A tube above the pivot->clamp line (mortar): turned up by tubeLift in
    // its vertical plane; the line starts on the tube, as far out as the clamp.
    if(m.tubeLift!=0&&n>0){
        const double flat=std::hypot(d.x,d.y);
        if(flat>0){
            const double up=std::atan2(d.z,flat)+m.tubeLift*3.14159265358979323846/180;
            const Vector t{d.x/flat*std::cos(up),d.y/flat*std::cos(up),std::sin(up)};
            return {pivot+t*n,pivot+t*(n+length)};
        }
    }
    return {muzzle,n>0?muzzle+d*(length/n):muzzle};
}
// A joint's axis (its own frame) as a world direction of unit length; zero
// when the transforms are unusable.
inline Vector AimDirection(const Transform& world,const Transform& bone,Vector axis){
    const Vector o=world.Apply(bone.translation),d=world.Apply(bone.Apply(axis*100))-o;
    const double n=d.Length();
    return n>0&&std::isfinite(n)?d*(1/n):Vector{};
}
// An aimed gun line: from start along a unit direction, length cm.
inline std::pair<Vector,Vector> GunLineEndsAimed(Vector start,Vector direction,double length){return {start,start+direction*length};}
// Which weapon label a player shows (design 2026-12-12): the gun they
// operate; none while driving (hands on the controls, seated) or riding the
// APC; else their held item. Unread or unknown hands keep the held item.
enum class SeatLabel : std::uint8_t {Held,Gun,None};
// gunNamedOnScreen: the operator's vehicle or placed-weapon label is drawn
// and names the gun already, so the operator shows nothing (Garrett 2026-12-13).
inline SeatLabel ChooseSeatLabel(bool operatesGun,bool seated,int hands,bool inApc,bool gunNamedOnScreen=false){
    if(operatesGun)return gunNamedOnScreen?SeatLabel::None:SeatLabel::Gun;
    if(seated&&(hands==0||inApc))return SeatLabel::None;
    return SeatLabel::Held;
}
// What the seat rule decided, for the 15 s log. Unread hands are their own
// bucket (they show the held item until read).
struct SeatCounts {std::size_t operating{},driving{},riding{},apc{},unread{};};
inline SeatCounts CountSeats(const std::vector<Player>& players){
    SeatCounts c;
    for(const auto& p:players){
        if(p.operating){++c.operating;continue;}
        if(!p.seatedIn)continue;
        if(p.inApc)++c.apc;else if(p.hands==0)++c.driving;else if(p.hands<0)++c.unread;else ++c.riding;
    }
    return c;
}
// Each vehicle's occupants for the 15 s log (live check of the hands field):
// "gun" for an operator, else the hands value, "?" while unread.
inline std::map<std::uint64_t,std::string> SeatsByVehicle(const std::vector<Player>& players){
    std::map<std::uint64_t,std::string> out;
    for(const auto& p:players){
        if(!p.seatedIn)continue;
        auto& text=out[p.seatedIn];
        if(!text.empty())text+=' ';
        text+=p.operating?"gun":p.hands<0?"?":std::to_string(p.hands);
    }
    return out;
}
// Where a placed weapon's name is drawn: its pivot when this capture read
// it, else its mesh origin, so the name shows even without a gun line.
inline Vector PlacedLabelAnchor(const VehicleView& v){
    if(v.model&&v.model->pivot>=0){
        const std::size_t at=v.model->wheels.size();
        if(v.pointValid.size()>at&&v.pointValid[at])return v.points[at];
    }
    return v.world.translation;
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
    std::uint64_t factionChecked{}; // the component whose class was checked (once per component)
    std::uint64_t operatorPawn{};  // guns: the operating player's pawn (ActorOwner), 0 when none (2026-12-12)
    std::shared_ptr<const std::string> label; // the group's label, on the entry that is its group; null until named
    int worldOffset=-1;            // mesh world transform offset
    Vector position{};bool positioned=false;
    int missing{};                 // list passes in a row without this actor
};
struct VehicleIndex {
    std::uint64_t world{};
    std::vector<VehicleEntry> entries;
    // Every part's actor, root and mesh -> its group.
    std::unordered_map<std::uint64_t,std::uint64_t> groupOf;
    // Gun operators (rebuilt every pass): pawn -> the operated gun's model and
    // its group; one gun per pawn, the first in the gun table's order.
    std::unordered_map<std::uint64_t,std::shared_ptr<const VehicleModel>> operators;
    std::unordered_map<std::uint64_t,std::uint64_t> gunGroupOf;
    std::unordered_set<std::uint64_t> apcGroups; // groups whose hull is the APC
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
    std::function<void(const std::vector<std::uint64_t>& addresses,std::size_t size)> prefetch; // optional: batch these reads
};
class VehicleIndexer {
public:
    static constexpr int MissingPasses=3; // a vehicle leaves after this many list reads without it
    static constexpr int ModelTries=10;   // skeleton reads per asset before giving up
    static constexpr int FactionTries=5;  // team field searches per type before giving up
    // Off: labels only (Vehicles off, Current weapon on): no bone buffers and
    // no team search, which only the vehicle drawing uses (review 2026-12-12).
    bool drawing=true;
    // Feed the current actor list. Returns true when parts were added,
    // removed or regrouped, or a model arrived.
    bool Update(std::uint64_t world,const std::vector<std::uint64_t>& actors,const VehicleReads& r){
        bool changed=false;
        if(world!=index_.world){Reset();index_.world=world;changed=true;}
        std::unordered_set<std::uint64_t> present(actors.begin(),actors.end());
        for(auto it=index_.entries.begin();it!=index_.entries.end();){
            if(!present.contains(it->actor)){
                // Kept through a short list read, but not as anyone's gun.
                it->operatorPawn=0;
                if(++it->missing>=MissingPasses){seen_.erase(it->actor);it=index_.entries.erase(it);changed=true;}else ++it;
                continue;
            }
            it->missing=0;
            const auto type=r.pointer(it->actor+Offsets::UObjectClass);
            if(type&&type!=it->type){seen_.erase(it->actor);it=index_.entries.erase(it);changed=true;continue;}
            changed|=Refresh(*it,r);
            ++it;
        }
        // Gone from the list: looked at again when back, unless still indexed
        // (an entry kept through a short list read must not be added twice).
        std::unordered_set<std::uint64_t> indexed;for(const auto& e:index_.entries)indexed.insert(e.actor);
        std::erase_if(seen_,[&](std::uint64_t a){return !present.contains(a)&&!indexed.contains(a);});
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
                if(VehicleLooksUnmarked(name))unmatched_.push_back(name);
                if(IsApcType(name))apcTypes_.insert(type);
                known=types_.emplace(type,ClassifyVehicleType(name)).first;
            }
            if(known->second){
                VehicleEntry e;e.actor=actor;e.type=type;e.part=*known->second;
                Refresh(e,r);
                if(!e.root)continue; // retried next call
                index_.entries.push_back(std::move(e));changed=true;
            }
            seen_.insert(actor);
        }
        changed|=Regroup(r);
        changed|=Operators();
        return changed;
    }
    std::vector<std::uint64_t> Unseen(const std::vector<std::uint64_t>& actors) const {
        std::vector<std::uint64_t> out;
        for(const auto a:actors)if(a&&!seen_.contains(a))out.push_back(a);
        return out;
    }
    void Reset(){index_={};seen_.clear();types_.clear();apcTypes_.clear();unnamed_.clear();reportedUnnamed_.clear();modelless_.clear();reportedModelless_.clear();models_.clear();modelTries_.clear();factionField_.clear();classNames_.clear();}
    // The team field found for a type: offset, 0 while unknown or not found.
    std::uint64_t FactionField(std::uint64_t type) const {auto it=factionField_.find(type);return it==factionField_.end()?0:it->second.offset;}
    const VehicleIndex& Index() const {return index_;}
    std::vector<std::string> TakeUnmatched(){return std::exchange(unmatched_,{});}
    // Hulls whose label fell back ("body [guns] -> label"), once per text; and
    // guns with an operator but no model (no gun label possible), once per actor.
    std::vector<std::string> TakeUnnamed(){return std::exchange(unnamed_,{});}
    std::vector<std::uint64_t> TakeModelless(){return std::exchange(modelless_,{});}
private:
    // Root, mesh, model, bone buffers and position of one part.
    bool Refresh(VehicleEntry& e,const VehicleReads& r){
        bool changed=false;
        if(const auto root=r.pointer(e.actor+Offsets::ActorRootComponent))e.root=root;
        // A gun's operator: its owner is the operating player's pawn (seat
        // probes 2026-12-12), 0 when nobody operates it or the read fails.
        if(e.part==VehiclePart::Gun)e.operatorPawn=r.pointer(e.actor+Offsets::ActorOwner);
        if(drawing)ReadFaction(e,r);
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
        if(drawing)for(int k=0;k<2;++k){Array a{};if(r.array(e.mesh+(k?Offsets::ComponentTransformsBuffer1:Offsets::ComponentTransformsBuffer0),a))e.buffers[k]=a;}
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
        auto candidate=[&](std::uint64_t p){return Pointer(p)&&p!=actor;};
        if(r.prefetch){ // the slots' classes, then the new classes' name ids, each in one batch
            std::vector<std::uint64_t> at;for(const auto p:slots)if(candidate(p))at.push_back(p+Offsets::UObjectClass);
            r.prefetch(at,8);
            std::vector<std::uint64_t> ids;std::unordered_set<std::uint64_t> classes;
            for(const auto p:slots)if(candidate(p))if(const auto c=r.pointer(p+Offsets::UObjectClass);c&&!classNames_.contains(c)&&classes.insert(c).second)ids.push_back(c+0x18);
            if(!ids.empty())r.prefetch(ids,4);
        }
        for(std::size_t i=0;i<slots.size();++i)if(candidate(slots[i])&&IsFactionComponent(slots[i],r))return i*8;
        return 0;
    }
    // Hulls only: a gun takes its hull's team.
    void ReadFaction(VehicleEntry& e,const VehicleReads& r){
        if(e.part!=VehiclePart::Hull||!r.u32)return;
        auto& f=factionField_[e.type];
        if(!f.offset&&f.tries<FactionTries){++f.tries;f.offset=FindFactionField(e.actor,r);}
        if(!f.offset){e.factionData=0;e.factionId=0;return;}
        const auto component=r.pointer(e.actor+f.offset);
        // The field was found on one actor of the type: check its class on
        // each component it gives (once), so no other object's tag is read.
        if(component&&component!=e.factionChecked){
            if(!IsFactionComponent(component,r)){e.factionData=0;e.factionId=0;return;}
            e.factionChecked=component;
        }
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
        changed|=Label();
        return changed;
    }
    // Each group's label, on the entry that is the group: a hull's from its
    // body and its group's guns, a gun with no hull's (a placed weapon) from
    // the gun. Labels are names, read on this thread only.
    bool Label(){
        bool changed=false;
        std::unordered_map<std::uint64_t,std::vector<std::string_view>> guns;
        for(const auto& e:index_.entries)if(e.part==VehiclePart::Gun&&e.model&&e.group!=e.actor)guns[e.group].push_back(e.model->asset);
        index_.apcGroups.clear();
        for(auto& e:index_.entries){
            if(e.part==VehiclePart::Hull&&apcTypes_.contains(e.type))index_.apcGroups.insert(e.actor);
            std::string text;
            if(e.group==e.actor&&e.model){
                if(e.part==VehiclePart::Hull){
                    auto it=guns.find(e.actor);
                    const auto& list=it==guns.end()?std::vector<std::string_view>{}:it->second;
                    text=HullLabel(e.model->asset,list);
                    if(!HullNamed(e.model->asset,list)){
                        std::string note=e.model->asset+" [";
                        for(std::size_t i=0;i<list.size();++i){if(i)note+=", ";note+=list[i];}
                        note+="] -> "+text;
                        if(reportedUnnamed_.insert(note).second)unnamed_.push_back(std::move(note));
                    }
                }
                else text=e.model->gunLabel;
            }
            if(text.empty()){changed|=e.label!=nullptr;e.label=nullptr;continue;}
            if(!e.label||*e.label!=text){e.label=std::make_shared<const std::string>(std::move(text));changed=true;}
        }
        return changed;
    }
    // Pawn -> the gun it operates, rebuilt from scratch: a player who leaves a
    // gun leaves the map on the next pass.
    bool Operators(){
        std::unordered_map<std::uint64_t,std::shared_ptr<const VehicleModel>> operators;
        std::unordered_map<std::uint64_t,std::uint64_t> groups;std::unordered_map<std::uint64_t,int> order;
        for(const auto& e:index_.entries){
            if(e.part!=VehiclePart::Gun||!e.operatorPawn)continue;
            if(!e.model){if(reportedModelless_.insert(e.actor).second)modelless_.push_back(e.actor);continue;}
            const int rank=GunOrder(e.model->asset);
            auto it=order.find(e.operatorPawn);
            if(it!=order.end()&&it->second<=rank)continue;
            order[e.operatorPawn]=rank;operators[e.operatorPawn]=e.model;groups[e.operatorPawn]=e.group;
        }
        const bool changed=operators!=index_.operators||groups!=index_.gunGroupOf;
        index_.operators=std::move(operators);index_.gunGroupOf=std::move(groups);
        return changed;
    }
    VehicleIndex index_;
    std::unordered_set<std::uint64_t> seen_;
    std::unordered_map<std::uint64_t,std::optional<VehiclePart>> types_;
    std::unordered_set<std::uint64_t> apcTypes_; // types named as the APC
    std::vector<std::string> unnamed_;std::unordered_set<std::string> reportedUnnamed_;
    std::vector<std::uint64_t> modelless_;std::unordered_set<std::uint64_t> reportedModelless_;
    std::unordered_map<std::uint64_t,std::shared_ptr<const VehicleModel>> models_;
    std::unordered_map<std::uint64_t,int> modelTries_;
    std::vector<std::string> unmatched_;
    struct FactionSearch {std::uint64_t offset{};int tries{};};
    std::unordered_map<std::uint64_t,FactionSearch> factionField_; // per type
    std::unordered_map<std::uint64_t,std::string> classNames_;    // class -> name, for the team search
};
}
