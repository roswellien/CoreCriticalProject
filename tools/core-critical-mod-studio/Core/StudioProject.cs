using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;
using Microsoft.Win32.SafeHandles;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

public enum ProjectKind
{
    Mech,
    Map,
    Campaign,
    Content
}

/// <summary>
/// Shared identity, detection and persistence contract for Mod Studio project folders.
/// </summary>
public abstract class StudioProject
{
    public const string MapPackFormat = "MW3_MAP_PACK_V1";

    protected StudioProject(string folder)
    {
        Folder = Path.GetFullPath(folder);
    }

    public string Folder { get; }
    public abstract ProjectKind Kind { get; }
    public abstract bool IsDirty { get; set; }

    public abstract void Save();

    public static ProjectKind Detect(string folder, string? installRoot = null) =>
        DetectInternal(folder, installRoot, hooks: null);

    internal static ProjectKind DetectInternal(
        string folder, string? installRoot, ProjectFileAccess.FileAccessHooks? hooks)
    {
        RequireOutsideInstall(folder, installRoot);
        var fullFolder = Path.GetFullPath(folder);
        using var pinnedFolder = ProjectFileAccess.PinDirectory(fullFolder, hooks);
        return DetectPinned(pinnedFolder, hooks);
    }

    internal static ProjectKind DetectPinned(
        ProjectFileAccess.PinnedDirectory pinnedFolder,
        ProjectFileAccess.FileAccessHooks? hooks = null)
    {
        // Open and verify every candidate manifest handle before reading so linked files are never touched.
        using var studioHandle = ProjectFileAccess.TryOpenRegularFileForRead(
            pinnedFolder, "studio.json", "studio.json", hooks);
        using var projectHandle = ProjectFileAccess.TryOpenRegularFileForRead(
            pinnedFolder, "project.json", "project.json", hooks);
        using var campaignHandle = ProjectFileAccess.TryOpenRegularFileForRead(
            pinnedFolder, "campaign.json", "campaign.json", hooks);

        bool hasStudio = studioHandle is not null;
        bool hasProject = projectHandle is not null;
        bool hasCampaign = campaignHandle is not null;

        if (hasStudio)
        {
            var studio = ParseObjectHandle(studioHandle!, "studio.json");
            if (studio.TryGetPropertyValue("type", out var typeNode))
            {
                var declared = ParseDeclaredKind(typeNode);
                ValidateDeclaredKind(declared, projectHandle, campaignHandle);
                return declared;
            }
        }

        if (hasProject && hasCampaign)
        {
            throw new InvalidDataException(
                "Ambiguous project folder: both project.json and campaign.json exist without a "
                + "studio.json type.");
        }

        if (hasProject)
        {
            var project = ParseObjectHandle(projectHandle!, "project.json");
            bool isMap = IsMapProjectDocument(project);
            bool isMech = IsMechProjectDocument(project);
            if (isMap && isMech)
            {
                throw new InvalidDataException(
                    "Ambiguous project.json: matches both map format MW3_MAP_PACK_V1 and a "
                    + "version 1 mech project with two LODs.");
            }
            if (isMap) return ProjectKind.Map;
            if (isMech) return ProjectKind.Mech;
            throw new InvalidDataException(
                "project.json is neither a map project (format MW3_MAP_PACK_V1) nor a version 1 "
                + "mech project with two LODs.");
        }

        if (hasCampaign)
        {
            ParseObjectHandle(campaignHandle!, "campaign.json");
            return ProjectKind.Campaign;
        }

        throw new InvalidDataException(
            "Select a folder containing a recognized project (studio.json type, project.json or "
            + "campaign.json).");
    }

    public static StudioProject Open(string folder, string? installRoot = null)
    {
        RequireOutsideInstall(folder, installRoot);
        var fullFolder = Path.GetFullPath(folder);
        using var pinnedFolder = ProjectFileAccess.PinDirectory(fullFolder);
        var kind = DetectPinned(pinnedFolder);
        return kind switch
        {
            ProjectKind.Mech => MechProject.OpenDetected(pinnedFolder),
            ProjectKind.Map => MapProject.OpenDetected(pinnedFolder),
            ProjectKind.Campaign => CampaignProject.OpenDetected(pinnedFolder),
            _ => throw new NotSupportedException(
                $"Opening {kind.ToString().ToLowerInvariant()} projects is not supported yet.")
        };
    }

