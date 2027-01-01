using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Media;
using CoreCriticalModStudio.Core;

namespace CoreCriticalModStudio.Sections;

/// <summary>
/// Shows and edits the fields of the selected objects. With several selected, a field shows the
/// value they share, or nothing when they differ, and an edit changes all of them.
/// </summary>
public partial class MapInspector : UserControl
{
    private readonly List<Row> rows = [];
    private readonly List<(TextBlock Note, List<MapObjectField> Group)> notes = [];
    private MapEditor? editor;
    private MapSupport? support;
    private bool isRefreshing;

    public MapInspector()
    {
        InitializeComponent();
        Show(null, null);
    }

    public void Show(MapEditor? shown, MapSupport? shownSupport)
    {
        if (editor is not null)
        {
            editor.SelectionChanged -= Rebuild;
            editor.Project.Changed -= RefreshValues;
        }
        editor = shown;
        support = shownSupport;
        if (editor is not null)
        {
            editor.SelectionChanged += Rebuild;
            editor.Project.Changed += RefreshValues;
        }
        Rebuild();
    }

    /// <summary>Which way is north on the shown world, or null while that isn't known.</summary>
    public bool? IsNorthPositiveZ { get; set; }

    /// <summary>Checks again whether the ground is known.</summary>
    public void RefreshGround()
    {
        foreach (var row in rows) ShowDirection(row);
        bool hasGround = editor?.Ground is not null;
        GroundButton.IsEnabled = hasGround;
        GroundButton.ToolTip = hasGround
            ? "Moves the objects up or down to the ground, plus their height above it."
            : "The ground isn't loaded, so its height isn't known.";
    }

    /// <summary>Stores the number or text that is still being typed.</summary>
    public void CommitPending()
    {
        foreach (var row in rows.Where(row => row.IsEdited).ToList()) Commit(row);
    }

    /// <summary>Forgets values that are typed but not stored. Returns whether there were any.</summary>
    public bool DiscardTyping()
    {
        var typed = rows.Where(row => row.IsEdited).ToList();
        foreach (var row in typed) row.IsEdited = false;
        if (typed.Count > 0) RefreshValues();
        return typed.Count > 0;
    }

    public bool HasTyping => rows.Any(row => row.IsEdited);

    internal Control EditorFor(string key) => rows.Single(row => row.Field.Key == key).Control;

    internal string ErrorFor(string key) => rows.Single(row => row.Field.Key == key).Error.Text;

    private void Rebuild()
    {
        rows.Clear();
        notes.Clear();
        Fields.Children.Clear();
        var selected = editor?.Selection ?? [];
        GroundButton.Visibility = selected.Count > 0 ? Visibility.Visible : Visibility.Collapsed;
        RefreshGround();
        Heading.Text = selected.Count switch
        {
            0 => "Select an object on the map or in the list.",
            1 => $"{MapObjectCatalog.Find(selected[0].AssetType).Name} ({selected[0].AssetId})",
            _ => $"{selected.Count} objects selected"
        };
        if (selected.Count == 0) return;

        var types = selected.Select(item => item.AssetType).Distinct().ToList();
        // Only fields that every selected object has, so an edit never adds a meaningless one.
        var shared = MapObjectFields.All.Where(
            field => types.All(type => MapObjectFields.AppliesTo(field, type)));
        foreach (var group in shared.GroupBy(field => field.Group))
        {
            Fields.Children.Add(new TextBlock
            {
                Text = group.Key, FontWeight = FontWeights.SemiBold, Margin = new Thickness(0, 4, 0, 4)
            });
            var note = new TextBlock
            {
                TextWrapping = TextWrapping.Wrap, FontSize = 11,
                Foreground = (Brush)FindResource("BrushMuted"), Margin = new Thickness(0, 0, 0, 4)
            };
            Fields.Children.Add(note);
            notes.Add((note, group.ToList()));
            foreach (var field in group) AddRow(field, types);
        }
        RefreshValues();
    }

