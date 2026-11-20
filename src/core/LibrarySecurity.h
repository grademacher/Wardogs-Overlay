#pragma once
#include <Windows.h>
#include <bcrypt.h>
#include <array>
#include <filesystem>
#include <string>

namespace LibrarySecurity {
struct Dependency { const wchar_t* name; const char* sha256; };
// Reviewed baseline, not a claim that these binaries are vulnerability-free.
// Updates require reviewing the replacement and explicitly changing its pin.
// 2026-11-19: vmm.dll + leechcore.dll + vcruntime140.dll from the official
// ufrisk/MemProcFS v5.19.4 release zip (provenance: build/research/
// memprocfs-release.json); FTD3XX/FTD3XXWU are byte-identical to the old pins.
inline constexpr std::array<Dependency,5> Dependencies{{
    {L"vcruntime140.dll", "E4D5A1842D65E99581E52225E0AF6455E078E95B3EA3D3B49F673E4D5168B82D"},
    {L"FTD3XXWU.dll", "C507CB40F188740C4A7BA3AAE4F848A305192B9B7C9E8E9264B1D66335824BFA"},
    {L"FTD3XX.dll", "3C0FC158FD4AA604C526D58ED8274AE830D53E69E01210CC5B5FA54EC5A9B7C0"},
    {L"leechcore.dll", "D1EE02255107258D279E713122D5D12E0407523695BDAB221A6FC257DEEE5CB1"},
    {L"vmm.dll", "8910DE185BE21844D827A08494EBB529BA9D1C49A1D1F4E3E9089E28D3DF6441"}
}};

inline bool Hash(HANDLE file,std::string& result) {
    BCRYPT_ALG_HANDLE algorithm{};
    BCRYPT_HASH_HANDLE hash{};
    struct Cleanup {
        BCRYPT_ALG_HANDLE& algorithm; BCRYPT_HASH_HANDLE& hash;
        ~Cleanup(){if(hash)BCryptDestroyHash(hash);if(algorithm)BCryptCloseAlgorithmProvider(algorithm,0);}
    } cleanup{algorithm,hash};
    if(BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0 ||
       BCryptCreateHash(algorithm,&hash,nullptr,0,nullptr,0,0)<0)return false;
    std::array<UCHAR,65536> buffer{};
    DWORD count{};
    for(;;){
        if(!ReadFile(file,buffer.data(),DWORD(buffer.size()),&count,nullptr))return false;
        if(!count)break;
        if(BCryptHashData(hash,buffer.data(),count,0)<0)return false;
    }
    std::array<UCHAR,32> digest{};
    if(BCryptFinishHash(hash,digest.data(),ULONG(digest.size()),0)<0)return false;
    constexpr char hex[]="0123456789ABCDEF";
    result.clear();result.reserve(64);
    for(auto byte:digest){result.push_back(hex[byte>>4]);result.push_back(hex[byte&15]);}
    return true;
}

// Keep files open without write/delete sharing throughout application execution.
// Never load a bundled library until every dependency has passed verification.
class Bundle {
    std::array<HANDLE,Dependencies.size()> files{};
    std::array<std::wstring,Dependencies.size()> paths{};
    bool verified=false;
public:
    Bundle()=default;
    Bundle(const Bundle&)=delete;
    Bundle& operator=(const Bundle&)=delete;
    ~Bundle(){for(auto file:files)if(file&&file!=INVALID_HANDLE_VALUE)CloseHandle(file);}
    bool Verify(std::wstring& error){
        if(verified)return true;
        std::array<wchar_t,32768> exe{};
        const auto length=GetModuleFileNameW(nullptr,exe.data(),DWORD(exe.size()));
        if(!length||length>=exe.size()){error=L"Cannot resolve the executable path.";return false;}
        const auto directory=std::filesystem::path(exe.data()).parent_path();
        for(size_t i=0;i<Dependencies.size();++i){
            const auto& dependency=Dependencies[i];
            auto fail=[&](const wchar_t* reason){error=std::wstring(dependency.name)+L": "+reason;return false;};
            // Reject unexpected preloads rather than relying on loader name reuse.
            if(GetModuleHandleW(dependency.name))return fail(L"already loaded before verification; refusing to continue.");
            files[i]=CreateFileW((directory/dependency.name).c_str(),GENERIC_READ,FILE_SHARE_READ,
                                 nullptr,OPEN_EXISTING,FILE_FLAG_SEQUENTIAL_SCAN|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
            if(files[i]==INVALID_HANDLE_VALUE)return fail(L"missing, inaccessible, or open for modification.");
            BY_HANDLE_FILE_INFORMATION info{};LARGE_INTEGER size{};
            if(!GetFileInformationByHandle(files[i],&info)||
               (info.dwFileAttributes&(FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_DIRECTORY))||
               !GetFileSizeEx(files[i],&size)||size.QuadPart<=0||size.QuadPart>64*1024*1024)
                return fail(L"not an acceptable regular DLL file.");
            std::string digest;
            if(!Hash(files[i],digest))return fail(L"SHA-256 verification could not complete.");
            if(digest!=dependency.sha256)return fail(L"SHA-256 mismatch; restore the reviewed dependency. Nothing has been loaded.");
            std::array<wchar_t,32768> resolved{};
            const auto count=GetFinalPathNameByHandleW(files[i],resolved.data(),DWORD(resolved.size()),FILE_NAME_NORMALIZED);
            if(!count||count>=resolved.size())return fail(L"cannot resolve the verified file path.");
            paths[i]=resolved.data();
        }
        verified=true;return true;
    }
    bool Load(std::wstring& error){
        if(!verified){error=L"Dependencies have not been verified.";return false;}
        // Ordered preloads resolve bundled dependencies from the loaded-module
        // list. All other dependencies must come from System32, never bin/CWD/PATH.
        // Modules stay loaded until process exit; unloading VMM after a partial
        // initialization is intentionally left to Windows process teardown.
        for(size_t i=0;i<Dependencies.size();++i){
            if(GetModuleHandleW(Dependencies[i].name)){
                error=std::wstring(Dependencies[i].name)+L": unexpected preload during initialization.";return false;
            }
            if(!LoadLibraryExW(paths[i].c_str(),nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32)){
                error=std::wstring(Dependencies[i].name)+L": verified DLL could not load (Windows error "+std::to_wstring(GetLastError())+L").";
                return false;
            }
        }
        return true;
    }
};
}
