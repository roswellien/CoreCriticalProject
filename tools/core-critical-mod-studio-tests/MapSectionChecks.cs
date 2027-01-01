using System.IO;
using System.Numerics;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Automation.Peers;
using System.Windows.Automation.Provider;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Interop;
using CoreCriticalModStudio;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Sections;

// Checks the Map section UI, the New Map and Import map flows in MainWindow, section switching
// and the map support metadata. The window is never shown, so no graphics device is needed.
internal static class MapSectionChecks
{
    private const string SupportJson = """
        {
          "schema": "mw3-map-support-v1",
          "states": {
            "game": "Works in the game.",
            "saved": "Saved in the project, not used in game yet."
          },
          "fields": {
            "objects.placement": { "state": "game" },
            "lighting.time_of_day": { "state": "saved", "issue": 1019 }
          },
          "object_limit": null,
          "objects": {
            "c1": {
              "bunker": 3, "city_building": 9, "factory": 1,
              "repair_station": 4, "turret_srm": 8
            },
            "c2": {}, "c3": {}, "c4": {}, "c4b": {}
          }
        }
        """;

    private const string CleanMapJson = """
        {
          "format": "MW3_MAP_PACK_V1",
          "pack_id": "check_map",
          "pack_title": "Check Map",
          "author": "Tester",
          "version": "1.0.0",
          "description": "A check map",
          "base_operation": "c1",
          "terrain": { "biome": "c1", "height_modifications": {} },
          "objectives": { "primary": [], "secondary": [], "briefing_text": "" },
          "drop_config": {},
          "assets": [
            { "asset_id": "bunker_1", "asset_type": "bunker", "name": "Bunker",
              "x": -385, "y": 0, "z": -1830, "faction": "enemy" },
            { "asset_id": "bunker_2", "asset_type": "bunker", "name": "Second Bunker",
              "x": -300, "y": 0, "z": -1700, "faction": "neutral" },
            { "asset_id": "turret_srm_1", "asset_type": "turret_srm", "name": "Turret",
              "x": -400, "y": 0, "z": -1900, "faction": "enemy" }
          ]
        }
        """;

    // A duplicate asset id gives the project opening notes.
    private const string NotesMapJson = """
        {
          "format": "MW3_MAP_PACK_V1",
          "pack_id": "notes_map",
          "pack_title": "Notes Map",
          "author": "Tester",
          "version": "1.0.0",
          "description": "",
          "base_operation": "c1",
          "assets": [
            { "asset_id": "bunker_1", "asset_type": "bunker", "name": "Bunker",
              "x": 0, "y": 0, "z": 0, "faction": "enemy" },
            { "asset_id": "bunker_1", "asset_type": "bunker", "name": "Clone",
              "x": 1, "y": 0, "z": 1, "faction": "neutral" }
          ]
        }
        """;

    private const string TrainingMapJson = """
        {
          "format": "MW3_MAP_PACK_V1",
          "pack_id": "training_map",
          "pack_title": "Training Map",
          "base_operation": "t1",
          "assets": []
        }
        """;

    public static Task CheckOpen(Application application, string root)
    {
        var notesFolder = CreateMapFolder(root, "open-notes", NotesMapJson);
        var trainingFolder = CreateMapFolder(root, "open-training", TrainingMapJson);
        var window = new MainWindow { AskToSaveChanges = () => MessageBoxResult.No };
        var section = window.MapEditor;
        section.Layout = MakeLayout(root);
        try
        {
            window.PickFolder = _ => notesFolder;
            Click(window.OpenMenuItem);
            Require(window.MapRailItem.IsChecked == true
                && window.MapEditor.Visibility == Visibility.Visible
                && section.Project is not null && section.OpenProject is MapProject,
                "File > Open did not open the map project in the map section.");
            Require(section.TitleEditor.Text == "Notes Map"
                && section.PackIdEditor.Text == "notes_map"
                && section.AuthorEditor.Text == "Tester"
                && section.VersionEditor.Text == "1.0.0"
                && section.DescriptionEditor.Text == "",
                "The map fields did not load from the project.");
            Require(section.BasePicker.SelectedItem is MapBaseOption option
                && option.Entry.Id == "c1",
                "The base operation did not load into the picker.");
            Require(section.Outliner.ObjectList.Items.Count == 2, "The object list did not load.");
            Require(section.Status.Text.Contains("renamed", StringComparison.Ordinal),
                "The opening notes were not shown in the status line.");
            Require(section.Details.Text.Contains("renamed", StringComparison.Ordinal),
                "The opening notes were not shown in Details.");
            Require(section.HasUnsavedChanges, "Opening renames must make the project dirty.");
            // Opening renames are not undo steps.
            Require(!section.UndoButton.IsEnabled && !section.RedoButton.IsEnabled,
                "Opening renames must not become undo steps.");

            // A project that already uses an unavailable base still opens and shows it.
            window.PickFolder = _ => trainingFolder;
            Click(window.OpenMenuItem);
            Require(section.Project is not null && section.Project.BaseOperation == "t1",
                "A project on the training grounds did not open.");
            Require(section.BasePicker.SelectedItem is MapBaseOption trainingOption
                && trainingOption.Entry.Id == "t1" && !trainingOption.Entry.Available,
                "The unavailable base in use was not shown selected.");
            Require(section.BaseError.Text.Length > 0,
                "The unavailable base did not show its reason.");
        }
        finally { window.Close(); }
        return Task.CompletedTask;
    }

    /// <summary>An error shows its message, with its trace in a closed, visible expander.</summary>
    public static async Task CheckErrorDetails(Application application, string root)
    {
        var folder = CreateMapFolder(root, "error-map", CleanMapJson);
        var window = new MainWindow { AskToSaveChanges = () => MessageBoxResult.No };
        var section = window.MapEditor;
        section.Layout = MakeLayout(root);
        try
        {
            await section.UseProjectAsync(MapProject.Open(folder));
            Require(section.TechnicalDetails.Visibility == Visibility.Collapsed
                && section.TechnicalDetailsText.Text.Length == 0,
                "The technical details are visible before any error.");

            try { throw new IOException("x"); }
            catch (Exception error) { section.ShowError(error); }
            Require(section.Details.Text == "x",
                "An IOException's message is not the only text in Details.");
            Require(section.TechnicalDetailsText.Text.Contains("   at ", StringComparison.Ordinal),
                "The stack trace is not in the technical details.");
            Require(!section.TechnicalDetails.IsExpanded
                && section.TechnicalDetails.Visibility == Visibility.Visible,
                "The expander must be closed but visible after an error.");

            // An unexpected exception says so, and still carries the whole error.
            try { throw new NotSupportedException("weird"); }
            catch (Exception error) { section.ShowError(error); }
            Require(section.Details.Text.Contains("unexpected", StringComparison.Ordinal)
                && section.Details.Text.Contains("weird", StringComparison.Ordinal)
                && section.TechnicalDetailsText.Text.Contains("NotSupportedException"),
                "An unexpected error did not say so or lost its trace.");

            // Opening a project afterwards hides the technical details again.
            await section.UseProjectAsync(MapProject.Open(folder));
            Require(section.TechnicalDetails.Visibility == Visibility.Collapsed
                && section.TechnicalDetailsText.Text.Length == 0
                && section.Details.Text.Length == 0,
                "Opening a project did not hide the technical details.");
        }
        finally { window.Close(); }
    }

