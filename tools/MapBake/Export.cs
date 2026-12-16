using System.Buffers.Binary;
using System.IO.Compression;

namespace MapBake;

// `MapBake export --world W --center x,y --radius m --png <file> [--in bin\mapdata]`
//
// A top-down picture of baked tiles, one pixel per fine column, to check
// against the in-game map: terrain in grey (lighter is higher, with slope
// shading), solids in orange (brighter is taller above the ground), columns
// with more than one span (openings, overhangs, roofs over floors) in yellow,
// and tiles that were not baked in dark blue. x and y are in metres.
internal static class Export
{
    public static int Run(Dictionary<string, string> opts)
    {
        string root = opts.GetValueOrDefault("in", Path.Combine("bin", "mapdata"));
        string world = opts.GetValueOrDefault("world", "");
        if (world == "" || !opts.TryGetValue("png", out var png) || !opts.TryGetValue("center", out var c))
        {
            Console.WriteLine("usage: MapBake export --world W --center x,y --radius m --png <file> [--in dir]");
            return 2;
        }
        var xy = c.Split(',');
        double cx = double.Parse(xy[0], System.Globalization.CultureInfo.InvariantCulture) * 100;
        double cy = double.Parse(xy[1], System.Globalization.CultureInfo.InvariantCulture) * 100;
        double radius = double.Parse(opts.GetValueOrDefault("radius", "100"), System.Globalization.CultureInfo.InvariantCulture) * 100;

        var manifestPath = Path.Combine(root, world, "manifest.json");
        int fineCm = File.Exists(manifestPath) ? Manifest.Parse(File.ReadAllText(manifestPath)).FineCm : int.Parse(opts.GetValueOrDefault("fine-cm", "25"));
        int perTile = TileWriter.PerTile(fineCm);
        int size = Math.Min(8192, (int)Math.Ceiling(2 * radius / fineCm));
        double x0 = Math.Floor((cx - radius) / fineCm) * fineCm, y0 = Math.Floor((cy - radius) / fineCm) * fineCm;

        var tiles = new Dictionary<(int, int), BakedTile?>();
        BakedTile? TileAt(int tx, int ty)
        {
            if (tiles.TryGetValue((tx, ty), out var t)) return t;
            var f = Path.Combine(root, world, "tiles", $"{tx}_{ty}.wgt");
            t = File.Exists(f) ? TileWriter.Read(File.ReadAllBytes(f), fineCm) : null;
            return tiles[(tx, ty)] = t;
        }

        // Terrain heights of the picture, for the grey scale and slope shading.
        var ground = new double[size * size];
        double lo = double.MaxValue, hi = double.MinValue;
        for (int py = 0; py < size; py++)
            for (int px = 0; px < size; px++)
            {
                double x = x0 + (px + 0.5) * fineCm, y = y0 + (py + 0.5) * fineCm;
                var t = TileAt((int)Math.Floor(x / BakedTile.TileCm), (int)Math.Floor(y / BakedTile.TileCm));
                double z = t == null ? double.NaN : TileWriter.TerrainZ(t, x, y);
                ground[py * size + px] = z;
                if (!double.IsNaN(z)) { lo = Math.Min(lo, z); hi = Math.Max(hi, z); }
            }
        double range = Math.Max(hi - lo, 100);

        var rgb = new byte[size * size * 3];
        int solid = 0, multi = 0;
        for (int py = 0; py < size; py++)
            for (int px = 0; px < size; px++)
            {
                double x = x0 + (px + 0.5) * fineCm, y = y0 + (py + 0.5) * fineCm;
                int tx = (int)Math.Floor(x / BakedTile.TileCm), ty = (int)Math.Floor(y / BakedTile.TileCm);
                var t = TileAt(tx, ty);
                // Image rows run north (+Y up the picture) so it reads like a map: flip y.
                int at = ((size - 1 - py) * size + px) * 3;
                double z = ground[py * size + px];
                if (t == null || double.IsNaN(z)) { rgb[at] = 20; rgb[at + 1] = 30; rgb[at + 2] = 70; continue; }
                double zx = px + 1 < size && !double.IsNaN(ground[py * size + px + 1]) ? ground[py * size + px + 1] - z : 0;
                double shade = Math.Clamp(0.5 + 0.5 * (z - lo) / range - zx / fineCm * 0.5, 0.1, 1);
                byte g = (byte)(shade * 200);
                rgb[at] = rgb[at + 1] = rgb[at + 2] = g;
                int lx = (int)Math.Floor((x - tx * BakedTile.TileCm) / fineCm), ly = (int)Math.Floor((y - ty * BakedTile.TileCm) / fineCm);
                if (!t.Columns.TryGetValue(Math.Clamp(ly, 0, perTile - 1) * perTile + Math.Clamp(lx, 0, perTile - 1), out var spans)) continue;
                double top = t.BaseZ + spans[^1].Top * BakedTile.HeightUnitCm;
                if (top <= z + 10) continue;
                solid++;
                double tall = Math.Clamp((top - z) / 1000, 0, 1);
                if (spans.Length > 1) { multi++; rgb[at] = 255; rgb[at + 1] = (byte)(200 + 55 * tall); rgb[at + 2] = 40; }
                else { rgb[at] = (byte)(150 + 105 * tall); rgb[at + 1] = (byte)(60 + 60 * tall); rgb[at + 2] = 20; }
            }
        WritePng(png, size, size, rgb);
        Console.WriteLine($"{png}: {size} x {size} px at {fineCm} cm, centre ({cx / 100:F1}, {cy / 100:F1}) m; tiles {tiles.Count(kv => kv.Value != null)} baked, {tiles.Count(kv => kv.Value == null)} missing; " +
                          $"terrain {lo / 100:F1} to {hi / 100:F1} m; {solid} solid columns, {multi} with more than one span");
        return 0;
    }

