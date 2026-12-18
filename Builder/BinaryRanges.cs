using System;
using System.Collections.Generic;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text.RegularExpressions;
using System.Xml;

namespace NitroBuilder
{
    internal static class BinaryPipeline
    {
        private const int Limit = 64 << 20;

        private sealed class Image
        {
            internal uint Cpu, Subtype, Type;
            internal bool Encrypted, Wide, Universal;
            internal int Commands;
        }

        private static string Digest(byte[] data, Run run)
        { using (var stream = new MemoryStream(data, false)) return run.Hash(stream); }

        internal static string ExportRanges(string path, string destination, string profile, Run run)
        {
            string container;
            byte[] image = ReadImage(path, run, out container);
            var slices = Parse(image);
            if (slices.Length != 1 || slices[0].Encrypted || slices[0].Universal || slices[0].Wide ||
                slices[0].Cpu != 12 || (slices[0].Subtype & 0xffffff) != 6)
                throw new InvalidDataException("A thin accessible ARMv6 Mach-O is required.");
            string hash = Digest(image, run);
            var lines = HistoricalAndroid.ReadPlan(profile, 4098, 1 << 20);
            if (lines.Length < 3 || lines.Length > 4098 || lines[0] != "nitro-ranges\t1" || lines[1] != "sha256\t" + hash)
                throw new InvalidDataException("Range profile and Mach-O SHA-256 must match.");
            var rows = lines.Skip(2).Select(line => line.Split('\t')).ToArray();
            var names = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
            foreach (var row in rows)
                if (row.Length != 5 || !Regex.IsMatch(row[0], @"\A[A-Za-z0-9_]{1,120}\z") || !names.Add(row[0])
                    || row.Skip(1).Take(3).Any(x => !Regex.IsMatch(x, @"\A[0-9a-f]{1,8}\z"))
                    || (row[4] != "-" && !Regex.IsMatch(row[4], @"\A[0-9a-f]{64}\z")))
                    throw new InvalidDataException("Invalid or duplicate P-code range.");
            string jar = PipelineTools.ToolIn("NITRO_BUILDER_GHIDRA", "Ghidra/Framework/Utility/lib/Utility.jar");
            string properties = PipelineTools.ToolIn("NITRO_BUILDER_GHIDRA", "Ghidra/application.properties");
            string java = PipelineTools.Java();
            string exporter;
            using (var src = Run.Resource("ExportObjectPcode.java")) exporter = run.Hash(src);
            string identity = PipelineTools.Key(lines.Concat(new[] { container, exporter, run.HashFile(properties),
                run.HashFile(jar), run.HashFile(java) }).ToArray());
            return run.Publish(destination, "pcode", identity, stage =>
            {
                string work = Path.Combine(stage, "gh");
                string exports = Path.Combine(work, "exports");
                Directory.CreateDirectory(exports);
                try
                {
                    using (var src = Run.Resource("ExportObjectPcode.java"))
                    using (var dst = File.Create(Path.Combine(work, "ExportObjectPcode.java"))) run.Copy(src, dst, 1 << 20);
                    File.WriteAllBytes(Path.Combine(work, "source.macho"), image);
                    string ranges = Path.Combine(work, "ranges.tsv");
                    File.WriteAllLines(ranges, lines.Skip(2), Run.Utf8);
                    PipelineTools.Execute(java, work, run, "-Xmx1536m", "-Djava.awt.headless=true",
                        "-Dfile.encoding=UTF-8", "-Duser.home=" + work, "-Djava.system.class.loader=ghidra.GhidraClassLoader",
                        "-Dapplication.settingsdir=" + Path.Combine(work,"settings"), "-Dapplication.cachedir=" + Path.Combine(work,"cache"),
                        "-Dapplication.tempdir=" + Path.Combine(work,"temp"), "-cp", jar, "ghidra.Ghidra",
                        "ghidra.app.util.headless.AnalyzeHeadless", work, "Ranges", "-import", Path.Combine(work,"source.macho"),
                        "-deleteProject", "-analysisTimeoutPerFile", "240", "-max-cpu", Environment.GetEnvironmentVariable("NITRO_BUILDER_LOW_MEMORY") == "1" ? "1" : Math.Min(4, Environment.ProcessorCount).ToString(), "-scriptPath", work, "-postScript",
                        "ExportObjectPcode.java", "--ranges", ranges, exports);
                    if (!File.Exists(Path.Combine(exports,"complete"))) throw new InvalidDataException("Incomplete Ghidra range export.");
                    var receipt = new List<string> { lines[0], lines[1] };
                    using (var zip = ZipFile.Open(Path.Combine(stage,"pcode.zip"), ZipArchiveMode.Create))
                        foreach (var row in rows)
                        {
                            string name = row[0] + ".pcode.tsv", file = Path.Combine(exports,name);
                            string actual = run.HashFile(file);
                            if (row[4] != "-" && row[4] != actual)
                            {
                                // Archived exports came from both Windows and WSL.
                                if (new FileInfo(file).Length > (64L << 20))
                                    throw new InvalidDataException("P-code exceeds the per-unit byte limit: " + name);
                                string lf = File.ReadAllText(file, Run.Utf8).Replace("\r\n", "\n");
                                byte[] normalized = Run.Utf8.GetBytes(lf);
                                if (Digest(normalized, run) != row[4])
                                    normalized = Run.Utf8.GetBytes(lf.Replace("\n", "\r\n"));
                                if (Digest(normalized, run) != row[4])
                                    throw new InvalidDataException("P-code SHA-256 mismatch: " + name);
                                File.WriteAllBytes(file, normalized);
                                actual = row[4];
                            }
                            var entry = zip.CreateEntry(name);
                            entry.LastWriteTime = new DateTimeOffset(1980,1,1,0,0,0,TimeSpan.Zero);
                            using (var src = Run.Open(file))
                            using (var dst = entry.Open()) run.Copy(src, dst, 64 << 20);
                            receipt.Add(string.Join("\t",row.Take(4)) + "\t" + actual);
                        }
                    File.WriteAllLines(Path.Combine(stage,"ranges.tsv"), receipt, Run.Utf8);
                }
                finally { if (Directory.Exists(work)) Directory.Delete(work, true); }
            });
        }