    public static async Task CheckFieldEditsAndErrors(Application application, string root)
    {
        var folder = CreateMapFolder(root, "fields-map", CleanMapJson);
        var window = new MainWindow { AskToSaveChanges = () => MessageBoxResult.No };
        var section = window.MapEditor;
        section.Layout = MakeLayout(root);
        try
        {
            await section.UseProjectAsync(MapProject.Open(folder));
            Require(!section.HasUnsavedChanges, "A clean map project opened dirty.");
            var project = section.Project!;

            // Every field edits the project through its history.
            section.TitleEditor.Text = "Renamed Map";
            Require(project.Title == "Renamed Map" && section.HasUnsavedChanges
                && project.History.UndoLabel == "Edit title",
                "The title edit did not record one undo step.");
            section.PackIdEditor.Text = "renamed_map";
            Require(project.Id == "renamed_map" && project.History.UndoLabel == "Edit pack id",
                "The pack ID edit did not record its own step.");
            section.AuthorEditor.Text = "New Author";
            Require(project.Author == "New Author" && project.History.UndoLabel == "Edit author",
                "The author edit did not record its own step.");
            section.VersionEditor.Text = "2.0.1";
            Require(project.Version == "2.0.1" && project.History.UndoLabel == "Edit version",
                "The version edit did not record its own step.");
            section.DescriptionEditor.Text = "New description";
            Require(project.Description == "New description"
                && project.History.UndoLabel == "Edit description",
                "The description edit did not record its own step.");

            // The error lines follow MapRules while typing.
            section.PackIdEditor.Text = "BAD ID";
            Require(section.PackIdError.Text == MapRules.CheckId("BAD ID")
                && section.PackIdError.Text.Length > 0,
                "The pack ID error line did not show the rule message.");
            section.TitleEditor.Text = "a/b";
            Require(section.TitleError.Text == MapRules.CheckTitle("a/b")
                && section.TitleError.Text.Length > 0,
                "The title error line did not show the rule message.");
            section.AuthorEditor.Text = "bad\nauthor";
            Require(section.AuthorError.Text == MapRules.CheckAuthor("bad\nauthor"),
                "The author error line did not show the rule message.");
            section.VersionEditor.Text = "1.0";
            Require(section.VersionError.Text == MapRules.CheckVersion("1.0")
                && section.VersionError.Text.Length > 0,
                "The version error line did not show the rule message.");

            // An invalid ID or title can be saved, and its error stays visible.
            Require(section.SaveProject(), "An invalid pack ID or title blocked saving.");
            Require(!section.HasUnsavedChanges, "Save did not clear the dirty flag.");
            Require(section.PackIdError.Text.Length > 0 && section.TitleError.Text.Length > 0
                && section.AuthorError.Text.Length > 0 && section.VersionError.Text.Length > 0,
                "Saving cleared the rule errors.");

            // Fixing the fields clears the error lines.
            section.PackIdEditor.Text = "fixed_map";
            section.TitleEditor.Text = "Fixed Map";
            section.AuthorEditor.Text = "Author";
            section.VersionEditor.Text = "1.0.0";
            Require(section.PackIdError.Text == "" && section.TitleError.Text == ""
                && section.AuthorError.Text == "" && section.VersionError.Text == "",
                "Fixing the fields did not clear the error lines.");

            // One field's typing is one step until it loses focus.
            section.TitleEditor.Text = "T";
            section.TitleEditor.Text = "Ti";
            section.TitleEditor.Text = "Tit";
            Require(project.History.UndoLabel == "Edit title",
                "Typing in one field did not merge into a single step.");
            section.UndoStep();
            Require(project.Title == "Fixed Map",
                "One undo did not revert the whole typing step.");
            Require(section.TitleEditor.Text == "Fixed Map",
                "Undo did not refresh the field editor without a new step.");
            Require(project.History.CanRedo && project.History.RedoLabel == "Edit title",
                "Redo was not available after undoing the typing step.");

            // Losing focus ends the step, so the next typing starts a new one.
            section.TitleEditor.Text = "One";
            section.TitleEditor.RaiseEvent(new RoutedEventArgs(UIElement.LostFocusEvent));
            section.TitleEditor.Text = "Two";
            section.UndoStep();
            Require(project.Title == "One",
                "Typing after the field lost focus merged into the earlier step.");

            // Changing the base goes through the project as one undo step.
            section.AskToChangeBase = _ => true;
            SelectBase(section, "c2");
            Require(project.BaseOperation == "c2"
                && project.Document["terrain"]!["biome"]!.GetValue<string>() == "c2"
                && project.History.UndoLabel == "Set base operation to c2",
                "The base change did not go through the project as one step.");
            section.UndoStep();
            Require(project.BaseOperation == "c1", "Undo did not revert the base change.");
        }
        finally { window.Close(); }
    }

    public static async Task CheckUndoRedo(Application application, string root)
    {
        var folder = CreateMapFolder(root, "undo-map", CleanMapJson);
        var window = new MainWindow { AskToSaveChanges = () => MessageBoxResult.No };
        var section = window.MapEditor;
        section.Layout = MakeLayout(root);
        try
        {
            await section.UseProjectAsync(MapProject.Open(folder));
            var project = section.Project!;

            // The list follows the project through undo.
            project.Add(new JsonObject
            {
                ["asset_id"] = "bunker_9",
                ["asset_type"] = "bunker",
                ["name"] = "Added Bunker",
                ["x"] = 0,
                ["y"] = 0,
                ["z"] = 0
            }, label: "Add bunker");
            Require(section.Outliner.ObjectList.Items.Count == 4,
                "The object list did not show the added object.");
            SectionChecks.Click(section.UndoButton);
            Require(project.Objects.Count == 3 && section.Outliner.ObjectList.Items.Count == 3,
                "Undo did not refresh the object list.");
            SectionChecks.Click(section.RedoButton);
            Require(project.Objects.Count == 4 && section.Outliner.ObjectList.Items.Count == 4,
                "Redo did not refresh the object list.");
            section.UndoStep();

            // The buttons undo and redo the project step and name it in the tooltip.
            section.TitleEditor.Text = "Button Title";
            Require(section.UndoButton.IsEnabled
                && section.UndoButton.ToolTip is string undoTip
                && undoTip.Contains("Edit title", StringComparison.Ordinal),
                "The Undo button did not name its step in the tooltip.");
            SectionChecks.Click(section.UndoButton);
            Require(project.Title == "Check Map" && section.TitleEditor.Text == "Check Map"
                && !section.UndoButton.IsEnabled && section.RedoButton.IsEnabled
                && section.RedoButton.ToolTip is string redoTip
                && redoTip.Contains("Edit title", StringComparison.Ordinal),
                "The Undo button did not undo the step and refresh the field.");
            SectionChecks.Click(section.RedoButton);
            Require(project.Title == "Button Title" && section.TitleEditor.Text == "Button Title",
                "The Redo button did not redo the step.");

            // The Edit menu acts on the map section.
            Click(window.UndoMenuItem);
            Require(project.Title == "Check Map", "The Edit > Undo menu item did not undo.");
            Click(window.RedoMenuItem);
            Require(project.Title == "Button Title", "The Edit > Redo menu item did not redo.");

            // The keys: Ctrl+Z in a text box undoes the project's step, not the box's text.
            section.TitleEditor.Text = "Key Title";
            Require(project.Title == "Key Title", "The key test edit did not apply.");
            Require(section.HandleShortcut(Key.Z, ModifierKeys.Control),
                "Ctrl+Z was not handled as a project undo.");
            Require(project.Title == "Button Title" && section.TitleEditor.Text == "Button Title"
                && project.History.RedoLabel == "Edit title",
                "Ctrl+Z in a text box did not undo the project step.");
            Require(section.HandleShortcut(Key.Y, ModifierKeys.Control),
                "Ctrl+Y was not handled as a project redo.");
            Require(project.Title == "Key Title", "Ctrl+Y did not redo the project step.");

            Require(!section.HandleShortcut(Key.Z, ModifierKeys.Control | ModifierKeys.Alt)
                && project.Title == "Key Title", "AltGr+Z undid a step instead of typing.");
            project.History.Clear();
            Require(section.HandleShortcut(Key.Z, ModifierKeys.Control),
                "Without a step, Ctrl+Z went to the text box.");
            Require(window.UndoMenuItem.CommandTarget == window
                && window.RedoMenuItem.CommandTarget == window,
                "The Edit menu acts on the focused text box.");
            section.TitleEditor.Text = "Last Title";

            // Text that is still being typed counts as a change, and Ctrl+Z takes it back first.
            project.Save();
            section.MissionPanel.Loadout.SinksBox.Text = "3";
            Require(section.HasUnsavedChanges, "Closing would lose typed text without asking.");
            section.HandleShortcut(Key.Z, ModifierKeys.Control);
            Require(!section.HasUnsavedChanges && project.Title == "Last Title"
                && section.MissionPanel.Loadout.SinksBox.Text.Length == 0,
                "Ctrl+Z undid a step under the text that is being typed.");

            // Undo and Redo are disabled in every other section.
            SelectRail(window.MechRailItem);
            Require(!ApplicationCommands.Undo.CanExecute(null, window)
                && !ApplicationCommands.Redo.CanExecute(null, window),
                "Undo/Redo stayed enabled outside the map section.");
            SelectRail(window.MapRailItem);
            Require(ApplicationCommands.Undo.CanExecute(null, window),
                "Undo was disabled in the map section with a step to undo.");
        }
        finally { window.Close(); }
    }

