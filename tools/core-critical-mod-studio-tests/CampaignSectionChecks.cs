using System.IO;
using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Automation.Peers;
using System.Windows.Automation.Provider;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using CoreCriticalModStudio;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Sections;
using MW3RemasterLauncher.Core;

// Checks the Campaign section UI, MainWindow section switching and campaign export/install
// lifecycle. The window is never shown, so no graphics device is needed.
internal static class CampaignSectionChecks
{
    public static Task CheckRailAndLayout(Application application)
    {
        var window = CheckWindows.CreateWindow();
        try
        {
            Require(window.MechRailItem.IsChecked == true
                && window.MechEditor.Visibility == Visibility.Visible
                && window.MapEditor.Visibility == Visibility.Collapsed
                && window.CampaignEditor.Visibility == Visibility.Collapsed,
                "Studio did not start on the mech section.");
            Require(window.CampaignRailItem.IsEnabled && window.NewCampaignMenuItem.IsEnabled,
                "Campaign rail or New project > Campaign menu item is disabled.");
            Require(window.MapRailItem.IsEnabled && window.NewMapMenuItem.IsEnabled
                && !window.ContentRailItem.IsEnabled && !window.NewContentMenuItem.IsEnabled,
                "Map should be available now; Content must stay disabled.");

            SelectRail(window.CampaignRailItem);
            Require(window.CampaignRailItem.IsChecked == true
                && window.CampaignEditor.Visibility == Visibility.Visible
                && window.MechEditor.Visibility == Visibility.Collapsed
                && !window.MechEditor.IsClosed,
                "Selecting the Campaign rail item did not show Campaign without closing Mech.");

            var section = window.CampaignEditor;
            Require(section.SavedOnlyHeading.Text == "Saved, not used in game yet",
                "The saved-only heading is missing or changed.");
            Require(section.IdNote.Text == "Changing the ID starts new saves.",
                "The campaign ID save-folder note is missing or changed.");

            ViewerChecks.Resize((FrameworkElement)window.Content,
                new Size(window.MinWidth, window.MinHeight));
            foreach (var button in new ButtonBase[]
            {
                section.RefreshMapsButton, section.CheckButton, section.ExportButton,
                section.InstallButton, section.CancelButton, section.AddMissionButton,
                section.FromMapProjectButton, section.RemoveButton, section.MoveUpButton,
                section.MoveDownButton, section.AcceptMapUpdateButton,
                section.UseChosenMapButton
            })
            {
                var bounds = button.TransformToAncestor(section)
                    .TransformBounds(new Rect(button.RenderSize));
                Require(bounds.Width > 0 && bounds.Left >= 0
                    && bounds.Right <= section.ActualWidth + 0.5,
                    $"{button.Name} does not fit at the window's minimum width.");
            }

            foreach (var control in new DependencyObject[]
            {
                section.ContentScroll, section.RefreshMapsButton, section.CheckButton,
                section.ExportButton, section.InstallButton, section.CancelButton,
                section.OperationProgress, section.CancellationNote, section.StatusStrip,
                section.Status, section.Details, section.TitleEditor, section.IdEditor,
                section.IdNote, section.VersionEditor, section.AuthorEditor,
                section.DescriptionEditor, section.MapPackPicker, section.MapMissionPicker,
                section.AddMissionButton, section.FromMapProjectButton, section.RemoveButton,
                section.MoveUpButton, section.MoveDownButton, section.AcceptMapUpdateButton,
                section.UseChosenMapButton, section.MissionList, section.SavedOnlyHeading,
                section.MissionTitleEditor, section.BriefingEditor, section.NextMissionEditor,
                section.BranchConditionsEditor, section.BranchConditionsError,
                section.SalvageEditor, section.SalvageError, section.PilotRosterEditor,
                section.PilotRosterError
            })
            {
                var name = AutomationProperties.GetName(control);
                Require(!string.IsNullOrWhiteSpace(name),
                    $"{control} is missing AutomationProperties.Name.");
            }

            SelectRail(window.MechRailItem);
            Require(window.MechRailItem.IsChecked == true
                && window.MechEditor.Visibility == Visibility.Visible
                && window.CampaignEditor.Visibility == Visibility.Collapsed,
                "Switching back to the Mech rail item did not show the mech section.");

            Require(MainWindow.CampaignIdFromFolderName("Iron March") == "iron_march"
                && MainWindow.CampaignIdFromFolderName("Op-Alpha 2!") == "op-alpha_2"
                && MainWindow.CampaignIdFromFolderName("___") == "new_campaign"
                && MainWindow.CampaignIdFromFolderName("MW3") == "new_campaign"
                && MainWindow.CampaignIdFromFolderName("CON") == "new_campaign",
                "CampaignIdFromFolderName did not sanitize or fall back as expected.");
        }
        finally { window.Close(); }
        return Task.CompletedTask;
    }

