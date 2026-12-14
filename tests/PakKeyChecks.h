#pragma once
// Pak AES key-callback scanner checks (src/tools/PakKey.h) on synthetic buffers.
#include "../src/tools/PakKey.h"
#include <iostream>
#include <random>
#include <stdexcept>

namespace OptimizationTests::PakKeyTests {
using namespace Wardogs::PakKey;
inline void Expect(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}

// Append `mov dword ptr [base+disp], imm32` to a buffer. base in 0..15; emits a
// REX prefix for r8..r15, disp8 (mod=01) or disp32 (mod=10) encodings.
inline void EmitMov(std::vector<std::uint8_t>& b,int base,std::int32_t disp,std::uint32_t imm,bool disp32=false){
    if(base>=8)b.push_back(std::uint8_t(0x41)); // REX.B
    b.push_back(0xC7);
    const int rm=base&7;
    const int mod=disp32?2:1;
    b.push_back(std::uint8_t((mod<<6)|(0<<3)|rm));
    if(rm==4)b.push_back(0x24); // SIB for rsp/r12 base, no index
    if(disp32){for(int i=0;i<4;++i)b.push_back(std::uint8_t((disp>>(8*i))&0xFF));}
    else b.push_back(std::uint8_t(disp));
    for(int i=0;i<4;++i)b.push_back(std::uint8_t((imm>>(8*i))&0xFF));
}
inline Key MakeKey(std::uint8_t seed){Key k{};for(std::size_t i=0;i<k.size();++i)k[i]=std::uint8_t(seed+i*7);return k;}
inline std::uint32_t Word(const Key& k,int slot){std::uint32_t v;std::memcpy(&v,&k[slot*4],4);return v;}

inline void FindsAStraightRun(){
    const Key key=MakeKey(0x11);
    std::vector<std::uint8_t> buf={0x90,0x90,0xCC}; // noise
    for(int s=0;s<8;++s)EmitMov(buf,1,s*4,Word(key,s)); // mov [rcx+disp8]
    buf.insert(buf.end(),{0xC3,0x90});
    const auto c=FindKeyCallbackCandidates(buf);
    Expect(c.size()==1,"one straight run expected");
    Expect(c[0].key==key,"recovered key mismatch");
    Expect(c[0].offset==3,"run offset should point past the noise");
}
inline void HandlesReorderedDisplacements(){
    const Key key=MakeKey(0x80);
    std::vector<std::uint8_t> buf;
    const int order[8]={0,4,3,7,1,6,2,5};
    for(int s:order)EmitMov(buf,2,s*4,Word(key,s)); // mov [rdx+disp8], reordered
    const auto c=FindKeyCallbackCandidates(buf);
    Expect(!c.empty(),"reordered run should still be found");
    Expect(c[0].key==key,"reordered run must concatenate by displacement");
}
inline void HandlesNonZeroBaseDisplacement(){
    const Key key=MakeKey(0x33);
    std::vector<std::uint8_t> buf;
    for(int s=0;s<8;++s)EmitMov(buf,3,0x10+s*4,Word(key,s)); // [rbx+0x10..0x2C]
    const auto c=FindKeyCallbackCandidates(buf);
    Expect(!c.empty()&&c[0].key==key,"key written at a non-zero base offset must be recovered");
}
inline void HandlesExtendedRegisterAndDisp32(){
    const Key key=MakeKey(0x5A);
    std::vector<std::uint8_t> buf;
    for(int s=0;s<8;++s)EmitMov(buf,9,0x100+s*4,Word(key,s),true); // mov [r9+disp32], REX.B
    const auto c=FindKeyCallbackCandidates(buf);
    Expect(!c.empty()&&c[0].key==key,"r9 + disp32 run must be recovered");
}
inline void RejectsShortRun(){
    const Key key=MakeKey(0x01);
    std::vector<std::uint8_t> buf;
    for(int s=0;s<7;++s)EmitMov(buf,1,s*4,Word(key,s)); // only 7 of 8
    Expect(FindKeyCallbackCandidates(buf).empty(),"seven stores must not yield a 32-byte key");
}
inline void RejectsMixedBase(){
    const Key key=MakeKey(0x02);
    std::vector<std::uint8_t> buf;
    for(int s=0;s<4;++s)EmitMov(buf,1,s*4,Word(key,s));
    for(int s=4;s<8;++s)EmitMov(buf,2,s*4,Word(key,s)); // base switches mid-run
    Expect(FindKeyCallbackCandidates(buf).empty(),"a base-register switch must break the run");
}
inline void DeduplicatesRepeatedKey(){
    const Key key=MakeKey(0x44);
    std::vector<std::uint8_t> buf;
    for(int rep=0;rep<3;++rep){for(int s=0;s<8;++s)EmitMov(buf,1,s*4,Word(key,s));buf.push_back(0xC3);}
    const auto c=FindKeyCallbackCandidates(buf);
    Expect(c.size()==1,"identical keys must be de-duplicated");
}
inline void NeverReadsPastTruncatedTail(){
    // Random bytes plus a run that is cut off one byte before its last immand:
    // the decoder must bound every read and simply find nothing, not crash.
    std::mt19937 rng(12345);
    for(int trial=0;trial<200;++trial){
        std::vector<std::uint8_t> buf(64);
        for(auto& b:buf)b=std::uint8_t(rng());
        const std::size_t cut=rng()%buf.size();
        std::span<const std::uint8_t> s(buf.data(),cut);
        FindKeyCallbackCandidates(s); // must return without reading out of bounds
    }
    std::vector<std::uint8_t> partial;
    EmitMov(partial,1,0,0xdeadbeef);
    partial.pop_back(); // truncate the immediate of a lone mov
    Expect(FindKeyCallbackCandidates(partial).empty(),"a truncated instruction must not be decoded");
}
inline void RespectsCandidateCap(){
    std::vector<std::uint8_t> buf;
    for(int run=0;run<10;++run){const Key k=MakeKey(std::uint8_t(run+1));for(int s=0;s<8;++s)EmitMov(buf,1,s*4,Word(k,s));buf.push_back(0xC3);}
    const auto c=FindKeyCallbackCandidates(buf,4);
    Expect(c.size()==4,"candidate cap must bound the result count");
}

inline void PakKeyChecks(){
    FindsAStraightRun();
    HandlesReorderedDisplacements();
    HandlesNonZeroBaseDisplacement();
    HandlesExtendedRegisterAndDisp32();
    RejectsShortRun();
    RejectsMixedBase();
    DeduplicatesRepeatedKey();
    NeverReadsPastTruncatedTail();
    RespectsCandidateCap();
    std::cout<<"PASS: pak key callback scanner checks\n";
}
}  // namespace OptimizationTests::PakKeyTests
