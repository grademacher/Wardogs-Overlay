using System.Diagnostics;
using CUE4Parse.FileProvider;
using CUE4Parse.UE4.Assets.Exports;

namespace MapBake;

// `MapBake ground --world W [--sample N --seed S]` (default: every cell)
//
// A world can hold up to three ground surfaces: the Landscape heightfield, the
// Gaea terrain tiles, and 64 m ground tile meshes generated from the landscape.
// This reads all three, reports which of them a grenade collides with, and
// measures how far apart they are where they overlap.
internal static class Ground
{
    private sealed class HeightIndex
    {
        private readonly Dictionary<(int, int), List<HeightPatch>> _cells = new();
        public readonly List<HeightPatch> All = [];
        public int Count => All.Count;
        public void Add(HeightPatch t)
        {
            All.Add(t);
            double x1 = t.OriginX + (t.Cols - 1) * t.StepX, y1 = t.OriginY + (t.Rows - 1) * t.StepY;
            for (int cy = (int)Math.Floor(t.OriginY / 6400); cy <= (int)Math.Floor(y1 / 6400); cy++)
                for (int cx = (int)Math.Floor(t.OriginX / 6400); cx <= (int)Math.Floor(x1 / 6400); cx++)
                {
                    if (!_cells.TryGetValue((cx, cy), out var list)) _cells[(cx, cy)] = list = [];
                    list.Add(t);
                }
        }
        // Bilinear height at (x, y), or NaN where no patch covers it.
        public double At(double x, double y)
        {
            if (!_cells.TryGetValue(((int)Math.Floor(x / 6400), (int)Math.Floor(y / 6400)), out var list)) return double.NaN;
            foreach (var t in list)
            {
                double gx = (x - t.OriginX) / t.StepX, gy = (y - t.OriginY) / t.StepY;
                if (gx < 0 || gy < 0 || gx > t.Cols - 1 || gy > t.Rows - 1) continue;
                int ix = Math.Min((int)gx, t.Cols - 2), iy = Math.Min((int)gy, t.Rows - 2);
                double fx = gx - ix, fy = gy - iy;
                double h(int i, int j) => t.Z[j * t.Cols + i];
                return (h(ix, iy) * (1 - fx) + h(ix + 1, iy) * fx) * (1 - fy) + (h(ix, iy + 1) * (1 - fx) + h(ix + 1, iy + 1) * fx) * fy;
            }
            return double.NaN;
        }
    }

    private static void Report(string title, List<float> diffs, long uncovered)
    {
        Console.WriteLine($"\n{title}: {diffs.Count} points compared, {uncovered} with no surface underneath to compare");
        if (diffs.Count == 0) return;
        diffs.Sort();
        float P(double q) => diffs[(int)Math.Clamp(q * (diffs.Count - 1), 0, diffs.Count - 1)];
        double Share(Func<float, bool> f) => 100.0 * diffs.Count(f) / diffs.Count;
        Console.WriteLine($"  difference in cm (first minus second): mean {diffs.Average():F1}, median {P(.5):F1}, 1% {P(.01):F1}, 5% {P(.05):F1}, 95% {P(.95):F1}, 99% {P(.99):F1}, min {diffs[0]:F1}, max {diffs[^1]:F1}");
        Console.WriteLine($"  within 5 cm: {Share(d => Math.Abs(d) <= 5):F1}%   within 25 cm: {Share(d => Math.Abs(d) <= 25):F1}%   " +
                          $"first higher by over 25 cm: {Share(d => d > 25):F1}%   first lower by over 25 cm: {Share(d => d < -25):F1}%");
    }

