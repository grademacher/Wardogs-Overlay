using System.Reflection;
using System.Text.RegularExpressions;

namespace MapBake;

// Development aid: print the public members of CUE4Parse types, so reader code
// can be written against the pinned package version without guessing.
internal static class ApiLookup
{
    public static int Run(Dictionary<string, string> opts)
    {
        var typeRe = new Regex(opts.GetValueOrDefault("type", "^$"), RegexOptions.IgnoreCase);
        var memberRe = new Regex(opts.GetValueOrDefault("members", "."), RegexOptions.IgnoreCase);
        var asm = typeof(CUE4Parse.FileProvider.DefaultFileProvider).Assembly;
        Type[] types;
        try { types = asm.GetTypes(); }
        catch (ReflectionTypeLoadException e) { types = e.Types.Where(t => t != null).ToArray()!; }
        const BindingFlags all = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance | BindingFlags.Static | BindingFlags.DeclaredOnly;
        foreach (var t in types.Where(t => typeRe.IsMatch(t.FullName ?? "")).OrderBy(t => t.FullName))
        {
            Console.WriteLine($"{t.FullName} : {t.BaseType?.Name}");
            if (opts.ContainsKey("names-only")) continue;
            foreach (var m in t.GetMembers(all).Where(m => memberRe.IsMatch(m.Name)))
                Console.WriteLine($"    {m.MemberType,-11} {m}");
        }
        return 0;
    }
}
