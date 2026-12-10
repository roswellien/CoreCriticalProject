using System.IO;

namespace CoreCriticalModStudio.Core;

/// <summary>Preflight checks Mod Studio runs before calling the bridge.</summary>
public static class BlendImport
{
    /// <summary>Shown instead of the bridge's CLI wording when no usable Blender is set.</summary>
    public const string SetBlenderMessage =
        "Set Blender… first: .blend import needs Blender 4.2–5.x.";

    public static bool IsBlendSource(string source) =>
        Path.GetExtension(source).Equals(".blend", StringComparison.OrdinalIgnoreCase);

    /// <summary>True when a .blend import would fail because no usable Blender is set.</summary>
    public static bool RequiresBlender(string source, string? blender) =>
        IsBlendSource(source) && (string.IsNullOrWhiteSpace(blender) || !File.Exists(blender));
}

/// <summary>Status text for an import that ended through OperationCanceledException.</summary>
public static class ImportCancellation
{
    /// <summary>
    /// Only the window's own cancellation token means the user cancelled; when the
    /// bridge deadline expires instead, the status must report the timeout.
    /// </summary>
    public static string Describe(bool userCancelled, TimeSpan bridgeTimeout) =>
        userCancelled
            ? "Import cancelled."
            : $"Import timed out after {(long)bridgeTimeout.TotalMinutes} minutes.";
}