    // One note for the group. It names the fields when the game uses only some of them.
    private string? FindUnusedNote(List<MapObjectField> group)
    {
        if (support is null) return null;
        var unused = group.Where(field => !editor!.Selection.All(item => item.IsTrigger
            // What a trigger does decides whether the game can use it, and with it its place.
            ? MapObjectCatalog.TriggerWorks(support, item.TriggerAction)
            : support.Fields.TryGetValue(
                MapObjectFields.SupportRow(field, item.AssetType), out var state)
                && state.WorksInGame)).ToList();
        if (unused.Count == 0) return null;
        var saved = support.States.GetValueOrDefault("saved");
        return unused.Count == group.Count ? saved
            : $"{string.Join(", ", unused.Select(field => field.Name))}: {saved}";
    }

    // A number of degrees says little, so this adds where the game's compass would point.
    private void ShowDirection(Row row)
    {
        if (row.Field.Key != MapFields.YawDegrees) return;
        var turns = editor!.Selection.Select(item => item.YawDegrees).Distinct().ToList();
        row.Hint.Text = IsNorthPositiveZ is { } north && turns.Count == 1
            ? $"Turned to {MapCompass.PointFor(turns[0], north)} on the compass." : "";
    }

    private void AddRow(MapObjectField field, IReadOnlyList<string> types)
    {
        var control = CreateControl(field, types);
        AutomationProperties.SetName(control, field.Name);
        var error = new TextBlock { Style = (Style)FindResource("StudioErrorText") };
        AutomationProperties.SetName(error, field.Name + " error");
        var hint = new TextBlock
        {
            FontSize = 11, Foreground = (Brush)FindResource("BrushMuted")
        };
        var row = new Row(field, control, error, hint);
        rows.Add(row);

        var panel = new StackPanel { Margin = new Thickness(0, 0, 0, 6) };
        if (field.Kind != MapFieldKind.Switch)
        {
            panel.Children.Add(new Label
            {
                Content = field.Name, Target = control, Style = (Style)FindResource("StudioLabel")
            });
        }
        panel.Children.Add(control);
        if (field.Key == MapFields.YawDegrees) panel.Children.Add(hint);
        panel.Children.Add(error);
        Fields.Children.Add(panel);
        ListenTo(row);
    }

    private Control CreateControl(MapObjectField field, IReadOnlyList<string> types)
    {
        switch (field.Kind)
        {
            case MapFieldKind.Choice:
                var picker = new ComboBox { Style = (Style)FindResource("StudioComboBox") };
                foreach (var choice in MapObjectFields.ChoicesFor(field, types))
                    picker.Items.Add(new ComboBoxItem { Content = choice.Name, Tag = choice.Value });
                return picker;
            case MapFieldKind.Switch:
                return new CheckBox
                {
                    Content = field.Name, Foreground = (Brush)FindResource("BrushInk")
                };
            default:
                return new TextBox { Style = (Style)FindResource("StudioTextBox") };
        }
    }

    private void ListenTo(Row row)
    {
        switch (row.Control)
        {
            case ComboBox picker:
                picker.SelectionChanged += (_, _) =>
                {
                    if (!isRefreshing && picker.SelectedItem is ComboBoxItem { Tag: string value })
                        Store(row, JsonValue.Create(value));
                };
                break;
            case CheckBox box:
                box.Click += (_, _) => Store(row, JsonValue.Create(box.IsChecked == true));
                break;
            case TextBox box:
                box.TextChanged += (_, _) =>
                {
                    if (!isRefreshing) row.IsEdited = true;
                };
                box.LostKeyboardFocus += (_, _) => Commit(row);
                box.KeyDown += (_, pressed) => HandleTextKey(row, pressed);
                break;
        }
    }

    private void HandleTextKey(Row row, KeyEventArgs pressed)
    {
        if (pressed.Key == Key.Enter)
        {
            Commit(row);
            pressed.Handled = true;
        }
        else if (pressed.Key == Key.Escape && row.IsEdited)
        {
            row.IsEdited = false;
            RefreshValues();
            pressed.Handled = true;
        }
    }

