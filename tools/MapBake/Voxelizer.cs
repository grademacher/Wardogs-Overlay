namespace MapBake;

// A solid as triangles in its own space (cm, 9 floats per triangle). In each
// fine column it is filled from the lowest to the highest point of its surface
// there. That is exact for a convex shape (every simple collision shape is
// one); a triangle-collision mesh is treated as a lump, solid from its
// underside to its top in each column.
internal sealed class SolidGeom
{
    public readonly float[] Tris;
    public readonly string Kind;
    public SolidGeom(float[] tris, string kind) { Tris = tris; Kind = kind; }
    public int TriangleCount => Tris.Length / 9;

    public static SolidGeom FromShape(Shape s) => new(ConvexHull.Triangles(s.Points), s.Kind);

    public static SolidGeom FromTriMesh(TriMesh m)
    {
        var t = new float[m.TriangleCount * 9];
        for (int i = 0; i < m.Indices.Length; i++)
        {
            int v = m.Indices[i];
            t[i * 3] = m.Vertices[v * 3]; t[i * 3 + 1] = m.Vertices[v * 3 + 1]; t[i * 3 + 2] = m.Vertices[v * 3 + 2];
        }
        return new SolidGeom(t, "triangle mesh");
    }
}

// Collects, for one 64 m tile, each solid's height range in each fine column,
// then merges them into the tile's spans.
internal sealed class TileVoxels
{
    // Spans thinner than this are extended downward: the arc is probed every
    // 25 cm, so a thinner roof could be stepped over.
    public const double MinThicknessCm = 30;
    private const double Edge = 0.01;   // cm; a face lying exactly on a column edge does not fill the next column

    public readonly int Tx, Ty, FineCm, PerTile;
    private readonly double _x0, _y0;
    private readonly Dictionary<int, List<(double Lo, double Hi)>> _ranges = new();
    private readonly Dictionary<int, (double Lo, double Hi)> _scratch = new();
    private readonly double[] _poly = new double[3 * 16], _tmp = new double[3 * 16];

    public TileVoxels(int tx, int ty, int fineCm)
    {
        Tx = tx; Ty = ty; FineCm = fineCm; PerTile = TileWriter.PerTile(fineCm);
        _x0 = tx * BakedTile.TileCm; _y0 = ty * BakedTile.TileCm;
    }

    public int ColumnsTouched => _ranges.Count;

    public void Add(SolidGeom g, Affine xf)
    {
        _scratch.Clear();
        var tri = g.Tris;
        Span<double> w = stackalloc double[9];
        for (int t = 0; t < tri.Length; t += 9)
        {
            for (int k = 0; k < 3; k++)
            {
                var p = xf.Apply(new Vec3(tri[t + k * 3], tri[t + k * 3 + 1], tri[t + k * 3 + 2]));
                w[k * 3] = p.X - _x0; w[k * 3 + 1] = p.Y - _y0; w[k * 3 + 2] = p.Z;
            }
            AddTriangle(w);
        }
        foreach (var (col, r) in _scratch)
        {
            if (!_ranges.TryGetValue(col, out var list)) _ranges[col] = list = [];
            list.Add(r);
        }
    }

    private void AddTriangle(ReadOnlySpan<double> w)
    {
        double minX = Math.Min(w[0], Math.Min(w[3], w[6])), maxX = Math.Max(w[0], Math.Max(w[3], w[6]));
        double minY = Math.Min(w[1], Math.Min(w[4], w[7])), maxY = Math.Max(w[1], Math.Max(w[4], w[7]));
        int c0 = Math.Max(0, (int)Math.Floor((minX + Edge) / FineCm)), c1 = Math.Min(PerTile - 1, (int)Math.Floor((maxX - Edge) / FineCm));
        int r0 = Math.Max(0, (int)Math.Floor((minY + Edge) / FineCm)), r1 = Math.Min(PerTile - 1, (int)Math.Floor((maxY - Edge) / FineCm));
        if (c0 > c1 || r0 > r1) return;
        for (int r = r0; r <= r1; r++)
            for (int c = c0; c <= c1; c++)
            {
                if (!ClipZ(w, c * FineCm + Edge, (c + 1) * FineCm - Edge, r * FineCm + Edge, (r + 1) * FineCm - Edge, out double lo, out double hi)) continue;
                int col = r * PerTile + c;
                _scratch[col] = _scratch.TryGetValue(col, out var cur) ? (Math.Min(cur.Lo, lo), Math.Max(cur.Hi, hi)) : (lo, hi);
            }
    }

