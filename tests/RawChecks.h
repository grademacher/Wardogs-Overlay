#pragma once
// Raw-reads overlay: what gets drawn (RawHistory).
#include "../src/overlay/RawMotion.h"
#include <iostream>
#include <stdexcept>

namespace OptimizationTests::RawTests {
using namespace Wardogs;
inline void Expect(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}
inline bool Same(Vector a,Vector b){return a.x==b.x&&a.y==b.y&&a.z==b.z;}
inline Player Posed(std::uint64_t pawn,Vector position,bool bones=true){
    Player p;p.pawn=pawn;p.state=pawn+200;p.mesh=pawn+400;p.position=position;
    if(bones){p.hasBones=true;p.boneValid.fill(true);for(size_t b=0;b<22;++b)p.bones[b]=position+Vector{0,0,90.-b*4};}
    return p;
}
inline Frame Read(std::vector<Player> players,std::vector<Player> unread={}){
    Frame f;f.valid=true;f.world=1;f.local.pawn=1;f.camera.fov=90;f.players=std::move(players);f.unreadPlayers=std::move(unread);return f;
}
inline const Player* Find(const Frame& f,std::uint64_t pawn){for(const auto& p:f.players)if(p.pawn==pawn)return &p;return nullptr;}

inline void RawHistoryChecks(){
    {   // ComposeIsNewestVerbatim
        RawHistory h;Frame out;
        h.Push(Read({Posed(100,{100,0,0})}),10);h.Push(Read({Posed(100,{120,0,0})}),10.01);
        Expect(h.ComposeInto(out,10.012),"ComposeIsNewestVerbatim: compose failed");
        const auto* p=Find(out,100);
        Expect(p&&Same(p->position,{120,0,0})&&Same(p->bones[0],{120,0,90}),"ComposeIsNewestVerbatim: not the newest read");
    }
    {   // UnreadRestored
        RawHistory h;Frame out;
        h.Push(Read({Posed(100,{100,0,0}),Posed(101,{500,0,0})}),10);
        h.Push(Read({Posed(100,{110,0,0})},{Posed(101,{999,0,0})}),10.02);
        Expect(h.ComposeInto(out,10.021),"UnreadRestored: compose failed");
        const auto* p=Find(out,101);
        Expect(p&&Same(p->position,{500,0,0}),"UnreadRestored: unread player not restored from its last reading");
    }
    {   // UnposedFallbackShifts
        RawHistory h;Frame out;ComposeStats stats;
        h.Push(Read({Posed(100,{100,0,0})}),10);
        h.Push(Read({Posed(100,{110,0,0},false)}),10.01);
        Expect(h.ComposeInto(out,10.011,&stats),"UnposedFallbackShifts: compose failed");
        const auto* p=Find(out,100);
        Expect(p&&p->hasBones&&p->boneValid[0]&&Same(p->bones[0],{110,0,90}),"UnposedFallbackShifts: previous pose not shifted onto the new position");
        Expect(Same(p->position,{110,0,0}),"UnposedFallbackShifts: position must stay the read one");
        Expect(stats.fallbacks==1&&stats.hidden==0,"UnposedFallbackShifts: fallback not counted");
    }
    {   // UnposedFallbackOneReadOnly
        RawHistory h;Frame out;ComposeStats stats;
        h.Push(Read({Posed(100,{100,0,0})}),10);
        h.Push(Read({Posed(100,{110,0,0},false)}),10.01);
        h.Push(Read({Posed(100,{120,0,0},false)}),10.02);
        Expect(h.ComposeInto(out,10.021,&stats),"UnposedFallbackOneReadOnly: compose failed");
        Expect(Find(out,100)&&!Find(out,100)->hasBones,"UnposedFallbackOneReadOnly: fallback chained across two unposed reads");
        Expect(stats.fallbacks==0&&stats.hidden==1,"UnposedFallbackOneReadOnly: hidden skeleton not counted");
        RawHistory old;Frame o2;
        old.Push(Read({Posed(100,{100,0,0})}),10);
        old.Push(Read({Posed(100,{110,0,0},false)}),10.06);
        Expect(old.ComposeInto(o2,10.061)&&!Find(o2,100)->hasBones,"UnposedFallbackOneReadOnly: pose older than 50 ms used");
    }
    {   // ExpiryAndReset
        RawHistory h;Frame out;
        h.Push(Read({Posed(100,{100,0,0})}),10);
        Expect(h.ComposeInto(out,10.19),"ExpiryAndReset: fresh read expired");
        Expect(!h.ComposeInto(out,10.21)&&!out.valid,"ExpiryAndReset: stale read drawn");
        Frame failed;h.Push(failed,10.15);
        Expect(h.ComposeInto(out,10.19)&&!h.ComposeInto(out,10.21),"ExpiryAndReset: failed read renewed the age");
        failed.resetVisual=true;h.Push(failed,10.16);
        Expect(!h.ComposeInto(out,10.17),"ExpiryAndReset: reset kept history");
        h.Push(Read({Posed(100,{100,0,0})}),11);
        auto other=Read({Posed(101,{500,0,0})});other.world=2;h.Push(other,11.01);
        h.Push(Read({Posed(100,{110,0,0},false)},{}),11.02); // world 1 again: history restarts, no fallback from world 2
        double t{};Expect(h.Newest(t)&&t==11.02&&h.Identity().first==1,"ExpiryAndReset: newest/identity wrong");
        ComposeStats stats;Expect(h.ComposeInto(out,11.021,&stats)&&stats.fallbacks==0,"ExpiryAndReset: world change kept old samples");
    }
    {   // ClassifyCapture
        Expect(ClassifyCapture(5,5)==FrameTiming::Clean&&ClassifyCapture(5,5.01)==FrameTiming::Spanned&&ClassifyCapture(0,5)==FrameTiming::Unknown,"ClassifyCapture differs");
    }
    std::cout<<"PASS: raw history draws the newest read, restores unread players, falls back one read for unposed skeletons, expires and resets\n";
}
}