    internal static void RequireOutsideInstall(string folder, string? installRoot)
    {
        PackLibrary.RequireOrdinaryPath(folder);
        if (installRoot is null)
        {
            var application = new DirectoryInfo(AppContext.BaseDirectory);
            if (application.Name.Equals("ModStudio", StringComparison.OrdinalIgnoreCase))
                installRoot = application.Parent!.FullName;
            else
            {
                // The checkout is the source-mode install root, so project writes stay outside it.
                for (var ancestor = application; ancestor is not null; ancestor = ancestor.Parent)
                {
                    if (File.Exists(Path.Combine(ancestor.FullName, "games", "mw3", "mod-tools",
                        "studio_bridge.py")))
                    {
                        installRoot = ancestor.FullName;
                        break;
                    }
                }
                installRoot ??= application.FullName;
            }
        }
        PackLibrary.RequireOrdinaryPath(installRoot);
        var projectFolder = Path.TrimEndingDirectorySeparator(Path.GetFullPath(folder));
        var applicationRoot = Path.TrimEndingDirectorySeparator(Path.GetFullPath(installRoot));
        PackLibrary.RequireOrdinaryPath(projectFolder);
        PackLibrary.RequireOrdinaryPath(applicationRoot);
        if (PackLibrary.IsAtOrInside(projectFolder, applicationRoot))
            throw new IOException("Choose a project folder outside the launcher install.");
        try { ExportSource.RequireUnlinkedPath(projectFolder, allowMissing: true); }
        catch (IOException error)
        {
            throw new IOException(
                "Choose a project folder outside the launcher install without linked folders.",
                error);
        }
    }

    internal static bool IsMechProjectDocument(JsonObject project)
    {
        return project["version"] is JsonValue versionValue
            && versionValue.GetValueKind() == JsonValueKind.Number
            && versionValue.TryGetValue<int>(out var version)
            && version == 1
            && project["lods"] is JsonArray lods
            && lods.Count == 2
            && lods.All(lod => lod is JsonObject);
    }

    internal static bool IsMapProjectDocument(JsonObject project)
    {
        return project["format"] is JsonValue formatValue
            && formatValue.TryGetValue<string>(out var format)
            && format == MapPackFormat;
    }

    private static JsonObject ParseObjectHandle(SafeFileHandle handle, string relativeName)
    {
        try
        {
            MapProject.RequireWithinSizeLimit(handle, relativeName);
            return JsonFieldWriter.Parse(ProjectFileAccess.ReadAllBytes(handle), relativeName).Model;
        }
        catch (JsonException error)
        {
            throw new InvalidDataException($"Malformed {relativeName}: {error.Message}", error);
        }
    }

    private static ProjectKind ParseDeclaredKind(JsonNode? typeNode)
    {
        if (typeNode is not JsonValue value || !value.TryGetValue<string>(out var typeName)
            || string.IsNullOrWhiteSpace(typeName))
        {
            throw new InvalidDataException(
                "studio.json \"type\" must be one of: mech, map, campaign, content.");
        }

        return typeName switch
        {
            "mech" => ProjectKind.Mech,
            "map" => ProjectKind.Map,
            "campaign" => ProjectKind.Campaign,
            "content" => ProjectKind.Content,
            _ => throw new InvalidDataException(
                $"Unknown studio.json project type '{typeName}'. Expected mech, map, campaign or "
                + "content.")
        };
    }

    private static void ValidateDeclaredKind(
        ProjectKind declared,
        SafeFileHandle? projectHandle,
        SafeFileHandle? campaignHandle)
    {
        bool hasProject = projectHandle is not null;
        bool hasCampaign = campaignHandle is not null;
        switch (declared)
        {
            case ProjectKind.Mech:
                if (hasCampaign)
                {
                    throw new InvalidDataException(
                        "studio.json declares a mech project, which conflicts with campaign.json.");
                }
                if (!hasProject)
                {
                    throw new InvalidDataException(
                        "studio.json declares a mech project, but project.json is missing.");
                }
                var mechProject = ParseObjectHandle(projectHandle!, "project.json");
                if (IsMapProjectDocument(mechProject))
                {
                    throw new InvalidDataException(
                        "studio.json declares a mech project, but project.json has map format "
                        + "MW3_MAP_PACK_V1.");
                }
                if (!IsMechProjectDocument(mechProject))
                {
                    throw new InvalidDataException(
                        "studio.json declares a mech project, but project.json is not a version 1 "
                        + "mech project with two LODs.");
                }
                break;

            case ProjectKind.Map:
                if (hasCampaign)
                {
                    throw new InvalidDataException(
                        "studio.json declares a map project, which conflicts with campaign.json.");
                }
                if (!hasProject)
                {
                    throw new InvalidDataException(
                        "studio.json declares a map project, but project.json is missing.");
                }
                var mapProject = ParseObjectHandle(projectHandle!, "project.json");
                if (IsMechProjectDocument(mapProject))
                {
                    throw new InvalidDataException(
                        "studio.json declares a map project, but project.json is a mech project.");
                }
                if (!IsMapProjectDocument(mapProject))
                {
                    throw new InvalidDataException(
                        "studio.json declares a map project, but project.json does not declare "
                        + "format MW3_MAP_PACK_V1.");
                }
                break;

            case ProjectKind.Campaign:
                if (hasProject)
                {
                    throw new InvalidDataException(
                        "studio.json declares a campaign project, which conflicts with "
                        + "project.json.");
                }
                if (!hasCampaign)
                {
                    throw new InvalidDataException(
                        "studio.json declares a campaign project, but campaign.json is missing.");
                }
                ParseObjectHandle(campaignHandle!, "campaign.json");
                break;

            case ProjectKind.Content:
                if (hasProject || hasCampaign)
                {
                    throw new InvalidDataException(
                        "studio.json declares a content project, which conflicts with "
                        + "project.json or campaign.json.");
                }
                break;
        }
    }