    public static async Task CheckListFilter(Application application, string root)
    {
        var folder = CreateMapFolder(root, "filter-map", CleanMapJson);
        var window = new MainWindow { AskToSaveChanges = () => MessageBoxResult.No };
        var section = window.MapEditor;
        section.Layout = MakeLayout(root);
        try
        {
            await section.UseProjectAsync(MapProject.Open(folder));
            Require(section.Outliner.ObjectList.Items.Count == 3, "The object list did not load.");

            section.Outliner.FilterBox.Text = "bunker";
            Require(section.Outliner.ObjectList.Items.Count == 2, "Filtering by type failed.");
            section.Outliner.FilterBox.Text = "enemy";
            Require(section.Outliner.ObjectList.Items.Count == 2, "Filtering by side failed.");
            section.Outliner.FilterBox.Text = "turret";
            Require(section.Outliner.ObjectList.Items.Count == 1, "Filtering by name fragment failed.");
            section.Outliner.FilterBox.Text = "zzz";
            Require(section.Outliner.ObjectList.Items.Count == 0, "A filter with no matches did not empty the list.");
            section.Outliner.FilterBox.Text = "";
            Require(section.Outliner.ObjectList.Items.Count == 3, "Clearing the filter did not restore the list.");

            var row = (MapOutliner.Row)section.Outliner.ObjectList.Items[0]!;
            Require(row.Item.Name == "Bunker" && row.Details.Contains("enemy"),
                "A row does not show the object's name, type and side.");
        }
        finally { window.Close(); }
    }

    /// <summary>The ground follows the project's base, and the camera is saved with it.</summary>
    public static async Task CheckMapView(Application application, string root)
    {
        var section = new MapSection();
        var asked = new List<string>();
        var data = MapViewChecks.SlopeData(Path.Combine(root, "view-data"));
        section.MapView.LoadGround = (baseOperation, _, _) =>
        {
            asked.Add(baseOperation);
            return Task.FromResult(data with { Base = baseOperation });
        };
        int foldersAsked = 0;
        section.FindMapFolders = () =>
        {
            foldersAsked++;
            throw new InvalidDataException("No game folder.");
        };
        ViewerChecks.Resize(section, new Size(1000, 600));
        var folder = CreateMapFolder(root, "view", CleanMapJson);
        await section.UseProjectAsync(MapProject.Open(folder));
        Require(asked.Count == 0 && foldersAsked == 0,
            "A hidden map section read the game's files.");

        section.LoadBaseInView();
        Require(asked.SequenceEqual(["c1"]) && section.MapView.Data is not null,
            "The ground of the project's base isn't shown.");
        // The mechs for the loadout come with the ground, and a failure is tried again.
        var loadoutPanel = section.MissionPanel.Loadout;
        await MapLoadoutChecks.WaitAsync(
            () => loadoutPanel.MissingNote.Text.Contains("No game folder."));
        Require(!loadoutPanel.MechFields.IsEnabled
            && loadoutPanel.MissingNote.Text.Contains("No game folder."),
            "The Mission tab doesn't say why there are no mechs to choose.");
        section.FindMapFolders = () => new MapToolFolders("game", "mech3ax", "cache");
        section.LoadLoadoutChoices = (_, _) => Task.FromResult(MapLoadoutChecks.Choices());
        section.Project!.SetBaseOperation("c2");
        section.LoadBaseInView();
        await MapLoadoutChecks.WaitAsync(() => loadoutPanel.MechFields.IsEnabled);
        Require(loadoutPanel.MechFields.IsEnabled && loadoutPanel.MissingNote.Text.Length == 0,
            "The mechs of the game didn't reach the Mission tab.");
        Require(asked.SequenceEqual(["c1", "c2"]), "Another base didn't bring its own ground.");
        section.Project.Title = "Same ground";
        section.Project.History.Undo();
        section.LoadBaseInView();
        Require(asked.Count == 2, "An edit of another field read the ground again.");
        section.Project.History.Undo();
        section.LoadBaseInView();
        Require(asked.SequenceEqual(["c1", "c2", "c1"]), "Undo left the other base's ground.");

        // Single letters switch the view, but not while someone types.
        Require(!section.HandleViewKey(Key.O, isTyping: true, isViewFocused: false)
            && section.MapView.View.Mode == MapViewMode.Top, "A typed letter switched the view.");
        Require(section.HandleViewKey(Key.O, isTyping: false, isViewFocused: false)
            && section.MapView.View.Mode == MapViewMode.Free, "O didn't show the 3D view.");
        Require(!section.HandleViewKey(Key.Tab, isTyping: false, isViewFocused: false)
            && section.HandleViewKey(Key.Tab, isTyping: false, isViewFocused: true)
            && section.MapView.View.Mode == MapViewMode.Top,
            "Tab must move the focus, except in the map view, where it switches the view.");

        section.HandleViewKey(Key.I, isTyping: false, isViewFocused: false);
        section.MapView.View.LookAt(new Vector3(20, 10, 30), 40);
        var pose = section.MapView.View.CurrentPose;
        Require(section.SaveProject(), "The map wasn't saved.");
        section.CloseProject();
        Require(section.MapView.Data is null, "A closed project left its ground.");

        await section.UseProjectAsync(MapProject.Open(folder));
        section.LoadBaseInView();
        var restored = section.MapView.View.CurrentPose;
        Require(section.MapView.View.Mode == MapViewMode.Isometric
            && section.MapView.ModeSelector.SelectedIndex == 2
            && (restored.Position - pose.Position).Length < 0.01
            && Math.Abs(restored.Width - pose.Width) < 0.01,
            "The saved view didn't come back.");
        section.Shutdown();
    }

