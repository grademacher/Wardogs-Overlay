#pragma once
// Grenade and mortar indicator: projectile index and mortar impact fit.
#include "OptimizationChecks.h"
#include "DiscoveryChecks.h"
#include "../src/core/Projectiles.h"
#include "../src/overlay/ShellTracker.h"
#include <cmath>
#include <iostream>
#include <random>
#include <stdexcept>
#include <limits>
#include <unordered_map>

namespace OptimizationTests::ProjectileTests {
using namespace Wardogs;
inline void Expect(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}

// Reference flight under the game's shell model (Offsets::ShellGravity,
// Offsets::ShellDrag), integrated finely; one sample per 10 ms, launch at the
// origin, ground at z=0.
struct Flight {std::vector<Vector> at;Vector landing{};double landingTime{};};
inline Flight MakeFlight(Vector v={15000,1000,30000},Vector start={},double gravity=Offsets::ShellGravity,double drag=Offsets::ShellDrag){ // ~400 m range, ~18 s, like the 405 m capture shot
    Flight f;Vector p=start;double t=0;const double dt=.0005;double nextSample=0;
    while(true){
        if(t>=nextSample-1e-9){f.at.push_back(p);nextSample+=.01;}
        const double speed=v.Length();
        const Vector a{-drag*speed*v.x,-drag*speed*v.y,-gravity-drag*speed*v.z};
        const Vector n{p.x+v.x*dt,p.y+v.y*dt,p.z+v.z*dt};
        if(v.z<0&&n.z<=0){const double k=p.z/(p.z-n.z);f.landing={p.x+(n.x-p.x)*k,p.y+(n.y-p.y)*k,0};f.landingTime=t+dt*k;return f;}
        p=n;v={v.x+a.x*dt,v.y+a.y*dt,v.z+a.z*dt};t+=dt;
    }
}
inline const Flight& Reference(){static const Flight f=MakeFlight();return f;}
inline ActiveProjectile Shell(Vector p,ProjectileKind kind=ProjectileKind::MortarShell,const char* typeName=nullptr){
    return {0x5000,kind,p,typeName};}
inline std::size_t SampleAt(double t){return std::size_t(std::lround(t*100));}

// Capture reads indexed projectiles in its one scatter batch and keeps the
// ones near the player.
inline void CaptureProjectileChecks(){
    constexpr std::uint64_t base=0x10000000;
    OptimizationTests::MotionRig rig(3,base);
    const Vector local=rig.seed.local.position;
    ProjectileIndex index;index.world=rig.seed.world;
    index.entries={{0x71000000,0x71100000,ProjectileKind::Grenade},{0x72000000,0x72100000,ProjectileKind::MortarShell},{0x73000000,0x73100000,ProjectileKind::Grenade}};
    Transform near;near.translation={local.x+2000,local.y,local.z};rig.memory.Put(0x71100000+Offsets::ProjectileWorldTransform,near);
    Transform far;far.translation={local.x+1.37e6,local.y,local.z};rig.memory.Put(0x72100000+Offsets::ProjectileWorldTransform,far);
    // 0x73000000's root is unreadable (detonated between index and read).
    rig.memory.batches.clear();
    const auto frame=rig.reader.Capture(rig.seed,OptimizationTests::CompatibilityPolicy(true),&index);
    Expect(rig.memory.batches.size()==1&&rig.memory.strayReads==0,"CaptureReadsProjectilesInSameBatch: projectile read outside the one batch");
    Expect(frame.valid,"CaptureReadsProjectilesInSameBatch: frame invalid");
    for(const auto& e:index.entries)Expect(rig.Queued(ProjectilePositionAddress(e)),"CaptureReadsProjectilesInSameBatch: projectile position not queued");
    Expect(frame.projectiles.size()==1&&frame.projectiles[0].actor==0x71000000&&frame.projectiles[0].kind==ProjectileKind::Grenade
        &&(frame.projectiles[0].position-near.translation).Length()<1e-6,"CaptureReadsProjectilesInSameBatch: wrong projectiles kept");
    {   // A mine is carried with its indexed position, with no per-frame read.
        ProjectileIndex mines;mines.world=rig.seed.world;
        ProjectileEntry mine{0x74000000,0x74100000,ProjectileKind::Mine};mine.position={local.x+1000,local.y,local.z};mine.placed=true;
        ProjectileEntry unread{0x75000000,0x75100000,ProjectileKind::Mine}; // position not read yet
        ProjectileEntry preview{0x76000000,0x76100000,ProjectileKind::Mine};preview.position={local.x+500,local.y,local.z}; // no owner
        mines.entries={mine,unread,preview};
        rig.memory.batches.clear();
        const auto withMine=rig.reader.Capture(rig.seed,OptimizationTests::CompatibilityPolicy(true),&mines);
        Expect(!rig.Queued(ProjectilePositionAddress(mine)),"CaptureCarriesMines: mine read per frame");
        Expect(withMine.projectiles.size()==1&&withMine.projectiles[0].kind==ProjectileKind::Mine&&withMine.projectiles[0].position.x==mine.position.x,"CaptureCarriesMines: mine not carried, or a preview carried");
    }
    {   // CaptureReadsEnabledKindsOnly (review 2026-12-11): with only the
        // mortar warning on, grenade positions are not read.
        rig.memory.batches.clear();
        const auto shellsOnly=rig.reader.Capture(rig.seed,OptimizationTests::CompatibilityPolicy(true),&index,ProjectileKindMask(false,true,false));
        Expect(!rig.Queued(ProjectilePositionAddress(index.entries[0]))&&rig.Queued(ProjectilePositionAddress(index.entries[1])),"CaptureReadsEnabledKindsOnly: grenade read with only mortars on");
        Expect(shellsOnly.projectiles.empty(),"CaptureReadsEnabledKindsOnly: grenade kept with only mortars on");
    }
    const auto none=rig.reader.Capture(rig.seed,OptimizationTests::CompatibilityPolicy(true));
    Expect(none.valid&&none.projectiles.empty(),"CaptureReadsProjectilesInSameBatch: projectiles without an index");
    std::cout<<"PASS: capture reads indexed projectile positions in its single batch, keeps only nearby readable ones\n";
}
// The index thread retries a failed type-name read on its next pass (100 ms):
// a grenade type whose first name read fails must not stay unmarked for the
// reader's default 30 s miss hold (2026-12-10: 46 of 99 names missed in one run).
inline void NameMissRetryChecks(){
    using namespace OptimizationTests::Discovery;
    constexpr std::uint32_t id=77;
    for(const double hold:{30.,0.}){
        Memory mem;PutAt(mem,base+Offsets::GNames+Offsets::NamePoolBlocks,nameBlock);
        Reader reader(base,[&](auto a,auto d,auto n){return mem.Read(a,d,n);});
        reader.nameMissHold=hold;
        Expect(reader.Name(id).empty(),"NameMissRetry: unreadable name returned text");
        PutName(mem,id,"B_Claymore_C");
        const auto again=reader.Name(id);
        if(hold>0)Expect(again.empty(),"NameMissRetry: default hold no longer caches misses");
        else Expect(again=="B_Claymore_C","NameMissRetry: short hold did not retry the name");
    }
    std::cout<<"PASS: a failed name read is retried at once when the miss hold is short, held 30 s by default\n";
}
inline void ProjectileIndexChecks(){
    {   // ClassifiesKnownTypes
        for(const char* n:{"B_FragGrenade_C","B_Molotov_C","B_ThrowableC4_C"})
            Expect(ClassifyProjectileType(n)&&ClassifyProjectileType(n)->kind==ProjectileKind::Grenade,"ClassifiesKnownTypes: throwable not a grenade");
        Expect(ClassifyProjectileType("BP_120x800mm_C")&&ClassifyProjectileType("BP_120x800mm_C")->kind==ProjectileKind::MortarShell,"ClassifiesKnownTypes: shell not a mortar shell");
        // A 122 mm shell (live 2026-12-13, its gun unknown).
        Expect(ClassifyProjectileType("BP_122mm_C")&&ClassifyProjectileType("BP_122mm_C")->kind==ProjectileKind::MortarShell,"ClassifiesKnownTypes: the 122 mm shell not a mortar shell");
        // SPH-2 howitzer shell (range capture 2026-12-13), on its own flight constants.
        {   const auto* h=ClassifyProjectileType("BP_155mm_Expensive_C");const auto* m=ClassifyProjectileType("BP_120x800mm_C");
            Expect(h&&h->kind==ProjectileKind::MortarShell&&h->gravity==964&&h->drag==5e-6,"ClassifiesKnownTypes: the SPH-2's 155 mm shell not marked with its flight constants");
            Expect(m->gravity==Offsets::ShellGravity&&m->drag==Offsets::ShellDrag,"ClassifiesKnownTypes: the mortar shell lost its flight constants");}
        for(const char* n:{"B_SmokeGrenade_White_C","B_SmokeGrenade_Red_C","B_Molotov_TriggerVolume_C","B_Molotov_FireField_C","BP_SmokeGrenadeVFX_C",
                           "B_WorldSmokeGrenade_Blue_C","GC_Grenade_Explode_C","GC_C4_Explode_C","B_WDCore_MoverPlayerCharacter_C","BP_Character_C"})
            Expect(!ClassifyProjectileType(n),"ClassifiesKnownTypes: unmarked type matched");
    }
    // Fake game: actor -> type, type -> name, actor -> root.
    std::unordered_map<std::uint64_t,std::uint64_t> typeOfActor,rootOfActor;std::unordered_map<std::uint64_t,std::string> nameOfType{
        {0x10,"B_FragGrenade_C"},{0x20,"BP_120x800mm_C"},{0x30,"B_SmokeGrenade_White_C"},{0x40,"PCGPartitionActor"},{0x50,"B_NewGrenade_C"}};
    int typeCalls=0,nameCalls=0,rootCalls=0;bool failType=false,failName=false,failRoot=false;
    const ProjectileIndexer::PointerOf typeOf=[&](std::uint64_t a)->std::uint64_t{++typeCalls;if(failType)return 0;auto it=typeOfActor.find(a);return it==typeOfActor.end()?0:it->second;};
    const ProjectileIndexer::PointerOf rootOf=[&](std::uint64_t a)->std::uint64_t{++rootCalls;if(failRoot)return 0;auto it=rootOfActor.find(a);return it==rootOfActor.end()?0:it->second;};
    const ProjectileIndexer::NameOf nameOf=[&](std::uint64_t t)->std::string{++nameCalls;if(failName)return {};auto it=nameOfType.find(t);return it==nameOfType.end()?std::string{}:it->second;};
    std::vector<std::uint64_t> actors;
    for(std::uint64_t i=0;i<50;++i){const auto a=0x1000+i*8;actors.push_back(a);typeOfActor[a]=i<25?0x40:0x30;}
    auto reset=[&]{typeCalls=nameCalls=rootCalls=0;};
    {   // IndexerLooksUpEachTypeOnce
        ProjectileIndexer ix;reset();
        ix.Update(1,actors,typeOf,rootOf,nameOf);
        Expect(nameCalls==2&&typeCalls==50,"IndexerLooksUpEachTypeOnce: names or types read more than once");
        reset();ix.Update(1,actors,typeOf,rootOf,nameOf);
        Expect(typeCalls==0&&nameCalls==0,"IndexerLooksUpEachTypeOnce: known actors looked up again");
        Expect(ix.Index().entries.empty()&&rootCalls==0,"IndexerLooksUpEachTypeOnce: unmarked actors indexed or rooted");
    }
    {   // IndexerAddsNewActorsOnly + IndexerDropsRemovedActors
        ProjectileIndexer ix;ix.Update(1,actors,typeOf,rootOf,nameOf);
        auto more=actors;more.push_back(0x9000);typeOfActor[0x9000]=0x10;rootOfActor[0x9000]=0x9900;
        reset();const bool changed=ix.Update(1,more,typeOf,rootOf,nameOf);
        Expect(changed&&typeCalls==1&&nameCalls==1&&ix.Index().entries.size()==1,"IndexerAddsNewActorsOnly: new grenade not indexed with one lookup");
        const auto& e=ix.Index().entries[0];
        Expect(e.actor==0x9000&&e.root==0x9900&&e.kind==ProjectileKind::Grenade,"IndexerAddsNewActorsOnly: entry fields wrong");
        Expect(e.typeName&&std::string_view(e.typeName)=="B_FragGrenade_C","IndexerAddsNewActorsOnly: entry does not carry its table type (logged, to tell shells apart)");
        Expect(ProjectilePositionAddress(e)==0x9900+Offsets::ProjectileWorldTransform+offsetof(Transform,translation),"IndexerAddsNewActorsOnly: position address wrong");
        Expect(ix.Update(1,actors,typeOf,rootOf,nameOf)&&ix.Index().entries.empty(),"IndexerDropsRemovedActors: detonated grenade kept");
    }
    {   // ShortListKeepsEntries (review 2026-12-11): an actor list read that
        // comes back much shorter than the last one is a bad read; it drops
        // nothing (markers would blink and be re-added).
        std::vector<std::uint64_t> big;
        for(std::uint64_t i=0;i<400;++i){const auto a=0x50000+i*8;big.push_back(a);typeOfActor[a]=0x40;}
        big.push_back(0x9100);typeOfActor[0x9100]=0x10;rootOfActor[0x9100]=0x9190;
        ProjectileIndexer ix;ix.Update(1,big,typeOf,rootOf,nameOf);
        const std::vector<std::uint64_t> shortList(big.begin(),big.begin()+100);
        Expect(!ix.Update(1,shortList,typeOf,rootOf,nameOf)&&ix.Index().entries.size()==1,"ShortListKeepsEntries: a short read dropped the grenade");
        auto without=big;without.pop_back();
        Expect(ix.Update(1,without,typeOf,rootOf,nameOf)&&ix.Index().entries.empty(),"ShortListKeepsEntries: a full list without the grenade kept it");
        // Review 2026-12-11: a real, lasting drop (end-of-round cleanup) is
        // accepted after three short reads in a row, or the index locks.
        ix.Update(1,big,typeOf,rootOf,nameOf);
        const std::vector<std::uint64_t> dropped(big.begin(),big.begin()+100);
        ix.Update(1,dropped,typeOf,rootOf,nameOf);ix.Update(1,dropped,typeOf,rootOf,nameOf);
        Expect(ix.Update(1,dropped,typeOf,rootOf,nameOf)&&ix.Index().entries.empty(),"ShortListKeepsEntries: a lasting drop never accepted");
        Expect(!ix.Update(1,dropped,typeOf,rootOf,nameOf),"ShortListKeepsEntries: the accepted list still treated as short");
    }
    {   // IndexedEntriesRevalidated (review 2026-12-11): an indexed actor whose
        // address is reused by another type, or whose root changes, is not
        // kept with the old kind or root.
        ProjectileIndexer ix;std::vector<std::uint64_t> one{0x9200};typeOfActor[0x9200]=0x10;rootOfActor[0x9200]=0x9290;
        ix.Update(1,one,typeOf,rootOf,nameOf);
        Expect(ix.Index().entries.size()==1,"IndexedEntriesRevalidated: grenade not indexed");
        rootOfActor[0x9200]=0x92A0;
        // A root change counts once read twice in a row (a torn read would
        // otherwise reset a placed mine).
        Expect(!ix.Update(1,one,typeOf,rootOf,nameOf)&&ix.Index().entries[0].root==0x9290,"IndexedEntriesRevalidated: one changed root read taken");
        Expect(ix.Update(1,one,typeOf,rootOf,nameOf)&&ix.Index().entries.size()==1&&ix.Index().entries[0].root==0x92A0,"IndexedEntriesRevalidated: new root not picked up");
        failType=true;failRoot=true;
        Expect(!ix.Update(1,one,typeOf,rootOf,nameOf)&&ix.Index().entries.size()==1,"IndexedEntriesRevalidated: a failed re-read dropped the entry");
        failType=false;failRoot=false;
        typeOfActor[0x9200]=0x20;
        Expect(ix.Update(1,one,typeOf,rootOf,nameOf)&&ix.Index().entries.size()==1&&ix.Index().entries[0].kind==ProjectileKind::MortarShell,"IndexedEntriesRevalidated: reused address kept the old kind");
        typeOfActor[0x9200]=0x40;
        Expect(ix.Update(1,one,typeOf,rootOf,nameOf)&&ix.Index().entries.empty(),"IndexedEntriesRevalidated: reused by an unmarked type, still indexed");
    }
    {   // ResetClearsNameCount (review 2026-12-11): after a reset the
        // "types unreadable" check starts from zero names again.
        ProjectileIndexer ix;std::vector<std::uint64_t> one{0x9300};typeOfActor[0x9300]=0x10;rootOfActor[0x9300]=0x9390;
        ix.Update(1,one,typeOf,rootOf,nameOf);
        Expect(ix.NameLookups()>0,"ResetClearsNameCount: no name read");
        ix.Reset();Expect(ix.NameLookups()==0,"ResetClearsNameCount: name count kept across a reset");
    }
    {   // IndexerRetriesFailedLookups: type, name and root reads that fail are retried.
        ProjectileIndexer ix;std::vector<std::uint64_t> one{0xA000};typeOfActor[0xA000]=0x20;rootOfActor[0xA000]=0xAA00;
        failType=true;ix.Update(1,one,typeOf,rootOf,nameOf);failType=false;
        failName=true;ix.Update(1,one,typeOf,rootOf,nameOf);failName=false;
        failRoot=true;ix.Update(1,one,typeOf,rootOf,nameOf);failRoot=false;
        Expect(ix.Index().entries.empty(),"IndexerRetriesFailedLookups: indexed without its reads");
        Expect(ix.Update(1,one,typeOf,rootOf,nameOf)&&ix.Index().entries.size()==1&&ix.Index().entries[0].kind==ProjectileKind::MortarShell,"IndexerRetriesFailedLookups: not indexed once reads succeed");
    }
    {   // FailedNameReadOncePerPass: 50 actors of a type whose name read
        // fails cost one name read per pass, not 50.
        ProjectileIndexer ix;failName=true;reset();ix.Update(1,actors,typeOf,rootOf,nameOf);failName=false;
        Expect(nameCalls==2,"FailedNameReadOncePerPass: failed type name re-read for every actor");
        reset();ix.Update(1,actors,typeOf,rootOf,nameOf);
        Expect(nameCalls==2&&ix.Unseen(actors).empty(),"FailedNameReadOncePerPass: failed types not retried next pass");
    }
    {   // IndexerResetsOnWorldChange
        ProjectileIndexer ix;std::vector<std::uint64_t> one{0x9000};
        ix.Update(1,one,typeOf,rootOf,nameOf);reset();
        Expect(ix.Update(2,one,typeOf,rootOf,nameOf)&&nameCalls==1&&typeCalls==1&&ix.Index().world==2&&ix.Index().entries.size()==1,"IndexerResetsOnWorldChange: caches kept across worlds");
    }
    {   // IndexerRepublishesAfterReset: after the ESP toggles off (index
        // withdrawn), the next pass rebuilds and reports a change even when no
        // projectile came or went (C4 on a vehicle stays for minutes).
        ProjectileIndexer ix;std::vector<std::uint64_t> one{0x9000};
        ix.Update(1,one,typeOf,rootOf,nameOf);
        Expect(!ix.Update(1,one,typeOf,rootOf,nameOf),"IndexerRepublishesAfterReset: unchanged pass reported a change");
        ix.Reset();
        Expect(ix.Update(1,one,typeOf,rootOf,nameOf)&&ix.Index().entries.size()==1,"IndexerRepublishesAfterReset: no change reported after reset");
    }
    {   // UnseenListsOnlyNewActors: what the index thread batch-reads.
        ProjectileIndexer ix;std::vector<std::uint64_t> two{0x9000,0xC000};typeOfActor[0xC000]=0x40;
        Expect(ix.Unseen(two)==two,"UnseenListsOnlyNewActors: fresh indexer hides actors");
        ix.Update(1,two,typeOf,rootOf,nameOf);
        std::vector<std::uint64_t> three{0x9000,0xC000,0xD000};
        Expect(ix.Unseen(three)==std::vector<std::uint64_t>{0xD000},"UnseenListsOnlyNewActors: seen actors listed again");
    }
    {   // UnmatchedProjectileNamesReported once
        ProjectileIndexer ix;std::vector<std::uint64_t> two{0xB000,0xB008};typeOfActor[0xB000]=typeOfActor[0xB008]=0x50;
        ix.Update(1,two,typeOf,rootOf,nameOf);
        auto names=ix.TakeUnmatched();
        Expect(names.size()==1&&names[0]=="B_NewGrenade_C"&&ix.TakeUnmatched().empty(),"UnmatchedProjectileNamesReported: renamed explosive not reported exactly once");
    }
    {   // ActiveFilterRejectsFarAndZero
        const Vector local{1000,2000,300};
        Expect(ProjectileActive({1000+2000,2000,300},local),"ActiveFilter: 20 m grenade rejected");
        Expect(!ProjectileActive({1000+1.37e6,2000,300},local),"ActiveFilter: 13.7 km object accepted");
        Expect(!ProjectileActive({0,0,0},local),"ActiveFilter: 0,0,0 accepted");
        Expect(!ProjectileActive({std::numeric_limits<double>::quiet_NaN(),0,0},local),"ActiveFilter: NaN accepted");
        // Shells fly 250-500 m up: a shell 400 m above the player is live.
        Expect(ProjectileActive({1000,2000,300+40000},local,ProjectileKind::MortarShell),"ActiveFilter: shell 400 m up rejected");
        Expect(!ProjectileActive({1000,2000,300+40000},local,ProjectileKind::Grenade),"ActiveFilter: grenade 400 m away accepted");
        Expect(!ProjectileActive({1000+1.37e6,2000,300},local,ProjectileKind::MortarShell),"ActiveFilter: shell 13.7 km away accepted");
    }
    {   // MinesClassifiedAndRefreshedSlowly: placed mines don't move; their
        // position is read on the index thread, not per frame.
        Expect(ClassifyProjectileType("B_AT_Mine_C")&&ClassifyProjectileType("B_AT_Mine_C")->kind==ProjectileKind::Mine,"Mines: AT mine not a mine");
        Expect(ClassifyProjectileType("B_Claymore_C")&&ClassifyProjectileType("B_Claymore_C")->kind==ProjectileKind::Mine,"Mines: claymore not a mine");
        ProjectileIndexer ix;std::vector<std::uint64_t> one{0xE000};nameOfType[0x60]="B_AT_Mine_C";typeOfActor[0xE000]=0x60;rootOfActor[0xE000]=0xEE00;
        ix.Update(1,one,typeOf,rootOf,nameOf);
        Expect(ix.Index().entries.size()==1&&ix.Index().entries[0].kind==ProjectileKind::Mine,"Mines: mine not indexed");
        int reads=0;Vector at{500,600,700};bool fail=false;std::uint64_t owner=0x8800;
        const ProjectileIndexer::PositionOf read=[&](std::uint64_t address,Vector& out){++reads;
            Expect(address==0xEE00+Offsets::ProjectileWorldTransform+offsetof(Transform,translation),"Mines: wrong position address");
            if(fail)return false;out=at;return true;};
        const ProjectileIndexer::MineFieldsOf fieldsOf=[&](std::uint64_t actor,MineFields& out){
            Expect(actor==0xE000,"Mines: wrong actor for the mine fields");if(fail)return false;out={owner,0,0};return true;};
        fail=true;Expect(!ix.RefreshMines(read,fieldsOf,false)&&ix.Index().entries[0].position.x==0,"Mines: failed read stored");
        fail=false;Expect(ix.RefreshMines(read,fieldsOf,false)&&ix.Index().entries[0].position.x==500&&ix.Index().entries[0].placed,"Mines: first position not stored");
        reads=0;Expect(!ix.RefreshMines(read,fieldsOf,false)&&reads==0,"Mines: known position read again before the refresh");
        at.x=900;Expect(ix.RefreshMines(read,fieldsOf,true)&&ix.Index().entries[0].position.x==900,"Mines: refresh did not pick up a moved mine");
        Expect(!ix.RefreshMines(read,fieldsOf,true),"Mines: unchanged refresh reported a change");
        std::vector<std::uint64_t> addresses;ix.MineAddresses(false,addresses);
        Expect(addresses.empty(),"Mines: known mines listed for the first read");
        ix.MineAddresses(true,addresses);
        Expect(addresses.size()==1,"Mines: an owned placed mine's fields read again on the refresh");
    }
    {   // PreviewReadEarlyHidden (review 2026-12-11): a preview read before the
        // game sets its marker looks like an ownerless placed mine. Only an
        // owner makes placed final; an ownerless mine is re-checked on each
        // refresh and goes back to hidden when the preview pattern shows.
        ProjectileIndexer ix;std::vector<std::uint64_t> one{0xE000};
        ix.Update(1,one,typeOf,rootOf,nameOf);
        const ProjectileIndexer::PositionOf read=[&](std::uint64_t,Vector& out){out={500,600,700};return true;};
        MineFields fields{0,0,0};bool readable=true;
        const ProjectileIndexer::MineFieldsOf fieldsOf=[&](std::uint64_t,MineFields& out){out=fields;return readable;};
        // Review 2026-12-11: an ownerless mine shows only after two reads in a
        // row (0.1 s apart) say placed, so a preview caught before its marker
        // is set is never drawn.
        Expect(!ix.RefreshMines(read,fieldsOf,false)&&!ix.Index().entries[0].placed,"PreviewReadEarlyHidden: ownerless mine shown after one read");
        fields={0,1,4};
        Expect(!ix.RefreshMines(read,fieldsOf,false)&&!ix.Index().entries[0].placed,"PreviewReadEarlyHidden: preview shown");
        fields={0,0,0};ix.RefreshMines(read,fieldsOf,false);
        Expect(ix.RefreshMines(read,fieldsOf,false)&&ix.Index().entries[0].placed,"PreviewReadEarlyHidden: ownerless mine not shown after two reads");
        std::vector<std::uint64_t> addresses;ix.MineAddresses(true,addresses);
        Expect(addresses.size()==3,"PreviewReadEarlyHidden: ownerless mine's fields not on the refresh list");
        readable=false;Expect(!ix.RefreshMines(read,fieldsOf,true)&&ix.Index().entries[0].placed,"PreviewReadEarlyHidden: failed read hid a mine");
        readable=true;fields={0,1,4};
        Expect(ix.RefreshMines(read,fieldsOf,true)&&!ix.Index().entries[0].placed,"PreviewReadEarlyHidden: preview stays marked");
        fields={0x8800,0,0};
        Expect(ix.RefreshMines(read,fieldsOf,false)&&ix.Index().entries[0].placed,"PreviewReadEarlyHidden: placed mine not picked up");
        ix.MineAddresses(true,addresses);
        Expect(addresses.size()==1,"PreviewReadEarlyHidden: owned mine still re-checked");
    }
    // Mine placed or preview (firing range 2026-12-10 track dumps): the
    // placement preview has no owner and carries 1, 4 at actor+0x348; placed
    // mines have an owner and 0, 0 there. Only the preview pattern hides a mine.
    Expect(ClassifyMine({0x8800,0,0})==MineState::Placed,"ClassifyMine: owned mine not placed");
    Expect(ClassifyMine({0,1,4})==MineState::Preview,"ClassifyMine: preview not recognized");
    Expect(ClassifyMine({0,0,0})==MineState::Placed,"ClassifyMine: mine without an owner on this client hidden (enemy mine)");
    Expect(ClassifyMine({0x8800,1,4})==MineState::Placed,"ClassifyMine: owned mine hidden by the marker alone");
    {   // MinePreviewNotPlaced: a preview is re-checked every pass and shows
        // once it reads as placed.
        ProjectileIndexer ix;std::vector<std::uint64_t> one{0xE000};
        ix.Update(1,one,typeOf,rootOf,nameOf);
        MineFields fields{0,1,4};Vector at{500,600,700};
        const ProjectileIndexer::PositionOf read=[&](std::uint64_t,Vector& out){out=at;return true;};
        const ProjectileIndexer::MineFieldsOf fieldsOf=[&](std::uint64_t,MineFields& out){out=fields;return true;};
        std::vector<MineCheck> checks;
        ix.RefreshMines(read,fieldsOf,false,&checks);
        Expect(!ix.Index().entries[0].placed,"MinePreviewNotPlaced: preview marked placed");
        Expect(checks.size()==1&&checks[0].actor==0xE000&&checks[0].state==MineState::Preview&&checks[0].fields.stage==4&&checks[0].position.x==500,"MinePreviewNotPlaced: preview check not reported");
        // The preview follows the player: its moves are not drawn, so they must
        // not republish the index every pass (firing range 2026-12-10 log spam).
        at={800,600,700};
        Expect(!ix.RefreshMines(read,fieldsOf,false),"MinePreviewNotPlaced: moving preview reported as a change");
        std::vector<std::uint64_t> addresses;ix.MineAddresses(false,addresses);
        Expect(!addresses.empty(),"MinePreviewNotPlaced: unplaced mine not re-checked");
        fields={0x8800,0,0};
        Expect(ix.RefreshMines(read,fieldsOf,false,&checks)&&ix.Index().entries[0].placed,"MinePreviewNotPlaced: owner arriving later not picked up");
        Expect(checks.size()==1&&checks[0].state==MineState::Placed,"MinePreviewNotPlaced: placed check not reported");
        Expect(!ix.RefreshMines(read,fieldsOf,true,&checks)&&checks.empty(),"MinePreviewNotPlaced: placed mine reported again");
    }
    {   // EnemyMineWithoutOwnerShown: if the owner never reaches this client,
        // a mine without the preview pattern still shows.
        ProjectileIndexer ix;std::vector<std::uint64_t> one{0xE000};
        ix.Update(1,one,typeOf,rootOf,nameOf);
        const ProjectileIndexer::PositionOf read=[&](std::uint64_t,Vector& out){out={500,600,700};return true;};
        bool readable=false;
        const ProjectileIndexer::MineFieldsOf fieldsOf=[&](std::uint64_t,MineFields& out){out={0,0,0};return readable;};
        ix.RefreshMines(read,fieldsOf,false);
        Expect(!ix.Index().entries[0].placed,"EnemyMineWithoutOwnerShown: unread fields decided");
        readable=true;
        Expect(!ix.RefreshMines(read,fieldsOf,false)&&!ix.Index().entries[0].placed,"EnemyMineWithoutOwnerShown: shown after one ownerless read");
        Expect(ix.RefreshMines(read,fieldsOf,false)&&ix.Index().entries[0].placed,"EnemyMineWithoutOwnerShown: ownerless mine hidden after two reads");
    }
    {   // ChooseGrenadeMark (review 2026-12-11): the pointer distance is not
        // capped by the grenade radius.
        Expect(ChooseGrenadeMark(false,15,false,10,20)==GrenadeMark::Pointer,"ChooseGrenadeMark: pointer capped by the radius");
        Expect(ChooseGrenadeMark(false,15,true,10,20)==GrenadeMark::None,"ChooseGrenadeMark: on-screen dot beyond the radius");
        Expect(ChooseGrenadeMark(false,8,true,10,20)==GrenadeMark::Dot,"ChooseGrenadeMark: dot within the radius");
        Expect(ChooseGrenadeMark(false,8,false,40,5)==GrenadeMark::None,"ChooseGrenadeMark: pointer beyond its distance");
        Expect(ChooseGrenadeMark(false,3,false,40,0)==GrenadeMark::None,"ChooseGrenadeMark: pointer while off");
        Expect(ChooseGrenadeMark(true,3,false,30,20)==GrenadeMark::None,"ChooseGrenadeMark: pointer for a mine");
        Expect(ChooseGrenadeMark(true,25,true,30,5)==GrenadeMark::Dot,"ChooseGrenadeMark: mine within its radius");
    }
    {   // OffscreenPointerDirection: from the camera's yaw only; up = ahead,
        // down = behind, right = the camera's right (+Y at yaw 0).
        Camera camera{{0,0,0},{-20,0,0},90};double x{},y{};
        auto near=[](double a,double b){return std::fabs(a-b)<1e-6;};
        Expect(OffscreenDirection(camera,{-300,0,-150},x,y)&&near(x,0)&&near(y,1),"OffscreenPointerDirection: behind not pointing down");
        Expect(OffscreenDirection(camera,{0,300,0},x,y)&&near(x,1)&&near(y,0),"OffscreenPointerDirection: right not pointing right");
        Expect(OffscreenDirection(camera,{300,-300,0},x,y)&&near(x,-std::sqrt(.5))&&near(y,-std::sqrt(.5)),"OffscreenPointerDirection: ahead-left not up-left");
        camera.rotation={0,90,0};
        Expect(OffscreenDirection(camera,{0,-300,0},x,y)&&near(x,0)&&near(y,1),"OffscreenPointerDirection: yaw ignored");
        Expect(!OffscreenDirection(camera,{0.1,0,-200},x,y),"OffscreenPointerDirection: point straight below given a direction");
    }
    std::cout<<"PASS: projectile index marks frag, Molotov, C4 and mortar shells only, looks each actor and type up once, retries failed reads, drops removed actors, resets per world, reports unmatched explosive names; active filter rejects far, zero and invalid positions\n";
}
inline void ShellTrackerChecks(){
    const auto& f=Reference();
    Expect(f.landingTime>15&&f.landing.x>10000,"reference flight implausible");
    {   // PredictsDragFlight: 10 s before landing, tracked for 2 s.
        ShellTracker tracker;std::vector<ShellImpact> out;const double now=f.landingTime-10;
        for(std::size_t i=SampleAt(now-2);i<=SampleAt(now);++i)out=tracker.Update({Shell(f.at[i])},i*.01,0);
        Expect(out.size()==1,"PredictsDragFlight: no prediction");
        Expect((out[0].point-f.landing).Length()<300&&out[0].point.z==0,"PredictsDragFlight: impact point more than 3 m off");
        Expect(std::fabs(out[0].secondsLeft-(f.landingTime-SampleAt(now)*.01))<.2,"PredictsDragFlight: time to impact off");
        Expect(out[0].actor==0x5000,"PredictsDragFlight: actor not carried");
    }
    {   // PredictsHowitzerFlight: the SPH-2's 155 mm shell flies on its own
        // constants (range capture 2026-12-13: ~8x less drag than the mortar
        // shell); a ~1.6 km high shot, 10 s before landing.
        const auto* type=ClassifyProjectileType("BP_155mm_Expensive_C");
        Expect(type,"PredictsHowitzerFlight: 155 mm shell not marked");
        const auto h=MakeFlight({25000,2000,60000},{},type->gravity,type->drag);
        ShellTracker tracker;std::vector<ShellImpact> out;const double now=h.landingTime-10;
        for(std::size_t i=SampleAt(now-2);i<=SampleAt(now);++i)out=tracker.Update({Shell(h.at[i],ProjectileKind::MortarShell,"BP_155mm")},i*.01,0);
        Expect(out.size()==1&&(out[0].point-h.landing).Length()<300,"PredictsHowitzerFlight: impact point more than 3 m off");
    }
    {   // StableUnderNoise: +-30 cm per axis; over the last 10 s,
        // consecutive predictions move at most 2 m.
        ShellTracker tracker;std::mt19937 rng(7);std::uniform_real_distribution<double> noise(-30,30);
        Vector previous{};bool have=false;double worst=0;
        for(std::size_t i=SampleAt(f.landingTime-12);i+1<f.at.size();++i){
            Vector p=f.at[i];p.x+=noise(rng);p.y+=noise(rng);p.z+=noise(rng);
            const auto out=tracker.Update({Shell(p)},i*.01,0);
            if(i*.01<f.landingTime-10||i*.01>f.landingTime-.3)continue;
            Expect(out.size()==1,"StableUnderNoise: prediction missing");
            if(have)worst=std::max(worst,(out[0].point-previous).Length());
            previous=out[0].point;have=true;
        }
        Expect(worst<=200,"StableUnderNoise: prediction jumps more than 2 m between frames");
    }
    {   // CountdownTicksSmoothly: under the same noise, the shown time to
        // impact falls with the clock, never jumping more than 0.05 s.
        ShellTracker tracker;std::mt19937 rng(11);std::uniform_real_distribution<double> noise(-30,30);
        double previous=-1,previousTime=0,worst=0;
        for(std::size_t i=SampleAt(f.landingTime-12);i+1<f.at.size();++i){
            Vector p=f.at[i];p.x+=noise(rng);p.y+=noise(rng);p.z+=noise(rng);
            const auto out=tracker.Update({Shell(p)},i*.01,0);
            if(out.empty())continue;
            if(previous>=0)worst=std::max(worst,std::fabs(out[0].secondsLeft-(previous-(i*.01-previousTime))));
            previous=out[0].secondsLeft;previousTime=i*.01;
        }
        Expect(previous>=0&&worst<=.05,"CountdownTicksSmoothly: time to impact jumps");
    }
    {   // NotShownUntilSettled (live 2026-12-10: shells appear mid-flight as
        // they come into network range, and the first estimates landed up to
        // 100 m off for half a second). A shell whose first 0.6 s of reads
        // catch up from 30 m off its path is never shown more than 15 m from
        // where it lands, and nothing is shown in its first 1.5 s.
        ShellTracker tracker;double worst=0;bool shown=false;
        const std::size_t start=SampleAt(f.landingTime-16);
        for(std::size_t i=start;i+1<f.at.size();++i){
            const double age=(i-start)*.01;Vector p=f.at[i];
            if(age<.6){const double k=1-age/.6;p.x+=3000*k;p.y-=2000*k*k;p.z+=1500*k;}
            const auto out=tracker.Update({Shell(p)},i*.01,0);
            if(age<1.5)Expect(out.empty(),"NotShownUntilSettled: shown in the first 1.5 s");
            for(const auto& o:out){shown=true;worst=std::max(worst,(o.point-f.landing).Length());}
        }
        Expect(shown,"NotShownUntilSettled: never shown");
        Expect(worst<=1500,"NotShownUntilSettled: shown more than 15 m from the landing");
    }
    {   // EasesToNewEstimate: a shown mark glides to a new estimate (at most
        // 0.5 m per 10 ms read) and arrives within 3 s.
        ShellTracker tracker;const Flight other=MakeFlight({15000,500,30000});
        Vector previous{};bool have=false;double worst=0;std::vector<ShellImpact> out;
        const std::size_t switchAt=SampleAt(f.landingTime-12),end=SampleAt(f.landingTime-6);
        for(std::size_t i=SampleAt(f.landingTime-15);i<end;++i){
            out=tracker.Update({Shell(i<switchAt?f.at[i]:other.at[i])},i*.01,0);
            if(out.empty())continue;
            if(have)worst=std::max(worst,(out[0].point-previous).Length());
            previous=out[0].point;have=true;
        }
        Expect(worst<=50,"EasesToNewEstimate: mark jumped");
        Expect(!out.empty()&&(out[0].point-other.landing).Length()<300,"EasesToNewEstimate: mark did not reach the new estimate");
    }
    {   // StopsOnHigherGround (live 2026-12-10, 4 of 94 shells): a shell that
        // hits terrain above the player's ground height sits still for a
        // second; the estimates across the stop put the landing 9-460 s away
        // and up to 50 m off. The countdown never climbs, and once it has run
        // out the shell is not shown again.
        ShellTracker tracker;const double terrain=3000;
        std::size_t stop=f.at.size()-1;
        while(f.at[stop].z<terrain)--stop;
        double previous=-1,previousTime=0,worst=0;bool after=false;
        std::mt19937 rng(5);std::uniform_real_distribution<double> jitter(-5,5);
        for(std::size_t i=SampleAt(f.landingTime-12);i<stop+200;++i){
            Vector p=f.at[std::min(i,stop)];
            if(i>stop){p.x+=2.*(i-stop);p.y+=jitter(rng);p.z+=jitter(rng);} // rolls 2 m/s, settles
            const auto out=tracker.Update({Shell(p)},i*.01,0);
            if(out.empty()){if(previous>=0)after=true;continue;}
            Expect(!after,"StopsOnHigherGround: shown again after the countdown ran out");
            if(previous>=0)worst=std::max(worst,out[0].secondsLeft-(previous-(i*.01-previousTime)));
            previous=out[0].secondsLeft;previousTime=i*.01;
        }
        Expect(previous>=0&&worst<=.05,"StopsOnHigherGround: countdown climbed after the shell stopped");
    }
    {   // MortarLabelShowsDistance (Garrett 2026-12-10: the dot's distance is
        // hard to judge): countdown, then whole metres to the landing.
        Expect(MortarLabel(8.44,37.4)=="8.4 s  37 m","MortarLabelShowsDistance: label");
        Expect(MortarLabel(.04,5.6)=="0.0 s  6 m","MortarLabelShowsDistance: rounding");
    }
    {   // ShellAddressReused (review 2026-12-11): a new shell that gets the
        // address of one that just landed starts a fresh track and is shown.
        ShellTracker tracker;bool shownB=false;const std::size_t end=f.at.size()-1;
        for(std::size_t i=SampleAt(f.landingTime-12);i<=end;++i)tracker.Update({Shell(f.at[i])},i*.01,0);
        const double startB=end*.01+.05;
        for(std::size_t i=0;i+1<f.at.size();++i){
            const auto out=tracker.Update({Shell(f.at[i])},startB+i*.01,0);
            if(i*.01>4&&!out.empty())shownB=true;
        }
        Expect(shownB,"ShellAddressReused: the second shell on a reused address never shown");
    }
    {   // ReuseAfterStillShell (review 2026-12-11): a shell that sat still
        // before its address was reused is measured from its last read, not
        // its last move, so the new shell starts fresh (not shown at once).
        ShellTracker tracker;const std::size_t still=SampleAt(f.landingTime-10);
        for(std::size_t i=SampleAt(f.landingTime-13);i<=still;++i)tracker.Update({Shell(f.at[i])},i*.01,0);
        for(std::size_t i=still+1;i<=still+100;++i)tracker.Update({Shell(f.at[still])},i*.01,0);
        Expect((f.at[still]-f.at[50]).Length()>15000,"ReuseAfterStillShell: test shells too close");
        for(std::size_t i=0;i<100;++i)
            Expect(tracker.Update({Shell(f.at[50+i])},(still+101+i)*.01,0).empty(),"ReuseAfterStillShell: new shell inherited the old track");
    }
    {   // EarlyCountdownRecovers (review 2026-12-11): when the settled
        // estimate moves 4 s later with 3 s shown, the countdown catches up
        // instead of running out and hiding the shell before it lands.
        const std::size_t at=SampleAt(f.landingTime-3);
        const Vector v=(f.at[at+1]-f.at[at-1])*(1/.02);
        const Flight late=MakeFlight({v.x,v.y,1000},f.at[at]);
        Expect(late.landingTime>6.5,"EarlyCountdownRecovers: later flight too short");
        ShellTracker tracker;bool shown=false;double lastShown=-1;
        for(std::size_t i=SampleAt(f.landingTime-12);i<at+late.at.size();++i){
            const Vector p=i<at?f.at[i]:late.at[i-at];
            const auto out=tracker.Update({Shell(p)},i*.01,0);
            if(!out.empty()){shown=true;lastShown=i*.01;}
        }
        Expect(shown&&lastShown>=at*.01+late.landingTime-.5,"EarlyCountdownRecovers: shell hidden before it landed");
    }
    {   // ResumesAfterShortGap: 0.4 s without reads keeps a shown shell.
        ShellTracker tracker;std::vector<ShellImpact> out;const std::size_t start=SampleAt(f.landingTime-12);
        for(std::size_t i=start;i<start+300;++i)out=tracker.Update({Shell(f.at[i])},i*.01,0);
        Expect(out.size()==1,"ResumesAfterShortGap: not shown before the gap");
        for(std::size_t i=start+300;i<start+340;++i)tracker.Update({},i*.01,0);
        out=tracker.Update({Shell(f.at[start+340])},(start+340)*.01,0);
        Expect(out.size()==1,"ResumesAfterShortGap: 0.4 s gap restarted the shell");
    }
    {   // NoPredictionWhileTooFewSamples
        ShellTracker tracker;std::vector<ShellImpact> out;
        for(std::size_t i=100;i<105;++i)out=tracker.Update({Shell(f.at[i])},i*.01,0);
        Expect(out.empty(),"NoPredictionWhileTooFewSamples: predicted from 5 samples");
    }
    {   // DuplicateSamplesIgnored: each game frame read three times.
        ShellTracker tracker;std::vector<ShellImpact> out;const double now=f.landingTime-10;
        for(std::size_t i=SampleAt(now-2);i<=SampleAt(now);++i)
            for(int k=0;k<3;++k)out=tracker.Update({Shell(f.at[i])},i*.01+k*.003,0);
        Expect(out.size()==1&&(out[0].point-f.landing).Length()<300,"DuplicateSamplesIgnored: repeated reads skew the estimate");
    }
    {   // TrackerKeepsShellAcrossMissedReads: a few missed reads keep the
        // shell shown; more than ForgetAfter (0.5 s) gone forgets it.
        ShellTracker tracker;std::vector<ShellImpact> out;
        for(std::size_t i=500;i<=720;++i)out=tracker.Update({Shell(f.at[i])},i*.01,0);
        Expect(out.size()==1,"TrackerKeepsShellAcrossMissedReads: not shown after 2.2 s");
        for(std::size_t i=721;i<=725;++i)tracker.Update({},i*.01,0);
        out=tracker.Update({Shell(f.at[726])},7.26,0);
        Expect(out.size()==1,"TrackerKeepsShellAcrossMissedReads: missed reads restarted the shell");
        for(std::size_t i=727;i<=790;++i)tracker.Update({},i*.01,0);
        for(std::size_t i=791;i<=800;++i)out=tracker.Update({Shell(f.at[i])},i*.01,0);
        Expect(out.empty(),"TrackerKeepsShellAcrossMissedReads: history kept after 0.6 s gone");
    }
    {   // GrenadesIgnored
        ShellTracker tracker;std::vector<ShellImpact> out;
        for(std::size_t i=500;i<=560;++i)out=tracker.Update({Shell(f.at[i],ProjectileKind::Grenade)},i*.01,0);
        Expect(out.empty(),"GrenadesIgnored: grenade got an impact prediction");
    }
    {   // PastImpactDropped: descending shell already below the ground height.
        ShellTracker tracker;std::vector<ShellImpact> out;const std::size_t end=f.at.size()-1;
        for(std::size_t i=end-60;i<=end;++i)out=tracker.Update({Shell(f.at[i])},i*.01,f.at[end-80].z);
        Expect(out.empty(),"PastImpactDropped: impact in the past shown");
    }
    std::cout<<"PASS: mortar shell drag model predicts impact point and time, steady under noise, waits for samples, ignores repeated reads, grenades and past impacts, forgets missing shells\n";
}
}
