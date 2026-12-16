using System.Diagnostics;
using System.Text.Json;
using System.Text.Json.Nodes;

namespace MapBake;

// bin\mapdata\<World>\manifest.json: what was baked from which game files. The
// overlay (src/overlay/MapData.h) reads world, buildId and sources; a source
// whose size or write time (UTC, whole seconds) differs marks the bake stale.
internal sealed class Manifest
{
    public const string ToolVersion = "2"; // 2: smashable window glass left out

    public string World = "";
    public DateTime BakedUtc;
    public int FineCm;
    public string? BuildId;
    public List<(string Path, long Size, string MtimeUtc)> Sources = [];

    public static string Iso(DateTime utc) => utc.ToString("yyyy-MM-ddTHH:mm:ss", System.Globalization.CultureInfo.InvariantCulture);

    // The package containers the bake read, as paths relative to the install folder.
    public static List<(string Path, long Size, string MtimeUtc)> SourcesOf(string installDir)
    {
        var paks = Path.Combine(installDir, "Wardogs", "Content", "Paks");
        if (!Directory.Exists(paks)) return [];
        return Directory.GetFiles(paks, "*", SearchOption.AllDirectories)
            .Where(f => Path.GetExtension(f).ToLowerInvariant() is ".pak" or ".utoc" or ".ucas")
            .OrderBy(f => f, StringComparer.OrdinalIgnoreCase)
            .Select(f => (Path.GetRelativePath(installDir, f).Replace('\\', '/'), new FileInfo(f).Length, Iso(File.GetLastWriteTimeUtc(f))))
            .ToList();
    }

    // "CL-548173" from the game exe's product version "++Wardogs+Live-CL-548173", or null.
    public static string? BuildIdOf(string installDir)
    {
        var exe = Path.Combine(installDir, "Wardogs", "Binaries", "Win64", "WardogsClient-Win64-Shipping.exe");
        if (!File.Exists(exe)) return null;
        var pv = FileVersionInfo.GetVersionInfo(exe).ProductVersion ?? "";
        int at = pv.LastIndexOf("CL-", StringComparison.Ordinal);
        return at >= 0 ? pv[at..].Trim() : null;
    }

    public string ToJson()
    {
        var o = new JsonObject
        {
            ["world"] = World,
            ["bakedUtc"] = Iso(BakedUtc),
            ["fineCm"] = FineCm,
            ["toolVersion"] = ToolVersion,
            ["buildId"] = BuildId,
            ["sources"] = new JsonArray(Sources.Select(s => (JsonNode)new JsonObject { ["path"] = s.Path, ["size"] = s.Size, ["mtimeUtc"] = s.MtimeUtc }).ToArray()),
        };
        return o.ToJsonString(new JsonSerializerOptions { WriteIndented = true });
    }

    public static Manifest Parse(string json)
    {
        var o = JsonNode.Parse(json)!.AsObject();
        var m = new Manifest
        {
            World = (string)o["world"]!,
            BakedUtc = DateTime.SpecifyKind(DateTime.Parse((string)o["bakedUtc"]!, System.Globalization.CultureInfo.InvariantCulture), DateTimeKind.Utc),
            FineCm = (int)o["fineCm"]!,
            BuildId = (string?)o["buildId"],
        };
        foreach (var s in o["sources"]!.AsArray())
            m.Sources.Add(((string)s!["path"]!, (long)s["size"]!, (string)s["mtimeUtc"]!));
        return m;
    }

    // True when every source file still has the recorded size and write time.
    public bool Matches(string installDir)
    {
        if (Sources.Count == 0) return false;
        foreach (var (path, size, mtime) in Sources)
        {
            var f = Path.Combine(installDir, path);
            if (!File.Exists(f) || new FileInfo(f).Length != size || Iso(File.GetLastWriteTimeUtc(f)) != mtime) return false;
        }
        return true;
    }
}
