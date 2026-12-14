#pragma once
// .usmap (unversioned property mappings) export, for MapBake/CUE4Parse.
//
// The game's IoStore packages are cooked with unversioned properties: a
// package stores property values by schema index only, so a reader needs each
// class/struct's property list and types. This header turns the live game's
// reflection data into that list and writes it in the format CUE4Parse's
// UsmapParser reads.
//
// Two parts, both free of DMA so they are unit-testable:
//   - WriteUsmap: model -> bytes. Version 4 (ExplicitEnumValues), no
//     versioning block, no compression. Layout (little-endian):
//       u16 0x30C4, u8 version, i32 hasVersioning=0, u8 compression=0,
//       u32 size, u32 size, then: u32 nameCount, names (u16 len + UTF-8),
//       u32 enumCount, enums (i32 name, u16 count, {u64 value, i32 name}...),
//       u32 structCount, structs (i32 name, i32 super or -1, u16 propCount,
//       u16 serializableCount, {u16 schemaIndex, u8 arrayDim, i32 name,
//       type tree}...). Type tree: u8 type; EnumProperty -> inner tree then
//       i32 enum name; StructProperty -> i32 struct name; Array/Set/Optional
//       -> inner tree; Map -> key tree, value tree.
//   - UsmapWalker: reads UStruct/UEnum/FProperty through a read callback and
//     a name callback. Reads only; the caller decides where bytes come from.
//
// Field offsets are the stock UE 5.4+ FField/FProperty layout that Dumper.h
// already uses on this build (FField Next 0x18, Name 0x20; FProperty ArrayDim
// 0x30, size 0x70, so subclass fields start at 0x70). UEnum::Names is
// auto-detected because UEnum's layout was never verified on this build.
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Wardogs::Usmap {

// EPropertyType as CUE4Parse reads it (one byte).
enum class Type : std::uint8_t {
    Byte=0, Bool=1, Int=2, Float=3, Object=4, Name=5, Delegate=6, Double=7,
    Array=8, Struct=9, Str=10, Text=11, Interface=12, MulticastDelegate=13,
    WeakObject=14, LazyObject=15, AssetObject=16, SoftObject=17,
    UInt64=18, UInt32=19, UInt16=20, Int64=21, Int16=22, Int8=23,
    Map=24, Set=25, Enum=26, FieldPath=27, Optional=28, Utf8Str=29, AnsiStr=30,
    Class=31, MulticastInlineDelegate=32, SoftClass=33,
    Unknown=0xFF,
};

struct PropType {
    Type type=Type::Unknown;
    std::string structName;  // StructProperty
    std::string enumName;    // EnumProperty
    std::vector<PropType> inner;  // Enum: underlying; Array/Set/Optional: element; Map: key, value
};
struct Property {
    std::string name;
    int arrayDim=1;
    PropType type;
};
struct Struct {
    std::string name, super;  // super empty = none
    std::vector<Property> properties;
};
struct Enum {
    std::string name;
    std::vector<std::pair<std::string,std::int64_t>> entries;
};

// FFieldClass name -> usmap type. Transitional UE5 names map to their modern
// equivalents; anything else is Unknown (counted by the walker).
inline Type TypeFromClassName(std::string_view n) {
    static const std::unordered_map<std::string_view,Type> table{
        {"ByteProperty",Type::Byte},{"BoolProperty",Type::Bool},{"IntProperty",Type::Int},
        {"FloatProperty",Type::Float},{"ObjectProperty",Type::Object},{"ObjectPtrProperty",Type::Object},
        {"NameProperty",Type::Name},{"DelegateProperty",Type::Delegate},{"DoubleProperty",Type::Double},
        {"ArrayProperty",Type::Array},{"StructProperty",Type::Struct},{"StrProperty",Type::Str},
        {"TextProperty",Type::Text},{"InterfaceProperty",Type::Interface},
        {"MulticastDelegateProperty",Type::MulticastDelegate},
        {"MulticastSparseDelegateProperty",Type::MulticastDelegate},
        {"MulticastInlineDelegateProperty",Type::MulticastInlineDelegate},
        {"WeakObjectProperty",Type::WeakObject},{"LazyObjectProperty",Type::LazyObject},
        {"SoftObjectProperty",Type::SoftObject},{"SoftClassProperty",Type::SoftClass},
        {"ClassProperty",Type::Class},{"ClassPtrProperty",Type::Class},
        {"UInt64Property",Type::UInt64},{"UInt32Property",Type::UInt32},{"UInt16Property",Type::UInt16},
        {"Int64Property",Type::Int64},{"Int16Property",Type::Int16},{"Int8Property",Type::Int8},
        {"MapProperty",Type::Map},{"SetProperty",Type::Set},{"EnumProperty",Type::Enum},
        {"FieldPathProperty",Type::FieldPath},{"OptionalProperty",Type::Optional},
        {"Utf8StrProperty",Type::Utf8Str},{"AnsiStrProperty",Type::AnsiStr},
    };
    const auto it=table.find(n);
    return it==table.end()?Type::Unknown:it->second;
}

// "EFoo::Bar" -> "Bar". CUE4Parse rebuilds "EnumName::Value" itself when it
// reads an enum value, so entries are written without the prefix.
inline std::string StripEnumPrefix(std::string_view n) {
    const auto at=n.rfind("::");
    return std::string(at==std::string_view::npos?n:n.substr(at+2));
}

// ---------------------------------------------------------------- writer --

inline constexpr std::uint16_t Magic=0x30C4;
inline constexpr std::uint8_t Version=4;  // ExplicitEnumValues

class Writer {
    std::vector<std::string> names_;
    std::unordered_map<std::string,std::int32_t> index_;
    std::vector<std::uint8_t> body_;
public:
    std::int32_t NameIndex(const std::string& n) {
        if(auto it=index_.find(n);it!=index_.end())return it->second;
        const auto i=std::int32_t(names_.size());
        names_.push_back(n);index_.emplace(n,i);
        return i;
    }
    template<class T> static void Put(std::vector<std::uint8_t>& out,T v) {
        std::uint8_t b[sizeof(T)];std::memcpy(b,&v,sizeof(T));out.insert(out.end(),b,b+sizeof(T));
    }
    void Type(const PropType& t,std::vector<std::uint8_t>& out) {
        Put<std::uint8_t>(out,std::uint8_t(t.type));
        switch(t.type) {
        case Usmap::Type::Enum:
            Type(t.inner.empty()?PropType{Usmap::Type::Byte}:t.inner[0],out);
            Put<std::int32_t>(out,NameIndex(t.enumName));
            break;
        case Usmap::Type::Struct:
            Put<std::int32_t>(out,NameIndex(t.structName));
            break;
        case Usmap::Type::Array: case Usmap::Type::Set: case Usmap::Type::Optional:
            Type(t.inner.empty()?PropType{}:t.inner[0],out);
            break;
        case Usmap::Type::Map:
            Type(t.inner.size()>0?t.inner[0]:PropType{},out);
            Type(t.inner.size()>1?t.inner[1]:PropType{},out);
            break;
        default: break;
        }
    }
    std::vector<std::uint8_t> Write(const std::vector<Enum>& enums,const std::vector<Struct>& structs) {
        std::vector<std::uint8_t> sections;
        Put<std::uint32_t>(sections,std::uint32_t(enums.size()));
        for(const auto& e:enums) {
            Put<std::int32_t>(sections,NameIndex(e.name));
            const auto count=std::min<std::size_t>(e.entries.size(),0xFFFF);
            Put<std::uint16_t>(sections,std::uint16_t(count));
            for(std::size_t i=0;i<count;++i) {
                Put<std::uint64_t>(sections,std::uint64_t(e.entries[i].second));
                Put<std::int32_t>(sections,NameIndex(StripEnumPrefix(e.entries[i].first)));
            }
        }
        Put<std::uint32_t>(sections,std::uint32_t(structs.size()));
        for(const auto& s:structs) {
            Put<std::int32_t>(sections,NameIndex(s.name));
            Put<std::int32_t>(sections,s.super.empty()?-1:NameIndex(s.super));
            std::size_t total=0;
            for(const auto& p:s.properties)total+=std::size_t(std::clamp(p.arrayDim,1,255));
            const auto serializable=std::min<std::size_t>(s.properties.size(),0xFFFF);
            Put<std::uint16_t>(sections,std::uint16_t(std::min<std::size_t>(total,0xFFFF)));
            Put<std::uint16_t>(sections,std::uint16_t(serializable));
            std::size_t schema=0;
            for(std::size_t i=0;i<serializable;++i) {
                const auto& p=s.properties[i];
                const int dim=std::clamp(p.arrayDim,1,255);
                Put<std::uint16_t>(sections,std::uint16_t(std::min<std::size_t>(schema,0xFFFF)));
                Put<std::uint8_t>(sections,std::uint8_t(dim));
                Put<std::int32_t>(sections,NameIndex(p.name));
                Type(p.type,sections);
                schema+=std::size_t(dim);
            }
        }
        std::vector<std::uint8_t> data;
        Put<std::uint32_t>(data,std::uint32_t(names_.size()));
        for(const auto& n:names_) {
            const auto len=std::min<std::size_t>(n.size(),0xFFFF);
            Put<std::uint16_t>(data,std::uint16_t(len));
            data.insert(data.end(),n.begin(),n.begin()+std::ptrdiff_t(len));
        }
        data.insert(data.end(),sections.begin(),sections.end());
        std::vector<std::uint8_t> out;
        Put<std::uint16_t>(out,Magic);
        Put<std::uint8_t>(out,Version);
        Put<std::int32_t>(out,0);   // hasVersioning (FArchive bool = int32)
        Put<std::uint8_t>(out,0);   // compression: None
        Put<std::uint32_t>(out,std::uint32_t(data.size()));
        Put<std::uint32_t>(out,std::uint32_t(data.size()));
        out.insert(out.end(),data.begin(),data.end());
        return out;
    }
};
inline std::vector<std::uint8_t> WriteUsmap(const std::vector<Enum>& enums,const std::vector<Struct>& structs) {
    return Writer{}.Write(enums,structs);
}

// ---------------------------------------------------------------- walker --

namespace Layout {
    inline constexpr std::uint64_t ObjectClass=0x10, ObjectName=0x18;
    inline constexpr std::uint64_t StructSuper=0x40, StructChildProperties=0x50;
    inline constexpr std::uint64_t FieldClass=0x08, FieldNext=0x18, FieldName=0x20;
    inline constexpr std::uint64_t FieldClassName=0x00;
    inline constexpr std::uint64_t PropertyArrayDim=0x30;
    inline constexpr std::uint64_t PropertyFirst=0x70, PropertySecond=0x78;
    // UEnum::Names (TArray<TPair<FName,int64>>) candidates, most likely first.
    inline constexpr std::uint64_t EnumNamesCandidates[]={0x40,0x48,0x38,0x50,0x58,0x60,0x30};
    inline constexpr std::uint64_t EnumEntrySize=0x10;
}

struct WalkStats {
    int properties=0, badLinks=0, truncatedChains=0;
    std::map<std::string,int> unknownTypes;  // FFieldClass name -> count
};

inline bool ValidPointer(std::uint64_t p){return p>=0x10000&&p<0x0000800000000000ULL;}

class UsmapWalker {
public:
    using ReadFn=std::function<bool(std::uint64_t,void*,std::size_t)>;
    using NameFn=std::function<std::string(std::uint32_t)>;
private:
    ReadFn read_;
    NameFn name_;
    std::unordered_map<std::uint64_t,std::string> fieldClassNames_;
    std::uint64_t enumNames_=0;
    template<class T> bool Read(std::uint64_t a,T& v){return ValidPointer(a)&&read_(a,&v,sizeof(T));}
    std::uint64_t Ptr(std::uint64_t a){std::uint64_t p{};return Read(a,p)&&ValidPointer(p)?p:0;}
    std::string FieldClassName(std::uint64_t field) {
        const auto klass=Ptr(field+Layout::FieldClass);
        if(!klass)return {};
        if(auto it=fieldClassNames_.find(klass);it!=fieldClassNames_.end())return it->second;
        std::uint32_t id{};
        std::string n=Read(klass+Layout::FieldClassName,id)?name_(id):std::string{};
        if(!n.empty())fieldClassNames_.emplace(klass,n);
        return n;
    }
    // A nested FProperty (array inner, map key...) must itself look like one.
    bool LooksLikeProperty(std::uint64_t p) {
        const auto n=FieldClassName(p);
        return n.size()>8&&n.ends_with("Property");
    }
public:
    WalkStats stats;
    UsmapWalker(ReadFn read,NameFn name):read_(std::move(read)),name_(std::move(name)){}

    std::string ObjectName(std::uint64_t object) {
        std::uint32_t id{};
        return ValidPointer(object)&&Read(object+Layout::ObjectName,id)?name_(id):std::string{};
    }

    PropType ReadType(std::uint64_t prop,int depth=0) {
        PropType t;
        if(depth>8)return t;
        const auto cls=FieldClassName(prop);
        t.type=TypeFromClassName(cls);
        auto nested=[&](std::uint64_t at)->std::optional<PropType>{
            const auto p=Ptr(prop+at);
            if(!p||!LooksLikeProperty(p)){++stats.badLinks;return std::nullopt;}
            return ReadType(p,depth+1);
        };
        switch(t.type) {
        case Type::Unknown:
            ++stats.unknownTypes[cls.empty()?std::string("<unreadable>"):cls];
            break;
        case Type::Byte: {
            // TEnumAsByte: FByteProperty::Enum. Written as EnumProperty over a
            // byte, which is how CUE4Parse expects enum-typed bytes.
            const auto e=Ptr(prop+Layout::PropertyFirst);
            if(e) {
                auto en=ObjectName(e);
                if(!en.empty()){t.type=Type::Enum;t.enumName=std::move(en);t.inner.push_back(PropType{Type::Byte});}
            }
            break;
        }
        case Type::Enum: {
            auto under=nested(Layout::PropertyFirst);
            auto en=ObjectName(Ptr(prop+Layout::PropertySecond));
            if(!under||en.empty()){if(under&&en.empty())++stats.badLinks;t.type=Type::Unknown;break;}
            t.inner.push_back(std::move(*under));t.enumName=std::move(en);
            break;
        }
        case Type::Struct: {
            auto sn=ObjectName(Ptr(prop+Layout::PropertyFirst));
            if(sn.empty()){++stats.badLinks;t.type=Type::Unknown;break;}
            t.structName=std::move(sn);
            break;
        }
        case Type::Array: case Type::Set: case Type::Optional: {
            auto inner=nested(Layout::PropertyFirst);
            if(!inner){t.type=Type::Unknown;break;}
            t.inner.push_back(std::move(*inner));
            break;
        }
        case Type::Map: {
            auto key=nested(Layout::PropertyFirst);
            auto value=nested(Layout::PropertySecond);
            if(!key||!value){t.type=Type::Unknown;break;}
            t.inner.push_back(std::move(*key));t.inner.push_back(std::move(*value));
            break;
        }
        default: break;
        }
        return t;
    }

    // The struct's own properties (not inherited) plus its super's name.
    std::optional<Struct> ReadStruct(std::uint64_t address) {
        Struct s;
        s.name=ObjectName(address);
        if(s.name.empty())return std::nullopt;
        if(const auto super=Ptr(address+Layout::StructSuper))s.super=ObjectName(super);
        std::unordered_set<std::uint64_t> seen;
        for(auto field=Ptr(address+Layout::StructChildProperties);field;) {
            if(!seen.insert(field).second||seen.size()>4096){++stats.truncatedChains;break;}
            std::uint32_t nameId{};std::int32_t dim{};
            if(!Read(field+Layout::FieldName,nameId)||!Read(field+Layout::PropertyArrayDim,dim)){++stats.truncatedChains;break;}
            Property p;
            p.name=name_(nameId);
            if(p.name.empty()||dim<1||dim>4096){++stats.truncatedChains;break;}
            p.arrayDim=dim;
            p.type=ReadType(field);
            s.properties.push_back(std::move(p));
            ++stats.properties;
            field=Ptr(field+Layout::FieldNext);
        }
        return s;
    }

    // Read one UEnum's TArray<TPair<FName,int64>> at `namesOffset`. Rejects
    // anything that doesn't look like a name/value table.
    std::optional<Enum> ReadEnumAt(std::uint64_t address,std::uint64_t namesOffset) {
        struct {std::uint64_t data;std::int32_t count,capacity;} arr{};
        if(!Read(address+namesOffset,arr)||!ValidPointer(arr.data)||arr.count<=0||arr.count>0xFFFF||arr.capacity<arr.count)
            return std::nullopt;
        Enum e;
        e.name=ObjectName(address);
        if(e.name.empty())return std::nullopt;
        std::vector<std::uint8_t> buf(std::size_t(arr.count)*Layout::EnumEntrySize);
        if(!read_(arr.data,buf.data(),buf.size()))return std::nullopt;
        for(std::int32_t i=0;i<arr.count;++i) {
            std::uint32_t id;std::int64_t value;
            std::memcpy(&id,buf.data()+std::size_t(i)*Layout::EnumEntrySize,4);
            std::memcpy(&value,buf.data()+std::size_t(i)*Layout::EnumEntrySize+8,8);
            auto n=name_(id);
            if(n.empty())return std::nullopt;
            e.entries.emplace_back(std::move(n),value);
        }
        return e;
    }
    // Pick the UEnum::Names offset that decodes the most of the sample, where
    // a decode also has to carry the enum's own "Name::" prefix on at least
    // one entry for namespaced enums, or plausible values otherwise. Returns
    // 0 when nothing decodes.
    std::uint64_t DetectEnumNames(const std::vector<std::uint64_t>& sample) {
        std::uint64_t best=0;int bestScore=0;
        for(const auto offset:Layout::EnumNamesCandidates) {
            int score=0;
            for(const auto e:sample) {
                const auto got=ReadEnumAt(e,offset);
                if(!got)continue;
                bool prefixed=false,plausible=true;
                for(const auto& [n,v]:got->entries) {
                    if(n.starts_with(got->name+"::"))prefixed=true;
                    if(v<-(std::int64_t(1)<<40)||v>(std::int64_t(1)<<40))plausible=false;
                }
                if(plausible)score+=prefixed?2:1;
            }
            if(score>bestScore){bestScore=score;best=offset;}
        }
        enumNames_=best;
        return best;
    }
    std::uint64_t EnumNamesOffset() const {return enumNames_;}
    void SetEnumNamesOffset(std::uint64_t o){enumNames_=o;}
    std::optional<Enum> ReadEnum(std::uint64_t address) {
        return enumNames_?ReadEnumAt(address,enumNames_):std::nullopt;
    }
};

// Which reflected classes are UStructs to export, and which are UEnums.
// Functions (Function, DelegateFunction, SparseDelegateFunction) carry
// parameters, not serialized properties, and are skipped.
inline bool IsStructClass(std::string_view klass) {
    if(klass.ends_with("Function"))return false;
    return klass=="ScriptStruct"||klass=="UserDefinedStruct"||klass.ends_with("Class");
}
inline bool IsEnumClass(std::string_view klass) {
    return klass=="Enum"||klass=="UserDefinedEnum";
}

}  // namespace Wardogs::Usmap