    /// <summary>A click on the map, the palette, the list and the keys all edit one project.</summary>
    public static async Task CheckObjectEditing(Application application, string root)
    {
        var section = new MapSection();
        var data = MapViewChecks.SlopeData(Path.Combine(root, "edit-data"));
        section.MapView.LoadGround = (_, _, _) => Task.FromResult(data);
        section.FindMapFolders = () => throw new InvalidDataException("No game folder.");
        var folder = CreateMapFolder(root, "edit", CleanMapJson);
        await section.UseProjectAsync(MapProject.Open(folder));
        section.LoadBaseInView();
        var project = section.Project!;
        var editor = section.Editor!;
        Require(editor.Ground is not null && section.Palette.SupportProblem.Text.Length > 0,
            "The editor has no ground, or hides that the game support is unknown.");

        editor.StartPlacing("bunker");
        editor.PointerDown(data.Terrain.Mesh.Vertices[0], null, false);
        editor.PointerUp();
        Require(project.Objects.Count == 4 && section.Outliner.ObjectList.Items.Count == 4,
            "A click on the map didn't place an object.");
        Require(section.HandleEditKey(Key.Escape, ModifierKeys.None, isTyping: false)
            && editor.PlacingType is null, "Esc didn't stop placing.");

        editor.Select([project.Objects[0]]);
        Require(section.ObjectTab.IsSelected
            && section.Outliner.ObjectList.SelectedItems.Count == 1,
            "The selection isn't shown in the list and beside the map.");
        Require(!section.HandleEditKey(Key.Delete, ModifierKeys.None, isTyping: true)
            && project.Objects.Count == 4, "Delete in a text box deleted an object.");
        Require(section.HandleEditKey(Key.Delete, ModifierKeys.None, isTyping: false)
            && project.Objects.Count == 3, "Delete didn't delete the selected object.");
        section.UndoStep();
        Require(project.Objects.Count == 4, "Undo didn't bring the object back.");

        // The objects keep their places on another base, so the change is asked about.
        string? asked = null;
        section.AskToChangeBase = title =>
        {
            asked = title;
            return false;
        };
        SelectBase(section, "c2");
        Require(asked is not null && project.BaseOperation == "c1"
            && ((MapBaseOption)section.BasePicker.SelectedItem).Entry.Id == "c1",
            "A refused base change went through.");
        section.Shutdown();
    }

    public static Task CheckNewMap(Application application, string root)
    {
        var support = MapSupport.Parse(SupportJson);
        var window = new MainWindow { AskToSaveChanges = () => MessageBoxResult.No };
        var section = window.MapEditor;
        section.Layout = MakeLayout(root);
        window.LoadMapSupport = _ => support;
        // A refused folder is reported through this, because a real message box would block.
        var folderProblems = new List<string>();
        window.ShowFolderProblem = folderProblems.Add;
        // The folders the Studio offered to open instead; the answer is "Choose another folder"
        // until openExisting is set.
        var offered = new List<string>();
        bool openExisting = false;
        window.AskToOpenExisting = offeredFolder =>
        {
            offered.Add(offeredFolder);
            return openExisting;
        };
        try
        {
            // Open a first map so failures land in the map section and have a project to keep.
            var firstFolder = CreateMapFolder(root, "new-first", CleanMapJson);
            window.PickFolder = _ => firstFolder;
            Click(window.OpenMenuItem);
            var kept = section.Project;
            Require(kept is not null && window.MapRailItem.IsChecked == true,
                "The first map did not open.");

            // New map for each layout on c1: the template's objects at y = 0 around the centre.
            foreach (var template in MapTemplates.All)
            {
                var folder = Path.Combine(root, "new-" + template.Id);
                window.ShowNewMapDialog = (_, _) =>
                    new NewMapChoice("Layout Map", "layout_map_" + template.Id, "c1", template);
                window.PickFolder = _ => folder;
                Click(window.NewMapMenuItem);
                Require(window.MapRailItem.IsChecked == true && section.Project is not null
                    && section.Project.Folder == Path.GetFullPath(folder)
                    && section.Project.BaseOperation == "c1",
                    $"New map with layout {template.Id} did not open on c1.");
                var document = section.Project.Document;
                Require(document["lighting"] is null
                    && document["objectives"]!["primary"]!.AsArray().Count == 0
                    && document["objectives"]!["secondary"]!.AsArray().Count == 0
                    && document["drop_config"] is JsonObject { Count: 0 },
                    "A new map must have no lighting, no objectives and an empty drop_config.");
                var assets = document["assets"]!.AsArray();
                Require(assets.Count == template.Objects.Count,
                    $"Layout {template.Id} did not place all of its objects.");
                for (int i = 0; i < assets.Count; i++)
                {
                    var item = template.Objects[i];
                    var asset = assets[i]!.AsObject();
                    Require(asset["y"]!.GetValue<double>() == 0.0
                        && asset["x"]!.GetValue<double>() == -385.0 + item.OffsetX
                        && asset["z"]!.GetValue<double>() == -1830.0 + item.OffsetZ,
                        $"Layout {template.Id} object {i} is not at y = 0 around the c1 centre.");
                }
                kept = section.Project;
            }

            // An empty map can start on every base. Layouts need a base with a known centre.
            foreach (var baseId in new[] { "c2", "c3", "c4", "c4b" })
            {
                var folder = Path.Combine(root, "new-blank-" + baseId);
                window.ShowNewMapDialog = (_, _) =>
                    new NewMapChoice("Empty Map", "empty_map", baseId, MapTemplates.Blank);
                window.PickFolder = _ => folder;
                Click(window.NewMapMenuItem);
                Require(section.Project!.BaseOperation == baseId
                    && section.Project.Objects.Count == 0, $"An empty map can't start on {baseId}.");
                kept = section.Project;
            }
            foreach (var baseId in new[] { "c2", "c3", "c4", "c4b", "t1" })
            {
                foreach (var template in MapTemplates.All.Where(one => one != MapTemplates.Blank))
                {
                    Require(MapTemplates.AvailabilityReason(template, baseId, support) is not null,
                        $"Layout {template.Id} must not be offered on {baseId}.");
                }
                var folder = Path.Combine(root, "new-refused-" + baseId);
                window.ShowNewMapDialog = (_, _) =>
                    new NewMapChoice("Refused Map", "refused_map", baseId, MapTemplates.Outpost);
                window.PickFolder = _ => folder;
                section.Status.Text = "";
                Click(window.NewMapMenuItem);
                Require(section.Status.Text.Length > 0
                    && ReferenceEquals(section.Project, kept)
                    && !Directory.Exists(folder),
                    $"A new map on {baseId} did not fail visibly or replaced the open project.");
            }

            // Cancelling the New Map dialog changes nothing.
            window.ShowNewMapDialog = (_, _) => null;
            // The window shows an exception as a message, so the call itself is counted.
            int pickerCalls = 0;
            window.PickFolder = _ => { pickerCalls++; return null; };
            Click(window.NewMapMenuItem);
            Require(ReferenceEquals(section.Project, kept) && pickerCalls == 0,
                "A cancelled dialog replaced the project.");

            // Cancelling the folder picker changes nothing.
            window.ShowNewMapDialog = (_, _) =>
                new NewMapChoice("Cancelled Folder", "cancelled_folder", "c1",
                    MapTemplates.Blank);
            window.PickFolder = _ => null;
            Click(window.NewMapMenuItem);
            Require(ReferenceEquals(section.Project, kept),
                "A cancelled folder picker replaced the project.");

            // A non-empty folder gets a free child folder named after the map; its files stay.
            var occupied = Path.Combine(root, "new-occupied");
            Directory.CreateDirectory(occupied);
            File.WriteAllText(Path.Combine(occupied, "keep.txt"), "keep");
            window.ShowNewMapDialog = (_, _) =>
                new NewMapChoice("Occupied Map", "occupied_map", "c1", MapTemplates.Blank);
            window.PickFolder = _ => occupied;
            section.Status.Text = "";
            Click(window.NewMapMenuItem);
            var occupiedChild = Path.Combine(occupied, "Occupied Map");
            Require(section.Project is not null
                && section.Project.Folder == Path.GetFullPath(occupiedChild)
                && section.Status.Text.Contains(
                    Path.GetFullPath(occupiedChild), StringComparison.Ordinal)
                && File.ReadAllText(Path.Combine(occupied, "keep.txt")) == "keep",
                "A non-empty folder got no child folder for the new map, or its file changed.");
            kept = section.Project;

            // "Choose another folder" for a folder that already holds a project asks for a folder
            // again: the New Map dialog runs only once, so nothing typed is lost.
            var takenFolder = CreateMapFolder(root, "new-taken", CleanMapJson);
            var goodFolder = Path.Combine(root, "new-good");
            var pickerTitles = new List<string>();
            int picks = 0;
            window.PickFolder = title =>
            {
                pickerTitles.Add(title);
                picks++;
                return picks == 1 ? takenFolder : goodFolder;
            };
            int dialogs = 0;
            window.ShowNewMapDialog = (_, _) =>
            {
                dialogs++;
                return new NewMapChoice("Retry Map", "retry_map", "c1", MapTemplates.Blank);
            };
            Click(window.NewMapMenuItem);
            Require(folderProblems.Count == 0
                && offered.SequenceEqual([Path.GetFullPath(takenFolder)])
                && pickerTitles.Count == 2
                && pickerTitles.All(title => title == "Choose where to keep your new map")
                && dialogs == 1
                && section.Project is not null
                && section.Project.Folder == Path.GetFullPath(goodFolder),
                "Choosing another folder did not ask for one without repeating the dialog.");
            kept = section.Project;

            // Refusing a folder and then cancelling the picker keeps the open project.
            picks = 0;
            window.PickFolder = _ =>
            {
                picks++;
                return picks == 1 ? takenFolder : null;
            };
            Click(window.NewMapMenuItem);
            Require(offered.Count == 2 && picks == 2
                && ReferenceEquals(section.Project, kept),
                "Cancelling after a refused folder replaced the open project.");

            // A damaged project can't be opened: one message, and the picker asks again.
            openExisting = true;
            var damagedFolder = Path.Combine(root, "new-damaged");
            Directory.CreateDirectory(damagedFolder);
            File.WriteAllText(Path.Combine(damagedFolder, "project.json"), "{");
            picks = 0;
            window.PickFolder = _ =>
            {
                picks++;
                return picks == 1 ? damagedFolder : null;
            };
            Click(window.NewMapMenuItem);
            Require(folderProblems.Count == 1 && picks == 2
                && folderProblems[0].Contains("can't be opened", StringComparison.Ordinal)
                && ReferenceEquals(section.Project, kept),
                "A damaged project was not reported, or it replaced the open one.");

            // "Open it" opens the project that is there and leaves its files alone.
            var takenBytes = File.ReadAllBytes(Path.Combine(takenFolder, "project.json"));
            window.PickFolder = _ => takenFolder;
            Click(window.NewMapMenuItem);
            Require(section.Project is not null
                && section.Project.Folder == Path.GetFullPath(takenFolder)
                && File.ReadAllBytes(Path.Combine(takenFolder, "project.json"))
                    .SequenceEqual(takenBytes),
                "Open it did not open the project in the chosen folder.");

            // It works for every kind of project, here a campaign.
            var campaignFolder = Path.Combine(root, "new-campaign-there");
            CampaignProject.Create(campaignFolder, "campaign_there", "Campaign There");
            window.CampaignEditor.ResolveLauncherInputs = () =>
                throw new InvalidDataException("No launcher settings in this check.");
            window.PickFolder = _ => campaignFolder;
            Click(window.NewMapMenuItem);
            Require(window.CampaignEditor.Project?.Folder == Path.GetFullPath(campaignFolder)
                && section.Project is null && window.CampaignRailItem.IsChecked == true,
                "Open it did not open a campaign that was in the chosen folder.");
            openExisting = false;

            // The demo map also gets a child folder in a non-empty folder.
            var demoFile = section.Layout!.MapDemoPath;
            Directory.CreateDirectory(Path.GetDirectoryName(demoFile)!);
            File.WriteAllText(demoFile, CleanMapJson);
            var demoTarget = Path.Combine(root, "demo-occupied");
            Directory.CreateDirectory(demoTarget);
            File.WriteAllText(Path.Combine(demoTarget, "keep.txt"), "keep");
            window.PickFolder = _ => demoTarget;
            Click(window.NewMapDemoMenuItem);
            var demoChild = Path.Combine(demoTarget, "Check Map");
            Require(section.Project is not null
                && section.Project.Folder == Path.GetFullPath(demoChild)
                && section.Status.Text.Contains("demo map", StringComparison.Ordinal)
                && File.ReadAllText(Path.Combine(demoTarget, "keep.txt")) == "keep",
                "The demo map did not get a child folder in the non-empty folder.");
            kept = section.Project;

            // Import map with a non-empty folder also creates a child folder.
            var importSource = Path.Combine(root, "new-import-source");
            Directory.CreateDirectory(importSource);
            var looseFile = Path.Combine(importSource, "loose.json");
            File.WriteAllText(looseFile,
                """{"pack_title":"Loose Map","base_operation":"c1","assets":[]}""");
            var importTarget = Path.Combine(root, "import-occupied");
            Directory.CreateDirectory(importTarget);
            File.WriteAllText(Path.Combine(importTarget, "keep.txt"), "keep");
            window.PickFile = _ => looseFile;
            window.PickFolder = _ => importTarget;
            Click(window.ImportMapMenuItem);
            var importChild = Path.Combine(importTarget, "Loose Map");
            Require(section.Project is not null
                && section.Project.Folder == Path.GetFullPath(importChild)
                && section.Status.Text.Contains("imported map", StringComparison.Ordinal)
                && File.ReadAllText(Path.Combine(importTarget, "keep.txt")) == "keep",
                "Import did not get a child folder in the non-empty folder.");
        }
        finally { window.Close(); }
        return Task.CompletedTask;
    }

