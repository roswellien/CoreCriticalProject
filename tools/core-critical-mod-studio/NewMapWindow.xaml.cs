using System.IO;
using System.Windows;
using System.Windows.Controls;
using CoreCriticalModStudio.Core;

namespace CoreCriticalModStudio;

/// <summary>What the New Map dialog chose; null means the dialog was cancelled.</summary>
internal sealed record NewMapChoice(
    string Title, string PackId, string BaseOperation, MapTemplate Layout)
{
    /// <summary>True when the user wants to choose the folder for this one map.</summary>
    public bool InAnotherFolder { get; init; }
}

/// <summary>
/// What the New Map dialog starts with: the folder that maps go into (null without a work
/// folder), and the earlier answer when the dialog opens again for the same map.
/// </summary>
internal sealed record NewMapDialogRequest(
    MapSupport Support, string? KindFolder = null, NewMapChoice? Initial = null);

/// <summary>One base operation in a picker. Unavailable bases stay listed, disabled, with
/// their reason.</summary>
internal sealed class MapBaseOption
{
    public MapBaseOption(MapBases.Base entry) => Entry = entry;

    public MapBases.Base Entry { get; }

    public string Display => Entry.Available ? Entry.Title : $"{Entry.Title} — {Entry.Reason}";

    public override string ToString() => Display;
}

/// <summary>
/// The New Map dialog: title, pack ID (suggested from the title until the user edits it),
/// base operation and starting layout. OK is enabled only when MapRules accept the values and
/// the chosen layout can be placed on the chosen base; a layout whose types the base cannot
/// place is listed but disabled, with the reason. When the map goes into the work folder the
/// dialog also shows the full path, CheckName's reason for the title, the taken-name message
/// with its button, and "Choose another folder…". OK is the default button, Cancel answers
/// Esc, in both cases.
/// </summary>
public partial class NewMapWindow : Window
{
    private readonly MapSupport support;
    private readonly string? kindFolder;
    private bool packIdEdited;
    private bool updatingSuggestion;

    internal NewMapWindow(NewMapDialogRequest request)
    {
        support = request.Support;
        kindFolder = request.KindFolder;
        var initial = request.Initial;
        InitializeComponent();
        updatingSuggestion = true;
        try
        {
            TitleEditor.Text = initial?.Title ?? "New Map";
            PackIdEditor.Text = initial is null
                ? MapRules.SuggestId(TitleEditor.Text) : initial.PackId;
        }
        finally { updatingSuggestion = false; }
        packIdEdited = PackIdEditor.Text != MapRules.SuggestId(TitleEditor.Text);
        PopulateBases();
        RebuildLayouts();
        if (initial is not null)
        {
            var baseOption = BasePicker.Items.Cast<MapBaseOption>()
                .FirstOrDefault(option => option.Entry.Id == initial.BaseOperation);
            if (baseOption is not null) BasePicker.SelectedItem = baseOption;
            var layoutItem = LayoutPicker.Items.Cast<ComboBoxItem>()
                .FirstOrDefault(item => ReferenceEquals(item.Tag, initial.Layout));
            if (layoutItem is not null) LayoutPicker.SelectedItem = layoutItem;
        }
        if (kindFolder is not null)
        {
            FolderPanel.Visibility = Visibility.Visible;
            ChooseFolderButton.Visibility = Visibility.Visible;
        }
        Validate();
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
        // Only when the map goes into the work folder does its title also name a folder.
        var folderError = kindFolder is null ? null : NewProjectFolder.CheckName(TitleEditor.Text);
        string? folderProblem = null;
        var taken = false;
        var suggestion = "";
        if (folderError is null && kindFolder is not null)
        {
            try
            {
                taken = NewProjectFolder.NameExists(kindFolder, TitleEditor.Text);
                if (taken)
                    suggestion = NewProjectFolder.NextFreeName(kindFolder, TitleEditor.Text);
            }
            catch (Exception error) when (error is IOException or UnauthorizedAccessException)
            {
                // A file system error shows as text in the window; it never leaves the
                // event handler.
                folderProblem = $"The folder \"{kindFolder}\" can't be read, so the title can't "
                    + $"be checked: {error.Message}";
            }
        }
        if (kindFolder is not null)
        {
            FolderNameError.Text = folderError ?? folderProblem ?? "";
            TakenRow.Visibility = taken ? Visibility.Visible : Visibility.Collapsed;
            if (taken)
                SuggestButton.Content = SuggestionText(suggestion);
            PathText.Text = kindFolder + Path.DirectorySeparatorChar + TitleEditor.Text;
        }
        var baseEntry = (BasePicker.SelectedItem as MapBaseOption)?.Entry;
        bool baseOk = baseEntry is { Available: true };
        var layout = (LayoutPicker.SelectedItem as ComboBoxItem)?.Tag as MapTemplate;
        bool layoutOk = layout is not null
            && MapTemplates.AvailabilityReason(layout, SelectedBaseId(), support) is null;
        bool mapOk = titleError is null && idError is null && baseOk && layoutOk;
        // Another folder can still take a map whose title is no good as a name in this one.
        ChooseFolderButton.IsEnabled = mapOk;
        OkButton.IsEnabled = mapOk && folderError is null && folderProblem is null && !taken;
    }

    // The button must fit even with the longest title, so a long one is shortened in the
    // label; the full name goes into the editor when the button is used.
    private static string SuggestionText(string nextFreeName) =>
        NewProjectFolder.TrimLabel($"Use \"{nextFreeName}\"", 40);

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
    }

    private void LayoutChanged(object sender, SelectionChangedEventArgs e) => Validate();

    private void OkClick(object sender, RoutedEventArgs e)
    {
        if (!OkButton.IsEnabled) return;
        Choice = MakeChoice(inAnotherFolder: false);
        Close();
    }

    private void CancelClick(object sender, RoutedEventArgs e)
    {
        Choice = null;
        Close();
    }

    private void ChooseFolderClick(object sender, RoutedEventArgs e)
    {
        if (!ChooseFolderButton.IsEnabled) return;
        Choice = MakeChoice(inAnotherFolder: true);
        Close();
    }

    private void SuggestClick(object sender, RoutedEventArgs e)
    {
        if (kindFolder is null) return;
        try
        {
            TitleEditor.Text = NewProjectFolder.NextFreeName(kindFolder, TitleEditor.Text);
        }
        catch (Exception error) when (error is IOException or UnauthorizedAccessException)
        {
            FolderNameError.Text = $"The folder \"{kindFolder}\" can't be read, so the next free "
                + $"name can't be found: {error.Message}";
            OkButton.IsEnabled = false;
        }
    }

    private NewMapChoice MakeChoice(bool inAnotherFolder)
    {
        var layout = (LayoutPicker.SelectedItem as ComboBoxItem)?.Tag as MapTemplate;
        return new NewMapChoice(TitleEditor.Text, PackIdEditor.Text, SelectedBaseId(), layout!)
        {
            InAnotherFolder = inAnotherFolder
        };
    }
}
