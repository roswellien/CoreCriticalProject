using System.Windows;
using System.Windows.Controls;
using CoreCriticalModStudio.Core;

namespace CoreCriticalModStudio;

/// <summary>What the New Map dialog chose; null means the dialog was cancelled.</summary>
internal sealed record NewMapChoice(
    string Title, string PackId, string BaseOperation, MapTemplate Layout);

/// <summary>One base operation in a picker. Unavailable bases stay listed, disabled, with
/// their reason.</summary>
internal sealed class MapBaseOption
{
    public MapBaseOption(MapBases.Base entry) => Entry = entry;

    public MapBases.Base Entry { get; }

    public string Display
    {
        get
        {
            if (!Entry.Available) return $"{Entry.Title} — {Entry.Reason}";
            return Entry.LightName is null ? Entry.Title : $"{Entry.Title} ({Entry.LightName})";
        }
    }

    public override string ToString() => Display;
}

/// <summary>
/// The New Map dialog: title, pack ID (suggested from the title until the user edits it),
/// base operation and starting layout. OK is enabled only when MapRules accept the values and
/// the chosen layout can be placed on the chosen base; a layout whose types the base cannot
/// place is listed but disabled, with the reason.
/// </summary>
public partial class NewMapWindow : Window
{
    private readonly MapSupport support;
    private bool packIdEdited;
    private bool updatingSuggestion;

    public NewMapWindow(MapSupport support)
    {
        this.support = support;
        InitializeComponent();
        updatingSuggestion = true;
        try
        {
            TitleEditor.Text = "New Map";
            PackIdEditor.Text = MapRules.SuggestId(TitleEditor.Text);
        }
        finally { updatingSuggestion = false; }
        PopulateBases();
        RebuildLayouts();
        Validate();
        ShowBaseLight();
    }

    internal NewMapChoice? Choice { get; private set; }

    private void PopulateBases()
    {
        BasePicker.Items.Clear();
        foreach (var entry in MapBases.All)
            BasePicker.Items.Add(new MapBaseOption(entry));
        BasePicker.SelectedItem = BasePicker.Items.Cast<MapBaseOption>()
            .FirstOrDefault(option => option.Entry.Available);
    }

    private string SelectedBaseId() =>
        (BasePicker.SelectedItem as MapBaseOption)?.Entry.Id ?? "c1";

    private void RebuildLayouts()
    {
        var baseId = SelectedBaseId();
        LayoutPicker.Items.Clear();
        int firstEnabled = -1;
        foreach (var template in MapTemplates.All)
        {
            var reason = MapTemplates.AvailabilityReason(template, baseId, support);
            if (reason is null && firstEnabled < 0) firstEnabled = LayoutPicker.Items.Count;
            LayoutPicker.Items.Add(new ComboBoxItem
            {
                Tag = template,
                Content = reason is null
                    ? $"{template.Title} — {template.Description}"
                    : $"{template.Title} — {reason}",
                IsEnabled = reason is null,
                ToolTip = reason ?? template.Description
            });
        }
        LayoutPicker.SelectedIndex = firstEnabled >= 0 ? firstEnabled : 0;
    }

    private void Validate()
    {
        var titleError = MapRules.CheckTitle(TitleEditor.Text);
        var idError = MapRules.CheckId(PackIdEditor.Text);
        TitleError.Text = titleError ?? "";
        PackIdError.Text = idError ?? "";
        var baseEntry = (BasePicker.SelectedItem as MapBaseOption)?.Entry;
        bool baseOk = baseEntry is { Available: true };
        var layout = (LayoutPicker.SelectedItem as ComboBoxItem)?.Tag as MapTemplate;
        bool layoutOk = layout is not null
            && MapTemplates.AvailabilityReason(layout, SelectedBaseId(), support) is null;
        OkButton.IsEnabled = titleError is null && idError is null && baseOk && layoutOk;
    }

    private void TitleChanged(object sender, TextChangedEventArgs e)
    {
        // The pack ID follows the title until the user edits the ID itself.
        if (!packIdEdited)
        {
            updatingSuggestion = true;
            try { PackIdEditor.Text = MapRules.SuggestId(TitleEditor.Text); }
            finally { updatingSuggestion = false; }
        }
        Validate();
    }

    private void PackIdChanged(object sender, TextChangedEventArgs e)
    {
        if (!updatingSuggestion) packIdEdited = true;
        Validate();
    }

    private void BaseChanged(object sender, SelectionChangedEventArgs e)
    {
        // What the base can place decides which layouts are offered.
        RebuildLayouts();
        Validate();
        ShowBaseLight();
    }

    // What light the chosen base has while the map sets none of its own.
    private void ShowBaseLight()
    {
        var entry = (BasePicker.SelectedItem as MapBaseOption)?.Entry;
        if (entry is { Light: { } light })
        {
            BaseLight.Text = $"Light: {light}. You can change it later on the Light tab.";
            BaseLight.Visibility = Visibility.Visible;
        }
        else
        {
            BaseLight.Visibility = Visibility.Collapsed;
        }
    }

    private void LayoutChanged(object sender, SelectionChangedEventArgs e) => Validate();

    private void OkClick(object sender, RoutedEventArgs e)
    {
        if (!OkButton.IsEnabled) return;
        var layout = (LayoutPicker.SelectedItem as ComboBoxItem)?.Tag as MapTemplate;
        Choice = new NewMapChoice(
            TitleEditor.Text, PackIdEditor.Text, SelectedBaseId(), layout!);
        DialogResult = true;
    }

    private void CancelClick(object sender, RoutedEventArgs e) => DialogResult = false;
}
