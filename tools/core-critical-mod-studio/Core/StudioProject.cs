using System.IO;
using System.Text.Json;
using System.Text.Json.Nodes;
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

    public static ProjectKind Detect(string folder, string? installRoot = null)
    {
        RequireOutsideInstall(folder, installRoot);
        var fullFolder = Path.GetFullPath(folder);
        if (!Directory.Exists(fullFolder))
            throw new DirectoryNotFoundException($"Project folder '{fullFolder}' does not exist.");

        var studioPath = Path.Combine(fullFolder, "studio.json");
        var projectPath = Path.Combine(fullFolder, "project.json");
        var campaignPath = Path.Combine(fullFolder, "campaign.json");

        // Validate every candidate manifest path before reading so linked files are never touched.
        RequireCandidatePath(studioPath, "studio.json");
        RequireCandidatePath(projectPath, "project.json");
        RequireCandidatePath(campaignPath, "campaign.json");

        bool hasStudio = File.Exists(studioPath);
        bool hasProject = File.Exists(projectPath);
        bool hasCampaign = File.Exists(campaignPath);

        if (hasStudio)
        {
            var studio = ParseObjectFile(studioPath, "studio.json");
            if (studio.TryGetPropertyValue("type", out var typeNode))
            {
                var declared = ParseDeclaredKind(typeNode);
                ValidateDeclaredKind(declared, projectPath, hasProject, campaignPath, hasCampaign);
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
            var project = ParseObjectFile(projectPath, "project.json");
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
            ParseObjectFile(campaignPath, "campaign.json");
            return ProjectKind.Campaign;
        }

        throw new InvalidDataException(
            "Select a folder containing a recognized project (studio.json type, project.json or "
            + "campaign.json).");
    }

    public static StudioProject Open(string folder, string? installRoot = null)
    {
        var kind = Detect(folder, installRoot);
        return kind switch
        {
            ProjectKind.Mech => MechProject.OpenDetected(folder),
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

    private static void RequireCandidatePath(string candidatePath, string relativeName)
    {
        ExportSource.RequireUnlinkedPath(candidatePath, allowMissing: true);
        if (Directory.Exists(candidatePath))
            throw new InvalidDataException(
                $"Expected a JSON file at '{relativeName}', but found a directory.");
    }

    private static JsonObject ParseObjectFile(string path, string relativeName)
    {
        try
        {
            return JsonFieldWriter.Parse(File.ReadAllBytes(path), relativeName).Model;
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
        string projectPath,
        bool hasProject,
        string campaignPath,
        bool hasCampaign)
    {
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
                var mechProject = ParseObjectFile(projectPath, "project.json");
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
                var mapProject = ParseObjectFile(projectPath, "project.json");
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
                ParseObjectFile(campaignPath, "campaign.json");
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
}
