using System.Collections.Concurrent;
using System.Diagnostics;
using CUE4Parse.FileProvider;

namespace MapBake;

// `MapBake bake --game <dir> [--world W] [--fine-cm 25|50] [--out <dir>] [--tiles "tx,ty;..."]`
//
// Reads every cell and the persistent level of a world and writes the overlay's
// collision tiles (bin\mapdata\<World>\tiles\<tx>_<ty>.wgt) and manifest.
// Only tiles with ground built for play (a ground tile mesh, even one with its
// collision off, or a Gaea terrain tile) are baked. Terrain: that fine ground layer, the Landscape where it is
// higher or where there is no fine layer. Solids: every placed static mesh copy
// whose collision stops a grenade, voxelized into fine columns.
// Buildable templates (bin\mapdata\buildables\*.wgb) are not baked yet: a
// buildable's shape comes from its stages data asset, which the current
// mappings file cannot read.
internal static class Bake
{
    public static readonly string[] Worlds = ["NorthAmerica", "Europe", "Russia", "Kavkazi"];

    private readonly record struct Item(SolidGeom Geom, Affine Xf, double MinX, double MinY, double MaxX, double MaxY);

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
        int fineCm = int.Parse(opts.GetValueOrDefault("fine-cm", "25"));
        if (fineCm is not (25 or 50)) { Console.WriteLine("--fine-cm must be 25 or 50"); return 2; }
        string outRoot = opts.GetValueOrDefault("out", Path.Combine("bin", "mapdata"));
        string game = opts["game"];
        var worlds = opts.TryGetValue("world", out var w) && w.Length > 0 ? [w] : Worlds;
        HashSet<(int, int)>? only = null;
        if (opts.TryGetValue("tiles", out var list) && list.Length > 0)
            only = list.Split(';', StringSplitOptions.RemoveEmptyEntries).Select(s => s.Split(',')).Select(a => (int.Parse(a[0]), int.Parse(a[1]))).ToHashSet();