    public static async Task CheckProjectEditingAndPersistence(string root)
    {
        var stock = Folder(root, "stock");
        var library = Folder(root, "library");
        var layout = MakeLayout(root, "edit-app");
        var inputs = new LauncherInputs(
            new LauncherSettings { GamePath = stock, PackFolder = library },
            stock, Path.Combine(root, "mw3.exe"));

        bool failMapInputs = true;
        string mapAVersion = "1.0.0";
        string mapAFingerprint = "fp-a1";

        var bridge = new CampaignBridge("bridge.py", (arguments, _, _) =>
        {
            var command = arguments[3];
            if (command == "campaign-maps")
            {
                return Task.FromResult(new JsonObject
                {
                    ["ok"] = true,
                    ["card_keys_supported"] = false,
                    ["packs"] = new JsonArray
                    {
                        new JsonObject
                        {
                            ["id"] = "map_a",
                            ["name"] = "Map A",
                            ["version"] = mapAVersion,
                            ["fingerprint"] = mapAFingerprint,
                            ["usable"] = true,
                            ["problem"] = null,
                            ["missions"] = new JsonArray
                            {
                                new JsonObject { ["world"] = "alpha", ["number"] = 1 },
                                new JsonObject { ["world"] = "alpha", ["number"] = 2 }
                            }
                        },
                        new JsonObject
                        {
                            ["id"] = "map_bad",
                            ["name"] = "Broken Map",
                            ["version"] = "1.0.0",
                            ["fingerprint"] = "fp-bad",
                            ["usable"] = false,
                            ["problem"] = "missing alpha.gs",
                            ["missions"] = new JsonArray()
                        }
                    }
                });
            }
            if (command == "campaign-validate")
            {
                return Task.FromResult(new JsonObject
                {
                    ["ok"] = true,
                    ["problems"] = new JsonArray
                    {
                        new JsonObject
                        {
                            ["code"] = "campaign-author",
                            ["message"] = "Campaign-wide problem text",
                            ["mission"] = null
                        },
                        new JsonObject
                        {
                            ["code"] = "map-changed",
                            ["message"] = "Mission 1 map changed",
                            ["mission"] = 0
                        }
                    }
                });
            }
            throw new Exception("Unexpected campaign bridge command: " + command);
        });

        var window = CheckWindows.CreateWindow(root);
        window.AskToSaveChanges = () => MessageBoxResult.No;
        var section = window.CampaignEditor;
        section.Layout = layout;
        section.CreateBridge = _ => bridge;
        section.ResolveLauncherInputs = () => failMapInputs
            ? throw new InvalidDataException("Launcher settings are missing the game location.")
            : inputs;

        try
        {
            // New project > Campaign… derives ID and title from the folder name.
            var newFolder = Path.Combine(root, "Iron March");
            window.PickFolder = _ => newFolder;
            Click(window.NewCampaignMenuItem);
            Require(section.Project is not null
                && section.Project.Id == "iron_march"
                && section.Project.Title == "Iron March"
                && window.CampaignRailItem.IsChecked == true
                && window.Title.StartsWith("Iron March", StringComparison.Ordinal),
                "New project > Campaign did not create, open and select the campaign section.");

            // A folder with other files gets a new folder inside it, and its files stay. The
            // failed map load stays in the status text next to the path.
            var occupied = Folder(root, "campaign-occupied");
            File.WriteAllText(Path.Combine(occupied, "keep.txt"), "keep");
            window.PickFolder = _ => occupied;
            Click(window.NewCampaignMenuItem);
            var newCampaign = Path.GetFullPath(Path.Combine(occupied, "New Campaign"));
            // The installed maps load in the background, and the path is shown when that ends.
            for (int tries = 0; tries < 500 && !section.Status.Text.Contains(newCampaign); tries++)
                await Task.Delay(20);
            Require(section.Project!.Folder == newCampaign
                && section.Project.Title == "New Campaign"
                && section.Project.Id == "new_campaign"
                && section.Status.Text.Contains(newCampaign)
                && section.Status.Text.Contains("missing the game location")
                && File.ReadAllText(Path.Combine(occupied, "keep.txt")) == "keep",
                "New campaign did not use a new folder inside the chosen one.");

            // "Open it" opens the campaign that is already in the folder.
            window.AskToOpenExisting = _ => true;
            window.PickFolder = _ => newFolder;
            Click(window.NewCampaignMenuItem);
            Require(section.Project!.Folder == Path.GetFullPath(newFolder)
                && section.Project.Title == "Iron March",
                "Open it did not open the campaign in the chosen folder.");

            // Opening with a failing map load shows the failure but leaves editing/saving working.
            await section.UseProjectAsync(CampaignProject.Open(newFolder));
            Require(section.Status.Text.Contains("missing the game location")
                && !section.IsBusy && section.TitleEditor.IsEnabled,
                "Failed background map load did not report error or left editing disabled.");

            // "From map project…" shows the planned unavailability message.
            SectionChecks.Click(section.FromMapProjectButton);
            Require(section.Status.Text == CampaignSection.FromMapProjectMessage
                && section.Details.Text.Contains(CampaignSection.FromMapProjectMessage),
                "From map project button did not display the expected message.");

            // Refresh maps loads both usable and unusable packs.
            failMapInputs = false;
            await section.RefreshMapsAsync();
            var packOptions = section.MapPackPicker.Items.OfType<CampaignSection.MapPackOption>()
                .ToList();
            Require(packOptions.Count == 2, "Map pack picker did not list both packs.");
            var badPack = packOptions.Single(option => option.Map.Id == "map_bad");
            Require(badPack.DisplayText.Contains("missing alpha.gs"),
                "Unusable map pack did not show its problem.");
            section.MapPackPicker.SelectedItem = badPack;
            Require(!section.AddMissionButton.IsEnabled,
                "An unusable map pack could still be added.");

            // Add, reorder and remove missions through the controls.
            var goodPack = packOptions.Single(option => option.Map.Id == "map_a");
            section.MapPackPicker.SelectedItem = goodPack;
            Require(section.AddMissionButton.IsEnabled,
                "Add mission stayed disabled for a usable map pack.");
            section.MapMissionPicker.SelectedIndex = 0;
            SectionChecks.Click(section.AddMissionButton);
            section.MapMissionPicker.SelectedIndex = 1;
            SectionChecks.Click(section.AddMissionButton);
            Require(section.Rows.Count == 2
                && section.Rows[0].SourceSummary == "map_a / alpha 1"
                && section.Rows[1].SourceSummary == "map_a / alpha 2"
                && section.Rows[0].Heading.StartsWith("1. ", StringComparison.Ordinal)
                && section.Rows[1].Heading.StartsWith("2. ", StringComparison.Ordinal),
                "Added missions did not display expected position and map summary.");

            section.MissionList.SelectedIndex = 1;
            SectionChecks.Click(section.MoveUpButton);
            Require(section.Rows[0].Entry.MissionNumber == 2
                && section.Rows[1].Entry.MissionNumber == 1,
                "Move up did not reorder missions.");

            SectionChecks.Click(section.MoveDownButton);
            Require(section.Rows[0].Entry.MissionNumber == 1
                && section.Rows[1].Entry.MissionNumber == 2,
                "Move down did not reorder missions.");

            section.MissionList.SelectedIndex = 1;
            SectionChecks.Click(section.RemoveButton);
            Require(section.Rows.Count == 1 && section.Rows[0].Entry.MissionNumber == 1,
                "Remove did not delete the selected mission.");

            // Edit header and mission fields.
            section.TitleEditor.Text = "Operation Iron";
            section.VersionEditor.Text = "1.2.0";
            section.AuthorEditor.Text = "Commander";
            section.DescriptionEditor.Text = "Line 1\nLine 2";
            section.MissionList.SelectedIndex = 0;
            section.MissionTitleEditor.Text = "First Drop";
            section.BriefingEditor.Text = "Secure the drop zone.";
            section.NextMissionEditor.Text = "m01";
            section.BranchConditionsEditor.Text = "bonus = m01";
            section.SalvageEditor.Text = """{"enabled":true,"repair_points":400}""";
            section.PilotRosterEditor.Text = """[{"callsign":"Viper"}]""";

            // Invalid JSON in salvage shows an inline error, is not written and blocks Save.
            var campaignPath = Path.Combine(newFolder, "campaign.json");
            var beforeInvalidSave = File.ReadAllBytes(campaignPath);
            section.SalvageEditor.Text = "{bad json";
            Require(section.SalvageError.Text.Contains("Salvage must be valid JSON")
                && section.Project!.Missions[0].SalvageConfig?["repair_points"]?.GetValue<int>()
                    == 400,
                "Invalid salvage JSON did not show an inline error or corrupted the model.");
            Require(!section.SaveProject()
                && section.Status.Text.Contains("Salvage must be valid JSON")
                && File.ReadAllBytes(campaignPath).SequenceEqual(beforeInvalidSave),
                "Invalid salvage JSON did not block Save with the field error.");

            // Invalid branch syntax also blocks Save.
            section.SalvageEditor.Text = """{"enabled":true,"repair_points":400}""";
            Require(section.SalvageError.Text == "",
                "Fixing salvage JSON did not clear the error.");
            section.BranchConditionsEditor.Text = "missing equals sign";
            Require(section.BranchConditionsError.Text.Length > 0 && !section.SaveProject(),
                "Invalid branch conditions syntax did not block Save.");
            section.BranchConditionsEditor.Text = "bonus = m01";
            Require(section.BranchConditionsError.Text == "",
                "Fixing branch conditions did not clear the error.");

            // Save and reopen through the File menu, checking persistence.
            Click(window.SaveMenuItem);
            Require(!section.HasUnsavedChanges, "SaveMenuItem did not save the campaign.");

            window.PickFolder = _ => newFolder;
            Click(window.OpenMenuItem);
            Require(section.TitleEditor.Text == "Operation Iron"
                && section.VersionEditor.Text == "1.2.0"
                && section.AuthorEditor.Text == "Commander"
                && section.DescriptionEditor.Text == "Line 1\nLine 2"
                && section.Rows.Count == 1
                && section.Rows[0].Heading == "1. First Drop"
                && section.BriefingEditor.Text == "Secure the drop zone."
                && section.NextMissionEditor.Text == "m01"
                && section.BranchConditionsEditor.Text == "bonus = m01"
                && section.SalvageEditor.Text.Contains("\"repair_points\": 400")
                && section.PilotRosterEditor.Text.Contains("Viper"),
                "Reopened campaign did not restore all saved fields.");

            // Check places mission problems on mission rows and missionless ones in Details.
            await section.CheckCurrentAsync();
            Require(section.Rows[0].Problem.Contains("Mission 1 map changed")
                && section.Details.Text.Contains("Campaign-wide problem text"),
                "Check did not route mission and campaign-wide problems separately.");

            // Refresh maps with a newer version and accept the update.
            mapAVersion = "1.1.0";
            mapAFingerprint = "fp-a2";
            await section.RefreshMapsAsync();
            section.MissionList.SelectedIndex = 0;
            Require(section.AcceptMapUpdateButton.IsEnabled,
                "Accept map update was not enabled for a changed map.");
            SectionChecks.Click(section.AcceptMapUpdateButton);
            Require(section.Project!.Missions[0].PackVersion == "1.1.0"
                && section.Project.Missions[0].PackFingerprint == "fp-a2"
                && section.HasUnsavedChanges
                && !section.AcceptMapUpdateButton.IsEnabled,
                "Accept map update did not update the mission's map stamp.");

            // Untouched odd JSON shapes survive selecting, editing another field, and saving.
            var oddFolder = Folder(root, "odd-json");
            const string oddJson = """
                {
                  "format": "MW3_CAMPAIGN_V1",
                  "campaign_id": "odd_campaign",
                  "campaign_title": "Odd Shapes",
                  "version": "1.0.0",
                  "missions": [
                    {
                      "mission_id": "m01",
                      "title": "Odd Mission",
                      "pack_id": "map_a",
                      "world": "alpha",
                      "mission_number": 1,
                      "pack_version": "1.1.0",
                      "pack_fingerprint": "fp-a2",
                      "branch_conditions": ["unusual", 123],
                      "salvage_config": ["custom-salvage", { "nested": [1, 2] }],
                      "pilot_roster": { "unexpected_object": true }
                    }
                  ]
                }
                """;
            File.WriteAllText(Path.Combine(oddFolder, "campaign.json"), oddJson);
            await section.UseProjectAsync(CampaignProject.Open(oddFolder));
            section.MissionList.SelectedIndex = 0;
            section.TitleEditor.Text = "Odd Shapes Updated";
            Require(section.SaveProject(), "Saving a campaign with untouched odd JSON failed.");

            var reopenedOdd = CampaignProject.Open(oddFolder);
            Require(reopenedOdd.Title == "Odd Shapes Updated"
                && JsonNode.DeepEquals(reopenedOdd.Missions[0].BranchConditions,
                    JsonNode.Parse("""["unusual", 123]"""))
                && JsonNode.DeepEquals(reopenedOdd.Missions[0].SalvageConfig,
                    JsonNode.Parse("""["custom-salvage", { "nested": [1, 2] }]"""))
                && JsonNode.DeepEquals(reopenedOdd.Missions[0].PilotRoster,
                    JsonNode.Parse("""{ "unexpected_object": true }""")),
                "Untouched odd JSON in branch_conditions, salvage or pilot_roster was altered.");

            // Branch conditions whose keys or values cannot survive "name = mission id"
            // stay in JSON form and can be edited and saved as a JSON object without loss.
            var specialBranchFolder = Folder(root, "special-branches");
            const string specialBranchJson = """
                {
                  "format": "MW3_CAMPAIGN_V1",
                  "campaign_id": "branch_campaign",
                  "campaign_title": "Branch Shapes",
                  "version": "1.0.0",
                  "missions": [
                    {
                      "mission_id": "m01",
                      "title": "Equals Key",
                      "pack_id": "map_a",
                      "world": "alpha",
                      "mission_number": 1,
                      "pack_version": "1.1.0",
                      "pack_fingerprint": "fp-a2",
                      "branch_conditions": { "score=100": "m02", "alt": "m03" }
                    },
                    {
                      "mission_id": "m02",
                      "title": "Empty Target",
                      "pack_id": "map_a",
                      "world": "alpha",
                      "mission_number": 1,
                      "pack_version": "1.1.0",
                      "pack_fingerprint": "fp-a2",
                      "branch_conditions": { "skip": "", "alt": "m03" }
                    }
                  ]
                }
                """;
            File.WriteAllText(Path.Combine(specialBranchFolder, "campaign.json"),
                specialBranchJson);
            await section.UseProjectAsync(CampaignProject.Open(specialBranchFolder));

            section.MissionList.SelectedIndex = 0;
            Require(section.BranchConditionsEditor.Text.TrimStart().StartsWith('{'),
                "Branch key with '=' did not stay in JSON form.");
            section.BranchConditionsEditor.Text =
                """{ "score=100": "m02", "alt": "m04", "meta": { "tier": 2 } }""";
            Require(section.BranchConditionsError.Text == "",
                "Valid JSON branch_conditions object was rejected.");

            section.MissionList.SelectedIndex = 1;
            Require(section.BranchConditionsEditor.Text.TrimStart().StartsWith('{'),
                "Branch with empty target did not stay in JSON form.");
            section.BranchConditionsEditor.Text = """{ "skip": "", "alt": "m04" }""";
            Require(section.BranchConditionsError.Text == "",
                "Editing JSON branch_conditions with an empty target failed.");

            section.BranchConditionsEditor.Text = "{not valid json";
            Require(section.BranchConditionsError.Text.Contains("valid JSON")
                && !section.SaveProject(),
                "Malformed JSON branch_conditions did not block Save.");
            section.BranchConditionsEditor.Text = """{ "skip": "", "alt": "m04" }""";
            Require(section.SaveProject(), "Saving valid JSON branch_conditions failed.");

            var reopenedBranches = CampaignProject.Open(specialBranchFolder);
            var expectedBranch0 = JsonNode.Parse(
                """{ "score=100": "m02", "alt": "m04", "meta": { "tier": 2 } }""");
            var expectedBranch1 = JsonNode.Parse("""{ "skip": "", "alt": "m04" }""");
            Require(JsonNode.DeepEquals(
                    reopenedBranches.Missions[0].BranchConditions, expectedBranch0)
                && JsonNode.DeepEquals(
                    reopenedBranches.Missions[1].BranchConditions, expectedBranch1),
                "Edited JSON branch_conditions did not round-trip unchanged.");

            // A mission with no recorded map mission can take the chosen one and keep its text.
            var browserFolder = Folder(root, "browser-made");
            File.WriteAllText(Path.Combine(browserFolder, "campaign.json"),
                """
                {"format":"MW3_CAMPAIGN_V1","missions":[
                {"mission_id":"m01","title":"Landing","pack_id":"gone","briefing_text":"Hold"}]}
                """);
            await section.UseProjectAsync(CampaignProject.Open(browserFolder));
            section.MissionList.SelectedIndex = 0;
            Require(section.UseChosenMapButton.IsEnabled,
                "Use chosen map was not enabled with a mission and a map mission selected.");
            SectionChecks.Click(section.UseChosenMapButton);
            var repaired = section.Project!.Missions[0];
            Require(repaired.PackId == "map_a" && repaired.MissionNumber is not null
                && repaired.PackFingerprint == "fp-a2" && repaired.BriefingText == "Hold"
                && section.HasUnsavedChanges,
                "Use chosen map did not set the map mission or lost the mission's text.");
        }
        finally { window.Close(); }
    }