    public static Task CheckImport(Application application, string root)
    {
        var window = new MainWindow { AskToSaveChanges = () => MessageBoxResult.No };
        var section = window.MapEditor;
        section.Layout = MakeLayout(root);
        window.LoadMapSupport = _ => MapSupport.Parse(SupportJson);
        try
        {
            var sourceDir = Path.Combine(root, "import-src");
            Directory.CreateDirectory(sourceDir);
            var file = Path.Combine(sourceDir, "loose.json");
            File.WriteAllText(file, """
                {"pack_id":"My Pack!","pack_title":"Loose Map","base_operation":"desert",
                 "assets":[{"asset_id":"a","asset_type":"bunker","x":1,"z":2}]}
                """);

            var target = Path.Combine(root, "imported-map");
            window.PickFile = _ => file;
            window.PickFolder = _ => target;
            Click(window.ImportMapMenuItem);
            Require(window.MapRailItem.IsChecked == true && section.Project is not null
                && section.Project.Folder == Path.GetFullPath(target),
                "File > Import map did not open the created project.");
            Require(section.Status.Text.Contains("The imported map is in", StringComparison.Ordinal)
                && section.Status.Text.Contains(Path.GetFullPath(target), StringComparison.Ordinal),
                "The import status with the project's path was not shown.");
            Require(section.Details.Text.Contains("old name for 'c2'", StringComparison.Ordinal)
                && section.Details.Text.Contains("not valid", StringComparison.Ordinal),
                "The import notes were not shown.");
            Require(section.Project.BaseOperation == "c2" && section.Project.Id == "my_pack",
                "The import did not apply the base alias and pack id repairs.");
            Require(File.Exists(Path.Combine(target, "project.json"))
                && File.Exists(Path.Combine(target, "studio.json")),
                "The import did not create project.json and studio.json.");

            // Cancelling the file picker changes nothing.
            var kept = section.Project;
            window.PickFile = _ => null;
            Click(window.ImportMapMenuItem);
            Require(ReferenceEquals(section.Project, kept),
                "A cancelled file picker replaced the project.");

            // Cancelling the folder picker leaves the open project as it was.
            window.PickFile = _ => file;
            window.PickFolder = _ => null;
            Click(window.ImportMapMenuItem);
            Require(ReferenceEquals(section.Project, kept),
                "A cancelled folder picker replaced the project.");

            // A file that cannot be read shows the error and keeps the project.
            window.PickFile = _ => Path.Combine(sourceDir, "missing.json");
            section.Status.Text = "";
            Click(window.ImportMapMenuItem);
            Require(section.Status.Text.Length > 0 && ReferenceEquals(section.Project, kept),
                "A failed import did not report an error or replaced the project.");
        }
        finally { window.Close(); }
        return Task.CompletedTask;
    }

