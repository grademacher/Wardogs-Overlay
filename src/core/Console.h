#pragma once
// Shared console/DMA runtime support for both executables (Wardogs Lite
// overlay and Wardogs Tools diagnostics): timestamped logging with a session
// tee, console setup, runtime-library verification, and DMA device init.
// Everything is inline so each single-TU executable gets exactly one copy.
#include <Windows.h>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include "core/Dma.h" // vmmdll.h with the winternl.h ordering it requires
#include "core/LibrarySecurity.h"

using Clock=std::chrono::steady_clock;
inline double Seconds(){return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();}
inline std::atomic<bool> running{true};
inline std::mutex consoleMutex;
// Tee target for Log. Set before the first Log call; each executable picks
// its own session log name (the overlay keeps WardogsLite-console.log).
inline std::string logFileName="WardogsLite-console.log";
inline void Log(const char* format,...){
    std::lock_guard lock(consoleMutex);SYSTEMTIME t;GetLocalTime(&t);
    // Tee everything to a session log so live-test console output survives
    // without shell redirection (truncated fresh each launch).
    static FILE* tee=[]{FILE* f=nullptr;return fopen_s(&f,logFileName.c_str(),"w")==0?f:nullptr;}();
    std::printf("[%02u:%02u:%02u] ",t.wHour,t.wMinute,t.wSecond);
    va_list args;va_start(args,format);std::vprintf(format,args);va_end(args);std::puts("");std::fflush(stdout);
    if(tee){
        std::fprintf(tee,"[%02u:%02u:%02u] ",t.wHour,t.wMinute,t.wSecond);
        va_list args2;va_start(args2,format);std::vfprintf(tee,format,args2);va_end(args2);
        std::fputc('\n',tee);std::fflush(tee);
    }
}
inline bool Runtime(bool verifyOnly=false){
    static LibrarySecurity::Bundle bundle;
    std::wstring error;
    if(!bundle.Verify(error)||(!verifyOnly&&!bundle.Load(error))){
        Log("SECURITY ERROR: %ls",error.c_str());return false;
    }
    Log(verifyOnly?"PASS: runtime hashes verified; no bundled DLLs loaded.":"PASS: verified runtime loaded with restricted dependency search.");
    return true;
}
inline BOOL WINAPI ConsoleControl(DWORD event){
    if(event==CTRL_C_EVENT||event==CTRL_BREAK_EVENT){running=false;return TRUE;}return FALSE;
}
inline void PrepareConsole(const wchar_t* title){
    SetConsoleTitleW(title);
    if(auto console=GetConsoleWindow()){
        auto style=GetWindowLongPtrW(console,GWL_EXSTYLE);
        SetWindowLongPtrW(console,GWL_EXSTYLE,(style&~WS_EX_TOOLWINDOW)|WS_EX_APPWINDOW);
    }
    DWORD mode{};auto input=GetStdHandle(STD_INPUT_HANDLE);
    if(GetConsoleMode(input,&mode))SetConsoleMode(input,(mode|ENABLE_EXTENDED_FLAGS)&~ENABLE_QUICK_EDIT_MODE);
    SetConsoleCtrlHandler(ConsoleControl,TRUE);
}
inline VMM_HANDLE OpenDma(){
    using Enumerate=ULONG(WINAPI*)(PULONG);
    auto enumerate=reinterpret_cast<Enumerate>(GetProcAddress(GetModuleHandleW(L"FTD3XX.dll"),"FT_CreateDeviceInfoList"));
    if(enumerate){ULONG count{};const auto code=enumerate(&count);Log("FTDI enumeration: status %lu, devices %lu",code,count);}
    // MemProcFS parses every non-empty argument, including argv[0]. Match the original source.
    // -norefresh (2026-11-19): VMM's background refresh (memory compression,
    // registry, process caches) seized the device for ~200 ms every ~11 s,
    // blocking whichever thread was mid-read — 602 holds in one match. We own
    // cache hygiene now: explicit TLB/process refreshes at moments we choose.
    const char* args[]={"","-device","fpga://algo=0","-printf","-v","-norefresh"};
    Log("Initializing DMA (same device arguments as the original tool)...");
    auto handle=VMMDLL_Initialize(6,args);
    // The DLL uses a different CRT from this /MT executable; flush its diagnostics too.
    for(auto name:{L"ucrtbase.dll",L"msvcrt.dll"}){
        using Flush=int(__cdecl*)(void*);
        if(auto module=GetModuleHandleW(name))if(auto flush=reinterpret_cast<Flush>(GetProcAddress(module,"fflush")))flush(nullptr);
    }
    if(!handle)Log("DMA initialization FAILED. See the MemProcFS / FPGA diagnostic output.");
    else {
        Log("DMA initialization succeeded.");
        // Stall mitigation (2026-11-18): with retry-on-error enabled, reads of
        // stale/unmapped pages (discovery's speculative pointer chains) blocked
        // the bus for 70 ms-3.6 s while the firmware retried failed TLPs —
        // measured via slowExecuteReport. Soft misses are handled gracefully
        // everywhere, so fail fast instead of stalling every other thread.
        std::uint64_t lc{};
        if(VMMDLL_ConfigGet(handle,VMMDLL_OPT_CORE_LEECHCORE_HANDLE,&lc)&&lc){
            using LcGetOpt=BOOL(WINAPI*)(HANDLE,ULONG64,PULONG64);
            using LcSetOpt=BOOL(WINAPI*)(HANDLE,ULONG64,ULONG64);
            constexpr ULONG64 retryOption=0x0300000900000000ULL; // LC_OPT_FPGA_RETRY_ON_ERROR, vendor/dma/leechcore.h
            if(auto dll=GetModuleHandleW(L"leechcore.dll")){
                auto getOpt=reinterpret_cast<LcGetOpt>(GetProcAddress(dll,"LcGetOption"));
                auto setOpt=reinterpret_cast<LcSetOpt>(GetProcAddress(dll,"LcSetOption"));
                std::uint64_t before=0;
                if(getOpt&&setOpt&&getOpt(reinterpret_cast<HANDLE>(lc),retryOption,&before)){
                    if(setOpt(reinterpret_cast<HANDLE>(lc),retryOption,0))
                        Log("FPGA retry-on-error disabled (was %llu): failing reads now miss fast instead of stalling the bus.",before);
                    else Log("WARN: LcSetOption(RETRY_ON_ERROR, 0) failed; stalls may persist.");
                } else Log("WARN: leechcore option API unavailable; retry-on-error unchanged.");
            } else Log("WARN: leechcore.dll not loaded; retry-on-error unchanged.");
        } else Log("WARN: no leechcore handle from VMMDLL; retry-on-error unchanged.");
        std::uint64_t refreshEnabled=1;
        if(VMMDLL_ConfigGet(handle,VMMDLL_OPT_CONFIG_IS_REFRESH_ENABLED,&refreshEnabled))
            Log("VMM background refresh: %s (expected disabled).",refreshEnabled?"ENABLED":"disabled");
    }
    return handle;
}
inline void Pause(std::chrono::milliseconds time){
    auto end=Clock::now()+time;
    while(running&&Clock::now()<end)std::this_thread::sleep_for(std::chrono::milliseconds(10));
}
