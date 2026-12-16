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
#include <set>
#include <unordered_set>
#include <functional>
#include <cstring>
#include "core/Console.h"
#include "core/Dma.h"
#include "overlay/MotionReader.h"
#include "overlay/ShellTracker.h"
#include "overlay/RawMotion.h"
#include "overlay/ReadChannel.h"
#include "overlay/EspBox.h"
#include "overlay/ScreenJumps.h"
#include "overlay/WorldJumps.h"
#include "overlay/StepFill.h"
#include "overlay/ThrowArc.h"
#include "overlay/ThrowArcScene.h"
#include "overlay/ThrowRecorder.h"
#include "overlay/MapData.h"
#include "overlay/Smoothing.h"
#include <cfloat>
#include "overlay/MapOverlay.h"
#include "overlay/Radar.h"
#include "core/ActorArray.h"
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include "FuserColors.h"
using Microsoft::WRL::ComPtr;
enum ColorSlot {BoxColor,BoneColor,DistanceColor,NameColor,IndicatorColor,DownedColor,HealthHigh,HealthMid,HealthLow,OutlineColor,ValueColor,WeaponOther,WeaponSMG,WeaponPistol,WeaponSniper,WeaponMarksman,WeaponAssault,WeaponLMG,WeaponShotgun,WeaponLauncher,MapLonestar,MapValkyra,MapManticore,MapUnknown,SnaplineColor,GrenadeColor,SquadColor,MortarColor,MineColor,VehicleColor,GrenadePathColor,ColorCount};
static const char* colorLabels[ColorCount]={"Box","Skeleton","Distance","Player names","Indicator","Downed players","Health - high","Health - medium","Health - low","Outline","Player value","Weapon - Other","Weapon - SMG","Weapon - Pistol","Weapon - Sniper","Weapon - Marksman","Weapon - Assault","Weapon - LMG","Weapon - Shotgun","Weapon - Launcher","Map - Lonestar","Map - Valkyra","Map - Manticore","Map - Unknown","Snaplines","Grenades","Squad","Mortars","Mines","Vehicles","Grenade path"};
static const wchar_t* colorKeys[ColorCount]={L"Box",L"Skeleton",L"Distance",L"Names",L"Indicator",L"Downed",L"HealthHigh",L"HealthMid",L"HealthLow",L"Outline",L"PlayerValue",L"WeaponOther",L"WeaponSMG",L"WeaponPistol",L"WeaponSniper",L"WeaponMarksman",L"WeaponAssault",L"WeaponLMG",L"WeaponShotgun",L"WeaponLauncher",L"MapLonestar",L"MapValkyra",L"MapManticore",L"MapUnknown",L"Snaplines",L"Grenades",L"Squad",L"Mortars",L"Mines",L"Vehicles",L"GrenadePath"};
struct Settings {
    bool esp=true,box=true,skeleton=true,distance=true,team=true,downed=false,indicator=true,health=true,healthHideFull=false,grenades=true,grenadeRadar=true,visibilityTint=true,mortars=true,mines=true;
    bool names=true,weapon=false,playerValue=false,blackBackground=true,map=false,compactLabels=false;
    bool weaponTypeLabels=false; // held-item labels: false = gun name, true = weapon type (2026-12-12)
    bool radar=true,radarDowned=false,snaplines=false;
    bool skeletonArms=true,skeletonHands=true,skeletonFeet=false,skeletonHead=true;
    bool compass=true,squadPanel=true,squadEsp=true,squadRadar=true,radarDownedLock=true;
    bool smoothing=true; // light smoothing of drawn players (Smoothing.h)
    bool stepFill=true; // fill held positions between the game's updates (StepFill.h)
    bool grenadePath=true; // grenade throw path preview: polls the held item, draws the arc while a frag is in hand
    int radarRange=200,radarSize=240,radarX=0,radarY=0,radarBlipBorder=2;
    int squadX=0,squadY=30;
    int range=1000,indicatorRange=300,mapRange=1000,snaplineFreeZone=200;
    int grenadeRadius=40,mortarRadius=60,mineRadius=30; // meters (design 2026-12-10)
    int grenadePointer=5; // meters; off-screen pointer to grenades this close, 0 = off (Garrett 2026-12-10)
    // Vehicle ESP (Garrett 2026-12-11): off until tested in a match; empty
    // vehicles and labels off by default.
    bool vehicles=false,vehiclesEmpty=false,vehicleLabels=false,vehicleRadar=false,vehiclesHideFriendly=true;
    int vehicleRange=300; // meters
    int espToggleKey=0x75; // VK_F6; polled on the TARGET PC via the win32kbase key-state array
    std::array<ImVec4,ColorCount> colors{{
        {.39f,.86f,1,1},{.39f,.86f,1,1},{1,1,1,1},{1,1,1,1},{.39f,.86f,1,1},{1,.72f,.25f,1},
        {.2f,.9f,.25f,1},{1,.85f,.1f,1},{1,.15f,.15f,1},FuserColors::Outline,
        {.35f,1,.55f,1},{1,1,1,1},{.25f,.85f,1,1},{1,.85f,.35f,1},{1,.35f,.5f,1},{.8f,.55f,1,1},{.4f,1,.5f,1},{1,.6f,.2f,1},{.9f,.5f,.8f,1},{1,.3f,.2f,1}, {.15f,.6f,1,1},{1,.2f,.2f,1},{.15f,.9f,.3f,1},{.7f,.7f,.7f,1},{.39f,.86f,1.f,.75f},{1,.55f,.15f,1},
        {.25f,1,.55f,1},{1,.19f,.19f,1},{1,.85f,.2f,1},{.75f,.55f,1,1},{1,.4392157f,.8784314f,1} // grenade path: FFE070FF in the ini
    }};
};
static Settings settings;
using Wardogs::IsSquadMember;
// What the readers may skip: poses and health only for players the ESP draws.
static Wardogs::DrawPolicy MakePolicy(const Settings& s){
    Wardogs::DrawPolicy p;p.bones=s.esp&&s.skeleton;p.boneDistance=s.range;p.teamCheck=s.team;p.squadOnEsp=s.squadEsp;
    p.showDowned=s.downed;p.healthBars=s.esp&&s.health;p.squadPanel=s.squadPanel;p.espDrawn=s.esp;return p;
}
static std::filesystem::path configPath;
static std::wstring gameInstallDir; // ini GameInstallDir (SettingsFile)
// Baked map data for the throw arc (MapData.h), from the mapdata folder next
// to the exe. Created in main before any thread starts; its loader thread runs
// with the game connected. The self-test draws over arcTestTiles instead.
static std::unique_ptr<Wardogs::MapData> mapData;
static std::mutex stateMutex;
static std::atomic<bool> rescan{false},processReady{false};
// One motion read per displayed frame: the render loop triggers it, the motion
// worker reads and publishes it (ReadChannel.h).
static Wardogs::ReadChannel readChannel;
// Time left after the read for draw, render and present (ms): the render loop
// waits for its frame's read until display period minus this.
static constexpr double DrawMarginMs=3.0;
static void PublishEmpty(){readChannel.Publish({nullptr,readChannel.Latest().frameId,Seconds(),0});}
static Wardogs::MapOverlay::View mapView;
static std::string mapStatus="Disabled";
static std::atomic<bool> mapRescan{false};
static std::shared_ptr<const Wardogs::Frame> discovery;
static double discoveryAt{},discoveryMs{};
static std::string status="Starting DMA...";
// Grenade/mortar indicator (design 2026-12-10): the index thread publishes
// which actors are grenades and shells; the motion reader reads them per frame.
static std::shared_ptr<const Wardogs::ProjectileIndex> projectileIndex;
static std::shared_ptr<const Wardogs::VehicleIndex> vehicleIndex; // null when no vehicle is indexed
static std::string projectileStatus; // empty when healthy; shown in the menu
static void ProjectileWorker(std::uint64_t base,std::stop_token stop);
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
    boolean(L"Indicator",settings.indicator);boolean(L"HealthBar",settings.health);boolean(L"HealthBarHideFull",settings.healthHideFull);boolean(L"PlayerNames",settings.names);boolean(L"CurrentWeapon",settings.weapon);boolean(L"WeaponTypeLabels",settings.weaponTypeLabels);boolean(L"PlayerValue",settings.playerValue);boolean(L"VisibilityTint",settings.visibilityTint);
    boolean(L"Grenades",settings.grenades);boolean(L"GrenadePath",settings.grenadePath);boolean(L"GrenadeRadar",settings.grenadeRadar);boolean(L"Mortars",settings.mortars);boolean(L"Mines",settings.mines);
    boolean(L"Vehicles",settings.vehicles);boolean(L"VehiclesEmpty",settings.vehiclesEmpty);boolean(L"VehicleLabels",settings.vehicleLabels);boolean(L"VehicleRadar",settings.vehicleRadar);boolean(L"VehiclesHideFriendly",settings.vehiclesHideFriendly);
    boolean(L"Radar",settings.radar);boolean(L"RadarDowned",settings.radarDowned);boolean(L"CompactLabels",settings.compactLabels);boolean(L"Snaplines",settings.snaplines);
    boolean(L"SkeletonArms",settings.skeletonArms);boolean(L"SkeletonHands",settings.skeletonHands);boolean(L"SkeletonFeet",settings.skeletonFeet);boolean(L"SkeletonHead",settings.skeletonHead);
    boolean(L"Compass",settings.compass);boolean(L"SquadPanel",settings.squadPanel);boolean(L"SquadEsp",settings.squadEsp);boolean(L"SquadRadar",settings.squadRadar);boolean(L"RadarDownedLock",settings.radarDownedLock);boolean(L"Smoothing",settings.smoothing);boolean(L"StepFill",settings.stepFill);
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
    number(L"MapRange",settings.mapRange,1,1000);number(L"PlayerRange",settings.range,1,1000);number(L"IndicatorRange",settings.indicatorRange,50,1000);number(L"SnaplineFreeZone",settings.snaplineFreeZone,0,1000);
    number(L"RadarRange",settings.radarRange,10,1000);number(L"RadarSize",settings.radarSize,160,400);number(L"RadarBlipBorder",settings.radarBlipBorder,0,6);
    number(L"RadarX",settings.radarX,0,100);number(L"RadarY",settings.radarY,0,100);
    number(L"SquadPanelX",settings.squadX,0,100);number(L"SquadPanelY",settings.squadY,0,100);
    number(L"EspToggleKey",settings.espToggleKey,0,255);
    number(L"GrenadeRadius",settings.grenadeRadius,10,100);number(L"MortarRadius",settings.mortarRadius,10,150);number(L"MineRadius",settings.mineRadius,10,100);
    number(L"GrenadePointer",settings.grenadePointer,0,20);
    number(L"VehicleRange",settings.vehicleRange,10,1000);
    // The game's install folder, to tell when the baked map data is older than
    // the game files (empty: no check). Not part of Settings: read at startup.
    if(save)WritePrivateProfileStringW(L"ESP",L"GameInstallDir",gameInstallDir.c_str(),configPath.c_str());
    else{wchar_t dir[MAX_PATH]{};GetPrivateProfileStringW(L"ESP",L"GameInstallDir",gameInstallDir.c_str(),dir,MAX_PATH,configPath.c_str());gameInstallDir=dir;}
}
static void Discover(std::uint64_t base,std::stop_token stop) {
    Dma::transferThreadName="discovery";
    double lastWeaponReport=Seconds(),lastMissReport=Seconds();
    std::uint64_t namedWorld=0; // world whose name went to the map data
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
            std::array<std::size_t,7> counts{};
            for(const auto& p:frame.players)if(p.weaponStatus>=0&&p.weaponStatus<7)++counts[p.weaponStatus];
            Log("Weapons: known %zu | unknown tag %zu | inventory unavailable %zu | no held item %zu | tag read failed %zu | name unresolved %zu",
                counts[6],counts[5],counts[1],counts[2],counts[3],counts[4]);
            lastWeaponReport=Seconds();
        }
        // Each new item name once per session, as soon as it is seen, so it can
        // be added to the held-item table (Equipment.h). Discovery thread only.
        if(valid&&opts.weapon){
            static std::unordered_set<std::string> loggedUnknown;
            for(const auto& p:frame.players)
                if(p.weaponStatus==5&&loggedUnknown.insert(p.weapon).second)Log("Weapons: unknown held item '%s' (shown raw)",p.weapon.c_str());
        }
        // Skeleton setups that found no pose, by what each array showed
        // (2026-12-09: on-screen enemies stayed 'no skeleton setup yet').
        if(Seconds()-lastMissReport>=15){
            lastMissReport=Seconds();
            std::vector<std::pair<int,std::string>> misses;
            for(const auto& [why,count]:reader.skeletonMisses)misses.push_back({count,why});
            std::sort(misses.begin(),misses.end(),[](const auto& a,const auto& b){return a.first>b.first;});
            if(!misses.empty()){
                std::string text;
                for(std::size_t k=0;k<misses.size()&&k<6;++k)text+=" | "+std::to_string(misses[k].first)+"x "+misses[k].second;
                Log("Skeleton setups with no pose (per roster scan and player, what each bone array showed):%s",text.c_str());
            }
            reader.skeletonMisses.clear();
        }
        // The map data folder is named after the world (its object name, e.g.
        // NorthAmerica), read once per world change. An unread name is
        // retried on the next pass; MapData never uses another world's data.
        if(valid&&mapData&&opts.grenadePath&&frame.world!=namedWorld){
            std::uint32_t id{};
            const auto name=reader.Read(frame.world+0x18,id)&&id?reader.Name(id):std::string{};
            if(!name.empty()){namedWorld=frame.world;mapData->SetWorld(name,"");Log("Map data: world '%s'",name.c_str());}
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
// Groups whose vehicle or placed-weapon label the overlay draws this frame
// (the same filters as the vehicle drawing): their operators need no label
// of their own (Garrett 2026-12-13).
static std::unordered_set<std::uint64_t> LabelledGroups(const Wardogs::Frame& frame,const Settings& opts){
    std::unordered_set<std::uint64_t> out;
    if(!opts.vehicles||!opts.vehicleLabels)return out;
    for(const auto& v:frame.vehicles){
        if(v.actor!=v.group||!v.model||!Wardogs::DrawVehicleGroup(v.occupied,opts.vehiclesEmpty,v.localInside,Wardogs::VehicleRelation(frame.local,v),opts.vehiclesHideFriendly))continue;
        const double meters=(v.world.translation-frame.local.position).Length()/100.;
        if(std::isfinite(meters)&&meters<=opts.vehicleRange)out.insert(v.group);
    }
    return out;
}
// Weapon labels drawn on seated players, counted for the self-test.
static int seatedWeaponLabels=0;
static int radarFarBlips=0; // self-test: frames the radar drew the test frame's far blip (group 0xD00)
// Set by either ESP toggle (F6 or the target-PC key); the render loop then
// logs every player near you on the radar (see LogNearbyRadar).
static std::atomic<bool> radarDumpRequested{false};
// Grenade in hand for the throw path preview (KeyWorker's 60 ms poll).
static Wardogs::ThrowArc::ThrowState throwState;
static Wardogs::ThrowArc::ThrowState GetThrowState(){std::lock_guard lock(stateMutex);return throwState;}
static std::shared_ptr<const Wardogs::MapTiles::TileSet> arcTestTiles;
static std::shared_ptr<const Wardogs::MapTiles::TileSet> ArcTiles(){
    if(arcTestTiles)return arcTestTiles;
    if(mapData)return mapData->Snapshot();
    static const auto none=std::make_shared<const Wardogs::MapTiles::TileSet>();return none;
}
static int arcsDrawn=0,arcMarkers=0; // self-test: frames that drew the arc and its end marker
// Every 250 ms with the preview on: load and drop tiles around the player
// (from the discovery frame) and stamp buildables. File reads only, no DMA.
static void MapDataWorker(std::stop_token stop){
    while(running&&!stop.stop_requested()){
        if(mapData&&GetSettings().grenadePath){
            Wardogs::Vector at{};bool have=false;
            {std::lock_guard lock(stateMutex);if(discovery&&discovery->valid&&discovery->local.position.Valid()){at=discovery->local.position;have=true;}}
            if(have)mapData->SetCenter(at);
            mapData->Pump();
        }
        Pause(std::chrono::milliseconds(250));
    }
}
// The target-PC key-state array (win32kbase), seen through the game process
// or a same-session csrss; 0 when not found (the ESP toggle key is then off).
static DWORD FindKeyStateView(DWORD gamePid,std::uint64_t& modBase){
    modBase=0;
    Dma::Transfer(true,[&]{
        VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_MEDIUM,1);
        PVMMDLL_MAP_MODULEENTRY entry=nullptr;
        if(VMMDLL_Map_GetModuleFromNameU(Dma::vmm,4,const_cast<char*>("win32kbase.sys"),&entry,0)&&entry){modBase=entry->vaBase;VMMDLL_MemFree(entry);}
    });
    if(!modBase){Log("Hotkey: win32kbase.sys not found; target-PC toggle disabled.");return 0;}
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
    if(!keyPid){Log("Hotkey: no same-session win32kbase view found; target-PC toggle disabled.");return 0;}
    Log("Hotkey: watching target-PC key state via pid %lu (win32kbase 0x%llX).",keyPid,static_cast<unsigned long long>(modBase));
    return keyPid;
}
// Every 60 ms: the target-PC ESP toggle key, and the local player's held item
// for the grenade path preview (pawn from the discovery frame; the tag is
// decoded only when the held id changes). Nothing here runs in the 60 Hz loop.
static void KeyWorker(DWORD gamePid,std::uint64_t base,std::stop_token stop){
    Dma::transferThreadName="hotkey";
    std::uint64_t modBase=0;
    const DWORD keyPid=FindKeyStateView(gamePid,modBase);
    const std::uint64_t array=modBase+0x24F8C0;
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},[&](const auto& r){memory.Prefetch(r);});
    reader.nameMissHold=1; // an unresolved held-item tag is retried within a second
    Wardogs::ThrowArc::HeldGrenadePoll grenadePoll;
    Wardogs::ThrowArc::ThrowAbilityFinder abilityFinder;
    Wardogs::ThrowArc::CookTimer cookTimer;
    std::uint64_t loggedAbility=0;
    bool held=false,polling=false;
    while(running&&!stop.stop_requested()){
        const auto opts=GetSettings();
        if(opts.grenadePath){
            std::uint64_t pawn=0;
            {std::lock_guard lock(stateMutex);if(discovery&&discovery->valid)pawn=discovery->local.pawn;}
            memory.Clear();
            std::uint32_t id=0;bool ok=false;
            if(pawn){
                namespace O=Wardogs::Offsets;
                const auto inventory=reader.Ptr(pawn+O::PlayerInventory);
                const auto item=inventory?reader.Ptr(inventory+O::InventoryHeldItem):0;
                ok=item&&reader.Read(item+O::HeldItemId,id);
            }
            const double now=Seconds();
            auto state=grenadePoll.Update(ok,id,now,[&](std::uint32_t i){return reader.Name(i);});
            // Fuse and cook from the throw ability, searched only while a grenade is in hand.
            std::uint64_t cookHandle=0;double fuse=0;bool abilityOk=false;
            if(state.grenadeInHand){
                const auto ability=abilityFinder.Find(pawn,now,[&](std::uint64_t a,void* d,std::size_t n){return memory.Read(a,d,n);},
                    [&](std::uint64_t c){std::uint32_t nameId=0;return reader.Read(c+0x18,nameId)?reader.Name(nameId):std::string{};});
                if(ability&&ability!=loggedAbility){
                    Log("Grenade path: throw ability found (action system at pawn+0x%zX, ability at component+0x%zX); cook timer on.",
                        abilityFinder.componentAt,abilityFinder.abilityAt);
                    loggedAbility=ability;
                }
                namespace O=Wardogs::Offsets;
                abilityOk=ability&&reader.Read(ability+O::ThrowAbilityCookTimer,cookHandle)&&reader.Read(ability+O::ThrowAbilityFuse,fuse);
            }
            state.fuseLeft=cookTimer.Update(abilityOk,cookHandle,fuse,now);
            std::lock_guard lock(stateMutex);throwState=state;polling=true;
        }else if(polling){std::lock_guard lock(stateMutex);throwState={};polling=false;}
        const auto vk=opts.espToggleKey;
        if(keyPid&&vk>0){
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
    // Close the device inside the transfer lock so no other thread's read can
    // race it.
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
        {std::lock_guard lock(stateMutex);discovery.reset();discoveryAt=discoveryMs=0;}PublishEmpty();
        Log("Game found: PID %lu, module 0x%llX. Waiting for a readable match...",pid,static_cast<unsigned long long>(base));
        std::jthread mapThread([base](std::stop_token stop){
            try{MapWorker(base,stop);}catch(const std::exception& e){Log("Map reader stopped: %s",e.what());std::lock_guard lock(stateMutex);mapView={};mapStatus="Map reader error";}
        });
        std::jthread projectileThread([base](std::stop_token stop){
            try{ProjectileWorker(base,stop);}catch(const std::exception& e){Log("Projectile reader stopped: %s",e.what());}
        });
        std::jthread mapDataThread([](std::stop_token stop){
            try{MapDataWorker(stop);}catch(const std::exception& e){Log("Map data loader stopped: %s",e.what());}
        });
        std::jthread keyThread([pid,base](std::stop_token stop){
            try{KeyWorker(pid,base,stop);}catch(const std::exception& e){Log("Hotkey reader stopped: %s",e.what());}
        });
        std::jthread slow([base](std::stop_token stop){
            try{Discover(base,stop);}catch(const std::exception& e){Log("Discovery error: %s",e.what());running=false;}
        });
        {
            // Motion worker: one read per render-frame trigger (ReadChannel).
            // Reads are paced by the display, so there is no rate setting and
            // no cooldown between reads.
            Dma::MotionMemory memory;
            Wardogs::MotionReader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},[&](const auto& r){memory.Prefetch(r);},[&]{return memory.sampledAt;});
            Wardogs::RawHistory motion;
            const double started=Seconds();
            double lastReport=started,lastProcessCheck=started,lastRescan=0,lastGoodRead=started,lastStallReport=0,lastTlbRefresh=started,lastRead=0;
            int processMisses=0,reads=0,lifeRejectsWindow=0,cleanReads=0,spannedReads=0,unclockedReads=0;std::string motionStatus;
            std::uint64_t captures=0;constexpr std::uint64_t ClockSampleEvery=8;
            Wardogs::Spread readSpread;
            // Recovery checks between reads. False: the game process is gone.
            auto housekeeping=[&]{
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
                    if(processMisses>=2){Log("Game process ended or changed; releasing scatter handles and waiting to reconnect.");return false;}
                }
                // With VMM background refresh disabled (-norefresh) we own TLB
                // hygiene: a cheap invalidation every 30 s, so long sessions
                // never ride stale translations.
                if(Seconds()-lastTlbRefresh>=30){
                    lastTlbRefresh=Seconds();
                    Dma::Transfer(true,[&]{VMMDLL_ConfigSet(Dma::vmm,VMMDLL_OPT_REFRESH_FREQ_TLB,1);});
                }
                return true;
            };
            Wardogs::ShellTracker shells;
            // Per-projectile log (live check): first sighting, a shell's
            // prediction every 0.5 s, and the end (a shell's last position
            // against its last prediction = the impact error).
            struct Seen {Wardogs::ProjectileKind kind{};double first{},lastPrediction{-1};Wardogs::Vector last{},predicted{};bool hasPrediction{};double secondsLeft{};};
            std::unordered_map<std::uint64_t,Seen> seenProjectiles;
            std::uint64_t seatWorld=0;double seatLevelAt=Seconds(),lastSeatReport=Seconds();std::set<std::pair<std::uint64_t,int>> seatHandsLogged;
            // Each seated player's hands value and since when (live 2026-12-13:
            // does it flip, or read 0 for passengers?); changes logged, capped per level.
            struct SeatHands {std::uint64_t group{};int hands{-1};double since{};};std::unordered_map<std::uint64_t,SeatHands> seatHands;int seatChangesLogged=0;
            while(running){
                const auto trigger=readChannel.WaitTrigger(.1);
                if(!trigger){if(!housekeeping())break;continue;}
                const auto opts=GetSettings();
                if(!opts.esp&&!opts.radar&&!opts.squadPanel){
                    motion.Clear();readChannel.Publish({nullptr,*trigger,Seconds(),0});
                    if(!housekeeping())break;
                    continue;
                }
                std::shared_ptr<const Wardogs::Frame> seed;double age{},cost{};std::shared_ptr<const Wardogs::ProjectileIndex> projectiles;std::shared_ptr<const Wardogs::VehicleIndex> vehicles;
                {std::lock_guard lock(stateMutex);seed=discovery;age=Seconds()-discoveryAt;cost=discoveryMs;projectiles=projectileIndex;vehicles=vehicleIndex;}
                memory.Clear();Wardogs::Frame frame;
                // Game clock read just before and after the scatter: did the read
                // cross a game frame change? Informational only, so sampled on
                // every ClockSampleEvery-th read: each is a separate device round trip.
                const bool sampleClock=++captures%ClockSampleEvery==0;
                memory.clockAddress=sampleClock&&seed&&seed->valid&&Wardogs::Pointer(seed->world)?seed->world+Wardogs::Offsets::WorldClock:0;
                // A roster is metadata, not a positional sample. MotionReader checks
                // current world, pawn identities, life tags and positions each read.
                const bool rosterOverdue=seed&&seed->valid&&age>=Wardogs::DiscoveryBudgetMs(cost)/1000.;
                const auto readStart=Clock::now();
                if(seed&&seed->valid)frame=reader.Capture(*seed,MakePolicy(opts),opts.esp&&(opts.grenades||opts.mortars||opts.mines)?projectiles.get():nullptr,
                    Wardogs::ProjectileKindMask(opts.grenades,opts.mortars,opts.mines),Wardogs::WantVehicleIndex(opts.esp,opts.vehicles,opts.weapon,opts.vehicleRadar)?vehicles.get():nullptr,Wardogs::VehiclePartRange(opts.esp,opts.vehicles,opts.vehicleRange));
                const double readMs=std::chrono::duration<double,std::milli>(Clock::now()-readStart).count();
                // Mortar landing predictions, timed on the scatter sample time
                // and aimed at the ground under the player (design 2026-12-10).
                if(frame.resetVisual)shells.Clear(); // world change or local respawn: tracks are stale
                if(frame.valid&&opts.esp&&opts.mortars)
                    frame.shellImpacts=shells.Update(frame.projectiles,frame.captureTime>0?frame.captureTime:Seconds(),frame.local.position.z-Wardogs::Offsets::PlayerFeetDrop);
                else shells.Clear();
                // Seat labels (design 2026-12-12): what the rule decided, every
                // 15 s, and each new (vehicle, hands) pair for the first 10
                // minutes of a level (live check of the hands field).
                if(frame.valid&&opts.esp&&opts.weapon){
                    if(frame.world!=seatWorld){seatWorld=frame.world;seatLevelAt=Seconds();seatHandsLogged.clear();seatHands.clear();seatChangesLogged=0;}
                    std::shared_ptr<const Wardogs::VehicleIndex> index=vehicles;
                    auto labelOf=[&](std::uint64_t group){
                        if(index)for(const auto& e:index->entries)if(e.actor==group&&e.label)return *e.label;
                        return std::string("?");};
                    if(Seconds()-seatLevelAt<600)for(const auto& p:frame.players)
                        if(p.seatedIn&&p.hands>=0&&seatHandsLogged.insert({p.seatedIn,p.hands}).second)
                            Log("Seats: hands %d in '%s'",p.hands,labelOf(p.seatedIn).c_str());
                    for(const auto& p:frame.players){
                        if(!p.seatedIn||p.hands<0)continue;
                        auto& s=seatHands[p.pawn];const double now=Seconds();
                        if(s.group==p.seatedIn&&s.hands!=p.hands&&seatChangesLogged<400){
                            ++seatChangesLogged;
                            Log("Seats: pawn %llx in '%s' hands %d -> %d after %.2f s",static_cast<unsigned long long>(p.pawn),labelOf(p.seatedIn).c_str(),s.hands,p.hands,now-s.since);
                        }
                        if(s.group!=p.seatedIn||s.hands!=p.hands)s={p.seatedIn,p.hands,now};
                    }
                    if(seatHands.size()>256)seatHands.clear();
                    if(Seconds()-lastSeatReport>=15){
                        lastSeatReport=Seconds();
                        const auto c=Wardogs::CountSeats(frame.players);
                        Log("Seats: operating %zu | driving %zu | riding %zu | in APC %zu | hands unread %zu",c.operating,c.driving,c.riding,c.apc,c.unread);
                        // Each vehicle's drawn occupants: a passenger reading 0 shows
                        // as a second 0 in one vehicle (live 2026-12-13).
                        std::string line;
                        for(const auto& [group,seats]:Wardogs::SeatsByVehicle(frame.players)){
                            if(line.size()>900){line+=" | ...";break;}
                            if(!line.empty())line+=" | ";
                            line+=labelOf(group)+" ["+seats+"]";
                        }
                        if(!line.empty())Log("Seats by vehicle: %s",line.c_str());
                    }
                }
                if(frame.valid){
                    const auto at=frame.captureTime>0?frame.captureTime:Seconds();
                    auto meters=[&](Wardogs::Vector p){return (p-frame.local.position).Length()/100.;};
                    for(const auto& p:frame.projectiles){
                        auto [it,isNew]=seenProjectiles.try_emplace(p.actor);
                        if(isNew){it->second.kind=p.kind;it->second.first=at;
                            Log("Projectile %llx: %s first seen %.0f m away (%s)",(unsigned long long)p.actor,p.kind==Wardogs::ProjectileKind::MortarShell?"shell":p.kind==Wardogs::ProjectileKind::Mine?"mine":"grenade",meters(p.position),p.typeName?p.typeName:"?");}
                        it->second.last=p.position;
                    }
                    for(const auto& i:frame.shellImpacts){
                        auto it=seenProjectiles.find(i.actor);if(it==seenProjectiles.end())continue;
                        it->second.predicted=i.point;it->second.hasPrediction=true;it->second.secondsLeft=i.secondsLeft;
                        if(at-it->second.lastPrediction>=.5){it->second.lastPrediction=at;
                            Log("Projectile %llx: shell landing predicted %.0f m from you in %.1f s",(unsigned long long)i.actor,std::hypot(i.point.x-frame.local.position.x,i.point.y-frame.local.position.y)/100.,i.secondsLeft);}
                    }
                    for(auto it=seenProjectiles.begin();it!=seenProjectiles.end();){
                        const bool present=std::any_of(frame.projectiles.begin(),frame.projectiles.end(),[&](const auto& p){return p.actor==it->first;});
                        if(present){++it;continue;}
                        const auto& e=it->second;
                        if(e.kind==Wardogs::ProjectileKind::MortarShell)
                            Log("Projectile %llx: shell gone after %.1f s, last seen %.0f m from you%s",(unsigned long long)it->first,at-e.first,meters(e.last),
                                e.hasPrediction?(" | last prediction "+std::to_string(int(std::lround(std::hypot(e.predicted.x-e.last.x,e.predicted.y-e.last.y)/100.)))+" m from its last position, "+std::to_string(e.secondsLeft).substr(0,4)+" s before").c_str():" | never predicted");
                        else Log(e.kind==Wardogs::ProjectileKind::Mine?"Projectile %llx: mine gone after %.1f s, last seen %.0f m from you":"Projectile %llx: grenade gone after %.1f s, last seen %.0f m from you",(unsigned long long)it->first,at-e.first,meters(e.last));
                        it=seenProjectiles.erase(it);
                    }
                }
                const auto now=Seconds();
                if(seed&&seed->valid&&motionStatus!=frame.status){motionStatus=frame.status;Log("Motion: %s",motionStatus.c_str());}
                if((rosterOverdue||frame.resetVisual||frame.identityRejects||frame.lifeRejects)&&now-lastRescan>=2){rescan=true;lastRescan=now;}
                const auto count=frame.players.size();const bool fresh=frame.valid;
                lifeRejectsWindow+=frame.lifeRejects;
                if(fresh){
                    lastGoodRead=now;++reads;readSpread.Add(readMs);
                    if(sampleClock)switch(Wardogs::ClassifyCapture(memory.clockBefore,memory.clockAfter)){
                        case Wardogs::FrameTiming::Clean:++cleanReads;break;
                        case Wardogs::FrameTiming::Spanned:++spannedReads;break;
                        default:++unclockedReads;break;
                    }
                }
                if((readMs>150||(lastRead>0&&now-lastRead>.25)||memory.transferFailures)&&now-lastStallReport>=5){
                    Log("Motion stall: read %.0f ms | gap %.0f ms | transfer wait %.0f ms | DMA %.0f ms | transport errors %d | field misses %d | players %zu | descriptors %d | bytes %zu",
                        readMs,lastRead>0?(now-lastRead)*1000.:0.,memory.waitMs,memory.transferMs,memory.transferFailures,memory.failures,count,memory.descriptors,memory.bytes);
                    lastStallReport=now;
                }
                lastRead=now;
                if(now-lastReport>=15){
                    const double window=now-lastReport;
                    auto countIf=[&](auto pred){return std::size_t(std::count_if(frame.players.begin(),frame.players.end(),pred));};
                    const auto namedCount=countIf([](const auto& p){return !p.name.empty();});
                    const auto healthCount=countIf([](const auto& p){return p.health>=0;});
                    const auto boneCount=countIf([](const auto& p){return p.boneValid[0];});
                    // Full-skeleton coverage: most of the 22 slots valid (the
                    // head-only metric passes even when limbs map wrong).
                    const auto fullBoneCount=countIf([](const auto& p){return std::count(p.boneValid.begin(),p.boneValid.end(),true)>=18;});
                    const auto enemyCount=countIf([&](const auto& p){return Wardogs::TeamRelation(frame.local,p)==Wardogs::Relation::Enemy;});
                    const auto friendlyCount=countIf([&](const auto& p){return Wardogs::TeamRelation(frame.local,p)==Wardogs::Relation::Friendly;});
                    const auto squadGuidCount=countIf([&](const auto& p){const std::array<std::uint32_t,4> zero{};return frame.local.squad!=zero&&p.squad==frame.local.squad;});
                    const auto squadArrayCount=countIf([&](const auto& p){return std::find(frame.squadMemberStates.begin(),frame.squadMemberStates.end(),p.state)!=frame.squadMemberStates.end();});
                    Log("Reader: %d reads (%.0f/s) | read %s | fresh players %zu | discovery %.0f ms | scatter batches %d / descriptors %d / bytes %zu / misses %d | pose cap hits %d | poses built %d of %d wanted, lost to bone-array moves %d | radar-only reads %d (light %d, full %d), skipped %d",
                        reads,reads/window,readSpread.Text("ms").c_str(),count,cost,memory.batches,memory.descriptors,memory.bytes,memory.failures,reader.poseBudgetHits,reader.posesBuilt,reader.posesWanted,reader.poseHeaderMoves,reader.radarOnlyRead,reader.radarOnlyLight,reader.radarOnlyFull,reader.radarOnlySkipped);
                    {const auto& f=reader.poseFailures;
                     if(f.Total())Log("Skeleton reads not built: %d (header unread %d, header implausible %d, new header %d, no longer wanted %d, component transform %d, too few bones %d, reference pose %d [downed %d, other %d]) | by distance: under 100 m %d, 100-200 m %d, 200+ m %d",
                        f.Total(),f.headerUnread,f.headerInvalid,f.headerNew,f.notWanted,f.component,f.bones,f.reference,f.referenceDowned,f.referenceOther,f.byDistance[0],f.byDistance[1],f.byDistance[2]);
                     if(f.referenceHeld)Log("Downed reference poses drawn with the last real pose: %d",f.referenceHeld);}
                    {const auto& b=reader.badHeaders;
                     if(b.withCache||b.noCache){
                        std::string text;
                        for(const auto& s:b.samples){
                            char one[128];
                            std::snprintf(one,sizeof(one)," [data %llx count %d capacity %d | cached %llx count %d]",
                                (unsigned long long)s.data,s.count,s.capacity,(unsigned long long)s.cachedData,s.cachedCount);
                            text+=one;
                        }
                        Log("Implausible skeleton headers: %d with a cached array (kept; empty, drawn with the last real pose or the old array %d), %d without | next header back to the cached array %d, different %d | first%s",
                            b.withCache,b.blankBuilt,b.noCache,b.recovered,b.changed,text.c_str());
                     }}
                    {const auto& r=reader.referenceSpread;const auto& a=r.buckets[0];const auto& d=r.buckets[1];
                     if(r.unknown||a[0]+a[1]+a[2]+a[3]+d[0]+d[1]+d[2]+d[3])
                        Log("Pose vs reference pose (largest head/pelvis/hand/foot gap): alive <1 cm %d, 1-5 %d, 5-20 %d, 20+ %d | downed <1 cm %d, 1-5 %d, 5-20 %d, 20+ %d | no reference pose known %d",
                            a[0],a[1],a[2],a[3],d[0],d[1],d[2],d[3],r.unknown);}
                    {const auto& g=reader.blankGap;const auto& a=g.buckets[0];const auto& d=g.buckets[1];
                     if(g.noLastPose||a[0]+a[1]+a[2]+a[3]+d[0]+d[1]+d[2]+d[3])
                        Log("Empty skeleton headers, old array vs last real pose (largest head/pelvis/hand/foot gap; the last real pose is drawn): alive <1 cm %d, 1-5 %d, 5-20 %d, 20+ %d | downed <1 cm %d, 1-5 %d, 5-20 %d, 20+ %d | no real pose yet (old array drawn) %d",
                            a[0],a[1],a[2],a[3],d[0],d[1],d[2],d[3],g.noLastPose);}
                    {const auto& f=reader.poseFlicker;
                     if(f.checked[0]+f.checked[1])
                        Log("Skeleton flickers (a drawn pose more than %.0f cm off the one before, the next back within half): alive %d of %d poses (empty header %d, an older pose again %d, largest %.0f cm) | downed %d of %d (empty header %d, an older pose again %d, largest %.0f cm)",
                            Wardogs::MotionReader::FlickerCm,f.flickers[0],f.checked[0],f.blank[0],f.stale[0],f.largest[0],f.flickers[1],f.checked[1],f.blank[1],f.stale[1],f.largest[1]);}
                    {const auto& b=reader.bufferChoice;
                     if(b.main+b.other+b.otherNew+b.otherBad+b.indexBad)
                        Log("Skeleton buffer (the one the game reads this frame): cached array %d, other array %d, other array new (cached array drawn) %d, other array empty or bad (cached array drawn) %d, index unread or not 0/1 %d | named buffer >%.0f cm off the last pose: other buffer within %.0f cm drawn instead alive %d downed %d, both moved alive %d downed %d, far off %d reads in a row (named drawn) %d",
                            b.main,b.other,b.otherNew,b.otherBad,b.indexBad,Wardogs::MotionReader::BufferJumpCm,Wardogs::MotionReader::BufferStayCm,b.swapped[0],b.swapped[1],b.bothMoved[0],b.bothMoved[1],Wardogs::MotionReader::BufferSwapRun+1,b.runLimit);}
                    reader.blankGap={};reader.poseFlicker={};reader.bufferChoice={};
                    reader.referenceSpread={};
                    reader.badHeaders={};
                    reader.poseFailures={};
                    reader.poseBudgetHits=reader.posesBuilt=reader.posesWanted=reader.poseHeaderMoves=reader.radarOnlyRead=reader.radarOnlyLight=reader.radarOnlyFull=reader.radarOnlySkipped=0;
                    if(reader.pageCaptures){
                        using K=Wardogs::MotionReader::PageKind;
                        const double n=reader.pageCaptures;
                        Log("Read size: pages per read %.0f (identity %.0f, position %.0f, health %.0f, skeleton %.0f, camera/world %.0f; shared pages count in each) | skeletons skipped off-screen %d | drawn identity checks light %d, full %d",
                            reader.pages[K::Total]/n,reader.pages[K::Identity]/n,reader.pages[K::Position]/n,reader.pages[K::Health]/n,reader.pages[K::Pose]/n,reader.pages[K::Base]/n,reader.posesCulled,reader.drawnLight,reader.drawnFull);
                    }
                    reader.pages={};reader.pageCaptures=reader.posesCulled=reader.drawnLight=reader.drawnFull=0;
                    const int timed=cleanReads+spannedReads+unclockedReads;
                    if(timed)Log("Read timing (every 8th read): crossed a game frame %.0f%% (within one frame %d, crossed %d, clock unread %d; nothing is dropped)",
                        100.*spannedReads/std::max(1,cleanReads+spannedReads),cleanReads,spannedReads,unclockedReads);
                    Log("Metadata: names %zu/%zu | verified health %zu/%zu | skeletons %zu/%zu (full %zu) | enemies %zu friendlies %zu | squad %zu (guid %zu / array %zu, members %zu)",namedCount,count,healthCount,count,boneCount,count,fullBoneCount,enemyCount,friendlyCount,squadGuidCount+squadArrayCount,squadGuidCount,squadArrayCount,frame.squadMemberStates.size());
                    {// Downed detection health: an unknown life state is drawn as alive.
                     const auto lifeAlive=countIf([](const auto& p){return p.lifeKind==0;}),lifeDowned=countIf([](const auto& p){return p.lifeKind==1;});
                     const auto lifeDead=countIf([](const auto& p){return p.lifeKind==2;}),lifeUnknown=countIf([](const auto& p){return p.lifeKind<0;});
                     Log("Life: alive %zu downed %zu dead %zu unknown %zu (drawn as alive) | tag ids alive %x downed %x dead %x | unrecognized tag reads %d",
                        lifeAlive,lifeDowned,lifeDead,lifeUnknown,frame.lifeTags[0],frame.lifeTags[1],frame.lifeTags[2],lifeRejectsWindow);}
                    reads=lifeRejectsWindow=cleanReads=spannedReads=unclockedReads=0;readSpread.Clear();lastReport=now;
                }
                const double completedAt=memory.finishedAt>0?memory.finishedAt:now;
                motion.Push(std::move(frame),completedAt);
                readChannel.Publish({std::make_shared<const Wardogs::RawHistory>(motion),*trigger,completedAt,readMs});
                if(!housekeeping())break;
            }
        }
        processReady=false;mapThread.request_stop();slow.request_stop();mapThread.join();slow.join();
        {std::lock_guard lock(stateMutex);discovery.reset();}PublishEmpty();
        Dma::Transfer(true,[&]{Dma::pid=0;});
    }
}
// Projectile index thread (design 2026-12-10; replaces the behavioral fuse
// sweep). Since the 2026-12-10 game update every grenade, Molotov, C4 and
// mortar shell is a new actor in the level list, removed when it goes off.
// Every 100 ms this re-reads the list (one array read), looks up the type of
// each actor not seen before (one batched read) and each new type's name
// once, and publishes the matching actors with their root components. The
// motion reader reads their positions in its per-frame batch.
static void ProjectileWorker(std::uint64_t base,std::stop_token stop){
    Dma::transferThreadName="projectiles";
    Dma::FrameMemory memory;
    Wardogs::Reader reader(base,[&](auto a,auto d,auto n){return memory.Read(a,d,n);},
        [&](const auto& ranges){memory.Prefetch(ranges);});
    reader.nameMissHold=0.5; // capture 2026-12-10: a placed claymore's type name missed one run in two
    namespace O=Wardogs::Offsets;
    constexpr double ListInterval=0.1,GraceSeconds=20,MineRefresh=2;double lastMineRefresh=0;
    Wardogs::ProjectileIndexer indexer;
    std::uint64_t world=0,level=0,newLevel=0;std::size_t levelOffset=0,arrayOffset=0;int listMisses=0;
    double arrayFoundAt=0,lastBeat=0;std::string statusText;
    auto publish=[&](std::shared_ptr<const Wardogs::ProjectileIndex> index){
        std::lock_guard lock(stateMutex);projectileIndex=std::move(index);projectileStatus=statusText;};
    std::vector<std::uint64_t> actors;
    // Each mine's owner and preview marker, logged once per state (live check
    // that enemy mines read as placed; firing range 2026-12-10 only saw ours).
    std::unordered_map<std::uint64_t,Wardogs::MineState> minesLogged;std::vector<Wardogs::MineCheck> mineChecks;
    // Vehicles (design 2026-12-11): indexed from the same actor list while
    // the vehicle ESP is on.
    Wardogs::VehicleIndexer vehicles;std::unordered_set<std::uint64_t> modelsLogged;
    std::unordered_map<std::uint64_t,std::pair<bool,std::uint32_t>> teamsLogged; // hull -> (logged, team id)
    auto publishVehicles=[&](std::shared_ptr<const Wardogs::VehicleIndex> index){std::lock_guard lock(stateMutex);vehicleIndex=std::move(index);};
    auto resetVehicles=[&]{vehicles.Reset();modelsLogged.clear();teamsLogged.clear();publishVehicles(nullptr);};
    Wardogs::VehicleReads vehicleReads;
    vehicleReads.pointer=[&](std::uint64_t a){return reader.Ptr(a);};
    vehicleReads.name=[&](std::uint64_t object){std::uint32_t id{};return reader.Read(object+0x18,id)&&id?reader.Name(id):std::string{};};
    vehicleReads.array=[&](std::uint64_t a,Wardogs::Array& out){return reader.Read(a,out);};
    vehicleReads.u32=[&](std::uint64_t a){std::uint32_t v{};return reader.Read(a,v)?v:0u;};
    vehicleReads.raw=[&](std::uint64_t a,void* out,std::size_t n){return reader.ReadRaw(a,out,n);};
    vehicleReads.prefetch=[&](const std::vector<std::uint64_t>& addresses,std::size_t n){
        std::vector<Wardogs::Reader::Range> ranges;ranges.reserve(addresses.size());
        for(const auto at:addresses)ranges.push_back({at,n});
        if(!ranges.empty())memory.Prefetch(ranges);};
    vehicleReads.world=[&](std::uint64_t component,Wardogs::Transform& t){
        for(const int offset:{int(O::ProjectileWorldTransform),0x1D0,0x1E0})if(reader.Read(component+offset,t)&&t.Valid())return offset;
        return -1;};
    // Bone table in component space (same read as WardogsTools --dump-vehicles).
    vehicleReads.skeleton=[&](std::uint64_t asset,std::vector<std::string>& names,std::vector<Wardogs::Vector>& reference){
        Wardogs::Array info{},pose{};
        if(!reader.Read(asset+O::RawRefBoneInfo,info)||!Wardogs::Pointer(info.data)||info.count<1||info.count>1024||info.capacity<info.count)return false; // one bone: rocket pods
        if(!reader.Read(asset+O::RawRefBoneInfo+0x10,pose)||!Wardogs::Pointer(pose.data)||pose.count!=info.count)return false;
        struct Info {std::uint32_t name,number;std::int32_t parent;};
        std::vector<Info> infos(info.count);std::vector<Wardogs::Transform> local(info.count);
        if(!reader.ReadRaw(info.data,infos.data(),infos.size()*sizeof(Info))||!reader.ReadRaw(pose.data,local.data(),local.size()*sizeof(Wardogs::Transform)))return false;
        names.assign(info.count,{});reference.assign(info.count,{});
        for(int i=0;i<info.count;++i){
            if(infos[i].parent>=i||infos[i].parent<-1||!Wardogs::BoneUsable(local[i]))return false;
            Wardogs::Vector p=local[i].translation;
            for(int parent=infos[i].parent;parent>=0;parent=infos[parent].parent)p=local[parent].Apply(p);
            reference[i]=p;names[i]=reader.Name(infos[i].name);
        }
        return true;};
    while(running&&!stop.stop_requested()){
        const auto opts=GetSettings();
        const bool wantProjectiles=opts.esp&&(opts.grenades||opts.mortars||opts.mines);
        // Vehicles: drawn with the vehicle ESP; seats and gun operators also
        // feed the weapon labels (design 2026-12-12); radar vehicles need the
        // index with the ESP off too (design 2026-12-13).
        const bool wantVehicles=Wardogs::WantVehicleIndex(opts.esp,opts.vehicles,opts.weapon,opts.vehicleRadar);
        if(!wantProjectiles&&!wantVehicles){
            level=0;indexer.Reset();minesLogged.clear();statusText.clear();publish(nullptr);resetVehicles();
            std::this_thread::sleep_for(std::chrono::milliseconds(200));continue;
        }
        if(!wantProjectiles&&(!indexer.Index().entries.empty()||indexer.NameLookups())){indexer.Reset();minesLogged.clear();statusText.clear();publish(nullptr);}
        std::shared_ptr<const Wardogs::Frame> seed;{std::lock_guard lock(stateMutex);seed=discovery;}
        if(!seed||!seed->valid){std::this_thread::sleep_for(std::chrono::milliseconds(300));continue;}
        const double started=Seconds();memory.Clear();
        if(!level||seed->world!=world){
            std::vector<std::uint64_t> pawns;
            for(const auto& p:seed->players)if(p.pawn)pawns.push_back(p.pawn);
            if(seed->local.pawn)pawns.push_back(seed->local.pawn);
            // The firing range has only the local pawn; a match has many.
            const int needHits=std::min<int>(3,int(pawns.size()));
            const auto path=FindActorArray(reader,seed->world,pawns);
            if(needHits<1||path.pawnHits<needHits){std::this_thread::sleep_for(std::chrono::milliseconds(1000));continue;}
            level=reader.Ptr(seed->world+path.levelOffset);levelOffset=path.levelOffset;arrayOffset=path.arrayOffset;world=seed->world;
            arrayFoundAt=started;statusText.clear();listMisses=0;
            Log("Projectiles: actor array live (World+0x%02zX/level+0x%02zX, %d actors).",path.levelOffset,path.arrayOffset,path.count);
        }
        // A new match can reuse the world's address; its level (and type
        // objects) are new, so the type cache must not carry over. The new
        // level must read the same twice in a row (one torn read resets nothing).
        if(const auto now=reader.Ptr(world+levelOffset);now&&now!=level){
            if(now==newLevel){
                Log("Projectiles: level changed under the same world (new match) - index rebuilt.");
                level=0;newLevel=0;indexer.Reset();minesLogged.clear();publish(nullptr);resetVehicles();continue;
            }
            newLevel=now;
        }else newLevel=0;
        Wardogs::Array arr{};actors.clear();
        if(level&&reader.Read(level+arrayOffset,arr)&&Wardogs::Pointer(arr.data)&&arr.count>0&&arr.count<100000){
            const int take=arr.count;actors.resize(take); // count checked < 100000 above
            if(!reader.ReadRaw(arr.data,actors.data(),take*8))actors.clear();
        }
        if(actors.empty()){
            if(++listMisses>=5){level=0;indexer.Reset();publish(nullptr);resetVehicles();}
            std::this_thread::sleep_for(std::chrono::milliseconds(200));continue;
        }
        listMisses=0;std::erase(actors,0ull);
        if(wantProjectiles){
        const auto fresh=indexer.Unseen(actors);
        {   // New actors' types, and indexed actors' types and roots (re-checked each pass).
            std::vector<Wardogs::Reader::Range> ranges;ranges.reserve(fresh.size()+2*indexer.Index().entries.size());
            for(const auto a:fresh)ranges.push_back({a+O::UObjectClass,8});
            for(const auto& e:indexer.Index().entries){ranges.push_back({e.actor+O::UObjectClass,8});ranges.push_back({e.actor+O::ActorRootComponent,8});}
            if(!ranges.empty())memory.Prefetch(ranges);
        }
        bool changed=indexer.Update(world,actors,
            [&](std::uint64_t a){return reader.Ptr(a+O::UObjectClass);},
            [&](std::uint64_t a){return reader.Ptr(a+O::ActorRootComponent);},
            [&](std::uint64_t type){std::uint32_t id{};return reader.Read(type+0x18,id)&&id?reader.Name(id):std::string{};});
        // Mines don't move once placed: read new ones now, all every 2 s.
        {const bool all=started-lastMineRefresh>=MineRefresh;if(all)lastMineRefresh=started;
         std::vector<std::uint64_t> mineAddresses;indexer.MineAddresses(all,mineAddresses);
         if(!mineAddresses.empty()){
            std::vector<Wardogs::Reader::Range> ranges;for(const auto a:mineAddresses)ranges.push_back({a,sizeof(Wardogs::Vector)});
            memory.Prefetch(ranges);
            changed|=indexer.RefreshMines([&](std::uint64_t a,Wardogs::Vector& v){return reader.Read(a,v);},
                [&](std::uint64_t actor,Wardogs::MineFields& f){
                    return reader.Read(actor+O::ActorOwner,f.owner)&&reader.Read(actor+O::MinePreviewMarker,f.marker)&&reader.Read(actor+O::MinePreviewMarker+4,f.stage);},
                all,&mineChecks);
            for(const auto& c:mineChecks){
                auto [it,isNew]=minesLogged.try_emplace(c.actor,c.state);
                if(!isNew&&it->second==c.state)continue;
                it->second=c.state;
                Log("Projectiles: mine %llx %s, %.0f m away (owner %llx, marker %u/%u)",(unsigned long long)c.actor,
                    c.state==Wardogs::MineState::Placed?"placed":"placement preview",(c.position-seed->local.position).Length()/100.,
                    (unsigned long long)c.fields.owner,c.fields.marker,c.fields.stage);
            }
         }}
        for(const auto& name:indexer.TakeUnmatched())Log("Projectiles: type '%s' looks like an explosive but is not marked",name.c_str());
        if(!statusText.empty()&&indexer.NameLookups()>0){ // names readable again
            Log("Projectiles: type names readable again - warnings back on.");
            statusText.clear();changed=true;
        }
        if(statusText.empty()&&indexer.NameLookups()==0&&started-arrayFoundAt>GraceSeconds){
            statusText="Projectile types unreadable";
            Log("Projectiles: no type names readable after %.0f s - grenade and mortar warnings unavailable.",GraceSeconds);
            publish(nullptr);
        }
        if(changed&&statusText.empty()){
            const auto& index=indexer.Index();
            auto count=[&](Wardogs::ProjectileKind k){return std::size_t(std::count_if(index.entries.begin(),index.entries.end(),[&](const auto& e){return e.kind==k;}));};
            Log("Projectiles: index %zu grenades, %zu shells, %zu mines",count(Wardogs::ProjectileKind::Grenade),count(Wardogs::ProjectileKind::MortarShell),count(Wardogs::ProjectileKind::Mine));
            publish(std::make_shared<const Wardogs::ProjectileIndex>(index));
            std::erase_if(minesLogged,[&](const auto& m){return std::none_of(index.entries.begin(),index.entries.end(),[&](const auto& e){return e.actor==m.first;});});
        }
        } // wantProjectiles
        if(!wantVehicles){if(!vehicles.Index().entries.empty()||vehicles.Index().world)resetVehicles();}
        else {   // Vehicles: new actors' types and the indexed parts' fields in one batch.
            std::vector<Wardogs::Reader::Range> ranges;
            for(const auto a:vehicles.Unseen(actors))ranges.push_back({a+O::UObjectClass,8});
            for(const auto& e:vehicles.Index().entries){
                ranges.push_back({e.actor+O::UObjectClass,8});ranges.push_back({e.actor+O::ActorRootComponent,8});
                ranges.push_back({e.actor+(e.part==Wardogs::VehiclePart::Hull?O::VehicleHullMesh:O::VehicleGunMesh),8});
                if(e.root&&e.root!=e.mesh)ranges.push_back({e.root+O::SkinnedAsset,8}); // a hull's other mesh candidate
                if(opts.vehicles){ // team and bone buffers: drawing only (labels-only mode skips them)
                    if(const auto f=vehicles.FactionField(e.type))ranges.push_back({e.actor+f,8});
                    if(e.factionData)ranges.push_back({e.factionData+O::FactionTag,4});
                    if(e.mesh)ranges.push_back({e.mesh+O::ComponentTransformsBuffer0,2*sizeof(Wardogs::Array)});
                }
                if(e.mesh){ranges.push_back({e.mesh+O::SkinnedAsset,8});
                    ranges.push_back({e.mesh+std::uint64_t(e.worldOffset>=0?e.worldOffset:int(O::ProjectileWorldTransform)),sizeof(Wardogs::Transform)});}
                if(e.part==Wardogs::VehiclePart::Gun&&e.root)ranges.push_back({e.root+O::SceneAttachParent,8});
                if(e.part==Wardogs::VehiclePart::Gun)ranges.push_back({e.actor+O::ActorOwner,8}); // its operator
            }
            if(!ranges.empty())memory.Prefetch(ranges);
            vehicles.drawing=opts.vehicles;
            const bool vehiclesChanged=vehicles.Update(world,actors,vehicleReads);
            for(const auto& name:vehicles.TakeUnmatched())Log("Vehicles: type '%s' looks like a vehicle but is not marked (survey it with --dump-vehicles)",name.c_str());
            for(const auto& note:vehicles.TakeUnnamed())Log("Vehicles: no full name for %s",note.c_str());
            for(const auto gun:vehicles.TakeModelless())Log("Vehicles: gun 0x%llX has an operator but no model (no gun label)",static_cast<unsigned long long>(gun));
            const auto& index=vehicles.Index();
            for(const auto& e:index.entries)if(e.model&&modelsLogged.insert(e.asset).second){
                Log("Vehicles: %s model '%s' - %d bones, %zu wheels%s",e.part==Wardogs::VehiclePart::Hull?"hull":"gun",e.model->label.c_str(),e.model->bones,e.model->wheels.size(),e.model->aim>0?", aim line":e.model->pivot>=0?", gun line":"");
                if(!Wardogs::VehicleNamed(e.model->asset))Log("Vehicles: no name for model '%s' (shown as '%s')",e.model->asset.c_str(),e.model->label.c_str());
            }
            if(vehiclesChanged){
                std::size_t hulls=0,guns=0,noModel=0,teams=0;
                for(const auto& e:index.entries){(e.part==Wardogs::VehiclePart::Hull?hulls:guns)++;if(!e.model)++noModel;if(e.factionData||e.factionId)++teams;}
                Log("Vehicles: index %zu hulls, %zu guns (%zu without a model, %zu with a team read)",hulls,guns,noModel,teams);
            }
            // Each hull's team id as read, logged when it changes (2026-12-12:
            // a tank's id stopped matching ours mid-survey; this shows to what).
            for(const auto& e:index.entries){
                if(e.part!=Wardogs::VehiclePart::Hull)continue;
                auto& last=teamsLogged[e.actor];
                if(last.first&&last.second==e.factionId)continue;
                last={true,e.factionId};
                Log("Vehicles: team of '%s' 0x%llX: field +0x%llX, component 0x%llX, id 0x%X (yours 0x%X)",e.model?e.model->label.c_str():"?",static_cast<unsigned long long>(e.actor),
                    static_cast<unsigned long long>(vehicles.FactionField(e.type)),static_cast<unsigned long long>(e.factionData),e.factionId,seed->local.factionId);
            }
            std::erase_if(teamsLogged,[&](const auto& t){return std::none_of(index.entries.begin(),index.entries.end(),[&](const auto& e){return e.actor==t.first;});});
            publishVehicles(index.entries.empty()?nullptr:std::make_shared<const Wardogs::VehicleIndex>(index));
        }
        if(started-lastBeat>=10){lastBeat=started;
            Log("Projectiles: %zu actors | %zu indexed | %zu type names read",actors.size(),indexer.Index().entries.size(),indexer.NameLookups());}
        const double spent=Seconds()-started;
        if(spent<ListInterval)std::this_thread::sleep_for(std::chrono::duration<double>(ListInterval-spent));
    }
    statusText.clear();publish(nullptr);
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
// Live check of the preview (plan Task 9): each of your throws is followed
// from the grenade positions the frame already has and logged against the
// arc drawn at release (ThrowRecorder.h); every 10 s, the baked surface under
// your feet against your feet height. Render thread only, no reads.
static Wardogs::ThrowArc::ThrowRecorder throwRecorder; // render thread only
static void LogThrows(const Wardogs::Frame& frame,const Settings& opts,double t){
    namespace TA=Wardogs::ThrowArc;
    auto& recorder=throwRecorder;static double lastGround=0;
    if(!opts.grenadePath)return;
    const bool grenade=std::any_of(frame.projectiles.begin(),frame.projectiles.end(),[](const auto& p){return p.kind==Wardogs::ProjectileKind::Grenade;});
    if(grenade||recorder.Busy()){
        const auto tiles=ArcTiles();
        for(const auto& report:recorder.Observe(t,frame.projectiles,*tiles)){
            const auto st=mapData?mapData->Status():Wardogs::MapStatus{};
            static const char* states[]={"ready","map not recognized","no map data","map data out of date","unknown structure"};
            Log("Throw %d: map '%s' (%s)",report.n,st.world.c_str(),states[int(st.state)]);
            for(const auto& line:report.Lines())Log("%s",line.c_str());
        }
    }
    if(mapData&&frame.local.position.Valid()&&Seconds()-lastGround>=10){
        lastGround=Seconds();
        const Wardogs::Vector feet{frame.local.position.x,frame.local.position.y,frame.local.position.z-Wardogs::Offsets::PlayerFeetDrop};
        const auto tiles=ArcTiles();double z{};
        if(tiles->Size()&&TA::SurfaceBelow(*tiles,feet,z))
            Log("Ground: baked surface %+.0f cm from your feet height at (%.0f, %.0f, %.0f)",z-feet.z,feet.x,feet.y,feet.z);
    }
}
// Grenade path preview: while a frag is in hand, the throw arc from the
// camera to where it ends. End marker: filled dot = hits map data, hollow ring
// = lands at your feet height over unloaded map data, ring with 4 ticks = the
// fuse ends it in the air, none = still flying at the time limit.
static void DrawThrowArc(ImDrawList* draw,const Wardogs::ProjectionContext& projection,const Wardogs::Frame& frame,const Settings& opts,float scale,float width,float height){
    namespace TA=Wardogs::ThrowArc;
    static TA::OwnerVelocity ownerVelocity; // render thread only
    const double t=frame.captureTime>0?frame.captureTime:Seconds();
    LogThrows(frame,opts,t);
    const auto state=GetThrowState();
    if(!TA::ShouldDrawArc(state,Seconds(),opts.grenadePath)){ownerVelocity.Clear();return;}
    const bool feet=frame.local.position.Valid();
    const auto velocity=ownerVelocity.Update(frame.local.position,t);
    const double groundZ=feet?frame.local.position.z-Wardogs::Offsets::PlayerFeetDrop:-1e9;
    throwRecorder.Aim(t,frame.camera,velocity,groundZ);
    const auto tiles=ArcTiles();
    const auto arc=TA::ComputeArc(frame.camera,TA::ParamsFor(state.mode,frame.camera.rotation.x,velocity),*tiles,groundZ,state.fuseLeft);
    if(arc.points.size()<2)return;
    const auto color=PackedColor(opts.colors[GrenadePathColor]),outline=PackedColor(opts.colors[OutlineColor]);
    // Points behind the camera, or projected absurdly far off screen, split the line.
    const float limit=4*std::max(width,height);
    std::vector<ImVec2> run;run.reserve(arc.points.size());bool drew=false;
    auto flush=[&]{
        if(run.size()>=2){
            draw->AddPolyline(run.data(),int(run.size()),outline,ImDrawFlags_None,5.f*scale);
            draw->AddPolyline(run.data(),int(run.size()),color,ImDrawFlags_None,2.5f*scale);
            drew=true;
        }
        run.clear();};
    for(const auto& p:arc.points){
        ImVec2 s;
        if(Project(projection,p,s)&&std::fabs(s.x)<limit&&std::fabs(s.y)<limit)run.push_back(s);else flush();
    }
    flush();
    if(drew)++arcsDrawn;
    ImVec2 c;
    if(arc.how==TA::ArcEnd::TimeLimit||!Project(projection,arc.end,c)||c.x<-30||c.x>width+30||c.y<-30||c.y>height+30)return;
    const float r=7.f*scale; // as the grenade dot
    if(arc.how==TA::ArcEnd::Hit){draw->AddCircleFilled(c,r,outline,24);draw->AddCircleFilled(c,r-2.f*scale,color,24);}
    else{
        draw->AddCircle(c,r,outline,24,4.5f*scale);draw->AddCircle(c,r,color,24,2.f*scale);
        if(arc.how==TA::ArcEnd::Fuse)for(int k=0;k<4;++k){
            const float a=(45.f+90.f*k)*3.14159265f/180.f,dx=std::cos(a),dy=std::sin(a);
            const ImVec2 in{c.x+dx*(r+2.f*scale),c.y+dy*(r+2.f*scale)},out{c.x+dx*(r+8.f*scale),c.y+dy*(r+8.f*scale)};
            draw->AddLine(in,out,outline,4.5f*scale);draw->AddLine(in,out,color,2.f*scale);
        }
    }
    ++arcMarkers;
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
    enum Stage { DrawStage, RadarStage, MenuStage, RenderStage, PresentStage, ReadStage, WaitStage, StageCount };
    static constexpr const char* names[StageCount]={"draw","radar","menu","render","present","read","wait"};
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
    const auto labelled=LabelledGroups(frame,opts);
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
        // Seat labels (design 2026-12-12): the gun a player operates, in the
        // vehicle color; nothing while driving or riding the APC; else the
        // held item. Drawn for seated players too (live 2026-12-13: the
        // seated branch below used to skip every label).
        const auto seatLabel=Wardogs::ChooseSeatLabel(p.operating!=nullptr,p.seatedIn!=0,p.hands,p.inApc,labelled.contains(p.operatingGroup));
        const bool hasWeapon=opts.weapon&&(seatLabel==Wardogs::SeatLabel::Gun||(seatLabel==Wardogs::SeatLabel::Held&&!p.weapon.empty()));
        auto weaponLabel=[&](ImVec2 at){
            // HeldItemText views either p.weapon or a string literal: both are
            // NUL-terminated, so .data() is safe here with no per-frame copy.
            if(hasWeapon&&seatLabel==Wardogs::SeatLabel::Gun)ClearLabel(draw,at,p.operating->gunLabel.c_str(),PackedColor(opts.colors[VehicleColor]),outline,labelSize,compact);
            else if(hasWeapon)ClearLabel(draw,at,HeldItemText(p.weapon,p.weaponKind,opts.weaponTypeLabels).data(),PackedColor(opts.colors[WeaponOther+int(p.weaponKind)]),outline,labelSize,compact);};
        // Seated in a vehicle (Garrett 2026-12-11): head and spine only; the
        // vehicle itself carries the rest. Without a pose they keep the
        // normal box, so a seated player never disappears.
        if(opts.vehicles&&p.seatedIn&&p.hasBones){
            if(meters>opts.range)continue;
            float spine=0;
            for(auto& edge:Wardogs::SeatedEdges){
                if(!p.boneValid[edge[0]]||!p.boneValid[edge[1]])continue;
                double ax{},ay{},bx{},by{};
                if(!projection.ProjectSegment(p.bones[edge[0]],p.bones[edge[1]],ax,ay,bx,by))continue;
                const ImVec2 a{float(ax),float(ay)},b{float(bx),float(by)};spine+=std::hypot(b.x-a.x,b.y-a.y);
                draw->AddLine(a,b,outline,4.f*scale);draw->AddLine(a,b,color(BoneColor),2.f*scale);
            }
            double hx{},hy{};
            if(p.boneValid[0]&&projection.Project(p.bones[0],hx,hy)){
                const float r=std::clamp(spine/5.f,2.5f,30.f);
                draw->AddCircle({float(hx),float(hy)},r,outline,0,3.f*scale);draw->AddCircle({float(hx),float(hy)},r,color(BoneColor),0,1.5f*scale);
                // The weapon label only (the vehicle carries the rest), above the head.
                if(hasWeapon&&hx>=0&&hx<width&&hy>=0&&hy<height){weaponLabel({float(hx),std::max(float(hy)-r-labelSize-4.f*scale,labelSize+5*scale)});++seatedWeaponLabels;}
            }
            continue;
        }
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
        // Box: the screen extent of the skeleton (all valid joints, feet
        // included even when not drawn), so it matches standing, crouched
        // and prone players. Without a skeleton, or with a joint behind the
        // camera, a standing-size (or downed-size) box around the position.
        float left{},right{},y{},end{},center{},rawHeight{};
        bool fitted=false;
        if(p.hasBones){
            float minX=FLT_MAX,minY=FLT_MAX,maxX=-FLT_MAX,maxY=-FLT_MAX;int joints=0;
            for(size_t slot=0;slot<22;++slot){
                if(!p.boneValid[slot])continue;
                double jx{},jy{};
                if(!projection.Project(p.bones[slot],jx,jy)){joints=-1;break;}
                minX=std::min(minX,float(jx));maxX=std::max(maxX,float(jx));minY=std::min(minY,float(jy));maxY=std::max(maxY,float(jy));++joints;
            }
            if(joints>=4){
                const auto box=Wardogs::FitBox(minX,minY,maxX,maxY);
                left=box.left;right=box.right;y=box.top;end=box.bottom;center=(left+right)*.5f;
                rawHeight=std::max(box.Width(),box.Height()); // body size, standing or prone (head ring radius)
                fitted=rawHeight>=2;
            }
        }
        if(!fitted){
            auto head=p.position+Wardogs::Vector{0,0,p.downed?38.:90.};auto foot=p.position-Wardogs::Vector{0,0,p.downed?38.:90.};
            double tx{},ty{},bx{},by{};
            if(!projection.ProjectSegment(head,foot,tx,ty,bx,by,false))continue;
            rawHeight=float(std::abs(by-ty));if(rawHeight<2)continue;
            center=float((tx+bx)*.5);
            left=center-rawHeight*.275f;right=center+rawHeight*.275f;
            y=float(std::min(ty,by));end=float(std::max(ty,by));
        }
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
        if(opts.names&&!p.name.empty())ClearLabel(draw,{top.x,above-(hasWeapon?labelSize+3*scale:0)},p.name.c_str(),color(NameColor),outline,labelSize,compact);
        weaponLabel({top.x,above});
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
    // Vehicles (design 2026-12-11): a frame, not bones - hull box from the
    // model's reference bounds, live wheel joints, gun line pivot to muzzle.
    if(opts.vehicles){
        const auto fill=PackedColor(opts.colors[VehicleColor]),outline=PackedColor(opts.colors[OutlineColor]);
        auto line=[&](Wardogs::Vector a,Wardogs::Vector b,float w){
            double ax{},ay{},bx{},by{};
            if(!projection.ProjectSegment(a,b,ax,ay,bx,by))return;
            draw->AddLine({float(ax),float(ay)},{float(bx),float(by)},outline,w+2.f*scale);
            draw->AddLine({float(ax),float(ay)},{float(bx),float(by)},fill,w);};
        auto dot=[&](Wardogs::Vector at,float r){
            double x{},y{};if(!projection.Project(at,x,y))return;
            draw->AddCircleFilled({float(x),float(y)},r+scale,outline,12);draw->AddCircleFilled({float(x),float(y)},r,fill,12);};
        std::unordered_map<std::uint64_t,const Wardogs::Transform*> hulls; // group -> its hull's mesh transform
        for(const auto& v:frame.vehicles)if(!v.gun&&v.actor==v.group)hulls[v.group]=&v.world;
        for(const auto& v:frame.vehicles){
            if(!v.model||!Wardogs::DrawVehicleGroup(v.occupied,opts.vehiclesEmpty,v.localInside,Wardogs::VehicleRelation(frame.local,v),opts.vehiclesHideFriendly))continue;
            const double meters=(v.world.translation-frame.local.position).Length()/100.;
            if(!std::isfinite(meters)||meters>opts.vehicleRange)continue;
            const auto& m=*v.model;
            if(v.gun){
                const std::size_t at=m.wheels.size();
                // The line only while someone operates the gun (Garrett 2026-12-13).
                if(!v.manned){}
                else if(m.pivot>=0&&m.muzzle>=0&&v.pointValid.size()>=at+2&&v.pointValid[at]&&v.pointValid[at+1]){
                    auto [start,end]=v.aimValid?Wardogs::GunLineEndsAimed(v.points[at+1],v.aim,Wardogs::MinGunLine)
                                               :Wardogs::GunLineEnds(m,v.points[at],v.points[at+1],Wardogs::MinGunLine);
                    // One gun piece across both sides (Little Bird miniguns): its line on the hull's centerline.
                    if(const auto hull=hulls.find(v.group);m.centerLine&&hull!=hulls.end()){start=Wardogs::CenterOnHull(*hull->second,start);end=Wardogs::CenterOnHull(*hull->second,end);}
                    if(v.actor!=v.group)end=Wardogs::ExtendGunLine(start,end,Wardogs::MinGunLine); // on a vehicle: past its body
                    line(start,end,2.5f*scale);dot(end,2.5f*scale);}
                else if(m.aim>0&&v.pointValid.size()>=at+1&&v.pointValid[at]){ // rocket pods: along the mesh's facing, on the hull's centerline
                    const auto hull=hulls.find(v.group);
                    const auto start=hull!=hulls.end()?Wardogs::CenterOnHull(*hull->second,v.points[at]):v.points[at];
                    const auto end=Wardogs::AimEnd(v.world,start,std::max(m.aim,Wardogs::MinGunLine));
                    line(start,end,2.5f*scale);dot(end,2.5f*scale);}
                // A gun with no hull (placed weapons) carries its own label,
                // whether or not its line drew this frame.
                if(opts.vehicleLabels&&v.actor==v.group){
                    double x{},y{};
                    if(projection.Project(Wardogs::PlacedLabelAnchor(v),x,y)){
                        char label[96];std::snprintf(label,sizeof(label),"%s  %d m",v.label?v.label->c_str():m.gunLabel.c_str(),int(std::lround(meters)));
                        ClearLabel(draw,{float(x),float(y)-labelSize-6.f*scale},label,fill,outline,labelSize,compact);
                    }
                }
                continue;
            }
            const auto corners=Wardogs::HullCorners(v.world,m.lo,m.hi);
            for(const auto& edge:Wardogs::HullEdges)line(corners[edge[0]],corners[edge[1]],1.5f*scale);
            for(std::size_t i=0;i<m.wheels.size()&&i<v.pointValid.size();++i)if(v.pointValid[i])dot(v.points[i],3.f*scale);
            if(opts.vehicleLabels){
                double x{},y{};
                if(projection.Project(v.world.Apply({(m.lo.x+m.hi.x)*.5,(m.lo.y+m.hi.y)*.5,m.hi.z}),x,y)){
                    char label[96];std::snprintf(label,sizeof(label),"%s  %d m",v.label?v.label->c_str():m.label.c_str(),int(std::lround(meters)));
                    ClearLabel(draw,{float(x),float(y)-labelSize-6.f*scale},label,fill,outline,labelSize,compact);
                }
            }
        }
    }
    // Grenade and mortar indicator (design 2026-12-10). Grenades: a dot on the
    // grenade with its distance. Mortar shells: a dot on the ground where the
    // shell is predicted to land, with seconds until impact.
    {const auto grenadeFill=PackedColor(opts.colors[GrenadeColor]),mortar=PackedColor(opts.colors[MortarColor]),outline=PackedColor(opts.colors[OutlineColor]);
     auto onScreen=[&](double x,double y){return x>=-30&&x<=width+30&&y>=-30&&y<=height+30;};
     const auto mineFill=PackedColor(opts.colors[MineColor]);
     for(const auto& n:frame.projectiles){
        const bool mine=n.kind==Wardogs::ProjectileKind::Mine;
        if(mine?!opts.mines:(n.kind!=Wardogs::ProjectileKind::Grenade||!opts.grenades))continue;
        const double meters=(n.position-frame.local.position).Length()/100.;
        if(meters>std::max(mine?opts.mineRadius:opts.grenadeRadius,mine?0:opts.grenadePointer))continue;
        double x{},y{};
        const bool visible=projection.Project(n.position,x,y)&&onScreen(x,y);
        const auto mark=Wardogs::ChooseGrenadeMark(mine,meters,visible,mine?opts.mineRadius:opts.grenadeRadius,opts.grenadePointer);
        if(mark==Wardogs::GrenadeMark::None)continue;
        if(mark==Wardogs::GrenadeMark::Pointer){
            // Off-screen pointer: a grenade landing beside or behind the
            // player gets an arrow on a ring around the crosshair, inside the
            // player arrows' ring.
            double dx{},dy{};
            if(!Wardogs::OffscreenDirection(frame.camera,n.position,dx,dy))continue;
            const float ux=float(dx),uy=float(dy),ring=std::min(width,height)*.2f;
            const ImVec2 c{width*.5f+ux*ring,height*.5f+uy*ring};
            const ImVec2 tip{c.x+ux*16*scale,c.y+uy*16*scale};
            const ImVec2 baseA{c.x-ux*11*scale-uy*10*scale,c.y-uy*11*scale+ux*10*scale};
            const ImVec2 baseB{c.x-ux*11*scale+uy*10*scale,c.y-uy*11*scale-ux*10*scale};
            draw->AddTriangleFilled(tip,baseA,baseB,grenadeFill);
            draw->AddTriangle(tip,baseA,baseB,outline,2.f*scale);
            char label[16];std::snprintf(label,sizeof(label),"%d m",int(std::lround(meters)));
            const ImVec2 at{c.x-ux*(labelSize+8.f*scale),c.y-uy*(labelSize+8.f*scale)-labelSize*.5f};
            ClearLabel(draw,at,label,grenadeFill,outline,labelSize,compact);
            continue;
        }
        const ImVec2 c{float(x),float(y)};const float r=7.f*scale;
        const auto fill=mine?mineFill:grenadeFill;
        if(mine){ // diamond, so a mine reads differently from a grenade
            draw->AddQuadFilled({c.x,c.y-r-scale},{c.x+r+scale,c.y},{c.x,c.y+r+scale},{c.x-r-scale,c.y},outline);
            draw->AddQuadFilled({c.x,c.y-r+scale},{c.x+r-scale,c.y},{c.x,c.y+r-scale},{c.x-r+scale,c.y},fill);
        }else{
            draw->AddCircleFilled(c,r,outline,24);
            draw->AddCircleFilled(c,r-2.f*scale,fill,24);
        }
        char label[16];std::snprintf(label,sizeof(label),"%d m",int(std::lround(meters)));
        ClearLabel(draw,{c.x,c.y-r-labelSize-4.f*scale},label,fill,outline,labelSize,compact);
     }
     if(opts.mortars)for(const auto& impact:frame.shellImpacts){
        const Wardogs::Vector d=impact.point-frame.local.position;
        if(std::hypot(d.x,d.y)/100.>opts.mortarRadius)continue;
        double x{},y{};
        if(!projection.Project(impact.point,x,y)||!onScreen(x,y)){
            // Landing on or right beside the player: the centre is out of view,
            // so the countdown goes under the crosshair instead.
            if(std::hypot(d.x,d.y)>1000)continue;
            const std::string label="MORTAR "+Wardogs::MortarLabel(impact.secondsLeft,std::hypot(d.x,d.y)/100.);
            ClearLabel(draw,{width*.5f,height*.5f+60.f*scale},label.c_str(),mortar,outline,labelSize,compact);
            continue;
        }
        // Landing mark only (Garrett 2026-12-10: the 5 m ground ring is not needed).
        draw->AddCircleFilled({float(x),float(y)},5.f*scale,outline,16);
        draw->AddCircleFilled({float(x),float(y)},3.5f*scale,mortar,16);
        const std::string label=Wardogs::MortarLabel(impact.secondsLeft,std::hypot(d.x,d.y)/100.);
        ClearLabel(draw,{float(x),float(y)-labelSize-6.f*scale},label.c_str(),mortar,outline,labelSize,compact);
     }}
    DrawThrowArc(draw,projection,frame,opts,scale,width,height);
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
static void LogNearbyRadar(const Wardogs::Frame* frame,const Wardogs::RawHistory& motion,const Settings& opts){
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
        local.downed?1:0,int(frame->players.size()),enemies,shown,opts.radarRange," (raw)");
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
    // ESP section (2026-12-09 distance markers with no skeleton): every player
    // the ESP draws, nearest first, with the angle from the view axis and what
    // the motion reader did about the skeleton on its newest capture.
    const auto policy=MakePolicy(opts);
    std::vector<const Wardogs::Player*> esp;
    for(const auto& p:frame->players)if(Wardogs::PolicyDrawable(*frame,p,policy))esp.push_back(&p);
    std::sort(esp.begin(),esp.end(),[&](auto a,auto b){return (a->position-local.position).Length()<(b->position-local.position).Length();});
    constexpr double Rad=3.14159265358979323846/180.;
    const double pitch=frame->camera.rotation.x*Rad,yaw=frame->camera.rotation.y*Rad;
    const Wardogs::Vector forward{std::cos(pitch)*std::cos(yaw),std::cos(pitch)*std::sin(yaw),std::sin(pitch)};
    Log("ESP dump: %zu players drawn (skeletons %s, range %d m, half fov %.0f deg)",esp.size(),policy.bones?"on":"off",opts.range,frame->camera.fov*.5);
    for(std::size_t k=0;k<esp.size()&&k<30;++k){
        const auto& p=*esp[k];
        const auto d=p.position-frame->camera.location;const double length=d.Length();
        const double angle=length>0?std::acos(std::clamp((forward.x*d.x+forward.y*d.y+forward.z*d.z)/length,-1.,1.))/Rad:0;
        auto note=p.poseNote;bool fresh=false;
        if(newest)for(const auto& q:newest->players)if(q.pawn==p.pawn){note=q.poseNote;fresh=true;break;}
        Log("  %.0f m, %.0f deg off the view axis | %s%s | skeleton drawn %d (%d bones) | newest read: %s%s | skeleton setup %s array 0x%X reference %d | pawn %llx",
            (p.position-local.position).Length()/100.,angle,p.dead?"dead":p.downed?"downed":"alive",Wardogs::TeamRelation(local,p)==Wardogs::Relation::Enemy?" enemy":"",
            p.hasBones?1:0,int(std::count(p.boneValid.begin(),p.boneValid.end(),true)),Wardogs::PoseNoteText(note),fresh?"":" (not in the newest read)",
            p.motion&&p.motion->poseOffset>=0?"yes":"no",p.motion?unsigned(std::max(p.motion->poseOffset,0)):0u,p.motion&&p.motion->hasReference?1:0,
            static_cast<unsigned long long>(p.pawn));
        if(p.seatedIn||p.operating){
            const auto rule=Wardogs::ChooseSeatLabel(p.operating!=nullptr,p.seatedIn!=0,p.hands,p.inApc,LabelledGroups(*frame,opts).contains(p.operatingGroup));
            Log("    seat %llx | hands %d | in APC %d | operating '%s' | held '%s' | label %s",static_cast<unsigned long long>(p.seatedIn),p.hands,p.inApc?1:0,
                p.operating?p.operating->gunLabel.c_str():"",p.weapon.c_str(),rule==Wardogs::SeatLabel::Gun?"gun":rule==Wardogs::SeatLabel::None?"none":"held");
        }
    }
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
        // Vehicle squares out to the radar's range (design 2026-12-13): near
        // hull views, then far hulls from the 10 Hz index; with the ESP off too.
        if(opts.vehicles&&opts.vehicleRadar)for(const auto& b:Wardogs::Radar::VehicleBlipPositions(*frame,{opts.vehiclesEmpty,opts.vehiclesHideFriendly})){
            double x{},y{};if(!projection.Project(b.position,x,y))continue;
            if(b.group==0xD00)++radarFarBlips; // the self-test frame's far blip
            const ImVec2 point{center.x+float(x)*plotRadius,center.y+float(y)*plotRadius};
            const float r=4.f+float(opts.radarBlipBorder);
            draw->AddRectFilled({point.x-r,point.y-r},{point.x+r,point.y+r},PackedColor(opts.colors[VehicleColor]));
        }
        if(opts.esp&&opts.grenadeRadar){
            for(const auto& n:frame->projectiles){
                const bool mine=n.kind==Wardogs::ProjectileKind::Mine;
                if(mine?!opts.mines:(n.kind!=Wardogs::ProjectileKind::Grenade||!opts.grenades))continue;
                if((n.position-frame->local.position).Length()/100.>(mine?opts.mineRadius:opts.grenadeRadius))continue;
                double x{},y{};if(!projection.Project(n.position,x,y))continue;
                const ImVec2 point{center.x+float(x)*plotRadius,center.y+float(y)*plotRadius};
                const float r=3.f+float(opts.radarBlipBorder);
                if(mine)draw->AddQuadFilled({point.x,point.y-r-1},{point.x+r+1,point.y},{point.x,point.y+r+1},{point.x-r-1,point.y},PackedColor(opts.colors[MineColor]));
                else draw->AddCircleFilled(point,r,PackedColor(opts.colors[GrenadeColor]),12);
            }
            if(opts.mortars)for(const auto& impact:frame->shellImpacts){
                const Wardogs::Vector d=impact.point-frame->local.position;
                if(std::hypot(d.x,d.y)/100.>opts.mortarRadius)continue;
                double x{},y{};if(!projection.Project(impact.point,x,y))continue;
                const ImVec2 point{center.x+float(x)*plotRadius,center.y+float(y)*plotRadius};
                draw->AddCircle(point,5.f+float(opts.radarBlipBorder),PackedColor(opts.colors[MortarColor]),16,2.f);
            }
        }
        // Fixed up-pointing arrow: the plot rotates with the selected frame's yaw.
        draw->AddTriangleFilled({center.x,center.y-8},{center.x-5,center.y+5},{center.x+5,center.y+5},IM_COL32(105,220,255,255));
    }
    char label[64];
    if(ready)std::snprintf(label,sizeof(label),"%d m",opts.radarRange);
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
static bool Menu(const std::string& message,double readMs,double ageMs){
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
    changed|=ImGui::Checkbox("Fill skipped game updates",&edit.stepFill);
    if(ImGui::IsItemHovered())ImGui::SetTooltip("The game moves some players only every few frames; draws them carrying on between updates (at most one step ahead)");
    changed|=ImGui::Checkbox("Smooth fast-moving players",&edit.smoothing);
    if(ImGui::IsItemHovered())ImGui::SetTooltip("Evens out frame-to-frame wobble of running players (at most 7 cm from the read); steady movement is followed with no lag");
    changed|=ImGui::Checkbox("Distance",&edit.distance);ImGui::SameLine(215);changed|=ImGui::Checkbox("Team check",&edit.team);
    changed|=ImGui::Checkbox("Player names",&edit.names);
    changed|=ImGui::Checkbox("Compact labels (faster)",&edit.compactLabels);
    changed|=ImGui::Checkbox("Current weapon",&edit.weapon);
    if(edit.weapon){ImGui::Indent(16);changed|=ImGui::Checkbox("Show weapon type instead of name",&edit.weaponTypeLabels);
        if(ImGui::IsItemHovered())ImGui::SetTooltip("Guns show Assault, SMG, Sniper... instead of their name; items keep their label");
        ImGui::Unindent(16);}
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
    if(edit.grenades){ImGui::Indent(16);changed|=ImGui::SliderInt("Grenade radius",&edit.grenadeRadius,10,100,"%d m",ImGuiSliderFlags_AlwaysClamp);
        changed|=ImGui::SliderInt("Off-screen pointer",&edit.grenadePointer,0,20,edit.grenadePointer?"%d m":"off",ImGuiSliderFlags_AlwaysClamp);
        if(ImGui::IsItemHovered())ImGui::SetTooltip("Arrow around the crosshair toward a grenade this close that is out of view.");
        ImGui::Unindent(16);}
    changed|=ImGui::Checkbox("Grenade path preview",&edit.grenadePath);
    if(ImGui::IsItemHovered())ImGui::SetTooltip("While you hold a frag grenade: its throw path and where it lands.\nFilled dot: hits the map. Ring: lands at your feet height (no map data there).\nRing with ticks: bursts in the air.");
    if(edit.grenadePath){ImGui::Indent(16);
        using State=Wardogs::MapStatus::State;
        const auto st=mapData?mapData->Status():Wardogs::MapStatus{};
        switch(st.state){
        case State::Ready:
            // No build id is read from the game, so the bake's own date stands in.
            if(!st.baked.empty())ImGui::TextDisabled("map data for %s, baked %s",st.world.c_str(),st.baked.substr(0,10).c_str());
            break;
        case State::NoWorld:ImGui::TextDisabled("map not recognized");break;
        case State::NoBake:ImGui::TextDisabled("no map data for %s: run bake.ps1",st.world.empty()?"this map":st.world.c_str());break;
        case State::Stale:ImGui::TextDisabled("map data out of date: run bake.ps1");break;
        case State::UnknownBuildable:ImGui::TextDisabled("unknown structure %s ignored",st.detail.substr(st.detail.rfind(' ')+1).c_str());break;
        }
        if(!st.detail.empty()&&ImGui::IsItemHovered())ImGui::SetTooltip("%s",st.detail.c_str());
        if(st.state!=State::Ready&&st.state!=State::UnknownBuildable)ImGui::TextDisabled("without map data the path ends at your feet height");
        if(!GetThrowState().holdKnown)ImGui::TextDisabled("throw mode unknown: assuming overhand");
        if(!edit.grenades)ImGui::TextDisabled("throw log off: it follows your grenade through the grenade warning");
        ImGui::Unindent(16);}
    changed|=ImGui::Checkbox("Mortar warning",&edit.mortars);
    if(edit.mortars){ImGui::Indent(16);changed|=ImGui::SliderInt("Mortar radius",&edit.mortarRadius,10,150,"%d m",ImGuiSliderFlags_AlwaysClamp);ImGui::Unindent(16);}
    changed|=ImGui::Checkbox("Mine warning",&edit.mines);
    if(ImGui::IsItemHovered())ImGui::SetTooltip("Placed AT mines and claymores, yours and your team's included.");
    if(edit.mines){ImGui::Indent(16);changed|=ImGui::SliderInt("Mine radius",&edit.mineRadius,10,100,"%d m",ImGuiSliderFlags_AlwaysClamp);ImGui::Unindent(16);}
    if(edit.grenades||edit.mortars||edit.mines)changed|=ImGui::Checkbox("Show grenades, mortars and mines on radar",&edit.grenadeRadar);
    changed|=ImGui::Checkbox("Vehicles (experimental)",&edit.vehicles);
    if(ImGui::IsItemHovered())ImGui::SetTooltip("Hull box, wheels and gun barrel of vehicles with someone in them.\nPlayers inside a vehicle show head and spine only.");
    if(edit.vehicles){ImGui::Indent(16);
        changed|=ImGui::Checkbox("Hide friendly vehicles",&edit.vehiclesHideFriendly);
        if(ImGui::IsItemHovered())ImGui::SetTooltip("Your team's vehicles: from the players inside, or the vehicle's own team.\nA vehicle whose team can't be read stays drawn.");
        changed|=ImGui::Checkbox("Show empty vehicles",&edit.vehiclesEmpty);
        changed|=ImGui::Checkbox("Vehicle labels",&edit.vehicleLabels);
        changed|=ImGui::Checkbox("Vehicles on radar",&edit.vehicleRadar);
        if(ImGui::IsItemHovered())ImGui::SetTooltip("Vehicle squares on the radar out to its full range.\nBeyond Vehicle range they update 10 times a second. Shown with the ESP off too.");
        changed|=ImGui::SliderInt("Vehicle range",&edit.vehicleRange,10,1000,"%d m",ImGuiSliderFlags_AlwaysClamp);
        ImGui::Unindent(16);}
    {std::string why;{std::lock_guard lock(stateMutex);why=projectileStatus;}
     if(!why.empty()&&(edit.grenades||edit.mortars||edit.mines))ImGui::TextDisabled("Grenade/mortar/mine warning: %s",why.c_str());}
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
    ImGui::Text("Draw %.0f FPS | Read %.1f ms | Age %.1f ms",ImGui::GetIO().Framerate,readMs,ageMs);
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
    }
    // One grenade in flight and one predicted mortar landing, so the indicator
    // drawing runs too.
    f.projectiles.push_back({0x900,Wardogs::ProjectileKind::Grenade,{800.+std::sin(time)*100,-150,60}});
    f.shellImpacts.push_back({0x901,{2500,300,-60},std::max(0.1,9.-std::fmod(time,9.))});
    f.projectiles.push_back({0x902,Wardogs::ProjectileKind::Mine,{1200,250,-60}});
    f.projectiles.push_back({0x903,Wardogs::ProjectileKind::Grenade,{-300,120,-60}}); // behind and right: off-screen pointer
    // A tank with a gunner (vehicle frame and a seated player's head and spine)
    // an empty enemy one (drawn: the test turns on "Show empty vehicles") and
    // an empty friendly one (hidden by "Hide friendly vehicles").
    static const auto hull=std::make_shared<const Wardogs::VehicleModel>(Wardogs::BuildVehicleModel("SK_TNK_02",
        {"root_J","body_J","body2_J","wheelSpinR_01_J","wheelSpinR_02_J","wheelSpinR_03_J","wheelSpinL_01_J","wheelSpinL_02_J","wheelSpinL_03_J"},
        {{0,0,0},{330,140,190},{-300,-140,0},{250,137,45},{0,137,45},{-250,137,45},{250,-137,45},{0,-137,45},{-250,-137,45}},Wardogs::VehiclePart::Hull));
    static const auto turret=std::make_shared<const Wardogs::VehicleModel>(Wardogs::BuildVehicleModel("SK_TNK_02_Turret",
        {"rootTurret_J","turretPitch_Attach","muzzleFlash_01_Socket"},{{0,0,0},{97,0,64},{901,0,70}},Wardogs::VehiclePart::Gun));
    static const auto pods=std::make_shared<const Wardogs::VehicleModel>(Wardogs::BuildVehicleModel("SKM_ROT_02_MisslePods_01a",{"Root"},{{0,0,-21}},Wardogs::VehiclePart::Gun));
    static const std::vector<Wardogs::Vector> hullRef{{250,137,45},{0,137,45},{-250,137,45},{250,-137,45},{0,-137,45},{-250,-137,45}};
    auto part=[&](std::uint64_t actor,std::uint64_t group,const std::shared_ptr<const Wardogs::VehicleModel>& model,Wardogs::Vector at,double yaw,const std::vector<Wardogs::Vector>& ref,bool occupied,std::uint32_t team){
        Wardogs::VehicleView v;v.actor=actor;v.group=group;v.gun=model==turret||model==pods;v.model=model;v.occupied=occupied;v.factionId=team;
        if(occupied)v.occupants=Wardogs::Relation::Enemy;
        const double h=yaw*3.141592653589793/360.;v.world.rotation={0,0,std::sin(h),std::cos(h)};v.world.translation=at;
        for(const auto& r:ref){v.points.push_back(v.world.Apply(r));v.pointValid.push_back(true);}
        v.manned=v.gun&&occupied;
        f.vehicles.push_back(std::move(v));};
    part(0xA00,0xA00,hull,{1000,350,-170},30,hullRef,true,0);
    part(0xA01,0xA00,turret,{1000,350,20},30+std::sin(time)*20,{{97,0,64},{901,0,70}},true,0);
    part(0xB00,0xB00,hull,{1200,-250,-170},-60,hullRef,false,2); // empty enemy: drawn with "Show empty vehicles"
    // A hull beyond Vehicle range: a radar blip from the index (design 2026-12-13).
    {Wardogs::VehicleBlip b;b.group=0xD00;b.position={15000,6000,-170};b.occupied=true;b.factionId=2;b.occupants=Wardogs::Relation::Enemy;f.vehicleBlips.push_back(b);}
    part(0xC00,0xC00,hull,{1500,650,-170},10,hullRef,false,1);   // empty friendly: hidden by "Hide friendly vehicles"
    part(0xB01,0xB00,pods,{1200,-250,30},-60,{{0,0,-21}},false,2);    // rocket pods on the empty enemy: an aim line
    // The gunner operates the turret; a passenger beside them keeps their rifle.
    f.players[5].seatedIn=0xA00;f.players[5].hands=0;
    {static const auto howitzer=[]{auto m=*turret;m.gunLabel="Howitzer";return std::make_shared<const Wardogs::VehicleModel>(std::move(m));}();f.players[5].operating=howitzer;f.players[5].operatingGroup=0xA00;}
    f.players[6].seatedIn=0xA00;f.players[6].hands=1;f.players[6].weapon="AK-74";
    return f;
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
    // Settings and console log are named after the executable, so a renamed
    // copy (another build side by side) never shares files.
    wchar_t exe[MAX_PATH];GetModuleFileNameW(nullptr,exe,MAX_PATH);
    const auto exeStem=std::filesystem::path(exe).stem();
    logFileName=exeStem.string()+"-console.log";
    // Linker dependent-load flags protect startup imports before main runs.
    // This policy covers subsequent bare-name library loads, including ImGui.
    if(!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32)){
        Log("SECURITY ERROR: DLL search restriction failed (%lu).",GetLastError());return 1;
    }
    Dma::transferThreadName="render"; // GUI thread
    if(argc>1&&std::string_view(argv[1])=="--verify-runtime")return Runtime(true)?0:1;
    const bool radarTest=argc>1&&std::string_view(argv[1])=="--radar-test";
    const bool blackTest=argc>1&&std::string_view(argv[1])=="--black-overlay-test";
    const bool overlayTest=blackTest||(argc>1&&std::string_view(argv[1])=="--overlay-test");
    expandColorsTest=argc>1&&std::string_view(argv[1])=="--colors-test";
    const bool test=radarTest||overlayTest||expandColorsTest||(argc>1&&std::string_view(argv[1])=="--self-test");
    Log("Wardogs Lite (raw reads) starting. DELETE: menu | END: exit. Console output is also saved to %s.",logFileName.c_str());
    const bool check=argc>1&&std::string_view(argv[1])=="--check-runtime";
    if(!test&&!Runtime()){
        if(!check)MessageBoxW(nullptr,L"A runtime library could not be loaded. See the console for the filename and Windows error.",L"Wardogs Lite",MB_ICONERROR);
        return 1;
    }
    if(check){Log("Runtime passed; DMA not opened.");return 0;}
    if(!test)PrepareConsole(L"Wardogs Lite (raw reads) - startup and diagnostics");
    if(test){settings.blackBackground=blackTest;settings.radar=radarTest;}
    if(radarTest){settings.esp=false;menu=false;}
    configPath=std::filesystem::path(exe).parent_path()/(exeStem.wstring()+L".ini");
    if(!test){SettingsFile(false);Log("Settings loaded. Connecting DMA and game before creating the overlay...");}
    if(!test){
        const auto root=std::filesystem::path(exe).parent_path()/L"mapdata";
        mapData=std::make_unique<Wardogs::MapData>(root);
        if(!gameInstallDir.empty())mapData->SetInstallDir(gameInstallDir);
        Log("Map data folder: %s (game files check: %s)",root.string().c_str(),gameInstallDir.empty()?"off, GameInstallDir not set":"on");
    }
    std::thread worker;
    if(!test){
        worker=std::thread([]{try{Worker();}catch(const std::exception& e){Log("ERROR: reader stopped: %s",e.what());running=false;}});
        while(running&&!processReady){
            if(GetAsyncKeyState(VK_END)&0x8000)running=false;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        if(!running){worker.join();return 1;}
    }
    struct JoinWorker {std::thread& thread;~JoinWorker(){running=false;readChannel.Stop();if(thread.joinable())thread.join();}} joinWorker{worker};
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
    HWND window=CreateWindowExW(OverlayStyle|WS_EX_TRANSPARENT,wc.lpszClassName,L"Wardogs Lite (raw reads)",WS_POPUP,0,0,width,height,nullptr,nullptr,wc.hInstance,nullptr);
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
        // Grenade path: a synthetic map, and each lane's throw ends as expected.
        arcTestTiles=Wardogs::ThrowArc::Scene::Build();
        {const auto why=Wardogs::ThrowArc::Scene::SceneChecks(*arcTestTiles);
         Log("%s: grenade path ends on the synthetic map (ground, wall, window, roof, structure, fuse, no data)%s%s",why.empty()?"PASS":"FAIL",why.empty()?"":": ",why.c_str());
         captureOk=captureOk&&why.empty();}
        // Synthetic reader: answers each render trigger with TestFrame through
        // the read channel, like the motion worker does with game reads.
        worker=std::thread([testStart]{
            Wardogs::RawHistory history;
            while(running){
                const auto trigger=readChannel.WaitTrigger(.1);if(!trigger)continue;
                const double now=Seconds();history.Push(TestFrame(now-testStart),now);
                readChannel.Publish({std::make_shared<const Wardogs::RawHistory>(history),*trigger,now,0});
            }
        });
    }
    Wardogs::Frame frame; // reused across rendered frames so ComposeInto keeps vector capacity
    FrameProfiler profiler;
    // Each frame waits for its own read until the display period minus the
    // time draw, render and present need (DrawMarginMs); a later read is drawn
    // on the next frame and this one draws the previous read.
    // The period is the overlay's own measured frame cadence, capped at the
    // DWM rate (which is global and can be slower than this monitor).
    double dwmPeriod=1/60.;
    {DWM_TIMING_INFO timing{};timing.cbSize=sizeof(timing);
     if(SUCCEEDED(DwmGetCompositionTimingInfo(nullptr,&timing))&&timing.rateRefresh.uiNumerator&&timing.rateRefresh.uiDenominator)
         dwmPeriod=double(timing.rateRefresh.uiDenominator)/timing.rateRefresh.uiNumerator;}
    Wardogs::FrameCadence cadence;Clock::time_point lastFrameStart{};
    auto readBudget=[&]{
        return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(std::max(.001,cadence.Period(dwmPeriod)-DrawMarginMs/1000.)));};
    if(!test)Log("Raw reads: DWM %.1f Hz; each frame waits for its read until the measured frame period minus %.1f ms",1/dwmPeriod,DrawMarginMs);
    std::uint64_t frameId=0;double lastReadMs=0,lastAgeMs=0,windowStart=Seconds();
    int windowFrames=0,windowMisses=0,windowFallbacks=0,windowHidden=0,windowFilled=0,windowCapped=0;double windowCorrection=0;Wardogs::MotionSmoother smoother;Wardogs::ScreenJumps screenJumps;Wardogs::WorldJumps worldJumps;Wardogs::StepFill stepFill;int windowFillFrames=0,windowFillHolds=0,windowFillStops=0;double windowFillShift=0;Wardogs::StepFill::Angle windowFillAngles[Wardogs::StepFill::Angles]{};std::uint64_t screenFrame=0,worldFrame=0;Wardogs::Spread ageSpread,presentSpread,gameStepSpread;
    // On-screen age: a presented frame reaches the screen at the next refresh
    // at the earliest. Vblank phase and period come from DWM, re-sampled each
    // second and extrapolated with QPC in between.
    Wardogs::GameFrameSteps gameSteps;
    LARGE_INTEGER qpcFrequency{};QueryPerformanceFrequency(&qpcFrequency);
    long long vblankQpc=0,refreshQpc=0;double lastTimingAt=-10;
    while(running){
        auto start=Clock::now();
        if(frameLatencyWait){WaitForSingleObjectEx(frameLatencyWait,100,TRUE);profiler.Add(FrameProfiler::WaitStage,start);}
        // The read for this frame starts now and runs while input and the
        // ImGui frame are prepared.
        const auto frameStart=Clock::now();
        if(lastFrameStart.time_since_epoch().count())cadence.Observe(std::chrono::duration<double>(frameStart-lastFrameStart).count());
        lastFrameStart=frameStart;
        // No game connected (reconnecting): nobody answers a trigger, so this
        // frame neither waits nor counts toward the read statistics.
        const bool reading=test||processReady.load();
        if(reading)readChannel.Trigger(++frameId);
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
        std::string message;{std::lock_guard lock(stateMutex);message=status;}
        auto renderSettings=GetSettings();
        if(test){std::lock_guard lock(stateMutex);throwState={true,Wardogs::ThrowArc::ThrowMode::None,false,-1.f,Seconds()};} // a frag in hand
        if(test){renderSettings.radar=true;renderSettings.vehicles=renderSettings.vehicleLabels=renderSettings.vehicleRadar=renderSettings.vehiclesEmpty=renderSettings.vehiclesHideFriendly=true;renderSettings.weapon=true;} // the test frame's vehicles
        Wardogs::Published published;
        {
            // The self-test takes this same path, fed by a synthetic reader.
            if(reading){
                const auto readStart=Clock::now();
                if(!readChannel.WaitFor(frameId,frameStart+readBudget()))++windowMisses;
                ++windowFrames;
                profiler.Add(FrameProfiler::ReadStage,readStart);
            }
            published=readChannel.Latest();
            Wardogs::ComposeStats compose;
            published.history->ComposeInto(frame,Seconds(),&compose);
            if(reading&&!test)worldJumps.Observe(++worldFrame,frame,Seconds()); // before smoothing: the game's own movement
            Wardogs::StepFill::Stats fill;
            if(renderSettings.stepFill)stepFill.Apply(frame,Seconds(),&fill);else stepFill.Clear();
            Wardogs::MotionSmoother::Stats smooth;
            if(renderSettings.smoothing)smoother.Apply(frame,Seconds(),&smooth);else smoother.Clear();
            if(reading){windowFallbacks+=compose.fallbacks;windowHidden+=compose.hidden;windowFilled+=smooth.smoothed;windowCapped+=smooth.capped;windowCorrection+=smooth.correction;windowFillFrames+=fill.filled;windowFillHolds+=fill.holds;windowFillStops+=fill.stops;windowFillShift+=fill.shift;for(int a=0;a<Wardogs::StepFill::Angles;++a){windowFillAngles[a].frames+=fill.angles[a].frames;windowFillAngles[a].filled+=fill.angles[a].filled;windowFillAngles[a].shift+=fill.angles[a].shift;}}
            if(test){
                message="Self-test: 100 synthetic players";
                if(frames==59){
                    const bool drawn=frame.players.size()==100;captureOk=captureOk&&drawn;
                    Log("%s: self-test frames drawn through the read channel (%zu players, deadline misses %d of %d)",drawn?"PASS":"FAIL",frame.players.size(),windowMisses,windowFrames);
                }
            }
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
        // Radar and squad panel draw the same read as the ESP.
        stageStart=Clock::now();
        DrawRadar(&frame,renderSettings,io.DisplaySize.x,io.DisplaySize.y);
        if(!test&&radarDumpRequested.exchange(false))LogNearbyRadar(&frame,*published.history,renderSettings);
        DrawSquadPanel(&frame,renderSettings,io.DisplaySize.x,io.DisplaySize.y);
        profiler.Add(FrameProfiler::RadarStage,stageStart);
        stageStart=Clock::now();
        const bool menuChanged=Menu(message,lastReadMs,lastAgeMs);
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
        // Seated players keep their weapon label (live 2026-12-13): the test
        // frame's gunner and passenger draw theirs.
        if(test&&frames==59){const bool seated=seatedWeaponLabels>0;Log("%s: seated weapon labels drawn (%d)",seated?"PASS":"FAIL",seatedWeaponLabels);captureOk=captureOk&&seated;}
        if(test&&frames==59){const bool arc=arcsDrawn>0&&arcMarkers>0;Log("%s: grenade path drawn with its end marker (%d frames, %d markers)",arc?"PASS":"FAIL",arcsDrawn,arcMarkers);captureOk=captureOk&&arc;}
        if(test&&frames==59){const bool farDrawn=radarFarBlips>0;Log("%s: radar far vehicle blips drawn (%d)",farDrawn?"PASS":"FAIL",radarFarBlips);captureOk=captureOk&&farDrawn;}
        if(test&&frames==59)captureOk=CapturePng(std::filesystem::temp_directory_path()/L"WardogsLite-self-test.png",blackBackground)&&captureOk;
        stageStart=Clock::now();
        if(GraphicsError(swap->Present(1,0),"Present")){captureOk=false;running=false;}
        profiler.Add(FrameProfiler::PresentStage,stageStart);
        profiler.Report(Seconds());
        if(!test){
            // Data age, every presented frame (a frame redrawing an older read
            // counts): from the end of the drawn read to after Present, and to
            // the next refresh, when the frame can first be on screen. DWM may
            // show it one refresh later still, so the latter is a lower bound.
            if(Seconds()-lastTimingAt>=1){
                DWM_TIMING_INFO timing{};timing.cbSize=sizeof(timing);
                if(SUCCEEDED(DwmGetCompositionTimingInfo(nullptr,&timing))){vblankQpc=static_cast<long long>(timing.qpcVBlank);refreshQpc=static_cast<long long>(timing.qpcRefreshPeriod);}
                lastTimingAt=Seconds();
            }
            double drawnRead=0;
            if(published.history&&published.history->Newest(drawnRead)){
                LARGE_INTEGER now{};QueryPerformanceCounter(&now);
                const double untilRefresh=qpcFrequency.QuadPart?double(Wardogs::UntilNextRefresh(now.QuadPart,vblankQpc,refreshQpc))/double(qpcFrequency.QuadPart):0.;
                const double atPresent=(Seconds()-drawnRead)*1000.;
                presentSpread.Add(atPresent);lastAgeMs=atPresent+untilRefresh*1000.;ageSpread.Add(lastAgeMs);
            }
            // Game frames between displayed frames, from the drawn read's game clock.
            if(reading){
                const double step=gameSteps.Observe(frame.valid?frame.gameTime:0.);if(step>=0)gameStepSpread.Add(step*1000.);
                if(!test)screenJumps.Observe(++screenFrame,frame,io.DisplaySize.x,io.DisplaySize.y,gameSteps.last);
            }
            lastReadMs=published.readMs;
            if(Seconds()-windowStart>=15){
                if(windowFrames){
                    Log("Frames: age on screen (next refresh, at least) %s | read to present %s | deadline misses %d of %d | coalesced triggers %d | unposed fallbacks %d | skeletons hidden %d | step fill %s: player frames filled %d, late updates waited for %d, stops eased %d, avg %.1f cm off the read | smoothing %s: players moved %d, avg %.1f cm, at the cap %d | frame period %.2f ms",
                        ageSpread.Count()?ageSpread.Text("ms").c_str():"n/a",presentSpread.Count()?presentSpread.Text("ms").c_str():"n/a",windowMisses,windowFrames,readChannel.TakeCoalesced(),windowFallbacks,windowHidden,renderSettings.stepFill?"on":"off",windowFillFrames,windowFillHolds,windowFillStops,windowFillFrames?windowFillShift/windowFillFrames:0.,renderSettings.smoothing?"on":"off",windowFilled,windowFilled?windowCorrection/windowFilled:0.,windowCapped,cadence.Period(dwmPeriod)*1000.);
                    const double gameFrame=gameSteps.FramePeriod();
                    Log("Game frames per displayed frame: same again %d, next %d, skipped ahead %d, clock unread %d | game frame ~%.1f ms (~%.0f fps) | game time per displayed frame %s",
                        gameSteps.repeats,gameSteps.steps,gameSteps.skips,gameSteps.unknown,gameFrame*1000.,gameFrame>0?1/gameFrame:0.,gameStepSpread.Count()?gameStepSpread.Text("ms").c_str():"n/a");
                }
                if(windowFrames&&!test){
                    Log("Skeleton screen jumps, position point (px off a steady path per displayed frame, by angle from screen center): %s",screenJumps.Text().c_str());
                    Log("Skeleton screen jumps, pelvis bone (the drawn skeleton): %s",screenJumps.PelvisText().c_str());
                    Log("Skeleton drift from the position point (change of the pelvis's horizontal gap): %s",screenJumps.DriftText().c_str());
                    {
                        std::string angles;
                        for(int a=0;a<Wardogs::StepFill::Angles;++a){
                            const auto& w=windowFillAngles[a];char one[128];
                            std::snprintf(one,sizeof(one),"%s%d%s deg: filled %d of %d posed player frames, avg %.2f cm off the read",a?" | ":"",a*15,a==Wardogs::StepFill::Angles-1?"+":("-"+std::to_string((a+1)*15)).c_str(),w.filled,w.frames,w.frames?w.shift/w.frames:0.);
                            angles+=one;
                        }
                        Log("Step fill by angle from the view axis (%s): %s",renderSettings.stepFill?"on":"off",angles.c_str());
                    }
                    Log("World jumps before step fill and smoothing (posed moving players by angle from the view axis and distance: held = position unchanged from the frame before; jump = cm off a steady path per displayed frame; big jumps and the time between one player's big jumps):");
                    for(int row=0;row<Wardogs::WorldJumps::Angles;++row)Log("  %s",worldJumps.RowText(row).c_str());
                }
                screenJumps.Clear();worldJumps.Clear();
                ageSpread.Clear();presentSpread.Clear();gameStepSpread.Clear();gameSteps.ClearCounts();
                windowFrames=windowMisses=windowFallbacks=windowHidden=windowFilled=windowCapped=0;windowCorrection=0;windowFillFrames=windowFillHolds=windowFillStops=0;windowFillShift=0;for(auto& a:windowFillAngles)a={};windowStart=Seconds();
            }
        }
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
    running=false;readChannel.Stop();if(worker.joinable())worker.join();if(!test)SettingsFile(true);
    ImGui_ImplDX11_Shutdown();ImGui_ImplWin32_Shutdown();ImGui::DestroyContext();target.Reset();dcompVisual.Reset();dcompTarget.Reset();dcompDevice.Reset();if(frameLatencyWait){CloseHandle(frameLatencyWait);frameLatencyWait=nullptr;}swap.Reset();context.Reset();device.Reset();DestroyWindow(window);UnregisterClassW(wc.lpszClassName,wc.hInstance);timeEndPeriod(1);CoUninitialize();
    if(backdrop){DestroyWindow(backdrop);UnregisterClassW(L"LiteTestBackdrop",wc.hInstance);DeleteObject(backdropBrush);}
    if(test)std::puts(captureOk?"PASS: 100 synthetic players; UI/D3D capture; no DMA or settings files opened.":"UI capture failed");
    Log("Shutdown complete.");
    return captureOk?0:1;
}

