using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.Json.Nodes;
using Microsoft.Win32;
using Microsoft.Win32.SafeHandles;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

/// <summary>The kind of drive a work folder can sit on.</summary>
public enum WorkFolderDriveKind
{
    Fixed,
    Removable,
    Network,
    CdRom,
    RamDisk,
    Unknown
}

/// <summary>One drive as the work-folder rules see it: root, format, free space and kind.</summary>
public sealed record WorkFolderDrive(
    string Root, string? Format, long? FreeSpaceBytes, WorkFolderDriveKind Kind);

/// <summary>
/// Everything the work-folder rules read from the computer, so the checks can pass a made-up
/// context and never touch the real drives, registry, known folders, game folders or saved
/// settings. <see cref="Real"/> builds the context of the real computer.
/// </summary>
public sealed record WorkFolderContext
{
    /// <summary>The user's Documents folder, or null when it can't be read.</summary>
    public string? DocumentsFolder { get; init; }

    /// <summary>The user's profile folder, or null when it can't be read.</summary>
    public string? UserProfileFolder { get; init; }

    /// <summary>Every OneDrive folder recorded in the registry.</summary>
    public IReadOnlyList<string> OneDriveFolders { get; init; } = [];

    /// <summary>The drives with their root, format, free space and kind.</summary>
    public IReadOnlyList<WorkFolderDrive> Drives { get; init; } = [];

    /// <summary>The Studio's own install folder.</summary>
    public string? InstallRoot { get; init; }

    /// <summary>The launcher's per-user data folder (%LocalAppData%\MW3Remaster).</summary>
    public string? LauncherDataRoot { get; init; }

    /// <summary>
    /// The chosen pack library, or null when the legacy one under the data root is used.
    /// </summary>
    public string? PackLibraryFolder { get; init; }

    /// <summary>Every saved game folder, such as the launcher's MW3 folder.</summary>
    public IReadOnlyList<string> GameFolders { get; init; } = [];

    /// <summary>The saved Mech3AX folder, or null when none is set.</summary>
    public string? Mech3AxFolder { get; init; }

    /// <summary>
    /// The write test: makes a folder with a random name in the nearest existing folder
    /// above the given one, a file inside it, and removes both (also after an error), and
    /// returns why the folder can't be written to, or null when it can.
    /// </summary>
    public Func<string, string?> WriteProbe { get; init; } = ProbeRealComputer;

    /// <summary>
    /// Resolves a path to its real path on this computer — short 8.3 names and subst
    /// drives expanded — or the path as it is when resolving fails. Checks replace this.
    /// </summary>
    public Func<string, string> ResolveRealPath { get; init; } = ResolveRealPathOnComputer;

    /// <summary>The write test against the real computer.</summary>
    public static string? ProbeRealComputer(string folder)
    {
        var full = Path.GetFullPath(folder);
        // The work folder may not exist yet, so the test writes into the nearest folder that does.
        var existing = full;
        while (!Directory.Exists(existing))
        {
            if (File.Exists(existing))
                return $"\"{full}\" can't be used, because \"{existing}\" is a file. "
                    + "Choose another folder.";
            var parent = Path.GetDirectoryName(existing);
            if (parent is null)
                return $"\"{full}\" can't be used, because its drive isn't connected. "
                    + "Connect it, or choose a folder on another drive.";
            existing = parent;
        }
        // An ordinary user may make folders directly under C:\ but not files, so the test
        // makes a folder with a random name, writes a file inside it and removes both.
        var probeFolder = Path.Combine(existing, ".studio-write-" + Guid.NewGuid().ToString("N"));
        try
        {
            Directory.CreateDirectory(probeFolder);
            try
            {
                // The file removes itself on close, so the folder is empty again below.
                using var stream = new FileStream(Path.Combine(probeFolder, "probe.txt"),
                    FileMode.CreateNew, FileAccess.Write, FileShare.None, 1,
                    FileOptions.DeleteOnClose);
                stream.WriteByte(0);
            }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException
                or NotSupportedException or System.Security.SecurityException)
            {
                return $"\"{full}\" can't be used, because Studio can't write files there. "
                    + $"Choose another folder. Windows says: {error.Message}";
            }
            return null;
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException
            or NotSupportedException or System.Security.SecurityException)
        {
            return $"\"{full}\" can't be used, because Studio can't make folders there. "
                + $"Choose another folder. Windows says: {error.Message}";
        }
        finally
        {
            // Remove the probe folder again, also after an error.
            try { Directory.Delete(probeFolder, recursive: false); }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
    }

