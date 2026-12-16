using CUE4Parse.FileProvider;
using CUE4Parse.UE4.Assets;
using CUE4Parse.UE4.Assets.Exports;
using CUE4Parse.UE4.Assets.Exports.Component.SplineMesh;
using CUE4Parse.UE4.Assets.Exports.Component.StaticMesh;
using CUE4Parse.UE4.Assets.Objects;
using CUE4Parse.UE4.Objects.Core.Math;
using CUE4Parse.UE4.Objects.PhysicsEngine;
using CUE4Parse.UE4.Objects.UObject;

namespace MapBake;

// The simple collision of one static mesh, read from its BodySetup.
internal sealed class MeshCollision
{
    public string Path = "";
    public List<Shape> Shapes = [];
    public string TraceFlag = "CTF_UseDefault";
    // The mesh's own default collision settings, or null when it sets none.
    public CollisionRules.Settings? Default;
    public int DisabledShapes, UnsupportedShapes;
    public string? Problem;
    // "Use complex collision as simple": the mesh collides with its render
    // triangles, and any simple shapes it has are not used.
    public bool ComplexAsSimple => TraceFlag == "CTF_UseComplexAsSimple";
    public TriMesh? Triangles;
    public int TriangleCount;
    public string? TriangleProblem;
    // The 64 m ground meshes generated from the landscape: terrain, not an obstacle.
    public bool IsGroundTile => Path.Contains("/Landscape/Generated/SM_CustomLandscape", StringComparison.OrdinalIgnoreCase);
}

// One static mesh component of a level, with the world transform of each copy
// of its mesh (one for a plain component, one per instance for an instanced one).
internal sealed record Placement(UObject Component, string OwnerClass, string? Skip, MeshCollision? Mesh,
    CollisionRules.Settings? Settings, CollisionRules.Verdict Verdict, List<Affine> Instances);

internal sealed class WorldReader
{
    private readonly CollisionRules _rules;
    private readonly string? _attachParent, _aggGeom, _spheres, _boxes, _capsules, _convexes, _tapered, _traceFlag, _convexVerts, _useDefaultCollision;
    private readonly Dictionary<string, MeshCollision> _meshes = new();
    public int ParentFromTemplate, ParentMissing, InstancesFromTemplate;
    // Ground tile meshes are numerous and each is placed once, so their
    // triangles are kept only when a caller asks (and frees them after use).
    public bool KeepGroundTriangles;
    public IReadOnlyDictionary<string, MeshCollision> Meshes => _meshes;

    public WorldReader(DefaultFileProvider p, Schema schema, CollisionRules rules)
    {
        _rules = rules;
        _attachParent = schema.Name("SceneComponent", Schema.IsObject);
        _aggGeom = schema.Name("BodySetup", Schema.IsStruct("KAggregateGeom"));
        _spheres = schema.Name("KAggregateGeom", Schema.IsArrayOfStruct("KSphereElem"));
        _boxes = schema.Name("KAggregateGeom", Schema.IsArrayOfStruct("KBoxElem"));
        _capsules = schema.Name("KAggregateGeom", Schema.IsArrayOfStruct("KSphylElem"));
        _convexes = schema.Name("KAggregateGeom", Schema.IsArrayOfStruct("KConvexElem"));
        _tapered = schema.Name("KAggregateGeom", Schema.IsArrayOfStruct("KTaperedCapsuleElem"));
        _traceFlag = schema.Name("BodySetupCore", Schema.IsEnum("ECollisionTraceFlag"));
        _convexVerts = schema.Name("KConvexElem", Schema.IsArrayOfStruct("Vector"));
        // bUseDefaultCollision is obfuscated. In the engine header it is declared
        // two bit-flags before bReverseCulling (bUseDefaultCollision,
        // bSortTriangles, bReverseCulling), and bReverseCulling keeps its name.
        var flags = schema.Names("StaticMeshComponent", t => t.Type == "BoolProperty");
        int reverse = flags.IndexOf("bReverseCulling");
        _useDefaultCollision = reverse >= 2 ? flags[reverse - 2] : null;
    }

    public string Describe() =>
        $"attach={_attachParent} aggGeom={_aggGeom} boxes={_boxes} spheres={_spheres} capsules={_capsules} convexes={_convexes} " +
        $"convexVerts={_convexVerts} traceFlag={_traceFlag} useDefaultCollision={_useDefaultCollision} (by header order)";

