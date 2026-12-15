using CUE4Parse.FileProvider;
using CUE4Parse.UE4.Objects.PhysicsEngine;

namespace MapBake;

// `MapBake cooked --package <path> [--out <file prefix>] [--hex N]`
// Lists the cooked physics data of each BodySetup in a package (the triangle
// mesh a "complex as simple" mesh collides with lives there) and can save it.
internal static class CookedDump
{
    public static int Run(DefaultFileProvider p, Dictionary<string, string> opts)
    {
        int hex = int.Parse(opts.GetValueOrDefault("hex", "256"));
        var pkg = p.LoadPackage(opts["package"]);
        int found = 0;
        foreach (var lazy in pkg.ExportsLazy)
        {
            UBodySetup? body;
            try { body = lazy.Value as UBodySetup; } catch { continue; }
            if (body == null) continue;
            Console.WriteLine($"BodySetup {body.Name} outer={body.Outer?.Name}: formats {body.CookedFormatData?.Formats.Count ?? 0}");
            foreach (var (name, bulk) in body.CookedFormatData?.Formats ?? [])
            {
                var data = bulk.Data ?? [];
                Console.WriteLine($"  format {name.Text}: {data.Length} bytes");
                for (int at = 0; at < Math.Min(hex, data.Length); at += 16)
                    Console.WriteLine($"    {at:X6}  {Convert.ToHexString(data, at, Math.Min(16, data.Length - at))}");
                if (opts.TryGetValue("out", out var prefix))
                {
                    string file = $"{prefix}-{found}.bin";
                    File.WriteAllBytes(file, data);
                    Console.WriteLine($"  saved {file}");
                }
                found++;
            }
        }
        return found > 0 ? 0 : 1;
    }
}
