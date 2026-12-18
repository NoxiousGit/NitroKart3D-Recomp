using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Net;
using System.Net.Http;
using System.Net.Http.Headers;
using System.Security.Cryptography;

namespace PortableAndroid
{
    internal sealed partial class ToolCache
    {
        private const string Google = "https://dl.google.com/android/repository/";
        internal const string Llvm = "toolchains/llvm/prebuilt/windows-x86_64/";
        private static readonly Package Java = new Package("jdk25",
            "https://github.com/adoptium/temurin25-binaries/releases/download/jdk-25.0.5.1%2B2/OpenJDK25U-jdk_x64_windows_hotspot_25.0.5.1_2.zip",
            141295462, "849d380ab0a64d9098e7d3a2de28beb73841c3b255c8284f019ccd8748c5eb5b",
            new[] { "bin/java.exe", "bin/javac.exe", "bin/jar.exe", "bin/keytool.exe", "lib/modules" },
            path => !path.StartsWith("jmods/", StringComparison.Ordinal) && path != "lib/src.zip");
        private static readonly Package BuildTools = new Package("build-tools-36.0.0", Google + "build-tools_r36_windows.zip",
            58699878, "f16ccffd34de8790dede813a6c7d8e2c11a27b50",
            new[] { "aapt2.exe", "zipalign.exe", "lib/d8.jar", "lib/apksigner.jar" },
            path => path.EndsWith(".dll", StringComparison.OrdinalIgnoreCase) && path.IndexOf('/') < 0);
        private static readonly Package Platform = new Package("platform-36.1", Google + "platform-36.1_r01.zip",
            66270841, "f87dc23b7ddba6934908da6cfb58fd5b258077ce", new[] { "android.jar" }, path => false);
        private static readonly Package Ndk = new Package("ndk-r29-arm64", Google + "android-ndk-r29-windows.zip",
            833850862, "ab3bb30fbb9e6903666d60c55d11e78b04e07472",
            new[] { Llvm + "bin/clang.exe", Llvm + "bin/ld.lld.exe", Llvm + "bin/llvm-readelf.exe",
                Llvm + "sysroot/usr/include/jni.h", Llvm + "sysroot/usr/lib/aarch64-linux-android/28/libc.so",
                Llvm + "bin/libwinpthread-1.dll", Llvm + "bin/libxml2.dll", Llvm + "bin/clang++.exe",
                "source.properties", "build/cmake/android.toolchain.cmake", Llvm + "bin/llvm-ar.exe", Llvm + "bin/llvm-ranlib.exe" },
            KeepNdk);
        private static readonly Package Ghidra = new Package("ghidra-12.2",
            "https://github.com/NationalSecurityAgency/ghidra/releases/download/Ghidra_12.2_build/ghidra_12.2_PUBLIC_20261016.zip",
            569712708, "2c2cd776db3c1f6a097ba418922378ac3649cadd5e844a6f5f088ae628a7be67",
            new[] { "support/analyzeHeadless.bat", "Ghidra/application.properties" }, path => true);
        private static readonly Dictionary<Package, string[]> LocalHashes = new Dictionary<Package, string[]> {
            { BuildTools, new[] { "babf3122e515ddb954c5ac4669e085ce990536c035e3072de30127bddd6e3608",
                "c503c7da88bd4f6cddbcc8d3febd41e1e5022a525147f05f8caf4602353409c0",
                "4097ff9c46c185c6e7214da7fe9b1befb5adeea5cc9ca349270e0249904f9240",
                "3716d9311e55d2b0918a2fd9d54ba9e406c5f6abeea700b287f11259bc163dec" } },
            { Platform, new[] { "2981111371989ae7141868d6162070c89f0f1d505f66ac9dc7fdfd4d8c744264" } },
            { Ndk, new[] { "f2e1b93d9dd27b847773e7de61b00f1b49ae27eb20ba434297cc020f768a1dfb",
                "1260f9d6e0522bd476d040203998fa03406607971c13a9aa74f3f66f1e6d1c5d", null, null, null, null, null,
                "3da8eb6f49b741ab885854665f10d3793822232f133f8c0233a8a4cb32c97dc0" } }
        };
        private static readonly Dictionary<Package, string> GoogleArchiveSha256 = new Dictionary<Package, string> {
            { BuildTools, "aa1095cb14d83e483818a748a2c06faaeb8e601561b06a356a119a1b2ca280d3" },
            { Platform, "265e9aa7d8db6abe7ad1696085d5d62784b341084c625de46db530970b1e806d" },
            { Ndk, "4f83a1a87ea0d33ae2b43812ce27b768be949bc78acf90b955134d19e3068f1c" }
        };

