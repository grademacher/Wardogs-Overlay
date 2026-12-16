// MapBake: reads Wardogs' installed packages and bakes the overlay's collision
// tiles. Reads the game install folder; never writes to it.
using System.Text;
using CUE4Parse.UE4.Versions;

namespace MapBake;

internal static class Program
{
    private static int Main(string[] args)
    {
        var opts = ParseArgs(args);
        var cmd = args.Length > 0 ? args[0] : "";
        if (cmd == "usmapcheck")
            return UsmapCheck.Run(opts);
        if (cmd == "oodlecheck")
            return OodleCheck.Run(opts);
        if (cmd == "api")
            return ApiLookup.Run(opts);
        if (cmd == "selfcheck")
            return SelfCheck.Run();
        if (cmd == "export")
            return Export.Run(opts);
        if (cmd == "probe")
            return Export.Probe(opts);
        string[] keyed = { "list", "tree", "survey", "dump", "cat", "terrain", "census", "cooked", "ground", "bake", "throw" };
        if (cmd != "spike" && cmd != "testkey" && !keyed.Contains(cmd))
        {
            Console.WriteLine("usage: MapBake <command> --game <installDir> [--ue GAME_UE5_x]   (default UE: GAME_UE5_7)");
            Console.WriteLine("  spike   (no option)            containers, encryption, world/tile package-id probes");
            Console.WriteLine("          --toc                  raw .utoc/.pak header facts (encryption, compression)");
            Console.WriteLine("          --exe                  PE sections/entropy and marker strings of the game exe");
            Console.WriteLine("          --probe <pat;pat>      package-id probe; {x}/{y} expand over --range N");
            Console.WriteLine("          --script <regex>       native class names from the global container");
            Console.WriteLine("          --world W --cell n|path [--aes hex --oodle dll --usmap file]   cell dump (gated)");
            Console.WriteLine("  The commands below read packages and need --aes <hex or key file> --oodle <dll> --usmap <file>");
            Console.WriteLine("  (add --log to print the parsing library's warnings):");
            Console.WriteLine("  list    --re <regex> [--max N]                     asset paths matching a pattern");
            Console.WriteLine("  tree    --under <path> [--depth N]                 file counts per folder");
            Console.WriteLine("  cat     --file <path> [--grep <regex>]             print a text file from the containers");
            Console.WriteLine("  survey  --world W [--sample N|--all] [--packages <regex>]   export classes and mesh refs");
            Console.WriteLine("  dump    --package <path|cell n> [--types re] [--names re] [--brief] [--script-data]   exports as JSON (Blueprint bytecode with --script-data)");
            Console.WriteLine("  terrain --package <path|cell n> [--world W]        decode Landscape / Gaea heights, with checks");
            Console.WriteLine("  cooked  --package <path> [--out <prefix>]          a mesh's cooked physics data");
            Console.WriteLine("  census  --world W [--sample N|--all] [--exact \"tx,ty;...\"]   what blocks a grenade, and tile sizes");
            Console.WriteLine("  ground  --world W [--sample N]                     compare the ground surfaces of a world");
            Console.WriteLine("  bake    [--world W] [--fine-cm 25|50] [--out dir] [--tiles \"tx,ty;...\"]   write the overlay's collision tiles");
            Console.WriteLine("  throw   [--item <package>] [--out <header>]       grenade throw tables for the overlay (src/overlay/ThrowTables.h)");
            Console.WriteLine("  export  --world W --center x,y --radius m --png <file> [--in dir]   top-down image of baked tiles (no --game needed)");
            Console.WriteLine("  probe   --world W --at x,y [--cells N] [--in dir]   solid spans of the fine columns around a point, in metres (no --game needed)");
            Console.WriteLine("  testkey --keys <file> [--oodle <dll>]   try each candidate key against the containers");
            Console.WriteLine("  usmapcheck --usmap <file> [--show A,B]  parse a .usmap with CUE4Parse (no --game needed)");
            Console.WriteLine("  oodlecheck --oodle <dll>               round-trip buffers through an Oodle DLL (no --game needed)");
            Console.WriteLine("  selfcheck                              geometry helpers against hand-worked values (no --game needed)");
            Console.WriteLine("  api --type <regex> [--members <regex>]  public members of CUE4Parse types (development aid)");
            return 2;
        }
        if (!opts.TryGetValue("game", out var game))
        {
            Console.WriteLine("--game <installDir> is required");
            return 2;
        }
        var verMain = Enum.Parse<EGame>(opts.GetValueOrDefault("ue", "GAME_UE5_7"));
        if (cmd == "testkey")
            return KeyTest.Run(game, verMain, opts);
        if (keyed.Contains(cmd))
        {
            var files = GameFiles.Open(game, verMain, opts);
            if (files == null) return 3;
            return cmd switch
            {
                "list" => Survey.List(files, opts),
                "tree" => Survey.Tree(files, opts),
                "survey" => Survey.Run(files, opts),
                "cat" => Survey.Cat(files, opts),
                "terrain" => Terrain.Run(files, opts),
                "census" => Census.Run(files, opts),
                "cooked" => CookedDump.Run(files, opts),
                "ground" => Ground.Run(files, opts),
                "bake" => Bake.Run(files, opts),
                "throw" => Throw.Run(files, opts),
                _ => Survey.Dump(files, opts),
            };
        }
        var paks = Path.Combine(game, "Wardogs", "Content", "Paks");
        if (opts.ContainsKey("toc"))
        {
            TocScan.Run(paks);
            return 0;
        }
        if (opts.ContainsKey("exe"))
        {
            ExeScan.Run(Path.Combine(game, "Wardogs", "Binaries", "Win64", "WardogsClient-Win64-Shipping.exe"));
            return 0;
        }
        if (opts.TryGetValue("probe", out var pattern))
        {
            foreach (var pat in pattern.Split(';'))
                Spike.ProbePattern(game, pat, int.Parse(opts.GetValueOrDefault("range", "256")));
            return 0;
        }
        var ver = verMain;
        if (opts.TryGetValue("script", out var filter))
        {
            Spike.ScriptObjects(game, ver, filter);
            return 0;
        }
        if (opts.ContainsKey("world") || opts.ContainsKey("cell") || opts.ContainsKey("package"))
            return CellDump.Run(game, ver, opts);
        Spike.List(game, ver);
        return 0;
    }

