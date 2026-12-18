using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;

namespace NitroBuilder
{
    internal static class HistoricalAndroid
    {
        internal const string Revision = "29.0.14206865";
        internal static readonly string[] RuntimeFlags = { "--target=aarch64-linux-android28", "-O2", "-fPIC", "-Wall", "-Wextra", "-Werror" };

        internal sealed class Entry
        {
            internal string Role, Relative, Source, Sha;
        }

        internal static string[] ReadPlan(string plan, int maxRows = 513, int maxBytes = 256 << 10)
        {
            using (var file = Run.Open(plan))
            using (var reader = new StreamReader(file, Run.Utf8, false))
            {
                if (file.Length > maxBytes) throw new InvalidDataException("Plan exceeds its byte limit.");
                var lines = new List<string>();
                for (string line; (line = reader.ReadLine()) != null;)
                {
                    if (line.Length == 0) continue;
                    if (lines.Count >= maxRows) throw new InvalidDataException("Plan has too many rows.");
                    lines.Add(line);
                }
                if (lines.Count == 0) throw new InvalidDataException("Android source plan is empty.");
                return lines.ToArray();
            }
        }

        internal static void CheckLauncher(IList<Entry> rows)
        {
            if (!rows.Any(row => row.Role == "java") ||
                rows.Count(row => row.Role == "android" && row.Relative == "android/AndroidManifest.xml") != 1)
                throw new InvalidDataException("The source launcher requires Java sources and an Android manifest.");
            foreach (var row in rows.Where(row => row.Role == "android"))
            {
                string ext = Path.GetExtension(row.Relative).ToLowerInvariant();
                bool allowedPath = row.Relative == "android/AndroidManifest.xml" ||
                    row.Relative.StartsWith("android/res/", StringComparison.Ordinal) ||
                    row.Relative.StartsWith("android/assets/", StringComparison.Ordinal);
                if (!allowedPath || new[] { ".dex", ".class", ".jar", ".apk", ".so", ".o", ".a" }.Contains(ext))
                    throw new InvalidDataException("Source launcher plans exclude prebuilt Android code: " + row.Relative);
            }
        }

        internal static void VerifyInputs(IEnumerable<Entry> rows, Run run)
        {
            long budget = 0;
            foreach (Entry row in rows)
            {
                using (var file = Run.Open(row.Source))
                {
                    CheckBudget(row, file, ref budget);
                    if (run.Hash(file) != row.Sha)
                        throw new InvalidDataException("Android input SHA-256 mismatch: " + row.Relative);
                }
            }
        }

        internal static void Snapshot(IEnumerable<Entry> rows, string work, Run run)
        {
            long budget = 0;
            foreach (Entry row in rows)
            {
                string snapshot = Path.Combine(work, row.Relative.Replace('/', Path.DirectorySeparatorChar));
                Directory.CreateDirectory(Path.GetDirectoryName(snapshot));
                using (var file = Run.Open(row.Source))
                using (var output = new FileStream(snapshot, FileMode.CreateNew))
                {
                    CheckBudget(row, file, ref budget);
                    run.Copy(file, output, file.Length);
                }
                if (run.HashFile(snapshot) != row.Sha)
                    throw new InvalidDataException("Android input SHA-256 mismatch: " + row.Relative);
            }
        }

        private static void CheckBudget(Entry row, Stream file, ref long budget)
        {
            budget += file.Length;
            if (budget > (768L << 20) || file.Length > (row.Role == "guest" ? 512L << 20 : 128L << 20))
                throw new InvalidDataException("Android source inputs exceed the size budget.");
        }

        internal static string NdkBin(out string properties)
        {
            string ndk = PipelineTools.Configured("NITRO_BUILDER_NDK");
            properties = PipelineTools.ToolIn("NITRO_BUILDER_NDK", "source.properties");
            if (!File.ReadAllLines(properties).Any(line => line.Split('=').Length == 2 &&
                line.Split('=')[0].Trim() == "Pkg.Revision" && line.Split('=')[1].Trim() == Revision))
                throw new InvalidDataException("The historical native preset requires Android NDK r29 (" + Revision + ").");
            return Path.Combine(ndk, "toolchains", "llvm", "prebuilt", "windows-x86_64", "bin");
        }

        internal static List<Entry> Parse(string root, IEnumerable<string> lines, bool allowIncludes = false)
        {
            var entries = new List<Entry>();
            var names = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (string line in lines)
            {
                string[] column = line.Split('\t');
                if (column.Length != 3 || !Regex.IsMatch(column[2], @"\A[0-9a-f]{64}\z")
                    || !Regex.IsMatch(column[1], @"\A[A-Za-z0-9_-][A-Za-z0-9_.-]*(?:/[A-Za-z0-9_-][A-Za-z0-9_.-]*)*\z") ||
                    column[1].Split('/').Any(part => part.EndsWith(".", StringComparison.Ordinal)) || !names.Add(column[1]))
                    throw new InvalidDataException("Invalid or duplicated historical role entry.");
                string role = column[0], name = column[1];
                string ext = Path.GetExtension(name);
                bool supported = (role == "guest" && name.StartsWith("guest/") && (ext == ".ipa" || ext == ".macho"))
                    || (role == "profile" && name.StartsWith("guest/") && ext == ".tsv")
                    || (role == "source" && name.StartsWith("runtime/") && (ext == ".c" || ext == ".cpp"))
                    || (role == "header" && name.StartsWith("runtime/") && (ext == ".h" || ext == ".hpp" || (allowIncludes && ext == ".inc")))
                    || (allowIncludes && role == "catalog" && name == "runtime/catalog.json")
                    || (role == "java" && name.StartsWith("src/") && ext == ".java")
                    || (role == "android" && name.StartsWith("android/"));
                if (!supported) throw new InvalidDataException("Unexpected historical role or filename: " + role + " " + name);
                string source = root;
                foreach (string part in column[1].Split('/'))
                {
                    source = Path.Combine(source, part);
                    Run.RequireRegular(source);
                }
                entries.Add(new Entry { Role = role, Relative = name, Source = source, Sha = column[2] });
            }
            return entries;
        }
    }
}
