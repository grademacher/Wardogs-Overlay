#pragma once
// Vehicle ESP (design 2026-12-11): which types are vehicles, each model's
// frame (wheels, hull box, gun line), seat groups and the vehicle index.
#include "../src/core/Vehicles.h"
#include "../src/overlay/Radar.h"
#include <algorithm>
#include <climits>
#include <utility>
#include <cmath>
#include <cstring>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace OptimizationTests::VehicleEspTests {
using namespace Wardogs;
inline void Expect(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
inline bool Near(Vector a,Vector b,double tolerance=.01){return (a-b).Length()<=tolerance;}

// Game memory stand-in for the index: pointers by address, names by object,
// skeletons by asset, world transforms by component.
struct FakeGame {
    std::map<std::uint64_t,std::uint64_t> pointers;
    std::map<std::uint64_t,std::string> names;
    std::map<std::uint64_t,std::vector<std::string>> bones;
    std::map<std::uint64_t,Vector> places;
    std::map<std::uint64_t,std::uint32_t> words;
    int skeletonReads=0,rawReads=0,arrayReads=0;
    std::vector<std::vector<std::uint64_t>> prefetches; // address lists the indexer asked to batch
    VehicleReads Reads(){
        VehicleReads r;
        r.pointer=[this](std::uint64_t a){auto it=pointers.find(a);return it==pointers.end()?0ull:it->second;};
        r.name=[this](std::uint64_t o){auto it=names.find(o);return it==names.end()?std::string{}:it->second;};
        r.skeleton=[this](std::uint64_t asset,std::vector<std::string>& out,std::vector<Vector>& reference){
            ++skeletonReads;auto it=bones.find(asset);if(it==bones.end())return false;
            out=it->second;reference.assign(out.size(),{});
            for(std::size_t i=0;i<out.size();++i)reference[i]={double(i)*10,-double(i),double(i)*2};
            return true;};
        r.world=[this](std::uint64_t component,Transform& t){
            auto it=places.find(component);if(it==places.end())return -1;
            t=Transform{};t.translation=it->second;return int(Offsets::ProjectileWorldTransform);};
        r.array=[this](std::uint64_t,Array& out){++arrayReads;out={0x9000,4,4};return true;};
        r.u32=[this](std::uint64_t a){auto it=words.find(a);return it==words.end()?0u:it->second;};
        r.raw=[this](std::uint64_t a,void* out,std::size_t n){
            ++rawReads;std::memset(out,0,n);
            for(auto it=pointers.lower_bound(a);it!=pointers.end()&&it->first+8<=a+n;++it)std::memcpy(static_cast<char*>(out)+(it->first-a),&it->second,8);
            return true;};
        r.prefetch=[this](const std::vector<std::uint64_t>& addresses,std::size_t){prefetches.push_back(addresses);};
        return r;
    }
    // One actor of a type, with its root, mesh and the mesh's asset.
    void Actor(std::uint64_t actor,std::uint64_t type,std::uint64_t root,std::uint64_t mesh,std::uint64_t meshOffset,std::uint64_t asset){
        pointers[actor+Offsets::UObjectClass]=type;pointers[actor+Offsets::ActorRootComponent]=root;
        if(mesh)pointers[actor+meshOffset]=mesh;
        if(asset)pointers[mesh+Offsets::SkinnedAsset]=asset;
        places[mesh?mesh:root]={double(actor&0xFFFF),0,0};
    }
};

inline void VehicleEspChecks(){
    // Types: hulls and guns by exact class (survey 2026-12-11); effects,
    // wrecks and weapon extensions are not vehicles.
    Expect(ClassifyVehicleType("WDWheeledVehiclePawn")==VehiclePart::Hull,"type: wheeled vehicle is a hull");
    Expect(ClassifyVehicleType("B_TNK_01_C")==VehiclePart::Hull,"type: tank is a hull");
    Expect(ClassifyVehicleType("WDVehicleWeapon")==VehiclePart::Gun,"type: vehicle weapon is a gun");
    Expect(ClassifyVehicleType("WDRotaryVehicle")==VehiclePart::Hull,"type: helicopter is a hull");
    Expect(ClassifyVehicleType("B_SPW_C")==VehiclePart::Hull,"type: APC is a hull");
    Expect(!VehicleLooksUnmarked("WDRotaryVehicle"),"unmarked: helicopter is marked now");
    Expect(!ClassifyVehicleType("WDVehicleWeaponExtension"),"type: weapon extension is not a part");
    Expect(!ClassifyVehicleType("GC_Vehicle_Horn_C"),"type: horn effect is not a part");
    Expect(!ClassifyVehicleType("MDestroyedVehicle"),"type: wreck is not a part");
    Expect(!ClassifyVehicleType("BP_PlayerCharacter_C"),"type: player is not a part");
    Expect(VehicleLooksUnmarked("BP_Heli_Transport_C"),"unmarked: helicopter-looking name is logged");
    Expect(!VehicleLooksUnmarked("GC_Vehicle_Horn_C"),"unmarked: effects are not logged");
    Expect(!VehicleLooksUnmarked("B_Buildable_HBlock_QuadWall_C")&&!VehicleLooksUnmarked("B_Buildable_StationaryVehicle_C")
        &&!VehicleLooksUnmarked("WDStationaryVehicle")&&!VehicleLooksUnmarked("WDStationaryVehicle_Loudspeaker"),"unmarked: buildables and stationary pieces are not vehicles (match 2026-12-12)");
    Expect(!VehicleLooksUnmarked("WDVehicleWeapon"),"unmarked: marked types are not logged");

    Expect(VehicleLabel("SK_TNK_02")=="TNK 02","label: SK_TNK_02");
    Expect(VehicleLabel("SK_M249_Mounted")=="M249 Mounted","label: SK_M249_Mounted");
    Expect(VehicleLabel("Humvee")=="Humvee","label: no prefix");
    Expect(VehicleLabel("")=="Vehicle","label: unnamed");

    // Names (design 2026-12-12): every probed model, fallbacks, variants.
    {   const std::pair<const char*,const char*> guns[]={{"SK_M249_Mounted","M249"},{"SK_Browning_Mounted","Browning"},
            {"SK_WHL_05_PassengerGun_01b","Minigun"},{"SK_ROT_04_PassengerGun_01a","Minigun"},{"SK_ROT_04_PassengerGun_01b","Minigun"},
            {"SK_Littlebird_Turrets","Minigun"},{"SKM_ROT_03_MissilePods_01a","Rockets"},{"SKM_ROT_02_MisslePods_01a","Rockets"},
            {"SK_Helicopter_Turret","30mm"},{"SK_TNK_01_Turret","Cannon"},{"SK_TNK_04_Turret","Cannon"},{"SK_TNK_03_Turret","AA cannon"},
            {"SK_TNK_02_Turret","Howitzer"},{"SK_Deployable_Mortar","L81 Mortar"},{"SK_Phalanx_CIWS","C-RAM"},
            {"SK_Mistral_Anti_Aircraft","Talon SAM"},{"SK_STN_05","Stingray"}};
        for(auto [a,l]:guns)Expect(GunLabel(a)==l,a);
        Expect(GunLabel("sk_m249_mounted")=="M249","gun name: case");
        Expect(GunLabel("SK_M249_Mounted_02").empty()&&GunLabel("").empty(),"gun name: unknown is empty");
        Expect(GunOrder("SK_Deployable_Mortar")<GunOrder("SK_M249_Mounted")&&GunOrder("SK_X")==INT_MAX,"gun order");
        const std::pair<const char*,const char*> bodies[]={{"SK_WHL_01","Quad"},{"SK_WHL_06","Buggy"},{"SK_WHL_08_Default","Jeep"},
            {"SK_WHL_08_MG","Jeep (Browning)"},{"SK_WHL_02_SUV","SUV"},{"SK_WHL_02_Pickup","Pickup"},{"SK_Humvee","Humvee"},
            {"SK_WHL_07","Ural"},{"SK_WHL_07_Battle","Ural Defender"},{"SK_TNK_02","SPH-2"},{"SK_TNK_04","T-72B3"},
            {"SK_ROT_03","MH-6"},{"SK_ROT_04","Lakota"},{"SK_ROT_02","Havoc"},{"SK_SPW_Base","APC"}};
        for(auto [b,l]:bodies)Expect(HullLabel(b,{})==l,b);
        Expect(HullLabel("SK_Humvee",{"SK_M249_Mounted"})=="Humvee (M249)","hull: Humvee M249");
        Expect(HullLabel("SK_Humvee",{"SK_WHL_05_PassengerGun_01b"})=="Humvee (Minigun)","hull: Humvee minigun");
        Expect(HullLabel("SK_WHL_07_Battle",{"SK_M249_Mounted","SK_M249_Mounted"})=="Ural Defender (M249)","hull: Ural Defender M249");
        Expect(HullLabel("SK_ROT_03",{"SKM_ROT_03_MissilePods_01a"})=="MH-6 (Rockets)","hull: MH-6 rockets");
        Expect(HullLabel("SK_ROT_03",{"SK_M249_Mounted","SK_Littlebird_Turrets"})=="MH-6 (Minigun)","hull: only listed variant guns");
        Expect(HullLabel("SK_ROT_04",{"SK_ROT_04_PassengerGun_01b","SK_ROT_04_PassengerGun_01a"})=="Lakota (Minigun)","hull: Lakota door guns");
        Expect(HullLabel("SK_TNK_02",{"SK_TNK_02_Turret","SK_M249_Mounted"})=="SPH-2","hull: tanks carry no suffix");
        Expect(HullLabel("SK_TNK_Base",{"SK_TNK_03_Turret"})=="Gepard"&&HullLabel("SK_TNK_Base",{"SK_M249_Mounted","SK_TNK_01_Turret"})=="L2A6","hull: base by turret");
        Expect(HullLabel("SK_TNK_Base",{})=="TNK Base","hull: base without a known turret falls back");
        Expect(HullLabel("SK_WHL_09",{"SK_M249_Mounted"})=="WHL 09","hull: unknown body falls back");
        Expect(VehicleNamed("SK_Humvee")&&VehicleNamed("SK_STN_05")&&!VehicleNamed("SK_WHL_09"),"named models");
        Expect(IsApcType("B_SPW_C")&&!IsApcType("B_TNK_01_C"),"APC type");
        const auto lb=BuildVehicleModel("SK_Littlebird_Turrets",{"a","muzzle"},{{0,0,0},{50,0,0}},VehiclePart::Gun);
        Expect(lb.centerLine&&lb.gunLabel=="Minigun"&&lb.asset=="SK_Littlebird_Turrets","model: little bird miniguns centered");
        const auto odd=BuildVehicleModel("SK_Odd_Gun",{"a","b"},{{0,0,0},{50,0,0}},VehiclePart::Gun);
        Expect(!odd.centerLine&&odd.gunLabel=="Odd Gun","model: unknown gun keeps the code label");}

    // Model frames from the 2026-12-11 bone tables.
    {   const std::vector<std::string> names{"rootTurret_J","turretYaw_Attach","turretPitch_Attach","muzzleFlash_01_Socket","turretBarrel_01_Attach"};
        const std::vector<Vector> ref{{0,0,0},{0,0,0},{97,0,64},{901,0,70},{344,0,70}};
        const auto m=BuildVehicleModel("SK_TNK_02_Turret",names,ref,VehiclePart::Gun);
        Expect(m.pivot==2&&m.muzzle==3,"model: tank turret pivots at its pitch joint, ends at the muzzle");
        Expect(m.wheels.empty(),"model: turret has no wheels");
        Expect(m.read==std::vector<int>({2,3}),"model: turret reads pivot and muzzle");
        Expect(Near(m.lo,{0,0,0})&&Near(m.hi,{901,0,70}),"model: turret bounds");}
    {   const std::vector<std::string> names{"root_J","vehicleTurretHousing_Attach","vehicleTurretHousing_Transform","mountHinge_J","vehicleTurretRotation_J","vehicleTurretConversion_J","vehicleRotation_J","vehicleWeapon_Pitch_J","vehicleWeapon_Attach","muzzle_Attach"};
        const auto m=BuildVehicleModel("SK_Browning_Mounted",names,std::vector<Vector>(names.size()),VehiclePart::Gun);
        Expect(m.pivot==7&&m.muzzle==9,"model: mounted gun pivots at its pitch joint");}
    {   const std::vector<std::string> names{"root_J","body_J","frontRWheelSpin_J","frontLWheelSpin_J","rearLWheelSpin_J","rearRWheelSpin_J","wheelSpinL_01_J","muzzleFlash_01_Socket"};
        const auto m=BuildVehicleModel("SK_WHL_01",names,std::vector<Vector>(names.size()),VehiclePart::Hull);
        Expect(m.wheels==std::vector<int>({2,3,4,5,6}),"model: wheel spin joints, both spellings");
        Expect(m.muzzle<0&&m.pivot<0,"model: a hull's muzzle socket is not a gun");
        const auto bare=BuildVehicleModel("SK_Odd_Hull",{"root_J","body_J"},{{0,0,0},{100,0,0}},VehiclePart::Hull);
        Expect(bare.read.empty()&&bare.pivot<0,"model: a hull without wheel joints reads no bones");
        Expect(m.read==std::vector<int>({2,3,4,5,6}),"model: hull reads wheels only");}
    {   const auto m=BuildVehicleModel("SK_Odd",{"a","b","c"},{{0,0,0},{50,0,0},{0,0,10}},VehiclePart::Gun);
        Expect(m.pivot==0&&m.muzzle==1&&m.aim==0,"model: no named joints: root to the farthest bone");}
    // Rocket pods (survey 2026-12-12): one bone, an aim line along the mesh's +X.
    {   const auto m=BuildVehicleModel("SKM_ROT_02_MisslePods_01a",{"Root"},{{0,0,-21}},VehiclePart::Gun);
        Expect(m.pivot==0&&m.muzzle<0&&m.aim==PodAimLength&&m.read==std::vector<int>({0}),"model: one-bone pod reads its root and aims");
        Transform world{};world.translation={1000,0,0};const double h=3.14159265358979323846/4;world.rotation={0,0,std::sin(h),std::cos(h)}; // facing +Y
        Expect(Near(AimEnd(world,{1000,0,-21},400),{1000,400,-21}),"aim: along the mesh's facing");
        // Hull facing +Y at (1000,0,0): its side axis is -X; a pod 120 cm to
        // one side moves onto the centerline, keeping height and length.
        Expect(Near(CenterOnHull(world,{880,300,-21}),{1000,300,-21}),"aim: pod line centered on the hull");
        Transform flat{};Expect(Near(CenterOnHull(flat,{5,7,9}),{5,0,9}),"aim: centered, unrotated hull");
        const auto hull=BuildVehicleModel("SK_ROT_02",{"Root"},{{0,0,0}},VehiclePart::Hull);
        Expect(hull.aim==0&&hull.read.empty(),"model: a one-bone hull does not aim");}

    // Hull box: bounds through the mesh's world transform.
    {   Transform t{};t.translation={100,0,0};
        const auto c=HullCorners(t,{-1,-2,0},{3,4,5});
        Expect(Near(c[0],{99,-2,0})&&Near(c[7],{103,4,5}),"hull box: unrotated corners");
        const double h=3.14159265358979323846/4;t.rotation={0,0,std::sin(h),std::cos(h)}; // 90 degrees about z
        const auto r=HullCorners(t,{-1,-2,0},{3,4,5});
        Expect(Near(r[1],{102,3,0}),"hull box: rotated corner (x hi, y lo)");}

    // Vehicle points: live bones through the world transform, within reach.
    {   Transform world{};world.translation={1000,0,0};Transform bone{};bone.translation={300,0,50};Vector p{};
        Expect(VehiclePoint(world,bone,p)&&Near(p,{1300,0,50}),"point: bone in world space");
        bone.translation={5000,0,0};
        Expect(!VehiclePoint(world,bone,p),"point: a bone 50 m out is a bad read");
        bone=Transform{};bone.rotation={0,0,0,0};
        Expect(!VehiclePoint(world,bone,p),"point: zero rotation is a bad read");}

    // Seats: a player's attach parent is a vehicle component, or a component
    // whose owner is a vehicle part (gunner seats); anything else is not a seat.
    {   VehicleIndex index;index.groupOf={{0xA0,0xA},{0xB0,0xA},{0xB,0xA}};
        std::unordered_map<std::uint64_t,std::uint64_t> owners{{0xC0,0xB},{0xD0,0xE}};bool need=false;
        Expect(SeatGroup(0,index,owners,need)==0&&!need,"seat: on foot");
        Expect(SeatGroup(0xA0,index,owners,need)==0xA&&!need,"seat: driver on the hull mesh");
        Expect(SeatGroup(0xC0,index,owners,need)==0xA&&!need,"seat: gunner on a gun's part");
        Expect(SeatGroup(0xD0,index,owners,need)==0&&!need,"seat: attached to a non-vehicle");
        Expect(SeatGroup(0xF0,index,owners,need)==0&&need,"seat: unknown parent asks for its owner");}

    Expect(!DrawVehicleGroup(false,false,false),"draw: empty vehicle hidden by default");
    Expect(DrawVehicleGroup(false,true,false),"draw: empty vehicle with the setting on");
    Expect(DrawVehicleGroup(true,false,false),"draw: occupied vehicle");
    Expect(!DrawVehicleGroup(true,true,true),"draw: never the local player's own vehicle");
    Expect(!DrawVehicleGroup(true,true,false,Relation::Friendly,true),"draw: friendly vehicle hidden with the setting on");
    Expect(DrawVehicleGroup(true,true,false,Relation::Friendly,false),"draw: friendly vehicle with the setting off");
    Expect(DrawVehicleGroup(true,false,false,Relation::Enemy,true),"draw: enemy vehicle with the setting on");
    Expect(DrawVehicleGroup(true,false,false,Relation::Unknown,true),"draw: unknown team stays drawn");
    Expect(!DrawVehicleGroup(false,false,false,Relation::Enemy,true),"draw: empty enemy still needs the empty setting");

    // Team: the crew decides; else the vehicle's faction object, then its tag.
    {   Player local;local.factionData=0xF1;local.factionId=7;
        VehicleView v;
        Expect(VehicleRelation(local,v)==Relation::Unknown,"team: nothing read is unknown");
        v.factionData=0xF1;Expect(VehicleRelation(local,v)==Relation::Friendly,"team: same faction object is friendly");
        v.factionData=0xF2;v.factionId=7;Expect(VehicleRelation(local,v)==Relation::Friendly,"team: same tag is friendly");
        v.factionId=9;Expect(VehicleRelation(local,v)==Relation::Enemy,"team: other tag is enemy");
        v.factionId=0;Expect(VehicleRelation(local,v)==Relation::Unknown,"team: another object without a tag is unknown");
        v.factionId=7;v.occupants=Relation::Enemy;Expect(VehicleRelation(local,v)==Relation::Enemy,"team: enemy crew wins over the vehicle's team (stolen)");}

    // Team search (survey): direct fields and one hop, pointers and tags.
    {   std::vector<std::uint8_t> vehicle(0x40,0);
        auto put64=[](std::vector<std::uint8_t>& b,std::size_t o,std::uint64_t v){std::memcpy(b.data()+o,&v,8);};
        auto put32=[](std::vector<std::uint8_t>& b,std::size_t o,std::uint32_t v){std::memcpy(b.data()+o,&v,4);};
        put64(vehicle,0x08,0xF100);        // the faction object itself
        put64(vehicle,0x10,0xC000);        // a component holding it at +0x80
        put32(vehicle,0x1C,0x77);          // the tag
        std::unordered_map<std::uint64_t,std::vector<std::uint8_t>> objects;
        objects[0xC000].assign(0x100,0);put64(objects[0xC000],0x80,0xF100);put32(objects[0xC000],0x94,0x77);
        const auto hits=FindTeamFields(vehicle,objects,0xF100,0x77);
        auto has=[&](std::size_t o,int hop,bool tag){return std::find(hits.begin(),hits.end(),TeamHit{o,hop,tag})!=hits.end();};
        Expect(hits.size()==4,"team search: four hits");
        Expect(has(0x08,-1,false)&&has(0x1C,-1,true),"team search: direct object and tag");
        Expect(has(0x10,0x80,false)&&has(0x10,0x94,true),"team search: one hop, object and tag");
        const auto counts=CountTeamFields({hits,{TeamHit{0x10,0x80,false},TeamHit{0x10,0x80,false}},{}});
        Expect(!counts.empty()&&counts[0].hit==TeamHit{0x10,0x80,false}&&counts[0].vehicles==2,"team search: fields counted once per vehicle, most first");}

    // Index: a tank hull and its turret, grouped through the turret's attach parent.
    {   FakeGame g;const std::uint64_t hullType=0x7001,gunType=0x7002,otherType=0x7003;
        g.names={{hullType,"B_TNK_01_C"},{gunType,"WDVehicleWeapon"},{otherType,"BP_Heli_Transport_C"},{0x5001,"SK_TNK_02"},{0x5002,"SK_TNK_02_Turret"}};
        g.bones={{0x5001,{"root_J","wheelSpinR_01_J"}},{0x5002,{"rootTurret_J","turretPitch_Attach","muzzleFlash_01_Socket"}}};
        g.Actor(0x1100,hullType,0x2100,0x2100,Offsets::VehicleHullMesh,0x5001);
        g.Actor(0x1200,gunType,0x2200,0x3200,Offsets::VehicleGunMesh,0x5002);
        g.pointers[0x2200+Offsets::SceneAttachParent]=0x2100; // turret root on the hull mesh
        g.Actor(0x1300,otherType,0x2300,0,0,0);
        VehicleIndexer indexer;auto reads=g.Reads();
        const std::vector<std::uint64_t> actors{0x1100,0x1200,0x1300};
        Expect(indexer.Unseen(actors).size()==3,"index: all actors unseen at first");
        Expect(indexer.Update(1,actors,reads),"index: first pass changes the index");
        const auto& index=indexer.Index();
        Expect(index.entries.size()==2,"index: hull and gun indexed, the helicopter-looking type not");
        const auto unmarked=indexer.TakeUnmatched();
        Expect(unmarked.size()==1&&unmarked[0]=="BP_Heli_Transport_C","index: unmarked vehicle-looking type reported once");
        const VehicleEntry* hull=nullptr;const VehicleEntry* gun=nullptr;
        for(const auto& e:index.entries)(e.part==VehiclePart::Hull?hull:gun)=&e;
        Expect(hull&&gun,"index: one of each part");
        Expect(hull->mesh==0x2100&&gun->mesh==0x3200,"index: meshes from the part's mesh field");
        Expect(hull->model&&hull->model->label=="TNK 02"&&gun->model&&gun->model->muzzle==2,"index: models read and named");
        Expect(gun->group==0x1100&&hull->group==0x1100,"index: the turret belongs to the tank");
        Expect(index.groupOf.at(0x3200)==0x1100&&index.groupOf.at(0x2100)==0x1100,"index: components map to the group");
        Expect(hull->positioned&&hull->worldOffset==int(Offsets::ProjectileWorldTransform),"index: world transform found");
        Expect(indexer.Unseen(actors).empty(),"index: nothing unseen after a pass");
        const int skeletonReads=g.skeletonReads;
        indexer.Update(1,actors,reads);
        Expect(g.skeletonReads==skeletonReads,"index: skeletons read once per asset");
        // One missed list read keeps a vehicle; three in a row drop it.
        const std::vector<std::uint64_t> without{0x1200,0x1300};
        indexer.Update(1,without,reads);indexer.Update(1,without,reads);
        Expect(indexer.Index().entries.size()==2,"index: two missed passes keep the hull");
        indexer.Update(1,without,reads);
        Expect(indexer.Index().entries.size()==1,"index: three missed passes drop the hull");
        const VehicleEntry* lone=nullptr;for(const auto& e:indexer.Index().entries)if(e.actor==0x1200)lone=&e;
        Expect(lone&&lone->group==0x1200,"index: a gun without its hull is its own group");
        // A reused address with a new type is dropped and re-classified.
        g.pointers[0x1200+Offsets::UObjectClass]=otherType;
        indexer.Update(1,without,reads);
        Expect(indexer.Index().entries.empty(),"index: a changed type drops the entry");
        // A new world starts over.
        g.pointers[0x1200+Offsets::UObjectClass]=gunType;
        Expect(indexer.Update(2,actors,reads)&&indexer.Index().world==2&&indexer.Index().entries.size()==2,"index: world change rebuilds");}

    // Operators and group labels (design 2026-12-12): a Humvee with an M249,
    // a placed mortar (a gun with no hull) and the APC.
    {   FakeGame g;const std::uint64_t hullType=0x7001,gunType=0x7002,apcType=0x7004;
        g.names={{hullType,"WDWheeledVehiclePawn"},{gunType,"WDVehicleWeapon"},{apcType,"B_SPW_C"},
            {0x5001,"SK_Humvee"},{0x5002,"SK_M249_Mounted"},{0x5003,"SK_Deployable_Mortar"},{0x5004,"SK_SPW_Base"}};
        g.bones={{0x5001,{"root_J"}},{0x5002,{"a","muzzle"}},{0x5003,{"a","muzzle"}},{0x5004,{"root_J"}}};
        g.Actor(0x1100,hullType,0x2100,0x2100,Offsets::VehicleHullMesh,0x5001);
        g.Actor(0x1200,gunType,0x2200,0x3200,Offsets::VehicleGunMesh,0x5002);
        g.pointers[0x2200+Offsets::SceneAttachParent]=0x2100;
        g.Actor(0x1300,gunType,0x2300,0x3300,Offsets::VehicleGunMesh,0x5003);
        g.Actor(0x1400,apcType,0x2400,0x2400,Offsets::VehicleHullMesh,0x5004);
        VehicleIndexer indexer;auto reads=g.Reads();
        const std::vector<std::uint64_t> actors{0x1100,0x1200,0x1300,0x1400};
        indexer.Update(1,actors,reads);
        auto entry=[&](std::uint64_t a){for(const auto& e:indexer.Index().entries)if(e.actor==a)return &e;return (const VehicleEntry*)nullptr;};
        Expect(entry(0x1100)&&entry(0x1100)->label&&*entry(0x1100)->label=="Humvee (M249)","labels: armed Humvee");
        Expect(entry(0x1300)&&entry(0x1300)->label&&*entry(0x1300)->label=="L81 Mortar","labels: a placed mortar names itself");
        Expect(entry(0x1200)&&!entry(0x1200)->label,"labels: a gun on a hull has no group label");
        Expect(entry(0x1400)&&entry(0x1400)->label&&*entry(0x1400)->label=="APC","labels: APC");
        Expect(indexer.Index().apcGroups.contains(0x1400)&&!indexer.Index().apcGroups.contains(0x1100),"index: the APC group");
        Expect(indexer.Index().operators.empty(),"operators: none yet");
        g.pointers[0x1200+Offsets::ActorOwner]=0x5000;
        Expect(indexer.Update(1,actors,reads),"operators: a new gunner changes the index");
        Expect(entry(0x1200)->operatorPawn==0x5000,"operators: read on the gun");
        Expect(indexer.Index().operators.size()==1&&indexer.Index().operators.at(0x5000)->gunLabel=="M249"
            &&indexer.Index().gunGroupOf.at(0x5000)==0x1100,"operators: gunner on the Humvee's M249");
        g.pointers[0x1300+Offsets::ActorOwner]=0x5000; // one pawn, two guns: the mortar ranks first
        indexer.Update(1,actors,reads);
        Expect(indexer.Index().operators.at(0x5000)->gunLabel=="L81 Mortar"&&indexer.Index().gunGroupOf.at(0x5000)==0x1300,"operators: the higher-priority gun wins");
        g.pointers.erase(0x1200+Offsets::ActorOwner);g.pointers.erase(0x1300+Offsets::ActorOwner);
        Expect(indexer.Update(1,actors,reads),"operators: leaving the gun changes the index");
        Expect(indexer.Index().operators.empty()&&indexer.Index().gunGroupOf.empty(),"operators: cleared when the gunner leaves");
        Expect(!indexer.Update(1,actors,reads),"operators: no change reported when nothing changed");}
    // Labels only (Vehicles off, Current weapon on; review 2026-12-12): no bone
    // buffers and no team search, but models, positions, labels and operators.
    {   FakeGame g;g.names={{0x7001,"WDWheeledVehiclePawn"},{0x7002,"WDVehicleWeapon"},{0x5001,"SK_Humvee"},{0x5002,"SK_M249_Mounted"}};
        g.bones={{0x5001,{"root_J"}},{0x5002,{"a","muzzle"}}};
        g.Actor(0x1100,0x7001,0x2100,0x2100,Offsets::VehicleHullMesh,0x5001);
        g.Actor(0x1200,0x7002,0x2200,0x3200,Offsets::VehicleGunMesh,0x5002);
        g.pointers[0x2200+Offsets::SceneAttachParent]=0x2100;g.pointers[0x1200+Offsets::ActorOwner]=0x5000;
        VehicleIndexer indexer;indexer.drawing=false;auto reads=g.Reads();
        indexer.Update(1,{0x1100,0x1200},reads);
        const auto& index=indexer.Index();
        Expect(g.arrayReads==0&&g.rawReads==0,"labels only: no bone buffers, no team search");
        Expect(index.entries.size()==2&&index.entries[0].positioned&&index.entries[1].positioned,"labels only: positions read");
        Expect(index.operators.count(0x5000)==1,"labels only: operators read");
        bool named=false;for(const auto& e:index.entries)if(e.label&&*e.label=="Humvee (M249)")named=true;
        Expect(named,"labels only: group labels");
        indexer.drawing=true;indexer.Update(1,{0x1100,0x1200},reads);
        Expect(g.arrayReads>0,"labels only: drawing on reads the bone buffers again");}
    // Deferred minors (review 2026-12-12).
    {   FakeGame g;g.names={{0x7001,"B_TNK_01_C"},{0x7002,"WDVehicleWeapon"},{0x5001,"SK_TNK_Base"},{0x5002,"SK_TNK_09_Turret"},{0x5003,"SK_Odd_Gun"}};
        g.bones={{0x5001,{"root_J"}},{0x5002,{"a","muzzle"}}}; // no bone table for SK_Odd_Gun: it never gets a model
        g.Actor(0x1100,0x7001,0x2100,0x2100,Offsets::VehicleHullMesh,0x5001);
        g.Actor(0x1200,0x7002,0x2200,0x3200,Offsets::VehicleGunMesh,0x5002);
        g.pointers[0x2200+Offsets::SceneAttachParent]=0x2100;g.pointers[0x1200+Offsets::ActorOwner]=0x5000;
        g.Actor(0x1300,0x7002,0x2300,0x3300,Offsets::VehicleGunMesh,0x5003);g.pointers[0x1300+Offsets::ActorOwner]=0x6000;
        VehicleIndexer indexer;auto reads=g.Reads();
        const std::vector<std::uint64_t> all{0x1100,0x1200,0x1300};
        indexer.Update(1,all,reads);
        // A hull whose name fell back (tank base with an unknown turret) is reported once.
        auto unnamed=indexer.TakeUnnamed();
        Expect(unnamed.size()==1&&unnamed[0].find("SK_TNK_Base")!=std::string::npos&&unnamed[0].find("SK_TNK_09_Turret")!=std::string::npos,"unnamed: tank base with an unknown turret reported");
        indexer.Update(1,all,reads);
        Expect(indexer.TakeUnnamed().empty(),"unnamed: reported once");
        // An operated gun without a model is reported once.
        auto modelless=indexer.TakeModelless();
        Expect(modelless.size()==1&&modelless[0]==0x1300,"modelless: operated gun without a model reported");
        indexer.Update(1,all,reads);
        Expect(indexer.TakeModelless().empty(),"modelless: reported once");
        // A gun missing from one list read drops its operator at once.
        Expect(indexer.Index().operators.count(0x5000)==1,"stale: gunner before the missed read");
        Expect(indexer.Update(1,{0x1100,0x1300},reads)&&indexer.Index().operators.count(0x5000)==0,"stale: a gun missing from the list read drops its operator");
        Expect(indexer.Index().entries.size()==3,"stale: the gun itself is kept through one missed read");}
    {   Expect(!HullNamed("SK_TNK_Base",{"SK_TNK_09_Turret"})&&HullNamed("SK_TNK_Base",{"SK_TNK_01_Turret"}),"hull named: tank base by its turret");
        Expect(!HullNamed("SK_Humvee",{"SK_M249_Mounted_02"})&&HullNamed("SK_Humvee",{"SK_M249_Mounted"})&&HullNamed("SK_Humvee",{}),"hull named: an armed body with an unknown gun");
        Expect(!HullNamed("SK_WHL_09",{})&&HullNamed("SK_TNK_02",{"SK_TNK_02_Turret"}),"hull named: unknown body; tank with its turret");}

    // Helicopter: the hull mesh field holds something without a model, the
    // root is the mesh (class not surveyed): the root wins.
    {   FakeGame g;g.names={{0x7001,"WDRotaryVehicle"},{0x5001,"SK_HEL_01"}};g.bones={{0x5001,{"root_J","rotor_J"}}};
        g.Actor(0x1100,0x7001,0x2100,0x2100,Offsets::VehicleHullMesh,0x5001);
        g.pointers[0x1100+Offsets::VehicleHullMesh]=0x2900; // not a skeletal mesh
        VehicleIndexer indexer;auto reads=g.Reads();
        indexer.Update(1,{0x1100},reads);
        const auto& e=indexer.Index().entries;
        Expect(e.size()==1&&e[0].mesh==0x2100&&e[0].model&&e[0].model->label=="HEL 01","index: helicopter mesh from its root when the field has no model");}

    // Team: the hull's own WDFactionComponent, found once per type (a surveyed
    // field, else a scan of the actor by class name); the tag at +0x110.
    {   FakeGame g;g.names={{0x7001,"B_TNK_01_C"},{0x7002,"WDWheeledVehiclePawn"},{0x7003,"WDVehicleWeapon"},{0x5001,"SK_TNK_02"},
            {0xFC,"WDFactionComponent"},{0xFD,"WDHealthComponent"}};
        g.bones={{0x5001,{"root_J","wheelSpinR_01_J"}}};
        g.Actor(0x10000,0x7001,0x2100,0x2100,Offsets::VehicleHullMesh,0x5001);  // tank: surveyed field
        g.pointers[0x10000+0xC38]=0xC0000;g.pointers[0xC0000+Offsets::UObjectClass]=0xFC;g.words[0xC0000+Offsets::FactionTag]=0x23873;
        g.Actor(0x20000,0x7002,0x2200,0x2200,Offsets::VehicleHullMesh,0x5001);  // wheeled: found by the scan
        g.pointers[0x20000+0xBD8]=0xD1000;g.pointers[0xD1000+Offsets::UObjectClass]=0xFD; // another component at a surveyed field
        g.pointers[0x20000+0xA48]=0xD0000;g.pointers[0xD0000+Offsets::UObjectClass]=0xFC;g.words[0xD0000+Offsets::FactionTag]=0x99;
        g.Actor(0x30000,0x7002,0x2300,0x2300,Offsets::VehicleHullMesh,0x5001);  // a second wheeled one: no new scan
        g.pointers[0x30000+0xA48]=0xE0000;g.pointers[0xE0000+Offsets::UObjectClass]=0xFC;g.words[0xE0000+Offsets::FactionTag]=0x23873;
        g.Actor(0x40000,0x7003,0x2400,0x3400,Offsets::VehicleGunMesh,0);        // gun: never searched
        g.pointers[0x40000+0xC38]=0xC0000;
        VehicleIndexer indexer;auto reads=g.Reads();
        indexer.Update(1,{0x10000,0x20000,0x30000,0x40000},reads);
        auto entry=[&](std::uint64_t a){for(const auto& e:indexer.Index().entries)if(e.actor==a)return &e;return (const VehicleEntry*)nullptr;};
        Expect(entry(0x10000)->factionData==0xC0000&&entry(0x10000)->factionId==0x23873,"team: tank component at its surveyed field");
        Expect(indexer.FactionField(0x7002)==0xA48&&entry(0x20000)->factionId==0x99,"team: wheeled component found by class name, other components skipped");
        Expect(entry(0x30000)->factionId==0x23873&&g.rawReads==1,"team: the field is found once per type");
        Expect(!entry(0x40000)->factionData&&!entry(0x40000)->factionId,"team: a gun takes its hull's team, not read");
        Expect(std::any_of(g.prefetches.begin(),g.prefetches.end(),[](const auto& p){
            return std::find(p.begin(),p.end(),0xD0000+Offsets::UObjectClass)!=p.end()&&std::find(p.begin(),p.end(),0xD1000+Offsets::UObjectClass)!=p.end();}),
            "team: the scan's class reads go out in one batch");
        // A later actor of the type whose field holds something else: no team
        // from it (the field is checked once per actor), the others keep theirs.
        g.Actor(0x50000,0x7002,0x2500,0x2500,Offsets::VehicleHullMesh,0x5001);
        g.pointers[0x50000+0xA48]=0xD1000;g.words[0xD1000+Offsets::FactionTag]=0x23873;
        indexer.Update(1,{0x10000,0x20000,0x30000,0x40000,0x50000},reads);
        Expect(entry(0x50000)&&!entry(0x50000)->factionData&&!entry(0x50000)->factionId,"team: a field holding another class gives no team");
        Expect(entry(0x30000)->factionId==0x23873,"team: the other actors keep theirs");
        // No component: given up after a few passes.
        FakeGame bare;bare.names={{0x7002,"WDWheeledVehiclePawn"},{0x5001,"SK_WHL_01"}};bare.bones=g.bones;
        bare.Actor(0x20000,0x7002,0x2200,0x2200,Offsets::VehicleHullMesh,0x5001);
        VehicleIndexer none;auto bareReads=bare.Reads();
        for(int i=0;i<20;++i)none.Update(1,{0x20000},bareReads);
        Expect(bare.rawReads==VehicleIndexer::FactionTries&&!none.Index().entries[0].factionId,"team: no component, a bounded number of searches");}

    // An actor missing from one list read and back on the next is still one
    // entry (review 2026-12-12: it was indexed a second time).
    {   FakeGame g;g.names={{0x7002,"WDWheeledVehiclePawn"},{0x5001,"SK_WHL_01"}};g.bones={{0x5001,{"root_J","wheelSpinR_01_J"}}};
        g.Actor(0x20000,0x7002,0x2200,0x2200,Offsets::VehicleHullMesh,0x5001);
        VehicleIndexer indexer;auto reads=g.Reads();
        indexer.Update(1,{0x20000},reads);indexer.Update(1,{},reads);indexer.Update(1,{0x20000},reads);indexer.Update(1,{0x20000},reads);
        Expect(indexer.Index().entries.size()==1,"index: an actor back after a short list is not indexed twice");}

    // A skeleton that cannot be read yet is retried, and given up after a while.
    {   FakeGame g;g.names={{0x7001,"WDWheeledVehiclePawn"},{0x5001,"SK_WHL_01"}};
        g.Actor(0x1100,0x7001,0x2100,0x2100,Offsets::VehicleHullMesh,0x5001);
        VehicleIndexer indexer;auto reads=g.Reads();
        indexer.Update(1,{0x1100},reads);
        Expect(indexer.Index().entries.size()==1&&!indexer.Index().entries[0].model,"index: hull kept without a model");
        g.bones[0x5001]={"root_J","frontRWheelSpin_J"};
        indexer.Update(1,{0x1100},reads);
        Expect(indexer.Index().entries[0].model!=nullptr,"index: model read on a later pass");
        FakeGame bad;bad.names=g.names;bad.Actor(0x1100,0x7001,0x2100,0x2100,Offsets::VehicleHullMesh,0x5001);
        VehicleIndexer giveUp;auto badReads=bad.Reads();
        for(int i=0;i<40;++i)giveUp.Update(1,{0x1100},badReads);
        Expect(bad.skeletonReads==VehicleIndexer::ModelTries,"index: unreadable skeleton tried a bounded number of times");}
}
}

