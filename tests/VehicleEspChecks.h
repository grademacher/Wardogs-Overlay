#pragma once
// Vehicle ESP (design 2026-12-11): which types are vehicles, each model's
// frame (wheels, hull box, gun line), seat groups and the vehicle index.
#include "../src/core/Vehicles.h"
#include <cmath>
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
    int skeletonReads=0;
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
        const auto m=BuildVehicleModel("SK_TNK_02_Turret",names,ref);
        Expect(m.pivot==2&&m.muzzle==3,"model: tank turret pivots at its pitch joint, ends at the muzzle");
        Expect(m.wheels.empty(),"model: turret has no wheels");
        Expect(m.read==std::vector<int>({2,3}),"model: turret reads pivot and muzzle");
        Expect(Near(m.lo,{0,0,0})&&Near(m.hi,{901,0,70}),"model: turret bounds");}
    {   const std::vector<std::string> names{"root_J","vehicleTurretHousing_Attach","vehicleTurretHousing_Transform","mountHinge_J","vehicleTurretRotation_J","vehicleTurretConversion_J","vehicleRotation_J","vehicleWeapon_Pitch_J","vehicleWeapon_Attach","muzzle_Attach"};
        const auto m=BuildVehicleModel("SK_Browning_Mounted",names,std::vector<Vector>(names.size()));
        Expect(m.pivot==7&&m.muzzle==9,"model: mounted gun pivots at its pitch joint");}
    {   const std::vector<std::string> names{"root_J","body_J","frontRWheelSpin_J","frontLWheelSpin_J","rearLWheelSpin_J","rearRWheelSpin_J","wheelSpinL_01_J"};
        const auto m=BuildVehicleModel("SK_WHL_01",names,std::vector<Vector>(names.size()));
        Expect(m.wheels==std::vector<int>({2,3,4,5,6}),"model: wheel spin joints, both spellings");
        Expect(m.muzzle<0,"model: hull without a muzzle");
        Expect(m.read==std::vector<int>({2,3,4,5,6}),"model: hull reads wheels only");}
    {   const auto m=BuildVehicleModel("SK_Odd",{"a","b","c"},{{0,0,0},{50,0,0},{0,0,10}});
        Expect(m.pivot==0&&m.muzzle==1,"model: no named joints: root to the farthest bone");}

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
        Expect(indexer.Index().entries[0].group==0x1200,"index: a gun without its hull is its own group");
        // A reused address with a new type is dropped and re-classified.
        g.pointers[0x1200+Offsets::UObjectClass]=otherType;
        indexer.Update(1,without,reads);
        Expect(indexer.Index().entries.empty(),"index: a changed type drops the entry");
        // A new world starts over.
        g.pointers[0x1200+Offsets::UObjectClass]=gunType;
        Expect(indexer.Update(2,actors,reads)&&indexer.Index().world==2&&indexer.Index().entries.size()==2,"index: world change rebuilds");}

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