    private static Dictionary<string, string> ParseArgs(string[] args)
    {
        var d = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
        for (int i = 1; i < args.Length; i++)
        {
            if (!args[i].StartsWith("--")) continue;
            var key = args[i][2..];
            var val = (i + 1 < args.Length && !args[i + 1].StartsWith("--")) ? args[++i] : "";
            d[key] = val;
        }
        return d;
    }
}

// Raw reader for IoStore .utoc headers and legacy .pak footers, independent of
// CUE4Parse, so encryption and compression facts come straight from the files.
internal static class TocScan
{
    public static void Run(string paksDir)
    {
        foreach (var utoc in Directory.GetFiles(paksDir, "*.utoc").OrderBy(f => f))
            ScanUtoc(utoc);
        foreach (var pak in Directory.GetFiles(paksDir, "*.pak").OrderBy(f => f))
            ScanPak(pak);
    }

    private static void ScanUtoc(string path)
    {
        using var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
        using var br = new BinaryReader(fs);
        var magic = Encoding.ASCII.GetString(br.ReadBytes(16));
        byte version = br.ReadByte();
        br.ReadByte(); br.ReadUInt16();
        uint headerSize = br.ReadUInt32();
        uint entryCount = br.ReadUInt32();
        uint blockCount = br.ReadUInt32();
        uint blockEntrySize = br.ReadUInt32();
        uint methodCount = br.ReadUInt32();
        uint methodLen = br.ReadUInt32();
        uint blockSize = br.ReadUInt32();
        uint dirIndexSize = br.ReadUInt32();
        uint partitionCount = br.ReadUInt32();
        ulong containerId = br.ReadUInt64();
        var keyGuid = br.ReadBytes(16);
        byte flags = br.ReadByte();
        br.ReadByte(); br.ReadUInt16();
        uint seedsCount = br.ReadUInt32();
        ulong partitionSize = br.ReadUInt64();
        uint noHashCount = br.ReadUInt32();

        long pos = headerSize;
        pos += (long)entryCount * 12;      // chunk ids
        pos += (long)entryCount * 10;      // offset and lengths
        pos += (long)seedsCount * 4;
        pos += (long)noHashCount * 4;
        pos += (long)blockCount * blockEntrySize;
        fs.Position = pos;
        var methods = new List<string>();
        for (int i = 0; i < methodCount; i++)
            methods.Add(Encoding.ASCII.GetString(br.ReadBytes((int)methodLen)).TrimEnd('\0'));

        // Count blocks per compression method (block entry byte 11 = method index, 0 = none).
        fs.Position = pos - (long)blockCount * blockEntrySize;
        var perMethod = new long[methodCount + 1];
        for (long b = 0; b < blockCount; b++)
        {
            var e = br.ReadBytes((int)blockEntrySize);
            perMethod[e[11]]++;
        }

        var flagNames = new List<string>();
        if ((flags & 1) != 0) flagNames.Add("Compressed");
        if ((flags & 2) != 0) flagNames.Add("Encrypted");
        if ((flags & 4) != 0) flagNames.Add("Signed");
        if ((flags & 8) != 0) flagNames.Add("Indexed");
        if ((flags & 16) != 0) flagNames.Add("OnDemand");
        Console.WriteLine($"{Path.GetFileName(path)}: magic-ok={magic == "-==--==--==--==-"} tocVersion={version} entries={entryCount} blocks={blockCount} blockSize={blockSize} dirIndex={dirIndexSize} partitions={partitionCount} partitionSize={partitionSize}");
        Console.WriteLine($"    flags=0x{flags:X2} [{string.Join(",", flagNames)}] keyGuid={Convert.ToHexString(keyGuid)} containerId=0x{containerId:X16}");
        Console.WriteLine($"    compression: none={perMethod[0]} " + string.Join(" ", methods.Select((m, i) => $"{m}={perMethod[i + 1]}")));
    }

