using CUE4Parse.FileProvider;
using CUE4Parse.MappingsProvider;
using CUE4Parse.UE4.Assets.Exports;
using CUE4Parse.UE4.Assets.Objects;
using CUE4Parse.UE4.Assets.Objects.Properties;
using CUE4Parse.UE4.Objects.Core.Math;
using CUE4Parse.UE4.Objects.UObject;

namespace MapBake;

// Most member names in this game's reflection data are obfuscated (`_aaab...`)
// and change with the build, so readers cannot ask for "SectionBaseX" by name.
// The mappings keep each struct's members in declaration order with their
// types, and that order matches the stock engine headers. Schema finds a
// member by its type and position instead, e.g. "the first int of
// LandscapeComponent".
internal sealed class Schema
{
    private readonly TypeMappings _m;
    public Schema(DefaultFileProvider p) =>
        _m = p.MappingsContainer?.MappingsForGame ?? throw new InvalidOperationException("mappings are required");

    public bool Has(string structName) => _m.Types.ContainsKey(structName);

    // Own members of `structName` (not inherited) that match, in declaration order.
    public List<string> Names(string structName, Func<PropertyType, bool> match)
    {
        if (!_m.Types.TryGetValue(structName, out var s)) return [];
        return s.Properties.OrderBy(kv => kv.Key).Where(kv => match(kv.Value.MappingType)).Select(kv => kv.Value.Name).ToList();
    }

    public string? Name(string structName, Func<PropertyType, bool> match, int nth = 0)
    {
        var names = Names(structName, match);
        return nth < names.Count ? names[nth] : null;
    }

    public static bool IsInt(PropertyType t) => t.Type == "IntProperty";
    public static bool IsObject(PropertyType t) => t.Type == "ObjectProperty";
    public static Func<PropertyType, bool> IsStruct(string name) => t => t.Type == "StructProperty" && t.StructType == name;
    public static Func<PropertyType, bool> IsEnum(string name) => t => t.EnumName == name;
    public static Func<PropertyType, bool> IsArrayOfStruct(string name) =>
        t => t.Type == "ArrayProperty" && t.InnerType is { Type: "StructProperty" } i && i.StructType == name;
    public static Func<PropertyType, bool> IsArrayOf(string innerType) =>
        t => t.Type == "ArrayProperty" && t.InnerType?.Type == innerType;
}

// Property lookups on loaded objects and fallback structs. An object stores
// only what differs from its template (a Blueprint's component template, say),
// so Find walks the template chain.
internal static class Props
{
    public static object? Own(IPropertyHolder holder, string? name)
    {
        if (name == null) return null;
        foreach (var tag in holder.Properties)
            if (tag.Name.Text == name) return tag.Tag?.GenericValue;
        return null;
    }

    public static object? Find(UObject? o, string? name)
    {
        for (int guard = 0; o != null && guard < 8; guard++)
        {
            var v = Own(o, name);
            if (v != null) return v;
            o = Parent(o);
        }
        return null;
    }

    public static UObject? Parent(UObject o)
    {
        try { return o.Template?.Load<UObject>(); }
        catch { return null; }
    }

    public static FStructFallback? Struct(object? v) => (v as FScriptStruct)?.StructType as FStructFallback;
    public static T? Native<T>(object? v) where T : struct => (v as FScriptStruct)?.StructType is T t ? t : null;
    public static List<FPropertyTagType> Array(object? v) => (v as UScriptArray)?.Properties ?? [];
    public static string? Text(object? v) => v switch { FName n => n.Text, string s => s, null => null, _ => v.ToString() };
    public static double Number(object? v, double fallback = 0) => v switch
    {
        int i => i, float f => f, double d => d, long l => l, uint u => u, byte b => b, short s => s, ushort us => us, _ => fallback,
    };
    public static FVector Vector(object? v, FVector fallback) => Native<FVector>(v) ?? fallback;
}
