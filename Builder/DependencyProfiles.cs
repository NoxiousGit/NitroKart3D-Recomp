using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Microsoft.Win32;

namespace PortableAndroid
{
    internal sealed partial class ToolCache
    {
        private static readonly Package Python = new Package("python-3.13.15",
            "https://www.python.org/ftp/python/3.13.15/python-3.13.15-embed-amd64.zip",
            11009825, "d1f04d990aee1253d8569e8e5104e30fa9f5fa830899f14843448872d936a2cf",
            new[] { "python.exe", "python313.dll" }, path => path != "pythonw.exe", true, root => true);
        private static readonly Package Pillow = new Package("pillow-12.3.0-cp313",
            "https://files.pythonhosted.org/packages/a6/9b/7a58e61d62be561da3a356fe2384d4059a6345fc130e23ef1c36a5b81d24/pillow-12.3.0-cp313-cp313-win_amd64.whl",
            7239691, "1cca606cd25738df4ed873d5ad46bbdb3d83b5cbca291f6b4ff13a4df6b0bbe8",
            new[] { "PIL/__init__.py", "PIL/_imaging.cp313-win_amd64.pyd" }, path => true, true, root => true);
        private static readonly Package RealEsrgan = new Package("realesrgan-0.2.5.0",
            "https://github.com/xinntao/Real-ESRGAN/releases/download/v0.2.5.0/realesrgan-ncnn-vulkan-20220424-windows.zip",
            45474481, "abc02804e17982a3be33675e4d471e91ea374e65b70167abc09e31acb412802d",
            new[] { "realesrgan-ncnn-vulkan.exe", "models/realesrgan-x4plus.param", "models/realesrgan-x4plus.bin" },
            path => path.EndsWith(".dll", StringComparison.OrdinalIgnoreCase), true, root => true);
        private static readonly Package TouchHle = new Package("touchhle-0.3.0",
            "https://github.com/touchHLE/touchHLE/releases/download/v0.3.0/touchHLE_v0.3.0_Windows_x86_x64.zip",
            17626038, "a8663197dcd13d8fa4dcac3ff7d105b8cf54f0161e38d5d64b2b8ebd0df5a3d7", new string[0], path => false);
        private static readonly Package CMake = new Package("cmake-3.22.1",
            Google + "cmake-3.22.1-windows.zip", 16116742, "c9a9d568452a20cf27d703cb21ef9529dd67bda6be048c4d4b884acb3ac3a2b8",
            new[] { "bin/cmake.exe", "bin/ninja.exe", "share/cmake-3.22/Modules/CMake.cmake" },
            path => path.StartsWith("share/", StringComparison.Ordinal) || path.StartsWith("bin/", StringComparison.Ordinal), true, root => true);

        private static IEnumerable<string> PythonCandidates()
        {
            string configured = Environment.GetEnvironmentVariable("NITRO_BUILDER_PYTHON");
            if (Path.IsPathRooted(configured)) yield return Path.GetDirectoryName(configured);
            foreach (var hive in new[] { Registry.CurrentUser, Registry.LocalMachine })
                using (var key = hive.OpenSubKey(@"Software\Python\PythonCore\3.13\InstallPath"))
                    if (key != null) yield return key.GetValue(null) as string;
            foreach (string bin in (Environment.GetEnvironmentVariable("PATH") ?? "").Split(';'))
                yield return bin.Trim('"');
        }

        private void PreparePython()
        {
            string root = Resolve(Python, PythonCandidates(), local =>
                Session.Hash(Path.Combine(local, "python.exe")) == "85b71d8c6ec1905935f74be0c9869aae198d00e98f39df699ec66f9c5a84cecd" &&
                Session.Hash(Path.Combine(local, "python313.dll")) == "e820bf024efd2b56bb2b82791e6b6ddc7303f070f8e72cba7637482a8a906238");
            EnvironmentForTools["NITRO_BUILDER_PYTHON"] = Path.Combine(root, "python.exe");
        }

        internal void PrepareArtwork()
        {
            PreparePython();
            EnvironmentForTools["NITRO_BUILDER_PILLOW"] = Resolve(Pillow, new string[0]);
            string artistHome = Environment.GetEnvironmentVariable("NITRO_BUILDER_REALESRGAN");
            EnvironmentForTools["NITRO_BUILDER_REALESRGAN"] = Resolve(RealEsrgan, new[] { artistHome }, root =>
                Session.Hash(Path.Combine(root, RealEsrgan.Required[0])) == "07e49f7cbb4ede01ae4dd4c399d3a7e5846e3d2085c3128eff881e55cb7b1a0c" &&
                Session.Hash(Path.Combine(root, RealEsrgan.Required[1])) == "35330ececcea33b6c397a72548e788d5d53becee4734c50b7fada36e89f10a86" &&
                Session.Hash(Path.Combine(root, RealEsrgan.Required[2])) == "713ee713b0353afaa27976f0563a64a5043bd70b9bd8936c2e26e25ebcdbcddf");
        }

        internal void PrepareGame(bool restoreIcon)
        {
            SetGhidra();
            if (restoreIcon) PrepareArtwork();
            else PreparePython();
            string local = Environment.GetEnvironmentVariable("NITRO_BUILDER_TOUCHHLE_ZIP");
            if (!isolated && Path.IsPathRooted(local) && File.Exists(local) && ValidArchive(TouchHle, local))
                Session.Log("LOCAL " + TouchHle.Name + " " + local);
            else local = Acquire(TouchHle);
            EnvironmentForTools["NITRO_BUILDER_TOUCHHLE_ZIP"] = local;
        }

        internal void PrepareCMake(bool guest)
        {
            PreparePython();
            if (guest) SetGhidra();
            string configured = Environment.GetEnvironmentVariable("NITRO_BUILDER_CMAKE_BIN");
            string sdk = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.UserProfile), "AppData/Local/Android/Sdk");
            string[] sdkRoots = { Environment.GetEnvironmentVariable("ANDROID_SDK_ROOT"), Environment.GetEnvironmentVariable("ANDROID_HOME"), sdk };
            var candidates = new[] { Path.IsPathRooted(configured) ? Path.GetDirectoryName(configured.TrimEnd('/', '\\')) : null }
                .Concat(SdkCandidates(sdkRoots, "cmake/3.22.1"));
            string home = Resolve(CMake, candidates, root =>
                Session.Hash(Path.Combine(root, "bin/cmake.exe")) == "41d609bae2a65a9a8e2060bb222d6e031d33c0546054d354137eb490933cb8ac" &&
                Session.Hash(Path.Combine(root, "bin/ninja.exe")) == "d5d6705439aac3162ff6cfb1509246cdbbecaf9d10d7c846713af2c07d8d7ee8");
            EnvironmentForTools["NITRO_BUILDER_CMAKE_BIN"] = Path.Combine(home, "bin");
        }

        private void SetGhidra()
        {
            GhidraHome = ResolveGhidra();
            EnvironmentForTools["NITRO_BUILDER_GHIDRA"] = GhidraHome;
        }
    }
}