    // The z range of the part of a triangle inside an axis-aligned square
    // (Sutherland-Hodgman against the four sides; works for triangles seen
    // edge-on from above, too).
    private bool ClipZ(ReadOnlySpan<double> w, double x0, double x1, double y0, double y1, out double lo, out double hi)
    {
        lo = hi = 0;
        var a = _poly; var b = _tmp;
        for (int i = 0; i < 9; i++) a[i] = w[i];
        int n = 3;
        n = Clip(a, n, b, 0, x0, +1); if (n == 0) return false;
        n = Clip(b, n, a, 0, x1, -1); if (n == 0) return false;
        n = Clip(a, n, b, 1, y0, +1); if (n == 0) return false;
        n = Clip(b, n, a, 1, y1, -1); if (n == 0) return false;
        lo = double.MaxValue; hi = double.MinValue;
        for (int i = 0; i < n; i++) { lo = Math.Min(lo, a[i * 3 + 2]); hi = Math.Max(hi, a[i * 3 + 2]); }
        return true;
    }

    // Keeps the part where sign * (p[axis] - limit) >= 0.
    private static int Clip(double[] src, int n, double[] dst, int axis, double limit, int sign)
    {
        int m = 0;
        for (int i = 0; i < n; i++)
        {
            int j = (i + 1) % n;
            double di = sign * (src[i * 3 + axis] - limit), dj = sign * (src[j * 3 + axis] - limit);
            if (di >= 0) { dst[m * 3] = src[i * 3]; dst[m * 3 + 1] = src[i * 3 + 1]; dst[m * 3 + 2] = src[i * 3 + 2]; m++; }
            if ((di >= 0) != (dj >= 0) && m < 15)
            {
                double t = di / (di - dj);
                for (int k = 0; k < 3; k++) dst[m * 3 + k] = src[i * 3 + k] + t * (src[j * 3 + k] - src[i * 3 + k]);
                m++;
            }
            if (m >= 15) break;
        }
        return m;
    }

    // Turns the collected ranges into the tile's spans: quantized to 2 cm
    // above the tile's base (bottoms down, tops up), merged where they touch,
    // thin ones thickened, and anything wholly below the terrain dropped.
    public void Finish(BakedTile tile)
    {
        tile.Columns.Clear();
        int minUnits = (int)Math.Ceiling(MinThicknessCm / BakedTile.HeightUnitCm);
        var units = new List<(int B, int T)>();
        foreach (var (col, list) in _ranges)
        {
            int cx = col % PerTile, cy = col / PerTile;
            // Lowest terrain over the column (bilinear: lowest at a corner).
            double ground = double.MaxValue;
            for (int k = 0; k < 4; k++)
                ground = Math.Min(ground, TileWriter.TerrainZ(tile, _x0 + (cx + (k & 1)) * FineCm, _y0 + (cy + (k >> 1)) * FineCm));
            units.Clear();
            foreach (var (lo, hi) in list)
            {
                if (hi < ground) continue;
                int b = (int)Math.Floor((lo - tile.BaseZ) / BakedTile.HeightUnitCm), t = (int)Math.Ceiling((hi - tile.BaseZ) / BakedTile.HeightUnitCm);
                if (t - b < minUnits) b = t - minUnits;
                b = Math.Clamp(b, 0, ushort.MaxValue); t = Math.Clamp(t, 0, ushort.MaxValue);
                if (t < b) continue;
                units.Add((b, t));
            }
            if (units.Count == 0) continue;
            units.Sort();
            var merged = new List<(int B, int T)>();
            foreach (var u in units)
            {
                if (merged.Count > 0 && u.B <= merged[^1].T + 1) merged[^1] = (merged[^1].B, Math.Max(merged[^1].T, u.T));
                else merged.Add(u);
            }
            // At most 255 spans a column: close the smallest gaps first.
            while (merged.Count > 255)
            {
                int best = 0;
                for (int i = 1; i < merged.Count - 1; i++)
                    if (merged[i + 1].B - merged[i].T < merged[best + 1].B - merged[best].T) best = i;
                merged[best] = (merged[best].B, merged[best + 1].T);
                merged.RemoveAt(best + 1);
            }
            tile.Columns[col] = merged.Select(m => ((ushort)m.B, (ushort)m.T)).ToArray();
        }
    }
}

