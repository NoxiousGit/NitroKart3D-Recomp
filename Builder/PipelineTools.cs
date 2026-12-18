using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;

namespace NitroBuilder
{
    internal static class PipelineTools
    {
        internal const string StorePassword = "NITRO_BUILDER_STORE_PASSWORD";
        internal const string KeyPassword = "NITRO_BUILDER_KEY_PASSWORD";

        internal static string RequiredFile(string value, string label)
        {
            if (string.IsNullOrWhiteSpace(value) || !Path.IsPathRooted(value) || !File.Exists(value))
                throw new LocalError("DÃ©pendance ou entrÃ©e introuvable : " + label + ". Utilisez son chemin absolu.",
                    "Dependency or input not found: " + label + ". Supply its absolute path.");
            return Path.GetFullPath(value);
        }

        internal static string Configured(string name)
        { return Environment.GetEnvironmentVariable(name); }

        internal static string Java()
        {
            string explicitPath = Configured("NITRO_BUILDER_JAVA"), home = Configured("JAVA_HOME");
            return RequiredFile(explicitPath ?? (string.IsNullOrWhiteSpace(home) ? null : Path.Combine(home, "bin", "java.exe")),
                "NITRO_BUILDER_JAVA / JAVA_HOME");
        }

        internal static string ToolIn(string variable, string relative)
        {
            string root = Configured(variable);
            return RequiredFile(string.IsNullOrWhiteSpace(root) ? null : Path.Combine(root, relative), variable + " / " + relative);
        }

        internal static string Execute(string executable, string work, Run run, params string[] arguments)
        { return Execute(executable, work, run, false, arguments); }

        internal static string Execute(string executable, string work, Run run, bool signing, params string[] arguments)
        { return ExecuteTool(executable, work, run, signing, false, null, null, arguments); }

        internal static string ExecuteNative(string executable, string work, Run run, params string[] arguments)
        { return ExecuteTool(executable, work, run, false, true, null, null, arguments); }

        internal static void ExecuteWorker(string executable, string work, Run run, Action<string> onLine,
            IDictionary<string, string> environment, params string[] arguments)
        { ExecuteTool(executable, work, run, true, true, onLine ?? (_ => { }), environment, arguments); }

        internal static void ExecuteLocal(string executable, string work, Run run, IDictionary<string, string> environment,
            params string[] arguments)
        { ExecuteTool(executable, work, run, false, true, _ => { }, environment, arguments); }

        private static string ExecuteTool(string executable, string work, Run run, bool signing, bool native,
            Action<string> onLine, IDictionary<string, string> environment, string[] arguments)
        {
            run.Token.ThrowIfCancellationRequested();
            var start = new ProcessStartInfo(executable, string.Join(" ", arguments.Select(Quote)))
            {
                UseShellExecute = false, CreateNoWindow = true, WorkingDirectory = work,
                RedirectStandardOutput = true, RedirectStandardError = true
            };
            if (onLine != null) start.StandardOutputEncoding = start.StandardErrorEncoding = Encoding.UTF8;
            if (environment != null)
                foreach (var item in environment) start.EnvironmentVariables[item.Key] = item.Value;
            start.EnvironmentVariables["TEMP"] = work;
            start.EnvironmentVariables["TMP"] = work;
            foreach (string key in new[] {"JAVA_TOOL_OPTIONS", "JDK_JAVA_OPTIONS", "_JAVA_OPTIONS", "CLASSPATH",
                "PYTHONHOME", "PYTHONPATH", "GHIDRA_SCRIPT_DIR", "CCC_OVERRIDE_OPTIONS"})
                start.EnvironmentVariables.Remove(key);
            if (native)
                foreach (string key in new[] { "CPATH", "C_INCLUDE_PATH", "CPLUS_INCLUDE_PATH", "OBJC_INCLUDE_PATH",
                    "OBJCPLUS_INCLUDE_PATH", "LIBRARY_PATH", "GCC_EXEC_PREFIX", "COMPILER_PATH", "SDKROOT" })
                    start.EnvironmentVariables.Remove(key);
            if (!signing) { start.EnvironmentVariables.Remove(StorePassword); start.EnvironmentVariables.Remove(KeyPassword); }
            run.Log("TOOL " + Path.GetFileName(executable) + " " + string.Join(" ", arguments.Select(Quote)));
            using (var process = Process.Start(start))
            using (var job = onLine == null ? null : TrackWorker(process, run))
            {
                var transcript = new StringBuilder();
                Action<string> logLine = line =>
                {
                    if (line == null) return;
                    run.Log(line);
                    if (onLine != null) onLine(line);
                    lock (transcript)
                        if (transcript.Length < 65536) transcript.AppendLine(line);
                };
                process.OutputDataReceived += (s, e) => logLine(e.Data);
                process.ErrorDataReceived += (s, e) => logLine(e.Data);
                process.BeginOutputReadLine();
                process.BeginErrorReadLine();
                var elapsed = Stopwatch.StartNew();
                while (!process.WaitForExit(100))
                {
                    if (!run.Token.IsCancellationRequested && (onLine != null || elapsed.Elapsed < TimeSpan.FromMinutes(20))) continue;
                    if (job != null) job.Dispose();
                    else StopTree(process);
                    if (!process.WaitForExit(5000))
                        throw new IOException("Could not stop " + Path.GetFileName(executable));
                    run.Token.ThrowIfCancellationRequested();
                    throw new IOException("Time limit reached: " + Path.GetFileName(executable));
                }
                process.WaitForExit();
                run.Token.ThrowIfCancellationRequested();
                if (process.ExitCode != 0 && transcript.ToString().Contains("Insufficient available memory for this step"))
                    throw new LocalError("Mémoire insuffisante pour cette étape. Fermez des applications puis réessayez. Les dépendances et la clé sont conservées.",
                        "Insufficient memory for this step. Close applications and retry. Dependencies and the signing key are preserved.");
                if (process.ExitCode != 0)
                    throw new LocalError("Ã‰chec de " + Path.GetFileName(executable) + " (" + process.ExitCode + "). Voir le journal.",
                        Path.GetFileName(executable) + " failed (" + process.ExitCode + "). See the log.");
                return transcript.ToString();
            }
        }

