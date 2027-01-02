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
    // Windows forbids are listed here too; that keeps the results the same on both.
    private static readonly char[] WindowsInvalidNameChars =
        ['<', '>', ':', '"', '/', '\\', '|', '?', '*'];

    private static readonly HashSet<char> InvalidNameChars = BuildInvalidNameChars();

    private static HashSet<char> BuildInvalidNameChars()
    {
        var invalid = new HashSet<char>(Path.GetInvalidFileNameChars());
        foreach (var ch in WindowsInvalidNameChars)
            invalid.Add(ch);
        return invalid;
    }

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
        var builder = new StringBuilder(projectName.Length);
        foreach (char ch in projectName)
        {
            // Control characters have no readable glyph, so they become a space as well.
            builder.Append(InvalidNameChars.Contains(ch) || char.IsControl(ch) ? ' ' : ch);
        }
        // One space stands for every run of white space.
        var name = Regex.Replace(builder.ToString(), @"\s+", " ");
        // Windows refuses names that start or end with a space or a dot, so decide on the
        // trimmed name: ".con" would otherwise become the reserved "con".
        name = name.Trim(' ', '.');
        // "nul.txt" is refused too, so the part before the first dot must not be a device
        // name; the words are appended to that part, which keeps the rest of the name. This
        // runs before the length cut, so the appended words can't push the name past the
        // limit.
        int dot = name.IndexOf('.');
        var head = (dot < 0 ? name : name[..dot]).Trim();
        if (DeviceNames.Contains(head))
            name = dot < 0 ? head + " project" : head + " project" + name[dot..];
        if (name.Length > MaxNameLength)
        {
            int cut = MaxNameLength;
            // A low surrogate at the cut is the second half of the character before it, so
            // cutting there would split the pair.
            if (char.IsLowSurrogate(name[cut]))
                cut--;
            name = name[..cut].TrimEnd(' ', '.');
        }
        if (name.Length == 0)
            return "New project";
        return name;
    }

    /// <summary>
    /// True for a Windows device name such as CON, NUL or com¹, also when the name only has it
    /// before a dot, like "con.txt". One test shared by every name check in the Studio.
    /// </summary>
    public static bool IsDeviceName(string name)
    {
        ArgumentNullException.ThrowIfNull(name);
        int dot = name.IndexOf('.');
        var head = (dot < 0 ? name : name[..dot]).Trim();
        return DeviceNames.Contains(head);
    }

    /// <summary>
    /// Why a typed project name can't become the new folder's name, or null when it can. Every
    /// name <see cref="SafeName"/> returns is accepted, so the typed name and the picker's name
    /// agree.
    /// </summary>
    public static string? CheckName(string? name)
    {
        if (string.IsNullOrWhiteSpace(name))
            return "Type a name for the project.";
        if (name.Length > MaxNameLength)
            return $"The name is more than {MaxNameLength} characters long, because the files "
                + "inside the project need the rest of Windows' path limit. Shorten the name.";
        foreach (char ch in name)
        {
            if (ch is '\u2028' or '\u2029')
                return "The name has a line separator character that Windows forbids in a "
                    + "folder name. Remove it.";
            if (char.IsControl(ch))
                return "The name has a character that can't be seen, such as a tab. Remove it.";
            if (InvalidNameChars.Contains(ch))
                return $"The name has \"{ch}\", which Windows forbids in a folder name. "
                    + "Remove it.";
        }
        if (name[0] == ' ')
            return "The name can't start with a space. Remove it.";
        if (name[name.Length - 1] == ' ')
            return "The name can't end with a space, because Windows drops it. Remove it.";
        if (name[name.Length - 1] == '.')
            return "The name can't end with a dot, because Windows drops it. Remove it.";
        if (IsDeviceName(name))
            return $"\"{name}\" is a reserved Windows device name. Choose another name.";
        return null;
    }

    /// <summary>
    /// The next free name in <paramref name="parent"/> for a project called
    /// <paramref name="name"/>: the name itself, then " 2", " 3", ... The result is never longer
    /// than 60 characters and never names an existing file or folder there, whatever the letter
    /// case.
    /// </summary>
    public static string NextFreeName(string parent, string name)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(parent);
        ArgumentNullException.ThrowIfNull(name);
        var baseName = SafeName(name);
        for (int n = 1; n <= MaxChildTries; n++)
        {
            var candidate = CandidateFor(baseName, n);
            if (!NameExists(parent, candidate))
                return candidate;
        }
        throw new IOException(
            $"Every name for \"{baseName}\" in \"{parent}\" is taken. "
            + "Choose another folder for the new project.");

        static string CandidateFor(string baseName, int number)
        {
            var suffix = number == 1 ? "" : " " + number;
            var maxBase = MaxNameLength - suffix.Length;
            var cut = baseName.Length > maxBase ? maxBase : baseName.Length;
            // A low surrogate at the cut is the second half of the character before it, so
            // cutting there would split the pair.
            if (cut < baseName.Length && char.IsLowSurrogate(baseName[cut]))
                cut--;
            // Windows drops a trailing space or dot, so the cut must not leave one behind.
            return baseName[..cut].TrimEnd(' ', '.') + suffix;
        }
    }

    /// <summary>
    /// Shortens a button label to at most <paramref name="max"/> characters, without
    /// splitting a surrogate pair and ending with an ellipsis when it was shortened.
    /// </summary>
    internal static string TrimLabel(string label, int max)
    {
        if (label.Length <= max) return label;
        var cut = max - 1;
        if (cut > 0 && char.IsLowSurrogate(label[cut]))
            cut--;
        return label[..cut] + "…";
    }

    /// <summary>
    /// True when a file or folder with this name exists in the parent, whatever the letter
    /// case. One test shared by <see cref="NextFreeName"/> and the name windows, so a taken
    /// name is seen the same way while typing and when the folder is made.
    /// </summary>
    public static bool NameExists(string parent, string name)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(parent);
        ArgumentNullException.ThrowIfNull(name);
        if (!Directory.Exists(parent))
            return false;
        foreach (var entry in Directory.EnumerateFileSystemEntries(parent))
        {
            var entryName = Path.GetFileName(entry);
            if (string.Equals(entryName, name, StringComparison.OrdinalIgnoreCase))
                return true;
        }
        return false;
    }
}
