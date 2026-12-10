#pragma once
#include "core/Reader.h"
#include <functional>
#include <unordered_set>

namespace MapDiagnostic {
inline constexpr std::uint64_t ObjectsRva=0xD24F560; // live-verified 2026-12-10 via --find-anchors after a game update (was 0xD220560; +0x2F000 slide); 457118 objects, 327/327 sampled names
struct Candidate {std::uint64_t address{},type{};std::uint32_t name{};std::string className;bool model{};};
inline bool TargetClass(const std::string& name) {
    return name=="WDUITacticalMapViewModel"||name=="WDUITacticalMapWidget"||name=="WDUIMapWidget";
}
inline bool ValidHeader(std::uint64_t chunks,int count,int chunkCount) {
    return Wardogs::Pointer(chunks)&&count>0&&count<=2000000&&chunkCount>0&&chunkCount<=64&&
        (std::uint64_t(count)+65535)/65536<=std::uint64_t(chunkCount);
}
class Probe {
    Wardogs::Reader& reader;
    std::unordered_map<std::uint64_t,std::pair<std::string,bool>> classes;
    std::pair<std::string,bool> Class(std::uint64_t address) {
        if(auto it=classes.find(address);it!=classes.end())return it->second;
        std::unordered_set<std::uint64_t> seen;
        auto current=address;
        for(int depth=0;depth<16&&Wardogs::Pointer(current)&&seen.insert(current).second;++depth){
            std::uint32_t id{};if(!reader.Read(current+0x18,id))return {};
            auto name=reader.Name(id);if(name.empty())return {};
            if(TargetClass(name))return classes[address]={name,name=="WDUITacticalMapViewModel"};
            if(!reader.Read(current+0x40,current))return {};
        }
        // Cache only completed negative walks; failed reads can retry next scan.
        if(!current)return classes[address]={};
        return {};
    }
public:
    explicit Probe(Wardogs::Reader& r):reader(r){}
    void Reset(){classes.clear();}
    bool Inspect(std::uint64_t object,Candidate& out) {
        if(!Wardogs::Pointer(object))return false;
        std::uint32_t flags{},id{};std::uint64_t type{};
        if(!reader.Read(object+8,flags)||!reader.Read(object+0x10,type)||!reader.Read(object+0x18,id))return false;
        if(flags&(0x10|0x20))return false; // Defaults/archetypes are not live UI instances.
        const auto info=Class(type);if(info.first.empty())return false;
        out={object,type,id,info.first,info.second};return true;
    }
    bool Same(const Candidate& c) {
        std::uint64_t type{};std::uint32_t id{},flags{};
        return reader.Read(c.address+0x10,type)&&type==c.type&&reader.Read(c.address+0x18,id)&&id==c.name&&
            reader.Read(c.address+8,flags)&&!(flags&(0x10|0x20));
    }
};
}
