using CUE4Parse.UE4.Objects.Core.Math;

namespace MapBake;

internal readonly record struct Vec3(double X, double Y, double Z)
{
    public static Vec3 operator +(Vec3 a, Vec3 b) => new(a.X + b.X, a.Y + b.Y, a.Z + b.Z);
    public static Vec3 operator -(Vec3 a, Vec3 b) => new(a.X - b.X, a.Y - b.Y, a.Z - b.Z);
    public static Vec3 operator *(Vec3 a, double s) => new(a.X * s, a.Y * s, a.Z * s);
    public static Vec3 From(FVector v) => new(v.X, v.Y, v.Z);
}

// An affine transform in Unreal's convention: a point is a row vector, so
// p' = p * M + T, and `a.Then(b)` applies a first (child, then parent).
internal readonly struct Affine
{
    public readonly Vec3 RowX, RowY, RowZ, T;
    public Affine(Vec3 rowX, Vec3 rowY, Vec3 rowZ, Vec3 t) { RowX = rowX; RowY = rowY; RowZ = rowZ; T = t; }
    public static readonly Affine Identity = new(new(1, 0, 0), new(0, 1, 0), new(0, 0, 1), new(0, 0, 0));

    public Vec3 Direction(Vec3 p) => RowX * p.X + RowY * p.Y + RowZ * p.Z;
    public Vec3 Apply(Vec3 p) => Direction(p) + T;
    public Affine Then(Affine parent) =>
        new(parent.Direction(RowX), parent.Direction(RowY), parent.Direction(RowZ), parent.Apply(T));

    public static Vec3 Rotate(FQuat q, Vec3 v)
    {
        // v + 2w(q x v) + 2 q x (q x v)
        double qx = q.X, qy = q.Y, qz = q.Z, qw = q.W;
        double tx = 2 * (qy * v.Z - qz * v.Y), ty = 2 * (qz * v.X - qx * v.Z), tz = 2 * (qx * v.Y - qy * v.X);
        return new(v.X + qw * tx + (qy * tz - qz * ty), v.Y + qw * ty + (qz * tx - qx * tz), v.Z + qw * tz + (qx * ty - qy * tx));
    }

    // FRotator (degrees) to quaternion, as FRotator::Quaternion() does.
    public static FQuat Quat(FRotator r)
    {
        const double half = Math.PI / 360.0;
        double sp = Math.Sin(r.Pitch * half), cp = Math.Cos(r.Pitch * half);
        double sy = Math.Sin(r.Yaw * half), cy = Math.Cos(r.Yaw * half);
        double sr = Math.Sin(r.Roll * half), cr = Math.Cos(r.Roll * half);
        return new FQuat((float)(cr * sp * sy - sr * cp * cy), (float)(-cr * sp * cy - sr * cp * sy),
            (float)(cr * cp * sy - sr * sp * cy), (float)(cr * cp * cy + sr * sp * sy));
    }

    // Scale, then rotate, then translate.
    public static Affine From(FVector translation, FQuat rotation, FVector scale) =>
        new(Rotate(rotation, new(scale.X, 0, 0)), Rotate(rotation, new(0, scale.Y, 0)), Rotate(rotation, new(0, 0, scale.Z)), Vec3.From(translation));
    public static Affine From(FVector translation, FRotator rotation, FVector scale) => From(translation, Quat(rotation), scale);
    public static Affine From(FTransform t) => From(t.Translation, t.Rotation, t.Scale3D);
}

// One simple collision shape of a mesh, as a convex set of points in the
// mesh's own space (cm). A box is its 8 corners; spheres and capsules are
// approximated by points on their surface; a convex hull is its vertices.
internal sealed record Shape(string Kind, Vec3[] Points)
{
    public static Shape Box(FVector center, FRotator rotation, double x, double y, double z)
    {
        var frame = Affine.From(center, rotation, new FVector(1, 1, 1));
        var pts = new Vec3[8];
        for (int i = 0; i < 8; i++)
            pts[i] = frame.Apply(new((i & 1) == 0 ? -x / 2 : x / 2, (i & 2) == 0 ? -y / 2 : y / 2, (i & 4) == 0 ? -z / 2 : z / 2));
        return new Shape("box", pts);
    }

