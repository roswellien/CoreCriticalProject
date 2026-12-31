namespace CoreCriticalModStudio.Core;

/// <summary>Resolved once for this process. Project files cannot select feature availability.</summary>
public static class DonorImportFeature
{
    public const bool DefaultEnabled = false;
    public const string EnvironmentVariable = "CORE_CRITICAL_STUDIO_DONOR_IMPORT";
    public static bool Enabled { get; } = Resolve(Environment.GetEnvironmentVariable(EnvironmentVariable));

    internal static bool Resolve(string? value) => value switch
    {
        null => DefaultEnabled,
        "1" => true,
        _ => false
    };

    public static IReadOnlyDictionary<string, string?> ChildEnvironment { get; } =
        new System.Collections.ObjectModel.ReadOnlyDictionary<string, string?>(
            new Dictionary<string, string?> { [EnvironmentVariable] = Enabled ? "1" : "0" });

    public static void RequireEnabled()
    {
        if (!Enabled) throw new InvalidOperationException("Donor import is disabled in this Studio process.");
    }
}
