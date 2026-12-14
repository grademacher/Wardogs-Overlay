using System.Text;
using CUE4Parse.FileProvider;
using CUE4Parse.UE4.IO.Objects;
using CUE4Parse.UE4.Versions;

namespace MapBake;

// Step 3 listing that works with or without the AES key: CUE4Parse's view of the
// containers, plus package-id probes against the raw .utoc chunk tables (chunk ids
// are plain CityHash64 values of the lower-cased package name, outside the
// encrypted blocks and directory index).
internal static class Spike
{
    public static readonly string[] Worlds = { "NorthAmerica", "Russia", "Europe" };

    public static void List(string game, EGame ver)
    {
        var paks = Path.Combine(game, "Wardogs", "Content", "Paks");
        Console.WriteLine($"== CUE4Parse view (EGame {ver})");
        var p = new DefaultFileProvider(game, SearchOption.AllDirectories, new VersionContainer(ver), StringComparer.OrdinalIgnoreCase);
        p.Initialize();
        foreach (var v in p.UnloadedVfs.OrderBy(v => v.Name))
            Console.WriteLine($"  registered {v.Name,-40} encrypted={v.IsEncrypted} keyGuid={v.EncryptionKeyGuid} encryptedFiles={v.EncryptedFileCount}");
        Console.WriteLine($"  required key guids: {string.Join(", ", p.RequiredKeys)}");
        int mounted = p.Mount();
        Console.WriteLine($"  mounted without a key: {mounted}");
        foreach (var v in p.MountedVfs.OrderBy(v => v.Name))
        {
            Console.WriteLine($"  mounted {v.Name} files={v.FileCount} mountPoint={v.MountPoint}");
            foreach (var f in v.Files.Keys.OrderBy(k => k)) Console.WriteLine($"      {f}");
        }
        var worldFiles = p.Files.Keys.Where(k => k.Contains("/Maps/Worlds/", StringComparison.OrdinalIgnoreCase)).ToList();
        Console.WriteLine($"  listed asset paths under Maps/Worlds: {worldFiles.Count}");

        // Self-check: every package listed in a readable container must hash to a chunk id in it.
        var chunks = ChunkTable.Load(paks);
        foreach (var v in p.MountedVfs)
            foreach (var f in v.Files.Keys.Where(k => k.EndsWith(".uasset") || k.EndsWith(".umap")))
            {
                var pkg = "/" + f[..f.LastIndexOf('.')];
                pkg = pkg.Replace("/Wardogs/Content/", "/Game/", StringComparison.OrdinalIgnoreCase);
                var id = FPackageId.FromName(pkg).id;
                Console.WriteLine($"  hash self-check {pkg} -> 0x{id:X16} found={chunks.ById.ContainsKey(id)}");
            }

        Console.WriteLine("== package-id probes (raw chunk tables)");
        Console.WriteLine($"  chunk ids indexed: {chunks.ById.Count} packages across {chunks.Containers.Count} containers");
        foreach (var w in Worlds)
        {
            foreach (var cand in new[] { $"/Game/Maps/Worlds/{w}/{w}", $"/Game/Maps/Worlds/{w}/{w}_P", $"/Game/Maps/Worlds/{w}/Main", $"/Game/Maps/Worlds/{w}/{w}_Main" })
                Report(chunks, cand);
            int found = 0, minX = int.MaxValue, maxX = int.MinValue, minY = int.MaxValue, maxY = int.MinValue;
            long bytes = 0, maxBytes = 0; string? maxName = null;
            var containers = new Dictionary<string, int>();
            var typeBytes = new Dictionary<string, long>();
            for (int x = -256; x <= 256; x++)
                for (int y = -256; y <= 256; y++)
                {
                    var name = $"/Game/Maps/Worlds/{w}/Landscape/Generated/SM_CustomLandscape_6400_{x}_{y}";
                    if (!chunks.ById.TryGetValue(FPackageId.FromName(name).id, out var list)) continue;
                    found++;
                    minX = Math.Min(minX, x); maxX = Math.Max(maxX, x); minY = Math.Min(minY, y); maxY = Math.Max(maxY, y);
                    long sum = 0;
                    foreach (var c in list)
                    {
                        sum += c.Length;
                        containers[c.Container] = containers.GetValueOrDefault(c.Container) + 1;
                        typeBytes[ChunkTable.TypeName(c.Type)] = typeBytes.GetValueOrDefault(ChunkTable.TypeName(c.Type)) + c.Length;
                    }
                    bytes += sum;
                    if (sum > maxBytes) { maxBytes = sum; maxName = name; }
                }
            Console.WriteLine($"  {w}: SM_CustomLandscape_6400 tiles found={found} x=[{minX},{maxX}] y=[{minY},{maxY}] uncompressedBytes={bytes} avg={(found > 0 ? bytes / found : 0)} largest={maxName} ({maxBytes})");
            Console.WriteLine($"      containers: {string.Join(", ", containers.Select(kv => $"{kv.Key}:{kv.Value}"))}");
            Console.WriteLine($"      by chunk type: {string.Join(", ", typeBytes.Select(kv => $"{kv.Key}={kv.Value}"))}");
        }
        foreach (var c in chunks.Containers)
            Console.WriteLine($"  {c.Key}: {string.Join(", ", c.Value.OrderBy(kv => kv.Key).Select(kv => $"{ChunkTable.TypeName(kv.Key)}={kv.Value.count}/{kv.Value.bytes / 1048576}MiB"))}");
    }

