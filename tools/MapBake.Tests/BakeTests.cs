using CUE4Parse.UE4.Objects.Core.Math;
using MapBake;

namespace MapBake.Tests;

public class BakeTests
{
    private const int Fine = 25;

    private static string RepoFile(string relative)
    {
        for (var dir = new DirectoryInfo(AppContext.BaseDirectory); dir != null; dir = dir.Parent)
        {
            var f = Path.Combine(dir.FullName, relative);
            if (File.Exists(f)) return f;
        }
        throw new FileNotFoundException(relative);
    }

    // The same tile as MakeTile() in tests/MapTileChecks.h.
    private static BakedTile GoldenContents()
    {
        var t = new BakedTile { Tx = 3, Ty = -2, BaseZ = -1234.5f };
        for (int j = 0; j < BakedTile.TerrainN; j++)
            for (int i = 0; i < BakedTile.TerrainN; i++)
                t.Terrain[j * BakedTile.TerrainN + i] = (ushort)(100 + i * 3 + j * 7);
        t.Columns[0 * 256 + 0] = [(10, 40)];
        t.Columns[200 * 256 + 17] = [(0, 75), (125, 150)];
        t.Columns[255 * 256 + 255] = [(5, 6), (20, 30), (900, 65535)];
        return t;
    }

    private static BakedTile Flat(int tx = 0, int ty = 0, float z = 0)
    {
        var t = new BakedTile { Tx = tx, Ty = ty, BaseZ = z };
        return t;
    }

    private static TileVoxels Voxels(params (double cx, double cy, double cz, double x, double y, double z)[] boxes)
    {
        var v = new TileVoxels(0, 0, Fine);
        foreach (var b in boxes)
            v.Add(SolidGeom.FromShape(Shape.Box(new FVector((float)b.cx, (float)b.cy, (float)b.cz), default, b.x, b.y, b.z)), Affine.Identity);
        return v;
    }

    private static (ushort, ushort)[]? Col(BakedTile t, int cx, int cy) => t.Columns.TryGetValue(cy * 256 + cx, out var s) ? s : null;

    [Fact]
    public void GoldenTileMatches()
    {
        var golden = File.ReadAllBytes(RepoFile(Path.Combine("tests", "fixtures", "maptile-golden.wgt")));
        Assert.Equal(golden, TileWriter.Write(GoldenContents(), Fine));
        var back = TileWriter.Read(golden, Fine);
        Assert.NotNull(back);
        Assert.Equal(TileWriter.Write(back!, Fine), golden);
        Assert.Null(TileWriter.Read(golden[..^1], Fine));
        Assert.Null(TileWriter.Read(golden, 50));
    }

    [Fact]
    public void VoxelizeBox()
    {
        // 2 x 2 x 3 m with its corner at (10, 10, 0) m.
        var v = Voxels((1100, 1100, 150, 200, 200, 300));
        var t = Flat();
        v.Finish(t);
        Assert.Equal(64, t.Columns.Count);
        for (int cy = 40; cy < 48; cy++)
            for (int cx = 40; cx < 48; cx++)
                Assert.Equal(new (ushort, ushort)[] { (0, 150) }, Col(t, cx, cy));
        Assert.Null(Col(t, 39, 40));
        Assert.Null(Col(t, 48, 40));
        Assert.Null(Col(t, 40, 39));
        Assert.Null(Col(t, 40, 48));
    }

    [Fact]
    public void VoxelizeYawedBoxStaysInsideItsFootprint()
    {
        var v = new TileVoxels(0, 0, Fine);
        v.Add(SolidGeom.FromShape(Shape.Box(new FVector(3200, 3200, 50), new FRotator(0, 45, 0), 400, 400, 100)), Affine.Identity);
        var t = Flat();
        v.Finish(t);
        // Diagonal half-width 283 cm: the column at the centre is solid, one past the corner along X is not.
        Assert.NotNull(Col(t, 128, 128));
        Assert.Null(Col(t, (int)((3200 + 310) / 25), 128));
        Assert.NotNull(Col(t, (int)((3200 + 270) / 25), 128));
        // Along the box's own axis (45 deg) the box reaches only 200 cm: corner of the axis-aligned bound is open.
        Assert.Null(Col(t, (int)((3200 + 260) / 25), (int)((3200 + 260) / 25)));
    }

