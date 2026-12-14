#pragma once
// .usmap export checks (src/tools/Usmap.h): writer byte layout, golden file
// (MapBake's `usmapcheck` parses the same file with CUE4Parse), and the
// reflection walker over a synthetic memory image.
#include "../src/tools/Usmap.h"
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace OptimizationTests::UsmapTests {
using namespace Wardogs::Usmap;
inline void Expect(bool ok,const char* message){if(!ok)throw std::runtime_error(message);}

// Minimal cursor over the written bytes.
struct Cursor {
    const std::vector<std::uint8_t>& b;std::size_t at=0;
    template<class T> T Get(){Expect(at+sizeof(T)<=b.size(),"usmap read past end");T v;std::memcpy(&v,b.data()+at,sizeof(T));at+=sizeof(T);return v;}
    std::string Str(){const auto n=Get<std::uint16_t>();Expect(at+n<=b.size(),"usmap name past end");std::string s(b.begin()+std::ptrdiff_t(at),b.begin()+std::ptrdiff_t(at+n));at+=n;return s;}
};

// The sample model: also what the golden file and MapBake's check hold.
inline std::vector<Enum> SampleEnums(){
    return {{"EMode",{{"EMode::Idle",0},{"EMode::Busy",1},{"EMode::EMode_MAX",2}}},
            {"ETeam",{{"Red",0},{"Blue",5}}}};
}
inline std::vector<Struct> SampleStructs(){
    Struct base{"BaseThing","",{{"Health",1,{Type::Float}}}};
    Struct thing{"Thing","BaseThing",{}};
    thing.properties.push_back({"Count",1,{Type::Int}});
    thing.properties.push_back({"Flags",3,{Type::Bool}});
    PropType items{Type::Array};items.inner.push_back(PropType{Type::Struct,"Vector"});
    thing.properties.push_back({"Items",1,items});
    PropType mode{Type::Enum};mode.enumName="EMode";mode.inner.push_back(PropType{Type::Byte});
    PropType lookup{Type::Map};lookup.inner.push_back(PropType{Type::Name});lookup.inner.push_back(mode);
    thing.properties.push_back({"Lookup",1,lookup});
    thing.properties.push_back({"Mode",1,mode});
    return {base,thing};
}

inline void WriterLayout(){
    const auto b=WriteUsmap(SampleEnums(),SampleStructs());
    Cursor c{b};
    Expect(c.Get<std::uint16_t>()==0x30C4,"magic");
    Expect(c.Get<std::uint8_t>()==4,"version");
    Expect(c.Get<std::int32_t>()==0,"hasVersioning must be an int32 0");
    Expect(c.Get<std::uint8_t>()==0,"compression none");
    const auto comp=c.Get<std::uint32_t>(),decomp=c.Get<std::uint32_t>();
    Expect(comp==decomp&&comp==b.size()-c.at,"sizes must equal the data length");
    std::vector<std::string> names(c.Get<std::uint32_t>());
    for(auto& n:names)n=c.Str();
    auto N=[&](){const auto i=c.Get<std::int32_t>();Expect(i>=0&&std::size_t(i)<names.size(),"name index");return names[std::size_t(i)];};
    Expect(c.Get<std::uint32_t>()==2,"enum count");
    Expect(N()=="EMode","enum name");
    Expect(c.Get<std::uint16_t>()==3,"enum entry count");
    Expect(c.Get<std::uint64_t>()==0&&N()=="Idle","entry 0 value then stripped name");
    Expect(c.Get<std::uint64_t>()==1&&N()=="Busy","entry 1");
    Expect(c.Get<std::uint64_t>()==2&&N()=="EMode_MAX","entry 2");
    Expect(N()=="ETeam"&&c.Get<std::uint16_t>()==2,"second enum");
    Expect(c.Get<std::uint64_t>()==0&&N()=="Red","unprefixed entry kept");
    Expect(c.Get<std::uint64_t>()==5&&N()=="Blue","explicit value kept");
    Expect(c.Get<std::uint32_t>()==2,"struct count");
    Expect(N()=="BaseThing"&&c.Get<std::int32_t>()==-1,"no super is -1");
    Expect(c.Get<std::uint16_t>()==1&&c.Get<std::uint16_t>()==1,"base counts");
    Expect(c.Get<std::uint16_t>()==0&&c.Get<std::uint8_t>()==1&&N()=="Health"&&c.Get<std::uint8_t>()==3,"base prop");
    Expect(N()=="Thing"&&N()=="BaseThing","struct and super names");
    Expect(c.Get<std::uint16_t>()==7,"property count counts array dims (1+3+1+1+1)");
    Expect(c.Get<std::uint16_t>()==5,"serializable count is the record count");
    Expect(c.Get<std::uint16_t>()==0&&c.Get<std::uint8_t>()==1&&N()=="Count"&&c.Get<std::uint8_t>()==2,"Count");
    Expect(c.Get<std::uint16_t>()==1&&c.Get<std::uint8_t>()==3&&N()=="Flags"&&c.Get<std::uint8_t>()==1,"Flags");
    Expect(c.Get<std::uint16_t>()==4,"schema index advances by array dim");
    Expect(c.Get<std::uint8_t>()==1&&N()=="Items"&&c.Get<std::uint8_t>()==8&&c.Get<std::uint8_t>()==9&&N()=="Vector","Items");
    Expect(c.Get<std::uint16_t>()==5&&c.Get<std::uint8_t>()==1&&N()=="Lookup","Lookup");
    Expect(c.Get<std::uint8_t>()==24&&c.Get<std::uint8_t>()==5,"map: key tree first");
    Expect(c.Get<std::uint8_t>()==26&&c.Get<std::uint8_t>()==0&&N()=="EMode","enum: inner tree before enum name");
    Expect(c.Get<std::uint16_t>()==6&&c.Get<std::uint8_t>()==1&&N()=="Mode","Mode");
    Expect(c.Get<std::uint8_t>()==26&&c.Get<std::uint8_t>()==0&&N()=="EMode","Mode type");
    Expect(c.at==b.size(),"no trailing bytes");
}

inline std::filesystem::path FixturePath(){
    namespace fs=std::filesystem;
    const fs::path rel=fs::path("tests")/"fixtures"/"usmap-sample.usmap";
    std::vector<fs::path> c;
    c.push_back(fs::absolute(fs::path(__FILE__)).parent_path()/"fixtures"/"usmap-sample.usmap");
    for(fs::path p=fs::current_path();;p=p.parent_path()){c.push_back(p/rel);if(p==p.root_path()||!p.has_parent_path())break;}
    for(auto& p:c)if(fs::exists(p.parent_path()))return p;
    return c.front();
}
inline void GoldenFile(){
    const auto path=FixturePath();
    const auto b=WriteUsmap(SampleEnums(),SampleStructs());
    if(!std::filesystem::exists(path)){
        std::ofstream f(path,std::ios::binary);f.write(reinterpret_cast<const char*>(b.data()),std::streamsize(b.size()));
        Expect(bool(f),"could not write usmap fixture");
        std::cout<<"NOTE: wrote missing usmap fixture "<<path.string()<<"\n";
    }
    std::ifstream f(path,std::ios::binary);std::vector<std::uint8_t> g((std::istreambuf_iterator<char>(f)),std::istreambuf_iterator<char>());
    Expect(g==b,"usmap writer output differs from tests/fixtures/usmap-sample.usmap");
}

// Synthetic process memory: blocks of bytes at fixed addresses, plus a name
// table where id = index.
struct FakeMemory {
    std::map<std::uint64_t,std::vector<std::uint8_t>> blocks;
    std::vector<std::string> names{"None"};
    std::uint32_t Id(const std::string& n){for(std::uint32_t i=0;i<names.size();++i)if(names[i]==n)return i;names.push_back(n);return std::uint32_t(names.size()-1);}
    std::vector<std::uint8_t>& Block(std::uint64_t at,std::size_t size=0x100){auto& b=blocks[at];if(b.size()<size)b.resize(size);return b;}
    template<class T> void Put(std::uint64_t at,T v){
        for(auto& [base,b]:blocks)if(at>=base&&at+sizeof(T)<=base+b.size()){std::memcpy(b.data()+(at-base),&v,sizeof(T));return;}
        throw std::runtime_error("fake write outside blocks");
    }
    bool Read(std::uint64_t at,void* out,std::size_t n) const {
        auto it=blocks.upper_bound(at);
        if(it==blocks.begin())return false;
        --it;
        if(at+n>it->first+it->second.size())return false;
        std::memcpy(out,it->second.data()+(at-it->first),n);return true;
    }
    std::string Name(std::uint32_t id) const {return id<names.size()?names[id]:std::string{};}
};

inline void WalkerReadsTypes(){
    FakeMemory m;
    std::uint64_t next=0x100000;
    auto alloc=[&](std::size_t size=0x100){const auto a=next;next+=0x1000;m.Block(a,size);return a;};
    auto object=[&](const std::string& name){const auto a=alloc();m.Put<std::uint32_t>(a+0x18,m.Id(name));return a;};
    std::unordered_map<std::string,std::uint64_t> fieldClasses;
    auto fieldClass=[&](const std::string& name){
        if(auto it=fieldClasses.find(name);it!=fieldClasses.end())return it->second;
        const auto a=alloc();m.Put<std::uint32_t>(a,m.Id(name));fieldClasses[name]=a;return a;
    };
    auto prop=[&](const std::string& cls,const std::string& name,std::int32_t dim=1){
        const auto a=alloc();m.Put<std::uint64_t>(a+0x08,fieldClass(cls));m.Put<std::uint32_t>(a+0x20,m.Id(name));
        m.Put<std::int32_t>(a+0x30,dim);return a;
    };
    const auto vector=object("Vector"),emode=object("EMode"),eteam=object("ETeam");
    const auto base=object("BaseThing");
    const auto thing=object("Thing");
    m.Put<std::uint64_t>(thing+0x40,base);
    const auto pCount=prop("IntProperty","Count");
    const auto pFlags=prop("BoolProperty","Flags",3);
    const auto pItems=prop("ArrayProperty","Items");
    const auto pItemsInner=prop("StructProperty","Items");m.Put<std::uint64_t>(pItemsInner+0x70,vector);
    m.Put<std::uint64_t>(pItems+0x70,pItemsInner);
    const auto pLookup=prop("MapProperty","Lookup");
    const auto pKey=prop("NameProperty","Lookup_Key"),pValue=prop("EnumProperty","Lookup_Value");
    const auto pUnder=prop("ByteProperty","UnderlyingType");
    m.Put<std::uint64_t>(pValue+0x70,pUnder);m.Put<std::uint64_t>(pValue+0x78,emode);
    m.Put<std::uint64_t>(pLookup+0x70,pKey);m.Put<std::uint64_t>(pLookup+0x78,pValue);
    const auto pTeam=prop("ByteProperty","Team");m.Put<std::uint64_t>(pTeam+0x70,eteam);
    const auto pWeird=prop("WeirdProperty","Odd");
    const auto pBadArray=prop("ArrayProperty","Broken");m.Put<std::uint64_t>(pBadArray+0x70,vector); // inner is not an FProperty
    const std::uint64_t chain[]={pCount,pFlags,pItems,pLookup,pTeam,pWeird,pBadArray};
    m.Put<std::uint64_t>(thing+0x50,chain[0]);
    for(std::size_t i=0;i+1<std::size(chain);++i)m.Put<std::uint64_t>(chain[i]+0x18,chain[i+1]);

    UsmapWalker w([&](std::uint64_t a,void* o,std::size_t n){return m.Read(a,o,n);},[&](std::uint32_t id){return m.Name(id);});
    const auto s=w.ReadStruct(thing);
    Expect(s&&s->name=="Thing"&&s->super=="BaseThing","struct and super");
    Expect(s->properties.size()==7,"all seven properties");
    const auto& p=s->properties;
    Expect(p[0].name=="Count"&&p[0].type.type==Type::Int,"int");
    Expect(p[1].arrayDim==3&&p[1].type.type==Type::Bool,"bool[3]");
    Expect(p[2].type.type==Type::Array&&p[2].type.inner.at(0).type==Type::Struct&&p[2].type.inner[0].structName=="Vector","array of Vector");
    Expect(p[3].type.type==Type::Map&&p[3].type.inner.at(0).type==Type::Name&&p[3].type.inner.at(1).type==Type::Enum
           &&p[3].type.inner[1].enumName=="EMode"&&p[3].type.inner[1].inner.at(0).type==Type::Byte,"map name->EMode");
    Expect(p[4].type.type==Type::Enum&&p[4].type.enumName=="ETeam"&&p[4].type.inner.at(0).type==Type::Byte,"enum-as-byte becomes EnumProperty");
    Expect(p[5].type.type==Type::Unknown&&w.stats.unknownTypes["WeirdProperty"]==1,"unknown type counted");
    Expect(p[6].type.type==Type::Unknown&&w.stats.badLinks==1,"array inner that is not a property is a bad link");
    const auto b=w.ReadStruct(base);
    Expect(b&&b->super.empty()&&b->properties.empty(),"base: no super, no own properties");

    // A looping chain stops instead of hanging.
    m.Put<std::uint64_t>(pBadArray+0x18,pCount);
    const auto looped=w.ReadStruct(thing);
    Expect(looped&&looped->properties.size()==7&&w.stats.truncatedChains==1,"looped chain stops");

    // UEnum::Names lives at 0x40 here; detection finds it among the candidates.
    auto names=[&](std::uint64_t e,std::vector<std::pair<std::string,std::int64_t>> entries){
        const auto data=alloc(entries.size()*16);
        for(std::size_t i=0;i<entries.size();++i){m.Put<std::uint32_t>(data+i*16,m.Id(entries[i].first));m.Put<std::int64_t>(data+i*16+8,entries[i].second);}
        m.Put<std::uint64_t>(e+0x40,data);m.Put<std::int32_t>(e+0x48,std::int32_t(entries.size()));m.Put<std::int32_t>(e+0x4C,std::int32_t(entries.size()));
    };
    names(emode,{{"EMode::Idle",0},{"EMode::Busy",1},{"EMode::EMode_MAX",2}});
    names(eteam,{{"ETeam::Red",0},{"ETeam::Blue",5}});
    Expect(w.DetectEnumNames({emode,eteam})==0x40,"enum names offset detected");
    const auto e=w.ReadEnum(emode);
    Expect(e&&e->name=="EMode"&&e->entries.size()==3&&e->entries[1].first=="EMode::Busy"&&e->entries[1].second==1,"enum read");
    Expect(!w.ReadEnum(thing),"a struct does not read as an enum");
}

inline void ClassFilters(){
    Expect(IsStructClass("Class")&&IsStructClass("BlueprintGeneratedClass")&&IsStructClass("ScriptStruct")&&IsStructClass("UserDefinedStruct"),"struct classes");
    Expect(!IsStructClass("Function")&&!IsStructClass("DelegateFunction")&&!IsStructClass("Enum")&&!IsStructClass("Package"),"non-struct classes");
    Expect(IsEnumClass("Enum")&&IsEnumClass("UserDefinedEnum")&&!IsEnumClass("ScriptStruct"),"enum classes");
    Expect(StripEnumPrefix("A::B::C")=="C"&&StripEnumPrefix("Plain")=="Plain","prefix strip");
    Expect(TypeFromClassName("ObjectPtrProperty")==Type::Object&&TypeFromClassName("Nope")==Type::Unknown,"type names");
}

inline void UsmapChecks(){
    WriterLayout();GoldenFile();WalkerReadsTypes();ClassFilters();
    std::cout<<"PASS: usmap export checks\n";
}
}  // namespace OptimizationTests::UsmapTests
