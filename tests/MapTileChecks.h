#pragma once
// Map tiles: file format round trip, golden file, terrain and span lookup.
#include "../src/core/MapTiles.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace OptimizationTests::MapTileTests {
using namespace Wardogs;using namespace Wardogs::MapTiles;
inline void Expect(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}

inline void AddColumn(Tile& t,int cx,int cy,std::initializer_list<Span> s){
    t.fineIndex[std::size_t(cy)*FineN+cx]=(std::uint32_t(s.size())<<24)|std::uint32_t(t.spans.size()+1);
    for(auto v:s)t.spans.push_back(v);}
inline Tile MakeTile(int tx=3,int ty=-2){
    Tile t;t.tx=tx;t.ty=ty;t.baseZ=-1234.5f;
    for(int j=0;j<TerrainN;j++)for(int i=0;i<TerrainN;i++)t.terrain[std::size_t(j)*TerrainN+i]=std::uint16_t(100+i*3+j*7);
    t.fineIndex.assign(std::size_t(FineN)*FineN,0);
    AddColumn(t,0,0,{{10,40}});
    AddColumn(t,17,200,{{0,75},{125,150}});
    AddColumn(t,255,255,{{5,6},{20,30},{900,65535}});
    return t;
}
inline std::vector<std::uint8_t> Bytes(const Tile& t){std::vector<std::uint8_t> b;Expect(WriteTile(t,b),"WriteTile failed");return b;}

inline void TileRoundTrip(){
    const Tile t=MakeTile();auto b=Bytes(t);Tile r;
    Expect(ReadTile(b,r),"round trip read failed");Expect(r==t,"round trip changed the tile");
    auto cut=b;cut.pop_back();Tile x;Expect(!ReadTile(cut,x),"truncated buffer read");
    Expect(!ReadTile(std::span<const std::uint8_t>(b.data(),10),x),"short buffer read");
    auto bad=b;bad[0]='X';Expect(!ReadTile(bad,x),"wrong magic read");
    bad=b;bad[4]=2;Expect(!ReadTile(bad,x),"wrong version read");
    bad=b;bad[6]=50;Expect(!ReadTile(bad,x),"wrong fineCm read");
    bad=b;bad.push_back(0);Expect(!ReadTile(bad,x),"trailing bytes read");
}
inline std::filesystem::path GoldenPath(){
    namespace fs=std::filesystem;
    const fs::path rel=fs::path("tests")/"fixtures"/"maptile-golden.wgt";
    std::vector<fs::path> c;
    c.push_back(fs::absolute(fs::path(__FILE__)).parent_path()/"fixtures"/"maptile-golden.wgt");
    for(fs::path p=fs::current_path();;p=p.parent_path()){c.push_back(p/rel);if(p==p.root_path()||!p.has_parent_path())break;}
    for(auto& p:c)if(fs::exists(p.parent_path()))return p;
    return c.front();
}
inline void GoldenFile(){
    const auto path=GoldenPath();const Tile t=MakeTile();
    if(!std::filesystem::exists(path)){
        const auto b=Bytes(t);std::ofstream f(path,std::ios::binary);f.write(reinterpret_cast<const char*>(b.data()),std::streamsize(b.size()));
        Expect(bool(f),"could not write golden file");
        std::cout<<"NOTE: wrote missing golden file "<<path.string()<<"\n";
    }
    std::ifstream f(path,std::ios::binary);std::vector<std::uint8_t> b((std::istreambuf_iterator<char>(f)),std::istreambuf_iterator<char>());
    Tile r;Expect(ReadTile(b,r),"golden file read failed");Expect(r==t,"golden file differs from the constructed tile");
    Expect(Bytes(t)==b,"writer output differs from the golden file");
}
inline void TerrainBilinear(){
    Tile t;t.baseZ=0;t.terrain[0]=0;t.terrain[1]=100;t.terrain[TerrainN]=0;t.terrain[TerrainN+1]=100; // 0/200/0/200 cm
    Expect(std::fabs(TerrainZ(t,50,50)-100)<1e-9,"cell center is not 100 cm");
    Expect(std::fabs(TerrainZ(t,0,0))<1e-9&&std::fabs(TerrainZ(t,100,0)-200)<1e-9,"corner heights wrong");
    Expect(std::fabs(TerrainZ(t,25,70)-50)<1e-9,"slope along x wrong");
}
inline void SolidSpans(){
    Tile t;t.baseZ=0;t.fineIndex.assign(std::size_t(FineN)*FineN,0);
    AddColumn(t,4,4,{{0,75},{125,150}}); // [0,150] and [250,300] cm
    const double x=4*FineCm+10,y=4*FineCm+10;
    Expect(Solid(t,{x,y,100}),"z=100 should be solid");
    Expect(!Solid(t,{x,y,200}),"z=200 should be open");
    Expect(Solid(t,{x,y,280}),"z=280 should be solid");
    Expect(!Solid(t,{x,y,400}),"z=400 should be open");
    Expect(!Solid(t,{x+FineCm,y,100}),"neighbor column should be open");
    t.terrain.fill(50); // 100 cm terrain
    Expect(Solid(t,{3000,3000,50}),"below terrain should be solid");
    Expect(!Solid(t,{3000,3000,150}),"above terrain should be open");
    Expect(Solid(t,{x,y,-10}),"below terrain in a spanned column should be solid");
}
inline void LookupAcrossTileSeam(){
    auto a=std::make_shared<Tile>();a->tx=0;a->ty=0;a->baseZ=0; // flat at 0
    auto b=std::make_shared<Tile>();b->tx=1;b->ty=0;b->baseZ=0;b->terrain.fill(500); // flat at 1000 cm
    TileSet s;s.Add(a);
    Expect(s.Probe({6399.9,100,500})==TileSet::Hit::None,"left tile should be open");
    Expect(s.Probe({6400.1,100,500})==TileSet::Hit::Missing,"absent right tile should be Missing");
    Expect(s.Find(1,0)==nullptr&&s.Find(0,0)==a.get(),"Find wrong");
    s.Add(b);
    Expect(s.Probe({6399.9,100,500})==TileSet::Hit::None,"left side uses the left tile");
    Expect(s.Probe({6400.1,100,500})==TileSet::Hit::Solid,"right side uses the right tile");
    Expect(s.Probe({-0.1,100,500})==TileSet::Hit::Missing,"tile (-1,0) is absent");
    Expect(TileOf(-0.1,6400)==std::pair<int,int>(-1,1),"TileOf floors");
}
inline void ProbeNonFinite(){
    auto a=std::make_shared<Tile>();a->tx=0;a->ty=0;TileSet s;s.Add(a);
    const double nan=std::numeric_limits<double>::quiet_NaN(),inf=std::numeric_limits<double>::infinity();
    Expect(s.Probe({nan,0,0})==TileSet::Hit::Missing&&s.Probe({0,nan,0})==TileSet::Hit::Missing&&s.Probe({0,0,nan})==TileSet::Hit::Missing,"Probe(NaN) should be Missing");
    Expect(s.Probe({inf,0,0})==TileSet::Hit::Missing&&s.Probe({0,-1e300,0})==TileSet::Hit::Missing&&s.Probe({2e8,0,0})==TileSet::Hit::Missing,"Probe(huge) should be Missing");
}
inline void MapTileChecks(){
    TileRoundTrip();GoldenFile();TerrainBilinear();SolidSpans();LookupAcrossTileSeam();ProbeNonFinite();
    std::cout<<"PASS: map tile format and lookup checks\n";
}
}
