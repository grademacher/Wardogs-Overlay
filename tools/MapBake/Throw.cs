using System.Globalization;
using System.Text;
using CUE4Parse.FileProvider;
using CUE4Parse.UE4.Assets.Exports;
using CUE4Parse.UE4.Assets.Objects;
using CUE4Parse.UE4.Objects.Engine.Curves;
using CUE4Parse.UE4.Objects.UObject;

namespace MapBake;

// `MapBake throw [--item <package>] [--out <header>]`
// Reads a throwable's throw settings and writes the overlay's throw tables
// (src/overlay/ThrowTables.h by default).
//
// How the game throws (B_Action_ThrowExplosive bytecode, read with `dump --script-data`):
//   eye = the pawn's eyes view point (location, rotation)
//   pitch = clamp(PitchCurve(clamp(eye pitch, -90, 90)), -90, 90); yaw and roll kept
//   speed = bUseConsistentVelocity or no VelocityCurve ? ThrowVelocity : VelocityCurve(clamp(eye pitch))
//   velocity = direction * speed + (pawn velocity xy) * min(horizontal influence, 1) + (pawn velocity z) * min(vertical influence, 1)
//   origin = eye location + SpawnOffset in eye axes (forward, right, up)
// The thrown actor is a simulated physics body; its linear damping comes from the
// grenade Blueprint's mesh body. There is no gravity override in DefaultEngine.ini
// or the worlds' WorldSettings (2026-12-14), yet live frags fall faster than the
// engine's 980 cm/s^2: 14 throws on Europe (2026-12-15) fitted a median of
// 1438 cm/s^2 with launch speed and pitch matching the tables. Gravity below is that
// measurement. A likely source is WDExplosive's float _aaabbiemlabdifginajbn = -250
// on the frag (a downward force of 250 on its 0.5 kg body adds 500 cm/s^2), but that
// member's meaning is not confirmed. Re-measure after a game update (the overlay's
// throw log reports fitted gravity per throw).
//
// The settings struct's member names are obfuscated in the .usmap, so they are
// listed below for this build. After a game update, if this fails, re-dump the item
// (`dump --package <item>`) and match the members to the bytecode's real names.
internal static class Throw
{
    const string DefaultItem = "Wardogs/Content/Items/Throwable/Grenades/M67_Grenade/ID_M67Grenade";
    // WDThrowSettings members (CL-548173 mappings).
    const string ConsistentVelocity = "_aaabgcghfblcekamfbjkm", ThrowVelocity = "_aaaanfpmlfcibmfcehmlg",
        VelocityCurve = "_aaaanmnhiojgjmlonphgk", PitchCurve = "_aaaakmkpfclhhfamiehlb", SpawnOffset = "_aaaalcmefefldhiipobbk",
        InfluenceA = "_aaabodcnbdfmcmdjhjdii", InfluenceB = "_aaacaboeokmakelkmoodf";
    // WDItemExtensionData_Throwable: the throwable class and the per-throw-type settings map.
    const string ThrowableClass = "_aaaaobiganopenlhkfomj", SettingsMap = "_aaaamelabfnkpiokmddcj";
    // FBodyInstance linear damping on the thrown actor's mesh (UE default 0.01; the frag has 0.02).
    const string LinearDamping = "_aaaanonbhklcbahghbpoi";
    const double Gravity = 1440; // measured live, see above

    record Mode(string Tag, string Name, bool Consistent, double Velocity, float[] Pitch, float[] Speed, double[] Spawn, double Influence);

