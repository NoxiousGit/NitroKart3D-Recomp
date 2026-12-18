using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Security.Cryptography;
using System.Text;

namespace PortableAndroid
{
    internal sealed class AndroidBuild
    {
        private readonly ToolCache tools;
        private string work;

        internal AndroidBuild(ToolCache tools) { this.tools = tools; }

        private string Java(string name) { return Path.Combine(tools.Jdk, "bin", name + ".exe"); }
        private string Tool(string name) { return Path.Combine(tools.AndroidTools, name); }
        private string Ndk(string name) { return Path.Combine(tools.AndroidNdk, ToolCache.Llvm + "bin/" + name + ".exe"); }

        internal void Build(string source, string output)
        {
            if (!Directory.Exists(source)) throw new DirectoryNotFoundException(source);
            if (Inside(source, output) || Inside(output, source))
                throw new IOException("Use an output directory separate from the source project.");
            string[] relativeSources = SourceFiles(source).OrderBy(path => path, StringComparer.Ordinal).ToArray();
            if (!relativeSources.Contains("AndroidManifest.xml") || !relativeSources.Contains("native.c") ||
                !relativeSources.Any(name => name.StartsWith("java/", StringComparison.Ordinal)))
                throw new InvalidDataException("Expected AndroidManifest.xml, native.c and one or more java/**/*.java sources.");

            var inputHashes = relativeSources.ToDictionary(name => name, name => tools.Session.Hash(ToolSession.LocalPath(source, name)));
            var fingerprints = new[] { typeof(AndroidBuild).Assembly.Location, Java("java"), Java("javac"), Java("jar"),
                Tool("aapt2.exe"), Tool("zipalign.exe"), Tool("lib/d8.jar"), Tool("lib/apksigner.jar"), tools.AndroidJar,
                Ndk("clang"), Ndk("ld.lld"), Path.Combine(tools.Jdk, "lib/modules") };
            string inputFingerprint = string.Join("\n", relativeSources.Select(name => inputHashes[name] + "  " + name)
                .Concat(fingerprints.Select(file => tools.Session.Hash(file))));
            using (SHA256 hash = SHA256.Create()) inputFingerprint = ToolSession.Hex(hash.ComputeHash(Encoding.UTF8.GetBytes(inputFingerprint)));
            Directory.CreateDirectory(output);
            using (var outputLock = new FileStream(Path.Combine(output, ".build.lock"), FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None))
            {
                work = Directory.CreateDirectory(Path.Combine(output, ".work", inputFingerprint)).FullName;
                ToolBuild(source, output, relativeSources, inputHashes, inputFingerprint);
            }
        }

