using System.IO;
using System.Runtime.CompilerServices;
using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Controls;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Sections;

internal static class MapMissionChecks
{
    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    private static MapProject NewProject(string folder)
    {
        var project = MapProject.Create(folder, MapProject.NewDocument("raid", "Raid", "c1"));
        foreach (var (id, type) in new[]
            { ("p_spawn", "spawn"), ("bunker_1", "bunker"), ("zone", "trig_evac") })
            project.Add(new JsonObject
            {
                ["asset_id"] = id, ["asset_type"] = type, ["name"] = "", ["x"] = 0, ["y"] = 0,
                ["z"] = 0, ["trigger_action"] = "evac_complete"
            });
        return project;
    }

    public static void RunGoals(string root)
    {
        var project = NewProject(Path.Combine(root, "goals"));
        var mission = new MapMission(project);
        mission.Add(MapMission.Primary);
        mission.Add(MapMission.Primary);
        mission.Add(MapMission.Secondary);
        var goals = mission.Goals(MapMission.Primary);
        Require(goals.Select(goal => goal.Id).SequenceEqual(["obj_pri_1", "obj_pri_2"])
            && goals.All(goal => goal.Target == MapMission.AnyEnemy && goal.Problem is null),
            "New goals have no ID of their own, or no target.");

        mission.Move(MapMission.Primary, 1, -1);
        mission.Move(MapMission.Primary, 0, -1);
        Require(mission.Goals(MapMission.Primary)[0].Id == "obj_pri_2", "A goal didn't move up.");
        project.History.Undo();
        Require(mission.Goals(MapMission.Primary)[0].Id == "obj_pri_1", "Undo lost the order.");

        // The three kinds of target, and what can't be one.
        Require(mission.Targets().Select(target => target.Value)
            .SequenceEqual([MapMission.AnyEnemy, "trig_evac", "bunker_1", "zone"]),
            "The list of targets is wrong.");
        foreach (var (target, isGood) in new[]
            { ("bunker_1", true), ("trig_evac", true), ("fuel_tank", false), ("p_spawn", false), ("bunker", false) })
        {
            mission.SetTarget(MapMission.Primary, 0, target);
            Require(mission.Goals(MapMission.Primary)[0].Problem is null == isGood,
                $"The target {target} is judged wrongly.");
        }
        foreach (var type in new[] { "repair_station", "factory" })
        {
            var refused = NewProject(Path.Combine(root, type));
            refused.Add(new JsonObject
            {
                ["asset_id"] = "solid", ["asset_type"] = type, ["is_objective"] = true,
                ["x"] = 0, ["y"] = 0, ["z"] = 0
            });
            var goalsOfIt = new MapMission(refused);
            goalsOfIt.Add(MapMission.Secondary);
            Require(goalsOfIt.LacksPrimaryGoal,
                $"An objective on a {type}, which can't be destroyed, counts as a primary goal.");
            goalsOfIt.Add(MapMission.Primary);
            goalsOfIt.SetTarget(MapMission.Primary, 0, "solid");
            Require(goalsOfIt.Goals(MapMission.Primary)[0].Problem?.Contains("destroyed") == true
                && goalsOfIt.Targets().All(target => target.Value != "solid"),
                $"A {type}, which can't be destroyed, is offered as a goal.");
        }

        mission.SetTarget(MapMission.Primary, 0, "trig_evac");
        project.Duplicate([project.Objects[2]], 10, 10);
        Require(mission.Goals(MapMission.Primary)[0].Problem is not null,
            "A trigger type is a target although the map has two of it.");

        project.Add(new JsonObject
        {
            ["asset_id"] = "station", ["asset_type"] = "repair_station",
            ["x"] = 0, ["y"] = 0, ["z"] = 0
        });
        mission.SetTarget(MapMission.Primary, 0, "station");
        Require(mission.Goals(MapMission.Primary)[0].Problem is not null
            && mission.Targets().All(target => target.Value != "station"),
            "Something that can't be destroyed is offered as a goal.");

        // An ID that the builder would read as something else can't name its object.
        var clash = NewProject(Path.Combine(root, "clash"));
        foreach (var (id, type) in new[] { ("any_enemy", "bunker"), ("trig_evac", "fuel_tank") })
            clash.Add(new JsonObject
                { ["asset_id"] = id, ["asset_type"] = type, ["x"] = 0, ["y"] = 0, ["z"] = 0 });
        Require(new MapMission(clash).Targets().Select(target => target.Value)
            .SequenceEqual([MapMission.AnyEnemy, "bunker_1", "zone", "trig_evac"]),
            "Two targets in the list mean the same.");

        // The builder only reads "desc", so an edit moves the text there. Unknown fields stay.
        project.Document["objectives"]!["secondary"] = new JsonArray(new JsonObject
        {
            ["id"] = "a", ["description"] = "Old", ["target"] = "any_enemy", ["extra"] = 1
        }, 7);
        mission.SetText(MapMission.Secondary, 0, "New");
        mission.Add(MapMission.Secondary);
        var saved = project.Document["objectives"]!["secondary"]!.AsArray();
        Require(saved[0]!["desc"]!.GetValue<string>() == "New"
            && !saved[0]!.AsObject().ContainsKey("description") && saved[0]!["extra"] is not null
            && saved.Count == 3 && mission.Goals(MapMission.Secondary).Count == 2,
            "An edit changed a goal's other fields or threw something away.");
    }