    private void Commit(Row row)
    {
        // A row that is gone belongs to objects that are no longer selected.
        if (!row.IsEdited || editor is null || !rows.Contains(row)) return;
        row.IsEdited = false;
        var (value, problem) = row.Field.Parse(((TextBox)row.Control).Text);
        if (problem is null) Store(row, value);
        else ShowProblem(row, problem);
    }

    private void Store(Row row, JsonNode? value)
    {
        if (editor is null || editor.Selection.Count == 0) return;
        row.Error.Text = "";
        string? problem = null;
        switch (row.Field.Key)
        {
            case MapFields.X or MapFields.Y or MapFields.Z:
                problem = editor.SetCoordinate(row.Field.Key, value!.GetValue<double>());
                break;
            case MapFields.YawDegrees:
                editor.SetYaw(value!.GetValue<double>());
                break;
            case MapFields.HeightOffset:
                editor.SetHeightOffset(value!.GetValue<double>());
                break;
            default:
                editor.Project.SetField(
                    editor.Selection.ToList(), row.Field.Key, value, $"Change {row.Field.Name}");
                break;
        }
        if (problem is not null) ShowProblem(row, problem);
        // An edit that changes nothing raises no event, so the text is put in its usual form here.
        else RefreshValues();
    }

    // The project keeps the old value, so the box goes back to it and the message says why.
    private void ShowProblem(Row row, string problem)
    {
        RefreshValues();
        row.Error.Text = $"{problem} The old value was kept.";
    }

    private void RefreshValues()
    {
        if (editor is null || editor.Selection.Count == 0) return;
        isRefreshing = true;
        foreach (var (note, group) in notes)
        {
            note.Text = FindUnusedNote(group) ?? "";
            note.Visibility = note.Text.Length > 0 ? Visibility.Visible : Visibility.Collapsed;
        }
        foreach (var row in rows.Where(row => !row.IsEdited))
        {
            ShowDirection(row);
            var values = editor.Selection
                .Select(item => MapObjectFields.Read(row.Field, item)).Distinct().ToList();
            string? shared = values.Count == 1 ? values[0] : null;
            switch (row.Control)
            {
                case TextBox box:
                    box.Text = shared ?? "";
                    box.ToolTip = shared is null ? "The selected objects differ." : null;
                    break;
                case CheckBox box:
                    box.IsChecked = shared is null ? null : shared == "true";
                    break;
                case ComboBox picker:
                    ShowChoice(picker, shared, RefusedNote(row, shared));
                    break;
            }
        }
        isRefreshing = false;
    }

    // A saved side that the builder refuses for a mech stays visible, and says so.
    private string? RefusedNote(Row row, string? shared) =>
        row.Field.Key == MapFields.Faction && shared is not null && shared != "enemy"
        && editor!.Selection.All(item => MapObjectCatalog.IsMech(item.AssetType))
            ? "the game only takes enemy mechs" : null;

    private static void ShowChoice(ComboBox picker, string? value, string? refusedNote = null)
    {
        foreach (var old in picker.Items.Cast<ComboBoxItem>()
            .Where(option => option.Name == "Unknown").ToList()) picker.Items.Remove(old);
        var options = picker.Items.Cast<ComboBoxItem>().ToList();
        // A value from another tool is shown as it is, and stays until someone picks another.
        if (!string.IsNullOrEmpty(value) && options.All(option => (string)option.Tag != value))
        {
            var unknown = new ComboBoxItem
            {
                Name = "Unknown",
                Content = refusedNote is null ? value : $"{value} (refused: {refusedNote})",
                Tag = value
            };
            picker.Items.Add(unknown);
            options.Add(unknown);
        }
        picker.SelectedItem = options.FirstOrDefault(option => (string)option.Tag == value);
    }

    private void SetOnGround(object sender, RoutedEventArgs e) => editor?.SetOnGround();

    private sealed class Row(
        MapObjectField field, Control control, TextBlock error, TextBlock hint)
    {
        public MapObjectField Field { get; } = field;
        public Control Control { get; } = control;
        public TextBlock Error { get; } = error;
        public TextBlock Hint { get; } = hint;

        /// <summary>Whether the box holds typing that isn't stored yet.</summary>
        public bool IsEdited { get; set; }
    }
}
