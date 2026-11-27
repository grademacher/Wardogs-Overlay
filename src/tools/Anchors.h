#pragma once
#include "tools/Dumper.h"

// Anchor rediscovery over DMA, used by the --find-anchors console mode.
//
// When a game update relocates the hardcoded global RVAs, everything keyed
// off them (name resolution, then layout detection, then the offset dump)
// fails at once. This module re-derives the anchors from the live process:
//
//   1. GNames/FNamePool — AOB-scan the .text section for the LEA instruction
//      that references the pool, resolve its rel32 target, and validate each
//      candidate by sampling name entries through Reader::Name. UE 5.4.4+
//      inlines the pool lazy-init at every AppendString site instead, so a
//      second pass scans for the 'lea r8'/'lea rcx' same-target pair
//      (FindGNamesLazyInit). If no signature matches (new compiler, new
//      codegen), fall back to the bootstrap in step 3.
//   2. GUObjectArray — structural scan of .data: any qword-aligned address
//      whose header fields pass sanity checks and whose entries resolve to
//      objects with a self-referential metaclass chain ("Class" is its own
//      class). Needs no names, but is re-validated with names when possible.
//   3. GNames bootstrap — when the signature scan failed, recover the pool
//      from live object name ids: FName ids pin down where the pool's block
//      table must sit in .data, and candidates are validated by resolving
//      those same ids.
//   4. GWorld/GEngine — find the live World and GameEngine instances by class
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

// Score every pool layout over the given ids plus the dense low range and
// return the most consistent one (-1: nothing decoded). A real pool resolves
// everything through ONE layout; per-id fallback can patch together lucky
// decodes on a wrong pool, so layout consistency is the stronger signal.
inline int DetectPoolLayout(Reader& reader,const std::vector<std::uint32_t>& ids) {
    int best=-1,bestScore=0;
    for(int layout=0;layout<4;++layout) {
        int score=0;
        for(auto id:ids) if(!reader.NameVia(id,layout).empty()) ++score;
        for(std::uint32_t id=0;id<64;++id) if(!reader.NameVia(id,layout).empty()) ++score;
        if(score>bestScore){bestScore=score;best=layout;}
    }
    return best;
}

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
            if(resolved>=kMinNameResolutions) {
                reader.SetGNamesAnchor(rva,DetectPoolLayout(reader,{}));
                return rva;
            }
        }
    }
    reader.SetGNamesAnchor(Offsets::GNames); // restore the compiled-in anchor
    return 0;
}

// Read a whole section into a buffer, tolerating unbacked pages: MemProcFS
// fails an entire bulk read when any page in the range is unreadable, and
// virtual-size tails (bss) are often not backed. Read in 64KB blocks and
// zero-fill the failures so structural scans can work with what exists.
// Returns the number of bytes actually retrieved.
inline std::size_t ReadSectionBuffered(Reader& reader,std::uint64_t base,const PeSection& section,
                                       std::vector<std::uint8_t>& buffer) {
    constexpr std::size_t block=64*1024;
    buffer.assign(section.size,0);
    std::size_t covered=0;
    for(std::size_t at=0;at<buffer.size();at+=block) {
        const auto length=std::min(block,buffer.size()-at);
        if(reader.ReadRaw(base+section.rva+at,buffer.data()+at,length)) covered+=length;
    }
    return covered;
}

