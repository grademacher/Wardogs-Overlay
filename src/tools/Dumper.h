#pragma once
#include "core/Reader.h"
#include "core/MapProbe.h"
#include <array>
#include <cctype>
#include <functional>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// DMA-side Unreal Engine reflection tools, used by the --verify-anchors and
// --dump-offsets console modes.
//
// --verify-anchors validates the hardcoded global tables (GUObjectArray,
// GNames/FNamePool, GWorld, GEngine) against the live game and auto-detects
// the FUObjectArray header and FUObjectItem layouts, so a game update that
// shifts the layout is reported instead of misread.
//
// --dump-offsets walks GUObjectArray, fully dumps every UStruct whose name
// matches the target filters, resolves each FProperty's Offset_Internal, and
// compares the result against Offsets.h — a direct answer to "did the patch
// move anything?", plus the data to regenerate the header.
//
// Reflection layout constants follow the stock UE4.25+ FField/FProperty
// model, which is unchanged through UE 5.7. Reflected class names carry no
// C++ prefix: the UClass for AActor is named "Actor".
namespace Wardogs::Dump {

namespace Refl {
    // UObject / UStruct / FField / FProperty field offsets (stock UE4.25-5.7).
    inline constexpr std::uint64_t ObjectClass=0x10, ObjectName=0x18;
    // UStruct on this custom build, live-verified 2026-11-15 via --probe-obj
    // chains: Object.super=null, World.super=Object (UWorld derives DIRECTLY
    // from UObject here — flattened hierarchy), PlayerStart.super=
    // NavigationObjectBase. +0x30/+0x38 hold a custom per-class map+count
    // where stock has Super/Children; Children(UField)=0x48.
    inline constexpr std::uint64_t StructSuper=0x40, StructChildProperties=0x50, StructPropertiesSize=0x58;
    inline constexpr std::uint64_t FFieldClass=0x08, FFieldNext=0x18, FFieldName=0x20;
    inline constexpr std::uint64_t FFieldClassName=0x00; // FFieldClass.NamePrivate
    inline constexpr std::uint64_t PropertyArrayDim=0x30, PropertyElementSize=0x34, PropertyOffset=0x44;
    // FObjectPropertyBase.PropertyClass / FStructProperty.Struct / FArrayProperty.Inner.
    inline constexpr std::uint64_t PropertyInner=0x70;

    // Candidate FChunkedFixedUObjectArray headers, relative to the GObjects RVA.
    // First entry is the layout observed in build 516586; second is stock UE5
    // (ObjObjects embedded at FUObjectArray+0x10).
    struct ArrayLayout {std::uint64_t objects,numElements,numChunks;};
    inline constexpr std::array<ArrayLayout,2> ArrayLayouts{{
        {0x00,0x14,0x1C},
        {0x10,0x24,0x2C},
    }};
    // Candidate FUObjectItem layouts: {entry size, object pointer offset}.
    // First entry is build 516586 (24-byte entries, object at +0x10).
    struct ItemLayout {std::uint64_t size,object;};
    inline constexpr std::array<ItemLayout,4> ItemLayouts{{
        {24,0x10},
        {24,0x00},
        {32,0x10},
        {32,0x00},
    }};
}

inline bool ContainsCI(const std::string& text,const std::string& needle) {
    if(needle.empty()||needle.size()>text.size()) return false;
    auto fold=[](std::string s){for(auto& c:s)c=char(std::tolower(static_cast<unsigned char>(c)));return s;};
    return fold(text).find(fold(needle))!=std::string::npos;
}

struct AnchorReport {
    bool header{},walk{},names{},world{},engine{};
    int arrayLayout{-1},itemLayout{-1};
    int numElements{},numChunks{};
    int sampledEntries{},validObjects{},resolvedNames{};
    std::uint64_t worldPointer{},enginePointer{};
    std::string worldClass,engineClass;
    // Core anchors (object table + name pool) are usable even at the main
    // menu; GWorld/GEngine need a loaded level and are reported separately.
    bool Ok() const { return header&&walk&&names; }
    // Name-independent acceptance bar: the comparison name pool is
    // unreachable via DMA on current builds, so a structurally valid object
    // table is sufficient for the (name-independent) overlay.
    bool StructuralOk() const { return header&&walk; }
};

struct MemberInfo {
    std::string name,type,target,owner;
    std::uint32_t offset{},size{};
    int arrayDim{1};
};
struct ClassDump {
    std::string name;
    std::uint64_t address{};
    std::uint32_t size{};
    bool scriptStruct{},complete{true};
    std::vector<MemberInfo> members;
};

class Reflection {
    std::uint64_t base_,objectsRva_{};
    Reader& reader_;
    Reader::PrefetchFn prefetch_;
    std::unordered_map<std::uint64_t,std::string> classNames_;
    const Refl::ArrayLayout* array_{};
    const Refl::ItemLayout* item_{};
public:
    Reflection(std::uint64_t base,Reader& reader,Reader::PrefetchFn prefetch={})
        :base_(base),reader_(reader),prefetch_(std::move(prefetch)) {}