    public static int Run(DefaultFileProvider p, Dictionary<string, string> opts)
    {
        string item = opts.GetValueOrDefault("item", DefaultItem);
        string outPath = opts.GetValueOrDefault("out", Path.Combine("src", "overlay", "ThrowTables.h"));
        var pkg = p.LoadPackage(item);
        var data = pkg.GetExports().FirstOrDefault(e => e.ExportType == "WDItemExtensionData_Throwable")
            ?? throw new InvalidDataException($"{item}: no WDItemExtensionData_Throwable export");
        var map = Props.Own(data, SettingsMap) as UScriptMap ?? throw Missing(SettingsMap, "throw settings map");
        var modes = new List<Mode>();
        foreach (var (tag, name) in new[] { ("Action.Throw.Primary", "Overhand"), ("Action.Throw.Secondary", "Underhand") })
        {
            var entry = map.Properties.FirstOrDefault(kv => TagOf(kv.Key?.GenericValue) == tag).Value?.GenericValue;
            var s = Props.Struct(entry) ?? throw new InvalidDataException($"{item}: no throw settings for {tag}");
            modes.Add(ReadMode(s, tag, name));
        }
        var cls = Props.Text(Props.Own(data, ThrowableClass) is FSoftObjectPath sp ? sp.AssetPathName.Text : null)
            ?? throw Missing(ThrowableClass, "throwable class");
        double damping = ReadDamping(p, cls);
        string? build = opts.TryGetValue("game", out var game) ? Manifest.BuildIdOf(game) : null;
        File.WriteAllText(outPath, Header(item, cls, build, modes, damping));
        foreach (var m in modes)
            Console.WriteLine($"{m.Name,-9} consistent={m.Consistent} velocity={m.Velocity} spawn=({string.Join(",", m.Spawn)}) influence={m.Influence}" +
                $"  pitch/speed at eye -45: {m.Pitch[45]}/{m.Speed[45]}  0: {m.Pitch[90]}/{m.Speed[90]}  45: {m.Pitch[135]}/{m.Speed[135]}");
        Console.WriteLine($"throwable {cls}: linear damping {damping}; gravity {Gravity}; build {build ?? "unknown"}");
        Console.WriteLine($"wrote {outPath}");
        return 0;
    }

    static Mode ReadMode(FStructFallback s, string tag, string name)
    {
        bool consistent = Props.Own(s, ConsistentVelocity) as bool? ?? throw Missing(ConsistentVelocity, $"{tag} bUseConsistentVelocity");
        double velocity = Props.Number(Props.Own(s, ThrowVelocity), double.NaN);
        if (double.IsNaN(velocity)) throw Missing(ThrowVelocity, $"{tag} ThrowVelocity");
        var spawn = Props.Native<CUE4Parse.UE4.Objects.Core.Math.FVector>(Props.Own(s, SpawnOffset)) ?? throw Missing(SpawnOffset, $"{tag} SpawnOffset");
        double ia = Props.Number(Props.Own(s, InfluenceA), double.NaN), ib = Props.Number(Props.Own(s, InfluenceB), double.NaN);
        if (double.IsNaN(ia) || double.IsNaN(ib)) throw Missing(InfluenceA, $"{tag} owner velocity influences");
        // The bytecode reads them as vertical and horizontal; which member is which is not known, so they must agree.
        if (ia != ib) throw new InvalidDataException($"{tag}: owner velocity influences differ ({ia}, {ib}); work out which is vertical before using them");
        var pitchCurve = Curve(Props.Own(s, PitchCurve), "Pitch", tag);
        var speedCurve = Curve(Props.Own(s, VelocityCurve), "Velocity", tag);
        var pitch = new float[181];
        var speed = new float[181];
        for (int i = 0; i <= 180; i++)
        {
            float eye = i - 90;
            pitch[i] = pitchCurve == null ? eye : Math.Clamp(pitchCurve.Eval(eye, 0), -90f, 90f);
            speed[i] = consistent || speedCurve == null ? (float)velocity : speedCurve.Eval(eye, 0);
        }
        return new Mode(tag, name, consistent, velocity, pitch, speed, [spawn.X, spawn.Y, spawn.Z], Math.Min(ia, 1));
    }