    /// <summary>One file a project creation wrote, with the exact bytes it wrote.</summary>
    internal sealed record CreatedFile(string RelativePath, byte[] WrittenBytes);

    /// <summary>
    /// Refuses a by-name creation whose folder already exists in any form, even as an empty
    /// folder that appeared meanwhile. By name the folder is always
    /// &lt;work folder&gt;/&lt;kind folder&gt;/&lt;name&gt;, so at most the project folder and the
    /// kind's subfolder may be missing: the work folder itself is never created again here.
    /// </summary>
    internal static void RequireFreshProjectFolder(
        string folder, bool requireNewFolder, ProjectFileAccess.PinnedDirectoryPrefix prefix)
    {
        if (!requireNewFolder) return;
        if (prefix.TargetExists || File.Exists(folder))
            throw new IOException(
                $"A project with this name already exists: {folder}. Choose another name.");
        if (prefix.MissingSegments.Count > 2)
            throw new IOException(
                $"The work folder is no longer there, so \"{folder}\" can't be created. "
                + "Choose the work folder again.");
    }

    /// <summary>
    /// Removes only what a failed project creation made: its files, but only while their
    /// bytes are still the ones written; then its subfolders from the deepest up; then the
    /// folders the creation made, each only while empty. Everything goes through the
    /// ancestor pin that <paramref name="createdPrefix"/> still holds, so the path can't be
    /// swapped for a link meanwhile, every leaf is opened without following reparse points,
    /// and a replaced file or folder is never deleted. Every cleanup error is swallowed, so
    /// it can't hide the original failure.
    /// </summary>
    internal static void RemoveFailedCreation(
        ProjectFileAccess.PinnedDirectoryPrefix createdPrefix,
        IReadOnlyList<CreatedFile> writtenFiles,
        IReadOnlyList<string>? createdSubfolders = null)
    {
        var ancestor = createdPrefix.ExistingAncestor;
        var created = createdPrefix.MissingSegments;
        try
        {
            var filesDeepestFirst = writtenFiles
                .OrderByDescending(file =>
                    file.RelativePath.Count(character => character == Path.DirectorySeparatorChar))
                .ThenByDescending(file => file.RelativePath, StringComparer.Ordinal);
            foreach (var file in filesDeepestFirst)
                DeleteUnder(ancestor, created, file.RelativePath,
                    (parent, leaf) => ProjectFileAccess.DeleteLeafIfBytesMatch(
                        parent, leaf, file.WrittenBytes));
            if (createdSubfolders is not null)
            {
                var deepestFirst = createdSubfolders
                    .OrderByDescending(relative =>
                        relative.Count(character => character == Path.DirectorySeparatorChar))
                    .ThenByDescending(relative => relative, StringComparer.Ordinal);
                foreach (var relative in deepestFirst)
                    DeleteUnder(ancestor, created, relative,
                        (parent, leaf) => ProjectFileAccess.DeleteEmptyDirectoryLeaf(parent, leaf));
            }
            // The folders the creation made, from the deepest up, each only while empty.
            for (int i = created.Count - 1; i >= 0; i--)
            {
                try
                {
                    if (i == 0)
                    {
                        ProjectFileAccess.DeleteEmptyDirectoryLeaf(ancestor, created[0]);
                    }
                    else
                    {
                        using var parent = ProjectFileAccess.TryPinSubdirectory(
                            ancestor, created.Take(i).ToList(), allowMissing: true);
                        if (parent is not null)
                            ProjectFileAccess.DeleteEmptyDirectoryLeaf(parent, created[i]);
                    }
                }
                catch (Exception)
                {
                    // A cleanup step must never hide the original failure.
                }
            }
        }
        catch (Exception)
        {
            // A cleanup step must never hide the original failure.
        }

        // Pins the parent of relativePath below the still-held ancestor and deletes the
        // leaf there; a missing or linked segment just skips the step.
        static void DeleteUnder(
            ProjectFileAccess.PinnedDirectory ancestor,
            IReadOnlyList<string> created,
            string relativePath,
            Action<ProjectFileAccess.PinnedDirectory, string> delete)
        {
            try
            {
                var directories = created.ToList();
                var parent = Path.GetDirectoryName(relativePath);
                if (parent is not null)
                    directories.AddRange(parent.Split(
                        Path.DirectorySeparatorChar, StringSplitOptions.RemoveEmptyEntries));
                if (directories.Count == 0)
                {
                    delete(ancestor, Path.GetFileName(relativePath));
                    return;
                }
                using var pinned = ProjectFileAccess.TryPinSubdirectory(
                    ancestor, directories, allowMissing: true);
                if (pinned is not null)
                    delete(pinned, Path.GetFileName(relativePath));
            }
            catch (Exception)
            {
                // A cleanup step must never hide the original failure.
            }
        }
    }
}
