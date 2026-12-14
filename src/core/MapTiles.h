#pragma once
// Per-world collision tiles for the grenade arc preview: a 1 m terrain height
// grid plus sparse fine solid-span columns, and a loaded-tile set to probe.
// The MapBake tool writes the same file format (see WriteTile/ReadTile).
#include "core/Reader.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Wardogs::MapTiles {
constexpr double TileCm=6400;constexpr int TerrainN=65;constexpr double FineCm=25;constexpr int FineN=256;
constexpr double TerrainCm=TileCm/(TerrainN-1),HeightUnitCm=2; // 1 m vertex spacing; heights in 2 cm units

struct Span{std::uint16_t bottom{},top{};bool operator==(const Span&)const=default;};
// fineIndex: FineN*FineN entries, 0 = no data; else count=entry>>24, offset=(entry&0xFFFFFF)-1 into spans.
struct Tile{int tx{},ty{};float baseZ{};std::array<std::uint16_t,TerrainN*TerrainN> terrain{};std::vector<std::uint32_t> fineIndex;std::vector<Span> spans;
    bool operator==(const Tile&)const=default;};

inline std::pair<int,int> TileOf(double x,double y){return {int(std::floor(x/TileCm)),int(std::floor(y/TileCm))};}

namespace Detail{
inline constexpr std::uint32_t Magic=0x31544757; // 'WGT1' little-endian
inline constexpr std::uint16_t Version=1;
inline void Put(std::vector<std::uint8_t>& o,std::uint64_t v,int bytes){for(int i=0;i<bytes;i++)o.push_back(std::uint8_t(v>>(8*i)));}
struct In{std::span<const std::uint8_t> d;std::size_t at{};bool bad{};
    std::uint64_t Get(int bytes){if(bad||d.size()-at<std::size_t(bytes)){bad=true;return 0;}std::uint64_t v=0;for(int i=0;i<bytes;i++)v|=std::uint64_t(d[at+i])<<(8*i);at+=bytes;return v;}};
inline int Clamp(int v,int n){return v<0?0:(v>=n?n-1:v);}
}

inline bool WriteTile(const Tile& t,std::vector<std::uint8_t>& out){
    using namespace Detail;
    if(t.fineIndex.size()!=std::size_t(FineN)*FineN&&!t.fineIndex.empty())return false;
    std::uint32_t count=0;
    for(auto e:t.fineIndex)if(e){
        const std::size_t off=(e&0xFFFFFF)-1;
        if(!(e>>24)||off+(e>>24)>t.spans.size())return false;
        count++;
    }
    out.clear();
    Put(out,Magic,4);Put(out,Version,2);Put(out,std::uint16_t(FineCm),2);Put(out,std::uint32_t(t.tx),4);Put(out,std::uint32_t(t.ty),4);
    std::uint32_t b;std::memcpy(&b,&t.baseZ,4);Put(out,b,4);
    for(auto v:t.terrain)Put(out,v,2);
    Put(out,count,4);
    for(std::size_t i=0;i<t.fineIndex.size();i++){
        const auto e=t.fineIndex[i];if(!e)continue;
        const std::size_t off=(e&0xFFFFFF)-1;const unsigned n=e>>24;
        Put(out,std::uint16_t(i),2);Put(out,n,1);
        for(unsigned k=0;k<n;k++){Put(out,t.spans[off+k].bottom,2);Put(out,t.spans[off+k].top,2);}
    }
    return true;
}
inline bool ReadTile(std::span<const std::uint8_t> data,Tile& out){
    using namespace Detail;
    In in{data};Tile t;
    if(in.Get(4)!=Magic||in.Get(2)!=Version||in.Get(2)!=std::uint16_t(FineCm)||in.bad)return false;
    t.tx=int(std::uint32_t(in.Get(4)));t.ty=int(std::uint32_t(in.Get(4)));
    const auto b=std::uint32_t(in.Get(4));std::memcpy(&t.baseZ,&b,4);
    for(auto& v:t.terrain)v=std::uint16_t(in.Get(2));
    const auto count=std::uint32_t(in.Get(4));
    if(in.bad||count>std::uint32_t(FineN)*FineN)return false;
    t.fineIndex.assign(std::size_t(FineN)*FineN,0);
    long long prev=-1;
    for(std::uint32_t c=0;c<count;c++){
        const auto idx=std::uint32_t(in.Get(2));const auto n=std::uint32_t(in.Get(1));
        if(in.bad||n==0||long long(idx)<=prev||idx>=std::uint32_t(FineN)*FineN)return false;
        prev=idx;
        if(t.spans.size()+n>=0xFFFFFF)return false;
        t.fineIndex[idx]=(n<<24)|std::uint32_t(t.spans.size()+1);
        for(std::uint32_t k=0;k<n;k++){Span s;s.bottom=std::uint16_t(in.Get(2));s.top=std::uint16_t(in.Get(2));t.spans.push_back(s);}
        if(in.bad)return false;
    }
    if(in.bad||in.at!=data.size())return false;
    out=std::move(t);return true;
}

