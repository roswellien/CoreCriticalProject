using System.IO;
using System.Text;
using System.Text.Json;
using System.Text.Json.Nodes;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// Per-machine Mod Studio settings, stored under the launcher's per-user data root and never
/// inside a project folder: a shared project's studio.json could name any program, and import
/// would run it, so the programs Studio starts are per-computer choices kept in this file.
/// </summary>
public sealed class ModStudioSettings
{
    private static readonly JsonSerializerOptions SaveOptions = new() { WriteIndented = true };

    /// <summary>Default per-computer location of the settings file.</summary>
    public static string DefaultFilePath =>
        Path.Combine(LauncherPaths.DataRoot, "ModStudio", "settings.json");

    private const string BlenderField = "blender";
    private const string Mech3AxField = "mech3ax";
    private const string WorkFolderField = "work_folder";
    private const string SetupSeenField = "setup_seen";

    private string? blender;
    private string? mech3Ax;
    private string? workFolder;
    private int setupSeen;
    private readonly HashSet<string> changedFields = new(StringComparer.Ordinal);

    public string FilePath { get; }

    /// <summary>The absolute Blender executable path, or null when none is set.</summary>
    public string? Blender
    {
        get => blender;
        set
        {
            // Only a full path may be stored: "C:blender.exe" and "\blender.exe" are rooted
            // but resolve against the working drive, so they could name a different program.
            if (value is not null && !Path.IsPathFullyQualified(value))
                throw new ArgumentException("Blender must be a full path.", nameof(value));
            blender = value;
            changedFields.Add(BlenderField);
        }
    }

    /// <summary>
    /// The absolute folder of the Mech3AX converters that read and write the game's files, or
    /// null when none is set.
    /// </summary>
    public string? Mech3Ax
    {
        get => mech3Ax;
        set
        {
            if (value is not null && !Path.IsPathFullyQualified(value))
                throw new ArgumentException("Mech3AX must be a full path.", nameof(value));
            mech3Ax = value;
            changedFields.Add(Mech3AxField);
        }
    }

    /// <summary>
    /// The absolute work folder that holds every new project, or null when none is set.
    /// </summary>
    public string? WorkFolder
    {
        get => workFolder;
        set
        {
            if (value is not null && !Path.IsPathFullyQualified(value))
                throw new ArgumentException("The work folder must be a full path.", nameof(value));
            workFolder = value;
            changedFields.Add(WorkFolderField);
        }
    }

    /// <summary>
    /// The newest setup page that was finished or skipped (1 is the work-folder page), or 0
    /// when none was, so people who saw an earlier page still get the later ones.
    /// </summary>
    public int SetupSeen
    {
        get => setupSeen;
        set
        {
            if (value < 0)
                throw new ArgumentOutOfRangeException(
                    nameof(value), "The setup page number must not be negative.");
            setupSeen = value;
            changedFields.Add(SetupSeenField);
        }
    }

    /// <summary>
    /// Why the settings file could not be read, or null when it loaded cleanly. A missing
    /// file is not a problem: it just means that nothing is set yet.
    /// </summary>
    public string? LoadProblem { get; private set; }

    /// <summary>
    /// Where an unreadable settings file was copied before the first write, or null when the
    /// file could be read. The copy keeps the original bytes instead of silently replacing
    /// them, and <see cref="LoadProblem"/> says so.
    /// </summary>
    public string? UnreadableBackupPath { get; private set; }

    public ModStudioSettings() : this(DefaultFilePath)
    {
    }

    // Checks pass their own temp file so they never touch the real per-computer settings.
    public ModStudioSettings(string filePath)
    {
        FilePath = Path.GetFullPath(filePath);
        Load();
    }

    private void Load()
    {
        if (!File.Exists(FilePath)) return;
        try
        {
            var model = ReadFile();
            // One bad value must not lose the others, so each is read on its own.
            var problems = new List<string>();
            blender = ReadPath(model, BlenderField, problems);
            mech3Ax = ReadPath(model, Mech3AxField, problems);
            workFolder = ReadPath(model, WorkFolderField, problems);
            setupSeen = ReadWholeNumber(model, SetupSeenField);
            if (problems.Count > 0)
                LoadProblem = $"{FilePath} could not be read: {string.Join(" ", problems)}";
        }
        catch (Exception error)
        {
            // A locked, missing or malformed settings file must never stop Mod Studio; it
            // only means no tools are configured yet.
            LoadProblem = $"{FilePath} could not be read: {error.Message}";
        }
    }

    private JsonObject ReadFile() =>
        JsonNode.Parse(File.ReadAllText(FilePath)) as JsonObject
        ?? throw new InvalidDataException("settings.json must contain a JSON object.");

    private static string? ReadPath(JsonObject model, string field, List<string> problems)
    {
        var stored = model[field];
        if (stored is null) return null;
        if (stored is JsonValue value && value.TryGetValue<string>(out var path)
            && Path.IsPathFullyQualified(path))
            return path;
        problems.Add($"settings.json \"{field}\" must be a full path or null.");
        return null;
    }

    // A missing or wrong value reads as 0: the setup pages were not finished yet.
    private static int ReadWholeNumber(JsonObject model, string field)
    {
        if (model[field] is JsonValue value
            && value.TryGetValue<int>(out var number)
            && number >= 0)
            return number;
        return 0;
    }

    public void Save()
    {
        // Each section holds its own copy of the settings. Writing only what this copy changed,
        // over the file as it is now, keeps the other sections' values and unknown fields.
        JsonObject model;
        try { model = File.Exists(FilePath) ? ReadFile() : []; }
        catch (Exception error) when (error is JsonException or InvalidDataException)
        {
            // A damaged file is kept as a copy before anything is written. Without the copy
            // nothing is saved. A file that is only locked isn't damaged, so that error ends the
            // save too, or the good values in it would be lost.
            model = [];
            KeepUnreadableCopy(error);
        }
        if (changedFields.Contains(BlenderField)) model[BlenderField] = blender;
        if (changedFields.Contains(Mech3AxField)) model[Mech3AxField] = mech3Ax;
        if (changedFields.Contains(WorkFolderField)) model[WorkFolderField] = workFolder;
        if (changedFields.Contains(SetupSeenField)) model[SetupSeenField] = setupSeen;
        var bytes = Encoding.UTF8.GetBytes(model.ToJsonString(SaveOptions) + "\n");
        Directory.CreateDirectory(Path.GetDirectoryName(FilePath)!);
        var temporary = FilePath + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try
        {
            File.WriteAllBytes(temporary, bytes);
            if (File.Exists(FilePath)) File.Replace(temporary, FilePath, null);
            else File.Move(temporary, FilePath);
        }
        finally
        {
            if (File.Exists(temporary)) File.Delete(temporary);
        }
        // Only a save that reached this line forgets the changed values. A failed save keeps
        // them, so the next save writes them again instead of losing the change.
        changedFields.Clear();
    }

    private void KeepUnreadableCopy(Exception error)
    {
        var backup = FilePath + ".unreadable-"
            + DateTimeOffset.UtcNow.ToString("yyyyMMdd-HHmmss-fff");
        File.Copy(FilePath, backup, overwrite: false);
        UnreadableBackupPath = backup;
        LoadProblem = $"{FilePath} could not be read, so the original was kept as "
            + $"{backup} before the first write. {error.Message}";
    }
}