#include "OptimizationChecks.h"
namespace OptimizationTests::VehicleEspTests {
// The motion reader's vehicle path (review 2026-12-11): seats and vehicle
// bones are read in the capture's one batch, nothing outside it.
inline void CaptureVehicleChecks(){
    constexpr std::uint64_t base=0x10000000;
    OptimizationTests::MotionRig rig(3,base);
    const Vector local=rig.seed.local.position;
    VehicleIndex index;index.world=rig.seed.world;
    VehicleEntry hull;hull.actor=0x81000000;hull.root=hull.mesh=0x81100000;hull.group=hull.actor;hull.part=VehiclePart::Hull;
    hull.model=std::make_shared<const VehicleModel>(BuildVehicleModel("SK_WHL_01",{"root_J","frontRWheelSpin_J"},{{0,0,0},{100,50,30}},VehiclePart::Hull));
    hull.buffers={Array{0x82000000,2,2},Array{0x83000000,2,2}};hull.worldOffset=int(Offsets::ProjectileWorldTransform);
    hull.position={local.x+1000,local.y,local.z};hull.positioned=true;
    index.entries={hull};index.groupOf={{hull.actor,hull.actor},{hull.mesh,hull.actor}};
    Transform world;world.translation=hull.position;rig.memory.Put(hull.mesh+Offsets::ProjectileWorldTransform,world);
    rig.memory.Put(hull.mesh+Offsets::CurrentReadComponentTransforms,std::int32_t(1));
    Transform wheel;wheel.translation={100,50,30};rig.memory.Put(0x83000000+sizeof(Transform),wheel);
    Transform other;other.translation={7,7,7};rig.memory.Put(0x82000000+sizeof(Transform),other); // the buffer the game is writing
    // Player 0 sits on the hull mesh (driver); player 1 on a component the
    // hull owns (gunner-style, owner read next capture); player 2 on foot.
    // Teams: local 1, player 0 (the driver) 2: an enemy crew.
    rig.seed.local.factionId=1;rig.seed.players[0].factionId=2;rig.seed.players[1].factionId=1;
    index.entries[0].factionId=1; // the vehicle's own team says friendly; the crew wins
    const auto& ps=rig.seed.players;
    rig.memory.Put(ps[0].motion->root+Offsets::SceneAttachParent,hull.mesh);
    rig.memory.Put(ps[1].motion->root+Offsets::SceneAttachParent,std::uint64_t(0x84000000));
    rig.memory.Put(std::uint64_t(0x84000000)+Offsets::ComponentOwner,hull.actor);
    rig.memory.Put(ps[2].motion->root+Offsets::SceneAttachParent,std::uint64_t(0));
    rig.memory.Put(rig.seed.local.motion->root+Offsets::SceneAttachParent,std::uint64_t(0));
    auto find=[](const Frame& f,std::uint64_t pawn){for(const auto& p:f.players)if(p.pawn==pawn)return &p;return (const Player*)nullptr;};
    auto capture=[&](const VehicleIndex* vi,double range){
        rig.memory.batches.clear();
        auto f=rig.reader.Capture(rig.seed,OptimizationTests::CompatibilityPolicy(true),nullptr,AllProjectileKinds,vi,range);
        Expect(rig.memory.batches.size()==1&&rig.memory.strayReads==0,"CaptureVehicles: read outside the one batch");
        Expect(f.valid,"CaptureVehicles: frame invalid");
        return f;};
    const auto first=capture(&index,100000);
    Expect(find(first,ps[0].pawn)&&find(first,ps[0].pawn)->seatedIn==hull.actor,"CaptureVehicles: driver seated");
    Expect(find(first,ps[1].pawn)&&find(first,ps[1].pawn)->seatedIn==0,"CaptureVehicles: unknown parent waits for its owner");
    Expect(find(first,ps[2].pawn)&&find(first,ps[2].pawn)->seatedIn==0,"CaptureVehicles: on-foot player not seated");
    Expect(first.local.seatedIn==0,"CaptureVehicles: local on foot");
    Expect(first.vehicles.size()==1&&first.vehicles[0].occupied&&!first.vehicles[0].localInside,"CaptureVehicles: occupied vehicle read");
    Expect(first.vehicles[0].factionId==1&&first.vehicles[0].occupants==Relation::Enemy&&VehicleRelation(first.local,first.vehicles[0])==Relation::Enemy,
        "CaptureVehicles: an enemy driver makes the vehicle an enemy");
    Expect(first.vehicles[0].pointValid.size()==1&&first.vehicles[0].pointValid[0]
        &&Near(first.vehicles[0].points[0],world.Apply(wheel.translation)),"CaptureVehicles: wheel from the buffer the index names");
    const auto second=capture(&index,100000);
    Expect(rig.Queued(std::uint64_t(0x84000000)+Offsets::ComponentOwner),"CaptureVehicles: owner queued the next capture");
    Expect(find(second,ps[1].pawn)->seatedIn==hull.actor,"CaptureVehicles: gunner seated through the owner");
    // The index names a buffer that failed its checks: no points, not the other buffer.
    {   VehicleIndex torn=index;torn.entries[0].buffers[1]={0x83000000,5,5};
        const auto f=capture(&torn,100000);
        Expect(f.vehicles.size()==1&&!f.vehicles[0].pointValid[0],"CaptureVehicles: half-written buffer not read");}
    const auto outOfRange=capture(&index,100);
    Expect(outOfRange.vehicles.empty()&&find(outOfRange,ps[0].pawn)->seatedIn==hull.actor,"CaptureVehicles: out of range: no parts, seats still read");
    const auto off=capture(nullptr,0);
    Expect(!rig.Queued(ps[0].motion->root+Offsets::SceneAttachParent)&&find(off,ps[0].pawn)->seatedIn==0&&off.vehicles.empty(),"CaptureVehicles: feature off reads no seats");
    std::cout<<"PASS: capture reads seats and vehicle bones in its single batch\n";
}
// Radar at full range (design 2026-12-13): hulls beyond the part range are
// radar blips from the index's 10 Hz position, with the capture's occupancy,
// crew and team, and no reads of their own.
inline void CaptureRadarBlipChecks(){
    constexpr std::uint64_t base=0x10000000;
    auto hullAt=[](Vector at){
        VehicleEntry hull;hull.actor=0x81000000;hull.root=hull.mesh=0x81100000;hull.group=hull.actor;hull.part=VehiclePart::Hull;
        hull.model=std::make_shared<const VehicleModel>(BuildVehicleModel("SK_WHL_01",{"root_J","frontRWheelSpin_J"},{{0,0,0},{100,50,30}},VehiclePart::Hull));
        hull.buffers={Array{0x82000000,2,2},Array{0x83000000,2,2}};hull.worldOffset=int(Offsets::ProjectileWorldTransform);
        hull.position=at;hull.positioned=true;hull.factionId=1;return hull;};
    OptimizationTests::MotionRig rig(3,base);
    const Vector local=rig.seed.local.position;
    VehicleIndex index;index.world=rig.seed.world;
    const auto hull=hullAt({local.x+1000,local.y,local.z});
    index.entries={hull};index.groupOf={{hull.actor,hull.actor},{hull.mesh,hull.actor}};
    Transform world;world.translation=hull.position;rig.memory.Put(hull.mesh+Offsets::ProjectileWorldTransform,world);
    rig.memory.Put(hull.mesh+Offsets::CurrentReadComponentTransforms,std::int32_t(1));
    rig.seed.local.factionId=1;rig.seed.players[0].factionId=2;rig.seed.players[1].factionId=1;
    const auto& ps=rig.seed.players;
    rig.memory.Put(ps[0].motion->root+Offsets::SceneAttachParent,hull.mesh); // an enemy driver
    for(std::size_t i=1;i<ps.size();++i)rig.memory.Put(ps[i].motion->root+Offsets::SceneAttachParent,std::uint64_t(0));
    rig.memory.Put(rig.seed.local.motion->root+Offsets::SceneAttachParent,std::uint64_t(0));
    auto capture=[&](const VehicleIndex* vi,double range){
        rig.memory.batches.clear();
        auto f=rig.reader.Capture(rig.seed,OptimizationTests::CompatibilityPolicy(true),nullptr,AllProjectileKinds,vi,range);
        Expect(rig.memory.batches.size()==1&&rig.memory.strayReads==0,"CaptureBlips: read outside the one batch");
        Expect(f.valid,"CaptureBlips: frame invalid");
        return f;};
    const auto far=capture(&index,100); // the hull is 10 m away: far
    Expect(far.vehicles.empty()&&far.vehicleBlips.size()==1,"CaptureBlips: a far hull gives one blip and no part read");
    {   const auto& b=far.vehicleBlips[0];
        Expect(b.group==hull.actor&&Near(b.position,hull.position)&&b.occupied&&b.occupants==Relation::Enemy&&!b.localInside&&b.factionId==1,
            "CaptureBlips: blip carries the index position, occupancy, crew and team");}
    Expect(!rig.Queued(hull.mesh+Offsets::ProjectileWorldTransform),"CaptureBlips: no read for a far hull");
    const auto nearF=capture(&index,100000);
    Expect(nearF.vehicles.size()==1&&nearF.vehicleBlips.empty(),"CaptureBlips: a near hull is a view, not a blip");
    const auto off=capture(&index,0); // ESP off
    Expect(off.vehicles.empty()&&off.vehicleBlips.size()==1&&off.vehicleBlips[0].occupied,"CaptureBlips: range 0 blips every hull");
    {   VehicleIndex g=index;auto gun=index.entries[0];gun.actor=0x81500000;gun.part=VehiclePart::Gun;g.entries.push_back(gun);
        auto lost=hullAt({local.x+2000,local.y,local.z});lost.actor=lost.group=0x81600000;lost.root=lost.mesh=0x81700000;lost.positioned=false;g.entries.push_back(lost);
        const auto f=capture(&g,100);
        Expect(f.vehicleBlips.size()==1&&f.vehicleBlips[0].group==hull.actor,"CaptureBlips: guns and unpositioned hulls no blip");}
    rig.memory.Put(rig.seed.local.motion->root+Offsets::SceneAttachParent,hull.mesh);
    {   const auto f=capture(&index,100);
        Expect(f.vehicleBlips.size()==1&&f.vehicleBlips[0].localInside,"CaptureBlips: own vehicle marked localInside");}
    rig.memory.Put(rig.seed.local.motion->root+Offsets::SceneAttachParent,std::uint64_t(0));
    Expect(VehicleRelation(far.local,Relation::Unknown,0,2)==Relation::Enemy&&VehicleRelation(far.local,Relation::Unknown,0,1)==Relation::Friendly
        &&VehicleRelation(far.local,Relation::Enemy,0,1)==Relation::Enemy,"CaptureBlips: team relation from a blip's crew and tag");
    // Review 2026-12-13: exactly one square per hull. The view queue measures
    // from the last capture's local position; walking 10 m away across the
    // range edge must not give the hull both a view and a blip.
    {   const auto root=rig.seed.local.motion->root;
        capture(&index,1500); // hull 10 m away: a view, and the reader's last local position
        rig.memory.Put(root+Offsets::SceneRelativeLocation,Vector{local.x-1000,local.y,local.z}); // now 20 m away
        const auto f=capture(&index,1500);
        Expect(f.vehicles.size()+f.vehicleBlips.size()==1,"CaptureBlips: a hull crossing the range edge as you move is one square");
        rig.memory.Put(root+Offsets::SceneRelativeLocation,local);capture(&index,1500);}
    // A near hull whose transform read fails is a blip at its index position, not gone.
    {   Transform bad;bad.rotation.w=0;rig.memory.Put(hull.mesh+Offsets::ProjectileWorldTransform,bad); // zero rotation: invalid
        const auto f=capture(&index,100000);
        Expect(f.vehicles.empty()&&f.vehicleBlips.size()==1,"CaptureBlips: a near hull whose read fails stays as a blip");
        rig.memory.Put(hull.mesh+Offsets::ProjectileWorldTransform,world);}
    // A far vehicle whose only occupant is radar-only (read every 3rd capture)
    // stays occupied, with that player's team, on every capture.
    {   OptimizationTests::MotionRig tiered(3,base);tiered.reader.radarOnlyTiering=true;
        DrawPolicy radarOnly=OptimizationTests::CompatibilityPolicy(false);radarOnly.healthBars=false;
        VehicleIndex hullOnly;hullOnly.world=tiered.seed.world;
        {   auto e=hullAt({tiered.seed.local.position.x+1000,tiered.seed.local.position.y,tiered.seed.local.position.z});
            hullOnly.groupOf[e.actor]=e.group;hullOnly.groupOf[e.mesh]=e.group;hullOnly.entries={e};}
        const auto& tp=tiered.seed.players;
        tiered.seed.local.factionId=1;tiered.seed.players[0].factionId=2;
        tiered.memory.Put(tp[0].motion->root+Offsets::SceneAttachParent,hullOnly.entries[0].mesh);
        for(std::size_t i=1;i<tp.size();++i)tiered.memory.Put(tp[i].motion->root+Offsets::SceneAttachParent,std::uint64_t(0));
        tiered.memory.Put(tiered.seed.local.motion->root+Offsets::SceneAttachParent,std::uint64_t(0));
        bool skipped=false,allOccupied=true,allEnemy=true;
        for(int c=0;c<6;++c){
            const auto f=tiered.reader.Capture(tiered.seed,radarOnly,nullptr,AllProjectileKinds,&hullOnly,100);
            for(const auto& p:f.unreadPlayers)if(p.pawn==tp[0].pawn)skipped=true;
            const bool one=f.vehicleBlips.size()==1;
            allOccupied&=one&&f.vehicleBlips[0].occupied;allEnemy&=one&&f.vehicleBlips[0].occupants==Relation::Enemy;
        }
        Expect(skipped&&allOccupied&&allEnemy,"CaptureBlips: radar-only crew keeps a far vehicle occupied");}
    std::cout<<"PASS: capture emits radar blips for far hulls from the index, no reads\n";
}
// What the radar draws (design 2026-12-13): near hull views within Vehicle
// range, then the far blips, under the same filters; and when the vehicle
// index and part reads are wanted.
inline void RadarVehicleChecks(){
    const auto model=std::make_shared<const VehicleModel>(BuildVehicleModel("SK_WHL_01",{"root_J","frontRWheelSpin_J"},{{0,0,0},{100,50,30}},VehiclePart::Hull));
    auto view=[&](std::uint64_t group,Vector at,bool occupied,Relation crew,bool gun=false){
        VehicleView v;v.actor=gun?group+1:group;v.group=group;v.gun=gun;v.model=model;v.world.translation=at;v.occupied=occupied;v.occupants=crew;return v;};
    auto blip=[](std::uint64_t group,Vector at,bool occupied,Relation crew,std::uint32_t team,bool localInside=false){
        VehicleBlip b;b.group=group;b.position=at;b.occupied=occupied;b.occupants=crew;b.factionId=team;b.localInside=localInside;return b;};
    Frame f;f.valid=true;f.local.factionId=1;
    f.vehicles={view(0xA0,{10000,0,0},true,Relation::Enemy),  // near enemy, 100 m
                view(0xA1,{40000,0,0},true,Relation::Enemy)}; // the capture decides near and far: drawn as given
    f.vehicleBlips={blip(0xB0,{50000,0,0},true,Relation::Enemy,2),  // far enemy
                    blip(0xB1,{60000,0,0},false,Relation::Unknown,2), // far empty enemy
                    blip(0xB2,{70000,0,0},true,Relation::Friendly,1), // far friendly
                    blip(0xB3,{80000,0,0},true,Relation::Unknown,1,true)}; // your own vehicle
    auto groups=[](const std::vector<Radar::RadarVehicle>& out){std::vector<std::uint64_t> g;for(const auto& r:out)g.push_back(r.group);return g;};
    {   const auto out=Radar::VehicleBlipPositions(f,{false,true});
        Expect(groups(out)==std::vector<std::uint64_t>{0xA0,0xA1,0xB0}&&Near(out[2].position,{50000,0,0}),"RadarBlips: the capture's views plus far blips, filtered");}
    Expect(groups(Radar::VehicleBlipPositions(f,{true,true}))==std::vector<std::uint64_t>{0xA0,0xA1,0xB0,0xB1},"RadarBlips: Show empty vehicles adds the empty far hull");
    Expect(groups(Radar::VehicleBlipPositions(f,{false,false}))==std::vector<std::uint64_t>{0xA0,0xA1,0xB0,0xB2},"RadarBlips: friendly far hull shown with Hide friendly off");
    {   Frame gunOnly;gunOnly.valid=true;gunOnly.vehicles={view(0xC0,{1000,0,0},true,Relation::Enemy,true)};
        Expect(Radar::VehicleBlipPositions(gunOnly,{true,false}).empty(),"RadarBlips: guns never blip");}
    {   Frame edge;edge.valid=true;edge.vehicles={view(0xD0,{29990,0,0},true,Relation::Enemy)};
        Expect(Radar::VehicleBlipPositions(edge,{false,true}).size()==1,"RadarBlips: a hull at the range edge blips once");}
    {   Frame espOff=f;espOff.vehicles.clear();
        Expect(groups(Radar::VehicleBlipPositions(espOff,{false,true}))==std::vector<std::uint64_t>{0xB0},"RadarBlips: ESP off draws the blips alone");}
    Expect(WantVehicleIndex(false,true,false,true)&&!WantVehicleIndex(false,true,false,false)&&!WantVehicleIndex(false,false,true,true)&&WantVehicleIndex(true,false,true,false)&&WantVehicleIndex(true,true,false,false),
        "VehicleWants: index with ESP off only for radar vehicles");
    Expect(VehiclePartRange(false,true,300)==0&&VehiclePartRange(true,true,300)==30000&&VehiclePartRange(true,false,300)==0,"VehicleWants: ESP off reads no parts");
    std::cout<<"PASS: radar draws near views and far blips under the vehicle filters; vehicle wants\n";
}
// Seat labels (design 2026-12-12): operated guns, the hands field (read only
// for players seated last capture, in the batch), placed weapons, the APC.
inline void CaptureSeatLabelChecks(){
    // The label rule.
    Expect(ChooseSeatLabel(true,true,0,false)==SeatLabel::Gun,"rule: a gunner shows the gun");
    Expect(ChooseSeatLabel(true,false,-1,false)==SeatLabel::Gun,"rule: an operator not seated on an indexed part shows the gun");
    Expect(ChooseSeatLabel(false,true,0,false)==SeatLabel::None,"rule: a driver shows nothing");
    Expect(ChooseSeatLabel(false,true,1,false)==SeatLabel::Held,"rule: a passenger keeps the held item");
    Expect(ChooseSeatLabel(false,true,-1,false)==SeatLabel::Held,"rule: unread hands keep the held item");
    Expect(ChooseSeatLabel(false,true,7,false)==SeatLabel::Held,"rule: an unknown hands value keeps the held item");
    Expect(ChooseSeatLabel(false,true,1,true)==SeatLabel::None,"rule: APC riders show nothing");
    Expect(ChooseSeatLabel(false,false,0,false)==SeatLabel::Held,"rule: on foot keeps the held item");
    // Garrett 2026-12-13: an operator whose gun the vehicle (or placed weapon)
    // label already names on screen gets no label of their own.
    Expect(ChooseSeatLabel(true,true,0,false,true)==SeatLabel::None,"rule: a gun named on screen by its vehicle label shows nothing");
    Expect(ChooseSeatLabel(true,false,-1,false,true)==SeatLabel::None,"rule: a placed weapon named on screen shows nothing for its operator");
    Expect(ChooseSeatLabel(false,true,1,false,true)==SeatLabel::Held,"rule: a passenger keeps the held item whatever the vehicle label");
    // Seat counts for the 15 s log: unread hands are their own bucket.
    {   auto make=[](bool operating,std::uint64_t seat,int hands,bool apc){Player p;p.seatedIn=seat;p.hands=hands;p.inApc=apc;
            if(operating)p.operating=std::make_shared<const VehicleModel>();return p;};
        const std::vector<Player> players{make(true,1,0,false),make(false,1,0,false),make(false,1,1,false),make(false,1,-1,false),make(false,2,1,true),make(false,0,1,false)};
        const auto c=CountSeats(players);
        Expect(c.operating==1&&c.driving==1&&c.riding==1&&c.unread==1&&c.apc==1,"seat counts: unread hands are not riders");
        // Per vehicle, for the live check of the hands field (2026-12-13).
        const auto byVehicle=SeatsByVehicle(players);
        Expect(byVehicle.size()==2&&byVehicle.at(1)=="gun 0 1 ?"&&byVehicle.at(2)=="1","seats by vehicle: gun, hands, unread");}
    // Gun lines on a vehicle reach past its body (Garrett 2026-12-13: a
    // Little Bird minigun's line was hard to see in the air).
    Expect(Near(ExtendGunLine({0,0,0},{50,0,0},MinGunLine),{MinGunLine,0,0}),"gun line: a short line is extended along its direction");
    Expect(Near(ExtendGunLine({0,0,0},{0,900,0},MinGunLine),{0,900,0}),"gun line: a long line is kept");
    Expect(Near(ExtendGunLine({5,5,5},{5,5,5},MinGunLine),{5,5,5}),"gun line: a zero-length line stays");
    // Placed weapons without a muzzle joint (survey 2026-12-13): the line runs
    // along the barrel, from the barrel joint (C-RAM) or the tube's bipod
    // clamp (mortar; the Stingray shares its skeleton), not to the farthest
    // joint (the C-RAM's base, the mortar's sight).
    {   const auto cram=BuildVehicleModel("SK_Phalanx_CIWS",{"root_J","turretYaw_J","turretPitch_J","turretBarrel_J"},{{0,0,0},{0,0,151},{5,0,298},{27,0,295}},VehiclePart::Gun);
        Expect(cram.pivot==2&&cram.muzzle==3&&cram.throughLine,"gun line: C-RAM from its pitch joint through the barrel joint");
        const std::vector<std::string> mortarBones{"root_J","mortarYawDummy_J","_120mm_J","ring_1_J","ring_2_J","ring_3_J","mortar_J","eyePiece_J","bubbleF_J","eyePieceTurn_J","bubbleL_J","bipod_J","lowerBipod_J","chainMid_J","mortarPitchDummy_J"};
        const std::vector<Vector> mortarRef{{0,0,0},{0,0,24},{39,0,-31},{39,0,-55},{39,0,-52},{39,0,-49},{0,0,24},{66,-23,134},{61,-26,138},{67,-26,142},{66,-32,138},{66,0,134},{79,0,118},{96,0,25},{0,0,24}};
        const auto mortar=BuildVehicleModel("SK_Deployable_Mortar",mortarBones,mortarRef,VehiclePart::Gun);
        Expect(mortar.pivot==14&&mortar.muzzle==11&&mortar.throughLine,"gun line: mortar from its base through the bipod clamp, not the sight");
        const auto browning=BuildVehicleModel("SK_Browning_Mounted",{"root_J","vehicleWeapon_Pitch_J","Barrel","muzzleFlash"},{{0,0,0},{0,-9,50},{0,33,50},{0,95,50}},VehiclePart::Gun);
        Expect(browning.muzzle==3&&!browning.throughLine,"gun line: a gun with a muzzle joint keeps pivot to muzzle");
        // The clamp sits ~20 cm in front of the tube: the tube points
        // MortarTubeLift above base->clamp (fitted 2026-12-13 from the game's
        // 290 m and 684 m range readings at base->clamp 64.2 and 33.4 deg).
        Expect(std::abs(mortar.tubeLift-MortarTubeLift)<1e-9&&std::abs(MortarTubeLift-8.8)<1e-9,"gun line: the mortar's tube lies 8.8 deg above its clamp line");
        {   constexpr double Pi=3.14159265358979323846;const double clampDeg=33.4,r=std::hypot(110.,66.);
            const Vector base{0,0,24},clamp=base+Vector{r*std::cos(clampDeg*Pi/180),0,r*std::sin(clampDeg*Pi/180)};
            const auto [a,b]=GunLineEnds(mortar,base,clamp,MinGunLine);
            const Vector d=b-a;const double up=std::asin(d.z/d.Length())*180/Pi;
            Expect(std::abs(up-(clampDeg+8.8))<1e-6&&std::abs(d.Length()-MinGunLine)<1e-6&&d.x>0,"gun line: the mortar's line points 8.8 deg above its clamp line");
            Expect(std::abs((a-base).Length()-r)<1e-6&&std::abs(std::asin((a-base).z/r)*180/Pi-(clampDeg+8.8))<1e-6,"gun line: the mortar's line starts on the tube at the clamp's distance");}
        Expect(cram.tubeLift==0,"gun line: only the bipod clamp lifts");
        // Aim by a joint's own axis (survey 2026-12-13, guns aimed up): the
        // C-RAM's pitch joint +X is the barrel (60 deg up while the joints'
        // line read 51; its barrel joint turns with it); the Talon SAM's
        // launcher joint +X is its tube.
        Expect(cram.aimBone==3&&Near(cram.aimAxis,{1,0,0}),"gun line: C-RAM aims by its barrel joint's +X");
        const auto talon=BuildVehicleModel("SK_Mistral_Anti_Aircraft",{"root_J","base_J","missileLauncher_J"},{{0,0,-45},{0,0,28},{-24,0,155}},VehiclePart::Gun);
        Expect(talon.aimBone==2&&Near(talon.aimAxis,{1,0,0})&&talon.muzzle==2&&talon.throughLine,"gun line: Talon SAM aims along its launcher joint's +X from that joint");
        Expect(mortar.aimBone<0&&browning.aimBone<0,"gun line: mortar and Browning keep their joint-to-joint lines");
        {   Transform bone;bone.rotation={0,-std::sin(0.5),0,std::cos(0.5)}; // 57.3 deg pitch up about +Y
            Transform world;world.translation={100,0,0};
            const Vector d=AimDirection(world,bone,{1,0,0});
            Expect(std::abs(d.Length()-1)<1e-9&&std::abs(d.z-std::sin(1.0))<1e-6&&std::abs(d.x-std::cos(1.0))<1e-6,"gun line: a joint axis turned into the world");
            const auto [e,f]=GunLineEndsAimed({5,5,5},d,MinGunLine);
            Expect(Near(e,{5,5,5})&&std::abs((f-e).Length()-MinGunLine)<1e-6&&(f-e).z>0,"gun line: an aimed line runs from its start along the axis");}
        const auto [c,d]=GunLineEnds(browning,{0,0,0},{50,0,0},MinGunLine);
        Expect(Near(c,{0,0,0})&&Near(d,{50,0,0}),"gun line: pivot to muzzle lines are drawn as read");}
    // A placed weapon's label anchor: its pivot when read, else the mesh origin.
    {   VehicleView v;v.world.translation={10,20,30};
        v.model=std::make_shared<const VehicleModel>(BuildVehicleModel("SK_STN_05",{"a","muzzle"},{{0,0,0},{50,0,0}},VehiclePart::Gun));
        Expect(Near(PlacedLabelAnchor(v),{10,20,30}),"placed label: mesh origin when the pivot is unread");
        v.points={{1,2,3},{4,5,6}};v.pointValid={true,false};
        Expect(Near(PlacedLabelAnchor(v),{1,2,3}),"placed label: the pivot when read, even without a muzzle point");}

    constexpr std::uint64_t base=0x10000000;
    OptimizationTests::MotionRig rig(3,base);
    const Vector local=rig.seed.local.position;
    const auto& ps=rig.seed.players;
    VehicleIndex index;index.world=rig.seed.world;
    auto part=[&](std::uint64_t actor,std::uint64_t group,VehiclePart kind,const char* asset,double dx){
        VehicleEntry e;e.actor=actor;e.root=e.mesh=actor+0x100000;e.group=group;e.part=kind;
        e.model=std::make_shared<const VehicleModel>(BuildVehicleModel(asset,{"a","muzzle"},{{0,0,0},{50,0,0}},kind));
        e.worldOffset=int(Offsets::ProjectileWorldTransform);e.position={local.x+dx,local.y,local.z};e.positioned=true;
        Transform world;world.translation=e.position;rig.memory.Put(e.mesh+Offsets::ProjectileWorldTransform,world);
        rig.memory.Put(e.mesh+Offsets::CurrentReadComponentTransforms,std::int32_t(0));
        index.groupOf[e.actor]=group;index.groupOf[e.mesh]=group;
        return e;};
    const std::uint64_t humvee=0x81000000,m249=0x85000000,mortar=0x86000000,cram=0x87000000;
    index.entries={part(humvee,humvee,VehiclePart::Hull,"SK_Humvee",1000),part(m249,humvee,VehiclePart::Gun,"SK_M249_Mounted",1000),
        part(mortar,mortar,VehiclePart::Gun,"SK_Deployable_Mortar",150),part(cram,cram,VehiclePart::Gun,"SK_Phalanx_CIWS",700)};
    // Placed weapons sit next to their operator (the C-RAM by player 2).
    auto place=[&](VehicleEntry& e,Vector at){e.position=at;Transform world;world.translation=at;rig.memory.Put(e.mesh+Offsets::ProjectileWorldTransform,world);};
    place(index.entries[3],{ps[2].position.x+100,ps[2].position.y,ps[2].position.z});
    index.entries[0].label=std::make_shared<const std::string>("Humvee (M249)");
    index.entries[2].label=std::make_shared<const std::string>("L81 Mortar");
    index.entries[3].label=std::make_shared<const std::string>("C-RAM");
    // Player 0 drives (hands 0), player 1 mans the M249, player 2 the C-RAM;
    // the local player mans the mortar. Teams: local 1, player 2 is an enemy.
    index.operators={{ps[1].pawn,index.entries[1].model},{rig.seed.local.pawn,index.entries[2].model},{ps[2].pawn,index.entries[3].model}};
    index.gunGroupOf={{ps[1].pawn,humvee},{rig.seed.local.pawn,mortar},{ps[2].pawn,cram}};
    index.entries[1].operatorPawn=ps[1].pawn;index.entries[2].operatorPawn=rig.seed.local.pawn;index.entries[3].operatorPawn=ps[2].pawn; // as Refresh reads them
    rig.seed.local.factionId=1;rig.seed.players[0].factionId=1;rig.seed.players[1].factionId=1;rig.seed.players[2].factionId=2;
    rig.memory.Put(ps[0].motion->root+Offsets::SceneAttachParent,index.entries[0].mesh);
    rig.memory.Put(ps[1].motion->root+Offsets::SceneAttachParent,index.entries[0].mesh);
    rig.memory.Put(ps[2].motion->root+Offsets::SceneAttachParent,std::uint64_t(0)); // on an unindexed base
    rig.memory.Put(rig.seed.local.motion->root+Offsets::SceneAttachParent,std::uint64_t(0));
    rig.memory.Put(ps[0].pawn+Offsets::PawnHandsOnControls,std::uint32_t(0));
    rig.memory.Put(ps[1].pawn+Offsets::PawnHandsOnControls,std::uint32_t(0));
    auto find=[](const Frame& f,std::uint64_t pawn){for(const auto& p:f.players)if(p.pawn==pawn)return &p;return (const Player*)nullptr;};
    auto view=[](const Frame& f,std::uint64_t actor){for(const auto& v:f.vehicles)if(v.actor==actor)return &v;return (const VehicleView*)nullptr;};
    auto capture=[&](const VehicleIndex* vi,double range){
        rig.memory.batches.clear();
        auto f=rig.reader.Capture(rig.seed,OptimizationTests::CompatibilityPolicy(true),nullptr,AllProjectileKinds,vi,range);
        Expect(rig.memory.batches.size()==1&&rig.memory.strayReads==0,"SeatLabels: read outside the one batch");
        Expect(f.valid,"SeatLabels: frame invalid");
        return f;};
    const auto first=capture(&index,100000);
    Expect(find(first,ps[0].pawn)->seatedIn==humvee&&find(first,ps[0].pawn)->hands==-1,"SeatLabels: hands not read on the first seated capture");
    Expect(!rig.Queued(ps[0].pawn+Offsets::PawnHandsOnControls),"SeatLabels: hands not queued before the player was seen seated");
    Expect(find(first,ps[1].pawn)->operating&&find(first,ps[1].pawn)->operating->gunLabel=="M249","SeatLabels: gunner operates the M249");
    // Gun lines draw only while manned (Garrett 2026-12-13); the operator's
    // gun group lets the draw tell whether its vehicle label names the gun.
    Expect(find(first,ps[1].pawn)->operatingGroup==humvee&&find(first,ps[2].pawn)->operatingGroup==cram&&first.local.operatingGroup==mortar,"SeatLabels: operators carry their gun's group");
    Expect(find(first,ps[0].pawn)->operatingGroup==0,"SeatLabels: the driver has no gun group");
    Expect(view(first,m249)&&view(first,m249)->manned&&view(first,cram)->manned&&view(first,mortar)->manned,"SeatLabels: operated guns are manned");
    Expect(view(first,humvee)&&!view(first,humvee)->manned,"SeatLabels: a hull is never manned"); 
    Expect(!find(first,ps[0].pawn)->operating,"SeatLabels: the driver operates nothing");
    Expect(find(first,ps[2].pawn)->operating&&find(first,ps[2].pawn)->seatedIn==0,"SeatLabels: placed-weapon operator, not seated on an indexed part");
    Expect(first.local.operating&&first.local.operating->gunLabel=="L81 Mortar","SeatLabels: local operates the mortar");
    Expect(view(first,humvee)&&view(first,humvee)->occupied&&view(first,humvee)->label&&*view(first,humvee)->label=="Humvee (M249)","SeatLabels: hull label in the view");
    Expect(view(first,mortar)&&view(first,mortar)->localInside,"SeatLabels: the local player's placed weapon is theirs");
    Expect(view(first,cram)&&view(first,cram)->occupied&&view(first,cram)->occupants==Relation::Enemy,"SeatLabels: a manned placed weapon is occupied, with its operator's team");
    Expect(!find(first,ps[0].pawn)->inApc,"SeatLabels: not in the APC");
    const auto second=capture(&index,100000);
    Expect(rig.Queued(ps[0].pawn+Offsets::PawnHandsOnControls)&&find(second,ps[0].pawn)->hands==0,"SeatLabels: hands read once seated");
    Expect(!rig.Queued(ps[2].pawn+Offsets::PawnHandsOnControls),"SeatLabels: hands not queued for players not seated");
    // A stale owner (review 2026-12-12): the gun counts only when its operator
    // is seated in the gun's vehicle, or stands by a placed weapon.
    {   rig.memory.Put(ps[1].motion->root+Offsets::SceneAttachParent,std::uint64_t(0));
        const auto f=capture(&index,100000);
        Expect(!find(f,ps[1].pawn)->operating,"SeatLabels: an owner off the vehicle is not its gunner");
        Expect(view(f,m249)&&!view(f,m249)->manned,"SeatLabels: a gun whose owner left is not manned");
        rig.memory.Put(ps[1].motion->root+Offsets::SceneAttachParent,index.entries[0].mesh);}
    // Live 2026-12-13: a C-RAM operator is seated on the gun's own mesh (the
    // log's "C-RAM [0]"), however far its origin is from them.
    {   VehicleIndex seatedOn=index;place(seatedOn.entries[3],{ps[2].position.x+5000,ps[2].position.y,ps[2].position.z});
        rig.memory.Put(ps[2].motion->root+Offsets::SceneAttachParent,seatedOn.entries[3].mesh);
        capture(&seatedOn,100000);const auto f=capture(&seatedOn,100000);
        Expect(find(f,ps[2].pawn)->seatedIn==cram&&find(f,ps[2].pawn)->operating,"SeatLabels: an operator seated on a placed weapon operates it");
        rig.memory.Put(ps[2].motion->root+Offsets::SceneAttachParent,std::uint64_t(0));}
    {   VehicleIndex far=index;place(far.entries[3],{ps[2].position.x+5000,ps[2].position.y,ps[2].position.z});
        const auto f=capture(&far,100000);
        Expect(!find(f,ps[2].pawn)->operating,"SeatLabels: an owner away from a placed weapon is not its operator");
        const auto v=view(f,cram);
        Expect(!v||!v->occupied,"SeatLabels: a placed weapon whose owner walked away is not occupied");
        place(index.entries[3],{ps[2].position.x+100,ps[2].position.y,ps[2].position.z});}
    // Live 2026-12-13: a vehicle whose only occupant is radar-only (a downed
    // enemy nothing draws) flickered: that player is read on every 3rd capture
    // only, and the vehicle counted as empty in between. The last seat read
    // keeps the vehicle occupied, with that player's team.
    {   OptimizationTests::MotionRig tiered(3,base);tiered.reader.radarOnlyTiering=true;
        DrawPolicy radarOnly=OptimizationTests::CompatibilityPolicy(false);radarOnly.healthBars=false;
        VehicleIndex hullOnly;hullOnly.world=tiered.seed.world;
        {   VehicleEntry e=index.entries[0];e.position=tiered.seed.local.position;
            Transform world;world.translation=e.position;tiered.memory.Put(e.mesh+Offsets::ProjectileWorldTransform,world);
            tiered.memory.Put(e.mesh+Offsets::CurrentReadComponentTransforms,std::int32_t(0));
            hullOnly.groupOf[e.actor]=e.group;hullOnly.groupOf[e.mesh]=e.group;hullOnly.entries={e};}
        const auto& tp=tiered.seed.players;
        tiered.seed.local.factionId=1;tiered.seed.players[0].factionId=2;
        tiered.memory.Put(tp[0].motion->root+Offsets::SceneAttachParent,hullOnly.entries[0].mesh);
        for(std::size_t i=1;i<tp.size();++i)tiered.memory.Put(tp[i].motion->root+Offsets::SceneAttachParent,std::uint64_t(0));
        tiered.memory.Put(tiered.seed.local.motion->root+Offsets::SceneAttachParent,std::uint64_t(0));
        bool skipped=false,allOccupied=true,allEnemy=true;
        for(int c=0;c<6;++c){
            const auto f=tiered.reader.Capture(tiered.seed,radarOnly,nullptr,AllProjectileKinds,&hullOnly,100000);
            for(const auto& p:f.unreadPlayers)if(p.pawn==tp[0].pawn)skipped=true;
            const auto v=view(f,humvee);
            allOccupied&=v&&v->occupied;allEnemy&=v&&v->occupants==Relation::Enemy;
        }
        Expect(skipped,"SeatLabels: the radar-only occupant is skipped on some captures (test setup)");
        Expect(allOccupied,"SeatLabels: a vehicle stays occupied while its only occupant is radar-only");
        Expect(allEnemy,"SeatLabels: a radar-only occupant keeps the vehicle's crew team");
        tiered.memory.Put(tp[0].motion->root+Offsets::SceneAttachParent,std::uint64_t(0));
        bool emptied=false;
        for(int c=0;c<3;++c){const auto f=tiered.reader.Capture(tiered.seed,radarOnly,nullptr,AllProjectileKinds,&hullOnly,100000);const auto v=view(f,humvee);emptied|=v&&!v->occupied;}
        Expect(emptied,"SeatLabels: the vehicle empties once the radar-only occupant is read out of it");}
    {   VehicleIndex apc=index;apc.apcGroups.insert(humvee);
        const auto f=capture(&apc,100000);
        Expect(find(f,ps[0].pawn)->inApc,"SeatLabels: riders of the APC group");}
    const auto off=capture(&index,0); // Vehicles off, Current weapon on
    Expect(off.vehicles.empty(),"SeatLabels: no parts read with range 0");
    Expect(find(off,ps[0].pawn)->seatedIn==humvee&&find(off,ps[0].pawn)->hands==0&&find(off,ps[1].pawn)->operating,"SeatLabels: seats, hands and operators with Vehicles off");
    std::cout<<"PASS: seat labels: operators, hands and placed weapons in the single batch\n";
}
}