    std::string ObjectName(std::uint64_t object) {
        std::uint32_t id{};
        return reader_.Read(object+Refl::ObjectName,id)?reader_.Name(id):std::string{};
    }
    // Name of the object's reflected class, e.g. "World" for the UWorld instance.
    std::string ClassName(std::uint64_t object) {
        if(auto it=classNames_.find(object);it!=classNames_.end()) return it->second;
        std::uint64_t klass{};
        if(!reader_.Read(object+Refl::ObjectClass,klass)||!Pointer(klass)) return {};
        auto name=ObjectName(klass);
        if(classNames_.size()>8192) classNames_.clear();
        if(!name.empty()) classNames_[object]=name;
        return name;
    }
    std::uint64_t GlobalPointer(std::uint64_t rva) {
        std::uint64_t p{};
        return reader_.Read(base_+rva,p)&&Pointer(p)?p:0;
    }

    // Sample spread entries under every candidate layout pair and keep the
    // combination that resolves the most object names. A wrong layout scores
    // near zero because neither class pointers nor name ids land where reads
    // expect them.
    AnchorReport Verify(std::uint64_t objectsRva) {
        AnchorReport report;
        struct Candidate {
            const Refl::ArrayLayout* a;const Refl::ItemLayout* i;
            std::int32_t count,chunks;int score,valid,sampled;
        } best{};
        for(const auto& array:Refl::ArrayLayouts) {
            std::uint64_t objects{};
            std::int32_t count{},chunks{};
            if(!reader_.Read(base_+objectsRva+array.objects,objects)||!Pointer(objects)) continue;
            if(!reader_.Read(base_+objectsRva+array.numElements,count)||count<=0||count>4000000) continue;
            if(!reader_.Read(base_+objectsRva+array.numChunks,chunks)||chunks<=0||chunks>1024) continue;
            if((std::uint64_t(count)+65535)/65536>std::uint64_t(chunks)) continue;
            for(const auto& item:Refl::ItemLayouts) {
                Candidate c{&array,&item,count,chunks,0,0,0};
                // Up to 12 windows of 32 entries spread across the whole table.
                const int windows=12,window=32;
                for(int w=0;w<windows;++w) {
                    const int last=std::max(0,count-window);
                    const int start=static_cast<int>(std::int64_t(last)*w/(windows-1>0?windows-1:1));
                    std::uint64_t chunk{};
                    if(!reader_.Read(objects+std::uint64_t(start/65536)*8,chunk)) continue;
                    chunk&=~0xFULL;
                    if(!Pointer(chunk)) continue;
                    for(int e=0;e<window;++e) {
                        std::uint64_t object{};
                        ++c.sampled;
                        if(!reader_.Read(chunk+std::uint64_t((start+e)%65536)*item.size+item.object,object)||!Pointer(object)) continue;
                        std::uint64_t klass{};std::uint32_t id{};
                        if(!reader_.Read(object+Refl::ObjectClass,klass)||!Pointer(klass)) continue;
                        if(!reader_.Read(object+Refl::ObjectName,id)) continue;
                        ++c.valid;
                        if(!reader_.Name(id).empty()) ++c.score;
                    }
                }
                if(c.score>best.score||(c.score==best.score&&c.valid>best.valid)) best=c;
            }
        }
        report.sampledEntries=best.sampled;
        report.validObjects=best.valid;
        report.resolvedNames=best.score;
        // Structural validity alone is enough to walk the array; name
        // resolution stays a separate, honestly-reported check. This lets the
        // object walk bootstrap name-pool discovery when GNames is unresolved.
        if(best.valid<=0) return report;
        array_=best.a;item_=best.i;objectsRva_=objectsRva;
        report.header=report.walk=true;
        // A working pool names nearly every live object; a wrong anchor or
        // layout only produces occasional lucky printable decodes.
        report.names=best.valid>0&&best.score*2>=best.valid;
        report.arrayLayout=int(best.a-Refl::ArrayLayouts.data());
        report.itemLayout=int(best.i-Refl::ItemLayouts.data());
        report.numElements=best.count;report.numChunks=best.chunks;
        if(auto world=GlobalPointer(Offsets::GWorld)) {
            report.worldPointer=world;report.worldClass=ClassName(world);
            report.world=ContainsCI(report.worldClass,"world");
        }
        if(auto engine=GlobalPointer(Offsets::GEngine)) {
            report.enginePointer=engine;report.engineClass=ClassName(engine);
            report.engine=ContainsCI(report.engineClass,"engine");
        }
        return report;
    }