    public static Task CheckSaveQuestion(Application application, string root)
    {
        var folder = CreateMapFolder(root, "saveq-map", CleanMapJson);
        var window = new MainWindow();
        int questions = 0;
        var answer = MessageBoxResult.Cancel;
        window.AskToSaveChanges = () => { questions++; return answer; };
        var section = window.MapEditor;
        section.Layout = MakeLayout(root);
        window.LoadMapSupport = _ => MapSupport.Parse(SupportJson);
        try
        {
            window.PickFolder = _ => folder;
            Click(window.OpenMenuItem);
            Require(section.Project is not null, "The map did not open.");
            section.TitleEditor.Text = "Edited Title";
            Require(section.HasUnsavedChanges, "Editing did not dirty the map project.");

            int before = questions;
            // The window shows an exception as a message, so the calls themselves are counted.
            int laterSteps = 0;
            window.ShowNewMapDialog = (_, _) => { laterSteps++; return null; };
            window.PickFolder = _ => { laterSteps++; return null; };
            Click(window.NewMapMenuItem);
            Require(questions == before + 1 && section.Project.Title == "Edited Title"
                && section.TitleEditor.Text == "Edited Title",
                "Cancelling the save question did not stop the new-map dialog.");

            window.PickFile = _ => { laterSteps++; return null; };
            Click(window.ImportMapMenuItem);
            Require(questions == before + 2, "Import did not ask about unsaved changes.");
            Require(laterSteps == 0, "A dialog opened although the save question was cancelled.");

            window.Close();
            Require(questions == before + 3 && !section.IsClosed,
                "Cancelling the save question still closed the window.");

            // Answering No lets the dialog and the next step run.
            answer = MessageBoxResult.No;
            var newFolder = Path.Combine(root, "saveq-new");
            window.ShowNewMapDialog = (_, _) =>
                new NewMapChoice("Fresh Map", "fresh_map", "c1", MapTemplates.Blank);
            window.PickFolder = _ => newFolder;
            Click(window.NewMapMenuItem);
            Require(section.Project is not null
                && section.Project.Folder == Path.GetFullPath(newFolder)
                && !section.HasUnsavedChanges && window.MapRailItem.IsChecked == true,
                "Answering No did not continue to the new map.");
        }
        finally
        {
            window.AskToSaveChanges = () => MessageBoxResult.No;
            window.Close();
        }
        Require(section.Project is null, "The closed section kept its project.");
        return Task.CompletedTask;
    }

    public static Task CheckNewMapWindow()
    {
        var dialog = new NewMapWindow(MapSupport.Parse(SupportJson));
        dialog.TitleEditor.Text = "Dust Bowl";
        Require(dialog.PackIdEditor.Text == MapRules.SuggestId("Dust Bowl")
            && dialog.OkButton.IsEnabled, "The dialog doesn't suggest an ID, or refuses it.");
        dialog.PackIdEditor.Text = "my_own";
        dialog.TitleEditor.Text = "Other";
        Require(dialog.PackIdEditor.Text == "my_own", "The title replaced an ID that was typed.");
        dialog.PackIdEditor.Text = "";
        Require(!dialog.OkButton.IsEnabled && dialog.PackIdError.Text.Length > 0,
            "An empty ID was accepted.");
        dialog.PackIdEditor.Text = "my_own";
        foreach (MapBaseOption option in dialog.BasePicker.Items)
        {
            dialog.BasePicker.SelectedItem = option;
            Require(dialog.OkButton.IsEnabled == option.Entry.Available,
                $"The base {option.Entry.Id} is offered wrongly.");
        }
        dialog.Close();
        return Task.CompletedTask;
    }

    // The real question, answered with its own buttons. ShowDialog waits, so the answer is given
    // once the window has been drawn.
    public static Task CheckOpenExistingWindow()
    {
        foreach (bool openIt in new[] { true, false })
        {
            var dialog = new OpenExistingProjectWindow(@"C:\Maps\Dust Bowl");
            Require(dialog.Question.Text
                    == "This folder already has a project in it. Do you want to open it?"
                && dialog.FolderText.Text == @"C:\Maps\Dust Bowl"
                && (string)dialog.OpenButton.Content == "Open it"
                && (string)dialog.OtherFolderButton.Content == "Choose another folder"
                && dialog.OtherFolderButton.IsCancel,
                "The question about the project in the folder has the wrong texts or buttons.");
            dialog.ContentRendered += (_, _) =>
            {
                // IsCancel closes the window only for a real click, so that answer is given by
                // closing the window, which means the same.
                if (openIt) SectionChecks.Click(dialog.OpenButton);
                else dialog.Close();
            };
            Require((dialog.ShowDialog() == true) == openIt,
                "The question did not return the answer that was given.");
        }
        return Task.CompletedTask;
    }

    public static Task CheckSwitching(Application application, string root)
    {
        var mechFolder = ViewerChecks.CreateProject(root, "switch-mech", withSources: false, null);
        var campaignFolder = Path.Combine(root, "switch-camp");
        CampaignProject.Create(campaignFolder, "switch_camp", "Switch Campaign");
        var mapFolder = CreateMapFolder(root, "switch-map", CleanMapJson);

        var window = new MainWindow { AskToSaveChanges = () => MessageBoxResult.No };
        var mech = window.MechEditor;
        var map = window.MapEditor;
        var campaign = window.CampaignEditor;
        map.Layout = MakeLayout(root);
        mech.CreateBridge = _ => new BridgeClient("bridge.py",
            (_, _, _) => Task.FromResult(new JsonObject { ["ok"] = true }));
        campaign.CreateBridge = _ => new CampaignBridge("bridge.py",
            (_, _, _) => Task.FromResult(new JsonObject
            {
                ["ok"] = true,
                ["card_keys_supported"] = false,
                ["packs"] = new JsonArray()
            }));
        try
        {
            void Open(string folder)
            {
                window.PickFolder = _ => folder;
                Click(window.OpenMenuItem);
            }

            Open(mechFolder);
            Require(window.MechRailItem.IsChecked == true && mech.Project is not null
                && map.Project is null && campaign.Project is null,
                "The mech project did not open in the mech section.");

            Open(mapFolder);
            Require(window.MapRailItem.IsChecked == true && map.Project is not null
                && mech.Project is null && campaign.Project is null
                && window.Title.StartsWith("switch-map", StringComparison.Ordinal),
                "Opening a map did not close the mech project and switch to the Map rail.");

            Open(campaignFolder);
            Require(window.CampaignRailItem.IsChecked == true && campaign.Project is not null
                && map.Project is null && mech.Project is null,
                "Opening a campaign did not close the map project and switch to Campaign.");

            Open(mechFolder);
            Require(window.MechRailItem.IsChecked == true && mech.Project is not null
                && campaign.Project is null && map.Project is null,
                "Opening the mech project again did not close the campaign.");

            Open(mapFolder);
            Require(window.MapRailItem.IsChecked == true && map.Project is not null
                && mech.Project is null && campaign.Project is null,
                "Opening the map again did not switch back to the Map rail.");
        }
        finally { window.Close(); }
        return Task.CompletedTask;
    }

