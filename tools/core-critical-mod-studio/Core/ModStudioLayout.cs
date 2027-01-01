using System.IO;
using MW3RemasterLauncher.Core;

namespace CoreCriticalModStudio.Core;

/// <summary>Resolves tools without treating the ModStudio directory as the launcher root.</summary>
public sealed record ModStudioLayout(string InstallRoot, string ToolsRoot, string PythonExecutable,
    bool IsInstalled)
{
    public string BridgePath => Path.Combine(ToolsRoot, "games", "mw3", "mod-tools",
        "studio_bridge.py");
    public string TemplatePath => Path.Combine(ToolsRoot, "games", "mw3", "mod-tools", "templates",
        "hatamoto-26t");
    public string MapDemoPath => Path.Combine(ToolsRoot, "games", "mw3", "mod-tools", "templates",
        "map-demo", "project.json");

    /// <summary>The Mech3AX copy that ships with the Mod Tools, used when no folder is set.</summary>
    public string ShippedMech3AxPath => Path.Combine(ToolsRoot, "third-party", "mech3ax");

    public static ModStudioLayout Discover(string executableDirectory,
        Func<string?>? findPython = null)
    {
        var directory = new DirectoryInfo(Path.GetFullPath(executableDirectory));
        if (directory.Name.Equals("ModStudio", StringComparison.OrdinalIgnoreCase)
            && directory.Parent is { } parent)
        {
            var tools = Path.Combine(parent.FullName, "Tools", "ModTools");
            var python = Path.Combine(parent.FullName, "Tools", "PlannerPython", "python.exe");
            RequireFile(python,
                "The installed planning Python is missing. Reinstall with Mod Tools.");
            var layout = new ModStudioLayout(parent.FullName, tools, python, true);
            RequireFile(layout.BridgePath,
                "The installed Mod Tools bridge is missing. Reinstall Mod Tools.");
            return layout;
        }

        for (var ancestor = directory; ancestor is not null; ancestor = ancestor.Parent)
        {
            var bridge = Path.Combine(ancestor.FullName, "games", "mw3", "mod-tools",
                "studio_bridge.py");
            if (!File.Exists(bridge)) continue;
            var python = (findPython ?? (() => D7VkRunner.FindPythonExecutable(
                requirePython311: true)))();
            if (string.IsNullOrWhiteSpace(python))
                throw new FileNotFoundException("Source mode needs Python 3.11 or newer on PATH.");
            RequireFile(python, "The selected source-mode Python executable is missing.");
            return new ModStudioLayout(ancestor.FullName, ancestor.FullName,
                Path.GetFullPath(python), false);
        }

        throw new DirectoryNotFoundException(
            "Cannot find Mod Tools. Run from the checkout or the installed ModStudio folder.");
    }

    private static void RequireFile(string path, string message)
    {
        if (!File.Exists(path)) throw new FileNotFoundException(message, path);
    }
}