        // Closing the job terminates the worker and any compiler or Java processes it started.
        private static SafeFileHandle TrackWorker(Process process, Run run)
        {
            var job = CreateJobObject(IntPtr.Zero, null);
            if (!job.IsInvalid)
            {
                var limits = new JobLimits();
                limits.Basic.Flags = 0x2000; // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
                if (SetInformationJobObject(job, 9, ref limits, (uint)Marshal.SizeOf(typeof(JobLimits))) &&
                    AssignProcessToJobObject(job, process.Handle))
                    return job;
            }
            run.Log("Windows job unavailable, using taskkill for cancellation: " + Marshal.GetLastWin32Error());
            job.Dispose();
            return null;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct BasicJobLimits
        {
            internal long ProcessUserTime, JobUserTime;
            internal uint Flags;
            internal UIntPtr MinimumWorkingSet, MaximumWorkingSet;
            internal uint ActiveProcesses;
            internal UIntPtr Affinity;
            internal uint PriorityClass, SchedulingClass;
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct JobLimits
        {
            internal BasicJobLimits Basic;
            internal ulong ReadOperations, WriteOperations, OtherOperations, ReadBytes, WriteBytes, OtherBytes;
            internal UIntPtr ProcessMemoryLimit, JobMemoryLimit, PeakProcessMemory, PeakJobMemory;
        }

        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern SafeFileHandle CreateJobObject(IntPtr attributes, string name);

        [DllImport("kernel32.dll", SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        private static extern bool SetInformationJobObject(SafeFileHandle job, int type, ref JobLimits data, uint size);

        [DllImport("kernel32.dll", SetLastError = true)]
        [return: MarshalAs(UnmanagedType.Bool)]
        private static extern bool AssignProcessToJobObject(SafeFileHandle job, IntPtr process);

        private static void StopTree(Process process)
        {
            if (process.HasExited) return;
            var command = new ProcessStartInfo(Path.Combine(Environment.SystemDirectory, "taskkill.exe"),
                "/T /F /PID " + process.Id)
            { UseShellExecute = false, CreateNoWindow = true };
            try
            {
                using (var killer = Process.Start(command)) killer.WaitForExit(10000);
            }
            catch (System.ComponentModel.Win32Exception) { }
            try { if (!process.HasExited) process.Kill(); } catch (InvalidOperationException) { }
        }

        private static string Quote(string value)
        {
            var result = new StringBuilder("\"");
            int pending = 0;
            foreach (char c in value)
            {
                if (c == '\\') { pending++; continue; }
                result.Append('\\', c == '"' ? pending * 2 + 1 : pending);
                result.Append(c);
                pending = 0;
            }
            return result.Append('\\', pending * 2).Append('"').ToString();
        }

        internal static string Key(params string[] values)
        { return string.Join("\n", values.Select(value => (value ?? "").Length + ":" + (value ?? ""))); }
    }
}
