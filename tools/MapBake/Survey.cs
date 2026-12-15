using System.Text.RegularExpressions;
using CUE4Parse.FileProvider;
using CUE4Parse.UE4.Assets.Exports;
using CUE4Parse.UE4.Versions;
using Newtonsoft.Json;

namespace MapBake;

// Step 5: what is in the cooked worlds. Three views:
//   list   --re <regex> [--max N]         asset paths matching a pattern
//   tree   --under <path> [--depth N]     file counts per folder under a path
//   survey --world W [--sample N|--all]   export classes and mesh references across cells
//   dump   --package <path> [--types re]  exports of one package as JSON
internal static class Survey
{
    public static int List(DefaultFileProvider p, Dictionary<string, string> opts)
    {
        var re = new Regex(opts.GetValueOrDefault("re", "."), RegexOptions.IgnoreCase);
        int max = int.Parse(opts.GetValueOrDefault("max", "200"));
        var hits = p.Files.Keys.Where(k => re.IsMatch(k)).OrderBy(k => k).ToList();
        Console.WriteLine($"{hits.Count} paths match /{re}/ (of {p.Files.Count})");
        foreach (var h in hits.Take(max))
            Console.WriteLine($"  {h}  [{p.Files[h].Size}]");
        if (hits.Count > max) Console.WriteLine($"  ... {hits.Count - max} more");
        return 0;
    }

    public static int Tree(DefaultFileProvider p, Dictionary<string, string> opts)
    {
        string under = opts.GetValueOrDefault("under", "").Trim('/');
        int depth = int.Parse(opts.GetValueOrDefault("depth", "2"));
        var counts = new SortedDictionary<string, (int n, long bytes)>(StringComparer.OrdinalIgnoreCase);
        foreach (var (k, f) in p.Files)
        {
            if (under.Length > 0 && !k.StartsWith(under + "/", StringComparison.OrdinalIgnoreCase)) continue;
            var rest = under.Length > 0 ? k[(under.Length + 1)..] : k;
            var parts = rest.Split('/');
            var key = string.Join('/', parts.Take(Math.Min(depth, parts.Length - 1)));
            if (parts.Length - 1 < depth) key += (key.Length > 0 ? "/" : "") + "*" + Path.GetExtension(k);
            var cur = counts.GetValueOrDefault(key);
            counts[key] = (cur.n + 1, cur.bytes + f.Size);
        }
        Console.WriteLine($"folders under '{under}' to depth {depth}:");
        foreach (var (k, v) in counts)
            Console.WriteLine($"  {v.n,7} files {v.bytes / 1048576.0,10:F1} MiB  {k}");
        return 0;
    }

    public static List<string> Cells(DefaultFileProvider p, string world) =>
        p.Files.Keys.Where(k => k.Contains($"/Maps/Worlds/{world}/{world}/_Generated_/", StringComparison.OrdinalIgnoreCase) && k.EndsWith(".umap"))
            .OrderBy(k => k, StringComparer.Ordinal).ToList();