        private static byte[] ReadImage(string path, Run run, out string sourceDigest)
        {
            if (string.IsNullOrWhiteSpace(path)) throw new InvalidDataException("A local Mach-O or IPA is required.");
            using (var stream = Run.Open(path))
            {
                bool ipa = Path.GetExtension(path).Equals(".ipa", StringComparison.OrdinalIgnoreCase);
                if (stream.Length < 28 || stream.Length > (ipa ? 512L << 20 : Limit))
                    throw new InvalidDataException("Binary or IPA size outside supported limits.");
                sourceDigest = run.Hash(stream);
                stream.Position = 0;
                if (!ipa)
                {
                    using (var output = new MemoryStream())
                    { run.Copy(stream, output, Limit); return output.ToArray(); }
                }
                using (var zip = new ZipArchive(stream, ZipArchiveMode.Read, true, Run.Utf8))
                {
                    if (zip.Entries.Count > 8192) throw new InvalidDataException("Too many IPA ZIP entries.");
                    var matches = zip.Entries.Where(e => Regex.IsMatch(e.FullName, @"\APayload/[^/\\]+\.app/Info\.plist\z")).ToArray();
                    if (matches.Length != 1) throw new InvalidDataException("Expected a single app Info.plist.");
                    byte[] plist = run.ReadEntry(matches[0], 1 << 20);
                    var xml = new XmlDocument { XmlResolver = null };
                    using (var xmlBytes = new MemoryStream(plist))
                    using (var reader = XmlReader.Create(xmlBytes, new XmlReaderSettings {
                        XmlResolver = null, DtdProcessing = DtdProcessing.Ignore, MaxCharactersInDocument = 1 << 20 }))
                        xml.Load(reader);
                    var key = xml.SelectNodes("/plist/dict/key[text()='CFBundleExecutable']");
                    if (key.Count != 1) throw new InvalidDataException("Missing or duplicated CFBundleExecutable.");
                    var value = key[0].NextSibling;
                    while (value != null && value.NodeType != XmlNodeType.Element) value = value.NextSibling;
                    if (value == null || value.Name != "string" || !Regex.IsMatch(value.InnerText, @"\A[A-Za-z0-9][A-Za-z0-9._ -]{0,99}\z"))
                        throw new InvalidDataException("Unsupported CFBundleExecutable.");
                    string member = matches[0].FullName.Substring(0, matches[0].FullName.Length - "Info.plist".Length) + value.InnerText;
                    var images = zip.Entries.Where(x => x.FullName.Equals(member, StringComparison.OrdinalIgnoreCase)).ToArray();
                    if (images.Length != 1 || images[0].FullName != member)
                        throw new InvalidDataException("Expected a single matching app executable.");
                    return run.ReadEntry(images[0], Limit);
                }
            }
        }

