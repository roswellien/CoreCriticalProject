namespace MW3RemasterLauncher.Core;

/// <summary>Report rows stay visible even when launcher manifest discovery refused a source.</summary>
public sealed class PackContentRow(PackManifest? manifest, ContentSource? source)
{
    public PackManifest? Manifest { get; } = manifest;
    public string RowId => (source?.IsPlayerMod == true ? "player-mod:" : "pack:") + (Manifest?.Id ?? source?.Id);
    public bool IsActive { get; set; } = source?.Used == true;
    public bool IsExpanded { get; set; }
    public string Name => source?.Name ?? Manifest?.Name ?? "";
    public string Version => source?.Version ?? Manifest?.Version ?? "";
    public string Category => source?.IsPlayerMod == true ? "Player's own mods (read-only)" : Manifest?.Category ?? "Reported packs";
    public string Description => Manifest?.Description ?? "";
    public string Author => Manifest?.Author ?? "";
    public bool CanManage => Manifest != null && source?.IsPlayerMod != true;
    public bool HasGameplay => CanManage && Manifest!.HasGameplay;
    public bool HasVisuals => CanManage && Manifest!.HasVisuals;
    public bool CanEnableLegacy => CanManage && Manifest!.SchemaVersion != 3;
    public bool VisualsEnabled => Manifest?.VisualsEnabled == true;
    public bool IsEnabled
    {
        get => Manifest?.IsEnabled == true;
        set { if (CanManage) Manifest!.IsEnabled = value; }
    }
    public string RuntimeLabel
    {
        get
        {
            if (Manifest?.SchemaVersion == 3) return Manifest.UpdateSource ?? "no update source";
            if (source == null) return Manifest?.RuntimeLabel ?? "";
            return "";
        }
    }
    public string ReportDetails => source?.Details ?? (Manifest?.SchemaVersion == 3
        ? "No runtime report for this pack. Its content and acceptance are unknown." : "");

    public static IReadOnlyList<PackContentRow> Build(IEnumerable<PackManifest> packs, ContentReport? report)
    {
        var installed = packs.ToList();
        var sources = report?.Sources ?? [];
        // Keep the player's priority order while taking all schema 3 content from the report.
        var rows = installed.Select(pack => new PackContentRow(pack,
            sources.FirstOrDefault(source => !source.IsPlayerMod && source.Id == pack.Id))).ToList();
        foreach (var source in sources)
        {
            if (source.IsPlayerMod || installed.All(pack => pack.Id != source.Id)) rows.Add(new(null, source));
        }
        return rows;
    }
}