    // A capsule along local Z: cylinder of `length` plus two hemispheres.
    // A sphere is a capsule of zero length.
    public static Shape Capsule(string kind, FVector center, FRotator rotation, double radius, double length)
    {
        var frame = Affine.From(center, rotation, new FVector(1, 1, 1));
        const int around = 12, rings = 3;
        var pts = new List<Vec3>();
        for (int side = -1; side <= 1; side += 2)
        {
            double capZ = side * length / 2;
            for (int ring = 0; ring <= rings; ring++)
            {
                double lat = (Math.PI / 2) * ring / rings;             // 0 = equator, pi/2 = pole
                double r = radius * Math.Cos(lat), z = capZ + side * radius * Math.Sin(lat);
                if (ring == rings) { pts.Add(frame.Apply(new(0, 0, z))); continue; }
                for (int k = 0; k < around; k++)
                {
                    double a = 2 * Math.PI * k / around;
                    pts.Add(frame.Apply(new(r * Math.Cos(a), r * Math.Sin(a), z)));
                }
            }
        }
        return new Shape(kind, pts.ToArray());
    }

    public static Shape Convex(Affine frame, IEnumerable<FVector> vertices) =>
        new("convex", vertices.Select(v => frame.Apply(Vec3.From(v))).ToArray());
}

internal static class Footprint
{
    // Convex hull of the XY projection (monotone chain), counter-clockwise.
    public static List<(double X, double Y)> Hull(IEnumerable<Vec3> points)
    {
        var p = points.Select(v => (v.X, v.Y)).Distinct().OrderBy(v => v.X).ThenBy(v => v.Y).ToList();
        if (p.Count < 3) return p;
        static double Cross((double X, double Y) o, (double X, double Y) a, (double X, double Y) b) =>
            (a.X - o.X) * (b.Y - o.Y) - (a.Y - o.Y) * (b.X - o.X);
        var hull = new List<(double X, double Y)>();
        for (int pass = 0; pass < 2; pass++)
        {
            int start = hull.Count;
            foreach (var pt in pass == 0 ? p : Enumerable.Reverse(p))
            {
                while (hull.Count - start >= 2 && Cross(hull[^2], hull[^1], pt) <= 0) hull.RemoveAt(hull.Count - 1);
                hull.Add(pt);
            }
            hull.RemoveAt(hull.Count - 1);
        }
        return hull;
    }

    public static double Area(List<(double X, double Y)> hull)
    {
        double a = 0;
        for (int i = 0; i < hull.Count; i++)
        {
            var (x1, y1) = hull[i]; var (x2, y2) = hull[(i + 1) % hull.Count];
            a += x1 * y2 - x2 * y1;
        }
        return Math.Abs(a) / 2;
    }

    // Walks the grid rows (cells of `size`) the convex polygon touches and
    // reports, for each, the inclusive range of grid columns it touches there.
    // Conservative: a cell the polygon only clips is included, so a thin wall
    // never falls between cell centres.
    public static void Scan(List<(double X, double Y)> hull, double size, Action<int, int, int> row)
    {
        if (hull.Count == 0) return;
        double minY = double.MaxValue, maxY = double.MinValue;
        foreach (var h in hull) { minY = Math.Min(minY, h.Y); maxY = Math.Max(maxY, h.Y); }
        int r0 = (int)Math.Floor(minY / size), r1 = (int)Math.Floor(maxY / size);
        for (int r = r0; r <= r1; r++)
        {
            double y0 = r * size, y1 = y0 + size, lo = double.MaxValue, hi = double.MinValue;
            for (int i = 0; i < hull.Count; i++)
            {
                var a = hull[i]; var b = hull[(i + 1) % hull.Count];
                if (Math.Max(a.Y, b.Y) < y0 || Math.Min(a.Y, b.Y) > y1) continue;
                double t0 = 0, t1 = 1;                                  // the part of edge a-b inside the row
                if (a.Y != b.Y)
                {
                    double ta = (y0 - a.Y) / (b.Y - a.Y), tb = (y1 - a.Y) / (b.Y - a.Y);
                    t0 = Math.Max(0, Math.Min(ta, tb)); t1 = Math.Min(1, Math.Max(ta, tb));
                }
                double xa = a.X + (b.X - a.X) * t0, xb = a.X + (b.X - a.X) * t1;
                lo = Math.Min(lo, Math.Min(xa, xb)); hi = Math.Max(hi, Math.Max(xa, xb));
            }
            if (lo <= hi) row(r, (int)Math.Floor(lo / size), (int)Math.Floor(hi / size));
        }
    }
}
