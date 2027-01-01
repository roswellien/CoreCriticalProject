using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using CoreCriticalModStudio.Core;

namespace CoreCriticalModStudio.Sections;

/// <summary>Lists every object of a map, and marks the ones the game won't show.</summary>
public partial class MapOutliner : UserControl
{
    private MapEditor? editor;
    private MapSupport? support;
    private bool isRefreshing;

    public MapOutliner()
    {
        InitializeComponent();
        Show(null, null);
    }

    /// <summary>Asks the map view to show the selected objects.</summary>
    public event Action? ZoomRequested;

    public void Show(MapEditor? shown, MapSupport? shownSupport)
    {
        if (editor is not null)
        {
            editor.SelectionChanged -= ShowSelection;
            editor.Project.Changed -= OnProjectChanged;
        }
        editor = shown;
        support = shownSupport;
        IsEnabled = editor is not null;
        if (editor is not null)
        {
            editor.SelectionChanged += ShowSelection;
            editor.Project.Changed += OnProjectChanged;
        }
        Refresh();
    }

    private void OnProjectChanged()
    {
        if (!editor!.IsDragging) Refresh();
    }

    /// <summary>Reads the list again, for when a drag has ended, or when the area of the base has become known.</summary>
    public void Refresh()
    {
        isRefreshing = true;
        var rows = CreateRows();
        ObjectList.ItemsSource = rows.Where(Matches).ToList();
        int problems = rows.Count(row => row.Problem is not null);
        CountText.Text = rows.Count == 0 ? "No objects yet."
            : $"{rows.Count} {(rows.Count == 1 ? "object" : "objects")}"
                + (problems == 0 ? "" : $", {problems} not used in game");
        isRefreshing = false;
        ShowSelection();
    }

    private List<Row> CreateRows()
    {
        if (editor is null) return [];
        var outside = editor.OutsideArea().ToHashSet();
        var placed = new Dictionary<string, int>();
        int allPlaced = 0;
        int enemiesPlaced = 0;
        var rows = new List<Row>();
        foreach (var item in editor.Project.Objects)
        {
            int before = placed.GetValueOrDefault(item.AssetType);
            placed[item.AssetType] = before + 1;
            var problem = outside.Contains(item) ? "Outside the area in which the game holds objects."
                : support is null ? null
                : MapObjectCatalog.WhyNotInGame(
                    item.AssetType, editor.Project.BaseOperation, support, before, allPlaced,
                    item.IsTrigger ? item.TriggerAction : null, item.Faction, enemiesPlaced);
            if (problem is null && MapObjectCatalog.Counts(item)) allPlaced++;
            if (MapObjectCatalog.IsMech(item.AssetType)) enemiesPlaced++;
            rows.Add(new Row(item, problem));
        }
        return rows;
    }

    private bool Matches(Row row) =>
        new[] { row.Title, row.Item.AssetType, row.Item.Faction, row.Item.AssetId }
            .Any(text => text.Contains(FilterBox.Text, StringComparison.OrdinalIgnoreCase));

    private void ShowSelection()
    {
        isRefreshing = true;
        ObjectList.SelectedItems.Clear();
        foreach (var row in ObjectList.Items.Cast<Row>())
        {
            if (editor!.Selection.Contains(row.Item)) ObjectList.SelectedItems.Add(row);
        }
        if (ObjectList.SelectedItems.Count == 1) ObjectList.ScrollIntoView(ObjectList.SelectedItem);
        isRefreshing = false;
        bool hasSelection = editor is { Selection.Count: > 0 };
        ZoomButton.IsEnabled = DuplicateButton.IsEnabled = DeleteButton.IsEnabled = hasSelection;
    }

    private void ListSelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (!isRefreshing)
            editor?.Select(ObjectList.SelectedItems.Cast<Row>().Select(row => row.Item));
    }

    private void FilterChanged(object sender, TextChangedEventArgs e)
    {
        if (IsInitialized) Refresh();
    }

    private void ZoomClicked(object sender, RoutedEventArgs e) => ZoomRequested?.Invoke();

    private void ListDoubleClicked(object sender, MouseButtonEventArgs e) => ZoomRequested?.Invoke();

    private void DuplicateClicked(object sender, RoutedEventArgs e) => editor?.DuplicateSelection();

    private void DeleteClicked(object sender, RoutedEventArgs e) => editor?.DeleteSelection();

    internal sealed record Row(MapObject Item, string? Problem)
    {
        public string Title => (Problem is null ? "" : "⚠ ")
            + (Item.Name.Length == 0 ? Item.AssetId : Item.Name);

        public string Details => MapObjectCatalog.Find(Item.AssetType).Name
            + ", " + Item.Faction;

        public string SpokenName => $"{Title}, {Details}" + (Problem is null ? "" : $". {Problem}");
    }
}
