using System.Diagnostics;
using System.Numerics;
using CUE4Parse.FileProvider;

namespace MapBake;

// `MapBake census --world W [--sample N --seed S | --all] [--no-persistent] [--top N] [--exact "tx,ty;tx,ty"]`
//
// Reads every static mesh component of the chosen level packages, applies the
// grenade collision rule, and measures what the kept simple-collision shapes
// would cost in the overlay's tile format: how many 64 m tiles hold any solid,
// and how many fine columns and spans at 0.25 m and at 0.5 m.
internal static class Census
{
    private const double TileCm = 6400, HeaderAndTerrainBytes = 20 + 65 * 65 * 2 + 4;

    private sealed class TileStat
    {
        public readonly ulong[] Fine = new ulong[1024], Half = new ulong[256], Metre = new ulong[64];
        public long SpansFine, SpansHalf;
        public Dictionary<int, List<(int Bottom, int Top)>>? Exact;
        public static int Count(ulong[] bits) { int n = 0; foreach (var b in bits) n += BitOperations.PopCount(b); return n; }
    }

    private sealed class Tally
    {
        private readonly Dictionary<string, (long Components, long Copies)> _rows = new();
        public void Add(string key, long copies)
        {
            var cur = _rows.GetValueOrDefault(key);
            _rows[key] = (cur.Components + 1, cur.Copies + copies);
        }
        public void Print(string title, int top = int.MaxValue)
        {
            Console.WriteLine(title);
            foreach (var (k, v) in _rows.OrderByDescending(kv => kv.Value.Copies).ThenBy(kv => kv.Key).Take(top))
                Console.WriteLine($"  {v.Copies,10} copies in {v.Components,7} components  {k}");
            if (_rows.Count > top) Console.WriteLine($"  ... {_rows.Count - top} more rows");
        }
    }

