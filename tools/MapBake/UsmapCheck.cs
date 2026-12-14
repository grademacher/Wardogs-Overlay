using CUE4Parse.MappingsProvider;
using CUE4Parse.MappingsProvider.Usmap;

namespace MapBake;

// `MapBake usmapcheck --usmap <file> [--show <Name,Name,...>]`: load a .usmap
// with CUE4Parse's own parser (as the bake will) and print its counts and the
// named structs/enums. Checks a file written by `WardogsTools --dump-usmap`
// before any keyed run. Needs no game files.
internal static class UsmapCheck
{
    public static int Run(Dictionary<string, string> opts)
    {
        if (!opts.TryGetValue("usmap", out var path) || !File.Exists(path))
        {
            Console.WriteLine("--usmap <file> is required");
            return 2;
        }
        TypeMappings mappings;
        try
        {
            mappings = new FileUsmapTypeMappingsProvider(path).MappingsForGame
                       ?? throw new InvalidDataException("no mappings parsed");
        }
        catch (Exception e)
        {
            Console.WriteLine($"FAIL: CUE4Parse could not parse {path}: {e.Message}");
            return 1;
        }
        int props = mappings.Types.Values.Sum(s => s.PropertyCount);
        Console.WriteLine($"OK: {path}: {mappings.Types.Count} structs ({props} schema slots), {mappings.Enums.Count} enums");

        var show = opts.GetValueOrDefault("show", "Thing,BaseThing,EMode,ETeam,Vector,StaticMeshComponent,ECollisionChannel");
        foreach (var name in show.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries))
        {
            if (mappings.Types.TryGetValue(name, out var s))
            {
                Console.WriteLine($"struct {s.Name} : {s.SuperType ?? "-"}  ({s.PropertyCount} slots)");
                foreach (var (index, p) in s.Properties.OrderBy(kv => kv.Key))
                    Console.WriteLine($"  [{index}] {p.Name}  {Describe(p.MappingType)}  (array size {p.ArraySize})");
            }
            else if (mappings.Enums.TryGetValue(name, out var e))
            {
                Console.WriteLine($"enum {name}: " + string.Join(", ", e.OrderBy(kv => kv.Key).Select(kv => $"{kv.Value}={kv.Key}")));
            }
            else Console.WriteLine($"{name}: not present");
        }
        return 0;
    }

    private static string Describe(PropertyType t)
    {
        var s = t.Type;
        if (t.StructType != null) s += $"<{t.StructType}>";
        if (t.EnumName != null) s += $"<{t.EnumName}>";
        if (t.InnerType != null) s += $"[{Describe(t.InnerType)}]";
        if (t.ValueType != null) s += $"->[{Describe(t.ValueType)}]";
        return s;
    }
}
