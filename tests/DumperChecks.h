#pragma once
#include "DiscoveryChecks.h"
#include "../src/tools/Dumper.h"

// Reflection/dumper checks over synthetic GUObjectArray + FNamePool memory.
// Layouts are layout-faithful to the stock UE5 reflection model the dumper
// targets; addresses are fake. Covers anchor verification, layout detection,
// the inherited FProperty walk, spec resolution states, and failure paths.
namespace OptimizationTests::DumpTests {
using namespace Wardogs;
namespace Refl = Wardogs::Dump::Refl;

namespace Fixture {
    inline constexpr std::uint64_t base=0x10000000,objectsRva=MapDiagnostic::ObjectsRva;
    inline constexpr std::uint64_t chunkTable=0x100000000,chunk=0x100010000,nameBlock=0x140000000;
    inline constexpr std::uint64_t metaClass=0x110000000,scriptStructMeta=0x110001000;
    inline constexpr std::uint64_t clsActor=0x110010000,clsPawn=0x110020000,clsMover=0x110030000,
        clsRefSkeleton=0x110040000,clsWorld=0x110050000,clsEngine=0x110060000,
        clsScene=0x110070000,clsVitality=0x110080000,clsVitalityState=0x110090000;
    inline constexpr std::uint64_t fcObject=0x120000000,fcStruct=0x120001000,fcFloat=0x120002000,
        fcArray=0x120003000,fcInt=0x120004000;
    inline constexpr std::uint64_t worldInstance=0x200000000,engineInstance=0x210000000;
    inline std::uint64_t Field(int index){return 0x130000000+std::uint64_t(index)*0x1000;}

    inline void PutRaw(Memory& m,std::uint64_t address,const void* data,size_t size){
        auto& bytes=m.data[address];bytes.resize(size);std::memcpy(bytes.data(),data,size);
    }
    template<class T> inline void PutAt(Memory& m,std::uint64_t address,const T& value){
        PutRaw(m,address,&value,sizeof(value));
    }
    // Name ids: sequential, block 0, first pool layout (stride 8, header at +8, data at +0xC).
    inline void PutName(Memory& m,std::uint32_t id,const std::string& text){
        const auto entry=nameBlock+std::uint64_t(id&0xFFFF)*8;
        PutAt(m,entry+8,static_cast<std::uint16_t>(text.size()<<6));
        PutRaw(m,entry+0xC,text.data(),text.size());
    }
    inline void PutObject(Memory& m,std::uint64_t address,std::uint64_t klass,std::uint32_t name){
        PutAt(m,address+Refl::ObjectClass,klass);
        PutAt(m,address+Refl::ObjectName,name);
    }
    inline void PutStruct(Memory& m,std::uint64_t address,std::uint64_t klass,std::uint32_t name,
                          std::uint64_t super,std::uint64_t children,std::int32_t size){
        PutObject(m,address,klass,name);
        PutAt(m,address+Refl::StructSuper,super);
        PutAt(m,address+Refl::StructChildProperties,children);
        PutAt(m,address+Refl::StructPropertiesSize,size);
    }
    inline void PutField(Memory& m,std::uint64_t address,std::uint64_t fclass,std::uint32_t name,
                         std::uint64_t next,std::int32_t offset,std::int32_t size,std::uint64_t inner=0){
        PutAt(m,address+Refl::FFieldClass,fclass);
        PutAt(m,address+Refl::FFieldName,name);
        PutAt(m,address+Refl::FFieldNext,next);
        PutAt(m,address+Refl::PropertyOffset,offset);
        PutAt(m,address+Refl::PropertyElementSize,size);
        PutAt(m,address+Refl::PropertyArrayDim,std::int32_t{1});
        if(inner)PutAt(m,address+Refl::PropertyInner,inner);
    }

