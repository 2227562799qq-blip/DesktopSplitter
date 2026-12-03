using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
using System.Threading;

namespace DesktopSplitter.Services;

public sealed class CompositorNotFoundException : Exception
{
    public CompositorNotFoundException(string message) : base(message) { }
}

/// <summary>
/// Locates, starts and stops dscomp.exe. Shutdown is signalled through the named
/// event from shared/DeskSplitProtocol.h.
/// </summary>
public static class CompositorLauncher
{
    public const string ExecutableName = "dscomp.exe";

    private static string LogPath => Path.Combine(
        Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "DesktopSplitter", "compositor.log");

    internal static void ReportStartupLog(IProgress<string> log)
    {
        try
        {
            using var stream = new FileStream(LogPath, FileMode.Open, FileAccess.Read, FileShare.ReadWrite);
            using var reader = new StreamReader(stream);
            log.Report($"合成器启动日志：{LogPath}");
            foreach (string line in reader.ReadToEnd().Split('\n', StringSplitOptions.RemoveEmptyEntries).TakeLast(24))
                log.Report($"  dscomp {line.TrimEnd('\r')}");
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }

    /// <summary>DESKSPLIT_COMPOSITOR_STOP_EVENT</summary>
    public const string StopEventName = @"Global\DeskSplitCompositorStop";

    /// <summary>
    /// The compositor signals this after its FIRST successful specialized scan-out. This — not
    /// WinRT UsageKind, which Windows reports unreliably — is the authoritative "hiding actually
    /// works" signal.
    /// </summary>
    public const string SpecializedLiveEventName = @"Global\DeskSplitSpecializedLive";

    internal static string ContentLiveEventName(int pid) => $@"Local\DeskSplitContentLive.{pid}";

    [DllImport("kernel32.dll", ExactSpelling = true, CharSet = CharSet.Unicode)]
    private static extern SafeWaitHandle OpenEventW(uint access, bool inheritHandle, string name);

    private sealed class WaitOnlyEvent : WaitHandle
    {
        public WaitOnlyEvent(SafeWaitHandle handle) => SafeWaitHandle = handle;
    }

    internal static WaitHandle? OpenForWait(string name)
    {
        const uint Synchronize = 0x00100000;
        SafeWaitHandle handle = OpenEventW(Synchronize, false, name);
        if (!handle.IsInvalid) return new WaitOnlyEvent(handle);
        handle.Dispose();
        return null;
    }

    /// <summary>Command-line switch that forces the specialized presenter for one run.</summary>
    public const string SpecializedArgument = "--specialized";

    /// <summary>
    /// Tells the compositor to keep polling until the target becomes specialized, then acquire —
    /// falling back to the window path if the wait expires. This is what lets the compositor be
    /// already waiting when the user flips Windows' "Remove display from desktop" toggle, so the
    /// panel is never left black with nothing drawing to it.
    /// </summary>
    public const string WaitForTargetArgument = "--wait-for-target";

    /// <summary>Acquired but no first frame within N seconds -> clean release and exit 20.</summary>
    public const string FrameDeadlineArgument = "--frame-deadline";

    /// <summary>Seconds the compositor waits for the display to become specialized.</summary>
    public const int WaitForTargetSeconds = 90;

    /// <summary>Seconds the compositor allows between acquisition and the first frame.</summary>
    public const int FrameDeadlineSeconds = 10;

    /// <summary>Outcome of waiting for the compositor to confirm specialized presentation.</summary>
    public enum SpecializedWait
    {
        /// <summary>The compositor scanned out through the specialized path.</summary>
        Live,

        /// <summary>The compositor exited before confirming.</summary>
        CompositorExited,

        /// <summary>Nothing was signalled inside the deadline.</summary>
        TimedOut,
    }

    /// <summary>
    /// The compositor MSBuild project outputs to compositor\build\x64\{Configuration}\dscomp.exe.
    /// Release is preferred; Debug is accepted so a dev build still launches.
    /// </summary>
    private static readonly string[] BuildConfigurations = { "Release", "Debug" };

    private const string CompositorOutputRoot = "compositor";

    private static readonly string[] RelativeProbes = BuildProbes();

    private static string[] BuildProbes()
    {
        var probes = new List<string>
        {
            ExecutableName,   // next to the app (deployed layout) — always tried first
        };

        // Walk up from the app's output directory to the repo root, checking both configurations.
        for (int up = 0; up <= 5; up++)
        {
            string prefix = string.Concat(Enumerable.Repeat(".." + Path.DirectorySeparatorChar, up));
            foreach (string configuration in BuildConfigurations)
                probes.Add(Path.Combine(prefix + CompositorOutputRoot, "build", "x64", configuration, ExecutableName));
        }
        return probes.ToArray();
    }

    /// <summary>
    /// The path shown to the user when the compositor cannot be located: the Release output
    /// under whichever ancestor directory actually contains a <c>compositor</c> folder, or —
    /// if there is none — the repo-root position implied by the standard
    /// <c>app\bin\{Configuration}\{tfm}</c> output layout.
    /// </summary>
    public static string ExpectedPath
    {
        get
        {
            var dir = new DirectoryInfo(BaseDirectory);
            for (int up = 0; up <= 5 && dir is not null; up++, dir = dir.Parent)
            {
                string candidate = Path.Combine(dir.FullName, CompositorOutputRoot);
                if (Directory.Exists(candidate))
                    return Path.Combine(candidate, "build", "x64", "Release", ExecutableName);
            }

            return Path.GetFullPath(Path.Combine(
                BaseDirectory, "..", "..", "..", "..", CompositorOutputRoot, "build", "x64", "Release", ExecutableName));
        }
    }

    private static string BaseDirectory => AppContext.BaseDirectory;

    public static bool TryFindExecutable(out string path)
    {
        foreach (string probe in RelativeProbes)
        {
            string candidate = Path.GetFullPath(Path.Combine(BaseDirectory, probe));
            if (File.Exists(candidate))
            {
                path = candidate;
                return true;
            }
        }
        path = string.Empty;
        return false;
    }

    public static bool IsRunning() => GetRunningProcesses().Length > 0;

    public static Process[] GetRunningProcesses()
    {
        try
        {
            return Process.GetProcessesByName(Path.GetFileNameWithoutExtension(ExecutableName));
        }
        catch
        {
            return Array.Empty<Process>();
        }
    }

    /// <summary>
    /// Waits for the compositor to signal <see cref="SpecializedLiveEventName"/>, while watching
    /// for it dying first.
    /// </summary>
    public static SpecializedWait WaitForSpecializedLive(
        Process compositor, TimeSpan timeout, CancellationToken ct, Action<string>? log = null)
    {
        var clock = Stopwatch.StartNew();
        WaitHandle? live = null;
        try
        {
            while (clock.Elapsed < timeout)
            {
                ct.ThrowIfCancellationRequested();
                if (compositor.HasExited)
                {
                    log?.Invoke($"合成器在确认专用化输出之前退出，退出代码 {compositor.ExitCode}。");
                    return SpecializedWait.CompositorExited;
                }
                live ??= OpenForWait(SpecializedLiveEventName);
                if (live?.WaitOne(0) == true) return SpecializedWait.Live;
                ct.WaitHandle.WaitOne(100);
            }
            return SpecializedWait.TimedOut;
        }
        finally
        {
            live?.Dispose();
        }
    }

    /// <summary>Starts the compositor. Throws <see cref="CompositorNotFoundException"/> if missing.</summary>
    public static Process Start(params string[] arguments)
    {
        if (!TryFindExecutable(out string exe))
        {
            throw new CompositorNotFoundException(
                $"找不到合成器。请构建它，并把 {ExecutableName} 放到：{Environment.NewLine}" +
                $"    {ExpectedPath}{Environment.NewLine}" +
                $"（或放到 {BaseDirectory} 中 DesktopSplitter.exe 的旁边）。");
        }

        var psi = new ProcessStartInfo
        {
            FileName = exe,
            WorkingDirectory = Path.GetDirectoryName(exe) ?? BaseDirectory,
            UseShellExecute = false,
            CreateNoWindow = true,
        };
        psi.ArgumentList.Add("--config");
        psi.ArgumentList.Add(ApplyService.ConfigPath);
        foreach (string argument in arguments) psi.ArgumentList.Add(argument);
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(LogPath)!);
            psi.ArgumentList.Add("--log-file");
            psi.ArgumentList.Add(LogPath);
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }

