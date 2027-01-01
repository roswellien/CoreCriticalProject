using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Input;
using CoreCriticalModStudio.Core;

namespace CoreCriticalModStudio.Sections;

/// <summary>Edits what a mission asks of the player: goals and briefing.</summary>
public partial class MapMissionPanel : UserControl
{
    private MapMission? mission;
    private MapSupport? support;
    private string? supportProblem;
    private bool isRefreshing;
    private bool isTyping;
    private int typingRuns;

    public MapMissionPanel()
    {
        InitializeComponent();
        foreach (var choice in MapMission.MusicChoices)
            MusicPicker.Items.Add(new ComboBoxItem { Content = choice.Name, Tag = choice.Value });
        Show(null, null);
    }

    internal sealed record Special(string Id, string Name, string Details);

    /// <summary>The player's mech editor at the end of the Mission tab.</summary>
    internal MapLoadoutPanel Loadout => LoadoutEditor;

    /// <summary>Asks for an object to be selected, by its id.</summary>
    public event Action<string>? ObjectRequested;

    /// <summary>Says why something that was asked for wasn't done.</summary>
    public event Action<string>? Refused;

    /// <summary>Gives the one selected object, which can become the target of a goal.</summary>
    public Func<MapObject?> SelectedObject { get; set; } = () => null;

    /// <param name="problem">Why it isn't known what works in the game, or null.</param>
    public void Show(MapMission? shown, MapSupport? shownSupport, string? problem = null)
    {
        supportProblem = problem;
        mission = shown;
        support = shownSupport;
        IsEnabled = mission is not null;
        GoalsNote.Text = UnusedNote("objectives");
        BriefingNote.Text = NoteOf("briefing");
        // No row of the support table names the music, because the game doesn't read it yet.
        MusicNote.Text = UnusedNote("music");
        Refresh();
    }

    /// <summary>Reads the project again, for undo, redo and other edits.</summary>
    public void Refresh()
    {
        // The goal that is being typed must keep its text box, with the cursor in it.
        if (isTyping) return;
        isRefreshing = true;
        ShowGoals(MapMission.Primary, PrimaryGoals);
        ShowGoals(MapMission.Secondary, SecondaryGoals);
        var briefing = (mission?.Briefing ?? "").ReplaceLineEndings();
        if (BriefingBox.Text != briefing) BriefingBox.Text = briefing;
        ShowChoice(MusicPicker, mission?.Music ?? "");
        SpecialList.ItemsSource = mission is null ? null : Specials(mission.Project).ToList();
        ShowHeadings();
        ShowEnemiesNote();
        LoadoutEditor.Refresh();
        isRefreshing = false;
    }

    // Placing one enemy changes more than that one object, so this says what else it does.
    private void ShowEnemiesNote()
    {
        bool hasGoals = mission is not null && (mission.Goals(MapMission.Primary).Count > 0
            || mission.Goals(MapMission.Secondary).Count > 0 || mission.HasMarkedObject);
        bool placesEnemies = UnusedNote("enemies").Length == 0
            && mission?.Project.Objects.Any(item => MapObjectCatalog.IsMech(item.AssetType)) == true;
        if (supportProblem is not null)
        {
            EnemiesNote.Text = "";
            return;
        }
        EnemiesNote.Text = placesEnemies
            ? "The enemy mechs of this map replace those of its base mission."
                + (hasGoals ? "" : " Without goals here, the goal is to destroy them all.")
            : "The map keeps the enemies of its base mission."
                + (hasGoals ? "" : " Without goals here, it keeps its goals too.");
    }

    // A closed heading still says how much stands below it.
    private void ShowHeadings()
    {
        var primary = mission?.Goals(MapMission.Primary) ?? [];
        var secondary = mission?.Goals(MapMission.Secondary) ?? [];
        bool lacksPrimary = mission?.LacksPrimaryGoal == true;
        GoalsProblem.Text = lacksPrimary
            ? "The mission can't be won with only secondary goals. Add a primary goal." : "";
        bool hasProblem = lacksPrimary || primary.Concat(secondary).Any(goal => goal.Problem is not null);
        GoalsSection.Header = MapLoadoutPanel.Heading(
            "Goals", primary.Count + secondary.Count, hasProblem, GoalsNote.Text);
        BriefingSection.Header = MapLoadoutPanel.Heading(
            "Briefing", 0, mission?.BriefingProblem is not null, UnusedNote("briefing"));
        BriefingProblem.Text = mission?.BriefingProblem ?? "";
        MusicSection.Header = MapLoadoutPanel.Heading(
            "Music", 0, false, MusicNote.Text);
        TriggersSection.Header = MapLoadoutPanel.Heading(
            "Triggers and marked objects", SpecialList.Items.Count, false, "");
    }