    // Resolves through the nearest existing ancestor's handle, then adds the missing rest.
    // Asking for attributes only also works in a folder whose contents the user can't list.
    private const uint FILE_READ_ATTRIBUTES_ONLY = 0x00000080;
    private const uint FILE_SHARE_READ_ALL = 0x00000001, FILE_SHARE_WRITE_ALL = 0x00000002,
        FILE_SHARE_DELETE_ALL = 0x00000004;
    private const uint OPEN_EXISTING_ONLY = 3;
    private const uint FILE_FLAG_BACKUP_SEMANTICS_ONLY = 0x02000000;

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern SafeFileHandle CreateFileW(
        string lpFileName, uint dwDesiredAccess, uint dwShareMode, IntPtr lpSecurityAttributes,
        uint dwCreationDisposition, uint dwFlagsAndAttributes, IntPtr hTemplateFile);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern uint GetFinalPathNameByHandleW(
        SafeFileHandle hFile, StringBuilder lpszFilePath, uint cchFilePath, uint dwFlags);

    /// <summary>
    /// The real path of <paramref name="path"/> on this computer, or the path as it is
    /// when resolving fails.
    /// </summary>
    public static string ResolveRealPathOnComputer(string path)
    {
        var full = Path.GetFullPath(path);
        var existing = full;
        while (!Directory.Exists(existing) && !File.Exists(existing))
        {
            var parent = Path.GetDirectoryName(existing);
            if (parent is null || parent == existing)
                return full;
            existing = parent;
        }
        string realExisting;
        try
        {
            realExisting = FinalPathOf(existing);
        }
        catch (Exception)
        {
            // Resolving failed: use the path as it is.
            return full;
        }
        var combined = realExisting + full.Substring(existing.Length);
        // Keep a drive root such as C:\ intact.
        return combined.Length > 3 ? Path.TrimEndingDirectorySeparator(combined) : combined;
    }