        var schema = new Schema(p);
        var rules = new CollisionRules(p, schema);
        int status = 0;
        foreach (var world in worlds)
            status |= BakeWorld(p, schema, rules, game, world, fineCm, Path.Combine(outRoot, world), only);
        return status;
    }

    private static int BakeWorld(DefaultFileProvider p, Schema schema, CollisionRules rules, string game, string world,
        int fineCm, string outDir, HashSet<(int, int)>? only)
    {
        var clock = Stopwatch.StartNew();
        Console.WriteLine($"\n==== {world} ====");
        var reader = new WorldReader(p, schema, rules) { KeepGroundTriangles = true };
        var terrain = new Terrain(p);

        var packages = new List<string>(Survey.Cells(p, world));
        if (packages.Count == 0) { Console.WriteLine($"no cells found for world {world}"); return 1; }
        if (p.Files.Keys.FirstOrDefault(k => k.EndsWith($"/Maps/Worlds/{world}/{world}.umap", StringComparison.OrdinalIgnoreCase)) is { } persistent)
            packages.Add(persistent);
        else Console.WriteLine("WARN: persistent level not found");

        var grids = new Dictionary<(int, int), TerrainGrid>();
        var area = new HashSet<(int, int)>();           // tiles with ground built for play
        var landscape = new List<HeightPatch>();
        var items = new List<Item>();
        var geomOfShape = new Dictionary<Shape, SolidGeom>(ReferenceEqualityComparer.Instance);
        var geomOfMesh = new Dictionary<MeshCollision, SolidGeom>(ReferenceEqualityComparer.Instance);
        Tally skipped = new(), kept = new(), owners = new();
        int failed = 0, badPatches = 0, done = 0;
        bool Any(int tx, int ty) => true;

        foreach (var path in packages)
        {
            if (++done % 1000 == 0) Console.WriteLine($"  ... {done}/{packages.Count} packages, {clock.Elapsed.TotalSeconds:F0} s");
            List<Placement> placements;
            try
            {
                var pkg = p.LoadPackage(path);
                foreach (var t in terrain.Read(pkg))
                {
                    if (t.Check != "ok") { if (++badPatches <= 5) Console.WriteLine($"  bad terrain patch {t.Source} {t.Name}: {t.Check}"); continue; }
                    if (t.Source != "Gaea") { landscape.Add(t); continue; }
                    TerrainRaster.Patch(grids, Any, t, landscape: false);
                    double x1 = t.OriginX + (t.Cols - 1) * t.StepX, y1 = t.OriginY + (t.Rows - 1) * t.StepY;
                    for (int ty = (int)Math.Floor((t.OriginY + 1) / BakedTile.TileCm); ty <= (int)Math.Floor((y1 - 1) / BakedTile.TileCm); ty++)
                        for (int tx = (int)Math.Floor((t.OriginX + 1) / BakedTile.TileCm); tx <= (int)Math.Floor((x1 - 1) / BakedTile.TileCm); tx++)
                            area.Add((tx, ty));
                }
                placements = reader.Read(pkg).ToList();
            }
            catch (Exception ex)
            {
                if (++failed <= 5) Console.WriteLine($"  load failed {path}: {ex.GetType().Name}: {ex.Message}");
                continue;
            }
            foreach (var pl in placements)
            {
                long copies = Math.Max(pl.Instances.Count, 1);
                if (pl.Skip != null) { skipped.Add(pl.Skip, copies); continue; }
                var mesh = pl.Mesh!;
                if (pl.Verdict is not (CollisionRules.Verdict.Blocks or CollisionRules.Verdict.BlocksQueryOnly))
                {
                    skipped.Add(pl.Verdict switch
                    {
                        CollisionRules.Verdict.NoCollision => "collision off",
                        CollisionRules.Verdict.IgnoresExplosives => "collides, but ignores explosives",
                        _ => $"object type ignored by explosives",
                    }, copies);
                    if (mesh.IsGroundTile)
                    {
                        // Still ground built for play (buildings stand there); the Landscape is its terrain.
                        foreach (var inst in pl.Instances)
                            area.Add(((int)Math.Floor(inst.T.X / BakedTile.TileCm), (int)Math.Floor(inst.T.Y / BakedTile.TileCm)));
                        mesh.Triangles = null;
                    }
                    continue;
                }
                if (mesh.Problem != null) { skipped.Add($"blocks, mesh collision unreadable: {mesh.Problem}", copies); continue; }
                if (mesh.IsGroundTile)
                {
                    if (mesh.Triangles is not { } gt) { skipped.Add($"ground tile mesh, triangles unreadable: {mesh.TriangleProblem}", copies); continue; }
                    foreach (var inst in pl.Instances)
                    {
                        area.Add(((int)Math.Floor(inst.T.X / BakedTile.TileCm), (int)Math.Floor(inst.T.Y / BakedTile.TileCm)));
                        for (int k = 0; k < gt.TriangleCount; k++)
                            TerrainRaster.Triangle(grids, Any, inst.Apply(gt.Vertex(gt.Indices[k * 3])), inst.Apply(gt.Vertex(gt.Indices[k * 3 + 1])), inst.Apply(gt.Vertex(gt.Indices[k * 3 + 2])));
                    }
                    kept.Add("ground tile mesh -> terrain grid", copies);
                    mesh.Triangles = null;
                    continue;
                }
                var geoms = new List<SolidGeom>();
                if (mesh.ComplexAsSimple)
                {
                    if (mesh.Triangles is not { } tri) { skipped.Add($"blocks, collides with its triangles, unreadable: {mesh.TriangleProblem}", copies); continue; }
                    if (!geomOfMesh.TryGetValue(mesh, out var g)) geomOfMesh[mesh] = g = SolidGeom.FromTriMesh(tri);
                    geoms.Add(g);
                    kept.Add("triangle mesh (filled underside to top per column)", copies);
                }
                else
                {
                    if (mesh.Shapes.Count == 0) { skipped.Add("blocks, but has no simple shapes and does not use its triangles: nothing to hit", copies); continue; }
                    foreach (var s in mesh.Shapes)
                    {
                        if (!geomOfShape.TryGetValue(s, out var g)) geomOfShape[s] = g = SolidGeom.FromShape(s);
                        if (g.TriangleCount > 0) geoms.Add(g);
                    }
                    if (geoms.Count == 0) { skipped.Add("blocks, simple shapes degenerate", copies); continue; }
                    kept.Add("simple shapes", copies);
                }
                owners.Add(pl.OwnerClass, copies);
                foreach (var inst in pl.Instances)
                    foreach (var g in geoms)
                    {
                        double minX = double.MaxValue, minY = double.MaxValue, maxX = double.MinValue, maxY = double.MinValue, minZ = double.MaxValue, maxZ = double.MinValue;
                        var t = g.Tris;
                        for (int i = 0; i < t.Length; i += 3)
                        {
                            var q = inst.Apply(new Vec3(t[i], t[i + 1], t[i + 2]));
                            minX = Math.Min(minX, q.X); maxX = Math.Max(maxX, q.X); minY = Math.Min(minY, q.Y); maxY = Math.Max(maxY, q.Y);
                            minZ = Math.Min(minZ, q.Z); maxZ = Math.Max(maxZ, q.Z);
                        }
                        if (!(maxX - minX <= 100000 && maxY - minY <= 100000 && maxZ - minZ <= 100000)) { skipped.Add($"shape over 1 km ({g.Kind})", 1); continue; }
                        items.Add(new Item(g, inst, minX, minY, maxX, maxY));
                    }
            }
        }
        Console.WriteLine($"read {packages.Count - failed} of {packages.Count} packages in {clock.Elapsed.TotalSeconds:F0} s; {failed} failed to load; {badPatches} terrain patches failed their check");
        // Holes and the rim: a tile with no ground of its own but solids in it,
        // within two tiles of the playable ground, is baked too (on the Landscape).
        var withSolids = new HashSet<(int, int)>();
        foreach (var it in items)
            for (int ty = (int)Math.Floor(it.MinY / BakedTile.TileCm); ty <= (int)Math.Floor(it.MaxY / BakedTile.TileCm); ty++)
                for (int tx = (int)Math.Floor(it.MinX / BakedTile.TileCm); tx <= (int)Math.Floor(it.MaxX / BakedTile.TileCm); tx++)
                    withSolids.Add((tx, ty));
        int groundTiles = area.Count;
        var rim = withSolids.Where(k => !area.Contains(k) && Enumerable.Range(-2, 5).Any(dx => Enumerable.Range(-2, 5).Any(dy => area.Contains((k.Item1 + dx, k.Item2 + dy))))).ToList();
        area.UnionWith(rim);
        Console.WriteLine($"tiles: {groundTiles} with ground built for play, {rim.Count} more with solids within two tiles of it");
        if (only != null) area.IntersectWith(only);
        if (area.Count == 0) { Console.WriteLine("no tiles to bake"); return 1; }

        // The Landscape, at the vertices of the tiles being baked.
        foreach (var key in grids.Keys.Where(k => !area.Contains(k)).ToList()) grids.Remove(key);
        foreach (var t in landscape) TerrainRaster.Patch(grids, (tx, ty) => area.Contains((tx, ty)), t, landscape: true);
        landscape.Clear();

        // Solids to the tiles they overlap.
        var perTile = new Dictionary<(int, int), List<int>>();
        long outside = 0;
        for (int i = 0; i < items.Count; i++)
        {
            var it = items[i];
            bool any = false;
            for (int ty = (int)Math.Floor(it.MinY / BakedTile.TileCm); ty <= (int)Math.Floor(it.MaxY / BakedTile.TileCm); ty++)
                for (int tx = (int)Math.Floor(it.MinX / BakedTile.TileCm); tx <= (int)Math.Floor(it.MaxX / BakedTile.TileCm); tx++)
                {
                    if (!area.Contains((tx, ty))) continue;
                    if (!perTile.TryGetValue((tx, ty), out var l)) perTile[(tx, ty)] = l = [];
                    l.Add(i); any = true;
                }
            if (!any) outside++;
        }

        // Write. The manifest goes last, so an interrupted bake reads as "no map data".
        var tilesDir = Path.Combine(outDir, "tiles");
        Directory.CreateDirectory(tilesDir);
        var manifestPath = Path.Combine(outDir, "manifest.json");
        if (File.Exists(manifestPath)) File.Delete(manifestPath);
        if (only == null) foreach (var f in Directory.GetFiles(tilesDir, "*.wgt")) File.Delete(f);

        long bytes = 0, columns = 0, spans = 0, noTerrain = 0;
        int written = 0, maxSpans = 0;
        var biggest = new ConcurrentBag<(long Size, (int, int) Key)>();
        var bakeClock = Stopwatch.StartNew();
        Parallel.ForEach(area, new ParallelOptions { MaxDegreeOfParallelism = Environment.ProcessorCount }, key =>
        {
            var tile = new BakedTile { Tx = key.Item1, Ty = key.Item2 };
            var g = grids.GetValueOrDefault(key);
            if (g == null) Interlocked.Increment(ref noTerrain);
            TerrainGrid.Fill(tile, i => g == null ? float.NaN : g.Height(i));
            var vox = new TileVoxels(key.Item1, key.Item2, fineCm);
            if (perTile.TryGetValue(key, out var mine))
                foreach (var i in mine) { var it = items[i]; vox.Add(it.Geom, it.Xf); }
            vox.Finish(tile);
            var data = TileWriter.Write(tile, fineCm);
            File.WriteAllBytes(Path.Combine(tilesDir, $"{key.Item1}_{key.Item2}.wgt"), data);
            Interlocked.Add(ref bytes, data.Length);
            Interlocked.Add(ref columns, tile.Columns.Count);
            Interlocked.Add(ref spans, tile.SpanCount);
            Interlocked.Increment(ref written);
            int deepest = tile.Columns.Count == 0 ? 0 : tile.Columns.Values.Max(c => c.Length);
            int seen;
            while (deepest > (seen = maxSpans) && Interlocked.CompareExchange(ref maxSpans, deepest, seen) != seen) { }
            biggest.Add((data.Length, key));
        });

        var manifest = new Manifest
        {
            World = world, BakedUtc = DateTime.UtcNow, FineCm = fineCm,
            BuildId = Manifest.BuildIdOf(game), Sources = Manifest.SourcesOf(game),
        };
        if (only == null) File.WriteAllText(manifestPath, manifest.ToJson());
        else Console.WriteLine("partial bake (--tiles): manifest not written");

        Console.WriteLine($"\nsolids placed: {items.Count} ({outside} wholly outside the baked area); distinct shapes {geomOfShape.Count}, triangle meshes {geomOfMesh.Count}");
        kept.Print("\nbaked (copies of a mesh):");
        skipped.Print("\nskipped, by reason:");
        owners.Print("\nactor classes owning the baked solids:", 12);
        Console.WriteLine($"\n{world}: {written} tiles ({noTerrain} with no terrain height at all), {columns} fine columns at {fineCm} cm, {spans} spans, " +
                          $"most spans in one column {maxSpans}; {bytes / 1048576.0:F1} MiB on disk; voxelized in {bakeClock.Elapsed.TotalSeconds:F0} s; total {clock.Elapsed.TotalSeconds:F0} s");
        Console.WriteLine("largest tiles: " + string.Join(", ", biggest.OrderByDescending(b => b.Size).Take(5).Select(b => $"({b.Key.Item1},{b.Key.Item2}) {b.Size / 1024} KiB")));
        Console.WriteLine($"build id {manifest.BuildId ?? "(none)"}, {manifest.Sources.Count} source containers fingerprinted");
        return failed == 0 && badPatches == 0 ? 0 : 1;
    }
}