    public IEnumerable<Placement> Read(IPackage pkg)
    {
        List<UObject> exports = [];
        foreach (var lazy in pkg.ExportsLazy)
        {
            try { if (lazy.Value is { } e) exports.Add(e); }
            catch { /* one unreadable export does not hide the rest */ }
        }
        var siblings = new Dictionary<(string, string), UObject>();
        foreach (var e in exports) siblings.TryAdd((e.Outer?.Name.Text ?? "", e.Name), e);

        foreach (var e in exports)
        {
            if (e is not UStaticMeshComponent) continue;
            string owner = e.Outer?.Class?.Name.Text ?? "(none)";
            Placement Skipped(string why) => new(e, owner, why, null, null, default, []);

            if (owner.Contains("HLOD", StringComparison.OrdinalIgnoreCase)) { yield return Skipped("far-distance stand-in (HLOD)"); continue; }
            if (e is USplineMeshComponent) { yield return Skipped("spline mesh (bent along a curve, not handled)"); continue; }
            // A smashable window's pane blocks by its collision settings, but a
            // thrown grenade breaks it and flies on (seen live 2026-12-15); the
            // frame around it belongs to the building mesh and stays.
            if (e.Name == SmashableGlass && DerivesFrom(e.Outer, SmashableWindow))
            { yield return Skipped("smashable window glass (a grenade breaks it)"); continue; }
            if (Props.Find(e, "StaticMesh") is not FPackageIndex { IsNull: false } meshRef || meshRef.ResolvedObject is not { } resolved)
            { yield return Skipped("no mesh assigned"); continue; }

            var mesh = Mesh(resolved);
            // A StaticMeshActor's own component starts with "use default
            // collision" on; other components start with it off.
            bool actorDefault = e.Name == "StaticMeshComponent0" && owner == "StaticMeshActor";
            bool useMeshDefault = Props.Find(e, _useDefaultCollision) is bool flag ? flag : actorDefault;
            var settings = _rules.Resolve(e, mesh.Default, useMeshDefault);
            var verdict = _rules.Judge(settings);

            var world = World(e, siblings);
            var instances = new List<Affine>();
            if (e is UInstancedStaticMeshComponent)
            {
                // An instanced component that stores no instances of its own
                // inherits them from its template (a Blueprint's component).
                var data = (e as UInstancedStaticMeshComponent)?.PerInstanceSMData;
                UObject? from = e;
                for (int guard = 0; (data == null || data.Length == 0) && from != null && guard < 8; guard++)
                {
                    from = Props.Parent(from);
                    data = (from as UInstancedStaticMeshComponent)?.PerInstanceSMData;
                    if (data is { Length: > 0 }) InstancesFromTemplate++;
                }
                foreach (var inst in data ?? [])
                    instances.Add(Affine.From(inst.TransformData).Then(world));
            }
            else
                instances.Add(world);
            yield return new Placement(e, owner, null, mesh, settings, verdict, instances);
        }
    }

    // WDSmashableWindow (native) and its glass component; Blueprints such as
    // B_SmashableWindowMaster derive from it.
    private const string SmashableWindow = "WDSmashableWindow", SmashableGlass = "WindowMesh";
    private readonly Dictionary<string, bool> _derives = new();

    // Whether an object's class is, or descends from, the named class: Blueprint
    // classes are followed through their parent (SuperStruct) chain.
    private bool DerivesFrom(ResolvedObject? obj, string className)
    {
        var cls = obj?.Class;
        if (cls == null) return false;
        string key = cls.GetPathName(true) + "|" + className;
        if (_derives.TryGetValue(key, out var known)) return known;
        bool found = false;
        for (int guard = 0; cls != null && guard < 16; guard++)
        {
            if (cls.Name.Text == className) { found = true; break; }
            var super = cls.Super;
            if (super == null)
            {
                // An imported Blueprint class: load it to read its parent.
                try { super = (cls.Load() as UStruct)?.SuperStruct?.ResolvedObject; } catch { super = null; }
            }
            cls = super;
        }
        return _derives[key] = found;
    }

    // Component-to-world: its own relative transform, then each attach parent's.
    private Affine World(UObject component, Dictionary<(string, string), UObject> siblings)
    {
        var m = Affine.Identity;
        UObject? cur = component;
        for (int guard = 0; cur != null && guard < 12; guard++)
        {
            var l = Props.Vector(Props.Find(cur, "RelativeLocation"), new FVector(0, 0, 0));
            var r = Props.Native<FRotator>(Props.Find(cur, "RelativeRotation")) ?? default;
            var s = Props.Vector(Props.Find(cur, "RelativeScale3D"), new FVector(1, 1, 1));
            m = m.Then(Affine.From(l, r, s));
            cur = ParentOf(cur, siblings);
        }
        return m;
    }

    private UObject? ParentOf(UObject c, Dictionary<(string, string), UObject> siblings)
    {
        if (Props.Own(c, _attachParent) is FPackageIndex own)
        {
            if (own.IsNull) return null;
            try { return own.Load<UObject>(); } catch { ParentMissing++; return null; }
        }
        // Not stored on this object: its template's parent belongs to the
        // Blueprint, so use the same-named component of this object's own actor.
        if (Props.Find(c, _attachParent) is not FPackageIndex { IsNull: false } inherited) return null;
        string? name = inherited.ResolvedObject?.Name.Text;
        if (name != null && siblings.TryGetValue((c.Outer?.Name.Text ?? "", name), out var sibling) && !ReferenceEquals(sibling, c))
        { ParentFromTemplate++; return sibling; }
        ParentMissing++;
        return null;
    }

