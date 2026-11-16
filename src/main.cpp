#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dcomp.h>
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
#include <numeric>
#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <functional>
#include <cstring>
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
enum ColorSlot {BoxColor,BoneColor,DistanceColor,NameColor,IndicatorColor,DownedColor,HealthHigh,HealthMid,HealthLow,OutlineColor,ValueColor,WeaponOther,WeaponSMG,WeaponPistol,WeaponSniper,WeaponMarksman,WeaponAssault,WeaponLMG,WeaponShotgun,WeaponLauncher,MapLonestar,MapValkyra,MapManticore,MapUnknown,SnaplineColor,GrenadeColor,ColorCount};
static const char* colorLabels[ColorCount]={"Box","Skeleton","Distance","Player names","Indicator","Downed players","Health - high","Health - medium","Health - low","Outline","Player value","Weapon - Other","Weapon - SMG","Weapon - Pistol","Weapon - Sniper","Weapon - Marksman","Weapon - Assault","Weapon - LMG","Weapon - Shotgun","Weapon - Launcher","Map - Lonestar","Map - Valkyra","Map - Manticore","Map - Unknown","Snaplines","Grenades"};
static const wchar_t* colorKeys[ColorCount]={L"Box",L"Skeleton",L"Distance",L"Names",L"Indicator",L"Downed",L"HealthHigh",L"HealthMid",L"HealthLow",L"Outline",L"PlayerValue",L"WeaponOther",L"WeaponSMG",L"WeaponPistol",L"WeaponSniper",L"WeaponMarksman",L"WeaponAssault",L"WeaponLMG",L"WeaponShotgun",L"WeaponLauncher",L"MapLonestar",L"MapValkyra",L"MapManticore",L"MapUnknown",L"Snaplines",L"Grenades"};
struct Settings {
    bool esp=true,box=true,skeleton=true,distance=true,team=true,downed=false,indicator=true,health=true,healthHideFull=false,grenades=true,grenadeRadar=true;
    bool names=true,weapon=false,playerValue=false,blackBackground=true,map=false,compactLabels=false;
    bool radar=true,radarSmoothing=true,radarDowned=false,snaplines=false;
    bool skeletonArms=true,skeletonHands=true,skeletonFeet=false;
    int radarRange=200,radarSize=240,radarX=0,radarY=0;
    int range=1000,indicatorRange=300,mapRange=1000,snaplineFreeZone=200;
    int motionHz=30;
    std::array<ImVec4,ColorCount> colors{{
        {.39f,.86f,1,1},{.39f,.86f,1,1},{1,1,1,1},{1,1,1,1},{.39f,.86f,1,1},{1,.72f,.25f,1},
        {.2f,.9f,.25f,1},{1,.85f,.1f,1},{1,.15f,.15f,1},{.008f,.008f,.008f,.9f},
        {.35f,1,.55f,1},{1,1,1,1},{.25f,.85f,1,1},{1,.85f,.35f,1},{1,.35f,.5f,1},{.8f,.55f,1,1},{.4f,1,.5f,1},{1,.6f,.2f,1},{.9f,.5f,.8f,1},{1,.3f,.2f,1}, {.15f,.6f,1,1},{1,.2f,.2f,1},{.15f,.9f,.3f,1},{.7f,.7f,.7f,1},{.39f,.86f,1.f,.75f},{1,.55f,.15f,1}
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
struct GrenadeBlip {Wardogs::Vector position;float fuse{};};
static std::shared_ptr<const std::vector<GrenadeBlip>> grenadeView=std::make_shared<const std::vector<GrenadeBlip>>();
static void GrenadeWorker(std::uint64_t base,std::stop_token stop);
static Settings GetSettings(){std::lock_guard lock(stateMutex);return settings;}
static std::mutex consoleMutex;
static void Log(const char* format,...){
    std::lock_guard lock(consoleMutex);SYSTEMTIME t;GetLocalTime(&t);
    // Tee everything to a session log so live-test console output survives
    // without shell redirection (truncated fresh each launch).
    static FILE* tee=[]{FILE* f=nullptr;return fopen_s(&f,"WardogsLite-console.log","w")==0?f:nullptr;}();
    std::printf("[%02u:%02u:%02u] ",t.wHour,t.wMinute,t.wSecond);
    va_list args;va_start(args,format);std::vprintf(format,args);va_end(args);std::puts("");std::fflush(stdout);
    if(tee){
        std::fprintf(tee,"[%02u:%02u:%02u] ",t.wHour,t.wMinute,t.wSecond);
        va_list args2;va_start(args2,format);std::vfprintf(tee,format,args2);va_end(args2);
        std::fputc('\n',tee);std::fflush(tee);
    }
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
    boolean(L"Indicator",settings.indicator);boolean(L"HealthBar",settings.health);boolean(L"HealthBarHideFull",settings.healthHideFull);boolean(L"PlayerNames",settings.names);boolean(L"CurrentWeapon",settings.weapon);boolean(L"PlayerValue",settings.playerValue);
    boolean(L"Grenades",settings.grenades);boolean(L"GrenadeRadar",settings.grenadeRadar);
    boolean(L"Radar",settings.radar);boolean(L"RadarSmoothing",settings.radarSmoothing);boolean(L"RadarDowned",settings.radarDowned);boolean(L"CompactLabels",settings.compactLabels);boolean(L"Snaplines",settings.snaplines);
    boolean(L"SkeletonArms",settings.skeletonArms);boolean(L"SkeletonHands",settings.skeletonHands);boolean(L"SkeletonFeet",settings.skeletonFeet);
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
    number(L"MapRange",settings.mapRange,1,1000);number(L"PlayerRange",settings.range,1,1000);number(L"IndicatorRange",settings.indicatorRange,50,1000);number(L"SnaplineFreeZone",settings.snaplineFreeZone,0,1000);number(L"MotionHz",settings.motionHz,10,60);
    number(L"RadarRange",settings.radarRange,10,1000);number(L"RadarSize",settings.radarSize,160,400);
    number(L"RadarX",settings.radarX,0,100);number(L"RadarY",settings.radarY,0,100);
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
    // The render thread issues small live camera reads through Dma::Transfer;
    // closing the device inside the same lock can never race one of them.
    struct CloseVmm {~CloseVmm(){Dma::Transfer(true,[&]{VMMDLL_Close(Dma::vmm);Dma::vmm=nullptr;Dma::pid=0;});Log("DMA handle closed.");}} close;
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
        std::jthread grenadeThread([base](std::stop_token stop){
            try{GrenadeWorker(base,stop);}catch(const std::exception& e){Log("Grenade reader stopped: %s",e.what());}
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
                const auto boneCount=report?std::count_if(frame.players.begin(),frame.players.end(),[](const auto& p){return p.boneValid[0];}):0;
                // Full-skeleton coverage: the head-only metric passes even when
                // limbs map wrong (both families share core indices), so count
                // players with most of the 22 slots valid as the limb-health signal.
                const auto fullBoneCount=report?std::count_if(frame.players.begin(),frame.players.end(),[](const auto& p){
                    return std::count(p.boneValid.begin(),p.boneValid.end(),true)>=18;}):0;
                const auto enemyCount=report?std::count_if(frame.players.begin(),frame.players.end(),[&](const auto& p){return Wardogs::TeamRelation(frame.local,p)==Wardogs::Relation::Enemy;}):0;
                const auto friendlyCount=report?std::count_if(frame.players.begin(),frame.players.end(),[&](const auto& p){return Wardogs::TeamRelation(frame.local,p)==Wardogs::Relation::Friendly;}):0;
                motion.Push(std::move(frame),now);
                // Publish a smoothed successful-capture rate: one failed frame
                // must not zero the display, and cycle time includes cooldown.
                if(fresh){const double inst=std::min(60.,1/std::max(.001,now-last));readHzEma=readHzEma>0?readHzEma*.8+inst*.2:inst;}
                // Publish one immutable snapshot; the render loop copies only the pointer.
                {std::lock_guard lock(stateMutex);history=std::make_shared<const Wardogs::VisualMotion>(motion);readHz=float(readHzEma);}
                if(report){
                    Log("Reader: %.1f Hz | fresh players %zu | discovery %.0f ms | scatter batches %d / descriptors %d / bytes %zu / misses %d",
                        readHzEma,count,cost,memory.batches,memory.descriptors,memory.bytes,memory.failures);
                    Log("Metadata: names %zu/%zu | verified health %zu/%zu | skeletons %zu/%zu (full %zu) | enemies %zu friendlies %zu",std::size_t(namedCount),count,std::size_t(healthCount),count,std::size_t(boneCount),count,std::size_t(fullBoneCount),std::size_t(enemyCount),std::size_t(friendlyCount));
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
                const auto idle=std::chrono::duration<double,std::milli>(std::max(1000./std::clamp(opts.motionHz,10,60)-elapsed,cooldown));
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
    Log(" idx | comp     faction   data     | team tag      tagComp   tagAlt   | squadComp squadId");
    for(int i=0;i<roster.count;++i){
        const auto state=states[i];
        if(!Wardogs::Pointer(state))continue;
        const auto comp=reader.Ptr(state+O::PlayerStateFactionComponent);
        const auto faction=comp?reader.Ptr(comp+O::FactionComponentFaction):0;
        const auto data=faction?reader.Ptr(faction+O::FactionData):0;
        std::uint8_t team=0xFF;
        if(data)reader.Read(data+O::GenericTeamId,team);
        std::uint32_t tagData{},tagComp{},tagAlt{};
        if(data)reader.Read(data+O::FactionTag,tagData);
        if(comp){reader.Read(comp+O::FactionComponentTag,tagComp);reader.Read(comp+O::FactionComponentTagAlt,tagAlt);}
        const auto squadComp=reader.Ptr(state+O::PlayerStateSquad);
        std::array<std::uint32_t,4> squad{};
        if(squadComp)reader.Read(squadComp+O::SquadId,squad);
        Log("%s%3d | %08llX %08llX %08llX | %3u %08X %08X %08X | %08llX %08X.%08X.%08X.%08X",
            state==localState?"*":" ",i,
            static_cast<unsigned long long>(comp)&0xFFFFFFFF,static_cast<unsigned long long>(faction)&0xFFFFFFFF,
            static_cast<unsigned long long>(data)&0xFFFFFFFF,unsigned(team),tagData,tagComp,tagAlt,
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
    struct Seen {bool downed,dead;int health,bleedout,bones;std::uint32_t lifeId;bool init;};
    std::unordered_map<std::uint64_t,Seen> seen;
    Log("Watching roster life fields for %d s; down someone (or watch a downed player) now.",seconds);
    const auto deadline=Clock::now()+std::chrono::seconds(seconds);double lastSummary=0;
    while(running&&Clock::now()<deadline){
        memory.Clear();
        auto frame=reader.Capture(true,1000.0,true,false);
        if(!frame.valid){std::this_thread::sleep_for(std::chrono::milliseconds(400));continue;}
        int downed=0,downedHpPos=0,downedByteOdd=0;
        for(const auto& p:frame.players){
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
            Log("summary: %zu players | %d downed | downed with hp>0: %d | downed with bleedout!=1: %d",
                frame.players.size(),downed,downedHpPos,downedByteOdd);
            lastSummary=Seconds();
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    return 0;
}
static std::string LowerStr(std::string s); // defined with the console-mode helpers below
// --watch-visible: hunt for UPrimitiveComponent render-time fields, the offsets
// behind a visibility check (a mesh that rendered recently is on someone's
// screen). Reads a slab of each tracked enemy's SkinnedMeshComponent at ~5 Hz
// and tracks which float fields keep ticking (tracking world time) vs freeze.
// Operator marks ground truth with F8 = "looking at tracked enemies now" and
// F9 = "tracked enemies occluded now". At the end, offsets are ranked by how
// well their tick pattern matches the marked windows: a LastRenderTimeOnScreen
// candidate ticks while visible and freezes while occluded. The value of a
// confirmed candidate at a VISIBLE mark is also the world time at that moment,
// which later anchors the UWorld->TimeSeconds search.
static int WatchVisibleMode(int argc,char** argv){
    int seconds=180,playersWanted=6;std::string focus;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--seconds="))seconds=std::atoi(std::string(arg.substr(10)).c_str());
        if(arg.starts_with("--players="))playersWanted=std::clamp(std::atoi(std::string(arg.substr(10)).c_str()),1,12);
        if(arg.starts_with("--focus="))focus=std::string(arg.substr(8));
    }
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
    constexpr std::uint64_t slabBase=0x100;constexpr std::size_t slabSize=0xB00; // mesh+0x100 .. +0xC00
    constexpr std::size_t slotCount=slabSize/4;
    struct Track {std::uint64_t mesh{};std::string name;std::array<float,slotCount> values{};bool primed=false;};
    std::unordered_map<std::uint64_t,Track> tracks; // keyed by pawn
    // tick = value rose >0.05 since the previous sample (world time advances
    // ~0.2 per 5 Hz sample); stats aggregate per slab offset across all meshes.
    struct OffsetStat {unsigned visibleTick{},visibleTotal{},occludedTick{},occludedTotal{};float last{};};
    std::array<OffsetStat,slotCount> stats{};
    int markState=0;bool f8Held=false,f9Held=false; // 0 unknown, 1 visible, 2 occluded
    Log("Watching mesh render-time candidates for %d s on up to %d nearest enemies.",seconds,playersWanted);
    Log("Mark ground truth: F8 = tracked enemies VISIBLE | F9 = OCCLUDED. Alternate cover/open sightlines during the session.");
    const auto deadline=Clock::now()+std::chrono::seconds(seconds);
    double lastRoster=0,lastBeat=0;std::vector<std::uint64_t> order;
    while(running&&Clock::now()<deadline){
        const bool f8=(GetAsyncKeyState(VK_F8)&0x8000)!=0,f9=(GetAsyncKeyState(VK_F9)&0x8000)!=0;
        if(f8&&!f8Held){markState=1;Log("OPERATOR MARK: visible (t=%.1f)",Seconds());}
        if(f9&&!f9Held){markState=2;Log("OPERATOR MARK: occluded (t=%.1f)",Seconds());}
        f8Held=f8;f9Held=f9;
        const double now=Seconds();
        if(now-lastRoster>=2){ // refresh tracked set from the roster
            lastRoster=now;
            memory.Clear();
            auto frame=reader.Capture(true,1000.0,true,false);
            if(frame.valid){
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
                order.clear();
                for(const auto* p:enemies){
                    if(int(order.size())>=playersWanted)break;
                    order.push_back(p->pawn);
                    auto& t=tracks[p->pawn];
                    if(t.mesh!=p->mesh){t={};t.mesh=p->mesh;} // mesh object changed: re-prime
                    if(!p->name.empty()&&p->name!=t.name){t.name=p->name;Log("tracking %s (pawn 0x%llX, mesh 0x%llX)",t.name.c_str(),
                        static_cast<unsigned long long>(p->pawn),static_cast<unsigned long long>(p->mesh));}
                }
            }
        }
        for(const auto pawn:order){
            auto it=tracks.find(pawn);
            if(it==tracks.end()||!it->second.mesh)continue;
            auto& t=it->second;
            std::array<float,slotCount> sample{};
            if(!memory.Read(t.mesh+slabBase,sample.data(),slabSize))continue;
            if(!t.primed){t.values=sample;t.primed=true;continue;}
            for(std::size_t slot=0;slot<slotCount;++slot){
                const float v=sample[slot];
                if(!std::isfinite(v)||v<=0.f||v>1e6f)continue;
                const bool tick=v>t.values[slot]+0.05f;
                auto& s=stats[slot];
                if(markState==1){++s.visibleTotal;if(tick)++s.visibleTick;}
                else if(markState==2){++s.occludedTotal;if(tick)++s.occludedTick;}
                if(tick)s.last=v;
            }
            t.values=sample;
        }
        if(now-lastBeat>=15){Log("heartbeat: %zu meshes tracked | mark state %s | F8/F9 to mark",order.size(),
            markState==1?"VISIBLE":markState==2?"OCCLUDED":"unmarked");lastBeat=now;}
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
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
    if(ranked.empty())Log("no offset separated visible from occluded; rerun with longer alternating windows");
    for(const auto& r:ranked)
        Log("mesh+0x%03zX: %.2f / %.2f | last %.2f",r.slot*4+slabBase,r.vRate,r.oRate,r.last);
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
struct VmmGuard {~VmmGuard(){if(Dma::vmm){VMMDLL_Close(Dma::vmm);Dma::vmm=nullptr;Dma::pid=0;Log("DMA handle closed.");}}};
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
    auto frame=reader.Capture(true,1000.0,true,false);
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
    auto frame=reader.Capture(true,1000.0,true,false);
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
            auto snap=reader.Capture(true,1000.0,true,false);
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
// downed-flag candidates found 2026-11-15 (--find-downed, three down/revive
// cycles): pawn+0x254 bit 0x08 (set=alive, clear=downed) and pawn+0x274
// (0=alive, 1=downed). Confirms the discriminator is universal, not
// per-player, before wiring it into the Reader life pipeline.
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
    auto frame=reader.Capture(true,1000.0,true,false);
    if(!frame.valid){Log("ERROR: roster unreadable (enter a match).");return 1;}
    Log("Sampling %zu pawns for %d s: bit3(pawn+0x254) and pawn+0x274 distributions...",frame.players.size(),seconds);
    const auto deadline=Clock::now()+std::chrono::seconds(seconds);double lastReport=0;
    while(running&&Clock::now()<deadline){
        const double now=Seconds();
        if(now-lastReport>=5){
            lastReport=now;memory.Clear();
            frame=reader.Capture(true,1000.0,true,false);
            if(!frame.valid)continue;
            int bitSet=0,bitClear=0,b274Zero=0,b274One=0,b274Other=0,readFail=0;
            for(const auto& p:frame.players){
                if(!p.pawn)continue;
                std::array<std::uint8_t,0x280> slab{};
                if(!reader.ReadRaw(p.pawn,slab.data(),slab.size())){++readFail;continue;}
                (slab[0x254]&0x08)?++bitSet:++bitClear;
                if(slab[0x274]==0)++b274Zero;else if(slab[0x274]==1)++b274One;else ++b274Other;
            }
            Log("pawns: bit3(0x254) set %d / clear %d | 0x274: zero %d / one %d / other %d | unreadable %d",
                bitSet,bitClear,b274Zero,b274One,b274Other,readFail);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    Log("done. Expect: nearly all alive pawns with bit3 set and 0x274==0. Anyone downed during the window should appear in clear/one.");
    return 0;
}
// Locates UWorld->PersistentLevel->Actors by validating TArray candidates
// against the known roster pawns: the array that contains our pawns is the
// level actor list. Returns the World-relative offsets of the level pointer
// and the array field (0 when not found).
struct ActorArrayPath {std::size_t levelOffset{},arrayOffset{};int count{};int pawnHits{};};
static ActorArrayPath FindActorArray(Wardogs::Reader& reader,std::uint64_t world,const std::vector<std::uint64_t>& pawns){
    ActorArrayPath best;
    if(!world||pawns.empty())return best;
    std::array<std::uint64_t,0x600/8> slab{};
    if(!reader.ReadRaw(world,slab.data(),sizeof(slab)))return best;
    auto heapLike=[](std::uint64_t v){return v>0x10000&&v<0x800000000000;};
    for(std::size_t wo=0;wo<slab.size();++wo){
        const auto level=slab[wo];
        if(!heapLike(level))continue;
        std::array<std::uint8_t,0x300> inner{};
        if(!reader.ReadRaw(level,inner.data(),inner.size()))continue;
        for(std::size_t ao=0;ao+16<=inner.size();ao+=8){
            std::uint64_t data;std::int32_t count,capacity;
            std::memcpy(&data,inner.data()+ao,8);std::memcpy(&count,inner.data()+ao+8,4);std::memcpy(&capacity,inner.data()+ao+12,4);
            if(count<20||count>100000||capacity<count||!heapLike(data))continue;
            const int take=std::min(count,8192);
            std::vector<std::uint64_t> entries(take);
            if(!reader.ReadRaw(data,entries.data(),take*8))continue;
            int hits=0;
            for(const auto pawn:pawns)
                if(std::find(entries.begin(),entries.end(),pawn)!=entries.end())++hits;
            if(hits>best.pawnHits)best={wo*8,ao,count,hits};
        }
    }
    return best;
}
// Live grenade warning thread: continuously sweeps the level actor array for
// the behavioral grenade signature captured 2026-11-14 — a fuse float at
// actor+0xFC in (0, 15] s that decreases between sweeps, with a valid
// position copy (+0x108, fallback +0x320) within 80 m of the operator. No
// class dependency, so it catches enemy grenades too. Confirmed grenades are
// refreshed every 100 ms tick and dropped on blast (fuse < -2), pool-snap
// (>100 m jump), or a stalled countdown. Full sweep ~1 s at 10 Hz; one 0x330
// read per actor per sweep, so the DMA budget stays small.
static void GrenadeWorker(std::uint64_t base,std::stop_token stop){
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    namespace O=Wardogs::Offsets;
    std::uint64_t level=0;std::size_t arrayOffset=0;int listMisses=0,rejTwin=0,rejGap=0;double lastBeat=0;
    std::vector<std::uint64_t> actors;double lastList=0;std::size_t cursor=0;
    struct Track {Wardogs::Vector pos{};float fuse{};double updated{};std::uint64_t posOff{};double lastTraj{};int zeroReads{};};
    std::unordered_map<std::uint64_t,Track> live;
    struct Cand {float f1{},f2{};double when{};bool twin{};};
    std::unordered_map<std::uint64_t,Cand> candidates;
    bool f8Held=false;
    while(running&&!stop.stop_requested()){
        const bool f8=(GetAsyncKeyState(VK_F8)&0x8000)!=0;
        if(f8&&!f8Held)Log("Grenades: MARK throw at t=%.1f",Seconds());
        f8Held=f8;
        const auto opts=GetSettings();
        if(!opts.esp||!opts.grenades){
            {std::lock_guard lock(stateMutex);grenadeView=std::make_shared<const std::vector<GrenadeBlip>>();}
            std::this_thread::sleep_for(std::chrono::milliseconds(200));continue;
        }
        std::shared_ptr<const Wardogs::Frame> seed;{std::lock_guard lock(stateMutex);seed=discovery;}
        if(!seed||!seed->valid){std::this_thread::sleep_for(std::chrono::milliseconds(300));continue;}
        const Wardogs::Vector localPos=seed->local.position;
        const double now=Seconds();memory.Clear();
        if(!level){
            std::vector<std::uint64_t> pawns;
            for(const auto& p:seed->players)if(p.pawn)pawns.push_back(p.pawn);
            const auto world=reader.Ptr(base+O::GWorld);
            const auto path=FindActorArray(reader,world,pawns);
            if(path.pawnHits<3){std::this_thread::sleep_for(std::chrono::milliseconds(1000));continue;}
            level=reader.Ptr(world+path.levelOffset);arrayOffset=path.arrayOffset;
            Log("Grenades: actor array live (World+0x%02zX/level+0x%02zX, %d actors).",path.levelOffset,path.arrayOffset,path.count);
        }
        if(now-lastList>=2){
            lastList=now;
            Wardogs::Array arr{};std::vector<std::uint64_t> entries;
            if(level&&reader.Read(level+arrayOffset,arr)&&Wardogs::Pointer(arr.data)&&arr.count>0&&arr.count<100000){
                const int take=std::min(arr.count,20000);entries.resize(take);
                if(!reader.ReadRaw(arr.data,entries.data(),take*8))entries.clear();
            }
            if(entries.empty()){
                if(++listMisses>=2){level=0;actors.clear();live.clear();candidates.clear();}
            }else{
                listMisses=0;actors.clear();
                for(const auto a:entries)if(a)actors.push_back(a);
                if(cursor>=actors.size())cursor=0; // keep position: a reset here stranded the back half of the table (sweep takes ~4 s under DMA contention, refresh is 2 s)
            }
        }
        if(actors.empty()){std::this_thread::sleep_for(std::chrono::milliseconds(500));continue;}
        // Recheck pending candidates EVERY tick: a grenade fuse is 4-6 s and a
        // full sweep is ~2-4 s, so waiting for the next sweep to confirm meant
        // the grenade had usually detonated (live log 17:12: both real grenades
        // were sighted once, then exploded unconfirmed). A handful of small
        // reads per tick is cheap; confirmation lands ~0.3 s after discovery.
        for(auto it=candidates.begin();it!=candidates.end();){
            const auto a=it->first;const auto& c=it->second;
            std::array<std::uint8_t,0x30> buf{};
            if(!reader.ReadRaw(a+0xF0,buf.data(),buf.size())){++it;continue;}
            float f1,f2;
            std::memcpy(&f1,buf.data()+(O::ProjectileFuseTime-0xF0),sizeof(f1));
            std::memcpy(&f2,buf.data()+(O::ProjectileFuseTimeAlt-0xF0),sizeof(f2));
            const bool ok1=std::isfinite(f1)&&f1>0.05f&&f1<=15,ok2=std::isfinite(f2)&&f2>0.05f&&f2<=15;
            if(!ok1){it=candidates.erase(it);continue;} // detonated or left range before confirming
            const double dt=now-c.when;
            const double r1=dt>0.01?(c.f1-f1)/dt:0,r2=dt>0.01?(c.f2-f2)/dt:0;
            const bool confirmed=dt>=0.25&&(c.f1-f1)>=0.2&&(c.twin&&ok2
                ?(r1>0.5&&r1<1.6&&r2>0.5&&r2<1.6)
                :(r1>0.7&&r1<1.6));
            if(confirmed){
                // Position offset varies by grenade class (+0x108/+0x320 on one
                // type, +0x500 on another — live 2026-11-14). Try all known
                // offsets and keep whichever lands near the operator.
                constexpr std::uint64_t posOffsets[]={O::ProjectilePositionA,O::ProjectilePositionB,O::ProjectilePositionC};
                std::array<std::uint8_t,0x530> full{};
                const bool got=reader.ReadRaw(a,full.data(),full.size());
                Wardogs::Vector pos{};std::uint64_t posOff=0;double best=1e9;
                if(got)for(const auto off:posOffsets){
                    Wardogs::Vector p;std::memcpy(&p,full.data()+off,sizeof(p));
                    if(!p.Valid()||(p.x==0&&p.y==0&&p.z==0))continue; // 0,0,0 = uninitialized field, not a position
                    const double d=(p-localPos).Length()/100.;
                    if(d<best){best=d;pos=p;posOff=off;}
                }
                if(posOff&&best<=120){Log("Grenades: LIVE 0x%llX fuse %.1f at %.0f m (pos +0x%02llX)",static_cast<unsigned long long>(a),f1,best,static_cast<unsigned long long>(posOff));live[a]={pos,f1,now,posOff,0,0};}
                else{
                    Log("Grenades: confirmed but no near position (valid=%d)",got?1:0);
                    if(got)for(const auto off:posOffsets){
                        Wardogs::Vector p;std::memcpy(&p,full.data()+off,sizeof(p));
                        Log("  +0x%02llX: %.0f,%.0f,%.0f %s",static_cast<unsigned long long>(off),p.x,p.y,p.z,p.Valid()?"valid":"invalid");
                    }
                    Log("  you at %.0f,%.0f,%.0f",localPos.x,localPos.y,localPos.z);
                }
                it=candidates.erase(it);continue;
            }
            if(dt>4){Log("Grenades: candidate 0x%llX dropped (rates %.2f/%.2f twin=%d)",static_cast<unsigned long long>(a),r1,r2,c.twin?1:0);it=candidates.erase(it);continue;}
            ++it;
        }
        // Batch-prefetch the chunk's fuse pages in one scatter pass; per-actor
        // reads afterwards are cache hits. (Individual reads each triggered a
        // scatter round trip, stretching the full sweep to 5-10 s in testing —
        // thrown grenades expired before their chunk came up.)
        const std::size_t chunk=actors.size()/10+1;
        std::vector<std::uint64_t> chunkActors;chunkActors.reserve(chunk);
        std::vector<Wardogs::Reader::Range> ranges;ranges.reserve(chunk);
        for(std::size_t n=0;n<chunk;++n){
            if(cursor>=actors.size())cursor=0;
            const auto a=actors[cursor++];
            if(live.count(a)||candidates.count(a))continue;
            chunkActors.push_back(a);
            ranges.push_back({a+0xF0,0x30}); // fuse pair +0xFC/+0x104 with margin
        }
        memory.Prefetch(ranges);
        for(const auto a:chunkActors){
            std::array<std::uint8_t,0x30> buf{};
            if(!reader.ReadRaw(a+0xF0,buf.data(),buf.size()))continue;
            float f1,f2;
            std::memcpy(&f1,buf.data()+(O::ProjectileFuseTime-0xF0),sizeof(f1));
            std::memcpy(&f2,buf.data()+(O::ProjectileFuseTimeAlt-0xF0),sizeof(f2));
            const bool ok1=std::isfinite(f1)&&f1>0.05f&&f1<=15,ok2=std::isfinite(f2)&&f2>0.05f&&f2<=15;
            if(ok1&&!ok2)++rejTwin;else if(ok1&&ok2&&std::fabs(f1-f2)>3)++rejGap;
            // Primary fuse +0xFC is the signature; the +0x104 twin corroborates
            // when valid, but is NOT required — the 17:04 live session showed
            // this match's grenade type counting on +0xFC alone (twin gate
            // rejected every real grenade). Slow-drift decoys still fail the
            // countdown-rate window at recheck time.
            if(!ok1||(ok2&&std::fabs(f1-f2)>3))continue;
            if(candidates.size()>64)candidates.clear();
            candidates[a]={f1,f2,now,ok2};
            Log("Grenades: candidate 0x%llX f1=%.2f f2=%.2f",static_cast<unsigned long long>(a),f1,f2);
        }
        for(auto it=live.begin();it!=live.end();){
            auto& t=it->second;
            std::array<std::uint8_t,0x530> buf{};
            float fuse=std::numeric_limits<float>::quiet_NaN();Wardogs::Vector pos{};
            if(reader.ReadRaw(it->first,buf.data(),buf.size())){
                std::memcpy(&fuse,buf.data()+O::ProjectileFuseTime,sizeof(fuse));
                std::memcpy(&pos,buf.data()+t.posOff,sizeof(pos));
            }
            const bool blast=!std::isfinite(fuse)||fuse<-2.f;
            const bool zeroPos=pos.x==0&&pos.y==0&&pos.z==0;
            t.zeroReads=zeroPos?t.zeroReads+1:0;
            const bool snapped=!zeroPos&&pos.Valid()&&(pos-t.pos).Length()/100.>100;
            // zeroReads: real grenades never blank their position mid-flight;
            // recurring system-timer decoys flip to 0,0,0 right after confirming
            if(blast||snapped||now-t.updated>3||t.zeroReads>=5){
                Log("Grenades: drop 0x%llX (%s, fuse %.1f)",static_cast<unsigned long long>(it->first),
                    blast?"blast":snapped?"pool-snap":t.zeroReads>=5?"position-blanked":"stalled",fuse);
                it=live.erase(it);continue;
            }
            if(pos.Valid()&&!zeroPos)t.pos=pos;
            if(fuse<t.fuse)t.updated=now;
            t.fuse=fuse;
            if(now-t.lastTraj>=0.5){t.lastTraj=now;
                Log("  nade traj 0x%llX: %.0f,%.0f,%.0f fuse %.1f | %.0f m from you",static_cast<unsigned long long>(it->first),
                    t.pos.x,t.pos.y,t.pos.z,t.fuse,(t.pos-localPos).Length()/100.);}
            ++it;
        }
        auto out=std::make_shared<std::vector<GrenadeBlip>>();
        out->reserve(live.size());
        for(const auto& [a,t]:live)out->push_back({t.pos,t.fuse});
        {std::lock_guard lock(stateMutex);grenadeView=std::move(out);}
        if(now-lastBeat>=10){lastBeat=now;
            Log("Grenades: %zu actors | %zu candidates | %zu live | twin-rejects %d | gap-rejects %d",
                actors.size(),candidates.size(),live.size(),rejTwin,rejGap);
            rejTwin=rejGap=0;}
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    {std::lock_guard lock(stateMutex);grenadeView=std::make_shared<const std::vector<GrenadeBlip>>();}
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
    auto frame=reader.Capture(true,1000.0,true,false);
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
static int WatchProjectilesMode(int argc,char** argv){
    int seconds=300;double radius=60;std::uint64_t hotClass=0;std::uint64_t hotPosOff=0x500;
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
    auto frame=reader.Capture(true,1000.0,true,false);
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
            frame=reader.Capture(true,1000.0,true,false);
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
// --dump-vehicles: vehicle ESP survey. Finds persistent actors (two samples
// 2 s apart, roster pawns excluded) that carry a skeletal-mesh-like component
// (validated via the known SkinnedAsset/RawRefBoneInfo offsets — the same
// shape Reader::Map trusts for player meshes). Groups hits by class pointer
// and prints per-class geometry: bone count, reference-pose bounds, and the
// extremity bones (wheels/corners) a simplified cage render would use. This
// is the name-independent vehicle detector: players' pawns are excluded, so
// whatever clusters remain (cars, turrets, drones) are the vehicle classes.
static int DumpVehiclesMode(int argc,char** argv){
    int maxActors=20000;
    for(int i=2;i<argc;++i){
        const std::string_view arg(argv[i]);
        if(arg.starts_with("--max="))maxActors=std::atoi(std::string(arg.substr(6)).c_str());
    }
    const std::uint64_t base=AttachGame();
    if(!base)return 1;
    VmmGuard guard;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    namespace O=Wardogs::Offsets;
    memory.Clear();
    auto frame=reader.Capture(true,1000.0,true,false);
    if(!frame.valid){Log("ERROR: roster unreadable (enter a match).");return 1;}
    std::unordered_set<std::uint64_t> pawns;
    for(const auto& p:frame.players)if(p.pawn)pawns.insert(p.pawn);
    const auto world=reader.Ptr(base+O::GWorld);
    const auto path=FindActorArray(reader,world,{pawns.begin(),pawns.end()});
    if(path.pawnHits<3){Log("ERROR: actor array not found (run --find-actors first).");return 1;}
    const auto level=reader.Ptr(world+path.levelOffset);
    auto snapshot=[&]{
        Wardogs::Array arr{};std::unordered_set<std::uint64_t> out;
        if(level&&reader.Read(level+path.arrayOffset,arr)&&Wardogs::Pointer(arr.data)&&arr.count>0&&arr.count<100000){
            const int take=std::min(arr.count,maxActors);
            std::vector<std::uint64_t> entries(take);
            if(reader.ReadRaw(arr.data,entries.data(),take*8))out.insert(entries.begin(),entries.end());
        }
        return out;
    };
    const auto first=snapshot();
    std::this_thread::sleep_for(std::chrono::seconds(2));
    const auto second=snapshot();
    std::vector<std::uint64_t> persistent;
    for(const auto a:first)if(a&&second.count(a)&&!pawns.count(a))persistent.push_back(a);
    Log("%zu persistent non-pawn actors (of %zu); probing for skeletal meshes...",persistent.size(),first.size());
    struct Hit {std::uint64_t actor,cls,mesh;std::size_t meshOffset;int bones;Wardogs::Vector lo,hi;};
    std::vector<Hit> hits;
    int probed=0;
    for(const auto actor:persistent){
        if(!running)break;
        if(++probed%500==0)Log("  probed %d/%zu, %zu hits",probed,persistent.size(),hits.size());
        std::array<std::uint64_t,0x600/8> slab{};
        if(!reader.ReadRaw(actor,slab.data(),sizeof(slab)))continue;
        for(std::size_t o=0x200/8;o<slab.size();++o){ // components live past the UObject header region
            const auto comp=slab[o];
            if(comp<0x10000||comp>=0x800000000000)continue;
            auto asset=reader.Ptr(comp+O::SkinnedAsset);
            if(!asset)asset=reader.Ptr(comp+0x5A8);
            if(!asset)continue;
            Wardogs::Array info{};
            if(!reader.Read(asset+O::RawRefBoneInfo,info)||!Wardogs::Pointer(info.data)||info.count<16||info.count>1024||info.capacity<info.count)continue;
            Wardogs::Array refPose{};
            std::vector<Wardogs::Vector> component;
            if(reader.Read(asset+O::RawRefBoneInfo+0x10,refPose)&&Wardogs::Pointer(refPose.data)&&refPose.count==info.count){
                struct Info {std::uint32_t name,number;std::int32_t parent;};
                std::vector<Info> infos(info.count);
                std::vector<Wardogs::Transform> local(refPose.count);
                if(reader.ReadRaw(info.data,infos.data(),infos.size()*sizeof(Info))&&
                   reader.ReadRaw(refPose.data,local.data(),local.size()*sizeof(Wardogs::Transform))){
                    component.resize(info.count);
                    for(int i=0;i<info.count;++i){
                        if(infos[i].parent>=i||infos[i].parent<-1){component.clear();break;}
                        Wardogs::Vector p=local[i].translation;
                        for(int parent=infos[i].parent;parent>=0;parent=infos[parent].parent)
                            p=local[parent].Apply(p);
                        component[i]=p;
                    }
                }
            }
            Hit hit{actor,reader.Ptr(actor+0x10),comp,o*8,info.count,{1e9,1e9,1e9},{-1e9,-1e9,-1e9}};
            for(const auto& p:component){
                hit.lo.x=std::min(hit.lo.x,p.x);hit.lo.y=std::min(hit.lo.y,p.y);hit.lo.z=std::min(hit.lo.z,p.z);
                hit.hi.x=std::max(hit.hi.x,p.x);hit.hi.y=std::max(hit.hi.y,p.y);hit.hi.z=std::max(hit.hi.z,p.z);
            }
            hits.push_back(hit);
            break; // one mesh per actor is enough
        }
    }
    Log("== %zu actors with skeletal meshes; grouped by class ==",hits.size());
    std::unordered_map<std::uint64_t,std::vector<const Hit*>> byClass;
    for(const auto& h:hits)byClass[h.cls].push_back(&h);
    std::vector<std::pair<std::uint64_t,int>> classes;
    for(const auto& [c,v]:byClass)classes.push_back({c,int(v.size())});
    std::sort(classes.begin(),classes.end(),[](const auto& a,const auto& b){return a.second>b.second;});
    for(const auto& [cls,n]:classes){
        const auto& v=byClass[cls];const auto* h=v.front();
        Log("class 0x%llX x%d | bones %d | mesh at actor+0x%03zX | bounds x[%.0f..%.0f] y[%.0f..%.0f] z[%.0f..%.0f] cm",
            static_cast<unsigned long long>(cls),n,h->bones,h->meshOffset,
            h->lo.x,h->hi.x,h->lo.y,h->hi.y,h->lo.z,h->hi.z);
    }
    if(hits.empty())Log("no skeletal-mesh actors found; vehicles may use static meshes (needs a bounds-based detector instead).");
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
    Log("Next: update src/Offsets.h + MapProbe.h, rebuild, then run --verify-anchors and --dump-offsets.");
    return 0;
}
static ComPtr<ID3D11Device> device;
static ComPtr<ID3D11DeviceContext> context;
static ComPtr<IDXGISwapChain1> swap;
static ComPtr<ID3D11RenderTargetView> target;
static ComPtr<IDCompositionDevice> dcompDevice;
static ComPtr<IDCompositionTarget> dcompTarget;
static ComPtr<IDCompositionVisual> dcompVisual;
static bool menu=true,expandColorsTest=false;
static RECT menuBounds{},colorPopupBounds{};
// No WS_EX_LAYERED: DirectComposition supplies per-pixel alpha, and the
// layered style forces the legacy blit path we are avoiding. The window
// still needs no redirection bitmap of its own.
static constexpr LONG_PTR OverlayStyle=WS_EX_TOPMOST|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE|WS_EX_NOREDIRECTIONBITMAP;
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
    // DirectComposition + flip-model swap chain. Per-pixel alpha replaces the
    // legacy layered-window color key (flip-model swap chains ignore it), and
    // DWM composites the chain directly — the old blit model forced an extra
    // full-screen copy every frame, which showed up as draw-FPS dips.
    DXGI_SWAP_CHAIN_DESC1 desc{};desc.Width=width;desc.Height=height;desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count=1;desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;desc.BufferCount=2;
    desc.SwapEffect=DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;desc.AlphaMode=DXGI_ALPHA_MODE_PREMULTIPLIED;
    HRESULT hr=E_FAIL;ComPtr<IDXGIDevice> dxgi;
    for(auto driver:{D3D_DRIVER_TYPE_HARDWARE,D3D_DRIVER_TYPE_WARP}){
        ComPtr<ID3D11Device> d;ComPtr<ID3D11DeviceContext> c;
        hr=D3D11CreateDevice(nullptr,driver,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&d,nullptr,&c);
        if(FAILED(hr)){Log("Hardware renderer failed (0x%08lX); trying WARP.",static_cast<unsigned long>(hr));continue;}
        ComPtr<IDXGIAdapter> adapter;ComPtr<IDXGIFactory2> factory;
        if(FAILED(hr=d.As(&dxgi))||FAILED(hr=dxgi->GetAdapter(&adapter))||FAILED(hr=adapter->GetParent(IID_PPV_ARGS(&factory))))continue;
        ComPtr<IDXGISwapChain1> chain;
        if(FAILED(hr=factory->CreateSwapChainForComposition(d.Get(),&desc,nullptr,&chain)))continue;
        device=d;context=c;swap=chain;break;
    }
    if(GraphicsError(hr,"DirectComposition flip swap chain")||!swap)return false;
    // Route the swap chain through DirectComposition so DWM applies per-pixel
    // alpha. This replaces SetLayeredWindowAttributes color-key transparency.
    if(FAILED(hr=DCompositionCreateDevice(dxgi.Get(),IID_PPV_ARGS(&dcompDevice)))||
        FAILED(hr=dcompDevice->CreateTargetForHwnd(window,TRUE,&dcompTarget))||
        FAILED(hr=dcompDevice->CreateVisual(&dcompVisual))||
        FAILED(hr=dcompVisual->SetContent(swap.Get()))||
        FAILED(hr=dcompTarget->SetRoot(dcompVisual.Get()))||
        FAILED(hr=dcompDevice->Commit())){
        GraphicsError(hr,"DirectComposition visual setup");return false;
    }
    Log("DirectComposition flip overlay ready (%u x %u).",width,height);return true;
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
    // Legacy from the color-key era: per-pixel alpha handles transparency now,
    // but keep black outlines nudged off exact black so old captures compare equal.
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
// Frame-time telemetry: rolling per-stage samples logged every 15 s so render
// dips can be attributed to CPU (draw/radar/menu) vs composition (present).
// Render thread only; overhead is a few clock reads and vector pushes per frame.
struct FrameProfiler {
    enum Stage { DrawStage, RadarStage, MenuStage, RenderStage, PresentStage, CameraStage, StageCount };
    static constexpr const char* names[StageCount]={"draw","radar","menu","render","present","camera"};
    std::array<std::vector<float>,StageCount> samples{};
    double windowStart=0;
    void Add(Stage stage,Clock::time_point begin){
        samples[stage].push_back(float(std::chrono::duration<double,std::milli>(Clock::now()-begin).count()));
    }
    void Report(double now){
        if(!windowStart){windowStart=now;return;}
        if(now-windowStart<15||samples[DrawStage].empty())return;
        std::string line;
        for(int s=0;s<StageCount;++s){
            auto& v=samples[s];
            if(v.empty())continue;
            std::sort(v.begin(),v.end());
            const double avg=std::accumulate(v.begin(),v.end(),0.)/v.size();
            const double p95=v[std::min(v.size()-1,size_t(v.size()*.95))];
            char part[64];std::snprintf(part,sizeof(part),"%s %.2f/%.2f  ",names[s],avg,p95);
            line+=part;
        }
        Log("Frame ms avg/p95 over %.0f s (%zu frames): %s",now-windowStart,samples[DrawStage].size(),line.c_str());
        for(auto& v:samples)v.clear();
        windowStart=now;
    }
};
static void Draw(const Wardogs::Frame& frame,const Settings& opts,float width,float height){
    if(!opts.esp||!frame.valid)return;
    if(DrawMap(frame,opts,width,height))return;
    // Adaptive label quality: ClearLabel's outlined text is the biggest CPU item
    // at high player counts, so switch to the compact style when crowded. Uses
    // last frame's boxed-player count (with hysteresis) to avoid a pre-pass
    // duplicating the filter chain; the manual setting remains a force-on override.
    static int recentLabelPlayers=0;static bool autoCompact=false;
    if(recentLabelPlayers>40)autoCompact=true;else if(recentLabelPlayers<32)autoCompact=false;
    const bool compact=opts.compactLabels||autoCompact;
    int labelPlayers=0;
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
            ClearLabel(draw,{c.x,labelY},label,color(DistanceColor),outline,labelSize,compact);
        }
        if(meters>opts.range)continue;
        // Bone-group filter: slots 8/9/16/17 = feet+toes, 13/21 = hands,
        // 10-12/18-20 = arms (clav/uarm/larm). The box bottom still uses the
        // foot slots regardless — this only affects drawn segments.
        auto boneGroup=[&](int slot){
            if(slot==8||slot==9||slot==16||slot==17)return 2; // feet
            if(slot==13||slot==21)return 3; // hands
            if(slot>=10&&slot<=21)return 1; // arms
            return 0;};
        if(opts.skeleton)for(auto& edge:edges){
            const int group=std::max(boneGroup(edge[0]),boneGroup(edge[1]));
            if((group==2&&!opts.skeletonFeet)||(group==3&&!opts.skeletonHands)||(group==1&&!opts.skeletonArms))continue;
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
        if(opts.snaplines){
            const float zoneDx=center-width*.5f,zoneDy=end-height*.5f;
            const float zone=float(opts.snaplineFreeZone);
            if(zone<=0.f||zoneDx*zoneDx+zoneDy*zoneDy>=zone*zone){
                const ImVec2 anchor{width*.5f,height},target{center,end};
                draw->AddLine(anchor,target,outline,3.f*scale);draw->AddLine(anchor,target,color(SnaplineColor),1.5f*scale);
            }
        }
        left=std::clamp(left,0.f,width);right=std::clamp(right,0.f,width);
        y=std::clamp(y,0.f,height);end=std::clamp(end,0.f,height);
        ++labelPlayers;
        const float h=end-y;const ImVec2 top{std::clamp(center,40.f,width-40.f),y};
        const float below=std::min(end+5*scale,height-2*labelSize-10*scale);
        const float above=std::max(y-labelSize-5*scale,labelSize+5*scale);
        if(opts.box){draw->AddRect({left,y},{right,end},outline,0,0,3);draw->AddRect({left,y},{right,end},color(BoxColor),0,0,1);}
        if(opts.distance){char label[24];std::snprintf(label,sizeof(label),"%.0f m",meters);ClearLabel(draw,{top.x,below},label,color(DistanceColor),outline,labelSize,compact);}
        const bool hasWeapon=opts.weapon&&!p.weapon.empty();
        if(opts.names&&!p.name.empty())ClearLabel(draw,{top.x,above-(hasWeapon?labelSize+3*scale:0)},p.name.c_str(),color(NameColor),outline,labelSize,compact);
        if(hasWeapon)ClearLabel(draw,{top.x,above},p.weapon.c_str(),PackedColor(opts.colors[WeaponOther+int(p.weaponKind)]),outline,labelSize,compact);
        if(opts.playerValue&&std::isfinite(p.playerValue)&&p.playerValue>=0){
            char value[48];std::snprintf(value,sizeof(value),"$%.0f",p.playerValue);
            ClearLabel(draw,{top.x,below+(opts.distance?labelSize+3*scale:0)},value,color(ValueColor),outline,labelSize,compact);
        }
        if(opts.health&&p.health>=0&&(!opts.healthHideFull||p.health<100)){
            const float hp=std::clamp(p.health/100.f,0.f,1.f);const ImU32 hc=PackedColor(hp>.5f?Blend(opts.colors[HealthMid],opts.colors[HealthHigh],(hp-.5f)*2):Blend(opts.colors[HealthLow],opts.colors[HealthMid],hp*2));
            const float barHeight=std::max(h,24.f*scale),barTop=(y+end-barHeight)*.5f,barBottom=barTop+barHeight;
            draw->AddRectFilled({left-10*scale,barTop-scale},{left-3*scale,barBottom+scale},outline);
            draw->AddRectFilled({left-9*scale,barBottom-barHeight*hp},{left-4*scale,barBottom},hc);
        }

    }
    if(opts.grenades){
        std::shared_ptr<const std::vector<GrenadeBlip>> nades;{std::lock_guard lock(stateMutex);nades=grenadeView;}
        for(const auto& n:*nades){
            double x{},y{};
            if(!projection.Project(n.position,x,y))continue;
            if(x<-30||x>width+30||y<-30||y>height+30)continue;
            const ImVec2 c{float(x),float(y)};
            const auto fill=PackedColor(opts.colors[GrenadeColor]);
            const auto outline=PackedColor(opts.colors[OutlineColor]);
            const bool danger=n.fuse>0.f&&n.fuse<2.5f;
            const float r=(danger?9.f:7.f)*scale;
            draw->AddCircleFilled(c,r,outline,24);
            draw->AddCircleFilled(c,r-2.f*scale,fill,24);
            char label[16];std::snprintf(label,sizeof(label),"%.1f",std::max(0.f,n.fuse));
            ClearLabel(draw,{c.x,c.y-r-labelSize-4.f*scale},label,fill,outline,labelSize,compact);
        }
    }
    recentLabelPlayers=labelPlayers;
}
// Radar position is a percentage of the free screen area (0/0 = top-left,
// 100/100 = bottom-right) so the widget can be parked anywhere — including
// away from the in-game chat box it overlapped at the default corner.
static ImVec2 RadarCenter(const Settings& opts,float width,float height,float radius){
    return {24.f+radius+std::max(0.f,width-48.f-2*radius)*(opts.radarX/100.f),
            48.f+radius+std::max(0.f,height-72.f-2*radius)*(opts.radarY/100.f)};
}
static void DrawRadar(const Wardogs::Frame* frame,const Settings& opts,float width,float height){
    if(!opts.radar)return;
    const float size=std::min(float(opts.radarSize),std::min(width-48.f,height-100.f));
    if(size<100)return;
    const float radius=size*.5f,plotRadius=radius-7.f;
    const ImVec2 center=RadarCenter(opts,width,height,radius);
    auto draw=ImGui::GetBackgroundDrawList();
    const auto border=IM_COL32(117,149,176,230),grid=IM_COL32(117,149,176,95);
    draw->AddText({center.x-radius,center.y-radius-24},IM_COL32(225,235,245,255),"RADAR");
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
            // Border ring uses the ESP outline color (thick enough to read as a
            // deliberate edge at any rotation; the old hardcoded near-black 5px
            // ring shimmered against the fill during camera rotation).
            draw->AddCircleFilled(point,5.5f,PackedColor(opts.colors[OutlineColor]),16);
            draw->AddCircleFilled(point,3.5f,player.downed?PackedColor(opts.colors[DownedColor]):IM_COL32(255,95,105,255),16);
        }
        if(opts.grenades&&opts.grenadeRadar){
            std::shared_ptr<const std::vector<GrenadeBlip>> nades;{std::lock_guard lock(stateMutex);nades=grenadeView;}
            for(const auto& n:*nades){
                double x{},y{};if(!projection.Project(n.position,x,y))continue;
                const ImVec2 point{center.x+float(x)*plotRadius,center.y+float(y)*plotRadius};
                draw->AddCircleFilled(point,4.5f,PackedColor(opts.colors[OutlineColor]),12);
                draw->AddCircleFilled(point,3.f,PackedColor(opts.colors[GrenadeColor]),12);
            }
        }
        // Fixed up-pointing arrow: the plot rotates with the selected frame's yaw.
        draw->AddTriangleFilled({center.x,center.y-8},{center.x-5,center.y+5},{center.x+5,center.y+5},IM_COL32(105,220,255,255));
    }
    char label[64];
    if(ready)std::snprintf(label,sizeof(label),"%d m / %s",opts.radarRange,opts.radarSmoothing?"Smoothed":"Latest");
    else std::snprintf(label,sizeof(label),"Waiting for position");
    draw->AddText({center.x-radius,center.y+radius+8},IM_COL32(225,235,245,255),label);
}
static bool Menu(const std::string& message,float hz){
    if(!menu)return false;bool changed=false;Settings edit=GetSettings();
    ImGui::SetNextWindowSizeConstraints({430,0},{430,std::max(300.f,ImGui::GetIO().DisplaySize.y-60)});
    ImGui::SetNextWindowSize({430,0},ImGuiCond_Always);
    // Keep the menu clear of the radar only when the radar actually sits in
    // the menu's top-left region; a moved radar frees the default spot.
    float menuX=30.f;
    if(edit.radar){
        const float radius=edit.radarSize*.5f;
        const ImVec2 rc=RadarCenter(edit,ImGui::GetIO().DisplaySize.x,ImGui::GetIO().DisplaySize.y,radius);
        if(rc.x-radius<480.f&&rc.y-radius<360.f)menuX=std::min(rc.x+radius+10.f,std::max(30.f,ImGui::GetIO().DisplaySize.x-450.f));
    }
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
    if(edit.skeleton){
        ImGui::Indent(16);ImGui::TextDisabled("Skeleton detail:");ImGui::SameLine();
        changed|=ImGui::Checkbox("Arms",&edit.skeletonArms);ImGui::SameLine();
        changed|=ImGui::Checkbox("Hands",&edit.skeletonHands);ImGui::SameLine();
        changed|=ImGui::Checkbox("Feet",&edit.skeletonFeet);ImGui::Unindent(16);
    }
    changed|=ImGui::Checkbox("Distance",&edit.distance);ImGui::SameLine(215);changed|=ImGui::Checkbox("Team check",&edit.team);
    changed|=ImGui::Checkbox("Player names",&edit.names);
    changed|=ImGui::Checkbox("Compact labels (faster)",&edit.compactLabels);
    changed|=ImGui::SliderInt("Motion update rate",&edit.motionHz,10,60,"%d Hz",ImGuiSliderFlags_AlwaysClamp);
    if(ImGui::IsItemHovered())ImGui::SetTooltip("Player position read rate. Higher = smoother motion, more DMA load. Default 30.");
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
    changed|=ImGui::Checkbox("Grenade warning",&edit.grenades);
    if(edit.grenades){ImGui::Indent(16);changed|=ImGui::Checkbox("Show grenades on radar",&edit.grenadeRadar);ImGui::Unindent(16);}
    changed|=ImGui::SliderInt("Indicator range",&edit.indicatorRange,50,1000,"%d m",ImGuiSliderFlags_AlwaysClamp);
    changed|=ImGui::Checkbox("Snaplines",&edit.snaplines);
    changed|=ImGui::SliderInt("Snapline free zone",&edit.snaplineFreeZone,0,1000,"%d px",ImGuiSliderFlags_AlwaysClamp);
    if(ImGui::IsItemHovered())ImGui::SetTooltip("Enemies this close to your crosshair get no snapline. 0 = lines for everyone.");
    changed|=ImGui::Checkbox("Health bar",&edit.health);
    changed|=ImGui::Checkbox("Hide full health",&edit.healthHideFull);
    if(ImGui::IsItemHovered())ImGui::SetTooltip("No health bar for players at 100%% HP — only damaged players show one.");
    if(!Wardogs::Offsets::CurrentHealthVerified)ImGui::TextDisabled("Live health unavailable for build 516586.");
    ImGui::EndTabItem();
    }
    if(ImGui::BeginTabItem("Radar")){
        changed|=ImGui::Checkbox("Enable radar",&edit.radar);
        changed|=ImGui::Checkbox("Smooth radar movement",&edit.radarSmoothing);
        ImGui::TextWrapped(edit.radarSmoothing?"Smooth movement adds some delay.":"Latest readings respond sooner but may look stepped.");
        changed|=ImGui::SliderInt("Radar range",&edit.radarRange,10,1000,"%d m",ImGuiSliderFlags_AlwaysClamp);
        changed|=ImGui::SliderInt("Radar size",&edit.radarSize,160,400,"%d px",ImGuiSliderFlags_AlwaysClamp);
        changed|=ImGui::SliderInt("Radar position X",&edit.radarX,0,100,"%d%%",ImGuiSliderFlags_AlwaysClamp);
        changed|=ImGui::SliderInt("Radar position Y",&edit.radarY,0,100,"%d%%",ImGuiSliderFlags_AlwaysClamp);
        if(ImGui::IsItemHovered())ImGui::SetTooltip("0/0 = top-left corner, 100/100 = bottom-right.");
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
// Live camera refresh for the render thread. The motion stream captures the
// camera at ~30 Hz and smoothing delays it further, so ESP trails fast flicks
// even though player world positions barely move during that window. Re-read
// just the camera block right before drawing and project with the freshest
// view; player interpolation is untouched. Any failure keeps the streamed
// camera for this frame.
static void RefreshCamera(Wardogs::Frame& frame) {
    if(!frame.valid||!processReady.load()||!Wardogs::Pointer(frame.cameraManager)||frame.cameraOffset<0)return;
    static double lastRefresh=0;const double now=Seconds();
    if(now-lastRefresh<0.005)return; // never let the GUI loop outpace the device
    std::array<std::uint8_t,0x60> data{};DWORD got{};bool ok=false;
    Dma::Transfer(true,[&]{
        if(!Dma::vmm||!Dma::pid)return;
        ok=VMMDLL_MemReadEx(Dma::vmm,Dma::pid,frame.cameraManager+frame.cameraOffset,data.data(),DWORD(data.size()),&got,VMMDLL_FLAG_NOCACHE)&&got==DWORD(data.size());
    });
    if(!ok)return;
    lastRefresh=now;
    Wardogs::Camera camera{};
    std::memcpy(&camera.location,data.data()+0x10,24);
    std::memcpy(&camera.rotation,data.data()+0x28,24);
    std::memcpy(&camera.fov,data.data()+0x40,4);
    if(!camera.location.Valid()||!camera.rotation.Valid(361)||std::abs(camera.rotation.x)>90||!std::isfinite(camera.fov)||camera.fov<=1||camera.fov>=160)return;
    frame.camera=camera;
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
    if(argc>1&&std::string_view(argv[1])=="--find-downed") return FindDownedMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--verify-downed") return VerifyDownedMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--watch-visible") return WatchVisibleMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--find-squad") return FindSquadMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--find-actors") return FindActorsMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--watch-projectiles") return WatchProjectilesMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--watch-spectate") return WatchSpectateMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--dump-vehicles") return DumpVehiclesMode(argc,argv);
    if(argc>1&&std::string_view(argv[1])=="--find-teams") return FindTeamsMode(argc,argv);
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
    FrameProfiler profiler;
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
            const auto cameraStart=Clock::now();
            RefreshCamera(frame); // project with the live view; player smoothing untouched
            profiler.Add(FrameProfiler::CameraStage,cameraStart);
        }
        if(radarTest){
            frame.players.resize(8);frame.camera.rotation.y=45.;
            for(size_t i=0;i<frame.players.size();++i){
                const double angle=i*3.141592653589793/4.;
                frame.players[i].position={10000*std::cos(angle),10000*std::sin(angle),0};
                frame.players[i].downed=false;
            }
        }
        auto stageStart=Clock::now();
        Draw(frame,renderSettings,io.DisplaySize.x,io.DisplaySize.y);
        profiler.Add(FrameProfiler::DrawStage,stageStart);
        const auto* radarFrame=(test||renderSettings.radarSmoothing)?&frame:snapshots->Latest(renderNow);
        stageStart=Clock::now();
        DrawRadar(radarFrame,renderSettings,io.DisplaySize.x,io.DisplaySize.y);
        profiler.Add(FrameProfiler::RadarStage,stageStart);
        stageStart=Clock::now();
        const bool menuChanged=Menu(message,hz);
        profiler.Add(FrameProfiler::MenuStage,stageStart);
        if(menuChanged&&!test)dirtyAt=Seconds();
        if(!test&&dirtyAt&&Seconds()-dirtyAt>1){std::lock_guard lock(stateMutex);SettingsFile(true);dirtyAt=0;}
        const bool blackBackground=GetSettings().blackBackground;
        // Per-pixel alpha does the switch: the clear color below is all that
        // changes between transparent and black-background modes now.
        if(backgroundMode!=int(blackBackground)){backgroundMode=int(blackBackground);Log("Overlay background: %s",blackBackground?"black":"transparent");}
        stageStart=Clock::now();
        ImGui::Render();const float clear[4]={0,0,0,blackBackground?1.f:0.f};context->OMSetRenderTargets(1,target.GetAddressOf(),nullptr);context->ClearRenderTargetView(target.Get(),clear);ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        profiler.Add(FrameProfiler::RenderStage,stageStart);
        if(test&&frames==59)captureOk=CapturePng(std::filesystem::temp_directory_path()/L"WardogsLite-self-test.png",blackBackground)&&captureOk;
        stageStart=Clock::now();
        if(GraphicsError(swap->Present(1,0),"Present")){captureOk=false;running=false;}
        profiler.Add(FrameProfiler::PresentStage,stageStart);
        profiler.Report(Seconds());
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
    ImGui_ImplDX11_Shutdown();ImGui_ImplWin32_Shutdown();ImGui::DestroyContext();target.Reset();dcompVisual.Reset();dcompTarget.Reset();dcompDevice.Reset();swap.Reset();context.Reset();device.Reset();DestroyWindow(window);UnregisterClassW(wc.lpszClassName,wc.hInstance);timeEndPeriod(1);CoUninitialize();
    if(backdrop){DestroyWindow(backdrop);UnregisterClassW(L"LiteTestBackdrop",wc.hInstance);DeleteObject(backdropBrush);}
    if(test)std::puts(captureOk?"PASS: 100-player motion, 719 continuous steps; UI/D3D capture; no DMA or settings files opened.":"UI capture failed");
    Log("Shutdown complete.");
    return captureOk?0:1;
}