    // `MapBake probe --world W --at x,y [--cells N] [--in bin\mapdata]`: the solid
    // spans (bottom to top, metres) of the fine columns within N cells of a point,
    // to check a spot in the bake against the game (a window that should be open).
    public static int Probe(Dictionary<string, string> opts)
    {
        string root = opts.GetValueOrDefault("in", Path.Combine("bin", "mapdata"));
        string world = opts.GetValueOrDefault("world", "");
        if (world == "" || !opts.TryGetValue("at", out var at))
        {
            Console.WriteLine("usage: MapBake probe --world W --at x,y [--cells N] [--in dir]   (x, y in metres)");
            return 2;
        }
        var inv = System.Globalization.CultureInfo.InvariantCulture;
        var xy = at.Split(',');
        double cx = double.Parse(xy[0], inv) * 100, cy = double.Parse(xy[1], inv) * 100;
        int cells = int.Parse(opts.GetValueOrDefault("cells", "1"), inv);
        var manifestPath = Path.Combine(root, world, "manifest.json");
        int fineCm = File.Exists(manifestPath) ? Manifest.Parse(File.ReadAllText(manifestPath)).FineCm : 25;
        int perTile = TileWriter.PerTile(fineCm);
        var tiles = new Dictionary<(int, int), BakedTile?>();
        for (int dy = cells; dy >= -cells; dy--)
            for (int dx = -cells; dx <= cells; dx++)
            {
                double x = cx + dx * fineCm, y = cy + dy * fineCm;
                int tx = (int)Math.Floor(x / BakedTile.TileCm), ty = (int)Math.Floor(y / BakedTile.TileCm);
                if (!tiles.TryGetValue((tx, ty), out var t))
                {
                    var f = Path.Combine(root, world, "tiles", $"{tx}_{ty}.wgt");
                    tiles[(tx, ty)] = t = File.Exists(f) ? TileWriter.Read(File.ReadAllBytes(f), fineCm) : null;
                }
                string head = $"({x / 100:F2}, {y / 100:F2})";
                if (t == null) { Console.WriteLine($"{head}: tile not baked"); continue; }
                int lx = (int)Math.Floor((x - tx * BakedTile.TileCm) / fineCm), ly = (int)Math.Floor((y - ty * BakedTile.TileCm) / fineCm);
                double ground = TileWriter.TerrainZ(t, x, y);
                string spans = t.Columns.TryGetValue(Math.Clamp(ly, 0, perTile - 1) * perTile + Math.Clamp(lx, 0, perTile - 1), out var sp)
                    ? string.Join(" ", sp.Select(s => $"[{(t.BaseZ + s.Bottom * BakedTile.HeightUnitCm) / 100:F2}..{(t.BaseZ + s.Top * BakedTile.HeightUnitCm) / 100:F2}]"))
                    : "none";
                Console.WriteLine($"{head}: ground {ground / 100:F2} | solid {spans}");
            }
        return 0;
    }

    private static void WritePng(string path, int w, int h, byte[] rgb)
    {
        using var fs = File.Create(path);
        fs.Write([0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A]);
        var ihdr = new byte[13];
        BinaryPrimitives.WriteInt32BigEndian(ihdr, w); BinaryPrimitives.WriteInt32BigEndian(ihdr.AsSpan(4), h);
        ihdr[8] = 8; ihdr[9] = 2;   // 8-bit RGB
        Chunk(fs, "IHDR", ihdr);
        using var raw = new MemoryStream();
        using (var z = new ZLibStream(raw, CompressionLevel.Optimal, leaveOpen: true))
            for (int y = 0; y < h; y++) { z.WriteByte(0); z.Write(rgb, y * w * 3, w * 3); }
        Chunk(fs, "IDAT", raw.ToArray());
        Chunk(fs, "IEND", []);
    }

    private static void Chunk(Stream s, string type, byte[] data)
    {
        Span<byte> b4 = stackalloc byte[4];
        BinaryPrimitives.WriteInt32BigEndian(b4, data.Length); s.Write(b4);
        var td = new byte[4 + data.Length];
        System.Text.Encoding.ASCII.GetBytes(type, td); data.CopyTo(td, 4);
        s.Write(td);
        BinaryPrimitives.WriteUInt32BigEndian(b4, Crc(td)); s.Write(b4);
    }

    private static uint Crc(byte[] d)
    {
        uint c = 0xFFFFFFFF;
        foreach (var b in d)
        {
            c ^= b;
            for (int k = 0; k < 8; k++) c = (c & 1) != 0 ? 0xEDB88320 ^ (c >> 1) : c >> 1;
        }
        return ~c;
    }
}
