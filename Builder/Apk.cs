using System;
using System.Collections.Generic;
using System.IO;

using System.Linq;
using System.Text.RegularExpressions;

namespace NitroBuilder
{
    internal static class Apk
    {
        private sealed class Input
        {
            internal string Relative, Full, Sha;
            internal long Length;
        }

        internal static string Build(string folder, string destination, string key, Run run, bool useParentStage = false)
        {
            if (string.IsNullOrWhiteSpace(folder)) throw new InvalidDataException("Select the Android input folder.");
            folder = Path.GetFullPath(folder);
            var inputs = ReadInputs(folder, run);
            if (!inputs.Any(x => x.Relative == "AndroidManifest.xml"))
                throw new InvalidDataException("AndroidManifest.xml is required.");
            if (!inputs.Any(x => x.Relative == "classes.dex" || x.Relative.StartsWith("lib/arm64-v8a/")))
                throw new InvalidDataException("Provide classes.dex or a library for a native Android entry point.");
            string aapt = PipelineTools.ToolIn("NITRO_BUILDER_BUILD_TOOLS", "aapt2.exe");
            string zipalign = PipelineTools.ToolIn("NITRO_BUILDER_BUILD_TOOLS", "zipalign.exe");
            string signer = PipelineTools.ToolIn("NITRO_BUILDER_BUILD_TOOLS", "lib/apksigner.jar");
            string jar = PipelineTools.RequiredFile(PipelineTools.Configured("NITRO_BUILDER_ANDROID_JAR"), "NITRO_BUILDER_ANDROID_JAR");
            string java = PipelineTools.Java();
            string jarTool = PipelineTools.RequiredFile(Path.Combine(Path.GetDirectoryName(java), "jar.exe"), "JDK jar.exe");
            key = PipelineTools.RequiredFile(key ?? PipelineTools.Configured("NITRO_BUILDER_KEYSTORE"), "local signing keystore");
            string alias = PipelineTools.Configured("NITRO_BUILDER_KEY_ALIAS");
            if (!Regex.IsMatch(alias ?? "", @"\A[A-Za-z0-9][A-Za-z0-9._-]{0,63}\z")
                || string.IsNullOrEmpty(PipelineTools.Configured(PipelineTools.StorePassword)))
                throw new LocalError("Configurez NITRO_BUILDER_KEY_ALIAS et NITRO_BUILDER_STORE_PASSWORD.",
                    "Configure NITRO_BUILDER_KEY_ALIAS and NITRO_BUILDER_STORE_PASSWORD.");
            var identity = inputs.Select(x => x.Relative + ":" + x.Sha).Concat(
                new[] { aapt, zipalign, signer, jar, java, jarTool }.Select(run.HashFile)).ToList();
            using (var keystore = Run.Open(key))
            {
                identity.Add(run.Hash(keystore));
                identity.Add(alias);
                Action<string> produce = stage =>
                {
                    string work = Path.Combine(stage, "apk-work");
                    Directory.CreateDirectory(work);
                    try
                    {
                        run.Step(0, 5, "Validation des fichiers Android", "Checking Android inputs");
                        foreach (Input input in inputs)
                        {
                            string snapshot = Path.Combine(work, input.Relative.Replace('/', Path.DirectorySeparatorChar));
                            Directory.CreateDirectory(Path.GetDirectoryName(snapshot));
                            using (var source = Run.Open(input.Full))
                            using (var output = new FileStream(snapshot, FileMode.CreateNew))
                                run.Copy(source, output, input.Length);
                            if (run.HashFile(snapshot) != input.Sha)
                                throw new InvalidDataException("Android input changed: " + input.Relative);
                            if (input.Relative.StartsWith("lib/")) CheckLibrary(snapshot);
                            if (input.Relative.IndexOf('/') < 0 && input.Relative.EndsWith(".dex")) CheckDex(snapshot);
                        }
                        run.Step(1, 5, "Compilation des ressources et liaison du manifeste", "Compiling resources and linking the manifest");
                        var link = new List<string> { "link", "-I", jar, "--manifest", "AndroidManifest.xml", "-o", "unsigned.apk" };
                        if (inputs.Any(x => x.Relative.StartsWith("res/")))
                        {
                            PipelineTools.Execute(aapt, work, run, "compile", "--dir", "res", "-o", "resources.zip");
                            link.Add("resources.zip");
                        }
                        PipelineTools.Execute(aapt, work, run, link.ToArray());
                        var add = new List<string> { "--update", "--file", "unsigned.apk", "--no-compress", "--no-manifest" };
                        foreach (string top in new[] { "assets", "lib" })
                            if (inputs.Any(x => x.Relative.StartsWith(top + "/"))) add.AddRange(new[] { "-C", ".", top });
                        var dex = inputs.Where(x => x.Relative.IndexOf('/') < 0 && x.Relative.EndsWith(".dex")).ToArray();
                        if (dex.Length > 64) throw new InvalidDataException("At most 64 DEX files are supported.");
                        foreach (var file in dex) add.AddRange(new[] { "-C", ".", file.Relative });
                        if (add.Count > 5) PipelineTools.Execute(jarTool, work, run, add.ToArray());
                        run.Step(2, 5, "Alignement Android 16 Kio", "Aligning Android contents to 16 KiB");
                        PipelineTools.Execute(zipalign, work, run, "-P", "16", "-f", "4", "unsigned.apk", "aligned.apk");
                        run.Step(3, 5, "Signature avec la clé locale", "Signing with the local key");
                        string apk = Path.Combine(stage, "NitroBuilder-Android.apk");
                        var sign = new List<string> { "-jar", signer, "sign", "--ks", key, "--ks-key-alias", alias,
                            "--ks-pass", "env:" + PipelineTools.StorePassword,
                            "--v4-signing-enabled", "false", "--out", apk };
                        if (!string.IsNullOrEmpty(PipelineTools.Configured(PipelineTools.KeyPassword)))
                            sign.AddRange(new[] { "--key-pass", "env:" + PipelineTools.KeyPassword });
                        sign.Add("aligned.apk");
                        PipelineTools.Execute(java, work, run, true, sign.ToArray());
                        run.Step(4, 5, "Vérification du certificat et de l’alignement", "Verifying signature and alignment");
                        PipelineTools.Execute(java, work, run, "-jar", signer, "verify", "--verbose", "--print-certs", apk);
                        PipelineTools.Execute(zipalign, work, run, "-c", "-P", "16", "4", apk);
                        CheckNativeZip(apk, inputs.Where(x => x.Relative.StartsWith("lib/")).Select(x => x.Relative), run);
                        PipelineTools.Execute(aapt, work, run, "dump", "badging", apk);
                        File.WriteAllText(Path.Combine(stage, "android-inputs.tsv"), string.Join("\n",
                            inputs.Select(x => x.Sha + "\t" + x.Relative)) + "\n", Run.Utf8);
                        run.Step(5, 5, "APK signé vérifié", "Signed APK verified");
                    }
                    finally { if (Directory.Exists(work)) Directory.Delete(work, true); }
                };
                if (useParentStage)
                {
                    produce(destination);
                    return destination;
                }
                return run.Publish(destination, "android-apk", PipelineTools.Key(identity.ToArray()), produce);
            }
        }

