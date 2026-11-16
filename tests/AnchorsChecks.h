#pragma once
#include "DiscoveryChecks.h"
#include "../src/tools/Anchors.h"

// Anchor-discovery checks over a synthetic module image. PE headers, .text
// (with a decoy and a real FNamePool LEA pattern) and .data (name pool,
// GUObjectArray, live-instance globals, a decoy header) are built as
// contiguous section images, because anchor scanning bulk-reads whole
// sections — unlike the per-field fixtures in Discovery/DumperChecks.
namespace OptimizationTests::AnchorsTests {
using namespace Wardogs;
namespace Dump = Wardogs::Dump;

namespace Fixture {
    inline constexpr std::uint64_t base=0x10000000;
    inline constexpr std::uint64_t textRva=0x1000,textSize=0x2000;
    inline constexpr std::uint64_t dataRva=0x4000,dataSize=0x10000;
    // In-section RVAs.
    inline constexpr std::uint64_t objectsRva=0x6000,chunkTableRva=0x6800,chunkRva=0x6900;
    inline constexpr std::uint64_t poolRva=0x7000;
    // The name block lives in allocator memory outside the module image, as a
    // real FNamePool block does; the in-image pool holds only the table
    // entries. One block per populated shard, like the live allocator.
    inline std::uint64_t BlockForShard(std::uint32_t shard){return 0x300000000+std::uint64_t(shard)*0x10000;}
    inline constexpr std::uint64_t blockVa=0x300000000;
    inline constexpr std::uint64_t gworldRva=0x8000,gengineRva=0x8008,decoyWorldRva=0x8010,decoyObjectsRva=0x8800;
    inline constexpr std::uint64_t badPoolRva=0x9000;
    // Heap-like object addresses (outside the module image, as in a real process).
    inline constexpr std::uint64_t metaClass=0x200000000,clsWorld=0x200001000,clsEngine=0x200002000,clsPawn=0x200003000,
        clsActor=0x200004000,clsComponent=0x200005000;
    inline constexpr std::uint64_t worldInstance=0x210000000,gameInstance=0x220000000,
        localPlayersData=0x221000000,localPlayer=0x222000000,controller=0x230000000,pawn=0x240000000,
        engineInstance=0x250000000;
    // Name ids spread across three pool shards (high 16 bits = shard), so the
    // bootstrap's multi-shard prefilter sees the same structure as a live pool.
    // Within a shard, ids sit 8 apart: entries land 64 bytes apart, so the
    // inline string data of the mock pool layout never overlaps a neighbor's header.
    inline constexpr std::uint32_t nameClass=8,nameScriptStruct=16,nameTheWorld=24,nameTheEngine=32,
        nameWorld=0x10008,nameGameEngine=0x10010,nameComponent=0x10018,
        namePawn=0x20008,nameGameInstance=0x20010,nameActor=0x20018;

    template<class T> inline void Poke(std::vector<std::uint8_t>& image,std::uint64_t offset,const T& value){
        std::memcpy(image.data()+offset,&value,sizeof(value));
    }
    inline void PokeRaw(std::vector<std::uint8_t>& image,std::uint64_t offset,const void* data,size_t size){
        std::memcpy(image.data()+offset,data,size);
    }
    inline void PutRaw(Memory& m,std::uint64_t address,const void* data,size_t size){
        auto& bytes=m.data[address];bytes.resize(size);std::memcpy(bytes.data(),data,size);
    }
    template<class T> inline void PutAt(Memory& m,std::uint64_t address,const T& value){
        PutRaw(m,address,&value,sizeof(value));
    }

