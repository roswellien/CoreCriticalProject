using System.IO;
using System.Text.Json;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

public sealed record LauncherInputs(
    LauncherSettings Settings, string StockRoot, string RuntimeExecutable);

/// <summary>Reads detached launcher settings and resolves export inputs without writes or migrations.</summary>
public static class LauncherSettingsSnapshot
{
    public static LauncherSettings Load(string dataRoot)
    {
        PackLibrary.RequireOrdinaryPath(dataRoot);
        dataRoot = Path.GetFullPath(dataRoot);
        PackLibrary.RequireOrdinaryPath(dataRoot);
        var path = Path.Combine(dataRoot, "settings.json");
        ExportSource.RequireUnlinkedPath(path);
        LauncherSettings? settings;
        try
        {
            var bytes = File.ReadAllBytes(path);
            // Also reject duplicate keys, so validation and deserialization agree on the selected path.
            JsonFieldWriter.Parse(bytes, "launcher settings");
            var bomOffset = bytes.AsSpan().StartsWith(new byte[] { 0xEF, 0xBB, 0xBF }) ? 3 : 0;
            settings = JsonSerializer.Deserialize<LauncherSettings>(bytes.AsSpan(bomOffset));
        }
        catch (JsonException error)
        {
            throw new InvalidDataException("Launcher settings are malformed.", error);
        }
        if (settings is null || string.IsNullOrWhiteSpace(settings.GamePath))
            throw new InvalidDataException("Launcher settings are missing the game location.");
        settings.ActivePacks = (settings.ActivePacks ?? new())
            .Where(id => !string.IsNullOrWhiteSpace(id))
            .Distinct(StringComparer.Ordinal).ToList();
        return settings;
    }

    public static LauncherInputs Resolve(ModStudioLayout layout, string dataRoot) =>
        Resolve(Load(dataRoot), layout, dataRoot);

    public static LauncherInputs Resolve(LauncherSettings settings, ModStudioLayout layout,
        string dataRoot)
    {
        PackLibrary.RequireOrdinaryPath(dataRoot);
        dataRoot = Path.GetFullPath(dataRoot);
        PackLibrary.RequireOrdinaryPath(dataRoot);
        if (!string.IsNullOrWhiteSpace(settings.PackFolder))
        {
            var packFolder = settings.PackFolder.Trim();
            PackLibrary.RequireOrdinaryPath(packFolder);
            PackLibrary.RequireOrdinaryPath(Path.GetFullPath(packFolder));
        }
        var stock = ResolveStock(settings);

        var runner = new NativeGameRunner(layout.InstallRoot, dataRoot);
        var runtimeRoot = runner.FindRuntimeRoot()
            ?? throw new FileNotFoundException("The bundled MW3-RE runtime is missing.");
        ExportSource.RequireUnlinkedPath(runtimeRoot);
        ExportSource.RequireUnlinkedPath(Path.Combine(runtimeRoot, "runtime.json"));
        var runtime = Mw3ReRuntimeContract.ReadStructure(runtimeRoot).Executable;
        ExportSource.RequireUnlinkedPath(runtime);
        return new LauncherInputs(settings, stock, runtime);
    }

    /// <summary>
    /// The player's original game folder. Showing a map needs only this, not the runtime.
    /// </summary>
    public static string ResolveStock(LauncherSettings settings)
    {
        ArgumentNullException.ThrowIfNull(settings);
        if (!string.IsNullOrWhiteSpace(settings.GamePath))
            PackLibrary.RequireOrdinaryPath(settings.GamePath);
        if (string.IsNullOrWhiteSpace(settings.GamePath)
            || !Path.IsPathFullyQualified(settings.GamePath))
            throw new InvalidDataException("The saved game location must be an absolute path.");
        ExportSource.RequireUnlinkedPath(settings.GamePath);
        var supplied = Path.GetFullPath(settings.GamePath);
        PackLibrary.RequireOrdinaryPath(supplied);
        var directory = File.Exists(supplied) ? Path.GetDirectoryName(supplied)! : supplied;
        ExportSource.RequireUnlinkedPath(directory);
        // Validate hashes the executable: reject its links before that first read.
        var executable = GameValidator.FindExecutableInDirectory(directory);
        if (executable is not null) ExportSource.RequireUnlinkedPath(executable);
        var validation = GameValidator.Validate(supplied);
        if (!validation.IsValid) throw new InvalidDataException(validation.StatusMessage);
        var stock = Path.TrimEndingDirectorySeparator(Path.GetFullPath(validation.GameDirectory));
        ExportSource.RequireUnlinkedPath(stock);
        ExportSource.RequireUnlinkedPath(validation.ExecutablePath);
        return stock;
    }
}
