using System;
using System.IO;

namespace NitroBuilder
{
    internal static class Standard
    {
        internal const string Name = "NitroKart3D-HD-Standard-2.0.zip";

        internal static string Export(string destination, Run run)
        {
            run.Step(0, 1, "Export de HD Standard 2.0", "Exporting HD Standard 2.0");
            string source = PipelineTools.RequiredFile(PipelineTools.Configured("NITRO_BUILDER_STANDARD") ??
                Path.Combine(AppDomain.CurrentDomain.BaseDirectory, Name), Name);
            string directory = Path.GetFullPath(destination);
            Directory.CreateDirectory(directory);
            Run.RequireRegular(directory);
            string output = Path.Combine(directory, Name);
            if (!File.Exists(output))
            {
                string pending = Path.Combine(directory, ".standard-" + Guid.NewGuid().ToString("N") + ".tmp");
                try
                {
                    using (var input = Run.Open(source))
                    using (var file = new FileStream(pending, FileMode.CreateNew, FileAccess.Write))
                    {
                        run.Copy(input, file, 8L << 20);
                        file.Flush(true);
                    }
                    Check(pending, run);
                    run.Token.ThrowIfCancellationRequested();
                    try { File.Move(pending, output); }
                    catch (IOException) { if (!File.Exists(output)) throw; Check(output, run); }
                }
                finally { if (File.Exists(pending)) File.Delete(pending); }
            }
            else Check(output, run);
            run.Log("SHA-256 " + Run.StandardSha);
            run.Step(1, 1, "ZIP Standard exporté", "Standard ZIP exported");
            return output;
        }

        private static void Check(string path, Run run)
        {
            Run.RequireRegular(path);
            if (new FileInfo(path).Length != 4020588 || run.HashFile(path) != Run.StandardSha)
                throw new LocalError("L’empreinte du ZIP Standard diffère de la référence. Vérifiez le ZIP livré et la destination.",
                    "The Standard ZIP hash differs from the reference. Check the delivered ZIP and output folder.");
        }
    }
}