    public static Task RunPanelAsync(Application application, string root)
    {
        var project = NewProject(Path.Combine(root, "panel"));
        var mission = new MapMission(project);
        mission.Add(MapMission.Primary);
        mission.SetTarget(MapMission.Primary, 0, "gone_1");
        mission.SetMusic("my_song");
        var panel = new MapMissionPanel();
        panel.Show(mission, null);
        project.Changed += panel.Refresh;
        var goal = (StackPanel)panel.PrimaryGoals.Children[0];
        var text = (TextBox)goal.Children[0];
        var target = (ComboBox)goal.Children[1];
        Require(((ComboBoxItem)target.SelectedItem).Content.ToString()!.Contains("not known")
            && ((ComboBoxItem)panel.MusicPicker.SelectedItem).Content.ToString()!.Contains("my_song")
            && goal.Children.Count == 4, "An unknown value was replaced, or isn't named.");

        text.Text = "Destroy the b";
        text.Text = "Destroy the bunker";
        Require(panel.PrimaryGoals.Children[0] == goal, "Typing replaced the box that is typed in.");
        project.History.Undo();
        Require(mission.Goals(MapMission.Primary)[0].Text == "New goal",
            "Typing isn't one undo step.");

        // Undo replaces the box that is typed in, and the cursor has to stay in the new one.
        var window = new Window { Content = panel, ShowActivated = false, ShowInTaskbar = false };
        window.Show();
        TextBox FirstGoal() => (TextBox)((StackPanel)panel.PrimaryGoals.Children[0]).Children[0];
        FirstGoal().Focus();
        FirstGoal().Text = "Destroy it";
        project.History.Undo();
        Require(FirstGoal().IsFocused, "Undo took the cursor out of a goal's text.");

        // Two goals never share an undo step, also when no box lost the cursor between them.
        mission.Add(MapMission.Primary);
        FirstGoal().Text = "One";
        ((TextBox)((StackPanel)panel.PrimaryGoals.Children[1]).Children[0]).Text = "Two";
        project.History.Undo();
        Require(mission.Goals(MapMission.Primary)[0].Text == "One"
            && mission.Goals(MapMission.Primary)[1].Text == "New goal",
            "One undo step changed two goals.");
        mission.Remove(MapMission.Primary, 1);
        mission.SetText(MapMission.Primary, 0, "New goal");

        // A row can be chosen again after something else was selected on the map.
        string? wanted = null;
        panel.ObjectRequested += id => wanted = id;
        panel.SpecialList.SelectedIndex = 0;
        panel.ShowSelected("bunker_1");
        wanted = null;
        panel.SpecialList.SelectedIndex = 0;
        Require(wanted == "zone", "A row of the trigger list only works once.");

        panel.Show(mission, null, "Studio can't tell what works.");
        Require(new[] { panel.GoalsNote, panel.BriefingNote, panel.MusicNote }
            .All(note => note.Text == "Studio can't tell what works.")
            && panel.EnemiesNote.Text.Length == 0, "Unknown support looks like full support.");
        panel.Show(mission, null);
        window.Close();

        var buttons = (WrapPanel)((StackPanel)panel.PrimaryGoals.Children[0]).Children[2];
        string? refusal = null;
        panel.Refused += message => refusal = message;
        SectionChecks.Click((Button)buttons.Children[0]);
        Require(refusal is not null, "Nothing says that no object is selected.");
        var factory = NewProject(Path.Combine(root, "refused-target"));
        factory.Add(new JsonObject
            { ["asset_id"] = "f", ["asset_type"] = "factory", ["x"] = 0, ["y"] = 0, ["z"] = 0 });
        var before = mission.Goals(MapMission.Primary)[0].Target;
        panel.SelectedObject = () => factory.Objects[^1];
        SectionChecks.Click((Button)buttons.Children[0]);
        Require(refusal!.Contains("factory")
            && mission.Goals(MapMission.Primary)[0].Target == before,
            "Choosing a factory as the target doesn't say at once why it can't be one.");
        panel.SelectedObject = () => project.Objects[1];
        SectionChecks.Click((Button)buttons.Children[0]);
        Require(mission.Goals(MapMission.Primary)[0] is { Target: "bunker_1", Problem: null },
            "The selected object didn't become the target.");

        // An edit of the loadout updates the goal rows in place, so a click on a goal's button
        // that also ends typing elsewhere is not lost; the trigger list keeps its rows too.
        var rowButtons = (WrapPanel)((StackPanel)panel.PrimaryGoals.Children[0]).Children[2];
        var specialsBefore = panel.SpecialList.ItemsSource;
        project.SetDocumentField([MapLoadout.Section], "tonnage", 75, "Tonnage");
        Require(ReferenceEquals(rowButtons,
                (WrapPanel)((StackPanel)panel.PrimaryGoals.Children[0]).Children[2])
            && ReferenceEquals(specialsBefore, panel.SpecialList.ItemsSource),
            "An edit of the loadout rebuilt the goal rows or the trigger list.");

        Require(panel.GoalsSection is { IsExpanded: true, Header: "Goals (1)" }
            && panel.BriefingSection is { IsExpanded: false, Header: "Briefing" },
            "The headings don't say what is below them.");
        mission.Remove(MapMission.Primary, 0);
        mission.Add(MapMission.Secondary);
        Require(panel.GoalsProblem.Text.Contains("primary") && mission.LacksPrimaryGoal
            && ((string)panel.GoalsSection.Header).StartsWith('⚠'),
            "Nothing says that the mission can't be won.");

        panel.BriefingBox.Text = "Find the bunker.";
        Require(mission.Briefing == "Find the bunker.", "The briefing wasn't stored.");
        panel.BriefingBox.Text = "One\r\n" + new string('x', MapMission.BriefingLineLength + 1);
        Require(!mission.Briefing.Contains('\r') && panel.BriefingProblem.Text.Contains("Line 2"),
            "The game would refuse the line ends, or a line that is too long isn't named.");
        panel.BriefingBox.Text = string.Concat(Enumerable.Repeat("x\r\n", MapMission.BriefingLines));
        Require(panel.BriefingProblem.Text.Contains("21"), "Too many lines aren't named.");
        // 20 words of 9 letters take two lines and a bit, so seven such lines are too many.
        var longLine = string.Join(' ', Enumerable.Repeat("nineteens", 20));
        panel.BriefingBox.Text = string.Join("\r\n", Enumerable.Repeat(longLine, 6));
        Require(panel.BriefingProblem.Text.Length == 0, "A long line that the game wraps is refused.");
        panel.BriefingBox.Text = string.Join("\r\n", Enumerable.Repeat(longLine, 7));
        Require(panel.BriefingProblem.Text.Contains("21"), "Wrapped lines aren't counted.");
        foreach (var refused in new[] { "50% left", "Caf\u00e9", "MSG_WIN", longLine[..79] + " MSG_WIN" })
        {
            panel.BriefingBox.Text = "One\r\n" + refused;
            Require(panel.BriefingProblem.Text.Contains("Line 2"), $"\u201c{refused}\u201d isn't refused.");
        }
        panel.BriefingBox.Text = "Short.";
        Require(panel.BriefingProblem.Text.Length == 0, "A problem stays after it was fixed.");
        string? requested = null;
        panel.ObjectRequested += id => requested = id;
        // The row is still chosen from before, and choosing it again raises no event.
        panel.ShowSelected(null);
        panel.SpecialList.SelectedIndex = 0;
        Require(panel.SpecialList.Items.Count == 1 && requested == "zone",
            "A trigger isn't listed, or doesn't lead to its object.");
        return Task.CompletedTask;
    }