    /// <summary>Stores the loadout numbers that are still being typed.</summary>
    public void CommitPending() => LoadoutEditor.CommitPending();

    /// <summary>What the game does with this part, or an empty text when it simply works.</summary>
    private string NoteOf(string row) =>
        support is not null && support.Fields.TryGetValue(row, out var state)
            && state.Note != support.States.GetValueOrDefault("game") ? state.Note : UnusedNote(row);

    private string UnusedNote(string row) =>
        supportProblem ?? (support is null || support.Fields.TryGetValue(row, out var state) && state.WorksInGame
            ? "" : support.States.GetValueOrDefault("saved") ?? "");

    private static IEnumerable<Special> Specials(MapProject project)
    {
        foreach (var item in project.Objects)
        {
            if (item.IsTrigger)
            {
                var field = MapObjectFields.All.Single(one => one.Key == MapFields.TriggerAction);
                var action = field.Choices!.FirstOrDefault(one => one.Value == item.TriggerAction)?.Name
                    ?? $"{item.TriggerAction} (not known)";
                yield return new Special(item.AssetId, MapMission.NameOf(item),
                    $"{action}, within {item.TriggerRadius:0} m"
                        + (item.TriggerMessage.Length == 0 ? "." : $": \"{item.TriggerMessage}\""));
            }
            else if (item.IsObjective)
            {
                var reason = MapMission.WhyNoGoal(item);
                yield return new Special(item.AssetId, MapMission.NameOf(item),
                    "Marked as an objective." + (reason is null ? "" : $" {reason}"));
            }
        }
    }

    private void ShowGoals(string kind, StackPanel panel)
    {
        // Undo replaces the boxes too. The one with the cursor gets it back, or the next letters
        // would act as keys of the map.
        int typedIn = panel.Children.Cast<StackPanel>().ToList()
            .FindIndex(goal => goal.Children[0].IsFocused);
        int cursor = typedIn < 0 ? 0 : GoalText(panel, typedIn).CaretIndex;
        panel.Children.Clear();
        if (mission is null) return;
        var goals = mission.Goals(kind);
        var targets = mission.Targets();
        for (int index = 0; index < goals.Count; index++)
            panel.Children.Add(CreateGoal(kind, index, goals.Count, goals[index], targets));
        if (typedIn < 0 || typedIn >= goals.Count) return;
        var box = GoalText(panel, typedIn);
        box.Focus();
        box.CaretIndex = Math.Min(cursor, box.Text.Length);
    }

    private static TextBox GoalText(StackPanel goals, int index) =>
        (TextBox)((StackPanel)goals.Children[index]).Children[0];

