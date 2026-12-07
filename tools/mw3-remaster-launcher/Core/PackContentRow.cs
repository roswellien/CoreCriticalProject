using System.ComponentModel;

namespace MW3RemasterLauncher.Core;

/// <summary>Report rows stay visible even when launcher manifest discovery refused a source.</summary>
public sealed class PackContentRow(PackManifest? manifest, ContentSource? source) : INotifyPropertyChanged
{
    public event PropertyChangedEventHandler? PropertyChanged;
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
        set
        {
            if (!CanManage || Manifest!.IsEnabled == value) return;
            Manifest.IsEnabled = value;
            PropertyChanged?.Invoke(this, new(nameof(IsEnabled)));
            PropertyChanged?.Invoke(this, new(nameof(ReportDetails)));
        }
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
    public string ReportDetails
    {
        get
        {
            if (CanEnableLegacy && Manifest!.HasExplicitLegacySchema)
            {
                var selection = IsEnabled ? "Enabled for next launch." : "Disabled for next launch.";
                return selection + " Runtime usage is not reported for legacy asset packs.";
            }
            if (source != null) return source.Details;
            if (Manifest?.SchemaVersion == 3)
                return "No runtime report for this pack. Its content and acceptance are unknown.";
            return "";
        }
    }

    public static IReadOnlyList<PackContentRow> Build(IEnumerable<PackManifest> packs, ContentReport? report)
    {
        var installed = packs.ToList();
        var sources = report?.Sources ?? [];
        // Legacy assets use the launch planner, outside the schema 3 report contract.
        // Older runtimes may report false schema 3 errors for them; keep their own metadata.
        var rows = installed.Select(pack => new PackContentRow(pack,
            !pack.HasExplicitLegacySchema
                ? sources.FirstOrDefault(source => !source.IsPlayerMod && source.Id == pack.Id)
                : null)).ToList();
        foreach (var source in sources)
        {
            if (source.IsPlayerMod || installed.All(pack => pack.Id != source.Id)) rows.Add(new(null, source));
        }
        return rows;
    }
}
