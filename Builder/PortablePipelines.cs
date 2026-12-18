using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Reflection;
using System.Web.Script.Serialization;
using System.Security.Cryptography;
using System.Text;
using PortableAndroid;

namespace NitroBuilder
{
    internal static class PortablePipelines
    {
        internal static readonly string Home = AppDomain.CurrentDomain.BaseDirectory;
        internal static readonly string LegacyCacheRoot = Path.Combine(Home, "portable-cache");
        internal static readonly string CacheRoot = SelectCacheRoot();

        private static string SelectCacheRoot()
        {
            string configured = Environment.GetEnvironmentVariable("NITRO_BUILDER_CACHE_ROOT");
            if (!string.IsNullOrWhiteSpace(configured))
            {
                string requested = Path.GetFullPath(configured);
                if (requested.Length > 75) throw new PathTooLongException("NITRO_BUILDER_CACHE_ROOT must be a short absolute path.");
                return requested;
            }
            if (LegacyCacheRoot.Length <= 55) return LegacyCacheRoot;
            string local = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
            using (var sha = SHA256.Create())
            {
                string id = BitConverter.ToString(sha.ComputeHash(Encoding.UTF8.GetBytes(Home.ToUpperInvariant()))).Replace("-", "").Substring(0, 16).ToLowerInvariant();
                string path = Path.Combine(local, "NK3", id);
                if (path.Length > 75) throw new PathTooLongException("Local application data path is too long for Android tools. Use a shorter Windows user profile or move the Builder to a short writable folder.");
                return path;
            }
        }

        private static void ImportLegacyCache(ToolCache cache)
        {
            if (string.Equals(CacheRoot, LegacyCacheRoot, StringComparison.OrdinalIgnoreCase)) return;
            cache.Session.Log("CACHE_ROOT " + CacheRoot);
            if (Path.Combine(LegacyCacheRoot, "signing", "password.txt").Length >= 248)
                throw new PathTooLongException("The previous cache path cannot be inspected safely. Move the entire Builder folder, including portable-cache, to a shorter path before continuing so that the existing signing key is preserved.");
            string oldSigning = Path.Combine(LegacyCacheRoot, "signing");
            string newSigning = Path.Combine(CacheRoot, "signing");
            if (Directory.Exists(oldSigning))
            {
                string[] names = { "android.p12", "password.txt" };
                if (!names.All(name => File.Exists(Path.Combine(oldSigning, name))))
                    throw new IOException("The existing signing directory is incomplete; restore its private backup before continuing.");
                if (Directory.Exists(newSigning))
                {
                    foreach (string name in names)
                        if (!File.Exists(Path.Combine(newSigning, name)) || cache.Session.Hash(Path.Combine(oldSigning, name)) != cache.Session.Hash(Path.Combine(newSigning, name)))
                            throw new IOException("Signing keys differ between old and short caches; preserve both and resolve the conflict before continuing.");
                }
                else
                {
                    string stage = newSigning + ".import-" + Guid.NewGuid().ToString("N").Substring(0, 8);
                    Directory.CreateDirectory(stage);
                    foreach (string name in names)
                    {
                        string from = Path.Combine(oldSigning, name), to = Path.Combine(stage, name);
                        File.Copy(from, to, false);
                        if (cache.Session.Hash(from) != cache.Session.Hash(to)) throw new IOException("Signing key copy verification failed.");
                    }
                    Directory.Move(stage, newSigning);
                    cache.Session.Log("SIGNING copied and verified from previous cache; original retained");
                }
            }
            string oldDownloads = Path.Combine(LegacyCacheRoot, "downloads"), newDownloads = Path.Combine(CacheRoot, "downloads");
            if (!Directory.Exists(oldDownloads)) return;
            Directory.CreateDirectory(newDownloads);
            foreach (string old in Directory.EnumerateFiles(oldDownloads))
            {
                string name = Path.GetFileName(old);
                if (!(name.EndsWith(".zip", StringComparison.OrdinalIgnoreCase) || name.EndsWith(".zip.part", StringComparison.OrdinalIgnoreCase))) continue;
                string dest = Path.Combine(newDownloads, name);
                if (File.Exists(dest)) continue;
                string stage = dest + ".import";
                if (File.Exists(stage)) File.Delete(stage);
                File.Copy(old, stage, false);
                if (cache.Session.Hash(old) != cache.Session.Hash(stage)) throw new IOException("Download copy verification failed: " + name);
                File.Move(stage, dest);
                cache.Session.Log("ARCHIVE imported from previous cache: " + name);
            }
        }

        private static ToolCache Cache(Run run, bool isolated)
        {
            return new ToolCache(CacheRoot, isolated, new ToolSession(run.Token, run.Log, (phase, name, done, total) =>
            {
                switch (phase)
                {
                    case "CHECK": run.Step(done, total, "Vérification · " + name, "Checking · " + name); break;
                    case "DOWNLOAD": run.Step(done, total, "Téléchargement · " + name, "Downloading · " + name, true); break;
                    case "EXTRACT": run.Step(done, total, "Extraction · " + name, "Extracting · " + name, true); break;
                    case "BUILD": run.Step(done, total, "Compilation Android · " + done + "/" + total, name); break;
                }
            }));
        }