// UE 5.4.4+ inlines the FNamePool lazy init at every FName::AppendString
// site, producing a 'lea r8, [GFNamePool]' (4C 8D 05) and 'lea rcx,
// [GFNamePool]' (48 8D 0D) pair referencing the SAME writable-section
// address within a few bytes of each other (pattern from Dumper-7's
// TryFindNamePoolLazyInit_Windows). The legacy 48 8D 15 scan above finds
// nothing on such builds. Scan .text in one buffered pass (per-hit DMA
// reads would number in the thousands), collect same-target pairs, and
// validate each unique target by sampling names through it.
inline std::uint64_t FindGNamesLazyInit(Reader& reader,std::uint64_t base,
                                        const std::vector<PeSection>& sections,
                                        const std::function<void(const std::string&)>& log) {
    const PeSection* text=nullptr;
    for(const auto& s:sections) if(s.name==".text") {text=&s;break;}
    if(!text) {log("GNames lazy-init scan: no .text section.");return 0;}
    std::vector<std::uint8_t> image;
    if(!ReadSectionBuffered(reader,base,*text,image)) {
        log("GNames lazy-init scan: .text unreadable.");return 0;
    }
    const auto inWritable=[&](std::uint64_t va){
        if(va<base) return false;
        const auto rva=va-base;
        return std::any_of(sections.begin(),sections.end(),[&](const PeSection& s){
            return s.name!=".text"&&rva>=s.rva&&rva<s.rva+s.size;});
    };
    std::vector<std::uint64_t> targets;
    constexpr std::size_t kPairWindow=0x20;
    for(std::size_t i=0;i+7<=image.size();++i) {
        const bool leaR8 =image[i]==0x4C&&image[i+1]==0x8D&&image[i+2]==0x05;
        const bool leaRcx=image[i]==0x48&&image[i+1]==0x8D&&image[i+2]==0x0D;
        if(!leaR8&&!leaRcx) continue;
        std::int32_t rel;
        std::memcpy(&rel,image.data()+i+3,4);
        const auto target=base+text->rva+i+7+rel;
        if(!inWritable(target)) continue;
        const auto windowEnd=std::min(image.size()>=7?image.size()-7:std::size_t{0},i+7+kPairWindow);
        for(std::size_t j=i+7;j<windowEnd;++j) {
            const bool pairR8 =image[j]==0x4C&&image[j+1]==0x8D&&image[j+2]==0x05;
            const bool pairRcx=image[j]==0x48&&image[j+1]==0x8D&&image[j+2]==0x0D;
            if(leaR8?!pairRcx:!pairR8) continue;
            std::int32_t rel2;
            std::memcpy(&rel2,image.data()+j+3,4);
            if(base+text->rva+j+7+rel2!=target) continue;
            if(std::find(targets.begin(),targets.end(),target)==targets.end())
                targets.push_back(target);
            break;
        }
    }
    char line[160];
    std::snprintf(line,sizeof(line),"GNames lazy-init pair scan: %zu unique target(s)",targets.size());
    log(line);
    for(const auto target:targets) {
        const auto rva=target-base;
        reader.SetGNamesAnchor(rva);
        const int resolved=SampleNames(reader);
        std::snprintf(line,sizeof(line),"  candidate 0x%llX: %d/256 sampled names resolved%s",
            static_cast<unsigned long long>(rva),resolved,resolved>=kMinNameResolutions?"  <-- VALID":"");
        log(line);
        if(resolved>=kMinNameResolutions) {
            reader.SetGNamesAnchor(rva,DetectPoolLayout(reader,{}));
            return rva;
        }
    }
    reader.SetGNamesAnchor(Offsets::GNames); // restore the compiled-in anchor
    return 0;
}

