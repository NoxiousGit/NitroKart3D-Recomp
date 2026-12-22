using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Reflection;
using System.Security.Cryptography;
using System.Text;
using System.Threading;

namespace NitroBuilder
{
    internal sealed class LocalError : Exception
    {
        internal readonly string French;
        internal LocalError(string french, string english) : base(english) { French = french; }
    }

    internal sealed class Run
    {
        internal const string IpaSha = "1694c8a249be4c062e2664b649ada70ee4fc18b4aed4db086b4ce392eff181e1";
        internal const string StandardSha = "d97bf0d3c2ddebe3a695f8d3a868d16b03c8c5c0b6295a8cd4d1517ec9797eb6";
        internal static readonly DateTimeOffset ZipTime = new DateTimeOffset(1980, 1, 1, 0, 0, 0, TimeSpan.Zero);
        internal static readonly UTF8Encoding Utf8 = new UTF8Encoding(false, true);
        internal readonly CancellationToken Token;
        private readonly Action<long, long, string, string, bool> report;
        private readonly TextWriter log;

        internal Run(CancellationToken token, Action<long, long, string, string, bool> progress, TextWriter journal)
        { Token = token; report = progress; log = journal; }

        internal void Step(long done, long total, string french, string english, bool bytes = false)
        {
            Token.ThrowIfCancellationRequested();
            if (report != null) report(done, total, french, english, bytes);
        }

        internal void Log(string message)
        {
            if (log != null) lock (log) { log.WriteLine(DateTime.UtcNow.ToString("o") + " " + message); log.Flush(); }
        }

        internal void Copy(Stream source, Stream target, long limit)
        {
            byte[] buffer = new byte[131072];
            long total = 0;
            int n;
            while ((n = source.Read(buffer, 0, buffer.Length)) > 0)
            {
                Token.ThrowIfCancellationRequested();
                total += n;
                if (total > limit) throw new InvalidDataException("Input exceeds size limit.");
                target.Write(buffer, 0, n);
            }
        }

        internal string Hash(Stream stream)
        {
            using (var sha = SHA256.Create())
            {
                byte[] buffer = new byte[131072];
                int n;
                while ((n = stream.Read(buffer, 0, buffer.Length)) > 0)
                {
                    Token.ThrowIfCancellationRequested();
                    sha.TransformBlock(buffer, 0, n, buffer, 0);
                }
                sha.TransformFinalBlock(new byte[0], 0, 0);
                return Hex(sha.Hash);
            }
        }

        internal string HashFile(string file)
        { using (var input = Open(file)) return Hash(input); }

        internal static string Hex(byte[] bytes)
        { return BitConverter.ToString(bytes).Replace("-", "").ToLowerInvariant(); }

        internal static FileStream Open(string file)
        { return new FileStream(file, FileMode.Open, FileAccess.Read, FileShare.Read, 131072, FileOptions.SequentialScan); }

        internal byte[] ReadEntry(ZipArchiveEntry entry, int limit)
        {
            if (entry == null || entry.Length > limit) throw new InvalidDataException("Missing or oversized ZIP entry.");
            using (var input = entry.Open())
            using (var target = new MemoryStream())
            {
                Copy(input, target, limit);
                if (target.Length != entry.Length) throw new InvalidDataException("Incorrect ZIP entry length.");
                return target.ToArray();
            }
        }

        internal static Stream Resource(string name)
        {
            var stream = Assembly.GetExecutingAssembly().GetManifestResourceStream(name);
            if (stream == null) throw new InvalidDataException("Missing application resource: " + name);
            return stream;
        }

        internal string Publish(string destination, string operation, string inputs, Action<string> produce)
        {
            string parent = Path.Combine(Path.GetFullPath(destination), "NitroKart3D-Builder-1.1.6");
            Directory.CreateDirectory(parent);
            RequireRegular(parent);
            string key;
            using (var bytes = new MemoryStream(Utf8.GetBytes("1.1.6|1|" + operation + "|" + inputs)))
                key = Hash(bytes).Substring(0, 24);
            string prefix = operation + "-" + key;
            string final = Path.Combine(parent, prefix);
            string stage = Path.Combine(parent, "pending-" + Guid.NewGuid().ToString("N"));
            using (var guard = Lock(Path.Combine(parent, "." + prefix + ".lock")))
            {
                for (int repair = 0; Directory.Exists(final) || File.Exists(final); repair++)
                {
                    if (ValidCache(final))
                    {
                        Log("CACHE HIT  " + final);
                        return final;
                    }
                    Log("CACHE INVALID  " + final);
                    final = Path.Combine(parent, prefix + "-repair" + (repair + 1).ToString(CultureInfo.InvariantCulture));
                }
                Directory.CreateDirectory(stage);
                try
                {
                    produce(stage);
                    Token.ThrowIfCancellationRequested();
                    var records = Directory.EnumerateFiles(stage).OrderBy(f => Path.GetFileName(f), StringComparer.Ordinal)
                        .Select(f => HashFile(f) + "  " + Path.GetFileName(f)).ToArray();
                    if (records.Length == 0) throw new InvalidDataException("Empty operation result.");
                    File.WriteAllText(Path.Combine(stage, "SHA256SUMS.txt"), string.Join("\n", records) + "\n", Utf8);
                    Token.ThrowIfCancellationRequested();
                    Directory.Move(stage, final);
                    Log("PUBLISHED  " + final);
                    return final;
                }
                finally { if (Directory.Exists(stage)) Directory.Delete(stage, true); }
            }
        }

        private FileStream Lock(string name)
        {
            for (int attempt = 0; ; attempt++)
            {
                Token.ThrowIfCancellationRequested();
                try
                {
                    if (File.Exists(name)) RequireRegular(name);
                    return new FileStream(name, FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None);
                }
                catch (IOException ex)
                {
                    int error = ex.HResult & 65535;
                    if ((error != 32 && error != 33) || attempt >= 300) throw;
                    Token.WaitHandle.WaitOne(100);
                }
            }
        }

        private bool ValidCache(string folder)
        {
            try
            {
                RequireRegular(folder);
                string manifest = Path.Combine(folder, "SHA256SUMS.txt");
                RequireRegular(manifest);
                if (new FileInfo(manifest).Length > 256 * 1024 || Directory.GetDirectories(folder).Length != 0)
                    return false;
                var entries = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
                foreach (string line in File.ReadLines(manifest, Utf8))
                {
                    if (line.Length < 67 || line.Substring(64, 2) != "  ") return false;
                    string name = line.Substring(66);
                    if (!System.Text.RegularExpressions.Regex.IsMatch(name, @"\A[A-Za-z0-9][A-Za-z0-9._-]{0,100}\z")
                        || name.Equals("SHA256SUMS.txt", StringComparison.OrdinalIgnoreCase) || !entries.Add(name))
                        return false;
                    string file = Path.Combine(folder, name);
                    RequireRegular(file);
                    if (HashFile(file) != line.Substring(0, 64)) return false;
                }
                return entries.Count > 0 && Directory.GetFiles(folder).Length == entries.Count + 1;
            }
            catch (IOException) { return false; }
            catch (UnauthorizedAccessException) { return false; }
            catch (DecoderFallbackException) { return false; }
        }

        internal static void RequireRegular(string path)
        {
            if ((File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0)
                throw new IOException("Reparse points are not supported: " + path);
        }
    }
}
