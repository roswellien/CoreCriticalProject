using System.Globalization;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Input;
using System.Windows.Media;
using CoreCriticalModStudio.Core;

namespace CoreCriticalModStudio.Sections;

/// <summary>Edits a map's light, sky, fog and weather.</summary>
public partial class MapAtmospherePanel : UserControl
{
    private readonly List<Row> rows = [];
    private MapLighting? lighting;
    private MapSupport? support;
    private bool isRefreshing;

    public MapAtmospherePanel()
    {
        InitializeComponent();
        // One drag, click or held key is one undo step, and the next is another.
        TimeSlider.AddHandler(
            Thumb.DragCompletedEvent, new DragCompletedEventHandler((_, _) => lighting?.EndMerge()));
        TimeSlider.PreviewMouseUp += (_, _) => lighting?.EndMerge();
        TimeSlider.PreviewKeyUp += (_, _) => lighting?.EndMerge();
        Show(null, null);
    }

    private sealed record Row(MapLightingField Field, IReadOnlyList<TextBox> Boxes, CheckBox? Switch,
        Border? Swatch, TextBlock Error)
    {
        public bool IsEdited { get; set; }
    }

    /// <summary>The light to show in the map view. Null means the view's own.</summary>
    public event Action<MapLight?>? LightChanged;

    /// <param name="problem">What to say about the lighting above its values, or null.</param>
    public void Show(MapLighting? shown, MapSupport? shownSupport, string? problem = null)
    {
        lighting = shown;
        support = shownSupport;
        IsEnabled = lighting is not null;
        LoadProblem.Text = problem ?? "";
        Rebuild();
        Refresh();
    }

    /// <summary>Reads the project again, for undo, redo and other edits.</summary>
    public void Refresh()
    {
        isRefreshing = true;
        bool isOwn = lighting?.IsOwn == true;
        // Hiding a box takes the cursor out of it, which must not store its text and with that
        // turn the map's own lighting on again.
        if (!isOwn)
            foreach (var row in rows) row.IsEdited = false;
        BaseSwitch.IsChecked = lighting is not null && !isOwn;
        OwnFields.Visibility = isOwn ? Visibility.Visible : Visibility.Collapsed;
        CorrectedNote.Text = lighting?.CorrectedNote ?? "";
        CorrectedNote.Visibility = CorrectedNote.Text.Length > 0
            ? Visibility.Visible : Visibility.Collapsed;
        if (isOwn)
        {
            TimeSlider.Value = Math.Clamp(lighting!.TimeOfDay, 0, TimeSlider.Maximum);
            ShowTime(lighting.TimeOfDay);
            ProblemList.ItemsSource = lighting.Problems();
            foreach (var row in rows.Where(row => !row.IsEdited)) ShowValue(row);
        }
        isRefreshing = false;
        LightChanged?.Invoke(lighting is null ? null : MapLight.From(lighting));
    }

    /// <summary>Stores the numbers that are still being typed.</summary>
    public void CommitPending()
    {
        foreach (var row in rows.Where(row => row.IsEdited).ToList()) Commit(row);
    }

    /// <summary>Forgets typed values that aren't stored. Returns whether there were any.</summary>
    public bool DiscardTyping()
    {
        var typed = rows.Where(row => row.IsEdited).ToList();
        foreach (var row in typed) row.IsEdited = false;
        if (typed.Count > 0) Refresh();
        return typed.Count > 0;
    }

    public bool HasTyping => rows.Any(row => row.IsEdited);

    internal IReadOnlyList<TextBox> BoxesFor(string field) =>
        rows.Single(row => row.Field.Name == field).Boxes;

    internal string ErrorFor(string field) =>
        rows.Single(row => row.Field.Name == field).Error.Text;

    internal Border? SwatchFor(string field) =>
        rows.Single(row => row.Field.Name == field).Swatch;

