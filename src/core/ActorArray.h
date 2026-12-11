#pragma once
// Locates UWorld->PersistentLevel->Actors inside a captured world. Shared by
// the overlay's projectile index thread and the diagnostic actor/projectile modes.
#include <array>
#include <cstdint>
#include <cstring>
#include <vector>
#include <algorithm>
#include "core/Reader.h"
// Locates UWorld->PersistentLevel->Actors by validating TArray candidates
// against the known roster pawns: the array that contains our pawns is the
// level actor list. Returns the World-relative offsets of the level pointer
// and the array field (0 when not found).
struct ActorArrayPath {std::size_t levelOffset{},arrayOffset{};int count{};int pawnHits{};};
inline ActorArrayPath FindActorArray(Wardogs::Reader& reader,std::uint64_t world,const std::vector<std::uint64_t>& pawns){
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
