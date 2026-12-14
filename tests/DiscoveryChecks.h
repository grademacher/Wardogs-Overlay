#pragma once
#include "OptimizationChecks.h"
#include "fixtures/SkeletonTables.h"
#include <cstring>

// Discovery (Reader::Capture) and pure-logic checks over mock memory.
// Addresses are fake but layout-faithful to Offsets.h build 516586: every
// field the discovery reader touches is placed where it reads it.
namespace OptimizationTests {
using namespace Wardogs;

// Discovery tests capture everyone: no team filtering, dead and downed included.
inline DrawPolicy TestPolicy(bool bones){DrawPolicy p;p.bones=bones;p.boneDistance=1000;p.teamCheck=false;p.showDowned=true;p.healthBars=true;return p;}
// ResolveLife: replicated vitality tags beat bleedout substates; bleedout is
// a fallback only, and zero health never proves death on its own.
inline void LifeChecks() {
    auto run=[](int kind,int bleedout,bool hasHealth,float current){
        Player p;p.lifeKind=kind;ResolveLife(p,hasHealth,current,bleedout);return p;
    };
    Check(!run(0,-1,false,0).dead&&!run(0,-1,false,0).downed,"alive tag should mean active");
    Check(!run(1,-1,false,0).dead&&run(1,-1,false,0).downed,"critical tag should mean downed");
    Check(run(2,-1,false,0).dead&&!run(2,-1,false,0).downed,"dead tag should mean dead");
    {Player p;p.lifeKind=2;p.health=55;ResolveLife(p,false,0,-1);Check(p.dead&&p.health==0,"death must zero reported health");}
    Check(!run(0,2,false,0).dead&&!run(0,2,false,0).downed,"bleedout must not override a recognized alive tag");
    Check(!run(1,2,false,0).dead&&run(1,2,false,0).downed,"bleedout must not override a recognized critical tag");
    Check(run(-1,2,false,0).dead,"giving-up bleedout without a tag should mean dead");
    Check(!run(-1,1,false,0).dead&&run(-1,1,false,0).downed,"holding-on bleedout without a tag should mean downed");
    Check(!run(-1,0,true,50).dead&&!run(-1,0,true,50).downed,"bleeding-out with positive health should stay active");
    Check(!run(-1,-1,true,80).dead&&!run(-1,-1,true,80).downed,"positive health without any tag should stay active (fresh player)");
    {Player p;p.lifeKind=-1;p.dead=true;ResolveLife(p,false,0,0);Check(p.dead,"bleeding-out without health must not clear a confirmed death");}
    {Player p;p.lifeKind=-1;ResolveLife(p,false,0,0);Check(!p.dead&&!p.downed,"bleeding-out alone must not change state");}
    // Sticky states: a missing byte must never re-resolve from health alone
    // (the downed-ESP flicker). Genuine transitions flip the byte positively.
    {Player p;p.lifeKind=-1;p.downed=true;ResolveLife(p,true,40,-1);Check(p.downed&&!p.dead,"byte miss must not wake a downed player with positive HP");}
    {Player p;p.lifeKind=-1;p.dead=true;ResolveLife(p,true,100,-1);Check(p.dead,"byte miss must not resurrect a dead player");}
    {Player p;p.lifeKind=-1;p.downed=true;ResolveLife(p,true,40,0);Check(!p.downed&&!p.dead,"positively read bleeding-out byte plus HP means revived");}
    {Player p;p.lifeKind=-1;ResolveLife(p,true,100,1);Check(p.downed,"holding-on byte wins over positive HP");}
    std::cout<<"PASS: ResolveLife tag precedence, bleedout fallback, health interactions and sticky-state hardening\n";
}

inline void RelationChecks() {
    Player a,b;
    Check(TeamRelation(a,b)==Relation::Unknown,"empty players should be unknown");
    {Player z,z2;Check(TeamRelation(z,z2)==Relation::Unknown,"zero squad must not match as friendly");}
    a.squad={7,7,0,0};b.squad={7,7,0,0};a.team=0;b.team=1;
    Check(TeamRelation(a,b)==Relation::Friendly,"matching squad should win over different teams");
    b.squad={9,9,0,0};
    Check(TeamRelation(a,b)==Relation::Enemy,"different squad and team should be enemy");
    a.squad={};b.squad={};a.team=-1;b.team=-1;a.factionData=0x1000;b.factionData=0x1000;
    Check(TeamRelation(a,b)==Relation::Friendly,"matching faction data should be friendly");
    a.factionData=0;b.factionData=0;a.factionId=5;b.factionId=5;
    Check(TeamRelation(a,b)==Relation::Friendly,"matching faction id should be friendly");
    b.factionId=6;Check(TeamRelation(a,b)==Relation::Enemy,"different faction id should be enemy");
    a.factionId=0;b.factionId=0;a.faction="Lonestar";b.faction="Lonestar";
    Check(TeamRelation(a,b)==Relation::Friendly,"matching faction name should be friendly");
    b.faction="Valkyra";Check(TeamRelation(a,b)==Relation::Enemy,"different faction name should be enemy");
    a.faction="";b.faction="";a.team=2;b.team=2;
    Check(TeamRelation(a,b)==Relation::Friendly,"matching team should be friendly");
    b.team=3;Check(TeamRelation(a,b)==Relation::Enemy,"different team should be enemy");
    b.team=-1;Check(TeamRelation(a,b)==Relation::Unknown,"one unknown team should stay unknown");
    std::cout<<"PASS: TeamRelation squad/faction/team precedence\n";
}

inline void Utf8Checks() {
    Check(Utf8({u'A',u'B',0})=="AB","basic UTF-16 conversion failed");
    Check(Utf8({0xD83D,0xDE00,0})=="\xF0\x9F\x98\x80","surrogate pair not combined");
    Check(Utf8({0xD83D,0}).empty(),"lone high surrogate accepted");
    Check(Utf8({0xD83D,u'A',0}).empty(),"high surrogate followed by non-surrogate accepted");
    Check(Utf8({0xDE00,0}).empty(),"lone low surrogate accepted");
    Check(Utf8({u'A',1,u'B',0})=="AB","control characters not filtered");
    std::cout<<"PASS: Utf8 surrogate pairs, invalid surrogates and control characters\n";
}

// Can HeldItemText be called with a label of type T (forwarded as is)?
template<class T> concept TextFromLabel=requires(T&& label){HeldItemText(std::forward<T>(label),WeaponKind::Other,false);};

inline void WeaponChecks() {
    // Every held item probed live on 2026-12-12 (firing range, one probe per
    // item): full tag as the game reports it -> label and kind.
    using K=WeaponKind;
    struct Row{std::string_view tag,label;WeaponKind kind;};
    const Row expected[]{
        {"Id.Item.WEPN_033","Bushmaster",K::Assault},{"Id.Item.A91","A-91",K::Assault},{"Id.Item.KH2002","KH-2002",K::Assault},
        {"Id.Item.AK74M","AK-74",K::Assault},{"Id.Item.TAR21","T-21",K::Assault},{"Id.Item.WEPN_029","Galil",K::Assault},
        {"Id.Item.M4","M4",K::Assault},{"Id.Item.WEPN_037","TCX-SPR",K::Assault},{"Id.Item.WEPN_030","FAL",K::Assault},
        {"Id.Item.WEPN_031","PP-19 Bizon",K::SMG},{"Id.Item.SMG_03","PP-19 Vityaz",K::SMG},{"Id.Item.MP9","AMP-9",K::SMG},
        {"Id.Item.WEPN_028","MP5",K::SMG},{"Id.Item.Vector","Super-45",K::SMG},
        {"Id.Item.M249","M249",K::LMG},{"Id.Item.LMG_02","PKM",K::LMG},{"Id.Item.WEPN_036","EVO-3",K::LMG},
        {"Id.Item.SKS","SKS",K::Marksman},{"Id.Item.SVDM","SVD",K::Marksman},{"Id.Item.RFB","BMR-308",K::Marksman},
        {"Id.Item.WEPN_034","M14",K::Marksman},
        {"Id.Item.WEPN_035","Scout TD",K::Sniper},{"Id.Item.Mosin","Mosin",K::Sniper},{"Id.Item.SV98","SV-98",K::Sniper},
        {"Id.Item.MK22","MK22",K::Sniper},{"Id.Item.SR_04","AMR 50",K::Sniper},{"Id.Item.CombatBow","Bow",K::Sniper},
        {"Id.Item.MP43","MP43",K::Shotgun},{"Id.Item.M500","M500",K::Shotgun},
        {"Id.Item.Glock17","GGX 17",K::Pistol},{"Id.Item.WEPN_032","GGX 18",K::Pistol},{"Id.Item.Judge","Judge",K::Pistol},
        {"Id.Item.WEPN_026","M1911",K::Pistol},{"Id.Item.WEPN_027","Deagle",K::Pistol},
        {"Id.Item.Launcher_04","Verba",K::Launcher},{"Id.Item.RPG7","RPG-7",K::Launcher},{"Id.Item.MMGL","MGL-40",K::Launcher},
        {"Id.Item.CGM4","MAAWS",K::Launcher},
        {"Id.Item.M67Grenade","Frag",K::Other},{"Id.Item.Molotov","Molotov",K::Other},
        {"ID.Item.SmokeGrenade.White","Smoke",K::Other},{"ID.Item.SmokeGrenade.Black","Smoke",K::Other},
        {"ID.Item.SmokeGrenade.Yellow","Signal nade",K::Other},{"ID.Item.SmokeGrenade.Red","Signal nade",K::Other},
        {"ID.Item.SmokeGrenade.Blue","Signal nade",K::Other},{"ID.Item.SmokeGrenade.Orange","Signal nade",K::Other},
        {"Id.Item.IED.Trigger","IED",K::Other},{"Id.Item.C4Trigger","C4",K::Other},{"ID.Item.ATMine","AT mine",K::Other},
        {"Id.Item.Claymore","Claymore",K::Other},
        {"ID.Item.MedKit.Standard","Health",K::Other},{"Id.Item.Defibrillator.Standard","Health",K::Other},
        {"Id.Item.Resuscitator.Cheap","Health",K::Other},{"Id.Item.Resuscitator.Standard","Health",K::Other},
        {"Id.Item.Bandage","Health",K::Other},{"Id.Item.SuperBandage","Health",K::Other},{"Id.Item.StimPen","Health",K::Other},
        {"ID.Item.BuildTool.Hammer.Small","Hammer",K::Other},{"ID.Item.BuildTool.Hammer.Medium","Hammer",K::Other},
        {"ID.Item.BuildTool.Hammer.Large","Hammer",K::Other},
        {"ID.Item.RepairTool.Wrench.Standard","Repair",K::Other},{"ID.Item.RepairTool.Drill.Light","Repair",K::Other},
        {"ID.Item.RepairTool.Drill.Heavy","Repair",K::Other},
        {"Id.Item.FuelCan","Fuel can",K::Other},{"Id.Item.Crowbar","Halligan",K::Other},
        {"ID.Item.Binoculars","Recon",K::Other},{"ID.Item.Monocular","Recon",K::Other},{"ID.Item.RangeFinder","Recon",K::Other},
        {"Id.Item.Fists","Fists",K::Other}
    };
    for(const auto& row:expected){
        const auto item=DescribeItem(row.tag);
        Check(item.known&&item.label==row.label&&item.kind==row.kind,(std::string("held item misdescribed: ")+std::string(row.tag)).c_str());
    }
    Check(DescribeItem("Id.Item.MedKit.Standard").label=="Health","Id/ID prefix case must not matter");
    Check(DescribeItem("Item.Weapon.M4").label=="M4"&&DescribeItem("Item.Weapon.M4").known,"legacy prefix dropped");
    Check(DescribeItem("ID.Item.RepairTool.Drill.Medium").label=="Repair","unseen family variant not covered");
    Check(DescribeItem("ID.Item.SmokeGrenade.Green").label=="Signal nade","unseen signal color not covered");
    {const auto u=DescribeItem("Id.Item.M4A1");Check(u.label=="M4A1"&&!u.known&&u.kind==K::Other,"prefix must not match");}
    Check(!DescribeItem("Id.Item.MedKitX").known,"family rule must require the dot");
    Check(!DescribeItem("Id.Item.m4").known,"table match stays case-sensitive");
    // A tag outside the item namespace (stale offset after a patch) must not
    // put its text over every enemy: empty label, so the Reader reports it as
    // "name unresolved" and the overlay draws nothing.
    {const auto u=DescribeItem("Gameplay.Other.Thing");Check(u.label.empty()&&!u.known,"foreign tag must not be drawn");}
    Check(DescribeItem("Id.Item.").label.empty()&&!DescribeItem("Id.Item.").known,"bare item prefix");
    Check(DescribeItem("").label.empty()&&!DescribeItem("").known,"empty tag");
    {const auto u=DescribeItem("Id.Item."+std::string(300,'x'));Check(u.label==std::string(128,'x')&&!u.known,"oversize tag not truncated to 128");}
    // Lethal grenade (throw-arc preview): only the frag grenade is lethal.
    Check(IsLethalGrenadeTag("Id.Item.M67Grenade"),"frag grenade must be lethal");
    Check(IsLethalGrenadeTag("ID.Item.M67Grenade"),"frag grenade must be lethal under the ID namespace");
    Check(!IsLethalGrenadeTag("Id.Item.m67grenade"),"lethal tag match must stay case-sensitive");
    Check(!IsLethalGrenadeTag("Id.Item.SmokeGrenade.Red")&&!IsLethalGrenadeTag("Id.Item.ATMine")&&!IsLethalGrenadeTag("Id.Item.MMGL"),"smoke, mine and launcher must not be lethal");
    Check(!IsLethalGrenadeTag("Id.Item.Molotov")&&!IsLethalGrenadeTag("Id.Item.C4Trigger"),"molotov and C4 must not be lethal");
    Check(!IsLethalGrenadeTag("")&&!IsLethalGrenadeTag("Id.Item."),"empty and bare prefix must not be lethal");
    const std::string bushmaster="Bushmaster",health="Health",bow="Bow";
    Check(HeldItemText(bushmaster,K::Assault,true)=="Assault","type mode gun");
    Check(HeldItemText(bushmaster,K::Assault,false)=="Bushmaster","name mode gun");
    Check(HeldItemText(health,K::Other,true)=="Health","type mode item must keep its label");
    Check(HeldItemText(bow,K::Sniper,true)=="Sniper","bow is a sniper");
    // The returned view points into the label: a temporary would dangle, so
    // only lvalue labels may be passed (compile-time check).
    static_assert(TextFromLabel<const std::string&>&&TextFromLabel<std::string&>,"lvalue labels must be accepted");
    static_assert(!TextFromLabel<std::string>&&!TextFromLabel<const char*>,"temporary labels must be rejected");
    std::cout<<"PASS: held item lookup\n";
}

namespace Discovery {
inline constexpr std::uint64_t base=0x10000000,world=0x20000000,gameInstance=0x21000000,
    localPlayersData=0x21100000,localPlayer=0x21200000,controller=0x30000000,cameraManager=0x31000000,
    gameState=0x60000000,playerArrayData=0x60100000,nameBlock=0x62000000,classPtr=0x70000000;
inline constexpr std::uint32_t TagAlive=10,TagCritical=20,TagDead=30,TagWeaponM4=40;

inline void PutRaw(Memory& m,std::uint64_t address,const void* data,size_t size){
    auto& bytes=m.data[address];bytes.resize(size);std::memcpy(bytes.data(),data,size);
}
template<class T> inline void PutAt(Memory& m,std::uint64_t address,const T& value){PutRaw(m,address,&value,sizeof(value));}

// Identity rotation and unit scale; translation is the only varying part.
inline std::array<std::uint8_t,0x60> TransformBytes(Vector translation){
    Transform t{};t.rotation.w=1;t.translation=translation;t.scale={1,1,1};
    std::array<std::uint8_t,0x60> raw{};std::memcpy(raw.data(),&t,sizeof(t));return raw;
}
// First name-pool layout: stride 8, uint16 header at +8, data at +0xC.
// header>>6 is the length; bit0 clear means ANSI. Spaced ids keep entries apart.
inline void PutName(Memory& m,std::uint32_t id,const std::string& text){
    const auto entry=nameBlock+std::uint64_t(id&0xFFFF)*8;
    PutAt(m,entry+8,static_cast<std::uint16_t>(text.size()<<6));
    PutRaw(m,entry+0xC,text.data(),text.size());
}
inline void PutFString(Memory& m,std::uint64_t address,std::uint64_t buffer,const std::u16string& text){
    const Array a{buffer,static_cast<std::int32_t>(text.size()+1),static_cast<std::int32_t>(text.size()+1)};
    PutAt(m,address,a);
    std::vector<char16_t> chars(text.begin(),text.end());chars.push_back(0);
    PutRaw(m,buffer,chars.data(),chars.size()*sizeof(char16_t));
}
struct FakePlayer {
    std::uint64_t pawn,state,root,mesh,pose,factionComp,faction,factionData,squadComp,inventory,held;
};
inline FakePlayer AddPlayer(Memory& m,int index,Vector position){
    const std::uint64_t slot=static_cast<std::uint64_t>(index)*0x10000;
    FakePlayer f{0x40000000+slot,0x50000000+slot,0x41000000+slot,0x42000000+slot,
        0x43000000+static_cast<std::uint64_t>(index)*0x100000,0x47000000+slot,0x48000000+slot,
        0x49000000+slot,0x4A000000+slot,0x4B000000+slot,0x4C000000+slot};
    PutAt(m,f.state+Offsets::PlayerStatePawn,f.pawn);
    PutAt(m,f.pawn+Offsets::UObjectClass,classPtr);
    PutAt(m,f.pawn+Offsets::ActorRootComponent,f.root);
    const auto rootTransform=TransformBytes(position);PutRaw(m,f.root+0x1D0,rootTransform.data(),rootTransform.size());
    PutAt(m,f.pawn+Offsets::PawnPlayerState,f.state);
    PutAt(m,f.pawn+Offsets::MoverMesh,f.mesh);
    PutAt(m,f.pawn+Offsets::PawnVitalityState+Offsets::VitalityStateBleedoutByte,std::uint8_t{0});
    const auto component=TransformBytes(position);PutRaw(m,f.mesh+0x1D0,component.data(),component.size());
    // No skinned asset: discovery falls back to fixed bone indices, which need
    // a component-space pose array of at least 149 entries at mesh+0x630.
    PutAt(m,f.mesh+0x630,Array{f.pose,149,149});
    std::vector<std::uint8_t> transforms(149*0x60);
    for(int i=0;i<149;++i){
        const double z=i==9?90:i==1?5:i%80; // head/pelvis give an 85-unit spine
        const auto bone=TransformBytes(Vector{0,0,z}); // component-space: the component transform adds the world position
        std::memcpy(transforms.data()+i*0x60,bone.data(),0x60);
    }
    PutRaw(m,f.pose,transforms.data(),transforms.size());
    return f;
}
inline void PutLifeTag(Memory& m,const FakePlayer& f,std::uint32_t id){
    PutAt(m,f.state+Offsets::PlayerStateLifeTag,id);
    PutAt(m,f.pawn+Offsets::PawnLifeTag,id);
}
// Post-season faction layout (FactionData==0): the faction component points
// at a faction object that holds the u32 faction tag id directly. Team
// identity is tag-id equality; the team byte and squad component are not
// read on this build (GenericTeamIdVerified / SquadOffsetsVerified false).
inline std::uint32_t FactionTagId(std::uint8_t team){return 0x1000u+team;}
inline void PutFaction(Memory& m,const FakePlayer& f,std::uint8_t team){
    PutAt(m,f.state+Offsets::PlayerStateFactionComponent,f.factionComp);
    PutAt(m,f.factionComp+Offsets::FactionComponentFaction,f.faction);
    PutAt(m,f.faction+Offsets::FactionTag,FactionTagId(team));
}
inline void PutSquad(Memory& m,const FakePlayer& f,std::array<std::uint32_t,4> squad){
    PutAt(m,f.state+Offsets::PlayerStateSquad,f.squadComp);
    PutAt(m,f.squadComp+Offsets::SquadId,squad);
}
}

inline void DiscoveryChecks() {
    using namespace Discovery;
    auto sameVec=[](Vector a,Vector b){return a.x==b.x&&a.y==b.y&&a.z==b.z;};
    Memory mem;
    PutAt(mem,base+Offsets::GWorld,world);
    PutAt(mem,world+Offsets::GameInstance,gameInstance);
    PutAt(mem,gameInstance+Offsets::LocalPlayers,Array{localPlayersData,1,4});
    PutAt(mem,localPlayersData,localPlayer);
    PutAt(mem,localPlayer+Offsets::LocalPlayerController,controller);
    PutAt(mem,world+Offsets::WorldGameState,gameState);
    PutAt(mem,base+Offsets::GNames+Offsets::NamePoolBlocks,nameBlock);
    PutAt(mem,controller+Offsets::CameraManager,cameraManager);
    const Vector cameraPos{1000,2000,300},cameraRot{5,45,0};
    std::array<std::uint8_t,0x60> camera{};
    std::memcpy(camera.data()+0x10,&cameraPos,24);std::memcpy(camera.data()+0x28,&cameraRot,24);
    const float fov=90;std::memcpy(camera.data()+0x40,&fov,4);
    PutRaw(mem,cameraManager+0x1560,camera.data(),camera.size());
    PutName(mem,TagAlive,"State.Player.Vitality.Alive");
    PutName(mem,TagCritical,"State.Player.Vitality.Critical");
    PutName(mem,TagDead,"State.Player.Vitality.Dead");
    PutName(mem,TagWeaponM4,"ID.Item.WEPN_033");

    const Vector p0{1000,2000,300},p1{1100,2100,300},p2{1500,2500,300},p3{2000,3000,300};
    const auto local=AddPlayer(mem,0,p0),one=AddPlayer(mem,1,p1),two=AddPlayer(mem,2,p2),three=AddPlayer(mem,3,p3);
    PutAt(mem,controller+Offsets::ControllerPawnCurrent,local.pawn);
    PutLifeTag(mem,local,TagAlive);PutFaction(mem,local,0);
    // Player 1: teammate of the local player (same faction tag id).
    PutLifeTag(mem,one,TagAlive);PutFaction(mem,one,0);
    PutFString(mem,one.state+Offsets::PlayerPublicName,0x46001000,u"Bravo");
    // Player 2: enemy, critical (downed), holding an M4.
    PutLifeTag(mem,two,TagCritical);PutFaction(mem,two,1);
    PutFString(mem,two.state+Offsets::PlayerPublicName,0x46002000,u"Charlie");
    PutAt(mem,two.pawn+Offsets::PlayerInventory,two.inventory);
    PutAt(mem,two.inventory+Offsets::InventoryHeldItem,two.held);
    PutAt(mem,two.held+Offsets::HeldItemId,TagWeaponM4);
    // Player 3: enemy, dead, name only in the engine private-name field, empty hands.
    PutLifeTag(mem,three,TagDead);PutFaction(mem,three,1);
    PutFString(mem,three.state+Offsets::PlayerName,0x46003000,u"Delta");
    PutAt(mem,three.pawn+Offsets::PlayerInventory,three.inventory);
    PutAt(mem,three.inventory+Offsets::InventoryHeldItem,std::uint64_t{0});
    const std::vector<std::uint64_t> states{local.state,one.state,two.state,three.state};
    PutAt(mem,gameState+Offsets::GameStatePlayerArray,Array{playerArrayData,4,4});
    PutRaw(mem,playerArrayData,states.data(),states.size()*8);

    Reader reader(base,[&](auto a,auto d,auto n){return mem.Read(a,d,n);});
    const auto healthy=reader.Capture(TestPolicy(true),true,true);
    Check(healthy.valid&&healthy.status=="Wardogs connected",(std::string("healthy capture rejected: ")+healthy.status).c_str());
    Check(healthy.slots==4&&healthy.players.size()==3,"roster size wrong or local player not excluded");
    Check(healthy.world==world&&healthy.controller==controller&&healthy.cameraManager==cameraManager&&healthy.cameraOffset==0x1560,
        "capture did not record the seed fields the motion reader needs");
    Check(healthy.local.pawn==local.pawn&&healthy.local.state==local.state&&sameVec(healthy.local.position,p0),"local player mismatch");
    Check(sameVec(healthy.camera.location,cameraPos)&&sameVec(healthy.camera.rotation,cameraRot)&&healthy.camera.fov==90,"camera mismatch");
    auto find=[](const Frame& f,std::uint64_t pawn){
        for(const auto& p:f.players)if(p.pawn==pawn)return &p;return static_cast<const Player*>(nullptr);
    };
    const auto* pp1=find(healthy,one.pawn);const auto* pp2=find(healthy,two.pawn);const auto* pp3=find(healthy,three.pawn);
    Check(pp1&&pp2&&pp3,"a player is missing from a healthy capture");
    Check(pp1->name=="Bravo"&&pp2->name=="Charlie"&&pp3->name=="Delta","public/private name resolution failed");
    Check(sameVec(pp2->position,p2),"player position mismatch");
    Check(pp1->lifeKind==0&&!pp1->dead&&!pp1->downed,"alive tag misresolved");
    Check(pp2->lifeKind==1&&pp2->downed&&!pp2->dead,"critical tag misresolved");
    Check(pp3->lifeKind==2&&pp3->dead&&pp3->health==0,"dead tag misresolved");
    Check(healthy.lifeTags==std::array<std::uint32_t,3>{TagAlive,TagCritical,TagDead},"frame life tags not collected");
    Check(pp2->weapon=="Bushmaster"&&pp2->weaponKind==WeaponKind::Assault&&pp2->weaponStatus==6,"weapon resolution failed");
    Check(pp1->weaponStatus==1,"missing inventory should report status 1");
    Check(pp3->weaponStatus==2,"empty held item should report status 2");
    Check(pp1->hasBones&&pp1->boneValid[0]&&pp2->hasBones,"skeleton assembly failed");
    Check(TeamRelation(healthy.local,*pp1)==Relation::Friendly,"teammate misclassified");
    Check(TeamRelation(healthy.local,*pp2)==Relation::Enemy&&TeamRelation(healthy.local,*pp3)==Relation::Enemy,"enemy team misclassified");

    const auto noBones=reader.Capture(TestPolicy(false),true,true);
    Check(noBones.valid&&noBones.players.size()==3,"capture without bones regressed");
    Check(std::none_of(noBones.players.begin(),noBones.players.end(),[](const Player& p){return p.hasBones;}),"bones present when disabled");

    // A transient read failure retains the previously captured player.
    mem.failAddress=one.state+Offsets::PlayerStatePawn;
    const auto retained=reader.Capture(TestPolicy(true),true,true);
    Check(retained.valid,"transient pawn read failure invalidated the frame");
    Check(find(retained,one.pawn)!=nullptr,"transient read failure dropped a known player instead of retaining it");
    mem.failAddress=0;

    // A transient faction-component failure carries the recently observed faction.
    mem.failAddress=two.factionComp+Offsets::FactionComponentFaction;
    const auto carried=reader.Capture(TestPolicy(true),true,true);
    const auto* c2=find(carried,two.pawn);
    Check(c2&&c2->factionId==FactionTagId(1),"recent faction information not carried across a read failure");
    mem.failAddress=0;

    {Memory broken=mem;broken.data.erase(base+Offsets::GWorld);
     Reader r(base,[&](auto a,auto d,auto n){return broken.Read(a,d,n);});
     const auto f=r.Capture(TestPolicy(true),true,true);
     Check(!f.valid&&f.status=="World read unavailable","missing world not reported");}
    {Memory broken=mem;broken.data.erase(controller+Offsets::CameraManager);
     Reader r(base,[&](auto a,auto d,auto n){return broken.Read(a,d,n);});
     const auto f=r.Capture(TestPolicy(true),true,true);
     Check(!f.valid&&f.status=="Camera unavailable: verify Wardogs build offsets","missing camera manager not reported");}
    {Memory broken=mem;broken.data.erase(playerArrayData);
     Reader r(base,[&](auto a,auto d,auto n){return broken.Read(a,d,n);});
     const auto f=r.Capture(TestPolicy(true),true,true);
     Check(!f.valid&&f.status=="Player array contents unavailable","missing player array not reported");}
    // Held-item tags the table does not know: an unknown item tag keeps its raw
    // name (status 5); a name outside the item namespace draws nothing (4).
    auto heldAs=[&](std::uint32_t id,const std::string& name){
        Memory copy=mem;PutName(copy,id,name);PutAt(copy,two.held+Offsets::HeldItemId,id);
        Reader r(base,[&copy](auto a,auto d,auto n){return copy.Read(a,d,n);});
        const auto f=r.Capture(TestPolicy(true),true,true);const auto* p=find(f,two.pawn);
        return p?*p:Player{};
    };
    {const auto p=heldAs(50,"Id.Item.NewThing");
     Check(p.weapon=="NewThing"&&p.weaponKind==WeaponKind::Other&&p.weaponStatus==5,"unknown item tag should show raw with status 5");}
    {const auto p=heldAs(60,"Gameplay.Other.Thing");
     Check(p.weapon.empty()&&p.weaponStatus==4,"non-item tag should draw nothing with status 4");}

    // World change on a live reader: caches reset, capture reports the wait,
    // and restoring the world recovers the full roster.
    PutAt(mem,base+Offsets::GWorld,world+0x1000000);
    const auto moved=reader.Capture(TestPolicy(true),true,true);
    Check(!moved.valid&&moved.status=="Waiting for local controller","world change not handled");
    PutAt(mem,base+Offsets::GWorld,world);
    const auto recovered=reader.Capture(TestPolicy(true),true,true);
    Check(recovered.valid&&recovered.players.size()==3,"capture did not recover after world restore");

    // Draw-policy diet in discovery: team check on, downed hidden. Friendly one,
    // downed two and dead three are never drawn, so they get no skeleton and,
    // once a previous scan classified them, no pose prefetch either.
    {
        DrawPolicy diet;diet.bones=true;diet.boneDistance=1000;diet.teamCheck=true;diet.showDowned=false;diet.healthBars=true;
        DrawPolicy withDowned=diet;withDowned.showDowned=true;
        std::vector<std::vector<Reader::Range>> batches;
        Reader r(base,[&](auto a,auto d,auto n){return mem.Read(a,d,n);},[&](const auto& ranges){batches.push_back(ranges);});
        auto touches=[&](const FakePlayer& f){
            for(const auto& batch:batches)for(const auto& range:batch)
                if((range.address<f.mesh+0xA40&&f.mesh<range.address+range.size)||(range.address<f.pose+0x10000&&f.pose<range.address+range.size))return true;
            return false;
        };
        const auto first=r.Capture(withDowned,false,false);
        Check(first.valid&&find(first,two.pawn)&&find(first,two.pawn)->hasBones,"downed enemy with showDowned must be posed");
        Check(!find(first,one.pawn)->hasBones&&!find(first,three.pawn)->hasBones,"undrawn friendly or dead player was posed in discovery");
        Check(touches(one)&&touches(three),"no previous scan: pose prefetch must stay unfiltered");
        batches.clear();
        const auto second=r.Capture(diet,false,false);
        Check(second.valid&&second.players.size()==3,"policy discovery capture failed");
        Check(std::none_of(second.players.begin(),second.players.end(),[](const Player& p){return p.hasBones;}),"undrawn players were posed in discovery");
        Check(!touches(one)&&!touches(two)&&!touches(three),"discovery prefetched poses for undrawn players");
    }
    // Pose offsets survive a dead interval: posed, dead, alive again.
    {
        Reader r(base,[&](auto a,auto d,auto n){return mem.Read(a,d,n);});
        PutLifeTag(mem,three,TagAlive);
        const auto alive=r.Capture(TestPolicy(true),false,false);
        const auto* a3=find(alive,three.pawn);
        Check(a3&&a3->hasBones&&a3->motion&&a3->motion->poseOffset>=0&&a3->motion->componentTransform>=0,"revival scenario: initial pose missing");
        PutLifeTag(mem,three,TagDead);
        const auto dead=r.Capture(TestPolicy(true),false,false);
        const auto* d3=find(dead,three.pawn);
        Check(d3&&d3->dead&&!d3->hasBones,"dead player must not be posed");
        Check(d3->motion->poseOffset==a3->motion->poseOffset&&d3->motion->componentTransform==a3->motion->componentTransform,"pose offsets lost while dead");
        PutLifeTag(mem,three,TagAlive);
        const auto back=r.Capture(TestPolicy(true),false,false);
        const auto* b3=find(back,three.pawn);
        Check(b3&&b3->hasBones&&b3->motion->poseOffset==a3->motion->poseOffset,"revived player not re-posed with carried offsets");
        PutLifeTag(mem,three,TagDead);
    }
    // Downed id known before anyone is downed: the Critical and Dead tag ids
    // are found by name next to the Alive id, so the first downed player of a
    // match is recognized by the motion stream instead of drawn as alive
    // (the downed-skeleton flicker, 2026-11-26 / 2026-12-06).
    {
        Reader r(base,[&](auto a,auto d,auto n){return mem.Read(a,d,n);});
        PutLifeTag(mem,two,TagAlive);PutLifeTag(mem,three,TagAlive);
        const auto allAlive=r.Capture(TestPolicy(true),false,false);
        Check(allAlive.valid,"all-alive capture failed");
        Check(allAlive.lifeTags==std::array<std::uint32_t,3>{TagAlive,TagCritical,TagDead},
            "critical/dead tag ids must be learned from names near the alive id before anyone is downed");
        PutLifeTag(mem,two,TagCritical);PutLifeTag(mem,three,TagDead);
    }

    // Reference pose (downed snap-back, live 2026-12-09). Player 1 gets a real
    // skeleton asset (the live 356-bone family) whose pose array holds exactly
    // the reference pose: discovery must not pose it but must keep its bone
    // setup and reference; once animated it is posed; and when a later scan
    // cannot build the skeleton, the carried setup keeps the reference pose
    // (it used to drop it, so the motion stream drew the reference pose).
    {
        const auto& bones=SkeletonFixture::Skel356;const int count=int(bones.size());
        const std::uint64_t asset=0x4D000000,infos=0x4D100000,refPose=0x4D200000,pose=0x4D300000;
        struct Info {std::uint32_t name,number;std::int32_t parent;};
        std::vector<Info> table;std::vector<std::uint8_t> local(count*0x60),posed(count*0x60);
        for(int i=0;i<count;++i){
            table.push_back({0,0,bones[i].parent});
            const Vector at{bones[i].x,bones[i].y,bones[i].z};
            const Vector parent=bones[i].parent>=0?Vector{bones[bones[i].parent].x,bones[bones[i].parent].y,bones[bones[i].parent].z}:Vector{};
            const auto l=TransformBytes(at-parent);std::memcpy(local.data()+i*0x60,l.data(),0x60);
            const auto c=TransformBytes(at);std::memcpy(posed.data()+i*0x60,c.data(),0x60);
        }
        PutAt(mem,one.mesh+Offsets::SkinnedAsset,asset);
        PutAt(mem,asset+Offsets::RawRefBoneInfo,Array{infos,count,count});
        PutRaw(mem,infos,table.data(),table.size()*sizeof(Info));
        PutAt(mem,asset+Offsets::RawRefBoneInfo+0x10,Array{refPose,count,count});
        PutRaw(mem,refPose,local.data(),local.size());
        PutAt(mem,one.mesh+0x630,Array{pose,count,count});
        PutRaw(mem,pose,posed.data(),posed.size());
        // The fixture's root bone sits at the origin and the pelvis 105 cm up;
        // keep every bone within 4 m of the player by placing the mesh at the feet.
        Reader r(base,[&](auto a,auto d,auto n){return mem.Read(a,d,n);});
        const auto still=r.Capture(TestPolicy(true),false,false);
        const auto* s1=find(still,one.pawn);
        Check(s1&&!s1->hasBones,"reference pose must not be posed in discovery");
        Check(s1->motion->poseOffset==0x630&&s1->motion->hasReference,"stuck reference pose must still keep the bone setup and reference");
        {
            const auto again=r.Capture(TestPolicy(true),false,false);const auto* s2=find(again,one.pawn);
            Check(s2&&s2->motion->poseOffset==0x630,"a second scan with the pose still stuck must keep the bone setup (not wiped by the carry)");
            // First seen without a setup (skeletons off), then stuck in the
            // reference pose: the older scan's empty setup must not win.
            Reader late(base,[&](auto a,auto d,auto n){return mem.Read(a,d,n);});
            late.Capture(TestPolicy(false),false,false);
            const auto stuck=late.Capture(TestPolicy(true),false,false);const auto* s3=find(stuck,one.pawn);
            Check(s3&&s3->motion->poseOffset==0x630,"a stuck reference pose after a scan without a setup must keep the new bone setup");
        }
        Check(IsReferencePose([&]{std::array<Vector,22> a{};for(int slot=0;slot<22;++slot)if(s1->motion->selected[slot]>=0){const auto& b=bones[s1->motion->selected[slot]];a[slot]={b.x,b.y,b.z};}return a;}(),
            [&]{std::array<bool,22> v{};for(int slot=0;slot<22;++slot)v[slot]=s1->motion->selected[slot]>=0;return v;}(),*s1->motion),"stored reference must equal the asset's reference pose");
        for(int i=0;i<count;++i){ // animate: lie down (every bone rotated into the ground plane)
            const auto c=TransformBytes(Vector{bones[i].z*.8,bones[i].y,bones[i].x*.2+20});std::memcpy(posed.data()+i*0x60,c.data(),0x60);
        }
        PutRaw(mem,pose,posed.data(),posed.size());
        const auto moving=r.Capture(TestPolicy(true),false,false);
        const auto* m1=find(moving,one.pawn);
        Check(m1&&m1->hasBones&&m1->motion->hasReference,"animated pose must be posed and keep its reference");
        // Skeleton setup reaches SetupMargin beyond skeleton range for a player
        // with none yet (posed as soon as it walks into range), not further.
        {
            const double meters=(m1->position-moving.local.position).Length()/100;
            auto at=[&](double boneDistance){Reader fresh(base,[&](auto a,auto d,auto n){return mem.Read(a,d,n);});
                auto policy=TestPolicy(true);policy.boneDistance=boneDistance;
                const auto frame=fresh.Capture(policy,false,false);const auto* p=find(frame,one.pawn);
                return p&&p->motion&&p->motion->poseOffset==0x630;};
            Check(at(meters-Reader::SetupMargin*.5),"a player just beyond skeleton range must get a skeleton setup");
            Check(!at(meters-Reader::SetupMargin*1.5),"a player far beyond skeleton range must not get a skeleton setup");
        }
        // Skeletons off (F6 hides the ESP): the bone setup is still carried,
        // so the skeleton is back on the first read after the ESP returns.
        {
            const auto off=r.Capture(TestPolicy(false),false,false);const auto* o1=find(off,one.pawn);
            Check(o1&&o1->motion->poseOffset==0x630&&o1->motion->hasReference,"bone setup must be carried while skeletons are off");
        }
        PutAt(mem,one.mesh+0x1D0,std::array<std::uint8_t,0x60>{}); // component transform unreadable: the skeleton cannot be built
        const auto carried=r.Capture(TestPolicy(true),false,false);
        const auto* c1=find(carried,one.pawn);
        Check(c1&&!c1->hasBones&&c1->motion->poseOffset==0x630,"carry must keep the pose offset");
        Check(c1->motion->hasReference&&std::equal(c1->motion->reference.begin(),c1->motion->reference.end(),m1->motion->reference.begin(),[](Vector a,Vector b){return (a-b).Length()<1e-9;}),"carry must keep the reference pose");
    }

    std::cout<<"PASS: discovery capture over mock memory (roster, names, life tags, weapons, squads, bones, retention, faction carry, failure paths, world change)\n";
}
}