        Process? p = Process.Start(psi);
        if (p is null)
            throw new CompositorNotFoundException($"无法启动“{exe}”。");
        return p;
    }

    /// <summary>Signals the stop event. Returns false when no compositor was listening.</summary>
    public static bool SignalStop()
    {
        try
        {
            if (EventWaitHandle.TryOpenExisting(StopEventName, out EventWaitHandle? handle) && handle is not null)
            {
                using (handle) { handle.Set(); }
                return true;
            }
        }
        catch (UnauthorizedAccessException)
        {
            // The event exists but this token cannot open it for modify access.
            return false;
        }
        catch (WaitHandleCannotBeOpenedException)
        {
            return false;
        }
        return false;
    }

    /// <summary>
    /// Signals the stop event and waits for every dscomp.exe to exit.
    /// Returns true if all processes are gone by the deadline.
    /// </summary>
    public static bool StopAndWait(TimeSpan timeout, Action<string>? log = null)
    {
        Process[] running = GetRunningProcesses();
        if (running.Length == 0)
        {
            log?.Invoke("合成器未在运行。");
            SignalStop();   // harmless; clears a stale signal state for the next run
            return true;
        }

        bool signalled = SignalStop();
        log?.Invoke(signalled
            ? $"已发送 {StopEventName} 信号；等待合成器退出。"
            : $"无法打开 {StopEventName}；改用 WM_CLOSE。");

        if (!signalled)
        {
            foreach (Process p in running)
            {
                try { p.CloseMainWindow(); } catch { /* best effort */ }
            }
        }

        DateTime deadline = DateTime.UtcNow + timeout;
        foreach (Process p in running)
        {
            try
            {
                int remaining = (int)Math.Max(0, (deadline - DateTime.UtcNow).TotalMilliseconds);
                if (!p.WaitForExit(remaining))
                {
                    log?.Invoke($"合成器（pid {p.Id}）未在超时时间内退出——正在终止它。");
                    try { p.Kill(entireProcessTree: true); p.WaitForExit(3000); } catch { /* best effort */ }
                }
            }
            catch (InvalidOperationException) { /* already gone */ }
            finally { p.Dispose(); }
        }

        return GetRunningProcesses().Length == 0;
    }
}