    private StackPanel CreateGoal(string kind, int index, int count, MapGoal goal,
        IReadOnlyList<MapGoalTarget> targets)
    {
        var name = $"{kind} goal {index + 1}";
        var panel = new StackPanel { Margin = new Thickness(0, 0, 0, 8) };
        var text = new TextBox
        {
            Text = goal.Text, TextWrapping = TextWrapping.Wrap,
            Style = (Style)FindResource("StudioTextBox")
        };
        AutomationProperties.SetName(text, $"Text of {name}");
        text.TextChanged += (_, _) => StoreTyped(() =>
            mission!.SetText(kind, index, text.Text, $"{kind}-goal-{index}-{typingRuns}"));
        text.LostKeyboardFocus += EndTyping;
        panel.Children.Add(text);

        var target = new ComboBox
        {
            Margin = new Thickness(0, 2, 0, 2), Style = (Style)FindResource("StudioComboBox")
        };
        AutomationProperties.SetName(target, $"Target of {name}");
        foreach (var one in targets)
            target.Items.Add(new ComboBoxItem { Content = one.Name, Tag = one.Value });
        ShowChoice(target, goal.Target);
        target.SelectionChanged += (_, _) =>
        {
            if (!isRefreshing && target.SelectedItem is ComboBoxItem { Tag: string value })
                mission!.SetTarget(kind, index, value);
        };
        panel.Children.Add(target);

        var buttons = new WrapPanel();
        buttons.Children.Add(CreateButton("Use selected", $"Aim {name} at the selected object", true,
            () => UseSelected(kind, index)));
        buttons.Children.Add(CreateButton("↑", $"Move {name} up", index > 0,
            () => mission!.Move(kind, index, -1)));
        buttons.Children.Add(CreateButton("↓", $"Move {name} down", index < count - 1,
            () => mission!.Move(kind, index, 1)));
        buttons.Children.Add(CreateButton("Remove", $"Remove {name}", true,
            () => mission!.Remove(kind, index)));
        panel.Children.Add(buttons);
        if (goal.Problem is not null)
        {
            panel.Children.Add(new TextBlock
            {
                Text = goal.Problem, Style = (Style)FindResource("StudioErrorText")
            });
        }
        return panel;
    }

    private Button CreateButton(string text, string spokenName, bool isEnabled, Action action)
    {
        var button = new Button
        {
            Content = text, IsEnabled = isEnabled, Padding = new Thickness(8, 2, 8, 2),
            Margin = new Thickness(0, 0, 4, 0), ToolTip = spokenName,
            Style = (Style)FindResource("StudioButton")
        };
        AutomationProperties.SetName(button, spokenName);
        button.Click += (_, _) => action();
        return button;
    }

    // A value this version doesn't know stays as it is, and is shown as what it is.
    private static void ShowChoice(ComboBox picker, string value)
    {
        foreach (var old in picker.Items.OfType<ComboBoxItem>().Where(item => item.Name == "Unknown")
            .ToList()) picker.Items.Remove(old);
        var known = picker.Items.OfType<ComboBoxItem>().FirstOrDefault(item => (string)item.Tag == value);
        if (known is null && value.Length > 0)
        {
            known = new ComboBoxItem { Name = "Unknown", Content = $"{value} (not known)", Tag = value };
            picker.Items.Add(known);
        }
        picker.SelectedItem = known;
    }

    private void UseSelected(string kind, int index)
    {
        if (SelectedObject() is not { } item)
            Refused?.Invoke("Select one object on the map first.");
        else if (MapMission.WhyNoGoal(item) is { } reason)
            Refused?.Invoke(reason);
        else
            mission!.SetTarget(kind, index, item.AssetId);
    }

    // All letters typed in a row in one box are one undo step.
    private void StoreTyped(Action store)
    {
        if (isRefreshing || mission is null) return;
        isTyping = true;
        try { store(); }
        finally { isTyping = false; }
    }

    private void EndTyping(object sender, KeyboardFocusChangedEventArgs e) => typingRuns++;

    private void BriefingChanged(object sender, TextChangedEventArgs e)
    {
        StoreTyped(() => mission!.SetBriefing(BriefingBox.Text, $"briefing-{typingRuns}"));
        if (!isRefreshing) ShowHeadings();
    }

    private void MusicSelected(object sender, SelectionChangedEventArgs e)
    {
        if (!isRefreshing && mission is not null
            && MusicPicker.SelectedItem is ComboBoxItem { Tag: string track }) mission.SetMusic(track);
    }

    private void AddPrimary(object sender, RoutedEventArgs e) => mission?.Add(MapMission.Primary);
    private void AddSecondary(object sender, RoutedEventArgs e) => mission?.Add(MapMission.Secondary);

    /// <summary>Follows the map, so that a click on the row of another object always counts.</summary>
    public void ShowSelected(string? id)
    {
        bool wasRefreshing = isRefreshing;
        isRefreshing = true;
        SpecialList.SelectedItem = SpecialList.Items.OfType<Special>()
            .FirstOrDefault(special => special.Id == id);
        isRefreshing = wasRefreshing;
    }

    private void SpecialSelected(object sender, SelectionChangedEventArgs e)
    {
        if (!isRefreshing && SpecialList.SelectedItem is Special special)
            ObjectRequested?.Invoke(special.Id);
    }
}