    public static async Task CheckClosing(Application application, string root)
    {
        var folder = CreateMapFolder(root, "close-map", CleanMapJson);
        var window = new MainWindow();
        int questions = 0;
        window.AskToSaveChanges = () => { questions++; return MessageBoxResult.Cancel; };
        var section = window.MapEditor;
        section.Layout = MakeLayout(root);
        try
        {
            await section.UseProjectAsync(MapProject.Open(folder));
            section.TitleEditor.Text = "Unsaved";
            int before = questions;
            window.Close();
            Require(questions == before + 1 && !section.IsClosed,
                "Cancelling the save question on close still shut the section down.");
            window.AskToSaveChanges = () => MessageBoxResult.No;
            window.Close();
            Require(section.IsClosed, "Answering No did not close and shut down the map section.");
        }
        finally
        {
            window.AskToSaveChanges = () => MessageBoxResult.No;
            if (!section.IsClosed) window.Close();
        }
    }

    // Freeing the 3D views can wait seconds for the display driver. By then the project must be
    // on disk and the window gone.
    public static async Task CheckClosingOrder(Application application, string root)
    {
        var folder = CreateMapFolder(root, "close-order-map", CleanMapJson);
        var window = new MainWindow
        {
            AskToSaveChanges = () => MessageBoxResult.Yes,
            Left = -20000, Top = -20000, WindowStartupLocation = WindowStartupLocation.Manual,
            ShowActivated = false, ShowInTaskbar = false
        };
        var section = window.MapEditor;
        section.Layout = MakeLayout(root);
        bool isSaved = false, isVisible = true, isStillOpen = false, isWorking = true;
        var loadCancelled = new TaskCompletionSource<MapData>();
        section.MapView.LoadGround = (_, _, cancellation) =>
        {
            cancellation.Register(() => loadCancelled.TrySetCanceled());
            return loadCancelled.Task;
        };
        var leaveScreen = window.LeaveScreen;
        window.LeaveScreen = () =>
        {
            isSaved = File.ReadAllText(Path.Combine(folder, "project.json")).Contains("Saved last");
            isStillOpen = !window.MechEditor.IsClosed && !section.IsClosed
                && !window.CampaignEditor.IsClosed;
            isWorking = !loadCancelled.Task.IsCompleted;
            leaveScreen();
            isVisible = IsWindowVisible(new WindowInteropHelper(window).Handle);
        };
        try
        {
            // Shown by Windows alone: WPF's Show() would start the 3D view. WPF hasn't placed the
            // window then, so it is moved off the screen here.
            const int showWithoutFocus = 8;
            var handle = new WindowInteropHelper(window).EnsureHandle();
            const uint withoutFocusOrOrder = 0x0010 | 0x0004;
            Require(SetWindowPos(handle, IntPtr.Zero, -20000, -20000, 1, 1, withoutFocusOrOrder),
                "The window could not be moved off the screen.");
            ShowWindow(handle, showWithoutFocus);
            Require(IsWindowVisible(handle), "The window did not open.");
            await section.UseProjectAsync(MapProject.Open(folder));
            section.TitleEditor.Text = "Saved last";
            window.AskToSaveChanges = () => MessageBoxResult.Cancel;
            window.Close();
            Require(IsWindowVisible(handle) && !section.IsClosed,
                "Cancelling the question took the window off the screen.");
            window.AskToSaveChanges = () => MessageBoxResult.Yes;
            var loading = section.MapView.ShowBaseAsync(MapBases.Find("c1"));
            Require(section.MapView.IsLoading, "The ground did not start loading.");
            window.Close();
            Require(isSaved && isStillOpen,
                "The 3D views were released before the project was saved.");
            Require(!isWorking, "The ground was still loading when the window went.");
            await loading;
            Require(!isVisible && section.IsClosed,
                "The window stayed on the screen while the 3D views were released.");
        }
        finally
        {
            window.AskToSaveChanges = () => MessageBoxResult.No;
            if (!section.IsClosed) window.Close();
        }
    }

    [DllImport("user32.dll")]
    private static extern bool IsWindowVisible(IntPtr window);

    [DllImport("user32.dll")]
    private static extern bool SetWindowPos(
        IntPtr window, IntPtr after, int x, int y, int width, int height, uint flags);

    [DllImport("user32.dll")]
    private static extern bool ShowWindow(IntPtr window, int command);

    public static Task CheckAutomationNamesAndMinSize(Application application, string root)
    {
        var folder = CreateMapFolder(root, "layout-map", CleanMapJson);
        var window = new MainWindow { AskToSaveChanges = () => MessageBoxResult.No };
        var section = window.MapEditor;
        section.Layout = MakeLayout(root);
        try
        {
            window.PickFolder = _ => folder;
            Click(window.OpenMenuItem);
            Require(section.Project is not null, "The map did not open.");

            foreach (var control in new DependencyObject[]
            {
                section.StatusStrip, section.Status, section.Details, section.TechnicalDetails,
                section.TechnicalDetailsText, section.Outliner.FilterBox,
                section.Outliner.ObjectList, section.MapView.View, section.MapView.ModeSelector,
                section.ProjectPanel, section.FieldsPanel, section.TitleEditor,
                section.TitleError, section.PackIdEditor, section.PackIdError,
                section.AuthorEditor, section.AuthorError, section.VersionEditor,
                section.VersionError, section.DescriptionEditor, section.DescriptionError,
                section.BasePicker, section.BaseError, section.UndoButton, section.RedoButton
            })
            {
                Require(!string.IsNullOrWhiteSpace(AutomationProperties.GetName(control)),
                    $"{control} is missing AutomationProperties.Name.");
            }

            // The window's key bindings: Ctrl+S/O/Z/Y.
            var bindings = window.InputBindings.OfType<KeyBinding>().ToList();
            Require(bindings.Any(binding => binding.Key == Key.S
                    && binding.Modifiers == ModifierKeys.Control
                    && binding.Command == ApplicationCommands.Save),
                "Ctrl+S is not bound to Save.");
            Require(bindings.Any(binding => binding.Key == Key.O
                    && binding.Modifiers == ModifierKeys.Control
                    && binding.Command == ApplicationCommands.Open),
                "Ctrl+O is not bound to Open.");
            Require(bindings.Any(binding => binding.Key == Key.Z
                    && binding.Modifiers == ModifierKeys.Control
                    && binding.Command == ApplicationCommands.Undo),
                "Ctrl+Z is not bound to Undo.");
            Require(bindings.Any(binding => binding.Key == Key.Y
                    && binding.Modifiers == ModifierKeys.Control
                    && binding.Command == ApplicationCommands.Redo),
                "Ctrl+Y is not bound to Redo.");

            // Everything fits at the window's minimum size.
            ViewerChecks.Resize((FrameworkElement)window.Content,
                new Size(window.MinWidth, window.MinHeight));
            foreach (var element in new FrameworkElement[]
            {
                section.Outliner.FilterBox, section.Outliner.ObjectList, section.MapView,
                section.ProjectPanel, section.TitleEditor, section.PackIdEditor,
                section.AuthorEditor, section.VersionEditor, section.DescriptionEditor,
                section.BasePicker, section.UndoButton, section.RedoButton
            })
            {
                var bounds = element.TransformToAncestor(section)
                    .TransformBounds(new Rect(element.RenderSize));
                Require(bounds.Width > 0 && bounds.Height > 0 && bounds.Left >= -0.5
                    && bounds.Right <= section.ActualWidth + 0.5,
                    $"{element.Name} does not fit at the window's minimum size.");
            }
        }
        finally { window.Close(); }
        return Task.CompletedTask;
    }