        private static IDictionary<string, string> AndroidEnvironment(ToolCache cache)
        {
            string key = cache.EnsureKey();
            string password = File.ReadAllText(Path.Combine(Path.GetDirectoryName(key), "password.txt"));
            var env = new Dictionary<string, string>(cache.EnvironmentForTools)
            {
                { "NITRO_BUILDER_JAVA", Path.Combine(cache.Jdk, "bin", "java.exe") },
                { "NITRO_BUILDER_BUILD_TOOLS", cache.AndroidTools },
                { "NITRO_BUILDER_ANDROID_JAR", cache.AndroidJar },
                { "NITRO_BUILDER_NDK", cache.AndroidNdk },
                { "NITRO_BUILDER_KEYSTORE", key },
                { "NITRO_BUILDER_KEY_ALIAS", "portable" },
                { PipelineTools.StorePassword, password },
                { PipelineTools.KeyPassword, password }
            };
            foreach (string name in new[] { "NITRO_BUILDER_PYTHON", "NITRO_BUILDER_GHIDRA", "NITRO_BUILDER_CMAKE_BIN",
                "NITRO_BUILDER_NDK", "NITRO_BUILDER_JAVA", "NITRO_BUILDER_BUILD_TOOLS", "NITRO_BUILDER_ANDROID_JAR",
                "NITRO_BUILDER_TOUCHHLE_ZIP", "NITRO_BUILDER_REALESRGAN", "NITRO_BUILDER_PILLOW" })
                if (env.ContainsKey(name)) cache.Session.Log("TOOL_PATH " + name + " " + env[name]);
            return env;
        }

        internal static string Prepare(Run run, bool game, bool isolated)
        {
            var cache = Cache(run, isolated);
            using (cache.Lock())
            {
                ImportLegacyCache(cache);
                cache.Prepare(false);
                if (game) cache.PrepareGame(true);
                AndroidEnvironment(cache);
                cache.Measure();
            }
            return cache.Root;
        }

        internal static IDisposable PrepareGame(Run run, bool isolated, out IDictionary<string, string> environment)
        {
            var cache = Cache(run, isolated);
            var guard = cache.Lock();
            try
            {
                ImportLegacyCache(cache);
                cache.Prepare(false);
                cache.PrepareGame(string.IsNullOrWhiteSpace(PipelineTools.Configured("NITRO_BUILDER_LAUNCHER_PLAN")));
                environment = AndroidEnvironment(cache);
                cache.Measure();
                return guard;
            }
            catch { guard.Dispose(); throw; }
        }

        internal static string BuildProject(string project, string destination, Run run, bool isolated)
        {
            string source = Path.GetFullPath(project), output = Path.GetFullPath(destination);
            if (!Directory.Exists(source)) throw new DirectoryNotFoundException(source);
            if (!File.Exists(Path.Combine(source, "AndroidManifest.xml")) || !File.Exists(Path.Combine(source, "native.c")))
                throw new InvalidDataException("Expected AndroidManifest.xml and native.c in the Android source folder.");
            var cache = Cache(run, isolated);
            using (cache.Lock())
            {
                ImportLegacyCache(cache);
                cache.Prepare(false);
                new AndroidBuild(cache).Build(source, output);
                cache.Measure();
            }
            return Path.Combine(output, "PortableAndroid.apk");
        }

        internal static string BuildCMake(string plan, string destination, Run run, bool isolated)
        {
            plan = Path.GetFullPath(plan);
            var serializer = new JavaScriptSerializer();
            if (new FileInfo(plan).Length > serializer.MaxJsonLength) throw new InvalidDataException("CMake plan is too large.");
            var document = serializer.Deserialize<Dictionary<string, object>>(File.ReadAllText(plan));
            if (document == null || !document.ContainsKey("target")) throw new InvalidDataException("Expected a CMake project plan.");
            string output = Path.GetFullPath(destination);
            if (Directory.Exists(output) || File.Exists(output)) throw new IOException("Choose a new CMake output path.");
            string work = Directory.CreateDirectory(Path.GetDirectoryName(output)).FullName;
            var cache = Cache(run, isolated);
            using (cache.Lock())
            {
                ImportLegacyCache(cache);
                cache.Prepare(false);
                cache.PrepareCMake(document.ContainsKey("guest"));
                var env = AndroidEnvironment(cache);
                cache.Measure();
                PipelineTools.ExecuteWorker(env["NITRO_BUILDER_PYTHON"], work, run, null, env, "-I", "-B",
                    Path.Combine(Home, "AndroidProject.py"), plan, output, "--builder", Assembly.GetExecutingAssembly().Location);
            }
            return Path.Combine(output, "NitroBuilder-Android.apk");
        }

        internal static string RestoreIcon(string ipa, string destination, Run run, bool isolated)
        {
            ipa = Path.GetFullPath(ipa);
            if (run.HashFile(ipa) != Run.IpaSha) throw new InvalidDataException("Expected the supported 1.7.7 IPA.");
            string output = Path.GetFullPath(destination);
            if (Directory.Exists(output) || File.Exists(output)) throw new IOException("Choose a new icon output path.");
            var cache = Cache(run, isolated);
            using (cache.Lock())
            {
                cache.PrepareArtwork();
                cache.Measure();
                var env = cache.EnvironmentForTools;
                string work = Directory.CreateDirectory(Path.GetDirectoryName(output)).FullName;
                PipelineTools.ExecuteLocal(env["NITRO_BUILDER_PYTHON"], work, run, env, "-I", "-B",
                    Path.Combine(Home, "restore_ipa_icon.py"), ipa, env["NITRO_BUILDER_REALESRGAN"], output, "--resources-only");
            }
            return output;
        }
    }
}
