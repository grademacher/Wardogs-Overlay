using System.Text;
using System.Text.RegularExpressions;
using CUE4Parse.FileProvider;
using CUE4Parse.UE4.Assets.Exports;
using CUE4Parse.UE4.Assets.Objects;

namespace MapBake;

// Decides whether a placed component stops a thrown grenade, from the game's own
// collision setup.
//
// Source of the rule: Wardogs/Config/DefaultEngine.ini defines the profile
// "WDExplosiveCollision" ("Active explosive projectile"): object type
// WDExplosive, blocking every channel except Camera, Destructible,
// WDVehicleCamera, WDBuildablePlacement and WDRotor. Two bodies collide only
// when each blocks the other's object type, so a component stops a grenade when
//   1. its collision is enabled,
//   2. its response to the WDExplosive channel is Block, and
//   3. its own object type is one the explosive profile blocks.
// That a live grenade uses this profile is inferred from the profile's
// description and has not been confirmed in a match.
internal sealed class CollisionRules
{
    public sealed record Profile(string Name, string Enabled, string ObjectType, Dictionary<string, string> Responses);
    public sealed record Settings(string Enabled, string ObjectType, Dictionary<string, string> Responses, string Source);
    public enum Verdict { Blocks, BlocksQueryOnly, NoCollision, IgnoresExplosives, ObjectTypeIgnored }

    public const string GrenadeProfile = "WDExplosiveCollision";
    public const string GrenadeChannel = "WDExplosive";

    private readonly Dictionary<string, Profile> _profiles = new(StringComparer.OrdinalIgnoreCase);
    private readonly Dictionary<string, string> _channelDefault = new(StringComparer.OrdinalIgnoreCase);
    private readonly Dictionary<string, string> _enumToName = new(StringComparer.OrdinalIgnoreCase);
    private readonly string? _responseArray;
    public IReadOnlyDictionary<string, Profile> Profiles => _profiles;
    // Every raw value met while reading body instances, so a value the rule does
    // not understand (an enum the mappings could not name, say) shows up.
    public readonly SortedDictionary<string, int> Seen = new();
    private T Note<T>(string what, T value)
    {
        string key = $"{what}={value?.ToString() ?? "(unset)"}";
        Seen[key] = Seen.GetValueOrDefault(key) + 1;
        return value;
    }

    public CollisionRules(DefaultFileProvider p, Schema schema)
    {
        foreach (var engine in new[] { "WorldStatic", "WorldDynamic", "Pawn", "Visibility", "Camera", "PhysicsBody", "Vehicle", "Destructible" })
        {
            _channelDefault[engine] = "ECR_Block";
            _enumToName["ECC_" + engine] = engine;
        }
        if (!p.TrySaveAsset("Wardogs/Config/DefaultEngine.ini", out var bytes))
            throw new InvalidOperationException("Wardogs/Config/DefaultEngine.ini not found in the containers");
        var responseRe = new Regex("\\(Channel=\"([^\"]+)\"(?:,Response=(\\w+))?\\)");
        foreach (var raw in Encoding.UTF8.GetString(bytes).Split('\n'))
        {
            var line = raw.Trim();
            if (line.StartsWith("+DefaultChannelResponses="))
            {
                var ch = Regex.Match(line, "Channel=(\\w+)").Groups[1].Value;
                var name = Regex.Match(line, "Name=\"([^\"]+)\"").Groups[1].Value;
                _channelDefault[name] = Regex.Match(line, "DefaultResponse=(\\w+)").Groups[1].Value;
                _enumToName[ch] = name;
            }
            else if (line.StartsWith("+Profiles=") || line.StartsWith("+EditProfiles="))
            {
                var name = Regex.Match(line, "Name=\"([^\"]+)\"").Groups[1].Value;
                var responses = responseRe.Matches(line).ToDictionary(m => m.Groups[1].Value,
                    m => m.Groups[2].Success ? m.Groups[2].Value : "ECR_Block", StringComparer.OrdinalIgnoreCase);
                if (line.StartsWith("+Profiles="))
                    _profiles[name] = new Profile(name, Regex.Match(line, "CollisionEnabled=(\\w+)").Groups[1].Value,
                        Regex.Match(line, "ObjectTypeName=\"([^\"]*)\"").Groups[1].Value, responses);
                else if (_profiles.TryGetValue(name, out var existing))
                    foreach (var (ch, r) in responses) existing.Responses[ch] = r;
            }
        }
        if (!_profiles.ContainsKey(GrenadeProfile))
            throw new InvalidOperationException($"collision profile {GrenadeProfile} not found in DefaultEngine.ini");
        _responseArray = schema.Name("CollisionResponse", t => t.Type == "ArrayProperty");
    }

