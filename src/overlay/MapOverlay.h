#pragma once
#include "core/MapProbe.h"

namespace Wardogs::MapOverlay {
struct View {
    std::uint64_t world{};
    double sampledAt{};
    double left{},top{},width{},height{},u{},v{},zoom{};
    Vector minimum{},maximum{};
    std::array<double,4> uv{};
    bool valid{};
    bool Layout(double screenWidth,double screenHeight) const {
        if(!valid||!std::isfinite(left+top+width+height+u+v+zoom)||zoom<.1||zoom>1000)return false;
        // Validated centered, square M-map layout. Reject minimaps/spawn screens.
        return width>screenHeight*.35&&width<screenHeight*.85&&height>0&&std::abs(width-height)<height*.03&&
            left>=0&&top>=0&&left+width<=screenWidth&&top+height<=screenHeight&&
            std::abs(left+width*.5-screenWidth*.5)<screenWidth*.12&&
            std::abs(top+height*.5-screenHeight*.5)<screenHeight*.12;
    }
    bool Project(Vector position,double& x,double& y) const {
        if(!valid||!position.Valid()||maximum.x<=minimum.x||maximum.y<=minimum.y)return false;
        const auto nu=uv[0]+(position.x-minimum.x)/(maximum.x-minimum.x)*(uv[2]-uv[0]);
        const auto nv=uv[1]+(position.y-minimum.y)/(maximum.y-minimum.y)*(uv[3]-uv[1]);
        x=left+(nu-u)*zoom*width;y=top+(nv-v)*zoom*height;
        return std::isfinite(x)&&std::isfinite(y)&&x>=left&&y>=top&&x<=left+width&&y<=top+height;
    }
};
inline bool DecodeGeometry(const std::array<float,13>& g,View& out){
    if(!std::all_of(g.begin(),g.end(),[](float v){return std::isfinite(v);}))return false;
    // FGeometry layout observed in both diagnostic sessions. No rotated/skewed UI.
    if(g[0]<=0||g[1]<=0||g[7]<=0||g[10]<=0||std::abs(g[8])>.0001||std::abs(g[9])>.0001)return false;
    out.left=g[11];out.top=g[12];out.width=g[0]*g[7];out.height=g[1]*g[10];return true;
}
class Reader {
    std::uint64_t base_,world_{};
    Wardogs::Reader& read_;
    Wardogs::Reader::PrefetchFn prefetch_;
    MapDiagnostic::Probe probe_;
    std::vector<MapDiagnostic::Candidate> models_;
    int cursor_{};
public:
    bool scanned{};
    std::string status="Scanning map objects";
    Reader(std::uint64_t base,Wardogs::Reader& r,Wardogs::Reader::PrefetchFn p):base_(base),read_(r),prefetch_(p),probe_(r){}
    void Reset(){models_.clear();probe_.Reset();cursor_=0;scanned=false;world_=0;status="Scanning map objects";}
    bool World(){
        std::uint64_t world{};
        if(!read_.Read(base_+Offsets::GWorld,world)||!Pointer(world)){status="Map world unreadable";return false;}
        if(world_&&world!=world_)Reset();world_=world;return true;
    }
    void ScanStep(){
        if(!World()||scanned)return;
        std::uint64_t table{};int count{},chunks{};
        if(!read_.Read(base_+MapDiagnostic::ObjectsRva,table)||!read_.Read(base_+MapDiagnostic::ObjectsRva+0x14,count)||
            !read_.Read(base_+MapDiagnostic::ObjectsRva+0x1C,chunks)||!MapDiagnostic::ValidHeader(table,count,chunks)){
            status="Map object layout unavailable";return;
        }
        if(cursor_>=count){scanned=true;status=models_.empty()?"No map objects; open M and rescan":"Map objects ready";return;}
        std::uint64_t chunk{};
        if(!read_.Read(table+std::uint64_t(cursor_/65536)*8,chunk)){cursor_+=256;return;}chunk&=~0xFULL;
        if(!Pointer(chunk)){cursor_+=256;return;}
        const int end=std::min(cursor_+256,count);
        prefetch_({{chunk+std::uint64_t(cursor_%65536)*24,std::size_t(end-cursor_)*24}});
        std::vector<std::uint64_t> objects;std::vector<Wardogs::Reader::Range> ranges;
        for(int i=cursor_;i<end;++i){std::uint64_t object{};if(read_.Read(chunk+std::uint64_t(i%65536)*24+16,object)&&Pointer(object)){objects.push_back(object);ranges.push_back({object,0x28});}}
        prefetch_(ranges);
        for(auto object:objects){MapDiagnostic::Candidate c;if(models_.size()<32&&probe_.Inspect(object,c)&&c.model)models_.push_back(c);}
        cursor_=end;status="Scanning map objects: "+std::to_string(cursor_*100/count)+"%";
    }
    View Capture(double now,double screenWidth,double screenHeight){
        View selected;if(!World())return selected;
        int matches=0;
        for(const auto& model:models_){
            if(!probe_.Same(model))continue;
            View view;std::array<float,13> geometry{};
            if(!read_.Read(model.address+0xEC,geometry)||!DecodeGeometry(geometry,view))continue;
            view.valid=true;view.zoom=1;
            if(!view.Layout(screenWidth,screenHeight))continue;
            std::uint64_t binding{},data{};std::array<float,4> transform{};
            if(!read_.Read(model.address+0x608,binding)||!Pointer(binding)||!read_.Read(binding+8,transform)||
                !std::all_of(transform.begin(),transform.end(),[](float f){return std::isfinite(f);})||std::abs(transform[3])>.0001)continue;
            if(!read_.Read(model.address+0x630,data)||!Pointer(data))continue;
            std::uint64_t type{};std::uint32_t name{};
            if(!read_.Read(data+0x10,type)||!Pointer(type)||!read_.Read(type+0x18,name)||read_.Name(name)!="WDMinimapTextureData")continue;
            std::uint8_t boundsValid{},uvValid{};int size{};
            if(!read_.Read(data+0x40,view.minimum)||!read_.Read(data+0x58,view.maximum)||!read_.Read(data+0x70,boundsValid)||
                !read_.Read(data+0x78,view.uv)||!read_.Read(data+0x98,uvValid)||!read_.Read(data+0x3C,size))continue;
            if(boundsValid!=1||uvValid!=1||size<512||size>65536||!view.minimum.Valid()||!view.maximum.Valid()||
                view.maximum.x-view.minimum.x<10000||view.maximum.y-view.minimum.y<10000||
                !std::all_of(view.uv.begin(),view.uv.end(),[](double f){return std::isfinite(f)&&std::abs(f)<=4;})||view.uv[2]<=view.uv[0]||view.uv[3]<=view.uv[1])continue;
            view.u=transform[0];view.v=transform[1];view.zoom=transform[2];view.world=world_;view.sampledAt=now;
            if(!view.Layout(screenWidth,screenHeight))continue;
            // More than one matching map is ambiguous; don't select an arbitrary instance.
            selected=view;++matches;
        }
        if(matches!=1){selected={};if(scanned)status=matches>1?"Ambiguous map layout; markers hidden":"M map closed or data unavailable";}
        else status="M map ready (experimental layout detection)";
        return selected;
    }
};
}
