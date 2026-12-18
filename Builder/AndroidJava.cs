using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;

namespace NitroBuilder
{
    internal sealed class AndroidJava
    {
        private readonly string java, javac, d8, androidJar;

        internal AndroidJava()
        {
            java = PipelineTools.Java();
            javac = PipelineTools.RequiredFile(Path.Combine(Path.GetDirectoryName(java), "javac.exe"), "JDK javac.exe");
            d8 = PipelineTools.ToolIn("NITRO_BUILDER_BUILD_TOOLS", "lib/d8.jar");
            androidJar = PipelineTools.RequiredFile(PipelineTools.Configured("NITRO_BUILDER_ANDROID_JAR"), "NITRO_BUILDER_ANDROID_JAR");
        }

        internal IEnumerable<string> Fingerprints(Run run)
        {
            return new[] { java, javac, d8, androidJar }.Select(run.HashFile);
        }

        internal static string ExpectedDex(string line)
        {
            const string prefix = "dex-sha256\t";
            if (!line.StartsWith(prefix, StringComparison.Ordinal) ||
                !Regex.IsMatch(line.Substring(prefix.Length), @"\A[0-9a-f]{64}\z"))
                throw new InvalidDataException("The source plan requires a lowercase SHA-256 for classes.dex.");
            return line.Substring(prefix.Length);
        }

        internal void Compile(string work, IEnumerable<string> sources, string expected, Run run)
        {
            Directory.CreateDirectory(Path.Combine(work, "jc"));
            Directory.CreateDirectory(Path.Combine(work, "jd"));
            var options = new[] { "--release", "8", "-encoding", "UTF-8", "-proc:none", "-classpath", androidJar, "-d", "jc" };
            PipelineTools.Execute(javac, work, run, options.Concat(sources).ToArray());
            var classes = Directory.GetFiles(Path.Combine(work, "jc"), "*.class", SearchOption.AllDirectories)
                .Select(file => file.Substring(work.Length + 1)).OrderBy(file => file, StringComparer.Ordinal).ToArray();
            if (classes.Length == 0 || classes.Length > 4096)
                throw new InvalidDataException("Expected 1 to 4096 Java class files.");
            var dexArgs = new[] { "-Xmx192m", "-cp", d8, "com.android.tools.r8.D8", "--min-api", "28",
                "--lib", androidJar, "--output", "jd" };
            PipelineTools.Execute(java, work, run, dexArgs.Concat(classes).ToArray());
            string dex = Path.Combine(work, "jd", "classes.dex");
            if (Directory.GetFiles(Path.Combine(work, "jd")).Length != 1 || !File.Exists(dex))
                throw new InvalidDataException("Expected one generated classes.dex.");
            string actual = run.HashFile(dex);
            run.Log("LAUNCHER DEX SHA-256 " + actual);
            if (expected != null && expected != actual) throw new InvalidDataException("Launcher DEX SHA-256 differs from the source plan.");
            File.Move(dex, Path.Combine(work, "android", "classes.dex"));
        }

        internal static string PackageLauncher(string plan, string destination, string key, Run run, string runtime = null)
        {
            string[] lines = HistoricalAndroid.ReadPlan(plan);
            if (lines.Length < 4 || (lines[0] != "nitro-launcher\t1" && lines[0] != "nitro-launcher\t2"))
                throw new InvalidDataException("Expected a nitro-launcher source plan.");
            string expected = lines[0] == "nitro-launcher\t2" && lines[1] == "dex-sha256\tauto" ? null : ExpectedDex(lines[1]);
            var rows = HistoricalAndroid.Parse(Path.GetDirectoryName(Path.GetFullPath(plan)), lines.Skip(2));
            HistoricalAndroid.CheckLauncher(rows);
            if (rows.Any(row => row.Role != "java" && row.Role != "android"))
                throw new InvalidDataException("A launcher plan accepts Java sources and Android manifest, resources and assets.");
            HistoricalAndroid.VerifyInputs(rows, run);
            var compiler = new AndroidJava();
            key = PipelineTools.RequiredFile(key ?? PipelineTools.Configured("NITRO_BUILDER_KEYSTORE"), "local signing keystore");
            var identity = lines.Concat(compiler.Fingerprints(run)).Concat(new[] {
                run.HashFile(key), PipelineTools.Configured("NITRO_BUILDER_KEY_ALIAS"),
                run.HashFile(PipelineTools.ToolIn("NITRO_BUILDER_BUILD_TOOLS", "aapt2.exe")),
                run.HashFile(PipelineTools.ToolIn("NITRO_BUILDER_BUILD_TOOLS", "zipalign.exe")),
                run.HashFile(PipelineTools.ToolIn("NITRO_BUILDER_BUILD_TOOLS", "lib/apksigner.jar")),
                run.HashFile(PipelineTools.RequiredFile(Path.Combine(Path.GetDirectoryName(compiler.java), "jar.exe"), "JDK jar.exe"))
            });
            string libraryHash = runtime == null ? null : run.HashFile(runtime);
            if (runtime != null)
            {
                if (!Regex.IsMatch(Path.GetFileName(runtime), @"\Alib[A-Za-z0-9_+.-]+\.so\z"))
                    throw new InvalidDataException("Expected an Android libNAME.so filename.");
                identity = identity.Concat(new[] { libraryHash, Path.GetFileName(runtime) });
            }
            return run.Publish(destination, runtime == null ? "launcher-android" : "runtime-android", PipelineTools.Key(identity.ToArray()), stage =>
            {
                string work = Path.Combine(stage, "lw");
                try
                {
                    HistoricalAndroid.Snapshot(rows, work, run);
                    run.Step(0, 1, "Compilation Java et vérification du DEX", "Compiling Java and verifying DEX");
                    compiler.Compile(work, rows.Where(row => row.Role == "java").Select(row => row.Relative), expected, run);
                    if (runtime != null)
                    {
                        string lib = Path.Combine(work, "android", "lib", "arm64-v8a", Path.GetFileName(runtime));
                        Directory.CreateDirectory(Path.GetDirectoryName(lib));
                        File.Copy(runtime, lib);
                        if (run.HashFile(lib) != libraryHash) throw new InvalidDataException("Runtime changed during packaging.");
                    }
                    Apk.Build(Path.Combine(work, "android"), stage, key, run, true);
                    if (runtime == null)
                        File.Move(Path.Combine(stage, "NitroBuilder-Android.apk"), Path.Combine(stage, "NitroBuilder-Launcher.apk"));
                    File.Copy(Path.Combine(work, "android", "classes.dex"), Path.Combine(stage, "classes.dex"));
                    File.WriteAllText(Path.Combine(stage, "source-roles.tsv"), string.Join("\n", lines) + "\n", Run.Utf8);
                }
                finally { if (Directory.Exists(work)) Directory.Delete(work, true); }
            });
        }
    }
}