    /// <summary>While an export runs, no key may change the map or its objects.</summary>
    public static async Task CheckLockedDuringExport(Application application, string root)
    {
        var folder = CreateMapFolder(root, "locked-map", CleanMapJson);
        var window = new MainWindow { AskToSaveChanges = () => MessageBoxResult.No };
        var section = window.MapEditor;
        section.Layout = MakeLayout(root);
        try
        {
            window.PickFolder = _ => folder;
            Click(window.OpenMenuItem);
            section.Project!.Title = "Changed";
            var answer = new TaskCompletionSource<JsonObject>();
            section.ExportPanel.CreateExports = project => new MapExports(
                project, new MapBridge("bridge.py", (_, _, _) => answer.Task),
                () => throw new InvalidOperationException(),
                () => throw new InvalidOperationException(), (_, _, _) => Task.CompletedTask);
            var running = section.ExportPanel.CheckAsync();
            Require(section.IsBusy, "A check doesn't lock the map.");
            Require(section.Status.Text.StartsWith("Checking"), "The status line is behind.");
            section.HandleShortcut(Key.Z, ModifierKeys.Control);
            Require(section.Project.Title == "Changed", "Ctrl+Z changed a map that is exported.");
            answer.SetException(new InvalidDataException("Stopped."));
            await running;
            Require(section.Status.Text == "Stopped.", "The status line hides a failed check.");
            section.HandleShortcut(Key.Z, ModifierKeys.Control);
            Require(section.Project.Title != "Changed", "Undo stays locked after an export.");
            Require(section.Status.Text.StartsWith("Undone: "), "The status line hides an undo.");
            section.Project.Title = "Again";
            Require(section.Status.Text.StartsWith("Last change: "),
                "The status line still says what came before the last change.");
            // A tab that was never shown has no visual tree, so its list would have no parent.
            section.ExportPanel.Measure(new Size(400, 600));
            section.ExportPanel.Arrange(new Rect(0, 0, 400, 600));
            Require(section.HasOwnKeys(section.ExportPanel.ProblemList)
                && !section.HasOwnKeys(section.Outliner.ObjectList),
                "Delete in the list of problems deletes objects, or no longer does in theirs.");
        }
        finally { window.Close(); }
    }

    // Checks MapSupport and the templates against the real map_support.json and the c1 fixture.
    public static void CheckSupportAgainstRealFile([CallerFilePath] string thisFile = "")
    {
        var repoRoot = Path.GetFullPath(
            Path.Combine(Path.GetDirectoryName(thisFile)!, "..", ".."));
        var supportPath = MapSupport.PathFromToolsRoot(repoRoot);
        Require(File.Exists(supportPath), "map_support.json is missing: " + supportPath);
        var support = MapSupport.LoadFile(supportPath);
        Require(support.States.Count >= 2, "The support states were not read.");
        var placement = support.Field("objects.placement");
        Require(placement is { WorksInGame: true }, "objects.placement must work in game.");
        // Other rows change as more of a map reaches the game, so they aren't fixed here.
        var unnamed = support.Fields.Keys.Where(field => MapSupport.NameOf(field) == field).ToList();
        // For these the key is already a plain word.
        Require(unnamed.All(field => field is "triggers" or "briefing" or "music"),
            "These rows have no name: " + string.Join(", ", unnamed));
        foreach (var type in new[]
            { "bunker", "repair_station", "turret_srm", "city_building", "factory" })
        {
            Require(support.CanPlaceObject("c1", type), $"c1 must be able to place {type}.");
        }

        // The layouts are offered only on c1, and only c1 has a centre: the midpoint of the
        // object positions in the c1 fixture.
        foreach (var template in MapTemplates.All.Where(one => one != MapTemplates.Blank))
        {
            Require(MapTemplates.AvailabilityReason(template, "c1", support) is null,
                $"Layout {template.Id} must be offered on c1.");
            foreach (var baseId in new[] { "c2", "c3", "c4", "c4b" })
            {
                Require(MapTemplates.AvailabilityReason(template, baseId, support) is not null,
                    $"Layout {template.Id} must not be offered on {baseId}.");
            }
        }
        var demo = MapImport.Read(new ModStudioLayout(
            repoRoot, repoRoot, "python.exe", IsInstalled: false).MapDemoPath);
        Require(demo.Document["assets"]!.AsArray().Count == 18 && demo.Notes.Count == 0,
            "The demo map doesn't open as it is shipped.");

        var fixturePath = Path.Combine(
            repoRoot, "tests", "fixtures", "map-pack", "c1-two-map-a", "project.json");
        var fixture = JsonNode.Parse(File.ReadAllText(fixturePath))!.AsObject();
        var xs = fixture["assets"]!.AsArray().Select(node => node!["x"]!.GetValue<double>());
        var zs = fixture["assets"]!.AsArray().Select(node => node!["z"]!.GetValue<double>());
        var midX = (xs.Min() + xs.Max()) / 2;
        var midZ = (zs.Min() + zs.Max()) / 2;
        var centre = MapTemplates.CentreForBase("c1");
        Require(centre is { } c && c.X == midX && c.Z == midZ,
            "The c1 centre must be the midpoint of the fixture's object positions.");
        Require(MapTemplates.CentreForBase("c2") is null
            && MapTemplates.CentreForBase("t1") is null,
            "A base without a known centre must get null.");

        // A created document has no lighting, no objectives, an empty drop_config and its
        // objects at y = 0 around the base centre.
        var document = MapTemplates.CreateDocument(
            "real_check", "Real Check", "c1", MapTemplates.Outpost, support);
        Require(document["lighting"] is null
            && document["objectives"]!["primary"]!.AsArray().Count == 0
            && document["objectives"]!["secondary"]!.AsArray().Count == 0
            && document["objectives"]!["briefing_text"]!.GetValue<string>() == ""
            && document["drop_config"] is JsonObject { Count: 0 },
            "A new map must have no lighting, no objectives and an empty drop_config.");
        var assets = document["assets"]!.AsArray();
        Require(assets.Count == MapTemplates.Outpost.Objects.Count,
            "The Outpost object count changed.");
        for (int i = 0; i < assets.Count; i++)
        {
            var item = MapTemplates.Outpost.Objects[i];
            var asset = assets[i]!.AsObject();
            Require(asset["y"]!.GetValue<double>() == 0.0
                && asset["x"]!.GetValue<double>() == midX + item.OffsetX
                && asset["z"]!.GetValue<double>() == midZ + item.OffsetZ,
                $"Outpost object {i} is not placed at y = 0 around the c1 centre.");
        }

        // A base without a known centre refuses layouts with a reason.
        var error = RequireThrows<InvalidOperationException>(
            () => MapTemplates.CreateDocument("x", "X", "c2", MapTemplates.Outpost, support),
            "A base without a known centre accepted a layout.");
        Require(error.Message.Contains("no known centre", StringComparison.Ordinal),
            "The refusal must give the reason.");
    }

    private static ModStudioLayout MakeLayout(string root) =>
        new(Path.Combine(root, "map-app"), Path.Combine(root, "map-app-tools"),
            "python.exe", IsInstalled: false);

    private static string CreateMapFolder(string root, string name, string? projectJson = null)
    {
        var folder = Path.Combine(root, name);
        Directory.CreateDirectory(folder);
        File.WriteAllText(
            Path.Combine(folder, "project.json"), projectJson ?? CleanMapJson);
        return folder;
    }

    private static void SelectBase(MapSection section, string baseId)
    {
        var option = section.BasePicker.Items.Cast<MapBaseOption>()
            .First(candidate => candidate.Entry.Id == baseId);
        section.BasePicker.SelectedItem = option;
    }

    private static void SelectRail(RadioButton item)
    {
        ISelectionItemProvider provider = new RadioButtonAutomationPeer(item);
        provider.Select();
    }

    private static void Click(MenuItem item)
    {
        // A real click runs the command itself; raising the event alone doesn't.
        if (item.Command is RoutedCommand command) command.Execute(null, item.CommandTarget);
        else item.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));
    }

    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    private static T RequireThrows<T>(Action action, string message) where T : Exception
    {
        try { action(); }
        catch (T error) { return error; }
        throw new Exception(message);
    }
}
