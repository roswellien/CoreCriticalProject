using System.IO;
using System.Text;
using System.Text.RegularExpressions;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// The folder chosen for a new project already holds one. It has its own type so that the
/// Studio can offer to open that project instead.
/// </summary>
public sealed class ExistingProjectException(string folder) : IOException(
    $"This folder already holds a Studio project: {folder}. "
    + "Choose another folder for the new one.")
{
    public string Folder { get; } = folder;
}

/// <summary>
/// Chooses the folder a new project is created in without touching the disk: the project's own
/// Create makes the folder. A chosen folder that already holds files gets a free child folder
/// named after the project, so a refusal never costs the user what they typed.
/// </summary>
public static class NewProjectFolder
{
    private const int MaxNameLength = 60;
    private const int MaxChildTries = 999;

    // Windows device names are refused even when only the part before a dot has the name. The
    // superscript digits count for com/lpt on newer Windows as well.
    private static readonly HashSet<string> DeviceNames = new(StringComparer.OrdinalIgnoreCase)
    {
        "con", "prn", "aux", "nul", "conin$", "conout$",
        "com0", "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
        "lpt0", "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9",
        "com¹", "com²", "com³", "lpt¹", "lpt²", "lpt³"
    };

    // Path.GetInvalidFileNameChars is smaller on Linux than on Windows, so the characters
    // Windows forbids are listed here too; that keeps SafeName's result the same on both.
    private static readonly char[] WindowsInvalidNameChars =
        ['<', '>', ':', '"', '/', '\\', '|', '?', '*'];

    /// <summary>
    /// Returns the full path of the folder the project should be created in. This never creates,
    /// writes or deletes anything; the project's Create makes the folder.
    /// </summary>
    public static string Choose(string chosenFolder, string projectName, string? installRoot = null)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(chosenFolder);
        // The install folder keeps its own refusal message.
        StudioProject.RequireOutsideInstall(chosenFolder, installRoot);
        // TrimEndingDirectorySeparator keeps a drive root such as D:\ intact.
        var folder = Path.TrimEndingDirectorySeparator(Path.GetFullPath(chosenFolder));
        if (File.Exists(folder))
            throw new IOException($"\"{folder}\" is a file. Choose a folder for the new project.");
        if (!Directory.Exists(folder))
            return folder;
        if (!Directory.EnumerateFileSystemEntries(folder).Any())
            return folder;
        // Studio opens older projects without a studio.json, so every manifest counts.
        foreach (var manifest in new[] { "studio.json", "project.json", "campaign.json" })
        {
            if (File.Exists(Path.Combine(folder, manifest)))
                throw new ExistingProjectException(folder);
        }
        var safeName = SafeName(projectName);
        for (int n = 1; n <= MaxChildTries; n++)
        {
            // The first try has no number; the later ones are " 2", " 3", ...
            var candidate = Path.Combine(folder, n == 1 ? safeName : $"{safeName} {n}");
            // Free means neither a file nor a directory has that path.
            if (!File.Exists(candidate) && !Directory.Exists(candidate))
                return candidate;
        }
        throw new IOException(
            $"Every name for \"{safeName}\" in \"{folder}\" is taken. "
            + "Choose another folder for the new project.");
    }

    /// <summary>
    /// Makes one valid Windows folder name from a project name. The result is the same on
    /// Windows and Linux, and non-Latin letters stay as they are.
    /// </summary>
    public static string SafeName(string projectName)
    {
        ArgumentNullException.ThrowIfNull(projectName);
        var invalid = new HashSet<char>(Path.GetInvalidFileNameChars());
        foreach (var ch in WindowsInvalidNameChars)
            invalid.Add(ch);
        var builder = new StringBuilder(projectName.Length);
        foreach (char ch in projectName)
        {
            // Control characters have no readable glyph, so they become a space as well.
            builder.Append(invalid.Contains(ch) || char.IsControl(ch) ? ' ' : ch);
        }
        // One space stands for every run of white space.
        var name = Regex.Replace(builder.ToString(), @"\s+", " ");
        if (name.Length > MaxNameLength)
        {
            int cut = MaxNameLength;
            // A low surrogate at the cut is the second half of the character before it, so
            // cutting there would split the pair.
            if (char.IsLowSurrogate(name[cut]))
                cut--;
            name = name[..cut];
        }
        // Windows refuses names that start or end with a space or a dot.
        name = name.Trim(' ', '.');
        if (name.Length == 0)
            return "New project";
        // "nul.txt" is refused too, so the part before the first dot must not be a device name;
        // the words are appended to that part, which keeps the rest of the name.
        int dot = name.IndexOf('.');
        var head = (dot < 0 ? name : name[..dot]).Trim();
        if (DeviceNames.Contains(head))
            name = dot < 0 ? head + " project" : head + " project" + name[dot..];
        return name;
    }
}
