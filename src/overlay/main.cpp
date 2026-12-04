#include <Windows.h>
#include <d3d11.h>
#include <dxgi1_3.h>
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
#include "core/Console.h"
#include "core/Dma.h"
#include "overlay/MotionReader.h"
#include "overlay/VisualMotion.h"
#include "overlay/MotionDiagnostics.h"
#include "overlay/MapOverlay.h"
#include "overlay/Radar.h"
#include "core/ActorArray.h"
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include "FuserColors.h"
using Microsoft::WRL::ComPtr;
enum ColorSlot {BoxColor,BoneColor,DistanceColor,NameColor,IndicatorColor,DownedColor,HealthHigh,HealthMid,HealthLow,OutlineColor,ValueColor,WeaponOther,WeaponSMG,WeaponPistol,WeaponSniper,WeaponMarksman,WeaponAssault,WeaponLMG,WeaponShotgun,WeaponLauncher,MapLonestar,MapValkyra,MapManticore,MapUnknown,SnaplineColor,GrenadeColor,SquadColor,ColorCount};
static const char* colorLabels[ColorCount]={"Box","Skeleton","Distance","Player names","Indicator","Downed players","Health - high","Health - medium","Health - low","Outline","Player value","Weapon - Other","Weapon - SMG","Weapon - Pistol","Weapon - Sniper","Weapon - Marksman","Weapon - Assault","Weapon - LMG","Weapon - Shotgun","Weapon - Launcher","Map - Lonestar","Map - Valkyra","Map - Manticore","Map - Unknown","Snaplines","Grenades","Squad"};
static const wchar_t* colorKeys[ColorCount]={L"Box",L"Skeleton",L"Distance",L"Names",L"Indicator",L"Downed",L"HealthHigh",L"HealthMid",L"HealthLow",L"Outline",L"PlayerValue",L"WeaponOther",L"WeaponSMG",L"WeaponPistol",L"WeaponSniper",L"WeaponMarksman",L"WeaponAssault",L"WeaponLMG",L"WeaponShotgun",L"WeaponLauncher",L"MapLonestar",L"MapValkyra",L"MapManticore",L"MapUnknown",L"Snaplines",L"Grenades",L"Squad"};
struct Settings {
    bool esp=true,box=true,skeleton=true,distance=true,team=true,downed=false,indicator=true,health=true,healthHideFull=false,grenades=true,grenadeRadar=true,visibilityTint=true;
    bool names=true,weapon=false,playerValue=false,blackBackground=true,map=false,compactLabels=false;
    bool radar=true,radarSmoothing=true,radarDowned=false,snaplines=false;
    bool skeletonArms=true,skeletonHands=true,skeletonFeet=false,skeletonHead=true;
    bool compass=true,squadPanel=true,squadEsp=true,squadRadar=true,radarDownedLock=true;
    int radarRange=200,radarSize=240,radarX=0,radarY=0,radarBlipBorder=2;
    int squadX=0,squadY=30;
    int range=1000,indicatorRange=300,mapRange=1000,snaplineFreeZone=200;
    int motionHz=60;
    int latencyMs=0; // <0 replays between captures; >=0 predicts camera and players this far ahead
    int espToggleKey=0x75; // VK_F6; polled on the TARGET PC via the win32kbase key-state array
    std::array<ImVec4,ColorCount> colors{{
        {.39f,.86f,1,1},{.39f,.86f,1,1},{1,1,1,1},{1,1,1,1},{.39f,.86f,1,1},{1,.72f,.25f,1},
        {.2f,.9f,.25f,1},{1,.85f,.1f,1},{1,.15f,.15f,1},FuserColors::Outline,
        {.35f,1,.55f,1},{1,1,1,1},{.25f,.85f,1,1},{1,.85f,.35f,1},{1,.35f,.5f,1},{.8f,.55f,1,1},{.4f,1,.5f,1},{1,.6f,.2f,1},{.9f,.5f,.8f,1},{1,.3f,.2f,1}, {.15f,.6f,1,1},{1,.2f,.2f,1},{.15f,.9f,.3f,1},{.7f,.7f,.7f,1},{.39f,.86f,1.f,.75f},{1,.55f,.15f,1},
        {.25f,1,.55f,1}
    }};
};
static Settings settings;
using Wardogs::IsSquadMember;
// What the readers may skip: poses and health only for players the ESP draws.
static Wardogs::DrawPolicy MakePolicy(const Settings& s){
    Wardogs::DrawPolicy p;p.bones=s.esp&&s.skeleton;p.boneDistance=s.range;p.teamCheck=s.team;p.squadOnEsp=s.squadEsp;
    p.showDowned=s.downed;p.healthBars=s.esp&&s.health;p.squadPanel=s.squadPanel;return p;
}
static std::filesystem::path configPath;
static std::mutex stateMutex;
static std::atomic<bool> rescan{false},processReady{false};
// Captures start this long after a predicted game frame start (seconds).
static constexpr double FrameStartMargin=.0007;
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
static void Status(std::string s){
    bool changed;{std::lock_guard lock(stateMutex);changed=status!=s;status=s;}
    if(changed)Log("State: %s",s.c_str());
}
static void SettingsFile(bool save) {
    auto boolean=[&](const wchar_t* key,bool& value){
        if(save)WritePrivateProfileStringW(L"ESP",key,value?L"1":L"0",configPath.c_str());
        else value=GetPrivateProfileIntW(L"ESP",key,value,configPath.c_str())!=0;
    };
    boolean(L"MMap",settings.map);boolean(L"BlackBackground",settings.blackBackground);boolean(L"Enabled",settings.esp);boolean(L"Box",settings.box);boolean(L"Skeleton",settings.skeleton);
    boolean(L"Distance",settings.distance);boolean(L"TeamCheck",settings.team);boolean(L"ShowDowned",settings.downed);
    boolean(L"Indicator",settings.indicator);boolean(L"HealthBar",settings.health);boolean(L"HealthBarHideFull",settings.healthHideFull);boolean(L"PlayerNames",settings.names);boolean(L"CurrentWeapon",settings.weapon);boolean(L"PlayerValue",settings.playerValue);boolean(L"VisibilityTint",settings.visibilityTint);
    boolean(L"Grenades",settings.grenades);boolean(L"GrenadeRadar",settings.grenadeRadar);
    boolean(L"Radar",settings.radar);boolean(L"RadarSmoothing",settings.radarSmoothing);boolean(L"RadarDowned",settings.radarDowned);boolean(L"CompactLabels",settings.compactLabels);boolean(L"Snaplines",settings.snaplines);
    boolean(L"SkeletonArms",settings.skeletonArms);boolean(L"SkeletonHands",settings.skeletonHands);boolean(L"SkeletonFeet",settings.skeletonFeet);boolean(L"SkeletonHead",settings.skeletonHead);
    boolean(L"Compass",settings.compass);boolean(L"SquadPanel",settings.squadPanel);boolean(L"SquadEsp",settings.squadEsp);boolean(L"SquadRadar",settings.squadRadar);boolean(L"RadarDownedLock",settings.radarDownedLock);
    for(int i=0;i<ColorCount;++i){
        wchar_t value[32];swprintf_s(value,L"%08X",ImGui::ColorConvertFloat4ToU32(settings.colors[i]));
        if(save)WritePrivateProfileStringW(L"Colors",colorKeys[i],value,configPath.c_str());
        else {
            wchar_t loaded[32];GetPrivateProfileStringW(L"Colors",colorKeys[i],value,loaded,32,configPath.c_str());
            wchar_t* end{};const auto packed=wcstoul(loaded,&end,16);
            if(wcslen(loaded)==8&&end&&!*end)settings.colors[i]=ImGui::ColorConvertU32ToFloat4(packed);
            // Colors saved before the fuser fix (e.g. Outline=E6020202) are
            // lifted so the swatch shows what the ESP actually draws.
            settings.colors[i]=FuserColors::OverBlack(settings.colors[i]);
        }
    }
    auto number=[&](const wchar_t* key,int& value,int lo,int hi){
        if(!save)value=static_cast<int>(GetPrivateProfileIntW(L"ESP",key,value,configPath.c_str()));
        value=std::clamp(value,lo,hi);
        if(save)WritePrivateProfileStringW(L"ESP",key,std::to_wstring(value).c_str(),configPath.c_str());
    };
    number(L"MapRange",settings.mapRange,1,1000);number(L"PlayerRange",settings.range,1,1000);number(L"IndicatorRange",settings.indicatorRange,50,1000);number(L"SnaplineFreeZone",settings.snaplineFreeZone,0,1000);number(L"MotionHz",settings.motionHz,10,120);
    number(L"RadarRange",settings.radarRange,10,1000);number(L"RadarSize",settings.radarSize,160,400);number(L"RadarBlipBorder",settings.radarBlipBorder,0,6);
    number(L"RadarX",settings.radarX,0,100);number(L"RadarY",settings.radarY,0,100);
    number(L"SquadPanelX",settings.squadX,0,100);number(L"SquadPanelY",settings.squadY,0,100);
    number(L"EspToggleKey",settings.espToggleKey,0,255);
    number(L"LatencyCompensationMs",settings.latencyMs,-40,80);
}
static void Discover(std::uint64_t base,std::stop_token stop) {
    Dma::transferThreadName="discovery";
    double lastWeaponReport=Seconds();
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},[&](const auto& ranges){memory.Prefetch(ranges);});
    while(running&&!stop.stop_requested()){
        const auto begin=Clock::now();auto opts=GetSettings();memory.Clear();
        // The squad panel needs the roster (and names) even with ESP and radar
        // off — e.g. after the F6 quick-toggle hides ESP (review 2026-11-20).
        if(!opts.esp&&!opts.radar&&!opts.squadPanel){Pause(std::chrono::milliseconds(100));continue;}
        auto frame=reader.Capture(MakePolicy(opts),(opts.esp&&opts.names)||opts.squadPanel,opts.esp&&opts.weapon);
        const auto end=Clock::now();const auto elapsed=std::chrono::duration<double,std::milli>(end-begin).count();
        const bool valid=frame.valid;
        if(valid&&opts.weapon&&Seconds()-lastWeaponReport>=15){
            std::array<std::size_t,9> counts{};
            for(const auto& p:frame.players)if(p.weaponStatus>=0&&p.weaponStatus<9)++counts[p.weaponStatus];
            Log("Weapons: resolved %zu (tag) + %zu/%zu (class fallback) | inventory unavailable %zu | no held item %zu | tag read failed %zu | name unresolved %zu | non-weapon tag %zu",
                counts[6],counts[7],counts[8],counts[1],counts[2],counts[3],counts[4],counts[5]);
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
    Dma::transferThreadName="map";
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
// Target-PC ESP toggle (2026-11-19): the win32kbase async key-state array is
// 64 bytes at module+0x24F8C0, two bits per VK, even bit = currently held.
// It is session-private, so it is read through a process in the GAME's session
// (the game itself when it maps win32kbase, otherwise that session's csrss).
// Set when the worker flips settings.esp; the render loop persists the ini.
static std::atomic<bool> espTogglePersist{false};
// Set by either ESP toggle (F6 or the target-PC key); the render loop then
// logs every player near you on the radar (see LogNearbyRadar).
static std::atomic<bool> radarDumpRequested{false};
static void KeyWorker(DWORD gamePid,std::stop_token stop){
    Dma::transferThreadName="hotkey";
    std::uint64_t modBase=0;
    Dma::Transfer(true,[&]{
        VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        PVMMDLL_MAP_MODULEENTRY entry=nullptr;
        if(VMMDLL_Map_GetModuleFromNameU(Dma::vmm,4,const_cast<char*>("win32kbase.sys"),&entry,0)&&entry){modBase=entry->vaBase;VMMDLL_MemFree(entry);}
    });
    if(!modBase){Log("Hotkey: win32kbase.sys not found; target-PC toggle disabled.");return;}
    auto mapsModule=[&](DWORD p){
        std::array<std::uint8_t,2> mz{};DWORD got=0;
        return VMMDLL_MemReadEx(Dma::vmm,p,modBase,mz.data(),2,&got,0)&&got==2&&mz[0]=='M'&&mz[1]=='Z';};
    DWORD keyPid=0;
    Dma::Transfer(true,[&]{if(mapsModule(gamePid))keyPid=gamePid;});
    if(!keyPid){
        DWORD gameSession=0xFFFFFFFF;
        Dma::Transfer(true,[&]{
            VMMDLL_PROCESS_INFORMATION info{};info.magic=VMMDLL_PROCESS_INFORMATION_MAGIC;info.wVersion=VMMDLL_PROCESS_INFORMATION_VERSION;info.wSize=sizeof(info);
            SIZE_T sz=sizeof(info);
            if(VMMDLL_ProcessGetInformation(Dma::vmm,gamePid,&info,&sz))gameSession=info.win.dwSessionId;
        });
        Dma::Transfer(true,[&]{
            DWORD pids[1024]{};SIZE_T count=1024;
            if(!VMMDLL_PidList(Dma::vmm,pids,&count))return;
            for(SIZE_T i=0;i<count&&!keyPid;++i){
                VMMDLL_PROCESS_INFORMATION info{};info.magic=VMMDLL_PROCESS_INFORMATION_MAGIC;info.wVersion=VMMDLL_PROCESS_INFORMATION_VERSION;info.wSize=sizeof(info);
                SIZE_T sz=sizeof(info);
                if(!VMMDLL_ProcessGetInformation(Dma::vmm,pids[i],&info,&sz))continue;
                if(_stricmp(info.szName,"csrss.exe")||info.win.dwSessionId!=gameSession)continue;
                if(mapsModule(pids[i]))keyPid=pids[i];
            }
        });
    }
    if(!keyPid){Log("Hotkey: no same-session win32kbase view found; target-PC toggle disabled.");return;}
    const std::uint64_t array=modBase+0x24F8C0;
    Log("Hotkey: watching target-PC key state via pid %lu (win32kbase 0x%llX).",keyPid,static_cast<unsigned long long>(modBase));
    bool held=false;
    while(running&&!stop.stop_requested()){
        const auto vk=GetSettings().espToggleKey;
        if(vk>0){
            std::array<std::uint8_t,64> keys{};bool ok=false;
            Dma::Transfer(false,[&]{DWORD got=0;ok=VMMDLL_MemReadEx(Dma::vmm,keyPid,array,keys.data(),64,&got,VMMDLL_FLAG_NOCACHE)&&got==64;});
            if(ok){
                const bool down=(keys[vk>>2]>>((vk&3)*2))&1;
                if(down&&!held){
                    {std::lock_guard lock(stateMutex);settings.esp=!settings.esp;}
                    espTogglePersist=true;
                    radarDumpRequested=true;
                    Log("ESP %s (target-PC key 0x%02X)",GetSettings().esp?"enabled":"disabled",vk);
                }
                held=down;
            }
        }
        Pause(std::chrono::milliseconds(60));
    }
}
static void Worker() {
    while(running&&!Dma::vmm){
        Dma::vmm=OpenDma();
        if(!Dma::vmm){Status("DMA unavailable - retrying in 5 seconds; END / Ctrl+C exits");Pause(std::chrono::milliseconds(5000));}
    }
    if(!Dma::vmm)return;
    Dma::transferThreadName="motion";
    Dma::slowExecuteReport=[](double ms,int pages,const char* owner){
        Log("SLOW non-motion execute: %.0f ms (%d pages, %s thread)",ms,pages,owner);};
    Dma::slowHoldReport=[](double ms,bool motion,const char* owner){
        Log("SLOW transfer hold: %.0f ms (%s thread, %s)",ms,owner,motion?"motion":"non-motion");};
    // The render thread issues small live camera reads through Dma::Transfer;
    // closing the device inside the same lock can never race one of them.
    struct CloseVmm {~CloseVmm(){Dma::Transfer(true,[&]{VMMDLL_Close(Dma::vmm);Dma::vmm=nullptr;Dma::pid=0;});Log("DMA handle closed.");}} close;
    Log("DMA initialized. Looking for %s...",Wardogs::ProcessName);
    while(running){
        std::uint64_t base{};DWORD pid{};
        // -norefresh: the process cache never updates in the background, so
        // reconnect attempts must wake it explicitly or a restarted game is
        // invisible forever.
        VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        if(VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&pid))
            base=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,pid,Wardogs::ProcessName);
        if(!base){Status("Waiting for Wardogs process / readable module");Pause(std::chrono::milliseconds(2000));continue;}
        // Write Dma::pid under the transfer lock: the render thread's camera
        // refresh reads it inside Dma::Transfer (review 2026-11-20).
        Dma::Transfer(true,[&]{Dma::pid=pid;});processReady=true;
        {std::lock_guard lock(stateMutex);discovery.reset();history=std::make_shared<const Wardogs::VisualMotion>();discoveryAt=discoveryMs=0;readHz=0;}
        Log("Game found: PID %lu, module 0x%llX. Waiting for a readable match...",pid,static_cast<unsigned long long>(base));
        std::jthread mapThread([base](std::stop_token stop){
            try{MapWorker(base,stop);}catch(const std::exception& e){Log("Map reader stopped: %s",e.what());std::lock_guard lock(stateMutex);mapView={};mapStatus="Map reader error";}
        });
        std::jthread grenadeThread([base](std::stop_token stop){
            try{GrenadeWorker(base,stop);}catch(const std::exception& e){Log("Grenade reader stopped: %s",e.what());}
        });
        std::jthread keyThread([pid](std::stop_token stop){
            try{KeyWorker(pid,stop);}catch(const std::exception& e){Log("Hotkey reader stopped: %s",e.what());}
        });
        std::jthread slow([base](std::stop_token stop){
            try{Discover(base,stop);}catch(const std::exception& e){Log("Discovery error: %s",e.what());running=false;}
        });
        {
            Dma::MotionMemory memory;
            Wardogs::MotionReader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},[&](const auto& r){memory.Prefetch(r);},[&]{return memory.sampledAt;});
            Wardogs::StepStats steps,pelvisSteps(Wardogs::StepStats::Source::Pelvis);Wardogs::DesyncStats desync; // live-test diagnostics: how other players' root and mesh positions advance
            Wardogs::Prediction::GameClock gameClock;Wardogs::Prediction::FramePacer pacer;double lastPushed=0;int duplicateFrames=0,cleanCaptures=0,spannedCaptures=0,unclockedCaptures=0;
            std::vector<float> readTimeErrors; // diagnostics: old read-time stamp minus game-frame time, ms
            Wardogs::VisualMotion motion;double last=Seconds(),lastReport=0,lastProcessCheck=last,lastRescan=0,lastGoodRead=last,lastStallReport=0,lastTlbRefresh=last;
            int processMisses=0;std::string motionStatus;double readHzEma=0,cycleMsEma=0,workMsEma=0;
            while(running){
                auto start=Clock::now();auto opts=GetSettings();std::shared_ptr<const Wardogs::Frame> seed;double age{},cost{};
                // Successful world/controller reads already validate the process.
                // Expensive process refresh is a recovery check, never periodic work on healthy motion.
                if(Seconds()-lastGoodRead>=2&&Seconds()-lastProcessCheck>=5){
                    DWORD observed{};bool found=false;std::uint64_t module{};
                    Dma::Transfer(true,[&]{
                        VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1); // -norefresh: wake the process cache explicitly
                        found=VMMDLL_PidGetFromName(Dma::vmm,const_cast<char*>(Wardogs::ProcessName),&observed)!=FALSE;
                        if(found)module=VMMDLL_ProcessGetModuleBaseU(Dma::vmm,observed,Wardogs::ProcessName);
                    });
                    lastProcessCheck=Seconds();
                    if(found&&observed==pid&&module==base)processMisses=0;else ++processMisses;
                    if(processMisses>=2){Log("Game process ended or changed; releasing scatter handles and waiting to reconnect.");break;}
                }
                {std::lock_guard lock(stateMutex);seed=discovery;age=Seconds()-discoveryAt;cost=discoveryMs;}
                if(!opts.esp&&!opts.radar&&!opts.squadPanel){motion.Clear();readHzEma=0;{std::lock_guard lock(stateMutex);history=std::make_shared<const Wardogs::VisualMotion>();readHz=0;}Pause(std::chrono::milliseconds(100));continue;}
                memory.Clear();Wardogs::Frame frame;
                // Game clock read just before and after the capture's scatter.
                memory.clockAddress=seed&&seed->valid&&Wardogs::Pointer(seed->world)?seed->world+Wardogs::Offsets::WorldClock:0;
                // A roster is metadata, not a positional sample. MotionReader checks
                // current world, pawn identities, life tags and positions each capture.
                // An overdue metadata scan must not discard fresh motion.
                const bool rosterOverdue=seed&&seed->valid&&age>=Wardogs::DiscoveryBudgetMs(cost)/1000.;
                if(seed&&seed->valid)frame=reader.Capture(*seed,MakePolicy(opts));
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
                // Stamp the sample with the game frame it belongs to: the world
                // clock read in the same capture, mapped onto our clock. Read-time
                // stamps were off by up to a game frame, alternating from capture
                // to capture (game ~100 FPS vs ~57 Hz captures), which showed as
                // rubber-banding at vehicle speed (live 2026-11-24, video).
                // Fallback until the mapping is established: the scatter midpoint.
                // The clock is read just before and after the scatter: only a
                // capture that stayed inside one game frame has a single right
                // timestamp. One that spanned a frame change can mix two frames
                // (stamping it with the in-batch clock was off by a whole frame,
                // 1-2 m at helicopter speed, live 2026-11-24 video), so it is
                // left out of prediction entirely.
                double sampledAt=frame.captureTime>0?frame.captureTime:now;
                const auto timing=Wardogs::Prediction::ClassifyCapture(memory.clockBefore,memory.clockAfter);
                bool spanned=false;
                if(fresh){
                    double game=0,observedAt=0;
                    if(timing==Wardogs::Prediction::FrameTiming::Clean){game=memory.clockBefore;observedAt=memory.clockReadAt;++cleanCaptures;}
                    else if(timing==Wardogs::Prediction::FrameTiming::Spanned){
                        spanned=true;++spannedCaptures;
                        gameClock.Observe(memory.clockAfter,memory.clockReadAt); // still a valid mapping observation
                    } else {++unclockedCaptures;if(frame.gameTime>0){game=frame.gameTime;observedAt=memory.finishedAt>0?memory.finishedAt:now;}}
                    if(game>0){
                        gameClock.Observe(game,observedAt);
                        if(gameClock.Valid()){
                            const double mapped=gameClock.ToLocal(game);
                            readTimeErrors.push_back(float((sampledAt-mapped)*1000.));
                            sampledAt=mapped;
                        }
                    }
                    // Frame starts for pacing the next capture (any frame the
                    // clock showed, spanned captures included).
                    const double seenFrame=timing==Wardogs::Prediction::FrameTiming::Spanned?memory.clockAfter:game;
                    if(seenFrame>0&&gameClock.Valid())pacer.Observe(gameClock.ToLocal(seenFrame));
                }
                // The same game frame captured twice (or the switch from read-time
                // to game-time stamps) is not a new sample.
                const bool duplicate=fresh&&!spanned&&sampledAt<=lastPushed;
                if(duplicate)++duplicateFrames;
                const bool skip=duplicate||spanned;
                if(fresh&&!skip){steps.Add(frame,sampledAt);pelvisSteps.Add(frame,sampledAt);desync.Add(frame,sampledAt);lastPushed=sampledAt;}
                if(!skip)motion.Push(std::move(frame),sampledAt);
                motion.SetClockOffset(gameClock.Valid()?gameClock.Offset():std::numeric_limits<double>::quiet_NaN());
                motion.SetFrameGrid(pacer.Ready()?pacer.LastStart():0.,pacer.Ready()?pacer.Period():0.);
                // Publish a smoothed successful-capture rate: one failed frame
                // must not zero the display, and cycle time includes cooldown.
                if(fresh){const double inst=std::min(120.,1/std::max(.001,now-last));readHzEma=readHzEma>0?readHzEma*.8+inst*.2:inst;}
                // Publish one immutable snapshot; the render loop copies only the pointer.
                {std::lock_guard lock(stateMutex);history=std::make_shared<const Wardogs::VisualMotion>(motion);readHz=float(readHzEma);}
                if(report){
                    Log("Reader: %.1f Hz | fresh players %zu | discovery %.0f ms | scatter batches %d / descriptors %d / bytes %zu / misses %d | cycle %.0f ms / work %.0f ms | pose cap hits %d | poses built %d of %d wanted, lost to bone-array moves %d | radar-only player reads %d, skipped %d",
                        readHzEma,count,cost,memory.batches,memory.descriptors,memory.bytes,memory.failures,cycleMsEma,workMsEma,reader.poseBudgetHits,reader.posesBuilt,reader.posesWanted,reader.poseHeaderMoves,reader.radarOnlyRead,reader.radarOnlySkipped);
                    reader.poseBudgetHits=reader.posesBuilt=reader.posesWanted=reader.poseHeaderMoves=reader.radarOnlyRead=reader.radarOnlySkipped=0;
                    if(const auto line=steps.Report();!line.empty())Log("Player steps (root): %s",line.c_str());
                    if(const auto line=pelvisSteps.Report();!line.empty())Log("Player steps (pelvis): %s",line.c_str());
                    if(const auto line=desync.Report();!line.empty())Log("Root/pose updates: %s",line.c_str());
                    // How far the old read-time stamps were from the game frame
                    // times now used: a wide p10..p90 spread is the timing noise
                    // removed (positions moved v x spread back and forth).
                    if(!readTimeErrors.empty()){
                        std::sort(readTimeErrors.begin(),readTimeErrors.end());
                        auto at=[&](double q){return readTimeErrors[std::min(readTimeErrors.size()-1,std::size_t(q*readTimeErrors.size()))];};
                        Log("Game clock: offset %.4f s | read-time stamp minus game frame p10 %.1f p50 %.1f p90 %.1f ms (spread %.1f ms) | duplicate frames %d",
                            gameClock.Offset(),at(.1),at(.5),at(.9),at(.9)-at(.1),duplicateFrames);
                        readTimeErrors.clear();duplicateFrames=0;
                    } else Log("Game clock: not established (world clock %s)",gameClock.Valid()?"valid":"unread or settling");
                    const int timed=cleanCaptures+spannedCaptures+unclockedCaptures;
                    if(timed)Log("Capture timing: within one game frame %d (%.0f%%) | spanned a frame change %d (%.0f%%, left out) | clock unread %d",
                        cleanCaptures,100.*cleanCaptures/timed,spannedCaptures,100.*spannedCaptures/timed,unclockedCaptures);
                    cleanCaptures=spannedCaptures=unclockedCaptures=0;
                    // Squad visibility metric: Guid matches and member-array
                    // hits are counted separately so a matchmade squad that
                    // only satisfies one signal is identifiable from the log.
                    const auto squadGuidCount=report?std::count_if(frame.players.begin(),frame.players.end(),[&](const auto& p){const std::array<std::uint32_t,4> zero{};return frame.local.squad!=zero&&p.squad==frame.local.squad;}):0;
                    const auto squadArrayCount=report?std::count_if(frame.players.begin(),frame.players.end(),[&](const auto& p){return std::find(frame.squadMemberStates.begin(),frame.squadMemberStates.end(),p.state)!=frame.squadMemberStates.end();}):0;
                    Log("Metadata: names %zu/%zu | verified health %zu/%zu | skeletons %zu/%zu (full %zu) | enemies %zu friendlies %zu | squad %zu (guid %zu / array %zu, members %zu)",std::size_t(namedCount),count,std::size_t(healthCount),count,std::size_t(boneCount),count,std::size_t(fullBoneCount),std::size_t(enemyCount),std::size_t(friendlyCount),std::size_t(squadGuidCount+squadArrayCount),std::size_t(squadGuidCount),std::size_t(squadArrayCount),frame.squadMemberStates.size());
                    lastReport=now;
                }
                last=now;
                const auto elapsed=std::chrono::duration<double,std::milli>(Clock::now()-start).count();
                // Waiting behind discovery already gives the device a motion idle gap.
                // Partial actor reads must not slow all otherwise valid players.
                const double activeMs=std::max(0.,elapsed-memory.waitMs);
                // Cycle/work telemetry for the 15 s Reader line: workMs near
                // half of cycleMs means the 50% duty-cycle cooldown — not the
                // slider — is capping the effective capture rate.
                cycleMsEma=cycleMsEma>0?cycleMsEma*.8+elapsed*.2:elapsed;
                workMsEma=workMsEma>0?workMsEma*.8+activeMs*.2:activeMs;
                const bool transportHealthy=fresh&&memory.transferFailures==0;
                const double cooldown=std::max(0.,Wardogs::MotionCooldownMs(activeMs,transportHealthy)-memory.waitMs);
                if((elapsed>150||sampleGap>0.25||memory.transferFailures)&&now-lastStallReport>=5){
                    Log("Motion stall: cycle %.0f ms | transfer wait %.0f ms | DMA %.0f ms | transport errors %d | field misses %d | players %zu | descriptors %d | bytes %zu",
                        elapsed,memory.waitMs,memory.transferMs,memory.transferFailures,memory.failures,count,memory.descriptors,memory.bytes);
                    lastStallReport=now;
                }
                // With VMM background refresh disabled (-norefresh) we own TLB
                // hygiene: a cheap invalidation every 30 s at a moment of our
                // choosing, so long sessions never ride stale translations
                // (freed pages re-used by the game would otherwise misread
                // forever). No device sweep — subsequent reads simply re-walk.
                if(now-lastTlbRefresh>=30){
                    lastTlbRefresh=now;
                    Dma::Transfer(true,[&]{VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_TLB,1);});
                }
                const auto idle=std::chrono::duration<double,std::milli>(std::max(1000./std::clamp(opts.motionHz,10,120)-elapsed,cooldown));
                auto deadline=Clock::now()+idle;
                // Start the next capture just after a game frame begins so its
                // scatter finishes inside that frame (unaligned, half of all
                // captures spanned a frame change and were left out on a full
                // server). Only ever waits later, by at most about a frame.
                if(pacer.Ready()){
                    const double earliest=Seconds()+std::chrono::duration<double>(idle).count();
                    const double aligned=pacer.NextStart(earliest,FrameStartMargin);
                    if(aligned>earliest&&aligned-earliest<1.5*pacer.Period())
                        deadline+=std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(aligned-earliest));
                }
                while(running&&Clock::now()<deadline)std::this_thread::sleep_until(std::min(deadline,Clock::now()+std::chrono::duration<double,std::milli>(5)));
            }
        }
        processReady=false;mapThread.request_stop();slow.request_stop();mapThread.join();slow.join();
        {std::lock_guard lock(stateMutex);discovery.reset();history=std::make_shared<const Wardogs::VisualMotion>();readHz=0;}
        Dma::Transfer(true,[&]{Dma::pid=0;});
    }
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
    Dma::transferThreadName="grenade";
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    namespace O=Wardogs::Offsets;
    std::uint64_t level=0;std::size_t arrayOffset=0;int listMisses=0,rejTwin=0,rejGap=0;double lastBeat=0;
    std::vector<std::uint64_t> actors;double lastList=0;std::size_t cursor=0;
    struct Track {Wardogs::Vector pos{};float fuse{};double updated{};std::uint64_t posOff{};double lastTraj{};int zeroReads{};std::string className;};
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
                if(posOff&&best<=120){
                    // Grenade/mortar discrimination (2026-11-19): decode the
                    // projectile's class name once at confirmation (cached,
                    // discovery-class cost) and log it — the label split lands
                    // after we see real frag vs mortar class names live.
                    std::string cname;
                    if(const auto klass=reader.Ptr(a+O::UObjectClass)){
                        std::uint32_t cid{};
                        if(reader.Read(klass+0x18,cid)&&cid)cname=reader.Name(cid);
                    }
                    Log("Grenades: LIVE 0x%llX fuse %.1f at %.0f m (pos +0x%02llX, class '%s')",static_cast<unsigned long long>(a),f1,best,static_cast<unsigned long long>(posOff),cname.c_str());
                    live[a]={pos,f1,now,posOff,0,0,cname};}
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
                Log("  nade traj 0x%llX (%s): %.0f,%.0f,%.0f fuse %.1f | %.0f m from you",static_cast<unsigned long long>(it->first),
                    t.className.c_str(),t.pos.x,t.pos.y,t.pos.z,t.fuse,(t.pos-localPos).Length()/100.);}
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
static ComPtr<ID3D11Device> device;
static ComPtr<ID3D11DeviceContext> context;
static ComPtr<IDXGISwapChain1> swap;
static HANDLE frameLatencyWait=nullptr; // waitable swap chain handle; nullptr if unavailable
static UINT swapFlags=0;                // flags the chain was created with (ResizeBuffers must match)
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
    desc.Flags=DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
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
    swapFlags=desc.Flags;
    {
        ComPtr<IDXGISwapChain2> chain2;
        if(FAILED(hr=swap.As(&chain2)))Log("Frame pacing: fallback (IDXGISwapChain2 unavailable, 0x%08lX)",static_cast<unsigned long>(hr));
        else if(FAILED(hr=chain2->SetMaximumFrameLatency(1)))Log("Frame pacing: fallback (SetMaximumFrameLatency failed, 0x%08lX)",static_cast<unsigned long>(hr));
        else if(!(frameLatencyWait=chain2->GetFrameLatencyWaitableObject()))Log("Frame pacing: fallback (no waitable object)");
        else Log("Frame pacing: waitable swap chain, max latency 1");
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
        if(GraphicsError(swap->ResizeBuffers(0,LOWORD(l),HIWORD(l),DXGI_FORMAT_UNKNOWN,swapFlags),"Resize")||!CreateTarget())running=false;return 0;}
    if(message==WM_ERASEBKGND)return 1;
    if(message==WM_DESTROY){running=false;PostQuitMessage(0);return 0;}
    return DefWindowProcW(window,message,w,l);
}
static bool Project(const Wardogs::ProjectionContext& projection,Wardogs::Vector v,ImVec2& out){
    double x{},y{};if(!projection.Project(v,x,y))return false;out={float(x),float(y)};return true;
}
static ImU32 PackedColor(ImVec4 color){
    // The HDMI fuser keys near-black out as transparent: lift every color so it
    // survives once blended onto the black backdrop (FuserColors.h).
    return ImGui::ColorConvertFloat4ToU32(FuserColors::OverBlack(color));
}
// Border rings around radar/map blips: the outline color default is near-black
// at 0.9 alpha, which reads as "no border" on the premultiplied DComp chain.
// Blip borders always draw fully opaque regardless of the outline alpha.
static ImU32 PackedOpaque(ImVec4 color){color.w=1.f;return PackedColor(color);}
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
    // Same filter as the ESP (review 2026-11-20): squadmates always, in the
    // squad color; with team check on, only confirmed enemies otherwise.
    // Faction colors come from the decoded faction tag name — the numeric
    // team byte is unverified post-season (team is always -1).
    auto factionSlot=[](const std::string& faction){
        std::string lower=faction;for(auto& c:lower)c=char(std::tolower(static_cast<unsigned char>(c)));
        if(lower.find("lonestar")!=std::string::npos)return int(MapLonestar);
        if(lower.find("valkyra")!=std::string::npos)return int(MapValkyra);
        if(lower.find("manticore")!=std::string::npos)return int(MapManticore);
        return int(MapUnknown);
    };
    for(const auto& p:frame.players){
        if(p.pawn==frame.local.pawn||p.dead||(!opts.downed&&p.downed)||!p.position.Valid()||
            (p.position-frame.local.position).Length()>opts.mapRange*100.)continue;
        const bool squad=opts.squadEsp&&IsSquadMember(frame,p);
        if(opts.team&&!squad&&Wardogs::TeamRelation(frame.local,p)!=Wardogs::Relation::Enemy)continue;
        double x{},y{};if(!map.Project(p.position,x,y))continue;
        int slot=squad?int(SquadColor):factionSlot(p.faction);
        if(!squad&&slot==MapUnknown&&p.team>=0&&p.team<3)slot=MapLonestar+p.team;
        const ImVec2 point{float(x),float(y)};
        draw->AddCircleFilled(point,3.5f+float(opts.radarBlipBorder),PackedColor(opts.colors[slot]),12);
    }
    draw->PopClipRect();return true;
}
// Frame-time telemetry: rolling per-stage samples logged every 15 s so render
// dips can be attributed to CPU (draw/radar/menu) vs composition (present).
// Render thread only; overhead is a few clock reads and vector pushes per frame.
struct FrameProfiler {
    enum Stage { DrawStage, RadarStage, MenuStage, RenderStage, PresentStage, CameraStage, WaitStage, StageCount };
    static constexpr const char* names[StageCount]={"draw","radar","menu","render","present","camera","wait"};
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
        DWM_TIMING_INFO timing{};timing.cbSize=sizeof(timing);
        if(SUCCEEDED(DwmGetCompositionTimingInfo(nullptr,&timing))&&timing.rateRefresh.uiDenominator)
            Log("refresh %.3f Hz",double(timing.rateRefresh.uiNumerator)/timing.rateRefresh.uiDenominator);
        for(auto& v:samples)v.clear();
        windowStart=now;
    }
};
// Latency compensation slider, shared by the render loop and MotionTest.
// Below 0: replay between real captures at now+latency, projected with the
// live camera read. 0 and above: predict players and camera to now+latency.
struct MotionView {
    Wardogs::Prediction::CameraPredictor camera;
    bool hasCamera=false;double lastLive=0;
    double lastSpanMs=-1; // diagnostics: camera extrapolation this frame, -1 when not predicted
    std::pair<std::uint64_t,std::uint64_t> identity{};
    // Camera history from another world or local pawn must not steer prediction.
    void Follow(std::pair<std::uint64_t,std::uint64_t> current){
        if(current!=identity){camera.Reset();hasCamera=false;identity=current;}
    }
    // Live-test trace (2026-11-24): the nearest drawn skeleton within 10 m,
    // chosen from the previous frame, has its prediction internals recorded.
    std::uint64_t tracePawn=0;mutable Wardogs::PlayerTrace trace;Wardogs::PredictStats lastStats;
    // Order per frame: Feed the camera readings, then Sample. The camera is
    // predicted first and players are placed relative to it (live 2026-11-24
    // trace: predicting player and camera separately let two noisy speed
    // estimates disagree by 30 cm-1.5 m in a helicopter). One path for every
    // compensation value: the target is the start of the game frame in effect
    // at now+compensation (the game image steps once per frame; predicting a
    // continuous time glided between those steps and showed as snapping when
    // panning, live 2026-11-24), up to MaxBack in the past.
    Wardogs::PredictStats Sample(const Wardogs::VisualMotion& motion,Wardogs::Frame& frame,double now,int latencyMs) {
        double gridStart{},gridPeriod{};motion.FrameGrid(gridStart,gridPeriod);
        const double target=Wardogs::Prediction::FrameTarget(now+latencyMs/1000.,framePacer,gridStart,gridPeriod);
        trace={};lastSpanMs=-1;
        if(!hasCamera){lastStats=motion.PredictInto(frame,now,target,nullptr,tracePawn,&trace);return lastStats;}
        const auto predicted=camera.Predict(target); // fov from the latest reading
        lastSpanMs=camera.LastSpan()*1000.;
        const auto stats=lastStats=motion.PredictInto(frame,now,target,&predicted.location,tracePawn,&trace);
        if(frame.valid)frame.camera=predicted;
        return stats;
    }
    // Nearest posed player within 10 m, sticky: the current one is kept while it
    // stays posed and in range unless another is under 60% of its distance (the
    // nearest flipped between three helicopter passengers every few frames,
    // live 2026-11-26, so no single player's history could be read).
    // Before that: the posed player nearest the crosshair (pelvis within 12% of
    // the screen height of its centre, any distance), so aiming at a
    // misbehaving skeleton traces it (live 2026-11-26: the players worth tracing
    // were 60-145 m away). Kept while within twice that radius unless another
    // is under half its distance from the centre.
    void PickTracePawn(const Wardogs::Frame& frame,double width,double height){
        const double radius=.12*height,cx=width/2,cy=height/2;
        std::uint64_t aimed=0,nearest=0;double aimBest=radius,best=1000.,currentAim=-1,current=-1;
        for(const auto& p:frame.players){
            if(!p.hasBones||!p.boneValid[5])continue;
            double x{},y{};
            if(Wardogs::Project(frame.camera,p.bones[5],width,height,x,y)){
                const double s=std::hypot(x-cx,y-cy);
                if(p.pawn==tracePawn&&s<2*radius)currentAim=s;
                if(s<aimBest){aimBest=s;aimed=p.pawn;}
            }
            const double d=(p.bones[5]-frame.camera.location).Length();
            if(p.pawn==tracePawn&&d<1000.)current=d;
            if(d<best){best=d;nearest=p.pawn;}
        }
        if(currentAim>=0){if(aimed&&aimBest<currentAim*.5)tracePawn=aimed;return;}
        if(aimed){tracePawn=aimed;return;}
        if(current<0||best<current*.6)tracePawn=nearest;
    }
    // live: a real camera read completed at liveTime, or nullptr when none this
    // frame (rate-limited or failed); prediction then continues from existing
    // history. Once no live read has arrived for MaxSpan, the history is dropped
    // and the streamed snapshot camera is used until reads resume.
    // motion: the newest capture also carries a camera reading (every capture
    // reads the camera block), but its timestamp is the middle of a ~5 ms
    // transfer, so it can be off by a few ms against our precisely timed live
    // reads; mixing the two made the turn-rate fit zig-zag (a wiggle on distant
    // skeletons during slow pans, live 2026-11-24). It is used only when the
    // live read was skipped this frame and it is newer than anything the
    // predictor already has (the case it exists for: ~30% of live reads skip
    // while that very capture holds the device).
    double fedCapture=0;int liveSamples=0,captureSamples=0;
    // Game frame grid learned from the live camera reads (see FrameTarget).
    Wardogs::Prediction::FramePacer framePacer;
    void Feed(double now,const Wardogs::Camera* live,double liveTime=0,const Wardogs::VisualMotion* motion=nullptr){
        auto add=[&](const Wardogs::Camera& c,double t){camera.Add(t,c);hasCamera=true;lastLive=std::max(lastLive,t);};
        if(live){add(*live,liveTime);++liveSamples;framePacer.Observe(liveTime);} // live reads are game-frame stamped
        if(motion){
            double t=0;const auto* newest=motion->Newest(t);
            if(newest&&newest->valid&&t>fedCapture){
                fedCapture=t;
                if(!live&&t>camera.LastRead()+.001){add(newest->camera,t);++captureSamples;}
            }
        }
        if(hasCamera&&now-lastLive>Wardogs::Prediction::MaxSpan){camera.Reset();hasCamera=false;}
    }
};
// Per-frame prediction trace (2026-11-24 helicopter rubber-banding hunt): one
// CSV row per drawn frame for the traced player, next to the executable.
// "raw" columns come from the newest capture alone (that capture's own camera
// and pelvis), so raw_rel = raw pelvis - raw camera shows whether the game's
// data itself jumps; pred_rel = drawn pelvis - drawn camera is what is shown.
struct PredictionTrace {
    std::FILE* file=nullptr;long rows=0;static constexpr long MaxRows=120000; // ~20 min at 100 Hz
    ~PredictionTrace(){if(file)std::fclose(file);}
    void Write(const std::filesystem::path& path,double now,int latencyMs,const Wardogs::Frame& frame,const MotionView& view,
               const Wardogs::VisualMotion& motion,bool live,double liveTime,double liveGameTime){
        const auto& t=view.trace;
        if(!t.found||rows>=MaxRows)return;
        if(!file){
            file=_wfopen(path.c_str(),L"w");
            if(!file)return;
            std::fprintf(file,"now,pawn,cap_posed,downed,dead,posed_t,backfill_t,comp_ms,live,live_t,live_game,"
                "cam_x,cam_y,cam_z,cam_pitch,cam_yaw,cam_latest_t,cam_last_read,cam_span_ms,cam_still,cam_vx,cam_vy,cam_vz,cam_yaw_rate,"
                "cap_t,cap_cam_x,cap_cam_y,cap_cam_z,cap_pelvis_x,cap_pelvis_y,cap_pelvis_z,"
                "posed,anchored,boundary,pelvis_broken,untrusted,root_n,pelvis_n,root_t,root_seen,pelvis_t,pelvis_seen,"
                "raw_pelvis_x,raw_pelvis_y,raw_pelvis_z,pelvis_vx,pelvis_vy,pelvis_vz,pelvis_slope_x,pelvis_slope_y,pelvis_slope_z,"
                "pred_pelvis_x,pred_pelvis_y,pred_pelvis_z,raw_rel_x,raw_rel_y,raw_rel_z,pred_rel_x,pred_rel_y,pred_rel_z,"
                "cap_local_x,cap_local_y,cap_local_z,raw_rel_local_x,raw_rel_local_y,raw_rel_local_z,from_local,eye_x,eye_y,eye_z\n");
            Log("Trace: writing %ls",path.c_str());
        }
        double capTime=0;const auto* newest=motion.Newest(capTime);
        Wardogs::Vector capCam,capPelvis,capLocal;bool capOk=false;
        if(newest){
            capCam=newest->camera.location;capLocal=newest->local.position;
            for(const auto& p:newest->players)if(p.pawn==view.tracePawn&&p.hasBones&&p.boneValid[5]){capPelvis=p.bones[5];capOk=true;break;}
        }
        const auto& cam=view.camera;
        const auto rawRel=capOk?capPelvis-capCam:Wardogs::Vector{};
        const auto rawRelLocal=capOk?capPelvis-capLocal:Wardogs::Vector{};
        const auto predRel=t.predictedPelvis-frame.camera.location;
        std::fprintf(file,"%.6f,%llx,%d,%d,%d,%.6f,%.6f,%d,%d,%.6f,%.6f,"
            "%.2f,%.2f,%.2f,%.4f,%.4f,%.6f,%.6f,%.2f,%d,%.1f,%.1f,%.1f,%.2f,"
            "%.6f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,"
            "%d,%d,%d,%d,%d,%d,%d,%.6f,%.6f,%.6f,%.6f,"
            "%.2f,%.2f,%.2f,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,"
            "%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,"
            "%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%d,%.2f,%.2f,%.2f\n",
            now,static_cast<unsigned long long>(view.tracePawn),capOk?1:0,t.downed?1:0,t.dead?1:0,t.posedTime,t.backfillTime,latencyMs,live?1:0,liveTime,liveGameTime,
            frame.camera.location.x,frame.camera.location.y,frame.camera.location.z,frame.camera.rotation.x,frame.camera.rotation.y,
            cam.LatestTime(),cam.LastRead(),cam.LastSpan()*1000.,cam.LastStill()?1:0,cam.LastVelocity().x,cam.LastVelocity().y,cam.LastVelocity().z,cam.LastAngular().y,
            capTime,capCam.x,capCam.y,capCam.z,capPelvis.x,capPelvis.y,capPelvis.z,
            t.posed,t.anchored,t.boundary,t.pelvisBroken,t.untrusted,t.rootUpdates,t.pelvisUpdates,t.rootTime,t.rootSeen,t.pelvisTime,t.pelvisSeen,
            t.rawPelvis.x,t.rawPelvis.y,t.rawPelvis.z,t.pelvisVelocity.x,t.pelvisVelocity.y,t.pelvisVelocity.z,t.pelvisSlope.x,t.pelvisSlope.y,t.pelvisSlope.z,
            t.predictedPelvis.x,t.predictedPelvis.y,t.predictedPelvis.z,rawRel.x,rawRel.y,rawRel.z,predRel.x,predRel.y,predRel.z,
            capLocal.x,capLocal.y,capLocal.z,rawRelLocal.x,rawRelLocal.y,rawRelLocal.z,view.lastStats.fromLocal?1:0,view.lastStats.eye.x,view.lastStats.eye.y,view.lastStats.eye.z);
        if(++rows%500==0)std::fflush(file);
        if(rows==MaxRows){std::fflush(file);Log("Trace: %ld rows written, stopped.",rows);}
    }
};
// Freshness telemetry, logged every 15 s: averages over frames that predicted,
// sums of capped/boundary players, and camera predictor deltas for the window.
// Camera reads: live-camera device attempts and how many were skipped because
// the device was busy (TryTransfer); the camera stage p95 is in the Frame line.
struct FreshnessTelemetry {
    double windowStart=0,ageSum=0;long long playerSum=0;int frames=0,capped=0,boundaries=0,cameraResets=0,cameraCapped=0,cameraAttempts=0,cameraBusy=0;
    std::vector<float> cameraSpans; // ms the camera was extrapolated, per predicted frame
    void Add(const Wardogs::PredictStats& s){++frames;ageSum+=s.newestAgeMs;playerSum+=s.players;capped+=s.capped;boundaries+=s.boundaries;stale+=s.stale;inconsistent+=s.inconsistent;}
    long long stale=0; // updates left out as a frame behind their path (stale)
    long long inconsistent=0; // newest captures whose camera and our character disagree (left out)
    void AddCameraSpan(double ms){if(ms>=0)cameraSpans.push_back(float(ms));}
    int liveFed=0,captureFed=0,clockStampedSeen=0,clockMismatchSeen=0;
    void Report(double now,int latencyMs,const Wardogs::Prediction::CameraPredictor& camera,int attempts,int busy,int liveSamples,int captureSamples,int clockStamped,int clockMismatch){
        if(!windowStart){windowStart=now;cameraResets=camera.resets;cameraCapped=camera.capped;cameraAttempts=attempts;cameraBusy=busy;liveFed=liveSamples;captureFed=captureSamples;clockStampedSeen=clockStamped;clockMismatchSeen=clockMismatch;return;}
        if(now-windowStart<15)return;
        const double age=frames?ageSum/frames:0;const int players=frames?int(std::lround(double(playerSum)/frames)):0;
        Log("Freshness: comp %d ms | newest capture age %.1f ms | players %d | capped %d | boundaries %d | stale updates left out %.2f per frame | inconsistent captures %.2f of last 7 | camera resets %d capped %d | camera reads %d skipped busy %d",
            latencyMs,age,players,capped,boundaries,frames?double(stale)/frames:0.,frames?double(inconsistent)/frames:0.,camera.resets-cameraResets,camera.capped-cameraCapped,attempts-cameraAttempts,busy-cameraBusy);
        // Camera extrapolation per frame: a large share of frames extrapolating
        // well past one game frame points at skipped reads as the drift source.
        if(!cameraSpans.empty()){
            std::sort(cameraSpans.begin(),cameraSpans.end());
            const double mean=std::accumulate(cameraSpans.begin(),cameraSpans.end(),0.)/cameraSpans.size();
            const auto over=std::count_if(cameraSpans.begin(),cameraSpans.end(),[](float v){return v>8.f;});
            Log("Camera prediction: extrapolated avg %.1f ms p95 %.1f ms max %.1f ms | frames over 8 ms %.1f%% | game frame ~%.1f ms (~%.0f FPS) | samples live %d capture %d | live reads game-timed %d frame changed mid-read %d",
                mean,cameraSpans[std::min(cameraSpans.size()-1,std::size_t(cameraSpans.size()*.95))],cameraSpans.back(),
                100.*over/cameraSpans.size(),camera.FramePeriod()*1000.,1./camera.FramePeriod(),liveSamples-liveFed,captureSamples-captureFed,
                clockStamped-clockStampedSeen,clockMismatch-clockMismatchSeen);
            cameraSpans.clear();
        }
        ageSum=0;playerSum=0;stale=0;inconsistent=0;frames=capped=boundaries=0;cameraResets=camera.resets;cameraCapped=camera.capped;cameraAttempts=attempts;cameraBusy=busy;liveFed=liveSamples;captureFed=captureSamples;clockStampedSeen=clockStamped;clockMismatchSeen=clockMismatch;windowStart=now;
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
    // Arm chains anchor at the neck and run straight out to the upper arm —
    // the old clavicle segments ({3,10}/{10,11} and {3,18}/{18,19}) drew the
    // shoulder line up along the spine (live feedback 2026-11-17). Slots:
    // 0-5 core, 6-9 left leg, 10-13 left arm, 14-17 right leg, 18-21 right arm.
    constexpr int edges[][2]={{0,1},{1,2},{2,3},{3,4},{4,5},{5,6},{6,7},{7,8},{8,9},{1,11},{11,12},{12,13},{5,14},{14,15},{15,16},{16,17},{1,19},{19,20},{20,21}};
    for(const auto& p:frame.players){
        if(p.dead||(!opts.downed&&p.downed))continue;
        // Squad members render even when team check hides friendlies, and
        // always in the squad color — they are the friendlies you actually
        // need to track. Toggleable: off treats them as ordinary players.
        const bool squad=opts.squadEsp&&IsSquadMember(frame,p);
        if(opts.team&&!squad&&Wardogs::TeamRelation(frame.local,p)!=Wardogs::Relation::Enemy)continue;
        const float meters=float((p.position-frame.local.position).Length()/100.);
        if(!std::isfinite(meters))continue;
        // Occluded enemies (visibility offsets verified + tint on) render at
        // 45% alpha; recently-rendered enemies keep full color.
        const bool occluded=opts.visibilityTint&&p.visible==0;
        auto color=[&](ColorSlot slot){auto c=opts.colors[p.downed?DownedColor:squad?SquadColor:slot];if(occluded)c.w*=.45f;return PackedColor(c);};
        auto outlineVec=opts.colors[OutlineColor];if(occluded)outlineVec.w*=.45f;
        const auto outline=PackedColor(outlineVec);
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
        // Head circle (2026-11-19): skeleton slot 0 is the head (also the box
        // top); skeletons otherwise end at the neck. Radius = body height/12
        // (slightly over anatomical ~1/15 for readability). Unfilled ring,
        // outline pass underneath like the bone lines (2026-11-20).
        if(opts.skeleton&&opts.skeletonHead&&p.boneValid[0]){
            double hx{},hy{};
            if(projection.Project(p.bones[0],hx,hy)){
                const float r=std::clamp(rawHeight/12.f,2.5f,30.f);
                const ImVec2 c{float(hx),float(hy)};
                draw->AddCircle(c,r,outline,0,3.f*scale);
                draw->AddCircle(c,r,color(BoneColor),0,1.5f*scale);
            }
        }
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
// Radar dump on each ESP toggle (2026-12-03 stray red dot under the player
// with no enemy in sight): every player within 25 m horizontally of you, from
// the same frame the radar just drew. The radar is flat, so dz tells a player
// on another floor apart from a bad entry. Flags for the bad-entry cases:
// retained = kept from an earlier roster scan after a failed read; restored =
// not in the newest capture, filled in from an older sample; self = shares
// your player state or root component (you counted as a second player).
static void LogNearbyRadar(const Wardogs::Frame* frame,const Wardogs::VisualMotion& motion,const Settings& opts){
    if(!frame||!frame->valid||!frame->local.position.Valid()){Log("Radar dump: no radar frame");return;}
    constexpr double Range=2500.; // cm
    const auto& local=frame->local;
    double newestTime=0;const auto* newest=motion.Newest(newestTime);
    auto inNewest=[&](const Wardogs::Player& p){
        if(!newest)return false;
        for(const auto& q:newest->players)if(q.pawn==p.pawn&&q.state==p.state)return true;
        return false;};
    const auto localRoot=local.motion?local.motion->root:0;
    int enemies=0,shown=0;
    for(const auto& p:frame->players){
        const bool squad=opts.squadRadar&&IsSquadMember(*frame,p);
        if(squad?!p.dead:Wardogs::Radar::Visible(*frame,p,opts.radarDowned))++shown;
        if(Wardogs::TeamRelation(local,p)==Wardogs::Relation::Enemy)++enemies;
    }
    Log("Radar dump: you at (%.0f, %.0f, %.0f) pawn %llx state %llx downed %d | players %d, enemies %d, on radar %d, range %d m%s",
        local.position.x,local.position.y,local.position.z,static_cast<unsigned long long>(local.pawn),static_cast<unsigned long long>(local.state),
        local.downed?1:0,int(frame->players.size()),enemies,shown,opts.radarRange,opts.radarSmoothing?" (smoothed)":" (latest)");
    int nearby=0;
    for(const auto& p:frame->players){
        const auto d=p.position-local.position;
        const double flat=std::hypot(d.x,d.y);
        if(flat>Range)continue;
        ++nearby;
        const bool squad=opts.squadRadar&&IsSquadMember(*frame,p);
        const bool drawn=squad?!p.dead:Wardogs::Radar::Visible(*frame,p,opts.radarDowned);
        const auto rel=Wardogs::TeamRelation(local,p);
        const bool self=(local.state&&p.state==local.state)||(localRoot&&p.motion&&p.motion->root==localRoot);
        Log("  %s %.1f m (dx %.1f dy %.1f dz %+.1f m) | %s%s | life %d downed %d dead %d health %d | visible %d bones %d | pawn %llx state %llx faction %u team %d | retained %d restored %d self %d",
            drawn?(squad?"SQUAD":p.downed?"DOWNED":"RED"):"hidden",flat/100.,d.x/100.,d.y/100.,d.z/100.,
            rel==Wardogs::Relation::Enemy?"enemy":rel==Wardogs::Relation::Friendly?"friendly":"unknown",squad?" squad":"",
            p.lifeKind,p.downed?1:0,p.dead?1:0,p.health,p.visible,p.hasBones?1:0,
            static_cast<unsigned long long>(p.pawn),static_cast<unsigned long long>(p.state),p.factionId,p.team,
            p.retained?1:0,inNewest(p)?0:1,self?1:0);
    }
    if(!nearby)Log("  nobody within %.0f m",Range/100.);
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
    draw->AddCircleFilled(center,radius,FuserColors::Packed(FuserColors::PanelBg),96);
    draw->AddCircle(center,radius,border,96,1.5f);
    draw->AddCircle(center,plotRadius*.5f,grid,64);
    draw->AddLine({center.x-plotRadius,center.y},{center.x+plotRadius,center.y},grid);
    draw->AddLine({center.x,center.y-plotRadius},{center.x,center.y+plotRadius},grid);
    const bool ready=frame&&frame->valid&&frame->local.position.Valid()&&std::isfinite(frame->camera.rotation.y);
    if(ready){
        // While downed, lock the radar north-up: the crawl/killcam camera yaw
        // would otherwise spin the plot exactly when a stable reference
        // matters most. Unlocks on revive/respawn (local.downed clears).
        // Lock yaw is -90, not 0: game yaw 0 faces +X = EAST (live-verified
        // convention -Y=N, +X=E), so yaw -90 is what puts N up and E right.
        const double radarYaw=(opts.radarDownedLock&&frame->local.downed)?-90.:frame->camera.rotation.y;
        if(opts.compass){
            // Compass rose: cardinal letters + ticks rotate with the camera,
            // using the same math as Radar::Projection (camera-forward = up).
            // Convention (live-verified 2026-11-17): world -Y = N, +X = E, so
            // camera yaw acts like a compass heading.
            const double yaw=std::remainder(radarYaw,360.)*3.141592653589793/180.;
            const double cs=std::cos(yaw),sn=std::sin(yaw);
            auto spot=[&](double dx,double dy,float ring){
                return ImVec2{center.x+float((-dx*sn+dy*cs))*ring,center.y+float(-(dx*cs+dy*sn))*ring};};
            for(int i=0;i<8;++i){
                const double a=i*3.141592653589793/4.;
                draw->AddCircleFilled(spot(std::cos(a),std::sin(a),radius-3.f),1.5f,grid,8);
            }
            static const struct {const char* label;double dx,dy;} cardinals[]={{"N",0,-1},{"E",1,0},{"S",0,1},{"W",-1,0}};
            auto font=ImGui::GetFont();
            for(const auto& c:cardinals){
                const auto at=spot(c.dx,c.dy,radius-13.f);
                const auto extent=font->CalcTextSizeA(13.f,FLT_MAX,0,c.label);
                const bool north=c.label[0]=='N';
                draw->AddText(font,13.f,{at.x-extent.x*.5f,at.y-extent.y*.5f},north?IM_COL32(235,240,245,255):IM_COL32(150,175,200,235),c.label);
            }
        }
        const Wardogs::Radar::Projection projection(frame->local.position,radarYaw,opts.radarRange);
        for(const auto& player:frame->players){
            // Squad members always show (in the squad color; orange when
            // downed — you want to find them for the revive). Enemies follow
            // the standard visibility filter. Toggleable: off treats
            // squadmates as ordinary players.
            const bool squad=opts.squadRadar&&IsSquadMember(*frame,player);
            if(squad){if(player.dead)continue;}
            else if(!Wardogs::Radar::Visible(*frame,player,opts.radarDowned))continue;
            double x{},y{};if(!projection.Project(player.position,x,y))continue;
            const ImVec2 point{center.x+float(x)*plotRadius,center.y+float(y)*plotRadius};
            // Blip + border share the blip's own color; the border slider
            // just grows the dot (live feedback 2026-11-17).
            draw->AddCircleFilled(point,3.5f+float(opts.radarBlipBorder),player.downed?PackedColor(opts.colors[DownedColor]):squad?PackedColor(opts.colors[SquadColor]):IM_COL32(255,95,105,255),16);
        }
        if(opts.grenades&&opts.grenadeRadar){
            std::shared_ptr<const std::vector<GrenadeBlip>> nades;{std::lock_guard lock(stateMutex);nades=grenadeView;}
            for(const auto& n:*nades){
                double x{},y{};if(!projection.Project(n.position,x,y))continue;
                const ImVec2 point{center.x+float(x)*plotRadius,center.y+float(y)*plotRadius};
                draw->AddCircleFilled(point,3.f+float(opts.radarBlipBorder),PackedColor(opts.colors[GrenadeColor]),12);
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
// Squad panel position is a percentage of the free screen area, same
// convention as the radar (0/0 = top-left, 100/100 = bottom-right).
static ImVec2 SquadPanelPos(const Settings& opts,float width,float height,float panelW,float panelH){
    return {24.f+std::max(0.f,width-48.f-panelW)*(opts.squadX/100.f),
            24.f+std::max(0.f,height-48.f-panelH)*(opts.squadY/100.f)};
}
// Squad status panel: squadmate names + health bars. Members are roster
// players whose squad Guid matches the local player's (chain verified
// 2026-11-15). Names come from the discovery scan, which is kept on whenever
// the panel is enabled even if ESP names are off.
static void DrawSquadPanel(const Wardogs::Frame* frame,const Settings& opts,float width,float height){
    if(!opts.squadPanel||!frame||!frame->valid)return;
    std::vector<const Wardogs::Player*> members;
    for(const auto& p:frame->players)if(IsSquadMember(*frame,p))members.push_back(&p);
    if(members.empty())return;
    std::sort(members.begin(),members.end(),[](const auto* a,const auto* b){return a->name<b->name;});
    const float rowH=22.f,panelW=196.f,panelH=32.f+rowH*members.size();
    const ImVec2 pos=SquadPanelPos(opts,width,height,panelW,panelH);
    auto draw=ImGui::GetBackgroundDrawList();
    auto font=ImGui::GetFont();
    draw->AddRectFilled(pos,{pos.x+panelW,pos.y+panelH},FuserColors::Packed(FuserColors::PanelBg),6.f);
    draw->AddRect(pos,{pos.x+panelW,pos.y+panelH},IM_COL32(117,149,176,230),6.f,0,1.5f);
    draw->AddText(font,14.f,{pos.x+10,pos.y+7},IM_COL32(225,235,245,255),"SQUAD");
    char count[8];std::snprintf(count,sizeof(count),"%zu",members.size());
    draw->AddText(font,11.f,{pos.x+panelW-30,pos.y+9},IM_COL32(117,149,176,235),count);
    for(size_t i=0;i<members.size();++i){
        const auto& p=*members[i];
        const float y=pos.y+30.f+rowH*i;
        const auto nameColor=p.downed?PackedColor(opts.colors[DownedColor]):IM_COL32(225,235,245,255);
        draw->PushClipRect({pos.x+8,y},{pos.x+panelW-88.f,y+rowH},true);
        draw->AddText(font,13.f,{pos.x+10,y+3},nameColor,p.name.empty()?"?":p.name.c_str());
        draw->PopClipRect();
        if(p.health>=0){
            const float barW=62.f,barH=7.f,bx=pos.x+panelW-14.f-barW,by=y+6.f;
            const float hp=std::clamp(p.health/100.f,0.f,1.f);
            const ImU32 hc=PackedColor(hp>.5f?Blend(opts.colors[HealthMid],opts.colors[HealthHigh],(hp-.5f)*2):Blend(opts.colors[HealthLow],opts.colors[HealthMid],hp*2));
            draw->AddRectFilled({bx-1,by-1},{bx+barW+1,by+barH+1},PackedOpaque(opts.colors[OutlineColor]),3.f);
            if(hp>0)draw->AddRectFilled({bx,by},{bx+barW*hp,by+barH},hc,3.f);
        }
    }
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
    ImGui::Spacing();changed|=ImGui::Checkbox("Enable ESP",&edit.esp);
    if(ImGui::IsItemHovered())ImGui::SetTooltip("F6 toggles ESP from anywhere (radar unaffected).\nThe same toggle works from the TARGET PC's keyboard (key code %d / 0x%02X, set EspToggleKey in the ini).",edit.espToggleKey,edit.espToggleKey);
    ImGui::SeparatorText("Player visuals");
    changed|=ImGui::Checkbox("Black background",&edit.blackBackground);
    changed|=ImGui::Checkbox("Box",&edit.box);ImGui::SameLine(215);changed|=ImGui::Checkbox("Skeleton",&edit.skeleton);
    if(edit.skeleton){
        ImGui::Indent(16);ImGui::TextDisabled("Skeleton detail:");ImGui::SameLine();
        changed|=ImGui::Checkbox("Arms",&edit.skeletonArms);ImGui::SameLine();
        changed|=ImGui::Checkbox("Hands",&edit.skeletonHands);ImGui::SameLine();
        changed|=ImGui::Checkbox("Feet",&edit.skeletonFeet);ImGui::SameLine();
        changed|=ImGui::Checkbox("Head",&edit.skeletonHead);ImGui::Unindent(16);
    }
    changed|=ImGui::Checkbox("Distance",&edit.distance);ImGui::SameLine(215);changed|=ImGui::Checkbox("Team check",&edit.team);
    changed|=ImGui::Checkbox("Player names",&edit.names);
    changed|=ImGui::Checkbox("Compact labels (faster)",&edit.compactLabels);
    changed|=ImGui::SliderInt("Motion update rate",&edit.motionHz,10,120,"%d Hz",ImGuiSliderFlags_AlwaysClamp);
    if(ImGui::IsItemHovered())ImGui::SetTooltip("Player position read rate. Higher = smoother motion, more DMA load. Default 60.");
    changed|=ImGui::SliderInt("Latency compensation",&edit.latencyMs,-40,80,"%d ms",ImGuiSliderFlags_AlwaysClamp);
    if(ImGui::IsItemHovered())ImGui::SetTooltip("Draws players and camera this far ahead to match the fused game picture. Each frame is matched to the game frame on screen at that time; below 0 looks back (up to 50 ms). Tune while flicking the camera.");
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
    changed|=ImGui::Checkbox("Visibility tint",&edit.visibilityTint);
    if(ImGui::IsItemHovered())ImGui::SetTooltip("Dims enemies whose mesh hasn't rendered recently (likely occluded). Full color = likely visible.");
    if(!Wardogs::Offsets::MeshLastRenderVerified)ImGui::TextDisabled("Visibility tint: offsets not verified yet (--watch-visible session pending).");
    ImGui::EndTabItem();
    }
    if(ImGui::BeginTabItem("Radar")){
        changed|=ImGui::Checkbox("Enable radar",&edit.radar);
        changed|=ImGui::Checkbox("Smooth radar movement",&edit.radarSmoothing);
        ImGui::TextWrapped(edit.radarSmoothing?"Smooth movement follows the latency compensation setting (no extra delay at 0 ms and above).":"Latest readings respond sooner but may look stepped.");
        changed|=ImGui::SliderInt("Radar range",&edit.radarRange,10,1000,"%d m",ImGuiSliderFlags_AlwaysClamp);
        changed|=ImGui::SliderInt("Radar size",&edit.radarSize,160,400,"%d px",ImGuiSliderFlags_AlwaysClamp);
        changed|=ImGui::SliderInt("Blip border size",&edit.radarBlipBorder,0,6,"%d px",ImGuiSliderFlags_AlwaysClamp);
        if(ImGui::IsItemHovered())ImGui::SetTooltip("Extra thickness around radar/map dots, drawn in the dot's own color.");
        changed|=ImGui::SliderInt("Radar position X",&edit.radarX,0,100,"%d%%",ImGuiSliderFlags_AlwaysClamp);
        changed|=ImGui::SliderInt("Radar position Y",&edit.radarY,0,100,"%d%%",ImGuiSliderFlags_AlwaysClamp);
        if(ImGui::IsItemHovered())ImGui::SetTooltip("0/0 = top-left corner, 100/100 = bottom-right.");
        changed|=ImGui::Checkbox("Show downed enemies",&edit.radarDowned);
        changed|=ImGui::Checkbox("Lock radar north while downed",&edit.radarDownedLock);
        if(ImGui::IsItemHovered())ImGui::SetTooltip("While you are downed, the radar stops following your camera and stays north-up. Unlocks on revive/respawn.");
        changed|=ImGui::Checkbox("Compass rose",&edit.compass);
        if(ImGui::IsItemHovered())ImGui::SetTooltip("Rotating N/E/S/W ring around the radar edge. N = in-game north.");
        ImGui::SeparatorText("Squad");
        changed|=ImGui::Checkbox("Squad status panel",&edit.squadPanel);
        if(ImGui::IsItemHovered())ImGui::SetTooltip("Squadmate names + health bars. Only appears when you are in a squad.");
        if(edit.squadPanel){
            changed|=ImGui::SliderInt("Squad panel X",&edit.squadX,0,100,"%d%%",ImGuiSliderFlags_AlwaysClamp);
            changed|=ImGui::SliderInt("Squad panel Y",&edit.squadY,0,100,"%d%%",ImGuiSliderFlags_AlwaysClamp);
            if(ImGui::IsItemHovered())ImGui::SetTooltip("0/0 = top-left corner, 100/100 = bottom-right.");
        }
        changed|=ImGui::Checkbox("Squad members on ESP",&edit.squadEsp);
        if(ImGui::IsItemHovered())ImGui::SetTooltip("Squadmates render in the squad color even with team check on. Off: treated as ordinary players.");
        changed|=ImGui::Checkbox("Squad members on radar",&edit.squadRadar);
        if(ImGui::IsItemHovered())ImGui::SetTooltip("Squadmates always show on the radar in the squad color. Off: standard visibility rules.");
        ImGui::TextWrapped("Top follows your camera (or north while downed, if locked). Range is horizontal distance. Only confirmed enemies are shown.");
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
                    edit.colors[i]=FuserColors::OverBlack(edit.colors[i]); // no near-black picks: the fuser would hide them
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
    ImGui::Text("Draw %.0f FPS | Read %.1f Hz | Comp %d ms",ImGui::GetIO().Framerate,hz,edit.latencyMs);
    ImGui::TextDisabled("DELETE: show / hide menu    END: exit");
    if(ImGui::Button("Exit application",{ -1,32 }))running=false;
    const auto position=ImGui::GetWindowPos(),size=ImGui::GetWindowSize();
    menuBounds={LONG(position.x),LONG(position.y),LONG(position.x+size.x),LONG(position.y+size.y)};
    ImGui::End();
    if(changed){std::lock_guard lock(stateMutex);if(Wardogs::PolicyNeedsRescan(MakePolicy(settings),MakePolicy(edit))||edit.esp!=settings.esp||edit.radar!=settings.radar||edit.names!=settings.names||edit.weapon!=settings.weapon||edit.squadPanel!=settings.squadPanel)rescan=true;settings=edit;}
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
// Drives the latency slider path with 60 Hz synthetic captures of 100 players
// and a camera moving together at 100 units/s along y (projected x stays 384).
// Every compensation value takes the one prediction path: a 120 Hz live camera
// feeds the predictor and players must track the constant-velocity truth at
// now+compensation (negative values look back, up to MaxBack). Captures are stamped half a
// render tick before arrival so no render target lands exactly on a capture.
// Live reads stop for ticks 600..659: prediction continues for
// up to MaxSpan, then the streamed snapshot camera must be used until reads resume.
static bool MotionTest(int latencyMs){
    Wardogs::VisualMotion motion;MotionView view;Wardogs::Frame f;double previous{},lastLive{};bool started=false,previousStepping=false;int advances=0,fallbacks=0;
    auto truth=[](double t){return (t-30)*100;};
    for(int tick=0;tick<960;++tick){
        const double now=30+tick/120.;
        if(tick%2==0){const double captured=now-1/240.;auto c=TestFrame(0);double y=truth(captured);c.camera.location.y=y;c.local.position={0,y,-170}; /* our character rides with the camera */for(auto& p:c.players){p.position.y+=y;for(auto& b:p.bones)b.y+=y;}motion.Push(std::move(c),captured);}
        view.Follow(motion.Identity());
        const bool dropped=tick>=600&&tick<660;
        Wardogs::Camera live{};live.fov=90;live.location.y=truth(now);
        const bool liveRead=!dropped;if(liveRead)lastLive=now;
        view.Feed(now,liveRead?&live:nullptr,now);
        view.Sample(motion,f,now,latencyMs);
        if(tick<240)continue;if(!f.valid||f.players.size()!=100)return false;
        const auto& p=f.players[0];
        // Camera truth checks only while the prediction span stays under MaxSpan
        // (beyond it extrapolation is capped by design) and not on the first tick
        // after reads resume (a single sample predicts no motion yet).
        // The frame-matched target: live reads here are stamped on the render
        // ticks, so that is the learned game frame grid.
        double gridStart{},gridPeriod{};motion.FrameGrid(gridStart,gridPeriod);
        const double target=Wardogs::Prediction::FrameTarget(now+latencyMs/1000.,view.framePacer,gridStart,gridPeriod);
        const double gap=now-lastLive;
        const bool fallback=gap>Wardogs::Prediction::MaxSpan+.005;
        const bool settled=gap+latencyMs/1000.<Wardogs::Prediction::MaxSpan-.002&&tick!=660;
        if(fallback){
            const auto* snapshot=motion.Latest(now);
            // No live camera: the captures' own camera readings are extrapolated.
            if(!snapshot||std::abs(f.camera.location.y-truth(target))>1e-3)return false;
            ++fallbacks;
        } else if(settled){
            double x{},y{};if(!Wardogs::Project(f.camera,p.position,1920,1080,x,y))return false;
            if(std::abs(x-384)>1.)return false;
            // The camera must sit on the truth at now+latency (so x is not
            // trivially 384 from two stale views).
            if(std::abs(f.camera.location.y-truth(target))>1e-3)return false;
        }
        // The first player advances every frame, except while live camera reads are missing: players are placed around
        // the camera the frame is drawn from, so once that camera's extrapolation
        // hits MaxSpan (unsettled) or falls back to the newest capture's camera,
        // they step with it. The screen stays right: frame and players share it.
        const double moved=p.position.y;
        const bool stepping=!settled||fallback||previousStepping;previousStepping=!settled||fallback;
        if(started&&!stepping){double delta=moved-previous;if(delta<=.01||delta>=2)return false;++advances;}previous=moved;started=true;
    }return advances>=650&&fallbacks>=40;
}
static bool MotionTest(){return MotionTest(-25)&&MotionTest(20);}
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
// camera for this frame. Returns true only for a real, valid read (into
// 'camera', with 'readTime' = when the transfer completed); rate-limited skips,
// busy-device skips and failures return false. The device lock is only tried,
// never waited on: blocking behind the motion scatter (several ms) can push
// the frame past vsync, while a skipped read is harmless (the camera predictor
// continues and falls back to the streamed camera after MaxSpan).
// Device attempts and busy-device skips are counted for the Freshness log.
// gameTime: the game world clock read just before and just after the camera;
// when both agree the camera belongs to that game frame (0 otherwise: a new
// frame landed mid-read, or the clock is unreadable). Counted for the log.
static int cameraReadAttempts=0,cameraBusySkips=0,cameraClockStamped=0,cameraClockMismatch=0;
static bool RefreshCamera(const Wardogs::Frame& frame,Wardogs::Camera& camera,double& readTime,double& gameTime) {
    gameTime=0;
    if(!frame.valid||!processReady.load()||!Wardogs::Pointer(frame.cameraManager)||frame.cameraOffset<0)return false;
    static double lastRefresh=0;const double now=Seconds();
    if(now-lastRefresh<0.005)return false; // never let the GUI loop outpace the device
    std::array<std::uint8_t,0x60> data{};DWORD got{};bool ok=false;
    double clockBefore=0,clockAfter=0;
    ++cameraReadAttempts;
    if(!Dma::TryTransfer([&]{
        if(!Dma::vmm||!Dma::pid)return;
        auto clock=[&](double& value){
            DWORD n{};if(!Wardogs::Pointer(frame.world)||!VMMDLL_MemReadEx(Dma::vmm,Dma::pid,frame.world+Wardogs::Offsets::WorldClock,reinterpret_cast<PBYTE>(&value),sizeof(value),&n,VMMDLL_FLAG_NOCACHE)||n!=sizeof(value))value=0;};
        clock(clockBefore);
        ok=VMMDLL_MemReadEx(Dma::vmm,Dma::pid,frame.cameraManager+frame.cameraOffset,data.data(),DWORD(data.size()),&got,VMMDLL_FLAG_NOCACHE)&&got==DWORD(data.size());
        if(ok)clock(clockAfter);
    })){++cameraBusySkips;return false;}
    if(ok&&std::isfinite(clockBefore)&&clockBefore>0&&clockBefore==clockAfter){gameTime=clockBefore;++cameraClockStamped;}
    else if(ok)++cameraClockMismatch;
    const double completed=Seconds();
    if(!ok)return false;
    lastRefresh=now;
    Wardogs::Camera read{};
    std::memcpy(&read.location,data.data()+0x10,24);
    std::memcpy(&read.rotation,data.data()+0x28,24);
    std::memcpy(&read.fov,data.data()+0x40,4);
    if(!read.location.Valid()||!read.rotation.Valid(361)||std::abs(read.rotation.x)>90||!std::isfinite(read.fov)||read.fov<=1||read.fov>=160)return false;
    camera=read;readTime=completed;return true;
}
int main(int argc,char** argv){
    // Linker dependent-load flags protect startup imports before main runs.
    // This policy covers subsequent bare-name library loads, including ImGui.
    if(!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)){
        Log("SECURITY ERROR: DLL search restriction failed (%lu).",GetLastError());return 1;
    }
    Dma::transferThreadName="render"; // GUI thread; RefreshCamera transfers report under this name
    if(argc>1&&std::string_view(argv[1])=="--verify-runtime")return Runtime(true)?0:1;
    const bool radarTest=argc>1&&std::string_view(argv[1])=="--radar-test";
    const bool blackTest=argc>1&&std::string_view(argv[1])=="--black-overlay-test";
    const bool overlayTest=blackTest||(argc>1&&std::string_view(argv[1])=="--overlay-test");
    expandColorsTest=argc>1&&std::string_view(argv[1])=="--colors-test";
    const bool test=radarTest||overlayTest||expandColorsTest||(argc>1&&std::string_view(argv[1])=="--self-test");
    Log("Wardogs Lite starting. DELETE: menu | END: exit. Console output is also saved to WardogsLite-console.log.");
    const bool check=argc>1&&std::string_view(argv[1])=="--check-runtime";
    if(!test&&!Runtime()){
        if(!check)MessageBoxW(nullptr,L"A runtime library could not be loaded. See the console for the filename and Windows error.",L"Wardogs Lite",MB_ICONERROR);
        return 1;
    }
    if(check){Log("Runtime passed; DMA not opened.");return 0;}
    if(!test)PrepareConsole(L"Wardogs Lite - startup and diagnostics");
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
    style.Colors[ImGuiCol_CheckMark]={.25f,.8f,1.f,1.f};style.Colors[ImGuiCol_SliderGrab]={.25f,.8f,1.f,1.f};
    FuserColors::ApplyMenuStyle(style); // menu background was (11,15,22,.98): keyed out by the fuser
    wchar_t windowsDir[MAX_PATH];GetWindowsDirectoryW(windowsDir,MAX_PATH);
    auto font=std::filesystem::path(windowsDir)/L"Fonts"/L"segoeui.ttf";
    if(std::filesystem::exists(font))io.Fonts->AddFontFromFileTTF(font.string().c_str(),17.f);
    ImGui_ImplWin32_Init(window);ImGui_ImplDX11_Init(device.Get(),context.Get());
    ShowWindow(window,test&&!overlayTest?SW_HIDE:SW_SHOWNOACTIVATE);
    Log("Overlay running. Use borderless/windowed mode on the display containing this overlay.");
    double dirtyAt{},testStart=Seconds();int frames=0;bool captureOk=true;int backgroundMode=-1;
    if(test){
        // Fuser palette: nothing visible may be near-black (FuserColors.h).
        const float level=FuserColors::MinLevel-1e-6f;
        bool fuserOk=true;
        for(int i=0;i<ImGuiCol_COUNT;++i){const auto c=style.Colors[i];
            if(c.w>0.f&&FuserColors::Brightest(c)<level){fuserOk=false;Log("Fuser: style color %s is near-black",ImGui::GetStyleColorName(i));}}
        // Fills drawn straight onto the backdrop: opaque, and channel by channel
        // at least as bright as the radar fill the fuser was seen to keep.
        const auto proven=FuserColors::Rgb(12,19,29);
        auto atLeastProven=[&](ImVec4 c){return c.w>=1.f&&c.x>=proven.x-1e-6f&&c.y>=proven.y-1e-6f&&c.z>=proven.z-1e-6f;};
        for(int i:{ImGuiCol_WindowBg,ImGuiCol_PopupBg,ImGuiCol_TitleBg,ImGuiCol_TitleBgActive,ImGuiCol_TitleBgCollapsed,ImGuiCol_MenuBarBg})
            if(!atLeastProven(style.Colors[i])){fuserOk=false;Log("Fuser: window fill %s is not opaque fuser-safe",ImGui::GetStyleColorName(i));}
        for(const auto& c:{FuserColors::PanelBg,FuserColors::Outline,FuserColors::TitleBg,FuserColors::TitleBgActive})if(!atLeastProven(c))fuserOk=false;
        for(int i=0;i<ColorCount;++i){const auto c=Settings{}.colors[i],l=FuserColors::OverBlack(c);
            if(c.x!=l.x||c.y!=l.y||c.z!=l.z){fuserOk=false;Log("Fuser: default color %s is near-black",colorLabels[i]);}}
        // Saved pre-fix outline (E6020202 = 2,2,2 at 90%) must come out visible.
        {const auto l=FuserColors::OverBlack(ImGui::ColorConvertU32ToFloat4(0xE6020202));
         const auto px=ImGui::ColorConvertFloat4ToU32(l);const int a=int(px>>24);
         for(int shift:{0,8,16})if((int((px>>shift)&0xFF)*a+254)/255<FuserColors::MinChannel){fuserOk=false;Log("Fuser: legacy outline still near-black (%08X)",px);break;}}
        Log("%s: fuser-safe palette (brightest channel >= %d over the black backdrop)",fuserOk?"PASS":"FAIL",FuserColors::MinChannel);
        captureOk=captureOk&&fuserOk;
    }
    Wardogs::Frame frame; // reused across rendered frames so SampleInto/PredictInto retain vector capacity
    Wardogs::Frame rawRadar; // reused: raw radar frame with unread players restored
    FrameProfiler profiler;MotionView motionView;FreshnessTelemetry freshness;PredictionTrace predictionTrace;
    while(running){
        auto start=Clock::now();
        if(frameLatencyWait){WaitForSingleObjectEx(frameLatencyWait,100,TRUE);profiler.Add(FrameProfiler::WaitStage,start);}
        MSG msg;while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){TranslateMessage(&msg);DispatchMessageW(&msg);if(msg.message==WM_QUIT)running=false;}
        static bool deleteHeld=false,endHeld=false,f6Held=false;
        if(!test){
            const bool del=(GetAsyncKeyState(VK_DELETE)&0x8000)!=0,end=(GetAsyncKeyState(VK_END)&0x8000)!=0;
            const bool f6=(GetAsyncKeyState(VK_F6)&0x8000)!=0;
            if(del&&!deleteHeld){MenuVisible(window,!menu);}
            if(end&&!endHeld)running=false;
            // F6 quick-toggle (2026-11-19): declutter by disabling all ESP
            // rendering without opening the menu; the radar is unaffected.
            // Same flag as the menu 'Enabled' checkbox, persisted via dirtyAt.
            if(f6&&!f6Held){
                {std::lock_guard lock(stateMutex);settings.esp=!settings.esp;}
                dirtyAt=Seconds();Log("ESP %s (F6 quick-toggle)",GetSettings().esp?"enabled":"disabled");radarDumpRequested=true;
            }
            deleteHeld=del;endHeld=end;f6Held=f6;
        }
        if(blackTest&&frames==20)settings.blackBackground=false;
        if(blackTest&&frames==40)settings.blackBackground=true;
        if(test&&frames==30){
            SendMessageW(window,WM_SIZE,SIZE_RESTORED,MAKELPARAM(width,height));
            if(!target){captureOk=false;Log("FAIL: resize with waitable swap chain");}
        }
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
            frame.valid=false; // SampleInto/PredictInto overwrite fully; keep capacity when idle
            const int latencyMs=renderSettings.latencyMs;
            motionView.Follow(snapshots->Identity());
            // Camera first (players are placed relative to the predicted camera).
            // The live read uses the newest capture's camera manager and world.
            const auto cameraStart=Clock::now();
            Wardogs::Camera live{};double liveTime{},liveGameTime{},newestTime{};bool fresh=false;
            if(const auto* newest=snapshots->Newest(newestTime))fresh=RefreshCamera(*newest,live,liveTime,liveGameTime);
            // Same time base as the players: the camera's game frame mapped with
            // the motion thread's clock offset. While that mapping is live, a
            // read whose frame could not be pinned down is left out rather than
            // mixed in with a different kind of timestamp.
            if(const double offset=snapshots->ClockOffset();fresh&&std::isfinite(offset)){
                if(liveGameTime>0)liveTime=liveGameTime+offset;else fresh=false;
            }
            motionView.Feed(renderNow,fresh?&live:nullptr,liveTime,snapshots.get());
            profiler.Add(FrameProfiler::CameraStage,cameraStart);
            if(renderSettings.esp||(renderSettings.radar&&renderSettings.radarSmoothing)||renderSettings.squadPanel){
                const auto stats=motionView.Sample(*snapshots,frame,renderNow,latencyMs);
                if(frame.valid)freshness.Add(stats);
            }
            freshness.AddCameraSpan(motionView.lastSpanMs);
            if(frame.valid){
                predictionTrace.Write(configPath.parent_path()/L"WardogsLite-trace.csv",renderNow,latencyMs,frame,motionView,*snapshots,fresh,liveTime,liveGameTime);
                motionView.PickTracePawn(frame,io.DisplaySize.x,io.DisplaySize.y);
            }
            freshness.Report(renderNow,latencyMs,motionView.camera,cameraReadAttempts,cameraBusySkips,motionView.liveSamples,motionView.captureSamples,cameraClockStamped,cameraClockMismatch);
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
        // Raw radar: the newest capture plus radar-only players between their
        // every-3rd-capture reads (they would blink otherwise).
        const Wardogs::Frame* radarFrame=&frame;
        if(!test&&!renderSettings.radarSmoothing)radarFrame=snapshots->LatestInto(rawRadar,renderNow)?&rawRadar:nullptr;
        stageStart=Clock::now();
        DrawRadar(radarFrame,renderSettings,io.DisplaySize.x,io.DisplaySize.y);
        if(!test&&radarDumpRequested.exchange(false))LogNearbyRadar(radarFrame,*snapshots,renderSettings);
        DrawSquadPanel(radarFrame,renderSettings,io.DisplaySize.x,io.DisplaySize.y);
        profiler.Add(FrameProfiler::RadarStage,stageStart);
        stageStart=Clock::now();
        const bool menuChanged=Menu(message,hz);
        profiler.Add(FrameProfiler::MenuStage,stageStart);
        if(menuChanged&&!test)dirtyAt=Seconds();
        if(espTogglePersist.exchange(false))dirtyAt=Seconds();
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
        if(!frameLatencyWait)std::this_thread::sleep_until(start+std::chrono::duration<double>(1./120));
    }
    running=false;if(worker.joinable())worker.join();if(!test)SettingsFile(true);
    ImGui_ImplDX11_Shutdown();ImGui_ImplWin32_Shutdown();ImGui::DestroyContext();target.Reset();dcompVisual.Reset();dcompTarget.Reset();dcompDevice.Reset();if(frameLatencyWait){CloseHandle(frameLatencyWait);frameLatencyWait=nullptr;}swap.Reset();context.Reset();device.Reset();DestroyWindow(window);UnregisterClassW(wc.lpszClassName,wc.hInstance);timeEndPeriod(1);CoUninitialize();
    if(backdrop){DestroyWindow(backdrop);UnregisterClassW(L"LiteTestBackdrop",wc.hInstance);DeleteObject(backdropBrush);}
    if(test)std::puts(captureOk?"PASS: 100-player motion at -25 and +20 ms compensation; UI/D3D capture; no DMA or settings files opened.":"UI capture failed");
    Log("Shutdown complete.");
    return captureOk?0:1;
}