    private void Rebuild()
    {
        rows.Clear();
        Groups.Children.Clear();
        isRefreshing = true;
        PresetPicker.Items.Clear();
        if (lighting is not null)
        {
            TimeSlider.TickFrequency = TimeSlider.SmallChange = lighting.Choices.HoursPerStep;
            TimeSlider.LargeChange = 1;
            TimeSlider.Maximum = 24 - lighting.Choices.HoursPerStep;
            foreach (var preset in lighting.Choices.Presets) PresetPicker.Items.Add(preset.Title);
            foreach (var group in lighting.Choices.Fields.GroupBy(field => field.Group))
                AddGroup(group.Key, group);
        }
        isRefreshing = false;
    }

    private void AddGroup(string? group, IEnumerable<MapLightingField> fields)
    {
        Groups.Children.Add(new TextBlock
        {
            Text = MapLightingNames.OfGroup(group), FontWeight = FontWeights.SemiBold,
            Margin = new Thickness(0, 10, 0, 4)
        });
        if (NoteFor(group) is { } note)
        {
            Groups.Children.Add(new TextBlock
            {
                Text = note, TextWrapping = TextWrapping.Wrap, FontSize = 11,
                Foreground = (Brush)FindResource("BrushMuted"), Margin = new Thickness(0, 0, 0, 4)
            });
        }
        foreach (var field in fields) AddRow(field);
    }

    /// <summary>Whether the game uses these fields, and what it needs for that.</summary>
    private string? NoteFor(string? group)
    {
        if (support is null) return null;
        // A field without a row in the support table hasn't been shown to work.
        if (group is null || !support.Fields.TryGetValue("lighting." + group, out var state))
            return support.States.GetValueOrDefault("saved");
        // That it simply works needs no note.
        return state.Note == support.States.GetValueOrDefault("game") ? null : state.Note;
    }

    private void AddRow(MapLightingField field)
    {
        var name = MapLightingNames.Of(field.Name);
        var panel = new StackPanel { Margin = new Thickness(0, 0, 0, 6) };
        var error = new TextBlock { Style = (Style)FindResource("StudioErrorText") };
        AutomationProperties.SetName(error, name + " error");
        if (field.Count == 0)
        {
            var box = new CheckBox { Content = name, Foreground = (Brush)FindResource("BrushInk") };
            box.Click += (_, _) => lighting!.Set(field.Name, box.IsChecked == true, $"Change {name}");
            panel.Children.Add(box);
            rows.Add(new Row(field, [], box, null, error));
        }
        else
        {
            panel.Children.Add(new TextBlock { Text = name });
            var line = new StackPanel { Orientation = Orientation.Horizontal };
            var boxes = Enumerable.Range(0, field.Count).Select(index => new TextBox
            {
                Width = field.Count == 1 ? 90 : 54, Margin = new Thickness(0, 0, 4, 0),
                Style = (Style)FindResource("StudioTextBox")
            }).ToList();
            bool isColour = field.Name.EndsWith("_color") || field.Name == "sky_tint";
            var swatch = isColour ? new Border
            {
                Width = 22, BorderThickness = new Thickness(1),
                BorderBrush = (Brush)FindResource("BrushMuted")
            } : null;
            var row = new Row(field, boxes, null, swatch, error);
            string[] parts = ["red", "green", "blue"];
            for (int index = 0; index < boxes.Count; index++)
            {
                AutomationProperties.SetName(
                    boxes[index], boxes.Count == 1 ? name : $"{name}, {parts[index]}");
                ListenTo(row, boxes[index]);
                line.Children.Add(boxes[index]);
            }
            if (swatch is not null) line.Children.Add(swatch);
            panel.Children.Add(line);
            rows.Add(row);
        }
        panel.Children.Add(error);
        Groups.Children.Add(panel);
    }