// Terrain height in cm, bilinear over the 1 m vertex grid (clamped to the tile).
inline double TerrainZ(const Tile& t,double x,double y){
    const double gx=(x-t.tx*TileCm)/TerrainCm,gy=(y-t.ty*TileCm)/TerrainCm;
    const int ix=Detail::Clamp(int(std::floor(gx)),TerrainN-1),iy=Detail::Clamp(int(std::floor(gy)),TerrainN-1);
    const double fx=std::fmin(std::fmax(gx-ix,0.),1.),fy=std::fmin(std::fmax(gy-iy,0.),1.);
    auto h=[&](int i,int j){return double(t.terrain[std::size_t(j)*TerrainN+i]);};
    const double v=(h(ix,iy)*(1-fx)+h(ix+1,iy)*fx)*(1-fy)+(h(ix,iy+1)*(1-fx)+h(ix+1,iy+1)*fx)*fy;
    return t.baseZ+v*HeightUnitCm;
}
// Solid: below terrain, or inside a span of the fine column at p.
inline bool Solid(const Tile& t,Vector p){
    if(p.z<TerrainZ(t,p.x,p.y))return true;
    if(t.fineIndex.empty())return false;
    const int cx=Detail::Clamp(int(std::floor((p.x-t.tx*TileCm)/FineCm)),FineN),cy=Detail::Clamp(int(std::floor((p.y-t.ty*TileCm)/FineCm)),FineN);
    const auto e=t.fineIndex[std::size_t(cy)*FineN+cx];
    if(!e)return false;
    const std::size_t off=(e&0xFFFFFF)-1,n=e>>24;
    if(off+n>t.spans.size())return false;
    const double u=(p.z-t.baseZ)/HeightUnitCm;
    for(std::size_t k=0;k<n;k++)if(u>=t.spans[off+k].bottom&&u<=t.spans[off+k].top)return true;
    return false;
}

// Buildable (placed structure) template: closed triangle mesh in actor-local cm, 9 floats per triangle.
// File 'WGB1': u32 magic 0x31424757, u16 version=1, u32 triangleCount, then 9 x f32 per triangle.
struct BuildableMesh{std::vector<float> tris;Vector lo{},hi{};std::size_t Count() const{return tris.size()/9;}
    void Bounds(){
        if(tris.empty()){lo=hi={};return;}
        lo={1e30,1e30,1e30};hi={-1e30,-1e30,-1e30};
        for(std::size_t i=0;i<tris.size();i+=3){
            lo={std::fmin(lo.x,tris[i]),std::fmin(lo.y,tris[i+1]),std::fmin(lo.z,tris[i+2])};
            hi={std::fmax(hi.x,tris[i]),std::fmax(hi.y,tris[i+1]),std::fmax(hi.z,tris[i+2])};}}};
