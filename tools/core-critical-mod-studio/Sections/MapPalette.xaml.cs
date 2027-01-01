using System.Windows.Controls;
using CoreCriticalModStudio.Core;

namespace CoreCriticalModStudio.Sections;

/// <summary>The types that can be placed on a map. Choosing one starts placing it.</summary>
public partial class MapPalette : UserControl
{
    private const string AllCategories = "All";
    private MapEditor? editor;
    private MapSupport? support;
    private bool isRefreshing;

    public MapPalette()
    {
        InitializeComponent();
        isRefreshing = true;
        CategoryPicker.Items.Add(AllCategories);
        foreach (var category in MapObjectCatalog.Categories) CategoryPicker.Items.Add(category);
        CategoryPicker.SelectedIndex = 0;
        isRefreshing = false;
        Show(null, null);
    }

    public void Show(MapEditor? shown, MapSupport? shownSupport, string? problem = null)
    {
        SupportProblem.Text = problem ?? "";
        if (editor is not null)
        {
            editor.PlacingChanged -= ShowPlacing;
            editor.Project.Changed -= OnProjectChanged;
        }
        editor = shown;
        support = shownSupport;
        IsEnabled = editor is not null;
        if (editor is not null)
        {
            editor.PlacingChanged += ShowPlacing;
            editor.Project.Changed += OnProjectChanged;
        }
        Refresh();
    }

    private void OnProjectChanged()
    {
        // Moving objects changes nothing here.
        if (!editor!.IsDragging) Refresh();
    }

    private void Refresh()
    {
        isRefreshing = true;
        TypeList.ItemsSource = MapObjectCatalog.All.Where(Matches).Select(ToRow).ToList();
        isRefreshing = false;
        ShowPlacing();
    }

    private bool Matches(MapObjectType type)
    {
        var category = CategoryPicker.SelectedItem as string;
        return (category is null or AllCategories || type.Category == category)
            && (type.Name.Contains(SearchBox.Text, StringComparison.OrdinalIgnoreCase)
                || type.Id.Contains(SearchBox.Text, StringComparison.OrdinalIgnoreCase));
    }

    private Row ToRow(MapObjectType type)
    {
        var hint = type.Hint is null ? "" : $". {type.Hint}";
        if (editor is null || support is null)
            return new Row(type.Id, type.Name, type.Category + hint);
        var baseOperation = editor.Project.BaseOperation;
        int placed = editor.Project.Objects.Count(item => item.AssetType == type.Id);
        var problem = MapObjectCatalog.WhyNotInGame(type.Id, baseOperation, support, placed,
            editor.Project.Objects.Count(item => MapObjectCatalog.Counts(item)
                && support.ObjectsByBase.GetValueOrDefault(baseOperation)
                    ?.ContainsKey(item.AssetType) == true),
            enemiesPlaced: editor.Project.Objects.Count(
                item => MapObjectCatalog.IsMech(item.AssetType)));
        int? limit = support.ObjectsByBase.GetValueOrDefault(baseOperation)
            ?.GetValueOrDefault(type.Id);
        var used = limit is { } most ? $"{placed} of {most} used" : $"{placed} placed";
        return new Row(type.Id, type.Name, problem ?? used + hint);
    }

    private void ShowPlacing()
    {
        isRefreshing = true;
        TypeList.SelectedItem = TypeList.Items.Cast<Row>()
            .FirstOrDefault(row => row.Id == editor?.PlacingType);
        isRefreshing = false;
        PlacingNote.Text = editor?.PlacingType is { } type
            ? $"Click the map to place: {MapObjectCatalog.Find(type).Name}. "
                + "Hold Shift to place several. Esc stops."
            : "Choose a type, then click the map.";
    }

    private void FilterChanged(object sender, TextChangedEventArgs e)
    {
        if (IsInitialized) Refresh();
    }

    private void CategoryChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!isRefreshing) Refresh();
    }

    private void TypeSelected(object sender, SelectionChangedEventArgs e)
    {
        if (!isRefreshing) editor?.StartPlacing((TypeList.SelectedItem as Row)?.Id);
    }

    internal sealed record Row(string Id, string Name, string Note)
    {
        public string SpokenName => $"{Name}, {Note}";
    }
}