        private static List<Input> ReadInputs(string folder, Run run)
        {
            var results = new List<Input>();
            var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            long total = 0;
            foreach (string file in Enumerate(folder, 0))
            {
                run.Token.ThrowIfCancellationRequested();
                string path = file.Substring(folder.TrimEnd('\\', '/').Length + 1).Replace('\\', '/');
                if (!Regex.IsMatch(path, @"\A[A-Za-z0-9_.-]+(?:/[A-Za-z0-9_.-]+)*\z"))
                    throw new InvalidDataException("Invalid APK input path: " + path);
                bool valid = path == "AndroidManifest.xml" || Regex.IsMatch(path, @"\Aclasses(?:[2-9]|[1-9][0-9]+)?\.dex\z")
                    || Regex.IsMatch(path, @"\Alib/arm64-v8a/lib[A-Za-z0-9_.+-]+\.so\z")
                    || path.StartsWith("assets/", StringComparison.Ordinal) || path.StartsWith("res/", StringComparison.Ordinal);
                if (!valid || !seen.Add(path) || results.Count >= 4096)
                    throw new InvalidDataException("Unexpected or duplicate APK input: " + path);
                long length = new FileInfo(file).Length;
                total += length;
                if (length > (128L << 20) || total > (512L << 20)) throw new InvalidDataException("APK input budget exceeded.");
                results.Add(new Input { Relative = path, Full = file, Sha = run.HashFile(file), Length = length });
            }
            return results.OrderBy(x => x.Relative, StringComparer.Ordinal).ToList();
        }