    public static int Run(DefaultFileProvider p, Dictionary<string, string> opts)
    {
        string world = opts.GetValueOrDefault("world", "NorthAmerica");
        int top = int.Parse(opts.GetValueOrDefault("top", "20"));
        var schema = new Schema(p);
        var rules = new CollisionRules(p, schema);
        var reader = new WorldReader(p, schema, rules);
        var terrain = new Terrain(p);
        Console.WriteLine($"members: {reader.Describe()}");
        var grenade = rules.Profiles[CollisionRules.GrenadeProfile];
        Console.WriteLine($"grenade profile {grenade.Name}: object type {grenade.ObjectType}, exceptions " +
                          string.Join(", ", grenade.Responses.Select(kv => $"{kv.Key}={kv.Value}")));

        var cells = Survey.Cells(p, world);
        var pick = cells;
        if (!opts.ContainsKey("all"))
        {
            var rng = new Random(int.Parse(opts.GetValueOrDefault("seed", "1")));
            pick = cells.OrderBy(_ => rng.Next()).Take(int.Parse(opts.GetValueOrDefault("sample", "50"))).OrderBy(k => k, StringComparer.Ordinal).ToList();
        }
        var packages = new List<string>(pick);
        if (!opts.ContainsKey("no-persistent"))
        {
            var persistent = p.Files.Keys.FirstOrDefault(k => k.EndsWith($"/Maps/Worlds/{world}/{world}.umap", StringComparison.OrdinalIgnoreCase));
            if (persistent != null) packages.Add(persistent);
        }
        Console.WriteLine($"{world}: {pick.Count} of {cells.Count} cells" + (packages.Count > pick.Count ? " + the persistent level" : ""));

        var exact = new HashSet<(int, int)>();
        foreach (var part in opts.GetValueOrDefault("exact", "").Split(';', StringSplitOptions.RemoveEmptyEntries))
        {
            var xy = part.Split(',');
            exact.Add((int.Parse(xy[0]), int.Parse(xy[1])));
        }

        var tiles = new Dictionary<(int, int), TileStat>();
        // The 64 m tiles that have ground the game built for play: a ground tile
        // mesh or a Gaea terrain tile. Far terrain has only the coarse Landscape.
        var groundTiles = new HashSet<(int, int)>();
        Tally skipped = new(), verdicts = new(), geometry = new(), sources = new(), owners = new(), simpleMeshes = new(),
              complexMeshes = new(), bareMeshes = new(), kinds = new(), oversized = new();
        int failed = 0, done = 0;
        long shapesDrawn = 0;
        var clock = Stopwatch.StartNew();

        TileStat TileAt(int tx, int ty)
        {
            if (!tiles.TryGetValue((tx, ty), out var t))
            {
                tiles[(tx, ty)] = t = new TileStat();
                if (exact.Contains((tx, ty))) t.Exact = new();
            }
            return t;
        }
        void Mark(List<(double X, double Y)> hull, double cell, int perTile, int level, int bottom, int topZ) =>
            Footprint.Scan(hull, cell, (row, c0, c1) =>
            {
                int ty = (int)Math.Floor((double)row / perTile), ly = row - ty * perTile;
                for (int c = c0; c <= c1; c++)
                {
                    int tx = (int)Math.Floor((double)c / perTile), bit = ly * perTile + (c - tx * perTile);
                    var t = TileAt(tx, ty);
                    var bits = level == 0 ? t.Fine : level == 1 ? t.Half : t.Metre;
                    bits[bit >> 6] |= 1UL << (bit & 63);
                    if (level == 0)
                    {
                        t.SpansFine++;
                        if (t.Exact != null)
                        {
                            if (!t.Exact.TryGetValue(bit, out var list)) t.Exact[bit] = list = [];
                            list.Add((bottom, topZ));
                        }
                    }
                    else if (level == 1) t.SpansHalf++;
                }
            });

        foreach (var path in packages)
        {
            if (++done % 1000 == 0) Console.WriteLine($"  ... {done}/{packages.Count} packages, {clock.Elapsed.TotalSeconds:F0} s");
            List<Placement> placements;
            try
            {
                var pkg = p.LoadPackage(path);
                foreach (var t in terrain.Read(pkg))
                {
                    if (t.Source != "Gaea" || t.Z.Length == 0) continue;
                    double x1 = t.OriginX + (t.Cols - 1) * t.StepX, y1 = t.OriginY + (t.Rows - 1) * t.StepY;
                    for (int ty = (int)Math.Floor((t.OriginY + 1) / TileCm); ty <= (int)Math.Floor((y1 - 1) / TileCm); ty++)
                        for (int tx = (int)Math.Floor((t.OriginX + 1) / TileCm); tx <= (int)Math.Floor((x1 - 1) / TileCm); tx++)
                            groundTiles.Add((tx, ty));
                }
                placements = reader.Read(pkg).ToList();
            }
            catch (Exception ex)
            {
                if (++failed <= 3) Console.WriteLine($"  load failed {path}: {ex.GetType().Name}: {ex.Message}");
                continue;
            }
            foreach (var pl in placements)
            {
                long copies = pl.Instances.Count;
                if (pl.Skip != null) { skipped.Add(pl.Skip, Math.Max(copies, 1)); continue; }
                var mesh = pl.Mesh!;
                verdicts.Add(pl.Verdict.ToString(), copies);
                sources.Add($"{pl.Verdict,-18} {pl.Settings!.Source}", copies);
                if (pl.Verdict is not (CollisionRules.Verdict.Blocks or CollisionRules.Verdict.BlocksQueryOnly)) continue;
                owners.Add(pl.OwnerClass, copies);
                if (mesh.Problem != null) { geometry.Add($"mesh collision unreadable ({mesh.Problem})", copies); bareMeshes.Add(mesh.Path, copies); continue; }
                if (mesh.IsGroundTile)
                    foreach (var inst in pl.Instances) groundTiles.Add(((int)Math.Floor(inst.T.X / TileCm), (int)Math.Floor(inst.T.Y / TileCm)));
                if (mesh.ComplexAsSimple && mesh.IsGroundTile) { geometry.Add($"ground tile mesh, {(mesh.TriangleCount > 0 ? "triangles decode" : "triangles unreadable: " + mesh.TriangleProblem)} (terrain: see the ground command)", copies); continue; }
                if (mesh.ComplexAsSimple)
                {
                    complexMeshes.Add(mesh.Path, copies);
                    if (mesh.Triangles is not { } tri) { geometry.Add($"collides with its triangles, unreadable: {mesh.TriangleProblem}", copies); continue; }
                    geometry.Add("collides with its triangles (complex as simple), decoded" + (mesh.TriangleProblem != null ? $" ({mesh.TriangleProblem})" : ""), copies);
                    var corner = new Vec3[3];
                    foreach (var inst in pl.Instances)
                        for (int t = 0; t < tri.TriangleCount; t++)
                        {
                            for (int k = 0; k < 3; k++) corner[k] = inst.Apply(tri.Vertex(tri.Indices[t * 3 + k]));
                            double lo = Math.Min(corner[0].Z, Math.Min(corner[1].Z, corner[2].Z)), hi = Math.Max(corner[0].Z, Math.Max(corner[1].Z, corner[2].Z));
                            var hull = Footprint.Hull(corner);
                            kinds.Add("triangle", 1);
                            shapesDrawn++;
                            int bottom = (int)Math.Floor(lo / 2), topZ = (int)Math.Ceiling(hi / 2);
                            Mark(hull, 25, 256, 0, bottom, topZ);
                            Mark(hull, 50, 128, 1, bottom, topZ);
                            Mark(hull, 100, 64, 2, bottom, topZ);
                        }
                    continue;
                }
                if (mesh.Shapes.Count == 0) { geometry.Add($"no simple shapes, trace flag {mesh.TraceFlag}: nothing to hit", copies); bareMeshes.Add(mesh.Path, copies); continue; }
                geometry.Add("simple shapes", copies);
                simpleMeshes.Add(mesh.Path, copies);
                foreach (var inst in pl.Instances)
                    foreach (var shape in mesh.Shapes)
                    {
                        double lo = double.MaxValue, hi = double.MinValue;
                        var pts = new Vec3[shape.Points.Length];
                        for (int i = 0; i < pts.Length; i++)
                        {
                            pts[i] = inst.Apply(shape.Points[i]);
                            lo = Math.Min(lo, pts[i].Z); hi = Math.Max(hi, pts[i].Z);
                        }
                        var hull = Footprint.Hull(pts);
                        double w = hull.Max(h => h.X) - hull.Min(h => h.X), d = hull.Max(h => h.Y) - hull.Min(h => h.Y);
                        if (!(w <= 100000 && d <= 100000 && hi - lo <= 100000)) { oversized.Add($"{mesh.Path} ({w / 100:F0} x {d / 100:F0} x {(hi - lo) / 100:F0} m)", 1); continue; }
                        kinds.Add(shape.Kind, 1);
                        shapesDrawn++;
                        int bottom = (int)Math.Floor(lo / 2), topZ = (int)Math.Ceiling(hi / 2);
                        Mark(hull, 25, 256, 0, bottom, topZ);
                        Mark(hull, 50, 128, 1, bottom, topZ);
                        Mark(hull, 100, 64, 2, bottom, topZ);
                    }
            }
        }

        Console.WriteLine($"read {packages.Count - failed} packages in {clock.Elapsed.TotalSeconds:F0} s, {failed} failed to load, {reader.Meshes.Count} distinct meshes");
        Console.WriteLine($"attach parent taken from the template: {reader.ParentFromTemplate}; attach parent not found: {reader.ParentMissing}; instanced components using their template's instances: {reader.InstancesFromTemplate}");
        Console.WriteLine("raw body-instance values met: " + string.Join(", ", rules.Seen.Select(kv => $"{kv.Key} x{kv.Value}")));
        skipped.Print("\nskipped before the collision rule:");
        verdicts.Print("\ngrenade rule verdict (copies = placed copies of a mesh):");
        geometry.Print("\ncollision geometry of the copies that block a grenade:");
        sources.Print("\nwhere the collision settings came from:", top);
        owners.Print("\nactor classes owning the blocking copies:", top);
        simpleMeshes.Print("\nmost-placed blocking meshes with simple shapes:", top);
        complexMeshes.Print("\nmost-placed blocking meshes that collide with their triangles:", top);
        bareMeshes.Print("\nmost-placed blocking meshes with nothing to hit:", Math.Min(top, 10));
        kinds.Print("\nshapes drawn, by kind (copies = shapes):");
        oversized.Print("\nshapes left out for being over 1 km in a dimension:", 10);
        Console.WriteLine($"meshes with disabled shapes: {reader.Meshes.Values.Count(m => m.DisabledShapes > 0)}, with unsupported shapes (tapered capsule, convex under 4 points): {reader.Meshes.Values.Count(m => m.UnsupportedShapes > 0)}");

        // ---- size in the overlay's tile format ---------------------------------
        // Each stored column costs 3 bytes plus 4 per span. Overlapping shapes in
        // one column merge into fewer spans, so the true span count lies between
        // one per column and one per shape per column.
        void Size(string title, List<TileStat> set, int terrainTiles)
        {
            long colsFine = 0, colsHalf = 0, cellsMetre = 0, spansFine = 0, spansHalf = 0;
            foreach (var t in set)
            {
                colsFine += TileStat.Count(t.Fine); colsHalf += TileStat.Count(t.Half); cellsMetre += TileStat.Count(t.Metre);
                spansFine += t.SpansFine; spansHalf += t.SpansHalf;
            }
            double terrainMiB = terrainTiles * HeaderAndTerrainBytes / 1048576.0;
            Console.WriteLine($"\n{title}: {set.Count} tiles hold a solid shape; terrain grid and header for {terrainTiles} tiles = {terrainMiB:F1} MiB");
            if (set.Count == 0) return;
            Console.WriteLine($"  1 m cells touched: {cellsMetre} ({100.0 * cellsMetre / (set.Count * 4096.0):F1}% of the solid tiles)");
            void Line(string label, long cols, long spans, int perTile)
            {
                double lo = 7.0 * cols / 1048576, hi = (3.0 * cols + 4 * spans) / 1048576;
                Console.WriteLine($"  {label}: {cols} solid columns ({100.0 * cols / ((double)set.Count * perTile * perTile):F1}% of the solid tiles), " +
                                  $"solid data {lo:F1} to {hi:F1} MiB ({lo * 1024 / set.Count:F1} to {hi * 1024 / set.Count:F1} KiB per solid tile); " +
                                  $"with terrain {terrainMiB + lo:F0} to {terrainMiB + hi:F0} MiB");
            }
            Line("0.25 m columns", colsFine, spansFine, 256);
            Line("0.50 m columns", colsHalf, spansHalf, 128);
        }
        Console.WriteLine($"\nshapes drawn: {shapesDrawn}; tiles with ground built for play (ground tile mesh or Gaea tile): {groundTiles.Count} = {groundTiles.Count * 0.004096:F1} km2");
        Size("whole world", tiles.Values.ToList(), tiles.Count);
        if (groundTiles.Count > 0)
            Size("inside the ground-tile area only", tiles.Where(kv => groundTiles.Contains(kv.Key)).Select(kv => kv.Value).ToList(), groundTiles.Count);
        if (tiles.Count > 0)
        {
            Console.WriteLine("densest tiles at 0.25 m:");
            foreach (var (key, t) in tiles.OrderByDescending(kv => TileStat.Count(kv.Value.Fine)).Take(5))
                Console.WriteLine($"  tile ({key.Item1},{key.Item2}) at x {key.Item1 * 64} m, y {key.Item2 * 64} m: {TileStat.Count(t.Fine)} columns, {t.SpansFine} shape-columns, " +
                                  $"{(3.0 * TileStat.Count(t.Fine) + 4 * t.SpansFine) / 1024:F0} KiB at most");
            foreach (var (key, t) in tiles.Where(kv => kv.Value.Exact != null))
            {
                long merged = 0; int deepest = 0;
                foreach (var list in t.Exact!.Values)
                {
                    list.Sort();
                    int n = 0, end = int.MinValue;
                    foreach (var (b, tp) in list) { if (b > end) n++; end = Math.Max(end, tp); }
                    merged += n; deepest = Math.Max(deepest, n);
                }
                Console.WriteLine($"exact tile ({key.Item1},{key.Item2}): {t.Exact.Count} columns, {merged} spans after merging (from {t.SpansFine} shape-columns), " +
                                  $"most spans in one column {deepest}, {(3.0 * t.Exact.Count + 4 * merged) / 1024:F0} KiB");
            }
        }
        return failed == 0 ? 0 : 1;
    }
}