    [Fact]
    public void VoxelizeWallWithWindow()
    {
        // A 4 m wall, 20 cm thick, 3 m high, with a 1 x 1 m opening from 1 to 2 m up at x 11..12 m.
        var v = Voxels(
            (1050, 1010, 150, 100, 20, 300),   // left of the opening
            (1300, 1010, 150, 200, 20, 300),   // right of it
            (1150, 1010, 50, 100, 20, 100),    // below
            (1150, 1010, 250, 100, 20, 100));  // above
        var t = Flat();
        v.Finish(t);
        for (int cx = 44; cx < 48; cx++)
            Assert.Equal(new (ushort, ushort)[] { (0, 50), (100, 150) }, Col(t, cx, 40));
        Assert.Equal(new (ushort, ushort)[] { (0, 150) }, Col(t, 43, 40));
        Assert.Equal(new (ushort, ushort)[] { (0, 150) }, Col(t, 48, 40));
        Assert.Null(Col(t, 44, 41));
    }

    [Fact]
    public void ThinRoofIsThickenedDownward()
    {
        var v = Voxels((1000, 1000, 400, 100, 100, 4));   // 4 cm slab, top at 402 cm
        var t = Flat();
        v.Finish(t);
        var s = Col(t, 40, 40)!;
        Assert.Single(s);
        Assert.Equal(201, s[0].Item2);
        Assert.Equal(201 - 15, s[0].Item1);
    }

    [Fact]
    public void SolidsBelowTheTerrainAreDropped()
    {
        var v = Voxels((1000, 1000, 50, 100, 100, 100), (2000, 2000, 50, 100, 100, 100));
        var t = Flat();
        // Terrain 2 m up everywhere: the first box (0..100 cm) is buried.
        Array.Fill(t.Terrain, (ushort)100);
        v.Finish(t);
        Assert.Empty(t.Columns);
    }

    [Fact]
    public void ConvexHullOfABox()
    {
        var box = Shape.Box(new FVector(0, 0, 0), default, 2, 4, 6);
        var tris = ConvexHull.Triangles(box.Points);
        Assert.Equal(12 * 9, tris.Length);
        // Outward: every face's normal points away from the centre.
        for (int i = 0; i < tris.Length; i += 9)
        {
            var a = new Vec3(tris[i], tris[i + 1], tris[i + 2]); var b = new Vec3(tris[i + 3], tris[i + 4], tris[i + 5]); var c = new Vec3(tris[i + 6], tris[i + 7], tris[i + 8]);
            var e1 = b - a; var e2 = c - a;
            var n = new Vec3(e1.Y * e2.Z - e1.Z * e2.Y, e1.Z * e2.X - e1.X * e2.Z, e1.X * e2.Y - e1.Y * e2.X);
            var mid = (a + b + c) * (1.0 / 3);
            Assert.True(n.X * mid.X + n.Y * mid.Y + n.Z * mid.Z > 0);
        }
        // A flat set still gives its polygon.
        var flat = ConvexHull.Triangles(new[] { new Vec3(0, 0, 0), new Vec3(10, 0, 0), new Vec3(10, 10, 0), new Vec3(0, 10, 0) });
        Assert.Equal(2 * 9, flat.Length);
    }

