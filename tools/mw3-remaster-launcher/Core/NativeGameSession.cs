using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Management;
using System.Runtime.InteropServices;

namespace MW3RemasterLauncher.Core;

/// <summary>
/// Waits for a native session, including Windows restart children. The caller owns the first
/// process; this observer owns and disposes every replacement handle it opens, never the game.
/// </summary>
public static class NativeGameSession
{
    // runtime/mw3-re/src/frontend/sdl/log_start.h: kStartedAgainExit.
    public const int StartedAgainExitCode = 93;

    public static async Task<int> WaitForCompletionAsync(Process initial, Action<string> log,
        Action<Process>? onRestart = null, Action? onRestartNotFound = null,
        Func<Task>? onProcessExited = null)
    {
        var executable = InitialExecutable(initial);
        var arguments = initial.StartInfo.ArgumentList.ToArray();
        var writeDirectory = ArgumentValue(arguments, "--write-dir");
        var readyFile = ArgumentValue(arguments, "--ready-file");
        var current = initial;
        try
        {
            while (true)
            {
                // Keep the kernel handle through discovery: Windows cannot reuse the parent's
                // PID while it is held. A matching parent thus identifies this actual session.
                _ = current.Handle;
                var exit = await WaitForProcessExitAsync(current).ConfigureAwait(false);
                // Stop and join per-process observers before discovery or handle disposal.
                if (onProcessExited != null) await onProcessExited().ConfigureAwait(false);
                if (exit != StartedAgainExitCode)
                {
                    // Drain the original readers only after the whole session ends. A console
                    // restart can retain its parent's output pipe; draining on exit 93 would
                    // wait for that child to close before we could even discover it.
                    await GameRunner.WaitForCompletionAsync(initial).ConfigureAwait(false);
                    return exit;
                }

                log($"MW3-RE PID {current.Id} started again (exit {StartedAgainExitCode}); looking for its replacement.");
                var replacement = await Task.Run(() => FindReplacement(current, executable,
                    writeDirectory, readyFile, log)).ConfigureAwait(false);
                if (replacement == null)
                {
                    // An unverified child may still own the original output pipes. Skip the
                    // reader drain here so quiet close cannot hang on that child's lifetime.
                    var discovery = string.IsNullOrEmpty(writeDirectory) ? "" : " within 5 seconds";
                    log($"MW3-RE restart replacement was not found{discovery}; closing the session normally.");
                    onRestartNotFound?.Invoke();
                    return 0;
                }

                if (current != initial) current.Dispose();
                current = replacement;
                log($"Following restarted MW3-RE PID {current.Id}.");
                onRestart?.Invoke(current);
            }
        }
        finally
        {
            try
            {
                if (onProcessExited != null) await onProcessExited().ConfigureAwait(false);
            }
            finally { if (current != initial) current.Dispose(); }
        }
    }

    private static string InitialExecutable(Process initial)
    {
        try
        {
            if (initial.MainModule?.FileName is string executable) return Path.GetFullPath(executable);
        }
        catch (Exception error) when (error is InvalidOperationException or Win32Exception or
            NotSupportedException or UnauthorizedAccessException)
        {
            // A fast exit or restricted module query can leave only the original launch path.
        }
        return Path.GetFullPath(initial.StartInfo.FileName);
    }

    private static async Task<int> WaitForProcessExitAsync(Process process)
    {
        var exited = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        void OnExit(object? sender, EventArgs args) => exited.TrySetResult();
        process.Exited += OnExit;
        try
        {
            process.EnableRaisingEvents = true;
            if (!process.HasExited) await exited.Task.ConfigureAwait(false);
            return process.ExitCode;
        }
        finally { process.Exited -= OnExit; }
    }

