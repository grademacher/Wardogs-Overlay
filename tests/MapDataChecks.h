#pragma once
// Map data loader: tile loading and eviction, manifest staleness, placed buildable stamps, arc draw gating.
#include "../src/overlay/MapData.h"
#include "../src/overlay/ThrowArc.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

namespace OptimizationTests::MapDataTests {
using namespace Wardogs;using namespace Wardogs::MapTiles;namespace fs=std::filesystem;
inline void Expect(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}

struct TempDir{fs::path p;
    TempDir(){static int n=0;p=fs::temp_directory_path()/("wardogs-mapdata-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count())+"-"+std::to_string(n++));fs::create_directories(p);}
    ~TempDir(){std::error_code ec;fs::remove_all(p,ec);}};
inline void WriteFile(const fs::path& f,const std::vector<std::uint8_t>& b){fs::create_directories(f.parent_path());std::ofstream o(f,std::ios::binary);o.write(reinterpret_cast<const char*>(b.data()),std::streamsize(b.size()));}
inline void WriteText(const fs::path& f,const std::string& s){fs::create_directories(f.parent_path());std::ofstream o(f,std::ios::binary);o<<s;}
inline void WriteTileFile(const fs::path& root,const std::string& world,int tx,int ty){
    auto t=std::make_shared<Tile>();t->tx=tx;t->ty=ty;t->baseZ=0;
    std::vector<std::uint8_t> b;Expect(WriteTile(*t,b),"WriteTile failed");
    WriteFile(root/world/"tiles"/(std::to_string(tx)+"_"+std::to_string(ty)+".wgt"),b);
}
inline void WriteManifest(const fs::path& root,const std::string& world,const std::string& buildId,const std::string& sources="[]"){
    WriteText(root/world/"manifest.json","{\"world\":\""+world+"\",\"bakedUtc\":\"2026-12-01T00:00:00Z\",\"fineCm\":25,\"toolVersion\":\"1.0\",\"buildId\":"
        +(buildId.empty()?std::string("null"):"\""+buildId+"\"")+",\"sources\":"+sources+"}");
}
inline void WriteBox(const fs::path& root,const std::string& type){ // 100 cm box, x/y -50..50, z 0..100
    const float v[8][3]={{-50,-50,0},{50,-50,0},{50,50,0},{-50,50,0},{-50,-50,100},{50,-50,100},{50,50,100},{-50,50,100}};
    const int f[12][3]={{0,2,1},{0,3,2},{4,5,6},{4,6,7},{0,1,5},{0,5,4},{1,2,6},{1,6,5},{2,3,7},{2,7,6},{3,0,4},{3,4,7}};
    std::vector<std::uint8_t> b;MapTiles::Detail::Put(b,0x31424757,4);MapTiles::Detail::Put(b,1,2);MapTiles::Detail::Put(b,12,4);
    for(auto& t:f)for(int k:t)for(float c:v[k]){std::uint32_t u;std::memcpy(&u,&c,4);MapTiles::Detail::Put(b,u,4);}
    WriteFile(root/"buildables"/(type+".wgb"),b);
}
inline void WriteGrid(const fs::path& root,const std::string& world,int lo,int hi){for(int x=lo;x<=hi;x++)for(int y=lo;y<=hi;y++)WriteTileFile(root,world,x,y);}
inline Transform Yawed(Vector at,double deg){Transform t;const double h=deg*3.14159265358979323846/360.;t.rotation={0,0,std::sin(h),std::cos(h)};t.translation=at;return t;}
inline std::string Iso(fs::file_time_type t){return Wardogs::MapDataDetail::IsoSeconds(t);}

inline void LoadsNearbyTiles(){
    TempDir d;WriteGrid(d.p,"Alpha",-3,6);WriteManifest(d.p,"Alpha","");
    MapData m(d.p);m.SetWorld("Alpha","");m.SetCenter({3200,3200,0});m.Pump();
    Expect(m.Status().state==MapStatus::State::Ready,"world should be Ready");
    auto s=m.Snapshot();Expect(s&&s->Size()>=9,"3x3 neighborhood missing");
    for(int x=-1;x<=1;x++)for(int y=-1;y<=1;y++)Expect(s->Find(x,y)!=nullptr,"neighbor tile missing");
    Expect(s->Find(6,6)==nullptr,"far tile loaded");
    m.SetCenter({3200+30000,3200,0});m.Pump();
    auto s2=m.Snapshot();Expect(s2->Find(0,0)==nullptr&&s2->Find(-1,0)==nullptr,"old tiles not evicted");
    Expect(s2->Find(5,0)!=nullptr,"new tiles not loaded");
    Expect(s->Find(0,0)!=nullptr,"old snapshot must stay intact");
}
inline void UnknownWorldFallsBack(){
    TempDir d;WriteGrid(d.p,"Alpha",0,1);WriteManifest(d.p,"Alpha","");
    MapData m(d.p);m.SetCenter({3200,3200,0});
    m.SetWorld("Atlantis","");m.Pump();
    Expect(m.Status().state==MapStatus::State::NoBake,"unknown world should be NoBake");
    Expect(m.Snapshot()&&m.Snapshot()->Size()==0,"unknown world must not load tiles");
    m.SetWorld("","");m.Pump();Expect(m.Status().state==MapStatus::State::NoWorld,"empty name should be NoWorld");
    m.SetWorld("..\\Alpha","");m.Pump();Expect(m.Status().state==MapStatus::State::NoBake&&m.Snapshot()->Size()==0,"path-like name accepted");
    WriteText(d.p/"Broken"/"manifest.json","{\"world\":\"Bro");WriteTileFile(d.p,"Broken",0,0);
    m.SetWorld("Broken","");m.Pump();Expect(m.Status().state==MapStatus::State::NoBake&&m.Snapshot()->Size()==0,"garbled manifest accepted");
    m.SetWorld("Alpha","");m.Pump();Expect(m.Status().state==MapStatus::State::Ready&&m.Snapshot()->Size()>0,"valid world did not recover");
}
inline void StaleByBuildId(){
    TempDir d;WriteGrid(d.p,"Alpha",0,1);WriteManifest(d.p,"Alpha","A");
    MapData m(d.p);m.SetCenter({3200,3200,0});
    m.SetWorld("Alpha","B");m.Pump();
    Expect(m.Status().state==MapStatus::State::Stale&&!m.Status().detail.empty(),"mismatched build id should be Stale");
    Expect(m.Snapshot()->Size()==0,"stale world must give an empty snapshot");
    m.SetWorld("Alpha","A");m.Pump();Expect(m.Status().state==MapStatus::State::Ready,"matching id should be Ready");
    m.SetWorld("Alpha","");m.Pump();Expect(m.Status().state==MapStatus::State::Ready,"unknown live id must not be stale");
}
inline void StaleBySourceFiles(){
    TempDir d;fs::path install=d.p/"install";fs::create_directories(install/"Game");
    const fs::path src=install/"Game"/"a.pak";WriteText(src,"0123456789");
    using namespace std::chrono;
    const auto sys=sys_days{std::chrono::year{2026}/1/2}+hours(3)+minutes(4)+seconds(5);
    fs::last_write_time(src,clock_cast<fs::file_time_type::clock>(sys));
    const std::string srcs="[{\"path\":\"Game/a.pak\",\"size\":10,\"mtimeUtc\":\"2026-01-02T03:04:05.1234567Z\"}]";
    Expect(Iso(fs::last_write_time(src))=="2026-01-02T03:04:05","IsoSeconds format");
    WriteGrid(d.p/"bake","Alpha",0,1);WriteManifest(d.p/"bake","Alpha","",srcs);
    MapData m(d.p/"bake");m.SetCenter({3200,3200,0});m.SetWorld("Alpha","");
    m.Pump();Expect(m.Status().state==MapStatus::State::Ready,"no install dir means no file check");
    m.SetInstallDir(install);m.Pump();Expect(m.Status().state==MapStatus::State::Ready,"matching source should be Ready");
    WriteText(src,"0123456789ab");fs::last_write_time(src,clock_cast<fs::file_time_type::clock>(sys));
    m.SetInstallDir(install);m.Pump();Expect(m.Status().state==MapStatus::State::Stale,"changed size should be Stale");
    Expect(m.Snapshot()->Size()==0,"stale gives empty snapshot");
    WriteText(src,"0123456789");fs::last_write_time(src,clock_cast<fs::file_time_type::clock>(sys+seconds(7)));
    m.SetInstallDir(install);m.Pump();Expect(m.Status().state==MapStatus::State::Stale,"changed time should be Stale");
    fs::last_write_time(src,clock_cast<fs::file_time_type::clock>(sys));fs::remove(src);
    m.SetInstallDir(install);m.Pump();Expect(m.Status().state==MapStatus::State::Stale,"missing source should be Stale");
    m.SetInstallDir({});m.Pump();Expect(m.Status().state==MapStatus::State::Ready,"clearing the install dir drops the check");
}
inline PlacedBuildable Box(std::uint64_t actor,const std::string& type="Box"){PlacedBuildable b;b.actor=actor;b.type=type;b.transform=Yawed({500,500,0},30);return b;}
inline Vector Rot30(double lx,double ly,double z){const double c=std::cos(30*3.14159265358979323846/180),s=std::sin(30*3.14159265358979323846/180);return {500+lx*c-ly*s,500+lx*s+ly*c,z};}
inline void BuildableStampBlocks(){
    TempDir d;WriteGrid(d.p,"Alpha",0,1);WriteManifest(d.p,"Alpha","");WriteBox(d.p,"Box");
    MapData m(d.p);m.SetWorld("Alpha","");m.SetCenter({500,500,0});m.SetBuildables({Box(7)});m.Pump();
    Expect(m.Status().state==MapStatus::State::Ready,"known buildable should keep Ready");
    Expect(m.Status().world=="Alpha"&&m.Status().baked=="2026-12-01T00:00:00Z","status should name the world and the bake time");
    auto s=m.Snapshot();using Hit=TileSet::Hit;
    Expect(s->Probe({500,500,50})==Hit::Solid,"center of the box should be solid");
    Expect(s->Probe(Rot30(45,45,50))==Hit::Solid,"rotated corner region should be solid");
    Expect(s->Probe(Rot30(55,0,50))==Hit::None,"just outside the rotated box should be open");
    Expect(s->Probe(Rot30(0,0,105))==Hit::None,"above the box should be open");
    Expect(s->Probe({500+54,500,50})==Hit::Solid&&s->Probe({500+60,500+60,50})==Hit::None,"yaw check: axis-aligned corner differs");
}
inline void BuildableStampRemoved(){
    TempDir d;WriteGrid(d.p,"Alpha",0,1);WriteManifest(d.p,"Alpha","");WriteBox(d.p,"Box");
    MapData m(d.p);m.SetWorld("Alpha","");m.SetCenter({500,500,0});m.SetBuildables({Box(7)});m.Pump();
    auto before=m.Snapshot();Expect(before->Probe({500,500,50})==TileSet::Hit::Solid,"stamp missing");
    m.SetBuildables({});m.Pump();
    Expect(m.Snapshot()->Probe({500,500,50})==TileSet::Hit::None,"removed stamp lingers");
    Expect(before->Probe({500,500,50})==TileSet::Hit::Solid,"old snapshot must stay intact");
}
inline void UnknownBuildableTypeIgnored(){
    TempDir d;WriteGrid(d.p,"Alpha",0,1);WriteManifest(d.p,"Alpha","");WriteBox(d.p,"Box");
    MapData m(d.p);m.SetWorld("Alpha","");m.SetCenter({500,500,0});auto odd=Box(8,"Mystery_C");odd.transform=Yawed({3000,3000,0},0);
    m.SetBuildables({Box(7),odd});m.Pump();
    Expect(m.Status().state==MapStatus::State::UnknownBuildable&&m.Status().detail.find("Mystery_C")!=std::string::npos,"unknown type not reported");
    Expect(m.Snapshot()->Size()>0&&m.Snapshot()->Probe({500,500,50})==TileSet::Hit::Solid,"tiles and known stamps must still load");
    Expect(m.Snapshot()->Probe({3000,3000,50})==TileSet::Hit::None,"unknown type must be ignored");
}
inline void HeldStateFailureHidesArc(){
    using namespace Wardogs::ThrowArc;
    ThrowState s;s.grenadeInHand=true;s.mode=ThrowMode::Overhand;s.holdKnown=true;s.stamp=10;
    Expect(ShouldDrawArc(s,10.1,true),"fresh state should draw");
    Expect(!ShouldDrawArc(s,10.1,false),"disabled should not draw");
    Expect(!ShouldDrawArc(s,10.4,true),"stale stamp should hide");
    auto n=s;n.grenadeInHand=false;Expect(!ShouldDrawArc(n,10.1,true),"no grenade should hide");
    n=s;n.holdKnown=false;n.mode=ThrowMode::None;Expect(ShouldDrawArc(n,10.1,true),"unknown hold with grenade should draw");
    n=s;n.mode=ThrowMode::None;Expect(!ShouldDrawArc(n,10.1,true),"known no-throw should hide");
}
inline void MapDataChecks(){
    LoadsNearbyTiles();UnknownWorldFallsBack();StaleByBuildId();StaleBySourceFiles();BuildableStampBlocks();BuildableStampRemoved();UnknownBuildableTypeIgnored();HeldStateFailureHidesArc();
    std::cout<<"PASS: map data loader checks\n";
}
}
