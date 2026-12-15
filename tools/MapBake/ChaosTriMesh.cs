namespace MapBake;

// A mesh set to "use complex collision as simple" collides with a triangle
// mesh the cooker stores in its BodySetup, in the physics engine's own format
// ("Chaos" cooked data). Only the start of that data is needed:
//
//   int32  size of a real number (4)
//   int32  number of convex shapes            (0 for the meshes read here)
//   int32  number of triangle meshes
//   int32  1 (object present), int32 tag, byte 11 (triangle mesh), 13 bytes of flags
//   int32  vertex count, then 3 floats per vertex            (at byte 0x22)
//   int32  1 if indices are 32-bit else 0, int32 triangle count,
//          then 3 indices per triangle (16- or 32-bit)
//   6 floats: the mesh's bounding box (min, max)
//   ... material indices and a search tree, not read.
//
// The stored bounding box must equal the box of the decoded vertices; that is
// the check that the layout was read correctly.
internal sealed record TriMesh(float[] Vertices, int[] Indices, int MeshesInData)
{
    public int TriangleCount => Indices.Length / 3;
    public Vec3 Vertex(int i) => new(Vertices[i * 3], Vertices[i * 3 + 1], Vertices[i * 3 + 2]);
}

internal static class ChaosTriMesh
{
    private const int VertexCountAt = 0x22;

    public static TriMesh? Read(byte[] d, out string? problem)
    {
        problem = null;
        int I32(int at) => BitConverter.ToInt32(d, at);
        if (d.Length < VertexCountAt + 12) { problem = "cooked data too short"; return null; }
        if (I32(0) != 4) { problem = $"unexpected real size {I32(0)}"; return null; }
        if (I32(4) != 0) { problem = $"{I32(4)} convex shapes stored before the triangle mesh (layout not handled)"; return null; }
        int meshes = I32(8);
        if (meshes < 1) { problem = "no triangle mesh in the cooked data"; return null; }
        if (I32(0x0C) != 1 || d[0x14] != 11) { problem = "unexpected triangle mesh header"; return null; }

        int vertexCount = I32(VertexCountAt);
        long indexAt = VertexCountAt + 4 + 12L * vertexCount;
        if (vertexCount < 3 || indexAt + 8 > d.Length) { problem = $"vertex count {vertexCount} does not fit"; return null; }
        var verts = new float[vertexCount * 3];
        Buffer.BlockCopy(d, VertexCountAt + 4, verts, 0, verts.Length * 4);

        int large = I32((int)indexAt), triangles = I32((int)indexAt + 4);
        long boxAt = indexAt + 8 + (long)triangles * 3 * (large == 1 ? 4 : 2);
        if (large is not (0 or 1) || triangles < 1 || boxAt + 24 > d.Length) { problem = $"triangle count {triangles} does not fit"; return null; }
        var index = new int[triangles * 3];
        for (int i = 0; i < index.Length; i++)
        {
            index[i] = large == 1 ? I32((int)indexAt + 8 + i * 4) : BitConverter.ToUInt16(d, (int)indexAt + 8 + i * 2);
            if ((uint)index[i] >= (uint)vertexCount) { problem = "triangle index out of range"; return null; }
        }

        var lo = new[] { float.MaxValue, float.MaxValue, float.MaxValue };
        var hi = new[] { float.MinValue, float.MinValue, float.MinValue };
        for (int i = 0; i < verts.Length; i++)
        {
            if (!float.IsFinite(verts[i])) { problem = "non-finite vertex"; return null; }
            lo[i % 3] = Math.Min(lo[i % 3], verts[i]); hi[i % 3] = Math.Max(hi[i % 3], verts[i]);
        }
        for (int k = 0; k < 3; k++)
        {
            float storedLo = BitConverter.ToSingle(d, (int)boxAt + k * 4), storedHi = BitConverter.ToSingle(d, (int)boxAt + 12 + k * 4);
            float slack = 0.01f + 1e-4f * Math.Max(Math.Abs(storedLo), Math.Abs(storedHi));
            if (Math.Abs(storedLo - lo[k]) > slack || Math.Abs(storedHi - hi[k]) > slack)
            { problem = "bounds check failed: decoded vertices do not match the stored box"; return null; }
        }
        return new TriMesh(verts, index, meshes);
    }
}