    public static async Task CheckSwitchingAndSavePrompts(string root)
    {
        var campaignFirst = Path.Combine(root, "camp-first");
        var campaignSecond = Path.Combine(root, "camp-second");
        CampaignProject.Create(campaignFirst, "camp_first", "First Campaign");
        CampaignProject.Create(campaignSecond, "camp_second", "Second Campaign");
        var mechFolder = ViewerChecks.CreateProject(root, "mech-switch", withSources: false, null);

        var contentFolder = Folder(root, "unusable-content");
        File.WriteAllText(Path.Combine(contentFolder, "studio.json"),
            """{"type":"content"}""");
        var damagedCampaign = Folder(root, "damaged-campaign");
        File.WriteAllText(Path.Combine(damagedCampaign, "campaign.json"), "{");
        var window = CheckWindows.CreateWindow(root);
        var campaign = window.CampaignEditor;
        var mech = window.MechEditor;
        int questions = 0;
        var answer = MessageBoxResult.No;
        window.AskToSaveChanges = () => { questions++; return answer; };
        campaign.Layout = MakeLayout(root, "switch-app");
        mech.CreateBridge = _ => new BridgeClient("bridge.py",
            (arguments, _, _) => Task.FromResult(ViewerChecks.WriteInspection(arguments)));
        campaign.CreateBridge = _ => EmptyMapsBridge();
        campaign.ResolveLauncherInputs = () => DummyInputs(root);

        try
        {
            await campaign.UseProjectAsync(CampaignProject.Open(campaignFirst));
            var opened = campaign.Project!;
            campaign.TitleEditor.Text = "Edited First";
            var title = window.Title;

            void RequireCampaignUnchanged(string situation)
            {
                Require(ReferenceEquals(campaign.Project, opened) && campaign.HasUnsavedChanges
                    && campaign.TitleEditor.Text == "Edited First" && window.Title == title
                    && mech.Project is null,
                    $"{situation} lost the open campaign or its edits.");
            }

            // Failed opens keep the open campaign and its edits. (A map project opens now, in
            // the map section, so it is not a failed open any more.)
            foreach (var badFolder in new[] { contentFolder, damagedCampaign })
            {
                window.PickFolder = _ => badFolder;
                campaign.Status.Text = "";
                Click(window.OpenMenuItem);
                Require(campaign.Status.Text.Length > 0, "Failed open showed no error.");
                RequireCampaignUnchanged("Failed open");
            }

            // A folder with a project in it, "Choose another folder", then a cancelled picker.
            var offered = new List<string>();
            window.AskToOpenExisting = offeredFolder =>
            {
                offered.Add(offeredFolder);
                return false;
            };
            int picks = 0;
            window.PickFolder = _ =>
            {
                picks++;
                return picks == 1 ? campaignSecond : null;
            };
            Click(window.NewCampaignMenuItem);
            Require(picks == 2 && offered.SequenceEqual([Path.GetFullPath(campaignSecond)]),
                "New campaign did not ask about the project, then for another folder.");
            RequireCampaignUnchanged("Choosing another folder and cancelling");

            // Cancelled folder picker keeps the open campaign.
            window.PickFolder = _ => null;
            Click(window.OpenMenuItem);
            RequireCampaignUnchanged("Cancelled picker");

            // Save question Cancel aborts both Open and Close.
            answer = MessageBoxResult.Cancel;
            window.PickFolder = _ => throw new Exception("Picker opened after Cancel.");
            Click(window.OpenMenuItem);
            RequireCampaignUnchanged("Cancel on Open");
            window.Close();
            Require(!campaign.IsClosed && !mech.IsClosed, "Cancel still closed the window.");
            RequireCampaignUnchanged("Cancel on Close");

            // Switching rail items never closes the open project; File > Save saves the open one.
            SelectRail(window.MechRailItem);
            Require(window.MechEditor.Visibility == Visibility.Visible
                && ReferenceEquals(campaign.Project, opened) && campaign.HasUnsavedChanges,
                "Switching rail to Mech closed the open campaign.");
            Click(window.SaveMenuItem);
            Require(!campaign.HasUnsavedChanges
                && CampaignProject.Open(campaignFirst).Title == "Edited First",
                "File > Save did not save the open campaign while viewing the Mech rail.");

            // Failed File > Save selects the open project's rail so its error is visible.
            var savedCampaignPath = Path.Combine(campaignFirst, "campaign.json");
            var savedCampaignBytes = File.ReadAllBytes(savedCampaignPath);
            try
            {
                File.WriteAllText(savedCampaignPath, """{ "external": true }""");
                campaign.TitleEditor.Text = "Blocked Save";
                Click(window.SaveMenuItem);
                Require(window.CampaignRailItem.IsChecked == true
                    && window.CampaignEditor.Visibility == Visibility.Visible
                    && campaign.HasUnsavedChanges
                    && campaign.Status.Text.Contains("changed on disk"),
                    "Failed File > Save did not switch to the campaign rail or show its error.");
            }
            finally
            {
                File.WriteAllBytes(savedCampaignPath, savedCampaignBytes);
            }

            // Save question Yes saves the campaign before opening the next campaign.
            campaign.TitleEditor.Text = "Edited Again";
            answer = MessageBoxResult.Yes;
            window.PickFolder = _ => campaignSecond;
            Click(window.OpenMenuItem);
            Require(campaign.Project!.Folder == Path.GetFullPath(campaignSecond)
                && !campaign.HasUnsavedChanges
                && window.CampaignRailItem.IsChecked == true
                && window.Title.StartsWith("camp-second", StringComparison.Ordinal),
                "Opening a second campaign did not switch cleanly.");
            Require(CampaignProject.Open(campaignFirst).Title == "Edited Again",
                "Answering Yes did not save the previous campaign.");

            // Opening a mech project closes the campaign and selects the Mech rail.
            answer = MessageBoxResult.No;
            campaign.TitleEditor.Text = "Discard Me";
            window.PickFolder = _ => mechFolder;
            Click(window.OpenMenuItem);
            Require(mech.Project is not null
                && mech.Project.Folder == Path.GetFullPath(mechFolder)
                && campaign.Project is null && !campaign.HasUnsavedChanges
                && window.MechRailItem.IsChecked == true
                && window.MechEditor.Visibility == Visibility.Visible
                && window.Title.StartsWith("mech-switch", StringComparison.Ordinal),
                "Opening a mech project did not close the campaign or switch to Mech.");

            // Opening a campaign closes the mech project without disposing the mech viewer.
            mech.ModelEditor.Text = "hatamoto_x";
            window.PickFolder = _ => campaignFirst;
            Click(window.OpenMenuItem);
            Require(campaign.Project is not null
                && campaign.Project.Folder == Path.GetFullPath(campaignFirst)
                && mech.Project is null && !mech.HasUnsavedChanges && !mech.IsClosed
                && window.CampaignRailItem.IsChecked == true
                && window.CampaignEditor.Visibility == Visibility.Visible
                && window.MechEditor.Visibility == Visibility.Collapsed
                && window.Title.StartsWith("camp-first", StringComparison.Ordinal),
                "Opening a campaign did not close the mech project or switch to Campaign.");

            int questionsBeforeClose = questions;
            window.Close();
            Require(campaign.IsClosed && mech.IsClosed && questions == questionsBeforeClose,
                "Closing an unedited campaign prompted or failed to shut down both sections.");
        }
        finally
        {
            answer = MessageBoxResult.No;
            if (!campaign.IsClosed) window.Close();
        }
    }

