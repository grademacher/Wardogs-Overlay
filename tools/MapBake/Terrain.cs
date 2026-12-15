using CUE4Parse.FileProvider;
using CUE4Parse.UE4.Assets;
using CUE4Parse.UE4.Assets.Exports;
using CUE4Parse.UE4.Assets.Exports.Texture;
using CUE4Parse.UE4.Objects.Core.Math;
using CUE4Parse.UE4.Objects.UObject;

namespace MapBake;

// A rectangular grid of terrain heights in world space (cm). Sample (col, row)
// sits at (OriginX + col * StepX, OriginY + row * StepY) with height Z[row * Cols + col].
internal sealed record HeightPatch(string Source, string Name, double OriginX, double OriginY, double StepX, double StepY,
    int Cols, int Rows, float[] Z, string Check);

// Terrain collision comes in two forms in this game's worlds:
//   * a standard Landscape: each LandscapeComponent has a heightmap texture
//     (16-bit height in the R and G bytes) at one sample per quad vertex;
//   * Gaea terrain tiles (Russia, Kavkazi): each GaeaTerrainTileActor has a
//     GaeaTerrainHeightfieldComponent holding Rows x Columns float heights.
// Both are read here into world-space HeightPatches.
internal sealed class Terrain
{
    private readonly Schema _schema;
    private readonly string? _sectionX, _sectionY, _sizeQuads, _subsectionQuads, _subsections, _attachParent;
    private readonly string? _gaeaHeights, _gaeaBox, _landscapeBox;

    public Terrain(DefaultFileProvider p)
    {
        _schema = new Schema(p);
        _sectionX = _schema.Name("LandscapeComponent", Schema.IsInt, 0);
        _sectionY = _schema.Name("LandscapeComponent", Schema.IsInt, 1);
        _sizeQuads = _schema.Name("LandscapeComponent", Schema.IsInt, 2);
        _subsectionQuads = _schema.Name("LandscapeComponent", Schema.IsInt, 3);
        _subsections = _schema.Name("LandscapeComponent", Schema.IsInt, 4);
        _landscapeBox = _schema.Name("LandscapeComponent", Schema.IsStruct("Box"));
        _attachParent = _schema.Name("SceneComponent", Schema.IsObject);
        _gaeaHeights = _schema.Name("GaeaTerrainHeightfieldComponent", Schema.IsArrayOf("FloatProperty"))
                       ?? _schema.Name("GaeaHeightfieldComponent", Schema.IsArrayOf("FloatProperty"));
        _gaeaBox = _schema.Name("GaeaTerrainHeightfieldComponent", Schema.IsStruct("Box"))
                   ?? _schema.Name("GaeaHeightfieldComponent", Schema.IsStruct("Box"));
    }

    public string Describe() =>
        $"LandscapeComponent: sectionX={_sectionX} sectionY={_sectionY} sizeQuads={_sizeQuads} subsectionQuads={_subsectionQuads} subsections={_subsections} box={_landscapeBox}; SceneComponent attach={_attachParent}; Gaea heights={_gaeaHeights} box={_gaeaBox}";

    // World transform of a scene component without rotation (terrain is never
    // rotated; a rotated terrain component is reported by the caller's check).
    private (FVector loc, FVector scale) Frame(UObject component)
    {
        var loc = new FVector(0, 0, 0);
        var scale = new FVector(1, 1, 1);
        UObject? cur = component;
        for (int guard = 0; cur != null && guard < 8; guard++)
        {
            var l = Props.Vector(Props.Find(cur, "RelativeLocation"), new FVector(0, 0, 0));
            var s = Props.Vector(Props.Find(cur, "RelativeScale3D"), new FVector(1, 1, 1));
            // child-to-world = child * parent: the location accumulated so far is
            // scaled by this ancestor, then offset by it.
            loc = new FVector(loc.X * s.X + l.X, loc.Y * s.Y + l.Y, loc.Z * s.Z + l.Z);
            scale = new FVector(scale.X * s.X, scale.Y * s.Y, scale.Z * s.Z);
            cur = (Props.Find(cur, _attachParent) as FPackageIndex)?.Load<UObject>();
        }
        return (loc, scale);
    }

