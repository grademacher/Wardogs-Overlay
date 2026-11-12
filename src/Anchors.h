#pragma once
#include "Dumper.h"

// Anchor rediscovery over DMA, used by the --find-anchors console mode.
//
// When a game update relocates the hardcoded global RVAs, everything keyed
// off them (name resolution, then layout detection, then the offset dump)
// fails at once. This module re-derives the anchors from the live process:
//
//   1. GNames/FNamePool — AOB-scan the .text section for the LEA instruction
//      that references the pool, resolve its rel32 target, and validate each
//      candidate by sampling name entries through Reader::Name.
//   2. GUObjectArray — structural scan of .data: any qword-aligned address
//      whose header fields pass sanity checks and whose entries resolve to
//      objects with a self-referential metaclass chain ("Class" is its own
//      class). Needs no names, but is re-validated with names when possible.
//   3. GWorld/GEngine — find the live World and GameEngine instances by class
//      name in GUObjectArray, scan .data for qwords equal to those instance
//      addresses, and validate GWorld candidates by walking the real
//      controller chain (World -> GameInstance -> LocalPlayers -> Controller
//      -> Pawn). Only possible in a match, not at the main menu.
//
// All reads are read-only DMA; nothing is written to the game process.
namespace Wardogs::Anchors {

struct PeSection {
    std::string name;
    std::uint64_t rva{}, size{};
};

// Minimal PE parse of the in-memory module image: DOS header, NT signature,
// x64 optional-header magic, then the section table. Sections are the
// in-memory virtual ranges (VirtualAddress / max(VirtualSize, SizeOfRawData)).
inline std::vector<PeSection> PeSections(Reader& reader,std::uint64_t base) {
    std::uint32_t peOffset{};
    if(!reader.Read(base+0x3C,peOffset)||peOffset<0x40||peOffset>0x10000) return {};
    std::array<std::uint8_t,0x500> header{};
    if(!reader.ReadRaw(base+peOffset,header.data(),header.size())) return {};
    auto u16=[&](std::uint32_t at){std::uint16_t v{};std::memcpy(&v,header.data()+at,2);return v;};
    auto u32=[&](std::uint32_t at){std::uint32_t v{};std::memcpy(&v,header.data()+at,4);return v;};
    if(std::memcmp(header.data(),"PE\0\0",4)!=0) return {};
    const auto count=u16(6),sizeOfOptional=u16(0x14);
    if(count==0||count>96||u16(0x18)!=0x20B||sizeOfOptional>0x400) return {};
    const std::uint32_t table=0x18+sizeOfOptional;
    if(std::uint64_t(table)+std::uint64_t(count)*40>header.size()) return {};
    std::vector<PeSection> sections;
    for(std::uint32_t i=0;i<count;++i) {
        const auto at=table+i*40;
        PeSection section;
        for(int c=0;c<8&&header[at+c];++c) section.name.push_back(char(header[at+c]));
        section.rva=u32(at+0xC);
        section.size=std::max(u32(at+8),u32(at+0x10));
        if(section.size) sections.push_back(section);
    }
    return sections;
}

struct Aob {
    std::vector<std::uint8_t> bytes;
    std::vector<bool> exact;
};
inline Aob ParseAob(const char* text) {
    Aob pattern;
    std::istringstream tokens(text);
    std::string token;
    while(tokens>>token) {
        if(token=="?"||token=="??") {pattern.bytes.push_back(0);pattern.exact.push_back(false);}
        else {
            pattern.bytes.push_back(static_cast<std::uint8_t>(std::stoul(token,nullptr,16)));
            pattern.exact.push_back(true);
        }
    }
    return pattern;
}

// Chunked scan with pattern-length overlap so matches crossing chunk edges
// are found. The raw reader is expected to be page-cached (FrameMemory), so
// chunk sizes are chosen to keep each prefetch burst short.
template<class Raw>
inline std::vector<std::uint64_t> AobScan(Raw&& raw,std::uint64_t begin,std::uint64_t end,
                                          const Aob& pattern,const std::function<void(int)>& progress={}) {
    std::vector<std::uint64_t> hits;
    const auto width=pattern.bytes.size();
    if(!width||end<=begin) return hits;
    constexpr std::size_t chunk=512*1024;
    std::vector<std::uint8_t> buffer;
    for(std::uint64_t at=begin;at<end;) {
        const auto length=std::size_t(std::min<std::uint64_t>(chunk,end-at));
        buffer.resize(length);
        if(!raw(at,buffer.data(),length)) { at+=length; continue; }
        if(buffer.size()>=width)
            for(std::size_t i=0;i+width<=buffer.size();++i) {
                bool match=true;
                for(std::size_t b=0;b<width&&match;++b)
                    if(pattern.exact[b]&&buffer[i+b]!=pattern.bytes[b]) match=false;
                if(match) hits.push_back(at+i);
            }
        const auto overlap=std::min<std::uint64_t>(width-1,length);
        // A tail chunk shorter than the overlap would otherwise never advance.
        if(const auto advance=length-overlap) at+=advance; else at+=length;
        if(progress) progress(int((std::min(at,end)-begin)*100/(end-begin)));
    }
    return hits;
}

// Sample the first name ids through the candidate pool. Early ids in a real
// FNamePool are densely populated by the engine's hardcoded name table, so a
// correct anchor resolves many of them; a wrong one resolves none.
inline int SampleNames(Reader& reader,int samples=256) {
    int resolved=0;
    for(std::uint32_t id=0;id<std::uint32_t(samples);++id)
        if(!reader.Name(id).empty()) ++resolved;
    return resolved;
}
inline constexpr int kMinNameResolutions=4;

// FNamePool LEA signatures: 48 8D 15 <rel32> is the pool reference in
// FName::ToString/AppendString on UE4.25+ through UE5.7. The relaxed variant
// tolerates the surrounding branch bytes drifting between compiler versions.
inline const char* kPoolPatterns[]={
    "74 09 48 8D 15 ?? ?? ?? ?? EB 16",
    "74 ?? 48 8D 15 ?? ?? ?? ?? EB ??",
};
inline constexpr int kPoolLeaOffset=2; // pattern offset of the 48 8D 15 LEA

inline std::uint64_t ResolveLeaTarget(const std::function<bool(std::uint64_t,void*,std::size_t)>& raw,
                                      std::uint64_t hit,int leaOffset) {
    std::array<std::uint8_t,8> insn{};
    if(!raw(hit+leaOffset,insn.data(),7)||insn[0]!=0x48||insn[1]!=0x8D||insn[2]!=0x15) return 0;
    std::int32_t rel{};
    std::memcpy(&rel,insn.data()+3,4);
    return hit+leaOffset+7+rel;
}

// Scan executable sections for pool references and return the first RVA that
// resolves real names. Sets the reader's active anchor on success.
inline std::uint64_t FindGNames(Reader& reader,std::uint64_t base,const std::vector<PeSection>& sections,
                                const std::function<void(const std::string&)>& log,
                                const std::function<void(int)>& progress={}) {
    auto raw=[&](std::uint64_t a,void* d,std::size_t n){return reader.ReadRaw(a,d,n);};
    for(const char* text:kPoolPatterns) {
        const auto pattern=ParseAob(text);
        std::vector<std::uint64_t> hits;
        for(const auto& section:sections) {
            if(section.name!=".text") continue;
            auto found=AobScan(raw,base+section.rva,base+section.rva+section.size,pattern,progress);
            hits.insert(hits.end(),found.begin(),found.end());
        }
        char line[160];
        std::snprintf(line,sizeof(line),"GNames pattern '%s': %zu hit(s)",text,hits.size());
        log(line);
        for(auto hit:hits) {
            const auto target=ResolveLeaTarget(raw,hit,kPoolLeaOffset);
            if(!target||target<base) continue;
            const auto rva=target-base;
            const bool inImage=std::any_of(sections.begin(),sections.end(),
                [&](const PeSection& s){return rva>=s.rva&&rva<s.rva+s.size;});
            if(!inImage) continue;
            reader.SetGNamesAnchor(rva);
            const int resolved=SampleNames(reader);
            std::snprintf(line,sizeof(line),"  candidate 0x%llX: %d/256 sampled names resolved%s",
                static_cast<unsigned long long>(rva),resolved,resolved>=kMinNameResolutions?"  <-- VALID":"");
            log(line);
            if(resolved>=kMinNameResolutions) return rva;
        }
    }
    reader.SetGNamesAnchor(Offsets::GNames); // restore the compiled-in anchor
    return 0;
}

// An object participates in the class system if its class chain reaches a
// self-referential metaclass within a few hops (UClass "Class" is its own
// class). Needs no name pool, so it works before GNames is known.
inline bool MetaclassChain(Reader& reader,std::uint64_t object) {
    auto klass=reader.Ptr(object+Dump::Refl::ObjectClass);
    for(int hops=0;Pointer(klass)&&hops<4;++hops) {
        auto next=reader.Ptr(klass+Dump::Refl::ObjectClass);
        if(next==klass) return true;
        klass=next;
    }
    return false;
}

struct GObjectsCandidate {
    std::uint64_t rva{};
    int arrayLayout{-1},itemLayout{-1},score{};
};

// Structural scan of .data for the FUObjectArray. Header fields are
// prefiltered from the already-buffered section bytes; survivors are scored
// by sampling entries across all candidate item layouts.
inline std::vector<GObjectsCandidate> FindGObjects(Reader& reader,std::uint64_t base,
        const std::vector<PeSection>& sections,const std::function<void(const std::string&)>& log,
        const std::function<void(int)>& progress={}) {
    std::vector<GObjectsCandidate> candidates;
    for(const auto& section:sections) {
        if(section.name!=".data") continue;
        std::vector<std::uint8_t> buffer(section.size);
        if(!reader.ReadRaw(base+section.rva,buffer.data(),buffer.size())) {log("  .data unreadable; skipped");continue;}
        for(std::uint64_t at=0;at+0x30<=buffer.size();at+=8) {
            auto field=[&](std::uint64_t offset){std::uint64_t v{};std::memcpy(&v,buffer.data()+at+offset,8);return v;};
            auto count=[&](std::uint64_t offset){std::int32_t v{};std::memcpy(&v,buffer.data()+at+offset,4);return v;};
            for(std::size_t layout=0;layout<Dump::Refl::ArrayLayouts.size();++layout) {
                const auto& a=Dump::Refl::ArrayLayouts[layout];
                const auto objects=field(a.objects);
                const auto elements=count(a.numElements),chunks=count(a.numChunks);
                if(!Pointer(objects)||elements<=0||elements>4000000||chunks<=0||chunks>1024) continue;
                if((std::uint64_t(elements)+65535)/65536>std::uint64_t(chunks)) continue;
                // Prefilter passed: score by sampling entries over DMA.
                GObjectsCandidate best{section.rva+at,int(layout),-1,0};
                for(std::size_t item=0;item<Dump::Refl::ItemLayouts.size();++item) {
                    const auto& it=Dump::Refl::ItemLayouts[item];
                    int score=0;
                    for(int s=0;s<24;++s) {
                        const int index=int(std::int64_t(elements-1)*s/23);
                        std::uint64_t chunk{};
                        if(!reader.Read(objects+std::uint64_t(index/65536)*8,chunk)) break;
                        chunk&=~0xFULL;
                        if(!Pointer(chunk)) break;
                        std::uint64_t object{};
                        if(!reader.Read(chunk+std::uint64_t(index%65536)*it.size+it.object,object)||!Pointer(object)) continue;
                        if(MetaclassChain(reader,object)) ++score;
                    }
                    if(score>best.score) {best.score=score;best.itemLayout=int(item);}
                }
                if(best.score>=4) candidates.push_back(best);
            }
        }
        if(progress) progress(100);
    }
    // A layout-0 header at X aliases a layout-1 header at X-0x10 (both resolve
    // the same field addresses and walk identically). Sort by score, then by
    // layout preference (build-516586 convention first), and drop aliases that
    // read the same objects-pointer address.
    std::sort(candidates.begin(),candidates.end(),
        [](const GObjectsCandidate& a,const GObjectsCandidate& b){
            if(a.score!=b.score) return a.score>b.score;
            if(a.arrayLayout!=b.arrayLayout) return a.arrayLayout<b.arrayLayout;
            return a.rva<b.rva;
        });
    std::vector<GObjectsCandidate> unique;
    for(const auto& c:candidates) {
        const auto effective=c.rva+Dump::Refl::ArrayLayouts[c.arrayLayout].objects;
        const bool alias=std::any_of(unique.begin(),unique.end(),[&](const GObjectsCandidate& kept){
            return kept.rva+Dump::Refl::ArrayLayouts[kept.arrayLayout].objects==effective;
        });
        if(!alias) unique.push_back(c);
    }
    candidates=std::move(unique);
    char line[200];
    for(const auto& c:candidates) {
        std::snprintf(line,sizeof(line),"  GObjects candidate 0x%llX: score %d/24 (array layout #%d, item layout #%d)",
            static_cast<unsigned long long>(c.rva),c.score,c.arrayLayout,c.itemLayout);
        log(line);
    }
    return candidates;
}

// All qwords in the buffered section equal to a value (used to find globals
// that store the live UWorld/UGameEngine instance pointers).
inline std::vector<std::uint64_t> ValueScan(const std::vector<std::uint8_t>& buffer,
                                            std::uint64_t sectionRva,std::uint64_t value) {
    std::vector<std::uint64_t> hits;
    for(std::size_t at=0;at+8<=buffer.size();at+=8) {
        std::uint64_t qword{};
        std::memcpy(&qword,buffer.data()+at,8);
        if(qword==value) hits.push_back(sectionRva+at);
    }
    return hits;
}

// A real GWorld candidate makes the whole possession chain resolve:
// UWorld -> OwningGameInstance -> LocalPlayers -> PlayerController -> Pawn.
inline bool ValidateWorldChain(Reader& reader,std::uint64_t base,std::uint64_t rva) {
    const auto world=reader.Ptr(base+rva);
    if(!world) return false;
    const auto instance=reader.Ptr(world+Offsets::GameInstance);
    if(!instance) return false;
    for(auto local:reader.Pointers(instance+Offsets::LocalPlayers,16)) {
        const auto controller=reader.Ptr(local+Offsets::LocalPlayerController);
        if(!controller) continue;
        for(auto pawnOffset:{Offsets::ControllerPawnCurrent,Offsets::ControllerPawn,Offsets::ControllerPawnAlt})
            if(const auto pawn=reader.Ptr(controller+pawnOffset))
                if(reader.Ptr(pawn+Offsets::UObjectClass)) return true;
    }
    return false;
}

struct Result {
    std::uint64_t gnames{},gobjects{};
    int gobjectsArrayLayout{-1},gobjectsItemLayout{-1};
    std::uint64_t worldInstance{},engineInstance{};
    std::vector<std::uint64_t> gworld,gengine; // validated candidates (RVAs)
};

inline Result FindAnchors(Reader& reader,std::uint64_t base,std::uint64_t gnamesHint,
                          const std::function<void(const std::string&)>& log,
                          const std::function<void(int)>& progress={}) {
    Result result;
    const auto sections=PeSections(reader,base);
    if(sections.empty()) {log("FAIL: module PE headers unreadable; is the game fully loaded?");return result;}
    std::string list;
    for(const auto& s:sections) {
        if(!list.empty()) list+=", ";
        char one[64];
        std::snprintf(one,sizeof(one),"%s 0x%llX+0x%llX",s.name.c_str(),
            static_cast<unsigned long long>(s.rva),static_cast<unsigned long long>(s.size));
        list+=one;
    }
    log("Module sections: "+list);

    // 1. GNames.
    if(gnamesHint) {
        reader.SetGNamesAnchor(gnamesHint);
        const int resolved=SampleNames(reader);
        char line[128];
        std::snprintf(line,sizeof(line),"GNames hint 0x%llX: %d/256 sampled names resolved",
            static_cast<unsigned long long>(gnamesHint),resolved);
        log(line);
        if(resolved>=kMinNameResolutions) result.gnames=gnamesHint;
        else log("Hint rejected; falling back to signature scan.");
    }
    if(!result.gnames) result.gnames=FindGNames(reader,base,sections,log,progress);
    if(!result.gnames) {log("FAIL: GNames not found. The FNamePool signatures may need updating for this build.");return result;}
    reader.SetGNamesAnchor(result.gnames);

    // 2. GUObjectArray.
    const auto candidates=FindGObjects(reader,base,sections,log,progress);
    if(candidates.empty()) {log("FAIL: GUObjectArray not found in .data.");return result;}
    result.gobjects=candidates.front().rva;
    result.gobjectsArrayLayout=candidates.front().arrayLayout;
    result.gobjectsItemLayout=candidates.front().itemLayout;
    if(candidates.size()>1)
        log("NOTE: multiple GUObjectArray candidates; using the highest-scored one. Re-run with --objects= to override.");

    // 3. GWorld/GEngine via live instances.
    Dump::Reflection reflection(base,reader);
    const auto anchors=reflection.Verify(result.gobjects);
    if(!anchors.Ok()) {log("FAIL: found GUObjectArray does not walk cleanly with found GNames.");return result;}
    {
        char line[128];
        std::snprintf(line,sizeof(line),"GUObjectArray verified: %d objects (array layout #%d, item layout #%d)",
            anchors.numElements,anchors.arrayLayout,anchors.itemLayout);
        log(line);
    }
    reflection.ForEachObject([&](std::uint64_t object,std::uint64_t,std::uint32_t) {
        if(result.worldInstance&&result.engineInstance) return;
        const auto className=reflection.ClassName(object);
        if(!result.worldInstance&&className=="World") result.worldInstance=object;
        if(!result.engineInstance&&className=="GameEngine") result.engineInstance=object;
    },progress);
    if(!result.worldInstance) {
        log("No live World instance found (main menu?). GWorld/GEngine scan skipped; enter a match and re-run.");
        return result;
    }
    {
        char line[160];
        std::snprintf(line,sizeof(line),"Live instances: World 0x%llX%s",
            static_cast<unsigned long long>(result.worldInstance),
            result.engineInstance?"":" (no GameEngine found)");
        log(line);
    }
    for(const auto& section:sections) {
        if(section.name!=".data") continue;
        std::vector<std::uint8_t> buffer(section.size);
        if(!reader.ReadRaw(base+section.rva,buffer.data(),buffer.size())) continue;
        // GUObjectArray chunk memory legitimately holds the instance pointers
        // (those are the table entries); exclude the populated entry region so
        // only real globals remain.
        std::vector<std::pair<std::uint64_t,std::uint64_t>> excluded;
        const auto& al=Dump::Refl::ArrayLayouts[result.gobjectsArrayLayout];
        const auto& it=Dump::Refl::ItemLayouts[result.gobjectsItemLayout];
        std::int32_t chunks{},elements{};
        if(reader.Read(base+result.gobjects+al.numChunks,chunks)&&chunks>0&&chunks<=1024&&
           reader.Read(base+result.gobjects+al.numElements,elements)&&elements>0)
            if(const auto objects=reader.Ptr(base+result.gobjects+al.objects))
                for(int c=0;c<chunks;++c) {
                    std::uint64_t chunk{};
                    if(reader.Read(objects+std::uint64_t(c)*8,chunk)) {
                        chunk&=~0xFULL;
                        const auto populated=std::clamp(elements-c*65536,0,65536);
                        if(Pointer(chunk)&&populated>0)
                            excluded.push_back({chunk,chunk+std::uint64_t(populated)*it.size});
                    }
                }
        auto inObjects=[&](std::uint64_t rva){
            const auto va=base+rva;
            for(auto [lo,hi]:excluded) if(va>=lo&&va<hi) return true;
            return false;
        };
        for(auto rva:ValueScan(buffer,section.rva,result.worldInstance))
            if(!inObjects(rva)&&ValidateWorldChain(reader,base,rva)) result.gworld.push_back(rva);
        if(result.engineInstance)
            for(auto rva:ValueScan(buffer,section.rva,result.engineInstance)) {
                if(inObjects(rva)) continue;
                const auto engine=reader.Ptr(base+rva);
                const auto gi=engine?reader.Ptr(engine+Offsets::GameInstance):0;
                if(gi&&gi==reader.Ptr(result.worldInstance+Offsets::GameInstance)) result.gengine.push_back(rva);
            }
    }
    {
        char line[160];
        std::snprintf(line,sizeof(line),"GWorld: %zu validated candidate(s), GEngine: %zu validated candidate(s)",
            result.gworld.size(),result.gengine.size());
        log(line);
    }
    return result;
}
}