    [Fact]
    public void TerrainTopSurface()
    {
        // z = 0.5 x + 0.25 y + 300 over tile (0, 0), as two triangles, plus a skirt hanging below the edge.
        static Vec3 P(double x, double y) => new(x, y, 0.5 * x + 0.25 * y + 300);
        var grids = new Dictionary<(int, int), TerrainGrid>();
        bool Want(int tx, int ty) => tx == 0 && ty == 0;
        TerrainRaster.Triangle(grids, Want, P(0, 0), P(6400, 0), P(6400, 6400));
        TerrainRaster.Triangle(grids, Want, P(0, 0), P(6400, 6400), P(0, 6400));
        TerrainRaster.Triangle(grids, Want, P(0, 0), P(6400, 0), new Vec3(3200, 0, -500));
        Assert.Single(grids);
        var g = grids[(0, 0)];
        var t = new BakedTile();
        TerrainGrid.Fill(t, g.Height);
        Assert.Equal(300f, t.BaseZ);
        for (int j = 0; j < 65; j++)
            for (int i = 0; i < 65; i++)
                Assert.InRange(TileWriter.TerrainZ(t, i * 100, j * 100) - (0.5 * i * 100 + 0.25 * j * 100 + 300), -2, 2);
    }

    [Fact]
    public void TerrainHigherLayerWinsAndLandscapeFillsGaps()
    {
        var g = new TerrainGrid();
        g.Fine[0] = 100; g.Land[0] = 50;
        g.Fine[1] = 100; g.Land[1] = 150;
        g.Land[2] = 70;
        Assert.Equal(100f, g.Height(0));
        Assert.Equal(150f, g.Height(1));
        Assert.Equal(70f, g.Height(2));
        Assert.True(float.IsNaN(g.Height(3)));
    }

    [Fact]
    public void TerrainEdgeVertexGoesToBothTiles()
    {
        var patch = new HeightPatch("Gaea", "t", 6400, 0, 50, 50, 3, 3, Enumerable.Repeat(123f, 9).ToArray(), "ok");
        var grids = new Dictionary<(int, int), TerrainGrid>();
        TerrainRaster.Patch(grids, (_, _) => true, patch, landscape: false);
        Assert.Equal(123f, grids[(1, 0)].Fine[0]);
        Assert.Equal(123f, grids[(0, 0)].Fine[64]);
        Assert.Equal(123f, grids[(1, 0)].Fine[65 + 1]);
    }

    [Fact]
    public void ManifestStale()
    {
        var dir = Directory.CreateTempSubdirectory("mapbake-test");
        try
        {
            var paks = Directory.CreateDirectory(Path.Combine(dir.FullName, "Wardogs", "Content", "Paks"));
            var a = Path.Combine(paks.FullName, "a.utoc"); var b = Path.Combine(paks.FullName, "b.ucas");
            File.WriteAllBytes(a, new byte[10]); File.WriteAllBytes(b, new byte[20]);
            File.WriteAllBytes(Path.Combine(paks.FullName, "notes.txt"), new byte[3]);
            var when = new DateTime(2026, 12, 1, 10, 0, 0, DateTimeKind.Utc);
            File.SetLastWriteTimeUtc(a, when); File.SetLastWriteTimeUtc(b, when);

            var m = new Manifest { World = "Europe", BakedUtc = when, FineCm = 25, BuildId = null, Sources = Manifest.SourcesOf(dir.FullName) };
            Assert.Equal(2, m.Sources.Count);
            Assert.Equal("Wardogs/Content/Paks/a.utoc", m.Sources[0].Path);
            var back = Manifest.Parse(m.ToJson());
            Assert.Contains("\"buildId\": null", m.ToJson());
            Assert.True(back.Matches(dir.FullName));

            File.WriteAllBytes(a, new byte[11]); File.SetLastWriteTimeUtc(a, when);
            Assert.False(back.Matches(dir.FullName));
            File.WriteAllBytes(a, new byte[10]); File.SetLastWriteTimeUtc(a, when.AddSeconds(5));
            Assert.False(back.Matches(dir.FullName));
            File.SetLastWriteTimeUtc(a, when);
            Assert.True(back.Matches(dir.FullName));
        }
        finally { dir.Delete(true); }
    }
}