        private static uint BigEndian(byte[] bytes, int start)
        { return (uint)bytes[start] << 24 | (uint)bytes[start + 1] << 16 | (uint)bytes[start + 2] << 8 | bytes[start + 3]; }

        private static Image[] Parse(byte[] bytes)
        {
            if (bytes.Length < 28) throw new InvalidDataException("Incomplete Mach-O header.");
            uint magic = BigEndian(bytes, 0);
            if (magic != 0xcafebabe && magic != 0xcafebabf) return new[] { ReadHeader(bytes, 0, bytes.Length) };
            int stride = magic == 0xcafebabf ? 32 : 20;
            uint count = BigEndian(bytes, 4);
            if (count == 0 || count > 32 || 8 + count * stride > bytes.Length)
                throw new InvalidDataException("Invalid universal Mach-O table.");
            var slices = new List<Image>();
            for (int i = 0; i < count; i++)
            {
                int at = 8 + i * stride;
                int field = at + 8;
                if (stride == 32 && (BigEndian(bytes, field) != 0 || BigEndian(bytes, field + 8) != 0))
                    throw new InvalidDataException("Universal Mach-O slice exceeds file limit.");
                uint start = BigEndian(bytes, field + (stride == 32 ? 4 : 0));
                uint size = BigEndian(bytes, field + (stride == 32 ? 12 : 4));
                if (start < 8 + count * stride || (ulong)start + size > (ulong)bytes.Length)
                    throw new InvalidDataException("Universal Mach-O slice outside file.");
                var image = ReadHeader(bytes, (int)start, (int)size);
                image.Universal = true;
                if (image.Cpu != BigEndian(bytes, at)) throw new InvalidDataException("Mismatched Mach-O slice CPU.");
                slices.Add(image);
            }
            return slices.ToArray();
        }

        private static Image ReadHeader(byte[] bytes, int start, int length)
        {
            if (length < 28) throw new InvalidDataException("Expected a full thin Mach-O header.");
            uint magic = BitConverter.ToUInt32(bytes, start);
            bool wide = magic == 0xfeedfacf;
            int prefix = wide ? 32 : 28;
            if (length < prefix || (!wide && magic != 0xfeedface))
                throw new InvalidDataException("Unsupported Mach-O byte order or format.");
            uint commands = BitConverter.ToUInt32(bytes, start + 16), size = BitConverter.ToUInt32(bytes, start + 20);
            if (commands > 4096 || size > length - prefix) throw new InvalidDataException("Invalid Mach-O load command area.");
            var result = new Image { Wide = wide, Cpu = BitConverter.ToUInt32(bytes, start + 4),
                Subtype = BitConverter.ToUInt32(bytes, start + 8), Type = BitConverter.ToUInt32(bytes, start + 12),
                Commands = (int)commands };
            int cursor = start + prefix, limit = cursor + (int)size;
            for (int i = 0; i < commands; i++)
            {
                if (cursor > limit - 8) throw new InvalidDataException("Truncated Mach-O load command.");
                uint type = BitConverter.ToUInt32(bytes, cursor), lengthOfCommand = BitConverter.ToUInt32(bytes, cursor + 4);
                if (lengthOfCommand < 8 || lengthOfCommand > limit - cursor || (lengthOfCommand & 3) != 0)
                    throw new InvalidDataException("Invalid Mach-O load command length.");
                if (type == 0x21 || type == 0x2c)
                {
                    if (lengthOfCommand < (type == 0x2c ? 24 : 20)) throw new InvalidDataException("Invalid encryption command.");
                    result.Encrypted |= BitConverter.ToUInt32(bytes, cursor + 16) != 0;
                }
                cursor += (int)lengthOfCommand;
            }
            if (cursor != limit) throw new InvalidDataException("Unexpected Mach-O load command padding.");
            return result;
        }
    }
}