        private static IEnumerable<string> Enumerate(string directory, int depth)
        {
            if (depth > 16) throw new InvalidDataException("APK directory nesting exceeds the limit.");
            Run.RequireRegular(directory);
            foreach (var file in Directory.EnumerateFiles(directory))
            {
                Run.RequireRegular(file);
                yield return file;
            }
            foreach (var child in Directory.EnumerateDirectories(directory))
                foreach (var file in Enumerate(child, depth + 1)) yield return file;
        }

        private static void CheckNativeZip(string path, IEnumerable<string> libraries, Run run)
        {
            var expected = new HashSet<string>(libraries, StringComparer.Ordinal);
            using (var stream = Run.Open(path))
            using (var reader = new BinaryReader(stream))
            {
                ZipDirectory.ReadCrcs(stream, 8192, (name, method, offset) =>
                {
                    run.Token.ThrowIfCancellationRequested();
                    if (!expected.Remove(name)) return;
                    long position = stream.Position;
                    stream.Position = offset;
                    byte[] header = reader.ReadBytes(30);
                    if (header.Length != 30 || BitConverter.ToUInt32(header, 0) != 0x04034b50 ||
                        method != 0 || BitConverter.ToUInt16(header, 8) != 0 ||
                        ((offset + 30 + BitConverter.ToUInt16(header, 26) + BitConverter.ToUInt16(header, 28)) & 16383) != 0)
                        throw new InvalidDataException("Native APK library is compressed or unaligned: " + name);
                    run.Log("APK native library stored and 16 KiB aligned: " + name);
                    stream.Position = position;
                });
            }
            if (expected.Count != 0) throw new InvalidDataException("An APK library is missing from the final ZIP.");
        }

        private static void CheckLibrary(string path)
        {
            using (var input = Run.Open(path))
            using (var reader = new BinaryReader(input))
            {
                byte[] bytes = reader.ReadBytes(64);
                if (bytes.Length != 64 || BitConverter.ToUInt32(bytes, 0) != 0x464c457f || bytes[4] != 2 || bytes[5] != 1
                    || BitConverter.ToUInt16(bytes, 16) != 3 || BitConverter.ToUInt16(bytes, 18) != 183)
                    throw new InvalidDataException("APK library must be an ELF AArch64 shared object.");
                ulong offset = BitConverter.ToUInt64(bytes, 32);
                int size = BitConverter.ToUInt16(bytes, 54), count = BitConverter.ToUInt16(bytes, 56);
                if (size != 56 || count == 0 || count > 1024 || offset > (ulong)input.Length
                    || (ulong)(size * count) > (ulong)input.Length - offset)
                    throw new InvalidDataException("Invalid ELF program-header table.");
                input.Position = (long)offset;
                int load = 0;
                for (int i = 0; i < count; i++)
                {
                    byte[] segment = reader.ReadBytes(size);
                    if (BitConverter.ToUInt32(segment, 0) != 1) continue;
                    ulong alignment = BitConverter.ToUInt64(segment, 48);
                    ulong start = BitConverter.ToUInt64(segment, 8), address = BitConverter.ToUInt64(segment, 16);
                    ulong fileSize = BitConverter.ToUInt64(segment, 32);
                    if (alignment < 16384 || (alignment & (alignment - 1)) != 0
                        || (start & (alignment - 1)) != (address & (alignment - 1))
                        || start > (ulong)input.Length || fileSize > (ulong)input.Length - start)
                        throw new InvalidDataException("Invalid or misaligned ELF load segment; use 16 KiB page alignment.");
                    load++;
                }
                if (load == 0) throw new InvalidDataException("The ELF has no loadable segments.");
            }
        }

        private static void CheckDex(string path)
        {
            using (var input = Run.Open(path))
            using (var reader = new BinaryReader(input))
            {
                byte[] bytes = reader.ReadBytes(112);
                if (bytes.Length != 112 || BitConverter.ToUInt32(bytes, 0) != 0x0a786564 ||
                    bytes[7] != 0 || BitConverter.ToUInt32(bytes, 32) != input.Length)
                    throw new InvalidDataException("Invalid DEX header or length.");
            }
        }
    }
}