    public static async Task CheckExportAndInstallLifecycle(Application application, string root)
    {
        var firstFolder = Path.Combine(root, "exp-first");
        var secondFolder = Path.Combine(root, "exp-second");
        CampaignProject.Create(firstFolder, "iron_march", "Iron March");
        CampaignProject.Create(secondFolder, "other_camp", "Other Campaign");

        var stock = Folder(root, "exp-stock");
        var library = Folder(root, "exp-library");
        var runtime = Path.Combine(root, "mw3.exe");
        var layout = MakeLayout(root, "exp-app");
        var inputs = new LauncherInputs(
            new LauncherSettings { GamePath = stock, PackFolder = library }, stock, runtime);

        bool holdBuild = false;
        bool failBuild = false;
        var buildEntered = NewSignal();
        TaskCompletionSource? releaseBuild = null;
        CancellationToken lateBuildToken = default;
        var calls = new List<string>();

        var bridge = new CampaignBridge("bridge.py", async (arguments, _, token) =>
        {
            token.ThrowIfCancellationRequested();
            var command = arguments[3];
            calls.Add(command);
            if (command == "campaign-maps")
            {
                return new JsonObject
                {
                    ["ok"] = true, ["card_keys_supported"] = false, ["packs"] = new JsonArray()
                };
            }
            if (command == "campaign-build")
            {
                if (holdBuild)
                {
                    lateBuildToken = token;
                    buildEntered.TrySetResult();
                    if (releaseBuild is not null) await releaseBuild.Task;
                    else await Task.Delay(Timeout.InfiniteTimeSpan, token);
                }
                if (failBuild)
                    throw new BridgeException("campaign-build", "simulated build failure");
                var outDir = ArgValue(arguments, "--output")!;
                Directory.CreateDirectory(outDir);
                var archive = Path.Combine(outDir, "iron_march.mw3pack");
                File.WriteAllText(archive, "campaign archive bytes");
                return new JsonObject
                {
                    ["ok"] = true,
                    ["archive"] = archive,
                    ["entry"] = "iron_march~iron_march",
                    ["notes"] = new JsonArray("card keys left out", "second export note")
                };
            }
            if (command == "campaign-check")
            {
                return new JsonObject
                {
                    ["ok"] = true,
                    ["pack"] = ArgValue(arguments, "--pack"),
                    ["entry"] = "iron_march~iron_march",
                    ["message"] = "ok"
                };
            }
            throw new Exception("Unexpected command: " + command);
        });

        var window = CheckWindows.CreateWindow(root);
        window.AskToSaveChanges = () => MessageBoxResult.No;
        var section = window.CampaignEditor;
        section.Layout = layout;
        section.CreateBridge = _ => bridge;
        section.ResolveLauncherInputs = () => inputs;

        try
        {
            await section.UseProjectAsync(CampaignProject.Open(firstFolder));
            calls.Clear();

            // Check and Export require a saved project.
            section.TitleEditor.Text = "Unsaved Title";
            await section.CheckCurrentAsync();
            Require(calls.Count == 0 && section.Status.Text.Contains("Save the campaign"),
                "Check ran on an unsaved campaign.");
            await section.ExportCurrentAsync();
            Require(calls.Count == 0 && section.CheckedExport is null
                && section.Status.Text.Contains("Save the campaign"),
                "Export ran on an unsaved campaign.");
            Require(section.SaveProject(), "Could not save before export.");

            // Successful export displays archive, SHA-256 and every note.
            await section.ExportCurrentAsync();
            Require(section.CheckedExport is not null && section.InstallButton.IsEnabled
                && section.Details.Text.Contains(section.CheckedExport.Run.Archive)
                && section.Details.Text.Contains(section.CheckedExport.Run.Sha256)
                && section.Details.Text.Contains("card keys left out")
                && section.Details.Text.Contains("second export note"),
                "Export did not display archive, SHA-256 and all notes.");
            var checkedExport = section.CheckedExport!;

            // Any edit clears the checked export.
            section.TitleEditor.Text = "Changed After Export";
            Require(section.CheckedExport is null && !section.InstallButton.IsEnabled,
                "Editing the campaign did not clear CheckedExport.");
            Require(section.SaveProject(), "Could not save after edit.");

            // Export cancellation clears CheckedExport.
            holdBuild = true;
            buildEntered = NewSignal();
            var cancelledExport = section.ExportCurrentAsync();
            await buildEntered.Task;
            Require(section.IsBusy && section.CancelButton.IsEnabled
                && !window.ProjectMenu.IsEnabled,
                "Building did not disable the menu or enable Cancel.");
            SectionChecks.Click(section.CancelButton);
            await cancelledExport;
            Require(!section.IsBusy && section.CheckedExport is null
                && !section.InstallButton.IsEnabled
                && section.Status.Text.Contains("Export cancelled"),
                "Cancelled export retained CheckedExport or wrong status.");
            holdBuild = false;

            // Export failure shows the error and leaves CheckedExport null.
            failBuild = true;
            await section.ExportCurrentAsync();
            Require(section.CheckedExport is null && !section.InstallButton.IsEnabled
                && section.Status.Text.Contains("simulated build failure"),
                "Failed export did not report its error or kept CheckedExport.");
            failBuild = false;

            // Late export result after another project opened is cancelled and ignored.
            holdBuild = true;
            buildEntered = NewSignal();
            releaseBuild = NewSignal();
            lateBuildToken = default;
            var lateExport = section.ExportCurrentAsync();
            await buildEntered.Task;
            await section.UseProjectAsync(CampaignProject.Open(secondFolder));
            bool cancelledOnDetach = lateBuildToken.IsCancellationRequested;
            releaseBuild.SetResult();
            await lateExport;
            Require(cancelledOnDetach,
                "Detaching a running export did not cancel its background operation.");
            Require(section.Project!.Folder == Path.GetFullPath(secondFolder)
                && section.CheckedExport is null && !section.InstallButton.IsEnabled
                && !section.Details.Text.Contains("iron_march.mw3pack"),
                "A late export result leaked into the newly opened campaign.");
            holdBuild = false;
            releaseBuild = null;

            // Reopen first campaign for install lifecycle checks.
            await section.UseProjectAsync(CampaignProject.Open(firstFolder));
            var installed = new PackManifest
            {
                Id = "iron_march",
                DirectoryPath = Path.Combine(root, "installed-campaign")
            };

            // Install failure keeps CheckedExport so the user can retry.
            section.AcceptCheckedExport(checkedExport);
            section.InstallPack = (_, _, _, _) =>
                Task.FromException<InstallAndTestResult>(new IOException("Simulated install fail"));
            await section.InstallCurrentAsync();
            Require(ReferenceEquals(section.CheckedExport, checkedExport)
                && section.InstallButton.IsEnabled
                && section.Status.Text.Contains("Simulated install fail"),
                "Failed install prevented retry or hid the error.");

            // Cancel, launch-failure and launched modes match MechSection phases and guards.
            Action<string>? sessionLog = null;
            var sessionEnded = NewSignal();
            foreach (var mode in new[] { "cancel", "launch-failure", "launched" })
            {
                var entered = NewSignal();
                var finish = NewSignal();
                CancellationToken observed = default;
                section.InstallPack = async (exportArg, progress, log, token) =>
                {
                    Require(exportArg.EntryId == "iron_march~iron_march",
                        "InstallPack did not receive the checked campaign export.");
                    observed = token;
                    sessionLog = log;
                    section.ShowPhase("Installing");
                    progress.Report(new PackInstallProgress("copying", 40, 100));
                    entered.SetResult();
                    await finish.Task;
                    if (mode == "cancel")
                    {
                        return new InstallAndTestResult(installed, false, true,
                            "Pack installed at fixture. Installation completed; launch cancelled.",
                            null, null);
                    }
                    section.ShowPhase("Starting");
                    application.Dispatcher.Invoke(() =>
                    {
                        Require(!section.CancelButton.IsEnabled,
                            "Cancel stayed enabled after Starting began.");
                        window.Close();
                        Require(!section.IsClosed, "Window closed while Starting.");
                    });
                    if (mode == "launch-failure")
                    {
                        return new InstallAndTestResult(installed, false, false,
                            "Pack installed; launch failed. detail", "detail", null);
                    }
                    return new InstallAndTestResult(installed, true, false,
                        "Pack installed at fixture.", null, sessionEnded.Task);
                };

                section.AcceptCheckedExport(checkedExport);
                var operation = section.InstallCurrentAsync();
                await entered.Task;
                Require(section.IsBusy && section.CancelButton.IsEnabled
                    && !section.ExportButton.IsEnabled && !section.InstallButton.IsEnabled
                    && !window.ProjectMenu.IsEnabled,
                    "Install busy state left conflicting controls enabled.");
                Require(!section.OperationProgress.IsIndeterminate
                    && section.OperationProgress.Value == 40,
                    "Install progress did not drive OperationProgress.");
                SelectRail(window.MechRailItem);
                window.Close();
                Require(!section.IsClosed && window.CampaignRailItem.IsChecked == true
                    && window.CampaignEditor.Visibility == Visibility.Visible
                    && section.Status.Text.Contains("before closing"),
                    "Window closed while busy or did not reveal the busy campaign section.");
                if (mode == "cancel")
                {
                    SectionChecks.Click(section.CancelButton);
                    Require(observed.IsCancellationRequested && !operation.IsCompleted
                        && section.CancellationNote.Text.Contains("Waiting for installation"),
                        "Install cancellation did not wait for transaction or note deferral.");
                }
                finish.SetResult();
                await operation;
                Require(!section.IsBusy && !section.CancelButton.IsEnabled
                    && window.ProjectMenu.IsEnabled && section.CheckedExport is null,
                    "Install did not restore UI state or clear CheckedExport.");
                string expectedText = mode switch
                {
                    "cancel" => "launch cancelled",
                    "launch-failure" => "Pack installed; launch failed.",
                    _ => "reaching the pilot screen is not confirmed"
                };
                Require(section.Status.Text.Contains(expectedText),
                    $"Missing expected install status for {mode}: {section.Status.Text}");
                if (mode == "launched")
                {
                    Require(section.Status.Text.Contains("Game process started")
                        && section.Details.Text.Contains(
                            "--entry iron_march~iron_march --entry-play"),
                        "Launched campaign did not note process start and entry arguments.");
                }
            }

            sessionLog!("Campaign game log while open.");
            Require(section.Details.Text.Contains("Campaign game log while open."),
                "Session log did not appear while Studio was open.");

            // Late install result after another project opened is cancelled and ignored.
            var lateInstallEntered = NewSignal();
            var lateInstallFinish = NewSignal();
            CancellationToken lateInstallToken = default;
            section.InstallPack = async (_, _, _, token) =>
            {
                lateInstallToken = token;
                lateInstallEntered.SetResult();
                await lateInstallFinish.Task;
                return new InstallAndTestResult(installed, true, false,
                    "Late install result.", null, null);
            };
            section.AcceptCheckedExport(checkedExport);
            var lateInstall = section.InstallCurrentAsync();
            await lateInstallEntered.Task;
            await section.UseProjectAsync(CampaignProject.Open(secondFolder));
            bool installCancelledOnDetach = lateInstallToken.IsCancellationRequested;
            lateInstallFinish.SetResult();
            await lateInstall;
            Require(installCancelledOnDetach,
                "Detaching a running install before launch did not cancel its token.");
            Require(section.Project!.Folder == Path.GetFullPath(secondFolder)
                && !section.Status.Text.Contains("Late install result.")
                && !section.Details.Text.Contains("Late install result."),
                "A late install result touched the newly opened campaign.");

            // Detaching once the game is already starting leaves the token uncancelled.
            var startingEntered = NewSignal();
            var startingFinish = NewSignal();
            CancellationToken startingToken = default;
            section.InstallPack = async (_, _, _, token) =>
            {
                startingToken = token;
                section.ShowPhase("Starting");
                startingEntered.SetResult();
                await startingFinish.Task;
                return new InstallAndTestResult(installed, true, false,
                    "Started.", null, null);
            };
            section.AcceptCheckedExport(checkedExport);
            var startingInstall = section.InstallCurrentAsync();
            await startingEntered.Task;
            await section.UseProjectAsync(CampaignProject.Open(firstFolder));
            bool cancelledWhileStarting = startingToken.IsCancellationRequested;
            startingFinish.SetResult();
            await startingInstall;
            Require(!cancelledWhileStarting,
                "Detaching while game launch was starting cancelled the operation.");

            window.Close();
            Require(section.IsClosed, "Closing an idle campaign window failed.");
            var detailsAtClose = section.Details.Text;
            sessionLog("Session log after close.");
            Require(section.Details.Text == detailsAtClose,
                "Late session log wrote into a closed CampaignSection.");
            sessionEnded.SetResult();
        }
        finally
        {
            releaseBuild?.TrySetResult();
            if (!section.IsClosed) window.Close();
        }
    }