    public List<HeightPatch> Read(IPackage pkg)
    {
        var patches = new List<HeightPatch>();
        var exports = pkg.GetExports().ToList();

        // ---- Landscape -----------------------------------------------------
        foreach (var proxy in exports.Where(e => e.ExportType is "LandscapeStreamingProxy" or "Landscape"))
        {
            var comps = exports.Where(e => e.ExportType == "LandscapeComponent" && e.Outer?.Name.Text == proxy.Name).ToList();
            if (comps.Count == 0) continue;
            var root = exports.FirstOrDefault(e => e.Outer?.Name.Text == proxy.Name && e.Name == "RootComponent0");
            if (root == null) continue;
            var (loc, scale) = Frame(root);
            // The proxy's root sits at its lowest section base.
            int baseX = comps.Min(c => (int)Props.Number(Props.Own(c, _sectionX)));
            int baseY = comps.Min(c => (int)Props.Number(Props.Own(c, _sectionY)));
            foreach (var c in comps)
            {
                int sx = (int)Props.Number(Props.Own(c, _sectionX)), sy = (int)Props.Number(Props.Own(c, _sectionY));
                int quads = (int)Props.Number(Props.Find(c, _sizeQuads));
                UTexture2D? tex = null;
                foreach (var tag in c.Properties)
                    if (tag.Tag?.GenericValue is FPackageIndex idx && !idx.IsNull && idx.ResolvedObject?.Class?.Name.Text == "Texture2D")
                    { tex = idx.Load<UTexture2D>(); break; }
                if (tex == null || quads <= 0) { patches.Add(Failed("Landscape", c.Name, "no heightmap texture")); continue; }
                var mip = tex.GetFirstMip();
                var data = mip?.BulkData?.Data;
                int n = quads + 1;
                // A component is 1x1 or 2x2 subsections. Each subsection has its
                // own block of (quads + 1) texels, so the vertex row and column
                // shared by two subsections is stored twice.
                int subsections = Math.Max(1, (int)Props.Number(Props.Find(c, _subsections), 1));
                int subQuads = (int)Props.Number(Props.Find(c, _subsectionQuads), quads / subsections);
                if (subQuads <= 0 || subQuads * subsections != quads) { patches.Add(Failed("Landscape", c.Name, $"unexpected layout: {subsections} subsections of {subQuads} quads for {quads}")); continue; }
                int texels = subsections * (subQuads + 1);
                int Texel(int vertex)
                {
                    int sub = Math.Min(vertex / subQuads, subsections - 1);
                    return sub * (subQuads + 1) + (vertex - sub * subQuads);
                }
                if (mip == null || data == null || tex.Format != EPixelFormat.PF_B8G8R8A8 || mip.SizeX < texels || mip.SizeY < texels || data.Length < mip.SizeX * mip.SizeY * 4)
                { patches.Add(Failed("Landscape", c.Name, $"unexpected heightmap {tex.Format} {mip?.SizeX}x{mip?.SizeY} for {texels} texels")); continue; }
                var z = new float[n * n];
                double lo = double.MaxValue, hi = double.MinValue;
                for (int row = 0; row < n; row++)
                    for (int col = 0; col < n; col++)
                    {
                        int at = (Texel(row) * mip.SizeX + Texel(col)) * 4;   // B G R A
                        int h16 = (data[at + 2] << 8) | data[at + 1];
                        double local = (h16 - 32768) / 128.0;
                        lo = Math.Min(lo, local); hi = Math.Max(hi, local);
                        z[row * n + col] = (float)(loc.Z + local * scale.Z);
                    }
                // Self-check: the decoded range must equal the component's stored local bounds.
                string check = "no stored bounds";
                if (Props.Native<FBox>(Props.Own(c, _landscapeBox)) is { } box)
                    check = Math.Abs(box.Min.Z - lo) < 0.02 && Math.Abs(box.Max.Z - hi) < 0.02
                        ? "ok" : $"MISMATCH decoded [{lo:F3},{hi:F3}] stored [{box.Min.Z:F3},{box.Max.Z:F3}]";
                patches.Add(new HeightPatch("Landscape", $"{proxy.Name}.{c.Name}",
                    loc.X + (sx - baseX) * (double)scale.X, loc.Y + (sy - baseY) * (double)scale.Y, scale.X, scale.Y, n, n, z, check));
            }
        }

        // ---- Gaea terrain tiles --------------------------------------------
        foreach (var hf in exports.Where(e => e.ExportType is "GaeaTerrainHeightfieldComponent"))
        {
            int cols = (int)Props.Number(Props.Find(hf, "Columns")), rows = (int)Props.Number(Props.Find(hf, "Rows"));
            var heights = Props.Array(Props.Own(hf, _gaeaHeights));
            if (cols < 2 || rows < 2 || heights.Count != cols * rows)
            { patches.Add(Failed("Gaea", hf.Name, $"unexpected height array {heights.Count} for {cols}x{rows}")); continue; }
            var (loc, scale) = Frame(hf);
            if (Props.Native<FBox>(Props.Own(hf, _gaeaBox)) is not { } box)
            { patches.Add(Failed("Gaea", hf.Name, "no local bounds")); continue; }
            double stepX = (box.Max.X - box.Min.X) / (cols - 1), stepY = (box.Max.Y - box.Min.Y) / (rows - 1);
            var z = new float[cols * rows];
            double lo = double.MaxValue, hi = double.MinValue;
            for (int i = 0; i < z.Length; i++)
            {
                double local = Props.Number(heights[i].GenericValue, double.NaN);
                lo = Math.Min(lo, local); hi = Math.Max(hi, local);
                z[i] = (float)(loc.Z + local * scale.Z);
            }
            string check = Math.Abs(box.Min.Z - lo) < 0.02 && Math.Abs(box.Max.Z - hi) < 0.02
                ? "ok" : $"MISMATCH decoded [{lo:F3},{hi:F3}] stored [{box.Min.Z:F3},{box.Max.Z:F3}]";
            patches.Add(new HeightPatch("Gaea", $"{hf.Outer?.Name.Text}.{hf.Name}",
                loc.X + box.Min.X * (double)scale.X, loc.Y + box.Min.Y * (double)scale.Y, stepX * scale.X, stepY * scale.Y, cols, rows, z, check));
        }
        return patches;
    }