        internal readonly string Root;
        internal readonly ToolSession Session;
        private readonly bool isolated;
        private long transferred;
        internal string Jdk, AndroidJar, AndroidTools, AndroidNdk, GhidraHome;
        internal readonly Dictionary<string, string> EnvironmentForTools = new Dictionary<string, string>();

        private sealed class Package
        {
            internal readonly string Name, Digest;
            internal readonly Uri Url;
            internal readonly long Bytes;
            internal readonly string[] Required;
            internal readonly Func<string, bool> Keep;
            internal readonly bool Flat;
            internal readonly Func<string, bool> IsCompatible;

            internal Package(string name, string url, long bytes, string digest, string[] required, Func<string, bool> keep,
                bool flat = false, Func<string, bool> isCompatible = null)
            {
                Name = name; Url = new Uri(url); Bytes = bytes; Digest = digest; Required = required; Keep = keep; Flat = flat; IsCompatible = isCompatible;
            }
        }

        internal ToolCache(string root, bool isolated, ToolSession session)
        { Root = Path.GetFullPath(root); this.isolated = isolated; Session = session; }

        internal IDisposable Lock()
        {
            Directory.CreateDirectory(Root);
            return new FileStream(Path.Combine(Root, "cache.lock"), FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None);
        }

        internal void Prepare(bool ghidraOnly)
        {
            string sdk = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Android", "Sdk");
            string userSdk = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), "AppData/Local/Android/Sdk");
            string[] sdks = { Environment.GetEnvironmentVariable("ANDROID_SDK_ROOT"), Environment.GetEnvironmentVariable("ANDROID_HOME"), sdk, userSdk };
            Jdk = Resolve(Java, JavaCandidates());
            EnvironmentForTools["JAVA_HOME"] = Jdk;
            EnvironmentForTools["PATH"] = Path.Combine(Jdk, "bin") + ";" + Environment.SystemDirectory + ";"
                + Environment.GetFolderPath(Environment.SpecialFolder.Windows);
            EnvironmentForTools["TEMP"] = EnvironmentForTools["TMP"] = Directory.CreateDirectory(Path.Combine(Root, "tmp")).FullName;
            if (ghidraOnly)
            {
                GhidraHome = ResolveGhidra();
                Session.Log("GHIDRA_HOME " + GhidraHome);
                Session.Log("JAVA_HOME " + Jdk);
                return;
            }
            AndroidTools = Resolve(BuildTools, new[] { Environment.GetEnvironmentVariable("NITRO_BUILDER_BUILD_TOOLS") }
                .Concat(SdkCandidates(sdks, "build-tools/36.0.0")));
            AndroidJar = Path.Combine(Resolve(Platform, new[] { JarDirectory() }.Concat(SdkCandidates(sdks, "platforms/android-36.1"))), "android.jar");
            AndroidNdk = Resolve(Ndk, new[] { Environment.GetEnvironmentVariable("NITRO_BUILDER_NDK"),
                Environment.GetEnvironmentVariable("ANDROID_NDK_HOME") }.Concat(SdkCandidates(sdks, "ndk/29.0.14206865")));
            EnvironmentForTools["ANDROID_NDK_HOME"] = AndroidNdk;
        }

        private static string JarDirectory()
        {
            string file = Environment.GetEnvironmentVariable("NITRO_BUILDER_ANDROID_JAR");
            return Path.IsPathRooted(file) && Path.GetFileName(file) == "android.jar" ? Path.GetDirectoryName(file) : null;
        }

        private string ResolveGhidra()
        {
            string programFiles = Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles);
            return Resolve(Ghidra, new[] { Environment.GetEnvironmentVariable("NITRO_BUILDER_GHIDRA"),
                Environment.GetEnvironmentVariable("GHIDRA_INSTALL_DIR"), Environment.GetEnvironmentVariable("GHIDRA_HOME"),
                Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "ghidra_12.2_PUBLIC"),
                Path.Combine(programFiles, "Ghidra", "ghidra_12.2_PUBLIC") });
        }

        private static IEnumerable<string> SdkCandidates(IEnumerable<string> sdks, string relative)
        {
            return sdks.Where(root => !string.IsNullOrWhiteSpace(root)).Select(root => Path.Combine(root, relative));
        }

        private static IEnumerable<string> JavaCandidates()
        {
            yield return Environment.GetEnvironmentVariable("JAVA_HOME");
            string bundled = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), "Android/Android Studio/jbr");
            yield return bundled;
            foreach (string bin in (Environment.GetEnvironmentVariable("PATH") ?? "").Split(';'))
                if (!string.IsNullOrWhiteSpace(bin) && File.Exists(Path.Combine(bin.Trim('"'), "javac.exe")))
                    yield return Path.Combine(bin.Trim('"'), "..");
        }

        private string Resolve(Package package, IEnumerable<string> candidates, Func<string, bool> verifyLocal = null)
        {
            string directory = Path.Combine(Root, "tools", package.Name);
            Session.Progress("CHECK", package.Name, 0, 1);
            if (Directory.Exists(directory))
            {
                if (VerifyInstalled(package, directory))
                {
                    Session.Log("CACHE " + package.Name + " verified " + ToolSession.Number(ToolSession.Size(directory)) + " bytes");
                    Session.Progress("CHECK", package.Name, 1, 1);
                    return directory;
                }
                ToolSession.Quarantine(directory);
                Session.Log("CACHE " + package.Name + " failed integrity check; restoring");
            }
            if (!isolated)
            {
                foreach (string candidate in candidates.Where(path => !string.IsNullOrWhiteSpace(path) && Path.IsPathRooted(path))
                    .Distinct(StringComparer.OrdinalIgnoreCase))
                {
                    string full = Path.GetFullPath(candidate);
                    if (!Compatible(package, full) || (verifyLocal != null && !verifyLocal(full))) continue;
                    Session.Log("LOCAL " + package.Name + " " + full);
                    Session.Progress("CHECK", package.Name, 1, 1);
                    return full;
                }
            }
            string zip = Acquire(package);
            Extract(package, zip, directory);
            return directory;
        }

        private bool Compatible(Package package, string root)
        {
            if (!package.Required.All(name => File.Exists(ToolSession.LocalPath(root, name)))) return false;
            if (package.IsCompatible != null) return package.IsCompatible(root);
            string[] expected;
            if (LocalHashes.TryGetValue(package, out expected))
                return expected.Select((hash, i) => hash == null || Session.Hash(ToolSession.LocalPath(root, package.Required[i])) == hash).All(x => x);
            if (package == Java)
            {
                string release = Path.Combine(root, "release");
                if (!File.Exists(release)) return false;
                string[] lines = File.ReadAllLines(release);
                return lines.Any(line => line.StartsWith("JAVA_VERSION=\"25.", StringComparison.Ordinal)) &&
                    (lines.Contains("OS_ARCH=\"amd64\"") || lines.Contains("OS_ARCH=\"x86_64\""));
            }
            return File.ReadAllLines(Path.Combine(root, "Ghidra/application.properties")).Contains("application.version=12.2");
        }

        private bool VerifyInstalled(Package package, string root)
        {
            string manifest = Path.Combine(root, ".files-sha256");
            if (!File.Exists(manifest)) return false;
            try
            {
                string[] lines = File.ReadAllLines(manifest);
                if (lines.Length < 2 || lines[0] != package.Digest) return false;
                var files = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                foreach (string line in lines.Skip(1))
                {
                    if (line.Length < 67 || line.Substring(64, 2) != "  ") return false;
                    string name = line.Substring(66);
                    string file = ToolSession.LocalPath(root, name);
                    if (!files.Add(name) || !File.Exists(file) || Session.Hash(file) != line.Substring(0, 64)) return false;
                }
                return package.Required.All(files.Contains) && Directory.EnumerateFiles(root, "*", SearchOption.AllDirectories)
                    .All(file => file == manifest || IsExpectedCacheFile(package, file, root, files));
            }
            catch (IOException) { return false; }
        }

        private static bool IsExpectedCacheFile(Package package, string file, string root, HashSet<string> files)
        {
            string name = file.Substring(root.Length + 1).Replace('\\', '/');
            if (files.Contains(name)) return true;
            // Ghidra leaves empty SLEIGH locks beside its verified processor specifications.
            if (package != Ghidra || !name.StartsWith("Ghidra/Processors/", StringComparison.Ordinal) ||
                !name.EndsWith(".sla.lock", StringComparison.Ordinal) || !files.Contains(name.Substring(0, name.Length - 5)))
                return false;
            var info = new FileInfo(file);
            return info.Length == 0 && (info.Attributes & FileAttributes.ReparsePoint) == 0;
        }

        private string Acquire(Package package)
        {
            Session.Token.ThrowIfCancellationRequested();
            string downloads = Directory.CreateDirectory(Path.Combine(Root, "downloads")).FullName;
            string zip = Path.Combine(downloads, package.Name + ".zip");
            string partial = zip + ".part";
            if (File.Exists(zip) && !ValidArchive(package, zip)) ToolSession.Quarantine(zip);
            if (!File.Exists(zip))
            {
                int attempts = File.Exists(partial) ? 2 : 1;
                while (attempts-- > 0)
                {
                    long size = File.Exists(partial) ? new FileInfo(partial).Length : 0;
                    if (size < package.Bytes) Download(package, partial, size);
                    if (ValidArchive(package, partial)) { File.Move(partial, zip); break; }
                    ToolSession.Quarantine(partial);
                    if (attempts == 0) throw new InvalidDataException("Archive failed length or publisher digest: " + package.Name);
                }
            }
            Session.Log("ARCHIVE " + package.Name + " " + ToolSession.Number(new FileInfo(zip).Length) + " bytes SHA-256 " + Session.Hash(zip));
            return zip;
        }

        private bool ValidArchive(Package package, string path)
        {
            if (new FileInfo(path).Length != package.Bytes) return false;
            string sha256;
            if (GoogleArchiveSha256.TryGetValue(package, out sha256))
                return Session.Hash(path) == sha256 && Session.Hash(path, true) == package.Digest;
            return Session.Hash(path) == package.Digest;
        }

        private void Download(Package package, string file, long offset)
        {
            var token = Session.Token;
            ServicePointManager.SecurityProtocol = SecurityProtocolType.Tls12;
            using (var client = new HttpClient(new HttpClientHandler { MaxAutomaticRedirections = 8 }))
            using (var request = new HttpRequestMessage(HttpMethod.Get, package.Url))
            {
                client.Timeout = TimeSpan.FromMinutes(3);
                if (offset > 0) request.Headers.Range = new RangeHeaderValue(offset, null);
                using (var response = client.SendAsync(request, HttpCompletionOption.ResponseHeadersRead, token).GetAwaiter().GetResult())
                {
                    response.EnsureSuccessStatusCode();
                    if (response.RequestMessage.RequestUri.Scheme != Uri.UriSchemeHttps)
                        throw new InvalidDataException("The publisher redirected away from HTTPS: " + package.Name);
                    if (response.StatusCode == HttpStatusCode.PartialContent)
                    {
                        var range = response.Content.Headers.ContentRange;
                        if (range == null || range.From != offset || range.To != package.Bytes - 1 || range.Length != package.Bytes)
                            throw new InvalidDataException("Unexpected HTTP content range: " + package.Name);
                    }
                    else if (response.StatusCode == HttpStatusCode.OK) offset = 0;
                    else throw new InvalidDataException("Unexpected HTTP response: " + response.StatusCode);
                    Session.Progress("DOWNLOAD", package.Name, offset, package.Bytes);
                    using (Stream input = response.Content.ReadAsStreamAsync().GetAwaiter().GetResult())
                    using (var output = new FileStream(file, offset == 0 ? FileMode.Create : FileMode.Append, FileAccess.Write, FileShare.Read))
                    {
                        var elapsed = Stopwatch.StartNew();
                        var buffer = new byte[128 * 1024];
                        int count;
                        while ((count = input.ReadAsync(buffer, 0, buffer.Length, token).GetAwaiter().GetResult()) > 0)
                        {
                            transferred += count;
                            offset += count;
                            if (offset > package.Bytes) throw new InvalidDataException("Publisher response exceeds pinned size: " + package.Name);
                            output.Write(buffer, 0, count);
                            if (elapsed.ElapsedMilliseconds < 750) continue;
                            output.Flush();
                            Session.Progress("DOWNLOAD", package.Name, offset, package.Bytes);
                            elapsed.Restart();
                        }
                        if (offset != package.Bytes) throw new IOException("Download ended early: " + package.Name + ". Run the command again to resume.");
                    }
                    Session.Progress("DOWNLOAD", package.Name, offset, package.Bytes);
                }
            }
        }

        private void Extract(Package package, string zip, string target)
        {
            string stage = target + ".extracting";
            if (Directory.Exists(stage)) ToolSession.Quarantine(stage);
            Directory.CreateDirectory(stage);
            var checks = new List<string> { package.Digest };
            using (var archive = ZipFile.OpenRead(zip))
            {
                var entries = archive.Entries.Where(entry => entry.Name.Length != 0).ToArray();
                string prefix = package.Flat ? "" : entries[0].FullName.Split('/')[0] + "/";
                var paths = entries.Where(entry => entry.FullName.StartsWith(prefix, StringComparison.Ordinal))
                    .Select(entry => new { Entry = entry, Path = entry.FullName.Substring(prefix.Length) })
                    .Where(item => package.Required.Contains(item.Path) || package.Keep(item.Path) || IsNotice(item.Path)).ToArray();
                long total = paths.Sum(item => item.Entry.Length), done = 0, last = 0;
                Session.Progress("EXTRACT", package.Name, 0, total);
                foreach (var item in paths)
                {
                    Session.Token.ThrowIfCancellationRequested();
                    string destination = ToolSession.LocalPath(stage, item.Path);
                    try
                    {
                        Directory.CreateDirectory(Path.GetDirectoryName(destination));
                        item.Entry.ExtractToFile(destination);
                    }
                    catch (PathTooLongException error)
                    { throw new PathTooLongException("Package " + package.Name + " entry " + item.Path + " exceeds a Windows path limit under " + stage, error); }
                    checks.Add(Session.Hash(destination) + "  " + item.Path);
                    done += item.Entry.Length;
                    if (done != total && done - last < 32 * 1024 * 1024) continue;
                    Session.Progress("EXTRACT", package.Name, done, total);
                    last = done;
                }
            }
            if (!Compatible(package, stage))
                throw new InvalidDataException("Missing or incompatible tools in pinned package " + package.Name);
            File.WriteAllLines(Path.Combine(stage, ".files-sha256"), checks);
            Directory.Move(stage, target);
            Session.Log("INSTALLED " + package.Name + " " + ToolSession.Number(ToolSession.Size(target)) + " bytes");
        }

        private static bool IsNotice(string path)
        {
            return path == "source.properties" || path.StartsWith("legal/", StringComparison.Ordinal) ||
                new[] { "LICENSE", "NOTICE", "COPYRIGHT", "MODULE_LICENSE" }.Any(prefix => path.StartsWith(prefix, StringComparison.OrdinalIgnoreCase));
        }

        private static bool KeepNdk(string path)
        {
            if (path.StartsWith("build/cmake/", StringComparison.Ordinal) || path.StartsWith("meta/", StringComparison.Ordinal))
                return true;
            if (!path.StartsWith(Llvm, StringComparison.Ordinal)) return false;
            string item = path.Substring(Llvm.Length);
            if (item == "bin/llvm-strip.exe" || item == "bin/llvm-nm.exe" || item == "bin/llvm-objcopy.exe")
                return true;
            if (item.StartsWith("lib/clang/", StringComparison.Ordinal))
                return item.IndexOf("/include/", StringComparison.Ordinal) >= 0 || item.IndexOf("aarch64", StringComparison.Ordinal) >= 0;
            const string include = "sysroot/usr/include/";
            if (item.StartsWith(include, StringComparison.Ordinal))
                return !new[] { "arm-linux-androideabi/", "i686-linux-android/", "riscv64-linux-android/", "x86_64-linux-android/" }
                    .Any(triple => item.StartsWith(include + triple, StringComparison.Ordinal));
            return item.StartsWith("sysroot/usr/lib/aarch64-linux-android/", StringComparison.Ordinal) || item == "NOTICE";
        }

        internal string EnsureKey()
        {
            string keyRoot = Path.Combine(Root, "signing");
            string key = Path.Combine(keyRoot, "android.p12");
            string password = Path.Combine(keyRoot, "password.txt");
            if (Directory.Exists(keyRoot))
            {
                if (!File.Exists(key) || !File.Exists(password) || new FileInfo(password).Length != 64)
                    throw new IOException("The signing directory is incomplete. Restore its backup to preserve Android update compatibility.");
                Session.Log("SIGNING existing local key");
                return key;
            }
            string pending = keyRoot + ".creating";
            ToolSession.Quarantine(pending);
            Directory.CreateDirectory(pending);
            var secret = new byte[32];
            using (var random = RandomNumberGenerator.Create()) random.GetBytes(secret);
            string value = ToolSession.Hex(secret);
            var env = new Dictionary<string, string>(EnvironmentForTools) { { "PORTABLE_SIGN_PASSWORD", value } };
            Session.Run(Path.Combine(Jdk, "bin", "keytool.exe"), pending, env, "-genkeypair", "-keystore", "android.p12", "-storetype", "PKCS12",
                "-alias", "portable", "-keyalg", "RSA", "-keysize", "3072", "-validity", "10000", "-dname", "CN=Portable Android Local",
                "-storepass:env", "PORTABLE_SIGN_PASSWORD", "-keypass:env", "PORTABLE_SIGN_PASSWORD");
            File.WriteAllText(Path.Combine(pending, "password.txt"), value);
            Directory.Move(pending, keyRoot);
            Session.Log("SIGNING generated persistent local key");
            return key;
        }

        internal void Measure()
        {
            Session.Log("NETWORK_BYTES " + ToolSession.Number(transferred));
            Session.Log("PORTABLE_CACHE_BYTES " + ToolSession.Number(ToolSession.Size(Root)));
            Session.Log("EXTRACTED_TOOLS_BYTES " + ToolSession.Number(ToolSession.Size(Path.Combine(Root, "tools"))));
        }
    }
}