    inline void BuildPeHeaders(std::vector<std::uint8_t>& image){
        constexpr std::uint32_t pe=0x80;
        Poke(image,0x3C,pe);
        PokeRaw(image,pe,"PE\0\0",4);
        Poke(image,pe+6,std::uint16_t{2});        // NumberOfSections
        Poke(image,pe+0x14,std::uint16_t{0xF0});  // SizeOfOptionalHeader
        Poke(image,pe+0x18,std::uint16_t{0x20B}); // PE32+ magic
        const std::uint32_t table=pe+0x18+0xF0;
        PokeRaw(image,table,".text\0\0\0",8);
        Poke(image,table+8,std::uint32_t(textSize));
        Poke(image,table+0xC,std::uint32_t(textRva));
        Poke(image,table+0x10,std::uint32_t(textSize));
        PokeRaw(image,table+40,".data\0\0\0",8);
        Poke(image,table+40+8,std::uint32_t(dataSize));
        Poke(image,table+40+0xC,std::uint32_t(dataRva));
        Poke(image,table+40+0x10,std::uint32_t(dataSize));
    }
    // 74 09 48 8D 15 <rel32> EB 16 — the LEA target is what the scanner resolves.
    inline void PlantPoolPattern(std::vector<std::uint8_t>& text,std::uint64_t fileOffset,std::uint64_t targetRva){
        Poke(text,fileOffset,std::uint8_t{0x74});Poke(text,fileOffset+1,std::uint8_t{0x09});
        Poke(text,fileOffset+2,std::uint8_t{0x48});Poke(text,fileOffset+3,std::uint8_t{0x8D});Poke(text,fileOffset+4,std::uint8_t{0x15});
        const auto rel=std::int32_t(targetRva-(textRva+fileOffset)-9); // RIP-relative: LEA ends at hit+9
        Poke(text,fileOffset+5,rel);
        Poke(text,fileOffset+9,std::uint8_t{0xEB});Poke(text,fileOffset+10,std::uint8_t{0x16});
    }
    // UE 5.4.4+ inlined lazy-init pair: 4C 8D 05 <rel32> (lea r8) followed
    // within the pair window by 48 8D 0D <rel32> (lea rcx), both targeting
    // the same pool address. RIP-relative: each LEA ends at its own hit+7.
    inline void PlantLazyPair(std::vector<std::uint8_t>& text,std::uint64_t fileOffset,std::uint64_t targetRva){
        Poke(text,fileOffset,std::uint8_t{0x4C});Poke(text,fileOffset+1,std::uint8_t{0x8D});Poke(text,fileOffset+2,std::uint8_t{0x05});
        Poke(text,fileOffset+3,std::int32_t(targetRva-(textRva+fileOffset)-7));
        Poke(text,fileOffset+7,std::uint8_t{0x90});Poke(text,fileOffset+8,std::uint8_t{0x90}); // filler
        const auto j=fileOffset+9;
        Poke(text,j,std::uint8_t{0x48});Poke(text,j+1,std::uint8_t{0x8D});Poke(text,j+2,std::uint8_t{0x0D});
        Poke(text,j+3,std::int32_t(targetRva-(textRva+j)-7));
    }
    inline void PlantName(Memory& m,std::uint32_t id,const std::string& text){
        const auto entry=BlockForShard(id>>16)+std::uint64_t(id&0xFFFF)*8;
        PutAt(m,entry+8,std::uint16_t(text.size()<<6));
        PutRaw(m,entry+0xC,text.data(),text.size());
    }
    inline void BuildData(std::vector<std::uint8_t>& data,bool withInstances=true){
        // FNamePool: block pointers at pool+0x20 (NamePoolBlocks), one per
        // shard. Eight populated slots form the allocator run the scanner
        // looks for; only shards 0-2 carry planted entries.
        for(std::uint32_t s=0;s<8;++s) Poke(data,poolRva-dataRva+0x20+s*8,BlockForShard(s));
        // GUObjectArray: build-516586 header layout (objects +0, count +0x14, chunks +0x1C),
        // 24-byte entries with the object pointer at +0x10. Low bits set on the
        // chunk pointer exercise the alignment mask.
        Poke(data,objectsRva-dataRva+0x00,base+chunkTableRva);
        Poke(data,objectsRva-dataRva+0x14,std::int32_t{10});
        Poke(data,objectsRva-dataRva+0x1C,std::int32_t{1});
        Poke(data,chunkTableRva-dataRva,(base+chunkRva)|0xFULL);
        const std::uint64_t objects[]{metaClass,clsWorld,clsEngine,clsPawn,clsActor,clsComponent,
            withInstances?worldInstance:0x10,withInstances?engineInstance:0xDEADBEEF,0x10,0xDEADBEEF};
        for(int i=0;i<10;++i)Poke(data,chunkRva-dataRva+std::uint64_t(i)*24+0x10,objects[i]);
        // Live-instance globals and a decoy copy of the world pointer.
        Poke(data,gworldRva-dataRva,worldInstance);
        Poke(data,gengineRva-dataRva,engineInstance);
        Poke(data,decoyWorldRva-dataRva,worldInstance);
        // Decoy GUObjectArray: sane header fields, but the chunk table is unmapped.
        Poke(data,decoyObjectsRva-dataRva+0x00,std::uint64_t{0x26A00000});
        Poke(data,decoyObjectsRva-dataRva+0x14,std::int32_t{100});
        Poke(data,decoyObjectsRva-dataRva+0x1C,std::int32_t{1});
    }
    inline void PutObject(Memory& m,std::uint64_t address,std::uint64_t klass,std::uint32_t name){
        PutAt(m,address+Dump::Refl::ObjectClass,klass);
        PutAt(m,address+Dump::Refl::ObjectName,name);
    }
    inline void Build(Memory& m,bool withInstances=true){
        std::vector<std::uint8_t> pe(0x600,0),text(textSize,0),data(dataSize,0);
        BuildPeHeaders(pe);
        PlantPoolPattern(text,0x40,badPoolRva); // decoy first: validation must reject it
        PlantPoolPattern(text,0x100,poolRva);
        BuildData(data,withInstances);
        PutRaw(m,base,pe.data(),pe.size());
        PutRaw(m,base+textRva,text.data(),text.size());
        PutRaw(m,base+dataRva,data.data(),data.size());
        // Name entries in the out-of-image block. Low ids are densely packed
        // like a real pool's hardcoded engine names, so SampleNames and the
        // bootstrap's density ranking measure what they would see live.
        PlantName(m,nameClass,"Class");
        PlantName(m,nameScriptStruct,"ScriptStruct");
        PlantName(m,nameWorld,"World");
        PlantName(m,nameGameEngine,"GameEngine");
        PlantName(m,nameTheWorld,"TheWorld");
        PlantName(m,nameTheEngine,"TheEngine");
        PlantName(m,namePawn,"Pawn");
        PlantName(m,nameGameInstance,"GameInstance");
        PlantName(m,nameActor,"Actor");
        PlantName(m,nameComponent,"SceneComponent");
        PlantName(m,0,"None"); // hardcoded EName::None leads every real pool
        for(std::uint32_t id=1;id<=72;++id) {
            if(id==nameClass||id==nameScriptStruct||id==nameTheWorld||id==nameTheEngine) continue;
            char synthetic[8];
            std::snprintf(synthetic,sizeof(synthetic),"Name%02u",id);
            PlantName(m,id,synthetic);
        }
        // Reflected objects and the live possession chain.
        PutObject(m,metaClass,metaClass,nameClass);
        PutObject(m,clsWorld,metaClass,nameWorld);
        PutObject(m,clsEngine,metaClass,nameGameEngine);
        PutObject(m,clsPawn,metaClass,namePawn);
        PutObject(m,clsActor,metaClass,nameActor);
        PutObject(m,clsComponent,metaClass,nameComponent);
        PutObject(m,worldInstance,clsWorld,nameTheWorld);
        PutObject(m,engineInstance,clsEngine,nameTheEngine);
        PutAt(m,worldInstance+Offsets::GameInstance,gameInstance);
        PutAt(m,gameInstance+Offsets::LocalPlayers,Array{localPlayersData,1,4});
        PutAt(m,localPlayersData,localPlayer);
        PutAt(m,localPlayer+Offsets::LocalPlayerController,controller);
        PutAt(m,controller+Offsets::ControllerPawnCurrent,pawn);
        PutAt(m,pawn+Offsets::UObjectClass,clsPawn);
        PutAt(m,engineInstance+Offsets::GameInstance,gameInstance);
    }
}

inline void AnchorsChecks() {
    using namespace Fixture;
    Memory mem;Build(mem);
    Reader reader(base,[&](auto a,auto d,auto n){return mem.Read(a,d,n);});

    // PE parsing.
    const auto sections=Wardogs::Anchors::PeSections(reader,base);
    Check(sections.size()==2&&sections[0].name==".text"&&sections[0].rva==textRva&&sections[0].size==textSize&&
          sections[1].name==".data"&&sections[1].rva==dataRva,"PE section parse failed");
    {Memory broken;broken.data[base].assign(0x600,0); // valid range, garbage contents
     Reader r(base,[&](auto a,auto d,auto n){return broken.Read(a,d,n);});
     Check(Wardogs::Anchors::PeSections(r,base).empty(),"garbage PE headers accepted");}

    // AOB scan finds both planted patterns at their planted addresses.
    const auto hits=Wardogs::Anchors::AobScan(
        [&](std::uint64_t a,void* d,std::size_t n){return reader.ReadRaw(a,d,n);},
        base+textRva,base+textRva+textSize,Wardogs::Anchors::ParseAob("74 09 48 8D 15 ?? ?? ?? ?? EB 16"));
    Check(hits.size()==2&&hits[0]==base+textRva+0x40&&hits[1]==base+textRva+0x100,"AOB scan missed planted patterns");

    // GNames: the decoy pool (first hit) must be rejected by name sampling.
    std::vector<std::string> lines;
    auto log=[&](const std::string& line){lines.push_back(line);};
    const auto gnames=Wardogs::Anchors::FindGNames(reader,base,sections,log);
    Check(gnames==poolRva,"GNames candidate validation picked the wrong pool");
    Check(reader.Name(nameWorld)=="World","name resolution broken after anchor switch");

    // GObjects: the planted table scores; the decoy with an unmapped chunk
    // table must not survive scoring.
    // GObjects: the planted table scores; the decoy with an unmapped chunk
    // table must not survive scoring. Layout-0/layout-1 aliases of the same
    // field addresses are deduplicated.
    const auto candidates=Wardogs::Anchors::FindGObjects(reader,base,sections,log);
    Check(candidates.size()==1&&candidates[0].rva==objectsRva&&candidates[0].score>=4&&
          candidates[0].arrayLayout==0&&candidates[0].itemLayout==0,"GObjects structural scan failed");

    // End to end: anchors, live instances, validated globals.
    const auto result=Wardogs::Anchors::FindAnchors(reader,base,0,log);
    Check(result.gnames==poolRva&&result.gobjects==objectsRva,"anchor pipeline found wrong anchors");
    Check(result.worldInstance==worldInstance&&result.engineInstance==engineInstance,"live instances not found");
    Check(result.gworld.size()==2&&std::find(result.gworld.begin(),result.gworld.end(),gworldRva)!=result.gworld.end(),
        "GWorld value scan or chain validation failed");
    Check(result.gengine.size()==1&&result.gengine[0]==gengineRva,"GEngine value scan or validation failed");

    // At the main menu there is no World instance: GWorld/GEngine stay empty
    // and the run still reports the table anchors cleanly.
    {Memory menu;Build(menu,false);
     Reader r(base,[&](auto a,auto d,auto n){return menu.Read(a,d,n);});
     const auto menuResult=Wardogs::Anchors::FindAnchors(r,base,0,log);
     Check(menuResult.gnames==poolRva&&menuResult.gobjects==objectsRva,"menu-run anchors differ");
     Check(menuResult.worldInstance==0&&menuResult.gworld.empty()&&menuResult.gengine.empty(),
        "menu run should skip GWorld/GEngine");}

    // A module with no matching pattern still recovers GNames: the object
    // name ids of the live object array pin down the pool's block table.
    {Memory empty;Build(empty);
     empty.data[base+textRva].assign(textSize,0); // blank .text
     Reader r(base,[&](auto a,auto d,auto n){return empty.Read(a,d,n);});
     Check(Wardogs::Anchors::FindGNames(r,base,sections,log)==0,"GNames scan accepted a blank .text");
     const auto boot=Wardogs::Anchors::FindAnchors(r,base,0,log);
     Check(boot.gnames==poolRva&&boot.gobjects==objectsRva,"object-name bootstrap recovered wrong anchors");
     Check(boot.gworld.size()==2&&boot.gengine.size()==1,"bootstrap run lost the live-instance globals");}

    // With no live objects at all the bootstrap has nothing to anchor to and
    // must report failure rather than guess a pool.
    {Memory barren;Build(barren);
     auto& data=barren.data[base+dataRva];
     for(int i=0;i<10;++i)Poke(data,chunkRva-dataRva+std::uint64_t(i)*24+0x10,std::uint64_t{0}); // empty chunk
     barren.data[base+textRva].assign(textSize,0); // blank .text as well
     Reader r(base,[&](auto a,auto d,auto n){return barren.Read(a,d,n);});
     Check(Wardogs::Anchors::FindGNamesFromObjects(r,base,sections,
               Wardogs::Anchors::GObjectsCandidate{objectsRva,0,0,24},log)==0,
           "bootstrap guessed a pool with no live objects");}

    // UE 5.4.4+ module whose .text carries only the inlined lazy-init pair:
    // the legacy pattern scan finds nothing and the pair scan recovers the
    // pool, rejecting a decoy pair target first.
    {Memory modern;Build(modern);
     auto& text=modern.data[base+textRva];
     text.assign(textSize,0); // blank .text, then plant pairs only
     PlantLazyPair(text,0x80,badPoolRva);  // decoy pair: validation must reject it
     PlantLazyPair(text,0x180,poolRva);
     Reader r(base,[&](auto a,auto d,auto n){return modern.Read(a,d,n);});
     Check(Wardogs::Anchors::FindGNames(r,base,sections,log)==0,"legacy scan matched a lazy-init-only module");
     Check(Wardogs::Anchors::FindGNamesLazyInit(r,base,sections,log)==poolRva,"lazy-init pair scan missed the pool");
     Check(r.Name(nameWorld)=="World","name resolution broken after lazy-init anchor switch");
     const auto res=Wardogs::Anchors::FindAnchors(r,base,0,log);
     Check(res.gnames==poolRva&&res.gobjects==objectsRva,"FindAnchors failed on a lazy-init-only module");}

    std::cout<<"PASS: PE parse, AOB scan with decoy rejection, GObjects structural scan, live-instance value scans, menu, blank-module bootstrap, barren-object and lazy-init pair paths\n";
}
}
