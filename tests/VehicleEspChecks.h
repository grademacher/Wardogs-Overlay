#pragma once
// Vehicle ESP (design 2026-12-11): which types are vehicles, each model's
// frame (wheels, hull box, gun line), seat groups and the vehicle index.
#include "../src/core/Vehicles.h"
#include <algorithm>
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
    int skeletonReads=0,rawReads=0;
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
        r.array=[](std::uint64_t,Array& out){out={0x9000,4,4};return true;};
        r.u32=[this](std::uint64_t a){auto it=words.find(a);return it==words.end()?0u:it->second;};
        r.raw=[this](std::uint64_t a,void* out,std::size_t n){
            ++rawReads;std::memset(out,0,n);
            for(auto it=pointers.lower_bound(a);it!=pointers.end()&&it->first+8<=a+n;++it)std::memcpy(static_cast<char*>(out)+(it->first-a),&it->second,8);
            return true;};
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
    Expect(!VehicleLooksUnmarked("WDVehicleWeapon"),"unmarked: marked types are not logged");

    Expect(VehicleLabel("SK_TNK_02")=="TNK 02","label: SK_TNK_02");
    Expect(VehicleLabel("SK_M249_Mounted")=="M249 Mounted","label: SK_M249_Mounted");
    Expect(VehicleLabel("Humvee")=="Humvee","label: no prefix");
    Expect(VehicleLabel("")=="Vehicle","label: unnamed");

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
        Expect(index.entries.size()==3,"index: hull and gun indexed, the helicopter-looking type kept as a guess");
        const auto unmarked=indexer.TakeUnmatched();
        Expect(unmarked.size()==1&&unmarked[0]=="BP_Heli_Transport_C","index: unmarked vehicle-looking type reported once");
        const VehicleEntry* hull=nullptr;const VehicleEntry* gun=nullptr;
        for(const auto& e:index.entries)if(!e.guessed)(e.part==VehiclePart::Hull?hull:gun)=&e;
        Expect(std::count_if(index.entries.begin(),index.entries.end(),[](const VehicleEntry& e){return e.guessed&&!e.model;})==1,"index: the guess has no model yet");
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
        Expect(indexer.Index().entries.size()==3,"index: two missed passes keep the hull");
        indexer.Update(1,without,reads);
        Expect(indexer.Index().entries.size()==2,"index: three missed passes drop the hull");
        const VehicleEntry* lone=nullptr;for(const auto& e:indexer.Index().entries)if(e.actor==0x1200)lone=&e;
        Expect(lone&&lone->group==0x1200,"index: a gun without its hull is its own group");
        // A reused address with a new type is dropped and re-classified.
        g.pointers[0x1200+Offsets::UObjectClass]=otherType;
        indexer.Update(1,without,reads);
        Expect(indexer.Index().entries.size()==2&&std::all_of(indexer.Index().entries.begin(),indexer.Index().entries.end(),[](const VehicleEntry& e){return e.guessed;}),"index: a changed type drops the entry, re-classified as its new type");
        // A new world starts over.
        g.pointers[0x1200+Offsets::UObjectClass]=gunType;
        Expect(indexer.Update(2,actors,reads)&&indexer.Index().world==2&&indexer.Index().entries.size()==3,"index: world change rebuilds");}

    // Types not surveyed (the APC): a vehicle-looking name with a vehicle-sized
    // model is drawn as a hull, with its team; a small one is dropped for good.
    {   FakeGame g;g.names={{0x7001,"B_APC_01_C"},{0x7002,"BP_Vehicle_Mirror_C"},{0x5001,"SK_APC_01"},{0x5002,"SK_Mirror"},{0xFC,"WDFactionComponent"}};
        g.bones={{0x5001,{"root_J","wheelSpinR_01_J","hull_J","a","b","c","d","e","f","g","h","i","j","k","l","m","n","o","p","q","r","s","t","u","v","w","x","y"}},
                 {0x5002,{"root_J","mirror_J"}}}; // reference x = 10 cm per bone: the APC is 270 cm long, the mirror 10 cm
        g.Actor(0x10000,0x7001,0x2100,0x2100,Offsets::VehicleHullMesh,0x5001);
        g.pointers[0x10000+0x900]=0xC0000;g.pointers[0xC0000+Offsets::UObjectClass]=0xFC;g.words[0xC0000+Offsets::FactionTag]=0x23873;
        g.Actor(0x20000,0x7002,0x2200,0x2200,Offsets::VehicleHullMesh,0x5002);
        g.Actor(0x30000,0x7002,0x2300,0x2300,Offsets::VehicleHullMesh,0x5002);
        VehicleIndexer indexer;auto reads=g.Reads();
        indexer.Update(1,{0x10000,0x20000},reads);
        const auto& e=indexer.Index().entries;
        Expect(e.size()==1&&e[0].actor==0x10000&&e[0].guessed&&e[0].part==VehiclePart::Hull&&e[0].model,"guess: APC drawn as a hull, the mirror dropped");
        Expect(e[0].factionId==0x23873&&e[0].model->wheels.size()==1,"guess: APC team and wheels read");
        const auto accepted=indexer.TakeAccepted();const auto rejected=indexer.TakeRejected();
        Expect(accepted.size()==1&&accepted[0].first=="B_APC_01_C"&&rejected.size()==1&&rejected[0]=="BP_Vehicle_Mirror_C","guess: accepted and rejected reported");
        indexer.Update(1,{0x10000,0x20000,0x30000},reads);
        Expect(indexer.Index().entries.size()==1&&indexer.TakeAccepted().empty()&&indexer.TakeRejected().empty(),"guess: a rejected type stays out, reported once");}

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
        // No component: given up after a few passes.
        FakeGame bare;bare.names={{0x7002,"WDWheeledVehiclePawn"},{0x5001,"SK_WHL_01"}};bare.bones=g.bones;
        bare.Actor(0x20000,0x7002,0x2200,0x2200,Offsets::VehicleHullMesh,0x5001);
        VehicleIndexer none;auto bareReads=bare.Reads();
        for(int i=0;i<20;++i)none.Update(1,{0x20000},bareReads);
        Expect(bare.rawReads==VehicleIndexer::FactionTries&&!none.Index().entries[0].factionId,"team: no component, a bounded number of searches");}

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
}