    // Probe a name pattern with optional {x}/{y} placeholders over [-range, range].
    public static void ProbePattern(string game, string pattern, int range)
    {
        var chunks = ChunkTable.Load(Path.Combine(game, "Wardogs", "Content", "Paks"));
        bool grid = pattern.Contains("{x}");
        int lo = grid ? -range : 0, hi = grid ? range : 0;
        int found = 0;
        var containers = new Dictionary<string, int>();
        for (int x = lo; x <= hi; x++)
            for (int y = (pattern.Contains("{y}") ? lo : 0); y <= (pattern.Contains("{y}") ? hi : 0); y++)
            {
                var name = pattern.Replace("{x}", x.ToString()).Replace("{y}", y.ToString());
                if (!chunks.ById.TryGetValue(FPackageId.FromName(name).id, out var list)) continue;
                if (found++ < 5) Console.WriteLine($"  FOUND {name} " + string.Join(" ", list.Select(c => $"[{c.Container} {ChunkTable.TypeName(c.Type)} {c.Length}]")));
                foreach (var c in list) containers[c.Container] = containers.GetValueOrDefault(c.Container) + 1;
            }
        Console.WriteLine($"  {pattern}: found={found} containers={string.Join(",", containers.Select(kv => kv.Key + ":" + kv.Value))}");
    }

    // Script (native) object names from the unencrypted global container.
    public static void ScriptObjects(string game, EGame ver, string filter)
    {
        var utoc = Path.Combine(game, "Wardogs", "Content", "Paks", "global.utoc");
        var reader = new CUE4Parse.UE4.IO.IoStoreReader(utoc, EIoStoreTocReadOptions.Default, new VersionContainer(ver));
        var g = new CUE4Parse.UE4.IO.IoGlobalData(reader);
        Console.WriteLine($"  global names={g.GlobalNameMap.Length} scriptObjects={g.ScriptObjectEntriesMap.Count}");
        string Name(CUE4Parse.UE4.IO.Objects.FScriptObjectEntry e) => g.GlobalNameMap[(int)e.ObjectName.NameIndex].Name ?? "";
        var byIndex = g.ScriptObjectEntriesMap;
        string Full(CUE4Parse.UE4.IO.Objects.FScriptObjectEntry e)
        {
            var s = Name(e);
            var cur = e;
            int guard = 0;
            while (!cur.OuterIndex.IsNull && byIndex.TryGetValue(cur.OuterIndex, out var outer) && guard++ < 8)
            {
                s = Name(outer) + "." + s;
                cur = outer;
            }
            return s;
        }
        var re = new System.Text.RegularExpressions.Regex(filter, System.Text.RegularExpressions.RegexOptions.IgnoreCase);
        var hits = g.ScriptObjectEntriesMap.Values.Select(e => Full(e)).Where(n => re.IsMatch(n)).Distinct().OrderBy(n => n).ToList();
        Console.WriteLine($"  matches for /{filter}/: {hits.Count}");
        foreach (var h in hits) Console.WriteLine("    " + h);
    }

    private static void Report(ChunkTable t, string name)
    {
        var id = FPackageId.FromName(name).id;
        if (t.ById.TryGetValue(id, out var list))
            Console.WriteLine($"  FOUND {name} 0x{id:X16} " + string.Join(" ", list.Select(c => $"[{c.Container} {ChunkTable.TypeName(c.Type)} {c.Length}]")));
        else
            Console.WriteLine($"  absent {name}");
    }
}

internal sealed record Chunk(string Container, byte Type, ushort Index, long Length);

internal sealed class ChunkTable
{
    public Dictionary<ulong, List<Chunk>> ById = new();
    public Dictionary<string, Dictionary<byte, (int count, long bytes)>> Containers = new();

    private static readonly string[] Types = { "Invalid", "ExportBundleData", "BulkData", "OptionalBulkData", "MemoryMappedBulkData", "ScriptObjects", "ContainerHeader", "ExternalFile", "ShaderCodeLibrary", "ShaderCode", "PackageStoreEntry", "DerivedData", "EditorDerivedData", "PackageResource" };
    public static string TypeName(byte t) => t < Types.Length ? Types[t] : $"Type{t}";

    public static ChunkTable Load(string paksDir)
    {
        var t = new ChunkTable();
        foreach (var utoc in Directory.GetFiles(paksDir, "*.utoc").OrderBy(f => f))
        {
            var name = Path.GetFileNameWithoutExtension(utoc).Replace("-WindowsClient", "");
            using var fs = new FileStream(utoc, FileMode.Open, FileAccess.Read, FileShare.Read);
            using var br = new BinaryReader(fs);
            fs.Position = 16 + 4;
            uint headerSize = br.ReadUInt32();
            uint entryCount = br.ReadUInt32();
            fs.Position = headerSize;
            var ids = br.ReadBytes((int)entryCount * 12);
            var ol = br.ReadBytes((int)entryCount * 10);
            var per = new Dictionary<byte, (int, long)>();
            for (int i = 0; i < entryCount; i++)
            {
                ulong id = BitConverter.ToUInt64(ids, i * 12);
                ushort index = (ushort)((ids[i * 12 + 8] << 8) | ids[i * 12 + 9]);
                byte type = ids[i * 12 + 11];
                long len = 0;
                for (int k = 5; k < 10; k++) len = (len << 8) | ol[i * 10 + k];
                if (!t.ById.TryGetValue(id, out var list)) t.ById[id] = list = new List<Chunk>();
                list.Add(new Chunk(name, type, index, len));
                var cur = per.GetValueOrDefault(type);
                per[type] = (cur.Item1 + 1, cur.Item2 + len);
            }
            t.Containers[name] = per;
        }
        return t;
    }
}