    private static void ScanPak(string path)
    {
        // Pak footer (v8+): EncryptionKeyGuid(16) bEncryptedIndex(1) Magic(4) Version(4) IndexOffset(8) IndexSize(8) IndexHash(20) [CompressionMethods 32*N]
        using var fs = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read);
        using var br = new BinaryReader(fs);
        const uint PakMagic = 0x5A6F12E1;
        long len = fs.Length;
        for (int methods = 5; methods >= 0; methods--)
        {
            long footer = 16 + 1 + 4 + 4 + 8 + 8 + 20 + 32L * methods;
            if (footer > len) continue;
            fs.Position = len - footer;
            var guid = br.ReadBytes(16);
            byte encIndex = br.ReadByte();
            uint magic = br.ReadUInt32();
            if (magic != PakMagic) continue;
            int ver = br.ReadInt32();
            long idxOff = br.ReadInt64();
            long idxSize = br.ReadInt64();
            br.ReadBytes(20);
            var names = new List<string>();
            for (int i = 0; i < methods; i++)
            {
                var s = Encoding.ASCII.GetString(br.ReadBytes(32)).TrimEnd('\0');
                if (s.Length > 0) names.Add(s);
            }
            Console.WriteLine($"{Path.GetFileName(path)}: pakVersion={ver} size={len} encryptedIndex={encIndex} keyGuid={Convert.ToHexString(guid)} indexSize={idxSize} compression=[{string.Join(",", names)}]");
            return;
        }
        Console.WriteLine($"{Path.GetFileName(path)}: pak footer not recognized");
    }
}
