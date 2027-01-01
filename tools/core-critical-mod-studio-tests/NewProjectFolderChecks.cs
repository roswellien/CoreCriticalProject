using System.IO;
using CoreCriticalModStudio.Core;

// Checks the folder a new project is created in: NewProjectFolder.Choose only picks a path, and
// MapProject.Create still makes the folder.
internal static class NewProjectFolderChecks
{
    public static void Run(string root)
    {
        var suiteRoot = Path.Combine(root, "new-project-folder-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(suiteRoot);
        // An explicit install root keeps the guard from searching the running app's folder.
        var install = Path.Combine(suiteRoot, "install");
        Directory.CreateDirectory(install);

        // An empty folder is used as it is.
        var empty = Folder(suiteRoot, "empty");
        Require(NewProjectFolder.Choose(empty, "My Map", install) == Path.GetFullPath(empty),
            "An empty folder was not used as it is.");

        // A missing folder is used as it is; Create makes it.
        var missing = Path.Combine(suiteRoot, "missing");
        Require(NewProjectFolder.Choose(missing, "My Map", install) == Path.GetFullPath(missing),
            "A missing folder was not used as it is.");
        Require(!Directory.Exists(missing), "Choose created the missing folder.");

        // A chosen file is refused in plain words.
        var chosenFile = Path.Combine(suiteRoot, "a-file.txt");
        File.WriteAllText(chosenFile, "x");
        RequireThrows<IOException>(() => NewProjectFolder.Choose(chosenFile, "My Map", install),
            "A file was accepted as the project folder.");

        // A non-empty folder gets a child named after the map.
        var occupied = Folder(suiteRoot, "occupied");
        File.WriteAllText(Path.Combine(occupied, "keep.txt"), "keep");
        Require(NewProjectFolder.Choose(occupied, "My Map", install)
                == Path.Combine(Path.GetFullPath(occupied), "My Map"),
            "A non-empty folder did not get a child named after the map.");

        // A child name taken by a folder gets " 2"; a name taken by a file blocks it too.
        Directory.CreateDirectory(Path.Combine(occupied, "My Map"));
        Require(NewProjectFolder.Choose(occupied, "My Map", install)
                == Path.Combine(Path.GetFullPath(occupied), "My Map 2"),
            "A name taken by a folder did not get \" 2\".");
        File.WriteAllText(Path.Combine(occupied, "My Map 2"), "file");
        Require(NewProjectFolder.Choose(occupied, "My Map", install)
                == Path.Combine(Path.GetFullPath(occupied), "My Map 3"),
            "A name taken by a file did not get \" 3\".");

        // A folder that directly holds a project manifest is refused with its message.
        foreach (var manifest in new[] { "studio.json", "project.json", "campaign.json" })
        {
            var projectFolder = Folder(suiteRoot, "project-" + manifest);
            File.WriteAllText(Path.Combine(projectFolder, manifest), "{}");
            var error = RequireThrows<ExistingProjectException>(
                () => NewProjectFolder.Choose(projectFolder, "My Map", install),
                $"A folder holding {manifest} was not refused.");
            Require(error.Folder == Path.GetFullPath(projectFolder) && error.Message.Contains(
                    "already holds a Studio project", StringComparison.Ordinal)
                && error.Message.Contains(
                    Path.GetFullPath(projectFolder), StringComparison.Ordinal),
                $"The {manifest} refusal lost its message: " + error.Message);
        }

        // A path inside the install root is refused with the install message, nothing is written.
        var inside = Path.Combine(install, "sub");
        var installError = RequireThrows<IOException>(
            () => NewProjectFolder.Choose(inside, "My Map", install),
            "A folder inside the install root was not refused.");
        Require(installError.Message.Contains(
                "outside the launcher install", StringComparison.Ordinal),
            "The install refusal lost its message: " + installError.Message);
        Require(!Directory.Exists(inside), "The refused install path was created.");

        // Odd names become one valid folder name.
        var oddName = NewProjectFolder.SafeName("a/b:c*?");
        Require(oddName == "a b c",
            "Invalid characters were not replaced and collapsed: '" + oddName + "'");
        Require(NewProjectFolder.SafeName("..") == "New project",
            "\"..\" did not become the fallback name.");
        Require(NewProjectFolder.SafeName("   ") == "New project",
            "A blank name did not become the fallback name.");
        Require(NewProjectFolder.SafeName("nul") == "nul project",
            "A device name was not allowed as a folder name.");
        var nulName = NewProjectFolder.SafeName("NUL.txt");
        Require(nulName == "NUL project.txt",
            "A device name before a dot was not allowed: '" + nulName + "'");
        Require(NewProjectFolder.SafeName("trailing. ") == "trailing",
            "Trailing spaces and dots were not trimmed.");
        Require(NewProjectFolder.SafeName(new string('a', 200)).Length == 60,
            "A long name was not cut to 60 characters.");
        // An emoji at the cut position is dropped whole, not split into a broken surrogate.
        var withEmoji = new string('a', 59) + "\U0001F600";
        Require(NewProjectFolder.SafeName(withEmoji) == new string('a', 59),
            "An emoji at the cut position was split instead of dropped.");
        Require(NewProjectFolder.SafeName("日本語の地図") == "日本語の地図",
            "Non-Latin letters did not stay as they are.");

        // Choose writes nothing: the chosen folder's entries are the same before and after.
        var before = Directory.GetFileSystemEntries(occupied)
            .Select(Path.GetFileName).OrderBy(name => name, StringComparer.Ordinal).ToArray();
        NewProjectFolder.Choose(occupied, "My Map", install);
        var after = Directory.GetFileSystemEntries(occupied)
            .Select(Path.GetFileName).OrderBy(name => name, StringComparer.Ordinal).ToArray();
        Require(before.SequenceEqual(after), "Choose changed the chosen folder's entries.");

        // A path through a file is refused like any other folder, so the picker opens again.
        var file = Path.Combine(occupied, "in the way.txt");
        File.WriteAllText(file, "text");
        RequireThrows<IOException>(
            () => NewProjectFolder.Choose(Path.Combine(file, "New map"), "My Map", install),
            "A folder inside a file was not refused as a folder problem.");

        // A project really created in the chosen child leaves the existing file's bytes alone.
        var target = Folder(suiteRoot, "create-target");
        var existing = Path.Combine(target, "existing.bin");
        File.WriteAllText(existing, "bytes");
        var existingBytes = File.ReadAllBytes(existing);
        var chosen = NewProjectFolder.Choose(target, "Real Map", install);
        var project = MapProject.Create(
            chosen, MapProject.NewDocument("real_map", "Real Map", "c1"), install);
        Require(project.Folder == Path.GetFullPath(chosen),
            "The project was not created in the chosen child folder.");
        Require(File.Exists(Path.Combine(chosen, "project.json"))
            && File.Exists(Path.Combine(chosen, "studio.json")),
            "The project files are missing in the chosen child folder.");
        Require(existingBytes.SequenceEqual(File.ReadAllBytes(existing)),
            "Creating the project changed the existing file's bytes.");
    }

    private static string Folder(string root, string name)
    {
        var path = Path.Combine(root, name);
        Directory.CreateDirectory(path);
        return path;
    }

    private static void Require(bool condition, string message)
    {
        if (!condition)
            throw new Exception(message);
    }

    private static T RequireThrows<T>(Action action, string message) where T : Exception
    {
        try { action(); }
        catch (T error) { return error; }
        throw new Exception(message);
    }
}