    private MeshCollision Mesh(ResolvedObject resolved)
    {
        string path = resolved.GetPathName(true);
        if (_meshes.TryGetValue(path, out var known)) return known;
        var mc = _meshes[path] = new MeshCollision { Path = path };
        UObject? body = null;
        try
        {
            // Only the BodySetup export is read: the mesh export itself does not
            // deserialize with the current mappings file.
            string meshName = resolved.Name.Text;
            foreach (var lazy in resolved.Package?.ExportsLazy ?? [])
            {
                UObject? e;
                try { e = lazy.Value; } catch { continue; }
                if (e is { ExportType: "BodySetup" } && e.Outer?.Name.Text == meshName) { body = e; break; }
            }
        }
        catch (Exception ex) { mc.Problem = $"{ex.GetType().Name}: {ex.Message}"; return mc; }
        if (body == null) { mc.Problem ??= "no BodySetup export"; return mc; }
        // Everything needed is copied out here; the BodySetup (and with it the
        // whole mesh package) is not kept.
        mc.Default = _rules.MeshDefault(body);

        // The mappings could not name this enum's values, so it arrives as a number.
        string flag = Tail(Props.Text(Props.Find(body, _traceFlag))) ?? "CTF_UseDefault";
        mc.TraceFlag = flag switch
        {
            "0" => "CTF_UseDefault", "1" => "CTF_UseSimpleAndComplex", "2" => "CTF_UseSimpleAsComplex", "3" => "CTF_UseComplexAsSimple", _ => flag,
        };
        if (mc.ComplexAsSimple)
        {
            var cooked = (body as UBodySetup)?.CookedFormatData?.Formats.FirstOrDefault(f => f.Key.Text == "Chaos").Value?.Data;
            if (cooked == null) mc.TriangleProblem = "no cooked triangle data";
            else if (ChaosTriMesh.Read(cooked, out mc.TriangleProblem) is { } tri)
            {
                mc.TriangleCount = tri.TriangleCount;
                if (tri.MeshesInData > 1) mc.TriangleProblem = $"first of {tri.MeshesInData} triangle meshes only";
                if (!mc.IsGroundTile || KeepGroundTriangles) mc.Triangles = tri;
            }
            return mc;
        }
        if (Props.Struct(Props.Find(body, _aggGeom)) is not { } agg) return mc;
        foreach (var s in Elems(agg, _boxes, mc))
            mc.Shapes.Add(Shape.Box(Center(s), Rotation(s), Dim(s, "X"), Dim(s, "Y"), Dim(s, "Z")));
        foreach (var s in Elems(agg, _spheres, mc))
            mc.Shapes.Add(Shape.Capsule("sphere", Center(s), default, Dim(s, "Radius"), 0));
        foreach (var s in Elems(agg, _capsules, mc))
            mc.Shapes.Add(Shape.Capsule("capsule", Center(s), Rotation(s), Dim(s, "Radius"), Dim(s, "Length")));
        foreach (var s in Elems(agg, _convexes, mc))
        {
            var verts = Props.Array(Props.Own(s, _convexVerts)).Select(v => Props.Native<FVector>(v.GenericValue)).Where(v => v != null).Select(v => v!.Value).ToList();
            if (verts.Count < 4) { mc.UnsupportedShapes++; continue; }
            var frame = (Props.Own(s, "Transform") as FScriptStruct)?.StructType is FTransform t ? Affine.From(t) : Affine.Identity;
            mc.Shapes.Add(Shape.Convex(frame, verts));
        }
        mc.UnsupportedShapes += Props.Array(Props.Own(agg, _tapered)).Count;
        return mc;
    }

    private static IEnumerable<FStructFallback> Elems(FStructFallback agg, string? member, MeshCollision mc)
    {
        foreach (var entry in Props.Array(Props.Own(agg, member)))
        {
            if (Props.Struct(entry.GenericValue) is not { } s) continue;
            if (Tail(Props.Text(Props.Own(s, "CollisionEnabled"))) == "NoCollision") { mc.DisabledShapes++; continue; }
            yield return s;
        }
    }

    private static FVector Center(FStructFallback s) => Props.Vector(Props.Own(s, "Center"), new FVector(0, 0, 0));
    private static FRotator Rotation(FStructFallback s) => Props.Native<FRotator>(Props.Own(s, "Rotation")) ?? default;
    // A shape stores only what differs from the engine's default element, whose sizes are all 1.
    private static double Dim(FStructFallback s, string name) => Props.Number(Props.Own(s, name), 1);
    private static string? Tail(string? enumText) => enumText == null ? null : enumText[(enumText.LastIndexOf(':') + 1)..];
}
