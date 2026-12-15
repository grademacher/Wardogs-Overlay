#pragma once
// Overlay map data for the grenade arc preview: loads baked tiles near the player, checks the bake
// against the live build, stamps placed buildables. Pump() does the file I/O (call it from its own thread);
// Snapshot() hands the render thread an immutable set and never waits on I/O.
#include "core/MapTiles.h"
#include <algorithm>
#include <chrono>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace Wardogs {
// world: the live world name; baked: the bake time from the manifest ("YYYY-MM-DDTHH:MM:SS" UTC), once read.
struct MapStatus{enum class State{Ready,NoWorld,NoBake,Stale,UnknownBuildable} state=State::NoWorld;std::string detail,world,baked;};
struct PlacedBuildable{std::uint64_t actor{};std::string type;Transform transform{};};

namespace MapDataDetail{
namespace fs=std::filesystem;
constexpr double LoadRadiusCm=15000;
struct Source{std::string path;std::uintmax_t size{};std::string mtime;};
struct Manifest{std::string world,buildId,baked;std::vector<Source> sources;};

// "YYYY-MM-DDTHH:MM:SS" (UTC, whole seconds) from a file time.
inline std::string IsoSeconds(fs::file_time_type t){
    const auto sys=std::chrono::time_point_cast<std::chrono::seconds>(std::chrono::clock_cast<std::chrono::system_clock>(t));
    const std::time_t tt=std::chrono::system_clock::to_time_t(sys);std::tm g{};
    if(gmtime_s(&g,&tt)!=0)return {};
    char b[32];std::strftime(b,sizeof b,"%Y-%m-%dT%H:%M:%S",&g);return b;
}
inline bool SafeName(const std::string& n){
    if(n.empty()||n=="."||n==".."||n.find_first_of("/\\:")!=std::string::npos||n.find("..")!=std::string::npos)return false;
    for(unsigned char c:n)if(c<32)return false;
    return true;
}
// Minimal defensive JSON extraction of the manifest keys (the file is written by our own bake tool).
struct Json{
    const std::string& s;
    static bool Ws(char c){return c==' '||c=='\t'||c=='\r'||c=='\n';}
    std::size_t Skip(std::size_t i) const{while(i<s.size()&&Ws(s[i]))i++;return i;}
    // Parse a JSON string literal starting at s[i]=='"'; returns false if malformed.
    bool Str(std::size_t& i,std::string& out) const{
        if(i>=s.size()||s[i]!='"')return false;
        out.clear();i++;
        while(i<s.size()){
            char c=s[i++];
            if(c=='"')return true;
            if(c=='\\'){
                if(i>=s.size())return false;
                c=s[i++];
                switch(c){case 'n':out+='\n';break;case 't':out+='\t';break;case 'r':out+='\r';break;case 'u':return false;default:out+=c;}
            }else out+=c;
        }
        return false;
    }
    // Find `"key":` at or after `from` (bounded by `to`); returns index of the value start, or npos.
    std::size_t Find(const std::string& key,std::size_t from,std::size_t to) const{
        const std::string pat="\""+key+"\"";
        for(std::size_t i=s.find(pat,from);i!=std::string::npos&&i<to;i=s.find(pat,i+1)){
            std::size_t j=Skip(i+pat.size());
            if(j<to&&s[j]==':')return Skip(j+1);
        }
        return std::string::npos;
    }
    bool StrKey(const std::string& key,std::size_t from,std::size_t to,std::string& out) const{
        std::size_t i=Find(key,from,to);return i!=std::string::npos&&Str(i,out);}
    bool NumKey(const std::string& key,std::size_t from,std::size_t to,std::uintmax_t& out) const{
        std::size_t i=Find(key,from,to);if(i==std::string::npos||i>=s.size()||s[i]<'0'||s[i]>'9')return false;
        std::uintmax_t v=0;while(i<s.size()&&s[i]>='0'&&s[i]<='9'){if(v>(UINTMAX_MAX-9)/10)return false;v=v*10+std::uintmax_t(s[i++]-'0');}
        out=v;return true;}
};
inline bool ParseManifest(const std::string& text,Manifest& m){
    Json j{text};const std::size_t end=text.size();
    if(j.Skip(0)>=end||text[j.Skip(0)]!='{')return false;
    if(!j.StrKey("world",0,end,m.world)||m.world.empty())return false;
    if(!j.StrKey("bakedUtc",0,end,m.baked))m.baked.clear(); // optional
    const std::size_t bi=j.Find("buildId",0,end);
    if(bi==std::string::npos)return false;
    if(text.compare(bi,4,"null")==0)m.buildId.clear();
    else{std::size_t k=bi;if(!j.Str(k,m.buildId))return false;}
    std::size_t si=j.Find("sources",0,end);
    if(si==std::string::npos||si>=end||text[si]!='[')return false;
    std::size_t i=j.Skip(si+1);
    while(i<end&&text[i]!=']'){
        if(text[i]!='{')return false;
        std::size_t close=i;bool inStr=false;
        for(;close<end;close++){const char c=text[close];if(inStr){if(c=='\\')close++;else if(c=='"')inStr=false;}else if(c=='"')inStr=true;else if(c=='}')break;}
        if(close>=end)return false;
        Source s;std::uintmax_t sz=0;
        if(!j.StrKey("path",i,close,s.path)||!j.NumKey("size",i,close,sz)||!j.StrKey("mtimeUtc",i,close,s.mtime))return false;
        s.size=sz;m.sources.push_back(std::move(s));
        i=j.Skip(close+1);
        if(i<end&&text[i]==',')i=j.Skip(i+1);
    }
    return i<end;
}
inline bool ReadAll(const fs::path& p,std::vector<std::uint8_t>& out){
    std::ifstream f(p,std::ios::binary|std::ios::ate);if(!f)return false;
    const auto n=f.tellg();if(n<0||n>(std::streamoff(256)<<20))return false;
    out.resize(std::size_t(n));f.seekg(0);f.read(reinterpret_cast<char*>(out.data()),n);return bool(f);
}
}