    private static Process? FindReplacement(Process parent, string executable, string? writeDirectory,
        string? readyFile, Action<string> log)
    {
        // A write directory is mandatory even for external modular profiles, which have no
        // ready file. Bundled runs additionally require their unique session's ready-file path.
        if (string.IsNullOrEmpty(writeDirectory))
        {
            log("Cannot identify a restart safely: this launch has no --write-dir.");
            return null;
        }
        var clock = Stopwatch.StartNew();
        string? lastFailure = null;
        while (clock.Elapsed < TimeSpan.FromSeconds(5))
        {
            try
            {
                using var search = new ManagementObjectSearcher(new ManagementScope("root\\CIMV2"),
                    new ObjectQuery($"SELECT ProcessId, CommandLine FROM Win32_Process WHERE ParentProcessId = {parent.Id}"),
                    new System.Management.EnumerationOptions { ReturnImmediately = true, Timeout = TimeSpan.FromSeconds(1) });
                using var children = search.Get();
                foreach (ManagementObject child in children)
                {
                    using (child)
                    {
                        Process? candidate = null;
                        try
                        {
                            var commandLine = child["CommandLine"] as string;
                            if (string.IsNullOrEmpty(commandLine)) continue;
                            var arguments = SplitCommandLine(commandLine);
                            if (!SamePath(ArgumentValue(arguments, "--write-dir"), writeDirectory) ||
                                (readyFile != null && !SamePath(ArgumentValue(arguments, "--ready-file"), readyFile)))
                                continue;

                            candidate = Process.GetProcessById(checked((int)(uint)child["ProcessId"]));
                            _ = candidate.Handle;
                            // Recheck the live handle, not just a possibly stale WMI row. Creation
                            // inside the parent's lifetime also rejects a reused child PID.
                            var started = candidate.StartTime.ToUniversalTime();
                            if (started >= parent.StartTime.ToUniversalTime() &&
                                started <= parent.ExitTime.ToUniversalTime() &&
                                SamePath(candidate.MainModule?.FileName, executable))
                            {
                                var found = candidate;
                                candidate = null;
                                return found;
                            }
                        }
                        catch (Exception error) when (error is ArgumentException or InvalidOperationException or
                            Win32Exception or NotSupportedException or UnauthorizedAccessException or ManagementException)
                        {
                            lastFailure = error.Message; // It may have closed while being inspected.
                        }
                        finally { candidate?.Dispose(); }
                    }
                }
            }
            catch (Exception error) when (error is ManagementException or COMException or UnauthorizedAccessException or
                Win32Exception)
            {
                lastFailure = error.Message;
            }
            Thread.Sleep(100);
        }
        if (lastFailure != null) log("Restart discovery could not inspect a replacement: " + lastFailure);
        return null;
    }

    /// <summary>
    /// The ids of MW3-RE games still running on a save folder inside <paramref name="profilesRoot"/>,
    /// whoever started them. PLAY checks this so a second game never starts beside one the launcher
    /// lost track of, for example after a restart it could not follow (playtest, 2026-12-04: two
    /// copies of the game running side by side). Content reports are quick and not games: left out.
    /// </summary>
    public static IReadOnlyList<int> RunningGames(string profilesRoot)
    {
        var root = Path.TrimEndingDirectorySeparator(Path.GetFullPath(profilesRoot)) + Path.DirectorySeparatorChar;
        var found = new List<int>();
        using var search = new ManagementObjectSearcher(new ManagementScope("root\\CIMV2"),
            new ObjectQuery("SELECT ProcessId, CommandLine FROM Win32_Process WHERE CommandLine LIKE '%--write-dir%'"),
            new System.Management.EnumerationOptions { ReturnImmediately = true, Timeout = TimeSpan.FromSeconds(5) });
        using var processes = search.Get();
        foreach (ManagementObject process in processes)
        {
            using (process)
            {
                // Any program's command line may hold --write-dir: one that can't be read or split is not a game.
                try
                {
                    if (process["ProcessId"] is not uint rawId || process["CommandLine"] is not string commandLine) continue;
                    var id = checked((int)rawId);
                    if (id == Environment.ProcessId) continue;
                    var arguments = SplitCommandLine(commandLine);
                    if (arguments.Contains("--content-report")) continue;
                    var writeDirectory = ArgumentValue(arguments, "--write-dir");
                    if (writeDirectory == null || !Path.IsPathFullyQualified(writeDirectory)) continue;
                    var insideProfiles = (Path.TrimEndingDirectorySeparator(Path.GetFullPath(writeDirectory)) +
                        Path.DirectorySeparatorChar).StartsWith(root, StringComparison.OrdinalIgnoreCase);
                    if (insideProfiles) found.Add(id);
                }
                catch (Exception error) when (error is Win32Exception or ArgumentException or NotSupportedException or
                    IOException or OverflowException or ManagementException)
                {
                    // Skipped: it may have closed while being read, or its arguments are not a path.
                }
            }
        }
        return found;
    }

    private static string? ArgumentValue(IReadOnlyList<string> arguments, string option)
    {
        // Match complete Windows arguments, not substrings of another path or flag value.
        string? value = null;
        for (var index = 0; index + 1 < arguments.Count; index++)
            if (arguments[index] == option) value = arguments[index + 1];
        return value;
    }

    private static bool SamePath(string? actual, string expected)
    {
        try
        {
            return actual != null && Path.IsPathFullyQualified(actual) &&
                string.Equals(Path.GetFullPath(actual), Path.GetFullPath(expected), StringComparison.OrdinalIgnoreCase);
        }
        catch (Exception error) when (error is ArgumentException or NotSupportedException or IOException)
        {
            return false;
        }
    }

    private static string[] SplitCommandLine(string commandLine)
    {
        var pointer = CommandLineToArgvW(commandLine, out var count);
        if (pointer == IntPtr.Zero) throw new Win32Exception(Marshal.GetLastWin32Error());
        try
        {
            var arguments = new string[count];
            for (var index = 0; index < count; index++)
                arguments[index] = Marshal.PtrToStringUni(Marshal.ReadIntPtr(pointer, index * IntPtr.Size))!;
            return arguments;
        }
        finally { LocalFree(pointer); }
    }

    [DllImport("shell32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
    private static extern IntPtr CommandLineToArgvW(string commandLine, out int count);

    [DllImport("kernel32.dll")]
    private static extern IntPtr LocalFree(IntPtr memory);
}