inline bool ReadBuildableMesh(std::span<const std::uint8_t> data,BuildableMesh& out){
    using namespace Detail;
    In in{data};BuildableMesh m;
    if(in.Get(4)!=0x31424757||in.Get(2)!=1||in.bad)return false;
    const auto n=std::uint32_t(in.Get(4));
    if(in.bad||n==0||n>2000000||data.size()-in.at!=std::size_t(n)*36)return false;
    m.tris.resize(std::size_t(n)*9);
    for(auto& f:m.tris){const auto b=std::uint32_t(in.Get(4));std::memcpy(&f,&b,4);if(!std::isfinite(f))return false;}
    if(in.bad||in.at!=data.size())return false;
    m.Bounds();out=std::move(m);return true;
}
// A buildable placed in the world: point-in-mesh by +Z ray parity in the actor's local frame.
struct PlacedMesh{
    std::shared_ptr<const BuildableMesh> mesh;Transform tf;Vector center{};double radius{};
    Vector ToLocal(Vector p) const{
        Vector d=p-tf.translation;
        const double n=std::sqrt(tf.rotation.x*tf.rotation.x+tf.rotation.y*tf.rotation.y+tf.rotation.z*tf.rotation.z+tf.rotation.w*tf.rotation.w);
        const Vector q{-tf.rotation.x/n,-tf.rotation.y/n,-tf.rotation.z/n};const double w=tf.rotation.w/n; // conjugate
        const Vector t=q.Cross(d)*2;d=d+t*w+q.Cross(t);
        return {d.x/tf.scale.x,d.y/tf.scale.y,d.z/tf.scale.z};
    }
    bool Contains(Vector wp) const{
        if((wp-center).Length()>radius)return false;
        const Vector p=ToLocal(wp);
        if(p.x<mesh->lo.x||p.x>mesh->hi.x||p.y<mesh->lo.y||p.y>mesh->hi.y||p.z<mesh->lo.z||p.z>mesh->hi.z)return false;
        const double px=p.x+1.3e-4,py=p.y+2.9e-4; // jitter so the ray never grazes a shared edge
        int hits=0;const float* f=mesh->tris.data();
        for(std::size_t i=0,n=mesh->Count();i<n;i++,f+=9){
            const double e1x=f[3]-f[0],e1y=f[4]-f[1],e2x=f[6]-f[0],e2y=f[7]-f[1];
            const double det=e1x*e2y-e1y*e2x;
            if(std::fabs(det)<1e-9)continue;
            const double dx=px-f[0],dy=py-f[1];
            const double u=(dx*e2y-dy*e2x)/det,v=(e1x*dy-e1y*dx)/det;
            if(u<0||v<0||u+v>1)continue;
            const double z=f[2]+u*(double(f[5])-f[2])+v*(double(f[8])-f[2]);
            if(z>p.z)hits++;
        }
        return hits&1;
    }
};

// Loaded tiles keyed by (tx,ty); owns them so immutable snapshots can be shared with the render thread.
class TileSet{
public:
    enum class Hit{None,Solid,Missing};
    void Add(std::shared_ptr<const Tile> t){if(t){const auto k=Key(t->tx,t->ty);tiles[k]=std::move(t);}}
    const Tile* Find(int tx,int ty) const{const auto it=tiles.find(Key(tx,ty));return it==tiles.end()?nullptr:it->second.get();}
    std::size_t Size() const{return tiles.size();}
    // Placed buildables stamp solids on top of the tiles; an invalid transform is ignored.
    void AddBuildable(std::shared_ptr<const BuildableMesh> m,const Transform& tf){
        if(!m||m->Count()==0||!tf.Valid())return;
        PlacedMesh pm;pm.mesh=std::move(m);pm.tf=tf;
        const Vector c=(pm.mesh->lo+pm.mesh->hi)*.5,h=(pm.mesh->hi-pm.mesh->lo)*.5;
        const double sm=std::fmax(tf.scale.x,std::fmax(tf.scale.y,tf.scale.z));
        pm.center=tf.Apply(c);pm.radius=h.Length()*sm+1;stamps.push_back(std::move(pm));
    }
    std::size_t BuildableCount() const{return stamps.size();}
    Hit Probe(Vector p) const{
        if(!p.Valid(1e8))return Hit::Missing; // NaN or huge: never cast to int
        for(const auto& b:stamps)if(b.Contains(p))return Hit::Solid;
        const auto [tx,ty]=TileOf(p.x,p.y);const Tile* t=Find(tx,ty);
        if(!t)return Hit::Missing;
        return Solid(*t,p)?Hit::Solid:Hit::None;
    }
private:
    static std::uint64_t Key(int tx,int ty){return (std::uint64_t(std::uint32_t(tx))<<32)|std::uint32_t(ty);}
    std::unordered_map<std::uint64_t,std::shared_ptr<const Tile>> tiles;
    std::vector<PlacedMesh> stamps;
};
}