    bool Ready() const { return array_&&item_; }
    int NumElements() const {
        std::int32_t count{};
        return array_&&reader_.Read(base_+objectsRva_+array_->numElements,count)?count:0;
    }

    // Stream every live object as (address, class pointer, name id) in
    // entry-table order. Entry spans and object headers are prefetched in
    // batches so the walk costs a handful of DMA transfers per chunk, not one
    // round trip per object.
    template<class Fn> void ForEachObject(Fn&& fn,const std::function<void(int)>& progress={}) {
        if(!Ready()) return;
        std::uint64_t objects{};
        std::int32_t count{},chunks{};
        if(!reader_.Read(base_+objectsRva_+array_->objects,objects)||!Pointer(objects)) return;
        if(!reader_.Read(base_+objectsRva_+array_->numElements,count)||count<=0||count>4000000) return;
        if(!reader_.Read(base_+objectsRva_+array_->numChunks,chunks)||chunks<=0) return;
        constexpr int span=4096;
        for(int start=0;start<count;start+=span) {
            const int end=std::min(start+span,count);
            std::uint64_t chunk{};
            if(!reader_.Read(objects+std::uint64_t(start/65536)*8,chunk)) continue;
            chunk&=~0xFULL;
            if(!Pointer(chunk)) continue;
            if(prefetch_) prefetch_({{chunk+std::uint64_t(start%65536)*item_->size,std::size_t(end-start)*item_->size}});
            std::vector<std::uint64_t> live;
            for(int i=start;i<end;++i) {
                std::uint64_t object{};
                if(reader_.Read(chunk+std::uint64_t(i%65536)*item_->size+item_->object,object)&&Pointer(object))
                    live.push_back(object);
            }
            if(prefetch_&&!live.empty()) {
                std::vector<Reader::Range> headers;
                headers.reserve(live.size());
                for(auto object:live) headers.push_back({object,0x28});
                prefetch_(headers);
            }
            for(auto object:live) {
                std::uint64_t klass{};std::uint32_t id{};
                if(!reader_.Read(object+Refl::ObjectClass,klass)||!Pointer(klass)) continue;
                if(!reader_.Read(object+Refl::ObjectName,id)) continue;
                fn(object,klass,id);
            }
            if(progress) progress(int(std::int64_t(end)*100/count));
        }
    }