    private static string FinalPathOf(string path)
    {
        var isDirectory = Directory.Exists(path);
        using var handle = CreateFileW(path, FILE_READ_ATTRIBUTES_ONLY,
            FILE_SHARE_READ_ALL | FILE_SHARE_WRITE_ALL | FILE_SHARE_DELETE_ALL, IntPtr.Zero,
            OPEN_EXISTING_ONLY, isDirectory ? FILE_FLAG_BACKUP_SEMANTICS_ONLY : 0, IntPtr.Zero);
        if (handle.IsInvalid)
            throw new IOException($"Could not open '{path}': "
                + new Win32Exception(Marshal.GetLastWin32Error()).Message);
        var buffer = new StringBuilder(32768);
        // VOLUME_NAME_DOS: a subst drive resolves to the drive letter it really is.
        var length = GetFinalPathNameByHandleW(handle, buffer, (uint)buffer.Capacity, 0);
        if (length == 0 || length >= buffer.Capacity)
            throw new IOException($"Could not resolve the final path of '{path}'.");
        var final = buffer.ToString();
        if (final.StartsWith(@"\\?\UNC\", StringComparison.OrdinalIgnoreCase))
            return @"\\" + final[8..];
        if (final.StartsWith(@"\\?\", StringComparison.OrdinalIgnoreCase)) return final[4..];
        return final;
    }

    /// <summary>The context of the real computer: real drives, registry, folders and settings.</summary>
    public static WorkFolderContext Real()
    {
        var drives = new List<WorkFolderDrive>();
        foreach (var drive in DriveInfo.GetDrives())
        {
            string? format = null;
            long? freeSpace = null;
            if (drive.IsReady)
            {
                try
                {
                    format = drive.DriveFormat;
                    freeSpace = drive.AvailableFreeSpace;
                }
                catch (IOException) { }
                catch (UnauthorizedAccessException) { }
            }
            drives.Add(new WorkFolderDrive(
                drive.Name, format, freeSpace, DriveKindOf(drive.DriveType)));
        }

        string installRoot;
        try { installRoot = ModStudioLayout.Discover(AppContext.BaseDirectory).InstallRoot; }
        catch (Exception) { installRoot = AppContext.BaseDirectory; }

        var dataRoot = LauncherPaths.DataRoot;
        var (gameFolders, packLibrary) = ReadLauncherFolders(dataRoot);

        string? mech3Ax = null;
        try { mech3Ax = new ModStudioSettings().Mech3Ax; }
        catch (Exception) { /* an unreadable settings file means no Mech3AX folder */ }

        var documents = Environment.GetFolderPath(Environment.SpecialFolder.MyDocuments);
        var profile = Environment.GetFolderPath(Environment.SpecialFolder.UserProfile);
        return new WorkFolderContext
        {
            DocumentsFolder = string.IsNullOrEmpty(documents) ? null : documents,
            UserProfileFolder = string.IsNullOrEmpty(profile) ? null : profile,
            OneDriveFolders = ReadOneDriveFolders(),
            Drives = drives,
            InstallRoot = installRoot,
            LauncherDataRoot = dataRoot,
            PackLibraryFolder = packLibrary,
            GameFolders = gameFolders,
            Mech3AxFolder = mech3Ax,
        };
    }

    // Launcher settings that don't exist yet or can't be read mean "no game folder and no other
    // library", not an error, so every failure here just leaves the lists empty.
    internal static (IReadOnlyList<string> GameFolders, string? PackLibraryFolder)
        ReadLauncherFolders(string dataRoot)
    {
        var gameFolders = new List<string>();
        try
        {
            var path = Path.Combine(dataRoot, "settings.json");
            if (!File.Exists(path)) return (gameFolders, null);
            ExportSource.RequireUnlinkedPath(path);
            var bytes = File.ReadAllBytes(path);
            // A BOM is fine, and duplicate keys are refused, like the launcher's own reader.
            var bomOffset = bytes.AsSpan().StartsWith(new byte[] { 0xEF, 0xBB, 0xBF }) ? 3 : 0;
            JsonFieldWriter.Parse(bytes, "launcher settings");
            if (JsonNode.Parse(bytes.AsSpan(bomOffset)) is not JsonObject model)
                return (gameFolders, null);
            var settings = new LauncherSettings
            {
                GamePath = ReadText(model, "GamePath") ?? string.Empty,
                PackFolder = ReadText(model, "PackFolder") ?? string.Empty
            };
            if (!string.IsNullOrWhiteSpace(settings.GamePath))
            {
                try
                {
                    PackLibrary.RequireOrdinaryPath(settings.GamePath);
                    if (Path.IsPathFullyQualified(settings.GamePath))
                    {
                        // The saved game location may name Mech3.exe itself; then its
                        // folder is the protected one.
                        var gamePath = Path.GetFullPath(settings.GamePath);
                        var folder = gamePath.EndsWith(".exe", StringComparison.OrdinalIgnoreCase)
                            || File.Exists(gamePath)
                            ? Path.GetDirectoryName(gamePath)!
                            : gamePath;
                        gameFolders.Add(folder);
                    }
                }
                catch (IOException) { }
            }
            var library = PackLibrary.Resolve(settings, dataRoot);
            return (gameFolders, library.IsCustom ? library.Root : null);
        }
        catch (Exception)
        {
            return (gameFolders, null);
        }

        static string? ReadText(JsonObject model, string field) =>
            model[field] is JsonValue value && value.TryGetValue<string>(
                out var text) ? text : null;
    }

    // OneDrive's folders are recorded under HKCU\Software\Microsoft\OneDrive: the base key's own
    // UserFolder, each account under Accounts, and the OneDrive, OneDriveConsumer and
    // OneDriveCommercial subkeys.
    private static List<string> ReadOneDriveFolders()
    {
        var folders = new List<string>();
        try
        {
            using var key = Registry.CurrentUser.OpenSubKey(@"Software\Microsoft\OneDrive");
            if (key is null) return folders;
            AddUserFolder(folders, key);
            using (var accounts = key.OpenSubKey("Accounts"))
            {
                if (accounts is not null)
                {
                    foreach (var accountName in accounts.GetSubKeyNames())
                    using (var account = accounts.OpenSubKey(accountName))
                        AddUserFolder(folders, account);
                }
            }
            foreach (var subKeyName in new[] { "OneDrive", "OneDriveConsumer",
                "OneDriveCommercial" })
            using (var subKey = key.OpenSubKey(subKeyName))
                AddUserFolder(folders, subKey);
        }
        catch (Exception)
        {
            // A registry that can't be read just means no known OneDrive folders.
        }
        return folders
            .Where(folder => !string.IsNullOrWhiteSpace(folder))
            .Select(folder => folder.Trim())
            .Where(Path.IsPathFullyQualified)
            // GetFullPath keeps a drive root such as C:\, which TrimEndingDirectorySeparator
            // would turn into the drive-relative "C:".
            .Select(folder => Path.GetFullPath(folder))
            .Distinct(StringComparer.OrdinalIgnoreCase)
            .ToList();

        static void AddUserFolder(List<string> folders, RegistryKey? key)
        {
            if (key?.GetValue("UserFolder") is string value)
                folders.Add(value);
        }
    }

    private static WorkFolderDriveKind DriveKindOf(DriveType type) => type switch
    {
        DriveType.Fixed => WorkFolderDriveKind.Fixed,
        DriveType.Removable => WorkFolderDriveKind.Removable,
        DriveType.Network => WorkFolderDriveKind.Network,
        DriveType.CDRom => WorkFolderDriveKind.CdRom,
        DriveType.Ram => WorkFolderDriveKind.RamDisk,
        _ => WorkFolderDriveKind.Unknown
    };
}

/// <summary>
/// The work folder: the one folder that holds every new project, with a subfolder per kind.
/// <see cref="Check"/> says why a folder can't be the work folder, <see cref="Prepare"/> creates
/// what is missing, and <see cref="Suggest"/> proposes one. Every rule reads the computer only
/// through a <see cref="WorkFolderContext"/>.
/// </summary>
public static class WorkFolder
{
    public const string MechsName = "Mechs";
    public const string MapsName = "Maps";
    public const string CampaignsName = "Campaigns";
    public const string ContentName = "Content";

    /// <summary>The four subfolder names a prepared work folder holds.</summary>
    public static readonly IReadOnlyList<string> KindFolderNames =
        [MechsName, MapsName, CampaignsName, ContentName];

    /// <summary>
    /// Below this free space the setup window warns, but the folder can still be used.
    /// </summary>
    public const long LowFreeSpaceBytes = 5L * 1024 * 1024 * 1024;

    private const string SuggestedFolderName = "Core Critical Mod Studio";

    private const string NetworkRefusal =
        "Network folders can't be used, because Studio can't save projects safely on them. "
        + "Choose a folder on a built-in Windows drive (NTFS).";

    /// <summary>The subfolder of the work folder that holds the projects of one kind.</summary>
    public static string FolderFor(string workFolder, ProjectKind kind)
    {
        ArgumentException.ThrowIfNullOrWhiteSpace(workFolder);
        var name = kind switch
        {
            ProjectKind.Mech => MechsName,
            ProjectKind.Map => MapsName,
            ProjectKind.Campaign => CampaignsName,
            ProjectKind.Content => ContentName,
            _ => throw new ArgumentOutOfRangeException(nameof(kind), kind, "Unknown project kind.")
        };
        return Path.Combine(Path.GetFullPath(workFolder), name);
    }

    /// <summary>The free space of the drive the folder is on, or null when it can't be read.</summary>
    public static long? FreeSpace(string folder, WorkFolderContext context)
    {
        ArgumentNullException.ThrowIfNull(context);
        if (string.IsNullOrWhiteSpace(folder)) return null;
        return DriveFor(Path.GetFullPath(folder), context)?.FreeSpaceBytes;
    }

    /// <summary>
    /// Why the folder can't be the work folder, in plain words with the reason and what to do,
    /// or null when it can. Never throws for anything a user can choose.
    /// </summary>
    public static string? Check(string? folder, WorkFolderContext context)
    {
        ArgumentNullException.ThrowIfNull(context);
        if (string.IsNullOrWhiteSpace(folder))
            return "Choose a folder first, because new projects go into it.";
        if (!Path.IsPathFullyQualified(folder))
            return $"\"{folder}\" can't be used, because it isn't a full path. "
                + @"Choose a folder with its drive, such as D:\Core Critical Mod Studio.";
        try { PackLibrary.RequireOrdinaryPath(folder); }
        catch (IOException)
        {
            return $"\"{folder}\" can't be used, because it isn't an ordinary folder path. "
                + @"Choose a folder such as D:\Core Critical Mod Studio.";
        }
        var fullPath = Path.GetFullPath(folder);
        var full = Path.TrimEndingDirectorySeparator(fullPath);
        // Compare real paths, so short 8.3 names and subst drives are seen as they are.
        var realRaw = context.ResolveRealPath(fullPath);
        var real = Path.TrimEndingDirectorySeparator(realRaw);
        var fullRoot = Path.GetPathRoot(fullPath) ?? string.Empty;
        var realRoot = Path.GetPathRoot(realRaw) ?? string.Empty;
        if (fullRoot.Length > 0 && realRoot.Length > 0
            && !string.Equals(fullRoot, realRoot, StringComparison.OrdinalIgnoreCase))
            return $"\"{full}\" can't be used, because it is another name for {real}. "
                + "Choose that folder itself.";
        if (File.Exists(full))
            return $"\"{full}\" can't be used, because it is a file. Choose a folder.";
        if (string.Equals(fullPath, fullRoot, StringComparison.OrdinalIgnoreCase))
            return $"\"{fullPath}\" can't be used, because it is a whole drive. Choose a folder on "
                + $"it, such as {Path.Combine(fullRoot, SuggestedFolderName)}.";
        if (real.Length > PackLibrary.MaxRootLength)
            return $"This folder can't be used, because its path has {real.Length} characters. "
                + "The files inside a project need the rest of Windows' limit. Choose a folder "
                + $"whose path has at most {PackLibrary.MaxRootLength} characters.";
        var drive = DriveFor(real, context);
        if (drive is null)
        {
            if (full.StartsWith(@"\\", StringComparison.Ordinal))
                return NetworkRefusal;
            return $"\"{full}\" can't be used, because its drive isn't connected or isn't ready. "
                + "Connect it, or choose a folder on another drive.";
        }
        if (drive.Kind == WorkFolderDriveKind.Network)
            return NetworkRefusal;
        if (drive.Format is null)
            return $"\"{full}\" can't be used, because its drive isn't ready. "
                + "Connect it, or choose a folder on another drive.";
        if (!string.Equals(drive.Format, "NTFS", StringComparison.OrdinalIgnoreCase))
            return "This drive can't be used, because Studio can't save projects safely on it. "
                + "Choose a folder on a built-in Windows drive (NTFS).";
        try { ExportSource.RequireUnlinkedPath(full, allowMissing: true); }
        catch (IOException)
        {
            return $"\"{full}\" can't be used, because it is a link to another folder or is "
                + "inside one. Choose the real folder.";
        }
        catch (InvalidDataException)
        {
            return $"\"{full}\" can't be used, because one of its folders is a file. "
                + "Choose another folder.";
        }
        catch (UnauthorizedAccessException)
        {
            return $"\"{full}\" can't be used, because its folders can't be checked. "
                + "Choose another folder.";
        }
        var reserved = CheckReservedAreas(full, real, context);
        if (reserved is not null) return reserved;
        foreach (var name in KindFolderNames)
        {
            var child = Path.Combine(full, name);
            if (File.Exists(child))
                return $"\"{full}\" can't be used, because it has a file named \"{name}\" where "
                    + "Studio needs a folder. Rename the file, or choose another folder.";
            try { PackStorage.EnsureNoLinks(child); }
            catch (InvalidDataException)
            {
                return $"\"{full}\" can't be used, because its folder \"{name}\" is a link to "
                    + "another folder. Remove the link, or choose another folder.";
            }
            catch (IOException)
            {
                return $"\"{full}\" can't be used, because its folder \"{name}\" can't be "
                    + "checked. Choose another folder.";
            }
            catch (UnauthorizedAccessException)
            {
                return $"\"{full}\" can't be used, because its folder \"{name}\" can't be "
                    + "checked. Choose another folder.";
            }
        }
        var project = CheckNotInsideProject(real, context);
        if (project is not null) return project;
        return context.WriteProbe(full);
    }

    /// <summary>
    /// Checks the folder, creates it and the missing subfolders, and changes nothing that
    /// already exists. Throws with the check's reason when the folder can't be the work folder.
    /// </summary>
    public static void Prepare(string folder, WorkFolderContext context)
    {
        var reason = Check(folder, context);
        if (reason is not null)
            throw new IOException(reason);
        var full = Path.TrimEndingDirectorySeparator(Path.GetFullPath(folder));
        Directory.CreateDirectory(full);
        foreach (var name in KindFolderNames)
        {
            var child = Path.Combine(full, name);
            // An existing folder or file stays exactly as it is; Check already refused the
            // names that are a file or a link.
            if (Directory.Exists(child) || File.Exists(child))
                continue;
            Directory.CreateDirectory(child);
        }
    }

    /// <summary>
    /// The suggested work folder: Documents\Core Critical Mod Studio, or the profile folder's
    /// one when Documents is inside a OneDrive folder, because OneDrive locks and uploads large
    /// files while the Studio writes. When the suggested drive has less than 5 GB free, the
    /// roomiest built-in NTFS drive goes first. When the first suggestion doesn't pass the
    /// checks for any reason (a network Documents folder, a too-long path, a non-NTFS drive),
    /// the profile folder and then the built-in NTFS drives by free space are tried too. A
    /// suggestion has to pass the same checks as a chosen folder.
    /// </summary>
    public static string Suggest(WorkFolderContext context)
    {
        ArgumentNullException.ThrowIfNull(context);
        var baseFolder = context.DocumentsFolder;
        if (baseFolder is not null
            && context.OneDriveFolders.Any(
                oneDrive => IsInsideOneDrive(context, baseFolder, oneDrive)))
            baseFolder = context.UserProfileFolder;
        baseFolder ??= context.UserProfileFolder;

        var candidates = new List<string>();
        void Add(string? folder)
        {
            if (folder is null) return;
            var candidate = Path.Combine(folder, SuggestedFolderName);
            if (!candidates.Contains(candidate, StringComparer.OrdinalIgnoreCase))
                candidates.Add(candidate);
        }

        if (baseFolder is not null)
        {
            Add(baseFolder);
        }
        else
        {
            var firstFixed = context.Drives.FirstOrDefault(
                drive => drive.Kind == WorkFolderDriveKind.Fixed);
            candidates.Add(Path.Combine(
                firstFixed?.Root ?? Directory.GetCurrentDirectory(), SuggestedFolderName));
        }

        var primaryFree = DriveFor(Path.GetFullPath(candidates[0]), context)?.FreeSpaceBytes;
        if (primaryFree is not null && primaryFree.Value < LowFreeSpaceBytes)
        {
            var roomy = context.Drives
                .Where(drive => drive.Kind == WorkFolderDriveKind.Fixed
                    && string.Equals(drive.Format, "NTFS", StringComparison.OrdinalIgnoreCase)
                    && drive.FreeSpaceBytes is not null
                    && drive.FreeSpaceBytes.Value >= LowFreeSpaceBytes)
                .OrderByDescending(drive => drive.FreeSpaceBytes)
                .FirstOrDefault();
            if (roomy is not null)
                candidates.Insert(0, Path.Combine(roomy.Root, SuggestedFolderName));
        }
        // When the first suggestion doesn't pass the checks, try the profile folder and
        // then the built-in NTFS drives by free space.
        Add(context.UserProfileFolder);
        foreach (var drive in context.Drives
            .Where(drive => drive.Kind == WorkFolderDriveKind.Fixed
                && string.Equals(drive.Format, "NTFS", StringComparison.OrdinalIgnoreCase)
                && drive.FreeSpaceBytes is not null)
            .OrderByDescending(drive => drive.FreeSpaceBytes))
            Add(drive.Root);
        // A suggestion has to pass the same checks as a chosen folder.
        foreach (var candidate in candidates)
        {
            if (Check(candidate, context) is null)
                return candidate;
        }
        return candidates[0];
    }

    // The Studio's install, the launcher's data root, the pack library, the saved game folders
    // and the Mech3AX folder are all off limits, in both directions where the spec says so.
    // Every protected folder is compared by its real path, like the chosen folder.
    private static string? CheckReservedAreas(string full, string real, WorkFolderContext context)
    {
        var realInstall = context.InstallRoot is null
            ? null : context.ResolveRealPath(context.InstallRoot);
        try { StudioProject.RequireOutsideInstall(real, realInstall); }
        catch (Exception error) when (error is IOException or InvalidDataException
            or UnauthorizedAccessException)
        {
            return "The work folder can't be at or inside the Studio's install folder "
                + $"\"{context.InstallRoot}\", because the Studio keeps its own files there. "
                + "Choose a folder outside it.";
        }
        if (realInstall is not null
            && TryNormalize(realInstall, out var install)
            && PackLibrary.IsAtOrInside(install, real))
            return $"The work folder can't contain the Studio's install folder "
                + $"\"{context.InstallRoot}\", because the Studio keeps its own files there. "
                + "Choose a folder outside it.";
        if (context.LauncherDataRoot is not null
            && Overlaps(real, context.ResolveRealPath(context.LauncherDataRoot)))
            return $"The work folder can't be at, inside or above the launcher's data folder "
                + $"\"{context.LauncherDataRoot}\", because the launcher keeps its settings and "
                + "packs there. Choose a folder outside it.";
        if (context.PackLibraryFolder is not null
            && Overlaps(real, context.ResolveRealPath(context.PackLibraryFolder)))
            return $"The work folder can't be at, inside or above the pack library "
                + $"\"{context.PackLibraryFolder}\", because installed packs live there. "
                + "Choose a folder outside it.";
        foreach (var gameFolder in context.GameFolders)
        {
            if (Overlaps(real, context.ResolveRealPath(gameFolder)))
                return $"The work folder can't be at, inside or above the game folder "
                    + $"\"{gameFolder}\", because the game's files must stay untouched. "
                    + "Choose a folder away from your games.";
        }
        if (context.Mech3AxFolder is not null
            && TryNormalize(context.ResolveRealPath(context.Mech3AxFolder), out var mech3Ax)
            && PackLibrary.IsAtOrInside(real, mech3Ax))
            return $"The work folder can't be at or inside the Mech3AX folder "
                + $"\"{context.Mech3AxFolder}\", because replacing Mech3AX could then delete your "
                + "projects. Choose a folder outside it.";
        return null;
    }

    // A work folder that is itself a Studio project, or sits inside one, would mix the projects
    // with the work folder's own subfolders. Another program's project.json further up does
    // not count: only a manifest the Studio can open does.
    private static string? CheckNotInsideProject(string full, WorkFolderContext context)
    {
        for (var ancestor = full; ancestor is not null; ancestor = Path.GetDirectoryName(ancestor))
        {
            if (File.Exists(Path.Combine(ancestor, "studio.json")))
                return ProjectRefusal(full, ancestor);
            if (File.Exists(Path.Combine(ancestor, "project.json"))
                || File.Exists(Path.Combine(ancestor, "campaign.json")))
            {
                try
                {
                    StudioProject.Detect(ancestor, context.InstallRoot);
                    return ProjectRefusal(full, ancestor);
                }
                catch (Exception)
                {
                    // Not a Studio project: another program's manifest.
                }
            }
        }
        return null;

        static string ProjectRefusal(string full, string ancestor)
        {
            if (string.Equals(full, ancestor, StringComparison.OrdinalIgnoreCase))
                return $"\"{full}\" can't be used, because it is a Studio project itself. "
                    + "Choose another folder.";
            return $"\"{full}\" can't be used, because it is inside the Studio project "
                + $"\"{ancestor}\". Choose a folder outside it.";
        }
    }

    private static WorkFolderDrive? DriveFor(string fullPath, WorkFolderContext context)
    {
        WorkFolderDrive? best = null;
        var bestLength = -1;
        foreach (var drive in context.Drives)
        {
            if (!TryNormalize(context.ResolveRealPath(drive.Root), out var driveRoot)) continue;
            if (!PackLibrary.IsAtOrInside(fullPath, driveRoot)) continue;
            if (driveRoot.Length > bestLength)
            {
                best = drive;
                bestLength = driveRoot.Length;
            }
        }
        return best;
    }

    private static bool IsInsideOneDrive(WorkFolderContext context, string path, string oneDrive)
    {
        return TryNormalize(context.ResolveRealPath(path), out var pathRoot)
            && TryNormalize(context.ResolveRealPath(oneDrive), out var oneDriveRoot)
            && PackLibrary.IsAtOrInside(pathRoot, oneDriveRoot);
    }

    private static bool Overlaps(string full, string other)
    {
        return TryNormalize(other, out var otherRoot)
            && (PackLibrary.IsAtOrInside(full, otherRoot)
                || PackLibrary.IsAtOrInside(otherRoot, full));
    }

    private static bool TryNormalize(string path, out string normalized)
    {
        normalized = string.Empty;
        if (string.IsNullOrWhiteSpace(path) || !Path.IsPathFullyQualified(path))
            return false;
        try
        {
            PackLibrary.RequireOrdinaryPath(path);
            normalized = Path.TrimEndingDirectorySeparator(Path.GetFullPath(path));
            PackLibrary.RequireOrdinaryPath(normalized);
            return true;
        }
        catch (Exception error) when (error is IOException or ArgumentException
            or NotSupportedException)
        {
            return false;
        }
    }
}
