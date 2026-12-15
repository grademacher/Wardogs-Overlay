namespace MapBake;

// One baked 64 m tile in the overlay's format (src/core/MapTiles.h, 'WGT1'):
// a 65 x 65 terrain height grid (1 m apart) and sparse fine solid-span
// columns. Heights are in 2 cm units above BaseZ.
internal sealed class BakedTile
{
    public const double TileCm = 6400, TerrainCm = 100, HeightUnitCm = 2;
    public const int TerrainN = 65;

    public int Tx, Ty;
    public float BaseZ;
    public readonly ushort[] Terrain = new ushort[TerrainN * TerrainN];
    // Fine column index (cy * perTile + cx) -> spans, bottom-up, non-overlapping.
    public readonly SortedDictionary<int, (ushort Bottom, ushort Top)[]> Columns = new();

    public int SpanCount => Columns.Values.Sum(c => c.Length);
}

internal static class TileWriter
{
    private const uint Magic = 0x31544757;   // 'WGT1'
    private const ushort Version = 1;

    public static int PerTile(int fineCm) => (int)(BakedTile.TileCm / fineCm);

    public static byte[] Write(BakedTile t, int fineCm)
    {
        int perTile = PerTile(fineCm);
        using var ms = new MemoryStream(20 + BakedTile.TerrainN * BakedTile.TerrainN * 2 + 4 + t.Columns.Count * 7);
        using var w = new BinaryWriter(ms);
        w.Write(Magic); w.Write(Version); w.Write((ushort)fineCm);
        w.Write(t.Tx); w.Write(t.Ty); w.Write(t.BaseZ);
        foreach (var v in t.Terrain) w.Write(v);
        w.Write((uint)t.Columns.Count);
        foreach (var (index, spans) in t.Columns)          // sorted: the reader requires ascending indices
        {
            if (index < 0 || index >= perTile * perTile || index > ushort.MaxValue) throw new InvalidDataException($"column index {index} out of range");
            if (spans.Length is 0 or > 255) throw new InvalidDataException($"column {index} has {spans.Length} spans");
            w.Write((ushort)index); w.Write((byte)spans.Length);
            foreach (var (b, top) in spans) { w.Write(b); w.Write(top); }
        }
        w.Flush();
        return ms.ToArray();
    }

    // The reverse, with the same checks as the overlay's reader (for export and tests).
    public static BakedTile? Read(byte[] data, int fineCm)
    {
        try
        {
            using var r = new BinaryReader(new MemoryStream(data));
            if (r.ReadUInt32() != Magic || r.ReadUInt16() != Version || r.ReadUInt16() != fineCm) return null;
            var t = new BakedTile { Tx = r.ReadInt32(), Ty = r.ReadInt32(), BaseZ = r.ReadSingle() };
            for (int i = 0; i < t.Terrain.Length; i++) t.Terrain[i] = r.ReadUInt16();
            uint count = r.ReadUInt32();
            int perTile = PerTile(fineCm), prev = -1;
            if (count > perTile * perTile) return null;
            for (uint c = 0; c < count; c++)
            {
                int idx = r.ReadUInt16(), n = r.ReadByte();
                if (n == 0 || idx <= prev || idx >= perTile * perTile) return null;
                prev = idx;
                var spans = new (ushort, ushort)[n];
                for (int k = 0; k < n; k++) spans[k] = (r.ReadUInt16(), r.ReadUInt16());
                t.Columns[idx] = spans;
            }
            return r.BaseStream.Position == data.Length ? t : null;
        }
        catch (EndOfStreamException) { return null; }
    }

    // Terrain height in cm at (x, y), bilinear like MapTiles::TerrainZ.
    public static double TerrainZ(BakedTile t, double x, double y)
    {
        double gx = (x - t.Tx * BakedTile.TileCm) / BakedTile.TerrainCm, gy = (y - t.Ty * BakedTile.TileCm) / BakedTile.TerrainCm;
        int n = BakedTile.TerrainN;
        int ix = Math.Clamp((int)Math.Floor(gx), 0, n - 2), iy = Math.Clamp((int)Math.Floor(gy), 0, n - 2);
        double fx = Math.Clamp(gx - ix, 0, 1), fy = Math.Clamp(gy - iy, 0, 1);
        double H(int i, int j) => t.Terrain[j * n + i];
        double v = (H(ix, iy) * (1 - fx) + H(ix + 1, iy) * fx) * (1 - fy) + (H(ix, iy + 1) * (1 - fx) + H(ix + 1, iy + 1) * fx) * fy;
        return t.BaseZ + v * BakedTile.HeightUnitCm;
    }
}

// The template of a placed structure type ('WGB1'): triangles in actor-local cm.
internal static class BuildableWriter
{
    public static byte[] Write(IReadOnlyList<float> tris)
    {
        if (tris.Count == 0 || tris.Count % 9 != 0) throw new InvalidDataException("triangle list must be a non-empty multiple of 9 floats");
        using var ms = new MemoryStream();
        using var w = new BinaryWriter(ms);
        w.Write(0x31424757u); w.Write((ushort)1); w.Write((uint)(tris.Count / 9));
        foreach (var f in tris) w.Write(f);
        w.Flush();
        return ms.ToArray();
    }
}
