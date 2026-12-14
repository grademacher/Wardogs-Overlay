using OodleDotNet;

namespace MapBake;

// `MapBake oodlecheck --oodle <dll>`: load an Oodle DLL the way CUE4Parse does
// (Oodle.NET) and round-trip buffers through each compressor the game could
// use. Proves a locally built oo2core works before any keyed read. Loads only
// the given path; nothing is downloaded.
internal static class OodleCheck
{
    public static int Run(Dictionary<string, string> opts)
    {
        if (!opts.TryGetValue("oodle", out var path) || !File.Exists(path))
        {
            Console.WriteLine("--oodle <dll> is required (e.g. tools\\Oodle\\bin\\oo2core_9_win64.dll from build-oodle.ps1)");
            return 2;
        }
        Oodle oodle;
        try { oodle = new Oodle(path); }
        catch (Exception e) { Console.WriteLine($"FAIL: could not load {path}: {e.Message}"); return 1; }

        var rng = new Random(1234);
        var text = System.Text.Encoding.UTF8.GetBytes(string.Concat(Enumerable.Repeat("World Partition cell, static mesh component, body setup. ", 3000)));
        var noise = new byte[200_000]; rng.NextBytes(noise);
        var mixed = new byte[65536]; for (int i = 0; i < mixed.Length; i++) mixed[i] = (byte)((i * 7) ^ (i >> 5) ^ (rng.Next(4) == 0 ? rng.Next(256) : 0));
        var buffers = new (string Name, byte[] Data)[] { ("text", text), ("noise", noise), ("mixed64k", mixed) };
        int failures = 0, textNotSmaller = 0;
        foreach (var compressor in new[] { OodleCompressor.Kraken, OodleCompressor.Mermaid, OodleCompressor.Selkie, OodleCompressor.Leviathan })
        {
            foreach (var (name, data) in buffers)
            {
                try
                {
                    var comp = new byte[oodle.GetCompressedBufferSizeNeeded(compressor, data.Length)];
                    var n = oodle.Compress(compressor, OodleCompressionLevel.Normal, data, comp);
                    if (n <= 0) throw new InvalidDataException($"compress returned {n}");
                    var back = new byte[data.Length];
                    var m = oodle.Decompress(comp.AsSpan(0, (int)n), back);
                    bool ok = m == data.Length && back.AsSpan().SequenceEqual(data);
                    if (!ok) failures++;
                    // Repetitive text shrinks many times over under any real Oodle codec.
                    if (name == "text" && n * 4 > data.Length) textNotSmaller++;
                    Console.WriteLine($"  {compressor,-9} {name,-9} {data.Length,8} -> {n,8} bytes  {(ok ? "OK" : $"MISMATCH (decompressed {m})")}");
                }
                catch (Exception e)
                {
                    failures++;
                    Console.WriteLine($"  {compressor,-9} {name,-9} error: {e.Message}");
                }
            }
        }
        if (textNotSmaller > 0)
        {
            Console.WriteLine($"FAIL: repetitive text did not compress under {textNotSmaller} codec(s); this is not a working Oodle build");
            return 1;
        }
        Console.WriteLine(failures == 0 ? $"PASS: {path} round-trips every compressor" : $"FAIL: {failures} round trip(s) failed");
        return failures == 0 ? 0 : 1;
    }
}