    private void ListenTo(Row row, TextBox box)
    {
        box.TextChanged += (_, _) =>
        {
            if (!isRefreshing) row.IsEdited = true;
        };
        box.LostKeyboardFocus += (_, e) =>
        {
            // Leaving one box for another of the same row doesn't commit yet, so a colour with
            // three boxes is one undo step, and an unreadable value can still be filled in.
            if (e.NewFocus is TextBox other && row.Boxes.Contains(other)) return;
            Commit(row);
        };
        box.KeyDown += (_, pressed) =>
        {
            if (pressed.Key == Key.Enter) Commit(row);
            else if (pressed.Key == Key.Escape && row.IsEdited)
            {
                row.IsEdited = false;
                Refresh();
            }
            else return;
            pressed.Handled = true;
        };
    }

    private void Commit(Row row)
    {
        // A row that is gone belongs to a project that was closed.
        if (!row.IsEdited || lighting is null || !rows.Contains(row)) return;
        row.IsEdited = false;
        row.Error.Text = "";
        var numbers = new List<double>();
        foreach (var box in row.Boxes)
        {
            if (MapObjectFields.TryReadNumber(box.Text, out var number)
                && number >= row.Field.Least && number <= row.Field.Most)
            {
                numbers.Add(number);
                continue;
            }
            Refresh();
            row.Error.Text = string.Create(CultureInfo.InvariantCulture,
                $"Enter {row.Field.Least:0.##} to {row.Field.Most:0.##}. The old value was kept.");
            return;
        }
        lighting.Set(row.Field.Name, [.. numbers], $"Change {MapLightingNames.Of(row.Field.Name)}");
        // An edit that changes nothing raises no event, so the text is put in its usual form here.
        Refresh();
    }

    private void ShowValue(Row row)
    {
        row.Error.Text = "";
        if (row.Switch is not null)
        {
            row.Switch.IsChecked = lighting!.Flag(row.Field.Name);
            return;
        }
        var numbers = lighting!.Numbers(row.Field.Name);
        for (int index = 0; index < row.Boxes.Count; index++)
            row.Boxes[index].Text = numbers is not null && index < numbers.Length
                ? numbers[index].ToString("0.####", CultureInfo.InvariantCulture) : "";
        // A colour that isn't readable loses its swatch too.
        if (row.Swatch is not null)
            row.Swatch.Background = numbers is { Length: 3 }
                ? new SolidColorBrush(Color.FromRgb(
                    Shade(numbers[0]), Shade(numbers[1]), Shade(numbers[2])))
                : null;
    }

    private static byte Shade(double part) => (byte)Math.Round(Math.Clamp(part, 0, 1) * 255);

    private void ShowTime(double hour)
    {
        int minutes = (int)Math.Round(hour * 60);
        TimeText.Text = $"Time of day: {minutes / 60:00}:{minutes % 60:00}";
    }

    private void BaseSwitched(object sender, RoutedEventArgs e)
    {
        if (BaseSwitch.IsChecked == true) lighting?.UseBase();
        else lighting?.UseOwn();
        Refresh();
    }

    private void PresetSelected(object sender, SelectionChangedEventArgs e)
    {
        if (isRefreshing || lighting is null || PresetPicker.SelectedIndex < 0) return;
        var preset = lighting.Choices.Presets[PresetPicker.SelectedIndex];
        lighting.Apply(preset.Values, $"Use the lighting preset {preset.Title}");
        // Cleared, so that the same preset can be chosen again after some values were changed.
        isRefreshing = true;
        PresetPicker.SelectedIndex = -1;
        isRefreshing = false;
        Refresh();
    }

    private void TimeChanged(object sender, RoutedPropertyChangedEventArgs<double> e)
    {
        if (isRefreshing || lighting is null) return;
        int step = (int)Math.Round(TimeSlider.Value / lighting.Choices.HoursPerStep);
        lighting.Apply(lighting.Choices.Day[Math.Clamp(step, 0, lighting.Choices.Day.Count - 1)],
            "Change the time of day", "time-of-day");
        Refresh();
    }
}