    private static HeightPatch Failed(string source, string name, string why) =>
        new(source, name, 0, 0, 0, 0, 0, 0, [], "FAILED: " + why);

    // `MapBake terrain --package <path|cell n> [--world W]`: decode and print.
    public static int Run(DefaultFileProvider p, Dictionary<string, string> opts)
    {
        var terrain = new Terrain(p);
        Console.WriteLine(terrain.Describe());
        string path = opts["package"];
        if (int.TryParse(path, out var n))
        {
            var cells = Survey.Cells(p, opts.GetValueOrDefault("world", "NorthAmerica"));
            path = cells[Math.Clamp(n, 0, cells.Count - 1)];
        }
        Console.WriteLine($"package {path}");
        var patches = terrain.Read(p.LoadPackage(path));
        Console.WriteLine($"{patches.Count} terrain patches");
        foreach (var t in patches)
        {
            if (t.Z.Length == 0) { Console.WriteLine($"  {t.Source,-9} {t.Name}: {t.Check}"); continue; }
            Console.WriteLine($"  {t.Source,-9} {t.Name}\n      x [{t.OriginX / 100:F1}, {(t.OriginX + (t.Cols - 1) * t.StepX) / 100:F1}] m  y [{t.OriginY / 100:F1}, {(t.OriginY + (t.Rows - 1) * t.StepY) / 100:F1}] m  " +
                              $"{t.Cols}x{t.Rows} at {t.StepX / 100:F2} m  z [{t.Z.Min() / 100:F2}, {t.Z.Max() / 100:F2}] m  bounds check: {t.Check}");
        }
        // Seams: neighbouring patches must agree where their edges coincide.
        int seams = 0; double worst = 0;
        for (int a = 0; a < patches.Count; a++)
            for (int b = 0; b < patches.Count; b++)
            {
                var A = patches[a]; var B = patches[b];
                if (a == b || A.Z.Length == 0 || B.Z.Length == 0 || A.Cols != B.Cols || A.Rows != B.Rows) continue;
                if (Math.Abs(A.OriginX + (A.Cols - 1) * A.StepX - B.OriginX) > 1 || Math.Abs(A.OriginY - B.OriginY) > 1) continue;
                seams++;
                for (int row = 0; row < A.Rows; row++)
                    worst = Math.Max(worst, Math.Abs(A.Z[row * A.Cols + A.Cols - 1] - B.Z[row * B.Cols]));
            }
        Console.WriteLine($"shared east/west edges: {seams}, largest height difference across one: {worst:F2} cm");
        return patches.Any(t => t.Check != "ok") ? 1 : 0;
    }
}