// An object participates in the class system if its class chain reaches a
// self-referential metaclass within a few hops (UClass "Class" is its own
// class). Needs no name pool, so it works before GNames is known.
inline bool MetaclassChain(Reader& reader,std::uint64_t object) {    auto klass=reader.Ptr(object+Dump::Refl::ObjectClass);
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
        std::vector<std::uint8_t> buffer;
        if(!ReadSectionBuffered(reader,base,section,buffer)) {log("  .data unreadable; skipped");continue;}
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

// Name-pool layouts mirrored from Reader::Name ({table,stride,header,data}).
// The bootstrap needs the table offset to locate candidate pool bases; entry
// validation itself is delegated to Reader::Name, which tries every layout.
// Keep in sync with the layouts in Reader::Name.
struct PoolLayout {int table,stride,header,data;};
inline constexpr std::array<PoolLayout,4> kPoolLayouts{{
    {int(Offsets::NamePoolBlocks),8,8,0xC},{0,1,0,2},{0x10,8,8,0xC},{0x10,2,0,2}}};

// Name ids of live objects, spread evenly across the array. FName comparison
// ids encode the block-table shard in the high 16 bits, so a handful of real
// objects pins down where the pool's block table must sit in .data.
inline std::vector<std::uint32_t> SampleObjectNameIds(Reader& reader,std::uint64_t base,
                                                      const GObjectsCandidate& candidate,int samples=48) {
    std::vector<std::uint32_t> ids;
    const auto& a=Dump::Refl::ArrayLayouts[candidate.arrayLayout];
    const auto& it=Dump::Refl::ItemLayouts[candidate.itemLayout];
    std::int32_t elements{},chunks{};
    if(!reader.Read(base+candidate.rva+a.numElements,elements)||elements<=0||
       !reader.Read(base+candidate.rva+a.numChunks,chunks)||chunks<=0) return ids;
    const auto objects=reader.Ptr(base+candidate.rva+a.objects);
    if(!objects) return ids;
    const int step=std::max(1,elements/samples);
    for(int index=0;index<elements&&int(ids.size())<samples;index+=step) {
        std::uint64_t chunk{};
        if(!reader.Read(objects+std::uint64_t(index/65536)*8,chunk)) break;
        chunk&=~0xFULL;
        if(!Pointer(chunk)) break;
        std::uint64_t object{};
        if(!reader.Read(chunk+std::uint64_t(index%65536)*it.size+it.object,object)||!Pointer(object)) continue;
        std::uint32_t id{};
        if(reader.Read(object+Dump::Refl::ObjectName,id)&&id&&(id>>16)<=8191) ids.push_back(id);
    }
    return ids;
}

// Bootstrap GNames without any code signature, for builds whose FNamePool
// access pattern no longer matches kPoolPatterns. Every sampled object name
// id constrains the pool: the block pointer for shard s lives at
// pool+table+s*8, so the table positions of all sampled shards are fixed
// offsets from one another. Scan .data for pointer-valued qwords whose
// sibling positions are pointers too, then validate survivors by resolving
// the real object ids and the dense low-id range through Reader::Name.
inline std::uint64_t FindGNamesFromObjects(Reader& reader,std::uint64_t base,
        const std::vector<PeSection>& sections,const GObjectsCandidate& objects,
        const std::function<void(const std::string&)>& log) {
    const auto ids=SampleObjectNameIds(reader,base,objects);
    std::vector<std::uint32_t> shards;
    for(auto id:ids) {
        const auto shard=id>>16;
        if(std::find(shards.begin(),shards.end(),shard)==shards.end()) shards.push_back(shard);
    }
    char line[200];
    if(ids.size()<8||shards.size()<3) {
        log("  GNames bootstrap: too few object name ids from this candidate; skipping it");
        return 0;
    }
    std::sort(shards.begin(),shards.end());
    std::snprintf(line,sizeof(line),"  GNames bootstrap: %zu object name ids across %zu shard(s)",
        ids.size(),shards.size());
    log(line);
    // FName blocks come from the same allocator arena and are handed out
    // sequentially, so the pool's block table is a RUN of consecutive
    // distinct heap pointers with the same top 32 bits. That structure is
    // visible in the raw section bytes with no assumption about the pool's
    // internal layout; the "None" probe then identifies slot 0.
    std::uint64_t imageEnd=0;
    for(const auto& s:sections) imageEnd=std::max(imageEnd,s.rva+s.size);
    auto heapTarget=[&](std::uint64_t value){
        return Pointer(value)&&(value&0x7)==0&&(value<base||value>=base+imageEnd);
    };
    std::vector<std::uint64_t> candidates;
    std::size_t runs=0;
    for(const auto& layout:kPoolLayouts) {
        for(const auto& section:sections) {
            if(section.name!=".data") continue;
            std::vector<std::uint8_t> buffer;
            if(!ReadSectionBuffered(reader,base,section,buffer)) continue;
            auto qwordAt=[&](std::size_t at){std::uint64_t v{};std::memcpy(&v,buffer.data()+at,8);return v;};
            for(std::size_t at=0;at+8<=buffer.size();) {
                const auto first=qwordAt(at);
                if(!heapTarget(first)) {at+=8;continue;}
                std::size_t end=at+8;
                bool distinct=true;
                while(end+8<=buffer.size()&&distinct) {
                    const auto next=qwordAt(end);
                    if(!heapTarget(next)||(next>>32)!=(first>>32)) break;
                    for(std::size_t seen=at;seen<end;seen+=8)
                        if(qwordAt(seen)==next) {distinct=false;break;}
                    if(distinct) end+=8;
                }
                if((end-at)/8>=8) {
                    ++runs;
                    for(std::size_t p=at;p<end;p+=8) {
                        if(section.rva+p<std::uint64_t(layout.table)) continue;
                        const auto poolRva=section.rva+p-std::uint64_t(layout.table);
                        if(std::find(candidates.begin(),candidates.end(),poolRva)==candidates.end())
                            candidates.push_back(poolRva);
                    }
                }
                at=end;
            }
        }
    }
    std::snprintf(line,sizeof(line),"  GNames bootstrap: %zu candidate slot(s) in %zu pointer run(s)",
        candidates.size(),runs);
    log(line);
    // Probe pass: id 0 is the hardcoded "None" on UE builds, and only the
    // true pool at the true alignment decodes it there. Volume alone cannot
    // distinguish the real table from a misaligned window into it (a shifted
    // candidate resolves other shards' real names by the thousands), but
    // only shard 0/block 0 entry 0 holds "None". Survivors get a full
    // single-layout validation: a real pool resolves everything through ONE
    // layout, while misaligned candidates only patch together lucky
    // per-id fallbacks. The winning layout is stored on the reader so later
    // name resolution prefers it.
    struct Scored {std::uint64_t rva;int layout,object,low;};
    std::vector<Scored> ranked;
    // Near-misses (id 0 decodes to some ASCII string, just not "None") are
    // the diagnostic trail when every probe fails: their strings show whether
    // candidates decode real engine names at the wrong offsets.
    struct Near {std::uint64_t rva;int layout;std::string first,second,third;};
    std::vector<Near> nears;
    constexpr std::size_t kMaxProbes=40000;
    for(std::size_t i=0;i<candidates.size();++i) {
        if(i>=kMaxProbes) {log("  candidate cap reached; retry with --gnames=0x<rva> if the pool was missed");break;}
        reader.SetGNamesAnchor(candidates[i]);
        for(int layout=0;layout<4;++layout) {
            auto first=reader.NameVia(0,layout);
            if(first!="None") {
                if(!first.empty()&&nears.size()<6)
                    nears.push_back({candidates[i],layout,first,reader.NameVia(1,layout),reader.NameVia(2,layout)});
                continue;
            }
            int object=0;
            for(auto id:ids) if(!reader.NameVia(id,layout).empty()) ++object;
            int low=0;
            for(std::uint32_t id=0;id<64;++id) if(!reader.NameVia(id,layout).empty()) ++low;
            ranked.push_back({candidates[i],layout,object,low});
            if(object==int(ids.size())&&low>=62) {
                std::snprintf(line,sizeof(line),"  candidate 0x%llX layout #%d: %d/%zu object ids, %d/64 low ids  <-- VALID",
                    static_cast<unsigned long long>(candidates[i]),layout,object,ids.size(),low);
                log(line);
                reader.SetGNamesAnchor(candidates[i],layout);
                return candidates[i];
            }
        }
    }
    std::sort(ranked.begin(),ranked.end(),[](const Scored& a,const Scored& b){
        return a.object*3+a.low>b.object*3+b.low;
    });
    for(std::size_t i=0;i<ranked.size()&&i<3;++i) {
        std::snprintf(line,sizeof(line),"  candidate 0x%llX layout #%d: %d/%zu object ids, %d/64 low ids%s",
            static_cast<unsigned long long>(ranked[i].rva),ranked[i].layout,ranked[i].object,ids.size(),ranked[i].low,
            i==0?"  <-- best":"");
        log(line);
    }
    if(!ranked.empty()&&ranked.front().low>=48&&ranked.front().object>=std::max(6,int(ids.size())*3/4)) {
        log("  accepting the best-ranked pool; confirm with --verify-anchors before merging offsets");
        reader.SetGNamesAnchor(ranked.front().rva,ranked.front().layout);
        return ranked.front().rva;
    }
    if(ranked.empty())
        for(const auto& miss:nears) {
            std::snprintf(line,sizeof(line),"  near-miss 0x%llX layout #%d: id0='%s' id1='%s' id2='%s'",
                static_cast<unsigned long long>(miss.rva),miss.layout,
                miss.first.c_str(),miss.second.c_str(),miss.third.c_str());
            log(line);
        }
    reader.SetGNamesAnchor(Offsets::GNames); // restore the compiled-in anchor
    return 0;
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
        if(resolved>=kMinNameResolutions) {
            result.gnames=gnamesHint;
            reader.SetGNamesAnchor(gnamesHint,DetectPoolLayout(reader,{}));
        }
        else log("Hint rejected; falling back to signature scan.");
    }
    if(!result.gnames) result.gnames=FindGNames(reader,base,sections,log,progress);
    if(!result.gnames) result.gnames=FindGNamesLazyInit(reader,base,sections,log);
    if(!result.gnames)
        log("GNames signatures matched nothing; will bootstrap from live object name ids after GUObjectArray.");

    // 2-3. GUObjectArray and the GNames bootstrap are decided together:
    // metaclass scores alone fluctuate a few points between runs, so the
    // candidates are tried best-first and a candidate only wins when the
    // reflection walk verifies with real name resolution against the pool.
    const auto candidates=FindGObjects(reader,base,sections,log,progress);
    if(candidates.empty()) {log("FAIL: GUObjectArray not found in .data.");return result;}
    Dump::Reflection reflection(base,reader);
    bool verified=false;
    bool poolBootstrapTried=false;
    for(std::size_t picked=0;picked<candidates.size()&&picked<4&&!verified;++picked) {
        const auto& candidate=candidates[picked];
        if(!result.gnames&&!poolBootstrapTried) {
            poolBootstrapTried=true;
            result.gnames=FindGNamesFromObjects(reader,base,sections,candidate,log);
            if(!result.gnames)
                log("GNames pool bootstrap failed; continuing with structural (name-independent) verification.");
        }
        const auto report=reflection.Verify(candidate.rva);
        char line[160];
        if(report.Ok()) {
            result.gobjects=candidate.rva;
            result.gobjectsArrayLayout=report.arrayLayout;
            result.gobjectsItemLayout=report.itemLayout;
            verified=true;
            std::snprintf(line,sizeof(line),"GUObjectArray verified: %d objects (array layout #%d, item layout #%d; %d/%d sampled names)",
                report.numElements,report.arrayLayout,report.itemLayout,report.resolvedNames,report.validObjects);
            log(line);
        } else if(!result.gnames&&report.header&&report.walk) {
            // Name-independent mode: the comparison pool is unreachable on
            // this target, so structural validity is the acceptance bar.
            result.gobjects=candidate.rva;
            result.gobjectsArrayLayout=report.arrayLayout;
            result.gobjectsItemLayout=report.itemLayout;
            verified=true;
            std::snprintf(line,sizeof(line),"GUObjectArray verified STRUCTURALLY (no name pool): %d objects (array layout #%d, item layout #%d; %d/%d entries valid)",
                report.numElements,report.arrayLayout,report.itemLayout,report.validObjects,report.sampledEntries);
            log(line);
        } else {
            std::snprintf(line,sizeof(line),"  candidate 0x%llX failed reflection verification (%d/%d sampled names); trying the next one",
                static_cast<unsigned long long>(candidate.rva),report.resolvedNames,report.validObjects);
            log(line);
        }
    }
    if(!verified) {
        log(result.gnames?"FAIL: no GUObjectArray candidate verified against the name pool."
                          :"FAIL: GNames not found by signature or bootstrap. Re-run with --gnames=0x<rva>.");
        return result;
    }
    if(candidates.size()>1)
        log("NOTE: multiple GUObjectArray candidates; using the first verified one. Re-run with --objects= to override.");

    // 4a. Name-independent GWorld/GEngine discovery. With the comparison pool
    // unreachable, live instances cannot be found by class name. Instead scan
    // .data for qword slots pointing into GUObjectArray chunk memory and keep
    // only slots whose target resolves the full possession chain (object ->
    // GameInstance -> LocalPlayers -> PlayerController -> Pawn -> class).
    // UWorld and UGameEngine both resolve it (they share the GameInstance);
    // UWorld is discriminated by a valid GameState object at WorldGameState.
    // Requires a live match, exactly like the name-based path.
    if(!result.gnames) {
        const auto& al=Dump::Refl::ArrayLayouts[result.gobjectsArrayLayout];
        const auto& it=Dump::Refl::ItemLayouts[result.gobjectsItemLayout];
        // UObjects are NOT stored inside the FUObjectItem chunks; the items
        // point at them. Collect the live object addresses from the chunk
        // entries (bulk-read, parsed locally) so .data slot values can be
        // matched against real instances.
        std::unordered_set<std::uint64_t> liveObjects;
        {
            std::int32_t chunkCount{},elements{};
            std::uint64_t objects=0;
            if(reader.Read(base+result.gobjects+al.numChunks,chunkCount)&&chunkCount>0&&chunkCount<=1024&&
               reader.Read(base+result.gobjects+al.numElements,elements)&&elements>0)
                objects=reader.Ptr(base+result.gobjects+al.objects);
            if(!objects) {
                log("Structural GWorld/GEngine scan: GUObjectArray header unreadable; skipped.");
                return result;
            }
            liveObjects.reserve(std::size_t(elements)+16);
            for(int c=0;c<chunkCount;++c) {
                std::uint64_t chunk{};
                if(!reader.Read(objects+std::uint64_t(c)*8,chunk)) continue;
                chunk&=~0xFULL;
                const auto populated=std::clamp(elements-c*65536,0,65536);
                if(!Pointer(chunk)||populated<=0) continue;
                std::vector<std::uint8_t> items(std::size_t(populated)*it.size,0);
                constexpr std::size_t block=64*1024;
                for(std::size_t at=0;at<items.size();at+=block) {
                    const auto length=std::min(block,items.size()-at);
                    reader.ReadRaw(chunk+at,items.data()+at,length); // unreadable blocks stay zero
                }
                for(std::size_t i=0;i<std::size_t(populated);++i) {
                    std::uint64_t object{};
                    std::memcpy(&object,items.data()+i*it.size+it.object,8);
                    if(Pointer(object)) liveObjects.insert(object);
                }
            }
        }
        if(liveObjects.empty()) {
            log("Structural GWorld/GEngine scan: no live objects collected; skipped.");
            return result;
        }
        auto inObjects=[&](std::uint64_t va){return liveObjects.count(va)!=0;};
        std::uint64_t imageEnd=0;
        for(const auto& s:sections) imageEnd=std::max(imageEnd,s.rva+s.size);
        // Verdict per distinct target value: 0 = chain does not resolve,
        // 1 = UWorld, 2 = engine-side instance. Cached: many .data slots
        // reference the same object.
        std::unordered_map<std::uint64_t,int> verdict;
        std::unordered_map<std::uint64_t,std::uint64_t> gameInstanceOf;
        auto classify=[&](std::uint64_t object)->int {
            const auto vtable=reader.Ptr(object);
            if(!vtable||vtable<base||vtable>=base+imageEnd) return 0;
            const auto instance=reader.Ptr(object+Offsets::GameInstance);
            if(!instance||!inObjects(instance)) return 0;
            for(auto local:reader.Pointers(instance+Offsets::LocalPlayers,16)) {
                const auto controller=reader.Ptr(local+Offsets::LocalPlayerController);
                if(!controller) continue;
                for(auto pawnOffset:{Offsets::ControllerPawnCurrent,Offsets::ControllerPawn,Offsets::ControllerPawnAlt})
                    if(const auto pawn=reader.Ptr(controller+pawnOffset))
                        if(reader.Ptr(pawn+Offsets::UObjectClass)) {
                            gameInstanceOf[object]=instance;
                            // UWorld owns a UGameState; an engine-side object
                            // has no valid object at that offset.
                            const auto state=reader.Ptr(object+Offsets::WorldGameState);
                            const auto stateVtable=state?reader.Ptr(state):0;
                            return stateVtable>=base&&stateVtable<base+imageEnd?1:2;
                        }
            }
            return 0;
        };
        std::size_t pointed=0;
        std::vector<std::pair<std::uint64_t,std::uint64_t>> engines; // slot rva, game instance
        for(const auto& section:sections) {
            if(section.name!=".data") continue;
            std::vector<std::uint8_t> buffer;
            if(!ReadSectionBuffered(reader,base,section,buffer)) continue;
            for(std::size_t at=0;at+8<=buffer.size();at+=8) {
                std::uint64_t value{};
                std::memcpy(&value,buffer.data()+at,8);
                if(!Pointer(value)||!inObjects(value)) continue;
                ++pointed;
                auto [slot,fresh]=verdict.try_emplace(value,0);
                if(fresh) slot->second=classify(value);
                if(slot->second==1) {
                    result.gworld.push_back(section.rva+at);
                    if(!result.worldInstance) result.worldInstance=value;
                } else if(slot->second==2) {
                    engines.push_back({section.rva+at,gameInstanceOf[value]});
                    if(!result.engineInstance) result.engineInstance=value;
                }
            }
        }
        // Both globals reference the same UGameInstance; keep engine
        // candidates consistent with the resolved world when there is one.
        const std::uint64_t worldGi=result.worldInstance?gameInstanceOf[result.worldInstance]:0;
        for(auto [rva,gi]:engines)
            if(!worldGi||gi==worldGi) result.gengine.push_back(rva);
        {
            char line[224];
            std::snprintf(line,sizeof(line),
                "Structural GWorld/GEngine scan: %zu slot(s) reference live objects (%zu instances); "
                "GWorld %zu candidate(s), GEngine %zu candidate(s)",
                pointed,liveObjects.size(),result.gworld.size(),result.gengine.size());
            log(line);
            if(result.worldInstance) {
                std::snprintf(line,sizeof(line),"Live instances (structural): World 0x%llX%s",
                    static_cast<unsigned long long>(result.worldInstance),
                    result.engineInstance?"":" (no engine-side instance found)");
                log(line);
            }
        }
        if(!worldGi&&!result.gengine.empty())
            log("NOTE: engine-side instance(s) without a resolved World; GEngine candidates are unconfirmed.");
        if(result.gworld.empty()&&result.gengine.empty())
            log("No possession chain resolved (main menu has no local pawn). Enter a match and re-run.");
        return result;
    }

    // 4. GWorld/GEngine via live instances (reflection already verified).
    // Every World is kept: the first one in the object array is the class
    // default object (Default__World), which no global points to (live
    // 2026-11-26: taking only the first World found no GWorld in a match).
    std::vector<std::uint64_t> worlds;
    reflection.ForEachObject([&](std::uint64_t object,std::uint64_t,std::uint32_t) {
        const auto className=reflection.ClassName(object);
        if(className=="World"&&worlds.size()<64) worlds.push_back(object);
        if(!result.engineInstance&&className=="GameEngine") result.engineInstance=object;
    },progress);
    if(!worlds.empty()) result.worldInstance=worlds.front();
    if(!result.worldInstance) {
        log("No live World instance found (main menu?). GWorld/GEngine scan skipped; enter a match and re-run.");
        return result;
    }
    {
        char line[160];
        std::snprintf(line,sizeof(line),"Live instances: %zu World(s), first 0x%llX%s",
            worlds.size(),static_cast<unsigned long long>(result.worldInstance),
            result.engineInstance?"":" (no GameEngine found)");
        log(line);
    }
    for(const auto& section:sections) {
        if(section.name!=".data") continue;
        std::vector<std::uint8_t> buffer;
        if(!ReadSectionBuffered(reader,base,section,buffer)) continue;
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
        for(auto world:worlds)
            for(auto rva:ValueScan(buffer,section.rva,world))
                if(!inObjects(rva)&&ValidateWorldChain(reader,base,rva)) {
                    if(result.gworld.empty()) result.worldInstance=world; // the World a global really points to
                    result.gworld.push_back(rva);
                }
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