    public static int Run(DefaultFileProvider p, Dictionary<string, string> opts)
    {
        string world = opts.GetValueOrDefault("world", "NorthAmerica");
        // --packages <regex> surveys any set of packages instead of a world's cells.
        var cells = opts.TryGetValue("packages", out var pkgRe)
            ? p.Files.Keys.Where(k => Regex.IsMatch(k, pkgRe, RegexOptions.IgnoreCase) && (k.EndsWith(".umap") || k.EndsWith(".uasset"))).OrderBy(k => k, StringComparer.Ordinal).ToList()
            : Cells(p, world);
        Console.WriteLine(pkgRe != null ? $"/{pkgRe}/: {cells.Count} packages" : $"{world}: {cells.Count} generated cell packages");
        if (cells.Count == 0) return 1;
        var pick = cells;
        if (!opts.ContainsKey("all"))
        {
            int n = int.Parse(opts.GetValueOrDefault("sample", "50"));
            var rng = new Random(int.Parse(opts.GetValueOrDefault("seed", "1")));
            pick = cells.OrderBy(_ => rng.Next()).Take(n).OrderBy(k => k, StringComparer.Ordinal).ToList();
        }

        var classCount = new Dictionary<string, int>();
        var classCells = new Dictionary<string, int>();
        var classOuter = new Dictionary<string, Dictionary<string, int>>();
        var meshRefs = new Dictionary<string, Dictionary<string, int>>();   // component class -> mesh path -> count
        var examples = new Dictionary<string, string>();
        int failedPackages = 0, failedExports = 0;
        foreach (var path in pick)
        {
            IEnumerable<UObject> exports;
            try { exports = p.LoadPackage(path).GetExports().ToList(); }
            catch (Exception ex)
            {
                failedPackages++;
                if (failedPackages <= 3) Console.WriteLine($"  load failed {path}: {ex.GetType().Name}: {ex.Message}");
                continue;
            }
            var seen = new HashSet<string>();
            foreach (var e in exports)
            {
                string t = e.ExportType;
                classCount[t] = classCount.GetValueOrDefault(t) + 1;
                if (seen.Add(t)) classCells[t] = classCells.GetValueOrDefault(t) + 1;
                examples.TryAdd(t, $"{Path.GetFileNameWithoutExtension(path)}:{e.Name}");
                string outer = e.Outer?.Class?.Name.Text ?? "(none)";
                if (!classOuter.TryGetValue(t, out var oc)) classOuter[t] = oc = new();
                oc[outer] = oc.GetValueOrDefault(outer) + 1;
                try
                {
                    foreach (var prop in e.Properties)
                    {
                        if (prop.Name.Text != "StaticMesh") continue;
                        var mesh = prop.Tag?.GenericValue?.ToString() ?? "(null)";
                        if (!meshRefs.TryGetValue(t, out var mc)) meshRefs[t] = mc = new();
                        mc[mesh] = mc.GetValueOrDefault(mesh) + 1;
                    }
                }
                catch { failedExports++; }
            }
        }

        Console.WriteLine($"surveyed {pick.Count} cells; packages that failed to load: {failedPackages}; exports with unreadable properties: {failedExports}");
        Console.WriteLine("export classes (count, cells containing, outers, example):");
        foreach (var (t, n) in classCount.OrderByDescending(kv => kv.Value))
        {
            var outers = string.Join(", ", classOuter[t].OrderByDescending(kv => kv.Value).Take(4).Select(kv => $"{kv.Key}:{kv.Value}"));
            Console.WriteLine($"  {n,7} {classCells[t],5}  {t}  <- {outers}  e.g. {examples[t]}");
        }
        int top = int.Parse(opts.GetValueOrDefault("top", "15"));
        foreach (var (t, mc) in meshRefs.OrderByDescending(kv => kv.Value.Values.Sum()))
        {
            Console.WriteLine($"StaticMesh references from {t}: {mc.Values.Sum()} components, {mc.Count} distinct meshes");
            foreach (var (m, n) in mc.OrderByDescending(kv => kv.Value).Take(top))
                Console.WriteLine($"  {n,6}  {m}");
        }
        return 0;
    }

    // Print a text file (an .ini, say) from the containers, optionally only the
    // lines matching --grep.
    public static int Cat(DefaultFileProvider p, Dictionary<string, string> opts)
    {
        if (!p.TrySaveAsset(opts["file"], out var bytes)) { Console.WriteLine($"not found: {opts["file"]}"); return 1; }
        var text = System.Text.Encoding.UTF8.GetString(bytes);
        var grep = opts.TryGetValue("grep", out var g) ? new Regex(g, RegexOptions.IgnoreCase) : null;
        foreach (var line in text.Split('\n'))
            if (grep == null || grep.IsMatch(line)) Console.WriteLine(line.TrimEnd('\r'));
        return 0;
    }

    public static int Dump(DefaultFileProvider p, Dictionary<string, string> opts)
    {
        string path = opts["package"];
        if (int.TryParse(path, out var n))
        {
            var cells = Cells(p, opts.GetValueOrDefault("world", "NorthAmerica"));
            path = cells[Math.Clamp(n, 0, cells.Count - 1)];
        }
        var re = new Regex(opts.GetValueOrDefault("types", "."), RegexOptions.IgnoreCase);
        var nameRe = new Regex(opts.GetValueOrDefault("names", "."), RegexOptions.IgnoreCase);
        int maxChars = int.Parse(opts.GetValueOrDefault("max-chars", "6000"));
        Console.WriteLine($"package {path}");
        var pkg = p.LoadPackage(path);
        foreach (var e in pkg.GetExports())
        {
            if (!re.IsMatch(e.ExportType) || !nameRe.IsMatch(e.Name)) continue;
            Console.WriteLine($"--- {e.ExportType} {e.Name} outer={e.Outer?.Name} clr={e.GetType().Name}");
            if (e is CUE4Parse.UE4.Assets.Exports.Component.StaticMesh.UInstancedStaticMeshComponent ism)
            {
                var inst = ism.PerInstanceSMData ?? [];
                Console.WriteLine($"    instances={inst.Length}" + string.Concat(inst.Take(2).Select(i => $"  [{i.TransformData.Translation} rot {i.TransformData.Rotation} scale {i.TransformData.Scale3D}]")));
            }
            if (opts.ContainsKey("brief")) continue;
            string json;
            try { json = JsonConvert.SerializeObject(e, Formatting.Indented); }
            catch (Exception ex) { json = $"(json failed: {ex.GetType().Name}: {ex.Message})"; }
            Console.WriteLine(json.Length > maxChars ? json[..maxChars] + $"\n... ({json.Length - maxChars} more chars)" : json);
        }
        return 0;
    }
}
