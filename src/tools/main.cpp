// Wardogs Tools: console-only diagnostic and investigative utilities for the
// Wardogs Lite reader. Shares the core headers (Reader/Dma/Offsets) with the
// overlay; carries no ImGui/D3D code.
#include <Windows.h>
#include <cstdarg>
#include <filesystem>
#include <fstream>
#include <atomic>
#include <mutex>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include <numeric>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <set>
#include <map>
#include <functional>
#include <optional>
#include <bit>
#include <cstring>
#include <ctime>
#include "core/Console.h"
#include "core/Dma.h"
#include "tools/Dumper.h"
#include "tools/Anchors.h"
#include "tools/PakKey.h"
#include "tools/Usmap.h"
#include "core/ActorArray.h"
#include "core/VehicleSurvey.h"
#include "overlay/MotionReader.h"
#include "overlay/ThrowArc.h"
// Diagnostics capture everyone: no team filtering, 1000 m range.
static Wardogs::DrawPolicy ToolPolicy(bool bones){Wardogs::DrawPolicy p;p.bones=bones;p.boneDistance=1000;p.teamCheck=false;p.showDowned=true;p.healthBars=true;return p;}
// TLB hygiene for every mode (2026-12-09). VMM background refresh is off, so
// like the overlay (30 s, main.cpp housekeeping) the tools must drop cached
// address translations themselves: without it a mode that outlives a match is
// left reading the next match's memory through the old translations and every
// read fails (live 2026-12-09: --watch-pose stuck on "Local position
// unavailable" for 6 minutes after a new match). One background thread for all
// modes; it and every handle close go through Dma::Transfer, so a refresh can
// never touch a closed handle.
static void CloseToolDma(){
    bool closed=false;
    Dma::Transfer(false,[&]{if(Dma::vmm){VMMDLL_Close(Dma::vmm);Dma::vmm=nullptr;Dma::pid=0;closed=true;}});
    if(closed)Log("DMA handle closed.");
}
static std::jthread StartTlbRefresher(){
    return std::jthread([](std::stop_token stop){
        auto last=std::chrono::steady_clock::now();
        while(!stop.stop_requested()){
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
            if(std::chrono::steady_clock::now()-last<std::chrono::seconds(30))continue;
            last=std::chrono::steady_clock::now();
            Dma::Transfer(false,[]{if(Dma::vmm&&Dma::pid)VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_TLB,1);});
        }
    });
}
// --verify-anchors / --dump-offsets: console-only DMA diagnostics, no overlay.
// Verifies the global tables, and optionally reflects the live game to check
// every member offset in Offsets.h. Optional second argument --objects=0x...
// overrides the GUObjectArray RVA when the anchor itself has shifted.
static int DumpMode(bool fullDump,int argc,char** argv){
    std::uint64_t objectsRva=MapDiagnostic::ObjectsRva;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--objects=")){
            const std::string value(arg.substr(10));
            char* end=nullptr;
            const auto parsed=std::strtoull(value.c_str(),&end,16);
            if(end&&*end=='\0')objectsRva=parsed;
        }
    }
    Log("%s: GUObjectArray RVA 0x%llX",fullDump?"--dump-offsets":"--verify-anchors",
        static_cast<unsigned long long>(objectsRva));
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX",Dma::pid,static_cast<unsigned long long>(base));
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    Wardogs::Dump::Reflection reflection(base,reader,[&](const auto& ranges){memory.Prefetch(ranges);});
    double lastProgress=Seconds();
    auto progress=[&](int percent){
        if(Seconds()-lastProgress>=2){Log("Scanning GUObjectArray: %d%%",percent);lastProgress=Seconds();}
    };
    if(!fullDump){
        const auto anchors=reflection.Verify(objectsRva);
        Log("GUObjectArray: %s (%d objects, %d chunks, array layout #%d, item layout #%d; sampled %d entries: %d valid, %d named)",
            anchors.header?"OK":"FAILED",anchors.numElements,anchors.numChunks,anchors.arrayLayout,anchors.itemLayout,
            anchors.sampledEntries,anchors.validObjects,anchors.resolvedNames);
        Log("GNames/FNamePool: %s (%d sampled names resolved)",anchors.names?"OK":"FAILED",anchors.resolvedNames);
        // Decoded-string sanity: printable is not enough, the strings must be
        // the real engine names (a wrong pool layout decodes printable junk).
        {std::string sample;
         for(std::uint32_t id=0;id<24;++id){
             auto n=reader.Name(id);
             if(n.empty())continue;
             if(!sample.empty())sample+=", ";
             sample+=std::to_string(id)+"="+n;
         }
         Log("Name sample (low ids): %s",sample.empty()?"<none resolved>":sample.c_str());}
        {int shown=0;
         reflection.ForEachObject([&](std::uint64_t object,std::uint64_t,std::uint32_t){
             if(shown>=10)return;
             const auto name=reflection.ObjectName(object);
             const auto klass=reflection.ClassName(object);
             if(name.empty())return;
             Log("  object sample: '%s' : class '%s'",name.c_str(),klass.c_str());
             ++shown;
         });
         if(!shown)Log("  object sample: no named objects in the first window");}
        if(anchors.worldPointer)Log("GWorld: %s (0x%llX%s%s)",
            anchors.world?"OK":anchors.names?"UNEXPECTED":"PRESENT (class unresolved without name pool)",
            static_cast<unsigned long long>(anchors.worldPointer),
            anchors.worldClass.empty()?"":", class '",anchors.worldClass.empty()?"":(anchors.worldClass+"'").c_str());
        else Log("GWorld: not loaded (main menu or lobby; re-check in a match)");
        if(anchors.enginePointer)Log("GEngine: %s (0x%llX%s%s)",
            anchors.engine?"OK":anchors.names?"UNEXPECTED":"PRESENT (class unresolved without name pool)",
            static_cast<unsigned long long>(anchors.enginePointer),
            anchors.engineClass.empty()?"":", class '",anchors.engineClass.empty()?"":(anchors.engineClass+"'").c_str());
        else Log("GEngine: null or unreadable");
        if(!anchors.Ok()){
            if(anchors.StructuralOk()){
                Log("PASS (structural): object table verified name-independently; the comparison name pool is unreachable on this build, so name-based checks are skipped.");
                return 0;
            }
            Log("FAIL: core anchors unusable; try --objects=0x... or re-derive GObjects/GNames.");return 1;
        }
        Log("PASS: core anchors verified against the live game.");
        return 0;
    }
    auto result=Wardogs::Dump::DumpOffsets(reflection,objectsRva,progress);
    if(!result.anchors.Ok()){
        Log("FAIL: core anchors unusable (GObjects header/walk or GNames). Try --objects=0x... first.");
        return 1;
    }
    Log("Scanned %d objects; dumped %zu structs.",result.objectsScanned,result.classes.size());
    int matched=0,differs=0,missing=0;
    for(const auto& r:result.specs){
        if(r.status==Wardogs::Dump::ResolveStatus::Match)++matched;
        else if(r.status==Wardogs::Dump::ResolveStatus::Differs)++differs;
        else ++missing;
        char current[16],live[16];
        std::snprintf(current,sizeof(current),"0x%llX",static_cast<unsigned long long>(r.spec.current));
        std::snprintf(live,sizeof(live),"0x%X",r.offset);
        std::string detail;
        if(r.status!=Wardogs::Dump::ResolveStatus::NotFound)detail=r.owner+" ["+r.type+"]";
        else if(!r.note.empty())detail=r.note;
        if(r.status==Wardogs::Dump::ResolveStatus::Ambiguous)
            for(const auto& c:r.candidates)detail+=(detail.empty()?"":"; ")+c;
        Log("%-9s %-28s current %-10s live %-10s %s",Wardogs::Dump::Label(r.status),
            r.spec.constant.c_str(),current,
            r.status==Wardogs::Dump::ResolveStatus::NotFound||r.status==Wardogs::Dump::ResolveStatus::Ambiguous?"-":live,
            detail.c_str());
    }
    Log("Offset comparison: %d match, %d differ, %d unresolved.",matched,differs,missing);
    wchar_t exe[MAX_PATH];GetModuleFileNameW(nullptr,exe,MAX_PATH);
    const auto directory=std::filesystem::path(exe).parent_path();
    const auto headerPath=directory/"Offsets.generated.h",dumpPath=directory/"WardogsLite-dump.txt";
    {std::ofstream file(headerPath,std::ios::trunc);file<<Wardogs::Dump::GenerateHeader(result);}
    {std::ofstream file(dumpPath,std::ios::trunc);file<<Wardogs::Dump::DumpText(result);}
    Log("Wrote %ls",headerPath.c_str());
    Log("Wrote %ls",dumpPath.c_str());
    return 0;
}
// --probe=0x<rva>: raw hex/pointer inspection of a module RVA over DMA.
// Diagnostic for reverse-engineering structures the scanners can't parse.
static int ProbeMode(int argc,char** argv){
    std::uint64_t rva=0;
    {const std::string value(argv[1]+8);char* end=nullptr;
     rva=std::strtoull(value.c_str(),&end,16);
     if(!end||*end!='\0'){Log("ERROR: --probe=0x<rva> expected");return 1;}}
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX; probing RVA 0x%llX",Dma::pid,
        static_cast<unsigned long long>(base),static_cast<unsigned long long>(rva));
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    for(std::uint64_t off=0;off<0x100;off+=8){
        std::uint64_t q{};
        if(!reader.Read(base+rva+off,q)){Log("+0x%02llX: <unreadable>",static_cast<unsigned long long>(off));continue;}
        if(!Wardogs::Pointer(q)){Log("+0x%02llX: 0x%016llX",static_cast<unsigned long long>(off),static_cast<unsigned long long>(q));continue;}
        std::array<std::uint8_t,0x60> target{};
        std::string preview;
        if(reader.ReadRaw(q,target.data(),target.size()))
            for(auto c:target) { if(preview.size()>=64) break;
                preview.push_back(c>=32&&c<=126?char(c):'.'); }
        else preview="<unreadable>";
        Log("+0x%02llX: 0x%016llX -> |%s|",static_cast<unsigned long long>(off),
            static_cast<unsigned long long>(q),preview.c_str());
    }
    return 0;
}
// --probe-addr=0x<abs>: like --probe but takes an absolute process address
// (heap regions), not a module RVA. Read-only.
static int ProbeAddrMode(int argc,char** argv){
    std::uint64_t addr=0;
    {const std::string value(argv[1]+13);char* end=nullptr;
     addr=std::strtoull(value.c_str(),&end,16);
     if(!end||*end!='\0'||!addr){Log("ERROR: --probe-addr=0x<abs> expected");return 1;}}
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX; probing 0x%llX",Dma::pid,
        static_cast<unsigned long long>(base),static_cast<unsigned long long>(addr));
    std::vector<std::uint8_t> buffer(0x200);
    DWORD got=0;
    if(!VMMDLL_MemReadEx(Dma::vmm,Dma::pid,addr,buffer.data(),DWORD(buffer.size()),&got,0)||!got){
        Log("<unreadable>");return 1;
    }
    for(std::size_t i=0;i<got;i+=32){
        std::string hex,ascii;
        for(std::size_t j=i;j<i+32&&j<got;++j){
            char t[4];std::snprintf(t,sizeof(t),"%02X ",buffer[j]);hex+=t;
            ascii.push_back(buffer[j]>=32&&buffer[j]<=126?char(buffer[j]):'.');
        }
        Log("+0x%03zX: %s |%s|",i,hex.c_str(),ascii.c_str());
    }
    return 0;
}
// --probe-obj=0x<abs>: object inspector. Prints the object's own name and
// class, then every qword of the first 0x100 bytes annotated: pointers that
// land on UObject-looking addresses get '<name>' : class '<class>', and lone
// name ids get resolved. Diagnostic; read-only.
static int ProbeObjMode(int argc,char** argv){
    std::uint64_t addr=0;
    {const std::string value(argv[1]+12);char* end=nullptr;
     addr=std::strtoull(value.c_str(),&end,16);
     if(!end||*end!='\0'||!addr){Log("ERROR: --probe-obj=0x<abs> expected");return 1;}}
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX; probing object 0x%llX",Dma::pid,
        static_cast<unsigned long long>(base),static_cast<unsigned long long>(addr));
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    auto className=[&](std::uint64_t klass){
        std::uint32_t id{};
        return reader.Read(klass+0x18,id)?reader.Name(id):std::string{};
    };
    auto plausible=[&](std::uint64_t p){
        if(p<0x10000||p>=0x0000800000000000) return false;
        std::uint64_t probe{};
        return reader.Read(p,probe);
    };
    std::uint64_t klass{};std::uint32_t nameId{};
    if(reader.Read(addr+0x10,klass)&&plausible(klass)&&reader.Read(addr+0x18,nameId))
        Log("object: '%s' : class '%s'",reader.Name(nameId).c_str(),className(klass).c_str());
    for(std::size_t off=0;off<0x100;off+=8){
        std::uint64_t q{};
        if(!reader.Read(addr+off,q)){Log("+0x%02zX: <unreadable>",off);continue;}
        if(plausible(q)){
            std::uint64_t tk{};std::uint32_t tn{};
            if(reader.Read(q+0x10,tk)&&plausible(tk)&&reader.Read(q+0x18,tn)){
                const auto n=reader.Name(tn);
                if(!n.empty()){
                    Log("+0x%02zX: 0x%016llX -> '%s' : class '%s'",off,
                        static_cast<unsigned long long>(q),n.c_str(),className(tk).c_str());
                    continue;
                }
            }
            Log("+0x%02zX: 0x%016llX -> (pointer)",off,static_cast<unsigned long long>(q));
            continue;
        }
        if(q&&q<0x100000000){
            const auto n=reader.Name(std::uint32_t(q));
            if(!n.empty()){
                Log("+0x%02zX: 0x%016llX  (name id 0x%llX = '%s')",off,
                    static_cast<unsigned long long>(q),
                    static_cast<unsigned long long>(q&0xFFFFFFFF),n.c_str());
                continue;
            }
        }
        Log("+0x%02zX: 0x%016llX",off,static_cast<unsigned long long>(q));
    }
    return 0;
}
// --scan-blocks: heuristic hunt for FNamePool entry blocks. Finds runs of
// consecutive same-arena heap pointers in .data (block-table shape), reads
// each run slot's target, and prints the most name-like blocks as ASCII
// previews for manual inspection. Diagnostic; read-only.
static int ScanBlocksMode(int argc,char** argv){
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX",Dma::pid,static_cast<unsigned long long>(base));
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    const auto sections=Wardogs::Anchors::PeSections(reader,base);
    std::uint64_t imageEnd=0;
    for(const auto& s:sections) imageEnd=std::max(imageEnd,s.rva+s.size);
    auto heapTarget=[&](std::uint64_t v){
        return Wardogs::Pointer(v)&&(v&0x7)==0&&(v<base||v>=base+imageEnd);
    };
    struct Run {std::uint64_t rva;std::vector<std::uint64_t> slots;int score{};};
    std::vector<Run> runs;
    std::unordered_map<std::uint64_t,int> targetScore;
    std::unordered_map<std::uint64_t,std::string> targetPreview;
    for(const auto& section:sections) {
        if(section.name!=".data") continue;
        std::vector<std::uint8_t> buffer;
        if(!Wardogs::Anchors::ReadSectionBuffered(reader,base,section,buffer)) continue;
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
            if((end-at)/8>=4) {
                Run run{section.rva+at,{}};
                for(std::size_t p=at;p<end;p+=8) run.slots.push_back(qwordAt(p));
                runs.push_back(std::move(run));
            }
            at=end;
        }
    }
    Log("%zu pointer run(s) in .data; reading slot targets...",runs.size());
    int reads=0;
    for(auto& run:runs) {
        for(auto target:run.slots) {
            if(reads>60000) break;
            if(targetScore.count(target)) {run.score=std::max(run.score,targetScore[target]);continue;}
            std::array<std::uint8_t,0x100> bytes{};
            ++reads;
            if(!reader.ReadRaw(target,bytes.data(),bytes.size())) {targetScore[target]=0;continue;}
            int printable=0,asciiRun=0,longest=0,cur=0;
            std::string preview;
            for(std::size_t i=0;i<bytes.size();++i) {
                const auto c=bytes[i];
                const bool ok=c>=32&&c<=126;
                if(i>=8&&i<0x80&&ok) ++printable;
                cur=ok?cur+1:0;longest=std::max(longest,cur);
                preview.push_back(ok?char(c):'.');
            }
            // Name-like: dense printable text with at least one real word.
            const int score=printable+longest*4;
            targetScore[target]=score;
            targetPreview[target]=preview;
            run.score=std::max(run.score,score);
        }
    }
    std::sort(runs.begin(),runs.end(),[](const Run& a,const Run& b){return a.score>b.score;});
    for(std::size_t i=0;i<runs.size()&&i<25;++i) {
        const auto& run=runs[i];
        Log("run 0x%llX (%zu slots, score %d):",static_cast<unsigned long long>(run.rva),run.slots.size(),run.score);
        for(std::size_t s=0;s<run.slots.size()&&s<4;++s)
            Log("  slot %zu -> 0x%llX |%.64s|",s,static_cast<unsigned long long>(run.slots[s]),
                targetPreview[run.slots[s]].c_str());
    }
    return 0;
}
// --find-pool: direct hunt for FNamePool block 0. Every .data/.bss qword
// pointing outside the image is checked for the FNameEntryHeader + "None"
// signature (EName::None is always the pool's first entry). A matching
// slot is Blocks[0] of an FNameEntryAllocator; the standard layout puts the
// pool base 0x10 bytes before it. Read-only diagnostic.
static int FindPoolMode(int argc,char** argv){
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX",Dma::pid,static_cast<unsigned long long>(base));
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    const auto sections=Wardogs::Anchors::PeSections(reader,base);
    std::uint64_t imageEnd=0;
    for(const auto& s:sections) imageEnd=std::max(imageEnd,s.rva+s.size);
    std::unordered_set<std::uint64_t> seen;
    int candidates=0,hits=0,readFails=0;
    // Format-agnostic: block 0 holds the hardcoded ENames, so any pointer
    // whose target contains "None" AND "ByteProperty" near its start is the
    // pool's first block regardless of header layout. Hex context is dumped
    // so the exact entry format can be read off manually.
    auto context=[&](const std::uint8_t* d,std::size_t have,std::size_t at){
        std::string hex,ascii;
        const std::size_t begin=at>=8?at-8:0,end=std::min(have,at+24);
        for(std::size_t i=begin;i<end;++i){
            char b[4];std::snprintf(b,sizeof(b),"%02X ",d[i]);hex+=b;
            ascii.push_back(d[i]>=32&&d[i]<=126?char(d[i]):'.');
        }
        Log("    +0x%02zX: %s |%s|",begin,hex.c_str(),ascii.c_str());
    };
    auto contains=[&](const std::uint8_t* d,std::size_t have,const char* word,std::size_t limit){
        const auto n=std::strlen(word);
        for(std::size_t i=0;i+n<=std::min(have,limit);++i)
            if(std::memcmp(d+i,word,n)==0)return static_cast<int>(i);
        return -1;
    };
    auto probe=[&](const char* kind,std::uint64_t slotRva,std::uint64_t address){
        std::array<std::uint8_t,0x100> d{};
        if(!reader.ReadRaw(address,d.data(),d.size())){++readFails;return false;}
        const int noneAt=contains(d.data(),d.size(),"None",0xC0);
        const int byteAt=contains(d.data(),d.size(),"ByteProperty",0xC0);
        if(noneAt<0&&byteAt<0)return false;
        ++hits;
        Log("candidate (%s) slot 0x%llX -> 0x%llX  (\"None\" at +0x%X, \"ByteProperty\" at +0x%X):",
            kind,static_cast<unsigned long long>(slotRva),static_cast<unsigned long long>(address),noneAt,byteAt);
        if(noneAt>=0)context(d.data(),d.size(),std::size_t(noneAt));
        if(byteAt>=0)context(d.data(),d.size(),std::size_t(byteAt));
        return true;
    };
    for(const auto& section:sections){
        if(section.name!=".data"&&section.name!=".bss"&&section.name!=".msvcjmc"&&section.name!="CPADinfo")continue;
        std::vector<std::uint8_t> buffer;
        if(!Wardogs::Anchors::ReadSectionBuffered(reader,base,section,buffer))continue;
        for(std::size_t at=0;at+8<=buffer.size()&&hits<16;at+=8){
            std::uint64_t v{};
            std::memcpy(&v,buffer.data()+at,8);
            if(!Wardogs::Pointer(v)||(v>=base&&v<base+imageEnd))continue;
            if(!seen.insert(v).second)continue;
            ++candidates;
            // Direct: the slot itself points at block 0.
            if(probe("direct",section.rva+at,v))continue;
            // Indirect: the slot points at a heap pool struct whose Blocks
            // array (near its start) points at block 0.
            std::array<std::uint8_t,0x48> head{};
            if(!reader.ReadRaw(v,head.data(),head.size()))continue;
            for(std::size_t off=0;off+8<=head.size();off+=8){
                std::uint64_t w{};
                std::memcpy(&w,head.data()+off,8);
                if(!Wardogs::Pointer(w)||(w>=base&&w<base+imageEnd))continue;
                if(!seen.insert(w).second)continue;
                if(probe("indirect",section.rva+at,w)){
                    Log("    (pool struct at 0x%llX, Blocks array near +0x%llX)",
                        static_cast<unsigned long long>(v),static_cast<unsigned long long>(off));
                    break;
                }
            }
        }
    }
    Log("Checked %d outside-image pointer slot(s); %d hit(s), %d failed target read(s).",candidates,hits,readFails);
    if(!hits){
        Log("FAIL: no name-pool block found in any .data pointer. Pool may be encrypted or referenced only from .text.");
        return 1;
    }
    Log("Direct hit: pool base = slot - 0x10 (standard FNameEntryAllocator).");
    Log("Indirect hit: the .data slot IS the GNames global holding a pool pointer; anchor = slot RVA.");
    Log("Verify with: --find-anchors --gnames=0x<anchor>");
    return 0;
}
// --vad-scan: sweep all private committed memory for FNamePool block 0 via
// the hardcoded EName strings ("None" at entry 0, "ByteProperty" at 1).
// Finds the block without needing the Blocks array, then searches the
// module's writable sections for the slot that references it. Read-only.
static int VadScanMode(int argc,char** argv){
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX",Dma::pid,static_cast<unsigned long long>(base));
    PVMMDLL_MAP_VAD map=nullptr;
    if(!VMMDLL_Map_GetVadU(Dma::vmm,Dma::pid,FALSE,&map)||!map){Log("ERROR: VAD map unavailable.");return 1;}
    struct FreeVad {PVMMDLL_MAP_VAD& ref;~FreeVad(){VMMDLL_MemFree(ref);}} freeMap{map};
    Log("VAD map: %u entries; scanning private committed ranges...",map->cMap);
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    // Pass 1: find block-0 candidates. ANSI entries pack [u16 hdr][name] at
    // 2-byte alignment: "None" (2+4=6) then "ByteProperty" header at +6,
    // name at +8. Wide doubles the name bytes (10, name at +12).
    struct Block0 {std::uint64_t address;bool wide;};
    std::vector<Block0> blocks;
    std::uint64_t scanned=0,failed=0;
    double lastLog=Seconds();
    std::string w1="None",w2="ByteProperty";
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--w1="))w1=std::string(arg.substr(5));
        else if(arg.starts_with("--w2="))w2=std::string(arg.substr(5));
    }
    std::string wideWord;
    for(char c:w2){wideWord.push_back(c);wideWord.push_back('\0');}
    std::string wideNone;
    for(char c:w1){wideNone.push_back(c);wideNone.push_back('\0');}
    // Page-granular: bulk reads stop at the first unbacked page, and pool
    // blocks sit in sparsely-backed VADs.
    std::vector<std::uint8_t> chunk(4096+64);
    for(DWORD i=0;i<map->cMap&&running;++i){
        const auto& e=map->pMap[i];
        if(!e.MemCommit||!e.fPrivateMemory||e.fImage||e.fFile||e.fStack||e.fTeb)continue;
        if(e.vaEnd<=e.vaStart||e.vaEnd-e.vaStart<0x10000)continue;
        for(std::uint64_t at=e.vaStart&~0xFFFULL;at<e.vaEnd;at+=4096){
            DWORD got=0;
            VMMDLL_MemReadEx(Dma::vmm,Dma::pid,at,chunk.data(),4096,&got,0);
            if(got<64){failed+=4096;continue;}
            scanned+=got;
            const auto limit=std::min<DWORD>(got,4096);
            for(std::size_t o=0;o+w2.size()<=limit;++o){
                const bool ansi=std::memcmp(chunk.data()+o,w2.data(),w2.size())==0;
                const bool wide=!ansi&&o+wideWord.size()<=limit&&std::memcmp(chunk.data()+o,wideWord.data(),wideWord.size())==0;
                if(!ansi&&!wide)continue;
                const std::uint64_t hit=at+o;
                std::uint64_t block=0;bool isWide=false;
                // Layout: [u16 hdr][w1][u16 hdr][w2]; block starts w1.size()+4
                // bytes before the w2 hit.
                const auto back=w1.size()+4,wideBack=wideNone.size()+4;
                if(ansi&&o>=back&&std::memcmp(chunk.data()+o-back+2,w1.data(),w1.size())==0){block=hit-back;}
                else if(wide&&o>=wideBack&&std::memcmp(chunk.data()+o-wideBack+2,wideNone.data(),wideNone.size())==0){block=hit-wideBack;isWide=true;}
                if(!block)continue;
                if(std::none_of(blocks.begin(),blocks.end(),[&](const Block0& b){return b.address==block;}))
                    blocks.push_back({block,isWide});
            }
            if(Seconds()-lastLog>=10){Log("  ...%.1f GB scanned, %zu candidate(s)",scanned/1e9,blocks.size());lastLog=Seconds();}
        }
    }
    Log("Scanned %.2f GB of private memory (%.2f GB unreadable); %zu block-0 candidate(s).",
        scanned/1e9,failed/1e9,blocks.size());
    if(blocks.empty()){Log("FAIL: EName pair not found anywhere in private memory.");return 1;}
    // Pass 2: dump each candidate's first entries for manual verification.
    for(const auto& b:blocks){
        std::array<std::uint8_t,0x80> d{};
        if(!reader.ReadRaw(b.address,d.data(),d.size()))continue;
        std::string hex,ascii;
        for(std::size_t i=0;i<d.size();++i){
            char t[4];std::snprintf(t,sizeof(t),"%02X ",d[i]);hex+=t;
            ascii.push_back(d[i]>=32&&d[i]<=126?char(d[i]):'.');
            if(i%32==31){Log("  block 0x%llX +0x%02zX: %s |%s|",static_cast<unsigned long long>(b.address),i-31,hex.c_str(),ascii.c_str());hex.clear();ascii.clear();}
        }
    }
    // Pass 3: find what references block 0. Direct: a Blocks[0] slot inside a
    // module section (inline pool global). Indirect: a module global holding
    // a heap pool pointer; the Blocks array then sits at pool+0x10 (checked
    // across 0x00-0x38 to cover allocator-layout variants).
    const auto sections=Wardogs::Anchors::PeSections(reader,base);
    Log("Module sections:");
    for(const auto& s:sections)Log("  %-9s rva 0x%-9llX size 0x%llX",s.name.c_str(),
        static_cast<unsigned long long>(s.rva),static_cast<unsigned long long>(s.size));
    std::uint64_t imageEnd=0;
    for(const auto& s:sections) imageEnd=std::max(imageEnd,s.rva+s.size);
    for(const auto& b:blocks){
        bool found=false;
        int level2=0;
        struct Indirect {std::uint64_t rva,pool,offset;};
        std::vector<Indirect> indirects;
        for(const auto& section:sections){
            if(section.name!=".data"&&section.name!=".bss"&&section.name!=".msvcjmc"&&section.name!="CPADinfo")continue;
            std::vector<std::uint8_t> buffer;
            if(!Wardogs::Anchors::ReadSectionBuffered(reader,base,section,buffer))continue;
            for(std::size_t at=0;at+8<=buffer.size();at+=8){
                std::uint64_t v{};
                std::memcpy(&v,buffer.data()+at,8);
                if(v==b.address){
                    const auto slot=section.rva+at;
                    Log("block 0x%llX referenced DIRECTLY by slot RVA 0x%llX (%s)",static_cast<unsigned long long>(b.address),
                        static_cast<unsigned long long>(slot),section.name.c_str());
                    Log("=> if this is Blocks[0], GNames anchor = 0x%llX (slot - 0x10)",
                        static_cast<unsigned long long>(slot-0x10));
                    found=true;
                    continue;
                }
                // Indirect candidate: outside-image pointer worth probing.
                if(!Wardogs::Pointer(v)||(v>=base&&v<base+imageEnd))continue;
                if(indirects.size()>=8)continue;
                std::array<std::uint8_t,0x100> head{};
                if(!reader.ReadRaw(v,head.data(),head.size()))continue;
                for(std::size_t off=0;off+8<=head.size();off+=8){
                    std::uint64_t w{};
                    std::memcpy(&w,head.data()+off,8);
                    if(w==b.address){indirects.push_back({section.rva+at,v,off});continue;}
                    // Two levels: global -> pool/array pointer -> Blocks[].
                    if(!Wardogs::Pointer(w)||(w>=base&&w<base+imageEnd))continue;
                    if(++level2>400000)continue;
                    std::array<std::uint8_t,0x100> inner{};
                    if(!reader.ReadRaw(w,inner.data(),inner.size()))continue;
                    for(std::size_t off2=0;off2+8<=inner.size();off2+=8){
                        std::uint64_t u{};
                        std::memcpy(&u,inner.data()+off2,8);
                        if(u==b.address){
                            Log("block 0x%llX at [global RVA 0x%llX] -> 0x%llX -> +0x%llX (two-level)",
                                static_cast<unsigned long long>(b.address),
                                static_cast<unsigned long long>(section.rva+at),
                                static_cast<unsigned long long>(w),static_cast<unsigned long long>(off2));
                            found=true;
                        }
                    }
                }
            }
        }
        for(const auto& in:indirects){
            Log("block 0x%llX found at pool struct 0x%llX +0x%llX; GNames global = RVA 0x%llX",
                static_cast<unsigned long long>(b.address),static_cast<unsigned long long>(in.pool),
                static_cast<unsigned long long>(in.offset),static_cast<unsigned long long>(in.rva));
            found=true;
        }
        if(indirects.size()>1)Log("NOTE: %zu indirect candidates; the true GNames global is the one whose other slots decode.",indirects.size());
        if(!found)Log("block 0x%llX: nothing in module sections references it.",
            static_cast<unsigned long long>(b.address));
        else return 0;
    }
    // Pass 4: the anchor is outside the main module's writable sections.
    // Try (a) the image tail beyond the last section (bss not covered by the
    // section table), then (b) every other loaded module's data sections.
    auto scanRange=[&](std::uint64_t begin,std::uint64_t end,std::uint64_t rvaBase,const char* label){
        std::vector<std::uint8_t> buffer;
        for(std::uint64_t at=begin;at<end;at+=0x100000){
            const auto len=std::min<std::uint64_t>(0x100000,end-at);
            DWORD got=0;
            buffer.resize(len);
            VMMDLL_MemReadEx(Dma::vmm,Dma::pid,at,buffer.data(),DWORD(len),&got,VMMDLL_FLAG_NOCACHE);
            for(std::size_t o=0;o+8<=got;o+=8){
                std::uint64_t v{};
                std::memcpy(&v,buffer.data()+o,8);
                for(const auto& b:blocks)if(v==b.address)
                    Log("block 0x%llX referenced by %s RVA 0x%llX",static_cast<unsigned long long>(b.address),
                        label,static_cast<unsigned long long>(rvaBase+at-base+o));
            }
        }
    };
    // (a) Image tail: SizeOfImage may exceed the last section's end.
    {std::uint32_t peOffset=0,sizeOfImage=0;
     if(reader.Read(base+0x3C,peOffset)&&reader.Read(base+peOffset+0x18+0x38,sizeOfImage)&&sizeOfImage>imageEnd){
        Log("Image tail: SizeOfImage 0x%X exceeds sections (end 0x%llX); scanning tail...",sizeOfImage,
            static_cast<unsigned long long>(imageEnd));
        scanRange(base+imageEnd,base+sizeOfImage,imageEnd,"main image tail");
     } else Log("Image tail: none (SizeOfImage 0x%X, sections end 0x%llX).",sizeOfImage,
        static_cast<unsigned long long>(imageEnd));}
    // (b) Other modules.
    PVMMDLL_MAP_MODULE mods=nullptr;
    if(VMMDLL_Map_GetModuleU(Dma::vmm,Dma::pid,&mods,0)&&mods){
        struct FreeMods {PVMMDLL_MAP_MODULE& ref;~FreeMods(){VMMDLL_MemFree(ref);}} freeMods{mods};
        Log("Loaded modules: %u",mods->cMap);
        for(DWORD i=0;i<mods->cMap;++i){
            const auto& m=mods->pMap[i];
            if(m.vaBase==base)continue;
            if(m.cbImageSize<0x80000)continue;
            Log("  scanning %s (base 0x%llX, size 0x%X)...",m.uszText?m.uszText:"?",
                static_cast<unsigned long long>(m.vaBase),m.cbImageSize);
            const auto modSections=Wardogs::Anchors::PeSections(reader,m.vaBase);
            for(const auto& s:modSections){
                if(s.name==".text"||s.name==".rdata"||s.name==".pdata"||s.name==".rsrc"||
                   s.name==".reloc"||s.name==".rodata"||s.name=="_RDATA"||s.name==".idata"||s.name==".edata")continue;
                if(s.size>64ull*1024*1024)continue;
                std::vector<std::uint8_t> buffer;
                if(!Wardogs::Anchors::ReadSectionBuffered(reader,m.vaBase,s,buffer))continue;
                for(std::size_t at=0;at+8<=buffer.size();at+=8){
                    std::uint64_t v{};
                    std::memcpy(&v,buffer.data()+at,8);
                    for(const auto& b:blocks)if(v==b.address)
                        Log("block 0x%llX referenced by %s!%s+0x%zX (module RVA 0x%llX)",
                            static_cast<unsigned long long>(b.address),m.uszText?m.uszText:"?",s.name.c_str(),at,
                            static_cast<unsigned long long>(s.rva+at));
                }
            }
        }
    } else Log("Module map unavailable; skipped module scan.");
    Log("Pass 4 complete. If still unreferenced, the pool is reached only from code (.text immediates) or is encoded.");
    return 0;
}
// --find-refs=0x<abs>: sweep all private committed memory for an 8-byte
// absolute pointer value. Reports each hit with the surrounding qwords so
// table-shaped hits (a Blocks array of ascending block pointers) stand out
// from lone references. Read-only diagnostic.
static int FindRefsMode(int argc,char** argv){
    std::uint64_t needle=0,winBegin=0,winEnd=~0ull;
    {const std::string value(argv[1]+12);char* end=nullptr;
     needle=std::strtoull(value.c_str(),&end,16);
     if(!end||*end!='\0'||!needle){Log("ERROR: --find-refs=0x<abs> expected");return 1;}}
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--window=")){
            const std::string value(arg.substr(9));
            char* end=nullptr;
            winBegin=std::strtoull(value.c_str(),&end,16);
            std::uint64_t size=0;
            if(end&&*end==':'){char* end2=nullptr;size=std::strtoull(end+1,&end2,16);}
            if(winBegin&&size)winEnd=winBegin+size;
            else{winBegin=0;winEnd=~0ull;}
        }
    }
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX; searching for 0x%llX",Dma::pid,
        static_cast<unsigned long long>(base),static_cast<unsigned long long>(needle));
    PVMMDLL_MAP_VAD map=nullptr;
    if(!VMMDLL_Map_GetVadU(Dma::vmm,Dma::pid,FALSE,&map)||!map){Log("ERROR: VAD map unavailable.");return 1;}
    struct FreeVad {PVMMDLL_MAP_VAD& ref;~FreeVad(){VMMDLL_MemFree(ref);}} freeMap{map};
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    std::uint64_t scanned=0,failed=0;
    int hits=0;
    double lastLog=Seconds();
    auto checkAt=[&](const std::uint8_t* d,std::uint64_t at){
        std::uint64_t v{};
        std::memcpy(&v,d,8);
        if(v!=needle)return;
        ++hits;
        Log("hit 0x%llX:",static_cast<unsigned long long>(at));
        std::array<std::uint8_t,0x48> around{};
        if(reader.ReadRaw(at>=0x20?at-0x20:at,around.data(),around.size()))
            for(int q=0;q<9;++q){
                std::uint64_t w{};
                std::memcpy(&w,around.data()+q*8,8);
                Log("  %+5d: 0x%016llX%s",q*8-0x20,static_cast<unsigned long long>(w),q==4?"   <-- hit":"");
            }
        if(hits>=24)Log("(hit cap reached)");
    };
    // Chunked MemReadEx sweep (~2 MB/s on this device): fine for windowed
    // scans; a full-heap sweep takes minutes. Honors --window when given.
    std::vector<std::uint8_t> chunk(0x100000+16);
    std::array<std::uint8_t,8> tail{};
    std::uint64_t tailEnd=0;
    bool haveTail=false;
    for(DWORD i=0;i<map->cMap&&running&&hits<24;++i){
        const auto& e=map->pMap[i];
        if(!e.MemCommit||!e.fPrivateMemory||e.fImage||e.fFile||e.fStack||e.fTeb)continue;
        if(e.vaEnd<=e.vaStart)continue;
        const auto begin=std::max(e.vaStart,winBegin),end=std::min(e.vaEnd,winEnd);
        if(begin>=end)continue;
        if(winBegin)Log("VAD 0x%llX-0x%llX prot=%u private=%d image=%d file=%d commit=%d",
            static_cast<unsigned long long>(e.vaStart),static_cast<unsigned long long>(e.vaEnd),
            unsigned(e.Protection),int(e.fPrivateMemory),int(e.fImage),int(e.fFile),int(e.MemCommit));
        for(std::uint64_t at=begin;at<end&&hits<24;at+=4096){
            // Reads stop at the first unbacked page, so sweep page-granular.
            DWORD got=0;
            VMMDLL_MemReadEx(Dma::vmm,Dma::pid,at,chunk.data(),4096,&got,0);
            if(got<8){failed+=4096;continue;}
            scanned+=got;
            if(haveTail&&at==tailEnd){
                std::array<std::uint8_t,16> joined{};
                std::memcpy(joined.data(),tail.data(),8);
                std::memcpy(joined.data()+8,chunk.data(),8);
                for(int t=1;t<8;++t)checkAt(joined.data()+t,at-8+t);
            }
            const auto limit=std::min<DWORD>(got,4096);
            for(std::size_t o=0;o+8<=limit;o+=8)checkAt(chunk.data()+o,at+o);
            std::memcpy(tail.data(),chunk.data()+limit-8,8);
            tailEnd=at+limit;haveTail=true;
            if(Seconds()-lastLog>=10){Log("  ...%.1f GB scanned, %d hit(s)",scanned/1e9,hits);lastLog=Seconds();}
        }
    }
    Log("Scanned %.2f GB (%.2f GB unreadable); %d reference(s) to 0x%llX.",
        scanned/1e9,failed/1e9,hits,static_cast<unsigned long long>(needle));
    return hits?0:1;
}
// --find-pattern=<hex>[,<hex>]... [--window=0x<addr>:0x<size>] [--delay=N]:
// sweep all committed private VADs for up to 8 byte patterns (e.g.
// 6C01436C617373 = a block entry header + "Class") to locate the comparison
// FName pool that object name ids index into. Each hit is logged
// with its VAD-relative offset so a candidate can be checked against the
// known pool layout (the display pool has "class" at block0+0x23A). Unlike
// --vad-scan there is no VAD size filter: the pool may live in small VADs.
// Byte-granular match with carry-join across page boundaries. Read-only.
static int FindPatternMode(int argc,char** argv){
    constexpr std::size_t kMaxPatterns=8,kMaxLen=32;
    std::vector<std::array<std::uint8_t,kMaxLen>> patterns;
    std::vector<std::size_t> lens;
    std::uint64_t winBegin=0,winEnd=~0ull;
    int delay=0;
    {const std::string all(argv[1]+15);
     auto nibble=[](char c)->int{
         if(c>='0'&&c<='9')return c-'0';
         if(c>='a'&&c<='f')return c-'a'+10;
         if(c>='A'&&c<='F')return c-'A'+10;
         return -1;};
     for(std::size_t at=0;;){
         const auto comma=all.find(',',at);
         const std::string value=all.substr(at,comma-at);
         if(value.empty()||value.size()%2||value.size()>kMaxLen*2||patterns.size()>=kMaxPatterns){
             Log("ERROR: --find-pattern=<hex>[,<hex>]... (even length, <= 32 bytes, <= 8 patterns) expected");return 1;}
         std::array<std::uint8_t,kMaxLen> p{};
         std::size_t n=0;
         for(std::size_t i=0;i<value.size();i+=2){
             const int hi=nibble(value[i]),lo=nibble(value[i+1]);
             if(hi<0||lo<0){Log("ERROR: --find-pattern has a non-hex character");return 1;}
             p[n++]=static_cast<std::uint8_t>((hi<<4)|lo);
         }
         patterns.push_back(p);lens.push_back(n);
         if(comma==std::string::npos)break;
         at=comma+1;
     }}
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--window=")){
            const std::string value(arg.substr(9));
            char* end=nullptr;
            winBegin=std::strtoull(value.c_str(),&end,16);
            std::uint64_t size=0;
            if(end&&*end==':'){char* end2=nullptr;size=std::strtoull(end+1,&end2,16);}
            if(winBegin&&size)winEnd=winBegin+size;
            else{winBegin=0;winEnd=~0ull;}
        } else if(arg.starts_with("--delay=")){
            delay=std::atoi(std::string(arg.substr(8)).c_str());
        }
    }
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX; searching %zu pattern(s)",Dma::pid,
        static_cast<unsigned long long>(base),patterns.size());
    if(delay>0){
        Log("Waiting %d s before snapshot (let arenas commit)...",delay);
        for(int s=0;running&&s<delay*10;++s)std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    PVMMDLL_MAP_VAD map=nullptr;
    if(!VMMDLL_Map_GetVadU(Dma::vmm,Dma::pid,FALSE,&map)||!map){Log("ERROR: VAD map unavailable.");return 1;}
    struct FreeVad {PVMMDLL_MAP_VAD& ref;~FreeVad(){VMMDLL_MemFree(ref);}} freeMap{map};
    std::uint64_t scanned=0,failed=0;
    int hits=0;
    double lastLog=Seconds();
    auto report=[&](std::uint64_t at,std::uint64_t vaStart,std::size_t which){
        ++hits;
        Log("hit 0x%llX (VAD+0x%llX, pattern #%zu):",static_cast<unsigned long long>(at),
            static_cast<unsigned long long>(at-vaStart),which);
        std::array<std::uint8_t,32> around{};
        DWORD got=0;
        VMMDLL_MemReadEx(Dma::vmm,Dma::pid,at,around.data(),DWORD(around.size()),&got,0);
        if(got){
            std::string hex,ascii;
            for(DWORD q=0;q<got;++q){
                char h[4];std::snprintf(h,sizeof h,"%02X ",around[q]);hex+=h;
                ascii+=around[q]>=0x20&&around[q]<0x7F?char(around[q]):'.';
            }
            Log("  %s| %s",hex.c_str(),ascii.c_str());
        }
        if(hits>=48)Log("(hit cap reached)");
    };
    std::size_t maxLen=0;
    for(const auto n:lens)maxLen=std::max(maxLen,n);
    std::vector<std::uint8_t> chunk(4096);
    std::array<std::uint8_t,kMaxLen> carry{};
    std::uint64_t tailEnd=0;
    bool haveTail=false;
    const std::size_t carryLen=maxLen>1?maxLen-1:0;
    for(DWORD i=0;i<map->cMap&&running&&hits<48;++i){
        const auto& e=map->pMap[i];
        // Mapped (pagefile-backed section) memory is included on purpose:
        // this game keeps large RW regions there, and the comparison FName
        // pool is unreachable through the private-heap sweeps.
        if(!e.MemCommit||e.fImage||e.fFile||e.fStack||e.fTeb)continue;
        if(e.vaEnd<=e.vaStart)continue;
        const auto begin=std::max(e.vaStart,winBegin),end=std::min(e.vaEnd,winEnd);
        if(begin>=end)continue;
        for(std::uint64_t at=begin;at<end&&hits<48;at+=4096){
            DWORD got=0;
            VMMDLL_MemReadEx(Dma::vmm,Dma::pid,at,chunk.data(),4096,&got,0);
            if(got<maxLen){failed+=4096;continue;}
            scanned+=got;
            const auto limit=std::min<DWORD>(got,4096);
            for(std::size_t o=0;o<limit;++o){
                for(std::size_t p=0;p<patterns.size();++p){
                    if(o+lens[p]>limit)continue;
                    if(std::memcmp(chunk.data()+o,patterns[p].data(),lens[p]))continue;
                    report(at+o,e.vaStart,p);
                    break;
                }
                if(hits>=48)break;
            }
            // Matches spanning the previous page into this one: carry holds the
            // last maxLen-1 bytes; a cross-boundary match must start inside carry
            // (shorter ones were already reported by the previous page's scan).
            if(carryLen&&haveTail&&at==tailEnd){
                std::array<std::uint8_t,kMaxLen*2> joined{};
                std::memcpy(joined.data(),carry.data(),carryLen);
                std::memcpy(joined.data()+carryLen,chunk.data(),std::min<DWORD>(limit,DWORD(maxLen)));
                for(std::size_t p=0;p<patterns.size();++p){
                    const std::size_t need=lens[p]-1;
                    const std::size_t s0=carryLen>need?carryLen-need:0;
                    for(std::size_t s=s0;s<carryLen;++s){
                        if(std::memcmp(joined.data()+s,patterns[p].data(),lens[p]))continue;
                        report(at-carryLen+s,e.vaStart,p);
                        break;
                    }
                    if(hits>=48)break;
                }
            }
            if(carryLen){
                std::memcpy(carry.data(),chunk.data()+limit-carryLen,carryLen);
                tailEnd=at+limit;haveTail=true;
            }
            if(Seconds()-lastLog>=10){Log("  ...%.1f GB scanned, %d hit(s)",scanned/1e9,hits);lastLog=Seconds();}
        }
    }
    Log("Scanned %.2f GB (%.2f GB unreadable); %d pattern hit(s).",scanned/1e9,failed/1e9,hits);
    return hits?0:1;
}
// --name-test --block0=0x<abs>: validate the discovered FNamePool block 0
// against live object name ids read through GUObjectArray (which is anchor-
// verified independently). Prints the block-usage histogram and decodes the
// block-0 ids straight from the block address. Read-only.
static int NameTestMode(int argc,char** argv){
    std::uint64_t block0=0;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--block0=")){
            const std::string value(arg.substr(9));
            char* end=nullptr;
            block0=std::strtoull(value.c_str(),&end,16);
        }
    }
    if(!block0){Log("ERROR: --name-test --block0=0x<abs> expected");return 1;}
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX",Dma::pid,static_cast<unsigned long long>(base));
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    Wardogs::Dump::Reflection reflection(base,reader,[&](const auto& ranges){memory.Prefetch(ranges);});
    // Detect GUObjectArray array/item layouts (the name checks inside Verify
    // may fail while GNames is unresolved; layouts are set regardless).
    reflection.Verify(MapDiagnostic::ObjectsRva);
    std::map<std::uint32_t,int> hist;
    std::vector<std::uint32_t> block0Ids;
    int objects=0;
    reflection.ForEachObject([&](std::uint64_t object,std::uint64_t,std::uint32_t){
        ++objects;
        std::uint32_t id{};
        if(!reader.Read(object+Wardogs::Dump::Refl::ObjectName,id)||!id)return;
        ++hist[id>>16];
        if((id>>16)==0&&block0Ids.size()<24)block0Ids.push_back(id);
    });
    Log("Sampled %d objects; name-id block usage:",objects);
    for(const auto& [block,count]:hist)Log("  block %4u: %d object(s)",block,count);
    Log("Decoding %zu block-0 id(s) from block at 0x%llX:",block0Ids.size(),
        static_cast<unsigned long long>(block0));
    int ok=0;
    for(auto id:block0Ids){
        const auto entry=block0+std::uint64_t(id&0xFFFF)*2;
        std::uint16_t h{};
        if(!reader.ReadRaw(entry,&h,2)){Log("  id 0x%X: entry unreadable",id);continue;}
        const int len=h>>6;const bool wide=(h&1)!=0;
        if(len<1||len>63){Log("  id 0x%X: bad header 0x%04X",id,h);continue;}
        std::string name(std::size_t(len)*(wide?2:1),'\0');
        if(!reader.ReadRaw(entry+2,name.data(),name.size())){Log("  id 0x%X: name unreadable",id);continue;}
        if(wide){std::string flat;for(std::size_t c=0;c+1<name.size();c+=2)flat.push_back(name[c]?name[c]:'?');name=flat;}
        const bool printable=std::all_of(name.begin(),name.end(),[](unsigned char c){return c>=32&&c<=126;});
        Log("  id 0x%-8X -> \"%s\"%s",id,name.c_str(),printable?"":"  (NON-PRINTABLE!)");
        if(printable)++ok;
    }
    Log("%d/%zu block-0 ids decoded to printable names.",ok,block0Ids.size());
    // Decisive check: the most common class pointer is the "Class" metaclass.
    // Its name id must decode to "Class" from block 0.
    std::unordered_map<std::uint64_t,int> klassFreq;
    reflection.ForEachObject([&](std::uint64_t,std::uint64_t klass,std::uint32_t){
        if(klassFreq.size()<100000)++klassFreq[klass];
    });
    std::vector<std::pair<std::uint64_t,int>> freq(klassFreq.begin(),klassFreq.end());
    std::sort(freq.begin(),freq.end(),[](const auto& a,const auto& b){return a.second>b.second;});
    for(std::size_t i=0;i<freq.size()&&i<5;++i){
        std::uint32_t id{};
        if(!reader.Read(freq[i].first+Wardogs::Dump::Refl::ObjectName,id))continue;
        const auto entry=block0+std::uint64_t(id&0xFFFF)*2;
        std::uint16_t h{};
        std::string name="<unreadable>";
        if(reader.ReadRaw(entry,&h,2)){
            const int len=h>>6;
            if(len>=1&&len<=63){name.resize(len);reader.ReadRaw(entry+2,name.data(),len);}
            else name="<bad header 0x"+([](std::uint16_t v){char t[8];std::snprintf(t,8,"%X",v);return std::string(t);})(h)+">";
        }
        Log("  metaclass candidate 0x%llX (x%d): name id 0x%X -> \"%s\"",
            static_cast<unsigned long long>(freq[i].first),freq[i].second,id,name.c_str());
    }
    return ok?0:1;
}
// --walk-pool --block0=0x<abs> [--index=0x<N>]...: parse an FNamePool block
// as a sequential entry chain (id = entry index), printing the first
// entries and the neighborhood of each requested index, and decode each
// index under the byte-offset model (offset = id*2) for contrast. Decides
// which id model the object name ids use. Read-only.
static int WalkPoolMode(int argc,char** argv){
    std::uint64_t block0=0;
    std::vector<std::uint32_t> indices;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--block0=")){
            const std::string value(arg.substr(9));char* end=nullptr;
            block0=std::strtoull(value.c_str(),&end,16);
        } else if(arg.starts_with("--index=")){
            const std::string value(arg.substr(8));char* end=nullptr;
            indices.push_back(static_cast<std::uint32_t>(std::strtoul(value.c_str(),&end,16)));
        }
    }
    if(!block0){Log("ERROR: --walk-pool --block0=0x<abs> [--index=0x<N>]... expected");return 1;}
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX",Dma::pid,static_cast<unsigned long long>(base));
    // Page-granular read of up to 0x20000 bytes; unreadable pages stay zero.
    constexpr std::size_t kBlock=0x20000;
    std::vector<std::uint8_t> block(kBlock,0);
    std::size_t got=0;
    for(std::uint64_t at=block0;at<block0+kBlock;at+=4096){
        DWORD n=0;
        VMMDLL_MemReadEx(Dma::vmm,Dma::pid,at,block.data()+(at-block0),4096,&n,0);
        if(n)got=static_cast<std::size_t>(at-block0)+n;
    }
    if(!got){Log("ERROR: block unreadable at 0x%llX",static_cast<unsigned long long>(block0));return 1;}
    Log("Read 0x%zX byte(s) from 0x%llX; parsing entry chain...",got,
        static_cast<unsigned long long>(block0));
    struct Entry{std::uint32_t index;std::uint32_t offset;std::string name;};
    std::vector<Entry> entries;
    std::size_t off=0;
    while(off+2<=got){
        std::uint16_t h{};std::memcpy(&h,block.data()+off,2);
        const int len=h>>6;const bool wide=(h&1)!=0;
        if(len<1||len>255)break;
        const std::size_t nameBytes=std::size_t(len)*(wide?2:1);
        if(off+2+nameBytes>got)break;
        std::string name;
        if(wide){for(std::size_t c=0;c+1<nameBytes;c+=2)name.push_back(block[off+2+c]?char(block[off+2+c]):'?');}
        else name.assign(reinterpret_cast<const char*>(block.data()+off+2),std::size_t(len));
        const bool printable=std::all_of(name.begin(),name.end(),[](unsigned char c){return c>=32&&c<=126;});
        if(!printable)break;
        entries.push_back({static_cast<std::uint32_t>(entries.size()),static_cast<std::uint32_t>(off),std::move(name)});
        off+=2+nameBytes;
        if(off&1)++off;
    }
    Log("Parsed %zu chained entries (chain stops at +0x%zX).",entries.size(),off);
    for(std::size_t i=0;i<entries.size()&&i<24;++i)
        Log("  [%3u] +0x%04X \"%s\"",entries[i].index,entries[i].offset,entries[i].name.c_str());
    for(const auto id:indices){
        Log("id 0x%X:",id);
        if(id<entries.size()){
            for(std::size_t j=id>2?id-2:0;j<entries.size()&&j<=id+2;++j)
                Log("  [%3u]%s +0x%04X \"%s\"",entries[j].index,j==id?" <--":"    ",
                    entries[j].offset,entries[j].name.c_str());
        } else Log("  index %u beyond parsed chain (%zu entries)",id,entries.size());
        const std::size_t o=std::size_t(id&0xFFFF)*2;
        if(o+2<=got){
            std::uint16_t h{};std::memcpy(&h,block.data()+o,2);
            const int len=h>>6;const bool wide=(h&1)!=0;
            if(len>=1&&len<=63&&o+2+std::size_t(len)*(wide?2:1)<=got){
                std::string name;
                if(wide){for(std::size_t c=0;c+1<std::size_t(len)*2;c+=2)name.push_back(block[o+2+c]?char(block[o+2+c]):'?');}
                else name.assign(reinterpret_cast<const char*>(block.data()+o+2),std::size_t(len));
                Log("  offset-model (+0x%04X): \"%s\"",static_cast<unsigned>(o),name.c_str());
            } else Log("  offset-model (+0x%04X): bad header 0x%04X",static_cast<unsigned>(o),h);
        }
    }
    return 0;
}
// --dump-vads: print every VAD of the game process with size and flags.
// Diagnostic for finding regions the content sweeps skip (non-private,
// image, or file-backed memory). Read-only.
static int DumpVadsMode(int argc,char** argv){
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX",Dma::pid,static_cast<unsigned long long>(base));
    PVMMDLL_MAP_VAD map=nullptr;
    if(!VMMDLL_Map_GetVadU(Dma::vmm,Dma::pid,FALSE,&map)||!map){Log("ERROR: VAD map unavailable.");return 1;}
    struct FreeVad {PVMMDLL_MAP_VAD& ref;~FreeVad(){VMMDLL_MemFree(ref);}} freeMap{map};
    std::uint64_t minSize=0x10000;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--min=")){
            const std::string value(arg.substr(6));char* end=nullptr;
            minSize=std::strtoull(value.c_str(),&end,16);
        }
    }
    Log("VAD map: %u entries (showing size >= 0x%llX):",map->cMap,
        static_cast<unsigned long long>(minSize));
    for(DWORD i=0;i<map->cMap;++i){
        const auto& e=map->pMap[i];
        if(e.vaEnd<=e.vaStart)continue;
        const auto size=e.vaEnd-e.vaStart;
        if(size<minSize)continue;
        char tags[64]{};
        std::snprintf(tags,sizeof tags,"%s%s%s%s%s%s",
            e.fPrivateMemory?"private ":"",e.fImage?"image ":"",e.fFile?"file ":"",
            e.fPageFile?"pagefile ":"",e.fStack?"stack ":"",e.fTeb?"teb ":"");
        Log("0x%llX-0x%llX %9llX prot=%-4u commit=%d %s",
            static_cast<unsigned long long>(e.vaStart),static_cast<unsigned long long>(e.vaEnd),
            static_cast<unsigned long long>(size),unsigned(e.Protection),int(e.MemCommit),tags);
    }
    return 0;
}
// --find-comppool: hunt the comparison FNamePool under the fixed-record
// model (entries = small structs like {hash, displayId}, id = record index,
// no strings). Every .data qword pointing outside the image is treated as a
// candidate block-0 base; a candidate validates when record #0x11D (the
// "Class" metaclass id) contains the known display id 0x180 at the same
// field offset where three other known-class records hold small values.
// Read-only.
static int FindCompPoolMode(int argc,char** argv){
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX",Dma::pid,static_cast<unsigned long long>(base));
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    const auto sections=Wardogs::Anchors::PeSections(reader,base);
    std::uint64_t imageEnd=0;
    for(const auto& s:sections) imageEnd=std::max(imageEnd,s.rva+s.size);
    auto heapTarget=[&](std::uint64_t v){
        return Wardogs::Pointer(v)&&(v&0x7)==0&&(v<base||v>=base+imageEnd);
    };
    // Known comparison ids (from live objects) and the expected display id
    // for the "Class" metaclass.
    const std::array<std::uint32_t,4> ids={0x11D,0x120,0x123,0x18E};
    constexpr std::uint32_t kClassDisplay=0x180;
    int candidates=0,hits=0;
    for(const auto& section:sections){
        if(section.name!=".data")continue;
        std::vector<std::uint8_t> buffer;
        if(!Wardogs::Anchors::ReadSectionBuffered(reader,base,section,buffer))continue;
        for(std::size_t at=0;at+8<=buffer.size()&&hits<16;at+=8){
            std::uint64_t p{};
            std::memcpy(&p,buffer.data()+at,8);
            if(!heapTarget(p))continue;
            ++candidates;
            for(const std::uint64_t recSize:{8ULL,16ULL}){
                std::array<std::array<std::uint8_t,16>,4> records{};
                bool ok=true;
                for(std::size_t r=0;r<ids.size();++r)
                    if(!reader.ReadRaw(p+ids[r]*recSize,records[r].data(),recSize)){ok=false;break;}
                if(!ok)continue;
                for(std::size_t field=0;field+4<=recSize;field+=4){
                    std::uint32_t v[4];
                    bool plausible=true;
                    for(std::size_t r=0;r<4;++r){
                        std::memcpy(&v[r],records[r].data()+field,4);
                        if(v[r]<1||v[r]>0x8000)plausible=false;
                    }
                    if(!plausible||v[0]!=kClassDisplay)continue;
                    ++hits;
                    Log("HIT: block0 candidate 0x%llX record-size %zu field +0x%zX (slot .data+0x%zX):",
                        static_cast<unsigned long long>(p),recSize,field,at);
                    Log("  records: #0x11D=0x%X #0x120=0x%X #0x123=0x%X #0x18E=0x%X",
                        v[0],v[1],v[2],v[3]);
                    std::array<std::uint8_t,64> rec0{};
                    if(reader.ReadRaw(p,rec0.data(),rec0.size())){
                        std::string hex;
                        for(int q=0;q<64;++q){char h[4];std::snprintf(h,sizeof h,"%02X ",rec0[q]);hex+=h;}
                        Log("  records #0..: %s",hex.c_str());
                    }
                    if(hits>=16)break;
                }
                if(hits>=16)break;
            }
        }
    }
    Log("Checked %d outside-image .data pointer(s); %d comparison-pool candidate(s).",candidates,hits);
    return hits?0:1;
}
// --find-nameblocks: structural hunt for FNamePool blocks. Every private
// committed 64/128 KB VAD is read and parsed as an FName entry chain; blocks
// with a long valid chain are reported, along with the entries at the exact
// offsets where live object name ids must land (offset = id*2). A block
// where those offsets are all entry boundaries with sensible names is the
// pool's block 0. Read-only.
static int FindNameBlocksMode(int argc,char** argv){
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX",Dma::pid,static_cast<unsigned long long>(base));
    PVMMDLL_MAP_VAD map=nullptr;
    if(!VMMDLL_Map_GetVadU(Dma::vmm,Dma::pid,FALSE,&map)||!map){Log("ERROR: VAD map unavailable.");return 1;}
    struct FreeVad {PVMMDLL_MAP_VAD& ref;~FreeVad(){VMMDLL_MemFree(ref);}} freeMap{map};
    // Offsets (id*2) where known live object name ids must land in block 0:
    // 0x11D/0x120/0x123/0x18E are the most common class objects; 0xB98A
    // forces a long chain (offset 0x17314).
    const std::array<std::uint32_t,5> probes={0x23A,0x240,0x246,0x31C,0x17314};
    struct Candidate{std::uint64_t address;std::size_t entries;std::size_t end;std::string first;std::vector<std::string> probeNames;};
    std::vector<Candidate> found;
    int scanned=0,unreadable=0;
    std::vector<std::uint8_t> block(0x20000);
    for(DWORD i=0;i<map->cMap&&running;++i){
        const auto& e=map->pMap[i];
        if(!e.MemCommit||!e.fPrivateMemory||e.fImage||e.fFile||e.fStack||e.fTeb)continue;
        if(e.vaEnd<=e.vaStart)continue;
        const auto size=e.vaEnd-e.vaStart;
        if(size<0x10000||size>0x20000)continue;
        ++scanned;
        std::memset(block.data(),0,block.size());
        std::size_t got=0;
        bool any=false;
        for(std::uint64_t at=e.vaStart;at<e.vaStart+size&&at<e.vaStart+0x20000;at+=4096){
            DWORD n=0;
            VMMDLL_MemReadEx(Dma::vmm,Dma::pid,at,block.data()+(at-e.vaStart),4096,&n,0);
            if(n){any=true;got=static_cast<std::size_t>(at-e.vaStart)+n;}
        }
        if(!any){++unreadable;continue;}
        std::size_t off=0,entries=0;
        std::string first;
        std::vector<std::pair<std::uint32_t,std::string>> byOffset;
        while(off+2<=got){
            std::uint16_t h{};std::memcpy(&h,block.data()+off,2);
            const int len=h>>6;const bool wide=(h&1)!=0;
            if(len<1||len>255)break;
            const std::size_t nameBytes=std::size_t(len)*(wide?2:1);
            if(off+2+nameBytes>got)break;
            std::string name;
            if(wide){for(std::size_t c=0;c+1<nameBytes;c+=2)name.push_back(block[off+2+c]?char(block[off+2+c]):'?');}
            else name.assign(reinterpret_cast<const char*>(block.data()+off+2),std::size_t(len));
            const bool printable=std::all_of(name.begin(),name.end(),[](unsigned char c){return c>=32&&c<=126;});
            if(!printable)break;
            if(!entries)first=name;
            byOffset.emplace_back(static_cast<std::uint32_t>(off),std::move(name));
            ++entries;
            off+=2+nameBytes;
            if(off&1)++off;
        }
        if(entries<64)continue;
        Candidate c{e.vaStart,entries,off,first,{}};
        for(const auto po:probes){
            std::string hit="-";
            for(const auto& [bo,bn]:byOffset)if(bo==po){hit=bn;break;}
            c.probeNames.push_back(std::move(hit));
        }
        found.push_back(std::move(c));
    }
    Log("Scanned %d pool-sized VAD(s) (%d unreadable); %zu candidate block(s) with long entry chains:",
        scanned,unreadable,found.size());
    std::sort(found.begin(),found.end(),[](const Candidate& a,const Candidate& b){return a.entries>b.entries;});
    for(std::size_t i=0;i<found.size()&&i<32;++i){
        const auto& c=found[i];
        Log("  0x%llX: %zu entries, chain end +0x%zX, first=\"%s\"",
            static_cast<unsigned long long>(c.address),c.entries,c.end,c.first.c_str());
        Log("    probes +0x23A=\"%s\" +0x240=\"%s\" +0x246=\"%s\" +0x31C=\"%s\" +0x17314=\"%s\"",
            c.probeNames[0].c_str(),c.probeNames[1].c_str(),c.probeNames[2].c_str(),
            c.probeNames[3].c_str(),c.probeNames[4].c_str());
    }
    return found.empty()?1:0;
}
// --find-teams: name-independent hunt for the team discriminator. The old
// faction chain (PlayerState+0x5A0 -> FactionComponent -> Faction -> Data ->
// GenericTeamId/FactionTag) went null after the season update, so this walks
// pointer chains (depth <= 3) out of every PlayerState and scans the reached
// objects for u32/byte fields that split the lobby into a few balanced
// groups — a faction tag id or team byte shows up as exactly two values
// shared by ~half the lobby each. Prints ranked candidates with the local
// player's value, then a name table for the top candidate so teammates can
// be confirmed by name. Read-only.
static int FindTeamsMode(int argc,char** argv){
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX",Dma::pid,static_cast<unsigned long long>(base));
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    namespace O=Wardogs::Offsets;
    const auto world=reader.Ptr(base+O::GWorld);
    const auto gameState=world?reader.Ptr(world+O::WorldGameState):0;
    Wardogs::Array roster{};
    if(!gameState||!reader.Read(gameState+O::GameStatePlayerArray,roster)||
       !Wardogs::Pointer(roster.data)||roster.count<10||roster.count>2048){
        Log("ERROR: player array unreadable (enter a match).");return 1;}
    std::vector<std::uint64_t> states(roster.count);
    if(!reader.ReadRaw(roster.data,states.data(),states.size()*8)){Log("ERROR: roster unreadable.");return 1;}
    const auto instance=reader.Ptr(world+O::GameInstance);
    std::uint64_t controller=0;
    if(instance)
        for(auto local:reader.Pointers(instance+O::LocalPlayers,16))
            if((controller=reader.Ptr(local+O::LocalPlayerController))) break;
    std::uint64_t pawn=0;
    for(auto off:{O::ControllerPawnCurrent,O::ControllerPawn,O::ControllerPawnAlt})
        if(controller&&(pawn=reader.Ptr(controller+off))) break;
    std::uint64_t localState=pawn?reader.Ptr(pawn+O::PawnPlayerState):0;
    if(!localState&&controller)localState=reader.Ptr(controller+O::ControllerPlayerState);
    int localIndex=-1;
    for(int i=0;i<roster.count;++i)if(states[i]==localState)localIndex=i;
    Log("%d player state(s); local is #%d",roster.count,localIndex);

    constexpr std::size_t kSpanDeep=0x400;  // chained objects (faction data reaches +0x2D0+)
    constexpr std::size_t kSpanState=0x800; // PlayerState itself (old component was at +0x5A0)
    struct Candidate {
        std::string path;std::size_t offset;bool isByte;
        std::vector<std::pair<std::uint32_t,int>> values; // value, count
        std::uint32_t localValue{};int balance{},covered{};
    };
    std::vector<Candidate> candidates;
    int expansions=0;
    // Scan one object set (same field offset across players), then expand
    // pointer fields into the next level.
    std::function<void(const std::string&,const std::vector<std::uint64_t>&,int,std::size_t)> scan=
    [&](const std::string& path,const std::vector<std::uint64_t>& objs,int depth,std::size_t span){
        if(expansions>6000||!running)return;
        ++expansions;
        const int kMinPlayers=std::max(10,int(objs.size())*9/10); // field must cover ~the whole lobby
        std::vector<std::vector<std::uint8_t>> data(objs.size(),std::vector<std::uint8_t>(span));
        std::vector<bool> ok(objs.size());
        int okCount=0;
        for(std::size_t i=0;i<objs.size();++i){
            ok[i]=objs[i]&&reader.ReadRaw(objs[i],data[i].data(),span);
            if(ok[i])++okCount;
        }
        if(okCount<kMinPlayers)return;
        auto consider=[&](std::size_t off,bool isByte,std::uint32_t (*get)(const std::uint8_t*)){
            std::unordered_map<std::uint32_t,int> freq;
            for(std::size_t i=0;i<objs.size();++i){
                if(!ok[i])continue;
                const auto v=get(data[i].data()+off);
                ++freq[v];
            }
            std::vector<std::pair<std::uint32_t,int>> big;
            int covered=0;
            for(const auto& [v,n]:freq)if(n>=5){big.push_back({v,n});covered+=n;}
            if(big.size()<2||big.size()>6||covered<kMinPlayers)return;
            // Value-shape filter: a team byte/enum is tiny; a faction tag is a
            // registered-name id (>= 0x10000). Anything in between is pointer
            // debris from scanned object memory.
            for(const auto& [v,n]:big)if(v>16&&v<0x10000)return;
            std::sort(big.begin(),big.end(),[](const auto& a,const auto& b){return a.second>b.second;});
            // The local player must resolve and belong to a big group.
            if(localIndex<0||!ok[localIndex])return;
            const auto local=get(data[localIndex].data()+off);
            bool localIn=false;
            for(const auto& [v,n]:big)if(v==local)localIn=true;
            if(!localIn)return;
            Candidate c{path,off,isByte,big,local,0,covered};
            c.balance=big.back().second; // smallest big group
            candidates.push_back(std::move(c));
        };
        for(std::size_t off=0;off+4<=span;off+=4)
            consider(off,false,[](const std::uint8_t* p){std::uint32_t v;std::memcpy(&v,p,4);return v;});
        for(std::size_t off=0;off<span;++off)
            consider(off,true,[](const std::uint8_t* p){return std::uint32_t(*p);});
        if(depth>=3)return;
        // Expand pointer fields valid for nearly the whole lobby.
        for(std::size_t off=0;off+8<=span;off+=8){
            std::vector<std::uint64_t> next(objs.size());
            int valid=0;
            for(std::size_t i=0;i<objs.size();++i){
                if(!ok[i])continue;
                std::uint64_t v{};std::memcpy(&v,data[i].data()+off,8);
                if(Wardogs::Pointer(v)){next[i]=v;++valid;}
            }
            if(valid<kMinPlayers)continue;
            char step[32];std::snprintf(step,sizeof step,"->+0x%zX",off);
            scan(path+step,next,depth+1,kSpanDeep);
            if(expansions>6000)return;
        }
    };
    scan("state",states,0,kSpanState);
    Log("Scanned %d object set(s); %zu candidate discriminator field(s).",expansions,candidates.size());
    // Rank: most balanced split first (smallest group closest to covered/groups),
    // then fewest groups. Team fields split the lobby into roughly equal teams;
    // skewed flag fields rank low. Drop near-duplicates (adjacent bytes of the
    // same word at the same path).
    auto score=[](const Candidate& c){
        return double(c.balance)*double(c.values.size())/double(std::max(1,c.covered));
    };
    std::sort(candidates.begin(),candidates.end(),[&](const Candidate& a,const Candidate& b){
        const double sa=score(a),sb=score(b);
        if(std::abs(sa-sb)>0.01)return sa>sb;
        if(a.values.size()!=b.values.size())return a.values.size()<b.values.size();
        return a.covered>b.covered;
    });
    std::vector<Candidate> deduped;
    for(const auto& c:candidates){
        bool dup=false;
        for(const auto& kept:deduped)
            if(kept.path==c.path&&std::abs(std::int64_t(kept.offset)-std::int64_t(c.offset))<=3){dup=true;break;}
        if(!dup)deduped.push_back(c);
    }
    candidates=std::move(deduped);
    const std::size_t shown=std::min<std::size_t>(candidates.size(),15);
    for(std::size_t i=0;i<shown;++i){
        const auto& c=candidates[i];
        std::string dist;
        for(const auto& [v,n]:c.values){
            if(!dist.empty())dist+=", ";
            char one[48];
            if(c.isByte)std::snprintf(one,sizeof one,"%u x%d",v,n);
            else std::snprintf(one,sizeof one,"0x%X x%d",v,n);
            dist+=one;
        }
        Log("%2zu. %s+0x%zX (%s): %s | covers %d, local=0x%X",
            i+1,c.path.c_str(),c.offset,c.isByte?"byte":"u32",dist.c_str(),c.covered,c.localValue);
    }
    // Multi-team matches need 3+ groups: list the best of those separately.
    std::vector<std::size_t> multi;
    for(std::size_t i=0;i<candidates.size();++i)
        if(candidates[i].values.size()>=3&&multi.size()<8)multi.push_back(i);
    for(std::size_t i:multi){
        const auto& c=candidates[i];
        std::string dist;
        for(const auto& [v,n]:c.values){
            if(!dist.empty())dist+=", ";
            char one[48];
            if(c.isByte)std::snprintf(one,sizeof one,"%u x%d",v,n);
            else std::snprintf(one,sizeof one,"0x%X x%d",v,n);
            dist+=one;
        }
        Log("  3+group: %s+0x%zX (%s): %s | covers %d, local=0x%X",
            c.path.c_str(),c.offset,c.isByte?"byte":"u32",dist.c_str(),c.covered,c.localValue);
    }
    // Name tables for the best overall and best multi-group candidates.
    std::vector<std::size_t> tables;
    if(!candidates.empty())tables.push_back(0);
    if(!multi.empty())tables.push_back(multi.front());
    for(std::size_t t:tables){
        const auto& best=candidates[t];
        Log("Name table for candidate %zu (%s+0x%zX):",t+1,best.path.c_str(),best.offset);
        (void)t;
        // Re-walk the path per player to read the field.
        for(int i=0;i<roster.count;++i){
            std::uint64_t obj=states[i];
            // Replay path segments "->+0xNN".
            for(std::size_t at=0;(at=best.path.find("->+0x",at))!=std::string::npos;){
                char* end=nullptr;
                const auto off=std::strtoull(best.path.c_str()+at+5,&end,16);
                obj=obj?reader.Ptr(obj+off):0;
                at=end?std::size_t(end-best.path.c_str()):best.path.size();
            }
            std::uint32_t v=0;
            if(obj){
                if(best.isByte){std::uint8_t b; if(reader.Read(obj+best.offset,b))v=b;}
                else reader.Read(obj+best.offset,v);
            }
            auto name=reader.PlayerName(states[i]);
            Log("%s %3d: %-24s 0x%X",i==localIndex?"*":" ",i,name.c_str(),v);
        }
    }
    return 0;
}
// --watch-health: sample the local pawn's vitality component (and the inline
// vitality state) once per second and log every float field that changes.
// Take damage or heal during the window: the field that tracks the in-game
// HP number is the current-health offset the SDK never exposed. Read-only.
static int WatchHealthMode(int argc,char** argv){
    int seconds=90;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--seconds="))seconds=std::atoi(std::string(arg.substr(10)).c_str());
    }
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX",Dma::pid,static_cast<unsigned long long>(base));
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    namespace O=Wardogs::Offsets;
    constexpr std::size_t kComp=0x220,kInline=0x60;
    std::array<std::uint8_t,kComp> comp{},compPrev{};
    std::array<std::uint8_t,kInline> inl{},inlPrev{};
    bool havePrev=false;
    std::uint64_t watchedComp=0;
    Log("Watching vitality floats for %d s; take damage or heal now (and note your in-game HP numbers).",seconds);
    const auto deadline=Clock::now()+std::chrono::seconds(seconds);
    while(running&&Clock::now()<deadline){
        memory.Clear();
        const auto world=reader.Ptr(base+O::GWorld);
        const auto instance=world?reader.Ptr(world+O::GameInstance):0;
        std::uint64_t controller=0;
        if(instance)
            for(auto local:reader.Pointers(instance+O::LocalPlayers,16))
                if((controller=reader.Ptr(local+O::LocalPlayerController))) break;
        std::uint64_t pawn=0;
        for(auto off:{O::ControllerPawnCurrent,O::ControllerPawn,O::ControllerPawnAlt})
            if(controller&&(pawn=reader.Ptr(controller+off))) break;
        const auto vitality=pawn?reader.Ptr(pawn+O::VitalityComponent):0;
        if(!pawn||!vitality){std::this_thread::sleep_for(std::chrono::milliseconds(500));continue;}
        if(vitality!=watchedComp){
            watchedComp=vitality;havePrev=false;
            Log("pawn 0x%llX vitality component 0x%llX",static_cast<unsigned long long>(pawn),
                static_cast<unsigned long long>(vitality));
        }
        bool okComp=reader.ReadRaw(vitality,comp.data(),comp.size());
        bool okInl=reader.ReadRaw(pawn+O::PawnVitalityState,inl.data(),inl.size());
        if(okComp&&havePrev){
            for(std::size_t off=0;off+4<=kComp;off+=4){
                float before,after;
                std::memcpy(&before,compPrev.data()+off,4);
                std::memcpy(&after,comp.data()+off,4);
                if(!std::isfinite(before)||!std::isfinite(after))continue;
                if(std::abs(after-before)>=0.49f&&std::abs(before)<1e6&&std::abs(after)<1e6)
                    Log("  comp +0x%03zX: %.1f -> %.1f%s",off,before,after,
                        off==O::VitalityMax?"  (claimed MaxHealth)":"");
            }
        }
        if(okInl&&havePrev)
            for(std::size_t off=0;off+4<=kInline;off+=4){
                float before,after;
                std::memcpy(&before,inlPrev.data()+off,4);
                std::memcpy(&after,inl.data()+off,4);
                if(!std::isfinite(before)||!std::isfinite(after))continue;
                if(std::abs(after-before)>=0.49f&&std::abs(before)<1e6&&std::abs(after)<1e6)
                    Log("  pawn+vitalityState +0x%03zX: %.1f -> %.1f",off,before,after);
            }
        if(okComp){compPrev=comp;}
        if(okInl){inlPrev=inl;}
        havePrev=okComp;
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    }
    Log("Watch window over.");
    return 0;
}
// --dump-factions: dump every roster player's raw faction/squad fields
// (pointers, team byte, tag ids, squad id) plus the local player's row.
// Diagnoses team classification without needing the name pool: fields that
// drifted with a game update show up as uniform garbage, while the field
// that still discriminates teams is visible in the distribution.
// Read-only.
static int DumpFactionsMode(int argc,char** argv){
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX",Dma::pid,static_cast<unsigned long long>(base));
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    namespace O=Wardogs::Offsets;
    const auto world=reader.Ptr(base+O::GWorld);
    const auto gameState=world?reader.Ptr(world+O::WorldGameState):0;
    Wardogs::Array roster{};
    if(!gameState||!reader.Read(gameState+O::GameStatePlayerArray,roster)||
       !Wardogs::Pointer(roster.data)||roster.count<1||roster.count>2048){
        Log("ERROR: player array unreadable (enter a match).");return 1;}
    std::vector<std::uint64_t> states(roster.count);
    if(!reader.ReadRaw(roster.data,states.data(),states.size()*8)){Log("ERROR: roster unreadable.");return 1;}
    // Local player state, via the possession chain.
    const auto instance=reader.Ptr(world+O::GameInstance);
    std::uint64_t controller=0;
    if(instance)
        for(auto local:reader.Pointers(instance+O::LocalPlayers,16))
            if((controller=reader.Ptr(local+O::LocalPlayerController))) break;
    std::uint64_t pawn=0;
    for(auto off:{O::ControllerPawnCurrent,O::ControllerPawn,O::ControllerPawnAlt})
        if(controller&&(pawn=reader.Ptr(controller+off))) break;
    std::uint64_t localState=pawn?reader.Ptr(pawn+O::PawnPlayerState):0;
    if(!localState&&controller)localState=reader.Ptr(controller+O::ControllerPlayerState);
    Log("%d player state(s); local state 0x%llX",roster.count,static_cast<unsigned long long>(localState));
    Log(" idx | comp     comp5F0   faction   data2D0  | team tag      tagComp   tagAlt   | squadComp squadId");
    for(int i=0;i<roster.count;++i){
        const auto state=states[i];
        if(!Wardogs::Pointer(state))continue;
        const auto comp=reader.Ptr(state+O::PlayerStateFactionComponent);
        // Reflection reconciliation (2026-11-19): --dump-offsets puts
        // WDPlayerStateSession::FactionComponent at 0x5F0 and WDFaction::
        // FactionData at 0x2D0; live work uses state+0x240 with the tag held
        // directly on the faction object. Print both candidates side by side.
        const auto compAlt=reader.Ptr(state+0x5F0);
        const auto faction=comp?reader.Ptr(comp+O::FactionComponentFaction):0;
        const auto data=faction?reader.Ptr(faction+0x2D0):0;
        std::uint8_t team=0xFF;
        if(data)reader.Read(data+O::GenericTeamId,team);
        std::uint32_t tagData{},tagComp{},tagAlt{};
        if(data)reader.Read(data+O::FactionTag,tagData);
        if(comp){reader.Read(comp+O::FactionComponentTag,tagComp);reader.Read(comp+O::FactionComponentTagAlt,tagAlt);}
        const auto squadComp=reader.Ptr(state+O::PlayerStateSquad);
        std::array<std::uint32_t,4> squad{};
        if(squadComp)reader.Read(squadComp+O::SquadId,squad);
        Log("%s%3d | %08llX %08llX %08llX %08llX | %3u %08X %08X %08X | %08llX %08X.%08X.%08X.%08X",
            state==localState?"*":" ",i,
            static_cast<unsigned long long>(comp)&0xFFFFFFFF,static_cast<unsigned long long>(compAlt)&0xFFFFFFFF,
            static_cast<unsigned long long>(faction)&0xFFFFFFFF,static_cast<unsigned long long>(data)&0xFFFFFFFF,
            unsigned(team),tagData,tagComp,tagAlt,
            static_cast<unsigned long long>(squadComp)&0xFFFFFFFF,squad[0],squad[1],squad[2],squad[3]);
    }
    return 0;
}
// --dump-bones: dump the local pawn's skeleton reference table (bone index,
// parent, FName id, world position). With the name pool unreachable, bone
// name ids must be labeled from topology + position and checked for
// stability across game launches. Read-only.
static int DumpBonesMode(int argc,char** argv){
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX",Dma::pid,static_cast<unsigned long long>(base));
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    const auto world=reader.Ptr(base+Wardogs::Offsets::GWorld);
    const auto instance=world?reader.Ptr(world+Wardogs::Offsets::GameInstance):0;
    std::uint64_t controller=0;
    if(instance)
        for(auto local:reader.Pointers(instance+Wardogs::Offsets::LocalPlayers,16))
            if((controller=reader.Ptr(local+Wardogs::Offsets::LocalPlayerController))) break;
    std::uint64_t pawn=0;
    for(auto off:{Wardogs::Offsets::ControllerPawnCurrent,Wardogs::Offsets::ControllerPawn,Wardogs::Offsets::ControllerPawnAlt})
        if(controller&&(pawn=reader.Ptr(controller+off))) break;
    const auto mesh=pawn?reader.Ptr(pawn+Wardogs::Offsets::MoverMesh):0;
    if(!mesh){Log("ERROR: local pawn/mesh not found (enter a match).");return 1;}
    Log("world 0x%llX controller 0x%llX pawn 0x%llX mesh 0x%llX",
        static_cast<unsigned long long>(world),static_cast<unsigned long long>(controller),
        static_cast<unsigned long long>(pawn),static_cast<unsigned long long>(mesh));
    auto asset=reader.Ptr(mesh+Wardogs::Offsets::SkinnedAsset);
    if(!asset)asset=reader.Ptr(mesh+0x5A8);
    Wardogs::Array a{};
    if(!asset||!reader.Read(asset+Wardogs::Offsets::RawRefBoneInfo,a)||!Wardogs::Pointer(a.data)||a.count<16||a.count>1024){
        Log("ERROR: RefBoneInfo unreadable (asset 0x%llX).",static_cast<unsigned long long>(asset));return 1;}
    struct Info {std::uint32_t name,number;std::int32_t parent;};
    static_assert(sizeof(Info)==12);
    std::vector<Info> infos(a.count);
    if(!reader.ReadRaw(a.data,infos.data(),infos.size()*sizeof(Info))){Log("ERROR: bone table unreadable.");return 1;}
    Wardogs::Transform component{};bool haveComponent=false;
    for(auto off:{0x1D0ULL,0x1E0ULL,0x210ULL})
        if(reader.Read(mesh+off,component)&&component.Valid()){haveComponent=true;break;}
    Wardogs::Array poses{};bool havePoses=false;std::uint64_t poseOffset=0;
    for(auto off:{0xA18ULL,0x630ULL,0x620ULL,0xA08ULL}){
        Wardogs::Array t{};
        if(reader.Read(mesh+off,t)&&Wardogs::Pointer(t.data)&&t.count>0&&t.count<=1024&&t.capacity>=t.count){
            Log("candidate pose array at 0x%llX: count %d capacity %d%s",static_cast<unsigned long long>(off),t.count,t.capacity,
                t.count==a.count?" (matches ref skeleton)":t.count>=149?" (would pass the live >=149 gate!)":"");
            if(!havePoses&&t.count>=a.count){poses=t;havePoses=true;poseOffset=off;}
        }
    }
    // FReferenceSkeleton keeps RefBonePose (local-space reference transforms)
    // immediately after RefBoneInfo. Accumulate through parents for component-
    // space reference positions — this is the ground truth for geometric bone
    // classification while the name pool is unreachable.
    std::vector<Wardogs::Vector> refComponent(a.count);bool haveRef=false;
    Wardogs::Array refPose{};
    if(reader.Read(asset+Wardogs::Offsets::RawRefBoneInfo+0x10,refPose)&&Wardogs::Pointer(refPose.data)
        &&refPose.count==a.count&&refPose.capacity>=refPose.count){
        std::vector<Wardogs::Transform> local(refPose.count);
        if(reader.ReadRaw(refPose.data,local.data(),local.size()*sizeof(Wardogs::Transform))){
            haveRef=true;
            for(int i=0;i<a.count;++i){
                Wardogs::Vector p=local[i].translation;
                // Torn live reads can carry a corrupt parent index; bound the
                // walk the same way Reader::Map validates the table.
                for(int parent=infos[i].parent;parent>=0&&parent<i;parent=infos[parent].parent)
                    p=local[parent].Apply(p);
                refComponent[i]=p;
            }
        }
    }
    // Annotate the slots the live fallback table selects.
    std::array<int,256> slotOf{};slotOf.fill(-1);
    for(int slot=0;slot<22;++slot)
        if(Wardogs::FallbackBones[slot]>=0&&Wardogs::FallbackBones[slot]<256)slotOf[Wardogs::FallbackBones[slot]]=slot;
    static const char* slotNames[22]={"head","neck","chest","spine3","spine1","pelvis",
        "thigh_l","calf_l","foot_l","ball_l","clav_l","uarm_l","larm_l","hand_l",
        "thigh_r","calf_r","foot_r","ball_r","clav_r","uarm_r","larm_r","hand_r"};
    Log("%d bone(s); component transform %s; pose array %s; ref pose %s",a.count,
        haveComponent?"ok":"MISSING",havePoses?"ok":"MISSING",haveRef?"ok":"MISSING");
    if(havePoses)Log("live pose offset 0x%llX (%d transforms)",static_cast<unsigned long long>(poseOffset),poses.count);
    Log("legend: [idx] parent p id 0xXXXXXX ref(x y z) live(x y z) <- slot name");
    for(int i=0;i<a.count;++i){
        std::string pos="-";
        if(haveComponent&&havePoses){
            Wardogs::Transform t{};
            if(reader.Read(poses.data+std::uint64_t(i)*sizeof(Wardogs::Transform),t)&&t.Valid()){
                const auto p=component.Apply(t.translation);
                if(p.Valid()){char b[96];std::snprintf(b,sizeof b,"%.0f %.0f %.0f",p.x,p.y,p.z);pos=b;}
            }
        }
        std::string ref="-";
        if(haveRef&&refComponent[i].Valid(1e6)){char b[96];std::snprintf(b,sizeof b,"%.0f %.0f %.0f",refComponent[i].x,refComponent[i].y,refComponent[i].z);ref=b;}
        Log("[%3d] parent %4d id 0x%06X ref(%s) live(%s)%s%s",i,infos[i].parent,infos[i].name,
            ref.c_str(),pos.c_str(),slotOf[i]>=0?" <- ":"",slotOf[i]>=0?slotNames[slotOf[i]]:"");
    }
    return 0;
}
// --dump-skeletons: roster-wide skeleton survey. Groups every player by their
// mesh's skeleton asset and, for each unique asset, validates the fixed
// FallbackBones table against the asset's reference pose (spine z-order,
// limb symmetry, extremity heights). Answers "do skeleton variants exist,
// and does the fixed table fit them" without the name pool.
static int DumpSkeletonsMode(int argc,char** argv){
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX",Dma::pid,static_cast<unsigned long long>(base));
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    const auto world=reader.Ptr(base+Wardogs::Offsets::GWorld);
    const auto gameState=world?reader.Ptr(world+Wardogs::Offsets::WorldGameState):0;
    if(!gameState){Log("ERROR: no GameState (enter a match).");return 1;}
    const auto states=reader.Pointers(gameState+Wardogs::Offsets::GameStatePlayerArray,256);
    Log("%zu player state(s)",states.size());
    std::map<std::uint64_t,int> assets;
    for(auto state:states){
        if(!Wardogs::Pointer(state))continue;
        const auto pawn=reader.Ptr(state+Wardogs::Offsets::PlayerStatePawn);
        const auto mesh=pawn?reader.Ptr(pawn+Wardogs::Offsets::MoverMesh):0;
        auto asset=mesh?reader.Ptr(mesh+Wardogs::Offsets::SkinnedAsset):0;
        if(!asset&&mesh)asset=reader.Ptr(mesh+0x5A8);
        if(asset)assets[asset]++;
    }
    Log("%zu unique skeleton asset(s)",assets.size());
    static const char* slotNames[22]={"head","neck","chest","spine3","spine1","pelvis",
        "thigh_l","calf_l","foot_l","ball_l","clav_l","uarm_l","larm_l","hand_l",
        "thigh_r","calf_r","foot_r","ball_r","clav_r","uarm_r","larm_r","hand_r"};
    struct Info {std::uint32_t name,number;std::int32_t parent;};
    static_assert(sizeof(Info)==12);
    for(const auto& [asset,users]:assets){
        Wardogs::Array a{};
        if(!reader.Read(asset+Wardogs::Offsets::RawRefBoneInfo,a)||!Wardogs::Pointer(a.data)||a.count<16||a.count>1024||a.capacity<a.count){
            Log("asset 0x%llX (%d users): RefBoneInfo unreadable",static_cast<unsigned long long>(asset),users);continue;}
        std::vector<Info> infos(a.count);
        if(!reader.ReadRaw(a.data,infos.data(),infos.size()*sizeof(Info))){
            Log("asset 0x%llX (%d users): bone table unreadable",static_cast<unsigned long long>(asset),users);continue;}
        Wardogs::Array rp{};std::vector<Wardogs::Vector> ref(a.count);bool haveRef=false;
        if(reader.Read(asset+Wardogs::Offsets::RawRefBoneInfo+0x10,rp)&&Wardogs::Pointer(rp.data)&&rp.count==a.count&&rp.capacity>=rp.count){
            std::vector<Wardogs::Transform> local(rp.count);
            if(reader.ReadRaw(rp.data,local.data(),local.size()*sizeof(Wardogs::Transform))){
                haveRef=true;
                for(int i=0;i<a.count;++i){
                    Wardogs::Vector p=local[i].translation;
                    for(int parent=infos[i].parent;parent>=0&&parent<i;parent=infos[parent].parent)
                        p=local[parent].Apply(p);
                    ref[i]=p;
                }
            }
        }
        Log("asset 0x%llX: %d user(s), %d bones, ref pose %s",static_cast<unsigned long long>(asset),users,a.count,haveRef?"ok":"MISSING");
        if(!haveRef)continue;
        // --dump-skeletons=full: emit the complete bone table for the first
        // asset of each distinct bone count — classifier development fixtures.
        static std::set<int> dumped;
        const bool full=argc>2&&std::string_view(argv[2])=="full";
        if(full&&dumped.insert(a.count).second){
            Log("  full table (%d bones):",a.count);
            for(int i=0;i<a.count;++i)
                Log("  [%3d] parent %4d ref(%.1f %.1f %.1f)",i,infos[i].parent,ref[i].x,ref[i].y,ref[i].z);
        }
        // Validate the fixed table against this skeleton's reference geometry:
        // spine must ascend pelvis->head, paired limbs must mirror laterally,
        // feet must sit at the bottom.
        bool fits=a.count>148;
        for(int slot=0;slot<22&&fits;++slot){
            const int i=Wardogs::FallbackBones[slot];
            if(i<0||i>=a.count||!ref[i].Valid(1e6))fits=false;
        }
        const auto& b=Wardogs::FallbackBones;
        const bool spineOk=ref[b[5]].z<ref[b[4]].z&&ref[b[4]].z<ref[b[3]].z&&ref[b[3]].z<ref[b[2]].z&&ref[b[2]].z<ref[b[1]].z&&ref[b[1]].z<ref[b[0]].z;
        const auto lateral=[&](int s){return ref[b[s]].x;};
        const bool legsOk=ref[b[6]].z>ref[b[7]].z&&ref[b[7]].z>ref[b[8]].z&&ref[b[14]].z>ref[b[15]].z&&ref[b[15]].z>ref[b[16]].z
            &&lateral(6)*lateral(14)<0; // thighs on opposite sides
        const bool armsOk=lateral(13)*lateral(21)<0; // hands on opposite sides
        const auto spine=(ref[b[0]]-ref[b[5]]).Length();
        Log("  table fit: %s | spine z-order %s (%.0f cm) | legs %s | arms %s",
            fits?"indices in range":"INDEX OUT OF RANGE",spineOk?"ok":"BROKEN",spine,legsOk?"ok":"BROKEN",armsOk?"ok":"BROKEN");
        for(int slot=0;slot<22;++slot){
            const int i=Wardogs::FallbackBones[slot];
            if(i>=0&&i<a.count)
                Log("  slot %-8s [%3d] parent %4d ref(%.0f %.0f %.0f)",slotNames[slot],i,infos[i].parent,ref[i].x,ref[i].y,ref[i].z);
        }
    }
    return 0;
}
// --probe-health: one-shot roster health-field dump. For every player prints
// the resolved health plus the raw candidate floats (inline pawn +0x81C/+0x830/
// +0x838 and vitality component +0x174/+0x130/+0x134) so a dead health path is
// attributable to a specific field instead of guessed from "no bars".
static int ProbeHealthMode(int argc,char** argv){
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;tries<300&&!base;++tries){
        DWORD pid{};
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX",Dma::pid,static_cast<unsigned long long>(base));
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    auto frame=reader.Capture(ToolPolicy(true),true,false);
    if(!frame.valid){Log("ERROR: capture failed (%s). Enter a match first.",frame.status.c_str());return 1;}
    auto readF=[&](std::uint64_t addr,float& v){return addr&&reader.ReadRaw(addr,&v,sizeof v)&&std::isfinite(v);};
    int inlineOk=0,compOk=0,src[3]={0,0,0};
    Log("%zu players. Per player: resolved health (source) | raw inline pawn floats | raw component floats",frame.players.size());
    for(const auto& p:frame.players){
        src[std::clamp(p.healthSource,0,2)]++;
        float ic{},im{},i8{},cc{},cm{},c4{}; // inline cur/max/+0x838, comp cur/max/+0x134
        const bool icOk=readF(p.pawn+Wardogs::Offsets::PawnHealthCurrent,ic), imOk=readF(p.pawn+Wardogs::Offsets::PawnHealthMax,im), i8Ok=readF(p.pawn+0x838,i8);
        const bool ccOk=readF(p.vitality+Wardogs::Offsets::VitalityCurrent,cc), cmOk=readF(p.vitality+Wardogs::Offsets::VitalityMax,cm), c4Ok=readF(p.vitality+0x134,c4);
        const bool iv=imOk&&im>0&&im<1e6&&icOk&&ic>=0&&ic<=im*2, cv=cmOk&&cm>0&&cm<1e6&&ccOk&&cc>=0&&cc<=cm*2;
        if(iv)++inlineOk;if(cv)++compOk;
        Log("%-20s pawn 0x%llX | health %3d src %d | inline cur %.1f max %.1f +838 %.1f %s | comp(0x%llX) +174 %.1f +130 %.1f +134 %.1f %s",
            p.name.empty()?"?":p.name.c_str(),static_cast<unsigned long long>(p.pawn),p.health,p.healthSource,
            icOk?ic:-1.f,imOk?im:-1.f,i8Ok?i8:-1.f,iv?"OK":"--",
            static_cast<unsigned long long>(p.vitality),ccOk?cc:-1.f,cmOk?cm:-1.f,c4Ok?c4:-1.f,cv?"OK":"--");
    }
    Log("totals: inline valid %d | component valid %d | healthSource 0/1/2 = %d/%d/%d",inlineOk,compOk,src[0],src[1],src[2]);
    // Phase 2: replay the exact overlay hot path (MotionReader over
    // MotionMemory scatter blocks) against the same seed. Discovery reads work;
    // if health fails only here, the scatter layer is the culprit.
    Dma::MotionMemory motionMemory;
    Wardogs::MotionReader motionReader(base,[&](auto a,auto d,auto n){return motionMemory.Read(a,d,n);},
        [&](const auto& ranges){motionMemory.Prefetch(ranges);});
    auto mframe=motionReader.Capture(frame,ToolPolicy(false));
    if(!mframe.valid){Log("motion capture failed: %s",mframe.status.c_str());return 1;}
    const auto motionHealth=std::count_if(mframe.players.begin(),mframe.players.end(),[](const auto& p){return p.health>=0;});
    Log("motion path: health %zu/%zu | scatter batches %d descriptors %d bytes %zu misses %d",
        motionHealth,mframe.players.size(),motionMemory.batches,motionMemory.descriptors,motionMemory.bytes,motionMemory.failures);
    // Phase 3: isolate the failure on three sample players — the exact sub-page
    // ranges MotionReader pushes vs one 256-byte window covering both floats.
    int shown=0;
    for(const auto& p:frame.players){
        if(shown++>=3)break;
        const char* tag=p.name.empty()?"?":p.name.c_str();
        {
            Dma::MotionMemory m2;
            m2.Prefetch({{p.pawn+Wardogs::Offsets::PawnHealthCurrent,sizeof(float)},{p.pawn+Wardogs::Offsets::PawnHealthMax,sizeof(float)}});
            float cur{},max{};
            const bool okC=m2.Read(p.pawn+Wardogs::Offsets::PawnHealthCurrent,&cur,4);
            const bool okM=m2.Read(p.pawn+Wardogs::Offsets::PawnHealthMax,&max,4);
            Log("  %-16s sub-page pair: cur %s %.1f | max %s %.1f | misses %d",tag,okC?"ok":"FAIL",cur,okM?"ok":"FAIL",max,m2.failures);
        }
        {
            Dma::MotionMemory m3;
            m3.Prefetch({{p.pawn+0x800,0x100}});
            float fc{},fm{};
            const bool okC=m3.Read(p.pawn+Wardogs::Offsets::PawnHealthCurrent,&fc,4);
            const bool okM=m3.Read(p.pawn+Wardogs::Offsets::PawnHealthMax,&fm,4);
            Log("  %-16s 256B window : cur %s %.1f | max %s %.1f | misses %d",tag,okC?"ok":"FAIL",fc,okM?"ok":"FAIL",fm,m3.failures);
        }
    }
    // Phase 4: replicate the motion capture's full position+health batch for the
    // whole roster in one MotionMemory, then attribute read failures per player.
    // Isolated sub-page reads work (phase 3) but the batched capture does not —
    // this pins whether the failure comes from batch context.
    {
        Dma::MotionMemory m4;
        std::vector<Wardogs::Reader::Range> ranges;
        for(const auto& p:frame.players){
            if(!p.motion)continue;
            const auto& ms=*p.motion;
            ranges.push_back({ms.root+(ms.rootTransform>=0?ms.rootTransform:Wardogs::Offsets::SceneRelativeLocation),
                ms.rootTransform>=0?sizeof(Wardogs::Transform):sizeof(Wardogs::Vector)});
            ranges.push_back({p.pawn+Wardogs::Offsets::PawnHealthCurrent,sizeof(float)});
            ranges.push_back({p.pawn+Wardogs::Offsets::PawnHealthMax,sizeof(float)});
        }
        m4.Prefetch(ranges);
        int posFail=0,curFail=0,maxFail=0;float cur{},max{};Wardogs::Vector pos{};
        for(const auto& p:frame.players){
            if(!p.motion)continue;
            const auto& ms=*p.motion;
            if(!m4.Read(ms.root+(ms.rootTransform>=0?ms.rootTransform:Wardogs::Offsets::SceneRelativeLocation),&pos,ms.rootTransform>=0?sizeof(Wardogs::Transform):sizeof(Wardogs::Vector)))++posFail;
            if(!m4.Read(p.pawn+Wardogs::Offsets::PawnHealthCurrent,&cur,4))++curFail;
            if(!m4.Read(p.pawn+Wardogs::Offsets::PawnHealthMax,&max,4))++maxFail;
        }
        Log("full batch replay: %zu ranges | position FAIL %d | health cur FAIL %d | health max FAIL %d | misses %d",
            ranges.size(),posFail,curFail,maxFail,m4.failures);
    }
    return 0;
}
// --watch-life: sample the whole roster's life fields at ~2 Hz and log every
// transition with raw values. Built to diagnose downed players leaking through
// the ESP/radar filter and pose flicker: shows whether the bleedout byte,
// vitality health, and life tag id are stable for downed players or flip.
static int WatchLifeMode(int argc,char** argv){
    int seconds=120;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--seconds="))seconds=std::atoi(std::string(arg.substr(10)).c_str());
    }
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX",Dma::pid,static_cast<unsigned long long>(base));
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    struct Seen {bool downed,dead;int health,bleedout,bones;std::uint32_t lifeId;bool init;};
    std::unordered_map<std::uint64_t,Seen> seen;
    Log("Watching roster life fields for %d s; down someone (or watch a downed player) now.",seconds);
    const auto deadline=Clock::now()+std::chrono::seconds(seconds);double lastSummary=0;
    while(running&&Clock::now()<deadline){
        memory.Clear();
        auto frame=reader.Capture(ToolPolicy(true),true,false);
        if(!frame.valid){std::this_thread::sleep_for(std::chrono::milliseconds(400));continue;}
        int downed=0,downedHpPos=0,downedByteOdd=0,hpPositive=0,hpMissing=0;
        for(const auto& p:frame.players){
            if(p.health>0)++hpPositive;else if(p.health<0)++hpMissing;
            Seen s{p.downed,p.dead,p.health,p.bleedoutState,
                int(std::count(p.boneValid.begin(),p.boneValid.end(),true)),p.lifeId,true};
            if(p.downed){
                ++downed;
                if(p.health>0)++downedHpPos;
                if(p.bleedoutState!=1)++downedByteOdd;
            }
            auto it=seen.find(p.pawn);
            if(it==seen.end()){seen.emplace(p.pawn,s);continue;}
            const auto& o=it->second;
            if(o.downed!=s.downed||o.dead!=s.dead||o.health!=s.health||o.bleedout!=s.bleedout||o.lifeId!=s.lifeId)
                Log("pawn 0x%llX: downed %d->%d | dead %d->%d | hp %d->%d | bleedout %d->%d | lifeId 0x%X->0x%X | bones %d->%d",
                    static_cast<unsigned long long>(p.pawn),o.downed,s.downed,o.dead,s.dead,o.health,s.health,
                    o.bleedout,s.bleedout,o.lifeId,s.lifeId,o.bones,s.bones);
            it->second=s;
        }
        if(Seconds()-lastSummary>=15){
            Log("summary: %zu players | %d downed | downed with hp>0: %d | downed with bleedout!=1: %d | hp>0: %d | hp missing: %d",
                frame.players.size(),downed,downedHpPos,downedByteOdd,hpPositive,hpMissing);
            lastSummary=Seconds();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    return 0;
}
static std::string LowerStr(std::string s); // defined with the console-mode helpers below
static std::uint64_t AttachGame(); // defined below, after the watch modes
// Shared helpers for the co-op watch modes (2026-11-20).
//
// FrameMemory caches every page it reads until Clear(). A watch loop MUST
// Clear() at the top of every sampling pass, or every read between clears
// returns the same bytes. (Before 2026-11-20 --watch-visible and --watch-sound
// cleared only at the 2 s roster refresh: 9 of every 10 samples were stale,
// which capped the visible tick rate near 0.1 and explains the three empty
// visibility runs; --watch-sound saw zero speed for 19 of 20 samples.)
//
// TargetKeys reads the TARGET PC's win32kbase async key-state array (same
// route as the overlay's F6 ESP toggle, live-validated 2026-11-19): 64 bytes
// at win32kbase+0x24F8C0, two bits per VK, even bit = held. The array is
// session-private, so it is read through the game (or that session's csrss).
struct TargetKeys {
    DWORD pid=0;std::uint64_t array=0;
    bool Init(DWORD gamePid){
        std::uint64_t modBase=0;
        VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        PVMMDLL_MAP_MODULEENTRY entry=nullptr;
        if(VMMDLL_Map_GetModuleFromNameU(Dma::vmm,4,const_cast<char*>("win32kbase.sys"),&entry,0)&&entry)modBase=entry->vaBase;
        if(entry)VMMDLL_MemFree(entry);
        if(!modBase){Log("target keys: win32kbase.sys not found.");return false;}
        auto mapsModule=[&](DWORD p){
            std::array<std::uint8_t,2> mz{};DWORD got=0;
            return VMMDLL_MemReadEx(Dma::vmm,p,modBase,mz.data(),2,&got,0)&&got==2&&mz[0]=='M'&&mz[1]=='Z';};
        if(mapsModule(gamePid))pid=gamePid;
        if(!pid){
            DWORD gameSession=0xFFFFFFFF;
            VMMDLL_PROCESS_INFORMATION info{};info.magic=VMMDLL_PROCESS_INFORMATION_MAGIC;info.wVersion=VMMDLL_PROCESS_INFORMATION_VERSION;info.wSize=sizeof(info);
            SIZE_T sz=sizeof(info);
            if(VMMDLL_ProcessGetInformation(Dma::vmm,gamePid,&info,&sz))gameSession=info.win.dwSessionId;
            DWORD pids[1024]{};SIZE_T count=1024;
            if(VMMDLL_PidList(Dma::vmm,pids,&count))
                for(SIZE_T i=0;i<count&&!pid;++i){
                    VMMDLL_PROCESS_INFORMATION pi{};pi.magic=VMMDLL_PROCESS_INFORMATION_MAGIC;pi.wVersion=VMMDLL_PROCESS_INFORMATION_VERSION;pi.wSize=sizeof(pi);
                    SIZE_T psz=sizeof(pi);
                    if(!VMMDLL_ProcessGetInformation(Dma::vmm,pids[i],&pi,&psz))continue;
                    if(_stricmp(pi.szName,"csrss.exe")||pi.win.dwSessionId!=gameSession)continue;
                    if(mapsModule(pids[i]))pid=pids[i];
                }
        }
        if(!pid){Log("target keys: no same-session win32kbase view found.");return false;}
        array=modBase+0x24F8C0;
        Log("target keys: watching target-PC key state via pid %lu.",pid);
        return true;
    }
    // The whole 64-byte array in one read (several keys from one sample).
    bool Snapshot(std::array<std::uint8_t,64>& keys) const {
        if(!pid)return false;
        DWORD got=0;
        return VMMDLL_MemReadEx(Dma::vmm,pid,array,keys.data(),64,&got,VMMDLL_FLAG_NOCACHE)&&got==64;
    }
    static int Bit(const std::array<std::uint8_t,64>& keys,int vk){return (keys[vk>>2]>>((vk&3)*2))&1;}
    // -1 = read failed, else 0/1 held.
    int Held(int vk) const {
        std::array<std::uint8_t,64> keys{};
        if(!Snapshot(keys))return -1;
        return Bit(keys,vk);
    }
};
struct KeyEdge {bool held=false;bool Pressed(bool down){const bool p=down&&!held;held=down;return p;}};
// Raw per-sample dump next to the console log, so a run whose ranking comes
// out empty can be re-analysed offline instead of needing another co-op
// session. Timestamped name: never overwritten by the next launch.
static FILE* OpenCsv(const char* mode){
    SYSTEMTIME t;GetLocalTime(&t);
    char name[160];
    sprintf_s(name,"WardogsTools-%s-%04u%02u%02u-%02u%02u%02u.csv",mode,t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond);
    FILE* f=nullptr;
    if(fopen_s(&f,name,"w")!=0)f=nullptr;
    if(f)Log("raw samples -> %s",name);else Log("WARNING: could not open %s; no raw sample dump.",name);
    return f;
}
struct CsvFile {FILE* f=nullptr;~CsvFile(){if(f)std::fclose(f);}};
struct VmmCloser {~VmmCloser(){CloseToolDma();}};

// --watch-visible: hunt for UPrimitiveComponent render-time fields, the offsets
// behind a visibility check (a mesh that rendered recently is on someone's
// screen). Reads a slab of each tracked player's SkinnedMeshComponent at ~5 Hz
// and tracks which float fields keep ticking (tracking world time) vs freeze.
//
// Ground truth: F8/F9 on the dev PC, or --marks=crouch (the operator on the
// TARGET PC crouches = friend VISIBLE, stands = OCCLUDED; -inv flips). Crouch
// marks default to F6 scenario gating (--scenes=f6): F6 on the target PC
// starts a scenario, F6 again ends it; only samples inside a scenario count,
// so walking between positions never pollutes the stats. Samples within 1 s
// of a scenario start or mark change are dropped (settling). The final report
// ranks offsets, then breaks the best candidates down per scenario.
static int WatchVisibleMode(int argc,char** argv){
    int seconds=180,playersWanted=6,scenesArg=-1;std::string focus;bool cameraMarks=false,crouchMarks=false,crouchInv=false,csvOn=true;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--seconds="))seconds=std::atoi(std::string(arg.substr(10)).c_str());
        if(arg.starts_with("--players="))playersWanted=std::clamp(std::atoi(std::string(arg.substr(10)).c_str()),1,12);
        if(arg.starts_with("--focus="))focus=std::string(arg.substr(8));
        if(arg=="--marks=camera")cameraMarks=true;
        if(arg=="--marks=crouch")crouchMarks=true;
        if(arg=="--marks=crouch-inv"){crouchMarks=true;crouchInv=true;}
        if(arg=="--scenes=f6")scenesArg=1;
        if(arg=="--scenes=off")scenesArg=0;
        if(arg=="--csv=off")csvOn=false;
    }
    const bool scenes=scenesArg<0?crouchMarks:scenesArg==1;
    VmmCloser closer;
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    TargetKeys keys;
    if(scenes&&!keys.Init(Dma::pid)){
        Log("ERROR: F6 scenario marks need the target-PC key array. Rerun with --scenes=off to count every marked sample.");
        return 1;
    }
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    constexpr std::uint64_t slabBase=0x100;constexpr std::size_t slabSize=0xB00; // mesh+0x100 .. +0xC00
    constexpr std::size_t slotCount=slabSize/4;
    struct Track {std::uint64_t mesh{};std::string name;std::array<float,slotCount> values{};bool primed=false;double lastSample{},distance{};};
    std::unordered_map<std::uint64_t,Track> tracks; // keyed by pawn
    // tick = value rose >0.05 since the previous sample (world time advances
    // ~0.2 per 5 Hz sample); stats aggregate per slab offset across all meshes.
    struct OffsetStat {unsigned visibleTick{},visibleTotal{},occludedTick{},occludedTotal{};float last{};};
    std::array<OffsetStat,slotCount> stats{};
    struct Scene {int id{};double start{},end{};unsigned samples[3]{};std::vector<OffsetStat> stats;};
    std::vector<Scene> sceneLog;
    int markState=0; // 0 unknown, 1 visible, 2 occluded
    KeyEdge f8Edge,f9Edge,f6Edge;
    bool inScene=!scenes;int sceneId=0;double sceneStart=0,markChangedAt=-1e9;
    constexpr double settle=1.0;
    double lastPitch{},lastEyeZ{},maxEyeZ{},lastDistance{};
    std::array<double,3> eyeRecent{}; int eyeCount=0;
    std::uint64_t camManager=0,localPawn=0;int camOffset=-1;
    CsvFile csv;
    if(csvOn&&(csv.f=OpenCsv("visible"))){
        std::fprintf(csv.f,"t,scene,inScene,counted,mark,pawn,distance_m,eye_cm");
        for(std::size_t s=0;s<slotCount;++s)std::fprintf(csv.f,",m%03zX",s*4+slabBase);
        std::fputc('\n',csv.f);
    }
    auto setMark=[&](int mark,const char* why){
        if(!mark||mark==markState)return;
        markState=mark;markChangedAt=Seconds();
        Log("MARK (%s): %s (t=%.1f)%s",why,mark==1?"VISIBLE":"OCCLUDED",markChangedAt,inScene&&scenes?"":" [between scenarios]");
    };
    auto pollKeys=[&]{
        if(f8Edge.Pressed((GetAsyncKeyState(VK_F8)&0x8000)!=0))setMark(1,"F8");
        if(f9Edge.Pressed((GetAsyncKeyState(VK_F9)&0x8000)!=0))setMark(2,"F9");
        if(!scenes)return;
        const int f6=keys.Held(VK_F6);
        if(f6<0||!f6Edge.Pressed(f6==1))return;
        const double now=Seconds();
        if(!inScene){
            inScene=true;sceneStart=now;
            Scene s{};s.id=++sceneId;s.start=now;s.stats.resize(slotCount);sceneLog.push_back(std::move(s));
            Log("SCENARIO %d START (t=%.1f) | mark %s | friend %.0f m",sceneId,now,
                markState==1?"VISIBLE":markState==2?"OCCLUDED":"UNMARKED (crouch/stand first!)",lastDistance);
        }else{
            inScene=false;auto& s=sceneLog.back();s.end=now;
            Log("SCENARIO %d END (t=%.1f, %.1f s) | counted samples: visible %u, occluded %u",s.id,now,now-s.start,s.samples[1],s.samples[2]);
        }
    };
    Log("Watching mesh render-time candidates for %d s on up to %d players%s.",seconds,playersWanted,focus.empty()?" (nearest enemies)":" (focus)");
    if(cameraMarks)Log("Camera marks active (target PC): look STRAIGHT UP = visible, STRAIGHT DOWN = occluded. Marks latch.");
    else if(crouchMarks)Log("Crouch marks active (target PC): YOU crouch = %s, stand = %s. Stand once first to calibrate; heartbeat prints it.",
        crouchInv?"OCCLUDED":"VISIBLE",crouchInv?"VISIBLE":"OCCLUDED");
    else Log("Mark ground truth: F8 = tracked players VISIBLE | F9 = OCCLUDED.");
    if(scenes)Log("Scenario gating ON: press F6 on the TARGET PC to start a scenario and F6 again to end it. Only in-scenario samples count (first %.0f s after a start or mark change dropped).",settle);
    const auto deadline=Clock::now()+std::chrono::seconds(seconds);
    double lastRoster=-100,lastBeat=0;std::vector<std::uint64_t> order;
    while(running&&Clock::now()<deadline){
        pollKeys();
        const double now=Seconds();
        memory.Clear(); // fresh pages every pass (see the note above TargetKeys)
        if(now-lastRoster>=2){ // refresh tracked set from the roster
            lastRoster=now;
            auto frame=reader.Capture(ToolPolicy(true),true,false);
            if(frame.valid){
                camManager=frame.cameraManager;camOffset=frame.cameraOffset;localPawn=frame.local.pawn;
                std::vector<const Wardogs::Player*> enemies;
                const std::string needle=LowerStr(focus);
                for(const auto& p:frame.players){
                    if(p.dead||!p.mesh)continue;
                    if(!needle.empty()){ // cooperative partner: track them by name, any team
                        if(!p.name.empty()&&LowerStr(p.name).find(needle)!=std::string::npos)enemies.push_back(&p);
                    }
                    else if(Wardogs::TeamRelation(frame.local,p)==Wardogs::Relation::Enemy)enemies.push_back(&p);
                }
                std::sort(enemies.begin(),enemies.end(),[&](const auto* a,const auto* b){
                    return (a->position-frame.local.position).Length()<(b->position-frame.local.position).Length();});
                lastDistance=enemies.empty()?0.:(enemies.front()->position-frame.local.position).Length()/100.;
                order.clear();
                for(const auto* p:enemies){
                    if(int(order.size())>=playersWanted)break;
                    order.push_back(p->pawn);
                    auto& t=tracks[p->pawn];
                    if(t.mesh!=p->mesh){t={};t.mesh=p->mesh;} // mesh object changed: re-prime
                    t.distance=(p->position-frame.local.position).Length()/100.;
                    if(!p->name.empty()&&p->name!=t.name){t.name=p->name;Log("tracking %s (pawn 0x%llX, mesh 0x%llX)",t.name.c_str(),
                        static_cast<unsigned long long>(p->pawn),static_cast<unsigned long long>(p->mesh));}
                }
            }
        }
        // Marks are read every pass (not just at roster refresh) from the
        // camera-manager slot and local root the last capture resolved.
        if((crouchMarks||cameraMarks)&&camManager&&camOffset>=0&&localPawn){
            std::array<double,6> cam{}; // location xyz, rotation pitch/yaw/roll
            Wardogs::Vector pos{};
            if(reader.Read(camManager+std::uint64_t(camOffset)+0x10,cam)&&reader.Position(localPawn,pos)){
                if(cameraMarks&&std::isfinite(cam[3])){
                    lastPitch=cam[3];
                    setMark(lastPitch>=75.?1:lastPitch<=-75.?2:0,"camera pitch");
                }
                if(crouchMarks&&std::isfinite(cam[2])){
                    lastEyeZ=cam[2]-pos.z;
                    // Standing calibration only rises on a SUSTAINED height (min
                    // of the last 3 reads): one spike from a vault, fall or torn
                    // read can no longer inflate it for the rest of the session.
                    eyeRecent[eyeCount++%3]=lastEyeZ;
                    if(eyeCount>=3){
                        const double sustained=*std::min_element(eyeRecent.begin(),eyeRecent.end());
                        if(sustained>20.&&sustained<250.&&sustained>maxEyeZ){
                            if(maxEyeZ>20.&&sustained>maxEyeZ*1.1)Log("stand calibration raised %.1f -> %.1f cm",maxEyeZ,sustained);
                            maxEyeZ=sustained;
                        }
                    }
                    if(maxEyeZ>20.){
                        const bool crouched=lastEyeZ<maxEyeZ*.7,stood=lastEyeZ>=maxEyeZ*.9;
                        setMark(crouched?(crouchInv?2:1):stood?(crouchInv?1:2):0,crouched?"local crouched":"local standing");
                    }
                }
            }
        }
        const bool counted=inScene&&markState!=0&&now-sceneStart>=settle&&now-markChangedAt>=settle;
        for(const auto pawn:order){
            auto it=tracks.find(pawn);
            if(it==tracks.end()||!it->second.mesh)continue;
            auto& t=it->second;
            std::array<float,slotCount> sample{};
            if(!memory.Read(t.mesh+slabBase,sample.data(),slabSize))continue;
            // A gap (read failure, or the player left and re-entered the tracked
            // set) re-primes instead of comparing against stale values.
            const bool fresh=t.primed&&now-t.lastSample<=0.6;
            t.lastSample=now;
            if(csv.f){
                std::fprintf(csv.f,"%.3f,%d,%d,%d,%d,0x%llX,%.1f,%.1f",now,scenes?sceneId:0,inScene?1:0,counted&&fresh?1:0,markState,
                    static_cast<unsigned long long>(pawn),t.distance,lastEyeZ);
                for(const float v:sample)std::fprintf(csv.f,",%.7g",v);
                std::fputc('\n',csv.f);
            }
            if(!fresh){t.values=sample;t.primed=true;continue;}
            Scene* scene=(scenes&&inScene&&!sceneLog.empty())?&sceneLog.back():nullptr;
            if(counted&&scene)++scene->samples[markState];
            for(std::size_t slot=0;slot<slotCount;++slot){
                const float v=sample[slot];
                if(!std::isfinite(v)||v<=0.f||v>1e6f)continue;
                const bool tick=v>t.values[slot]+0.05f;
                if(tick)stats[slot].last=v;
                if(!counted)continue;
                for(auto* s:{&stats[slot],scene?&scene->stats[slot]:nullptr}){
                    if(!s)continue;
                    if(markState==1){++s->visibleTotal;if(tick)++s->visibleTick;}
                    else{++s->occludedTotal;if(tick)++s->occludedTick;}
                }
            }
            t.values=sample;
        }
        if(now-lastBeat>=15){
            const char* ms=markState==1?"VISIBLE":markState==2?"OCCLUDED":"unmarked";
            char scene[64];
            if(!scenes)std::snprintf(scene,sizeof(scene),"ungated");
            else if(inScene)std::snprintf(scene,sizeof(scene),"SCENARIO %d %.0f s",sceneId,now-sceneStart);
            else std::snprintf(scene,sizeof(scene),"between scenarios (not counted)");
            if(cameraMarks)Log("heartbeat: %zu tracked | %s | %s | pitch %.1f | friend %.0f m",order.size(),scene,ms,lastPitch,lastDistance);
            else if(crouchMarks)Log("heartbeat: %zu tracked | %s | %s | eye %.1f cm (stand cal %.1f) | friend %.0f m",order.size(),scene,ms,lastEyeZ,maxEyeZ,lastDistance);
            else Log("heartbeat: %zu tracked | %s | %s | F8/F9 to mark | friend %.0f m",order.size(),scene,ms,lastDistance);
            lastBeat=now;}
        // 200 ms between samples, polling marks every 40 ms so a short F6 tap
        // on the target PC is never missed.
        for(int i=0;i<5&&running;++i){std::this_thread::sleep_for(std::chrono::milliseconds(40));pollKeys();}
    }
    if(inScene&&scenes&&!sceneLog.empty()){sceneLog.back().end=Seconds();Log("SCENARIO %d still open at exit; closed.",sceneLog.back().id);}
    struct Ranked {std::size_t slot;double vRate,oRate;float last;};
    std::vector<Ranked> ranked;
    for(std::size_t slot=0;slot<slotCount;++slot){
        const auto& s=stats[slot];
        if(s.visibleTotal<10||s.occludedTotal<10)continue;
        const double vRate=double(s.visibleTick)/s.visibleTotal,oRate=double(s.occludedTick)/s.occludedTotal;
        if(vRate>=0.6&&vRate-oRate>=0.4)ranked.push_back({slot,vRate,oRate,s.last});
    }
    std::sort(ranked.begin(),ranked.end(),[](const auto& a,const auto& b){return (a.vRate-a.oRate)>(b.vRate-b.oRate);});
    Log("== render-time candidates (mesh+offset | tick rate visible/occluded | last value ~ world time when visible) ==");
    std::vector<Ranked> bySep;
    if(ranked.empty()){
        // Failure diagnostics: (a) how many slots ever ticked at all, (b) top
        // slots by visible tick rate, (c) top slots by |vRate-oRate|. If
        // nothing ticks, the field is outside the slab or not a float; if slots
        // tick in BOTH states, occlusion never freezes rendering.
        unsigned everTicked=0,sampled=0;double maxVRate=0,maxORate=0;
        std::vector<Ranked> byVisible;
        for(std::size_t slot=0;slot<slotCount;++slot){
            const auto& s=stats[slot];
            if(s.visibleTick+s.occludedTick>0)++everTicked;
            if(s.visibleTotal+s.occludedTotal>0)++sampled;
            if(!s.visibleTotal||!s.occludedTotal)continue;
            const double vRate=double(s.visibleTick)/s.visibleTotal,oRate=double(s.occludedTick)/s.occludedTotal;
            maxVRate=std::max(maxVRate,vRate);maxORate=std::max(maxORate,oRate);
            byVisible.push_back({slot,vRate,oRate,s.last});
            bySep.push_back({slot,vRate,oRate,s.last});
        }
        Log("no offset separated visible from occluded (thresholds: vRate>=0.6, vRate-oRate>=0.4, >=10 samples each).");
        Log("slab activity: %u/%zu slots sampled, %u ever ticked | best vRate %.2f | best oRate %.2f",
            sampled,slotCount,everTicked,maxVRate,maxORate);
        if(!sampled)
            Log("DIAGNOSIS: no counted samples in one or both states -> check marks%s.",scenes?" and that F6 scenarios were started (SCENARIO START lines)":"");
        else if(!everTicked)
            Log("DIAGNOSIS: nothing in mesh+0x100..0xC00 ticked in EITHER state -> render-time field is outside this slab, not a float, or rendering never ticked it. Probe the mesh live (--probe-addr) while staring at the friend and look for climbing values.");
        else if(maxORate>=0.6)
            Log("DIAGNOSIS: slots ticked while OCCLUDED too (best oRate %.2f) -> the mesh kept rendering behind cover (shadow pass / weak occlusion culling). A LastRenderTime-style check may not exist for this game; consider the 'rendered recently' semantics pivot.",maxORate);
        else
            Log("DIAGNOSIS: slots ticked but separation stayed under threshold -> borderline field or mixed ground truth. Inspect the tables below and the CSV.");
        std::sort(byVisible.begin(),byVisible.end(),[](const auto& a,const auto& b){return a.vRate>b.vRate;});
        std::sort(bySep.begin(),bySep.end(),[](const auto& a,const auto& b){
            return std::fabs(a.vRate-a.oRate)>std::fabs(b.vRate-b.oRate);});
        Log("-- top slots by visible tick rate (offset | vRate | oRate | vTicks/vTotal | oTicks/oTotal | last) --");
        for(std::size_t i=0;i<byVisible.size()&&i<20;++i){
            const auto& r=byVisible[i];const auto& s=stats[r.slot];
            Log("mesh+0x%03zX: %.2f / %.2f | %u/%u | %u/%u | last %.2f",r.slot*4+slabBase,r.vRate,r.oRate,
                s.visibleTick,s.visibleTotal,s.occludedTick,s.occludedTotal,r.last);
        }
        Log("-- top slots by |vRate-oRate| separation --");
        for(std::size_t i=0;i<bySep.size()&&i<20;++i){
            const auto& r=bySep[i];const auto& s=stats[r.slot];
            Log("mesh+0x%03zX: %.2f / %.2f | %u/%u | %u/%u | last %.2f",r.slot*4+slabBase,r.vRate,r.oRate,
                s.visibleTick,s.visibleTotal,s.occludedTick,s.occludedTotal,r.last);
        }
    }
    for(const auto& r:ranked)
        Log("mesh+0x%03zX: %.2f / %.2f | last %.2f",r.slot*4+slabBase,r.vRate,r.oRate,r.last);
    // Per-scenario breakdown of the best candidates: each scenario's tick rate
    // answers its own question (phase 2 can run many scenarios in one session).
    if(scenes&&!sceneLog.empty()){
        const auto& cands=ranked.empty()?bySep:ranked;
        const std::size_t n=std::min<std::size_t>(cands.size(),5);
        if(n){
            std::string header="scenario | mark samples V/O | ";
            for(std::size_t i=0;i<n;++i){char h[24];std::snprintf(h,sizeof(h),"mesh+0x%03zX  ",cands[i].slot*4+slabBase);header+=h;}
            Log("== per-scenario tick rate for the top %zu candidates (tick rate in that scenario's marked state) ==",n);
            Log("%s",header.c_str());
            for(const auto& sc:sceneLog){
                std::string row;char cell[48];
                std::snprintf(cell,sizeof(cell),"#%-3d %5.1f s | %3u/%3u | ",sc.id,sc.end-sc.start,sc.samples[1],sc.samples[2]);row+=cell;
                for(std::size_t i=0;i<n;++i){
                    const auto& s=sc.stats[cands[i].slot];
                    if(s.visibleTotal&&s.occludedTotal)std::snprintf(cell,sizeof(cell),"V%.2f O%.2f  ",double(s.visibleTick)/s.visibleTotal,double(s.occludedTick)/s.occludedTotal);
                    else if(s.visibleTotal)std::snprintf(cell,sizeof(cell),"V%.2f        ",double(s.visibleTick)/s.visibleTotal);
                    else if(s.occludedTotal)std::snprintf(cell,sizeof(cell),"O%.2f        ",double(s.occludedTick)/s.occludedTotal);
                    else std::snprintf(cell,sizeof(cell),"--           ");
                    row+=cell;
                }
                Log("%s",row.c_str());
            }
        }
        else Log("(no candidates to break down per scenario)");
    }
    return 0;
}
// --watch-sound [--seconds=N] [--players=N] [--focus=name]: hunt for memory
// correlates of audible events, the data behind the noise indicator (roadmap
// Active). Movement needs no operator marks — velocity is computed from
// position deltas and every sample is bucketed still (<0.5 m/s) / walk
// (0.5-5.2) / sprint (>5.2; measured 2026-11-20: crouch-walk ~2.7, walk ~4.4,
// sprint ~6.1, prone ~0.8 m/s) / air (|vz|>2 m/s and steeper than a walkable slope).
// F8 marks reload-style events (noise without movement; the LOCAL player can
// supply them solo — reload on F8). Tracked: the local player plus up to N
// others (focus/nearest). Each gets a pawn slab (0x700..0xB00) and a held-item
// slab (0x300..0x500) at 10 Hz. Local and remote pawns keep SEPARATE stats: a
// field found on the local (autonomous) pawn may not replicate to other
// players, so anything found solo must be confirmed on the friend's pawn.
static int WatchSoundMode(int argc,char** argv){
    int seconds=180,playersWanted=3;std::string focus;bool csvOn=true;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--seconds="))seconds=std::atoi(std::string(arg.substr(10)).c_str());
        if(arg.starts_with("--players="))playersWanted=std::clamp(std::atoi(std::string(arg.substr(10)).c_str()),0,8);
        if(arg.starts_with("--focus="))focus=std::string(arg.substr(8));
        if(arg=="--csv=off")csvOn=false;
    }
    VmmCloser closer;
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    constexpr std::uint64_t pawnBase=0x700;constexpr std::size_t pawnSize=0x400; // pawn+0x700..0xB00
    constexpr std::uint64_t heldBase=0x300;constexpr std::size_t heldSize=0x200; // held+0x300..0x500
    // Movement components (2026-11-20): pawns are mover-plugin characters, so
    // the movement mode / stance most likely lives on a component the pawn
    // points at, not in the pawn slab. Each tracked pawn's first 0x1000 bytes
    // are scanned once for pointers to objects whose class name contains
    // "mover"/"movement" (movement mode, stance) or "weaponbehavior"/
    // "actionsystem" (fire/reload/ability state; first seen live 2026-11-20 at
    // pawn+0x780 / +0x3A8). Pool names, discovery path only; up to 6 are
    // slabbed at comp+0x000..0x800 and reported as compN. Ordered by pawn offset, so the index
    // means the same component on every pawn of the same class.
    constexpr std::size_t moverSize=0x800,maxMovers=6;
    constexpr std::uint32_t heldKey=0x10000u,remoteKey=0x20000u,moverKey=0x40000u;
    struct Mover {std::uint32_t pawnOffset{};std::uint64_t address{};std::string cls;bool primed=false;std::array<std::uint8_t,moverSize> slab{};};
    struct Track {
        std::uint64_t pawn{},held{};std::string name;bool local=false,primed=false,heldPrimed=false;
        Wardogs::Vector lastPos{};double lastPosT{},speed{},vz{};int bucket{};
        std::array<std::uint8_t,pawnSize> pawnSlab{};
        std::array<std::uint8_t,heldSize> heldSlab{};
        std::vector<Mover> movers;double moverScanAt=-100;
    };
    bool componentsListed=false;
    auto discoverMovers=[&](Track& t){
        t.movers.clear();
        std::array<std::uint64_t,0x1000/8> q{};
        if(!reader.ReadRaw(t.pawn,q.data(),sizeof(q)))return;
        std::unordered_set<std::uint64_t> seen;
        std::vector<std::string> listing;
        for(std::size_t i=0;i<q.size();++i){
            const auto p=q[i];
            if(!Wardogs::Pointer(p)||p==t.pawn||!seen.insert(p).second)continue;
            const auto klass=reader.Ptr(p+Wardogs::Offsets::UObjectClass);
            if(!Wardogs::Pointer(klass))continue;
            std::uint32_t id{};
            if(!reader.Read(klass+0x18,id)||!id)continue;
            const std::string cls=reader.Name(id);
            if(cls.empty())continue;
            char line[160];std::snprintf(line,sizeof(line),"pawn+0x%03zX -> %s",i*8,cls.c_str());listing.push_back(line);
            const auto lower=LowerStr(cls);
            if(t.movers.size()<maxMovers&&(lower.find("mover")!=std::string::npos||lower.find("movement")!=std::string::npos||
               lower.find("weaponbehavior")!=std::string::npos||lower.find("actionsystem")!=std::string::npos)){
                Mover m{};m.pawnOffset=std::uint32_t(i*8);m.address=p;m.cls=cls;t.movers.push_back(std::move(m));
            }
        }
        if(!componentsListed&&!listing.empty()){ // once per run: every named object the pawn points at
            componentsListed=true;
            Log("-- objects referenced by %s's pawn (first 0x1000 bytes) --",t.name.empty()?"the first tracked":t.name.c_str());
            for(const auto& l:listing)Log("  %s",l.c_str());
        }
        if(t.movers.empty())Log("slabbed components: none found on %s (see the listing)",t.name.c_str());
        for(std::size_t i=0;i<t.movers.size();++i)
            Log("slabbed component comp%zu for %s: pawn+0x%03X -> %s (0x%llX)",i,t.name.c_str(),t.movers[i].pawnOffset,
                t.movers[i].cls.c_str(),static_cast<unsigned long long>(t.movers[i].address));
    };
    std::unordered_map<std::uint64_t,Track> tracks; // keyed by pawn
    // Per byte-offset value histograms conditioned on the speed bucket.
    struct OffsetStat {
        std::array<std::unordered_map<std::uint8_t,unsigned>,4> buckets; // still/walk/sprint/air
        unsigned markChanges{},totalChanges{};std::uint8_t last{};bool primed=false;
    };
    // key = slab offset | heldKey (held-item slab) | remoteKey (non-local pawn)
    std::unordered_map<std::uint32_t,OffsetStat> stats;
    std::vector<double> markTimes;
    KeyEdge f8Edge;
    static constexpr const char* bucketName[4]={"still","walk","sprint","air"};
    CsvFile csv;
    if(csvOn&&(csv.f=OpenCsv("sound")))
        std::fprintf(csv.f,"kind,t,pawn,local,speed_ms,vz_ms,bucket,near_mark,pawn_700_B00_hex,held_300_500_hex,comps_000_800_hex\n");
    // Event marks: F8 on the dev PC, or F6 on the TARGET PC (2026-11-20) so a
    // solo player can mark their own reloads/shots without a second keyboard.
    TargetKeys keys;KeyEdge f6Edge;
    const bool targetMarks=keys.Init(Dma::pid);
    if(!targetMarks)Log("target-PC F6 marks unavailable; use F8 on the dev PC.");
    auto pollMark=[&]{
        const bool dev=f8Edge.Pressed((GetAsyncKeyState(VK_F8)&0x8000)!=0);
        int f6=targetMarks?keys.Held(VK_F6):-1;
        const bool target=f6>=0&&f6Edge.Pressed(f6==1);
        if(!dev&&!target)return;
        const double t=Seconds();markTimes.push_back(t);Log("MARK (%s): noise event (t=%.1f)",dev?"F8 dev PC":"F6 target PC",t);
        if(csv.f)std::fprintf(csv.f,"mark,%.3f,,,,,,,,,\n",t);
    };
    Log("Watching sound correlates for %d s on the local player + up to %d other players.",seconds,playersWanted);
    Log("Protocol: nobody needs to mark movement (velocity buckets self-calibrate; heartbeat prints live speed). Press F6 (target PC) or F8 (dev PC) at the instant of a reload/shot/noise event. Solo runs work, but confirm solo finds on a remote player.");
    const auto deadline=Clock::now()+std::chrono::seconds(seconds);
    double lastRoster=-100,lastBeat=0;std::vector<std::uint64_t> order;
    while(running&&Clock::now()<deadline){
        pollMark();
        const double now=Seconds();
        memory.Clear(); // fresh pages every pass (see the note above TargetKeys)
        if(now-lastRoster>=2){
            lastRoster=now;
            auto frame=reader.Capture(ToolPolicy(false),true,false);
            if(frame.valid){
                std::vector<const Wardogs::Player*> others;
                const std::string needle=LowerStr(focus);
                for(const auto& p:frame.players){
                    if(p.dead||!p.pawn||p.pawn==frame.local.pawn)continue;
                    if(!needle.empty()){
                        if(!p.name.empty()&&LowerStr(p.name).find(needle)!=std::string::npos)others.push_back(&p);
                    }
                    else others.push_back(&p);
                }
                std::sort(others.begin(),others.end(),[&](const auto* a,const auto* b){
                    return (a->position-frame.local.position).Length()<(b->position-frame.local.position).Length();});
                if(int(others.size())>playersWanted)others.resize(playersWanted);
                std::vector<const Wardogs::Player*> wanted;
                if(frame.local.pawn)wanted.push_back(&frame.local); // local player: solo-capable ground truth
                wanted.insert(wanted.end(),others.begin(),others.end());
                order.clear();
                for(const auto* p:wanted){
                    order.push_back(p->pawn);
                    auto& t=tracks[p->pawn];
                    if(!t.pawn){t.pawn=p->pawn;t.local=p==&frame.local;}
                    const std::string label=t.local?(p->name.empty()?"(local)":p->name+" (local)"):p->name;
                    if(!label.empty()&&label!=t.name){t.name=label;Log("tracking %s (pawn 0x%llX)",t.name.c_str(),static_cast<unsigned long long>(p->pawn));}
                    // Discover movement components on first sight; retry every
                    // 30 s while none are found (component may not exist yet).
                    if(t.moverScanAt<0||(t.movers.empty()&&now-t.moverScanAt>=30)){t.moverScanAt=now;discoverMovers(t);}
                }
            }
        }
        for(const auto pawn:order){
            auto it=tracks.find(pawn);
            if(it==tracks.end())continue;
            auto& t=it->second;
            // Velocity from the mover root transform (same read the overlay uses).
            Wardogs::Vector pos{};
            if(!reader.Position(pawn,pos))continue;
            const bool fresh=t.primed&&now-t.lastPosT<=0.6;
            double speed=0,vz=0;
            if(fresh&&now-t.lastPosT>=0.02){
                const double dt=now-t.lastPosT;
                speed=std::hypot(pos.x-t.lastPos.x,pos.y-t.lastPos.y)/dt/100.; // m/s
                vz=(pos.z-t.lastPos.z)/dt/100.;
            }
            t.lastPos=pos;t.lastPosT=now;
            // Air = fast vertical motion steeper than a walkable slope: sprinting
            // down a 20-degree hill (~2 m/s vertical at 6 m/s) stays "sprint".
            const int bucket=(std::abs(vz)>2.&&std::abs(vz)>0.6*speed)?3:speed>5.2?2:speed>=0.5?1:0;
            t.speed=speed;t.vz=vz;t.bucket=bucket;
            // Held item: follow swaps; a swap re-primes the held slab so the
            // next sample is a baseline, not a diff against zeros.
            const auto inventory=reader.Ptr(pawn+Wardogs::Offsets::PlayerInventory);
            const auto held=inventory?reader.Ptr(inventory+Wardogs::Offsets::InventoryHeldItem):0;
            if(held!=t.held){t.held=held;t.heldPrimed=false;}
            std::array<std::uint8_t,pawnSize> pawnSample{};
            if(!memory.Read(pawn+pawnBase,pawnSample.data(),pawnSize)){t.primed=false;continue;}
            std::array<std::uint8_t,heldSize> heldSample{};
            const bool heldOk=held&&memory.Read(held+heldBase,heldSample.data(),heldSize);
            const bool nearMark=std::any_of(markTimes.begin(),markTimes.end(),[&](double mt){return std::abs(now-mt)<=1.0;});
            const std::uint32_t who=t.local?0u:remoteKey;
            auto slabStats=[&](const auto& sample,const auto& previous,std::uint32_t keyBase,bool compare){
                for(std::size_t i=0;i<sample.size();++i){
                    auto& s=stats[std::uint32_t(keyBase+i)|who];
                    if(fresh)s.buckets[bucket][sample[i]]++; // unprimed/gap samples have no valid velocity
                    if(compare&&sample[i]!=previous[i]){
                        ++s.totalChanges;
                        if(nearMark)++s.markChanges;
                    }
                    s.last=sample[i];s.primed=true;
                }
            };
            slabStats(pawnSample,t.pawnSlab,std::uint32_t(pawnBase),fresh);
            if(heldOk)slabStats(heldSample,t.heldSlab,std::uint32_t(heldBase)|heldKey,fresh&&t.heldPrimed);
            std::vector<bool> moverOk(t.movers.size());
            std::vector<std::array<std::uint8_t,moverSize>> moverSamples(t.movers.size());
            for(std::size_t m=0;m<t.movers.size();++m){
                auto& mv=t.movers[m];
                moverOk[m]=memory.Read(mv.address,moverSamples[m].data(),moverSize);
                if(!moverOk[m]){mv.primed=false;continue;}
                slabStats(moverSamples[m],mv.slab,moverKey|std::uint32_t(m<<20),fresh&&mv.primed);
            }
            if(csv.f){
                std::fprintf(csv.f,"sample,%.3f,0x%llX,%d,%.2f,%.2f,%s,%d,",now,static_cast<unsigned long long>(pawn),t.local?1:0,speed,vz,bucketName[bucket],nearMark?1:0);
                for(const auto b:pawnSample)std::fprintf(csv.f,"%02X",b);
                std::fputc(',',csv.f);
                if(heldOk)for(const auto b:heldSample)std::fprintf(csv.f,"%02X",b);
                std::fputc(',',csv.f);
                for(std::size_t m=0;m<t.movers.size();++m){ // movers separated by '|', empty if unread
                    if(m)std::fputc('|',csv.f);
                    if(moverOk[m])for(const auto b:moverSamples[m])std::fprintf(csv.f,"%02X",b);
                }
                std::fputc('\n',csv.f);
            }
            for(std::size_t m=0;m<t.movers.size();++m)if(moverOk[m]){t.movers[m].slab=moverSamples[m];t.movers[m].primed=true;}
            t.pawnSlab=pawnSample;
            if(heldOk){t.heldSlab=heldSample;t.heldPrimed=true;}
            t.primed=true;
        }
        if(now-lastBeat>=15){
            std::string live;
            for(const auto pawn:order)if(auto it=tracks.find(pawn);it!=tracks.end()){
                char cell[96];std::snprintf(cell,sizeof(cell)," | %s %.1f m/s %s",it->second.name.empty()?"?":it->second.name.c_str(),it->second.speed,bucketName[it->second.bucket]);
                live+=cell;}
            Log("heartbeat: %zu tracked | %zu marks%s",order.size(),markTimes.size(),live.c_str());
            lastBeat=now;}
        for(int i=0;i<3&&running;++i){std::this_thread::sleep_for(std::chrono::milliseconds(33));pollMark();}
    }
    auto label=[&](std::uint32_t key,char* out,std::size_t size){
        const bool remote=key&remoteKey,heldSlab=key&heldKey,mover=key&moverKey;
        char slab[16];
        if(mover)std::snprintf(slab,sizeof(slab),"comp%u",(key>>20)&0xFu);
        else std::snprintf(slab,sizeof(slab),"%s",heldSlab?"held":"pawn");
        std::snprintf(out,size,"%s %s+0x%03X",remote?"remote":"local ",slab,key&0xFFFFu);
    };
    // Bucket separation: an offset whose dominant value differs between still
    // and moving buckets is a movement-state candidate.
    struct Ranked {std::uint32_t offset;double score;std::array<std::pair<int,unsigned>,4> dominant;unsigned samples;};
    std::vector<Ranked> ranked;
    for(auto& [off,s]:stats){
        if(!s.primed)continue;
        Ranked r{};r.offset=off;unsigned total=0;
        int stillVal=-1,moveVal=-1;
        for(int b=0;b<4;++b){
            int bestV=-1;unsigned bestN=0;
            for(const auto& [v,n]:s.buckets[b])if(n>bestN){bestN=n;bestV=v;}
            r.dominant[b]={bestV,bestN};total+=bestN;
            if(b==0)stillVal=bestV;else if(bestN>=10){if(moveVal<0)moveVal=bestV;}
        }
        if(total<50)continue;
        r.samples=total;
        const bool stillVsMove=(stillVal>=0&&moveVal>=0&&stillVal!=moveVal);
        const bool separates=stillVsMove||(r.dominant[1].first>=0&&r.dominant[2].first>=0&&r.dominant[1].second>=10&&r.dominant[2].second>=10&&r.dominant[1].first!=r.dominant[2].first);
        if(!separates)continue;
        // Score: dominance purity in the populated buckets; a state byte is
        // near-constant within each bucket, a float byte is not.
        double purity=0;int used=0;
        for(int b=0;b<4;++b){unsigned sum=0;for(const auto& [v,n]:s.buckets[b])sum+=n;
            if(sum>=10){purity+=double(r.dominant[b].second)/sum;++used;}}
        r.score=used?purity/used:0;
        ranked.push_back(r);
    }
    std::sort(ranked.begin(),ranked.end(),[](const auto& a,const auto& b){return a.score>b.score;});
    Log("== movement-state candidates (dominant byte per bucket: still/walk/sprint/air, with counts) ==");
    if(ranked.empty())Log("none - no byte field separated the speed buckets. Movement state may be a bitmask, a float, or outside the slabs (e.g. on the mover component).");
    for(std::size_t i=0;i<ranked.size()&&i<30;++i){
        const auto& r=ranked[i];char name[48];label(r.offset,name,sizeof(name));
        Log("%s: still %d(%u) walk %d(%u) sprint %d(%u) air %d(%u) | purity %.2f",
            name,r.dominant[0].first,r.dominant[0].second,r.dominant[1].first,r.dominant[1].second,
            r.dominant[2].first,r.dominant[2].second,r.dominant[3].first,r.dominant[3].second,r.score);
    }
    // Mark correlation: fields that changed within +-1 s of an F8 mark far more
    // often than chance are reload-state candidates.
    struct Marked {std::uint32_t offset;unsigned markChanges,totalChanges;std::uint8_t last;};
    std::vector<Marked> marked;
    for(auto& [off,s]:stats)
        if(s.markChanges>=2&&s.markChanges*4>=s.totalChanges)marked.push_back({off,s.markChanges,s.totalChanges,s.last});
    std::sort(marked.begin(),marked.end(),[](const auto& a,const auto& b){return a.markChanges>b.markChanges;});
    Log("== reload/event candidates (changed within +-1 s of >=2 marks; changed/total | last value) ==");
    if(marked.empty())Log(markTimes.empty()?"none - no marks were given.":"none - no field correlated with the %zu marks given.",markTimes.size());
    for(std::size_t i=0;i<marked.size()&&i<30;++i){
        const auto& m=marked[i];char name[48];label(m.offset,name,sizeof(name));
        Log("%s: %u/%u | last %u",name,m.markChanges,m.totalChanges,unsigned(m.last));
    }
    return 0;
}
// --probe-movement [--seconds=N] [--players=N] (2026-12-07): looks for a copy
// of other players' positions that the game updates more often than the root
// transform. Off the view axis the root is held for 40-160 ms between leaps
// (raw-reads live tests), so a moving player is drawn in steps or, with step
// fill, overshoots when they stop. Each tracked player's pawn, every object
// the pawn points at, and the heap blocks that its mover/smoothing objects
// point at are scanned once for 3-double or 3-float vectors within 3 m of the
// root; those candidates are then sampled with the root and the camera in one
// scatter, as fast as the device allows. Reported per candidate (the label
// names the same field on every player), for moving players 15+ degrees off
// the view axis: how often it changed while the root was held, its changes per
// root change, the time between its changes, and how far its path strays from
// the root's between root updates. A fresher copy changes while the root is
// held and still follows the root's path.
static int ProbeMovementMode(int argc,char** argv){
    int seconds=120,playersWanted=6;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--seconds="))seconds=std::max(10,std::atoi(std::string(arg.substr(10)).c_str()));
        if(arg.starts_with("--players="))playersWanted=std::clamp(std::atoi(std::string(arg.substr(10)).c_str()),1,12);
    }
    VmmCloser closer;
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    Dma::MotionMemory fast;
    constexpr double Near=300.;          // cm from the root at discovery
    constexpr double Moving=100.;        // cm/s over the last root change
    constexpr double MaxStill=.3;        // s since the last root change that still counts as moving
    constexpr double MaxGap=.05;         // s between samples; longer restarts the comparison
    constexpr double OffAxis=15.;        // degrees from the view axis
    constexpr double HeldFor=.02;        // s the root must already be held (2+ game frames) for a change to count as fresher
    constexpr std::size_t MaxObjects=96,MaxBlocks=128,MaxCandidates=600;
    struct Candidate {std::string label;std::uint64_t address{};bool isFloat{},primed{},anchored{};Wardogs::Vector last{},anchor{};double changedAt{};};
    struct Track {
        std::uint64_t pawn{},root{};int rootOffset=-1;std::string name;std::vector<Candidate> candidates;
        Wardogs::Vector position{},anchor{};double time{},changedAt{},speed{};bool primed{},anchored{};
    };
    struct Stat {
        bool isFloat{};unsigned samples{},changedWhileHeld{},changes{},rootChanges{},centerSamples{},centerChanges{},strays{};
        double heldTime{},straySum{},stepSum{},distanceSum{},leadSum{};std::vector<double> gaps;std::unordered_set<std::uint64_t> players; // heldTime: s with the root held HeldFor+; leadSum: cm the root's new position missed the old root moved by the field's movement since the last root update
    };
    std::map<std::string,Stat> stats;
    Stat rootStat;
    std::unordered_map<std::uint64_t,Track> tracks;
    auto discover=[&](Track& t,const Wardogs::Vector& origin){
        t.candidates.clear();
        std::unordered_set<std::uint64_t> seen;
        auto scan=[&](const std::string& prefix,std::uint64_t address,std::size_t size){
            std::vector<std::uint8_t> bytes(size);
            for(std::size_t chunk=0;chunk<size;chunk+=0x200)
                if(!reader.ReadRaw(address+chunk,bytes.data()+chunk,std::min<std::size_t>(0x200,size-chunk)))
                    std::fill(bytes.begin()+chunk,bytes.begin()+std::min(size,chunk+0x200),std::uint8_t{0});
            auto add=[&](std::size_t offset,Wardogs::Vector v,bool isFloat){
                if(!v.Valid()||(v.x==0&&v.y==0&&v.z==0)||(v-origin).Length()>Near)return;
                if(t.candidates.size()>=MaxCandidates||!seen.insert(address+offset).second)return;
                char tail[24];std::snprintf(tail,sizeof(tail),"0x%03zX",offset);
                Candidate c;c.label=prefix+tail;c.address=address+offset;c.isFloat=isFloat;t.candidates.push_back(std::move(c));
            };
            for(std::size_t o=0;o+24<=size;o+=8){double v[3];std::memcpy(v,bytes.data()+o,24);add(o,{v[0],v[1],v[2]},false);}
            for(std::size_t o=0;o+12<=size;o+=4){float v[3];std::memcpy(v,bytes.data()+o,12);add(o,{v[0],v[1],v[2]},true);}
        };
        scan("pawn+",t.pawn,0x1400);
        std::vector<std::uint64_t> words(0x1400/8);
        for(std::size_t chunk=0;chunk<words.size();chunk+=64)
            if(!reader.ReadRaw(t.pawn+chunk*8,words.data()+chunk,64*8))std::fill(words.begin()+chunk,words.begin()+chunk+64,0);
        std::unordered_set<std::uint64_t> objects;
        for(std::size_t i=0;i<words.size()&&objects.size()<MaxObjects;++i){
            const auto p=words[i];
            if(!Wardogs::Pointer(p)||p==t.pawn||!objects.insert(p).second)continue;
            const auto klass=reader.Ptr(p+Wardogs::Offsets::UObjectClass);
            std::uint32_t id{};
            if(!Wardogs::Pointer(klass)||!reader.Read(klass+0x18,id)||!id)continue;
            const std::string cls=reader.Name(id);
            if(cls.empty())continue;
            char prefix[160];std::snprintf(prefix,sizeof(prefix),"pawn+0x%03zX(%s)+",i*8,cls.c_str());
            scan(prefix,p,0x1000);
            const auto lower=LowerStr(cls);
            bool follow=false;
            for(const char* key:{"mover","movement","smooth","network","capsule","replicat"})if(lower.find(key)!=std::string::npos)follow=true;
            if(!follow)continue;
            std::vector<std::uint64_t> inner(0x1000/8);
            for(std::size_t chunk=0;chunk<inner.size();chunk+=64)
                if(!reader.ReadRaw(p+chunk*8,inner.data()+chunk,64*8))std::fill(inner.begin()+chunk,inner.begin()+chunk+64,0);
            std::unordered_set<std::uint64_t> blocks;
            for(std::size_t j=0;j<inner.size()&&blocks.size()<MaxBlocks;++j){
                const auto q=inner[j];
                if(!Wardogs::Pointer(q)||q==p||q==t.pawn||!blocks.insert(q).second)continue;
                char second[200];std::snprintf(second,sizeof(second),"%s0x%03zX->+",prefix,j*8);
                scan(second,q,0x800);
            }
        }
        Log("%s: %zu position-like fields within %.0f m of the root",t.name.c_str(),t.candidates.size(),Near/100);
    };
    std::uint64_t cameraAddress=0;
    double lastRoster=-100,lastBeat=Seconds();
    unsigned passes=0,beatPasses=0;
    Log("Probing for position copies fresher than the root for %d s, up to %d players within 100 m.",seconds,playersWanted);
    Log("Protocol: play normally; the useful samples are other players running while they are 15+ degrees off your view center (the screen edges). Keep the overlay closed.");
    const auto deadline=Clock::now()+std::chrono::seconds(seconds);
    while(running&&Clock::now()<deadline){
        if(Seconds()-lastRoster>=3){
            lastRoster=Seconds();
            memory.Clear();
            auto frame=reader.Capture(ToolPolicy(false),true,false);
            if(frame.valid){
                cameraAddress=frame.cameraManager&&frame.cameraOffset>=0?frame.cameraManager+frame.cameraOffset:0;
                std::vector<const Wardogs::Player*> others;
                for(const auto& p:frame.players)
                    if(!p.dead&&p.pawn&&p.pawn!=frame.local.pawn&&(p.position-frame.local.position).Length()<=10000)others.push_back(&p);
                std::sort(others.begin(),others.end(),[&](const auto* a,const auto* b){
                    return (a->position-frame.local.position).Length()<(b->position-frame.local.position).Length();});
                if(int(others.size())>playersWanted)others.resize(playersWanted);
                std::unordered_set<std::uint64_t> wanted;
                for(const auto* p:others){
                    wanted.insert(p->pawn);
                    if(tracks.contains(p->pawn))continue;
                    Track t;t.pawn=p->pawn;t.name=p->name.empty()?"(unnamed)":p->name;
                    Wardogs::MotionSource source;Wardogs::Vector position;
                    if(!reader.Position(p->pawn,position,&source)||source.rootTransform<0)continue;
                    t.root=source.root;t.rootOffset=source.rootTransform;
                    discover(t,position);
                    tracks.emplace(p->pawn,std::move(t));
                }
                std::erase_if(tracks,[&](const auto& pair){return !wanted.contains(pair.first);});
            }
        }
        if(!cameraAddress||tracks.empty()){std::this_thread::sleep_for(std::chrono::milliseconds(50));continue;}
        std::vector<Wardogs::Reader::Range> ranges{{cameraAddress,0x60}};
        for(const auto& [pawn,t]:tracks){
            ranges.push_back({t.root+std::uint64_t(t.rootOffset),sizeof(Wardogs::Transform)});
            for(const auto& c:t.candidates)ranges.push_back({c.address,c.isFloat?12u:24u});
        }
        fast.Clear();
        fast.Prefetch(ranges);
        const double now=fast.sampledAt>0?fast.sampledAt:Seconds();
        ++passes;++beatPasses;
        std::array<std::uint8_t,0x60> cameraBytes{};
        if(!fast.Read(cameraAddress,cameraBytes.data(),cameraBytes.size()))continue;
        Wardogs::Vector cameraLocation,cameraRotation;
        std::memcpy(&cameraLocation,cameraBytes.data()+0x10,24);std::memcpy(&cameraRotation,cameraBytes.data()+0x28,24);
        if(!cameraLocation.Valid()||!cameraRotation.Valid(361))continue;
        constexpr double rad=3.14159265358979323846/180.;
        const double pitch=cameraRotation.x*rad,yaw=cameraRotation.y*rad;
        const Wardogs::Vector forward{std::cos(pitch)*std::cos(yaw),std::cos(pitch)*std::sin(yaw),std::sin(pitch)};
        for(auto& [pawn,t]:tracks){
            Wardogs::Transform transform{};
            if(!fast.Read(t.root+std::uint64_t(t.rootOffset),&transform,sizeof(transform))||!transform.Valid()){t.primed=false;continue;}
            const auto position=transform.translation;
            auto readCandidate=[&](const Candidate& c,Wardogs::Vector& v){
                if(c.isFloat){float f[3];if(!fast.Read(c.address,f,12))return false;v={f[0],f[1],f[2]};}
                else if(!fast.Read(c.address,&v,24))return false;
                return v.Valid();
            };
            if(!t.primed||now-t.time>MaxGap||now<=t.time){
                t.primed=true;t.anchored=false;t.position=position;t.time=now;t.changedAt=now;t.speed=0;
                for(auto& c:t.candidates){Wardogs::Vector v;c.primed=readCandidate(c,v);c.last=v;c.anchored=false;c.changedAt=0;}
                continue;
            }
            const bool rootChanged=position.x!=t.position.x||position.y!=t.position.y||position.z!=t.position.z;
            if(rootChanged){const double interval=now-t.changedAt;t.speed=interval>0?(position-t.position).Length()/interval:0;}
            const bool moving=t.speed>Moving&&now-(rootChanged?now:t.changedAt)<=MaxStill;
            const Wardogs::Vector to=position-cameraLocation;const double length=to.Length();
            const double angle=length>0?std::acos(std::clamp(to.Dot(forward)/length,-1.,1.))/rad:0;
            const bool off=angle>=OffAxis;
            const bool heldLong=!rootChanged&&now-t.changedAt>=HeldFor;
            const double step=now-t.time;
            if(moving&&off){
                ++rootStat.samples;
                if(rootChanged){++rootStat.changes;if(now-t.changedAt<.5)rootStat.gaps.push_back((now-t.changedAt)*1000);}
                else if(heldLong)rootStat.heldTime+=step;
            }
            for(auto& c:t.candidates){
                Wardogs::Vector v;
                if(!readCandidate(c,v)){c.primed=false;c.anchored=false;continue;}
                if(!c.primed){c.primed=true;c.last=v;continue;}
                const bool changed=v.x!=c.last.x||v.y!=c.last.y||v.z!=c.last.z;
                auto& s=stats[c.label];s.isFloat=c.isFloat;
                if(moving&&off){
                    ++s.samples;s.distanceSum+=(v-position).Length();
                    if(heldLong){s.heldTime+=step;if(changed)++s.changedWhileHeld;}
                    if(rootChanged)++s.rootChanges;
                    if(changed){++s.changes;if(c.changedAt>0&&now-c.changedAt<.5)s.gaps.push_back((now-c.changedAt)*1000);}
                    s.players.insert(t.pawn);
                    if(rootChanged&&c.anchored&&t.anchored){
                        const auto candidateStep=v-c.anchor,rootStep=position-t.anchor;
                        s.straySum+=(candidateStep-rootStep).Length();s.stepSum+=rootStep.Length();++s.strays;
                        // Lead: the field's value one sample BEFORE the root update.
                        s.leadSum+=(t.anchor+(c.last-c.anchor)-position).Length();
                    }
                }
                else if(moving){++s.centerSamples;if(changed)++s.centerChanges;}
                if(changed)c.changedAt=now;
                if(rootChanged){c.anchor=v;c.anchored=true;}
                c.last=v;
            }
            if(rootChanged){t.anchor=position;t.anchored=true;t.changedAt=now;}
            t.position=position;t.time=now;
        }
        if(Seconds()-lastBeat>=15){
            std::size_t candidates=0;for(const auto& [pawn,t]:tracks)candidates+=t.candidates.size();
            Log("heartbeat: %zu players, %zu fields, %.0f samples/s, off-axis moving samples so far %u, root held %.0f+ ms for %.1f s of them",
                tracks.size(),candidates,beatPasses/(Seconds()-lastBeat),rootStat.samples,HeldFor*1000,rootStat.heldTime);
            lastBeat=Seconds();beatPasses=0;
        }
    }
    auto spread=[](std::vector<double> v){
        if(v.empty())return std::string("none");
        std::sort(v.begin(),v.end());
        auto at=[&](double q){return v[std::min(v.size()-1,std::size_t(v.size()*q))];};
        char text[96];std::snprintf(text,sizeof(text),"p25 %.0f median %.0f p75 %.0f ms",at(.25),at(.5),at(.75));return std::string(text);
    };
    Log("== root transform (what the overlay reads), moving players %.0f+ deg off axis ==",OffAxis);
    Log("samples %u, root changes %u, time between changes %s, held %.0f+ ms for %.1f s in all",rootStat.samples,
        rootStat.changes,spread(rootStat.gaps).c_str(),HeldFor*1000,rootStat.heldTime);
    struct Ranked {const std::string* label;const Stat* s;double share;};
    std::vector<Ranked> ranked;
    for(const auto& [label,s]:stats)if(s.samples>=200&&s.changes>=10)ranked.push_back({&label,&s,s.heldTime>0?s.changedWhileHeld/s.heldTime:0});
    std::sort(ranked.begin(),ranked.end(),[](const auto& a,const auto& b){return a.share>b.share;});
    std::size_t fresher=0;
    for(const auto& r:ranked)if(r.share>=20&&r.s->heldTime>=1&&r.s->strays&&r.s->straySum<.5*r.s->stepSum)++fresher;
    Log("== fields that move with off-axis players, most changes while the root was held %.0f+ ms first (%zu fields; %zu look like a fresher copy: 20+ changes per held second and follow the root's path) ==",HeldFor*1000,ranked.size(),fresher);
    Log("columns: changes per second while the root was held (held seconds) | changes per root change | time between changes | path stray vs root step (avg cm per root update) | lead: where the root lands vs the field just before (avg cm; the root step is what holding misses by) | avg distance from root | players | center samples changed");
    for(std::size_t i=0;i<ranked.size()&&i<40;++i){
        const auto& s=*ranked[i].s;
        Log("%s [%s]: %.1f/s (%.1f s) | %.2f | %s | %.1f vs %.1f cm | lead %.1f cm | %.0f cm | %zu | %.0f%% of %u",ranked[i].label->c_str(),s.isFloat?"float":"double",
            ranked[i].share,s.heldTime,s.rootChanges?double(s.changes)/s.rootChanges:0.,spread(s.gaps).c_str(),
            s.strays?s.straySum/s.strays:0.,s.strays?s.stepSum/s.strays:0.,s.strays?s.leadSum/s.strays:0.,s.samples?s.distanceSum/s.samples:0.,s.players.size(),
            s.centerSamples?100.*s.centerChanges/s.centerSamples:0.,s.centerSamples);
    }
    if(ranked.empty())Log("none - no field moved with an off-axis moving player often enough to judge (need 200+ samples and 10+ changes).");
    Log("probe passes: %u",passes);
    return 0;
}
// --find-clock [--seconds=N] [--radius=M] [--actors=N] (2026-11-20): solo,
// firing-range-friendly render-time hunt. The live-match --watch-visible run
// showed no clock-like float in mesh+0x100..0xC00, so this mode stops
// guessing where the field is and matches VALUES instead:
//  Phase A (~4 s): sample the World (0x1000) and GameState (0x800) slabs and
//    find floats/doubles that rise at 1.0 per real second -> world clocks.
//  Phase B: every 200 ms, read the clocks plus the nearest actors (local pawn
//    included) and every mesh/primitive component they point at (0x1000
//    each), as floats AND doubles, and count slots whose value equals a world
//    clock (within 0.25 s, never ahead of it). Render time equals world time
//    only while the object is being drawn, so it is "fresh" while you look at
//    the object and goes stale when you look away; tick/animation timers stay
//    fresh either way. Marks: F6 on the TARGET PC toggles looking/away (F8 /
//    F9 on the dev PC also work); 1 s settling after each change.
static int FindClockMode(int argc,char** argv){
    int seconds=180,maxActors=12;double radius=60;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--seconds="))seconds=std::atoi(argv[i]+10);
        if(arg.starts_with("--radius="))radius=std::atof(argv[i]+9);
        if(arg.starts_with("--actors="))maxActors=std::clamp(std::atoi(argv[i]+9),1,40);
    }
    VmmCloser closer;
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    TargetKeys keys;const bool targetMarks=keys.Init(Dma::pid);
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    namespace O=Wardogs::Offsets;
    auto className=[&](std::uint64_t obj){
        const auto klass=reader.Ptr(obj+O::UObjectClass);
        std::uint32_t id{};
        if(!klass||!reader.Read(klass+0x18,id)||!id)return std::string();
        return reader.Name(id);
    };
    // ---- Phase A: world clocks ----
    memory.Clear();
    const auto world=reader.Ptr(base+O::GWorld);
    if(!world){Log("ERROR: GWorld unreadable.");return 1;}
    const auto gameState=reader.Ptr(world+O::WorldGameState);
    struct ClockSource {const char* label;std::uint64_t obj;std::size_t size;};
    std::vector<ClockSource> sources{{"World",world,0x1000}};
    if(gameState)sources.push_back({"GameState",gameState,0x800});
    std::vector<std::vector<std::vector<std::uint8_t>>> series(sources.size());
    std::vector<double> times;
    Log("Phase A: sampling World%s for 4 s to find world clocks...",gameState?" and GameState":"");
    for(int k=0;k<20&&running;++k){
        memory.Clear();
        times.push_back(Seconds());
        for(std::size_t s=0;s<sources.size();++s){
            std::vector<std::uint8_t> slab(sources[s].size);
            if(!reader.ReadRaw(sources[s].obj,slab.data(),slab.size()))slab.clear();
            series[s].push_back(std::move(slab));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    struct WorldClock {std::size_t source;std::size_t offset;bool isDouble;double value;};
    std::vector<WorldClock> clocks;
    auto valueAt=[](const std::vector<std::uint8_t>& slab,std::size_t off,bool dbl)->double{
        if(slab.size()<off+(dbl?8:4))return std::numeric_limits<double>::quiet_NaN();
        if(dbl){double d;std::memcpy(&d,slab.data()+off,8);return d;}
        float f;std::memcpy(&f,slab.data()+off,4);return f;
    };
    for(std::size_t s=0;s<sources.size();++s)
        for(int pass=0;pass<2;++pass){
            const bool dbl=pass==1;
            for(std::size_t off=0;off+(dbl?8:4)<=sources[s].size;off+=dbl?8:4){
                int pairs=0,good=0;double last=0;
                for(std::size_t k=1;k<times.size();++k){
                    const double a=valueAt(series[s][k-1],off,dbl),b=valueAt(series[s][k],off,dbl),dt=times[k]-times[k-1];
                    if(!std::isfinite(a)||!std::isfinite(b)||dt<0.05)continue;
                    ++pairs;const double rate=(b-a)/dt;
                    if(rate>0.9&&rate<1.1)++good;
                    last=b;
                }
                if(pairs>=10&&good>=pairs*0.85&&last>1&&last<1e7)clocks.push_back({s,off,dbl,last});
            }
        }
    if(clocks.empty()){Log("DIAGNOSIS: no float/double in World 0x0..0x1000 or GameState 0x0..0x800 rose at 1.0/s. Is the game paused or in a menu?");return 1;}
    Log("== world-clock candidates (rise 0.9-1.1 per real second) ==");
    for(std::size_t i=0;i<clocks.size()&&i<16;++i)
        Log("  %s+0x%03zX %s = %.3f",sources[clocks[i].source].label,clocks[i].offset,clocks[i].isDouble?"double":"float ",clocks[i].value);
    // Doubles first (UE5 world time is a double), at most 4 clocks matched against.
    std::stable_sort(clocks.begin(),clocks.end(),[](const auto& a,const auto& b){return a.isDouble>b.isDouble;});
    if(clocks.size()>4)clocks.resize(4);
    for(std::size_t i=0;i<clocks.size();++i)
        Log("matching against clock #%zu: %s+0x%03zX (%s)",i,sources[clocks[i].source].label,clocks[i].offset,clocks[i].isDouble?"double":"float");
    // ---- Phase B: render-time search ----
    struct Obj {std::uint64_t addr;std::size_t size;std::uint32_t cls;std::string actor;};
    std::vector<Obj> objs;
    std::vector<std::string> classNames;std::unordered_map<std::string,std::uint32_t> classIds;
    auto classId=[&](const std::string& name){
        auto it=classIds.find(name);if(it!=classIds.end())return it->second;
        const auto id=std::uint32_t(classNames.size());classNames.push_back(name);classIds[name]=id;return id;
    };
    auto discover=[&]{
        objs.clear();memory.Clear();
        auto frame=reader.Capture(ToolPolicy(false),false,false);
        const auto localPawn=frame.valid?frame.local.pawn:0;
        const auto localPos=frame.valid?frame.local.position:Wardogs::Vector{};
        std::vector<std::pair<double,std::uint64_t>> nearby;
        if(localPawn)nearby.push_back({0.,localPawn});
        const auto level=reader.Ptr(world+O::WorldPersistentLevel);
        Wardogs::Array arr{};
        if(level&&reader.Read(level+O::LevelActors,arr)&&Wardogs::Pointer(arr.data)&&arr.count>0&&arr.count<100000&&frame.valid){
            std::vector<std::uint64_t> actors(std::min(arr.count,20000));
            if(reader.ReadRaw(arr.data,actors.data(),actors.size()*8)){
                std::vector<Wardogs::Reader::Range> ranges;
                for(const auto a:actors)if(Wardogs::Pointer(a))ranges.push_back({a+O::ActorRootComponent,8});
                memory.Prefetch(ranges);ranges.clear();
                std::vector<std::pair<std::uint64_t,std::uint64_t>> roots;
                for(const auto a:actors)if(Wardogs::Pointer(a)&&a!=localPawn)if(const auto r=reader.Ptr(a+O::ActorRootComponent)){roots.push_back({a,r});ranges.push_back({r+O::SceneRelativeLocation,24});}
                memory.Prefetch(ranges);
                for(const auto& [a,r]:roots){
                    Wardogs::Vector p{};
                    if(!reader.Read(r+O::SceneRelativeLocation,p)||!p.Valid()||(p.x==0&&p.y==0&&p.z==0))continue;
                    const double d=(p-localPos).Length()/100.;
                    if(d<=radius)nearby.push_back({d,a});
                }
            }
        }
        std::sort(nearby.begin()+(localPawn?1:0),nearby.end());
        if(int(nearby.size())>maxActors+1)nearby.resize(maxActors+1);
        for(const auto& [d,a]:nearby){
            const auto actorClass=className(a);
            const std::string label=actorClass.empty()?"?":actorClass;
            objs.push_back({a,0x800,classId("actor "+label),label});
            std::array<std::uint64_t,0x1000/8> q{};
            if(!reader.ReadRaw(a,q.data(),sizeof(q)))continue;
            std::unordered_set<std::uint64_t> seen;int comps=0;std::string compList;
            for(const auto p:q){
                if(comps>=4||!Wardogs::Pointer(p)||p==a||!seen.insert(p).second)continue;
                const auto cls=className(p);
                const auto lower=LowerStr(cls);
                if(lower.find("mesh")==std::string::npos&&lower.find("primitive")==std::string::npos)continue;
                if(lower.find("asset")!=std::string::npos||lower=="skeletalmesh"||lower=="staticmesh")continue; // assets, not components
                objs.push_back({p,0x1000,classId(cls),label});++comps;compList+=" "+cls;
            }
            Log("  object: %s%s at %.0f m (0x%llX)%s%s",a==localPawn?"(local) ":"",label.c_str(),d,static_cast<unsigned long long>(a),
                comps?" | components:":"",compList.c_str());
        }
        Log("tracking %zu objects (%zu actors within %.0f m, max %d).",objs.size(),nearby.size(),radius,maxActors);
    };
    struct Stat {std::array<unsigned,3> fresh{};std::uint64_t mask{};};
    // Per-object breakdown (keyed by object address) for the final report.
    std::unordered_map<std::uint64_t,std::array<unsigned,3>> objSamples;
    std::map<std::pair<std::uint64_t,std::uint64_t>,std::array<unsigned,3>> objFresh; // (addr, slot key) -> fresh per bucket
    std::unordered_map<std::uint64_t,std::pair<std::uint64_t,std::string>> objInfo; // addr -> (cls, actor label)
    std::unordered_map<std::uint64_t,Stat> stats; // key: cls<<32 | off<<8 | dbl<<4 | clock
    std::unordered_map<std::uint32_t,std::array<unsigned,3>> classSamples;
    int mark=0;double markAt=-100;KeyEdge f6Edge,f8Edge,f9Edge;
    auto setMark=[&](int m,const char* why){
        if(m==mark)return;mark=m;markAt=Seconds();
        Log("MARK (%s): %s (t=%.1f)",why,m==1?"LOOKING at the objects":"looking AWAY",markAt);
    };
    auto pollMarks=[&]{
        if(f8Edge.Pressed((GetAsyncKeyState(VK_F8)&0x8000)!=0))setMark(1,"F8");
        if(f9Edge.Pressed((GetAsyncKeyState(VK_F9)&0x8000)!=0))setMark(2,"F9");
        const int f6=targetMarks?keys.Held(VK_F6):-1;
        if(f6>=0&&f6Edge.Pressed(f6==1))setMark(mark==1?2:1,"F6 target PC");
    };
    Log("Phase B: %d s. Look at the nearest NPCs/objects and press F6 (target PC) = LOOKING; turn fully away and press F6 again = AWAY; repeat every ~15 s.%s",
        seconds,targetMarks?"":" (target-PC keys unavailable: use F8 = looking, F9 = away on the dev PC)");
    discover();
    const auto deadline=Clock::now()+std::chrono::seconds(seconds);
    double lastDiscover=Seconds(),lastBeat=0;
    while(running&&Clock::now()<deadline){
        pollMarks();
        const double now=Seconds();
        if(now-lastDiscover>=20){lastDiscover=now;discover();}
        memory.Clear();
        std::array<double,4> W{};bool any=false;
        for(std::size_t c=0;c<clocks.size();++c){
            const auto& k=clocks[c];double v=std::numeric_limits<double>::quiet_NaN();
            if(k.isDouble){double d{};if(reader.Read(sources[k.source].obj+k.offset,d))v=d;}
            else{float f{};if(reader.Read(sources[k.source].obj+k.offset,f))v=f;}
            W[c]=v;any|=std::isfinite(v);
        }
        const int bucket=(mark&&now-markAt>=1.0)?mark:0;
        if(any)for(std::size_t i=0;i<objs.size();++i){
            const auto& o=objs[i];
            std::vector<std::uint8_t> slab(o.size);
            if(!reader.ReadRaw(o.addr,slab.data(),slab.size()))continue;
            ++classSamples[o.cls][bucket];
            ++objSamples[o.addr][bucket];objInfo[o.addr]={o.cls,o.actor};
            auto test=[&](std::size_t off,bool dbl,double v){
                if(!std::isfinite(v)||v<1)return;
                for(std::size_t c=0;c<clocks.size();++c){
                    if(!std::isfinite(W[c]))continue;
                    const double age=W[c]-v;
                    if(age>=-0.05&&age<=0.25){
                        auto& s=stats[(std::uint64_t(o.cls)<<32)|(std::uint64_t(off)<<8)|(dbl?16u:0u)|c];
                        ++s.fresh[bucket];if(i<64)s.mask|=1ull<<i;
                        if(c==0)++objFresh[{o.addr,(std::uint64_t(off)<<8)|(dbl?16u:0u)}][bucket];
                    }
                }
            };
            for(std::size_t off=0;off+4<=slab.size();off+=4){float f;std::memcpy(&f,slab.data()+off,4);test(off,false,f);}
            for(std::size_t off=0;off+8<=slab.size();off+=8){double d;std::memcpy(&d,slab.data()+off,8);test(off,true,d);}
        }
        if(now-lastBeat>=15){
            Log("heartbeat: %zu objects | %s | clock #0 = %.2f",objs.size(),mark==1?"LOOKING":mark==2?"AWAY":"unmarked",W[0]);
            lastBeat=now;}
        for(int i=0;i<5&&running;++i){std::this_thread::sleep_for(std::chrono::milliseconds(40));pollMarks();}
    }
    struct Row {std::uint64_t key;double look,away,unmarked;int objects;unsigned freshTotal;};
    std::vector<Row> rows;
    for(const auto& [key,s]:stats){
        const auto cls=std::uint32_t(key>>32);
        const auto& n=classSamples[cls];
        const unsigned total=s.fresh[0]+s.fresh[1]+s.fresh[2];
        if(total<5)continue;
        auto rate=[&](int b){return n[b]?double(s.fresh[b])/n[b]:-1.;};
        rows.push_back({key,rate(1),rate(2),rate(0),int(std::popcount(s.mask)),total});
    }
    // Render-time candidates first: fresh while looking, stale while away.
    std::sort(rows.begin(),rows.end(),[](const Row& a,const Row& b){
        const double sa=(a.look>=0&&a.away>=0)?a.look-a.away:-1,sb=(b.look>=0&&b.away>=0)?b.look-b.away:-1;
        if(sa!=sb)return sa>sb;return a.freshTotal>b.freshTotal;});
    auto describe=[&](const Row& r){
        const auto cls=std::uint32_t(r.key>>32);const auto off=(r.key>>8)&0xFFFFFF;const bool dbl=(r.key>>4)&1;const auto c=r.key&0xF;
        char buf[256];
        std::snprintf(buf,sizeof(buf),"%s+0x%03llX %s clock#%llu | fresh: looking %s away %s unmarked %s | objects %d | hits %u",
            classNames[cls].c_str(),static_cast<unsigned long long>(off),dbl?"double":"float ",static_cast<unsigned long long>(c),
            r.look<0?"  -  ":(std::to_string(int(r.look*100))+"%").c_str(),r.away<0?"  -  ":(std::to_string(int(r.away*100))+"%").c_str(),
            r.unmarked<0?"  -  ":(std::to_string(int(r.unmarked*100))+"%").c_str(),r.objects,r.freshTotal);
        return std::string(buf);
    };
    Log("== slots equal to a world clock (sorted: fresh while LOOKING minus fresh while AWAY) ==");
    if(rows.empty())Log("none - no slot in the tracked actors/components ever matched a world clock.");
    for(std::size_t i=0;i<rows.size()&&i<40;++i)Log("%s",describe(rows[i]).c_str());
    // Per-object breakdown of the busiest clock-#0 slots: which actual
    // object (e.g. which of the local character's meshes) was fresh when.
    std::vector<const Row*> top;
    for(const auto& r:rows)if((r.key&0xF)==0&&top.size()<6)top.push_back(&r);
    for(const auto* r:top){
        const auto cls=std::uint32_t(r->key>>32);const auto slot=r->key&0xFFFFFFFFull&~0xFull;
        Log("-- per object: %s+0x%03llX %s --",classNames[cls].c_str(),static_cast<unsigned long long>(slot>>8),(slot&16)?"double":"float");
        for(const auto& [addr,info]:objInfo){
            if(info.first!=cls)continue;
            const auto& n=objSamples[addr];
            const auto it=objFresh.find({addr,slot});
            const std::array<unsigned,3> fr=it==objFresh.end()?std::array<unsigned,3>{}:it->second;
            auto pct=[&](int b){return n[b]?int(100.*fr[b]/n[b]):-1;};
            Log("   0x%llX (%s): looking %d%% away %d%% unmarked %d%% (samples %u/%u/%u)",static_cast<unsigned long long>(addr),info.second.c_str(),
                pct(1),pct(2),pct(0),n[1],n[2],n[0]);
        }
    }
    Log("Read: a render-time field is fresh ~100%% while LOOKING and ~0%% while AWAY; a tick/animation timer is fresh in both.");
    return 0;
}
// --check-render [--seconds=N] [--players=N] [--focus=name] [--scenes=f6|off]
// (2026-11-20): marks-free validation of the render-time stamps on OTHER
// players. Every 200 ms it reads the world clock (World+0x180, double) and,
// for the tracked players, mesh+0x35C (LastRenderTimeOnScreen, confirmed
// 2026-11-20), mesh+0x358 (LastRenderTime, any pass incl. shadows) and
// actor+0x1A0 (actor-level stamp). Ground truth for the generic run comes
// from our own camera: a player clearly OUTSIDE the view cannot be on screen;
// one clearly INSIDE is on screen unless something blocks them (near-edge
// samples excluded).
// Co-op mode: --focus=<friend> tracks only that player (any team) and turns
// on F6 scenarios (TARGET PC key; first F6 starts scenario 1, next F6 ends
// it, and so on; 1 s settling after each start). The report then adds a
// per-scenario table — fresh rates in/out of view, stamp age, distance — so
// each scenario of the co-op plan answers its own question.
static int CheckRenderMode(int argc,char** argv){
    int seconds=180,playersWanted=12,scenesArg=-1;std::string focus;bool csvOn=true;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--seconds="))seconds=std::atoi(argv[i]+10);
        if(arg.starts_with("--players="))playersWanted=std::clamp(std::atoi(argv[i]+10),1,40);
        if(arg.starts_with("--focus="))focus=std::string(arg.substr(8));
        if(arg=="--scenes=f6")scenesArg=1;
        if(arg=="--scenes=off")scenesArg=0;
        if(arg=="--csv=off")csvOn=false;
    }
    const bool scenes=scenesArg<0?!focus.empty():scenesArg==1;
    constexpr std::uint64_t worldClockOff=0x180;
    struct Field {const char* label;bool onActor;std::uint64_t offset;};
    static constexpr Field fields[3]={{"mesh+0x358 (any pass)",false,0x358},{"mesh+0x35C (on screen)",false,0x35C},{"actor+0x1A0",true,0x1A0}};
    VmmCloser closer;
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    TargetKeys keys;
    if(scenes&&!keys.Init(Dma::pid)){Log("ERROR: F6 scenarios need the target-PC key array. Rerun with --scenes=off.");return 1;}
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    namespace O=Wardogs::Offsets;
    struct Track {std::uint64_t pawn{},mesh{};std::string name;};
    std::vector<Track> tracked;
    std::uint64_t camManager=0;int camOffset=-1;
    // stats[field][view 0 in / 1 out][band 0..3] = {fresh,total}
    std::array<std::array<std::array<std::array<unsigned,2>,4>,2>,3> stats{};
    std::array<std::vector<float>,3> freshAges; // ages of fresh in-view samples
    unsigned edgeSkipped=0,unreadable=0;
    struct Scene {
        int id{};double start{},end{};
        std::array<unsigned,3> samples{};                 // in / out / edge
        std::array<std::array<unsigned,2>,3> fresh{};    // [field][view]
        std::vector<float> age35C,distance;
    };
    std::vector<Scene> sceneLog;bool inScene=false;double sceneStart=0;KeyEdge f6Edge;
    CsvFile csv;
    if(csvOn&&(csv.f=OpenCsv("render")))std::fprintf(csv.f,"t,scene,pawn,name,distance_m,view,screen_x,screen_y,world,age_358,age_35C,age_1A0\n");
    auto band=[](double m){return m<50?0:m<150?1:m<300?2:3;};
    static constexpr const char* bandName[4]={"<50 m","50-150 m","150-300 m","300+ m"};
    double lastDistance=-1,lastAge=std::numeric_limits<double>::quiet_NaN();int lastView=-1;
    auto pollKeys=[&]{
        if(!scenes)return;
        const int f6=keys.Held(VK_F6);
        if(f6<0||!f6Edge.Pressed(f6==1))return;
        const double now=Seconds();
        if(!inScene){
            inScene=true;sceneStart=now;Scene s{};s.id=int(sceneLog.size())+1;s.start=now;sceneLog.push_back(std::move(s));
            Log("SCENARIO %d START (t=%.1f) | friend %.0f m",sceneLog.back().id,now,lastDistance);
        }else{
            inScene=false;auto& s=sceneLog.back();s.end=now;
            Log("SCENARIO %d END (%.1f s) | samples in view %u, out of view %u",s.id,now-s.start,s.samples[0],s.samples[1]);
        }
    };
    if(focus.empty())Log("Checking render stamps against our own camera for %d s on the nearest %d players. Just play; no keys needed.",seconds,playersWanted);
    else Log("Co-op check for %d s on '%s' (any team).%s",seconds,focus.c_str(),
        scenes?" F6 on the TARGET PC starts a scenario, F6 again ends it. Heartbeat shows the friend's live distance and stamp age.":"");
    const auto deadline=Clock::now()+std::chrono::seconds(seconds);
    double lastRoster=-100,lastBeat=0;
    constexpr double W=1920,H=1080,margin=0.10;
    const std::string needle=LowerStr(focus);
    while(running&&Clock::now()<deadline){
        pollKeys();
        const double now=Seconds();
        memory.Clear();
        if(now-lastRoster>=2){
            lastRoster=now;
            auto frame=reader.Capture(ToolPolicy(false),true,false);
            if(frame.valid){
                camManager=frame.cameraManager;camOffset=frame.cameraOffset;
                std::vector<const Wardogs::Player*> others;
                for(const auto& p:frame.players){
                    if(p.dead||!p.pawn||!p.mesh)continue;
                    if(!needle.empty()&&(p.name.empty()||LowerStr(p.name).find(needle)==std::string::npos))continue;
                    others.push_back(&p);
                }
                std::sort(others.begin(),others.end(),[&](const auto* a,const auto* b){
                    return (a->position-frame.local.position).Length()<(b->position-frame.local.position).Length();});
                if(int(others.size())>playersWanted)others.resize(playersWanted);
                if(!needle.empty()&&!others.empty()&&(tracked.empty()||tracked.front().pawn!=others.front()->pawn))
                    Log("tracking %s (pawn 0x%llX, mesh 0x%llX)",others.front()->name.c_str(),
                        static_cast<unsigned long long>(others.front()->pawn),static_cast<unsigned long long>(others.front()->mesh));
                tracked.clear();
                for(const auto* p:others)tracked.push_back({p->pawn,p->mesh,p->name});
            }else if(now-lastBeat>=5){Log("waiting: %s",frame.status.c_str());lastBeat=now;}
        }
        const auto world=reader.Ptr(base+O::GWorld);
        double worldTime{};
        std::array<std::uint8_t,0x60> cam{};
        if(!world||!reader.Read(world+worldClockOff,worldTime)||!std::isfinite(worldTime)||worldTime<=0||
           !camManager||camOffset<0||!reader.Read(camManager+std::uint64_t(camOffset),cam)){
            for(int i=0;i<5&&running;++i){std::this_thread::sleep_for(std::chrono::milliseconds(40));pollKeys();}
            continue;
        }
        Wardogs::Camera camera{};
        std::memcpy(&camera.location,cam.data()+0x10,24);std::memcpy(&camera.rotation,cam.data()+0x28,24);std::memcpy(&camera.fov,cam.data()+0x40,4);
        const Wardogs::ProjectionContext projection(camera,W,H);
        Scene* scene=(scenes&&inScene&&now-sceneStart>=1.0&&!sceneLog.empty())?&sceneLog.back():nullptr;
        for(const auto& t:tracked){
            Wardogs::Vector pos{};
            if(!reader.Position(t.pawn,pos)){++unreadable;continue;}
            const auto center=pos+Wardogs::Vector{0,0,40}; // mid-body
            double x{},y{};
            const bool projected=projection.Project(center,x,y);
            int view;
            if(!projected||x<-W*margin||x>W*(1+margin)||y<-H*margin||y>H*(1+margin))view=1; // clearly outside
            else if(x>W*margin&&x<W*(1-margin)&&y>H*margin&&y<H*(1-margin))view=0;     // clearly inside
            else view=2;                                                                  // near the edge
            const double meters=(pos-camera.location).Length()/100.;
            std::array<double,3> age{};
            for(int f=0;f<3;++f){
                float v{};const auto obj=fields[f].onActor?t.pawn:t.mesh;
                age[f]=reader.Read(obj+fields[f].offset,v)&&std::isfinite(v)&&v>0?worldTime-double(v):std::numeric_limits<double>::quiet_NaN();
            }
            if(&t==&tracked.front()){lastDistance=meters;lastAge=age[1];lastView=view;}
            if(scene){
                ++scene->samples[view];
                if(std::isfinite(age[1]))scene->age35C.push_back(float(age[1]));
                scene->distance.push_back(float(meters));
                if(view<2)for(int f=0;f<3;++f)if(std::isfinite(age[f])&&age[f]>=-0.05&&age[f]<=0.25)++scene->fresh[f][view];
            }
            if(csv.f)std::fprintf(csv.f,"%.3f,%d,0x%llX,%s,%.1f,%s,%.0f,%.0f,%.3f,%.3f,%.3f,%.3f\n",now,scene?scene->id:0,static_cast<unsigned long long>(t.pawn),
                t.name.c_str(),meters,view==0?"in":view==1?"out":"edge",projected?x:-1.,projected?y:-1.,worldTime,age[0],age[1],age[2]);
            if(view==2){++edgeSkipped;continue;}
            for(int f=0;f<3;++f){
                if(!std::isfinite(age[f]))continue;
                auto& s=stats[f][view][band(meters)];
                ++s[1];
                if(age[f]>=-0.05&&age[f]<=0.25){++s[0];if(view==0)freshAges[f].push_back(float(age[f]));}
            }
        }
        if(now-lastBeat>=15){
            if(!needle.empty()){
                const char* sc=!scenes?"":inScene?" | in scenario":" | between scenarios";
                if(tracked.empty())Log("heartbeat: '%s' not in the roster%s",focus.c_str(),sc);
                else Log("heartbeat: %s %.0f m | %s | on-screen stamp age %.2f s (%s)%s",tracked.front().name.c_str(),lastDistance,
                    lastView==0?"IN view":lastView==1?"OUT of view":"near edge",lastAge,
                    std::isfinite(lastAge)&&lastAge<=0.25?"FRESH":"stale",sc);
            }else{
                unsigned in=0,out=0;for(int b=0;b<4;++b){in+=stats[1][0][b][1];out+=stats[1][1][b][1];}
                Log("heartbeat: %zu tracked | samples in view %u / out of view %u | world %.1f",tracked.size(),in,out,worldTime);
            }
            lastBeat=now;}
        for(int i=0;i<5&&running;++i){std::this_thread::sleep_for(std::chrono::milliseconds(40));pollKeys();}
    }
    if(inScene&&!sceneLog.empty()){sceneLog.back().end=Seconds();Log("SCENARIO %d still open at exit; closed.",sceneLog.back().id);}
    Log("== render stamps vs our camera (fresh = stamp within 0.25 s of world time) ==");
    for(int f=0;f<3;++f){
        Log("%s:",fields[f].label);
        for(int view=0;view<2;++view){
            std::string line;unsigned fr=0,tot=0;
            for(int b=0;b<4;++b){
                const auto& s=stats[f][view][b];fr+=s[0];tot+=s[1];
                char cell[48];
                if(s[1])std::snprintf(cell,sizeof(cell)," | %s %d%% (%u)",bandName[b],int(100.*s[0]/s[1]),s[1]);
                else std::snprintf(cell,sizeof(cell)," | %s -",bandName[b]);
                line+=cell;
            }
            Log("  %s view: fresh %d%% of %u%s",view?"OUT of":"IN    ",tot?int(100.*fr/tot):-1,tot,line.c_str());
        }
        auto& a=freshAges[f];
        if(!a.empty()){
            std::sort(a.begin(),a.end());
            Log("  stamp age while fresh in view: median %.3f s | p95 %.3f s | max %.3f s",a[a.size()/2],a[std::min(a.size()-1,a.size()*95/100)],a.back());
        }
    }
    Log("excluded near the screen edge: %u | unreadable positions: %u",edgeSkipped,unreadable);
    if(!sceneLog.empty()){
        Log("== per scenario (fresh = age <= 0.25 s; samples counted from 1 s after F6) ==");
        Log("  #  | dur  | dist med | IN view: n  0x35C  0x358  0x1A0 | OUT: n  0x35C | edge | 0x35C age median / p90");
        auto pct=[](unsigned a,unsigned b){return b?int(100.*a/b):-1;};
        for(auto& s:sceneLog){
            std::sort(s.distance.begin(),s.distance.end());std::sort(s.age35C.begin(),s.age35C.end());
            const float dist=s.distance.empty()?-1.f:s.distance[s.distance.size()/2];
            const float ageMed=s.age35C.empty()?-1.f:s.age35C[s.age35C.size()/2];
            const float age90=s.age35C.empty()?-1.f:s.age35C[std::min(s.age35C.size()-1,s.age35C.size()*9/10)];
            Log("  %-2d | %4.0fs | %6.0f m | %4u  %4d%%  %4d%%  %4d%% | %4u  %4d%% | %4u | %.2f / %.2f s",
                s.id,s.end-s.start,dist,s.samples[0],pct(s.fresh[1][0],s.samples[0]),pct(s.fresh[0][0],s.samples[0]),pct(s.fresh[2][0],s.samples[0]),
                s.samples[1],pct(s.fresh[1][1],s.samples[1]),s.samples[2],ageMed,age90);
        }
        Log("  (-1%% = no samples in that view class)");
    }
    Log("Read: an on-screen stamp must be ~0%% fresh OUT of view. IN view it is high when the player is actually drawn; low IN view = occluded or culled.");
    return 0;
}
// --probe-life [--seconds=N]: checks the pawn-side life-tag fallback
// (Offsets::PawnLifeTag, pawn+0x80C — the same address as the start of
// FWDCharacterVitalityState, never verified as a tag) against the
// live-verified PlayerState life tag (state+0x6C4) for the local player and
// every roster player, once per second. Logs each player's first reading and
// every change, then tallies (PlayerState tag | pawn+0x80C) pairs. Verdict:
// the fallback is real only if pawn+0x80C decodes to the SAME vitality tag
// as the PlayerState in every state seen (alive, critical, dead).
// --life-tags [--index=0x<id>] [--radius=N]: decode the name ids around a
// vitality tag id and list every State.Player.Vitality.* name found. Works
// from the main menu (the name pool is loaded before any match). Confirms the
// overlay's neighbor search (Reader::LearnLifeNeighbors, +-64 ids) reaches the
// Critical and Dead tags from the Alive one on this build.
static int LifeTagsMode(int argc,char** argv){
    std::uint32_t center=0x21E69,radius=512;
    for(int i=2;i<argc;++i){
        const std::string_view a(argv[i]);
        if(a.starts_with("--index="))center=static_cast<std::uint32_t>(std::strtoull(argv[i]+8,nullptr,0));
        if(a.starts_with("--radius="))radius=static_cast<std::uint32_t>(std::strtoul(argv[i]+9,nullptr,0));
    }
    VmmCloser closer;
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);});
    const std::uint32_t block=center&~0xFFFFu,low=center&0xFFFF;
    const std::uint32_t first=low>radius?low-radius:0,last=std::min<std::uint32_t>(low+radius,0xFFFF);
    Log("Decoding name ids 0x%X..0x%X around 0x%X.",block|first,block|last,center);
    std::map<std::string,std::uint32_t> found;int decoded=0;
    for(std::uint32_t offset=first;offset<=last&&running;++offset){
        const std::uint32_t id=block|offset;
        const auto name=reader.Name(id);
        if(name.empty())continue;
        ++decoded;
        if(name.starts_with("State.Player.Vitality")){found[name]=id;Log("  0x%X  %s  (%+d from 0x%X)",id,name.c_str(),int(id)-int(center),center);}
    }
    Log("%d of %u ids decoded to a name.",decoded,last-first+1);
    const char* wanted[]={"State.Player.Vitality.Alive","State.Player.Vitality.Critical","State.Player.Vitality.Dead"};
    bool all=true;
    for(auto name:wanted)if(!found.contains(name)){all=false;Log("MISSING: %s within +-%u of 0x%X",name,radius,center);}
    if(all){
        const auto alive=found[wanted[0]];
        const auto reach=std::max(std::abs(int(found[wanted[1]])-int(alive)),std::abs(int(found[wanted[2]])-int(alive)));
        Log("%s: Critical and Dead are within %d ids of Alive (overlay searches +-64).",reach<=64?"PASS":"FAIL",reach);
        return reach<=64?0:2;
    }
    return 2;
}

// --watch-pose [--seconds=N] [--players=N] [--range=M]: the downed-skeleton
// snap-back hunt (roadmap Bugs). The overlay poses each player from the first
// plausible bone array among mesh+0xA18/0x630/0x620 (0x620/0x630 look like a
// double-buffered pair). This samples all three side by side on the nearest
// players at ~60 Hz and reports, per array: how often it is readable, how often
// its pelvis changes, its data-pointer swaps, whether it disagrees with the
// others, and whether it shows an upright pose (head over pelvis) in each life
// state. A downed player whose array still shows an upright pose is the stale
// standing skeleton. Any life-tag change (a down, revive or death) is logged as
// an event with all three arrays at 10 Hz for 3 s. Works on alive players too:
// an array that stalls while the others move is suspect without anyone downed.
static int WatchPoseMode(int argc,char** argv){
    int seconds=180,maxPlayers=6;double range=150;
    for(int i=2;i<argc;++i){
        const std::string_view a(argv[i]);
        if(a.starts_with("--seconds="))seconds=std::atoi(argv[i]+10);
        if(a.starts_with("--players="))maxPlayers=std::max(1,std::atoi(argv[i]+10));
        if(a.starts_with("--range="))range=std::atof(argv[i]+8);
    }
    VmmCloser closer;
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    constexpr std::array<std::uint64_t,3> offsets{0xA18,0x630,0x620};
    constexpr const char* lifeNames[]={"alive","downed","dead","unknown"};
    struct Copy {std::uint64_t data{};int count{};Wardogs::Vector pelvisLocal{},headLocal{},pelvis{},head{};bool ok{},reference{};const char* why="";double distance{};};
    struct Stat {
        long samples{},ok{},changed{},frozen{},pointerSwaps{},upright{},flat{},divergent{},reference{};
        double headOverPelvis{};
    };
    struct Track {
        Wardogs::Player p;int pelvis=-1,head=-1;bool haveRoot{};Wardogs::Vector lastRoot{};
        std::array<Copy,3> last{};std::uint32_t lifeId{};int lifeKind=-1;
        std::array<std::array<Stat,3>,4> stat{}; // [life kind or 3 unknown][array]
        std::array<std::map<std::string,long>,3> why{};int firstKind=-1;std::uint64_t firstMesh{};
        double eventUntil=-1,eventNextLog=0;
    };
    std::unordered_map<std::uint64_t,Track> tracks;
    std::array<std::uint32_t,3> lifeTags{};
    auto kindOf=[&](std::uint32_t id){for(int k=0;k<3;++k)if(id&&lifeTags[k]==id)return k;return 3;};
    Log("Watching bone arrays 0xA18 / 0x630 / 0x620 on the %d nearest players within %.0f m for %d s. Life changes are logged as events.",maxPlayers,range,seconds);
    const double start=Seconds();
    double nextRoster=0,nextSummary=start+20,lastWait=0;long sampleCount=0;Wardogs::Vector localPos{};
    auto summary=[&](const char* title){
        Log("== %s: %ld samples (%.0f/s), %zu players tracked; tag ids alive %x downed %x dead %x",title,sampleCount,sampleCount/std::max(1.,Seconds()-start),tracks.size(),lifeTags[0],lifeTags[1],lifeTags[2]);
        for(int k=0;k<4;++k){
            std::array<Stat,3> sum{};
            for(const auto& [pawn,t]:tracks)for(int o=0;o<3;++o){
                const auto& s=t.stat[k][o];auto& d=sum[o];
                d.samples+=s.samples;d.ok+=s.ok;d.changed+=s.changed;d.frozen+=s.frozen;d.pointerSwaps+=s.pointerSwaps;
                d.upright+=s.upright;d.flat+=s.flat;d.reference+=s.reference;d.divergent+=s.divergent;d.headOverPelvis+=s.headOverPelvis;
            }
            if(!sum[0].samples)continue;
            for(int o=0;o<3;++o){
                const auto& d=sum[o];
                Log("  %-7s 0x%03llX: readable %5.1f%% | pelvis changed %5.1f%% of samples, frozen while root moved %ld | pointer swaps %ld | upright %ld flat %ld (head over pelvis avg %.0f cm) | reference pose %ld | >30 cm off the other arrays %ld",
                    lifeNames[k],static_cast<unsigned long long>(offsets[o]),100.*d.ok/std::max(1L,d.samples),100.*d.changed/std::max(1L,d.ok),d.frozen,d.pointerSwaps,
                    d.upright,d.flat,d.ok?d.headOverPelvis/d.ok:0.,d.reference,d.divergent);
            }
        }
        for(const auto& [pawn,t]:tracks){
            std::string text;
            for(int o=0;o<3;++o){
                long n=0,ok=0;for(int k=0;k<4;++k){n+=t.stat[k][o].samples;ok+=t.stat[k][o].ok;}
                char b[96];std::snprintf(b,sizeof b," | 0x%03llX %ld/%ld",static_cast<unsigned long long>(offsets[o]),ok,n);text+=b;
                for(const auto& [why,count]:t.why[o]){char w[80];std::snprintf(w,sizeof w," %s:%ld",why.c_str(),count);text+=w;}
            }
            Log("  player %s (%s, now %s, array 0x%X)%s",t.p.name.empty()?"?":t.p.name.c_str(),lifeNames[t.firstKind<0?3:t.firstKind],lifeNames[t.lifeKind],t.p.motion?t.p.motion->poseOffset:-1,text.c_str());
        }
        std::map<int,int> picks;
        for(const auto& [pawn,t]:tracks)if(t.p.motion)++picks[t.p.motion->poseOffset];
        std::string text;for(auto [o,n]:picks){char b[48];std::snprintf(b,sizeof b," 0x%X: %d",o,n);text+=b;}
        Log("  overlay's chosen array per tracked player:%s",text.c_str());
    };
    while(running&&Seconds()-start<seconds){
        const double now=Seconds();
        if(now>=nextRoster){
            nextRoster=now+3;
            memory.Clear();
            const auto frame=reader.Capture(ToolPolicy(true),true,false);
            if(!frame.valid){if(now-lastWait>=5){Log("waiting: %s",frame.status.c_str());lastWait=now;}std::this_thread::sleep_for(std::chrono::milliseconds(200));nextRoster=0;continue;}
            lifeTags=frame.lifeTags;localPos=frame.local.position;
            std::vector<const Wardogs::Player*> nearby;
            for(const auto& p:frame.players){
                if(!p.motion||!p.mesh||p.motion->componentTransform<0)continue;
                const double d=(p.position-frame.local.position).Length()/100;
                if(d<=range)nearby.push_back(&p);
            }
            std::sort(nearby.begin(),nearby.end(),[&](auto a,auto b){return (a->position-frame.local.position).Length()<(b->position-frame.local.position).Length();});
            if(int(nearby.size())>maxPlayers)nearby.resize(maxPlayers);
            std::unordered_set<std::uint64_t> keep;
            for(auto p:nearby){
                keep.insert(p->pawn);
                auto& t=tracks[p->pawn];
                const bool known=t.p.pawn==p->pawn;
                if(known&&t.p.mesh&&p->mesh!=t.p.mesh)Log("%s: mesh changed %llx -> %llx (%s)",p->name.c_str(),(unsigned long long)t.p.mesh,(unsigned long long)p->mesh,lifeNames[kindOf(p->lifeId)]);
                if(!known){t.firstKind=kindOf(p->lifeId);t.firstMesh=p->mesh;}
                t.p=*p;
                const auto& sel=p->motion->poseOffset>=0?p->motion->selected:Wardogs::FallbackBones;
                t.pelvis=sel[5];t.head=sel[0];
                if(!known){t.lifeId=p->lifeId;t.lifeKind=kindOf(p->lifeId);
                    Log("tracking %s at %.0f m (%s), overlay array 0x%X",p->name.empty()?"?":p->name.c_str(),(p->position-frame.local.position).Length()/100,lifeNames[t.lifeKind],p->motion->poseOffset);}
            }
            for(auto it=tracks.begin();it!=tracks.end();)if(!keep.contains(it->first)&&it->second.eventUntil<now)it->second.p.mesh=0,++it;else ++it;
        }
        memory.Clear();
        std::vector<Wardogs::Reader::Range> ranges;
        for(auto& [pawn,t]:tracks){
            if(!t.p.mesh)continue;
            ranges.push_back({t.p.mesh+std::uint64_t(t.p.motion->componentTransform),sizeof(Wardogs::Transform)});
            for(auto o:offsets)ranges.push_back({t.p.mesh+o,sizeof(Wardogs::Array)});
            if(t.p.lifeAddress)ranges.push_back({t.p.lifeAddress,4});
            if(t.p.motion->root)ranges.push_back({t.p.motion->root,0x280});
        }
        memory.Prefetch(ranges);ranges.clear();
        struct Pending {Track* t;std::array<Wardogs::Array,3> headers{};Wardogs::Transform component{};bool componentOk{};Wardogs::Vector root{};bool rootOk{};std::uint32_t life{};};
        std::vector<Pending> pending;
        for(auto& [pawn,t]:tracks){
            if(!t.p.mesh)continue;
            Pending q{&t};
            q.componentOk=reader.Read(t.p.mesh+std::uint64_t(t.p.motion->componentTransform),q.component)&&q.component.Valid();
            for(int o=0;o<3;++o){
                reader.Read(t.p.mesh+offsets[o],q.headers[o]);
                const auto& h=q.headers[o];
                if(Wardogs::Pointer(h.data)&&h.count>std::max(t.pelvis,t.head)&&h.count<=2048&&h.capacity>=h.count){
                    ranges.push_back({h.data+std::uint64_t(t.pelvis)*sizeof(Wardogs::Transform),sizeof(Wardogs::Transform)});
                    ranges.push_back({h.data+std::uint64_t(t.head)*sizeof(Wardogs::Transform),sizeof(Wardogs::Transform)});
                }
            }
            if(t.p.lifeAddress)reader.Read(t.p.lifeAddress,q.life);
            Wardogs::MotionSource source=*t.p.motion;
            q.rootOk=reader.Position(t.p.pawn,q.root,&source);
            pending.push_back(q);
        }
        memory.Prefetch(ranges);
        const double sampleAt=Seconds();
        for(auto& q:pending){
            auto& t=*q.t;
            if(q.life&&q.life!=t.lifeId){
                const int was=kindOf(t.lifeId),is=kindOf(q.life);
                Log("EVENT %s: life %s -> %s (tag %x -> %x) at %.0f m from you, overlay array 0x%X",t.p.name.empty()?"?":t.p.name.c_str(),lifeNames[was],lifeNames[is],t.lifeId,q.life,q.rootOk?(q.root-localPos).Length()/100:0.,t.p.motion->poseOffset);
                t.lifeId=q.life;t.lifeKind=is;t.eventUntil=sampleAt+3;t.eventNextLog=0;
            }
            std::array<Copy,3> now{};
            for(int o=0;o<3;++o){
                const auto& h=q.headers[o];auto& c=now[o];c.data=h.data;c.count=h.count;
                if(!q.componentOk){c.why="no component transform";continue;}
                if(!Wardogs::Pointer(h.data)){c.why=h.count?"null data":"empty header";continue;}
                if(h.count<=std::max(t.pelvis,t.head)||h.count>2048){c.why="count out of range";continue;}
                Wardogs::Transform pelvis{},head{};
                if(!reader.Read(h.data+std::uint64_t(t.pelvis)*sizeof(Wardogs::Transform),pelvis)||!pelvis.Valid()){c.why="pelvis unread/invalid";continue;}
                if(!reader.Read(h.data+std::uint64_t(t.head)*sizeof(Wardogs::Transform),head)||!head.Valid()){c.why="head unread/invalid";continue;}
                c.pelvisLocal=pelvis.translation;c.headLocal=head.translation;c.pelvis=q.component.Apply(pelvis.translation);c.head=q.component.Apply(head.translation);
                if(!c.pelvis.Valid()||!c.head.Valid()){c.why="bad world point";continue;}
                c.distance=q.rootOk?(c.pelvis-q.root).Length():0;
                if(c.distance>=400){c.why="pelvis >4 m from root";continue;}
                c.ok=true;
                const auto& m=*t.p.motion;
                c.reference=m.hasReference&&(c.pelvisLocal-m.reference[5]).Length()<=1&&(c.headLocal-m.reference[0]).Length()<=1;
            }
            const bool rootMoved=q.rootOk&&t.haveRoot&&(q.root-t.lastRoot).Length()>2;
            auto& stats=t.stat[t.lifeKind];
            for(int o=0;o<3;++o){
                auto& s=stats[o];const auto& c=now[o];const auto& l=t.last[o];
                ++s.samples;if(!c.ok){++t.why[o][c.why];continue;}++s.ok;
                if(l.ok&&(c.pelvisLocal-l.pelvisLocal).Length()>.5)++s.changed;
                else if(l.ok&&rootMoved)++s.frozen;
                if(l.data&&c.data!=l.data)++s.pointerSwaps;
                const double dz=c.head.z-c.pelvis.z;s.headOverPelvis+=dz;
                if(dz>40)++s.upright;else if(dz<25)++s.flat;
                if(c.reference)++s.reference;
                for(int other=0;other<3;++other)if(other!=o&&now[other].ok&&(now[other].pelvis-c.pelvis).Length()>30){++s.divergent;break;}
            }
            if(t.eventUntil>=sampleAt&&sampleAt>=t.eventNextLog){
                t.eventNextLog=sampleAt+.1;
                std::string text;
                for(int o=0;o<3;++o){
                    char b[128];const auto& c=now[o];
                    if(c.ok)std::snprintf(b,sizeof b," | 0x%03llX pelvis %+4.0f head %+4.0f cm vs root%s",static_cast<unsigned long long>(offsets[o]),c.pelvis.z-q.root.z,c.head.z-q.root.z,c.reference?" REFERENCE POSE":t.last[o].data&&c.data!=t.last[o].data?" (swapped)":"");
                    else std::snprintf(b,sizeof b," | 0x%03llX unreadable: %s (count %d, %.0f cm)",static_cast<unsigned long long>(offsets[o]),c.why,c.count,c.distance);
                    text+=b;
                }
                Log("  %s %+.1f s%s",t.p.name.empty()?"?":t.p.name.c_str(),3-(t.eventUntil-sampleAt),text.c_str());
            }
            t.last=now;if(q.rootOk){t.lastRoot=q.root;t.haveRoot=true;}
        }
        ++sampleCount;
        if(Seconds()>=nextSummary){summary("summary");nextSummary=Seconds()+20;}
        const double spent=Seconds()-now;
        if(spent<1./60)std::this_thread::sleep_for(std::chrono::duration<double>(1./60-spent));
    }
    summary("final");
    return 0;
}

// --find-pose-index [--seconds=N] [--players=N] [--range=M]: the downed
// flicker (roadmap Bugs, live 2026-12-09: about 7% of downed poses on the
// 0x630 bone array left the pose before by up to 175 cm for one read and came
// back; alive players almost never). 0x620/0x630 look like the engine's
// double-buffered component-space transforms, with an index saying which one
// is current for reading. This samples mesh+0x600..0xC00 and both arrays on
// the nearest players, keeps every 4-byte field that only ever holds 0 or 1,
// and counts one-read flickers when the pose is taken from 0x630, from 0x620,
// or from the array each candidate field points at (0 -> 0x620 or 0 -> 0x630).
// The current-buffer index is the field whose pick removes the flickers.
static int FindPoseIndexMode(int argc,char** argv){
    int seconds=120,maxPlayers=8;double range=150;
    for(int i=2;i<argc;++i){
        const std::string_view a(argv[i]);
        if(a.starts_with("--seconds="))seconds=std::atoi(argv[i]+10);
        if(a.starts_with("--players="))maxPlayers=std::max(1,std::atoi(argv[i]+10));
        if(a.starts_with("--range="))range=std::atof(argv[i]+8);
    }
    VmmCloser closer;
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    constexpr std::uint64_t BlockStart=0x600,BlockSize=0x600;constexpr int Fields=int(BlockSize/4);
    constexpr std::array<std::uint64_t,2> arrays{0x620,0x630};
    constexpr std::array<int,6> slots{0,5,8,13,16,21};
    constexpr double FlickerCm=8.;
    using Pose=std::array<Wardogs::Vector,6>;
    struct Seen {Pose pose{};bool ok{};};
    // Choice 0: 0x630, 1: 0x620, then per field f: 2+2f (0 -> 0x620), 3+2f (0 -> 0x630).
    constexpr int Choices=2+2*Fields;
    struct Counts {long checked{},flickers{};};
    std::vector<std::array<Counts,2>> counts(Choices); // [choice][alive, downed]
    std::vector<bool> binary(Fields,true);std::vector<long> flips(Fields,0);
    struct Track {Wardogs::Player p;std::array<int,6> bone{};std::vector<std::array<Seen,3>> ring;int filled{};std::vector<std::uint32_t> lastField;bool haveFields{};};
    std::unordered_map<std::uint64_t,Track> tracks;
    std::array<std::uint32_t,3> lifeTags{};
    long samples=0,downedSamples=0;
    auto gap=[](const Seen& a,const Seen& b){double worst=0;for(int k=0;k<6;++k)worst=std::max(worst,(a.pose[k]-b.pose[k]).Length());return worst;};
    Log("Looking for the bone-array index on the %d nearest posed players within %.0f m for %d s (mesh+0x%llX..0x%llX, arrays 0x620/0x630).",
        maxPlayers,range,seconds,(unsigned long long)BlockStart,(unsigned long long)(BlockStart+BlockSize));
    const double start=Seconds();double nextRoster=0,nextSummary=start+20,lastWait=0;
    auto summary=[&](const char* title){
        Log("== %s: %ld player samples (%ld downed), %zu players tracked",title,samples,downedSamples,tracks.size());
        auto rate=[&](int c,int life){const auto& n=counts[c][life];char b[64];std::snprintf(b,sizeof b,"%ld of %ld (%.2f%%)",n.flickers,n.checked,100.*n.flickers/std::max(1L,n.checked));return std::string(b);};
        Log("  fixed 0x630: alive %s, downed %s",rate(0,0).c_str(),rate(0,1).c_str());
        Log("  fixed 0x620: alive %s, downed %s",rate(1,0).c_str(),rate(1,1).c_str());
        std::vector<int> ranked;
        for(int f=0;f<Fields;++f)if(binary[f]&&flips[f]>0)for(int m=0;m<2;++m)ranked.push_back(2+2*f+m);
        auto score=[&](int c){const auto& d=counts[c][1];const auto& a=counts[c][0];
            return (d.flickers+a.flickers)/double(std::max(1L,d.checked+a.checked));};
        std::sort(ranked.begin(),ranked.end(),[&](int a,int b){return score(a)<score(b);});
        int fieldsLeft=0;for(int f=0;f<Fields;++f)fieldsLeft+=binary[f]&&flips[f]>0;
        Log("  0/1 fields that changed: %d. Best picks (fewest flickers):",fieldsLeft);
        for(std::size_t k=0;k<ranked.size()&&k<10;++k){
            const int c=ranked[k],f=(c-2)/2;
            Log("    mesh+0x%llX (0 -> 0x%X): changed %ld times | alive %s, downed %s",(unsigned long long)(BlockStart+4*f),(c-2)%2?0x630:0x620,flips[f],rate(c,0).c_str(),rate(c,1).c_str());
        }
    };
    while(running&&Seconds()-start<seconds){
        const double now=Seconds();
        if(now>=nextRoster){
            nextRoster=now+3;memory.Clear();
            const auto frame=reader.Capture(ToolPolicy(true),true,false);
            if(!frame.valid){if(now-lastWait>=5){Log("waiting: %s",frame.status.c_str());lastWait=now;}std::this_thread::sleep_for(std::chrono::milliseconds(200));nextRoster=0;continue;}
            lifeTags=frame.lifeTags;
            std::vector<const Wardogs::Player*> nearby;
            for(const auto& p:frame.players)if(p.motion&&p.mesh&&p.motion->poseOffset>=0&&p.motion->componentTransform>=0&&!p.dead&&(p.position-frame.local.position).Length()/100<=range)nearby.push_back(&p);
            // Downed players first: they are the ones that flicker.
            std::sort(nearby.begin(),nearby.end(),[&](auto a,auto b){
                const bool da=a->lifeKind==1,db=b->lifeKind==1;if(da!=db)return da;
                return (a->position-frame.local.position).Length()<(b->position-frame.local.position).Length();});
            if(int(nearby.size())>maxPlayers)nearby.resize(maxPlayers);
            std::unordered_set<std::uint64_t> keep;
            for(auto p:nearby){
                keep.insert(p->pawn);auto& t=tracks[p->pawn];
                if(t.p.mesh!=p->mesh){t.ring.assign(Choices,{});t.filled=0;t.haveFields=false;
                    Log("tracking %s at %.0f m (%s)",p->name.empty()?"?":p->name.c_str(),(p->position-frame.local.position).Length()/100,p->lifeKind==1?"downed":"alive");}
                t.p=*p;for(int k=0;k<6;++k)t.bone[k]=p->motion->selected[slots[k]];
            }
            std::erase_if(tracks,[&](const auto& pair){return !keep.contains(pair.first);});
        }
        memory.Clear();
        std::vector<Wardogs::Reader::Range> ranges;
        for(auto& [pawn,t]:tracks){ranges.push_back({t.p.mesh+BlockStart,BlockSize});if(t.p.lifeAddress)ranges.push_back({t.p.lifeAddress,4});}
        memory.Prefetch(ranges);ranges.clear();
        struct Pending {Track* t;std::vector<std::uint32_t> fields;std::array<Wardogs::Array,2> headers{};bool ok{};std::uint32_t life{};};
        std::vector<Pending> pending;
        for(auto& [pawn,t]:tracks){
            Pending q{&t};q.fields.resize(Fields);
            if(!reader.ReadRaw(t.p.mesh+BlockStart,q.fields.data(),BlockSize))continue;
            for(int a=0;a<2;++a)std::memcpy(&q.headers[a],reinterpret_cast<const char*>(q.fields.data())+(arrays[a]-BlockStart),sizeof(Wardogs::Array));
            if(t.p.lifeAddress)reader.Read(t.p.lifeAddress,q.life);
            for(int a=0;a<2;++a){const auto& h=q.headers[a];
                if(!Wardogs::Pointer(h.data)||h.count<10||h.count>2048)continue;
                for(int k=0;k<6;++k)if(t.bone[k]>=0&&t.bone[k]<h.count)ranges.push_back({h.data+std::uint64_t(t.bone[k])*sizeof(Wardogs::Transform),sizeof(Wardogs::Transform)});}
            pending.push_back(std::move(q));
        }
        memory.Prefetch(ranges);
        for(auto& q:pending){
            auto& t=*q.t;
            std::array<Seen,2> pose{};
            for(int a=0;a<2;++a){const auto& h=q.headers[a];
                if(!Wardogs::Pointer(h.data)||h.count<10||h.count>2048)continue;
                bool all=true;
                for(int k=0;k<6&&all;++k){Wardogs::Transform bone{};
                    all=t.bone[k]>=0&&t.bone[k]<h.count&&reader.Read(h.data+std::uint64_t(t.bone[k])*sizeof(Wardogs::Transform),bone)&&bone.Valid();
                    if(all)pose[a].pose[k]=bone.translation;}
                pose[a].ok=all;}
            const int life=q.life&&q.life==lifeTags[1]?1:0;
            ++samples;if(life)++downedSamples;
            for(int f=0;f<Fields;++f){
                const auto v=q.fields[f];
                if(v>1)binary[f]=false;
                if(t.haveFields&&v!=t.lastField[f])++flips[f];
            }
            t.lastField=q.fields;t.haveFields=true;
            auto step=[&](int c,const Seen& now){
                auto& ring=t.ring[c];ring[2]=ring[1];ring[1]=ring[0];ring[0]=now;
                if(t.filled<2||!ring[0].ok||!ring[1].ok||!ring[2].ok)return;
                ++counts[c][life].checked;
                const double out=gap(ring[1],ring[2]),back=gap(ring[0],ring[1]),across=gap(ring[0],ring[2]);
                if(out>FlickerCm&&back>FlickerCm&&across<.5*std::min(out,back))++counts[c][life].flickers;
            };
            // pose[0] is 0x620, pose[1] is 0x630.
            step(0,pose[1]);step(1,pose[0]);
            for(int f=0;f<Fields;++f){
                if(!binary[f])continue;
                const auto v=q.fields[f];
                step(2+2*f,pose[v?1:0]);  // 0 -> 0x620
                step(3+2*f,pose[v?0:1]);  // 0 -> 0x630
            }
            t.filled=std::min(t.filled+1,2);
        }
        if(Seconds()>=nextSummary){summary("summary");nextSummary=Seconds()+20;}
        const double spent=Seconds()-now;
        if(spent<1./120)std::this_thread::sleep_for(std::chrono::duration<double>(1./120-spent));
    }
    summary("final");
    return 0;
}

static int ProbeLifeMode(int argc,char** argv){
    int seconds=60;
    for(int i=2;i<argc;++i)if(std::string_view(argv[i]).starts_with("--seconds="))seconds=std::atoi(argv[i]+10);
    VmmCloser closer;
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    namespace O=Wardogs::Offsets;
    auto describe=[&](std::uint64_t address){
        std::uint32_t id{};
        if(!reader.Read(address,id))return std::string("<unreadable>");
        if(!id)return std::string("0");
        const auto name=reader.Name(id);
        char buf[160];
        std::snprintf(buf,sizeof(buf),"%s (0x%X)",name.empty()?"<no name>":name.c_str(),id);
        return std::string(buf);
    };
    std::map<std::string,unsigned> tally;
    std::unordered_map<std::uint64_t,std::string> last;
    unsigned agree=0,disagree=0,stateOnly=0;
    Log("Comparing PlayerState+0x%llX (verified) with pawn+0x%llX (fallback) for %d s, once per second.",
        static_cast<unsigned long long>(O::PlayerStateLifeTag),static_cast<unsigned long long>(O::PawnLifeTag),seconds);
    const auto deadline=Clock::now()+std::chrono::seconds(seconds);
    double lastStatus=0;
    while(running&&Clock::now()<deadline){
        memory.Clear();
        auto frame=reader.Capture(ToolPolicy(false),true,false);
        if(!frame.valid){
            if(Seconds()-lastStatus>=5){Log("waiting: %s",frame.status.c_str());lastStatus=Seconds();}
            std::this_thread::sleep_for(std::chrono::milliseconds(500));continue;
        }
        std::vector<const Wardogs::Player*> all{&frame.local};
        for(const auto& p:frame.players)all.push_back(&p);
        for(const auto* p:all){
            if(!p->pawn)continue;
            const std::string stateTag=p->state?describe(p->state+O::PlayerStateLifeTag):std::string("<no state>");
            const std::string pawnTag=describe(p->pawn+O::PawnLifeTag);
            const std::string key=stateTag+" | "+pawnTag;
            ++tally[key];
            const bool stateKnown=stateTag.find("State.Player.Vitality.")!=std::string::npos;
            const bool pawnKnown=pawnTag.find("State.Player.Vitality.")!=std::string::npos;
            if(stateKnown&&pawnKnown)(stateTag==pawnTag?agree:disagree)++;
            else if(stateKnown)++stateOnly;
            auto& seen=last[p->pawn];
            if(seen!=key){
                Log("%s%s: state %s | pawn+0x%llX %s",p==&frame.local?"(local) ":"",p->name.empty()?"?":p->name.c_str(),
                    stateTag.c_str(),static_cast<unsigned long long>(O::PawnLifeTag),pawnTag.c_str());
                seen=key;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1000));
    }
    Log("== (PlayerState tag | pawn+0x%llX) pairs, sample counts ==",static_cast<unsigned long long>(O::PawnLifeTag));
    for(const auto& [key,n]:tally)Log("%6u  %s",n,key.c_str());
    Log("both decode to vitality tags: %u agree, %u disagree | state tag only (pawn+0x%llX not a vitality tag): %u",
        agree,disagree,static_cast<unsigned long long>(O::PawnLifeTag),stateOnly);
    if(disagree)Log("VERDICT: pawn+0x%llX contradicts the verified tag -> remove or fix the fallback.",static_cast<unsigned long long>(O::PawnLifeTag));
    else if(agree&&!stateOnly)Log("VERDICT: pawn+0x%llX matched the verified tag in every sample -> fallback looks valid (check the pairs cover alive AND downed/dead).",static_cast<unsigned long long>(O::PawnLifeTag));
    else if(!agree)Log("VERDICT: pawn+0x%llX never decoded to a vitality tag -> the fallback is dead code at this offset.",static_cast<unsigned long long>(O::PawnLifeTag));
    else Log("VERDICT: mixed -> inspect the pairs above.");
    return 0;
}
// --probe-weapon: one-shot held-item dump for the local player and every
// roster player: inventory/held pointers, the ItemId gameplay tag (raw id +
// decoded name), the held-item lookup's label/kind/known, and the Reader's
// status — every input of the weapon label path.
static int ProbeWeaponMode(int argc,char** argv){
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    memory.Clear();
    auto frame=reader.Capture(ToolPolicy(false),true,true);
    if(!frame.valid){Log("ERROR: %s (enter a match or the firing range).",frame.status.c_str());return 1;}
    Log("local + %zu roster player(s); legend: who pawn | inv held | tagId 'tag' | 'label' kind known | reader status",frame.players.size());
    auto dump=[&](const Wardogs::Player& p,const char* who){
        const auto inventory=p.pawn?reader.Ptr(p.pawn+Wardogs::Offsets::PlayerInventory):0;
        const auto held=inventory?reader.Ptr(inventory+Wardogs::Offsets::InventoryHeldItem):0;
        std::uint32_t id{};
        const bool idOk=held&&reader.Read(held+Wardogs::Offsets::HeldItemId,id)&&id;
        const auto tag=idOk?reader.Name(id):std::string{};
        // Look the tag up here too: the Reader weapon block only runs for
        // roster players, so the local row's reader status stays 0.
        const auto item=Wardogs::DescribeItem(tag);
        Log("%s %016llX | %016llX %016llX | %08X '%s' | '%s' kind %d known %d | status %d",who,
            static_cast<unsigned long long>(p.pawn),
            static_cast<unsigned long long>(inventory),static_cast<unsigned long long>(held),
            id,tag.c_str(),item.label.c_str(),int(item.kind),int(item.known),p.weaponStatus);
    };
    dump(frame.local,"*");
    for(const auto& p:frame.players)dump(p," ");
    // Seat chain (2026-12-12, vehicle names + seated labels): the player root's
    // attach parent, that component's owner actor, its type and model asset,
    // then the same one level up (a gun sits on a hull). Nothing when on foot.
    namespace O=Wardogs::Offsets;
    auto nameOf=[&](std::uint64_t object){std::uint32_t id{};return object&&reader.Read(object+0x18,id)&&id?reader.Name(id):std::string{};};
    auto typeOf=[&](std::uint64_t object){return object?nameOf(reader.Ptr(object+O::UObjectClass)):std::string{};};
    auto assetOf=[&](std::uint64_t actor){
        for(const auto c:{reader.Ptr(actor+O::VehicleHullMesh),reader.Ptr(actor+O::VehicleGunMesh),reader.Ptr(actor+O::ActorRootComponent)}){
            if(!c)continue;
            auto a=reader.Ptr(c+O::SkinnedAsset);if(!a)a=reader.Ptr(c+O::SkinnedAssetFallback);
            if(a)if(auto n=nameOf(a);!n.empty())return n;
        }
        return std::string{};
    };
    auto seat=[&](const Wardogs::Player& p,const char* who){
        auto root=p.pawn?reader.Ptr(p.pawn+O::ActorRootComponent):0;
        std::string chain;
        for(int level=0;level<3&&root;++level){
            const auto parent=reader.Ptr(root+O::SceneAttachParent);
            if(!parent)break;
            const auto owner=reader.Ptr(parent+O::ComponentOwner);
            char part[256];std::snprintf(part,sizeof(part),"%s'%s' on '%s' (%s, asset '%s')",level?" -> ":"",
                typeOf(parent).c_str(),typeOf(owner).c_str(),level?"carrier":"seat",owner?assetOf(owner).c_str():"");
            chain+=part;
            root=owner?reader.Ptr(owner+O::ActorRootComponent):0;
        }
        Log("%s seat %016llX | %s",who,static_cast<unsigned long long>(p.pawn),chain.empty()?"on foot":chain.c_str());
    };
    seat(frame.local,"*");
    for(const auto& p:frame.players)seat(p," ");
    // Guns on the local player's vehicle: every WDVehicleWeapon whose root is
    // attached to a component of that vehicle, with its model, what it hangs
    // on, and its ActorOwner compared with the local controller and pawn (does
    // the gun record its gunner the way a vehicle records its driver?).
    const auto localRoot=frame.local.pawn?reader.Ptr(frame.local.pawn+O::ActorRootComponent):0;
    const auto seatPart=localRoot?reader.Ptr(localRoot+O::SceneAttachParent):0;
    const auto vehicle=seatPart?reader.Ptr(seatPart+O::ComponentOwner):0;
    // Hands field (Offsets::PawnHandsOnControls): 0 on a vehicle's controls (driver, gunner), 1 otherwise.
    if(frame.local.pawn){std::uint32_t hands{};const bool read=reader.Read(frame.local.pawn+O::PawnHandsOnControls,hands);
        Log("* hands: %s%s",read?std::to_string(hands).c_str():"unread",vehicle?"":" (on foot)");}
    if(vehicle){
        Log("* vehicle %016llX '%s' asset '%s' owner %016llX | seat part %016llX '%s' | local controller %016llX",
            static_cast<unsigned long long>(vehicle),typeOf(vehicle).c_str(),assetOf(vehicle).c_str(),
            static_cast<unsigned long long>(reader.Ptr(vehicle+O::ActorOwner)),static_cast<unsigned long long>(seatPart),
            typeOf(seatPart).c_str(),static_cast<unsigned long long>(frame.controller));
        // Possession: the vehicle's PlayerState (replicated) against ours, and
        // which pawn our PlayerState names while seated.
        const auto vehicleState=reader.Ptr(vehicle+O::PawnPlayerState);
        const auto stateFromPawn=frame.local.pawn?reader.Ptr(frame.local.pawn+O::PawnPlayerState):0;
        const auto stateFromController=reader.Ptr(frame.controller+O::ControllerPlayerState);
        const auto pawnOfState=stateFromController?reader.Ptr(stateFromController+O::PlayerStatePawn):0;
        Log("* possession: vehicle state %016llX | our pawn's state %016llX | controller's state %016llX | that state's pawn %016llX (%s)",
            static_cast<unsigned long long>(vehicleState),static_cast<unsigned long long>(stateFromPawn),static_cast<unsigned long long>(stateFromController),
            static_cast<unsigned long long>(pawnOfState),pawnOfState==vehicle?"= vehicle":pawnOfState==frame.local.pawn?"= our character":"other");
        const auto level=reader.Ptr(frame.world+O::WorldPersistentLevel);
        Wardogs::Array arr{};
        if(level&&reader.Read(level+O::LevelActors,arr)&&Wardogs::Pointer(arr.data)&&arr.count>0&&arr.count<100000){
            std::vector<std::uint64_t> actors(std::min(arr.count,20000));
            if(reader.ReadRaw(arr.data,actors.data(),actors.size()*8)){
                std::vector<Wardogs::Reader::Range> ranges;
                for(const auto a:actors)if(Wardogs::Pointer(a))ranges.push_back({a+O::UObjectClass,8});
                memory.Prefetch(ranges);
                std::unordered_map<std::uint64_t,bool> isGun;
                int guns=0;
                for(const auto a:actors){
                    if(!Wardogs::Pointer(a))continue;
                    const auto klass=reader.Ptr(a+O::UObjectClass);
                    if(!klass)continue;
                    auto it=isGun.find(klass);
                    if(it==isGun.end())it=isGun.emplace(klass,nameOf(klass)=="WDVehicleWeapon").first;
                    if(!it->second)continue;
                    const auto gunRoot=reader.Ptr(a+O::ActorRootComponent);
                    const auto hangsOn=gunRoot?reader.Ptr(gunRoot+O::SceneAttachParent):0;
                    if(!hangsOn||reader.Ptr(hangsOn+O::ComponentOwner)!=vehicle)continue;
                    const auto owner=reader.Ptr(a+O::ActorOwner);
                    ++guns;
                    Log("* gun %016llX asset '%s' | hangs on %016llX '%s'%s | owner %016llX%s%s",
                        static_cast<unsigned long long>(a),assetOf(a).c_str(),
                        static_cast<unsigned long long>(hangsOn),typeOf(hangsOn).c_str(),hangsOn==seatPart?" (= seat part)":"",
                        static_cast<unsigned long long>(owner),owner&&owner==frame.controller?" (= local controller)":"",
                        owner&&owner==frame.local.pawn?" (= local pawn)":"");
                }
                Log("* %d gun(s) on this vehicle",guns);
            }
        }
    }
    return 0;
}
// --find-keystate: locate the win32k gafAsyncKeyState array on the target so
// the ESP toggle can bind to a real target-PC keypress (Garrett 2026-11-19:
// the crouch gesture costs a gameplay posture). Windows tracks every key and
// mouse button in a 64-byte kernel bit array (4 bits per virtual-key code);
// with physical access we just read the array. Route: the System process
// (pid 4) exposes kernel modules — find win32kbase.sys, resolve its exported
// NtUserGetAsyncKeyState via the PE export table, and scan the function for
// RIP-relative references into the module image. The array is one of them.
// Validation is manual: hold a key on the target PC and watch which candidate
// flips bits (bit index = the VK code, e.g. VK_F6=0x75 -> bits 0x1D4..0x1D7).
static int FindKeystateMode(int argc,char** argv){
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t modBase=0;DWORD modSize=0;std::string modName;
    const std::string only=argc>2?argv[2]:""; // e.g. --find-keystate win32kfull.sys
    for(const char* name:{"win32kbase.sys","win32kfull.sys","win32k.sys"}){
        if(!only.empty()&&only!=name)continue;
        PVMMDLL_MAP_MODULEENTRY entry=nullptr;
        if(VMMDLL_Map_GetModuleFromNameU(Dma::vmm,4,const_cast<char*>(name),&entry,0)&&entry){
            modBase=entry->vaBase;modSize=entry->cbImageSize;modName=name;
            VMMDLL_MemFree(entry);break;
        }
        if(entry)VMMDLL_MemFree(entry);
    }
    if(!modBase){Log("ERROR: win32kbase.sys / win32kfull.sys not found under the System process.");return 1;}
    Log("%s: base 0x%llX, size 0x%X",modName.c_str(),
        static_cast<unsigned long long>(modBase),modSize);
    // win32kbase lives in SESSION space — invisible to the System process.
    // Borrow an interactive-session process's address space (game first).
    DWORD readPid=0;
    for(const char* proc:{Wardogs::ProcessName,"explorer.exe","csrss.exe","winlogon.exe"}){
        DWORD pid{};
        VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1); // -norefresh: wake the process cache
        if(!VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(proc),&pid)||!pid)continue;
        std::array<std::uint8_t,2> mz{};DWORD got=0;
        if(VMMDLL_MemReadEx(Dma::vmm,pid,modBase,mz.data(),2,&got,0)&&got==2&&mz[0]=='M'&&mz[1]=='Z'){readPid=pid;break;}
    }
    if(!readPid){Log("ERROR: no interactive-session process could read the module header (session space). Is the game up?");return 1;}
    auto kread=[&](std::uint64_t va,void* dst,DWORD n){
        DWORD got=0;return VMMDLL_MemReadEx(Dma::vmm,readPid,va,static_cast<PBYTE>(dst),n,&got,0)&&got==n;};
    // PE headers -> export directory. Read generously: the section table is
    // needed later to filter array candidates down to writable data sections.
    std::array<std::uint8_t,0x1000> hdr{};
    if(!kread(modBase,hdr.data(),DWORD(hdr.size()))){Log("ERROR: module header unreadable.");return 1;}
    std::uint32_t peOff=0;std::memcpy(&peOff,hdr.data()+0x3C,4);
    if(peOff>0xE00){Log("ERROR: bad e_lfanew 0x%X.",peOff);return 1;}
    // Section table: writable sections are the only legal homes for a global
    // input-state array — this filter is what makes the byte-granular scan
    // below usable (code/string/jump-table decoys dominate otherwise).
    struct SecRange {std::uint64_t begin,end;std::string name;};
    std::vector<SecRange> writable;
    {std::uint16_t nsec=0,sizeOpt=0;std::memcpy(&nsec,hdr.data()+peOff+6,2);std::memcpy(&sizeOpt,hdr.data()+peOff+0x14,2);
     const std::size_t secTab=peOff+0x18+sizeOpt;
     for(std::uint16_t s=0;s<nsec&&secTab+std::size_t(s)*40+40<=hdr.size();++s){
         const auto* sh=hdr.data()+secTab+std::size_t(s)*40;
         std::uint32_t vsz=0,va=0,chars=0;std::memcpy(&vsz,sh+8,4);std::memcpy(&va,sh+12,4);std::memcpy(&chars,sh+36,4);
         if(!(chars&0x80000000))continue; // IMAGE_SCN_MEM_WRITE
         char nm[9]{};std::memcpy(nm,sh,8);
         writable.push_back({modBase+va,modBase+va+std::max(vsz,1u),nm});
     }
     std::string list;for(const auto& w:writable){char t[64];std::snprintf(t,sizeof t,"%s[0x%llX..0x%llX] ",w.name.c_str(),static_cast<unsigned long long>(w.begin),static_cast<unsigned long long>(w.end));list+=t;}
     Log("writable sections: %s",list.c_str());
     if(writable.empty()){Log("ERROR: no writable sections parsed.");return 1;}}
    // --- Empirical phase: diff writable kernel data across a held key ---
    // The .data diff on win32kbase (2026-11-19) caught input bookkeeping
    // (counters, last-input timestamps) but NO bitmap — so on this build the
    // async-key array is indirected: a .data global points at a session-pool
    // structure. Sweep .data for such pointers and include 1KB windows at
    // their targets in the same diff. Hit signature for the bitmap byte:
    // stable across both idle samples, changed in BOTH held samples to the
    // same value (counters keep moving between held samples; the bitmap
    // stays put while the key is held).
    struct Region {std::uint64_t va;std::size_t off,len;std::string name;};
    std::vector<Region> regions;std::size_t total=0;
    for(const auto& w:writable){
        const std::size_t len=std::min<std::size_t>(w.end-w.begin,0x400000);
        regions.push_back({w.begin,total,len,w.name});total+=len;
    }
    // Pointer sweep over .data (needs one up-front read; targets re-checked per snapshot).
    for(const auto& w:writable){
        if(w.name!=".data")continue;
        const std::size_t dlen=std::min<std::size_t>(w.end-w.begin,0x400000);
        std::vector<std::uint8_t> dbuf(dlen);
        DWORD got=0;
        if(!VMMDLL_MemReadEx(Dma::vmm,readPid,w.begin,dbuf.data(),DWORD(dlen),&got,0)||got<dlen*9/10)continue;
        std::map<std::uint64_t,std::uint64_t> slots; // window VA -> first slot RVA that points into it
        for(std::size_t i=0;i+8<=dlen;i+=8){
            std::uint64_t q=0;std::memcpy(&q,dbuf.data()+i,8);
            if(!q)continue;
            if(q>=w.begin&&q<w.begin+dlen)continue;          // intra-.data
            if(q>=modBase&&q<modBase+modSize)continue;       // elsewhere in module image
            // Session pool observed within a few GB of the module on this box;
            // accept a generous +/-16 GB kernel window around the module.
            if(q<modBase-0x400000000ull||q>modBase+modSize+0x400000000ull)continue;
            const std::uint64_t win=q&~std::uint64_t(0x3FF);
            if(!slots.count(win))slots[win]=(w.begin-modBase)+i;
            if(slots.size()>=512)break;
        }
        for(const auto& [win,slotRva]:slots){
            char nm[64];std::snprintf(nm,sizeof nm,"ptr[.data+0x%llX]",static_cast<unsigned long long>(slotRva));
            regions.push_back({win,total,0x400,nm});total+=0x400;
        }
        Log("pointer sweep: %zu session windows from .data",slots.size());
    }
    Log("Sampling %zu writable bytes in %zu region(s).",total,regions.size());
    std::vector<std::uint8_t> a(total),b(total),c(total),d(total);
    std::vector<char> regionOk(regions.size(),1);
    auto snap=[&](std::vector<std::uint8_t>& buf){
        for(std::size_t ri=0;ri<regions.size();++ri){
            const auto& r=regions[ri];
            DWORD got=0; // NOCACHE: stale cached pages would hide key changes
            VMMDLL_MemReadEx(Dma::vmm,readPid,r.va,buf.data()+r.off,DWORD(r.len),&got,VMMDLL_FLAG_NOCACHE);
            if(got<r.len/2)regionOk[ri]=0; // freed/unmapped window: exclude from diffs
        }};
    Log("IDLE sample 1 of 4 — keep the target keyboard untouched...");
    snap(a);
    Log("idle sample 1 done; 6 s idle...");
    Sleep(6000);
    snap(b);
    Log("idle sample 2 done. >>> PRESS AND HOLD F6 ON THE TARGET PC NOW <<< first held sample in 6 s; KEEP HOLDING until told to release.");
    Sleep(6000);
    snap(c);
    Log("held sample 1 done — KEEP HOLDING, second held sample in 4 s...");
    Sleep(4000);
    snap(d);
    Log("held sample 2 done — release the key. Analyzing...");
    std::size_t churn=0;std::vector<std::size_t> prime,secondary;
    std::vector<char> skip(total,0); // windows that went unreadable mid-run pollute diffs
    for(std::size_t ri=0;ri<regions.size();++ri)
        if(!regionOk[ri])std::fill_n(skip.begin()+regions[ri].off,regions[ri].len,char(1));
    for(std::size_t i=0;i<total;++i){
        if(skip[i])continue;
        if(a[i]!=b[i]){++churn;continue;}                          // idle churn
        const bool ch=c[i]!=a[i]||d[i]!=a[i];
        if(!ch)continue;
        if(c[i]==d[i]&&c[i]!=a[i])prime.push_back(i);              // set-and-held: bitmap signature
        else secondary.push_back(i);                               // still moving: counters etc.
    }
    Log("idle-churn bytes: %zu | BITMAP-signature bytes: %zu | other key-induced: %zu",churn,prime.size(),secondary.size());
    auto reportGroups=[&](const std::vector<std::size_t>& hits,const char* label){
        std::size_t g=0;
        while(g<hits.size()){
            std::size_t e=g;
            while(e+1<hits.size()&&hits[e+1]-hits[e]<=32)++e;
            const std::size_t gstart=hits[g],gend=hits[e];
            std::uint64_t va0=0,va1=0;std::string sec;
            for(const auto& r:regions){
                if(gstart>=r.off&&gstart<r.off+r.len){va0=r.va+(gstart-r.off);sec=r.name;}
                if(gend>=r.off&&gend<r.off+r.len)va1=r.va+(gend-r.off);
            }
            Log("%s region: %s 0x%llX..0x%llX (%zu byte(s))",label,sec.c_str(),
                static_cast<unsigned long long>(va0),static_cast<unsigned long long>(va1),gend-gstart+1);
            const std::size_t lo=gstart>16?gstart-16:0,hi=std::min(gend+17,total);
            auto hexline=[&](const std::vector<std::uint8_t>& buf){
                std::string h;for(std::size_t i=lo;i<hi;++i){char t[4];std::snprintf(t,sizeof t,"%02X ",buf[i]);h+=t;}return h;};
            Log("  idle : %s",hexline(a).c_str());
            Log("  held1: %s",hexline(c).c_str());
            Log("  held2: %s",hexline(d).c_str());
            for(std::size_t i=gstart;i<=gend;++i)
                Log("  byte +%zu changed: %02X -> %02X -> %02X",i-gstart,a[i],c[i],d[i]);
            g=e+1;
        }};
    if(prime.empty()&&secondary.empty()){
        Log("No key-induced bytes found in %s. Retry with '--find-keystate win32kfull.sys' or hold the key longer.",modName.c_str());
        return 1;
    }
    reportGroups(prime,"BITMAP-CANDIDATE");
    reportGroups(secondary,"bookkeeping");
    Log("Next: a BITMAP-CANDIDATE inside a ptr[...] window gives the overlay resolution path: win32kbase + slot RVA -> dereference -> byte offset.");
    return 0;
}
// --watch-keyaddr 0xADDR [--seconds=N]: focused live probe for a suspected
// key-state byte. Dumps a 256-byte window once, then prints every byte change
// at ~3 Hz. Used to confirm a --find-keystate hit region: the array byte must
// track target-PC press/release exactly (00 while up, 04-ish while down).
static int WatchKeyaddrMode(int argc,char** argv){
    if(argc<3){Log("usage: --watch-keyaddr 0xADDR|rva:OFFSET [--seconds=N]");return 1;}
    const char* addrArg=argv[2];
    const bool isRva=std::string_view(addrArg).starts_with("rva:");
    const std::uint64_t addrOrRva=std::strtoull(isRva?addrArg+4:addrArg,nullptr,16);
    double seconds=30;
    for(int i=3;i<argc;++i)if(std::string_view(argv[i]).starts_with("--seconds="))seconds=std::atof(argv[i]+10);
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t modBase=0;
    for(const char* name:{"win32kbase.sys","win32kfull.sys","win32k.sys"}){
        PVMMDLL_MAP_MODULEENTRY entry=nullptr;
        if(VMMDLL_Map_GetModuleFromNameU(Dma::vmm,4,const_cast<char*>(name),&entry,0)&&entry){
            modBase=entry->vaBase;VMMDLL_MemFree(entry);break;}
        if(entry)VMMDLL_MemFree(entry);
    }
    if(!modBase){Log("ERROR: win32k module not found.");return 1;}
    const std::uint64_t addr=isRva?modBase+addrOrRva:addrOrRva;
    Log("watch target: 0x%llX (module 0x%llX)",static_cast<unsigned long long>(addr),static_cast<unsigned long long>(modBase));
    // win32kbase .data is session-private at the same VA — enumerate EVERY
    // process on the target and watch through each one that maps the module,
    // logging its session id, so the live session's copy reveals itself.
    struct View {DWORD pid;DWORD session;std::string name;std::vector<std::uint8_t> prev;};
    std::vector<View> views;
    {
        DWORD pids[1024]{};SIZE_T count=1024;
        if(VMMDLL_PidList(Dma::vmm,pids,&count)){
            for(SIZE_T i=0;i<count;++i){
                VMMDLL_PROCESS_INFORMATION info{};info.magic=VMMDLL_PROCESS_INFORMATION_MAGIC;info.wVersion=VMMDLL_PROCESS_INFORMATION_VERSION;info.wSize=sizeof(info);
                SIZE_T infoSize=sizeof(info);
                if(!VMMDLL_ProcessGetInformation(Dma::vmm,pids[i],&info,&infoSize))continue;
                if(info.tpMemoryModel!=VMMDLL_MEMORYMODEL_X64)continue;
                std::array<std::uint8_t,2> mz{};DWORD got=0;
                if(!VMMDLL_MemReadEx(Dma::vmm,pids[i],modBase,mz.data(),2,&got,0)||got!=2||mz[0]!='M'||mz[1]!='Z')continue;
                views.push_back({pids[i],info.win.dwSessionId,info.szName,{}});
            }
        }
    }
    {std::string v;for(const auto& vw:views){char t[80];std::snprintf(t,sizeof t,"%s(%lu,s%lu) ",vw.name.c_str(),vw.pid,vw.session);v+=t;}
     Log("module-mapped processes: %s",v.c_str());}
    if(views.empty()){Log("ERROR: no interactive-session process readable. Is the game up?");return 1;}
    const std::uint64_t window=(addr&~std::uint64_t(0x7FF)); // 4KB page-pair window
    constexpr int WinSize=0x1000;
    std::vector<std::uint8_t> cur(WinSize);
    auto read=[&](DWORD pid,std::vector<std::uint8_t>& buf){
        DWORD got=0;return VMMDLL_MemReadEx(Dma::vmm,pid,window,buf.data(),DWORD(buf.size()),&got,VMMDLL_FLAG_NOCACHE)&&got==DWORD(buf.size());};
    for(auto& v:views){
        v.prev.assign(WinSize,0);
        if(!read(v.pid,v.prev)){Log("pid %lu (%s): window unreadable — dropped",v.pid,v.name.c_str());v.prev.clear();}
    }
    views.erase(std::remove_if(views.begin(),views.end(),[](const View& v){return v.prev.empty();}),views.end());
    if(views.empty()){Log("ERROR: window 0x%llX unreadable via any pid.",static_cast<unsigned long long>(window));return 1;}
    {std::string v;for(const auto& vw:views){char t[64];std::snprintf(t,sizeof t,"%s(%lu) ",vw.name.c_str(),vw.pid);v+=t;}
     Log("watching via: %s",v.c_str());}
    // Cross-view diff at start: if session copies differ, the arrays are
    // session-private and only one view is live.
    for(std::size_t k=1;k<views.size();++k){
        int diffs=0;std::size_t first=0;
        for(int i=0;i<WinSize;++i)if(views[k].prev[i]!=views[0].prev[i]){if(!diffs)first=i;++diffs;}
        if(diffs)Log("NOTE: %s view differs from %s in %d byte(s), first at +0x%03zX",views[k].name.c_str(),views[0].name.c_str(),diffs,first);
    }
    Log("Watching around +0x%03zX for %.0f s — tap/hold F6 on the TARGET PC...",addr-window,seconds);
    const double deadline=Seconds()+seconds;double lastBeat=0;
    while(running&&Seconds()<deadline){
        Sleep(300);
        for(auto& v:views){
            if(!read(v.pid,cur))continue;
            for(int i=0;i<WinSize;++i)if(cur[i]!=v.prev[i])
                Log("t=%.1f [%s] +0x%03X: %02X -> %02X",Seconds(),v.name.c_str(),i,v.prev[i],cur[i]);
            v.prev=cur;
        }
        // 1 Hz heartbeat: per-view value of the target byte.
        if(Seconds()-lastBeat>=1){lastBeat=Seconds();
            const std::size_t t=std::size_t(addr-window);std::string line;
            for(const auto& v:views){char b[48];std::snprintf(b,sizeof b,"%s=%02X ",v.name.c_str(),v.prev[t]);line+=b;}
            Log("  heartbeat: +0x%03zX | %s",t,line.c_str());}
    }
    return 0;
}
// --read-kernel 0xADDR --len=N [--out=file.bin]: dump kernel/session memory
// (read through the interactive-session game process) for offline analysis,
// e.g. disassembling win32k export bodies.
static int ReadKernelMode(int argc,char** argv){
    if(argc<3){Log("usage: --read-kernel 0xADDR --len=N [--out=file.bin]");return 1;}
    const std::uint64_t addr=std::strtoull(argv[2],nullptr,16);
    std::size_t len=0x400;std::string out;
    for(int i=3;i<argc;++i){
        if(std::string_view(argv[i]).starts_with("--len="))len=std::strtoull(argv[i]+6,nullptr,0);
        else if(std::string_view(argv[i]).starts_with("--out="))out=argv[i]+6;
    }
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t modBase=0;
    for(const char* name:{"win32kbase.sys","win32kfull.sys","win32k.sys"}){
        PVMMDLL_MAP_MODULEENTRY entry=nullptr;
        if(VMMDLL_Map_GetModuleFromNameU(Dma::vmm,4,const_cast<char*>(name),&entry,0)&&entry){
            modBase=entry->vaBase;VMMDLL_MemFree(entry);break;}
        if(entry)VMMDLL_MemFree(entry);
    }
    if(!modBase){Log("ERROR: win32k module not found.");return 1;}
    DWORD readPid=0;
    for(const char* proc:{Wardogs::ProcessName,"explorer.exe","csrss.exe","winlogon.exe"}){
        DWORD pid{};
        VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(!VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(proc),&pid)||!pid)continue;
        std::array<std::uint8_t,2> mz{};DWORD got=0;
        if(VMMDLL_MemReadEx(Dma::vmm,pid,modBase,mz.data(),2,&got,0)&&got==2&&mz[0]=='M'&&mz[1]=='Z'){readPid=pid;break;}
    }
    if(!readPid){Log("ERROR: no interactive-session process readable. Is the game up?");return 1;}
    std::vector<std::uint8_t> buf(len);
    DWORD got=0;
    if(!VMMDLL_MemReadEx(Dma::vmm,readPid,addr,buf.data(),DWORD(len),&got,VMMDLL_FLAG_NOCACHE)||!got){
        Log("ERROR: read at 0x%llX failed.",static_cast<unsigned long long>(addr));return 1;}
    buf.resize(got);
    if(!out.empty()){
        std::ofstream f(out,std::ios::binary);
        f.write(reinterpret_cast<const char*>(buf.data()),std::streamsize(buf.size()));
        Log("wrote %zu bytes from 0x%llX to %s",buf.size(),static_cast<unsigned long long>(addr),out.c_str());
    }
    std::string h;for(std::size_t i=0;i<buf.size();++i){char t[4];std::snprintf(t,sizeof t,"%02X ",buf[i]);h+=t;if(i%64==63){Log("%s",h.c_str());h.clear();}}
    if(!h.empty())Log("%s",h.c_str());
    return 0;
}
// --read-export <module.sys> <ExportName> [--out=file.bin]: resolve a kernel
// module export via its PE export table and dump 0x400 bytes of the body.
// Motivation: the SSDT may point at win32kfull's NtUserGetAsyncKeyState while
// win32kbase's same-named export is vestigial — compare bodies.
static int ReadExportMode(int argc,char** argv){
    if(argc<4){Log("usage: --read-export <module.sys> <ExportName> [--out=file.bin]");return 1;}
    const std::string modWant=argv[2],expWant=argv[3];
    std::string out;
    for(int i=4;i<argc;++i)if(std::string_view(argv[i]).starts_with("--out="))out=argv[i]+6;
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t modBase=0;DWORD modSize=0;
    PVMMDLL_MAP_MODULEENTRY entry=nullptr;
    if(VMMDLL_Map_GetModuleFromNameU(Dma::vmm,4,const_cast<char*>(modWant.c_str()),&entry,0)&&entry){
        modBase=entry->vaBase;modSize=entry->cbImageSize;VMMDLL_MemFree(entry);}
    if(!modBase){Log("ERROR: module %s not found under pid 4.",modWant.c_str());return 1;}
    Log("%s: base 0x%llX, size 0x%X",modWant.c_str(),static_cast<unsigned long long>(modBase),modSize);
    DWORD readPid=0;
    for(const char* proc:{Wardogs::ProcessName,"explorer.exe","csrss.exe","winlogon.exe"}){
        DWORD pid{};
        VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(!VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(proc),&pid)||!pid)continue;
        std::array<std::uint8_t,2> mz{};DWORD got=0;
        if(VMMDLL_MemReadEx(Dma::vmm,pid,modBase,mz.data(),2,&got,0)&&got==2&&mz[0]=='M'&&mz[1]=='Z'){readPid=pid;break;}
    }
    if(!readPid){Log("ERROR: no interactive-session process readable. Is the game up?");return 1;}
    auto kread=[&](std::uint64_t va,void* dst,DWORD n){
        DWORD got=0;return VMMDLL_MemReadEx(Dma::vmm,readPid,va,static_cast<PBYTE>(dst),n,&got,0)&&got==n;};
    std::array<std::uint8_t,0x1000> hdr{};
    if(!kread(modBase,hdr.data(),DWORD(hdr.size()))){Log("ERROR: module header unreadable.");return 1;}
    std::uint32_t peOff=0;std::memcpy(&peOff,hdr.data()+0x3C,4);
    if(peOff>0xE00){Log("ERROR: bad e_lfanew 0x%X.",peOff);return 1;}
    std::uint32_t exportRva=0;
    std::memcpy(&exportRva,hdr.data()+peOff+0x88,4);
    if(!exportRva){Log("ERROR: no export directory.");return 1;}
    struct ExportDir {std::uint32_t flags,tstamp;std::uint16_t maj,min;std::uint32_t name,base,funcs,names,funcRva,nameRva,ordRva;};
    static_assert(sizeof(ExportDir)==40);
    ExportDir dir{};
    if(!kread(modBase+exportRva,&dir,sizeof dir)){Log("ERROR: export directory unreadable.");return 1;}
    std::vector<std::uint32_t> nameRvas(dir.names);std::vector<std::uint16_t> ords(dir.names);
    if(dir.names>65536||!kread(modBase+dir.nameRva,nameRvas.data(),dir.names*4)||
       !kread(modBase+dir.ordRva,ords.data(),dir.names*2)){Log("ERROR: export lists unreadable (%u names).",dir.names);return 1;}
    std::uint64_t funcVa=0;
    for(std::uint32_t i=0;i<dir.names;++i){
        char fname[96]{};
        if(!kread(modBase+nameRvas[i],fname,sizeof(fname)-1))continue;
        if(expWant==fname){
            std::uint32_t frva=0;
            if(kread(modBase+dir.funcRva+std::uint64_t(ords[i])*4,&frva,4)&&frva)funcVa=modBase+frva;
            break;
        }
    }
    if(!funcVa){Log("ERROR: export %s not found in %s.",expWant.c_str(),modWant.c_str());return 1;}
    Log("%s!%s at 0x%llX (rva 0x%llX)",modWant.c_str(),expWant.c_str(),
        static_cast<unsigned long long>(funcVa),static_cast<unsigned long long>(funcVa-modBase));
    std::vector<std::uint8_t> buf(0x400);
    if(!kread(funcVa,buf.data(),DWORD(buf.size()))){Log("ERROR: body unreadable.");return 1;}
    if(!out.empty()){
        std::ofstream f(out,std::ios::binary);
        f.write(reinterpret_cast<const char*>(buf.data()),std::streamsize(buf.size()));
        Log("wrote %zu bytes to %s",buf.size(),out.c_str());
    }
    std::string h;for(std::size_t i=0;i<buf.size();++i){char t[4];std::snprintf(t,sizeof t,"%02X ",buf[i]);h+=t;if(i%64==63){Log("%s",h.c_str());h.clear();}}
    if(!h.empty())Log("%s",h.c_str());
    return 0;
}
// --scan-module <module.sys> <HEXPATTERN>: sweep a kernel module image for a
// byte pattern (e.g. an array's disp32) and print each hit with context.
// General-purpose offline-RE aid: find every code reference to a global.
static int ScanModuleMode(int argc,char** argv){
    if(argc<4){Log("usage: --scan-module <module.sys> <hexpattern>");return 1;}
    const std::string modWant=argv[2];
    std::vector<std::uint8_t> pat;
    for(const char* p=argv[3];p[0]&&p[1];p+=2)pat.push_back(std::uint8_t(std::strtoul(std::string(p,2).c_str(),nullptr,16)));
    if(pat.empty()){Log("ERROR: empty pattern.");return 1;}
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t modBase=0;DWORD modSize=0;
    PVMMDLL_MAP_MODULEENTRY entry=nullptr;
    if(VMMDLL_Map_GetModuleFromNameU(Dma::vmm,4,const_cast<char*>(modWant.c_str()),&entry,0)&&entry){
        modBase=entry->vaBase;modSize=entry->cbImageSize;VMMDLL_MemFree(entry);}
    if(!modBase){Log("ERROR: module %s not found under pid 4.",modWant.c_str());return 1;}
    Log("%s: base 0x%llX, size 0x%X — scanning for %zu-byte pattern...",
        modWant.c_str(),static_cast<unsigned long long>(modBase),modSize,pat.size());
    DWORD readPid=0;
    for(const char* proc:{Wardogs::ProcessName,"explorer.exe","csrss.exe","winlogon.exe"}){
        DWORD pid{};
        VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(!VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(proc),&pid)||!pid)continue;
        std::array<std::uint8_t,2> mz{};DWORD got=0;
        if(VMMDLL_MemReadEx(Dma::vmm,pid,modBase,mz.data(),2,&got,0)&&got==2&&mz[0]=='M'&&mz[1]=='Z'){readPid=pid;break;}
    }
    if(!readPid){Log("ERROR: no interactive-session process readable. Is the game up?");return 1;}
    constexpr std::size_t Chunk=0x10000;
    std::vector<std::uint8_t> buf(Chunk+0x100);
    int hits=0;
    for(std::uint64_t off=0;off<modSize&&hits<64;off+=Chunk){
        const DWORD want=DWORD(std::min<std::uint64_t>(Chunk+0x100,modSize-off));
        DWORD got=0;
        VMMDLL_MemReadEx(Dma::vmm,readPid,modBase+off,buf.data(),want,&got,0);
        if(got<pat.size())continue;
        for(std::size_t i=0;i+pat.size()<=got;++i){
            if(std::memcmp(buf.data()+i,pat.data(),pat.size()))continue;
            const std::uint64_t va=modBase+off+i;
            std::string ctx;
            const std::size_t lo=i>16?i-16:0,hi=std::min(i+pat.size()+16,std::size_t(got));
            for(std::size_t j=lo;j<hi;++j){char t[4];std::snprintf(t,sizeof t,"%02X ",buf[j]);ctx+=t;}
            Log("hit 0x%llX: %s",static_cast<unsigned long long>(va),ctx.c_str());
            if(++hits>=64)break;
        }
    }
    Log("scan complete: %d hit(s)%s",hits,hits>=64?" (capped)":"");
    return 0;
}
// --scan-ripref <module.sys> 0xTARGET [--range=N]: find every RIP-relative
// instruction in the module whose target lands in [TARGET, TARGET+range).
// Catches `lea reg,[array]`-style references that plain byte-pattern scans
// miss (used to find the RIT's real write path for the key arrays).
static int ScanRiprefMode(int argc,char** argv){
    if(argc<4){Log("usage: --scan-ripref <module.sys> 0xTARGET [--range=N]");return 1;}
    const std::string modWant=argv[2];
    const std::uint64_t target=std::strtoull(argv[3],nullptr,16);
    std::uint64_t range=0x80;
    for(int i=4;i<argc;++i)if(std::string_view(argv[i]).starts_with("--range="))range=std::strtoull(argv[i]+8,nullptr,0);
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t modBase=0;DWORD modSize=0;
    PVMMDLL_MAP_MODULEENTRY entry=nullptr;
    if(VMMDLL_Map_GetModuleFromNameU(Dma::vmm,4,const_cast<char*>(modWant.c_str()),&entry,0)&&entry){
        modBase=entry->vaBase;modSize=entry->cbImageSize;VMMDLL_MemFree(entry);}
    if(!modBase){Log("ERROR: module %s not found under pid 4.",modWant.c_str());return 1;}
    Log("%s: base 0x%llX, size 0x%X — scanning for RIP refs to [0x%llX..0x%llX)...",
        modWant.c_str(),static_cast<unsigned long long>(modBase),modSize,
        static_cast<unsigned long long>(target),static_cast<unsigned long long>(target+range));
    DWORD readPid=0;
    for(const char* proc:{Wardogs::ProcessName,"explorer.exe","csrss.exe","winlogon.exe"}){
        DWORD pid{};
        VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(!VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(proc),&pid)||!pid)continue;
        std::array<std::uint8_t,2> mz{};DWORD got=0;
        if(VMMDLL_MemReadEx(Dma::vmm,pid,modBase,mz.data(),2,&got,0)&&got==2&&mz[0]=='M'&&mz[1]=='Z'){readPid=pid;break;}
    }
    if(!readPid){Log("ERROR: no interactive-session process readable. Is the game up?");return 1;}
    constexpr std::size_t Chunk=0x10000;
    std::vector<std::uint8_t> buf(Chunk+0x100);
    int hits=0;
    for(std::uint64_t off=0;off<modSize&&hits<64;off+=Chunk){
        const DWORD want=DWORD(std::min<std::uint64_t>(Chunk+0x100,modSize-off));
        DWORD got=0;
        VMMDLL_MemReadEx(Dma::vmm,readPid,modBase+off,buf.data(),want,&got,0);
        for(std::size_t i=0;i+8<=got;++i){
            // Try instruction forms: [REX] op modrm disp32 (7) / op modrm disp32 (6) / [REX] 0F op modrm disp32 (8/7)
            for(int len=6;len<=8;++len){
                if(i+len>got)continue;
                const std::uint8_t modrm=buf[i+len-5];
                if((modrm&0xC7)!=0x05)continue;
                std::int32_t disp=0;std::memcpy(&disp,buf.data()+i+len-4,4);
                const std::uint64_t t=modBase+off+i+len+static_cast<std::int64_t>(disp);
                if(t<target||t>=target+range)continue;
                std::string ctx;
                const std::size_t lo=i>8?i-8:0,hi=std::min(i+std::size_t(len)+8,std::size_t(got));
                for(std::size_t j=lo;j<hi;++j){char b[4];std::snprintf(b,sizeof b,"%02X ",buf[j]);ctx+=b;}
                Log("hit 0x%llX (len %d, -> 0x%llX): %s",static_cast<unsigned long long>(modBase+off+i),len,
                    static_cast<unsigned long long>(t),ctx.c_str());
                if(++hits>=64)break;
            }
            if(hits>=64)break;
        }
    }
    Log("scan complete: %d hit(s)%s",hits,hits>=64?" (capped)":"");
    return 0;
}
// Shared attach boilerplate for console DMA modes: open the device, wait for
// the game process, return the module base (0 on failure/timeout).
static std::uint64_t AttachGame(){
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 0;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 0;}
    Log("Game found: PID %lu, module 0x%llX",Dma::pid,static_cast<unsigned long long>(base));
    return base;
}
struct VmmGuard {~VmmGuard(){CloseToolDma();}};
static std::string LowerStr(std::string s){for(auto& c:s)c=char(std::tolower(static_cast<unsigned char>(c)));return s;}
// Local PlayerState via the controller chain (same route as --find-teams).
static std::uint64_t LocalPlayerState(Wardogs::Reader& reader,std::uint64_t world){
    namespace O=Wardogs::Offsets;
    const auto instance=world?reader.Ptr(world+O::GameInstance):0;
    std::uint64_t controller=0;
    if(instance)for(auto local:reader.Pointers(instance+O::LocalPlayers,16))
        if((controller=reader.Ptr(local+O::LocalPlayerController)))break;
    std::uint64_t pawn=0;
    for(auto off:{O::ControllerPawnCurrent,O::ControllerPawn,O::ControllerPawnAlt})
        if(controller&&(pawn=reader.Ptr(controller+off)))break;
    std::uint64_t state=pawn?reader.Ptr(pawn+O::PawnPlayerState):0;
    if(!state&&controller)state=reader.Ptr(controller+O::ControllerPlayerState);
    return state;
}
// --find-squad --squadmate=<name>: locate the squad relation by comparing the
// local player's PlayerState against a known squadmate's. Squad fields fail
// the faction scan's shape filter (2-6 lobby-wide values) by design; the
// squad signal is the opposite: a value — or a shared object pointer — held
// by exactly the squad (2-8 players). Both shapes are reported; a shared
// object pointer is the stronger find (pointer equality = same squad, no id
// semantics needed).
static int FindSquadMode(int argc,char** argv){
    std::string mateName;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--squadmate="))mateName=std::string(arg.substr(12));
    }
    if(mateName.empty()){Log("usage: --find-squad --squadmate=<in-game name>");return 1;}
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    VmmGuard guard;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    namespace O=Wardogs::Offsets;
    memory.Clear();
    auto frame=reader.Capture(ToolPolicy(true),true,false);
    if(!frame.valid||frame.players.empty()){Log("ERROR: roster unreadable (enter a match).");return 1;}
    const std::string needle=LowerStr(mateName);
    std::uint64_t mateState=0;std::string mateFound;
    for(const auto& p:frame.players)
        if(!p.name.empty()&&p.state&&LowerStr(p.name).find(needle)!=std::string::npos){mateState=p.state;mateFound=p.name;break;}
    if(!mateState){Log("ERROR: no player matching '%s' in the roster.",mateName.c_str());return 1;}
    const auto world=reader.Ptr(base+O::GWorld);
    const std::uint64_t localState=LocalPlayerState(reader,world);
    if(!localState){Log("ERROR: local PlayerState unresolved.");return 1;}
    Log("squadmate '%s' state 0x%llX | local state 0x%llX",mateFound.c_str(),
        static_cast<unsigned long long>(mateState),static_cast<unsigned long long>(localState));
    const auto gameState=world?reader.Ptr(world+O::WorldGameState):0;
    Wardogs::Array roster{};
    std::vector<std::uint64_t> states;
    if(gameState&&reader.Read(gameState+O::GameStatePlayerArray,roster)&&Wardogs::Pointer(roster.data)&&roster.count>=10&&roster.count<=2048){
        states.resize(roster.count);
        if(!reader.ReadRaw(roster.data,states.data(),states.size()*8))states.clear();
    }
    constexpr std::size_t span=0x800;
    std::vector<std::uint8_t> localBuf(span),mateBuf(span);
    if(!reader.ReadRaw(localState,localBuf.data(),span)||!reader.ReadRaw(mateState,mateBuf.data(),span)){Log("ERROR: state slabs unreadable.");return 1;}
    std::vector<std::vector<std::uint8_t>> all(states.size(),std::vector<std::uint8_t>(span));
    std::vector<bool> ok(states.size());
    for(std::size_t i=0;i<states.size();++i)ok[i]=states[i]&&reader.ReadRaw(states[i],all[i].data(),span);
    auto u32=[&](const std::uint8_t* d,std::size_t o){std::uint32_t v;std::memcpy(&v,d+o,4);return v;};
    auto u64=[&](const std::uint8_t* d,std::size_t o){std::uint64_t v;std::memcpy(&v,d+o,8);return v;};
    int found=0;
    Log("== scalar candidates (local==squadmate, rare across roster) ==");
    for(std::size_t o=0;o+4<=span;o+=4){
        const auto v=u32(localBuf.data(),o);
        if(v<0x100||v>0x100000||v!=u32(mateBuf.data(),o))continue;
        int count=0;
        for(std::size_t i=0;i<states.size();++i)if(ok[i]&&u32(all[i].data(),o)==v)++count;
        if(count>=2&&count<=8){Log("state+0x%03zX: 0x%X x%d",o,v,count);++found;}
    }
    Log("== shared-object candidates (same pointer on both states) ==");
    for(std::size_t o=0;o+8<=span;o+=8){
        const auto p=u64(localBuf.data(),o);
        if(!Wardogs::Pointer(p)||p!=u64(mateBuf.data(),o))continue;
        int count=0;
        for(std::size_t i=0;i<states.size();++i)if(ok[i]&&u64(all[i].data(),o)==p)++count;
        if(count>=2&&count<=8){Log("state+0x%03zX: shared object 0x%llX x%d (likely the squad object)",o,
            static_cast<unsigned long long>(p),count);++found;}
    }
    if(!found)Log("no squad candidates; verify you are actually in a squad together and that the squadmate name matched exactly one player.");
    return 0;
}
// --find-downed [--focus=<name>] [--seconds=N]: re-derive the downed indicator.
// The season build broke the vitality read (2026-11-15: zero downed observed
// roster-wide across 14 min of an 80-player match), so the ESP exclusion died
// with it. This mode watches ONE focus pawn (default: the local player — "me")
// at 1 Hz and logs every byte that changes on the pawn and PlayerState slabs.
// Flag fields flip exactly once at the down; position bytes change every
// sample, so a per-byte change-count filter silences them automatically.
// F8 takes a rarity snapshot: bytes that changed since start AND are shared
// by <=15% of the roster are the downed-flag candidates.
static int FindDownedMode(int argc,char** argv){
    int seconds=300;std::string focus;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--seconds="))seconds=std::atoi(std::string(arg.substr(10)).c_str());
        if(arg.starts_with("--focus="))focus=std::string(arg.substr(8));
    }
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    VmmGuard guard;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    memory.Clear();
    auto frame=reader.Capture(ToolPolicy(true),true,false);
    if(!frame.valid){Log("ERROR: roster unreadable (enter a match).");return 1;}
    std::uint64_t targetPawn=0,targetState=0;std::string targetName;
    if(focus.empty()||LowerStr(focus)=="me"||LowerStr(focus)=="local"){
        targetPawn=frame.local.pawn;targetState=frame.local.state;
        targetName=frame.local.name.empty()?"local player":frame.local.name;
    }else{
        const std::string needle=LowerStr(focus);
        for(const auto& p:frame.players)if(LowerStr(p.name).find(needle)!=std::string::npos){
            if(targetPawn){Log("ERROR: '%s' matches multiple players; be more specific.",focus.c_str());return 1;}
            targetPawn=p.pawn;targetState=p.state;targetName=p.name;
        }
    }
    if(!targetPawn){Log("ERROR: focus player '%s' not found on the roster.",focus.c_str());return 1;}
    Log("Watching '%s' pawn 0x%llX state 0x%llX for %d s. Get them downed — every field change logs itself. F8 = roster-rarity snapshot.",
        targetName.c_str(),static_cast<unsigned long long>(targetPawn),static_cast<unsigned long long>(targetState),seconds);
    // Pawn slab must reach the reflected vitality struct at +0x80C..+0x834
    // (WDCharacterVitalityState) and the state slab the life tag at +0x6C4.
    constexpr std::uint64_t slabSize=0xA00,stateSize=0x800;
    std::vector<std::uint8_t> start(slabSize),cur(slabSize),sStart(stateSize),sCur(stateSize);
    std::array<int,slabSize> changes{};std::array<int,stateSize> sChanges{};
    if(!reader.ReadRaw(targetPawn,start.data(),slabSize)){Log("ERROR: pawn slab unreadable.");return 1;}
    cur=start;
    if(targetState&&!reader.ReadRaw(targetState,sStart.data(),stateSize))targetState=0;
    sCur=sStart;
    bool f8Held=false;double lastSample=0;
    const auto deadline=Clock::now()+std::chrono::seconds(seconds);
    while(running&&Clock::now()<deadline){
        const double now=Seconds();
        const bool f8=(GetAsyncKeyState(VK_F8)&0x8000)!=0;
        if(f8&&!f8Held){
            Log("MARK: rarity snapshot at t=%.1f",now);
            memory.Clear();
            auto snap=reader.Capture(ToolPolicy(true),true,false);
            if(!snap.valid){Log("  roster snapshot failed; try again");}
            else{
                std::vector<std::vector<std::uint8_t>> others;
                for(const auto& p:snap.players){
                    if(!p.pawn||p.pawn==targetPawn)continue;
                    std::vector<std::uint8_t> s(slabSize);
                    if(reader.ReadRaw(p.pawn,s.data(),slabSize))others.push_back(std::move(s));
                }
                reader.ReadRaw(targetPawn,cur.data(),slabSize);
                int reported=0;
                for(std::uint64_t o=0;o<slabSize&&reported<40;++o){
                    if(cur[o]==start[o])continue;
                    int share=0;for(const auto& s:others)if(s[o]==cur[o])++share;
                    const double pct=others.empty()?0:100.*share/others.size();
                    if(pct<=15){Log("  pawn+0x%03llX: %d -> %d | shared by %.0f%% of %zu pawns",
                        static_cast<unsigned long long>(o),(int)start[o],(int)cur[o],pct,others.size());++reported;}
                }
                if(!reported)Log("  no rare changed bytes (down happened a while ago? mark right at the transition)");
            }
        }
        f8Held=f8;
        if(now-lastSample>=1){
            lastSample=now;
            if(reader.ReadRaw(targetPawn,cur.data(),slabSize)){
                for(std::uint64_t o=0;o<slabSize;++o){
                    if(cur[o]==start[o])continue;
                    if(++changes[o]<=3)Log("  pawn+0x%03llX: %d -> %d",static_cast<unsigned long long>(o),(int)start[o],(int)cur[o]);
                    start[o]=cur[o]; // rolling baseline: only fresh changes log
                }
            }
            if(targetState&&reader.ReadRaw(targetState,sCur.data(),stateSize)){
                for(std::uint64_t o=0;o<stateSize;++o){
                    if(sCur[o]==sStart[o])continue;
                    if(++sChanges[o]<=3)Log("  state+0x%03llX: %d -> %d",static_cast<unsigned long long>(o),(int)sStart[o],(int)sCur[o]);
                    sStart[o]=sCur[o];
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    Log("done. The downed flag is a byte that flipped exactly at the down (typically 0->1 or 0->2), shared by few pawns at F8, ideally near the health/vitality fields.");
    return 0;
}
// --verify-downed [--seconds=N]: roster-wide distribution check for the
// vitality life tag, the live downed/dead discriminator since 2026-11-15
// (PlayerState+0x6C4, ids learned per build; Alive/Critical/Dead semantics
// verified by F8-marked down/revive cycles). Confirms the tag resolves for
// every pawn on the roster (no unknowns) and that the distribution is sane
// after a game update. The original 2026-11-15 byte candidates (pawn+0x254
// bit 0x08, pawn+0x274) are dead on the current build and were removed
// 2026-11-19.
static int VerifyDownedMode(int argc,char** argv){
    int seconds=30;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--seconds="))seconds=std::atoi(std::string(arg.substr(10)).c_str());
    }
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    VmmGuard guard;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    memory.Clear();
    auto frame=reader.Capture(ToolPolicy(true),true,false);
    if(!frame.valid){Log("ERROR: roster unreadable (enter a match).");return 1;}
    Log("Sampling %zu pawns for %d s: vitality life tag (PlayerState+0x%llX) distribution...",
        frame.players.size(),seconds,static_cast<unsigned long long>(Wardogs::Offsets::PlayerStateLifeTag));
    const auto deadline=Clock::now()+std::chrono::seconds(seconds);double lastReport=0;
    while(running&&Clock::now()<deadline){
        const double now=Seconds();
        if(now-lastReport>=5){
            lastReport=now;memory.Clear();
            frame=reader.Capture(ToolPolicy(true),true,false);
            if(!frame.valid)continue;
            int alive=0,critical=0,dead=0,unknown=0,noPawn=0;
            std::set<std::uint32_t> ids;
            for(const auto& p:frame.players){
                if(!p.pawn){++noPawn;continue;}
                if(p.lifeId)ids.insert(p.lifeId);
                switch(p.lifeKind){case 0:++alive;break;case 1:++critical;break;case 2:++dead;break;default:++unknown;}
            }
            std::string idList;for(const auto id:ids){if(!idList.empty())idList+=' ';char buf[16];std::snprintf(buf,sizeof buf,"0x%X",id);idList+=buf;}
            Log("pawns: alive %d | critical(downed) %d | dead %d | UNKNOWN %d | no pawn %d | tag ids: %s",
                alive,critical,dead,unknown,noPawn,idList.empty()?"-":idList.c_str());
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    Log("done. Expect: exactly three tag ids (alive/critical/dead) and zero UNKNOWN. Anyone downed during the window should appear in critical.");
    return 0;
}
// --find-actors: standalone discovery run for the level actor array.
static int FindActorsMode(int argc,char** argv){
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    VmmGuard guard;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    memory.Clear();
    auto frame=reader.Capture(ToolPolicy(true),true,false);
    if(!frame.valid){Log("ERROR: roster unreadable (enter a match).");return 1;}
    std::vector<std::uint64_t> pawns;
    for(const auto& p:frame.players)if(p.pawn)pawns.push_back(p.pawn);
    const auto world=reader.Ptr(base+Wardogs::Offsets::GWorld);
    Log("scanning for the level actor array (%zu known pawns as validators)...",pawns.size());
    const auto path=FindActorArray(reader,world,pawns);
    if(path.pawnHits<3){Log("ERROR: no TArray contained the roster pawns (best hit %d).",path.pawnHits);return 1;}
    Log("actor array: World+0x%02zX -> level, level+0x%02zX -> TArray | count %d | %d/%zu pawns inside",
        path.levelOffset,path.arrayOffset,path.count,path.pawnHits,pawns.size());
    Log("record these in Offsets.h as WorldPersistentLevel / LevelActors.");
    return 0;
}
// Type names for the discovery path (cached per type). Name reads miss often
// on a cold pool page, so Get retries with a cleared cache and logs one
// diagnostic per type; a type left "?" can be retried later with Retry.
struct TypeNames {
    Wardogs::Reader& reader;Dma::FrameMemory& memory;std::uint64_t base;
    std::unordered_map<std::uint64_t,std::string> names;std::unordered_set<std::uint64_t> missLogged;
    TypeNames(Wardogs::Reader& r,Dma::FrameMemory& m,std::uint64_t b):reader(r),memory(m),base(b){}
    std::size_t Size() const {return names.size();}
    std::vector<std::uint64_t> Unnamed() const {std::vector<std::uint64_t> out;for(const auto& [t,n]:names)if(n=="?")out.push_back(t);return out;}
    // Drops a cached "?" and reads again; true when the name is now known.
    bool Retry(std::uint64_t type){auto it=names.find(type);if(it==names.end()||it->second!="?")return false;names.erase(it);return Get(type)!="?";}
    const std::string& Get(std::uint64_t type){
        auto it=names.find(type);
        if(it!=names.end())return it->second;
        std::string name;std::uint32_t id{};
        // Name reads miss often on a cold pool page (2026-12-10: a placed
        // claymore's type came back '?' in two runs of three): retry.
        for(int attempt=0;attempt<5&&name.empty();++attempt){
            if(attempt)memory.Clear(); // a failed page stays failed until the cache is cleared
            reader.nameMissHold=0;
            if(type&&reader.Read(type+0x18,id)&&id)name=reader.Name(id);
        }
        if(name.empty()&&!missLogged.count(type)){missLogged.insert(type);
            const auto block=reader.Ptr(base+Wardogs::Offsets::GNames+0x10+std::uint64_t(id>>16)*8);
            std::uint16_t header{};std::uint8_t first[16]{};
            const bool headerRead=block&&reader.Read(block+std::uint64_t(id&0xFFFF)*8+8,header);
            const bool bytesRead=block&&reader.ReadRaw(block+std::uint64_t(id&0xFFFF)*8,first,16);
            // Is the page in RAM at all? A direct read (paging allowed) and a
            // virtual-to-physical lookup, apart from the scatter cache.
            const auto entryVa=block+std::uint64_t(id&0xFFFF)*8;
            std::uint8_t direct[16]{};DWORD got=0;ULONG64 pa=0;
            const bool directRead=block&&VMMDLL_MemReadEx(Dma::vmm,Dma::pid,entryVa,direct,16,&got,0)&&got==16;
            const bool mapped=block&&VMMDLL_MemVirt2Phys(Dma::vmm,Dma::pid,entryVa,&pa);
            Log("type-name-miss-page: id 0x%X entry 0x%llX direct read %s (len %d) | physical %s 0x%llX",id,static_cast<unsigned long long>(entryVa),
                directRead?"ok":"failed",directRead?(*reinterpret_cast<std::uint16_t*>(direct+8))>>6:0,mapped?"yes":"no",static_cast<unsigned long long>(pa));
            Log("type-name-miss: type 0x%llX id 0x%X (block %u, block ptr 0x%llX, header %s 0x%04X len %d, entry bytes %s %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X %02X)",
                static_cast<unsigned long long>(type),id,id>>16,static_cast<unsigned long long>(block),headerRead?"read":"unread",header,header>>6,bytesRead?"read":"unread",
                first[0],first[1],first[2],first[3],first[4],first[5],first[6],first[7],first[8],first[9],first[10],first[11],first[12],first[13],first[14],first[15]);
        }
        return names.emplace(type,name.empty()?std::string("?"):name).first->second;
    }
};
// --watch-projectiles: grenade/mortar discovery via MOTION, not spawns. Live
// finding 2026-11-14: grenades never appear as new pointers in the level actor
// list — the game pools projectile actors and toggles them, so spawn-diff
// detection sees nothing. Pooled grenades still teleport from the pool to the
// thrower and fly ballistically, so this mode tracks every non-pawn actor's
// position and flags anything that starts moving >5 m/s. Movers near the
// operator get 10 Hz slab captures; when motion stops (detonation/rest),
// float fields that counted down monotonically are reported as fuse-timer
// candidates. F8 marks are logged for timeline correlation but are no longer
// required for tracking.
// --watch-projectiles --classes: names every projectile type for the
// grenade/mortar indicator (design 2026-12-10). Logs a type histogram of the
// level actor list at start, then samples every actor's position on its
// root's world transform (0x1D0/0x1E0/0x210; the capture of 2026-12-10 found
// throwables and shells are new actors per throw or shot, not pooled) about
// three times a second. An actor whose position moves at projectile speed
// within the radius is tracked every 0.1 s with a 0x800 slab; when it leaves
// the list or comes to rest, the slabs are searched for a stored target point
// (a vector that never changes and sits near the end point) and a velocity
// field (a vector matching the measured velocity). --track=<name,...> follows
// actors whose type name contains one of the names from the moment they
// appear (or are already in the level), at full rate, without the motion sweep.
static int WatchProjectileClassesMode(int seconds,double radius,const std::vector<std::string>& trackNames){
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    VmmGuard guard;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    namespace O=Wardogs::Offsets;
    memory.Clear();
    auto frame=reader.Capture(ToolPolicy(false),false,false);
    for(int tries=0;!frame.valid&&tries<30&&running;++tries){ // first read after attach, or still loading
        if(tries%5==0)Log("waiting for the player read: %s",frame.status.c_str());
        std::this_thread::sleep_for(std::chrono::seconds(1));memory.Clear();frame=reader.Capture(ToolPolicy(false),false,false);}
    if(!frame.valid){Log("ERROR: %s (enter a match or the firing range).",frame.status.c_str());return 1;}
    std::vector<std::uint64_t> pawnList;
    for(const auto& p:frame.players)if(p.pawn)pawnList.push_back(p.pawn);
    if(frame.local.pawn&&std::find(pawnList.begin(),pawnList.end(),frame.local.pawn)==pawnList.end())pawnList.push_back(frame.local.pawn);
    // Firing range: only the local pawn (and maybe a few) exists, so accept
    // the array holding every pawn we know of, up to the usual 3.
    const int needHits=std::min<int>(3,int(pawnList.size()));
    const auto world=reader.Ptr(base+O::GWorld);
    const auto path=FindActorArray(reader,world,pawnList);
    if(needHits<1||path.pawnHits<needHits){Log("ERROR: actor array not found (%d of %d pawns matched).",path.pawnHits,needHits);return 1;}
    Log("actor array: World+0x%02zX/level+0x%02zX, %d actors, %d of %zu known pawns in it.",path.levelOffset,path.arrayOffset,path.count,path.pawnHits,pawnList.size());
    const auto level=reader.Ptr(world+path.levelOffset);
    Wardogs::Vector localPos=frame.local.position;
    auto readList=[&](std::vector<std::uint64_t>& out){
        out.clear();Wardogs::Array arr{};
        if(!reader.Read(level+path.arrayOffset,arr)||!Wardogs::Pointer(arr.data)||arr.count<=0||arr.count>=100000)return false;
        const int take=std::min(arr.count,20000);out.resize(take);
        if(!reader.ReadRaw(arr.data,out.data(),take*8)){out.clear();return false;}
        std::erase(out,0ull);return true;
    };
    TypeNames names(reader,memory,base);
    auto typeName=[&](std::uint64_t type)->const std::string&{return names.Get(type);};
    constexpr std::uint64_t PosOffsets[]={0x108,0x320,0x500};
    constexpr std::size_t RootSlot=3,Slots=4;
    struct Info {std::uint64_t type{},root{};std::array<Wardogs::Vector,Slots> pos{};std::array<bool,Slots> primed{};double sampled{};int fast{};};
    std::unordered_map<std::uint64_t,Info> table;
    std::unordered_set<std::uint64_t> atStart;
    auto addActor=[&](std::uint64_t a){
        auto& info=table[a];
        info.type=reader.Ptr(a+O::UObjectClass);
        info.root=reader.Ptr(a+O::ActorRootComponent);
    };
    std::vector<std::uint64_t> actors;
    if(!readList(actors)){Log("ERROR: actor list unreadable.");return 1;}
    memory.Clear();
    for(const auto a:actors){atStart.insert(a);addActor(a);}
    {
        std::map<std::uint64_t,int> counts;
        for(const auto& [a,info]:table)++counts[info.type];
        std::vector<std::pair<int,std::uint64_t>> sorted;
        for(const auto& [t,c]:counts)sorted.push_back({c,t});
        std::sort(sorted.begin(),sorted.end(),[](const auto& x,const auto& y){return x.first>y.first;});
        for(const auto& [c,t]:sorted)Log("class-histogram: %d type 0x%llX '%s'",c,static_cast<unsigned long long>(t),typeName(t).c_str());
    }
    Log("actor array live: %zu actors, %zu types. Watching %d s, radius %.0f m.",table.size(),names.Size(),seconds,radius);
    Log("PROTOCOL: throw each grenade type and fire mortar shells (F8 at each release/launch); one shell onto flat ground next to you; one launcher round if available.");
    struct Track {std::uint64_t type{},root{};std::size_t slot{};std::uint64_t addr{};double started{},lastMove{};bool named{};
        std::vector<double> times;std::vector<Wardogs::Vector> positions;std::vector<std::array<std::uint8_t,0x800>> slabs;
        std::array<std::uint8_t,0x400> rootFirst{},rootLast{};bool haveRoot{};};
    std::unordered_map<std::uint64_t,Track> tracked;
    auto slotName=[&](std::size_t s){static char buf[24];if(s==RootSlot)std::snprintf(buf,sizeof(buf),"root+0x%llX",static_cast<unsigned long long>(O::SceneRelativeLocation));
        else std::snprintf(buf,sizeof(buf),"+0x%llX",static_cast<unsigned long long>(PosOffsets[s]));return std::string(buf);};
    auto finish=[&](std::uint64_t a,Track& t,const char* reason){
        const auto last=t.positions.empty()?Wardogs::Vector{}:t.positions.back();
        // Named tracks: first and last actor and root bytes to track-dumps\ for
        // offline comparison (2026-12-10: mine placement preview vs placed mine).
        if(t.named&&!t.slabs.empty()){
            std::filesystem::create_directories("track-dumps");
            char path[96];std::snprintf(path,sizeof(path),"track-dumps/%llX-%s.bin",static_cast<unsigned long long>(a),reason);
            if(FILE* f=std::fopen(path,"wb")){
                std::fwrite(t.slabs.front().data(),1,0x800,f);std::fwrite(t.slabs.back().data(),1,0x800,f);
                std::fwrite(t.rootFirst.data(),1,0x400,f);std::fwrite(t.rootLast.data(),1,0x400,f);std::fclose(f);
                Log("projectile-dump: actor 0x%llX '%s' %s (%zu samples, root %s)",static_cast<unsigned long long>(a),typeName(t.type).c_str(),path,t.slabs.size(),t.haveRoot?"yes":"no");
            }
        }
        Log("projectile-end: actor 0x%llX '%s' reason %s flight %.2f s lastpos %.0f,%.0f,%.0f you %.0f,%.0f,%.0f",
            static_cast<unsigned long long>(a),typeName(t.type).c_str(),reason,t.times.empty()?0.:t.times.back()-t.started,
            last.x,last.y,last.z,localPos.x,localPos.y,localPos.z);
        const std::size_t n=t.slabs.size();
        if(n<3)return;
        int constants=0,velocities=0;
        for(std::size_t o=0;o+sizeof(Wardogs::Vector)<=0x800;o+=8){
            std::vector<Wardogs::Vector> v(n);
            for(std::size_t i=0;i<n;++i)std::memcpy(&v[i],t.slabs[i].data()+o,sizeof(Wardogs::Vector));
            if(!v[0].Valid()||(v[0].x==0&&v[0].y==0&&v[0].z==0))continue;
            if(t.slot!=RootSlot&&o==PosOffsets[t.slot])continue;
            bool constant=true;
            for(std::size_t i=1;i<n&&constant;++i)constant=(v[i]-v[0]).Length()<1;
            if(constant&&constants<8&&(v[0]-last).Length()<5000){
                Log("projectile-field: actor 0x%llX +0x%03zX constant-vector %.0f,%.0f,%.0f",static_cast<unsigned long long>(a),o,v[0].x,v[0].y,v[0].z);++constants;}
            if(constant||velocities>=8)continue;
            int match=0,usable=0;
            for(std::size_t i=0;i+1<n;++i){
                const double dt=t.times[i+1]-t.times[i];if(dt<=0.01)continue;
                const auto d=t.positions[i+1]-t.positions[i];
                const Wardogs::Vector vel{d.x/dt,d.y/dt,d.z/dt};
                if(vel.Length()<100)continue;++usable;
                if((v[i]-vel).Length()<=0.1*vel.Length())++match;
            }
            if(usable>=2&&match>=0.8*usable){
                Log("projectile-field: actor 0x%llX +0x%03zX velocity-match %.0f,%.0f,%.0f",static_cast<unsigned long long>(a),o,v[0].x,v[0].y,v[0].z);++velocities;}
        }
        if(!constants&&!velocities)Log("projectile-field: actor 0x%llX none",static_cast<unsigned long long>(a));
    };
    // --track= also follows matching actors already in the level (placed
    // mines and claymores), logged as projectile-present.
    for(const auto& [a,e]:table){
        const auto& nm=typeName(e.type);
        for(const auto& want:trackNames)if(nm.find(want)!=std::string::npos&&e.root){
            auto& t=tracked[a];t.type=e.type;t.root=e.root;t.slot=RootSlot;
            t.addr=e.root+O::SceneRelativeLocation;t.started=Seconds();t.lastMove=t.started;t.named=true;
            Log("projectile-present: actor 0x%llX '%s'",static_cast<unsigned long long>(a),nm.c_str());break;}
    }
    const auto deadline=Clock::now()+std::chrono::seconds(seconds);
    double lastList=Seconds(),lastRoster=Seconds(),lastBeat=0,lastNameRetry=Seconds();std::size_t cursor=0;bool f8Held=false;
    while(running&&Clock::now()<deadline){
        memory.Clear();
        const double now=Seconds();
        const bool f8=(GetAsyncKeyState(VK_F8)&0x8000)!=0;
        if(f8&&!f8Held)Log("MARK: release at t=%.1f",now);
        f8Held=f8;
        if(now-lastRoster>=1){
            lastRoster=now;
            if(Wardogs::Vector p{};frame.local.pawn&&reader.Read(reader.Ptr(frame.local.pawn+O::ActorRootComponent)+O::SceneRelativeLocation,p)&&p.Valid())localPos=p;
        }
        if(now-lastList>=0.25){
            lastList=now;
            if(readList(actors)){
                std::unordered_set<std::uint64_t> current(actors.begin(),actors.end());
                // Unnamed types are retried when a new actor of that type
                // appears and every 2 s (2026-12-10: the claymore's name page was
                // out of RAM; does placing one bring it back?).
                auto retryName=[&](std::uint64_t type){
                    if(names.Retry(type))if(const auto& nm=typeName(type);nm!="?")Log("type-name-late: type 0x%llX '%s' readable at t=%.1f",static_cast<unsigned long long>(type),nm.c_str(),now);
                };
                if(now-lastNameRetry>=2){lastNameRetry=now;
                    for(const auto t:names.Unnamed())retryName(t);}
                for(const auto a:actors)if(!table.count(a)){addActor(a);retryName(table[a].type);
                    const auto& nm=typeName(table[a].type);
                    Log("new-actor: 0x%llX '%s'",static_cast<unsigned long long>(a),nm.c_str());
                    // --track=: follow named types from the moment they appear,
                    // whether or not they move (shell flights, stuck C4).
                    for(const auto& want:trackNames)if(nm.find(want)!=std::string::npos&&table[a].root){
                        auto& t=tracked[a];t.type=table[a].type;t.root=table[a].root;t.slot=RootSlot;
                        t.addr=table[a].root+O::SceneRelativeLocation;t.started=now;t.lastMove=now;t.named=true;
                        Log("projectile-born: actor 0x%llX '%s'",static_cast<unsigned long long>(a),nm.c_str());break;}}
                for(auto it=tracked.begin();it!=tracked.end();){
                    if(!current.count(it->first)){finish(it->first,it->second,"vanished");it=tracked.erase(it);}else ++it;}
                std::erase_if(table,[&](const auto& e){return !current.count(e.first);});
                actors.assign(current.begin(),current.end());
            }
        }
        // Sweep a third of the table per 0.1 s tick, one batch.
        std::vector<Wardogs::Reader::Range> ranges;std::vector<std::uint64_t> chunk;
        const std::size_t take=trackNames.empty()?actors.size()/3+1:0; // named tracking only: no motion sweep, full 10 Hz
        for(std::size_t k=0;k<take&&!actors.empty();++k){
            if(cursor>=actors.size())cursor=0;
            const auto a=actors[cursor++];
            if(tracked.count(a))continue;
            auto it=table.find(a);if(it==table.end())continue;
            chunk.push_back(a);
            ranges.push_back({a+0x100,0x420});
            if(it->second.root)ranges.push_back({it->second.root+O::SceneRelativeLocation,sizeof(Wardogs::Vector)});
        }
        for(const auto& [a,t]:tracked)ranges.push_back({a,0x800});
        memory.Prefetch(ranges);
        for(const auto a:chunk){
            auto& info=table[a];
            std::array<std::uint8_t,0x420> s{};
            if(!reader.ReadRaw(a+0x100,s.data(),s.size()))continue;
            const double dt=info.sampled?now-info.sampled:0;info.sampled=now;
            bool anyFast=false;
            for(std::size_t slot=0;slot<Slots;++slot){
                Wardogs::Vector p{};
                if(slot==RootSlot){if(!info.root||!reader.Read(info.root+O::SceneRelativeLocation,p))continue;}
                else std::memcpy(&p,s.data()+(PosOffsets[slot]-0x100),sizeof(p));
                if(!p.Valid()||(p.x==0&&p.y==0&&p.z==0)){info.primed[slot]=false;continue;}
                if(!info.primed[slot]||dt<=0){info.pos[slot]=p;info.primed[slot]=true;continue;}
                const double moved=(p-info.pos[slot]).Length()/100.,speed=moved/dt;
                const double dist=(p-localPos).Length()/100.;
                info.pos[slot]=p;
                if(moved>100||speed<5||speed>400||dist>radius)continue;
                anyFast=true;
                if(++info.fast<2||tracked.count(a))continue;
                float fFC=std::numeric_limits<float>::quiet_NaN(),f104=fFC;
                reader.Read(a+0xFC,fFC);reader.Read(a+0x104,f104);
                Log("projectile-moving: actor 0x%llX type '%s' (0x%llX) pooled=%s posoff %s speed %.0f dist %.0f fuseFC %.2f fuse104 %.2f",
                    static_cast<unsigned long long>(a),typeName(info.type).c_str(),static_cast<unsigned long long>(info.type),
                    atStart.count(a)?"yes":"no",slotName(slot).c_str(),speed,dist,fFC,f104);
                auto& t=tracked[a];t.type=info.type;t.root=info.root;t.slot=slot;t.addr=slot==RootSlot?info.root+O::SceneRelativeLocation:a+PosOffsets[slot];
                t.started=now;t.lastMove=now;
                break;
            }
            if(!anyFast)info.fast=0;
        }
        for(auto it=tracked.begin();it!=tracked.end();){
            const auto a=it->first;auto& t=it->second;
            std::array<std::uint8_t,0x800> slab{};
            Wardogs::Vector p{};
            const bool got=reader.ReadRaw(a,slab.data(),slab.size())&&reader.Read(t.addr,p)&&p.Valid();
            if(!got){++it;continue;}
            // World transform of the root (the player reader tries 0x1D0/0x1E0/0x210):
            // follows an attached projectile (stuck C4) where the relative location
            // does not, so motion is judged on it when one is readable.
            std::string world;Wardogs::Vector judged=p;bool haveWorld=false;
            for(const int off:{0x1D0,0x1E0,0x210}){Wardogs::Transform tr{};char b[80];
                if(t.root&&reader.Read(t.root+off,tr)&&tr.Valid()){std::snprintf(b,sizeof(b)," world+0x%X %.0f,%.0f,%.0f",off,tr.translation.x,tr.translation.y,tr.translation.z);world+=b;
                    if(!haveWorld){judged=tr.translation;haveWorld=true;}}}
            p=judged;
            if(!t.named&&!t.positions.empty()&&(p-t.positions.back()).Length()/100.>100){finish(a,t,"snap");it=tracked.erase(it);continue;}
            if(t.positions.empty()||(p-t.positions.back()).Length()>1)t.lastMove=now;
            if(t.named?now-t.started>120:now-t.lastMove>(haveWorld?3.:1.)){finish(a,t,"still");it=tracked.erase(it);continue;}
            float fFC{};std::memcpy(&fFC,slab.data()+0xFC,4);
            Wardogs::Vector rel{};reader.Read(t.addr,rel);
            world+=" rel "+std::to_string(long(rel.x))+","+std::to_string(long(rel.y))+","+std::to_string(long(rel.z));
            Log("projectile-track: actor 0x%llX t=%.2f pos %.0f,%.0f,%.0f fuseFC %.2f%s",static_cast<unsigned long long>(a),now-t.started,p.x,p.y,p.z,fFC,world.c_str());
            t.times.push_back(now);t.positions.push_back(p);
            if(t.slabs.size()<200)t.slabs.push_back(slab);
            else t.slabs.back()=slab; // keep the latest as the last sample
            if(t.named&&t.root){std::array<std::uint8_t,0x400> rb{};
                if(reader.ReadRaw(t.root,rb.data(),rb.size())){if(!t.haveRoot)t.rootFirst=rb;t.rootLast=rb;t.haveRoot=true;}}
            ++it;
        }
        if(now-lastBeat>=10){lastBeat=now;Log("watch: %zu actors, %zu types named, %zu tracked",table.size(),names.Size(),tracked.size());}
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    for(auto& [a,t]:tracked)finish(a,t,"timeout");
    return 0;
}
static int WatchProjectilesMode(int argc,char** argv){
    int seconds=300;double radius=60;std::uint64_t hotClass=0;std::uint64_t hotPosOff=0x500;
    for(int i=2;i<argc;++i)if(std::string_view(argv[i])=="--classes"){
        std::vector<std::string> trackNames;
        for(int k=2;k<argc;++k){const std::string_view arg(argv[k]);
            if(arg.starts_with("--track=")){std::string list(arg.substr(8));std::size_t at=0;
                while(at<=list.size()){const auto comma=list.find(',',at);const auto part=list.substr(at,comma==std::string::npos?std::string::npos:comma-at);
                    if(!part.empty())trackNames.push_back(part);if(comma==std::string::npos)break;at=comma+1;}}
            if(arg.starts_with("--seconds="))seconds=std::atoi(std::string(arg.substr(10)).c_str());
            if(arg.starts_with("--radius="))radius=std::atof(std::string(arg.substr(9)).c_str());}
        return WatchProjectileClassesMode(seconds,radius,trackNames);
    }
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--seconds="))seconds=std::atoi(std::string(arg.substr(10)).c_str());
        if(arg.starts_with("--radius="))radius=std::atof(std::string(arg.substr(9)).c_str());
        if(arg.starts_with("--class=")){
            const std::string value(arg.substr(8));char* end=nullptr;
            hotClass=std::strtoull(value.c_str(),&end,16);
        }
        if(arg.starts_with("--posoff=")){
            const std::string value(arg.substr(9));char* end=nullptr;
            hotPosOff=std::strtoull(value.c_str(),&end,16);
        }
    }
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    VmmGuard guard;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    namespace O=Wardogs::Offsets;
    memory.Clear();
    auto frame=reader.Capture(ToolPolicy(true),true,false);
    if(!frame.valid){Log("ERROR: roster unreadable (enter a match).");return 1;}
    std::unordered_set<std::uint64_t> pawns;
    for(const auto& p:frame.players)if(p.pawn)pawns.insert(p.pawn);
    const auto world=reader.Ptr(base+O::GWorld);
    const auto path=FindActorArray(reader,world,{pawns.begin(),pawns.end()});
    if(path.pawnHits<3){Log("ERROR: actor array not found (run --find-actors first).");return 1;}
    const auto level=reader.Ptr(world+path.levelOffset);
    Log("actor array live: World+0x%02zX/level+0x%02zX, %d actors. Watching %d s, motion radius %.0f m.",path.levelOffset,path.arrayOffset,path.count,seconds,radius);
    Log("PROTOCOL: throw grenades as normal; anything that starts moving near you is logged and slabbed automatically. F8 optional (timeline marks).");
    constexpr std::size_t slabSize=0x600,slotCount=slabSize/4;
    struct Tracked {
        std::uint64_t cls{};double started{};Wardogs::Vector first{},last{};
        std::vector<std::array<float,slotCount>> slabs;int samples{};
        std::uint64_t posAddr{}; // pooled-projectile path: read position from the struct field directly
    };
    std::unordered_map<std::uint64_t,Tracked> tracked;
    auto finalize=[&](std::uint64_t a,Tracked& t,double now,const char* reason){
        const double life=now-t.started;
        const double dist=(t.last-t.first).Length()/100.;
        Log("%s 0x%llX class 0x%llX | %.1f s | moved %.1f m | samples %d",reason,
            static_cast<unsigned long long>(a),static_cast<unsigned long long>(t.cls),life,dist,t.samples);
        if(t.slabs.size()<3)return;
        int reported=0;
        for(std::size_t slot=0;slot<slotCount&&reported<8;++slot){
            const float first=t.slabs.front()[slot],lastv=t.slabs.back()[slot];
            if(!std::isfinite(first)||!std::isfinite(lastv)||first<=0.1f||first>1e5f)continue;
            if(lastv>=first*0.5f)continue;
            bool monotonic=true;
            for(std::size_t k=1;k<t.slabs.size();++k)
                if(t.slabs[k][slot]>t.slabs[k-1][slot]+first*0.05f){monotonic=false;break;}
            if(monotonic){Log("  fuse candidate +0x%03zX: %.2f -> %.2f over %.1f s",slot*4,first,lastv,life);++reported;}
        }
        if(!reported)Log("  no clean countdown floats; check slab manually via --probe-addr");
    };
    struct ActorInfo {std::uint64_t root{},cls{};Wardogs::Vector pos{};bool primed{},moving{};double moveStart{};Wardogs::Vector moveFrom{};int fastSamples{};double traveled{};double lastSample{};};
    std::unordered_map<std::uint64_t,ActorInfo> table;
    std::unordered_map<std::uint64_t,ActorInfo>::iterator scanCursor=table.end();
    std::unordered_set<std::uint64_t> previous;
    Wardogs::Vector localPos=frame.local.position;
    bool f8Held=false;double lastBeat=0,lastList=0,lastRoster=0,watchNearUntil=0,markAt=0,lastHotDiag=0;
    std::vector<double> pendingScans;
    // Post-scan candidates are promoted straight into `tracked` (see addWatch).
    const auto deadline=Clock::now()+std::chrono::seconds(seconds);
    while(running&&Clock::now()<deadline){
        memory.Clear(); // fresh pages every pass: positions/slabs were frozen between the 2 s roster clears (fixed 2026-11-20)
        const double now=Seconds();
        const bool f8=(GetAsyncKeyState(VK_F8)&0x8000)!=0;
        if(f8&&!f8Held){
            Log("MARK: throw at t=%.1f",now);
            watchNearUntil=now+3;markAt=now;pendingScans={0.3,1.0,1.8};
            if(hotClass){int n=0;for(const auto& [a,info]:table)if(info.cls==hotClass)++n;
                Log("  hot-class actors currently in table: %d",n);}
            int nearCount=0;
            for(const auto& [a,info]:table){
                if(!info.root||!info.primed)continue;
                const double d=(info.pos-localPos).Length()/100.;
                if(d>25)continue;
                if(nearCount++<10)Log("  near actor class 0x%llX at %.1f m",static_cast<unsigned long long>(info.cls),d);
            }
            Log("  %d rooted non-pawn actors within 25 m",nearCount);
        }
        f8Held=f8;
        if(now-lastRoster>=2){ // refresh local position + roster pawns
            lastRoster=now;memory.Clear();
            frame=reader.Capture(ToolPolicy(true),true,false);
            if(frame.valid){localPos=frame.local.position;pawns.clear();
                for(const auto& p:frame.players)if(p.pawn)pawns.insert(p.pawn);}
        }
        if(now-lastList>=0.5){
            lastList=now;
            Wardogs::Array arr{};
            if(level&&reader.Read(level+path.arrayOffset,arr)&&Wardogs::Pointer(arr.data)&&arr.count>0&&arr.count<100000){
                const int take=std::min(arr.count,20000);
                std::vector<std::uint64_t> entries(take);
                if(reader.ReadRaw(arr.data,entries.data(),take*8)){
                    std::unordered_set<std::uint64_t> current(entries.begin(),entries.end());
                    // Root pointers + class for newly seen actors (one-time reads).
                    for(const auto a:current){
                        if(!a||table.count(a)||pawns.count(a))continue;
                        auto& info=table[a];
                        info.cls=reader.Ptr(a+0x10);
                        if(const auto root=reader.Ptr(a+O::ActorRootComponent))info.root=root;
                    }
                    for(auto it=tracked.begin();it!=tracked.end();){ // vanished while tracked
                        if(!current.count(it->first)){finalize(it->first,it->second,now,"vanished");it=tracked.erase(it);}else ++it;
                    }
                    previous=std::move(current);
                }
            }
            scanCursor=table.begin(); // diff may have rehashed the table
        }
        // Chunked position pass: ~1/5 of the table per tick. A full sweep still
        // takes ~0.5 s, but the 10 Hz tracked sampling below never starves
        // behind thousands of reads in a single tick.
        if(!table.empty()){
            const std::size_t chunk=table.size()/5+1;
            auto it=scanCursor;
            for(std::size_t n=0;n<chunk;++n){
                if(it==table.end())it=table.begin();
                auto& [a,info]=*it;++it;
                if(!info.root)continue;
                Wardogs::Vector pos{};
                if(!reader.Read(info.root+O::SceneRelativeLocation,pos)||!pos.Valid())continue;
                const double adt=info.lastSample?now-info.lastSample:0;
                info.lastSample=now;
                if(!info.primed||adt<=0){info.pos=pos;info.primed=true;continue;}
                const double delta=(pos-info.pos).Length()/100.;
                if(delta>1&&now<watchNearUntil){ // diagnostic: anything near the operator that budged after a mark
                    const double d=(pos-localPos).Length()/100.;
                    if(d<30)Log("near-mover class 0x%llX delta %.1f m at %.0f m from you",static_cast<unsigned long long>(info.cls),delta,d);
                }
                if(delta>100){info.pos=pos;info.moving=false;info.fastSamples=0;info.traveled=0;continue;} // teleport, not motion
                const double speed=delta/std::max(0.05,adt);
                if(speed>=5&&speed<=60){ // plausible thrown/fired projectile band
                    info.traveled+=delta;
                    if(!info.moving&&++info.fastSamples>=2){ // sustained motion only
                        info.moving=true;info.moveStart=now;info.moveFrom=pos;
                        const double nearDist=(pos-localPos).Length()/100.;
                        Log("motion start class 0x%llX at %.0f,%.0f,%.0f | %.0f m/s | %.0f m from you%s",
                            static_cast<unsigned long long>(info.cls),pos.x,pos.y,pos.z,speed,nearDist,
                            nearDist<=radius?" -> TRACKING":"");
                        if(nearDist<=radius){
                            auto& t=tracked[a];t.cls=info.cls;t.started=now;t.first=pos;t.last=pos;
                        }
                    }
                }else if(info.moving&&speed<1){
                    info.moving=false;
                    Log("motion stop class 0x%llX after %.1f s, traveled %.1f m",
                        static_cast<unsigned long long>(info.cls),now-info.moveStart,info.traveled);
                    if(auto t=tracked.find(a);t!=tracked.end()){t->second.last=pos;finalize(a,t->second,now,"rest/detonation");tracked.erase(t);}
                    info.fastSamples=0;info.traveled=0;
                }else if(speed<1){info.fastSamples=0;info.traveled=0;}
                info.pos=pos;
            }
            scanCursor=it;
        }
        // Unrooted-actor scan 0.4 s after a mark: the thrown projectile is at
        // the operator's hand, so any component reading within 5 m of him that
        // lives on an actor WITHOUT the standard root offset is the projectile.
        if(!pendingScans.empty()&&now>=markAt+pendingScans.front()){
            pendingScans.erase(pendingScans.begin());
            // Promote every candidate straight into `tracked` (position + slab
            // capture): the class pointer is not stable across matches, so the
            // grenade is identified BEHAVIORALLY — it sits at the operator's
            // hand, then snaps 13+ km back to the pool on detonation.
            auto addWatch=[&](std::uint64_t actor,std::uint64_t addr,std::uint64_t cls,const Wardogs::Vector& p){
                if(tracked.count(actor))return;
                auto& t=tracked[actor];t.cls=cls;t.started=now;t.first=p;t.last=p;t.posAddr=addr;};
            int scanned=0,hits=0;
            for(const auto& [a,info]:table){
                ++scanned;
                std::array<std::uint64_t,0x600/8> slab{};
                if(!reader.ReadRaw(a,slab.data(),sizeof(slab)))continue;
                if(!info.root)for(std::size_t o=0;o<slab.size();++o){ // component hunt only for unrooted actors
                    const auto comp=slab[o];
                    if(comp<0x10000||comp>=0x800000000000)continue;
                    Wardogs::Vector p{};
                    if(!reader.Read(comp+O::SceneRelativeLocation,p)||!p.Valid())continue;
                    const double d=(p-localPos).Length()/100.;
                    if(d<5){Log("projectile-candidate: actor 0x%llX class 0x%llX | component at actor+0x%03zX | %.1f m from you",
                        static_cast<unsigned long long>(a),static_cast<unsigned long long>(info.cls),o*8,d);
                        addWatch(a,comp+O::SceneRelativeLocation,info.cls,p);++hits;}
                }
                // Direct struct scan: pooled projectiles often carry position in a
                // replicated-movement field on the actor itself (no scene root).
                const auto* bytes=reinterpret_cast<const std::uint8_t*>(slab.data());
                for(std::size_t o=0;o+sizeof(Wardogs::Vector)<=sizeof(slab);o+=8){
                    Wardogs::Vector p;std::memcpy(&p,bytes+o,sizeof(p));
                    if(!p.Valid())continue;
                    const double d=(p-localPos).Length()/100.;
                    if(d<5){Log("projectile-candidate: actor 0x%llX class 0x%llX | position AT actor+0x%03zX | %.1f m from you%s",
                        static_cast<unsigned long long>(a),static_cast<unsigned long long>(info.cls),o,d,
                        hotClass&&info.cls==hotClass?" -> HOT CLASS, TRACKING":"");
                        addWatch(a,a+o,info.cls,p);
                        ++hits;}
                }
            }
            Log("post-throw scan: %d actors checked, %d candidates at your position",scanned,hits);
        }
        if(hotClass&&now<watchNearUntil+2){ // poll hot-class actors directly for ~5s after each mark
            int n=0,bad=0;double nearest=1e9;
            for(const auto& [a,info]:table){
                if(info.cls!=hotClass)continue;++n;
                Wardogs::Vector p{};
                if(!reader.Read(a+hotPosOff,p)||!p.Valid()){++bad;continue;}
                const double d=(p-localPos).Length()/100.;
                if(d<nearest)nearest=d;
                if(d<25&&!tracked.count(a)){
                    Log("HOT CLASS actor 0x%llX acquired at %.1f m",static_cast<unsigned long long>(a),d);
                    auto& t=tracked[a];t.cls=info.cls;t.started=now;t.first=p;t.last=p;t.posAddr=a+hotPosOff;
                }
            }
            if(now-lastHotDiag>=1){lastHotDiag=now;
                if(n)Log("  hot-class: %d in table, nearest %.1f m%s",n,nearest,bad?" (some pos reads failed)":"");
                else Log("  hot-class: NONE in table (class address stale? watch post-throw scan for the new class)");
            }
        }
        for(auto it=tracked.begin();it!=tracked.end();){ // 10 Hz position + slab for tracked actors
            auto& [a,t]=*it;
            if(t.posAddr){
                Wardogs::Vector prev=t.last,p{};
                if(reader.Read(t.posAddr,p)&&p.Valid()){
                    if(t.samples>0&&(p-prev).Length()/100.>100){ // snapped back to the pool: flight over
                        finalize(a,t,now,"returned-to-pool");it=tracked.erase(it);continue;
                    }
                    t.last=p;
                }
            }
            else if(const auto root=reader.Ptr(a+O::ActorRootComponent))reader.Read(root+O::SceneRelativeLocation,t.last);
            ++t.samples;
            const double age=now-t.started,moved=(t.last-t.first).Length()/100.;
            if(age>8&&moved<50){ // gear never leaves the operator: drop it
                Log("  candidate 0x%llX class 0x%llX static after %.0f s (gear), dropping",
                    static_cast<unsigned long long>(a),static_cast<unsigned long long>(t.cls),age);
                it=tracked.erase(it);continue;
            }
            if(age>30){finalize(a,t,now,"lifetime-end");it=tracked.erase(it);continue;}
            if(t.samples%5==1&&moved>2)Log("  traj 0x%llX: %.0f,%.0f,%.0f (%.1f m from start)",
                static_cast<unsigned long long>(a),t.last.x,t.last.y,t.last.z,moved);
            std::array<float,slotCount> slab{};
            if(reader.ReadRaw(a,slab.data(),slabSize))t.slabs.push_back(slab);
            if(t.slabs.size()>400)t.slabs.erase(t.slabs.begin());
            ++it;
        }
        if(now-lastBeat>=15){Log("heartbeat: %d actors | %zu rooted | %zu tracked",path.count,table.size(),tracked.size());lastBeat=now;}
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    for(auto& [a,t]:tracked)finalize(a,t,Seconds(),"exit-cleanup");
    return 0;
}
// --watch-throw [--seconds=N] (grenade path preview plan, task 2). One live
// session answers what the throw preview needs; the log reads top-down and
// ends with a SUMMARY. What it watches:
//  - the game PC's mouse buttons through its kernel key-state array (as
//    TargetKeys and the overlay's KeyWorker): LMB/RMB/MMB/XB1/XB2 edges every
//    ~20 ms with the held item's tag;
//  - the local held item (Inventory -> HeldItem -> ItemId), decoded on change;
//  - while LMB or RMB is down with a grenade in hand: the held item's first
//    0x800 bytes and 0x400 of each object it points to in its first 0x200,
//    every 100 ms, with idle baselines every 250 ms before the press. After
//    release: floats/doubles that ran at 0.7-1.3 s/s (cook timer), fields set
//    only at press or release (throw state), and across holds the fields that
//    differ by button (throw mode);
//  - each throw: camera and pawn at button down and up, then the grenade-type
//    actor that appears near the player, sampled at ~30 Hz until it vanishes,
//    and a per-throw summary (camera-space origin, initial speed, pitch
//    offset, first impact, rest, lifetime). The fit itself is done offline;
//  - per world: world and level outer-chain names and FString fields (world
//    name), the PE header and version resource (build id), buildable-looking
//    actor types; then buildables placed or removed, with a slab diff each
//    second (destruction signal).
// Read-only: nothing is written to game memory.
static FILE* throwLogFile=nullptr;
static void ThrowLog(const char* format,...){
    char line[4096];
    va_list args;va_start(args,format);std::vsnprintf(line,sizeof(line),format,args);va_end(args);
    Log("%s",line);
    if(throwLogFile){
        SYSTEMTIME t;GetLocalTime(&t);
        std::fprintf(throwLogFile,"[%02u:%02u:%02u.%03u] %s\n",t.wHour,t.wMinute,t.wSecond,t.wMilliseconds,line);
        std::fflush(throwLogFile);
    }
}
namespace ThrowWatch {
constexpr std::uint32_t ItemSlot=0xFFFFFFFFu;
constexpr std::size_t ItemSlab=0x800,ChildScan=0x200,ChildSlab=0x400,MaxChildren=48;
constexpr std::size_t BuildWindow=0x200,BuildSecondAt=0x280,MaxWatchedBuildables=48;
struct ObjSnap {std::uint32_t slot{};std::uint64_t address{};std::vector<std::uint8_t> bytes;};
struct Snap {double t{};std::uint64_t item{};std::vector<ObjSnap> objs;bool valid{};};
inline const ObjSnap* Find(const Snap& s,std::uint32_t slot,std::uint64_t address){
    for(const auto& o:s.objs)if(o.slot==slot&&o.address==address)return &o;
    return nullptr;
}
inline std::uint32_t U32(const ObjSnap& o,std::size_t off){std::uint32_t v{};std::memcpy(&v,o.bytes.data()+off,4);return v;}
inline std::uint64_t U64(const ObjSnap& o,std::size_t off){std::uint64_t v{};std::memcpy(&v,o.bytes.data()+off,8);return v;}
inline double F32(const ObjSnap& o,std::size_t off){float v{};std::memcpy(&v,o.bytes.data()+off,4);return v;}
inline double F64(const ObjSnap& o,std::size_t off){double v{};std::memcpy(&v,o.bytes.data()+off,8);return v;}
inline float AsFloat(std::uint32_t v){float f{};std::memcpy(&f,&v,4);return f;}
inline bool Zero(const Wardogs::Vector& v){return v.x==0&&v.y==0&&v.z==0;}
inline double WrapDegrees(double a){while(a>180)a-=360;while(a<-180)a+=360;return a;}
// Camera basis from an FRotator (pitch, yaw, roll in degrees; roll ignored):
// UE axes, x forward, y right, z up.
struct Axes {Wardogs::Vector forward,right,up;};
inline Axes CameraAxes(const Wardogs::Vector& rotation){
    constexpr double r=3.14159265358979323846/180.;
    const double p=rotation.x*r,y=rotation.y*r;
    return {{std::cos(p)*std::cos(y),std::cos(p)*std::sin(y),std::sin(p)},{-std::sin(y),std::cos(y),0},
        {-std::sin(p)*std::cos(y),-std::sin(p)*std::sin(y),std::cos(p)}};
}
// FQuat -> FRotator (pitch, yaw, roll degrees), as UE's FQuat::Rotator.
inline Wardogs::Vector QuatToRotator(const Wardogs::Quaternion& q){
    constexpr double d=180./3.14159265358979323846;
    const double singularity=q.z*q.x-q.w*q.y;
    const double yaw=std::atan2(2*(q.w*q.z+q.x*q.y),1-2*(q.y*q.y+q.z*q.z))*d;
    const double pitch=std::asin(std::clamp(2*singularity,-1.,1.))*d;
    const double roll=std::atan2(-2*(q.w*q.x+q.y*q.z),1-2*(q.x*q.x+q.y*q.y))*d;
    return {pitch,yaw,roll};
}
inline bool GrenadeLikeTag(const std::string& tag){
    if(Wardogs::IsLethalGrenadeTag(tag))return true;
    const auto l=LowerStr(tag);
    return l.find("grenade")!=std::string::npos||l.find("molotov")!=std::string::npos;
}
inline bool GrenadeLikeType(const std::string& name){
    if(const auto* t=Wardogs::ClassifyProjectileType(name))return t->kind==Wardogs::ProjectileKind::Grenade;
    const auto l=LowerStr(name);
    if(l.find("volume")!=std::string::npos||l.find("field")!=std::string::npos)return false;
    return l.find("grenade")!=std::string::npos||l.find("throwable")!=std::string::npos||l.find("molotov")!=std::string::npos;
}
constexpr std::array<const char*,9> BuildablePatterns{"buildable","fortif","sandbag","barricade","barrier","wall","deployable","placeable","construct"};
inline bool BuildableLike(const std::string& name){
    const auto l=LowerStr(name);
    for(const auto* w:BuildablePatterns)if(l.find(w)!=std::string::npos)return true;
    return false;
}
// A printable-ASCII FString (TArray<char16_t> with its terminator) at slot.
inline bool FStringAt(Wardogs::Reader& reader,const std::uint8_t* slot,std::string& out){
    Wardogs::Array a{};std::memcpy(&a,slot,sizeof(a));
    if(!Wardogs::Pointer(a.data)||a.count<3||a.count>260||a.capacity<a.count||a.capacity>4096)return false;
    std::vector<char16_t> chars(std::size_t(a.count));
    if(!reader.ReadRaw(a.data,chars.data(),chars.size()*2)||chars.back()!=0)return false;
    out.clear();
    for(std::size_t i=0;i+1<chars.size();++i){const auto c=chars[i];if(c<32||c>126)return false;out.push_back(char(c));}
    return out.size()>=2;
}
inline bool VersionLike(const std::string& s){
    if(s.find("++")!=std::string::npos||s.find("CL-")!=std::string::npos||s.find("Release")!=std::string::npos)return true;
    int digits=0,dots=0;
    for(const char c:s){if(c>='0'&&c<='9')++digits;else if(c=='.')++dots;}
    return dots>=2&&digits>=3;
}
// Build identity from the game module's PE header and version resource.
// Every step logs; failure (paged-out resources, no version block) is fine.
inline void LogBuildIdentity(Wardogs::Reader& reader,std::uint64_t base,std::vector<std::string>& found){
    IMAGE_DOS_HEADER dos{};
    if(!reader.Read(base,dos)||dos.e_magic!=IMAGE_DOS_SIGNATURE||dos.e_lfanew<=0||dos.e_lfanew>0x1000){
        ThrowLog("build-id: module DOS header unreadable at 0x%llX",static_cast<unsigned long long>(base));return;}
    IMAGE_NT_HEADERS64 nt{};
    if(!reader.Read(base+std::uint64_t(dos.e_lfanew),nt)||nt.Signature!=IMAGE_NT_SIGNATURE){ThrowLog("build-id: PE header unreadable");return;}
    {
        const std::time_t stamp=nt.FileHeader.TimeDateStamp;std::tm tm{};char when[32]="?";
        if(gmtime_s(&tm,&stamp)==0)std::strftime(when,sizeof(when),"%Y-%m-%d %H:%M:%S",&tm);
        char line[256];
        std::snprintf(line,sizeof(line),"PE TimeDateStamp 0x%08lX (%s UTC), SizeOfImage 0x%lX, CheckSum 0x%08lX, linker %u.%u",
            static_cast<unsigned long>(nt.FileHeader.TimeDateStamp),when,static_cast<unsigned long>(nt.OptionalHeader.SizeOfImage),
            static_cast<unsigned long>(nt.OptionalHeader.CheckSum),unsigned(nt.OptionalHeader.MajorLinkerVersion),unsigned(nt.OptionalHeader.MinorLinkerVersion));
        ThrowLog("build-id: %s",line);found.push_back(line);
    }
    const auto& dir=nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_RESOURCE];
    if(!dir.VirtualAddress||!dir.Size){ThrowLog("build-id: the module has no resource directory (no version resource).");return;}
    const std::uint64_t res=base+dir.VirtualAddress;
    auto entries=[&](std::uint32_t off,std::vector<IMAGE_RESOURCE_DIRECTORY_ENTRY>& out)->bool{
        IMAGE_RESOURCE_DIRECTORY d{};
        if(!reader.Read(res+off,d))return false;
        const unsigned n=std::min<unsigned>(unsigned(d.NumberOfNamedEntries)+d.NumberOfIdEntries,256u);
        out.resize(n);
        return n&&reader.ReadRaw(res+off+sizeof(d),out.data(),n*sizeof(IMAGE_RESOURCE_DIRECTORY_ENTRY));
    };
    std::vector<IMAGE_RESOURCE_DIRECTORY_ENTRY> level;
    if(!entries(0,level)){ThrowLog("build-id: resource root unreadable (resource section paged out?).");return;}
    IMAGE_RESOURCE_DIRECTORY_ENTRY version{};bool haveVersion=false;
    for(const auto& e:level)if(!e.NameIsString&&e.Id==16&&e.DataIsDirectory){version=e;haveVersion=true;break;}
    if(!haveVersion){ThrowLog("build-id: no RT_VERSION resource (%zu resource types).",level.size());return;}
    std::vector<IMAGE_RESOURCE_DIRECTORY_ENTRY> names,langs;
    if(!entries(version.OffsetToDirectory,names)||!names[0].DataIsDirectory||!entries(names[0].OffsetToDirectory,langs)||langs[0].DataIsDirectory){
        ThrowLog("build-id: RT_VERSION directory unreadable.");return;}
    IMAGE_RESOURCE_DATA_ENTRY data{};
    if(!reader.Read(res+langs[0].OffsetToData,data)||!data.OffsetToData||!data.Size){ThrowLog("build-id: version data entry unreadable.");return;}
    std::vector<std::uint8_t> blob(std::min<std::size_t>(data.Size,16384));
    if(!reader.ReadRaw(base+data.OffsetToData,blob.data(),blob.size())){ThrowLog("build-id: version block unreadable (0x%lX bytes).",static_cast<unsigned long>(data.Size));return;}
    for(std::size_t o=0;o+24<=blob.size();o+=4){
        // VS_FIXEDFILEINFO: signature, struct version, file MS/LS, product MS/LS
        std::uint32_t f[6]{};std::memcpy(f,blob.data()+o,sizeof(f));
        if(f[0]!=0xFEEF04BDu)continue;
        char line[160];
        std::snprintf(line,sizeof(line),"fixed FileVersion %u.%u.%u.%u ProductVersion %u.%u.%u.%u",
            f[2]>>16,f[2]&0xFFFF,f[3]>>16,f[3]&0xFFFF,f[4]>>16,f[4]&0xFFFF,f[5]>>16,f[5]&0xFFFF);
        ThrowLog("build-id: %s",line);found.push_back(line);break;
    }
    const std::size_t count=blob.size()/2;
    std::vector<char16_t> text(count);std::memcpy(text.data(),blob.data(),count*2);
    int strings=0;
    for(const char* key:{"ProductVersion","FileVersion","ProductName","FileDescription","InternalName","OriginalFilename","CompanyName"}){
        const std::size_t len=std::strlen(key);
        for(std::size_t i=0;i+len<count;++i){
            bool match=true;
            for(std::size_t k=0;k<len&&match;++k)match=text[i+k]==char16_t(key[k]);
            if(!match||text[i+len]!=0)continue;
            std::size_t v=i+len+1;
            while(v<count&&(v*2)%4)++v; // value starts on a 4-byte boundary
            while(v<count&&text[v]==0&&v<i+len+4)++v;
            std::string value;
            for(;v<count&&text[v]&&value.size()<128;++v)value.push_back(text[v]>=32&&text[v]<127?char(text[v]):'?');
            char line[256];std::snprintf(line,sizeof(line),"version resource %s = '%s'",key,value.c_str());
            ThrowLog("build-id: %s",line);found.push_back(line);++strings;break;
        }
    }
    if(!strings)ThrowLog("build-id: version block read (%zu bytes) but no StringFileInfo values found.",blob.size());
}
}
static int WatchThrowMode(int argc,char** argv){
    using namespace ThrowWatch;
    namespace O=Wardogs::Offsets;
    using ull=unsigned long long;
    int seconds=600;
    for(int i=2;i<argc;++i){const std::string_view arg(argv[i]);
        if(arg.starts_with("--seconds="))seconds=std::max(10,std::atoi(std::string(arg.substr(10)).c_str()));}
    char logName[96];
    {SYSTEMTIME st;GetLocalTime(&st);
        sprintf_s(logName,"WardogsTools-throw-%04u%02u%02u-%02u%02u%02u.log",st.wYear,st.wMonth,st.wDay,st.wHour,st.wMinute,st.wSecond);}
    if(fopen_s(&throwLogFile,logName,"w")!=0)throwLogFile=nullptr;
    struct LogCloser {~LogCloser(){if(throwLogFile){std::fclose(throwLogFile);throwLogFile=nullptr;}}} logCloser;
    ThrowLog(throwLogFile?"full log -> %s (kept: the console log is wiped by the next launch)":"WARNING: could not open %s; this run is only in the console log.",logName);
    ThrowLog("=== --watch-throw: throw buttons, cook timer, throw physics, world name, build id, buildables (%d s) ===",seconds);
    ThrowLog("PROTOCOL (overlay closed; a low-pressure match):");
    ThrowLog("  1. Take out a frag. Throw FIVE overhand (left button) and FIVE underhand (right button) onto flat open ground,");
    ThrowLog("     each at a different pitch (looking down, level, up ~15, ~30, ~45 degrees). Release promptly, no cooking.");
    ThrowLog("     Let each one explode before the next throw. Stand still while throwing if you can.");
    ThrowLog("  2. Four COOKED throws: hold the throw button about 2 s, then release.");
    ThrowLog("  3. Place each buildable kind once and press the mark key at the moment it is placed;");
    ThrowLog("     then destroy or remove one of them and press the mark key again.");
    ThrowLog("  4. If you can, load a second world (another map) before the timer ends: the world-name check repeats on");
    ThrowLog("     every world change. Otherwise rerun this mode on the second world.");
    ThrowLog("  Mark key: F6 on the GAME PC (read from its key-state array) or F8 on THIS PC. Ctrl+C ends early and still");
    ThrowLog("  prints the SUMMARY. This mode only reads game memory; it never writes.");
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    VmmGuard guard;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    TypeNames names(reader,memory,base);
    const double t0=Seconds();
    auto rel=[&](double s){return s-t0;};
    auto typeName=[&](std::uint64_t type)->std::string{return type?names.Get(type):std::string("?");};
    // Class name without TypeNames' retries and miss diagnostics: used on
    // arbitrary pointers (most are not UObjects).
    auto quietClass=[&](std::uint64_t obj)->std::string{
        const auto cls=reader.Ptr(obj+O::UObjectClass);
        std::uint32_t id{};
        if(!cls||!reader.Read(cls+0x18,id)||!id)return "?";
        const auto n=reader.Name(id);
        return n.empty()?std::string("?"):n;
    };
    std::vector<std::string> buildStrings;
    memory.Clear();
    ThrowLog("== build identity ==");
    LogBuildIdentity(reader,base,buildStrings);
    TargetKeys keys;
    const bool keysOk=keys.Init(Dma::pid);
    if(keysOk)ThrowLog("game-PC key state: ok (pid %lu). Button edges, cook and throw-mode analysis are active.",keys.pid);
    else ThrowLog("WARNING: game-PC key state unavailable: no button edges, so no cook or throw-mode analysis. Throws are still tracked from any grenade that appears near you (unlinked); press F8 at each release for the timeline.");

    // ---- session state ----
    std::uint64_t world=0,pawn=0,cameraManager=0;int cameraOffset=-1;
    Wardogs::Vector pawnPos{};
    double lastCapture=-100,lastStatusLog=-100;std::string lastStatus;
    struct WorldSeen {std::uint64_t world{};std::vector<std::string> matches,chainTop,buildableTypes;};
    std::vector<WorldSeen> worldsSeen;
    struct ActorRec {std::uint64_t type{},root{};std::string name;bool grenade{},buildable{};double born=-1;};
    std::unordered_map<std::uint64_t,ActorRec> table;
    bool tableBuilt=false;std::size_t levelOffset=O::WorldPersistentLevel,arrayOffset=O::LevelActors;
    std::size_t lastListCount=0;int shortReads=0,listFails=0;double lastList=-100,lastTableTry=-100;
    struct Birth {double t{};std::uint64_t actor{};std::string name;double dist{};Wardogs::Vector pos{};bool buildable{};};
    std::vector<Birth> births;int nearLogged=0;double nearSecond=0;
    struct Buildable {std::uint64_t root{};std::string name;double born=-1;Wardogs::Vector pos{};bool posOk{},watched{},hasSlab{};
        std::vector<std::uint8_t> first,last;int changes{};double lastChange{};};
    std::unordered_map<std::uint64_t,Buildable> buildables;
    double lastBuildSlab=0,lastWatchPick=-100;int removedWithChanges=0,removedWithout=0,removedUnwatched=0;
    std::map<std::string,int> newBuildables,removedBuildables;
    struct ButtonState {int vk;const char* name;bool held{};int downs{},ups{};double downAt{};};
    std::array<ButtonState,5> buttons{{{0x01,"LMB"},{0x02,"RMB"},{0x04,"MMB"},{0x05,"XB1"},{0x06,"XB2"}}};
    KeyEdge f6Edge,f8Edge;int marks=0,keyFails=0;bool keyFailLogged=false;
    std::uint64_t heldItem=0;std::uint32_t heldId=0;std::string heldTag="(none)";bool heldGrenade=false;int heldMisses=0,heldNameMisses=0;
    struct Hold {int id{},button{};std::string tag;bool grenade{};std::uint64_t item{};
        double down{},up{};Wardogs::Camera camDown{},camUp{};bool camDownOk{},camUpOk{};Wardogs::Vector pawnDown{},pawnUp{};double gameDown{},gameUp{};
        std::vector<Snap> samples;Snap pre,prePrev,release,post;double lastSample{},analyzeAt{};bool analyzed{};
        std::unordered_map<std::uint64_t,std::uint32_t> steady;};
    std::vector<std::unique_ptr<Hold>> holds;int activeHold=-1;std::vector<int> pendingAnalysis;
    Snap idlePre,idlePrePrev;double lastIdle=0,urgentUntil=0,lastPawnRead=0;
    std::unordered_map<std::uint64_t,std::string> childClass;
    std::vector<std::string> labels;std::unordered_map<std::string,std::uint32_t> labelIds;
    struct CookAgg {int holds{},clockLike{},lmb{},rmb{};double rateSum{},lastStart{},lastEnd{};bool isDouble{};};
    std::unordered_map<std::uint64_t,CookAgg> cookAgg;
    struct StateAgg {int press{},release{},lmb{},rmb{};std::uint32_t lastPre{},lastHold{},lastPost{};};
    std::unordered_map<std::uint64_t,StateAgg> stateAgg;
    struct Track {int id{};std::uint64_t actor{},root{};std::string name;double born{};bool preExisting{};int hold=-1;
        std::vector<double> t,g;std::vector<Wardogs::Vector> p;
        std::vector<std::pair<double,std::vector<std::uint8_t>>> slabs;double lastSample{},lastSlab{},lastLog{};Wardogs::Vector lastLogged{};int fails{};};
    std::vector<Track> tracks;int trackIds=0,tracksEnded=0,tracksDropped=0;
    struct TrackSummary {int id{},button=-1;double holdSeconds{},speed{},pitchOff{},yawOff{},fwd{},right{},up{},firstDelay{},impact=-1,life{};bool haveV{},haveCam{};};
    std::vector<TrackSummary> summaries;
    struct PreCand {std::uint64_t actor{},root{};Wardogs::Vector offset{};double until{};int hold{};};
    std::vector<PreCand> preCands;

    // ---- reads ----
    auto readCamera=[&](Wardogs::Camera& cam)->bool{
        if(!cameraManager||cameraOffset<0)return false;
        std::array<std::uint8_t,0x60> raw{};
        if(!reader.ReadRaw(cameraManager+std::uint64_t(cameraOffset),raw.data(),raw.size()))return false;
        Wardogs::Camera c{};
        std::memcpy(&c.location,raw.data()+0x10,24);std::memcpy(&c.rotation,raw.data()+0x28,24);std::memcpy(&c.fov,raw.data()+0x40,4);
        if(!c.location.Valid()||!c.rotation.Valid(361)||std::abs(c.rotation.x)>90||!std::isfinite(c.fov)||c.fov<=1||c.fov>=160)return false;
        cam=c;return true;
    };
    auto gameClock=[&]()->double{
        double c{};
        return world&&reader.Read(world+O::WorldClock,c)&&std::isfinite(c)&&c>0&&c<1e7?c:0.;
    };
    auto rootTransform=[&](std::uint64_t root,Wardogs::Transform& tr,int& off)->bool{
        if(!root)return false;
        for(const int o:{int(O::ProjectileWorldTransform),0x1D0,0x1E0})
            if(reader.Read(root+o,tr)&&tr.Valid()&&!Zero(tr.translation)){off=o;return true;}
        return false;
    };
    auto distFromPlayer=[&](const Wardogs::Vector& p){return Zero(pawnPos)?-1.:(p-pawnPos).Length()/100.;};
    auto readList=[&](std::vector<std::uint64_t>& out)->bool{
        out.clear();
        if(!world)return false;
        const auto lvl=reader.Ptr(world+levelOffset);
        Wardogs::Array arr{};
        if(!lvl||!reader.Read(lvl+arrayOffset,arr)||!Wardogs::Pointer(arr.data)||arr.count<=0||arr.count>=100000||arr.capacity<arr.count)return false;
        const int take=std::min(arr.count,30000);
        out.resize(std::size_t(take));
        if(!reader.ReadRaw(arr.data,out.data(),std::size_t(take)*8)){out.clear();return false;}
        std::erase(out,0ull);
        return true;
    };

    // ---- held-item snapshots (one per tick: the page cache lives one tick) ----
    auto takeSnap=[&](std::uint64_t item,Snap& out)->bool{
        out=Snap{};out.item=item;
        ObjSnap self{ItemSlot,item,std::vector<std::uint8_t>(ItemSlab)};
        if(!reader.ReadRaw(item,self.bytes.data(),ItemSlab))return false;
        std::vector<std::pair<std::uint32_t,std::uint64_t>> kids;std::unordered_set<std::uint64_t> seen{item};
        for(std::uint32_t o=8;o+8<=ChildScan&&kids.size()<MaxChildren;o+=8){
            std::uint64_t p{};std::memcpy(&p,self.bytes.data()+o,8);
            if(Wardogs::Pointer(p)&&seen.insert(p).second)kids.push_back({o,p});
        }
        std::vector<Wardogs::Reader::Range> ranges;
        for(const auto& kid:kids)ranges.push_back({kid.second,ChildSlab});
        memory.Prefetch(ranges);
        out.objs.push_back(std::move(self));
        for(const auto& kid:kids){
            ObjSnap c{kid.first,kid.second,std::vector<std::uint8_t>(ChildSlab)};
            if(!reader.ReadRaw(kid.second,c.bytes.data(),ChildSlab))continue;
            if(!childClass.count(kid.second)){if(childClass.size()>4096)childClass.clear();childClass[kid.second]=quietClass(kid.second);}
            out.objs.push_back(std::move(c));
        }
        out.t=Seconds();out.valid=true;return true;
    };
    Snap tickSnap;bool tickSnapTaken=false;
    auto snapNow=[&](std::uint64_t item)->const Snap*{
        if(!item)return nullptr;
        if(tickSnapTaken)return tickSnap.valid&&tickSnap.item==item?&tickSnap:nullptr;
        tickSnapTaken=true;
        return takeSnap(item,tickSnap)?&tickSnap:nullptr;
    };
    auto labelOf=[&](std::uint32_t slot,std::uint64_t address)->std::uint32_t{
        std::string l;
        if(slot==ItemSlot)l="item";
        else{
            const auto it=childClass.find(address);
            char b[160];std::snprintf(b,sizeof(b),"item+0x%03X>%s",slot,it==childClass.end()?"?":it->second.c_str());l=b;
        }
        if(const auto f=labelIds.find(l);f!=labelIds.end())return f->second;
        labels.push_back(l);
        return labelIds[l]=std::uint32_t(labels.size()-1);
    };
    auto keyLabel=[&](std::uint64_t key){
        char b[200];std::snprintf(b,sizeof(b),"%s+0x%03X",labels[std::size_t(key>>16)].c_str(),unsigned(key&0x7FFF));return std::string(b);};

    // ---- hold analysis (after release) ----
    auto modeDiff=[&](std::size_t limit,bool isFinal){
        std::vector<const Hold*> l,r;
        for(const auto& h:holds)if(h->grenade&&h->analyzed&&!h->steady.empty())(h->button==0?l:r).push_back(h.get());
        if(l.empty()||r.empty()){
            if(isFinal)ThrowLog("  throw-mode diff: needs an analyzed grenade hold on each button (have LMB %zu, RMB %zu).",l.size(),r.size());
            return;
        }
        struct Diff {std::uint64_t key;std::uint32_t a,b;};
        std::vector<Diff> diffs;
        for(const auto& [key,v]:l[0]->steady){
            bool ok=true;
            for(const auto* h:l){const auto it=h->steady.find(key);if(it==h->steady.end()||it->second!=v){ok=false;break;}}
            if(!ok)continue;
            const auto rb=r[0]->steady.find(key);
            if(rb==r[0]->steady.end()||rb->second==v)continue;
            for(const auto* h:r){const auto it=h->steady.find(key);if(it==h->steady.end()||it->second!=rb->second){ok=false;break;}}
            if(ok)diffs.push_back({key,v,rb->second});
        }
        std::sort(diffs.begin(),diffs.end(),[](const Diff& a,const Diff& b){return a.key<b.key;});
        ThrowLog("  %sthrow-mode diff: %zu field(s) steady within every hold, equal across all %zu LMB holds and all %zu RMB holds, and different between the buttons%s",
            isFinal?"":"provisional ",diffs.size(),l.size(),r.size(),l.size()<2||r.size()<2?" (one hold on a button: expect noise)":"");
        for(std::size_t i=0;i<diffs.size()&&i<limit;++i)
            ThrowLog("    mode-field: %s LMB 0x%08X (%g) RMB 0x%08X (%g)",keyLabel(diffs[i].key).c_str(),diffs[i].a,AsFloat(diffs[i].a),diffs[i].b,AsFloat(diffs[i].b));
        if(diffs.size()>limit)ThrowLog("    ... %zu more",diffs.size()-limit);
    };
    auto analyzeHold=[&](Hold& h){
        h.analyzed=true;
        const char* bn=h.button==0?"LMB":"RMB";
        if(h.samples.empty()){ThrowLog("hold #%d %s: no in-hold sample; no field analysis.",h.id,bn);h.release=Snap{};h.post=Snap{};return;}
        const Snap& first=h.samples.front();
        ThrowLog("== hold #%d %s analysis: '%s', held %.3f s, %zu in-hold samples over %.2f s, %zu objects, baseline %s, button-up %s, after-release %s ==",
            h.id,bn,h.tag.c_str(),h.up-h.down,h.samples.size(),h.samples.back().t-first.t,first.objs.size(),
            h.pre.valid?"yes":"no",h.release.valid?"yes":"no",h.post.valid?"yes":"no (item changed or unread)");
        int cookLines=0,stateLines=0,cookTotal=0;std::size_t stateTotal=0;
        for(const auto& ref:first.objs){
            std::vector<const ObjSnap*> seq;std::vector<double> ts;
            for(const auto& s:h.samples)if(const auto* o=Find(s,ref.slot,ref.address)){seq.push_back(o);ts.push_back(s.t);}
            if(seq.empty())continue;
            const ObjSnap* atUp=h.release.valid?Find(h.release,ref.slot,ref.address):nullptr;
            const ObjSnap* pre=h.pre.valid?Find(h.pre,ref.slot,ref.address):nullptr;
            const ObjSnap* prePrev=h.prePrev.valid?Find(h.prePrev,ref.slot,ref.address):nullptr;
            const ObjSnap* post=h.post.valid?Find(h.post,ref.slot,ref.address):nullptr;
            const std::uint32_t lid=labelOf(ref.slot,ref.address);
            const std::size_t n=ref.bytes.size();
            auto rate=[&](double(*read)(const ObjSnap&,std::size_t),std::size_t off,bool isDouble){
                std::vector<double> v;v.reserve(seq.size());
                for(const auto* o:seq){const double x=read(*o,off);if(!std::isfinite(x)||std::abs(x)>1e6)return;v.push_back(x);}
                const double dt=ts.back()-ts.front();
                if(dt<0.4||v.size()<3)return;
                const double change=v.back()-v.front(),slope=change/dt;
                const bool falling=slope<=-0.7&&slope>=-1.3,rising=slope>=0.7&&slope<=1.3;
                if((!falling&&!rising)||std::abs(change)<0.3)return;
                for(std::size_t k=1;k<v.size();++k)if(falling?v[k]>v[k-1]+0.05:v[k]<v[k-1]-0.05)return;
                bool clock=false;char before[96]="no baseline";
                if(pre){
                    const double pv=read(*pre,off),pdt=ts.front()-h.pre.t;
                    if(std::isfinite(pv)&&pdt>0.02){
                        const double preRate=(v.front()-pv)/pdt;
                        clock=std::abs(preRate-slope)<0.35*std::abs(slope);
                        std::snprintf(before,sizeof(before),"%s (%+.2f s/s before the press)",clock?"same rate before the press: clock-like":"started at the press",preRate);
                    }
                }
                const std::uint64_t key=(std::uint64_t(lid)<<16)|(isDouble?0x8000u:0u)|off;
                auto& a=cookAgg[key];++a.holds;a.rateSum+=slope;a.clockLike+=clock?1:0;a.lastStart=v.front();a.lastEnd=v.back();a.isDouble=isDouble;
                ++(h.button==0?a.lmb:a.rmb);++cookTotal;
                char upText[48]="no button-up sample";
                if(atUp)std::snprintf(upText,sizeof(upText),"at button-up %.3f",read(*atUp,off));
                if(cookLines++<24)ThrowLog("  cook-candidate: hold #%d %s %s+0x%03zX %s %.3f -> %.3f over %.2f s (rate %+.2f s/s) | %s | %s",
                    h.id,bn,labels[lid].c_str(),off,isDouble?"double":"float",v.front(),v.back(),dt,slope,before,upText);
            };
            for(std::size_t off=0;off+4<=n;off+=4){
                const std::uint32_t v0=U32(*seq[0],off);bool steady=true;
                for(std::size_t k=1;k<seq.size()&&steady;++k)steady=U32(*seq[k],off)==v0;
                if(!steady){rate(&F32,off,false);continue;}
                const std::uint64_t key=(std::uint64_t(lid)<<16)|off;
                h.steady[key]=v0;
                const bool preStable=pre&&(!prePrev||U32(*prePrev,off)==U32(*pre,off));
                const bool pressSet=preStable&&U32(*pre,off)!=v0;
                const bool releaseSet=(atUp&&U32(*atUp,off)!=v0)||(post&&U32(*post,off)!=v0);
                if(!pressSet&&!releaseSet)continue;
                ++stateTotal;
                auto& a=stateAgg[key];a.press+=pressSet?1:0;a.release+=releaseSet?1:0;++(h.button==0?a.lmb:a.rmb);
                a.lastPre=pre?U32(*pre,off):0;a.lastHold=v0;a.lastPost=atUp?U32(*atUp,off):post?U32(*post,off):0;
                if(stateLines++<40){
                    char after[96]="";
                    std::snprintf(after,sizeof(after),"button-up %s%08X, +0.2 s %s%08X",atUp?"0x":"(none) ",atUp?U32(*atUp,off):0u,post?"0x":"(none) ",post?U32(*post,off):0u);
                    ThrowLog("  state-candidate: hold #%d %s %s+0x%03zX set at %s | before %s hold 0x%08X after %s | as float %g / %g",
                        h.id,bn,labels[lid].c_str(),off,pressSet&&releaseSet?"press and release":pressSet?"press":"release",
                        pre?([&]{static char b[16];std::snprintf(b,sizeof(b),"0x%08X",U32(*pre,off));return b;}()):"?",
                        v0,after,pre?AsFloat(U32(*pre,off)):0.f,AsFloat(v0));
                }
            }
            for(std::size_t off=0;off+8<=n;off+=8){
                const std::uint64_t v0=U64(*seq[0],off);bool steady=true;
                for(std::size_t k=1;k<seq.size()&&steady;++k)steady=U64(*seq[k],off)==v0;
                if(!steady)rate(&F64,off,true);
            }
        }
        ThrowLog("hold #%d %s: %d cook-timer candidate(s), %zu press/release-set field(s)%s.",h.id,bn,cookTotal,stateTotal,
            stateTotal>40?" (first 40 logged)":"");
        h.samples.clear();h.samples.shrink_to_fit();h.pre=Snap{};h.prePrev=Snap{};h.release=Snap{};h.post=Snap{};
        int l=0,r=0;for(const auto& x:holds)if(x->grenade&&x->analyzed)++(x->button==0?l:r);
        if(l>=2&&r>=2)modeDiff(10,false);
    };

    // ---- projectile tracks ----
    auto linkHold=[&](double t)->int{
        for(int i=int(holds.size())-1;i>=0;--i){
            const auto& h=*holds[std::size_t(i)];
            if(!h.grenade)continue;
            if(t>=h.down-0.2&&(h.up==0||t<=h.up+1.5))return i;
            if(h.up>0&&h.up+1.5<t)break;
        }
        return -1;
    };
    auto startTrack=[&](std::uint64_t actor,const ActorRec& rec,double now,bool preExisting,int hold,double dist){
        for(const auto& tr:tracks)if(tr.actor==actor)return;
        Track tr;tr.id=++trackIds;tr.actor=actor;tr.root=rec.root;tr.name=rec.name;tr.born=now;tr.preExisting=preExisting;tr.hold=hold;
        char link[96]="unlinked (no grenade hold around this time)";
        if(hold>=0){const auto& h=*holds[std::size_t(hold)];
            std::snprintf(link,sizeof(link),"hold #%d %s, %s",h.id,h.button==0?"LMB":"RMB",h.up>0?"after button-up":"button still down");}
        ThrowLog("throw-track-start #%d actor 0x%llX '%s'%s t=%.3f | %.1f m from you | %s",tr.id,ull(actor),rec.name.c_str(),
            preExisting?" (pre-existing actor that moved away)":"",rel(now),dist,link);
        tracks.push_back(std::move(tr));
    };
    auto endTrack=[&](Track& tr,const char* reason){
        const double now=Seconds();
        ++tracksEnded;
        const std::size_t n=tr.p.size();
        const Hold* h=tr.hold>=0?holds[std::size_t(tr.hold)].get():nullptr;
        char head[256];
        if(h)std::snprintf(head,sizeof(head),"throw-summary #%d '%s' hold #%d %s '%s' held %.2f s%s",tr.id,tr.name.c_str(),h->id,h->button==0?"LMB":"RMB",
            h->tag.c_str(),h->up>0?h->up-h->down:now-h->down,tr.preExisting?" (pre-existing actor)":"");
        else std::snprintf(head,sizeof(head),"throw-summary #%d '%s' unlinked%s",tr.id,tr.name.c_str(),tr.preExisting?" (pre-existing actor)":"");
        if(n<2){ThrowLog("%s | end %s | %zu sample(s): nothing to fit",head,reason,n);return;}
        bool useGame=true;
        for(std::size_t k=0;k<n&&useGame;++k)useGame=tr.g[k]>0&&(k==0||tr.g[k]>=tr.g[k-1]);
        auto tt=[&](std::size_t k){return useGame?tr.g[k]-tr.g[0]:tr.t[k]-tr.t[0];};
        const double releaseAt=h&&h->up>0?h->up:tr.born;
        const bool afterUp=h&&h->up>0&&tr.t[0]>=h->up-0.01;
        const Wardogs::Camera* cam=nullptr;const char* camName="none";
        if(h){if(afterUp&&h->camUpOk){cam=&h->camUp;camName="button-up";}
            else if(h->camDownOk){cam=&h->camDown;camName="button-down";}
            else if(h->camUpOk){cam=&h->camUp;camName="button-up";}}
        std::size_t k=1;
        for(std::size_t j=1;j<n;++j){if(tt(j)<=0.15)k=j;else break;}
        const double dt=tt(k);
        TrackSummary s;s.id=tr.id;s.button=h?h->button:-1;s.holdSeconds=h&&h->up>0?h->up-h->down:0;
        s.firstDelay=tr.t[0]-releaseAt;
        Wardogs::Vector v0{};s.haveV=dt>0.005;
        if(s.haveV){const auto d=tr.p[k]-tr.p[0];v0={d.x/dt,d.y/dt,(d.z+490.*dt*dt)/dt};}
        constexpr double deg=180./3.14159265358979323846;
        s.speed=v0.Length();
        const double elevation=std::atan2(v0.z,std::hypot(v0.x,v0.y))*deg,heading=std::atan2(v0.y,v0.x)*deg;
        char camPart[320]="no camera";
        if(cam){
            s.haveCam=true;
            const auto ax=CameraAxes(cam->rotation);const auto d=tr.p[0]-cam->location;
            s.fwd=d.Dot(ax.forward);s.right=d.Dot(ax.right);s.up=d.Dot(ax.up);
            s.pitchOff=elevation-cam->rotation.x;s.yawOff=WrapDegrees(heading-cam->rotation.y);
            char extra[128]="";
            if(afterUp&&s.haveV&&s.firstDelay>0){
                const double b=s.firstDelay;
                const Wardogs::Vector pr{tr.p[0].x-v0.x*b,tr.p[0].y-v0.y*b,tr.p[0].z-v0.z*b-490.*b*b};
                const auto e=pr-cam->location;
                std::snprintf(extra,sizeof(extra)," | extrapolated to button-up: fwd %.0f right %.0f up %.0f cm",e.Dot(ax.forward),e.Dot(ax.right),e.Dot(ax.up));
            }
            std::snprintf(camPart,sizeof(camPart),"%s camera pitch %.2f yaw %.2f at %.1f,%.1f,%.1f | first sample cam-space fwd %.0f right %.0f up %.0f cm%s",
                camName,cam->rotation.x,cam->rotation.y,cam->location.x,cam->location.y,cam->location.z,s.fwd,s.right,s.up,extra);
        }
        // First impact: the first sample whose acceleration leaves gravity by
        // more than 30 m/s^2 while moving faster than 1 m/s.
        std::size_t impact=0;
        for(std::size_t j=1;j+1<n&&!impact;++j){
            const double d1=tt(j)-tt(j-1),d2=tt(j+1)-tt(j);
            if(d1<0.005||d2<0.005)continue;
            const auto v1=(tr.p[j]-tr.p[j-1])*(1/d1),v2=(tr.p[j+1]-tr.p[j])*(1/d2);
            const auto a=(v2-v1)*(2/(d1+d2));
            if(v1.Length()>100&&(a-Wardogs::Vector{0,0,-980}).Length()>3000)impact=j;
        }
        std::size_t rest=n;
        for(std::size_t j=0;j<n&&rest==n;++j){
            if(tt(n-1)-tt(j)<0.3)break;
            bool still=true;
            for(std::size_t q=j+1;q<n&&still;++q)still=(tr.p[q]-tr.p[j]).Length()<10;
            if(still)rest=j;
        }
        s.life=now-releaseAt;
        char impactPart[192]="no clear impact";
        if(impact){
            s.impact=tr.t[impact]-releaseAt;
            const auto& p=tr.p[impact];
            std::snprintf(impactPart,sizeof(impactPart),"first impact +%.2f s after release at %.1f,%.1f,%.1f (%.1f m horizontal, %+.1f m vertical from first sample)",
                s.impact,p.x,p.y,p.z,std::hypot(p.x-tr.p[0].x,p.y-tr.p[0].y)/100.,(p.z-tr.p[0].z)/100.);
        }
        char restPart[160]="never at rest";
        if(rest<n)std::snprintf(restPart,sizeof(restPart),"at rest +%.2f s at %.1f,%.1f,%.1f",tr.t[rest]-releaseAt,tr.p[rest].x,tr.p[rest].y,tr.p[rest].z);
        ThrowLog("%s | end %s | %zu samples (%s clock) | first sample %+.3f s after release | %s | v0 %.0f cm/s elevation %.2f heading %.2f (pitch offset %+.2f, yaw offset %+.2f) | %s | %s | lifetime %.2f s",
            head,reason,n,useGame?"game":"wall",s.firstDelay,camPart,s.speed,elevation,heading,s.pitchOff,s.yawOff,impactPart,restPart,s.life);
        // Fuse on the thrown actor: floats counting down ~1 s/s over its life.
        if(tr.slabs.size()>=3&&tr.slabs.back().first-tr.slabs.front().first>=0.5){
            int shown=0;
            const double span=tr.slabs.back().first-tr.slabs.front().first;
            for(std::size_t off=0;off+4<=0x400&&shown<6;off+=4){
                std::vector<double> v;
                for(const auto& sl:tr.slabs){float f{};std::memcpy(&f,sl.second.data()+off,4);v.push_back(f);}
                if(!std::all_of(v.begin(),v.end(),[](double x){return std::isfinite(x)&&std::abs(x)<1e5;}))continue;
                const double slope=(v.back()-v.front())/span;
                if(slope>-0.7||slope<-1.3)continue;
                bool mono=true;for(std::size_t q=1;q<v.size()&&mono;++q)mono=v[q]<=v[q-1]+0.05;
                if(!mono)continue;
                ThrowLog("  projectile-fuse-candidate #%d actor+0x%03zX %.3f -> %.3f over %.2f s (rate %+.2f s/s)",tr.id,off,v.front(),v.back(),span,slope);++shown;
            }
            if(!shown)ThrowLog("  projectile-fuse-candidate #%d: none in actor+0x000..0x400",tr.id);
        }
        summaries.push_back(s);
    };
    auto sampleTracks=[&](double now){
        std::vector<Wardogs::Reader::Range> ranges;
        for(const auto& tr:tracks)if(now-tr.lastSample>=0.03){
            ranges.push_back({tr.root+O::ProjectileWorldTransform,sizeof(Wardogs::Transform)});
            if(now-tr.lastSlab>=0.1)ranges.push_back({tr.actor,0x400});
        }
        if(ranges.empty())return;
        if(world)ranges.push_back({world+O::WorldClock,8});
        memory.Prefetch(ranges);
        const double g=gameClock();
        for(auto it=tracks.begin();it!=tracks.end();){
            auto& tr=*it;
            if(now-tr.lastSample<0.03){++it;continue;}
            tr.lastSample=now;
            Wardogs::Transform x{};
            if(!reader.Read(tr.root+O::ProjectileWorldTransform,x)||!x.Valid()||Zero(x.translation)){
                if(++tr.fails>=15){endTrack(tr,"unreadable");it=tracks.erase(it);continue;}
                ++it;continue;
            }
            tr.fails=0;
            const auto p=x.translation;
            if(!tr.p.empty()&&(p-tr.p.back()).Length()>10000){endTrack(tr,"snap (>100 m jump)");it=tracks.erase(it);continue;}
            tr.t.push_back(now);tr.g.push_back(g);tr.p.push_back(p);
            if(now-tr.lastSlab>=0.1){
                tr.lastSlab=now;
                std::vector<std::uint8_t> s(0x400);
                if(tr.slabs.size()<300&&reader.ReadRaw(tr.actor,s.data(),s.size()))tr.slabs.push_back({now,std::move(s)});
            }
            const Hold* h=tr.hold>=0?holds[std::size_t(tr.hold)].get():nullptr;
            const double since=h?(h->up>0?now-h->up:now-h->down):now-tr.born;
            const bool moved=tr.p.size()==1||(p-tr.lastLogged).Length()>2;
            if(now-tr.born<=4||(moved&&now-tr.lastLog>=0.1)||now-tr.lastLog>=1){
                ThrowLog("throw-sample #%d t=%.3f %s %+.3f game %.4f pos %.1f,%.1f,%.1f",tr.id,rel(now),
                    h?(h->up>0?"since-release":"since-press(held)"):"since-born",since,g,p.x,p.y,p.z);
                tr.lastLog=now;tr.lastLogged=p;
            }
            // Probation: an actor that never leaves the player (a held-item
            // visual, gear) is dropped 2 s after release or birth.
            const double clockStart=h?(h->up>0?h->up:now):tr.born;
            if(now-clockStart>2&&tr.p.size()>=2){
                double farthest=0;for(const auto& q:tr.p)farthest=std::max(farthest,(q-tr.p.front()).Length());
                if(farthest<100){ThrowLog("throw-track #%d dropped: moved %.0f cm in its first 2 s (not a throw)",tr.id,farthest);++tracksDropped;it=tracks.erase(it);continue;}
            }
            if(now-tr.born>25){endTrack(tr,"timeout (25 s)");it=tracks.erase(it);continue;}
            ++it;
        }
    };

    // ---- buildables ----
    auto windowOffset=[](std::size_t i){return i<BuildWindow?i:BuildSecondAt+(i-BuildWindow);};
    auto describeTransform=[&](std::uint64_t root,Wardogs::Vector* posOut)->std::string{
        Wardogs::Transform tr{};int off=0;char b[256];
        if(!rootTransform(root,tr,off)){
            Wardogs::Vector p{};
            if(root&&reader.Read(root+O::SceneRelativeLocation,p)&&p.Valid()&&!Zero(p)){
                if(posOut)*posOut=p;
                std::snprintf(b,sizeof(b),"at %.0f,%.0f,%.0f (root relative location; no world transform, rotation unavailable)",p.x,p.y,p.z);
                return b;
            }
            return "position unavailable";
        }
        if(posOut)*posOut=tr.translation;
        const auto r=QuatToRotator(tr.rotation);
        std::snprintf(b,sizeof(b),"at %.0f,%.0f,%.0f rot pitch %.1f yaw %.1f roll %.1f scale %.2f,%.2f,%.2f (root+0x%X world transform)",
            tr.translation.x,tr.translation.y,tr.translation.z,r.x,r.y,r.z,tr.scale.x,tr.scale.y,tr.scale.z,off);
        return b;
    };
    auto buildableRemoved=[&](std::uint64_t a,double now){
        const auto b=buildables.find(a);
        if(b==buildables.end())return;
        auto& B=b->second;
        ++removedBuildables[B.name];
        std::string falls;int fell=0;
        if(B.hasSlab)for(std::size_t i=0;i+4<=B.first.size()&&fell<6;i+=4){
            float f0{},f1{};std::memcpy(&f0,B.first.data()+i,4);std::memcpy(&f1,B.last.data()+i,4);
            if(!std::isfinite(f0)||!std::isfinite(f1)||f0<=0||f0>1e6||f1>=f0-0.01f)continue;
            char c[64];std::snprintf(c,sizeof(c)," +0x%03zX %g->%g",windowOffset(i),f0,f1);falls+=c;++fell;
        }
        char watch[160];
        if(B.watched&&B.hasSlab){
            std::snprintf(watch,sizeof(watch),"slab changes while watched: %d%s",B.changes,B.changes?"":" (vanished with no field change first)");
            ++(B.changes?removedWithChanges:removedWithout);
        }else{std::snprintf(watch,sizeof(watch),"not slab-watched (outside the nearest %zu)",MaxWatchedBuildables);++removedUnwatched;}
        ThrowLog("buildable-removed: 0x%llX '%s' at %.0f,%.0f,%.0f (%.1f m) t=%.3f | %s | %s | floats that fell over the watch:%s",
            ull(a),B.name.c_str(),B.pos.x,B.pos.y,B.pos.z,distFromPlayer(B.pos),rel(now),B.born>=0?"placed this session":"present at start",watch,falls.empty()?" none":falls.c_str());
        buildables.erase(b);
    };
    auto watchBuildables=[&](double now){
        if(now-lastWatchPick>=10){
            lastWatchPick=now;
            std::vector<std::pair<double,std::uint64_t>> order;
            for(auto& [a,B]:buildables){
                const double d=B.posOk?distFromPlayer(B.pos):1e9;
                if(B.born>=0||(d>=0&&d<=60))order.push_back({B.born>=0?-1.:d,a});
            }
            std::sort(order.begin(),order.end());
            std::unordered_set<std::uint64_t> pick;
            for(std::size_t i=0;i<order.size()&&i<MaxWatchedBuildables;++i)pick.insert(order[i].second);
            for(auto& [a,B]:buildables){const bool w=pick.count(a)>0;if(w!=B.watched){B.watched=w;B.hasSlab=false;}}
        }
        std::vector<Wardogs::Reader::Range> ranges;
        for(const auto& [a,B]:buildables)if(B.watched){ranges.push_back({a,BuildWindow});ranges.push_back({a+BuildSecondAt,BuildWindow});}
        if(ranges.empty())return;
        memory.Prefetch(ranges);
        for(auto& [a,B]:buildables){
            if(!B.watched)continue;
            std::vector<std::uint8_t> s(BuildWindow*2);
            if(!reader.ReadRaw(a,s.data(),BuildWindow)||!reader.ReadRaw(a+BuildSecondAt,s.data()+BuildWindow,BuildWindow))continue;
            if(!B.hasSlab){B.first=s;B.last=std::move(s);B.hasSlab=true;continue;}
            std::string fields;int changed=0;
            for(std::size_t i=0;i+4<=s.size();i+=4){
                std::uint32_t was{},is{};std::memcpy(&was,B.last.data()+i,4);std::memcpy(&is,s.data()+i,4);
                if(was==is)continue;
                if(++changed<=6){char c[96];std::snprintf(c,sizeof(c)," +0x%03zX 0x%08X->0x%08X (%g->%g)",windowOffset(i),was,is,AsFloat(was),AsFloat(is));fields+=c;}
            }
            if(changed){
                ++B.changes;B.lastChange=now;
                ThrowLog("buildable-change: 0x%llX '%s' (%.1f m) t=%.3f %d field(s):%s%s",ull(a),B.name.c_str(),distFromPlayer(B.pos),rel(now),changed,fields.c_str(),
                    changed>6?" ...":"");
            }
            B.last=std::move(s);
        }
    };

    // ---- world identity and actor table ----
    auto scanWorldIdentity=[&](std::uint64_t w){
        WorldSeen ws;ws.world=w;
        auto note=[&](const std::string& where,const std::string& text){
            if(text.empty())return;
            const auto l=LowerStr(text);
            for(const char* want:{"northamerica","russia","europe"})
                if(l.find(want)!=std::string::npos){ws.matches.push_back(where+" = '"+text+"'");break;}
        };
        ThrowLog("== world identity: world 0x%llX ==",ull(w));
        auto chain=[&](const char* what,std::uint64_t obj){
            if(!obj){ThrowLog("world-name: %s pointer unreadable",what);return;}
            for(int depth=0;obj&&depth<5;++depth){
                std::uint32_t id{},number{};
                reader.Read(obj+0x18,id);reader.Read(obj+0x1C,number);
                const auto nm=id?reader.Name(id):std::string{};
                const auto cls=quietClass(obj);
                char where[64];std::snprintf(where,sizeof(where),"%s outer[%d]",what,depth);
                ThrowLog("world-name: %s 0x%llX class '%s' FName '%s' (id 0x%X, number %u)",where,ull(obj),cls.c_str(),nm.empty()?"?":nm.c_str(),id,number);
                note(std::string(where)+" FName",nm);
                if(!nm.empty()){char line[256];std::snprintf(line,sizeof(line),"%s '%s' (class '%s')",where,nm.c_str(),cls.c_str());ws.chainTop.push_back(line);}
                obj=reader.Ptr(obj+0x20);
            }
        };
        chain("world",w);
        const auto lvl=reader.Ptr(w+O::WorldPersistentLevel);
        chain("persistent level",lvl);
        auto strings=[&](const char* what,std::uint64_t obj,std::size_t size){
            if(!obj){ThrowLog("world-name: %s pointer unreadable",what);return;}
            std::vector<std::uint8_t> s(size);
            if(!reader.ReadRaw(obj,s.data(),size)){ThrowLog("world-name: %s slab unreadable",what);return;}
            int found=0;
            for(std::size_t o=0;o+16<=size&&found<40;o+=8){
                std::string text;
                if(!FStringAt(reader,s.data()+o,text))continue;
                ++found;
                char where[64];std::snprintf(where,sizeof(where),"%s+0x%03zX FString",what,o);
                ThrowLog("world-name: %s '%s'",where,text.c_str());
                note(where,text);
                if(VersionLike(text)){char line[320];std::snprintf(line,sizeof(line),"%s '%s'",where,text.c_str());buildStrings.push_back(line);
                    ThrowLog("build-id: version-like string %s",line);}
            }
            if(!found)ThrowLog("world-name: %s: no FString fields in its first 0x%zX bytes",what,size);
        };
        strings("world",w,0x800);
        strings("persistent level",lvl,0x400);
        strings("game instance",reader.Ptr(w+O::GameInstance),0x800);
        strings("game state",reader.Ptr(w+O::WorldGameState),0x800);
        // Named objects the world points at (streaming levels, world settings).
        std::vector<std::uint8_t> slab(0x800);
        if(reader.ReadRaw(w,slab.data(),slab.size())){
            int shown=0;std::unordered_set<std::uint64_t> seen;
            for(std::size_t o=0;o+8<=slab.size()&&shown<48;o+=8){
                std::uint64_t p{};std::memcpy(&p,slab.data()+o,8);
                if(!Wardogs::Pointer(p)||p==w||!seen.insert(p).second)continue;
                const auto cls=quietClass(p);
                if(cls=="?")continue;
                const auto lc=LowerStr(cls);
                if(lc.find("level")==std::string::npos&&lc.find("world")==std::string::npos&&lc.find("package")==std::string::npos&&lc.find("map")==std::string::npos)continue;
                std::uint32_t id{};reader.Read(p+0x18,id);
                const auto nm=id?reader.Name(id):std::string{};
                char where[64];std::snprintf(where,sizeof(where),"world+0x%03zX -> %s",o,cls.c_str());
                ThrowLog("world-name: %s FName '%s'",where,nm.empty()?"?":nm.c_str());
                note(where,nm);++shown;
                // its outer (a streaming level's world -> package)
                if(const auto outer=reader.Ptr(p+0x20)){std::uint32_t oid{};reader.Read(outer+0x18,oid);
                    const auto on=oid?reader.Name(oid):std::string{};
                    if(!on.empty()){ThrowLog("world-name:   its outer 0x%llX class '%s' FName '%s'",ull(outer),quietClass(outer).c_str(),on.c_str());note(std::string(where)+" outer",on);}}
            }
            if(!shown)ThrowLog("world-name: no level/world/package/map objects referenced from world+0x000..0x800");
        }else ThrowLog("world-name: world slab unreadable");
        if(ws.matches.empty())ThrowLog("world-name VERDICT: no candidate contains NorthAmerica/Russia/Europe; the outer chains above are the leads.");
        for(const auto& m:ws.matches)ThrowLog("world-name MATCH: %s",m.c_str());
        worldsSeen.push_back(std::move(ws));
    };
    auto buildTable=[&](const std::vector<std::uint64_t>& actors){
        std::vector<Wardogs::Reader::Range> ranges;
        for(const auto a:actors){ranges.push_back({a+O::UObjectClass,8});ranges.push_back({a+O::ActorRootComponent,8});}
        memory.Prefetch(ranges);
        std::map<std::uint64_t,std::pair<int,std::uint64_t>> byType;
        for(const auto a:actors){
            ActorRec r;r.type=reader.Ptr(a+O::UObjectClass);r.root=reader.Ptr(a+O::ActorRootComponent);
            auto& e=byType[r.type];if(!e.first)e.second=a;++e.first;
            table[a]=std::move(r);
        }
        for(auto& [a,r]:table){r.name=typeName(r.type);r.grenade=GrenadeLikeType(r.name);r.buildable=BuildableLike(r.name);}
        // buildable positions (static; read once)
        ranges.clear();
        for(const auto& [a,r]:table)if(r.buildable&&r.root)ranges.push_back({r.root+O::ProjectileWorldTransform,sizeof(Wardogs::Transform)});
        memory.Prefetch(ranges);
        auto& ws=worldsSeen.back();
        std::map<std::string,std::pair<int,std::uint64_t>> buildTypes;
        for(const auto& [a,r]:table){
            if(!r.buildable)continue;
            Buildable B;B.root=r.root;B.name=r.name;
            Wardogs::Transform tr{};int off=0;
            if(rootTransform(r.root,tr,off)){B.pos=tr.translation;B.posOk=true;}
            buildables[a]=std::move(B);
            auto& e=buildTypes[r.name];if(!e.first)e.second=a;++e.first;
        }
        ThrowLog("== buildable-looking actor types (name contains buildable/fortif/sandbag/barricade/barrier/wall/deployable/placeable/construct) ==");
        if(buildTypes.empty())ThrowLog("buildable-type: none of the %zu actors matches; check the full type histogram below for other names.",table.size());
        for(const auto& [nm,e]:buildTypes){
            Wardogs::Vector p{};
            const auto where=describeTransform(table[e.second].root,&p);
            char line[512];std::snprintf(line,sizeof(line),"%d x '%s' (e.g. 0x%llX %s, %.0f m from you)",e.first,nm.c_str(),ull(e.second),where.c_str(),Zero(p)?-1.:distFromPlayer(p));
            ThrowLog("buildable-type: %s",line);
            char brief[256];std::snprintf(brief,sizeof(brief),"%d x '%s'",e.first,nm.c_str());ws.buildableTypes.push_back(brief);
        }
        std::vector<std::pair<int,std::uint64_t>> sorted;
        for(const auto& [t,e]:byType)sorted.push_back({e.first,t});
        std::sort(sorted.begin(),sorted.end(),[](const auto& x,const auto& y){return x.first>y.first;});
        ThrowLog("== full actor type histogram: %zu actors, %zu types (for names the patterns miss) ==",actors.size(),sorted.size());
        for(const auto& [c,t]:sorted){
            std::string nm=typeName(t);
            ThrowLog("type-histogram: %5d '%s'%s%s",c,nm.c_str(),GrenadeLikeType(nm)?" [grenade-type]":"",BuildableLike(nm)?" [buildable]":"");
        }
        int grenades=0;for(const auto& [a,r]:table)grenades+=r.grenade?1:0;
        ThrowLog("actor table: %zu actors, %zu buildable-looking, %d grenade-type present at start.",table.size(),buildables.size(),grenades);
        tableBuilt=true;lastListCount=actors.size();
    };
    auto tryBuildTable=[&](const Wardogs::Frame& frame){
        lastTableTry=Seconds();
        std::vector<std::uint64_t> actors;
        levelOffset=O::WorldPersistentLevel;arrayOffset=O::LevelActors;
        if(!readList(actors)){
            std::vector<std::uint64_t> pawns;
            for(const auto& p:frame.players)if(p.pawn)pawns.push_back(p.pawn);
            if(frame.local.pawn)pawns.push_back(frame.local.pawn);
            const auto path=FindActorArray(reader,world,pawns);
            if(path.pawnHits>0&&path.pawnHits>=std::min<int>(3,int(pawns.size()))){
                levelOffset=path.levelOffset;arrayOffset=path.arrayOffset;
                ThrowLog("actor array found by search: World+0x%zX / level+0x%zX (%d of %zu pawns)",levelOffset,arrayOffset,path.pawnHits,pawns.size());
            }
            if(!readList(actors)){ThrowLog("WARNING: actor list unreadable on this world; retrying every 5 s (throw tracking and buildables wait).");return;}
        }
        buildTable(actors);
    };
    auto setupWorld=[&](const Wardogs::Frame& frame){
        for(auto& tr:tracks)endTrack(tr,"world change");
        tracks.clear();preCands.clear();table.clear();buildables.clear();births.clear();
        tableBuilt=false;lastListCount=0;shortReads=0;
        world=frame.world;
        ThrowLog("== WORLD #%zu this session: 0x%llX (t=%.1f) ==",worldsSeen.size()+1,ull(world),rel(Seconds()));
        scanWorldIdentity(world);
        tryBuildTable(frame);
    };

    // ---- buttons, marks ----
    auto onButton=[&](std::size_t index,bool down,double now){
        auto& b=buttons[index];
        char extra[48]="";
        if(down){++b.downs;b.downAt=now;}
        else{++b.ups;std::snprintf(extra,sizeof(extra)," (held %.3f s)",now-b.downAt);}
        ThrowLog("button %s %s t=%.3f%s | held '%s'%s",b.name,down?"DOWN":"UP",rel(now),extra,heldTag.c_str(),heldGrenade?" [grenade]":"");
        if(index>1)return;
        if(down){
            urgentUntil=now+1.6;
            if(activeHold>=0){ThrowLog("  (%s pressed during hold #%d; the hold stays with its first button)",b.name,holds[std::size_t(activeHold)]->id);return;}
            auto h=std::make_unique<Hold>();
            h->id=int(holds.size())+1;h->button=int(index);h->tag=heldTag;h->grenade=heldGrenade&&heldItem;h->item=heldItem;h->down=now;
            if(h->grenade){
                h->camDownOk=readCamera(h->camDown);h->gameDown=gameClock();h->pawnDown=pawnPos;
                if(idlePre.valid&&idlePre.item==heldItem&&now-idlePre.t<1.0){
                    h->pre=idlePre;
                    if(idlePrePrev.valid&&idlePrePrev.item==heldItem)h->prePrev=idlePrePrev;
                }
                if(const auto* s=snapNow(heldItem))h->samples.push_back(*s);
                h->lastSample=now;
                int nearGrenades=0;
                for(const auto& [a,r]:table)if(r.grenade){Wardogs::Transform tr{};int off=0;
                    if(rootTransform(r.root,tr,off)&&distFromPlayer(tr.translation)>=0&&distFromPlayer(tr.translation)<=10)++nearGrenades;}
                ThrowLog("hold #%d %s START t=%.3f grenade '%s' item 0x%llX (class '%s') | camera %s loc %.1f,%.1f,%.1f pitch %.2f yaw %.2f | game %.4f | baseline %s | %zu objects slabbed | %d grenade-type actor(s) within 10 m",
                    h->id,b.name,rel(now),heldTag.c_str(),ull(heldItem),quietClass(heldItem).c_str(),h->camDownOk?"ok":"unread",
                    h->camDown.location.x,h->camDown.location.y,h->camDown.location.z,h->camDown.rotation.x,h->camDown.rotation.y,h->gameDown,
                    h->pre.valid?(h->prePrev.valid?"2 idle samples":"1 idle sample"):"none (grenade just taken out?)",
                    h->samples.empty()?0:h->samples.front().objs.size(),nearGrenades);
            }
            holds.push_back(std::move(h));activeHold=int(holds.size())-1;
            return;
        }
        if(activeHold<0||holds[std::size_t(activeHold)]->button!=int(index))return;
        const int hi=activeHold;activeHold=-1;
        auto& h=*holds[std::size_t(hi)];
        h.up=now;
        if(!h.grenade){h.analyzed=true;return;}
        urgentUntil=now+1.6;
        h.camUpOk=readCamera(h.camUp);h.gameUp=gameClock();
        Wardogs::Vector pp{};if(pawn&&reader.Position(pawn,pp))pawnPos=pp;
        h.pawnUp=pawnPos;
        // Button-up snapshot: kept out of the in-hold series (the game may
        // already have acted on the release); used only for release-set fields.
        if(heldItem==h.item)if(const auto* s=snapNow(h.item))h.release=*s;
        h.analyzeAt=now+0.2;pendingAnalysis.push_back(hi);
        ThrowLog("RELEASE hold #%d %s t=%.3f after %.3f s | camera %s loc %.1f,%.1f,%.1f pitch %.3f yaw %.3f roll %.3f fov %.1f | pawn %.1f,%.1f,%.1f | game %.4f",
            h.id,b.name,rel(now),now-h.down,h.camUpOk?"ok":"unread",h.camUp.location.x,h.camUp.location.y,h.camUp.location.z,
            h.camUp.rotation.x,h.camUp.rotation.y,h.camUp.rotation.z,h.camUp.fov,h.pawnUp.x,h.pawnUp.y,h.pawnUp.z,h.gameUp);
        // Grenade-type actors already in the level near the hand: tracked if
        // they leave the player within 1.5 s (a throw that reuses an actor).
        for(const auto& [a,r]:table){
            if(!r.grenade||a==h.item||a==heldItem)continue;
            bool tracked=false;for(const auto& tr:tracks)tracked|=tr.actor==a;
            if(tracked)continue;
            Wardogs::Transform tr{};int off=0;
            if(!rootTransform(r.root,tr,off))continue;
            const double d=distFromPlayer(tr.translation);
            if(d<0||d>5)continue;
            preCands.push_back({a,r.root,tr.translation-pawnPos,now+1.5,hi});
        }
    };
    auto onMark=[&](const char* source,double now){
        ++marks;
        Wardogs::Camera cam{};const bool camOk=readCamera(cam);
        ThrowLog("MARK #%d (%s) t=%.3f | held '%s' | pawn %.0f,%.0f,%.0f | camera %s pitch %.1f yaw %.1f",marks,source,rel(now),heldTag.c_str(),
            pawnPos.x,pawnPos.y,pawnPos.z,camOk?"ok":"unread",cam.rotation.x,cam.rotation.y);
        int shown=0;
        for(const auto& b:births)if(now-b.t<=5&&b.dist>=0&&b.dist<=30&&shown<15){
            ThrowLog("  appeared %.2f s before the mark: 0x%llX '%s' %.1f m at %.0f,%.0f,%.0f%s",now-b.t,ull(b.actor),b.name.c_str(),b.dist,b.pos.x,b.pos.y,b.pos.z,b.buildable?" [buildable pattern]":"");++shown;}
        if(!shown)ThrowLog("  no actor appeared within 30 m in the 5 s before this mark.");
        if(heldGrenade&&idlePre.valid&&idlePre.item==heldItem)if(const auto* s=snapNow(heldItem)){
            int changed=0;
            for(const auto& o:s->objs){
                const auto* base0=Find(idlePre,o.slot,o.address);if(!base0)continue;
                for(std::size_t off=0;off+4<=o.bytes.size();off+=4){
                    const auto a=U32(*base0,off),b2=U32(o,off);if(a==b2)continue;
                    if(++changed<=16)ThrowLog("  mark-diff vs %.2f s earlier: %s+0x%03zX 0x%08X -> 0x%08X (%g -> %g)",s->t-idlePre.t,labels[labelOf(o.slot,o.address)].c_str(),off,a,b2,AsFloat(a),AsFloat(b2));
                }
            }
            ThrowLog("  mark-diff: %d changed field(s) on the held grenade and its objects.",changed);
        }
    };

    // ---- main loop (~20 ms tick) ----
    ThrowLog("watching for %d s; heartbeat every 30 s.",seconds);
    double lastBeat=Seconds();
    const double end=t0+seconds;
    while(running&&Seconds()<end){
        const double tickStart=Seconds();
        memory.Clear();tickSnapTaken=false;tickSnap=Snap{};
        double now=Seconds();
        // keys first: their timestamps are the button edges
        if(keysOk){
            std::array<std::uint8_t,64> ks{};
            if(keys.Snapshot(ks)){
                keyFails=0;keyFailLogged=false;
                for(std::size_t i=0;i<buttons.size();++i){const bool d=TargetKeys::Bit(ks,buttons[i].vk)!=0;if(d!=buttons[i].held){buttons[i].held=d;onButton(i,d,now);}}
                if(f6Edge.Pressed(TargetKeys::Bit(ks,VK_F6)!=0))onMark("F6 game PC",now);
            }else if(++keyFails>=50&&!keyFailLogged){keyFailLogged=true;ThrowLog("WARNING: game-PC key state reads failing (50 in a row): buttons unseen until they recover.");}
        }
        if(f8Edge.Pressed((GetAsyncKeyState(VK_F8)&0x8000)!=0))onMark("F8 dev PC",now);
        // roster/camera refresh: every 2 s, not during a hold or a throw
        const bool busy=activeHold>=0||now<urgentUntil||!tracks.empty();
        if(now-lastCapture>=(world?2.:1.)&&(!busy||now-lastCapture>=10)){
            lastCapture=now;
            auto frame=reader.Capture(ToolPolicy(false),false,false);
            if(frame.valid){
                pawn=frame.local.pawn;pawnPos=frame.local.position;cameraManager=frame.cameraManager;cameraOffset=frame.cameraOffset;
                if(frame.world!=world)setupWorld(frame);
                else if(!tableBuilt&&now-lastTableTry>=5)tryBuildTable(frame);
                if(lastStatus!="ok"){ThrowLog("player read ok: pawn 0x%llX at %.0f,%.0f,%.0f, camera offset 0x%X",ull(pawn),pawnPos.x,pawnPos.y,pawnPos.z,cameraOffset);lastStatus="ok";}
            }else if(frame.status!=lastStatus||now-lastStatusLog>=30){
                lastStatus=frame.status;lastStatusLog=now;
                ThrowLog("waiting for the player read: %s (enter a match)",frame.status.c_str());
            }
            now=Seconds();
        }
        // held item
        if(pawn){
            const auto inv=reader.Ptr(pawn+O::PlayerInventory);
            const auto item=inv?reader.Ptr(inv+O::InventoryHeldItem):0;
            std::uint32_t id{};
            if(item&&!reader.Read(item+O::HeldItemId,id))id=0;
            if(!item||!id){
                if(heldItem&&++heldMisses==10){ThrowLog("held: nothing readable for 200 ms (was '%s') t=%.3f",heldTag.c_str(),rel(now));
                    heldItem=0;heldId=0;heldTag="(none)";heldGrenade=false;idlePre=Snap{};idlePrePrev=Snap{};}
            }else{
                heldMisses=0;
                if(id!=heldId){
                    std::string tag=reader.Name(id);
                    if(tag.empty()&&++heldNameMisses<25){} // name page cold: retry next tick
                    else{
                        if(tag.empty()){char b[32];std::snprintf(b,sizeof(b),"?(id 0x%X)",id);tag=b;}
                        heldNameMisses=0;heldItem=item;heldId=id;heldTag=tag;heldGrenade=GrenadeLikeTag(tag);idlePre=Snap{};idlePrePrev=Snap{};
                        ThrowLog("held: '%s' (id 0x%X) item 0x%llX class '%s'%s t=%.3f",tag.c_str(),id,ull(item),quietClass(item).c_str(),
                            heldGrenade?(Wardogs::IsLethalGrenadeTag(tag)?" [lethal grenade]":" [grenade-like]"):"",rel(now));
                    }
                }else if(item!=heldItem){
                    ThrowLog("held: item object changed 0x%llX -> 0x%llX (same tag '%s') t=%.3f",ull(heldItem),ull(item),heldTag.c_str(),rel(now));
                    heldItem=item;idlePre=Snap{};idlePrePrev=Snap{};
                }
            }
            if(now-lastPawnRead>=0.1){lastPawnRead=now;Wardogs::Vector pp{};if(reader.Position(pawn,pp))pawnPos=pp;}
        }
        // held-item slabs: 100 ms while the throw is held, 250 ms idle baselines
        if(activeHold>=0){
            auto& h=*holds[std::size_t(activeHold)];
            if(h.grenade&&now-h.lastSample>=0.1&&h.samples.size()<120){
                h.lastSample=now;
                if(heldItem==h.item)if(const auto* s=snapNow(h.item))h.samples.push_back(*s);
            }
        }else if(heldGrenade&&heldItem&&now-lastIdle>=0.25){
            lastIdle=now;
            if(const auto* s=snapNow(heldItem)){idlePrePrev=std::move(idlePre);idlePre=*s;}
        }
        // analysis 0.2 s after release, with an after-release sample if the
        // same item is still in hand
        for(auto it=pendingAnalysis.begin();it!=pendingAnalysis.end();){
            auto& h=*holds[std::size_t(*it)];
            if(now<h.analyzeAt){++it;continue;}
            if(heldItem==h.item)if(const auto* s=snapNow(h.item))h.post=*s;
            analyzeHold(h);
            it=pendingAnalysis.erase(it);
        }
        // actor list: 60 ms around throws, 250 ms otherwise
        if(tableBuilt&&now-lastList>=(busy?0.06:0.25)){
            lastList=now;
            std::vector<std::uint64_t> actors;
            if(!readList(actors)){if(++listFails%50==1)ThrowLog("actor list read failed (%d so far); retrying.",listFails);}
            else{
                bool shortRead=lastListCount>=100&&actors.size()*4<lastListCount*3;
                shortReads=shortRead?shortReads+1:0;
                if(shortReads>=3){shortRead=false;shortReads=0;}
                if(!shortRead)lastListCount=actors.size();
                std::vector<std::uint64_t> fresh;
                for(const auto a:actors)if(!table.count(a))fresh.push_back(a);
                if(fresh.size()>600)fresh.resize(600); // the rest next pass
                if(!fresh.empty()){
                    std::vector<Wardogs::Reader::Range> ranges;
                    for(const auto a:fresh){ranges.push_back({a+O::UObjectClass,8});ranges.push_back({a+O::ActorRootComponent,8});}
                    memory.Prefetch(ranges);
                    std::vector<std::pair<std::uint64_t,ActorRec>> born;
                    for(const auto a:fresh){ActorRec r;r.type=reader.Ptr(a+O::UObjectClass);r.root=reader.Ptr(a+O::ActorRootComponent);born.push_back({a,std::move(r)});}
                    ranges.clear();
                    for(const auto& [a,r]:born)if(r.root)ranges.push_back({r.root+O::ProjectileWorldTransform,sizeof(Wardogs::Transform)});
                    memory.Prefetch(ranges);
                    if(now-nearSecond>=1){nearSecond=now;nearLogged=0;}
                    for(auto& [a,r]:born){
                        r.name=typeName(r.type);r.grenade=GrenadeLikeType(r.name);r.buildable=BuildableLike(r.name);r.born=now;
                        Wardogs::Transform tr{};int off=0;
                        const bool posOk=rootTransform(r.root,tr,off);
                        const double d=posOk?distFromPlayer(tr.translation):-1;
                        births.push_back({now,a,r.name,d,posOk?tr.translation:Wardogs::Vector{},r.buildable});
                        // A type whose name read missed stays "?" in TypeNames: near a
                        // grenade hold (held, or up to 1 s after release) retry it, and
                        // if it still has no name, track it anyway (probation drops
                        // anything that does not fly away).
                        bool unnamedCandidate=false;
                        if(r.name=="?"&&r.type&&a!=heldItem&&posOk&&d>=0&&d<=40){
                            const int link=linkHold(now);
                            const Hold* h=link>=0?holds[std::size_t(link)].get():nullptr;
                            if(h&&(h->up==0||now-h->up<=1.0)){
                                if(names.Retry(r.type)){
                                    r.name=typeName(r.type);r.grenade=GrenadeLikeType(r.name);r.buildable=BuildableLike(r.name);
                                    ThrowLog("type-name retried near hold #%d: 0x%llX now '%s'%s",h->id,ull(a),r.name.c_str(),r.grenade?" [grenade-type]":"");
                                    births.back().name=r.name;births.back().buildable=r.buildable;
                                }else{
                                    unnamedCandidate=true;
                                    ThrowLog("unnamed actor 0x%llX (type 0x%llX, name read failed twice) born %.1f m from you near hold #%d: tracking it as a possible throw",ull(a),ull(r.type),d,h->id);
                                }
                            }
                        }
                        if((r.grenade||unnamedCandidate)&&a!=heldItem){
                            const int link=linkHold(now);
                            Wardogs::Camera cam{};
                            const double dc=posOk&&readCamera(cam)?(tr.translation-cam.location).Length()/100.:d;
                            if((posOk&&dc>=0&&dc<=10)||(link>=0&&(!posOk||dc<=40)))startTrack(a,r,now,false,link,dc);
                            else ThrowLog("grenade-born (not tracked): 0x%llX '%s' %.1f m from you t=%.3f",ull(a),r.name.c_str(),d,rel(now));
                        }
                        if(r.buildable){
                            Buildable B;B.root=r.root;B.name=r.name;B.born=now;
                            const auto where=describeTransform(r.root,&B.pos);B.posOk=!Zero(B.pos);
                            ++newBuildables[r.name];
                            ThrowLog("buildable-new: 0x%llX '%s' t=%.3f %s (%.1f m)",ull(a),r.name.c_str(),rel(now),where.c_str(),B.posOk?distFromPlayer(B.pos):-1.);
                            buildables[a]=std::move(B);lastWatchPick=-100;
                        }else if(!r.grenade&&d>=0&&d<=20&&nearLogged<20){
                            ++nearLogged;
                            ThrowLog("new-near: 0x%llX '%s' %.1f m at %.0f,%.0f,%.0f t=%.3f",ull(a),r.name.c_str(),d,tr.translation.x,tr.translation.y,tr.translation.z,rel(now));
                        }
                        table[a]=std::move(r);
                    }
                }
                std::erase_if(births,[&](const Birth& b){return now-b.t>10;});
                if(!shortRead){
                    std::unordered_set<std::uint64_t> current(actors.begin(),actors.end());
                    for(auto it=table.begin();it!=table.end();){
                        if(current.count(it->first)){++it;continue;}
                        const auto a=it->first;
                        if(it->second.buildable)buildableRemoved(a,now);
                        for(auto tr=tracks.begin();tr!=tracks.end();){
                            if(tr->actor==a){endTrack(*tr,"vanished from the actor list");tr=tracks.erase(tr);}else ++tr;}
                        std::erase_if(preCands,[&](const PreCand& c){return c.actor==a;});
                        it=table.erase(it);
                    }
                }
            }
        }
        // pre-existing grenade actors near the hand at release that move away
        for(auto it=preCands.begin();it!=preCands.end();){
            if(now>it->until){it=preCands.erase(it);continue;}
            Wardogs::Transform tr{};int off=0;
            if(rootTransform(it->root,tr,off)&&((tr.translation-pawnPos)-it->offset).Length()>100){
                const auto rec=table.find(it->actor);
                if(rec!=table.end())startTrack(it->actor,rec->second,now,true,it->hold,distFromPlayer(tr.translation));
                it=preCands.erase(it);continue;
            }
            ++it;
        }
        sampleTracks(now);
        if(tableBuilt&&now-lastBuildSlab>=1){lastBuildSlab=now;watchBuildables(now);}
        if(now-lastBeat>=30){
            lastBeat=now;
            int grenadeHolds=0;for(const auto& h:holds)grenadeHolds+=h->grenade?1:0;
            int watched=0;for(const auto& [a,B]:buildables)watched+=B.watched?1:0;
            ThrowLog("heartbeat: %.0f s | held '%s'%s | LMB %d/%d RMB %d/%d (down/up) | grenade holds %d | tracks active %zu, ended %d | actors %zu, buildables %zu (%d watched) | marks %d | keys %s | world 0x%llX",
                rel(now),heldTag.c_str(),heldGrenade?" [grenade]":"",buttons[0].downs,buttons[0].ups,buttons[1].downs,buttons[1].ups,grenadeHolds,
                tracks.size(),tracksEnded,table.size(),buildables.size(),watched,marks,keysOk?(keyFails?"failing":"ok"):"unavailable",ull(world));
        }
        const double spent=Seconds()-tickStart;
        if(spent<0.02)std::this_thread::sleep_for(std::chrono::duration<double>(0.02-spent));
    }
    // ---- wrap up ----
    ThrowLog("session ended at t=%.1f (%s).",rel(Seconds()),running?"timer":"Ctrl+C");
    if(activeHold>=0){auto& h=*holds[std::size_t(activeHold)];h.up=Seconds();if(h.grenade){h.analyzeAt=h.up;pendingAnalysis.push_back(activeHold);}activeHold=-1;}
    for(const int i:pendingAnalysis)analyzeHold(*holds[std::size_t(i)]);
    pendingAnalysis.clear();
    for(auto& tr:tracks)endTrack(tr,"session end");
    tracks.clear();

    ThrowLog("");
    ThrowLog("==================== SUMMARY (read top-down) ====================");
    int gh[2]{},linked[2]{},unlinked=0;
    for(const auto& h:holds)if(h->grenade)++gh[h->button];
    for(const auto& s:summaries){if(s.button>=0)++linked[s.button];else ++unlinked;}
    ThrowLog("Q1 throw buttons: key state %s. Edges (down/up): LMB %d/%d, RMB %d/%d, MMB %d/%d, XB1 %d/%d, XB2 %d/%d.",
        keysOk?"read from the game PC":"UNAVAILABLE",buttons[0].downs,buttons[0].ups,buttons[1].downs,buttons[1].ups,buttons[2].downs,buttons[2].ups,
        buttons[3].downs,buttons[3].ups,buttons[4].downs,buttons[4].ups);
    ThrowLog("   grenade holds: LMB %d, RMB %d. Tracked throws linked to a hold: LMB %d, RMB %d; unlinked %d.",gh[0],gh[1],linked[0],linked[1],unlinked);
    for(int b=0;b<2;++b){
        int n=0;double sp=0,po=0,f=0,r=0,u=0,mn=1e9,mx=-1e9,pmn=1e9,pmx=-1e9;
        for(const auto& s:summaries)if(s.button==b&&s.haveV&&s.haveCam){++n;sp+=s.speed;po+=s.pitchOff;f+=s.fwd;r+=s.right;u+=s.up;
            mn=std::min(mn,s.speed);mx=std::max(mx,s.speed);pmn=std::min(pmn,s.pitchOff);pmx=std::max(pmx,s.pitchOff);}
        if(n)ThrowLog("   %s throws (n=%d): speed mean %.0f cm/s (%.0f..%.0f), pitch offset mean %+.1f deg (%+.1f..%+.1f), first sample cam-space mean fwd %.0f right %.0f up %.0f cm",
            b==0?"LMB":"RMB",n,sp/n,mn,mx,po/n,pmn,pmx,f/n,r/n,u/n);
        else ThrowLog("   %s throws: none with a camera and a speed estimate.",b==0?"LMB":"RMB");
    }
    ThrowLog("   Reading: a button that started grenade holds and whose holds produced tracked throws throws; the faster/higher one is overhand (expected LMB overhand, RMB underhand).");
    {
        std::vector<std::pair<std::uint64_t,const CookAgg*>> c;
        for(const auto& [k,a]:cookAgg)c.push_back({k,&a});
        std::sort(c.begin(),c.end(),[](const auto& x,const auto& y){
            const bool xc=x.second->clockLike*2>=x.second->holds,yc=y.second->clockLike*2>=y.second->holds;
            if(xc!=yc)return !xc;
            if(x.second->holds!=y.second->holds)return x.second->holds>y.second->holds;
            return x.first<y.first;});
        const int total=gh[0]+gh[1];
        ThrowLog("Q2 cook timer candidates (fields running at 0.7-1.3 s/s during a grenade hold; not clock-like first, then most holds; %d grenade holds):",total);
        if(c.empty())ThrowLog("   none: no float/double in the held item or its objects ran at ~1 s/s while a throw was held.");
        for(std::size_t i=0;i<c.size()&&i<15;++i){
            const auto& a=*c[i].second;
            ThrowLog("   #%zu %s %s: in %d hold(s) (LMB %d, RMB %d), mean rate %+.2f s/s, last hold %.3f -> %.3f, clock-like in %d",
                i+1,keyLabel(c[i].first).c_str(),a.isDouble?"double":"float",a.holds,a.lmb,a.rmb,a.rateSum/a.holds,a.lastStart,a.lastEnd,a.clockLike);
        }
    }
    {
        std::vector<std::pair<std::uint64_t,const StateAgg*>> s;
        for(const auto& [k,a]:stateAgg)s.push_back({k,&a});
        std::sort(s.begin(),s.end(),[](const auto& x,const auto& y){
            const int xs=x.second->press+x.second->release,ys=y.second->press+y.second->release;
            return xs!=ys?xs>ys:x.first<y.first;});
        ThrowLog("Q3 throw state/mode candidates:");
        ThrowLog("   set at press or release (steady while held; most holds first):");
        if(s.empty())ThrowLog("   none.");
        for(std::size_t i=0;i<s.size()&&i<15;++i){
            const auto& a=*s[i].second;
            ThrowLog("   %s: press-set in %d hold(s), release-set in %d (LMB %d, RMB %d) | last before 0x%08X hold 0x%08X after 0x%08X",
                keyLabel(s[i].first).c_str(),a.press,a.release,a.lmb,a.rmb,a.lastPre,a.lastHold,a.lastPost);
        }
        modeDiff(30,true);
    }
    {
        int cooked=0;for(const auto& s:summaries)cooked+=s.holdSeconds>=1.5?1:0;
        ThrowLog("Q4 throw physics: %zu throw(s) summarized (%d from holds >= 1.5 s, i.e. cooked), %d dropped as static. Samples are 'throw-sample #N' lines (world cm, game clock), one 'throw-summary #N' per throw; fit offline.",
            summaries.size(),cooked,tracksDropped);
        for(const auto& s:summaries)
            ThrowLog("   #%d %s held %.2f s | first sample %+.3f s | v0 %.0f cm/s pitch offset %+.2f yaw offset %+.2f | cam-space fwd %.0f right %.0f up %.0f | impact %s | lifetime %.2f s",
                s.id,s.button<0?"unlinked":s.button==0?"LMB":"RMB",s.holdSeconds,s.firstDelay,s.speed,s.pitchOff,s.yawOff,s.fwd,s.right,s.up,
                s.impact>=0?([&]{static char b[24];std::snprintf(b,sizeof(b),"+%.2f s",s.impact);return b;}()):"none",s.life);
    }
    if(worldsSeen.empty())ThrowLog("Q5 world name: no world was read (never in a match?).");
    for(std::size_t i=0;i<worldsSeen.size();++i){
        const auto& w=worldsSeen[i];
        if(w.matches.empty())ThrowLog("Q5 world #%zu (0x%llX): no NorthAmerica/Russia/Europe match; chain: %s",i+1,ull(w.world),
            w.chainTop.empty()?"(none readable)":w.chainTop.back().c_str());
        for(const auto& m:w.matches)ThrowLog("Q5 world #%zu (0x%llX): %s",i+1,ull(w.world),m.c_str());
    }
    if(buildStrings.empty())ThrowLog("Q6 build id: nothing readable.");
    for(const auto& b:buildStrings)ThrowLog("Q6 build id: %s",b.c_str());
    for(std::size_t i=0;i<worldsSeen.size();++i){
        const auto& w=worldsSeen[i];
        std::string types;for(const auto& t:w.buildableTypes){if(!types.empty())types+=", ";types+=t;}
        ThrowLog("Q7 buildables, world #%zu at start: %s",i+1,types.empty()?"no type matched the patterns":types.c_str());
    }
    {
        std::string placed,removed;
        for(const auto& [n,c]:newBuildables){if(!placed.empty())placed+=", ";placed+=std::to_string(c)+" x '"+n+"'";}
        for(const auto& [n,c]:removedBuildables){if(!removed.empty())removed+=", ";removed+=std::to_string(c)+" x '"+n+"'";}
        ThrowLog("Q7 placed this session: %s",placed.empty()?"none seen":placed.c_str());
        ThrowLog("Q7 removed this session: %s | watched removals with a field change first: %d, without: %d, unwatched: %d (see 'buildable-change' lines for health-like fields)",
            removed.empty()?"none seen":removed.c_str(),removedWithChanges,removedWithout,removedUnwatched);
        int changedStill=0;for(const auto& [a,B]:buildables)changedStill+=B.changes?1:0;
        ThrowLog("Q7 buildables still present with slab changes: %d. Mark lines ('MARK #') list every actor that appeared within 30 m in the 5 s before, for names the patterns miss.",changedStill);
    }
    ThrowLog("==================== END SUMMARY ====================");
    return 0;
}
// --watch-cook [--seconds=N] [--objects=0x<rva>]: find where the grenade cook
// time and the fuse live (2026-12-15). Read-only. The throw ability
// (B_Action_ThrowExplosive_C, native base WDAction_Throw) keeps a double
// CurrentCookTime, a cook timer handle and the spawned explosive; the thrown
// grenade (WDExplosive) carries a WDThrowParams {float, Vector}. Field offsets
// come from the classes' own reflection data, so nothing here is guessed.
// At 20 Hz it logs every change in each throw ability instance (named fields
// decoded, unnamed 8-byte words raw) and every explosive actor's fields and
// position from spawn to removal, timed by the world clock (world+0x180) and
// the replicated server time. Throw buttons on the game PC are logged as they
// go down and up.
static int WatchCookMode(int argc,char** argv){
    namespace O=Wardogs::Offsets;
    namespace R=Wardogs::Dump::Refl;
    using Wardogs::Dump::ClassDump;
    using Wardogs::Dump::MemberInfo;
    using ull=unsigned long long;
    int seconds=600;std::uint64_t objectsRva=MapDiagnostic::ObjectsRva;
    for(int i=2;i<argc;++i){const std::string_view arg(argv[i]);
        if(arg.starts_with("--seconds="))seconds=std::max(10,std::atoi(std::string(arg.substr(10)).c_str()));
        else if(arg.starts_with("--objects=")){
            const std::string value(arg.substr(10));char* end=nullptr;
            const auto parsed=std::strtoull(value.c_str(),&end,16);
            if(end&&*end=='\0')objectsRva=parsed;
        }
    }
    char logName[96];
    {SYSTEMTIME st;GetLocalTime(&st);
        sprintf_s(logName,"WardogsTools-cook-%04u%02u%02u-%02u%02u%02u.log",st.wYear,st.wMonth,st.wDay,st.wHour,st.wMinute,st.wSecond);}
    if(fopen_s(&throwLogFile,logName,"w")!=0)throwLogFile=nullptr;
    struct LogCloser {~LogCloser(){if(throwLogFile){std::fclose(throwLogFile);throwLogFile=nullptr;}}} logCloser;
    ThrowLog(throwLogFile?"full log -> %s (kept: the console log is wiped by the next launch)":"WARNING: could not open %s; this run is only in the console log.",logName);
    ThrowLog("=== --watch-cook: grenade cook time and fuse (%d s) ===",seconds);
    ThrowLog("PROTOCOL (overlay closed; a quiet spot, frag in hand):");
    ThrowLog("  1. Three throws with no cook, onto open ground. Let each explode before the next.");
    ThrowLog("  2. Cooked throws: hold the cook about 1 s, 2 s and 3 s, then throw. Let each explode.");
    ThrowLog("  3. Start a cook and cancel it, if the game lets you.");
    ThrowLog("  Leave a few seconds between steps. Ctrl+C ends early. This mode only reads game memory; it never writes.");
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    VmmGuard guard;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    {std::vector<std::string> build;ThrowWatch::LogBuildIdentity(reader,base,build);}
    Wardogs::Dump::Reflection reflection(base,reader,[&](const auto& ranges){memory.Prefetch(ranges);});
    const auto anchors=reflection.Verify(objectsRva);
    if(!anchors.Ok()){
        ThrowLog("FAIL: object table or name pool unusable (header %d, walk %d, names %d). Try --objects=0x... first.",
            anchors.header,anchors.walk,anchors.names);
        return 1;
    }
    TargetKeys keys;
    const bool keysOk=keys.Init(Dma::pid);
    if(!keysOk)ThrowLog("WARNING: game-PC key state unavailable: throw buttons are not logged.");

    // ---- classes: what each class pointer is, and its reflected layout ----
    enum Kind {Other=0,Ability=1,Explosive=2};
    std::unordered_map<std::uint64_t,int> kinds;
    auto structName=[&](std::uint64_t s){std::uint32_t id{};return reader.Read(s+R::ObjectName,id)?reader.Name(id):std::string{};};
    auto kindOf=[&](std::uint64_t klass)->int{
        if(auto it=kinds.find(klass);it!=kinds.end())return it->second;
        int kind=Other;
        auto current=klass;
        for(int depth=0;depth<32&&Wardogs::Pointer(current);++depth){
            const auto n=structName(current);
            if(n=="WDAction_Throw"){kind=Ability;break;}
            if(n=="WDExplosive"){kind=Explosive;break;}
            if(n=="Object"||n=="Actor"||n.empty())break;
            current=reader.Ptr(current+R::StructSuper);
        }
        return kinds[klass]=kind;
    };
    std::unordered_map<std::uint64_t,ClassDump> dumps;
    std::map<std::string,ClassDump> structs; // script structs by name (WDThrowParams)
    auto skipOwner=[](const std::string& owner){return owner=="Object"||owner=="Actor";};
    auto dumpOf=[&](std::uint64_t klass)->const ClassDump&{
        if(auto it=dumps.find(klass);it!=dumps.end())return it->second;
        ClassDump d;reflection.DumpStruct(klass,d);
        ThrowLog("class %s (0x%llX): size 0x%X, %zu fields%s; own and inherited fields below Actor:",d.name.c_str(),ull(klass),d.size,
            d.members.size(),d.complete?"":" (chain incomplete)");
        for(const auto& m:d.members)if(!skipOwner(m.owner))
            ThrowLog("    +0x%04X %-6X %-22s %s.%s%s%s",m.offset,m.size*m.arrayDim,m.type.c_str(),m.owner.c_str(),m.name.c_str(),
                m.target.empty()?"":" -> ",m.target.c_str());
        return dumps[klass]=std::move(d);
    };
    std::string (*hexBytes)(const std::uint8_t*,std::size_t)=[](const std::uint8_t* p,std::size_t n){
        std::string s;char b[4];
        for(std::size_t i=0;i<n;++i){std::snprintf(b,sizeof(b),"%02X",p[i]);s+=b;if(i%8==7&&i+1<n)s+=' ';}
        return s;
    };
    std::function<std::string(const MemberInfo&,const std::uint8_t*)> decode=[&](const MemberInfo& m,const std::uint8_t* p)->std::string{
        char b[200];
        const std::size_t size=std::size_t(m.size)*std::max(1,m.arrayDim);
        if(m.type=="DoubleProperty"){double v;std::memcpy(&v,p,8);std::snprintf(b,sizeof(b),"%.4f",v);return b;}
        if(m.type=="FloatProperty"){float v;std::memcpy(&v,p,4);std::snprintf(b,sizeof(b),"%.4f",v);return b;}
        if(m.type=="IntProperty"){std::int32_t v;std::memcpy(&v,p,4);return std::to_string(v);}
        if(m.type=="Int64Property"){std::int64_t v;std::memcpy(&v,p,8);return std::to_string(v);}
        if(m.type=="ObjectProperty"||m.type=="ClassProperty"){
            std::uint64_t q;std::memcpy(&q,p,8);
            if(!q)return "null";
            if(!Wardogs::Pointer(q)){std::snprintf(b,sizeof(b),"0x%llX",ull(q));return b;}
            std::snprintf(b,sizeof(b),"0x%llX %s (%s)",ull(q),reflection.ObjectName(q).c_str(),reflection.ClassName(q).c_str());return b;
        }
        if(m.type=="StructProperty"&&m.target=="Vector"&&size>=24){
            double v[3];std::memcpy(v,p,24);
            std::snprintf(b,sizeof(b),"(%.2f, %.2f, %.2f) |%.2f|",v[0],v[1],v[2],std::sqrt(v[0]*v[0]+v[1]*v[1]+v[2]*v[2]));return b;
        }
        if(m.type=="StructProperty")
            if(auto it=structs.find(m.target);it!=structs.end()&&!it->second.members.empty()){
                std::string s="{";
                for(const auto& inner:it->second.members)
                    if(inner.offset+inner.size<=size)s+=(s.size()>1?", ":"")+inner.name+"="+decode(inner,p+inner.offset);
                return s+"}";
            }
        return hexBytes(p,std::min<std::size_t>(size,32));
    };

    // Object table pass: script structs by name, and live throw ability instances.
    struct Watched {std::uint64_t obj{},klass{};int kind{},id{};std::string label;std::vector<std::uint8_t> last;
        std::vector<int> wordChanges;double bornT{},bornClock{},lastMoveClock{};Wardogs::Vector lastPos{};bool posOk{};
        std::vector<std::pair<double,Wardogs::Vector>> early;bool velocityLogged{};std::string throwParams;};
    std::unordered_map<std::uint64_t,Watched> abilities,grenades;
    int nextId=0;
    std::vector<std::string> summary;
    std::unordered_map<std::uint64_t,std::string> metaNames;
    auto scanObjects=[&](bool wantStructs){
        const double start=Seconds();
        std::vector<std::pair<std::uint64_t,std::uint64_t>> found;
        reflection.ForEachObject([&](std::uint64_t object,std::uint64_t klass,std::uint32_t id){
            auto it=metaNames.find(klass);
            if(it==metaNames.end())it=metaNames.emplace(klass,structName(klass)).first;
            if(wantStructs&&it->second=="ScriptStruct"){
                const auto n=reader.Name(id);
                if(n=="WDThrowParams"&&!structs.contains(n)){ClassDump d;reflection.DumpStruct(object,d);structs[n]=std::move(d);}
                return;
            }
            if(Wardogs::Usmap::IsStructClass(it->second))return;
            if(kindOf(klass)==Ability&&!abilities.contains(object)&&!reader.Name(id).starts_with("Default__"))found.push_back({object,klass});
        });
        memory.Clear();
        for(const auto& [object,klass]:found){
            Watched w;w.obj=object;w.klass=klass;w.kind=Ability;w.id=++nextId;
            std::string chain=reflection.ObjectName(object);
            auto outer=object;
            for(int k=0;k<4;++k){outer=reader.Ptr(outer+0x20);if(!outer)break;chain+=" <- "+reflection.ObjectName(outer)+" ("+reflection.ClassName(outer)+")";}
            w.label=chain;
            ThrowLog("ability #%d at 0x%llX: %s",w.id,ull(object),chain.c_str());
            dumpOf(klass);
            abilities.emplace(object,std::move(w));
        }
        ThrowLog("object table scanned in %.1f s: %zu throw ability instance(s) known.",Seconds()-start,abilities.size());
    };
    scanObjects(true);
    if(auto it=structs.find("WDThrowParams");it!=structs.end()){
        ThrowLog("struct WDThrowParams: size 0x%X",it->second.size);
        for(const auto& m:it->second.members)ThrowLog("    +0x%04X %-6X %-22s %s",m.offset,m.size,m.type.c_str(),m.name.c_str());
    } else ThrowLog("WARNING: struct WDThrowParams not found; its field shows as raw bytes.");

    // Server time: GameStateBase's replicated world time, offsets from reflection.
    std::uint64_t gameStateOffset=O::WorldGameState,serverTimeOffset=0;bool serverTimeDouble=true;
    auto findServerTime=[&](std::uint64_t world){
        const auto gs=reader.Ptr(world+gameStateOffset);
        const auto gsClass=gs?reader.Ptr(gs+R::ObjectClass):0;
        if(!gsClass)return;
        for(const auto& m:dumpOf(gsClass).members){
            if(m.name=="ReplicatedWorldTimeSecondsDouble"){serverTimeOffset=m.offset;serverTimeDouble=true;}
            else if(m.name=="ReplicatedWorldTimeSeconds"&&!serverTimeOffset){serverTimeOffset=m.offset;serverTimeDouble=m.type=="DoubleProperty";}
            // Obfuscated names: in stock GameStateBase the first double is ReplicatedWorldTimeSecondsDouble.
            else if(m.owner=="GameStateBase"&&m.type=="DoubleProperty"&&!serverTimeOffset){serverTimeOffset=m.offset;serverTimeDouble=true;}
        }
        ThrowLog("server time: %s",serverTimeOffset?"GameState replicated world time":"not found (logged as 0)");
    };

    // ---- sampling ----
    const double t0=Seconds();
    std::uint64_t lastWorld=0,pawn=0,actionPawn=0,actionComp=0;double lastPawn=-100,lastScan=Seconds(),lastCompFind=-100;
    std::unordered_map<std::uint64_t,std::uint64_t> actorClass;
    bool lmbHeld=false,rmbHeld=false;
    char stamp[96]{};
    auto diff=[&](Watched& w,const std::vector<std::uint8_t>& now,const ClassDump& d){
        if(w.last.size()!=now.size()){w.last=now;w.wordChanges.assign(now.size()/8+1,0);return;}
        std::vector<bool> covered(now.size());
        for(const auto& m:d.members){
            const std::size_t size=std::size_t(m.size)*std::max(1,m.arrayDim);
            if(m.offset+size>now.size()||skipOwner(m.owner))continue;
            for(std::size_t k=0;k<size;++k)covered[m.offset+k]=true;
            if(!std::memcmp(w.last.data()+m.offset,now.data()+m.offset,size))continue;
            ThrowLog("%s %s #%d %s [+0x%X %s]: %s -> %s",stamp,w.kind==Ability?"ability":"grenade",w.id,m.name.c_str(),m.offset,m.type.c_str(),
                decode(m,w.last.data()+m.offset).c_str(),decode(m,now.data()+m.offset).c_str());
        }
        for(std::size_t o=0x28;o+8<=now.size();o+=8){
            bool any=false;for(std::size_t k=0;k<8;++k)any=any||covered[o+k];
            if(any||!std::memcmp(w.last.data()+o,now.data()+o,8))continue;
            int& n=w.wordChanges[o/8];
            if(++n>20)continue;
            std::uint64_t a,b;double da,db;float fb[2];
            std::memcpy(&a,w.last.data()+o,8);std::memcpy(&b,now.data()+o,8);std::memcpy(&da,&a,8);std::memcpy(&db,&b,8);std::memcpy(fb,&b,8);
            ThrowLog("%s %s #%d unnamed +0x%zX: %016llX -> %016llX (double %.4f -> %.4f; floats %.4f %.4f)%s",stamp,
                w.kind==Ability?"ability":"grenade",w.id,o,ull(a),ull(b),da,db,fb[0],fb[1],n==20?"; changes too often, muted":"");
        }
        w.last=now;
    };
    auto readSlab=[&](std::uint64_t obj,std::uint32_t size,std::vector<std::uint8_t>& out)->bool{
        out.resize(std::min<std::uint32_t>(std::max<std::uint32_t>(size,0x30),0x4000));
        return memory.Read(obj,out.data(),out.size());
    };
    auto readPos=[&](std::uint64_t actor,Wardogs::Vector& p)->bool{
        const auto root=reader.Ptr(actor+O::ActorRootComponent);
        return root&&reader.Read(root+O::ProjectileWorldTransform+offsetof(Wardogs::Transform,translation),p);
    };
    auto distance=[](const Wardogs::Vector& a,const Wardogs::Vector& b){
        return std::sqrt((a.x-b.x)*(a.x-b.x)+(a.y-b.y)*(a.y-b.y)+(a.z-b.z)*(a.z-b.z));};
    ThrowLog("sampling at 20 Hz. Lines start [wall s since start | world clock | server time].");
    while(running&&Seconds()-t0<seconds){
        const double passStart=Seconds();
        memory.Clear();
        const auto world=reader.Ptr(base+O::GWorld);
        if(world!=lastWorld){
            ThrowLog("world 0x%llX%s",ull(world),world?"":" (none: menu or loading)");
            lastWorld=world;grenades.clear();actorClass.clear();serverTimeOffset=0;
            if(world)findServerTime(world);
        }
        double clock{},server{};
        if(world){
            reader.Read(world+O::WorldClock,clock);
            const auto gs=reader.Ptr(world+gameStateOffset);
            if(gs&&serverTimeOffset){
                if(serverTimeDouble)reader.Read(gs+serverTimeOffset,server);
                else {float f{};reader.Read(gs+serverTimeOffset,f);server=f;}
            }
        }
        std::snprintf(stamp,sizeof(stamp),"[%8.3f | %10.3f | %10.3f]",passStart-t0,clock,server);
        if(world&&passStart-lastPawn>1){
            lastPawn=passStart;pawn=0;
            const auto instance=reader.Ptr(world+O::GameInstance);
            std::uint64_t controller=0;
            if(instance)for(auto local:reader.Pointers(instance+O::LocalPlayers,16))
                if((controller=reader.Ptr(local+O::LocalPlayerController)))break;
            for(auto off:{O::ControllerPawnCurrent,O::ControllerPawn,O::ControllerPawnAlt})
                if(controller&&(pawn=reader.Ptr(controller+off)))break;
        }
        Wardogs::Vector pawnPos{};
        const auto pawnRoot=pawn?reader.Ptr(pawn+O::ActorRootComponent):0;
        const bool pawnOk=pawnRoot&&reader.Read(pawnRoot+O::SceneRelativeLocation,pawnPos);
        if(keysOk){
            std::array<std::uint8_t,64> k{};
            if(keys.Snapshot(k)){
                const bool l=TargetKeys::Bit(k,0x01),r=TargetKeys::Bit(k,0x02);
                if(l!=lmbHeld)ThrowLog("%s LMB %s",stamp,l?"down":"up");
                if(r!=rmbHeld)ThrowLog("%s RMB %s",stamp,r?"down":"up");
                lmbHeld=l;rmbHeld=r;
            }
        }
        // Throw ability instances live only while the action runs, too briefly for
        // the object table scan: look for them in the pawn's action system
        // component every pass (its pointer fields and pointer arrays).
        if(pawn!=actionPawn||(!actionComp&&passStart-lastCompFind>1)){
            lastCompFind=passStart;actionPawn=pawn;actionComp=0;
            const auto pawnClass=pawn?reader.Ptr(pawn+R::ObjectClass):0;
            std::vector<std::uint8_t> slab;
            if(pawnClass&&readSlab(pawn,dumpOf(pawnClass).size,slab))
                for(std::size_t o=0x28;o+8<=slab.size()&&!actionComp;o+=8){
                    std::uint64_t q;std::memcpy(&q,slab.data()+o,8);
                    if(Wardogs::Pointer(q)&&reflection.ClassName(q).find("ActionSystemComponent")!=std::string::npos){
                        actionComp=q;
                        ThrowLog("%s action system component at pawn+0x%zX: 0x%llX (%s)",stamp,o,ull(q),reflection.ClassName(q).c_str());
                    }
                }
        }
        if(actionComp){
            const auto compClass=reader.Ptr(actionComp+R::ObjectClass);
            std::vector<std::uint8_t> slab;
            if(compClass&&readSlab(actionComp,dumpOf(compClass).size,slab)){
                auto consider=[&](std::uint64_t e,const char* how,std::size_t o){
                    if(!Wardogs::Pointer(e)||abilities.contains(e))return;
                    const auto k=reader.Ptr(e+R::ObjectClass);
                    if(!k||kindOf(k)!=Ability)return;
                    Watched w;w.obj=e;w.klass=k;w.kind=Ability;w.id=++nextId;
                    w.label=reflection.ObjectName(e);
                    ThrowLog("%s ability #%d at 0x%llX: %s, %s component+0x%zX",stamp,w.id,ull(e),w.label.c_str(),how,o);
                    dumpOf(k);
                    abilities.emplace(e,std::move(w));
                };
                for(std::size_t o=0x28;o+16<=slab.size();o+=8){
                    std::uint64_t data;std::int32_t count,capacity;
                    std::memcpy(&data,slab.data()+o,8);std::memcpy(&count,slab.data()+o+8,4);std::memcpy(&capacity,slab.data()+o+12,4);
                    consider(data,"pointer at",o);
                    if(!Wardogs::Pointer(data)||count<=0||count>64||capacity<count)continue;
                    std::array<std::uint64_t,64> items{};
                    if(!memory.Read(data,items.data(),std::size_t(count)*8))continue;
                    for(int k=0;k<count;++k)consider(items[k],"array at",o);
                }
            }
        }
        // Throw ability instances.
        for(auto it=abilities.begin();it!=abilities.end();){
            auto& w=it->second;std::vector<std::uint8_t> now;
            std::uint64_t klass{};
            if(!reader.Read(w.obj+R::ObjectClass,klass)||klass!=w.klass){
                ThrowLog("%s ability #%d gone",stamp,w.id);it=abilities.erase(it);continue;}
            const auto& d=dumpOf(w.klass);
            if(readSlab(w.obj,d.size,now))diff(w,now,d);
            ++it;
        }
        // Explosive actors in the persistent level.
        if(world){
            const auto level=reader.Ptr(world+O::WorldPersistentLevel);
            struct {std::uint64_t data;std::int32_t count,capacity;} arr{};
            std::vector<std::uint64_t> actors;
            if(level&&reader.Read(level+O::LevelActors,arr)&&Wardogs::Pointer(arr.data)&&arr.count>0&&arr.count<200000){
                actors.resize(std::size_t(arr.count));
                if(!memory.Read(arr.data,actors.data(),actors.size()*8))actors.clear();
            }
            std::unordered_set<std::uint64_t> present;
            for(const auto actor:actors){
                if(!Wardogs::Pointer(actor))continue;
                present.insert(actor);
                auto ac=actorClass.find(actor);
                if(ac==actorClass.end())ac=actorClass.emplace(actor,reader.Ptr(actor+R::ObjectClass)).first;
                if(!ac->second||kindOf(ac->second)!=Explosive||grenades.contains(actor))continue;
                Watched w;w.obj=actor;w.klass=ac->second;w.kind=Explosive;w.id=++nextId;w.bornT=passStart-t0;w.bornClock=clock;
                const auto& d=dumpOf(w.klass);
                w.posOk=readPos(actor,w.lastPos);w.lastMoveClock=clock;
                ThrowLog("%s grenade #%d %s (%s) at 0x%llX, %.1f m from you",stamp,w.id,reflection.ObjectName(actor).c_str(),d.name.c_str(),ull(actor),
                    w.posOk&&pawnOk?distance(w.lastPos,pawnPos)/100:-1.0);
                std::vector<std::uint8_t> now;
                if(readSlab(actor,d.size,now)){
                    for(const auto& m:d.members){
                        const std::size_t size=std::size_t(m.size)*std::max(1,m.arrayDim);
                        if(skipOwner(m.owner)||m.offset+size>now.size())continue;
                        const auto text=decode(m,now.data()+m.offset);
                        ThrowLog("    %s.%s = %s",m.owner.c_str(),m.name.c_str(),text.c_str());
                        if(m.target=="WDThrowParams")w.throwParams=text;
                    }
                    w.last=now;w.wordChanges.assign(now.size()/8+1,0);
                }
                if(w.posOk)w.early.push_back({clock,w.lastPos});
                grenades.emplace(actor,std::move(w));
            }
            for(auto ac=actorClass.begin();ac!=actorClass.end();)ac=present.contains(ac->first)?std::next(ac):actorClass.erase(ac);
            for(auto it=grenades.begin();it!=grenades.end();){
                auto& w=it->second;
                if(!present.contains(w.obj)){
                    char line[400];
                    std::snprintf(line,sizeof(line),"grenade #%d (%s): seen %.2f s (world clock), last moved %.2f s after first seen%s%s",
                        w.id,dumps[w.klass].name.c_str(),clock-w.bornClock,w.lastMoveClock-w.bornClock,
                        w.throwParams.empty()?"":"; throw params ",w.throwParams.c_str());
                    ThrowLog("%s %s; removed",stamp,line);summary.push_back(line);
                    it=grenades.erase(it);continue;
                }
                std::vector<std::uint8_t> now;
                const auto& d=dumpOf(w.klass);
                if(readSlab(w.obj,d.size,now))diff(w,now,d);
                Wardogs::Vector p{};
                if(readPos(w.obj,p)){
                    if(distance(p,w.lastPos)>0.5)w.lastMoveClock=clock;
                    w.lastPos=p;
                    if(!w.velocityLogged){
                        w.early.push_back({clock,p});
                        const auto& [c0,p0]=w.early.front();
                        if(clock-c0>=0.1&&w.early.size()>=3){
                            // Velocity at first sight: two-step finite difference, gravity removed (1440 cm/s^2 measured).
                            const auto& [c1,p1]=w.early[1];
                            const double dt=c1-c0;
                            if(dt>0){
                                const Wardogs::Vector v{(p1.x-p0.x)/dt,(p1.y-p0.y)/dt,(p1.z-p0.z)/dt+0.5*1440*dt};
                                ThrowLog("%s grenade #%d velocity at first sight (%.2f, %.2f, %.2f) |%.2f| cm/s over %.3f s",stamp,w.id,v.x,v.y,v.z,
                                    std::sqrt(v.x*v.x+v.y*v.y+v.z*v.z),dt);
                            }
                            w.velocityLogged=true;
                        }
                    }
                }
                ++it;
            }
        }
        // New ability instances appear when the item is equipped: rescan while nothing new is in flight
        // (placed C4 and old grenades left on the map do not hold it off).
        const bool fresh=std::any_of(grenades.begin(),grenades.end(),[&](const auto& g){return passStart-t0-g.second.bornT<8;});
        if(Seconds()-lastScan>10&&!fresh&&!lmbHeld&&!rmbHeld){scanObjects(false);lastScan=Seconds();}
        const double spent=Seconds()-passStart;
        if(spent<0.05)std::this_thread::sleep_for(std::chrono::duration<double>(0.05-spent));
    }
    ThrowLog("== SUMMARY ==");
    if(summary.empty())ThrowLog("no explosives seen.");
    for(const auto& s:summary)ThrowLog("%s",s.c_str());
    ThrowLog("done; full log in %s",logName);
    return 0;
}
// --find-throw-ability [--seconds=N]: run the overlay's throw ability search
// (ThrowArc.h ThrowAbilityFinder, same pawn route and reads) against the live
// game, logging its status as it changes, then the fuse and cook timer twice a
// second once found. Read-only; hold a frag, no need to throw or cook.
static int FindThrowAbilityMode(int argc,char** argv){
    namespace O=Wardogs::Offsets;
    using ull=unsigned long long;
    int seconds=120;
    for(int i=2;i<argc;++i){const std::string_view arg(argv[i]);
        if(arg.starts_with("--seconds="))seconds=std::max(10,std::atoi(std::string(arg.substr(10)).c_str()));}
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    VmmGuard guard;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},[&](const auto& r){memory.Prefetch(r);});
    reader.nameMissHold=1;
    Wardogs::ThrowArc::ThrowAbilityFinder finder;
    Wardogs::ThrowArc::CookTimer cook;
    Log("Hold a frag (no need to throw or cook). Search status as it changes, for %d s; Ctrl+C ends. Read-only.",seconds);
    std::string lastStatus,lastTag;std::uint64_t lastPawn=0;double lastLine=0;
    const double t0=Seconds();
    while(running&&Seconds()-t0<seconds){
        memory.Clear();
        const double now=Seconds();
        const auto world=reader.Ptr(base+O::GWorld);
        const auto instance=world?reader.Ptr(world+O::GameInstance):0;
        std::uint64_t controller=0,pawn=0;
        if(instance)for(auto local:reader.Pointers(instance+O::LocalPlayers,16))
            if((controller=reader.Ptr(local+O::LocalPlayerController)))break;
        for(auto off:{O::ControllerPawnCurrent,O::ControllerPawn,O::ControllerPawnAlt})
            if(controller&&(pawn=reader.Ptr(controller+off)))break;
        if(pawn!=lastPawn){Log("pawn 0x%llX",ull(pawn));lastPawn=pawn;}
        const auto inventory=pawn?reader.Ptr(pawn+O::PlayerInventory):0;
        const auto item=inventory?reader.Ptr(inventory+O::InventoryHeldItem):0;
        std::uint32_t id=0;
        const auto tag=item&&reader.Read(item+O::HeldItemId,id)&&id?reader.Name(id):std::string("(none)");
        if(tag!=lastTag&&!tag.empty()){Log("held item: %s",tag.c_str());lastTag=tag;}
        const auto ability=finder.Find(pawn,now,[&](std::uint64_t a,void* d,std::size_t n){return memory.Read(a,d,n);},
            [&](std::uint64_t c){std::uint32_t nameId=0;return reader.Read(c+0x18,nameId)?reader.Name(nameId):std::string{};});
        if(finder.status!=lastStatus){Log("search: %s",finder.status.c_str());lastStatus=finder.status;}
        std::uint64_t handle=0;double fuse=0;
        const bool ok=ability&&reader.Read(ability+O::ThrowAbilityCookTimer,handle)&&reader.Read(ability+O::ThrowAbilityFuse,fuse);
        const float left=cook.Update(ok,handle,fuse,now);
        if(ability&&now-lastLine>=0.5){
            Log("ability 0x%llX: cook timer %016llX, fuse %.2f, fuse left if released now %.2f s",ull(ability),ull(handle),fuse,left);
            lastLine=now;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
    }
    return 0;
}
// --watch-spectate: spectator-field discovery. Diffs GameState and the local
// PlayerState slabs at 2 Hz and logs every u32 change; the operator presses
// F8 when the partner starts spectating and F9 when they stop. Fields whose
// changes cluster around the marks are spectator-list/count candidates.
// Protocol needs several spectate/stop transitions (e.g. across rounds).
static int WatchSpectateMode(int argc,char** argv){
    int seconds=300;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--seconds="))seconds=std::atoi(std::string(arg.substr(10)).c_str());
    }
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    VmmGuard guard;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    namespace O=Wardogs::Offsets;
    const auto world=reader.Ptr(base+O::GWorld);
    const auto gameState=world?reader.Ptr(world+O::WorldGameState):0;
    const auto localState=LocalPlayerState(reader,world);
    if(!gameState||!localState){Log("ERROR: GameState/local PlayerState unresolved (enter a match).");return 1;}
    Log("GameState 0x%llX | local PlayerState 0x%llX",static_cast<unsigned long long>(gameState),static_cast<unsigned long long>(localState));
    Log("PROTOCOL: partner dies and spectates you -> press F8. They stop/rejoin -> F9. Repeat across rounds. Watching %d s.",seconds);
    constexpr std::size_t span=0x800,slotCount=span/4;
    struct Slab {std::array<std::uint32_t,slotCount> values{};bool primed=false;};
    Slab gs,ps;
    bool f8Held=false,f9Held=false;int markState=0;
    const auto deadline=Clock::now()+std::chrono::seconds(seconds);
    std::unordered_map<std::uint64_t,int> nearMark; // (object<<32)|offset -> changes within 3 s of a mark
    double lastMark=-100;
    while(running&&Clock::now()<deadline){
        memory.Clear(); // fresh pages every pass: without this every slab read returned the first sample forever (fixed 2026-11-20)
        const bool f8=(GetAsyncKeyState(VK_F8)&0x8000)!=0,f9=(GetAsyncKeyState(VK_F9)&0x8000)!=0;
        if(f8&&!f8Held){markState=1;lastMark=Seconds();Log("MARK: spectating (t=%.1f)",lastMark);}
        if(f9&&!f9Held){markState=0;lastMark=Seconds();Log("MARK: not spectating (t=%.1f)",lastMark);}
        f8Held=f8;f9Held=f9;
        const double now=Seconds();
        auto sample=[&](std::uint64_t obj,int tag,Slab& s){
            std::array<std::uint32_t,slotCount> cur{};
            if(!reader.ReadRaw(obj,cur.data(),span))return;
            if(!s.primed){s.values=cur;s.primed=true;return;}
            for(std::size_t slot=0;slot<slotCount;++slot){
                const auto a=s.values[slot],b=cur[slot];
                if(a==b)continue;
                // Skip floats-noise: report only small-int deltas and pointer-ish changes
                const bool smallDelta=(a<4096&&b<4096);
                if(smallDelta){
                    Log("%s+0x%03zX: %u -> %u (t=%.1f, %s)",tag?"GS":"PS",slot*4,a,b,now,markState?"SPECTATING":"unmarked");
                    if(std::abs(now-lastMark)<=3)++nearMark[(std::uint64_t(tag)<<32)|(slot*4)];
                }
            }
            s.values=cur;
        };
        if(gameState)sample(gameState,1,gs);
        if(localState)sample(localState,0,ps);
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    Log("== offsets that changed within 3 s of a spectate mark (count) ==");
    std::vector<std::pair<std::uint64_t,int>> ranked(nearMark.begin(),nearMark.end());
    std::sort(ranked.begin(),ranked.end(),[](const auto& a,const auto& b){return a.second>b.second;});
    for(const auto& [key,n]:ranked)Log("%s+0x%03llX: %d",(key>>32)?"GS":"PS",key&0xFFFFFFFF,n);
    if(ranked.empty())Log("no offset correlated with marks; extend the session or verify the partner was actually spectating you.");
    return 0;
}
// Skeletal mesh on an actor, found without names: a component pointer in the
// actor whose SkinnedAsset holds a bone table and reference pose of the same
// length with valid parents (the shape Reader::Map trusts for player meshes).
// Bone names are read once here, for the survey log.
struct MeshProbe {std::uint64_t mesh{},asset{};std::size_t meshOffset{};int bones{};std::vector<std::string> boneNames;std::vector<int> parents;std::vector<Wardogs::Vector> reference;Wardogs::Vector lo{},hi{};};
// Bone table of one skeletal asset: names, parents and reference pose in
// component space. Vehicles of one class carry different assets (2026-12-11:
// 92, 91 and 36 bones on WDWheeledVehiclePawn), so this runs per asset.
static std::optional<MeshProbe> ReadSkeleton(Wardogs::Reader& reader,std::uint64_t comp,std::uint64_t asset){
    namespace O=Wardogs::Offsets;
    Wardogs::Array info{},refPose{};
    // One bone is allowed (2026-12-12: helicopter rocket pods were "unreadable").
    if(!reader.Read(asset+O::RawRefBoneInfo,info)||!Wardogs::Pointer(info.data)||info.count<1||info.count>1024||info.capacity<info.count){
        Log("skeleton-unreadable: asset 0x%llX bone info data 0x%llX count %d capacity %d",static_cast<unsigned long long>(asset),static_cast<unsigned long long>(info.data),info.count,info.capacity);return std::nullopt;}
    if(!reader.Read(asset+O::RawRefBoneInfo+0x10,refPose)||!Wardogs::Pointer(refPose.data)||refPose.count!=info.count)return std::nullopt;
    struct Info {std::uint32_t name,number;std::int32_t parent;};
    std::vector<Info> infos(info.count);std::vector<Wardogs::Transform> local(info.count);
    if(!reader.ReadRaw(info.data,infos.data(),infos.size()*sizeof(Info))||
       !reader.ReadRaw(refPose.data,local.data(),local.size()*sizeof(Wardogs::Transform)))return std::nullopt;
    MeshProbe m{comp,asset,0,info.count};
    m.parents.resize(info.count);m.reference.resize(info.count);
    for(int i=0;i<info.count;++i){
        if(infos[i].parent>=i||infos[i].parent<-1||!Wardogs::BoneUsable(local[i]))return std::nullopt; // zero scale allowed: hidden parts
        m.parents[i]=infos[i].parent;
        Wardogs::Vector p=local[i].translation;
        for(int parent=infos[i].parent;parent>=0;parent=infos[parent].parent)p=local[parent].Apply(p);
        m.reference[i]=p;
    }
    m.lo={1e9,1e9,1e9};m.hi={-1e9,-1e9,-1e9};
    for(const auto& p:m.reference){
        m.lo.x=std::min(m.lo.x,p.x);m.lo.y=std::min(m.lo.y,p.y);m.lo.z=std::min(m.lo.z,p.z);
        m.hi.x=std::max(m.hi.x,p.x);m.hi.y=std::max(m.hi.y,p.y);m.hi.z=std::max(m.hi.z,p.z);
    }
    for(const auto& i:infos)m.boneNames.push_back(reader.Name(i.name));
    return m;
}
static std::uint64_t SkinnedAssetOf(Wardogs::Reader& reader,std::uint64_t comp){
    auto asset=reader.Ptr(comp+Wardogs::Offsets::SkinnedAsset);
    if(!asset)asset=reader.Ptr(comp+0x5A8);
    return Wardogs::Pointer(asset)?asset:0;
}
static std::optional<MeshProbe> ProbeSkeletalMesh(Wardogs::Reader& reader,Dma::FrameMemory& memory,std::uint64_t actor){
    namespace O=Wardogs::Offsets;
    std::array<std::uint64_t,0x1000/8> slab{};
    if(!reader.ReadRaw(actor,slab.data(),sizeof(slab)))return std::nullopt;
    // One scatter for every candidate's asset pointer, not a read each.
    std::vector<Wardogs::Reader::Range> ranges;
    for(std::size_t o=0x200/8;o<slab.size();++o){const auto c=slab[o];
        if(c>=0x10000&&c<0x800000000000){ranges.push_back({c+O::SkinnedAsset,8});ranges.push_back({c+0x5A8,8});}}
    memory.Prefetch(ranges);
    // Then one scatter for the bone-table headers of every asset found.
    std::vector<std::pair<std::size_t,std::uint64_t>> found; // slot, asset
    std::unordered_set<std::uint64_t> tried;
    ranges.clear();
    for(std::size_t o=0x200/8;o<slab.size();++o){ // components live past the UObject header region
        const auto comp=slab[o];
        if(comp<0x10000||comp>=0x800000000000||!tried.insert(comp).second)continue;
        auto asset=reader.Ptr(comp+O::SkinnedAsset);
        if(!asset)asset=reader.Ptr(comp+0x5A8);
        if(!Wardogs::Pointer(asset))continue;
        found.push_back({o,asset});ranges.push_back({asset+O::RawRefBoneInfo,0x20});
    }
    memory.Prefetch(ranges);
    for(const auto& [o,asset]:found)
        if(auto m=ReadSkeleton(reader,slab[o],asset)){m->meshOffset=o*8;return m;}
    return std::nullopt;
}
// --dump-vehicles: vehicle ESP survey (design 2026-12-11), built to run in
// the firing range where every vehicle can be bought. Works with only the
// local pawn in the actor list. Names every type; a type with a skeletal
// mesh or a vehicle-looking name is a candidate, logged once with its bone
// table (vehicle-class / vehicle-bone). Re-reads the actor list every 2 s so
// bought vehicles show up (vehicle-new / vehicle-gone). Candidates with a mesh
// within the radius are read at 5 Hz: the bone buffer the game currently
// reads (mesh+0x688 picks 0x620/0x630), compared against the first read, so
// wheels and turrets that move show in vehicle-pose. F6 on the game PC (or
// F8 here) marks each get-in and get-out; a second later the foot pawn, its
// root, the controller and the nearest vehicle are captured, and at the end
// fields that point at the other side only while seated, or flip with the
// seat, are listed (vehicle-seat-field).
static int DumpVehiclesMode(int argc,char** argv){
    int seconds=600;double radius=150;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--seconds="))seconds=std::atoi(std::string(arg.substr(10)).c_str());
        else if(arg.starts_with("--radius="))radius=std::atof(std::string(arg.substr(9)).c_str());
    }
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    VmmGuard guard;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    namespace O=Wardogs::Offsets;
    memory.Clear();
    auto frame=reader.Capture(ToolPolicy(false),false,false);
    for(int tries=0;!frame.valid&&tries<30&&running;++tries){
        if(tries%5==0)Log("waiting for the player read: %s",frame.status.c_str());
        std::this_thread::sleep_for(std::chrono::seconds(1));memory.Clear();frame=reader.Capture(ToolPolicy(false),false,false);}
    if(!frame.valid){Log("ERROR: %s (enter a match or the firing range).",frame.status.c_str());return 1;}
    std::vector<std::uint64_t> pawnList;
    for(const auto& p:frame.players)if(p.pawn)pawnList.push_back(p.pawn);
    if(frame.local.pawn&&std::find(pawnList.begin(),pawnList.end(),frame.local.pawn)==pawnList.end())pawnList.push_back(frame.local.pawn);
    const std::unordered_set<std::uint64_t> pawnSet(pawnList.begin(),pawnList.end());
    // Firing range: only the local pawn exists, so accept the array holding
    // every pawn we know of, up to the usual 3 (as --watch-projectiles does).
    const int needHits=std::min<int>(3,int(pawnList.size()));
    const auto world=reader.Ptr(base+O::GWorld);
    const auto path=FindActorArray(reader,world,pawnList);
    if(needHits<1||path.pawnHits<needHits){Log("ERROR: actor array not found (%d of %d pawns matched).",path.pawnHits,needHits);return 1;}
    const auto level=reader.Ptr(world+path.levelOffset);
    // The pawn we walk around in. Getting into a vehicle may hand the
    // controller a different pawn; the seat captures stay on this one.
    const auto footPawn=frame.local.pawn,controller=frame.controller,footState=frame.local.state;
    Log("actor array: World+0x%02zX/level+0x%02zX, %d actors. Foot pawn 0x%llX, controller 0x%llX. Watching %d s, radius %.0f m.",
        path.levelOffset,path.arrayOffset,path.count,static_cast<unsigned long long>(footPawn),static_cast<unsigned long long>(controller),seconds,radius);
    Log("PROTOCOL: buy each vehicle; get in and out of each seat twice (driver, passenger, gunner); drive ~10 s and turn any turret; stay within the radius of each vehicle for 10 s (team search). Getting in and out is detected on its own; F6 on the game PC adds a capture and a mark in the log.");
    auto readList=[&](std::vector<std::uint64_t>& out){
        out.clear();Wardogs::Array arr{};
        if(!level||!reader.Read(level+path.arrayOffset,arr)||!Wardogs::Pointer(arr.data)||arr.count<=0||arr.count>=200000)return false;
        out.resize(arr.count);
        if(!reader.ReadRaw(arr.data,out.data(),out.size()*8)){out.clear();return false;}
        std::erase(out,0ull);return true;
    };
    auto rootPosition=[&](std::uint64_t root,Wardogs::Vector& out){
        Wardogs::Transform t{};
        for(const int off:{0x1D0,0x1E0,0x210})if(root&&reader.Read(root+off,t)&&t.Valid()){out=t.translation;return true;}
        return false;
    };
    auto footPosition=[&](Wardogs::Vector& out){return rootPosition(reader.Ptr(footPawn+O::ActorRootComponent),out);};
    // Where the player is: the pawn the controller drives now (the vehicle
    // while seated, if the game hands it over), else the foot pawn, which the
    // game may hide or leave behind while seated.
    auto playerPosition=[&](Wardogs::Vector& out){const auto p=reader.Ptr(controller+O::ControllerPawnCurrent);
        return (p&&rootPosition(reader.Ptr(p+O::ActorRootComponent),out))||footPosition(out);};
    TypeNames names(reader,memory,base);
    // Up to 3 actors of a type are probed for a mesh; vehicles of one type
    // share a layout, so later actors reuse the probe's mesh offset.
    struct TypeInfo {int attempts{},count{};std::optional<MeshProbe> mesh;bool candidate{},logged{},late{};};
    std::unordered_map<std::uint64_t,TypeInfo> types;
    struct Vehicle {std::uint64_t type{},root{},mesh{},asset{};std::vector<Wardogs::Transform> baseline,latest;std::vector<Wardogs::BoneMotion> motion;
        int reads{},good{},unusable{};std::string why;double topSpeed{},maxGap{},lastT{-1};Wardogs::Vector lastPos{};};
    std::unordered_map<std::uint64_t,Vehicle> vehicles;
    std::unordered_map<std::uint64_t,MeshProbe> skeletons; // per skeletal asset
    std::unordered_set<std::uint64_t> badAssets;
    std::unordered_map<std::uint64_t,std::uint64_t> actorType; // every actor seen -> its type
    auto logClass=[&](std::uint64_t type){
        auto& ti=types[type];
        if(ti.logged||!ti.candidate)return;
        ti.logged=true;
        const auto& name=names.Get(type);
        if(!ti.mesh){Log("vehicle-class: type 0x%llX '%s' x%d | no skeletal mesh",static_cast<unsigned long long>(type),name.c_str(),ti.count);return;}
        const auto& m=*ti.mesh;
        Log("vehicle-class: type 0x%llX '%s' x%d | mesh actor+0x%03zX bones %d | bounds x[%.0f..%.0f] y[%.0f..%.0f] z[%.0f..%.0f] cm",
            static_cast<unsigned long long>(type),name.c_str(),ti.count,m.meshOffset,m.bones,m.lo.x,m.hi.x,m.lo.y,m.hi.y,m.lo.z,m.hi.z);
    };
    // The vehicle's own model: its mesh's skeletal asset, read once per asset
    // and logged with the asset's name (which tells vehicles of one class apart).
    auto skeletonOf=[&](std::uint64_t actor,Vehicle& v)->const MeshProbe*{
        if(!v.mesh)return nullptr;
        const auto asset=SkinnedAssetOf(reader,v.mesh);
        if(!asset)return nullptr;
        if(asset!=v.asset){v.asset=asset;v.baseline.clear();v.motion.clear();} // a new model (or a wreck swap): new baseline
        if(auto it=skeletons.find(asset);it!=skeletons.end())return &it->second;
        if(badAssets.count(asset))return nullptr;
        auto m=ReadSkeleton(reader,v.mesh,asset);
        if(!m){badAssets.insert(asset);Log("vehicle-model: asset 0x%llX '%s' on actor 0x%llX: bone table unreadable",static_cast<unsigned long long>(asset),names.Get(asset).c_str(),static_cast<unsigned long long>(actor));return nullptr;}
        const auto& name=names.Get(asset);
        Log("vehicle-model: asset 0x%llX '%s' on actor 0x%llX '%s' | bones %d | bounds x[%.0f..%.0f] y[%.0f..%.0f] z[%.0f..%.0f] cm",static_cast<unsigned long long>(asset),name.c_str(),
            static_cast<unsigned long long>(actor),names.Get(v.type).c_str(),m->bones,m->lo.x,m->hi.x,m->lo.y,m->hi.y,m->lo.z,m->hi.z);
        for(int i=0;i<m->bones;++i)
            Log("vehicle-bone: '%s' %d '%s' parent %d ref (%.0f,%.0f,%.0f)",name.c_str(),i,m->boneNames[i].c_str(),m->parents[i],m->reference[i].x,m->reference[i].y,m->reference[i].z);
        return &skeletons.emplace(asset,std::move(*m)).first->second;
    };
    auto addVehicle=[&](std::uint64_t actor,std::uint64_t type,bool announce){
        if(vehicles.count(actor))return;
        auto& ti=types[type];
        Vehicle v{type,reader.Ptr(actor+O::ActorRootComponent)};
        if(ti.mesh)v.mesh=reader.Ptr(actor+ti.mesh->meshOffset);
        skeletonOf(actor,vehicles[actor]=v);
        Wardogs::Vector at{},me{};
        const bool haveAt=rootPosition(v.root,at),haveMe=playerPosition(me);
        if(announce||(haveAt&&haveMe&&(at-me).Length()/100<=radius))
            Log("vehicle-new: actor 0x%llX '%s'%s at %s",static_cast<unsigned long long>(actor),names.Get(type).c_str(),ti.mesh?"":" (no mesh)",
                haveAt&&haveMe?(std::to_string(long((at-me).Length()/100))+" m").c_str():"unknown distance");
    };
    auto classify=[&](std::uint64_t actor,std::uint64_t type,bool announce){
        if(!type)return; // unread: try again next pass
        actorType[actor]=type;
        if(pawnSet.count(actor))return;
        auto& ti=types[type];++ti.count;
        if(announce&&ti.count==1)ti.late=true; // first seen after the start: a bought vehicle, its probe is retried
        if(!ti.mesh&&ti.attempts<3){++ti.attempts;ti.mesh=ProbeSkeletalMesh(reader,memory,actor);}
        ti.candidate=ti.mesh||Wardogs::LooksLikeVehicle(names.Get(type));
        if(!ti.candidate)return;
        logClass(type);
        addVehicle(actor,type,announce);
    };
    auto logPose=[&](std::uint64_t actor,const Vehicle& v){
        const auto& name=names.Get(v.type);
        if(!v.reads)return;
        if(!v.good){Log("vehicle-pose: '%s' actor 0x%llX reads %d ok 0 | bone buffer unreadable (%s)",name.c_str(),static_cast<unsigned long long>(actor),v.reads,v.why.c_str());return;}
        std::vector<int> order;
        for(int i=0;i<int(v.motion.size());++i)if(v.motion[i].moveCm>2||v.motion[i].turnDeg>5)order.push_back(i);
        std::sort(order.begin(),order.end(),[&](int a,int b){return v.motion[a].moveCm+v.motion[a].turnDeg>v.motion[b].moveCm+v.motion[b].turnDeg;});
        std::string moving;
        static const std::vector<std::string> none;
        const auto sk=skeletons.find(v.asset);
        const auto& bones=sk!=skeletons.end()?sk->second.boneNames:none;
        for(std::size_t k=0;k<order.size()&&k<16;++k){char b[160];const int i=order[k];
            std::snprintf(b,sizeof(b),"%s'%s' move %.0fcm turn %.0f deg",k?", ":"",i<int(bones.size())?bones[i].c_str():"?",v.motion[i].moveCm,v.motion[i].turnDeg);moving+=b;}
        Log("vehicle-pose: '%s' model '%s' actor 0x%llX reads %d ok %d | top speed %.1f m/s | mesh-root gap %.0f cm | unusable bones %d | %s%s",name.c_str(),v.asset?names.Get(v.asset).c_str():"?",static_cast<unsigned long long>(actor),
            v.reads,v.good,v.topSpeed,v.maxGap,v.unusable,order.empty()?"no bone moved":"moving bones: ",moving.c_str());
        // Which way the mesh faces (its +X, +Y, +Z in the world), and its
        // first bone's +X in the mesh: guns without a muzzle (rocket pods)
        // need a direction, compared here with the hull they sit on.
        Wardogs::Transform w{};
        for(const int off:{0x210,0x1D0,0x1E0})if(reader.Read(v.mesh+off,w)&&w.Valid())break;
        if(w.Valid()){
            const auto o=w.Apply({0,0,0}),x=w.Apply({100,0,0})-o,y=w.Apply({0,100,0})-o,z=w.Apply({0,0,100})-o;
            Log("vehicle-axes: '%s' model '%s' actor 0x%llX | mesh +X (%.2f,%.2f,%.2f) +Y (%.2f,%.2f,%.2f) +Z (%.2f,%.2f,%.2f)",name.c_str(),v.asset?names.Get(v.asset).c_str():"?",
                static_cast<unsigned long long>(actor),x.x/100,x.y/100,x.z/100,y.x/100,y.y/100,y.z/100,z.x/100,z.y/100,z.z/100);
        }
        // Gun joints that turned (survey 2026-12-13): each one's axes in the
        // mesh at the last read, and the direction to its parent, so the
        // barrel's own axis can be told apart from a line between two joints
        // that sit off the barrel's center (the C-RAM's pointed ~8 deg low).
        if(sk!=skeletons.end()&&v.latest.size()==sk->second.parents.size())
            for(int i=0;i<int(v.latest.size());++i){
                // Joints that turned, and the gun joints whatever they did (a gun
                // held at one aim for the whole run, mortar calibration 2026-12-13).
                const bool gunJoint=i<int(bones.size())&&(Wardogs::ContainsNoCase(bones[i],"pitch")||Wardogs::ContainsNoCase(bones[i],"barrel")
                    ||Wardogs::ContainsNoCase(bones[i],"bipod")||Wardogs::ContainsNoCase(bones[i],"mortar_")||Wardogs::ContainsNoCase(bones[i],"launcher"));
                if(!gunJoint&&!(i<int(v.motion.size())&&v.motion[i].turnDeg>5))continue;
                const auto& b=v.latest[i];
                const auto x=b.Apply({100,0,0})-b.translation,y=b.Apply({0,100,0})-b.translation,z=b.Apply({0,0,100})-b.translation;
                const int parent=sk->second.parents[i];
                Wardogs::Vector toParent{};
                if(parent>=0&&parent<int(v.latest.size())){const auto d=b.translation-v.latest[parent].translation;const double n=d.Length();if(n>0.5)toParent=d*(1/n);}
                Log("vehicle-gun-axes: '%s' '%s' at (%.0f,%.0f,%.0f) +X (%.2f,%.2f,%.2f) +Y (%.2f,%.2f,%.2f) +Z (%.2f,%.2f,%.2f) | from parent '%s' (%.2f,%.2f,%.2f)",
                    v.asset?names.Get(v.asset).c_str():"?",i<int(bones.size())?bones[i].c_str():"?",b.translation.x,b.translation.y,b.translation.z,
                    x.x/100,x.y/100,x.z/100,y.x/100,y.y/100,y.z/100,z.x/100,z.y/100,z.z/100,
                    parent>=0&&parent<int(bones.size())?bones[parent].c_str():"-",toParent.x,toParent.y,toParent.z);
            }
        if(v.baseline.size()==1||(sk!=skeletons.end()&&sk->second.bones<=3))
            for(std::size_t i=0;i<v.baseline.size();++i){const auto& b=v.baseline[i];const auto f=b.Apply({100,0,0})-b.translation;
                Log("vehicle-axes:   bone %zu '%s' at (%.0f,%.0f,%.0f) +X (%.2f,%.2f,%.2f)",i,i<bones.size()?bones[i].c_str():"?",b.translation.x,b.translation.y,b.translation.z,f.x/100,f.y/100,f.z/100);}
    };
    // Team search (2026-12-12): the local team as the overlay reads it (the
    // faction object FactionComponent+0x80, or state+0x5F0, and its tag id),
    // then each vehicle's own bytes and the objects they point at. In the
    // firing range every bought vehicle is on the local team.
    std::uint64_t teamFaction=0;std::uint32_t teamTag=0;
    if(const auto component=reader.Ptr(footState+O::PlayerStateFactionComponent))teamFaction=reader.Ptr(component+O::FactionComponentFaction);
    if(!teamFaction)teamFaction=reader.Ptr(footState+O::PlayerStateFactionComponentAlt);
    if(teamFaction)reader.Read(teamFaction+O::FactionTag,teamTag);
    Log("vehicle-team: local faction object 0x%llX tag 0x%X (player read: object 0x%llX tag 0x%X)%s",static_cast<unsigned long long>(teamFaction),teamTag,
        static_cast<unsigned long long>(frame.local.factionData),frame.local.factionId,teamFaction||teamTag?"":" - TEAM UNREAD, the team search is off");
    if(teamFaction)Log("vehicle-team: local faction object type '%s'",names.Get(reader.Ptr(teamFaction+O::UObjectClass)).c_str());
    struct TeamScan {std::vector<Wardogs::TeamHit> hits;std::map<std::size_t,std::string> pointsAt;std::vector<std::string> deep;double at{-1};};
    std::unordered_map<std::uint64_t,TeamScan> teamScans; // latest scan per vehicle (kept after it is gone)
    std::unordered_map<std::uint64_t,std::uint64_t> teamScanType;
    auto describeHit=[](const Wardogs::TeamHit& h,const std::string& object){
        char b[200];
        if(h.hop<0)std::snprintf(b,sizeof(b),"+0x%03zX holds the %s",h.offset,h.tag?"tag id":"faction object");
        else std::snprintf(b,sizeof(b),"+0x%03zX -> '%s' +0x%03X holds the %s",h.offset,object.c_str(),h.hop,h.tag?"tag id":"faction object");
        return std::string(b);};
    // Wider search (second pass 2026-12-12, the first found nothing within
    // 0x800 bytes and one hop): 0x2000 bytes of the actor, the objects its
    // fields point at, the elements of its arrays and sets (components), and
    // two hops the way the player's team is kept (object +0x80 -> faction
    // object with the tag at +0x110). Objects named like a faction or team
    // are logged whatever they hold.
    constexpr std::size_t ActorBytes=0x2000,ObjectBytes=0x400;
    auto teamSearch=[&](std::uint64_t actor,const Vehicle& v){
        if(!teamFaction&&!teamTag)return;
        std::vector<std::uint8_t> slab(ActorBytes);
        if(!reader.ReadRaw(actor,slab.data(),slab.size()))return;
        // The player's own objects (a driver owns the vehicle) would hit through
        // the player, not the vehicle: not followed.
        const std::unordered_set<std::uint64_t> skip{footPawn,controller,footState,teamFaction};
        auto ok=[&](std::uint64_t p){return Wardogs::Pointer(p)&&p!=actor&&!skip.count(p);};
        std::vector<std::uint64_t> targets;std::unordered_set<std::uint64_t> targetSet;
        for(std::size_t o=0;o+8<=slab.size();o+=8){std::uint64_t p;std::memcpy(&p,slab.data()+o,8);
            if(ok(p)&&targetSet.insert(p).second)targets.push_back(p);}
        // Arrays and sets in the actor: {data, count, capacity}; elements are 8
        // (TArray) or 16 bytes (TSet) apart, every pointer in them is taken.
        struct ArrayRef {std::size_t field;std::uint64_t data;int count;};
        std::vector<ArrayRef> arrays;
        for(std::size_t o=0;o+16<=slab.size();o+=8){
            std::uint64_t data;std::int32_t count,capacity;std::memcpy(&data,slab.data()+o,8);std::memcpy(&count,slab.data()+o+8,4);std::memcpy(&capacity,slab.data()+o+12,4);
            if(Wardogs::Pointer(data)&&count>=1&&count<=256&&capacity>=count&&capacity<=4096)arrays.push_back({o,data,count});
        }
        {std::vector<Wardogs::Reader::Range> ranges;for(const auto& a:arrays)ranges.push_back({a.data,std::size_t(a.count)*16});memory.Prefetch(ranges);}
        std::map<std::uint64_t,std::size_t> elementOf; // element -> the array field it came from (first seen)
        for(const auto& a:arrays){
            std::vector<std::uint8_t> bytes(std::size_t(a.count)*16);
            if(!reader.ReadRaw(a.data,bytes.data(),bytes.size())){bytes.resize(std::size_t(a.count)*8);if(!reader.ReadRaw(a.data,bytes.data(),bytes.size()))continue;}
            for(std::size_t k=0;k+8<=bytes.size();k+=8){std::uint64_t p;std::memcpy(&p,bytes.data()+k,8);
                if(ok(p)&&!targetSet.count(p)&&elementOf.emplace(p,a.field).second)targets.push_back(p);}
        }
        {std::vector<Wardogs::Reader::Range> ranges;for(const auto p:targets)ranges.push_back({p,ObjectBytes});memory.Prefetch(ranges);}
        std::unordered_map<std::uint64_t,std::vector<std::uint8_t>> objects;
        for(const auto p:targets){std::vector<std::uint8_t> bytes(ObjectBytes);if(reader.ReadRaw(p,bytes.data(),bytes.size()))objects.emplace(p,std::move(bytes));}
        TeamScan scan;scan.at=Seconds();
        // Direct fields and one hop (array elements are reported separately).
        {std::unordered_map<std::uint64_t,std::vector<std::uint8_t>> direct;
         for(const auto& [p,b]:objects)if(!elementOf.count(p))direct.emplace(p,b);
         scan.hits=Wardogs::FindTeamFields(slab,direct,teamFaction,teamTag);}
        for(const auto& h:scan.hits)if(h.hop>=0&&!scan.pointsAt.count(h.offset)){std::uint64_t p;std::memcpy(&p,slab.data()+h.offset,8);
            scan.pointsAt[h.offset]=names.Get(reader.Ptr(p+O::UObjectClass));}
        auto typeOf=[&](const std::vector<std::uint8_t>& b){std::uint64_t t;std::memcpy(&t,b.data()+O::UObjectClass,8);return Wardogs::Pointer(t)?names.Get(t):std::string("?");};
        auto via=[&](std::uint64_t p){char b[64];
            if(auto e=elementOf.find(p);e!=elementOf.end())std::snprintf(b,sizeof(b),"+0x%03zX[]",e->second);
            else{std::size_t o=0;for(;o+8<=slab.size();o+=8){std::uint64_t q;std::memcpy(&q,slab.data()+o,8);if(q==p)break;}std::snprintf(b,sizeof(b),"+0x%03zX",o);}
            return std::string(b);};
        // Array elements holding the team.
        for(const auto& [p,b]:objects){
            if(!elementOf.count(p))continue;
            for(std::size_t k=0;k+8<=b.size();k+=4){
                std::uint32_t w;std::memcpy(&w,b.data()+k,4);std::uint64_t q=0;if(k%8==0)std::memcpy(&q,b.data()+k,8);
                char line[200];
                if(teamTag&&w==teamTag){std::snprintf(line,sizeof(line),"%s -> '%s' +0x%03zX holds the tag id",via(p).c_str(),typeOf(b).c_str(),k);scan.deep.push_back(line);}
                if(teamFaction&&q==teamFaction){std::snprintf(line,sizeof(line),"%s -> '%s' +0x%03zX holds the faction object",via(p).c_str(),typeOf(b).c_str(),k);scan.deep.push_back(line);}
            }
        }
        // Two hops: every object's +0x80, and every pointer in an object named
        // like a faction or team, checked for the tag at +0x110.
        std::vector<std::pair<std::uint64_t,std::size_t>> second; // (object, offset inside it)
        for(const auto& [p,b]:objects){
            const auto type=typeOf(b);
            const bool named=Wardogs::ContainsNoCase(type,"faction")||Wardogs::ContainsNoCase(type,"team");
            if(named)scan.deep.push_back(via(p)+" -> '"+type+"' (named like a team)");
            for(std::size_t k=0;k+8<=b.size();k+=8){
                if(!named&&k!=O::FactionComponentFaction)continue;
                std::uint64_t q;std::memcpy(&q,b.data()+k,8);
                if(Wardogs::Pointer(q)&&q!=teamFaction)second.push_back({p,k});
            }
        }
        if(teamTag){
            std::vector<Wardogs::Reader::Range> ranges;
            for(const auto& [p,k]:second){std::uint64_t q;std::memcpy(&q,objects[p].data()+k,8);ranges.push_back({q+O::FactionTag,4});}
            memory.Prefetch(ranges);
            for(const auto& [p,k]:second){std::uint64_t q;std::memcpy(&q,objects[p].data()+k,8);std::uint32_t w=0;
                if(reader.Read(q+O::FactionTag,w)&&w==teamTag){char line[240];
                    std::snprintf(line,sizeof(line),"%s -> '%s' +0x%03zX -> '%s' +0x%03X holds the tag id",via(p).c_str(),typeOf(objects[p]).c_str(),k,
                        names.Get(reader.Ptr(q+O::UObjectClass)).c_str(),unsigned(O::FactionTag));scan.deep.push_back(line);}}
        }
        std::sort(scan.deep.begin(),scan.deep.end());scan.deep.erase(std::unique(scan.deep.begin(),scan.deep.end()),scan.deep.end());
        auto& last=teamScans[actor];teamScanType[actor]=v.type;
        const bool changed=last.at<0||last.hits!=scan.hits||last.deep!=scan.deep;
        last=std::move(scan);
        if(!changed)return;
        Log("vehicle-team: '%s' model '%s' actor 0x%llX | %zu hits, %zu deeper (%zu objects, %zu arrays followed)",names.Get(v.type).c_str(),v.asset?names.Get(v.asset).c_str():"?",
            static_cast<unsigned long long>(actor),last.hits.size(),last.deep.size(),objects.size(),arrays.size());
        int shown=0;
        for(const auto& h:last.hits){if(++shown>24){Log("vehicle-team:   ... %zu more",last.hits.size()-24);break;}
            Log("vehicle-team:   %s",describeHit(h,h.hop>=0?last.pointsAt[h.offset]:std::string{}).c_str());}
        shown=0;
        for(const auto& d:last.deep){if(++shown>24){Log("vehicle-team:   ... %zu more deeper",last.deep.size()-24);break;}
            Log("vehicle-team:   %s",d.c_str());}
    };
    // Every actor's type in one scatter (a read each would stall the loop
    // for seconds and drop F6 taps).
    auto prefetchTypes=[&](const std::vector<std::uint64_t>& list){
        std::vector<Wardogs::Reader::Range> ranges;ranges.reserve(list.size());
        for(const auto a:list)ranges.push_back({a+O::UObjectClass,8});
        memory.Prefetch(ranges);
    };
    std::vector<std::uint64_t> actors;
    if(!readList(actors)){Log("ERROR: actor list unreadable.");return 1;}
    prefetchTypes(actors);
    {double lastProgress=Seconds();const double began=lastProgress;std::size_t done=0;
     for(const auto a:actors){if(!running)break;classify(a,reader.Ptr(a+O::UObjectClass),false);++done;
        if(Seconds()-lastProgress>=2){lastProgress=Seconds();Log("  classified %zu/%zu actors, %zu types (%.0f s)",done,actors.size(),types.size(),lastProgress-began);}}}
    int candidateTypes=0;for(const auto& [t,ti]:types)candidateTypes+=ti.candidate;
    Log("survey start: %zu actors, %zu types (%zu unnamed), %d vehicle candidate types, %zu candidate actors.",
        actors.size(),types.size(),names.Unnamed().size(),candidateTypes,vehicles.size());
    // Seat marks.
    TargetKeys keys;KeyEdge f6Edge,f8Edge;
    const bool targetMarks=keys.Init(Dma::pid);
    if(!targetMarks)Log("target-PC F6 marks unavailable; use F8 on this PC.");
    struct Capture {bool seated{};std::uint64_t vehicle{},vehicleRoot{},vehicleMesh{};std::vector<std::uint8_t> pawn,root,ctrl,veh;};
    std::vector<Capture> captures;
    // Seated = the foot pawn's root is attached to something (live 2026-12-11:
    // root+0xF0 holds the vehicle's root only while seated, driver and
    // passenger). Labels come from that, not from marks, so a seat switch
    // can't flip them; every attach change triggers a capture 2 s later.
    const auto footRoot=reader.Ptr(footPawn+O::ActorRootComponent);
    std::uint64_t attached=reader.Ptr(footRoot+O::SceneAttachParent);
    bool seated=attached!=0;double captureAt=-1;
    std::uint64_t attachPending=attached;int attachCount=0;
    auto describeAttach=[&](std::uint64_t parent){
        // parent component -> its owner actor -> that actor's own attach parent's owner (a gun on a vehicle)
        std::string out;char b[200];
        for(int depth=0;parent&&depth<3;++depth){
            const auto owner=reader.Ptr(parent+O::ComponentOwner);
            std::snprintf(b,sizeof(b),"%s0x%llX (owner 0x%llX '%s')",depth?" on ":"",static_cast<unsigned long long>(parent),
                static_cast<unsigned long long>(owner),owner?names.Get(reader.Ptr(owner+O::UObjectClass)).c_str():"none");out+=b;
            parent=owner?reader.Ptr(reader.Ptr(owner+O::ActorRootComponent)+O::SceneAttachParent):0;
        }
        return out;
    };
    Log("vehicle-attach: start %s",attached?("attached to "+describeAttach(attached)).c_str():"on foot");
    std::uint64_t possessed=reader.Ptr(controller+O::ControllerPawnCurrent),possessedAlt=reader.Ptr(controller+O::ControllerPawn);
    const double start=Seconds();
    double lastList=start,lastPose=0,lastReport=start;
    // Capture 2 s after a mark, past the get-in/get-out animation.
    auto pollMarks=[&]{
        const double now=Seconds();
        const bool dev=f8Edge.Pressed((GetAsyncKeyState(VK_F8)&0x8000)!=0);
        const int f6=targetMarks?keys.Held(VK_F6):-1;
        const bool target=f6>=0&&f6Edge.Pressed(f6==1);
        if(dev||target){captureAt=now+2;
            Log("vehicle-mark: %s, t=%.1f (extra capture; seat state comes from the attach pointer)",dev?"F8 dev PC":"F6 game PC",now-start);}
    };
    while(running&&Seconds()-start<seconds){
        pollMarks();
        const double now=Seconds();
        if(captureAt>0&&now>=captureAt){
            captureAt=-1;memory.Clear();
            Wardogs::Vector me{};
            const bool haveMe=playerPosition(me);
            const auto drives=reader.Ptr(controller+O::ControllerPawnCurrent);
            std::vector<Wardogs::SeatCandidate> candidates;
            for(auto& [a,v]:vehicles){
                Wardogs::Vector at{};const bool haveAt=rootPosition(v.root,at);
                const auto owner=reader.Ptr(a+O::ActorOwner);
                const auto& ti=types[v.type];
                const MeshProbe* model=skeletonOf(a,v);if(!model&&ti.mesh)model=&*ti.mesh;
                double extent=-1;
                if(model)extent=std::max({model->hi.x-model->lo.x,model->hi.y-model->lo.y,model->hi.z-model->lo.z});
                // Sized by a real model only: name-only matches include effects like
                // GC_Vehicle_Horn_C. Owned by the player excludes only small things
                // (held items): the game makes the driver a vehicle's owner (live 2026-12-11).
                const bool sized=model&&extent>=150;
                candidates.push_back({a,haveAt&&haveMe?(at-me).Length():1e18,!sized&&owner&&(owner==footPawn||owner==controller||owner==footState),sized});
            }
            // Attached: the actor that owns the parent component (the vehicle, or
            // its gun for a gunner). Otherwise the nearest vehicle-sized one.
            const auto parentOwner=attached?reader.Ptr(attached+O::ComponentOwner):0;
            const auto best=parentOwner&&vehicles.count(parentOwner)?parentOwner:Wardogs::ChooseSeatVehicle(drives,candidates);
            double bestDist=0;for(const auto& c:candidates)if(c.actor==best)bestDist=c.distanceCm;
            if(!best)Log("vehicle-seat-capture: no vehicle-sized candidate near the player (controller drives 0x%llX); capture skipped.",static_cast<unsigned long long>(drives));
            else{
                Capture c{seated,best,vehicles[best].root,vehicles[best].mesh};
                auto slab=[&](std::uint64_t at,std::size_t n,std::vector<std::uint8_t>& out){out.assign(n,0);if(!at||!reader.ReadRaw(at,out.data(),n))out.clear();};
                slab(footPawn,0x800,c.pawn);slab(reader.Ptr(footPawn+O::ActorRootComponent),0x400,c.root);
                slab(controller,0x800,c.ctrl);slab(best,0x800,c.veh);
                Log("vehicle-seat-capture: %s%s, vehicle 0x%llX '%s' at %.1f m%s owner 0x%llX | controller drives 0x%llX ('%s') | slabs pawn %s root %s controller %s vehicle %s",seated?"seated":"standing",best==parentOwner?" (attached)":"",
                    static_cast<unsigned long long>(best),names.Get(vehicles[best].type).c_str(),bestDist/100,best==drives?" (possessed)":"",static_cast<unsigned long long>(reader.Ptr(best+O::ActorOwner)),
                    static_cast<unsigned long long>(drives),drives?names.Get(reader.Ptr(drives+O::UObjectClass)).c_str():"none",
                    c.pawn.empty()?"unread":"ok",c.root.empty()?"unread":"ok",c.ctrl.empty()?"unread":"ok",c.veh.empty()?"unread":"ok");
                captures.push_back(std::move(c));
            }
        }
        if(now-lastPose>=0.2){
            lastPose=now;memory.Clear();
            for(const auto [field,last]:{std::pair{O::ControllerPawnCurrent,&possessed},std::pair{O::ControllerPawn,&possessedAlt}}){
                const auto p=reader.Ptr(controller+field);
                if(p!=*last){Log("vehicle-possess: controller+0x%llX pawn 0x%llX -> 0x%llX ('%s')",static_cast<unsigned long long>(field),
                    static_cast<unsigned long long>(*last),static_cast<unsigned long long>(p),p?names.Get(reader.Ptr(p+O::UObjectClass)).c_str():"none");*last=p;
                    if(p&&p!=footPawn&&pawnSet.count(p)==0&&!vehicles.count(p))
                        Log("WARNING: the controller now drives 0x%llX, neither the start pawn nor a known vehicle; seat captures still read the start pawn 0x%llX.",
                            static_cast<unsigned long long>(p),static_cast<unsigned long long>(footPawn));}
            }
            // Two reads in a row must agree: a missed page reads as 0 (detached).
            if(const auto read=reader.Ptr(footRoot+O::SceneAttachParent);read==attached)attachCount=0;
            else if(read!=attachPending){attachPending=read;attachCount=1;}
            else if(++attachCount>=2){
                attached=read;seated=attached!=0;captureAt=now+2;attachCount=0;
                Log("vehicle-attach: %s (t=%.1f)",attached?("attached to "+describeAttach(attached)).c_str():"detached: on foot",now-start);
            }
            Wardogs::Vector me{};const bool haveMe=playerPosition(me);
            for(auto& [a,v]:vehicles){
                if(!v.mesh&&types[v.type].mesh)v.mesh=reader.Ptr(a+types[v.type].mesh->meshOffset);
                if(!v.mesh)continue;
                Wardogs::Vector at{};
                if(!rootPosition(v.root,at))v.root=reader.Ptr(a+O::ActorRootComponent);
                if(!rootPosition(v.root,at)||(haveMe&&(at-me).Length()/100>radius))continue;
                if(v.lastT>0&&now-v.lastT<1)v.topSpeed=std::max(v.topSpeed,(at-v.lastPos).Length()/100/(now-v.lastT));
                v.lastPos=at;v.lastT=now;
                ++v.reads;
                Wardogs::Transform meshWorld{};bool meshOk=false;
                for(const int off:{0x1D0,0x1E0,0x210})if(reader.Read(v.mesh+off,meshWorld)&&meshWorld.Valid()&&(meshWorld.translation-at).Length()<2000){meshOk=true;break;}
                if(!meshOk){v.why="mesh world transform unread or far from the root";continue;}
                v.maxGap=std::max(v.maxGap,(meshWorld.translation-at).Length());
                std::int32_t index=-1;
                if(!reader.Read(v.mesh+O::CurrentReadComponentTransforms,index)||(index!=0&&index!=1)){v.why="read index not 0/1";continue;}
                Wardogs::Array arr{};
                if(!reader.Read(v.mesh+(index?O::ComponentTransformsBuffer1:O::ComponentTransformsBuffer0),arr)||!Wardogs::Pointer(arr.data)){v.why="bone buffer header unread";continue;}
                const auto* sk=skeletonOf(a,v);
                if(!sk){v.why="model bone table unreadable";continue;}
                const int want=sk->bones;
                if(arr.count!=want){v.why="bone buffer holds "+std::to_string(arr.count)+" of "+std::to_string(want);continue;}
                std::vector<Wardogs::Transform> pose(arr.count);
                if(!reader.ReadRaw(arr.data,pose.data(),pose.size()*sizeof(Wardogs::Transform))){v.why="bone buffer unread";continue;}
                const int unusable=int(std::count_if(pose.begin(),pose.end(),[](const auto& t){return !Wardogs::BoneUsable(t);}));
                v.unusable=std::max(v.unusable,unusable);
                if(unusable==int(pose.size())){v.why="no usable bone transform";continue;}
                ++v.good;
                if(v.baseline.empty())v.baseline=pose;
                v.latest=pose;
                Wardogs::AccumulateBoneMotion(v.baseline,pose,v.motion);
            }
        }
        if(now-lastList>=2){
            lastList=now;memory.Clear();
            for(const auto t:names.Unnamed())if(names.Retry(t)){
                Log("type-name-late: type 0x%llX '%s'",static_cast<unsigned long long>(t),names.Get(t).c_str());
                auto& ti=types[t];
                if(!ti.candidate&&Wardogs::LooksLikeVehicle(names.Get(t))){ti.candidate=true;logClass(t);
                    for(const auto& [a,at]:actorType)if(at==t)addVehicle(a,t,true);}
            }
            if(readList(actors)){
                prefetchTypes(actors);
                const std::unordered_set<std::uint64_t> current(actors.begin(),actors.end());
                for(auto it=vehicles.begin();it!=vehicles.end();){
                    // A type read of 0 is a missed page, not a new actor.
                    if(const auto t=reader.Ptr(it->first+O::UObjectClass);current.count(it->first)&&(!t||t==it->second.type)){++it;continue;}
                    Log("vehicle-gone: actor 0x%llX '%s'",static_cast<unsigned long long>(it->first),names.Get(it->second.type).c_str());
                    logPose(it->first,it->second);actorType.erase(it->first);it=vehicles.erase(it);
                }
                for(auto it=actorType.begin();it!=actorType.end();)it=current.count(it->first)?std::next(it):actorType.erase(it);
                std::size_t n=0;
                for(const auto a:actors){
                    if(++n%256==0)pollMarks();
                    const auto t=reader.Ptr(a+O::UObjectClass);
                    const auto known=actorType.find(a);
                    if(!t||(known!=actorType.end()&&t==known->second))continue;
                    if(known!=actorType.end()&&vehicles.count(a))continue; // type changed: dropped above, re-added next pass
                    classify(a,t,true); // new actor, or a reused address with a new type
                }
                // A bought vehicle is often the only actor of its type, so one
                // failed probe (cold page, asset still streaming) would lose it:
                // retry types first seen after the start, a few actors at most.
                int probes=0; // at most 4 per pass, so transient types can't stall it
                for(auto& [t,ti]:types){
                    if(ti.mesh||!ti.late||ti.attempts>=8||probes>=4)continue;
                    std::uint64_t actor=0;int present=0;
                    for(const auto& [a,at]:actorType)if(at==t){++present;actor=a;}
                    if(!actor||present>3)continue;
                    pollMarks();
                    ++ti.attempts;++probes;
                    if(!(ti.mesh=ProbeSkeletalMesh(reader,memory,actor)))continue;
                    Log("vehicle-probe-late: type 0x%llX '%s' mesh found on attempt %d",static_cast<unsigned long long>(t),names.Get(t).c_str(),ti.attempts);
                    ti.candidate=true;ti.logged=false;logClass(t);
                    for(auto& [a,v]:vehicles)if(v.type==t)v.mesh=reader.Ptr(a+ti.mesh->meshOffset);
                    for(const auto& [a,at]:actorType)if(at==t)addVehicle(a,t,true);
                }
            }
        }
        if(now-lastReport>=10){lastReport=now;
            Log("watch t=%.0f: %zu actors, %zu vehicles, %zu seat captures",now-start,actors.size(),vehicles.size(),captures.size());
            for(const auto& [a,v]:vehicles)logPose(a,v);
            // Team search on vehicles with a model within the radius (a bought
            // vehicle may take its team a moment after it appears).
            memory.Clear();Wardogs::Vector me{};const bool haveMe=playerPosition(me);
            for(const auto& [a,v]:vehicles){
                if(!v.mesh||!v.asset)continue;
                Wardogs::Vector at{};if(!rootPosition(v.root,at)||(haveMe&&(at-me).Length()/100>radius))continue;
                pollMarks();teamSearch(a,v);
            }}
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
    }
    Log("== vehicle survey end ==");
    for(const auto& [a,v]:vehicles)logPose(a,v);
    // Team fields: the same place on most vehicles, per class and overall.
    {std::map<std::string,std::vector<std::vector<Wardogs::TeamHit>>> byClass;std::vector<std::vector<Wardogs::TeamHit>> all;
     std::map<std::pair<std::size_t,int>,std::string> objectNames;
     for(const auto& [a,s]:teamScans){byClass[names.Get(teamScanType[a])].push_back(s.hits);all.push_back(s.hits);
        for(const auto& h:s.hits)if(h.hop>=0)if(auto it=s.pointsAt.find(h.offset);it!=s.pointsAt.end())objectNames.emplace(std::pair{h.offset,h.hop},it->second);}
     if(all.empty())Log("vehicle-team-field: no vehicle was searched (team unread, or no vehicle with a model within %.0f m).",radius);
     auto show=[&](const char* scope,const std::vector<std::vector<Wardogs::TeamHit>>& list){
        const auto counts=Wardogs::CountTeamFields(list);
        Log("vehicle-team-field: %s - %zu vehicles searched",scope,list.size());
        int shown=0;
        for(const auto& c:counts){if(++shown>12)break;
            const auto name=c.hit.hop>=0?objectNames[{c.hit.offset,c.hit.hop}]:std::string{};
            Log("vehicle-team-field:   %s on %d of %zu",describeHit(c.hit,name).c_str(),c.vehicles,list.size());}
        if(counts.empty())Log("vehicle-team-field:   none");};
     for(const auto& [cls,list]:byClass)show(cls.c_str(),list);
     if(byClass.size()>1)show("all classes",all);
     std::map<std::string,std::map<std::string,int>> deepByClass;std::map<std::string,int> classCount;
     for(const auto& [a,s]:teamScans){const auto& cls=names.Get(teamScanType[a]);++classCount[cls];for(const auto& d:s.deep)++deepByClass[cls][d];}
     for(const auto& [cls,lines]:deepByClass){
        std::vector<std::pair<int,std::string>> order;for(const auto& [d,n]:lines)order.push_back({n,d});
        std::sort(order.begin(),order.end(),[](const auto& a,const auto& b){return a.first>b.first;});
        int shown=0;
        for(const auto& [n,d]:order){if(++shown>12)break;Log("vehicle-team-field: %s deeper: %s on %d of %d",cls.c_str(),d.c_str(),n,classCount[cls]);}
     }}
    // Seat fields, per vehicle (each has its own addresses to point at).
    std::map<std::uint64_t,std::vector<const Capture*>> byVehicle;
    for(const auto& c:captures)byVehicle[c.vehicle].push_back(&c);
    if(byVehicle.empty())Log("vehicle-seat-field: no seat captures (press F6 on the game PC as you get in and out).");
    for(const auto& [vehicle,list]:byVehicle){
        const auto& first=*list.front();
        const auto& name=vehicles.count(vehicle)?names.Get(vehicles[vehicle].type):std::string("gone");
        struct Pair {const char* slab;std::vector<std::uint8_t> Capture::* member;const char* what;std::uint64_t target;};
        const Pair pairs[]={
            {"pawn",&Capture::pawn,"vehicle",vehicle},{"pawn",&Capture::pawn,"vehicle root",first.vehicleRoot},
            {"pawn root",&Capture::root,"vehicle root",first.vehicleRoot},{"pawn root",&Capture::root,"vehicle mesh",first.vehicleMesh},
            {"controller",&Capture::ctrl,"vehicle",vehicle},
            {"vehicle",&Capture::veh,"foot pawn",footPawn},{"vehicle",&Capture::veh,"controller",controller},{"vehicle",&Capture::veh,"player state",footState}};
        int in=0,out=0;for(const auto* c:list)(c->seated?in:out)++;
        Log("vehicle-seat: vehicle 0x%llX '%s' | %d seated and %d standing captures",static_cast<unsigned long long>(vehicle),name.c_str(),in,out);
        if(in<2||out<2){Log("vehicle-seat-field: not enough marks (need 2 in and 2 out).");continue;}
        std::set<std::string> flipsShown; // flips don't depend on the target: one list per slab
        for(const auto& p:pairs){
            const bool showFlips=flipsShown.insert(p.slab).second;
            std::vector<Wardogs::SeatSample> samples;
            for(const auto* c:list)if(!((*c).*p.member).empty())samples.push_back({c->seated,(*c).*p.member});
            auto fields=Wardogs::SeatFields(samples,p.target);
            if(!showFlips)std::erase_if(fields,[](const auto& f){return !f.pointsAtTarget;});
            int shown=0;
            for(const auto& f:fields){
                if(shown++>=12){Log("vehicle-seat-field: %s ... %zu more",p.slab,fields.size()-12);break;}
                if(f.pointsAtTarget)Log("vehicle-seat-field: %s +0x%03zX points at the %s (0x%llX) only while seated",p.slab,f.offset,p.what,static_cast<unsigned long long>(p.target));
                else Log("vehicle-seat-field: %s +0x%03zX flips 0x%llX -> 0x%llX (checked against the %s)",p.slab,f.offset,
                    static_cast<unsigned long long>(f.standingValue),static_cast<unsigned long long>(f.seatedValue),p.what);
            }
            if(fields.empty())Log("vehicle-seat-field: %s -> %s: none",p.slab,p.what);
        }
    }
    return 0;
}
// --find-anchors: re-derive GNames/GUObjectArray/GWorld/GEngine from the live
// process after a game update (read-only DMA). Optional --gnames=0x... skips
// the signature scan when the pool RVA is already known.
static int AnchorsMode(int argc,char** argv){
    std::uint64_t gnamesHint=0;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--gnames=")){
            const std::string value(arg.substr(9));
            char* end=nullptr;
            const auto parsed=std::strtoull(value.c_str(),&end,16);
            if(end&&*end=='\0')gnamesHint=parsed;
        }
    }
    Log("--find-anchors: scanning the live process (read-only; game must be running)");
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        // -norefresh: wake the process cache periodically or a game that
        // starts after this tool is never seen.
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX",Dma::pid,static_cast<unsigned long long>(base));
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    double lastProgress=Seconds();
    auto progress=[&](int percent){
        if(Seconds()-lastProgress>=3){Log("  ...scanning (%d%%)",percent);lastProgress=Seconds();}
    };
    auto log=[&](const std::string& line){Log("%s",line.c_str());};
    const auto result=Wardogs::Anchors::FindAnchors(reader,base,gnamesHint,log,progress);
    if(!result.gobjects){Log("FAIL: anchor discovery incomplete; see lines above.");return 1;}
    Log("=== Suggested anchors ===");
    if(result.gnames)Log("  GNames   = 0x%llX",static_cast<unsigned long long>(result.gnames));
    else Log("  GNames   = NOT FOUND (re-run with --gnames=0x<rva> if known)");
    Log("  GObjects = 0x%llX (MapDiagnostic::ObjectsRva; array layout #%d, item layout #%d)",
        static_cast<unsigned long long>(result.gobjects),result.gobjectsArrayLayout,result.gobjectsItemLayout);
    if(result.gworld.empty())Log("  GWorld   = not found (enter a match and re-run)");
    else for(auto rva:result.gworld)Log("  GWorld   = 0x%llX (controller chain verified)",static_cast<unsigned long long>(rva));
    if(result.gengine.empty())Log("  GEngine  = not found%s",result.engineInstance?"":" (no GameEngine instance)");
    else for(auto rva:result.gengine)Log("  GEngine  = 0x%llX (game instance chain verified)",static_cast<unsigned long long>(rva));
    wchar_t exe[MAX_PATH];GetModuleFileNameW(nullptr,exe,MAX_PATH);
    const auto path=std::filesystem::path(exe).parent_path()/"Anchors.generated.h";
    {std::ofstream file(path,std::ios::trunc);
     file<<"// Anchors found by WardogsLite --find-anchors (live DMA scan, read-only).\n";
     file<<"// Review against the console log, then update src/Offsets.h and MapDiagnostic::ObjectsRva,\n";
     file<<"// rebuild, and confirm with --verify-anchors followed by --dump-offsets.\n";
     if(result.gnames)file<<"inline constexpr std::uint64_t GNames = 0x"<<std::hex<<std::uppercase<<result.gnames<<";\n";
     else file<<"// GNames was not found; re-run with --gnames=0x<rva>.\n";
     file<<"// MapProbe.h: inline constexpr std::uint64_t ObjectsRva = 0x"<<result.gobjects<<";\n";
     for(auto rva:result.gworld)file<<"inline constexpr std::uint64_t GWorld = 0x"<<rva<<"; // controller chain verified\n";
     for(auto rva:result.gengine)file<<"inline constexpr std::uint64_t GEngine = 0x"<<rva<<"; // game instance chain verified\n";}
    Log("Wrote %ls",path.c_str());
    if(!result.gnames)
        Log("NOTE: GNames unresolved (comparison name pool unreachable on this target); "
            "anchors above were verified structurally. Player names resolve from PlayerState FStrings, "
            "so the overlay does not need the pool.");
    Log("Next: update src/core/Offsets.h + src/core/MapProbe.h, rebuild, then run --verify-anchors and --dump-offsets.");
    return 0;
}
// --bench-read: isolate per-execute DMA read costs. The ~60-1400 ms stalls
// survived retry-on-error=0 (2026-11-18), so measure the actual cost model:
// (A) same hot page repeatedly, (B) cold valid image pages spaced across the
// module (each pays its own page-table walk), (C) canonical-invalid pages,
// (D) the phase-B pages re-read while TLB-warm. Run with the overlay CLOSED.
// --find-component-owner: find the root component's pointer back to the pawn
// that owns it (UActorComponent owner), for a lighter radar-only read: if
// that pointer sits on the same 4 KB page as the position the read already
// fetches, identity can be checked without touching the pawn's page.
// Scans the first 0x400 bytes of every player's root component for 8-byte
// slots equal to the pawn's address, with a fresh roster every 2 s, and ranks
// the offsets. A usable offset holds the pawn in every component seen and
// shares the position's page in (nearly) all of them.
static int FindComponentOwnerMode(int argc,char** argv){
    int seconds=30;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--seconds="))seconds=std::clamp(std::atoi(std::string(arg.substr(10)).c_str()),4,600);
    }
    VmmCloser closer;
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    constexpr std::size_t span=0x400,slots=span/8;
    struct Stat {unsigned hits{},samePage{};};
    std::array<Stat,slots> stats{};
    unsigned components=0,rosters=0;
    std::unordered_set<std::uint64_t> pawns;
    std::map<int,unsigned> positionOffsets;
    Log("Scanning root components for the owner pointer for %d s. Join a match with other players; a full server gives the best sample.",seconds);
    const auto deadline=Clock::now()+std::chrono::seconds(seconds);
    while(running&&Clock::now()<deadline){
        memory.Clear();
        const auto frame=reader.Capture(ToolPolicy(false),true,false);
        if(!frame.valid){std::this_thread::sleep_for(std::chrono::milliseconds(500));continue;}
        ++rosters;
        std::vector<const Wardogs::Player*> players{&frame.local};
        for(const auto& p:frame.players)players.push_back(&p);
        for(const auto* p:players){
            if(!p->motion||!Wardogs::Pointer(p->motion->root)||!Wardogs::Pointer(p->pawn))continue;
            const std::uint64_t root=p->motion->root;
            std::array<std::uint64_t,slots> words{};
            if(!reader.Read(root,words))continue;
            ++components;pawns.insert(p->pawn);
            const int positionOffset=p->motion->rootTransform>=0?p->motion->rootTransform:int(Wardogs::Offsets::SceneRelativeLocation);
            ++positionOffsets[positionOffset];
            const std::uint64_t positionPage=(root+std::uint64_t(positionOffset))>>12;
            for(std::size_t s=0;s<slots;++s){
                if(words[s]!=p->pawn)continue;
                ++stats[s].hits;
                if(((root+s*8)>>12)==positionPage)++stats[s].samePage;
            }
        }
        Log("roster %u: %zu players | components scanned %u (%zu distinct pawns)",rosters,frame.players.size()+1,components,pawns.size());
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }
    if(!components){Log("No root components read: no valid roster (are you in a match?).");return 1;}
    for(const auto& [offset,count]:positionOffsets)Log("position read at root+0x%X in %u components",offset,count);
    std::vector<std::size_t> order;
    for(std::size_t s=0;s<slots;++s)if(stats[s].hits)order.push_back(s);
    std::sort(order.begin(),order.end(),[&](auto a,auto b){return stats[a].hits>stats[b].hits;});
    if(order.empty())Log("No slot in the first 0x%zX bytes of any root component held its pawn.",span);
    for(std::size_t i=0;i<order.size()&&i<8;++i){
        const auto s=order[i];
        Log("root+0x%03zX holds the pawn in %u of %u components (%.1f%%), on the position's page in %u",s*8,stats[s].hits,components,100.*stats[s].hits/components,stats[s].samePage);
    }
    const bool enough=components>=40&&pawns.size()>=10;
    if(!order.empty()&&stats[order.front()].hits==components){
        const auto s=order.front();
        Log("%s: root+0x%03zX held the owning pawn in all %u components (%zu distinct pawns, %u rosters); on the position's page in %.1f%%.",
            enough?"CANDIDATE":"CANDIDATE (small sample: rerun with more players)",s*8,components,pawns.size(),rosters,100.*stats[s].samePage/components);
    }
    else Log("NO CANDIDATE: no offset held the owning pawn in every component.");
    return 0;
}
static int BenchReadMode(int argc,char** argv){
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    VmmGuard guard;
    std::uint64_t tick=0,readCache=0,tlbCache=0;
    VMMDLL_ConfigGet(Dma::vmm,VMMDLL_OPT_CONFIG_TICK_PERIOD,&tick);
    VMMDLL_ConfigGet(Dma::vmm,VMMDLL_OPT_CONFIG_READCACHE_TICKS,&readCache);
    VMMDLL_ConfigGet(Dma::vmm,VMMDLL_OPT_CONFIG_TLBCACHE_TICKS,&tlbCache);
    Log("VMM config: tick period %llu | read-cache %llu ticks | tlb-cache %llu ticks",tick,readCache,tlbCache);
    auto handle=VMMDLL_Scatter_Initialize(Dma::vmm,Dma::pid,VMMDLL_FLAG_NOCACHE);
    if(!handle){Log("ERROR: scatter handle init failed.");return 1;}
    struct CloseHandle{VMMDLL_SCATTER_HANDLE h;~CloseHandle(){VMMDLL_Scatter_CloseHandle(h);}} closeHandle{handle};
    auto timed=[&](std::uint64_t address,DWORD& got)->double{
        static std::array<std::uint8_t,4096> buf{};
        got=0;
        VMMDLL_Scatter_Clear(handle,Dma::pid,VMMDLL_FLAG_NOCACHE);
        if(!VMMDLL_Scatter_PrepareEx(handle,address,4096,buf.data(),&got))return -1.;
        const auto begin=Clock::now();
        VMMDLL_Scatter_ExecuteRead(handle);
        return std::chrono::duration<double,std::milli>(Clock::now()-begin).count();
    };
    auto run=[&](const char* phase,const std::vector<std::uint64_t>& addresses){
        std::vector<double> hits,misses;
        for(auto address:addresses){
            DWORD got{};
            const double ms=timed(address,got);
            if(ms<0){Log("%s 0x%llX: prepare failed",phase,address);continue;}
            const bool hit=got==4096;
            (hit?hits:misses).push_back(ms);
            Log("%s 0x%llX: %.0f ms (%s)",phase,address,ms,hit?"hit":"miss");
        }
        auto median=[](std::vector<double>& v){if(v.empty())return -1.;std::sort(v.begin(),v.end());return v[v.size()/2];};
        Log("%s summary: %zu hits (median %.0f ms) | %zu misses (median %.0f ms)",
            phase,hits.size(),median(hits),misses.size(),median(misses));
    };
    // A) TLB-hot: the GWorld pointer page, re-read constantly by the overlay.
    std::vector<std::uint64_t> hot(8,(base+Wardogs::Offsets::GWorld)&~0xFFFULL);
    run("A hot  ",hot);
    // B) TLB-cold but valid: image pages 16 MB apart. Code/data the tooling
    //    never touches; each one should need its own page-table walk. (Pages
    //    beyond the module end report as misses — informative, not an error.)
    std::vector<std::uint64_t> cold;
    for(int i=0;i<12;++i)cold.push_back((base+0x1000000ull+0x1000000ull*i)&~0xFFFULL);
    run("B cold ",cold);
    // D) re-read the phase-B pages while their translations are TLB-warm.
    run("D warm ",cold);
    // C) invalid: canonical user addresses far from any plausible mapping.
    std::vector<std::uint64_t> invalid;
    for(int i=0;i<8;++i)invalid.push_back(0x0000006000000000ull+0x80000000ull*i);
    run("C inval",invalid);
    return 0;
}
// --find-pak-key [--out=<file>]: attach to the game, read the main module's
// executable sections over DMA (bounded, read-only; the image is decrypted in
// memory at run time), and scan them for the pak AES key-callback pattern
// (PakKey.h). Candidates are written as 0x+64-hex with their module offset to
// the out file (default bin\pak-key-candidates.txt) and the log. A candidate is
// just a guess; MapBake verifies it offline against the containers. Writes
// nothing to the game. Reads never abort on a failed page (zero-filled).
static int FindPakKeyMode(int argc,char** argv){
    std::string outPath="bin\\pak-key-candidates.txt";
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--out="))outPath=std::string(arg.substr(6));
    }
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX; reading executable sections...",Dma::pid,
        static_cast<unsigned long long>(base));
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    const auto sections=Wardogs::Anchors::PeSections(reader,base);
    if(sections.empty()){Log("ERROR: could not parse module PE header.");return 1;}
    std::vector<Wardogs::PakKey::Candidate> all;
    std::uint64_t scanned=0;
    const double start=Seconds();
    for(const auto& s:sections){
        if(s.name.find("text")==std::string::npos)continue; // executable code only
        std::vector<std::uint8_t> buffer;
        const auto covered=Wardogs::Anchors::ReadSectionBuffered(reader,base,s,buffer);
        scanned+=s.size;
        Log("  %-9s rva 0x%-9llX size 0x%llX (%.1f%% readable) scanning...",s.name.c_str(),
            static_cast<unsigned long long>(s.rva),static_cast<unsigned long long>(s.size),
            s.size?100.0*double(covered)/double(s.size):0.0);
        const auto hits=Wardogs::PakKey::FindKeyCallbackCandidates(buffer,200);
        for(const auto& h:hits){
            const std::uint64_t rva=s.rva+h.offset;
            if(std::none_of(all.begin(),all.end(),[&](const auto& c){return c.key==h.key;})){
                all.push_back({std::size_t(rva),h.key});
                if(all.size()>=200)break;
            }
        }
        if(all.size()>=200)break;
    }
    const double elapsed=Seconds()-start;
    Log("Scanned %.2f MB of code in %.2f s; %zu key candidate(s).",scanned/1048576.0,elapsed,all.size());
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(outPath).parent_path(),ec);
    std::ofstream out(outPath,std::ios::trunc);
    if(!out){Log("ERROR: cannot open %s for writing.",outPath.c_str());}
    for(const auto& c:all){
        const auto hex=Wardogs::PakKey::ToHex(c.key);
        Log("  candidate %s  (module+0x%llX)",hex.c_str(),static_cast<unsigned long long>(c.offset));
        if(out)out<<hex<<"  module+0x"<<std::hex<<c.offset<<std::dec<<"\n";
    }
    if(out)Log("Wrote %zu candidate(s) to %s. Verify with: MapBake testkey --game <dir> --keys %s",
        all.size(),outPath.c_str(),outPath.c_str());
    return all.empty()?1:0;
}
// --dump-usmap [--out=<file>] [--objects=0x<rva>]: walk GUObjectArray over DMA
// (read-only), collect every UStruct (classes and script structs, not
// functions) and UEnum, read their own FProperty chains and type trees, and
// write a CUE4Parse .usmap (Usmap.h) for MapBake. Default out
// bin\mappings.usmap. Also logs the build identity (for the bake manifest),
// the detected UEnum::Names offset, counts of unknown property types and
// broken links, and a few known structs/enums for a spot check. A struct whose
// links don't validate keeps its other properties; the counts say how many.
static int DumpUsmapMode(int argc,char** argv){
    std::string outPath="bin\\mappings.usmap";
    std::uint64_t objectsRva=MapDiagnostic::ObjectsRva;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--out="))outPath=std::string(arg.substr(6));
        else if(arg.starts_with("--objects=")){
            const std::string value(arg.substr(10));char* end=nullptr;
            const auto parsed=std::strtoull(value.c_str(),&end,16);
            if(end&&*end=='\0')objectsRva=parsed;
        }
    }
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
    Dma::vmm=OpenDma();
    if(!Dma::vmm)return 1;
    struct CloseVmm {~CloseVmm(){CloseToolDma();}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
        DWORD pid{};
        if(!(tries%25))VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid)){
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
            if(base)Dma::pid=pid;
        }
        if(!base){if(!tries)Log("Waiting for %s ...",Wardogs::ProcessName);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));}
    }
    if(!base){Log("ERROR: game process not found within 60 seconds.");return 1;}
    Log("Game found: PID %lu, module 0x%llX",Dma::pid,static_cast<unsigned long long>(base));
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    {std::vector<std::string> build;ThrowWatch::LogBuildIdentity(reader,base,build);}
    Wardogs::Dump::Reflection reflection(base,reader,[&](const auto& ranges){memory.Prefetch(ranges);});
    const auto anchors=reflection.Verify(objectsRva);
    if(!anchors.Ok()){
        Log("FAIL: object table or name pool unusable (header %d, walk %d, names %d). Try --objects=0x... first.",
            anchors.header,anchors.walk,anchors.names);
        return 1;
    }
    // Names: our own unbounded cache (Reader's clears at 16k entries, and a
    // full dump touches far more).
    std::unordered_map<std::uint32_t,std::string> names;
    auto name=[&](std::uint32_t id)->std::string{
        if(auto it=names.find(id);it!=names.end())return it->second;
        auto n=reader.Name(id);
        if(!n.empty())names.emplace(id,n);
        return n;
    };
    // Pass 1: classify every object by its class's name.
    std::unordered_map<std::uint64_t,std::string> classNames;
    std::vector<std::uint64_t> structs,enums;
    double last=Seconds();const double start=last;
    int scanned=0;
    reflection.ForEachObject([&](std::uint64_t object,std::uint64_t klass,std::uint32_t){
        ++scanned;
        auto it=classNames.find(klass);
        if(it==classNames.end()){
            std::uint32_t id{};
            it=classNames.emplace(klass,reader.Read(klass+Wardogs::Usmap::Layout::ObjectName,id)?name(id):std::string{}).first;
        }
        if(Wardogs::Usmap::IsStructClass(it->second))structs.push_back(object);
        else if(Wardogs::Usmap::IsEnumClass(it->second))enums.push_back(object);
    },[&](int percent){if(Seconds()-last>=2){Log("Scanning objects: %d%%",percent);last=Seconds();}});
    Log("Scanned %d objects in %.1f s: %zu structs/classes, %zu enums.",scanned,Seconds()-start,structs.size(),enums.size());
    if(structs.empty()){Log("FAIL: no struct objects found.");return 1;}
    memory.Clear();

    Wardogs::Usmap::UsmapWalker walker([&](std::uint64_t a,void* d,std::size_t n){return memory.Read(a,d,n);},name);
    {
        std::vector<std::uint64_t> sample;
        for(std::size_t i=0;i<enums.size()&&sample.size()<200;i+=std::max<std::size_t>(1,enums.size()/200))sample.push_back(enums[i]);
        const auto offset=walker.DetectEnumNames(sample);
        if(offset)Log("UEnum::Names detected at +0x%llX (sampled %zu enums).",static_cast<unsigned long long>(offset),sample.size());
        else Log("WARN: UEnum::Names not found at any candidate offset; enums will be empty and enum values unreadable.");
    }
    std::vector<Wardogs::Usmap::Enum> outEnums;
    int enumFails=0;
    for(const auto e:enums){
        if(!running)break;
        if(auto got=walker.ReadEnum(e))outEnums.push_back(std::move(*got));else ++enumFails;
    }
    Log("Enums: %zu read, %d unreadable.",outEnums.size(),enumFails);
    std::vector<Wardogs::Usmap::Struct> outStructs;
    int structFails=0;
    last=Seconds();
    for(std::size_t i=0;i<structs.size()&&running;++i){
        if(auto got=walker.ReadStruct(structs[i]))outStructs.push_back(std::move(*got));else ++structFails;
        if(Seconds()-last>=2){Log("Structs: %zu/%zu (%d properties so far)",i+1,structs.size(),walker.stats.properties);last=Seconds();}
        if(!(i%4000))memory.Clear(); // bound the page cache; names stay cached
    }
    if(!running){Log("Interrupted; nothing written.");return 1;}
    Log("Structs: %zu read, %d unnamed; %d properties, %d broken links, %d truncated chains, %.1f s total.",
        outStructs.size(),structFails,walker.stats.properties,walker.stats.badLinks,walker.stats.truncatedChains,Seconds()-start);
    for(const auto& [type,count]:walker.stats.unknownTypes)Log("  unknown property type %-36s x%d",type.c_str(),count);

    // Spot checks against well-known engine types.
    auto typeText=[](const Wardogs::Usmap::PropType& t){
        std::string s=std::to_string(int(t.type));
        if(!t.structName.empty())s+=" "+t.structName;
        if(!t.enumName.empty())s+=" "+t.enumName;
        for(const auto& in:t.inner)s+=" <"+std::to_string(int(in.type))+(in.structName.empty()?"":" "+in.structName)+">";
        return s;
    };
    for(const char* want:{"Vector","Transform","StaticMeshComponent","BodyInstance"}){
        const auto it=std::find_if(outStructs.begin(),outStructs.end(),[&](const auto& s){return s.name==want;});
        if(it==outStructs.end()){Log("  check %-20s not found",want);continue;}
        std::string props;
        for(std::size_t k=0;k<it->properties.size()&&k<8;++k)
            props+=(k?", ":"")+it->properties[k].name+"["+typeText(it->properties[k].type)+"]";
        Log("  check %-20s super '%s', %zu own props: %s%s",want,it->super.c_str(),it->properties.size(),props.c_str(),
            it->properties.size()>8?", ...":"");
    }
    for(const char* want:{"ECollisionChannel","ECollisionEnabled"}){
        const auto it=std::find_if(outEnums.begin(),outEnums.end(),[&](const auto& e){return e.name==want;});
        if(it==outEnums.end()){Log("  check %-20s not found",want);continue;}
        std::string entries;
        for(std::size_t k=0;k<it->entries.size()&&k<5;++k)
            entries+=(k?", ":"")+it->entries[k].first+"="+std::to_string(it->entries[k].second);
        Log("  check %-20s %zu entries: %s",want,it->entries.size(),entries.c_str());
    }

    const auto bytes=Wardogs::Usmap::WriteUsmap(outEnums,outStructs);
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(outPath).parent_path(),ec);
    std::ofstream out(outPath,std::ios::binary|std::ios::trunc);
    out.write(reinterpret_cast<const char*>(bytes.data()),std::streamsize(bytes.size()));
    if(!out){Log("ERROR: cannot write %s.",outPath.c_str());return 1;}
    Log("Wrote %s (%.2f MB). Check it with: MapBake usmapcheck --usmap %s",outPath.c_str(),bytes.size()/1048576.0,outPath.c_str());
    return 0;
}
static int Usage(){
    Log("Wardogs Tools: console-only diagnostic and investigative utilities.");
    Log("Usage: WardogsTools.exe <mode> [options]");
    const char* modes[]={
        "--verify-runtime    verify bundled runtime hashes without loading them",
        "--check-runtime     verify and load the runtime; do not open DMA",
        "--check-dma         open and close the DMA device",
        "--verify-anchors    verify the global tables [--objects=0x<rva>]",
        "--dump-offsets      full live check of every Offsets.h member [--objects=0x<rva>]",
        "--probe=0x<rva>     raw hex/pointer inspection of a module RVA",
        "--probe-addr=0x<a>  raw inspection of an absolute process address",
        "--probe-obj=0x<a>   annotated UObject inspector",
        "--scan-blocks       heuristic FNamePool entry-block hunt",
        "--find-pool         direct hunt for FNamePool block 0",
        "--vad-scan          sweep private memory for FNamePool block 0",
        "--find-refs=0x<a>   sweep memory for an absolute pointer value",
        "--find-pattern=<hex>[,<hex>]...  sweep VADs for byte patterns",
        "--name-test         validate pool block 0 [--block0=0x<a>]",
        "--life-tags         find the vitality tag name ids (menu ok) [--index=0x<id> --radius=N]",
        "--watch-pose        compare bone arrays 0xA18/0x630/0x620 on nearby players, log life changes [--seconds=N --players=N --range=M]",
        "--find-pose-index   find the field that says which of the 0x620/0x630 bone arrays is current (downed flicker) [--seconds=N --players=N --range=M]",
        "--walk-pool         parse an FNamePool block chain [--block0=0x<a> --index=0x<N>]",
        "--find-nameblocks   structural FNamePool block hunt",
        "--dump-vads         print every VAD of the game process",
        "--find-comppool     hunt the comparison FNamePool",
        "--find-anchors      locate GUObjectArray/GNames anchors [--gnames=0x<a>]",
        "--dump-bones        dump live bone transforms",
        "--dump-skeletons    dump skeleton topology",
        "--dump-factions     dump roster faction/squad fields",
        "--find-teams        name-independent team discriminator hunt",
        "--watch-health      diff local vitality fields over time [--seconds=N]",
        "--watch-life        watch life-state tags [--seconds=N]",
        "--probe-health      one-shot roster health-field dump (inline + component)",
        "--find-downed       locate downed-state fields [--seconds=N --players=N --focus=name]",
        "--verify-downed     verify the downed-state read [--seconds=N]",
        "--watch-visible     diff visibility fields [--seconds=N --focus=name --marks=crouch --scenes=f6|off --csv=off]",
        "--watch-sound       hunt sound/movement correlates [--seconds=N --players=N --focus=name --csv=off]",
        "--probe-weapon      one-shot held-item dump (tag, label, kind)",
        "--probe-life        compare the pawn life-tag fallback with the verified PlayerState tag [--seconds=N]",
        "--probe-movement    look for player position copies fresher than the root [--seconds=N --players=N]",
        "--find-clock        solo render-time hunt: world clock, then fields equal to it [--seconds=N --radius=M --actors=N]",
        "--check-render      validate render stamps vs our camera view [--seconds=N --players=N --focus=name --scenes=f6|off]",
        "--find-keystate    locate the win32k async-key array (target-PC keybinds)",
        "--watch-keyaddr    live-watch a candidate key-state byte: 0xADDR [--seconds=N]",
        "--read-kernel      dump kernel memory for offline analysis: 0xADDR --len=N [--out=f]",
        "--read-export      dump a kernel export body: <module.sys> <Name> [--out=f]",
        "--scan-module      find byte pattern in a module: <module.sys> <hexpattern>",
        "--scan-ripref      find RIP-relative refs to an address: <module.sys> 0xTARGET [--range=N]",
        "--find-pak-key     scan the game image for the pak AES key callback [--out=<file>]",
        "--dump-usmap       write a CUE4Parse .usmap from live reflection [--out=<file>] [--objects=0x<rva>]",
        "--find-squad        resolve squad membership [--squadmate=name]",
        "--find-actors       standalone level actor array discovery",
        "--watch-projectiles grenade/mortar motion discovery [--seconds=N] [--classes: name every moving projectile, type histogram, shell target/velocity fields] [--track=<name,...>: follow named types from the moment they appear]",
        "--watch-throw       grenade throw capture: throw buttons, cook timer, release tracks, world name, build id, buildables [--seconds=N, default 600]",
        "--watch-cook        grenade cook time and fuse: throw ability and grenade fields from reflection, logged at 20 Hz [--seconds=N, default 600]",
        "--find-throw-ability run the overlay's throw ability search live and log its status, fuse and cook [--seconds=N, default 120]",
        "--watch-spectate    spectator-field diff [--seconds=N]",
        "--dump-vehicles     vehicle survey: names, bones, live pose, seat fields [--seconds=N --radius=m]",
        "--bench-read        isolate per-execute DMA costs (hot/cold/invalid pages)",
        "--find-component-owner  find the root component's owner-pawn pointer offset [--seconds=N]",
    };
    for(const auto* mode:modes)Log("  %s",mode);
    return 1;
}
int main(int argc,char** argv){
    logFileName="WardogsTools-console.log";
    // Linker dependent-load flags protect startup imports before main runs.
    // This policy covers subsequent bare-name library loads.
    if(!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)){
        Log("SECURITY ERROR: DLL search restriction failed (%lu).",GetLastError());return 1;
    }
    if(argc>1&&std::string_view(argv[1])=="--verify-runtime")return Runtime(true)?0:1;
    Log("Wardogs Tools starting. Diagnostics only; the ESP/radar overlay is WardogsLite.exe.");
    const bool check=argc>1&&std::string_view(argv[1])=="--check-runtime";
    if(!Runtime())return 1;
    if(check){Log("Runtime passed; DMA not opened.");return 0;}
    PrepareConsole(L"Wardogs Tools - diagnostics");
    const auto tlbRefresher=StartTlbRefresher(); // stops and joins when main returns
    if(argc>1&&std::string_view(argv[1])=="--check-dma"){
        auto handle=OpenDma();if(handle){VMMDLL_Close(handle);return 0;}return 1;
    }
    if(argc>1&&std::string_view(argv[1]).starts_with("--probe=")) return ProbeMode(argc,argv);
    if(argc>1&&std::string_view(argv[1]).starts_with("--probe-addr=")) return ProbeAddrMode(argc,argv);
    if(argc>1&&std::string_view(argv[1]).starts_with("--probe-obj=")) return ProbeObjMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--scan-blocks") return ScanBlocksMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--find-pool") return FindPoolMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--vad-scan") return VadScanMode(argc,argv);
    if(argc>1&&std::string_view(argv[1]).starts_with("--find-refs=")) return FindRefsMode(argc,argv);
    if(argc>1&&std::string_view(argv[1]).starts_with("--find-pattern=")) return FindPatternMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--name-test") return NameTestMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--walk-pool") return WalkPoolMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--find-nameblocks") return FindNameBlocksMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--dump-vads") return DumpVadsMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--find-comppool") return FindCompPoolMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--find-anchors") return AnchorsMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--dump-bones") return DumpBonesMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--dump-skeletons") return DumpSkeletonsMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--dump-factions") return DumpFactionsMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--watch-health") return WatchHealthMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--watch-life") return WatchLifeMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--probe-health") return ProbeHealthMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--find-downed") return FindDownedMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--verify-downed") return VerifyDownedMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--watch-visible") return WatchVisibleMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--watch-sound") return WatchSoundMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--watch-throw") return WatchThrowMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--watch-cook") return WatchCookMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--find-throw-ability") return FindThrowAbilityMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--probe-movement") return ProbeMovementMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--probe-weapon") return ProbeWeaponMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--probe-life") return ProbeLifeMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--life-tags") return LifeTagsMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--watch-pose") return WatchPoseMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--find-pose-index") return FindPoseIndexMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--find-clock") return FindClockMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--check-render") return CheckRenderMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--find-keystate") return FindKeystateMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--watch-keyaddr") return WatchKeyaddrMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--read-kernel") return ReadKernelMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--read-export") return ReadExportMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--scan-module") return ScanModuleMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--scan-ripref") return ScanRiprefMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--find-pak-key") return FindPakKeyMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--dump-usmap") return DumpUsmapMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--find-squad") return FindSquadMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--find-actors") return FindActorsMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--watch-projectiles") return WatchProjectilesMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--watch-spectate") return WatchSpectateMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--dump-vehicles") return DumpVehiclesMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--find-teams") return FindTeamsMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--bench-read") return BenchReadMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--find-component-owner") return FindComponentOwnerMode(argc,argv);
    if(argc>1&&(std::string_view(argv[1])=="--verify-anchors"||std::string_view(argv[1])=="--dump-offsets"))
        return DumpMode(std::string_view(argv[1])=="--dump-offsets",argc,argv);
    if(argc>1)Log("Unknown mode: %s",argv[1]);
    return Usage();
}