    inline void Build(Memory& m,bool objectAtEntryStart=false){
        // FNamePool and global anchors.
        PutAt(m,base+Offsets::GNames+Offsets::NamePoolBlocks,nameBlock);
        PutAt(m,base+Offsets::GWorld,worldInstance);
        PutAt(m,base+Offsets::GEngine,engineInstance);
        const std::pair<std::uint32_t,const char*> names[]{
            {0x020,"Class"},{0x040,"ScriptStruct"},{0x060,"Actor"},{0x080,"Pawn"},{0x0A0,"WDMoverCharacter"},
            {0x0C0,"ReferenceSkeleton"},{0x0E0,"World"},{0x100,"GameEngine"},{0x120,"ObjectProperty"},{0x140,"StructProperty"},
            {0x160,"FloatProperty"},{0x180,"ArrayProperty"},{0x1A0,"IntProperty"},{0x1C0,"SceneComponent"},
            {0x1E0,"RootComponent"},{0x200,"PlayerState"},{0x220,"VitalityComponent"},{0x240,"CurrentDeathState"},
            {0x260,"BleedoutTimer"},{0x280,"RawRefBoneInfo"},{0x2A0,"GameState"},{0x2C0,"GameInstance"},
            {0x2E0,"WDVitalityComponent"},{0x300,"MaxHealth"},{0x320,"CurrentHealth"},
            {0x340,"WDCharacterVitalityState"},{0x360,"CurrentBleedoutState"},{0x380,"TheWorld"},{0x3A0,"TheEngine"},
            {0x3C0,"WDMoverCharacter_C"},{0x3E0,"Mesh"},{0x400,"Junk"},
        };
        for(const auto& [id,text]:names)PutName(m,id,text);

        // Reflected type objects. UClass objects have class == the "Class"
        // metaclass; UScriptStructs have class == "ScriptStruct".
        PutObject(m,metaClass,metaClass,0x020);
        PutObject(m,scriptStructMeta,metaClass,0x040);
        PutStruct(m,clsActor,metaClass,0x060,0,Field(0),0x1F0);
        PutStruct(m,clsPawn,metaClass,0x080,clsActor,Field(1),0x2F0);
        PutStruct(m,clsMover,metaClass,0x0A0,clsPawn,Field(2),0x900);
        PutStruct(m,clsRefSkeleton,scriptStructMeta,0x0C0,0,Field(5),0x2F0);
        PutStruct(m,clsWorld,metaClass,0x0E0,0,Field(6),0x200);
        PutStruct(m,clsEngine,metaClass,0x100,0,Field(7),0x1300);
        PutStruct(m,clsScene,metaClass,0x1C0,0,0,0x200);
        PutStruct(m,clsVitality,metaClass,0x2E0,0,Field(8),0x140);
        PutStruct(m,clsVitalityState,scriptStructMeta,0x340,0,Field(10),0x20);
        // Live instances: own names are not class names; the class pointer identifies them.
        PutObject(m,worldInstance,clsWorld,0x380);
        PutObject(m,engineInstance,clsEngine,0x3A0);
        // FFieldClass objects: name id at +0.
        PutAt(m,fcObject+Refl::FFieldClassName,std::uint32_t{0x120});
        PutAt(m,fcStruct+Refl::FFieldClassName,std::uint32_t{0x140});
        PutAt(m,fcFloat+Refl::FFieldClassName,std::uint32_t{0x160});
        PutAt(m,fcArray+Refl::FFieldClassName,std::uint32_t{0x180});
        PutAt(m,fcInt+Refl::FFieldClassName,std::uint32_t{0x1A0});
        // FProperty chains.
        PutField(m,Field(0),fcObject,0x1E0,0,0x1C0,8,clsScene);                // Actor::RootComponent
        PutField(m,Field(1),fcObject,0x200,0,0x2D8,8);                         // Pawn::PlayerState
        PutField(m,Field(2),fcObject,0x220,Field(3),0x748,8,clsVitality);      // WDMoverCharacter::VitalityComponent
        PutField(m,Field(3),fcStruct,0x240,Field(4),0x804,0x20,clsVitalityState); // ::CurrentDeathState
        PutField(m,Field(4),fcFloat,0x260,0,0x829,4);                          // ::BleedoutTimer
        PutField(m,Field(5),fcArray,0x280,0,0x2E0,0x10,Field(9));              // ReferenceSkeleton::RawRefBoneInfo
        PutField(m,Field(9),fcStruct,0x3E0,0,0,0xC);                           //   inner: StructProperty
        PutField(m,Field(6),fcObject,0x2A0,0,0x1B0,8);                         // World::GameState
        PutField(m,Field(7),fcObject,0x2C0,0,0x12C8,8);                        // GameEngine::GameInstance
        PutField(m,Field(8),fcFloat,0x300,Field(11),0x134,4);                  // WDVitalityComponent::MaxHealth
        PutField(m,Field(11),fcFloat,0x320,0,0x130,4);                         // WDVitalityComponent::CurrentHealth
        PutField(m,Field(10),fcInt,0x360,0,0x1C,4);                            // WDCharacterVitalityState::CurrentBleedoutState

        // GUObjectArray header + one chunk. Low bits set on the chunk pointer
        // exercise the alignment mask.
        const std::uint64_t objects[]={metaClass,scriptStructMeta,clsActor,clsPawn,clsMover,
            clsRefSkeleton,clsWorld,clsEngine,clsScene,clsVitality,clsVitalityState,
            worldInstance,engineInstance,0x10,0xDEADBEEF};
        const int count=int(std::size(objects));
        PutAt(m,base+objectsRva+0x00,chunkTable);
        PutAt(m,base+objectsRva+0x14,count);
        PutAt(m,base+objectsRva+0x1C,1);
        PutAt(m,chunkTable,chunk|0xFULL);
        for(int i=0;i<count;++i)
            PutAt(m,chunk+std::uint64_t(i)*24+(objectAtEntryStart?0:0x10),objects[i]);
    }
}

inline void DumperChecks() {
    using namespace Fixture;
    // Anchor verification and layout detection on healthy memory.
    Memory mem;Build(mem);
    Reader reader(base,[&](auto a,auto d,auto n){return mem.Read(a,d,n);});
    Wardogs::Dump::Reflection reflection(base,reader);
    const auto report=reflection.Verify(objectsRva);
    Check(report.Ok(),"anchors rejected on healthy mock memory");
    Check(report.arrayLayout==0&&report.itemLayout==0,"layout detection picked the wrong candidate");
    Check(report.world&&report.worldClass=="World","GWorld instance misclassified");
    Check(report.engine&&report.engineClass=="GameEngine","GEngine instance misclassified");
    Check(report.numElements==15&&report.numChunks==1,"GObjects header misread");

    // Alternate FUObjectItem layout (object pointer at +0) must be detected.
    {Memory alt;Build(alt,true);
     Reader r(base,[&](auto a,auto d,auto n){return alt.Read(a,d,n);});
     Wardogs::Dump::Reflection refl(base,r);
     const auto altReport=refl.Verify(objectsRva);
     Check(altReport.Ok()&&altReport.itemLayout==1,"object-at-+0 entry layout not detected");}

    // A dead name pool must fail verification cleanly, not crash or pass.
    {Memory broken;Build(broken);broken.data.erase(base+Offsets::GNames+Offsets::NamePoolBlocks);
     Reader r(base,[&](auto a,auto d,auto n){return broken.Read(a,d,n);});
     Wardogs::Dump::Reflection refl(base,r);
     const auto bad=refl.Verify(objectsRva);
     Check(!bad.names&&!bad.Ok(),"dead FNamePool accepted");}

    // Full pipeline: scan, dump, resolve specs.
    auto result=Wardogs::Dump::DumpOffsets(reflection,objectsRva);
    Check(result.anchors.Ok(),"pipeline anchors failed");
    // 15 entries, two of them junk: only the 13 readable objects are reported.
    Check(result.objectsScanned==13,"object scan count wrong");
    auto findClass=[&](const std::string& name)->const Wardogs::Dump::ClassDump*{
        for(const auto& c:result.classes)if(c.name==name)return &c;return nullptr;
    };
    const auto* mover=findClass("WDMoverCharacter");
    Check(mover&&!mover->scriptStruct&&mover->complete,"WDMoverCharacter not dumped");
    // Inherited members arrive with their declaring class as owner.
    auto findMember=[](const Wardogs::Dump::ClassDump& c,const std::string& name)->const Wardogs::Dump::MemberInfo*{
        for(const auto& m:c.members)if(m.name==name)return &m;return nullptr;
    };
    const auto* vitality=findMember(*mover,"VitalityComponent");
    const auto* root=findMember(*mover,"RootComponent");
    const auto* playerState=findMember(*mover,"PlayerState");
    Check(vitality&&vitality->offset==0x748&&vitality->owner=="WDMoverCharacter"&&vitality->target=="WDVitalityComponent",
        "own member walk failed");
    Check(root&&root->offset==0x1C0&&root->owner=="Actor","inherited member missing from super walk");
    Check(playerState&&playerState->offset==0x2D8&&playerState->owner=="Pawn","mid-chain inherited member missing");
    const auto* skeleton=findClass("ReferenceSkeleton");
    Check(skeleton&&skeleton->scriptStruct,"script struct not dumped");
    const auto* bones=findMember(*skeleton,"RawRefBoneInfo");
    Check(bones&&bones->offset==0x2E0&&bones->type=="ArrayProperty"&&bones->target=="StructProperty",
        "array inner type not resolved");

    auto findSpec=[&](const std::string& name)->const Wardogs::Dump::ResolvedSpec*{
        for(const auto& s:result.specs)if(s.spec.constant==name)return &s;return nullptr;
    };
    using S=Wardogs::Dump::ResolveStatus;
    Check(findSpec("ActorRootComponent")->status==S::Match,"cited offset failed to match");
    Check(findSpec("VitalityComponent")->status==S::Match,"component offset failed to match");
    Check(findSpec("BleedoutState")->status==S::Match&&findSpec("BleedoutState")->owner=="WDMoverCharacter",
        "substring fallback failed");
    Check(findSpec("GameInstanceAlt")->status==S::Match,"uncited engine member lookup failed");
    Check(findSpec("RawRefBoneInfo")->status==S::Match,"script-struct member lookup failed");
    Check(findSpec("VitalityCurrent")->status==S::Differs&&findSpec("VitalityCurrent")->offset==0x130,
        "disabled current-health offset should differ from zero");
    Check(findSpec("MoverMesh")->status==S::NotFound&&findSpec("MoverMesh")->note=="class not present in dump",
        "missing class should be reported, not guessed");
    Check(findSpec("InventoryHeldItem")->status==S::NotFound,"global search matched nothing but did not report it");

    // ResolveSpecs state machine over hand-built dumps: Differs and Ambiguous.
    {Wardogs::Dump::ClassDump a,b;
     a.name="Alpha";a.members.push_back({"Shared","FloatProperty","","Alpha",0x100,4,1});
     b.name="Beta";b.members.push_back({"Shared","FloatProperty","","Beta",0x200,4,1});
     a.members.push_back({"Unique","IntProperty","","Alpha",0x108,4,1});
     const std::vector<Wardogs::Dump::OffsetSpec> specs{
         {"DiffersSpec","Alpha","Unique","",0x104},
         {"AmbiguousSpec","","","Shared",0x100},
         {"ClassScopedSpec","Beta","Shared","",0x200},
     };
     const auto resolved=Wardogs::Dump::ResolveSpecs({a,b},specs);
     Check(resolved[0].status==S::Differs&&resolved[0].offset==0x108,"differing offset not reported");
     Check(resolved[1].status==S::Ambiguous&&resolved[1].candidates.size()==2,"ambiguity not reported");
     Check(resolved[2].status==S::Match,"class-scoped lookup failed");}

    // Generated header reflects the comparison without hiding unresolved entries.
    const auto header=Wardogs::Dump::GenerateHeader(result);
    Check(header.find("MATCH")!=std::string::npos&&header.find("NOTFOUND")!=std::string::npos&&
          header.find("WDMoverCharacter")!=std::string::npos,"generated header missing annotations");
    Check(header.find("inline constexpr std::uint64_t VitalityCurrent = 0x130;")!=std::string::npos,
        "differing offset not emitted with the live value");
    Check(header.find("inline constexpr std::uint64_t MoverMesh = 0x3A0;")!=std::string::npos,
        "unresolved offset did not keep its current value");

    std::cout<<"PASS: anchor verification, layout auto-detect, inherited property walk, spec resolution, header generation\n";
}
}
