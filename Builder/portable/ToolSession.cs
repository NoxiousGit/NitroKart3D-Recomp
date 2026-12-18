using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Security.Cryptography;
using System.Text;
using System.Threading;

namespace PortableAndroid
{
    internal sealed class ToolSession
    {
        internal readonly CancellationToken Token;
        internal readonly Action<string> Log;
        private readonly Action<string, string, long, long> progress;

        internal ToolSession(CancellationToken token, Action<string> log,
            Action<string, string, long, long> progress = null)
        { Token = token; Log = log; this.progress = progress; }

        internal void Progress(string phase, string name, long done, long total)
        {
            Token.ThrowIfCancellationRequested();
            string count = Number(done) + "/" + Number(total);
            Log(phase + " " + (phase == "BUILD" ? count + " " + name : name + " " + count));
            if (progress != null) progress(phase, name, done, total);
        }

        internal static string Number(long value) { return value.ToString(CultureInfo.InvariantCulture); }

        internal string Hash(string file, bool sha1 = false)
        {
            Token.ThrowIfCancellationRequested();
            using (var stream = File.OpenRead(file))
            using (HashAlgorithm hash = sha1 ? (HashAlgorithm)SHA1.Create() : SHA256.Create())
            {
                var buffer = new byte[128 * 1024];
                int count;
                while ((count = stream.Read(buffer, 0, buffer.Length)) > 0)
                {
                    Token.ThrowIfCancellationRequested();
                    hash.TransformBlock(buffer, 0, count, buffer, 0);
                }
                hash.TransformFinalBlock(new byte[0], 0, 0);
                return Hex(hash.Hash);
            }
        }

        internal static string Hex(byte[] bytes) { return BitConverter.ToString(bytes).Replace("-", "").ToLowerInvariant(); }

        internal static string Quote(string value)
        {
            var result = new StringBuilder("\"");
            int slashes = 0;
            foreach (char letter in value)
            {
                if (letter == '\\') { slashes++; continue; }
                result.Append('\\', letter == '"' ? 2 * slashes + 1 : slashes);
                result.Append(letter);
                slashes = 0;
            }
            return result.Append('\\', 2 * slashes).Append('"').ToString();
        }

        internal void Run(string exe, string work, IDictionary<string, string> environment, params string[] args)
        {
            Token.ThrowIfCancellationRequested();
            var start = new ProcessStartInfo(exe, string.Join(" ", args.Select(Quote)))
            {
                UseShellExecute = false, CreateNoWindow = true, WorkingDirectory = work,
                RedirectStandardOutput = true, RedirectStandardError = true
            };
            foreach (string key in new[] { "JAVA_TOOL_OPTIONS", "JDK_JAVA_OPTIONS", "_JAVA_OPTIONS", "CLASSPATH",
                "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "LIBRARY_PATH", "SDKROOT", "CCC_OVERRIDE_OPTIONS",
                "PORTABLE_SIGN_PASSWORD" }) start.EnvironmentVariables.Remove(key);
            foreach (var item in environment) start.EnvironmentVariables[item.Key] = item.Value;
            using (var process = Process.Start(start))
            {
                process.OutputDataReceived += (sender, e) => { if (e.Data != null) Log(e.Data); };
                process.ErrorDataReceived += (sender, e) => { if (e.Data != null) Log(e.Data); };
                process.BeginOutputReadLine();
                process.BeginErrorReadLine();
                while (!process.WaitForExit(150))
                {
                    if (!Token.IsCancellationRequested) continue;
                    StopTree(process);
                    Token.ThrowIfCancellationRequested();
                }
                process.WaitForExit();
                Token.ThrowIfCancellationRequested();
                if (process.ExitCode != 0)
                    throw new InvalidOperationException(Path.GetFileName(exe) + " exited with " + process.ExitCode);
            }
        }

        private static void StopTree(Process process)
        {
            if (process.HasExited) return;
            var start = new ProcessStartInfo(Path.Combine(Environment.SystemDirectory, "taskkill.exe"),
                "/T /F /PID " + process.Id) { UseShellExecute = false, CreateNoWindow = true };
            using (var killer = Process.Start(start)) killer.WaitForExit(5000);
            if (!process.HasExited) process.Kill();
            process.WaitForExit();
        }

        internal static long Size(string path)
        {
            return Directory.Exists(path) ? Directory.EnumerateFiles(path, "*", SearchOption.AllDirectories)
                .Sum(file => new FileInfo(file).Length) : 0;
        }

        internal static string LocalPath(string root, string relative)
        {
            if (Path.IsPathRooted(relative) || relative.IndexOf(':') >= 0 || relative.IndexOf('\\') >= 0 ||
                relative.Split('/').Any(part => part.Length == 0 || part == "." || part == ".." ||
                    part.EndsWith(".") || part.EndsWith(" ") || part.IndexOfAny(Path.GetInvalidFileNameChars()) >= 0))
                throw new InvalidDataException("Invalid local path: " + relative);
            return Path.Combine(root, relative.Replace('/', Path.DirectorySeparatorChar));
        }

        internal static void Quarantine(string path)
        {
            string target = path + ".incomplete-" + Guid.NewGuid().ToString("N");
            if (Directory.Exists(path)) Directory.Move(path, target);
            else if (File.Exists(path)) File.Move(path, target);
        }
    }
}
