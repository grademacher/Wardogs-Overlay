using CUE4Parse.UE4.Objects.Core.Math;

namespace MapBake;

// `MapBake selfcheck` (no game files needed): the geometry helpers against
// values worked out by hand, so a sign or ordering mistake cannot hide in the
// measurements built on them.
internal static class SelfCheck
{
    private static int _failed, _run;

    private static void Check(string what, bool ok)
    {
        _run++;
        if (ok) return;
        _failed++;
        Console.WriteLine($"FAIL: {what}");
    }

    private static bool Near(Vec3 a, double x, double y, double z) =>
        Math.Abs(a.X - x) < 1e-4 && Math.Abs(a.Y - y) < 1e-4 && Math.Abs(a.Z - z) < 1e-4;

    public static int Run()
    {
        var zero = new FVector(0, 0, 0);
        var one = new FVector(1, 1, 1);
        Affine Rot(float pitch, float yaw, float roll) => Affine.From(zero, new FRotator(pitch, yaw, roll), one);

        // Unreal's rotator: yaw turns +X towards +Y, pitch lifts +X towards +Z,
        // roll drops +Y towards -Z.
        Check("yaw 90 takes +X to +Y", Near(Rot(0, 90, 0).Apply(new(1, 0, 0)), 0, 1, 0));
        Check("pitch 90 takes +X to +Z", Near(Rot(90, 0, 0).Apply(new(1, 0, 0)), 0, 0, 1));
        Check("roll 90 takes +Y to -Z", Near(Rot(0, 0, 90).Apply(new(0, 1, 0)), 0, 0, -1));
        Check("identity rotator leaves a point alone", Near(Rot(0, 0, 0).Apply(new(3, 4, 5)), 3, 4, 5));

        // Scale first, then rotate, then translate.
        var srt = Affine.From(new FVector(10, 20, 30), new FRotator(0, 90, 0), new FVector(2, 1, 1));
        Check("scale, rotate, translate order", Near(srt.Apply(new(1, 0, 0)), 10, 22, 30));

        // Child then parent: a child 100 along its parent's X, parent turned 90 and raised 50.
        var child = Affine.From(new FVector(100, 0, 0), new FRotator(0, 0, 0), one);
        var parent = Affine.From(new FVector(0, 0, 50), new FRotator(0, 90, 0), one);
        Check("child-then-parent composition", Near(child.Then(parent).Apply(new(0, 0, 0)), 0, 100, 50));
        Check("composition differs from the reverse order", !Near(parent.Then(child).Apply(new(0, 0, 0)), 0, 100, 50));

        // A box 200 x 100 x 50 turned 90 in yaw spans 100 x 200 on the ground.
        var box = Shape.Box(new FVector(0, 0, 0), new FRotator(0, 90, 0), 200, 100, 50);
        Check("box has 8 corners", box.Points.Length == 8);
        Check("yawed box footprint", Math.Abs(box.Points.Max(p => p.X) - 50) < 1e-3 && Math.Abs(box.Points.Max(p => p.Y) - 100) < 1e-3 && Math.Abs(box.Points.Max(p => p.Z) - 25) < 1e-3);
        var hull = Footprint.Hull(box.Points);
        Check("hull of a box footprint has 4 corners", hull.Count == 4);

        // A capsule of radius 10 and length 40 along Z reaches 30 up and 10 out.
        var capsule = Shape.Capsule("capsule", zero, default, 10, 40);
        Check("capsule extent", Math.Abs(capsule.Points.Max(p => p.Z) - 30) < 1e-6 && Math.Abs(capsule.Points.Min(p => p.Z) + 30) < 1e-6 && Math.Abs(capsule.Points.Max(p => p.X) - 10) < 1e-6);

        // Grid scan: which 25 cm cells a shape touches.
        List<(int Row, int C0, int C1)> Rows(List<(double X, double Y)> poly)
        {
            var rows = new List<(int, int, int)>();
            Footprint.Scan(poly, 25, (r, a, b) => rows.Add((r, a, b)));
            return rows;
        }
        var square = Rows([(10, 10), (30, 10), (30, 30), (10, 30)]);
        Check("square over four cells", square.Count == 2 && square.All(r => r.C0 == 0 && r.C1 == 1) && square[0].Row == 0 && square[1].Row == 1);
        var negative = Rows([(-30, -30), (-10, -30), (-10, -10), (-30, -10)]);
        Check("negative coordinates floor downwards", negative.Count == 2 && negative[0].Row == -2 && negative.All(r => r.C0 == -2 && r.C1 == -1));
        var thinWall = Rows([(5, 0), (6, 0), (6, 100), (5, 100)]);
        Check("a 1 cm wall still fills every row it crosses", thinWall.Count == 5 && thinWall.All(r => r.C0 == 0 && r.C1 == 0));
        var diagonal = Rows([(0, 0), (100, 100)]);
        Check("a diagonal line touches a connected run of cells", diagonal.Count == 5 && diagonal.Take(4).Select((r, i) => r.C0 == i && r.C1 >= i).All(x => x));
        var point = Rows([(60, 60)]);
        Check("a single point marks one cell", point.Count == 1 && point[0] == (2, 2, 2));
        var triangle = Rows([(0, 0), (100, 0), (0, 100)]);
        Check("triangle rows narrow towards the apex", triangle.Count == 5 && triangle[0].C1 == 4 && triangle[3].C1 <= 1 && triangle.All(r => r.C0 == 0));

        // Cooked triangle mesh layout.
        byte[] Blob(int convexes, float boxMaxZ, int indexCount = 6)
        {
            var b = new List<byte>();
            void I(int v) => b.AddRange(BitConverter.GetBytes(v));
            void F(float v) => b.AddRange(BitConverter.GetBytes(v));
            I(4); I(convexes); I(1); I(1); I(0); b.Add(11); b.AddRange(new byte[13]);
            I(4);
            foreach (var v in new float[] { 0, 0, 0, 100, 0, 0, 100, 100, 5, 0, 100, 5 }) F(v);
            I(0); I(indexCount / 3);
            foreach (ushort i in new ushort[] { 0, 1, 2, 0, 2, 3 }.Take(indexCount)) b.AddRange(BitConverter.GetBytes(i));
            F(0); F(0); F(0); F(100); F(100); F(boxMaxZ);
            b.AddRange(new byte[40]);
            return b.ToArray();
        }
        var mesh = ChaosTriMesh.Read(Blob(0, 5), out var problem);
        Check("triangle mesh reads", mesh != null && problem == null && mesh.TriangleCount == 2 && mesh.Vertices.Length == 12 && Near(mesh.Vertex(2), 100, 100, 5) && mesh.Indices[5] == 3);
        Check("a wrong stored box is rejected", ChaosTriMesh.Read(Blob(0, 6), out problem) == null && problem!.Contains("bounds"));
        Check("convex shapes ahead of the mesh are refused, not misread", ChaosTriMesh.Read(Blob(1, 5), out problem) == null && problem!.Contains("convex"));
        Check("truncated data is refused", ChaosTriMesh.Read(Blob(0, 5).Take(60).ToArray(), out problem) == null);
        var badIndex = Blob(0, 5);
        badIndex[0x26 + 48 + 8] = 9;                                    // first index -> 9, past the 4 vertices
        Check("an index past the vertices is refused", ChaosTriMesh.Read(badIndex, out problem) == null && problem!.Contains("index"));

        Console.WriteLine(_failed == 0 ? $"selfcheck: all {_run} checks passed" : $"selfcheck: {_failed} of {_run} checks FAILED");
        return _failed == 0 ? 0 : 1;
    }
}