// Convex hull of a point set as outward triangles (9 floats each). A flat set
// gives its polygon, triangulated; fewer than three distinct points give nothing.
internal static class ConvexHull
{
    public static float[] Triangles(IReadOnlyList<Vec3> input)
    {
        var pts = Dedupe(input);
        if (pts.Count < 3) return [];
        double scale = 0;
        foreach (var p in pts) scale = Math.Max(scale, Math.Max(Math.Abs(p.X), Math.Max(Math.Abs(p.Y), Math.Abs(p.Z))));
        double eps = Math.Max(1e-9, scale * 1e-9) * 1000;

        // Starting tetrahedron.
        int i0 = 0;
        for (int i = 1; i < pts.Count; i++) if (pts[i].X < pts[i0].X) i0 = i;
        int i1 = Farthest(pts, i => Len(pts[i] - pts[i0]));
        int i2 = Farthest(pts, i => Len(Cross(pts[i1] - pts[i0], pts[i] - pts[i0])));
        var n012 = Cross(pts[i1] - pts[i0], pts[i2] - pts[i0]);
        if (Len(pts[i1] - pts[i0]) <= eps || Len(n012) <= eps * Len(pts[i1] - pts[i0])) return [];   // collinear
        var unit = n012 * (1 / Len(n012));
        int i3 = Farthest(pts, i => Math.Abs(Dot(unit, pts[i] - pts[i0])));
        if (Math.Abs(Dot(unit, pts[i3] - pts[i0])) <= eps) return Flat(pts, unit);

        var faces = new List<(int A, int B, int C)>();
        var centroid = (pts[i0] + pts[i1] + pts[i2] + pts[i3]) * 0.25;
        void AddFace(int a, int b, int c)
        {
            var n = Cross(pts[b] - pts[a], pts[c] - pts[a]);
            if (Dot(n, pts[a] - centroid) < 0) (b, c) = (c, b);
            faces.Add((a, b, c));
        }
        AddFace(i0, i1, i2); AddFace(i0, i1, i3); AddFace(i0, i2, i3); AddFace(i1, i2, i3);

        for (int pi = 0; pi < pts.Count; pi++)
        {
            if (pi == i0 || pi == i1 || pi == i2 || pi == i3) continue;
            var p = pts[pi];
            var visible = new List<int>();
            for (int f = 0; f < faces.Count; f++)
            {
                var (a, b, c) = faces[f];
                var n = Cross(pts[b] - pts[a], pts[c] - pts[a]);
                double ln = Len(n);
                if (ln > 0 && Dot(n, p - pts[a]) / ln > eps) visible.Add(f);
            }
            if (visible.Count == 0) continue;
            var edges = new HashSet<(int, int)>();
            foreach (var f in visible) { var (a, b, c) = faces[f]; edges.Add((a, b)); edges.Add((b, c)); edges.Add((c, a)); }
            var horizon = edges.Where(e => !edges.Contains((e.Item2, e.Item1))).ToList();
            var keep = new List<(int, int, int)>(faces.Count);
            var vis = new HashSet<int>(visible);
            for (int f = 0; f < faces.Count; f++) if (!vis.Contains(f)) keep.Add(faces[f]);
            faces = keep;
            foreach (var (a, b) in horizon) faces.Add((a, b, pi));
        }
        var outTris = new float[faces.Count * 9];
        for (int f = 0; f < faces.Count; f++)
        {
            var (a, b, c) = faces[f];
            Put(outTris, f * 9, pts[a]); Put(outTris, f * 9 + 3, pts[b]); Put(outTris, f * 9 + 6, pts[c]);
        }
        return outTris;
    }

    private static float[] Flat(List<Vec3> pts, Vec3 normal)
    {
        // Project onto the plane, take the 2D hull, fan it.
        var u = Len(Cross(normal, new Vec3(1, 0, 0))) > 0.1 ? Cross(normal, new Vec3(1, 0, 0)) : Cross(normal, new Vec3(0, 1, 0));
        u = u * (1 / Len(u));
        var v = Cross(normal, u);
        var order = Enumerable.Range(0, pts.Count).Select(i => (I: i, X: Dot(pts[i], u), Y: Dot(pts[i], v))).OrderBy(q => q.X).ThenBy(q => q.Y).ToList();
        static double C((int I, double X, double Y) o, (int I, double X, double Y) a, (int I, double X, double Y) b) => (a.X - o.X) * (b.Y - o.Y) - (a.Y - o.Y) * (b.X - o.X);
        var hull = new List<(int I, double X, double Y)>();
        for (int pass = 0; pass < 2; pass++)
        {
            int start = hull.Count;
            foreach (var q in pass == 0 ? order : Enumerable.Reverse(order))
            {
                while (hull.Count - start >= 2 && C(hull[^2], hull[^1], q) <= 0) hull.RemoveAt(hull.Count - 1);
                hull.Add(q);
            }
            hull.RemoveAt(hull.Count - 1);
        }
        if (hull.Count < 3) return [];
        var t = new float[(hull.Count - 2) * 9];
        for (int k = 1; k + 1 < hull.Count; k++)
        {
            Put(t, (k - 1) * 9, pts[hull[0].I]); Put(t, (k - 1) * 9 + 3, pts[hull[k].I]); Put(t, (k - 1) * 9 + 6, pts[hull[k + 1].I]);
        }
        return t;
    }

