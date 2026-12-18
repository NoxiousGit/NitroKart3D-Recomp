using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;

namespace NitroBuilder
{
    internal static class NativeHost
    {
        internal static string Build(string plan, string destination, Run run)
        {
            plan = Path.GetFullPath(plan);
            string[] lines = HistoricalAndroid.ReadPlan(plan);
            bool catalog = lines[0] == "nitro-native-host\t2";
            if (!catalog && lines[0] != "nitro-native-host\t1")
                throw new InvalidDataException("Expected a nitro-native-host v1 or v2 plan.");

            var fileLines = new List<string>();
            var objects = new Dictionary<string, string>(StringComparer.Ordinal);
            var defines = new Dictionary<string, List<string>>(StringComparer.Ordinal);
            const string generated = "runtime/include/hd_world_catalog.h";
            string expectedCatalog = null;
            foreach (string line in lines.Skip(1))
            {
                string[] fields = line.Split('\t');
                if (fields.Length != 3)
                    throw new InvalidDataException("A native host plan requires three fields per row.");
                if (fields[0] == "object")
                {
                    if (!Regex.IsMatch(fields[2], @"\A[0-9a-f]{64}\z") || objects.ContainsKey(fields[1]))
                        throw new InvalidDataException("Invalid or duplicate native object SHA-256.");
                    objects.Add(fields[1], fields[2]);
                }
                else if (fields[0] == "define")
                {
                    if (!Regex.IsMatch(fields[2], @"\A[A-Za-z_][A-Za-z0-9_]{0,127}\z"))
                        throw new InvalidDataException("A macro must be a C identifier. Its value is 1.");
                    List<string> values;
                    if (!defines.TryGetValue(fields[1], out values))
                    {
                        values = new List<string>();
                        defines.Add(fields[1], values);
                    }
                    if (values.Contains(fields[2]))
                        throw new InvalidDataException("Duplicate native source macro.");
                    values.Add(fields[2]);
                }
                else if (catalog && fields[0] == "generated" && fields[1] == generated &&
                         expectedCatalog == null && Regex.IsMatch(fields[2], @"\A[0-9a-f]{64}\z"))
                    expectedCatalog = fields[2];
                else if (fields[0] == "source" || fields[0] == "header" || (catalog && fields[0] == "catalog"))
                    fileLines.Add(line);
                else throw new InvalidDataException("Unexpected native host role: " + fields[0]);
            }

            var rows = HistoricalAndroid.Parse(Path.GetDirectoryName(plan), fileLines, true);
            if (catalog && (expectedCatalog == null || rows.Count(row => row.Role == "catalog") != 1 ||
                rows.Any(row => row.Relative.Equals(generated, StringComparison.OrdinalIgnoreCase))))
                throw new InvalidDataException("Declare one catalog and the expected generated header.");
            var sources = rows.Where(row => row.Role == "source").ToArray();
            var sourceNames = new HashSet<string>(sources.Select(row => row.Relative), StringComparer.Ordinal);
            if (sources.Length == 0 || !sourceNames.SetEquals(objects.Keys) || !sourceNames.IsSupersetOf(defines.Keys) ||
                sources.Select(row => Path.GetFileNameWithoutExtension(row.Relative)).Distinct(StringComparer.OrdinalIgnoreCase).Count() != sources.Length)
                throw new InvalidDataException("Each native source needs one object fingerprint and a distinct filename stem.");

            HistoricalAndroid.VerifyInputs(rows, run);
            string properties;
            string bin = HistoricalAndroid.NdkBin(out properties);
            string clang = PipelineTools.RequiredFile(Path.Combine(bin, "clang.exe"), "NDK clang.exe");
            string clangxx = PipelineTools.RequiredFile(Path.Combine(bin, "clang++.exe"), "NDK clang++.exe");
            var identity = lines.Concat(new[] { properties, clang, clangxx }.Select(run.HashFile)).ToList();
            string python = null;
            if (catalog)
            {
                python = PipelineTools.RequiredFile(PipelineTools.Configured("NITRO_BUILDER_PYTHON"), "NITRO_BUILDER_PYTHON");
                using (var resource = Run.Resource("world_catalog.py")) identity.Add(run.Hash(resource));
                identity.Add(run.HashFile(python));
            }
            return run.Publish(destination, "native-host", PipelineTools.Key(identity.ToArray()), stage =>
            {
                string work = Path.Combine(stage, "nh");
                try
                {
                    HistoricalAndroid.Snapshot(rows, work, run);
                    string runtime = Path.Combine(work, "runtime");
                    var declared = new HashSet<string>(rows.Select(row => row.Relative.Substring("runtime/".Length)),
                        StringComparer.OrdinalIgnoreCase);
                    var receipt = new List<string> { "ndk\t" + HistoricalAndroid.Revision };
                    if (catalog)
                    {
                        using (var resource = Run.Resource("world_catalog.py"))
                        using (var output = File.Create(Path.Combine(work, "world_catalog.py")))
                            run.Copy(resource, output, 1 << 20);
                        Directory.CreateDirectory(Path.Combine(runtime, "include"));
                        PipelineTools.Execute(python, work, run, "-I", "-B", "world_catalog.py",
                            rows.Single(row => row.Role == "catalog").Relative, generated);
                        string header = Path.Combine(work, generated);
                        if (run.HashFile(header) != expectedCatalog)
                            throw new InvalidDataException("Generated sampler header SHA-256 differs.");
                        declared.Add("include/hd_world_catalog.h");
                        File.Copy(header, Path.Combine(stage, "hd_world_catalog.h"));
                        receipt.Add("generated\t" + generated + "\t" + expectedCatalog);
                    }
                    for (int i = 0; i < sources.Length; i++)
                    {
                        var source = sources[i];
                        string unit = source.Relative.Substring("runtime/".Length);
                        string name = Path.GetFileNameWithoutExtension(unit) + ".o";
                        bool cpp = unit.EndsWith(".cpp", StringComparison.Ordinal);
                        var flags = new List<string>(HistoricalAndroid.RuntimeFlags) { "--no-default-config" };
                        if (cpp) flags.Add("-std=c++17");
                        if (Directory.Exists(Path.Combine(runtime, "include"))) flags.AddRange(new[] { "-I", "include" });
                        List<string> macros;
                        if (defines.TryGetValue(source.Relative, out macros))
                            flags.AddRange(macros.Select(macro => "-D" + macro + "=1"));
                        flags.AddRange(new[] { "-MMD", "-MF", name + ".d", "-c", unit, "-o", name });
                        run.Step(i, sources.Length, "Compilation de " + unit, "Compiling " + unit);
                        PipelineTools.ExecuteNative(cpp ? clangxx : clang, runtime, run, flags.ToArray());
                        VerifyDependencies(runtime, name + ".d", declared);
                        string output = Path.Combine(runtime, name);
                        string hash = run.HashFile(output);
                        run.Log("NATIVE HOST OBJECT SHA-256 " + hash + "  " + name);
                        if (hash != objects[source.Relative])
                            throw new InvalidDataException("Native host object differs from its reference: " + name);
                        File.Move(output, Path.Combine(stage, name));
                        receipt.Add("compile\t" + (cpp ? "clang++.exe" : "clang.exe") + " " + string.Join(" ", flags));
                        receipt.Add("object\t" + name + "\t" + hash);
                    }
                    File.WriteAllLines(Path.Combine(stage, "native-host.tsv"), receipt, Run.Utf8);
                    File.WriteAllLines(Path.Combine(stage, "source-roles.tsv"), lines, Run.Utf8);
                    run.Step(sources.Length, sources.Length, "Objets natifs vérifiés", "Native objects verified");
                }
                finally { if (Directory.Exists(work)) Directory.Delete(work, true); }
            });
        }

        private static void VerifyDependencies(string work, string depFile, ISet<string> declared)
        {
            string make = File.ReadAllText(Path.Combine(work, depFile), Run.Utf8).Replace("\\\r\n", " ").Replace("\\\n", " ");
            int colon = make.IndexOf(':');
            if (colon < 1) throw new InvalidDataException("Missing Clang dependency target.");
            foreach (string item in make.Substring(colon + 1).Split((char[])null, StringSplitOptions.RemoveEmptyEntries))
            {
                string path = item.Replace('\\', '/');
                if (!declared.Contains(path))
                    throw new InvalidDataException("Clang read a project input absent from the plan: " + path);
            }
        }
    }
}
