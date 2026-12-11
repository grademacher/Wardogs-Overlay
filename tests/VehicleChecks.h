#pragma once
// Vehicle survey analysis: vehicle-looking names, bone motion while driving,
// and seat fields from get-in/get-out captures.
#include "../src/core/VehicleSurvey.h"
#include <cmath>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace OptimizationTests::VehicleTests {
using namespace Wardogs;
inline void Expect(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}

inline Quaternion AboutZ(double degrees){
    const double h=degrees*3.14159265358979323846/360.;
    return {0,0,std::sin(h),std::cos(h)};
}
inline std::vector<std::uint8_t> Slab(std::uint64_t at18,std::uint64_t at20,std::uint64_t at28){
    std::vector<std::uint8_t> s(0x40,0);
    std::memcpy(s.data()+0x18,&at18,8);std::memcpy(s.data()+0x20,&at20,8);std::memcpy(s.data()+0x28,&at28,8);
    return s;
}

inline void VehicleSurveyChecks(){
    Expect(LooksLikeVehicle("BP_Vehicle_Jeep_C"),"vehicle name: BP_Vehicle_Jeep_C");
    Expect(LooksLikeVehicle("BP_BTR82_C"),"vehicle name: BP_BTR82_C");
    Expect(!LooksLikeVehicle("B_FragGrenade_C"),"vehicle name: grenade is not a vehicle");
    Expect(!LooksLikeVehicle("BP_PlayerCharacter_C"),"vehicle name: player character is not a vehicle");
    Expect(!LooksLikeVehicle("B_Claymore_C"),"vehicle name: claymore is not a vehicle");

    const Quaternion identity{};
    Expect(std::abs(QuatAngleDeg(identity,identity))<1e-9,"quat angle: identity");
    Expect(std::abs(QuatAngleDeg(identity,AboutZ(90))-90)<1e-6,"quat angle: 90 about z");
    const auto q=AboutZ(40);const Quaternion negated{-q.x,-q.y,-q.z,-q.w};
    Expect(std::abs(QuatAngleDeg(q,negated))<1e-6,"quat angle: q and -q are the same rotation");

    std::vector<Transform> first(3),spun(3),moved(3),smaller(3);
    for(int i=0;i<3;++i){first[i].translation={double(i)*100,0,0};}
    spun=first;spun[1].rotation=AboutZ(30); // a wheel turning in place
    std::vector<BoneMotion> max;
    AccumulateBoneMotion(first,spun,max);
    Expect(max.size()==3,"bone motion: sized to the pose");
    Expect(max[1].moveCm==0,"bone motion: a spinning wheel does not move");
    Expect(std::abs(max[1].turnDeg-30)<1e-6,"bone motion: a spinning wheel turns 30 degrees");
    Expect(max[0].turnDeg==0&&max[0].moveCm==0,"bone motion: a still bone stays zero");
    moved=first;moved[2].translation=moved[2].translation+Vector{0,0,12};
    AccumulateBoneMotion(first,moved,max);
    Expect(std::abs(max[2].moveCm-12)<1e-9,"bone motion: 12 cm move");
    Expect(std::abs(max[1].turnDeg-30)<1e-6,"bone motion: earlier max kept");
    smaller=first;smaller[2].translation=smaller[2].translation+Vector{0,0,3};
    AccumulateBoneMotion(first,smaller,max);
    Expect(std::abs(max[2].moveCm-12)<1e-9,"bone motion: a smaller move keeps the max");
    AccumulateBoneMotion(first,std::vector<Transform>(2),max);
    Expect(max.size()==3&&std::abs(max[2].moveCm-12)<1e-9,"bone motion: mismatched pose ignored");

    const std::uint64_t target=0xABC000;
    std::vector<SeatSample> samples{
        {true,Slab(target,1,0x1111)},{false,Slab(0,0,0x2222)},
        {true,Slab(target,1,0x3333)},{false,Slab(0,0,0x4444)}};
    const auto fields=SeatFields(samples,target);
    Expect(fields.size()==2,"seat fields: exactly the pointer and the flag");
    Expect(fields[0].offset==0x18&&fields[0].pointsAtTarget&&fields[0].seatedValue==target&&fields[0].standingValue==0,"seat fields: pointer to the vehicle first");
    Expect(fields[1].offset==0x20&&!fields[1].pointsAtTarget&&fields[1].seatedValue==1&&fields[1].standingValue==0,"seat fields: flag flips with the seat");
    Expect(SeatFields({{true,Slab(target,1,0)},{false,Slab(0,0,0)},{false,Slab(0,0,0)}},target).empty(),"seat fields: one seated sample is not enough");
    // A bone hidden by zero scale is still a usable bone (vehicle damage
    // parts); a broken rotation is not, and is skipped, not fatal.
    Transform hidden{};hidden.scale={0,0,0};
    Expect(BoneUsable(hidden),"bone usable: zero scale is a hidden bone, not a bad read");
    Transform broken{};broken.rotation={0,0,0,0};
    Expect(!BoneUsable(broken),"bone usable: zero rotation is a bad read");
    std::vector<Transform> base2(2),bad2(2);bad2[0].rotation={0,0,0,0};bad2[1].translation={0,0,7};
    std::vector<BoneMotion> max2;
    AccumulateBoneMotion(base2,bad2,max2);
    Expect(max2[0].moveCm==0&&max2[0].turnDeg==0,"bone motion: an unusable bone is skipped");
    Expect(std::abs(max2[1].moveCm-7)<1e-9,"bone motion: the other bones still count");

    // Seat capture target: the possessed vehicle when known, else the
    // nearest vehicle-sized candidate the player doesn't own (not the held
    // weapon at 0 m).
    const std::vector<SeatCandidate> nearby{{0x100,0,true,false},{0x200,40,false,false},{0x300,250,false,true},{0x400,900,false,true}};
    Expect(ChooseSeatVehicle(0x400,nearby)==0x400,"seat target: the possessed vehicle wins");
    Expect(ChooseSeatVehicle(0x999,nearby)==0x300,"seat target: nearest vehicle-sized, not the owned weapon or a small prop");
    Expect(ChooseSeatVehicle(0,{{0x100,0,true,true}})==0,"seat target: nothing when only owned items are near");
    std::cout<<"PASS: vehicle survey checks\n";
}
}