    public static int Run(DefaultFileProvider p, Dictionary<string, string> opts)
    {
        string world = opts.GetValueOrDefault("world", "NorthAmerica");
        var schema = new Schema(p);
        var rules = new CollisionRules(p, schema);
        var reader = new WorldReader(p, schema, rules) { KeepGroundTriangles = true };
        var terrain = new Terrain(p);

        var cells = Survey.Cells(p, world);
        var packages = cells;
        if (opts.TryGetValue("sample", out var sample))
        {
            var rng = new Random(int.Parse(opts.GetValueOrDefault("seed", "1")));
            packages = cells.OrderBy(_ => rng.Next()).Take(int.Parse(sample)).ToList();
        }
        packages = new List<string>(packages);
        if (p.Files.Keys.FirstOrDefault(k => k.EndsWith($"/Maps/Worlds/{world}/{world}.umap", StringComparison.OrdinalIgnoreCase)) is { } persistent)
            packages.Add(persistent);
        Console.WriteLine($"{world}: {packages.Count - 1} of {cells.Count} cells + the persistent level");

        HeightIndex landscape = new(), gaea = new();
        var settingsSeen = new SortedDictionary<string, int>();
        var tileVerdicts = new SortedDictionary<string, int>();
        var tilePoints = new List<(float X, float Y, float Z)>();
        var examples = new List<string>();
        int badPatches = 0, failed = 0, tiles = 0, tilesUnreadable = 0, tilesTurned = 0, tilesOffGrid = 0, done = 0;
        long tileTriangles = 0;
        var clock = Stopwatch.StartNew();

        foreach (var path in packages)
        {
            if (++done % 2000 == 0) Console.WriteLine($"  ... {done}/{packages.Count} packages, {clock.Elapsed.TotalSeconds:F0} s");
            try
            {
                var pkg = p.LoadPackage(path);
                foreach (var t in terrain.Read(pkg))
                {
                    if (t.Check != "ok")
                    {
                        if (++badPatches <= 5) Console.WriteLine($"  bad patch in {path[(path.LastIndexOf('/') + 1)..]}: {t.Source} {t.Name}: {t.Check}");
                        continue;
                    }
                    (t.Source == "Gaea" ? gaea : landscape).Add(t);
                }
                foreach (var lazy in pkg.ExportsLazy)
                {
                    UObject? e;
                    try { e = lazy.Value; } catch { continue; }
                    if (e == null || e.ExportType is not ("Landscape" or "LandscapeStreamingProxy" or "LandscapeHeightfieldCollisionComponent" or "GaeaTerrainHeightfieldComponent")) continue;
                    var s = rules.Explicit(e);
                    string key = $"{e.ExportType}: " + (s == null ? "states no collision settings of its own" : $"{s.Source.Replace("own ", "")}, enabled {s.Enabled}, object type {s.ObjectType} -> {rules.Judge(s)}");
                    settingsSeen[key] = settingsSeen.GetValueOrDefault(key) + 1;
                }
                foreach (var pl in reader.Read(pkg))
                {
                    if (pl.Mesh is not { IsGroundTile: true } mesh) continue;
                    foreach (var inst in pl.Instances)
                    {
                        tiles++;
                        string v = $"{pl.Verdict} ({pl.Settings!.Source}), owner {pl.OwnerClass}";
                        tileVerdicts[v] = tileVerdicts.GetValueOrDefault(v) + 1;
                        if (mesh.Triangles is not { } tri) { tilesUnreadable++; continue; }
                        tileTriangles += tri.TriangleCount;
                        bool turned = Math.Abs(inst.RowX.X - 1) > 1e-6 || Math.Abs(inst.RowY.Y - 1) > 1e-6 || Math.Abs(inst.RowZ.Z - 1) > 1e-6;
                        if (turned) tilesTurned++;
                        if (Math.Abs(inst.T.X / 6400 - Math.Round(inst.T.X / 6400)) > 1e-3 && Math.Abs(inst.T.X / 6400 - 0.5 - Math.Round(inst.T.X / 6400 - 0.5)) > 1e-3) tilesOffGrid++;
                        if (examples.Count < 4) examples.Add($"{mesh.Path[(mesh.Path.LastIndexOf('/') + 1)..]} at ({inst.T.X / 100:F1}, {inst.T.Y / 100:F1}, {inst.T.Z / 100:F1}) m, {tri.Vertices.Length / 3} vertices, {tri.TriangleCount} triangles");
                        for (int i = 0; i < tri.Vertices.Length / 3; i++)
                        {
                            var local = tri.Vertex(i);
                            if (Math.Abs(local.X) > 3200 || Math.Abs(local.Y) > 3200) continue;   // the skirt past the tile's edge
                            var w = inst.Apply(local);
                            tilePoints.Add(((float)w.X, (float)w.Y, (float)w.Z));
                        }
                    }
                    mesh.Triangles = null;
                }
            }
            catch (Exception ex)
            {
                if (++failed <= 3) Console.WriteLine($"  load failed {path}: {ex.GetType().Name}: {ex.Message}");
            }
        }

        Console.WriteLine($"read in {clock.Elapsed.TotalSeconds:F0} s, {failed} packages failed, {badPatches} height patches failed their bounds check");
        Console.WriteLine($"Landscape patches: {landscape.Count}   Gaea terrain tiles: {gaea.Count}   ground tile meshes placed: {tiles} ({tilesUnreadable} with unreadable triangles, {tileTriangles} triangles in all)");
        Console.WriteLine("\ncollision settings stated by the terrain objects, and the grenade rule's verdict:");
        foreach (var (k, n) in settingsSeen) Console.WriteLine($"  {n,6}  {k}");
        if (tiles > 0)
        {
            Console.WriteLine("\nground tile meshes, grenade rule verdict:");
            foreach (var (k, n) in tileVerdicts) Console.WriteLine($"  {n,6}  {k}");
            Console.WriteLine($"  rotated or scaled: {tilesTurned}; not on the 64 m grid (corner or centre): {tilesOffGrid}; area covered: {tiles * 0.004096:F1} km2");
            foreach (var e in examples) Console.WriteLine($"  e.g. {e}");
        }

        // Ground tile mesh against the Landscape heightfield.
        var diffs = new List<float>(); long uncovered = 0;
        // Per 64 m tile, the vertex where the two surfaces are furthest apart: places to check in a match.
        var worst = new Dictionary<(int, int), (float X, float Y, float Z, float Other)>();
        foreach (var (x, y, z) in tilePoints)
        {
            double h = landscape.At(x, y);
            if (double.IsNaN(h)) { uncovered++; continue; }
            diffs.Add((float)(z - h));
            var key = ((int)Math.Floor(x / 6400), (int)Math.Floor(y / 6400));
            if (!worst.TryGetValue(key, out var w) || Math.Abs(z - h) > Math.Abs(w.Z - w.Other)) worst[key] = (x, y, z, (float)h);
        }
        if (tilePoints.Count > 0)
        {
            Report("ground tile mesh vertices against the Landscape heightfield", diffs, uncovered);
            Console.WriteLine($"  tiles whose largest difference is under 25 cm: {100.0 * worst.Values.Count(w => Math.Abs(w.Z - w.Other) < 25) / worst.Count:F1}%, under 1 m: {100.0 * worst.Values.Count(w => Math.Abs(w.Z - w.Other) < 100) / worst.Count:F1}%");
            Console.WriteLine("  places to stand in a match (x, y in metres; then the two candidate ground heights):");
            foreach (var w in worst.Values.OrderByDescending(w => w.Z - w.Other).Take(4).Concat(worst.Values.OrderBy(w => w.Z - w.Other).Take(4)))
                Console.WriteLine($"    x {w.X / 100,9:F1}  y {w.Y / 100,9:F1}   tile mesh {w.Z / 100,8:F2} m   Landscape {w.Other / 100,8:F2} m   ({(w.Z - w.Other) / 100:+0.00;-0.00} m)");
        }

        // Gaea terrain tiles against the Landscape heightfield (every 4th sample).
        if (gaea.Count > 0)
        {
            diffs = []; uncovered = 0;
            foreach (var t in gaea.All)
                for (int row = 0; row < t.Rows; row += 4)
                    for (int col = 0; col < t.Cols; col += 4)
                    {
                        double h = landscape.At(t.OriginX + col * t.StepX, t.OriginY + row * t.StepY);
                        if (double.IsNaN(h)) uncovered++; else diffs.Add((float)(t.Z[row * t.Cols + col] - h));
                    }
            Report("Gaea terrain heights against the Landscape heightfield", diffs, uncovered);
            Console.WriteLine($"  Gaea tiles cover {gaea.Count * 0.004096:F1} km2");
        }
        return failed == 0 && badPatches == 0 ? 0 : 1;
    }
}