    // Walk a UStruct's own and inherited FProperty chains. Every field must
    // resolve to a printable name with sane offsets; the walk stops at the
    // first malformed link instead of chasing garbage.
    bool DumpStruct(std::uint64_t address,ClassDump& out) {
        out={};out.address=address;
        std::unordered_set<std::uint64_t> seen,fields;
        auto current=address;
        for(int depth=0;Pointer(current)&&seen.insert(current).second&&depth<32;++depth) {
            std::uint32_t nameId{};
            if(!reader_.Read(current+Refl::ObjectName,nameId)) break;
            auto owner=reader_.Name(nameId);
            if(owner.empty()) break;
            std::uint64_t super{},children{};
            std::int32_t size{};
            reader_.Read(current+Refl::StructSuper,super);
            reader_.Read(current+Refl::StructChildProperties,children);
            reader_.Read(current+Refl::StructPropertiesSize,size);
            if(depth==0) {out.name=owner;out.size=size>0?std::uint32_t(size):0;}
            int count=0;
            for(auto field=children;Pointer(field)&&fields.insert(field).second&&count<2048;++count) {
                std::uint64_t fclass{},next{};
                std::uint32_t fname{};
                std::int32_t arrayDim{},elemSize{},offset{};
                if(!reader_.Read(field+Refl::FFieldClass,fclass)||
                   !reader_.Read(field+Refl::FFieldName,fname)||
                   !reader_.Read(field+Refl::PropertyOffset,offset)) {out.complete=false;break;}
                reader_.Read(field+Refl::FFieldNext,next);
                reader_.Read(field+Refl::PropertyElementSize,elemSize);
                reader_.Read(field+Refl::PropertyArrayDim,arrayDim);
                auto mname=reader_.Name(fname);
                if(mname.empty()||offset<0||offset>=0x100000||elemSize<=0||elemSize>=0x100000) {out.complete=false;break;}
                std::uint32_t tid{};std::string type;
                if(Pointer(fclass)&&reader_.Read(fclass+Refl::FFieldClassName,tid)) type=reader_.Name(tid);
                MemberInfo member;
                member.name=mname;member.type=type.empty()?"?":type;
                member.offset=std::uint32_t(offset);member.size=std::uint32_t(elemSize);
                member.arrayDim=arrayDim>0?arrayDim:1;member.owner=owner;
                static const std::set<std::string> objectTypes{
                    "ObjectProperty","ClassProperty","SoftObjectProperty","SoftClassProperty","WeakObjectProperty","StructProperty"};
                if(objectTypes.contains(member.type)) {
                    std::uint64_t inner{};
                    if(reader_.Read(field+Refl::PropertyInner,inner)&&Pointer(inner)) member.target=ObjectName(inner);
                } else if(member.type=="ArrayProperty") {
                    std::uint64_t inner{},iclass{};std::uint32_t iid{};
                    if(reader_.Read(field+Refl::PropertyInner,inner)&&Pointer(inner)&&
                       reader_.Read(inner+Refl::FFieldClass,iclass)&&Pointer(iclass)&&
                       reader_.Read(iclass+Refl::FFieldClassName,iid))
                        member.target=reader_.Name(iid);
                }
                out.members.push_back(std::move(member));
                field=next;
            }
            current=super;
        }
        return !out.name.empty();
    }
};

// Offsets.h constants mapped to the reflection members they came from.
// klass/member use reflected names (no C++ prefix). An empty klass searches
// every dumped class; 'contains' is a case-insensitive fallback when the
// exact member name is uncertain (it was hand-picked in build 516586 without
// an SDK citation).
struct OffsetSpec {
    std::string constant,klass,member,contains;
    std::uint64_t current;
};
inline const std::vector<OffsetSpec>& Specs() {
    static const std::vector<OffsetSpec> specs{
        {"PlayerInventory","WDMoverCharacter","","Inventory",Offsets::PlayerInventory},
        {"InventoryHeldItem","","","HeldItem",Offsets::InventoryHeldItem},
        {"HeldItemId","BHItem","ItemId","",Offsets::HeldItemId},
        {"PlayerPublicName","WDPlayerStateSession","","PublicName",Offsets::PlayerPublicName},
        {"PlayerName","PlayerState","PlayerNamePrivate","",Offsets::PlayerName},
        {"PlayerStateLifeTag","WDPlayerStateSession","VitalityStateTag","",Offsets::PlayerStateLifeTag},
        {"ActorRootComponent","Actor","RootComponent","",Offsets::ActorRootComponent},
        {"SceneRelativeLocation","SceneComponent","RelativeLocation","",Offsets::SceneRelativeLocation},
        {"MoverMesh","BHMoverPawn","CharacterMeshComponent","",Offsets::MoverMesh},
        {"VitalityComponent","WDMoverCharacter","VitalityComponent","",Offsets::VitalityComponent},
        {"PawnVitalityState","WDMoverCharacter","CurrentDeathState","",Offsets::PawnVitalityState},
        {"BleedoutState","WDMoverCharacter","","Bleedout",Offsets::BleedoutState},
        {"PlayerStateFactionComponent","WDPlayerStateSession","FactionComponent","",Offsets::PlayerStateFactionComponent},
        {"PlayerStateSquad","WDPlayerStateSession","SquadComponent","",Offsets::PlayerStateSquad},
        {"FactionData","WDFaction","FactionData","",Offsets::FactionData},
        {"SquadId","WDSquadComponent","SquadId","",Offsets::SquadId},
        {"VitalityCurrent","WDVitalityComponent","","Current",Offsets::VitalityCurrent},
        {"VitalityMax","WDVitalityComponent","MaxHealth","",Offsets::VitalityMax},
        {"VitalityStateBleedoutByte","WDCharacterVitalityState","CurrentBleedoutState","",Offsets::VitalityStateBleedoutByte},
        {"PawnLifeTag","WDMoverCharacter","","LifeTag",Offsets::PawnLifeTag},
        {"FactionComponentFaction","WDFactionComponent","CachedFaction","",Offsets::FactionComponentFaction},
        {"FactionComponentTag","WDFactionComponent","FactionTag","",Offsets::FactionComponentTag},
        {"FactionComponentTagAlt","WDFactionComponent","DefaultFactionTag","",Offsets::FactionComponentTagAlt},
        {"FactionTag","WDFactionData","FactionTag","",Offsets::FactionTag},
        {"GenericTeamId","WDFactionData","GenericTeamId","",Offsets::GenericTeamId},
        {"CameraManager","PlayerController","PlayerCameraManager","",Offsets::CameraManager},
        {"CurrentCameraCache","PlayerCameraManager","CameraCachePrivate","",Offsets::CurrentCameraCache},
        {"GameInstance","World","OwningGameInstance","",Offsets::GameInstance},
        {"GameInstanceAlt","GameEngine","","GameInstance",Offsets::GameInstanceAlt},
        {"WorldGameState","World","GameState","",Offsets::WorldGameState},
        {"GameStatePlayerArray","GameStateBase","PlayerArray","",Offsets::GameStatePlayerArray},
        {"PawnPlayerState","Pawn","PlayerState","",Offsets::PawnPlayerState},
        {"ControllerPawn","Controller","Pawn","",Offsets::ControllerPawn},
        {"PlayerStatePawn","PlayerState","PawnPrivate","",Offsets::PlayerStatePawn},
        {"ControllerPawnCurrent","PlayerController","AcknowledgedPawn","",Offsets::ControllerPawnCurrent},
        {"ControllerPawnAlt","Controller","Character","",Offsets::ControllerPawnAlt},
        {"ControllerPlayerState","Controller","PlayerState","",Offsets::ControllerPlayerState},
        {"LocalPlayers","GameInstance","LocalPlayers","",Offsets::LocalPlayers},
        {"LocalPlayerController","Player","PlayerController","",Offsets::LocalPlayerController},
        {"SkinnedAsset","SkinnedMeshComponent","SkinnedAsset","",Offsets::SkinnedAsset},
        {"RawRefBoneInfo","ReferenceSkeleton","RawRefBoneInfo","",Offsets::RawRefBoneInfo},
    };
    return specs;
}

// Reflected names of the classes the overlay depends on. Exact matches plus
// substrings for the game-specific families (their exact names can drift
// between builds; everything matching gets dumped and the spec lookup picks).
inline const std::vector<std::string>& ExactClasses() {
    static const std::vector<std::string> names{
        "Actor","Pawn","PlayerState","Controller","PlayerController","PlayerCameraManager",
        "World","GameStateBase","GameInstance","Player","LocalPlayer","GameEngine",
        "SceneComponent","SkinnedMeshComponent","ReferenceSkeleton",
        "BHMoverPawn","BHItem","WDFaction","WDFactionData","WDFactionComponent",
        "WDSquadComponent","WDVitalityComponent","WDCharacterVitalityState",
    };
    return names;
}
inline const std::vector<std::string>& ClassFilters() {
    static const std::vector<std::string> filters{
        "WDMover","WDPlayerState","Inventory",
    };
    return filters;
}
inline bool WantedClass(const std::string& name) {
    for(const auto& exact:ExactClasses()) if(name==exact) return true;
    for(const auto& filter:ClassFilters()) if(name.find(filter)!=std::string::npos) return true;
    return false;
}

enum class ResolveStatus { Match, Differs, NotFound, Ambiguous };
inline const char* Label(ResolveStatus status) {
    switch(status) {
        case ResolveStatus::Match: return "MATCH";
        case ResolveStatus::Differs: return "DIFFERS";
        case ResolveStatus::NotFound: return "NOTFOUND";
        case ResolveStatus::Ambiguous: return "AMBIGUOUS";
    }
    return "?";
}
struct ResolvedSpec {
    OffsetSpec spec;
    ResolveStatus status{ResolveStatus::NotFound};
    std::uint32_t offset{};
    std::string owner,type,note;
    std::vector<std::string> candidates;
};

// Resolve every spec against the dumped classes. Exact class+member first,
// then the case-insensitive substring fallback; more than one distinct
// offset is ambiguous and never silently picked.
inline std::vector<ResolvedSpec> ResolveSpecs(const std::vector<ClassDump>& classes,const std::vector<OffsetSpec>& specs=Specs()) {
    std::vector<ResolvedSpec> out;
    for(const auto& spec:specs) {
        ResolvedSpec result;result.spec=spec;
        auto search=[&](const std::function<bool(const std::string&)>& classOk,
                        const std::function<bool(const MemberInfo&)>& memberOk) {
            std::vector<std::pair<const ClassDump*,const MemberInfo*>> hits;
            for(const auto& c:classes) {
                if(!classOk(c.name)) continue;
                for(const auto& m:c.members) if(memberOk(m)) hits.push_back({&c,&m});
            }
            return hits;
        };
        auto apply=[&](std::vector<std::pair<const ClassDump*,const MemberInfo*>> hits) {
            // Delegate properties (OnHeldItemUpdated etc.) can name-match data
            // fields via the contains fallback but are never the readable value
            // the overlay tracks — one produced the InventoryHeldItem 0x5B8
            // false positive on 2026-11-15 (the real member's name is
            // obfuscated). Drop them before matching.
            std::erase_if(hits,[](const auto& h){return h.second->type.find("Delegate")!=std::string::npos;});
            if(hits.empty()) return false;
            std::set<std::uint32_t> offsets;
            for(auto [c,m]:hits) offsets.insert(m->offset);
            result.owner=hits.front().first->name;
            result.type=hits.front().second->type;
            result.offset=*offsets.begin();
            if(offsets.size()>1) {
                result.status=ResolveStatus::Ambiguous;
                for(auto [c,m]:hits) {
                    char line[256];
                    std::snprintf(line,sizeof(line),"%s::%s = 0x%X",c->name.c_str(),m->name.c_str(),m->offset);
                    result.candidates.push_back(line);
                }
            } else {
                result.status=result.offset==spec.current?ResolveStatus::Match:ResolveStatus::Differs;
            }
            return true;
        };
        const bool exactClass=!spec.klass.empty();
        bool done=false;
        if(exactClass&&!spec.member.empty())
            done=apply(search([&](const std::string& n){return n==spec.klass;},
                              [&](const MemberInfo& m){return m.name==spec.member;}));
        if(!done&&exactClass&&!spec.contains.empty())
            done=apply(search([&](const std::string& n){return n==spec.klass;},
                              [&](const MemberInfo& m){return ContainsCI(m.name,spec.contains);}));
        if(!done&&!exactClass)
            done=apply(search([](const std::string&){return true;},
                              [&](const MemberInfo& m){
                                  return (!spec.member.empty()&&m.name==spec.member)||
                                         (!spec.contains.empty()&&ContainsCI(m.name,spec.contains));
                              }));
        if(!done) {
            result.status=ResolveStatus::NotFound;
            if(exactClass) {
                const bool dumped=std::any_of(classes.begin(),classes.end(),
                    [&](const ClassDump& c){return c.name==spec.klass;});
                result.note=dumped?"class dumped; no matching member":"class not present in dump";
            }
        }
        out.push_back(std::move(result));
    }
    return out;
}

struct DumpResult {
    AnchorReport anchors;
    std::vector<ClassDump> classes;
    std::vector<ResolvedSpec> specs;
    int objectsScanned{},structsSeen{};
};

// Full pipeline: verify anchors, stream GUObjectArray, dump every wanted
// UStruct, then resolve the Offsets.h spec table against the dump.
inline DumpResult DumpOffsets(Reflection& reflection,std::uint64_t objectsRva,
                              const std::function<void(int)>& progress={}) {
    DumpResult result;
    result.anchors=reflection.Verify(objectsRva);
    if(!result.anchors.Ok()) return result;
    reflection.ForEachObject([&](std::uint64_t object,std::uint64_t klass,std::uint32_t nameId) {
        ++result.objectsScanned;
        auto name=reflection.ObjectName(object);
        if(name.empty()||!WantedClass(name)) return;
        const auto className=reflection.ClassName(object);
        if(className!="Class"&&className!="ScriptStruct") return;
        ++result.structsSeen;
        ClassDump dump;
        if(reflection.DumpStruct(object,dump)&&!dump.members.empty()) {
            dump.scriptStruct=className=="ScriptStruct";
            result.classes.push_back(std::move(dump));
        }
    },progress);
    result.specs=ResolveSpecs(result.classes);
    return result;
}

inline std::string Hex(std::uint64_t value) {
    char text[32];
    std::snprintf(text,sizeof(text),"0x%llX",static_cast<unsigned long long>(value));
    return text;
}

// Human-readable listing of every dumped class and member, sorted by offset.
inline std::string DumpText(const DumpResult& result) {
    std::ostringstream out;
    out<<"WardogsLite reflection dump\n";
    out<<"objects scanned: "<<result.objectsScanned<<", structs dumped: "<<result.classes.size()<<"\n\n";
    for(const auto& c:result.classes) {
        out<<(c.scriptStruct?"struct ":"class ")<<c.name<<"  (size "<<Hex(c.size)<<", at "<<Hex(c.address)<<")"
           <<(c.complete?"":"  [PARTIAL - DMA reads failed mid-walk]")<<"\n";
        auto members=c.members;
        std::sort(members.begin(),members.end(),[](const MemberInfo& a,const MemberInfo& b){return a.offset<b.offset;});
        for(const auto& m:members) {
            char line[512];
            std::snprintf(line,sizeof(line),"  0x%04X  %-18s %-32s %s%s\n",
                m.offset,m.type.c_str(),(m.owner+"::"+m.name).c_str(),
                m.target.empty()?"":("-> "+m.target).c_str(),
                m.arrayDim>1?(" x"+std::to_string(m.arrayDim)).c_str():"");
            out<<line;
        }
        out<<"\n";
    }
    return out.str();
}

// Ready-to-paste replacement block for src/Offsets.h. Unresolved constants
// keep their current values and are flagged so nothing silently changes.
inline std::string GenerateHeader(const DumpResult& result) {
    std::ostringstream out;
    int matched=0,differs=0,missing=0;
    for(const auto& r:result.specs) {
        if(r.status==ResolveStatus::Match) ++matched;
        else if(r.status==ResolveStatus::Differs) ++differs;
        else ++missing;
    }
    out<<"// Generated by WardogsLite --dump-offsets from live DMA reflection.\n";
    out<<"// Anchors: GUObjectArray "<<Hex(MapDiagnostic::ObjectsRva)
       <<" (array layout #"<<result.anchors.arrayLayout<<", item layout #"<<result.anchors.itemLayout
       <<", "<<result.anchors.numElements<<" objects)."
       <<" GNames "<<(result.anchors.names?"verified":"FAILED")
       <<", GWorld "<<(result.anchors.world?"verified "+Hex(result.anchors.worldPointer):"not loaded")
       <<", GEngine "<<(result.anchors.engine?"verified "+Hex(result.anchors.enginePointer):"not loaded")<<".\n";
    out<<"// "<<matched<<" match, "<<differs<<" differ, "<<missing<<" unresolved (current value kept).\n";
    out<<"namespace Wardogs::Offsets {\n";
    out<<"    // Global anchors (engine RVAs, not reflection members; validated by --verify-anchors).\n";
    out<<"    inline constexpr std::uint64_t GNames = "<<Hex(Offsets::GNames)<<";\n";
    out<<"    inline constexpr std::uint64_t GWorld = "<<Hex(Offsets::GWorld)<<";\n";
    out<<"    inline constexpr std::uint64_t GEngine = "<<Hex(Offsets::GEngine)<<";\n";
    out<<"    inline constexpr std::uint64_t NamePoolBlocks = "<<Hex(Offsets::NamePoolBlocks)<<";\n";
    out<<"    inline constexpr std::uint64_t UObjectClass = "<<Hex(Offsets::UObjectClass)<<";\n";
    out<<"    inline constexpr bool CurrentHealthVerified = false; // flip only after live-testing VitalityCurrent\n";
    for(const auto& r:result.specs) {
        const auto value=r.status==ResolveStatus::Match||r.status==ResolveStatus::Differs
            ?std::uint64_t(r.offset):r.spec.current;
        out<<"    inline constexpr std::uint64_t "<<r.spec.constant<<" = "<<Hex(value)<<"; // "<<Label(r.status);
        if(r.status!=ResolveStatus::NotFound) out<<" "<<r.owner<<" (live "<<Hex(r.offset)<<")";
        if(!r.note.empty()) out<<" - "<<r.note;
        if(r.status==ResolveStatus::Ambiguous) {
            out<<" candidates:";
            for(const auto& c:r.candidates) out<<" ["<<c<<"]";
        }
        out<<"\n";
    }
    out<<"}\n";
    return out.str();
}
}