    /// <summary>The briefing's limits are the same as in the map tools.</summary>
    public static void RunBriefingLimits([CallerFilePath] string thisFile = "")
    {
        var source = File.ReadAllText(Path.GetFullPath(Path.Combine(Path.GetDirectoryName(thisFile)!,
            "..", "..", "games", "mw3", "mod-tools", "editor", "core", "map_briefing.py")));
        Require(source.Contains($"MAX_LINES = {MapMission.BriefingLines}\n")
            && source.Contains($"MAX_LINE_CHARS = {MapMission.BriefingLineLength}\n"),
            "The briefing's limits changed in the map tools.");
    }

    /// <summary>Placing an enemy changes the mission, and only some of its fields work.</summary>
    public static Task RunEnemiesAsync(
        Application application, string root, [CallerFilePath] string thisFile = "")
    {
        var support = MapSupport.LoadFile(MapSupport.PathFromToolsRoot(Path.GetFullPath(
            Path.Combine(Path.GetDirectoryName(thisFile)!, "..", ".."))));
        var project = MapProject.Create(
            Path.Combine(root, "enemies"), MapProject.NewDocument("enemy_map", "Enemies", "c1"));
        var panel = new MapMissionPanel();
        var mission = new MapMission(project);
        panel.Show(mission, support);
        project.Changed += panel.Refresh;
        Require(panel.EnemiesNote.Text.Contains("keeps the enemies"),
            "Nothing says whose enemies an empty map has.");

        var editor = new MapEditor(project);
        var inspector = new MapInspector();
        inspector.Show(editor, support);
        editor.Place("mech_owens", default);
        Require(panel.EnemiesNote.Text.Contains("replace")
            && panel.EnemiesNote.Text.Contains("destroy them all"),
            "Nothing says what an enemy does to the mission.");
        mission.Add(MapMission.Primary);
        Require(!panel.EnemiesNote.Text.Contains("destroy them all"),
            "The note names a goal that the map's own goals replace.");

        var notes = inspector.Fields.Children.OfType<TextBlock>().Select(text => text.Text).ToList();
        Require(notes.Any(text => text.StartsWith("Skill, Retreat", StringComparison.Ordinal))
            && notes.Any(text => text.StartsWith("Health: ", StringComparison.Ordinal))
            && !notes.Any(text => text.Contains("Behaviour") || text.Contains("range")),
            "The unused fields of an enemy aren't named: " + string.Join(" | ", notes));
        string[] Hints() => inspector.Fields.Children.OfType<StackPanel>()
            .SelectMany(row => row.Children.OfType<TextBlock>()).Select(text => text.Text).ToArray();
        Require(!Hints().Any(text => text.Contains("compass")),
            "A compass direction is named before north is known.");
        inspector.IsNorthPositiveZ = true;
        editor.SetYaw(90);
        Require(Hints().Any(text => text.Contains("Turned to E ")), "The turn has no compass letter.");
        return Task.CompletedTask;
    }

    public static void RunTriggerLabels()
    {
        var support = MapSupport.Parse("""
            {"schema": "mw3-map-support-v1",
             "states": {"game": "Works.", "saved": "Saved only."},
             "fields": {"triggers.evac_complete": {"state": "game"},
                        "triggers.spawn_ambush": {"state": "saved", "issue": 1020}},
             "object_limit": null, "objects": {}}
            """);
        string? Why(string? action) =>
            MapObjectCatalog.WhyNotInGame("trig_evac", "c1", support, 0, triggerAction: action);
        Require(Why("evac_complete") is null && Why("spawn_ambush") is not null
            && Why("something_new") is not null && Why(null) is null,
            "A trigger isn't labelled by what it does.");
    }
}