        private void ToolBuild(string source, string output, string[] names, Dictionary<string, string> inputHashes, string fingerprint)
        {
            string inputs = Directory.CreateDirectory(W("inputs")).FullName;
            foreach (string name in names)
            {
                string target = ToolSession.LocalPath(inputs, name);
                Directory.CreateDirectory(Path.GetDirectoryName(target));
                if (!File.Exists(target) || tools.Session.Hash(target) != inputHashes[name])
                    File.Copy(ToolSession.LocalPath(source, name), target, true);
                if (tools.Session.Hash(target) != inputHashes[name]) throw new IOException("Source changed while copying " + name);
            }

            string dex = Stage(1, "Java compilation and DEX", "classes.dex", () =>
            {
                string classes = NewScratch("classes"), dexOutput = NewScratch("dex");
                string[] java = names.Where(name => name.StartsWith("java/", StringComparison.Ordinal))
                    .Select(name => ToolSession.LocalPath(inputs, name)).ToArray();
                JavaWithFileList(Java("javac"), "javac-inputs", new[] { "--release", "8", "-encoding", "UTF-8", "-proc:none",
                    "-classpath", tools.AndroidJar, "-d", classes }.Concat(java));
                JavaWithFileList(Java("java"), "d8-inputs", new[] { "-Xmx256m", "-cp", Tool("lib/d8.jar"), "com.android.tools.r8.D8",
                    "--min-api", "28", "--lib", tools.AndroidJar, "--output", dexOutput }
                    .Concat(Directory.GetFiles(classes, "*.class", SearchOption.AllDirectories).OrderBy(x => x, StringComparer.Ordinal)));
                if (Directory.GetFiles(dexOutput).Length != 1) throw new InvalidDataException("Expected exactly one DEX file.");
                File.Move(Path.Combine(dexOutput, "classes.dex"), W("classes.dex"));
            });
            string nativeName = "lib/arm64-v8a/libportable.so";
            string library = Stage(2, "ARM64 compilation and native link", nativeName, () =>
            {
                Directory.CreateDirectory(Path.GetDirectoryName(W(nativeName)));
                Run(Ndk("clang"), "--target=aarch64-linux-android28", "-O2", "-fPIC", "-shared", "-Wall", "-Wextra", "-Werror",
                    "-Wl,-z,max-page-size=16384", "-Wl,--no-undefined", Path.Combine(inputs, "native.c"), "-o", W(nativeName));
                Run(Ndk("llvm-readelf"), "--file-header", "--program-headers", W(nativeName));
                VerifyArm64(W(nativeName));
            });
            string unsigned = Stage(3, "Resource compilation and APK assembly", "unsigned.apk", () =>
            {
                var link = new List<string> { "link", "-I", tools.AndroidJar, "--manifest", Path.Combine(inputs, "AndroidManifest.xml"),
                    "-o", W("unsigned.apk") };
                if (names.Any(name => name.StartsWith("res/", StringComparison.Ordinal)))
                {
                    string resources = W("resources.zip");
                    ToolSession.Quarantine(resources);
                    Run(Tool("aapt2.exe"), "compile", "--dir", Path.Combine(inputs, "res"), "-o", resources);
                    link.Add("-R"); link.Add(resources);
                }
                Run(Tool("aapt2.exe"), link.ToArray());
                Run(Java("jar"), "--update", "--file", W("unsigned.apk"), "--no-compress", "classes.dex", nativeName);
            }, dex, library);
            string aligned = Stage(4, "16 KiB APK alignment", "aligned.apk", () =>
                Run(Tool("zipalign.exe"), "-P", "16", "-f", "4", unsigned, W("aligned.apk")), unsigned);
            string key = tools.EnsureKey();
            string keyFingerprint = tools.Session.Hash(key);
            var keyEnvironment = new Dictionary<string, string>(tools.EnvironmentForTools)
            {
                { "PORTABLE_SIGN_PASSWORD", File.ReadAllText(Path.Combine(Path.GetDirectoryName(key), "password.txt")) }
            };
            string signedName = keyFingerprint + ".apk";
            string signed = Stage(5, "Local APK signing", signedName, () =>
                tools.Session.Run(Java("java"), work, keyEnvironment, "-jar", Tool("lib/apksigner.jar"), "sign", "--ks", key,
                    "--ks-key-alias", "portable", "--ks-pass", "env:PORTABLE_SIGN_PASSWORD", "--v4-signing-enabled", "false",
                    "--out", W(signedName), aligned), aligned);
            tools.Session.Progress("BUILD", "APK verification", 6, 6);
            Run(Java("java"), "-jar", Tool("lib/apksigner.jar"), "verify", "--verbose", "--print-certs", signed);
            Run(Tool("zipalign.exe"), "-c", "-P", "16", "4", signed);
            using (var archive = ZipFile.OpenRead(signed))
            {
                VerifyMember(archive, "classes.dex", dex);
                VerifyMember(archive, nativeName, library);
            }
            string apk = Path.Combine(output, "PortableAndroid.apk");
            if (!File.Exists(apk) || tools.Session.Hash(apk) != tools.Session.Hash(signed))
            {
                string pending = apk + ".pending";
                File.Copy(signed, pending, true);
                if (File.Exists(apk)) File.Replace(pending, apk, null);
                else File.Move(pending, apk);
            }
            File.WriteAllLines(Path.Combine(output, "SHA256SUMS.txt"), new[] { tools.Session.Hash(apk) + "  PortableAndroid.apk" });
            File.WriteAllLines(Path.Combine(output, "build-receipt.txt"), new[] { "INPUT_PROFILE_SHA256 " + fingerprint,
                "DEX_SHA256 " + tools.Session.Hash(dex), "ARM64_ELF_SHA256 " + tools.Session.Hash(library),
                "APK_SHA256 " + tools.Session.Hash(apk), "BUILD_OUTPUT_BYTES " + ToolSession.Number(ToolSession.Size(output)) }
                .Concat(names.Select(name => inputHashes[name] + "  " + name)));
            tools.Session.Log("APK " + apk + " SHA-256 " + tools.Session.Hash(apk));
            tools.Session.Log("BUILD_OUTPUT_BYTES " + ToolSession.Number(ToolSession.Size(output)));
        }

