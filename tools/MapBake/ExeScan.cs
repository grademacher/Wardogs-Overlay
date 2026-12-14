using System.Text;
using System.Text.RegularExpressions;

namespace MapBake;

// Read-only look at the game executable on disk: PE sections (name, size, entropy)
// to judge whether the code is readable as shipped, plus marker strings (Oodle,
// protection, build id). It does not extract or print any key material.
internal static class ExeScan
{
    public static void Run(string exe)
    {
        var bytes = File.ReadAllBytes(exe);
        int pe = BitConverter.ToInt32(bytes, 0x3C);
        int sections = BitConverter.ToUInt16(bytes, pe + 6);
        int optSize = BitConverter.ToUInt16(bytes, pe + 20);
        int sec = pe + 24 + optSize;
        Console.WriteLine($"{Path.GetFileName(exe)} size={bytes.Length} sections={sections}");
        for (int i = 0; i < sections; i++)
        {
            int o = sec + i * 40;
            var name = Encoding.ASCII.GetString(bytes, o, 8).TrimEnd('\0');
            uint vsize = BitConverter.ToUInt32(bytes, o + 8);
            uint rawSize = BitConverter.ToUInt32(bytes, o + 16);
            uint rawPtr = BitConverter.ToUInt32(bytes, o + 20);
            uint chars = BitConverter.ToUInt32(bytes, o + 36);
            double ent = rawSize > 0 && rawPtr + rawSize <= bytes.Length ? Entropy(bytes, (int)rawPtr, (int)rawSize) : 0;
            Console.WriteLine($"  {name,-8} vsize={vsize,10} raw={rawSize,10} entropy={ent:F2} flags=0x{chars:X8}");
        }
        var ascii = Encoding.Latin1.GetString(bytes);
        var re = new Regex(@"Oodle[\x20-\x7e]{0,48}|oo2core[\x20-\x7e]{0,24}|\+\+Wardogs\+[\x20-\x7e]{0,40}|Live-CL-\d+|EasyAntiCheat|BattlEye|Denuvo|Themida|VMProtect|\.arxan|\.vmp\d");
        var hits = re.Matches(ascii).Select(m => m.Value).GroupBy(v => v).OrderBy(g => g.Key).Take(80);
        foreach (var h in hits) Console.WriteLine($"  str x{h.Count()}: {h.Key}");
        var wide = Encoding.Unicode.GetString(bytes, 0, bytes.Length & ~1);
        foreach (var h in re.Matches(wide).Select(m => m.Value).GroupBy(v => v).OrderBy(g => g.Key).Take(40))
            Console.WriteLine($"  wstr x{h.Count()}: {h.Key}");
    }

    private static double Entropy(byte[] b, int off, int len)
    {
        var c = new long[256];
        for (int i = off; i < off + len; i++) c[b[i]]++;
        double e = 0;
        foreach (var n in c) if (n > 0) { double p = (double)n / len; e -= p * Math.Log2(p); }
        return e;
    }
}
