using CUE4Parse.Compression;
using CUE4Parse.Encryption.Aes;
using CUE4Parse.FileProvider;
using CUE4Parse.MappingsProvider.Usmap;
using CUE4Parse.UE4.Assets;
using CUE4Parse.UE4.Assets.Exports;
using CUE4Parse.UE4.Objects.Core.Misc;
using CUE4Parse.UE4.Versions;

namespace MapBake;

// Opens the installed game's containers for reading. Shared by every command
// that needs package contents. Read-only: nothing is written to the install
// folder and nothing is downloaded.
internal static class GameFiles
{
    public const string GateMessage =
        "needs --aes <0x...64 hex | key file>, --oodle <oo2core dll> and --usmap <mappings file>";

    public static DefaultFileProvider? Open(string game, EGame ver, Dictionary<string, string> opts)
    {
        var aes = ReadKey(opts.GetValueOrDefault("aes", ""));
        if (aes == null)
        {
            Console.WriteLine("GATE: the content containers are AES-encrypted with the main key (GUID 0). Pass --aes <0x...64 hex> or --aes <key file>.");
            return null;
        }
        if (!opts.TryGetValue("oodle", out var oodle) || !File.Exists(oodle))
        {
            Console.WriteLine("GATE: package blocks are Oodle-compressed and the game ships no oo2core DLL. Pass --oodle <path>.");
            return null;
        }
        OodleHelper.Initialize(oodle);
        // CUE4Parse reports read failures (a mesh it could not deserialize, say)
        // through Serilog and carries on; without a sink they vanish.
        if (opts.ContainsKey("log"))
            Serilog.Log.Logger = new Serilog.LoggerConfiguration().MinimumLevel.Warning().WriteTo.Sink(new ConsoleSink()).CreateLogger();
        var p = new DefaultFileProvider(game, SearchOption.AllDirectories, new VersionContainer(ver), StringComparer.OrdinalIgnoreCase);
        p.ReadScriptData = opts.ContainsKey("script-data"); // decode Blueprint bytecode (dump only)
        p.Initialize();
        p.SubmitKey(new FGuid(), new FAesKey(aes));
        if (opts.TryGetValue("usmap", out var usmap) && File.Exists(usmap))
            p.MappingsContainer = new FileUsmapTypeMappingsProvider(usmap);
        else
            Console.WriteLine("WARN: no --usmap file; unversioned properties will not decode.");
        p.PostMount();
        RegisterGameClasses(p);
        return p;
    }

    // The game's own native classes (BHCollisionOnlyInstancedStaticMeshComponent,
    // EpSpawnedSplineMeshComponent, ...) are unknown to CUE4Parse, which would read
    // them as plain objects and skip whatever their engine base class serializes
    // after the properties (per-instance transforms, for one). The mappings carry
    // each class's parent, so every unknown class is read as its nearest known
    // engine ancestor.
    private static void RegisterGameClasses(DefaultFileProvider p)
    {
        var types = p.MappingsContainer?.MappingsForGame?.Types;
        if (types == null) return;
        int registered = 0;
        foreach (var (name, st) in types)
        {
            if (ObjectTypeRegistry.GetClass(name) != null) continue;
            var super = st.SuperType;
            for (int guard = 0; super != null && guard < 32; guard++)
            {
                var known = ObjectTypeRegistry.GetClass(super);
                if (known != null)
                {
                    if (known != typeof(UObject)) { ObjectTypeRegistry.RegisterClass(name, known); registered++; }
                    break;
                }
                super = types.TryGetValue(super, out var parent) ? parent.SuperType : null;
            }
        }
        Console.WriteLine($"game classes mapped to engine ancestors: {registered}");
    }

    // --aes takes the key itself or a file holding it (first line that is not
    // blank or a # comment), so the key need not appear on a command line.
    public static string? ReadKey(string arg)
    {
        if (arg.Length == 0) return null;
        string hex = arg;
        if (File.Exists(arg))
        {
            hex = File.ReadLines(arg).Select(l => l.Trim()).FirstOrDefault(l => l.Length > 0 && !l.StartsWith('#')) ?? "";
            hex = hex.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries).FirstOrDefault() ?? "";
        }
        if (!hex.StartsWith("0x", StringComparison.OrdinalIgnoreCase)) hex = "0x" + hex;
        return hex.Length == 66 && hex.Skip(2).All(Uri.IsHexDigit) ? hex : null;
    }
}

internal sealed class ConsoleSink : Serilog.Core.ILogEventSink
{
    private int _count;
    public void Emit(Serilog.Events.LogEvent e)
    {
        if (++_count > 40) return;
        var ex = e.Exception;
        for (var inner = ex?.InnerException; inner != null; inner = inner.InnerException)
            Console.WriteLine($"[cue4parse inner] {inner.GetType().Name}: {inner.Message}\n{string.Join('\n', (inner.StackTrace ?? "").Split('\n').Take(5))}");
        Console.WriteLine($"[cue4parse {e.Level}] {e.RenderMessage()}" + (ex != null ? $" :: {ex.GetType().Name}: {ex.Message}\n{string.Join('\n', (ex.StackTrace ?? "").Split('\n').Take(6))}" : ""));
    }
}
