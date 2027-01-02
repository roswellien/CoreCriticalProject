namespace CoreCriticalModStudio.Core;

/// <summary>Explains a finished conversion to a person who doesn't know the converter.</summary>
public static class ConversionResultText
{
    public const string Status = "Converted. Next step: Export.";
    public const string Outdated = "The project changed. Convert it again before Export.";

    // The converter adds these to every successful run. They describe how it works and never
    // mean that something is wrong, so they must not look like warnings.
    public static readonly IReadOnlyList<string> StandardNotes =
    [
        "Color only: explicit image/color assignments replace source shaders; no PBR, emission or normals exported.",
        "Declared donor controls/references require native --check-mech-source against the actual controller."
    ];

    /// <param name="converterNotes">What the converter wrote in its report.</param>
    /// <param name="cleanupWarnings">Old result folders that could not be removed.</param>
    public static string Describe(string directory, IReadOnlyList<string> converterNotes,
        IReadOnlyList<string> cleanupWarnings)
    {
        var warnings = converterNotes.Except(StandardNotes).Concat(cleanupWarnings).ToArray();
        var lines = new List<string>
        {
            "It worked: both models of the mech were converted.",
            "Next step: choose Export to make the pack."
        };
        if (warnings.Length > 0)
        {
            lines.AddRange(["", "Please check:"]);
            lines.AddRange(warnings);
        }
        lines.AddRange(
        [
            "",
            "What this step leaves out:",
            "- Only shapes and colours are converted. Fine surface detail and glow are not. "
                + "Export adds them if the project's own source folder has them.",
            "- The game hasn't checked the mech's moving parts yet. Export does that.",
            "",
            "Technical details",
            "Output: " + directory
        ]);
        lines.AddRange(converterNotes.Intersect(StandardNotes));
        return string.Join("\n", lines);
    }
}
