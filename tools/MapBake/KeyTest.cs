using CUE4Parse.Compression;
using CUE4Parse.Encryption.Aes;
using CUE4Parse.FileProvider;
using CUE4Parse.UE4.Versions;

namespace MapBake;

// `MapBake testkey --game <dir> --keys <file> [--oodle <dll>]`: try each
// candidate key (as written by WardogsTools --find-pak-key, or any 0x+64-hex,
// one per line) against the game's encrypted containers and report which one,
// if any, unlocks them. The key test decrypts only the container's first block
// and checks the mount-point/index magic, so it needs no Oodle. --oodle only
// loads a DLL from the given path; nothing is ever downloaded.
internal static class KeyTest
{
    public static int Run(string game, EGame ver, Dictionary<string, string> opts)
    {
        if (!opts.TryGetValue("keys", out var keysFile) || !File.Exists(keysFile))
        {
            Console.WriteLine("--keys <file> is required (one 0x<64 hex> candidate per line).");
            return 2;
        }
        // Optional: load Oodle from a path only. Never download (keeps the spike guard).
        if (opts.TryGetValue("oodle", out var oodle))
        {
            if (File.Exists(oodle)) { OodleHelper.Initialize(oodle); Console.WriteLine($"Oodle loaded from {oodle}"); }
            else Console.WriteLine($"WARN: --oodle path not found: {oodle} (the key test does not need it)");
        }

        // Stream the file and de-duplicate with a hash set: the scanner can
        // emit millions of candidates, so ReadAllLines + List.Contains (O(n^2))
        // would not finish.
        var candidates = new List<string>();
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var raw in File.ReadLines(keysFile))
        {
            var tok = raw.Trim().Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries);
            if (tok.Length == 0) continue;
            var hex = tok[0];
            if (!hex.StartsWith("0x", StringComparison.OrdinalIgnoreCase)) hex = "0x" + hex;
            if (hex.Length == 66 && seen.Add(hex)) candidates.Add(hex);
        }
        Console.WriteLine($"Loaded {candidates.Count} distinct candidate key(s) from {keysFile}");
        if (candidates.Count == 0) return 2;

        var p = new DefaultFileProvider(game, SearchOption.AllDirectories, new VersionContainer(ver), StringComparer.OrdinalIgnoreCase);
        p.Initialize();
        var encrypted = p.UnloadedVfs.Where(v => v.IsEncrypted).ToList();
        Console.WriteLine($"Encrypted containers: {encrypted.Count} (all key GUID {(encrypted.Count > 0 ? encrypted[0].EncryptionKeyGuid.ToString() : "n/a")})");
        if (encrypted.Count == 0) { Console.WriteLine("Nothing is encrypted; no key needed."); return 0; }

        var probe = encrypted.OrderByDescending(v => v.EncryptedFileCount).First();
        Console.WriteLine($"Testing against {probe.Name} (encrypted files: {probe.EncryptedFileCount})");
        string? winner = null;
        foreach (var hex in candidates)
        {
            bool ok;
            try { ok = probe.TestAesKey(new FAesKey(hex)); }
            catch (Exception e) { Console.WriteLine($"  {hex}: error {e.Message}"); continue; }
            Console.WriteLine($"  {hex}: {(ok ? "UNLOCKS" : "no")}");
            if (ok) { winner = hex; break; }
        }
        if (winner == null)
        {
            Console.WriteLine("RESULT: no candidate unlocked the containers.");
            return 1;
        }
        // Confirm the winner against every encrypted container.
        var key = new FAesKey(winner);
        int unlocked = encrypted.Count(v => v.TestAesKey(key));
        Console.WriteLine($"RESULT: key {winner} unlocks {unlocked}/{encrypted.Count} encrypted containers.");
        Console.WriteLine("Use it with: MapBake spike --game <dir> --world <W> --cell <n> --aes " + winner + " --oodle <dll>");
        return 0;
    }
}