    public string ChannelName(string? enumText)
    {
        if (string.IsNullOrEmpty(enumText)) return "WorldStatic";
        var e = enumText[(enumText.LastIndexOf(':') + 1)..];
        return _enumToName.GetValueOrDefault(e, e);
    }

    private string ResponseOf(IReadOnlyDictionary<string, string> responses, string channel) =>
        responses.TryGetValue(channel, out var r) ? r : _channelDefault.GetValueOrDefault(channel, "ECR_Block");

    // The members of a BodyInstance, each taken from the nearest object in the
    // template chain that sets it (an object stores only what differs from its
    // template).
    private sealed class Members
    {
        public string? Profile, Enabled, ObjectType;
        public Dictionary<string, string>? Responses;
        public bool Any => Profile != null || Enabled != null || ObjectType != null || Responses != null;
    }

    private Members Gather(UObject? o, string property)
    {
        var m = new Members();
        for (int guard = 0; o != null && guard < 8; guard++, o = Props.Parent(o))
        {
            if (Props.Struct(Props.Own(o, property)) is not { } body) continue;
            m.Profile ??= Props.Text(Props.Own(body, "CollisionProfileName"));
            m.Enabled ??= Note("CollisionEnabled", Tail(Props.Text(Props.Own(body, "CollisionEnabled"))));
            m.ObjectType ??= Note("ObjectType", Props.Text(Props.Own(body, "ObjectType")));
            if (m.Responses == null && Props.Struct(Props.Own(body, "CollisionResponses")) is { } container)
            {
                m.Responses = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
                foreach (var entry in Props.Array(Props.Own(container, _responseArray)))
                    if (Props.Struct(entry.GenericValue) is { } rc)
                    {
                        string channel = Props.Text(Props.Own(rc, "Channel")) ?? "";
                        m.Responses[channel] = Note("Response", Tail(Props.Text(Props.Own(rc, "Response")))) ?? "ECR_Block";
                        if (!_channelDefault.ContainsKey(channel)) Note("unknown channel", channel);
                    }
            }
        }
        return m;
    }

    private static string? Tail(string? enumText) => enumText == null ? null : enumText[(enumText.LastIndexOf(':') + 1)..];

    private Settings? FromMembers(Members m, string source)
    {
        if (!m.Any) return null;
        if (m.Profile != null && m.Profile != "Custom" && m.Profile != "None")
            return _profiles.TryGetValue(m.Profile, out var prof)
                ? new Settings(prof.Enabled, prof.ObjectType, prof.Responses, $"{source} profile {prof.Name}")
                : new Settings("QueryAndPhysics", "WorldStatic", new(), $"{source} unknown profile {m.Profile} (assumed blocking)");
        return new Settings(m.Enabled ?? "QueryAndPhysics", ChannelName(m.ObjectType), m.Responses ?? new(), $"{source} custom");
    }

    // Which settings apply: a component flagged "use default collision" takes
    // its mesh's default body instance; any other component takes its own body
    // instance. Either way, one that sets nothing has the engine default, the
    // BlockAll profile (what the engine gives a static mesh component and a
    // static mesh's body setup when they are created).
    public Settings? MeshDefault(UObject? bodySetup) => FromMembers(Gather(bodySetup, "DefaultInstance"), "mesh default");
    // The settings an object states itself (through its template chain), if any.
    public Settings? Explicit(UObject o, string property = "BodyInstance") => FromMembers(Gather(o, property), "own");

    public Settings Resolve(UObject component, Settings? meshDefault, bool useMeshDefault) =>
        (useMeshDefault ? meshDefault : FromMembers(Gather(component, "BodyInstance"), "component"))
        ?? new Settings("QueryAndPhysics", "WorldStatic", new(), useMeshDefault ? "mesh default unset (BlockAll)" : "component unset (BlockAll)");

    public Verdict Judge(Settings s)
    {
        if (s.Enabled is "NoCollision" or "ProbeOnly" or "QueryAndProbe") return Verdict.NoCollision;
        if (ResponseOf(s.Responses, GrenadeChannel) != "ECR_Block") return Verdict.IgnoresExplosives;
        if (ResponseOf(_profiles[GrenadeProfile].Responses, s.ObjectType) != "ECR_Block") return Verdict.ObjectTypeIgnored;
        return s.Enabled == "QueryOnly" ? Verdict.BlocksQueryOnly : Verdict.Blocks;
    }
}