    private static List<Vec3> Dedupe(IReadOnlyList<Vec3> input)
    {
        var seen = new HashSet<(long, long, long)>();
        var outp = new List<Vec3>();
        foreach (var p in input)
        {
            if (!double.IsFinite(p.X) || !double.IsFinite(p.Y) || !double.IsFinite(p.Z)) continue;
            if (seen.Add(((long)Math.Round(p.X * 1000), (long)Math.Round(p.Y * 1000), (long)Math.Round(p.Z * 1000)))) outp.Add(p);
        }
        return outp;
    }

    private static int Farthest(List<Vec3> pts, Func<int, double> d)
    {
        int best = 0; double bd = -1;
        for (int i = 0; i < pts.Count; i++) { double v = d(i); if (v > bd) { bd = v; best = i; } }
        return best;
    }
    private static void Put(float[] t, int at, Vec3 p) { t[at] = (float)p.X; t[at + 1] = (float)p.Y; t[at + 2] = (float)p.Z; }
    private static Vec3 Cross(Vec3 a, Vec3 b) => new(a.Y * b.Z - a.Z * b.Y, a.Z * b.X - a.X * b.Z, a.X * b.Y - a.Y * b.X);
    private static double Dot(Vec3 a, Vec3 b) => a.X * b.X + a.Y * b.Y + a.Z * b.Z;
    private static double Len(Vec3 a) => Math.Sqrt(Dot(a, a));
}

// The terrain of one tile before quantizing: the fine ground layer (ground tile
// mesh or Gaea heights) and the Landscape, NaN where a layer has no height.
internal sealed class TerrainGrid
{
    public readonly float[] Fine = Filled(), Land = Filled();
    private static float[] Filled() { var a = new float[BakedTile.TerrainN * BakedTile.TerrainN]; Array.Fill(a, float.NaN); return a; }

    // Rule (pending a live check): the fine layer where there is one, but the
    // Landscape where it is higher; the Landscape alone elsewhere.
    public float Height(int i)
    {
        float f = Fine[i], l = Land[i];
        if (float.IsNaN(f)) return l;
        if (float.IsNaN(l)) return f;
        return Math.Max(f, l);
    }

    // Quantizes into a baked tile: BaseZ is the lowest height, floored to the cm.
    public static void Fill(BakedTile tile, Func<int, float> height)
    {
        int n = BakedTile.TerrainN * BakedTile.TerrainN;
        double lo = double.MaxValue;
        for (int i = 0; i < n; i++) { float h = height(i); if (!float.IsNaN(h)) lo = Math.Min(lo, h); }
        if (lo == double.MaxValue) lo = 0;
        tile.BaseZ = (float)Math.Floor(lo);
        for (int i = 0; i < n; i++)
        {
            float h = height(i);
            double u = float.IsNaN(h) ? 0 : Math.Round((h - tile.BaseZ) / BakedTile.HeightUnitCm);
            tile.Terrain[i] = (ushort)Math.Clamp(u, 0, ushort.MaxValue);
        }
    }
}

