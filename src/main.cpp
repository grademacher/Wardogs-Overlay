#include <Windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <cstdarg>
#include <mmsystem.h>
#include <wrl/client.h>
#include <wincodec.h>
#include <filesystem>
#include <fstream>
#include <atomic>
#include <mutex>
#include <thread>
#include <cstdio>
#include <cstdlib>
#include "Dma.h"
#include "MotionReader.h"
#include "VisualMotion.h"
#include "MapOverlay.h"
#include "Dumper.h"
#include "Anchors.h"
#include "LibrarySecurity.h"
#include "Radar.h"
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
using Microsoft::WRL::ComPtr;
using Clock=std::chrono::steady_clock;
static double Seconds(){return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();}
enum ColorSlot {BoxColor,BoneColor,DistanceColor,NameColor,IndicatorColor,DownedColor,HealthHigh,HealthMid,HealthLow,OutlineColor,ValueColor,WeaponOther,WeaponSMG,WeaponPistol,WeaponSniper,WeaponMarksman,WeaponAssault,WeaponLMG,WeaponShotgun,WeaponLauncher,MapLonestar,MapValkyra,MapManticore,MapUnknown,ColorCount};
static const char* colorLabels[ColorCount]={"Box","Skeleton","Distance","Player names","Indicator","Downed players","Health - high","Health - medium","Health - low","Outline","Player value","Weapon - Other","Weapon - SMG","Weapon - Pistol","Weapon - Sniper","Weapon - Marksman","Weapon - Assault","Weapon - LMG","Weapon - Shotgun","Weapon - Launcher","Map - Lonestar","Map - Valkyra","Map - Manticore","Map - Unknown"};
static const wchar_t* colorKeys[ColorCount]={L"Box",L"Skeleton",L"Distance",L"Names",L"Indicator",L"Downed",L"HealthHigh",L"HealthMid",L"HealthLow",L"Outline",L"PlayerValue",L"WeaponOther",L"WeaponSMG",L"WeaponPistol",L"WeaponSniper",L"WeaponMarksman",L"WeaponAssault",L"WeaponLMG",L"WeaponShotgun",L"WeaponLauncher",L"MapLonestar",L"MapValkyra",L"MapManticore",L"MapUnknown"};
struct Settings {
    bool esp=true,box=true,skeleton=true,distance=true,team=true,downed=false,indicator=true,health=true;
    bool names=true,weapon=false,playerValue=false,blackBackground=true,map=false,compactLabels=false;
    bool radar=true,radarSmoothing=true,radarDowned=false;
    int radarRange=200,radarSize=240;
    int range=1000,indicatorRange=300,mapRange=1000;
    std::array<ImVec4,ColorCount> colors{{
        {.39f,.86f,1,1},{.39f,.86f,1,1},{1,1,1,1},{1,1,1,1},{.39f,.86f,1,1},{1,.72f,.25f,1},
        {.2f,.9f,.25f,1},{1,.85f,.1f,1},{1,.15f,.15f,1},{.008f,.008f,.008f,.9f},
        {.35f,1,.55f,1},{1,1,1,1},{.25f,.85f,1,1},{1,.85f,.35f,1},{1,.35f,.5f,1},{.8f,.55f,1,1},{.4f,1,.5f,1},{1,.6f,.2f,1},{.9f,.5f,.8f,1},{1,.3f,.2f,1}, {.15f,.6f,1,1},{1,.2f,.2f,1},{.15f,.9f,.3f,1},{.7f,.7f,.7f,1}
    }};
};
static Settings settings;
static std::filesystem::path configPath;
static std::mutex stateMutex;
static std::atomic<bool> running{true},rescan{false},processReady{false};
static std::shared_ptr<const Wardogs::VisualMotion> history=std::make_shared<const Wardogs::VisualMotion>();
static Wardogs::MapOverlay::View mapView;
static std::string mapStatus="Disabled";
static std::atomic<bool> mapRescan{false};
static std::shared_ptr<const Wardogs::Frame> discovery;
static double discoveryAt{},discoveryMs{};
static std::string status="Starting DMA...";
static float readHz{};
static Settings GetSettings(){std::lock_guard lock(stateMutex);return settings;}
static std::mutex consoleMutex;
static void Log(const char* format,...){
    std::lock_guard lock(consoleMutex);SYSTEMTIME t;GetLocalTime(&t);
    std::printf("[%02u:%02u:%02u] ",t.wHour,t.wMinute,t.wSecond);
    va_list args;va_start(args,format);std::vprintf(format,args);va_end(args);std::puts("");std::fflush(stdout);
}
static void Status(std::string s){
    bool changed;{std::lock_guard lock(stateMutex);changed=status!=s;status=s;}
    if(changed)Log("State: %s",s.c_str());
}
static bool Runtime(bool verifyOnly=false){
    static LibrarySecurity::Bundle bundle;
    std::wstring error;
    if(!bundle.Verify(error)||(!verifyOnly&&!bundle.Load(error))){
        Log("SECURITY ERROR: %ls",error.c_str());return false;
    }
    Log(verifyOnly?"PASS: runtime hashes verified; no bundled DLLs loaded.":"PASS: verified runtime loaded with restricted dependency search.");
    return true;
}
static BOOL WINAPI ConsoleControl(DWORD event){
    if(event==CTRL_C_EVENT||event==CTRL_BREAK_EVENT){running=false;return TRUE;}return FALSE;
}
static void PrepareConsole(){
    SetConsoleTitleW(L"Wardogs Lite - startup and diagnostics");
    if(auto console=GetConsoleWindow()){
        auto style=GetWindowLongPtrW(console,GWL_EXSTYLE);
        SetWindowLongPtrW(console,GWL_EXSTYLE,(style&~WS_EX_TOOLWINDOW)|WS_EX_APPWINDOW);
    }
    DWORD mode{};auto input=GetStdHandle(STD_INPUT_HANDLE);
    if(GetConsoleMode(input,&mode))SetConsoleMode(input,(mode|ENABLE_EXTENDED_FLAGS)&~ENABLE_QUICK_EDIT_MODE);
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
}
static VMM_HANDLE OpenDma(){
    using Enumerate=ULONG(WINAPI*)(PULONG);
    auto enumerate=reinterpret_cast<Enumerate>(GetProcAddress(GetModuleHandleW(L"FTD3XX.dll"),"FT_CreateDeviceInfoList"));
    if(enumerate){ULONG count{};const auto code=enumerate(&count);Log("FTDI enumeration: status %lu, devices %lu",code,count);}
    // MemProcFS parses every non-empty argument, including argv[0]. Match the original source.
    const char* args[]={"","-device","fpga://algo=0","-printf","-v"};
    Log("Initializing DMA (same device arguments as the original tool)...");
    auto handle=VMMDLL_Initialize(5,args);
    // The DLL uses a different CRT from this /MT executable; flush its diagnostics too.
    for(auto name:{L"ucrtbase.dll",L"msvcrt.dll"}){
        using Flush=int(__cdecl*)(void*);
        if(auto module=GetModuleHandleW(name))if(auto flush=reinterpret_cast<Flush>(GetProcAddress(module,"fflush")))flush(nullptr);
    }
    if(!handle)Log("DMA initialization FAILED. See the MemProcFS / FPGA diagnostic output.");
    else Log("DMA initialization succeeded.");
    return handle;
}
static void SettingsFile(bool save) {
    auto boolean=[&](const wchar_t* key,bool& value){
        if(save)WritePrivateProfileStringW(L"ESP",key,value?L"1":L"0",configPath.c_str());
        else value=GetPrivateProfileIntW(L"ESP",key,value,configPath.c_str())!=0;
    };
    boolean(L"MMap",settings.map);boolean(L"BlackBackground",settings.blackBackground);boolean(L"Enabled",settings.esp);boolean(L"Box",settings.box);boolean(L"Skeleton",settings.skeleton);
    boolean(L"Distance",settings.distance);boolean(L"TeamCheck",settings.team);boolean(L"ShowDowned",settings.downed);
    boolean(L"Indicator",settings.indicator);boolean(L"HealthBar",settings.health);boolean(L"PlayerNames",settings.names);boolean(L"CurrentWeapon",settings.weapon);boolean(L"PlayerValue",settings.playerValue);
    boolean(L"Radar",settings.radar);boolean(L"RadarSmoothing",settings.radarSmoothing);boolean(L"RadarDowned",settings.radarDowned);boolean(L"CompactLabels",settings.compactLabels);
    for(int i=0;i<ColorCount;++i){
        wchar_t value[32];swprintf_s(value,L"%08X",ImGui::ColorConvertFloat4ToU32(settings.colors[i]));
        if(save)WritePrivateProfileStringW(L"Colors",colorKeys[i],value,configPath.c_str());
        else {
            wchar_t loaded[32];GetPrivateProfileStringW(L"Colors",colorKeys[i],value,loaded,32,configPath.c_str());
            wchar_t* end{};const auto packed=wcstoul(loaded,&end,16);
            if(wcslen(loaded)==8&&end&&!*end)settings.colors[i]=ImGui::ColorConvertU32ToFloat4(packed);
        }
    }
    auto number=[&](const wchar_t* key,int& value,int lo,int hi){
        if(!save)value=static_cast<int>(GetPrivateProfileIntW(L"ESP",key,value,configPath.c_str()));
        value=std::clamp(value,lo,hi);
        if(save)WritePrivateProfileStringW(L"ESP",key,std::to_wstring(value).c_str(),configPath.c_str());
    };
    number(L"MapRange",settings.mapRange,1,1000);number(L"PlayerRange",settings.range,1,1000);number(L"IndicatorRange",settings.indicatorRange,50,1000);
    number(L"RadarRange",settings.radarRange,10,1000);number(L"RadarSize",settings.radarSize,160,400);
}
static void Pause(std::chrono::milliseconds time){
    auto end=Clock::now()+time;
    while(running&&Clock::now()<end)std::this_thread::sleep_for(std::chrono::milliseconds(10));
}
static void Discover(std::uint64_t base,std::stop_token stop) {
    double lastWeaponReport=Seconds();
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},[&](const auto& ranges){memory.Prefetch(ranges);});
    while(running&&!stop.stop_requested()){
        const auto begin=Clock::now();auto opts=GetSettings();memory.Clear();
        if(!opts.esp&&!opts.radar){Pause(std::chrono::milliseconds(100));continue;}
        auto frame=reader.Capture(opts.esp&&opts.skeleton,opts.range,opts.esp&&opts.names,opts.esp&&opts.weapon);
        const auto end=Clock::now();const auto elapsed=std::chrono::duration<double,std::milli>(end-begin).count();
        const bool valid=frame.valid;
        if(valid&&opts.weapon&&Seconds()-lastWeaponReport>=15){
            std::array<std::size_t,7> counts{};
            for(const auto& p:frame.players)if(p.weaponStatus>=0&&p.weaponStatus<7)++counts[p.weaponStatus];
            Log("Weapons: resolved %zu | inventory unavailable %zu | no held item %zu | tag read failed %zu | name unresolved %zu | non-weapon tag %zu",
                counts[6],counts[1],counts[2],counts[3],counts[4],counts[5]);
            lastWeaponReport=Seconds();
        }
        Status(frame.status);
        {
            std::lock_guard lock(stateMutex);discoveryMs=elapsed;
            if(valid||!discovery||!discovery->valid){discovery=std::make_shared<const Wardogs::Frame>(std::move(frame));discoveryAt=Seconds();}
        }
        // Player-only discovery. Remain separate from motion transfers.
        const auto rest=std::chrono::milliseconds(valid?static_cast<int>(std::clamp(elapsed*2,1500.,5000.)):2000);
        const auto deadline=end+rest;
        while(running&&!stop.stop_requested()&&Clock::now()<deadline){if(rescan.exchange(false))break;std::this_thread::sleep_for(std::chrono::milliseconds(20));}
    }
}
static void MapWorker(std::uint64_t base,std::stop_token stop){
    Dma::FrameMemory memory;
    Wardogs::Reader source(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);});
    Wardogs::MapOverlay::Reader reader(base,source,[&](const auto& ranges){memory.Prefetch(ranges);});
    std::string previous;
    while(running&&!stop.stop_requested()){
        auto opts=GetSettings();
        if(!opts.map||!opts.esp){
            // Retain validated map candidates across toggles; World() resets them on world changes.
            {std::lock_guard lock(stateMutex);mapView={};mapStatus="Disabled";}
            std::this_thread::sleep_for(std::chrono::milliseconds(100));continue;
        }

        if(mapRescan.exchange(false))reader.Reset();
        memory.Clear();if(!reader.scanned)reader.ScanStep();
        memory.Clear();auto view=reader.Capture(Seconds(),GetSystemMetrics(SM_CXSCREEN),GetSystemMetrics(SM_CYSCREEN));
        {std::lock_guard lock(stateMutex);mapView=view;mapStatus=reader.status;}
        if(reader.scanned&&reader.status!=previous){Log("Map: %s",reader.status.c_str());previous=reader.status;}
        std::this_thread::sleep_for(std::chrono::milliseconds(reader.scanned?50:20));
    }
    {std::lock_guard lock(stateMutex);mapView={};mapStatus="Disconnected";}
}
static void Worker() {
    while(running&&!Dma::vmm){
        Dma::vmm=OpenDma();
        if(!Dma::vmm){Status("DMA unavailable - retrying in 5 seconds; END / Ctrl+C exits");Pause(std::chrono::milliseconds(5000));}
    }
    if(!Dma::vmm)return;
    struct CloseVmm {~CloseVmm(){VMMDLL_Close(Dma::vmm);Dma::vmm=nullptr;Dma::pid=0;Log("DMA handle closed.");}} close;
    Log("DMA initialized. Looking for %s...",Wardogs::ProcessName);
    while(running){
        std::uint64_t base{};DWORD pid{};
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid))
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
        if(!base){Status("Waiting for Wardogs process / readable module");Pause(std::chrono::milliseconds(2000));continue;}
        Dma::pid=pid;processReady=true;
        {std::lock_guard lock(stateMutex);discovery.reset();history=std::make_shared<const Wardogs::VisualMotion>();discoveryAt=discoveryMs=0;readHz=0;}
        Log("Game found: PID %lu, module 0x%llX. Waiting for a readable match...",pid,static_cast<unsigned long long>(base));
        std::jthread mapThread([base](std::stop_token stop){
            try{MapWorker(base,stop);}catch(const std::exception& e){Log("Map reader stopped: %s",e.what());std::lock_guard lock(stateMutex);mapView={};mapStatus="Map reader error";}
        });
        std::jthread slow([base](std::stop_token stop){
            try{Discover(base,stop);}catch(const std::exception& e){Log("Discovery error: %s",e.what());running=false;}
        });
        {
            Dma::MotionMemory memory;
            Wardogs::MotionReader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},[&](const auto& r){memory.Prefetch(r);});
            Wardogs::VisualMotion motion;double last=Seconds(),lastReport=0,lastProcessCheck=last,lastRescan=0,lastGoodRead=last,lastStallReport=0;
            int processMisses=0;std::string motionStatus;double readHzEma=0;
            while(running){
                auto start=Clock::now();auto opts=GetSettings();std::shared_ptr<const Wardogs::Frame> seed;double age{},cost{};
                // Successful world/controller reads already validate the process.
                // Expensive process refresh is a recovery check, never periodic work on healthy motion.
                if(Seconds()-lastGoodRead>=2&&Seconds()-lastProcessCheck>=5){
                    DWORD observed{};bool found=false;std::uint64_t module{};
                    Dma::Transfer(true,[&]{
                        found=VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&observed)!=FALSE;
                        if(found)module=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,observed,Wardogs::ProcessName);
                    });
                    lastProcessCheck=Seconds();
                    if(found&&observed==pid&&module==base)processMisses=0;else ++processMisses;
                    if(processMisses>=2){Log("Game process ended or changed; releasing scatter handles and waiting to reconnect.");break;}
                }
                {std::lock_guard lock(stateMutex);seed=discovery;age=Seconds()-discoveryAt;cost=discoveryMs;}
                if(!opts.esp&&!opts.radar){motion.Clear();readHzEma=0;{std::lock_guard lock(stateMutex);history=std::make_shared<const Wardogs::VisualMotion>();readHz=0;}Pause(std::chrono::milliseconds(100));continue;}
                memory.Clear();Wardogs::Frame frame;
                // A roster is metadata, not a positional sample. MotionReader checks
                // current world, pawn identities, life tags and positions each capture.
                // An overdue metadata scan must not discard fresh motion.
                const bool rosterOverdue=seed&&seed->valid&&age>=Wardogs::DiscoveryBudgetMs(cost)/1000.;
                if(seed&&seed->valid)frame=reader.Capture(*seed,opts.esp&&opts.skeleton,opts.range);
                const auto now=Seconds();const double sampleGap=now-last;
                if(seed&&seed->valid&&motionStatus!=frame.status){motionStatus=frame.status;Log("Motion: %s",motionStatus.c_str());}
                if((rosterOverdue||frame.resetVisual||frame.identityRejects||frame.lifeRejects)&&now-lastRescan>=2){rescan=true;lastRescan=now;}
                const auto count=frame.players.size();const bool fresh=frame.valid;
                if(fresh)lastGoodRead=now;
                const bool report=now-lastReport>=15;
                const auto namedCount=report?std::count_if(frame.players.begin(),frame.players.end(),[](const auto& p){return !p.name.empty();}):0;
                const auto healthCount=report?std::count_if(frame.players.begin(),frame.players.end(),[](const auto& p){return p.health>=0;}):0;
                motion.Push(std::move(frame),now);
                // Publish a smoothed successful-capture rate: one failed frame
                // must not zero the display, and cycle time includes cooldown.
                if(fresh){const double inst=std::min(60.,1/std::max(.001,now-last));readHzEma=readHzEma>0?readHzEma*.8+inst*.2:inst;}
                // Publish one immutable snapshot; the render loop copies only the pointer.
                {std::lock_guard lock(stateMutex);history=std::make_shared<const Wardogs::VisualMotion>(motion);readHz=float(readHzEma);}
                if(report){
                    Log("Reader: %.1f Hz | fresh players %zu | discovery %.0f ms | scatter batches %d / descriptors %d / bytes %zu / misses %d",
                        readHzEma,count,cost,memory.batches,memory.descriptors,memory.bytes,memory.failures);
                    Log("Metadata: names %zu/%zu | verified health %zu/%zu",std::size_t(namedCount),count,std::size_t(healthCount),count);
                    lastReport=now;
                }
                last=now;
                const auto elapsed=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
                // Waiting behind discovery already gives the device a motion idle gap.
                // Partial actor reads must not slow all otherwise valid players.
                const double activeMs=std::max(0.,elapsed-memory.waitMs);
                const bool transportHealthy=fresh&&memory.transferFailures==0;
                const double cooldown=std::max(0.,Wardogs::MotionCooldownMs(activeMs,transportHealthy)-memory.waitMs);
                if((elapsed>150||sampleGap>0.25||memory.transferFailures)&&now-lastStallReport>=5){
                    Log("Motion stall: cycle %.0f ms | transfer wait %.0f ms | DMA %.0f ms | transport errors %d | field misses %d | players %zu | descriptors %d | bytes %zu",
                        elapsed,memory.waitMs,memory.transferMs,memory.transferFailures,memory.failures,count,memory.descriptors,memory.bytes);
                    lastStallReport=now;
                }
                const auto idle=std::chrono::duration<double,std::milli>(std::max(1000./30-elapsed,cooldown));
                const auto deadline=Clock::now()+idle;
                while(running&&Clock::now()<deadline)std::this_thread::sleep_until(std::min(deadline,Clock::now()+std::chrono::duration<double,std::milli>(5)));
            }
        }
        processReady=false;mapThread.request_stop();slow.request_stop();mapThread.join();slow.join();
        {std::lock_guard lock(stateMutex);discovery.reset();history=std::make_shared<const Wardogs::VisualMotion>();readHz=0;}
        Dma::pid=0;
    }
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
    struct CloseVmm {~CloseVmm(){VMMDLL_Close(Dma::vmm);Dma::vmm=nullptr;Dma::pid=0;Log("DMA handle closed.");}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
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
        if(anchors.worldPointer)Log("GWorld: %s (0x%llX, class '%s')",anchors.world?"OK":"UNEXPECTED",
            static_cast<unsigned long long>(anchors.worldPointer),anchors.worldClass.c_str());
        else Log("GWorld: not loaded (main menu or lobby; re-check in a match)");
        if(anchors.enginePointer)Log("GEngine: %s (0x%llX, class '%s')",anchors.engine?"OK":"UNEXPECTED",
            static_cast<unsigned long long>(anchors.enginePointer),anchors.engineClass.c_str());
        else Log("GEngine: null or unreadable");
        if(!anchors.Ok()){Log("FAIL: core anchors unusable; try --objects=0x... or re-derive GObjects/GNames.");return 1;}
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
    struct CloseVmm {~CloseVmm(){VMMDLL_Close(Dma::vmm);Dma::vmm=nullptr;Dma::pid=0;Log("DMA handle closed.");}} close;
    std::uint64_t base{};
    for(int tries=0;running&&tries<300&&!base;++tries){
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
    double lastProgress=Seconds();
    auto progress=[&](int percent){
        if(Seconds()-lastProgress>=3){Log("  ...scanning (%d%%)",percent);lastProgress=Seconds();}
    };
    auto log=[&](const std::string& line){Log("%s",line.c_str());};
    const auto result=Wardogs::Anchors::FindAnchors(reader,base,gnamesHint,log,progress);
    if(!result.gnames||!result.gobjects){Log("FAIL: anchor discovery incomplete; see lines above.");return 1;}
    Log("=== Suggested anchors ===");
    Log("  GNames   = 0x%llX",static_cast<unsigned long long>(result.gnames));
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
     file<<"inline constexpr std::uint64_t GNames = 0x"<<std::hex<<std::uppercase<<result.gnames<<";\n";
     file<<"// MapProbe.h: inline constexpr std::uint64_t ObjectsRva = 0x"<<result.gobjects<<";\n";
     for(auto rva:result.gworld)file<<"inline constexpr std::uint64_t GWorld = 0x"<<rva<<"; // controller chain verified\n";
     for(auto rva:result.gengine)file<<"inline constexpr std::uint64_t GEngine = 0x"<<rva<<"; // game instance chain verified\n";}
    Log("Wrote %ls",path.c_str());
    Log("Next: update src/Offsets.h + MapProbe.h, rebuild, then run --verify-anchors and --dump-offsets.");
    return 0;
}
static ComPtr<ID3D11Device> device;
static ComPtr<ID3D11DeviceContext> context;
static ComPtr<IDXGISwapChain> swap;
static ComPtr<ID3D11RenderTargetView> target;
static bool menu=true,expandColorsTest=false;
static RECT menuBounds{},colorPopupBounds{};
static constexpr LONG_PTR OverlayStyle=WS_EX_TOPMOST|WS_EX_LAYERED|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE;
static bool InsideMenu(HWND window,POINT point){
    ScreenToClient(window,&point);return menu&&(PtInRect(&menuBounds,point)||PtInRect(&colorPopupBounds,point));
}
static void UpdateMousePassthrough(HWND window,const POINT* testPoint=nullptr){
    POINT point{};if(testPoint)point=*testPoint;else GetCursorPos(&point);
    const bool interact=menu&&(InsideMenu(window,point)||GetCapture()==window);
    const auto desired=OverlayStyle|(interact?0:WS_EX_TRANSPARENT);
    if(GetWindowLongPtrW(window,GWL_EXSTYLE)!=desired)SetWindowLongPtrW(window,GWL_EXSTYLE,desired);
}
static void MenuVisible(HWND window,bool visible){
    menu=visible;UpdateMousePassthrough(window);
    Log("Menu %s",menu?"shown":"hidden");
}
static void UpdateTaskSwitch(HWND window){
    const bool systemKey=((GetAsyncKeyState(VK_LWIN)|GetAsyncKeyState(VK_RWIN))&0x8000)!=0||
        ((GetAsyncKeyState(VK_MENU)&0x8000)&&(GetAsyncKeyState(VK_TAB)&0x8000));
    const auto foreground=GetForegroundWindow();
    const bool consoleFocused=GetConsoleWindow()&&foreground==GetConsoleWindow();
    const bool hide=systemKey||consoleFocused||!processReady.load();
    if(hide&&IsWindowVisible(window))ShowWindow(window,SW_HIDE);
    else if(!hide&&!IsWindowVisible(window))ShowWindow(window,SW_SHOWNOACTIVATE);
}
static bool GraphicsError(HRESULT hr,const char* operation){
    if(SUCCEEDED(hr))return false;Log("ERROR: %s failed (HRESULT 0x%08lX)",operation,static_cast<unsigned long>(hr));return true;
}
static bool CreateGraphics(HWND window,UINT width,UINT height){
    // Original renderer's normal HWND swap chain, BGRA format and layered window.
    DXGI_SWAP_CHAIN_DESC desc{};desc.BufferCount=2;desc.BufferDesc.Width=width;desc.BufferDesc.Height=height;
    desc.BufferDesc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.OutputWindow=window;desc.SampleDesc.Count=1;desc.Windowed=TRUE;desc.SwapEffect=DXGI_SWAP_EFFECT_DISCARD;
    auto hr=D3D11CreateDeviceAndSwapChain(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&desc,&swap,&device,nullptr,&context);
    if(FAILED(hr)){
        Log("Hardware renderer failed (0x%08lX); trying WARP.",static_cast<unsigned long>(hr));
        hr=D3D11CreateDeviceAndSwapChain(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&desc,&swap,&device,nullptr,&context);
    }
    if(GraphicsError(hr,"Original-style D3D11 swap chain"))return false;
    MARGINS margins{-1};DwmExtendFrameIntoClientArea(window,&margins);
    // Exact black is transparent; use the actual clear color (not the old typo '25').
    if(!SetLayeredWindowAttributes(window,RGB(0,0,0),255,LWA_COLORKEY)){
        Log("ERROR: layered transparency failed: Windows %lu",GetLastError());return false;
    }
    Log("Original-style layered HWND overlay ready (%u x %u).",width,height);return true;
}
static bool CreateTarget(){ComPtr<ID3D11Texture2D> texture;return SUCCEEDED(swap->GetBuffer(0,IID_PPV_ARGS(&texture)))&&SUCCEEDED(device->CreateRenderTargetView(texture.Get(),nullptr,&target));}
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND,UINT,WPARAM,LPARAM);
static LRESULT CALLBACK WindowProc(HWND window,UINT message,WPARAM w,LPARAM l){
    if(message==WM_NCHITTEST){POINT point{static_cast<short>(LOWORD(l)),static_cast<short>(HIWORD(l))};if(!InsideMenu(window,point))return HTTRANSPARENT;}
    if(message==WM_MOUSEACTIVATE)return MA_NOACTIVATE;
    if(ImGui::GetCurrentContext()&&menu&&ImGui_ImplWin32_WndProcHandler(window,message,w,l))return 1;
    if(message==WM_SIZE&&swap&&w!=SIZE_MINIMIZED){context->OMSetRenderTargets(0,nullptr,nullptr);target.Reset();
        if(GraphicsError(swap->ResizeBuffers(0,LOWORD(l),HIWORD(l),DXGI_FORMAT_UNKNOWN,0),"Resize")||!CreateTarget())running=false;return 0;}
    if(message==WM_ERASEBKGND)return 1;
    if(message==WM_DESTROY){running=false;PostQuitMessage(0);return 0;}
    return DefWindowProcW(window,message,w,l);
}
static bool Project(const Wardogs::ProjectionContext& projection,Wardogs::Vector v,ImVec2& out){
    double x{},y{};if(!projection.Project(v,x,y))return false;out={float(x),float(y)};return true;
}
static ImU32 PackedColor(ImVec4 color){
    auto packed=ImGui::ColorConvertFloat4ToU32(color);
    // Exact black is the layered-window transparency key. Keep black outlines visible.
    if((packed&0x00FFFFFF)==0&&(packed&0xFF000000))packed|=0x00010101;
    return packed;
}
static ImVec4 Blend(ImVec4 a,ImVec4 b,float t){return {a.x+(b.x-a.x)*t,a.y+(b.y-a.y)*t,a.z+(b.z-a.z)*t,a.w+(b.w-a.w)*t};}
static void ClearLabel(ImDrawList* draw,ImVec2 centerTop,const char* text,ImU32 foreground,ImU32 outline,float size,bool compact=false){
    auto font=ImGui::GetFont();const auto extent=font->CalcTextSizeA(size,FLT_MAX,0,text);
    const ImVec2 origin{std::round(centerTop.x-extent.x*.5f),std::round(centerTop.y)};
    // Compact style: one background rectangle plus a single text pass instead
    // of eight outline passes — much cheaper with many labels on screen.
    if(compact){
        draw->AddRectFilled({origin.x-3,origin.y-1},{origin.x+extent.x+3,origin.y+extent.y+1},outline);
        draw->AddText(font,size,origin,foreground,text);return;
    }
    const ImVec2 offsets[]={{-1,0},{1,0},{0,-1},{0,1},{-1,-1},{1,-1},{-1,1},{1,1}};
    for(auto offset:offsets)draw->AddText(font,size,{origin.x+offset.x,origin.y+offset.y},outline,text);
    draw->AddText(font,size,origin,foreground,text);
}
static bool DrawMap(const Wardogs::Frame& frame,const Settings& opts,float width,float height){
    if(!opts.map)return false;
    Wardogs::MapOverlay::View map;
    {std::lock_guard lock(stateMutex);map=mapView;}
    if(map.world!=frame.world||Seconds()-map.sampledAt>.25||!map.Layout(width,height))return false;
    auto draw=ImGui::GetBackgroundDrawList();
    draw->PushClipRect({float(map.left),float(map.top)},{float(map.left+map.width),float(map.top+map.height)},true);
    for(const auto& p:frame.players){
        if(p.pawn==frame.local.pawn||p.dead||(!opts.downed&&p.downed)||!p.position.Valid()||
            (p.position-frame.local.position).Length()>opts.mapRange*100.)continue;
        double x{},y{};if(!map.Project(p.position,x,y))continue;
        int slot=MapUnknown;if(p.team>=0&&p.team<3)slot=MapLonestar+p.team;
        const ImVec2 point{float(x),float(y)};
        draw->AddCircleFilled(point,5.5f,PackedColor(opts.colors[OutlineColor]),12);
        draw->AddCircleFilled(point,3.5f,PackedColor(opts.colors[slot]),12);
    }
    draw->PopClipRect();return true;
}
static void Draw(const Wardogs::Frame& frame,const Settings& opts,float width,float height){
    if(!opts.esp||!frame.valid)return;
    if(DrawMap(frame,opts,width,height))return;
    const Wardogs::ProjectionContext projection(frame.camera,width,height);
    auto draw=ImGui::GetBackgroundDrawList();
    const float scale=std::clamp(height/1080.f,1.f,1.5f),labelSize=18.f*scale;
    constexpr int edges[][2]={{0,1},{1,2},{2,3},{3,4},{4,5},{5,6},{6,7},{7,8},{8,9},{3,10},{10,11},{11,12},{12,13},{5,14},{14,15},{15,16},{16,17},{3,18},{18,19},{19,20},{20,21}};
    for(const auto& p:frame.players){
        if(p.dead||(!opts.downed&&p.downed))continue;
        if(opts.team&&Wardogs::TeamRelation(frame.local,p)!=Wardogs::Relation::Enemy)continue;
        const float meters=float((p.position-frame.local.position).Length()/100.);
        if(!std::isfinite(meters))continue;
        auto color=[&](ColorSlot slot){return PackedColor(opts.colors[p.downed?DownedColor:slot]);};
        const auto outline=PackedColor(opts.colors[OutlineColor]);
        ImVec2 root;bool projected=Project(projection,p.position,root);
        const bool visible=projected&&root.x>=0&&root.x<width&&root.y>=0&&root.y<height;
        if(opts.indicator&&!visible&&meters<=opts.indicatorRange){
            const auto delta=p.position-frame.camera.location;const double yaw=frame.camera.rotation.y*3.141592653589793/180.;
            const double angle=std::atan2(delta.y,delta.x)-yaw;
            const float dx=float(std::sin(angle)),dy=float(-std::cos(angle));
            const float radius=std::min(width,height)*.38f;ImVec2 c{width*.5f+dx*radius,height*.5f+dy*radius};
            const ImVec2 tip{c.x+dx*16*scale,c.y+dy*16*scale};
            const ImVec2 baseA{c.x-dx*11*scale-dy*10*scale,c.y-dy*11*scale+dx*10*scale};
            const ImVec2 baseB{c.x-dx*11*scale+dy*10*scale,c.y-dy*11*scale-dx*10*scale};
            draw->AddTriangleFilled(tip,baseA,baseB,color(IndicatorColor));
            draw->AddTriangle(tip,baseA,baseB,outline,2.f*scale);
            char label[24];std::snprintf(label,sizeof(label),"%.0f m",meters);
            const float labelY=std::min({tip.y,baseA.y,baseB.y})-labelSize-7.f*scale;
            ClearLabel(draw,{c.x,labelY},label,color(DistanceColor),outline,labelSize,opts.compactLabels);
        }
        if(meters>opts.range)continue;
        if(opts.skeleton)for(auto& edge:edges){
            if(!p.boneValid[edge[0]]||!p.boneValid[edge[1]])continue;
            double ax{},ay{},bx{},by{};
            if(projection.ProjectSegment(p.bones[edge[0]],p.bones[edge[1]],ax,ay,bx,by)){
                const ImVec2 a{float(ax),float(ay)},b{float(bx),float(by)};
                draw->AddLine(a,b,outline,4.f*scale);draw->AddLine(a,b,color(BoneColor),2.f*scale);
            }
        }
        auto head=p.position+Wardogs::Vector{0,0,p.downed?38.:90.};auto foot=p.position-Wardogs::Vector{0,0,p.downed?38.:90.};
        if(p.boneValid[0])head=p.bones[0];
        if(p.boneValid[8]&&p.boneValid[16]){foot=(p.bones[8]+p.bones[16])*.5;foot.z=std::min(p.bones[8].z,p.bones[16].z);}
        double tx{},ty{},bx{},by{};
        if(!projection.ProjectSegment(head,foot,tx,ty,bx,by,false))continue;
        const float rawHeight=float(std::abs(by-ty));if(rawHeight<2)continue;
        const float center=float((tx+bx)*.5);
        float left=center-rawHeight*.275f,right=center+rawHeight*.275f;
        float y=float(std::min(ty,by)),end=float(std::max(ty,by));
        if(right<0||left>width||end<0||y>height)continue;
        left=std::clamp(left,0.f,width);right=std::clamp(right,0.f,width);
        y=std::clamp(y,0.f,height);end=std::clamp(end,0.f,height);
        const float h=end-y;const ImVec2 top{std::clamp(center,40.f,width-40.f),y};
        const float below=std::min(end+5*scale,height-2*labelSize-10*scale);
        const float above=std::max(y-labelSize-5*scale,labelSize+5*scale);
        if(opts.box){draw->AddRect({left,y},{right,end},outline,0,0,3);draw->AddRect({left,y},{right,end},color(BoxColor),0,0,1);}
        if(opts.distance){char label[24];std::snprintf(label,sizeof(label),"%.0f m",meters);ClearLabel(draw,{top.x,below},label,color(DistanceColor),outline,labelSize,opts.compactLabels);}
        const bool hasWeapon=opts.weapon&&!p.weapon.empty();
        if(opts.names&&!p.name.empty())ClearLabel(draw,{top.x,above-(hasWeapon?labelSize+3*scale:0)},p.name.c_str(),color(NameColor),outline,labelSize,opts.compactLabels);
        if(hasWeapon)ClearLabel(draw,{top.x,above},p.weapon.c_str(),PackedColor(opts.colors[WeaponOther+int(p.weaponKind)]),outline,labelSize,opts.compactLabels);
        if(opts.playerValue&&std::isfinite(p.playerValue)&&p.playerValue>=0){
            char value[48];std::snprintf(value,sizeof(value),"$%.0f",p.playerValue);
            ClearLabel(draw,{top.x,below+(opts.distance?labelSize+3*scale:0)},value,color(ValueColor),outline,labelSize,opts.compactLabels);
        }
        if(opts.health&&p.health>=0){
            const float hp=std::clamp(p.health/100.f,0.f,1.f);const ImU32 hc=PackedColor(hp>.5f?Blend(opts.colors[HealthMid],opts.colors[HealthHigh],(hp-.5f)*2):Blend(opts.colors[HealthLow],opts.colors[HealthMid],hp*2));
            const float barHeight=std::max(h,24.f*scale),barTop=(y+end-barHeight)*.5f,barBottom=barTop+barHeight;
            draw->AddRectFilled({left-10*scale,barTop-scale},{left-3*scale,barBottom+scale},outline);
            draw->AddRectFilled({left-9*scale,barBottom-barHeight*hp},{left-4*scale,barBottom},hc);
        }

    }
}
static void DrawRadar(const Wardogs::Frame* frame,const Settings& opts,float width,float height){
    if(!opts.radar)return;
    const float size=std::min(float(opts.radarSize),std::min(width-48.f,height-100.f));
    if(size<100)return;
    const float radius=size*.5f,plotRadius=radius-7.f;
    const ImVec2 center{24.f+radius,48.f+radius};
    auto draw=ImGui::GetBackgroundDrawList();
    const auto border=IM_COL32(117,149,176,230),grid=IM_COL32(117,149,176,95);
    draw->AddText({24,24},IM_COL32(225,235,245,255),"RADAR");
    draw->AddCircleFilled(center,radius,IM_COL32(12,19,29,245),96);
    draw->AddCircle(center,radius,border,96,1.5f);
    draw->AddCircle(center,plotRadius*.5f,grid,64);
    draw->AddLine({center.x-plotRadius,center.y},{center.x+plotRadius,center.y},grid);
    draw->AddLine({center.x,center.y-plotRadius},{center.x,center.y+plotRadius},grid);
    const bool ready=frame&&frame->valid&&frame->local.position.Valid()&&std::isfinite(frame->camera.rotation.y);
    if(ready){
        const Wardogs::Radar::Projection projection(frame->local.position,frame->camera.rotation.y,opts.radarRange);
        for(const auto& player:frame->players){
            if(!Wardogs::Radar::Visible(*frame,player,opts.radarDowned))continue;
            double x{},y{};if(!projection.Project(player.position,x,y))continue;
            const ImVec2 point{center.x+float(x)*plotRadius,center.y+float(y)*plotRadius};
            draw->AddCircleFilled(point,5.f,IM_COL32(1,1,1,255),12);
            draw->AddCircleFilled(point,3.5f,player.downed?PackedColor(opts.colors[DownedColor]):IM_COL32(255,95,105,255),12);
        }
        // Fixed up-pointing arrow: the plot rotates with the selected frame's yaw.
        draw->AddTriangleFilled({center.x,center.y-8},{center.x-5,center.y+5},{center.x+5,center.y+5},IM_COL32(105,220,255,255));
    }
    char label[64];
    if(ready)std::snprintf(label,sizeof(label),"%d m / %s",opts.radarRange,opts.radarSmoothing?"Smoothed":"Latest");
    else std::snprintf(label,sizeof(label),"Waiting for position");
    draw->AddText({24,center.y+radius+8},IM_COL32(225,235,245,255),label);
}
static bool Menu(const std::string& message,float hz){
    if(!menu)return false;bool changed=false;Settings edit=GetSettings();
    ImGui::SetNextWindowSizeConstraints({430,0},{430,std::max(300.f,ImGui::GetIO().DisplaySize.y-60)});
    ImGui::SetNextWindowSize({430,0},ImGuiCond_Always);
    const float menuX=edit.radar?std::min(float(edit.radarSize+48),std::max(30.f,ImGui::GetIO().DisplaySize.x-450.f)):30.f;
    ImGui::SetNextWindowPos({menuX,30},ImGuiCond_FirstUseEver);
    ImGui::Begin("WARDOGS LITE",nullptr,ImGuiWindowFlags_NoCollapse|ImGuiWindowFlags_AlwaysAutoResize);
    ImGui::TextColored({.35f,.85f,1.f,1.f},"WARDOGS / LITE");
    ImGui::TextDisabled("Player visuals    |    Settings save automatically");
    colorPopupBounds={};
    if(ImGui::BeginTabBar("SettingsTabs")){
    if(ImGui::BeginTabItem("ESP")){
    ImGui::Spacing();changed|=ImGui::Checkbox("Enable ESP",&edit.esp);ImGui::SeparatorText("Player visuals");
    changed|=ImGui::Checkbox("Black background",&edit.blackBackground);
    changed|=ImGui::Checkbox("Box",&edit.box);ImGui::SameLine(215);changed|=ImGui::Checkbox("Skeleton",&edit.skeleton);
    changed|=ImGui::Checkbox("Distance",&edit.distance);ImGui::SameLine(215);changed|=ImGui::Checkbox("Team check",&edit.team);
    changed|=ImGui::Checkbox("Player names",&edit.names);
    changed|=ImGui::Checkbox("Compact labels (faster)",&edit.compactLabels);
    changed|=ImGui::Checkbox("Current weapon",&edit.weapon);
    changed|=ImGui::Checkbox("M map markers (experimental)",&edit.map);
    if(edit.map){
        changed|=ImGui::SliderInt("Map player range",&edit.mapRange,1,1000,"%d m",ImGuiSliderFlags_AlwaysClamp);
        ImGui::TextDisabled("Map discovery is cached for this session.");
        std::string text;{std::lock_guard lock(stateMutex);text=mapStatus;}
        ImGui::TextWrapped("%s",text.c_str());
        if(ImGui::Button("Rescan map objects"))mapRescan=true;
    }
    ImGui::BeginDisabled(!Wardogs::PlayerValueAvailable);
    changed|=ImGui::Checkbox("Player value",&edit.playerValue);
    ImGui::EndDisabled();
    if(!Wardogs::PlayerValueAvailable)ImGui::TextDisabled("Player value: inventory pricing not verified yet.");
    changed|=ImGui::Checkbox("Show downed players",&edit.downed);
    changed|=ImGui::SliderInt("Player range",&edit.range,1,1000,"%d m",ImGuiSliderFlags_AlwaysClamp);
    changed|=ImGui::Checkbox("Indicator",&edit.indicator);
    changed|=ImGui::SliderInt("Indicator range",&edit.indicatorRange,50,1000,"%d m",ImGuiSliderFlags_AlwaysClamp);
    changed|=ImGui::Checkbox("Health bar",&edit.health);
    if(!Wardogs::Offsets::CurrentHealthVerified)ImGui::TextDisabled("Live health unavailable for build 516586.");
    ImGui::EndTabItem();
    }
    if(ImGui::BeginTabItem("Radar")){
        changed|=ImGui::Checkbox("Enable radar",&edit.radar);
        changed|=ImGui::Checkbox("Smooth radar movement",&edit.radarSmoothing);
        ImGui::TextWrapped(edit.radarSmoothing?"Smooth movement adds some delay.":"Latest readings respond sooner but may look stepped.");
        changed|=ImGui::SliderInt("Radar range",&edit.radarRange,10,1000,"%d m",ImGuiSliderFlags_AlwaysClamp);
        changed|=ImGui::SliderInt("Radar size",&edit.radarSize,160,400,"%d px",ImGuiSliderFlags_AlwaysClamp);
        changed|=ImGui::Checkbox("Show downed enemies",&edit.radarDowned);
        ImGui::TextWrapped("Top follows your camera. Range is horizontal distance. Only confirmed enemies are shown.");
        ImGui::EndTabItem();
    }
    if(ImGui::BeginTabItem("Customize",nullptr,expandColorsTest?ImGuiTabItemFlags_SetSelected:0)){
        ImGui::TextDisabled("Click a color square to edit. Changes save automatically.");
        ImGui::BeginChild("ColorRows",{0,std::min(390.f,std::max(180.f,ImGui::GetIO().DisplaySize.y-350))});
        if(ImGui::BeginTable("Colors",2,ImGuiTableFlags_SizingStretchProp|ImGuiTableFlags_RowBg)){
            ImGui::TableSetupColumn("Element",ImGuiTableColumnFlags_WidthStretch);
            ImGui::TableSetupColumn("Color",ImGuiTableColumnFlags_WidthFixed,48);
            for(int i=0;i<ColorCount;++i){
                ImGui::PushID(i);ImGui::TableNextRow();ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();ImGui::TextUnformatted(colorLabels[i]);ImGui::TableNextColumn();
                if(ImGui::ColorButton("##Swatch",edit.colors[i],ImGuiColorEditFlags_AlphaPreviewHalf,{36,23}))ImGui::OpenPopup("ColorEditor");
                if(ImGui::BeginPopup("ColorEditor")){
                    ImGui::TextUnformatted(colorLabels[i]);ImGui::SetNextItemWidth(230);
                    changed|=ImGui::ColorPicker4("##Picker",&edit.colors[i].x,ImGuiColorEditFlags_PickerHueWheel|ImGuiColorEditFlags_DisplayHex|ImGuiColorEditFlags_NoSidePreview|ImGuiColorEditFlags_NoOptions);
                    if(ImGui::Button("Reset this color")){edit.colors[i]=Settings{}.colors[i];changed=true;}
                    const auto pos=ImGui::GetWindowPos(),size=ImGui::GetWindowSize();
                    colorPopupBounds={LONG(pos.x),LONG(pos.y),LONG(pos.x+size.x),LONG(pos.y+size.y)};
                    ImGui::EndPopup();
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::EndChild();
        if(ImGui::Button("Reset all colors")){edit.colors=Settings{}.colors;changed=true;}
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
    }
    ImGui::SeparatorText("Connection & performance");ImGui::PushTextWrapPos(400);ImGui::TextUnformatted(message.c_str());ImGui::PopTextWrapPos();
    ImGui::Text("Draw %.0f FPS | Read %.1f Hz",ImGui::GetIO().Framerate,hz);
    ImGui::TextDisabled("DELETE: show / hide menu    END: exit");
    if(ImGui::Button("Exit application",{ -1,32 }))running=false;
    const auto position=ImGui::GetWindowPos(),size=ImGui::GetWindowSize();
    menuBounds={LONG(position.x),LONG(position.y),LONG(position.x+size.x),LONG(position.y+size.y)};
    ImGui::End();
    if(changed){std::lock_guard lock(stateMutex);if(edit.skeleton!=settings.skeleton||edit.range>settings.range||edit.esp!=settings.esp||edit.radar!=settings.radar||edit.names!=settings.names||edit.weapon!=settings.weapon)rescan=true;settings=edit;}
    return changed;
}
static Wardogs::Frame TestFrame(double time){
    Wardogs::Frame f;f.valid=true;f.world=1;f.local.pawn=1;f.local.factionId=1;f.camera.fov=90;
    for(int i=0;i<100;++i){
        Wardogs::Player p;p.pawn=100+i;p.state=300+i;p.mesh=500+i;p.factionId=2;p.health=75;p.downed=i%9==0;p.name="Player "+std::to_string(i+1);
        p.position={1500.+(i/10)*250,(i%10-4.5)*200+std::sin(time)*50,0};p.hasBones=true;p.boneValid.fill(true);
        const Wardogs::Vector pose[22]={{0,0,90},{0,0,75},{0,0,60},{0,0,45},{0,0,25},{0,0,5},{0,-12,0},{0,-12,-40},{0,-12,-85},{10,-12,-90},{0,-18,50},{0,-35,30},{0,-45,10},{0,-48,5},{0,12,0},{0,12,-40},{0,12,-85},{10,12,-90},{0,18,50},{0,35,30},{0,45,10},{0,48,5}};
        for(int b=0;b<22;++b)p.bones[b]=p.position+pose[b];f.players.push_back(std::move(p));
    }return f;
}
static bool MotionTest(){
    Wardogs::VisualMotion motion;Wardogs::PlaybackClock clock;double previous=-1;int advances=0;
    for(int tick=0;tick<960;++tick){
        const double now=30+tick/120.;
        if(tick%36==0){auto f=TestFrame(0);double y=(now-30)*100;f.camera.location.y=y;for(auto& p:f.players){p.position.y+=y;for(auto& b:p.bones)b.y+=y;}motion.Push(std::move(f),now);}
        auto target=clock.Advance(now,motion.Delay(.025,true),1,1);auto f=motion.SampleAt(now,.025,true,target);
        if(tick<240)continue;if(!f.valid||f.players.size()!=100)return false;
        const auto& p=f.players[0];double x{},y{};if(!Wardogs::Project(f.camera,p.position,1920,1080,x,y)||std::abs(x-384)>1e-5)return false;
        if(previous>=0){double delta=f.camera.location.y-previous;if(delta<=.01||delta>=2)return false;++advances;}previous=f.camera.location.y;
    }return advances==719;
}
static bool CapturePng(const std::filesystem::path& path,bool opaque=false){
    ComPtr<ID3D11Texture2D> back,stage;if(FAILED(swap->GetBuffer(0,IID_PPV_ARGS(&back))))return false;
    D3D11_TEXTURE2D_DESC desc;back->GetDesc(&desc);desc.Usage=D3D11_USAGE_STAGING;desc.BindFlags=0;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;desc.MiscFlags=0;
    if(FAILED(device->CreateTexture2D(&desc,nullptr,&stage)))return false;context->CopyResource(stage.Get(),back.Get());
    D3D11_MAPPED_SUBRESOURCE mapped;if(FAILED(context->Map(stage.Get(),0,D3D11_MAP_READ,0,&mapped)))return false;
    std::vector<BYTE> pixels(desc.Width*desc.Height*4);
    for(UINT y=0;y<desc.Height;++y)std::memcpy(pixels.data()+y*desc.Width*4,static_cast<BYTE*>(mapped.pData)+y*mapped.RowPitch,desc.Width*4);
    context->Unmap(stage.Get(),0);
    // The swap chain is BGRA with premultiplied alpha. Verify an untouched corner.
    if(pixels[0]!=0||pixels[1]!=0||pixels[2]!=0||pixels[3]!=(opaque?255:0)){Log("ERROR: overlay background pixel differs from selected mode");return false;}
    Log("PASS: background pixel matches %s mode.",opaque?"black":"transparent");
    ComPtr<IWICImagingFactory> factory;ComPtr<IWICStream> stream;ComPtr<IWICBitmapEncoder> encoder;ComPtr<IWICBitmapFrameEncode> frame;
    if(FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&factory)))||FAILED(factory->CreateStream(&stream))||FAILED(stream->InitializeFromFilename(path.c_str(),GENERIC_WRITE))||FAILED(factory->CreateEncoder(GUID_ContainerFormatPng,nullptr,&encoder))||FAILED(encoder->Initialize(stream.Get(),WICBitmapEncoderNoCache))||FAILED(encoder->CreateNewFrame(&frame,nullptr))||FAILED(frame->Initialize(nullptr))||FAILED(frame->SetSize(desc.Width,desc.Height)))return false;
    auto format=GUID_WICPixelFormat32bppBGRA;if(FAILED(frame->SetPixelFormat(&format)))return false;
    return SUCCEEDED(frame->WritePixels(desc.Height,desc.Width*4,UINT(pixels.size()),pixels.data()))&&SUCCEEDED(frame->Commit())&&SUCCEEDED(encoder->Commit());
}
int main(int argc,char** argv){
    // Linker dependent-load flags protect startup imports before main runs.
    // This policy covers subsequent bare-name library loads, including ImGui.
    if(!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)){
        Log("SECURITY ERROR: DLL search restriction failed (%lu).",GetLastError());return 1;
    }
    if(argc>1&&std::string_view(argv[1])=="--verify-runtime")return Runtime(true)?0:1;
    const bool radarTest=argc>1&&std::string_view(argv[1])=="--radar-test";
    const bool blackTest=argc>1&&std::string_view(argv[1])=="--black-overlay-test";
    const bool overlayTest=blackTest||(argc>1&&std::string_view(argv[1])=="--overlay-test");
    expandColorsTest=argc>1&&std::string_view(argv[1])=="--colors-test";
    const bool test=radarTest||overlayTest||expandColorsTest||(argc>1&&std::string_view(argv[1])=="--self-test");
    Log("Wardogs Lite starting. DELETE: menu | END: exit. Console output only; no log files.");
    const bool check=argc>1&&std::string_view(argv[1])=="--check-runtime";
    if(!test&&!Runtime()){
        if(!check)MessageBoxW(nullptr,L"A runtime library could not be loaded. See the console for the filename and Windows error.",L"Wardogs Lite",MB_ICONERROR);
        return 1;
    }
    if(check){Log("Runtime passed; DMA not opened.");return 0;}
    if(!test)PrepareConsole();
    if(argc>1&&std::string_view(argv[1])=="--check-dma"){
        auto handle=OpenDma();if(handle){VMMDLL_Close(handle);return 0;}return 1;
    }
    if(argc>1&&std::string_view(argv[1])=="--find-anchors") return AnchorsMode(argc,argv);
    if(argc>1&&(std::string_view(argv[1])=="--verify-anchors"||std::string_view(argv[1])=="--dump-offsets"))
        return DumpMode(std::string_view(argv[1])=="--dump-offsets",argc,argv);
    if(test){settings.blackBackground=blackTest;settings.radar=radarTest;}
    if(radarTest){settings.esp=false;menu=false;}
    if(test&&!MotionTest()){std::puts("Motion self-test failed");return 1;}
    wchar_t exe[MAX_PATH];GetModuleFileNameW(nullptr,exe,MAX_PATH);configPath=std::filesystem::path(exe).parent_path()/L"WardogsLite.ini";
    if(!test){SettingsFile(false);Log("Settings loaded. Connecting DMA and game before creating the overlay...");}
    std::thread worker;
    if(!test){
        worker=std::thread([]{try{Worker();}catch(const std::exception& e){Log("ERROR: reader stopped: %s",e.what());running=false;}});
        while(running&&!processReady){
            if(GetAsyncKeyState(VK_END)&0x8000)running=false;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        if(!running){worker.join();return 1;}
    }
    struct JoinWorker {std::thread& thread;~JoinWorker(){running=false;if(thread.joinable())thread.join();}} joinWorker{worker};
    CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);timeBeginPeriod(1);ImGui_ImplWin32_EnableDpiAwareness();
    WNDCLASSW wc{};wc.lpfnWndProc=WindowProc;wc.hInstance=GetModuleHandleW(nullptr);wc.lpszClassName=L"WardogsLiteOverlay";wc.hCursor=LoadCursor(nullptr,IDC_ARROW);RegisterClassW(&wc);
    int width=test?1280:GetSystemMetrics(SM_CXSCREEN),height=test?900:GetSystemMetrics(SM_CYSCREEN);
    HWND backdrop=nullptr;HBRUSH backdropBrush=nullptr;
    if(overlayTest){
        WNDCLASSW bg{};bg.lpfnWndProc=DefWindowProcW;bg.hInstance=wc.hInstance;bg.lpszClassName=L"LiteTestBackdrop";
        backdropBrush=CreateSolidBrush(RGB(37,83,129));bg.hbrBackground=backdropBrush;RegisterClassW(&bg);
        backdrop=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE,bg.lpszClassName,L"Overlay test backdrop",WS_POPUP,0,0,width,height,nullptr,nullptr,bg.hInstance,nullptr);
        ShowWindow(backdrop,SW_SHOWNOACTIVATE);UpdateWindow(backdrop);
    }
    HWND window=CreateWindowExW(OverlayStyle|WS_EX_TRANSPARENT,wc.lpszClassName,L"Wardogs Lite",WS_POPUP,0,0,width,height,nullptr,nullptr,wc.hInstance,nullptr);
    if(!window){Log("ERROR: overlay window creation failed, Windows error %lu",GetLastError());timeEndPeriod(1);CoUninitialize();return 1;}
    if(!CreateGraphics(window,width,height)||!CreateTarget()){
        MessageBoxW(window,L"Graphics initialization failed. See the console for details.",L"Wardogs Lite",MB_ICONERROR);
        DestroyWindow(window);timeEndPeriod(1);CoUninitialize();return 1;
    }
    ImGui::CreateContext();auto& io=ImGui::GetIO();io.IniFilename=nullptr;io.LogFilename=nullptr;
    ImGui::StyleColorsDark();auto& style=ImGui::GetStyle();
    style.WindowRounding=10;style.FrameRounding=4;style.WindowPadding={18,16};style.FramePadding={8,6};style.ItemSpacing={10,10};
    style.Colors[ImGuiCol_WindowBg]={.045f,.06f,.085f,.98f};style.Colors[ImGuiCol_CheckMark]={.25f,.8f,1.f,1.f};
    style.Colors[ImGuiCol_SliderGrab]={.25f,.8f,1.f,1.f};style.Colors[ImGuiCol_TitleBgActive]={.08f,.16f,.22f,1.f};
    wchar_t windowsDir[MAX_PATH];GetWindowsDirectoryW(windowsDir,MAX_PATH);
    auto font=std::filesystem::path(windowsDir)/L"Fonts"/L"segoeui.ttf";
    if(std::filesystem::exists(font))io.Fonts->AddFontFromFileTTF(font.string().c_str(),17.f);
    ImGui_ImplWin32_Init(window);ImGui_ImplDX11_Init(device.Get(),context.Get());
    ShowWindow(window,test&&!overlayTest?SW_HIDE:SW_SHOWNOACTIVATE);
    Log("Overlay running. Use borderless/windowed mode on the display containing this overlay.");
    Wardogs::PlaybackClock playback;double dirtyAt{},testStart=Seconds();int frames=0;bool captureOk=true;int backgroundMode=-1;
    Wardogs::Frame frame; // reused across rendered frames so SampleInto retains vector capacity
    while(running){
        auto start=Clock::now();MSG msg;while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);if(msg.message==WM_QUIT)running=false;}
        static bool deleteHeld=false,endHeld=false;
        if(!test){
            const bool del=(GetAsyncKeyState(VK_DELETE)&0x8000)!=0,end=(GetAsyncKeyState(VK_END)&0x8000)!=0;
            if(del&&!deleteHeld){MenuVisible(window,!menu);}
            if(end&&!endHeld)running=false;deleteHeld=del;endHeld=end;
        }
        if(blackTest&&frames==20)settings.blackBackground=false;
        if(blackTest&&frames==40)settings.blackBackground=true;
        if(overlayTest&&frames==20)MenuVisible(window,false);
        if(overlayTest&&frames==40)MenuVisible(window,true);
        if(!test)UpdateTaskSwitch(window);
        UpdateMousePassthrough(window);
        if(!running||!target)break;
        ImGui_ImplDX11_NewFrame();ImGui_ImplWin32_NewFrame();ImGui::NewFrame();
        std::shared_ptr<const Wardogs::VisualMotion> snapshots;std::string message;float hz{};
        {std::lock_guard lock(stateMutex);snapshots=history;message=status;hz=readHz;}
        const auto renderSettings=GetSettings();
        const double renderNow=Seconds();
        if(test){frame=TestFrame(Seconds()-testStart);message="Self-test: 100 synthetic players";hz=3.33f;}
        else {
            frame.valid=false; // SampleInto overwrites fully; keep capacity when idle
            auto [world,pawn]=snapshots->Identity();
            const auto targetTime=playback.Advance(renderNow,snapshots->Delay(.025,true),world,pawn);
            if(renderSettings.esp||(renderSettings.radar&&renderSettings.radarSmoothing))snapshots->SampleInto(frame,renderNow,.025,true,targetTime);
        }
        if(radarTest){
            frame.players.resize(8);frame.camera.rotation.y=45.;
            for(size_t i=0;i<frame.players.size();++i){
                const double angle=i*3.141592653589793/4.;
                frame.players[i].position={10000*std::cos(angle),10000*std::sin(angle),0};
                frame.players[i].downed=false;
            }
        }
        Draw(frame,renderSettings,io.DisplaySize.x,io.DisplaySize.y);
        const auto* radarFrame=(test||renderSettings.radarSmoothing)?&frame:snapshots->Latest(renderNow);
        DrawRadar(radarFrame,renderSettings,io.DisplaySize.x,io.DisplaySize.y);
        if(Menu(message,hz)&&!test)dirtyAt=Seconds();
        if(!test&&dirtyAt&&Seconds()-dirtyAt>1){std::lock_guard lock(stateMutex);SettingsFile(true);dirtyAt=0;}
        const bool blackBackground=GetSettings().blackBackground;
        if(backgroundMode!=int(blackBackground)){
            if(!SetLayeredWindowAttributes(window,RGB(0,0,0),255,blackBackground?LWA_ALPHA:LWA_COLORKEY)){
                Log("ERROR: cannot switch overlay background, Windows error %lu",GetLastError());captureOk=false;running=false;break;
            }
            backgroundMode=int(blackBackground);Log("Overlay background: %s",blackBackground?"black":"transparent");
        }
        ImGui::Render();const float clear[4]={0,0,0,blackBackground?1.f:0.f};context->OMSetRenderTargets(1,target.GetAddressOf(),nullptr);context->ClearRenderTargetView(target.Get(),clear);ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        if(test&&frames==59)captureOk=CapturePng(std::filesystem::temp_directory_path()/L"WardogsLite-self-test.png",blackBackground)&&captureOk;
        if(GraphicsError(swap->Present(1,0),"Present")){captureOk=false;running=false;}
        if(overlayTest&&(frames==19||frames==39||frames==59)){
            DwmFlush();HDC screen=GetDC(nullptr);
            auto outside=GetPixel(screen,10,10),inside=GetPixel(screen,60,150);ReleaseDC(nullptr,screen);
            const auto expectedBackground=blackBackground?RGB(0,0,0):RGB(37,83,129);
            const bool transparent=outside==expectedBackground;
            const bool menuCorrect=menu?inside!=expectedBackground:inside==expectedBackground;
            POINT outsidePoint{10,10},insidePoint{60,150};
            UpdateMousePassthrough(window,&outsidePoint);
            const bool clickThrough=WindowFromPoint(outsidePoint)!=window;
            UpdateMousePassthrough(window,&insidePoint);
            const bool menuHit=menu?WindowFromPoint(insidePoint)==window:WindowFromPoint(insidePoint)!=window;
            captureOk=captureOk&&clickThrough&&menuHit;
            Log("%s: desktop outside menu clickable; menu hit-testing correct",clickThrough&&menuHit?"PASS":"FAIL");
            captureOk=captureOk&&transparent&&menuCorrect;
            Log("%s: desktop background matches selected mode=%d, menu %s=%d",transparent&&menuCorrect?"PASS":"FAIL",transparent,menu?"visible":"hidden",menuCorrect);
            if(!transparent||!menuCorrect){
                // GetPixel reads the composed desktop: any unrelated topmost window
                // over the sample points, or composition lag, falsifies this check.
                // Record actual values and the occluding window so a failed run
                // identifies its environment instead of looking like a render defect.
                Log("Pixels: outside=%08lX inside=%08lX expected background=%08lX (COLORREF 0xBBGGRR)",
                    static_cast<unsigned long>(outside),static_cast<unsigned long>(inside),static_cast<unsigned long>(expectedBackground));
                if(const HWND top=WindowFromPoint(outsidePoint)){
                    wchar_t title[128]{},cls[64]{};GetWindowTextW(top,title,128);GetClassNameW(top,cls,64);
                    Log("Topmost window at outside point: '%ls' [%ls]%s",title,cls,
                        top==window?" (this overlay)":top==backdrop?" (test backdrop)":" (unrelated window)");
                }
            }
        }
        if(test&&++frames>=60)running=false;
        std::this_thread::sleep_until(start+std::chrono::duration<double>(1./120));
    }
    running=false;if(worker.joinable())worker.join();if(!test)SettingsFile(true);
    ImGui_ImplDX11_Shutdown();ImGui_ImplWin32_Shutdown();ImGui::DestroyContext();target.Reset();swap.Reset();context.Reset();device.Reset();DestroyWindow(window);UnregisterClassW(wc.lpszClassName,wc.hInstance);timeEndPeriod(1);CoUninitialize();
    if(backdrop){DestroyWindow(backdrop);UnregisterClassW(L"LiteTestBackdrop",wc.hInstance);DeleteObject(backdropBrush);}
    if(test)std::puts(captureOk?"PASS: 100-player motion, 719 continuous steps; UI/D3D capture; no DMA or settings files opened.":"UI capture failed");
    Log("Shutdown complete.");
    return captureOk?0:1;
}

