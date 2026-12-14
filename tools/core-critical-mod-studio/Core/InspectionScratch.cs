using System.IO;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// One owned temporary inspection workspace below <see cref="Path.GetTempPath"/>. The
/// snapshot project and the geometry file never go inside the project folder, so the
/// project never gains a build/ directory and a failed inspection leaves no partial
/// files behind. Dispose removes the whole directory on success and failure alike.
/// </summary>
public sealed class InspectionScratch : IDisposable
{
    private InspectionScratch(string folder) => Folder = folder;

    /// <summary>The unique owned directory below the system temp folder.</summary>
    public string Folder { get; }

    /// <summary>Snapshot project.json path handed to the bridge.</summary>
    public string ProjectPath => Path.Combine(Folder, "project.json");

    /// <summary>Normalized scene geometry path the bridge writes and the view reads.</summary>
    public string GeometryPath => Path.Combine(Folder, "scene.json");

    /// <summary>True once Dispose removed the whole directory (or it was already gone).</summary>
    public bool CleanupSucceeded { get; private set; }

    public static InspectionScratch Create()
    {
        var folder = Path.Combine(Path.GetTempPath(),
            "mod-studio-inspect-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(folder);
        return new InspectionScratch(folder);
    }

    /// <summary>
    /// Writes the snapshot project for the bridge. The snapshot keeps the selected source
    /// absolute; only a successful import persists a relative path into project.json.
    /// </summary>
    public void WriteSnapshot(JsonObject snapshot) =>
        File.WriteAllText(ProjectPath, snapshot.ToJsonString());

    public void Dispose()
    {
        try
        {
            if (Directory.Exists(Folder)) Directory.Delete(Folder, recursive: true);
            CleanupSucceeded = true;
        }
        catch (IOException)
        {
            CleanupSucceeded = false;
        }
        catch (UnauthorizedAccessException)
        {
            CleanupSucceeded = false;
        }
    }
}