class MapData{
public:
    static constexpr double LoadRadiusCm=MapDataDetail::LoadRadiusCm;
    explicit MapData(std::filesystem::path root):root_(std::move(root)){snap_=std::make_shared<const MapTiles::TileSet>();}
    void SetWorld(std::string name,std::string buildId){std::lock_guard g(m_);if(name!=in_.world||buildId!=in_.buildId){in_.world=std::move(name);in_.buildId=std::move(buildId);worldDirty_=true;}}
    void SetInstallDir(std::filesystem::path dir){std::lock_guard g(m_);in_.install=std::move(dir);worldDirty_=true;}
    void SetCenter(Vector p){std::lock_guard g(m_);in_.center=p;}
    void SetBuildables(std::vector<PlacedBuildable> b){std::lock_guard g(m_);in_.buildables=std::move(b);buildablesDirty_=true;}
    std::shared_ptr<const MapTiles::TileSet> Snapshot() const{std::lock_guard g(m_);return snap_;}
    MapStatus Status() const{std::lock_guard g(m_);return status_;}

    // Loader thread: validate the world, load/evict tiles within LoadRadiusCm, stamp buildables, publish a new snapshot.
    void Pump(){
        using namespace MapDataDetail;using State=MapStatus::State;
        Inputs in;bool wd,bd;
        {std::lock_guard g(m_);in=in_;wd=worldDirty_;bd=buildablesDirty_;worldDirty_=buildablesDirty_=false;}
        bool changed=false;
        if(wd){Validate(in.world,in.buildId,in.install);tiles_.clear();missing_.clear();changed=true;bd=true;}
        if(!ready_){
            if(changed||bd)Publish(std::make_shared<MapTiles::TileSet>(),worldStatus_);
            return;
        }
        // Tiles: wanted = those whose rectangle is within the radius of the center.
        std::set<std::pair<int,int>> want;
        if(in.center.Valid(1e8)){
            const int lo_x=int(std::floor((in.center.x-LoadRadiusCm)/MapTiles::TileCm)),hi_x=int(std::floor((in.center.x+LoadRadiusCm)/MapTiles::TileCm));
            const int lo_y=int(std::floor((in.center.y-LoadRadiusCm)/MapTiles::TileCm)),hi_y=int(std::floor((in.center.y+LoadRadiusCm)/MapTiles::TileCm));
            for(int x=lo_x;x<=hi_x;x++)for(int y=lo_y;y<=hi_y;y++){
                const double dx=std::max({x*MapTiles::TileCm-in.center.x,in.center.x-(x+1)*MapTiles::TileCm,0.});
                const double dy=std::max({y*MapTiles::TileCm-in.center.y,in.center.y-(y+1)*MapTiles::TileCm,0.});
                if(dx*dx+dy*dy<=LoadRadiusCm*LoadRadiusCm)want.insert({x,y});
            }
        }
        for(auto it=tiles_.begin();it!=tiles_.end();){if(want.count(it->first))++it;else{it=tiles_.erase(it);changed=true;}}
        for(auto it=missing_.begin();it!=missing_.end();){if(want.count(*it))++it;else it=missing_.erase(it);}
        for(const auto& k:want){
            if(tiles_.count(k)||missing_.count(k))continue;
            std::vector<std::uint8_t> bytes;MapTiles::Tile t;
            const fs::path f=root_/in.world/"tiles"/(std::to_string(k.first)+"_"+std::to_string(k.second)+".wgt");
            if(ReadAll(f,bytes)&&MapTiles::ReadTile(bytes,t)&&t.tx==k.first&&t.ty==k.second){tiles_[k]=std::make_shared<const MapTiles::Tile>(std::move(t));changed=true;}
            else missing_.insert(k);
        }
        if(!changed&&!bd)return;
        MapStatus st=worldStatus_;
        auto set=std::make_shared<MapTiles::TileSet>();
        for(const auto& [k,t]:tiles_)set->Add(t);
        for(const auto& b:in.buildables){
            if(!SafeName(b.type)){NoteUnknown(st,b.type);continue;}
            auto it=templates_.find(b.type);
            if(it==templates_.end()){
                std::vector<std::uint8_t> bytes;MapTiles::BuildableMesh mesh;std::shared_ptr<const MapTiles::BuildableMesh> p;
                if(ReadAll(root_/"buildables"/(b.type+".wgb"),bytes)&&MapTiles::ReadBuildableMesh(bytes,mesh))p=std::make_shared<const MapTiles::BuildableMesh>(std::move(mesh));
                it=templates_.emplace(b.type,std::move(p)).first;
            }
            if(!it->second){NoteUnknown(st,b.type);continue;}
            set->AddBuildable(it->second,b.transform);
        }
        Publish(std::move(set),st);
    }
private:
    struct Inputs{std::string world,buildId;std::filesystem::path install;Vector center{};std::vector<PlacedBuildable> buildables;};
    static void NoteUnknown(MapStatus& st,const std::string& type){
        if(st.state!=MapStatus::State::Ready)return;
        st.state=MapStatus::State::UnknownBuildable;st.detail="no template for buildable type "+type;
    }
    void Publish(std::shared_ptr<const MapTiles::TileSet> s,MapStatus st){std::lock_guard g(m_);snap_=std::move(s);status_=std::move(st);}
    void Validate(const std::string& world,const std::string& liveBuild,const std::filesystem::path& install){
        using namespace MapDataDetail;using State=MapStatus::State;
        ready_=false;worldStatus_={};worldStatus_.world=world;
        auto fail=[&](State s,std::string d){worldStatus_.state=s;worldStatus_.detail=std::move(d);};
        if(world.empty()){fail(State::NoWorld,"world name unknown");return;}
        if(!SafeName(world)){fail(State::NoBake,"no map data for world '"+world+"'");return;}
        std::vector<std::uint8_t> bytes;Manifest man;
        if(!ReadAll(root_/world/"manifest.json",bytes)||!ParseManifest(std::string(bytes.begin(),bytes.end()),man)||man.world!=world){
            fail(State::NoBake,"no map data for world '"+world+"'");return;}
        worldStatus_.baked=man.baked;
        if(!liveBuild.empty()&&!man.buildId.empty()&&liveBuild!=man.buildId){
            fail(State::Stale,"map data baked for build "+man.buildId+", game is build "+liveBuild);return;}
        if(!install.empty()){
            for(const auto& s:man.sources){
                std::error_code ec;const fs::path f=install/fs::path(s.path);
                const auto size=fs::file_size(f,ec);
                if(ec||size!=s.size){fail(State::Stale,"game file changed: "+s.path);return;}
                const auto t=fs::last_write_time(f,ec);
                if(ec||IsoSeconds(t)!=s.mtime.substr(0,19)){fail(State::Stale,"game file changed: "+s.path);return;}
            }
        }
        ready_=true;worldStatus_.state=State::Ready;
    }
    std::filesystem::path root_;
    mutable std::mutex m_;
    Inputs in_;bool worldDirty_=false,buildablesDirty_=false;
    std::shared_ptr<const MapTiles::TileSet> snap_;MapStatus status_;
    // Pump-thread state.
    bool ready_=false;MapStatus worldStatus_;
    std::map<std::pair<int,int>,std::shared_ptr<const MapTiles::Tile>> tiles_;std::set<std::pair<int,int>> missing_;
    std::map<std::string,std::shared_ptr<const MapTiles::BuildableMesh>> templates_;
};
}
