using CUE4Parse.Compression;
using CUE4Parse.Encryption.Aes;
using CUE4Parse.FileProvider;
using CUE4Parse.MappingsProvider.Usmap;
using CUE4Parse.UE4.Objects.Core.Misc;
using CUE4Parse.UE4.Versions;

namespace MapBake;

// Step 5/6: dump one World Partition cell (or any package) once the gates are open.
// Needs --aes <hex> (main key, zero GUID), --oodle <path to oo2core DLL>, and, for
// tagged properties in unversioned packages, --usmap <mappings file>. Without the
// key it reports the gate and exits; it never downloads anything.
internal static class CellDump
{
    public static int Run(string game, EGame ver, Dictionary<string, string> opts)
    {
        if (!opts.TryGetValue("aes", out var aes) || aes.Length == 0)
        {
            Console.WriteLine("GATE: every content container (all pakchunk*.utoc/.pak except global and pakchunk10optional.utoc) is AES-encrypted with the main key (GUID 0).");
            Console.WriteLine("      Cell, mesh and buildable dumps need --aes <0x...64 hex>. Not attempted.");
            return 3;
        }
        if (!opts.TryGetValue("oodle", out var oodle) || !File.Exists(oodle))
        {
            Console.WriteLine("GATE: package blocks are Oodle-compressed and the game ships no oo2core DLL. Pass --oodle <path>. Not attempted.");
            return 3;
        }
        OodleHelper.Initialize(oodle);
        var p = new DefaultFileProvider(game, SearchOption.AllDirectories, new VersionContainer(ver), StringComparer.OrdinalIgnoreCase);
        p.Initialize();
        p.SubmitKey(new FGuid(), new FAesKey(aes));
        if (opts.TryGetValue("usmap", out var usmap) && File.Exists(usmap))
            p.MappingsContainer = new FileUsmapTypeMappingsProvider(usmap);
        p.PostMount();

        string world = opts.GetValueOrDefault("world", "NorthAmerica");
        string cellArg = opts.GetValueOrDefault("cell", "0");
        var cells = p.Files.Keys.Where(k => k.Contains($"/Maps/Worlds/{world}/{world}/_Generated_/", StringComparison.OrdinalIgnoreCase) && k.EndsWith(".umap"))
            .OrderBy(k => k).ToList();
        Console.WriteLine($"{world}: {cells.Count} generated cell packages");
        string path = int.TryParse(cellArg, out var n) ? cells[Math.Clamp(n, 0, Math.Max(0, cells.Count - 1))] : cellArg;
        Console.WriteLine($"package {path}");
        var pkg = p.LoadPackage(path);
        foreach (var e in pkg.GetExports())
        {
            Console.WriteLine($"  {e.ExportType} {e.Name} outer={e.Outer?.Name}");
            if (!e.ExportType.Contains("Component") && !e.ExportType.Contains("BodySetup")) continue;
            foreach (var prop in e.Properties)
                Console.WriteLine($"      {prop.Name} = {prop.Tag?.GenericValue}");
        }
        return 0;
    }
}