// Writes the top surface of world-space triangles into the fine layer of the
// terrain grids they cover (the highest surface wins at each 1 m vertex).
internal static class TerrainRaster
{
    public static void Triangle(Dictionary<(int, int), TerrainGrid> grids, Func<int, int, bool> wanted, Vec3 a, Vec3 b, Vec3 c)
    {
        double det = (b.X - a.X) * (c.Y - a.Y) - (b.Y - a.Y) * (c.X - a.X);
        if (Math.Abs(det) < 1e-6) return;   // seen edge-on from above (a skirt): no top surface
        int gx0 = (int)Math.Ceiling(Math.Min(a.X, Math.Min(b.X, c.X)) / BakedTile.TerrainCm - 1e-9);
        int gx1 = (int)Math.Floor(Math.Max(a.X, Math.Max(b.X, c.X)) / BakedTile.TerrainCm + 1e-9);
        int gy0 = (int)Math.Ceiling(Math.Min(a.Y, Math.Min(b.Y, c.Y)) / BakedTile.TerrainCm - 1e-9);
        int gy1 = (int)Math.Floor(Math.Max(a.Y, Math.Max(b.Y, c.Y)) / BakedTile.TerrainCm + 1e-9);
        for (int gy = gy0; gy <= gy1; gy++)
            for (int gx = gx0; gx <= gx1; gx++)
            {
                double x = gx * BakedTile.TerrainCm, y = gy * BakedTile.TerrainCm;
                double u = ((x - a.X) * (c.Y - a.Y) - (y - a.Y) * (c.X - a.X)) / det;
                double v = ((b.X - a.X) * (y - a.Y) - (b.Y - a.Y) * (x - a.X)) / det;
                const double tol = 1e-6;
                if (u < -tol || v < -tol || u + v > 1 + tol) continue;
                float z = (float)(a.Z + u * (b.Z - a.Z) + v * (c.Z - a.Z));
                Vertex(grids, wanted, gx, gy, (g, i) => { if (!(g.Fine[i] >= z)) g.Fine[i] = z; });
            }
    }

    // Height samples on a regular grid (Gaea tiles, Landscape components),
    // bilinear at each 1 m vertex they cover.
    public static void Patch(Dictionary<(int, int), TerrainGrid> grids, Func<int, int, bool> wanted, HeightPatch p, bool landscape)
    {
        if (p.Z.Length == 0) return;
        double x1 = p.OriginX + (p.Cols - 1) * p.StepX, y1 = p.OriginY + (p.Rows - 1) * p.StepY;
        int gx0 = (int)Math.Ceiling(p.OriginX / BakedTile.TerrainCm - 1e-6), gx1 = (int)Math.Floor(x1 / BakedTile.TerrainCm + 1e-6);
        int gy0 = (int)Math.Ceiling(p.OriginY / BakedTile.TerrainCm - 1e-6), gy1 = (int)Math.Floor(y1 / BakedTile.TerrainCm + 1e-6);
        for (int gy = gy0; gy <= gy1; gy++)
            for (int gx = gx0; gx <= gx1; gx++)
            {
                double fx = Math.Clamp((gx * BakedTile.TerrainCm - p.OriginX) / p.StepX, 0, p.Cols - 1);
                double fy = Math.Clamp((gy * BakedTile.TerrainCm - p.OriginY) / p.StepY, 0, p.Rows - 1);
                int ix = Math.Min((int)fx, p.Cols - 2), iy = Math.Min((int)fy, p.Rows - 2);
                double tx = fx - ix, ty = fy - iy;
                double H(int i, int j) => p.Z[j * p.Cols + i];
                float z = (float)((H(ix, iy) * (1 - tx) + H(ix + 1, iy) * tx) * (1 - ty) + (H(ix, iy + 1) * (1 - tx) + H(ix + 1, iy + 1) * tx) * ty);
                if (landscape) Vertex(grids, wanted, gx, gy, (g, i) => { if (!(g.Land[i] >= z)) g.Land[i] = z; });
                else Vertex(grids, wanted, gx, gy, (g, i) => { if (!(g.Fine[i] >= z)) g.Fine[i] = z; });
            }
    }

    // A global 1 m vertex belongs to up to four tiles (on their shared edges).
    private static void Vertex(Dictionary<(int, int), TerrainGrid> grids, Func<int, int, bool> wanted, int gx, int gy, Action<TerrainGrid, int> set)
    {
        const int per = BakedTile.TerrainN - 1;
        int tx = Math.DivRem(gx, per, out int lx), ty = Math.DivRem(gy, per, out int ly);
        if (lx < 0) { tx--; lx += per; }
        if (ly < 0) { ty--; ly += per; }
        for (int dx = 0; dx <= (lx == 0 ? 1 : 0); dx++)
            for (int dy = 0; dy <= (ly == 0 ? 1 : 0); dy++)
            {
                int ttx = tx - dx, tty = ty - dy;
                if (!wanted(ttx, tty)) continue;
                if (!grids.TryGetValue((ttx, tty), out var g)) grids[(ttx, tty)] = g = new TerrainGrid();
                set(g, (ly + dy * per) * BakedTile.TerrainN + lx + dx * per);
            }
    }
}