    // A curve reference; its asset name must say which curve it is, as a check on the member names above.
    static FRichCurve? Curve(object? v, string kind, string tag)
    {
        if (v is not FPackageIndex idx || idx.IsNull) return null;
        var obj = idx.Load<UObject>() ?? throw new InvalidDataException($"{tag}: {kind} curve does not load");
        if (!obj.Name.Contains($"Throw{kind}", StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException($"{tag}: expected a Throw{kind} curve, found {obj.Name}; the member names have moved");
        var fc = Props.Own(obj, "FloatCurve");
        return (fc as FScriptStruct)?.StructType switch
        {
            FRichCurve rc => rc,
            FStructFallback sf => new FRichCurve(sf),
            _ => throw new InvalidDataException($"{obj.Name}: no FloatCurve"),
        };
    }

    static double ReadDamping(DefaultFileProvider p, string classPath)
    {
        // "/Game/Weapons/Grenades/B_FragGrenade.B_FragGrenade_C" -> package Wardogs/Content/Weapons/Grenades/B_FragGrenade
        string pkgPath = "Wardogs/Content/" + classPath.Split('.')[0]["/Game/".Length..];
        var mesh = p.LoadPackage(pkgPath).GetExports().FirstOrDefault(e => e.ExportType == "StaticMeshComponent" && e.Name == "Mesh")
            ?? throw new InvalidDataException($"{pkgPath}: no Mesh component");
        var body = Props.Struct(Props.Own(mesh, "BodyInstance")) ?? throw Missing("BodyInstance", $"{pkgPath} body");
        if (Props.Own(body, "MassInKgOverride") == null) throw new InvalidDataException($"{pkgPath}: body has no mass override; layout changed");
        return Props.Number(Props.Own(body, LinearDamping), 0.01); // absent: the engine default
    }

    static string? TagOf(object? v) => (v as FScriptStruct)?.StructType switch
    {
        FStructFallback sf => Props.Text(Props.Own(sf, "TagName")),
        { } o => o.GetType().GetField("TagName")?.GetValue(o)?.ToString() ?? o.GetType().GetProperty("TagName")?.GetValue(o)?.ToString(),
        _ => null,
    };

    static InvalidDataException Missing(string member, string what) =>
        new($"{what} ({member}) not found; the obfuscated member names changed with a game update");

    static string F(double v) => v.ToString("0.######", CultureInfo.InvariantCulture);
    static string Fl(float v) { var s = F(v); return (s.Contains('.') ? s : s + ".0") + "f"; } // a C++ float literal

    static string Header(string item, string cls, string? build, List<Mode> modes, double damping)
    {
        var b = new StringBuilder();
        b.AppendLine("#pragma once");
        b.AppendLine($"// Throw tables written by `MapBake throw` from {item}");
        b.AppendLine($"// ({cls}, game build {build ?? "unknown"}). Re-run after a game update; do not edit by hand.");
        b.AppendLine("// Pitch and Speed are indexed by eye pitch + 90 (degrees, -90..90); see tools/MapBake/Throw.cs.");
        b.AppendLine("namespace Wardogs::ThrowArc::Tables {");
        b.AppendLine("struct Mode{double spawn[3];double ownerInfluence;float pitch[181];float speed[181];};");
        b.AppendLine($"constexpr char BuildId[]=\"{build ?? "unknown"}\";");
        b.AppendLine($"constexpr double Gravity={F(Gravity)},LinearDamping={F(damping)}; // cm/s^2, 1/s");
        foreach (var m in modes)
        {
            b.AppendLine($"constexpr Mode {m.Name}{{ // {m.Tag}");
            b.AppendLine($"    {{{string.Join(",", m.Spawn.Select(F))}}},{F(m.Influence)},");
            b.AppendLine($"    {{{string.Join(",", m.Pitch.Select(x => Fl(x)))}}},");
            b.AppendLine($"    {{{string.Join(",", m.Speed.Select(x => Fl(x)))}}}}};");
        }
        b.AppendLine("}");
        return b.ToString();
    }
}