        private string W(string name) { return ToolSession.LocalPath(work, name); }

        private string NewScratch(string name)
        {
            string path = W(name);
            ToolSession.Quarantine(path);
            return Directory.CreateDirectory(path).FullName;
        }

        private void Run(string exe, params string[] args) { tools.Session.Run(exe, work, tools.EnvironmentForTools, args); }

        private void JavaWithFileList(string exe, string name, IEnumerable<string> args)
        {
            string path = W(name + ".args");
            File.WriteAllLines(path, args.Select(arg => ToolSession.Quote(arg.Replace('\\', '/'))), new UTF8Encoding(false));
            Run(exe, "@" + path);
        }

        private string Stage(int number, string label, string name, Action build, params string[] dependencies)
        {
            string file = W(name);
            string receipt = file + ".sha256";
            string[] prior = dependencies.Select(path => tools.Session.Hash(path)).ToArray();
            Func<string[]> checks = () => new[] { tools.Session.Hash(file) }.Concat(prior).ToArray();
            bool valid = File.Exists(receipt) && File.Exists(file) && File.ReadAllLines(receipt).SequenceEqual(checks());
            tools.Session.Progress("BUILD", label + (valid ? " (verified checkpoint)" : ""), number, 6);
            if (!valid)
            {
                ToolSession.Quarantine(receipt);
                ToolSession.Quarantine(file);
                build();
                File.WriteAllLines(receipt, checks());
            }
            return file;
        }

        private void VerifyMember(ZipArchive archive, string name, string file)
        {
            var entry = archive.GetEntry(name);
            if (entry == null || entry.Length != new FileInfo(file).Length) throw new InvalidDataException("Missing or invalid APK entry " + name);
            using (var input = entry.Open())
            using (var hash = SHA256.Create())
                if (ToolSession.Hex(hash.ComputeHash(input)) != tools.Session.Hash(file)) throw new InvalidDataException("Unexpected APK entry " + name);
        }

        private static void VerifyArm64(string file)
        {
            using (var reader = new BinaryReader(File.OpenRead(file)))
            {
                if (reader.ReadUInt32() != 0x464C457F || reader.ReadByte() != 2 || reader.ReadByte() != 1)
                    throw new InvalidDataException("The new native library is not ELF64 little-endian.");
                reader.BaseStream.Position = 16;
                if (reader.ReadUInt16() != 3 || reader.ReadUInt16() != 183)
                    throw new InvalidDataException("The new library is not a shared AArch64 object.");
            }
        }

        private static bool Inside(string parent, string child)
        {
            return (child.TrimEnd('\\', '/') + "\\").StartsWith(parent.TrimEnd('\\', '/') + "\\", StringComparison.OrdinalIgnoreCase);
        }

        private static IEnumerable<string> SourceFiles(string root)
        {
            foreach (string name in new[] { "AndroidManifest.xml", "native.c" })
                if (File.Exists(Path.Combine(root, name))) yield return name;
            foreach (string area in new[] { "java", "res" })
            {
                string directory = Path.Combine(root, area);
                if (!Directory.Exists(directory)) continue;
                foreach (string file in Directory.EnumerateFiles(directory, area == "java" ? "*.java" : "*", SearchOption.AllDirectories))
                    yield return file.Substring(root.TrimEnd('\\', '/').Length + 1).Replace('\\', '/');
            }
        }
    }
}