    internal static CampaignBridge EmptyMapsBridge() =>
        new("bridge.py", (_, _, _) => Task.FromResult(new JsonObject
        {
            ["ok"] = true, ["card_keys_supported"] = false, ["packs"] = new JsonArray()
        }));

    private static ModStudioLayout MakeLayout(string root, string name) =>
        new(Path.Combine(root, name), Path.Combine(root, name + "-tools"),
            "python.exe", IsInstalled: false);

    private static LauncherInputs DummyInputs(string root)
    {
        var stock = Folder(root, "dummy-stock");
        var library = Folder(root, "dummy-library");
        return new LauncherInputs(
            new LauncherSettings { GamePath = stock, PackFolder = library },
            stock, Path.Combine(root, "mw3.exe"));
    }

    private static string Folder(string root, string name)
    {
        var path = Path.Combine(root, name);
        Directory.CreateDirectory(path);
        return path;
    }

    private static string? ArgValue(IReadOnlyList<string> arguments, string flag)
    {
        for (int index = 0; index < arguments.Count - 1; index++)
        {
            if (arguments[index] == flag) return arguments[index + 1];
        }
        return null;
    }

    private static TaskCompletionSource NewSignal() =>
        new(TaskCreationOptions.RunContinuationsAsynchronously);

    private static void SelectRail(RadioButton item)
    {
        ISelectionItemProvider provider = new RadioButtonAutomationPeer(item);
        provider.Select();
    }

    private static void Click(MenuItem item) =>
        item.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));

    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }
}
