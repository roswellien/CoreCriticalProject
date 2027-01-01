using System.IO;
using System.IO.Compression;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Automation.Peers;
using System.Windows.Automation.Provider;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Media;
using System.Windows.Media.Imaging;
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
        var window = new MainWindow();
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
            Require(Equals(section.SavedOnlyExpander.Header, "Other saved settings (not used in game yet)"),
                "The saved-only expander header is missing or changed.");
            Require(section.TryFindResource("StudioExpander") is Style expanderStyle
                && ReferenceEquals(section.SavedOnlyExpander.Style, expanderStyle)
                && ReferenceEquals(section.TechnicalDetails.Style, expanderStyle),
                "The saved-only and technical-details expanders do not use the shared StudioExpander style.");
            Require(Equals(section.TechnicalDetails.Header, "Details")
                && !section.TechnicalDetails.IsExpanded,
                "The technical-details expander must start closed with the header 'Details'.");
            Require(!section.SavedOnlyExpander.IsExpanded,
                "The saved-only expander must start closed.");
            Require(section.OperationPanel.Visibility == Visibility.Collapsed
                && section.Details.Visibility == Visibility.Collapsed
                && section.TechnicalDetails.Visibility == Visibility.Collapsed,
                "The idle operation panel and the empty details boxes must start collapsed.");
            Require(section.MissionTitleHint.Text
                == "Names the mission in this list. The game doesn't show it yet.",
                "The mission title hint is missing or changed.");
            Require(section.InstallButton.ToolTip is string installTip
                && installTip == "Export the campaign first."
                && ToolTipService.GetShowOnDisabled(section.InstallButton)
                && ToolTipService.GetIsEnabled(section.InstallButton),
                "Install and play lost its export-first tooltip or its show-while-disabled flag.");
            Require(ScrollViewer.GetHorizontalScrollBarVisibility(section.MissionList)
                == ScrollBarVisibility.Disabled,
                "A long mission problem must wrap instead of scrolling sideways.");
            Require(section.BranchHint.Text
                == "A mission without secondary goals uses Next mission.",
                "The branch hint under the three lists is missing or changed.");
            Require(AutomationProperties.GetName(section.SecondaryCompletePicker)
                    == "Secondary goals complete branch"
                && AutomationProperties.GetName(section.SecondaryFailedPicker)
                    == "Secondary goal missed branch",
                "The branch lists' automation names did not switch to 'goals'.");
            Require(section.BranchesUnsupportedNote.Visibility == Visibility.Collapsed,
                "The branches unsupported note must start hidden.");
            Require(section.IdNote.Text == "Changing the ID starts new saves.",
                "The campaign ID save-folder note is missing or changed.");
            Require(section.CardMenuNote.Text
                == "The game shows the picture, author and description in its campaign menu.",
                "The campaign card menu note is missing or changed.");
            Require(section.CardPictureFrame.Width == 156
                && section.CardPictureFrame.Height == 78
                && section.CardPictureFrame.ClipToBounds
                && section.CardPicturePreview.Stretch == Stretch.UniformToFill,
                "The card picture preview frame is not fixed 156x78 cover-cropped.");

            ViewerChecks.Resize((FrameworkElement)window.Content,
                new Size(window.MinWidth, window.MinHeight));
            foreach (var button in new ButtonBase[]
            {
                section.RefreshMapsButton, section.CheckButton, section.ExportButton,
                section.InstallButton, section.CancelButton, section.ChoosePictureButton,
                section.RemovePictureButton, section.AddMissionButton,
                section.FromMapProjectButton, section.RemoveButton, section.MoveUpButton,
                section.MoveDownButton, section.AcceptMapUpdateButton,
                section.UseChosenMapButton
            })
            {
                // The idle operation panel is collapsed, so its Cancel button has no size.
                if (button == section.CancelButton
                    && section.OperationPanel.Visibility != Visibility.Visible)
                {
                    continue;
                }
                var bounds = button.TransformToAncestor(section)
                    .TransformBounds(new Rect(button.RenderSize));
                Require(bounds.Width > 0 && bounds.Left >= 0
                    && bounds.Right <= section.ActualWidth + 0.5,
                    $"{button.Name} does not fit at the window's minimum width.");
            }

            // The three branch lists sit above the saved-only expander, below a thin rule.
            var pickerTop = section.NextMissionPicker.TransformToAncestor(section)
                .Transform(new Point(0, 0)).Y;
            var headingTop = section.SavedOnlyExpander.TransformToAncestor(section)
                .Transform(new Point(0, 0)).Y;
            Require(pickerTop >= 0 && headingTop >= 0 && pickerTop < headingTop,
                "The branch lists are not above the saved-only expander.");

            foreach (var control in new DependencyObject[]
            {
                section.ContentScroll, section.RefreshMapsButton, section.CheckButton,
                section.ExportButton, section.InstallButton, section.CancelButton,
                section.OperationProgress, section.CancellationNote, section.OperationPanel,
                section.StatusStrip,
                section.Status, section.Details, section.TechnicalDetails,
                section.TechnicalDetailsText, section.TitleEditor, section.IdEditor,
                section.IdNote, section.VersionEditor, section.AuthorEditor,
                section.DescriptionEditor, section.CardPicturePreview, section.CardPictureName,
                section.ChoosePictureButton, section.RemovePictureButton,
                section.CardPictureError, section.CardMenuNote, section.MapPackPicker,
                section.MapMissionPicker, section.AddMissionButton, section.FromMapProjectButton,
                section.RemoveButton, section.MoveUpButton, section.MoveDownButton,
                section.AcceptMapUpdateButton, section.UseChosenMapButton, section.MissionList,
                section.SavedOnlyExpander, section.MissionTitleHint,
                section.MissionTitleEditor, section.BriefingEditor,
                section.NextMissionPicker, section.SecondaryCompletePicker,
                section.SecondaryFailedPicker, section.BranchConditionsError,
                section.BranchHint, section.BranchesUnsupportedNote,
                section.SalvageEditor, section.SalvageError,
                section.PilotRosterEditor, section.PilotRosterError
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
        bool branchesCap = false;
        bool mapsQueried = true;
        bool mapsOmitPacks = false;

        var bridge = new CampaignBridge("bridge.py", (arguments, _, _) =>
        {
            var command = arguments[3];
            if (command == "campaign-maps")
            {
                return Task.FromResult(new JsonObject
                {
                    ["ok"] = true,
                    ["card_keys_supported"] = false,
                    ["branches_supported"] = branchesCap,
                    ["runtime_queried"] = mapsQueried,
                    ["packs"] = mapsOmitPacks ? new JsonArray() : new JsonArray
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
                        },
                        new JsonObject
                        {
                            ["id"] = "map_a2",
                            ["name"] = "Map A",
                            ["version"] = "2.0.0",
                            ["fingerprint"] = "fp-a2x",
                            ["usable"] = true,
                            ["problem"] = null,
                            ["missions"] = new JsonArray
                            {
                                new JsonObject { ["world"] = "alpha", ["number"] = 1 }
                            }
                        },
                        new JsonObject
                        {
                            ["id"] = "map_w",
                            ["name"] = "",
                            ["version"] = "1.0.0",
                            ["fingerprint"] = "fp-w",
                            ["usable"] = true,
                            ["problem"] = null,
                            ["missions"] = new JsonArray
                            {
                                new JsonObject { ["world"] = "alpha", ["number"] = 1 },
                                new JsonObject { ["world"] = "beta", ["number"] = 1 }
                            }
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

        var window = new MainWindow { AskToSaveChanges = () => MessageBoxResult.No };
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

            // Opening with a failing map load shows the failure but leaves editing/saving working.
            await section.UseProjectAsync(CampaignProject.Open(newFolder));
            Require(section.Status.Text.Contains("missing the game location")
                && !section.IsBusy && section.TitleEditor.IsEnabled,
                "Failed background map load did not report error or left editing disabled.");

            // "From map project…" asks for a map project folder; a cancelled picker changes nothing.
            section.PickMapProjectFolder = _ => null;
            await section.AddFromMapProjectAsync();
            Require(section.Status.Text.Contains("no map project folder")
                && section.Project!.Missions.Count == 0
                && !section.HasUnsavedChanges && !section.IsBusy,
                "A cancelled map-project picker did not stop the import cleanly.");

            // Refresh maps loads both usable and unusable packs.
            failMapInputs = false;
            await section.RefreshMapsAsync();
            Require(section.CardMenuNote.Text == CampaignSection.CardNotShownMessage,
                "The card note still promised a card that the installed game can't show.");
            Require(section.Details.Visibility == Visibility.Collapsed,
                "The details box did not collapse while its text is empty.");
            var packOptions = section.MapPackPicker.Items.OfType<CampaignSection.MapPackOption>()
                .ToList();
            Require(packOptions.Count == 4, "Map pack picker did not list all four packs.");
            Require(packOptions.Single(option => option.Map.Id == "map_a").DisplayText
                    == "Map A (map_a) v1.0.0"
                && packOptions.Single(option => option.Map.Id == "map_a2").DisplayText
                    == "Map A (map_a2) v2.0.0",
                "Two packs with one name did not show their IDs in brackets.");
            Require(packOptions.Single(option => option.Map.Id == "map_w").DisplayText
                == "map_w v1.0.0",
                "A pack without a name did not show its ID with its version.");
            var badPack = packOptions.Single(option => option.Map.Id == "map_bad");
            Require(badPack.DisplayText == "Broken Map — unusable: missing alpha.gs",
                "Unusable map pack did not show 'NAME — unusable: reason'.");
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
                && section.Rows[0].SourceSummary == "map_a, alpha mission 1"
                && section.Rows[1].SourceSummary == "map_a, alpha mission 2"
                && section.Rows[0].Heading.StartsWith("1. ", StringComparison.Ordinal)
                && section.Rows[1].Heading.StartsWith("2. ", StringComparison.Ordinal),
                "Added missions did not display expected position and map summary.");
            Require(!section.SavedOnlyExpander.IsExpanded,
                "The saved-only expander did not stay closed for missions without errors.");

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
            section.SalvageEditor.Text = """{"enabled":true,"repair_points":400}""";
            section.PilotRosterEditor.Text = """[{"callsign":"Viper"}]""";

            // Add a second mission so the branch lists offer a later mission.
            section.MapMissionPicker.SelectedIndex = 1;
            SectionChecks.Click(section.AddMissionButton);
            Require(section.Rows.Count == 2 && section.Rows[1].Entry.MissionId == "m02",
                "Second mission was not added.");
            section.MissionList.SelectedIndex = 0;

            // The three lists offer the default, each later mission as "position: title"
            // and the end marker, and select the default for a mission without targets.
            List<CampaignSection.BranchTargetOption> NextOptions() =>
                section.NextMissionPicker.Items.OfType<CampaignSection.BranchTargetOption>().ToList();
            List<CampaignSection.BranchTargetOption> CompleteOptions() =>
                section.SecondaryCompletePicker.Items.OfType<CampaignSection.BranchTargetOption>().ToList();
            List<CampaignSection.BranchTargetOption> FailedOptions() =>
                section.SecondaryFailedPicker.Items.OfType<CampaignSection.BranchTargetOption>().ToList();
            Require(NextOptions().Select(o => o.Display).SequenceEqual(
                    new[] { "Next in the list", "2: Map A, mission 2", "End of campaign" }),
                "Next mission list did not offer the default, later missions and end.");
            Require(CompleteOptions().Select(o => o.Display).SequenceEqual(
                    new[] { "No branch", "2: Map A, mission 2", "End of campaign" }),
                "Secondary complete list did not offer no branch, later missions and end.");
            Require(FailedOptions().Select(o => o.Display).SequenceEqual(
                    new[] { "No branch", "2: Map A, mission 2", "End of campaign" }),
                "Secondary failed list did not offer no branch, later missions and end.");
            Require(section.NextMissionPicker.SelectedItem is CampaignSection.BranchTargetOption nextSel
                && nextSel.Value is null
                && section.SecondaryCompletePicker.SelectedItem is CampaignSection.BranchTargetOption completeSel
                && completeSel.Value is null
                && section.SecondaryFailedPicker.SelectedItem is CampaignSection.BranchTargetOption failedSel
                && failedSel.Value is null,
                "A mission without targets did not select the default entries.");
            Require(section.BranchConditionsError.Text == ""
                && section.BranchesUnsupportedNote.Visibility == Visibility.Collapsed,
                "A mission without targets showed a problem or the unsupported note.");

            // Choosing entries writes NextMissionId and the two branch conditions.
            section.NextMissionPicker.SelectedItem = NextOptions()[1];
            section.SecondaryCompletePicker.SelectedItem = CompleteOptions()[2];
            section.SecondaryFailedPicker.SelectedItem = FailedOptions()[1];
            Require(section.Rows[0].Entry.NextMissionId == "m02"
                && section.Rows[0].Entry.SecondaryCompleteTarget == "end"
                && section.Rows[0].Entry.SecondaryFailedTarget == "m02"
                && section.Rows[0].Entry.HasAnyBranchTarget(),
                "Branch lists did not write the chosen targets.");
            Require(section.BranchesUnsupportedNote.Visibility == Visibility.Visible
                && section.BranchesUnsupportedNote.Text == CampaignSection.BranchesUnsupportedMessage,
                "The unsupported note did not show for a branching project on a runtime without "
                + "the campaign-branches capability.");

            // Renaming a later mission refreshes the lists.
            section.MissionList.SelectedIndex = 1;
            section.MissionTitleEditor.Text = "Second Drop";
            section.MissionList.SelectedIndex = 0;
            Require(NextOptions()[1].Display == "2: Second Drop",
                "Renaming a mission did not refresh the branch lists.");

            // When the runtime reports the capability the note hides again.
            branchesCap = true;
            await section.RefreshMapsAsync();
            Require(section.BranchesSupported
                && section.BranchesUnsupportedNote.Visibility == Visibility.Collapsed,
                "The unsupported note did not hide once the runtime reported campaign-branches.");
            branchesCap = false;
            await section.RefreshMapsAsync();
            Require(!section.BranchesSupported
                && section.BranchesUnsupportedNote.Visibility == Visibility.Visible,
                "The unsupported note did not come back when the capability disappeared.");

            // Only non-map packs installed: the game was still asked, so its missing
            // capability counts and the note stays even with no packs listed.
            mapsOmitPacks = true;
            await section.RefreshMapsAsync();
            Require(section.LoadedMaps.Count == 0 && section.MapsRuntimeQueried
                && section.BranchesUnsupportedNote.Visibility == Visibility.Visible,
                "The unsupported note hid although the game was asked and lacks the capability.");
            // An empty pack library never asks the game, so no unsupported claim is made.
            mapsQueried = false;
            await section.RefreshMapsAsync();
            Require(!section.MapsRuntimeQueried
                && section.BranchesUnsupportedNote.Visibility == Visibility.Collapsed,
                "The unsupported note showed although the game was never asked.");
            mapsOmitPacks = false;
            mapsQueried = true;
            await section.RefreshMapsAsync();
            Require(section.MapsRuntimeQueried
                && section.BranchesUnsupportedNote.Visibility == Visibility.Visible,
                "The unsupported note did not return once maps were listed again.");

            // Invalid JSON in salvage shows an inline error, is not written and blocks Save.
            var campaignPath = Path.Combine(newFolder, "campaign.json");
            var beforeInvalidSave = File.ReadAllBytes(campaignPath);
            section.SalvageEditor.Text = "{bad json";
            Require(section.SalvageError.Text.Contains("Salvage must be valid JSON")
                && section.Project!.Missions[0].SalvageConfig?["repair_points"]?.GetValue<int>()
                    == 400,
                "Invalid salvage JSON did not show an inline error or corrupted the model.");
            Require(section.SavedOnlyExpander.IsExpanded,
                "A broken salvage text did not open the saved-only expander.");
            Require(!section.SaveProject()
                && section.Status.Text.Contains("Salvage must be valid JSON")
                && File.ReadAllBytes(campaignPath).SequenceEqual(beforeInvalidSave),
                "Invalid salvage JSON did not block Save with the field error.");
            // Even with the broken row already selected, Save must reopen the expander.
            section.SavedOnlyExpander.IsExpanded = false;
            Require(!section.SaveProject() && section.SavedOnlyExpander.IsExpanded,
                "Save did not reopen the saved-only expander for the already selected broken row.");
            section.SalvageEditor.Text = """{"enabled":true,"repair_points":400}""";
            Require(section.SalvageError.Text == "",
                "Fixing salvage JSON did not clear the error.");

            // Save and reopen through the File menu, checking persistence.
            Click(window.SaveMenuItem);
            Require(!section.HasUnsavedChanges, "SaveMenuItem did not save the campaign.");

            window.PickFolder = _ => newFolder;
            Click(window.OpenMenuItem);
            Require(section.TitleEditor.Text == "Operation Iron"
                && section.VersionEditor.Text == "1.2.0"
                && section.AuthorEditor.Text == "Commander"
                && section.DescriptionEditor.Text == "Line 1\nLine 2"
                && section.Rows.Count == 2
                && section.Rows[0].Heading == "1. First Drop"
                && section.BriefingEditor.Text == "Secure the drop zone."
                && section.Rows[0].Entry.NextMissionId == "m02"
                && section.Rows[0].Entry.SecondaryCompleteTarget == "end"
                && section.Rows[0].Entry.SecondaryFailedTarget == "m02"
                && section.SalvageEditor.Text.Contains("\"repair_points\": 400")
                && section.PilotRosterEditor.Text.Contains("Viper"),
                "Reopened campaign did not restore all saved fields.");
            Require(section.NextMissionPicker.SelectedItem is CampaignSection.BranchTargetOption reopenedNext
                && reopenedNext.Value == "m02"
                && section.SecondaryCompletePicker.SelectedItem is CampaignSection.BranchTargetOption reopenedComplete
                && reopenedComplete.Value == "end",
                "Reopened campaign did not restore the branch list selections.");

            // Check places mission problems on mission rows and missionless ones in Details.
            await section.CheckCurrentAsync();
            Require(section.Rows[0].Problem.Contains("Mission 1 map changed")
                && section.Details.Text.Contains("Campaign-wide problem text"),
                "Check did not route mission and campaign-wide problems separately.");
            Require(section.Details.Visibility == Visibility.Visible
                && section.Details.Height == 100,
                "The filled details box did not become visible at height 100.");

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
            Require(section.BranchConditionsError.Text.Contains("not a JSON object"),
                "A non-object branch_conditions value was not shown as a problem.");
            Require(section.NextMissionPicker.SelectedItem is CampaignSection.BranchTargetOption oddNext
                && oddNext.Value is null,
                "A non-object branch_conditions did not show the default next entry.");
            Require(!section.SecondaryCompletePicker.IsEnabled
                && !section.SecondaryFailedPicker.IsEnabled,
                "Branch pickers stayed enabled for a non-object branch_conditions value.");
            Require(section.NextMissionPicker.IsEnabled,
                "The next mission picker must stay usable for a non-object branch_conditions.");
            // A selection on a picker that cannot be used changes nothing and must not
            // mark the project edited.
            var oddEndOption = section.SecondaryCompletePicker.Items
                .OfType<CampaignSection.BranchTargetOption>()
                .First(option => option.Value == CampaignMissionEntry.EndTarget);
            section.SecondaryCompletePicker.SelectedItem = oddEndOption;
            Require(!section.HasUnsavedChanges && !section.Project!.IsDirty,
                "Choosing a target in a disabled branch picker marked the project edited.");
            Require(JsonNode.DeepEquals(section.Project!.Missions[0].BranchConditions,
                    JsonNode.Parse("""["unusual", 123]""")),
                "A no-op branch selection changed the saved branch_conditions value.");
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

            // Unknown condition names in an opened project are kept and shown as a
            // problem; the lists manage only the two known conditions, and a stored target
            // that is not a later mission shows as "Missing: <id>" and stays until changed.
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
                      "next_mission_id": "m99",
                      "branch_conditions": { "score=100": "m02", "alt": "m03" }
                    },
                    {
                      "mission_id": "m02",
                      "title": "Empty Target",
                      "pack_id": "map_a",
                      "world": "alpha",
                      "mission_number": 2,
                      "pack_version": "1.1.0",
                      "pack_fingerprint": "fp-a2",
                      "branch_conditions": { "skip": "", "on_secondary_failed": "m01" }
                    },
                    {
                      "mission_id": "m03",
                      "title": "Third",
                      "pack_id": "map_a",
                      "world": "alpha",
                      "mission_number": 1,
                      "pack_version": "1.1.0",
                      "pack_fingerprint": "fp-a2"
                    }
                  ]
                }
                """;
            File.WriteAllText(Path.Combine(specialBranchFolder, "campaign.json"),
                specialBranchJson);
            await section.UseProjectAsync(CampaignProject.Open(specialBranchFolder));

            section.MissionList.SelectedIndex = 0;
            Require(section.BranchConditionsError.Text.Contains("score=100")
                && section.BranchConditionsError.Text.Contains("alt")
                && section.BranchConditionsError.Text.Contains("on_secondary_complete"),
                "Unknown condition names were not shown as a problem.");
            var specialNext = section.NextMissionPicker.Items
                .OfType<CampaignSection.BranchTargetOption>().ToList();
            Require(specialNext.Select(o => o.Display).SequenceEqual(new[]
                {
                    "Next in the list", "2: Empty Target", "3: Third",
                    "End of campaign", "Missing: m99"
                })
                && section.NextMissionPicker.SelectedItem is CampaignSection.BranchTargetOption missingNext
                && missingNext.IsMissing && missingNext.Value == "m99",
                "A stored target that is not in the list did not show as Missing.");
            Require(section.Rows[0].Entry.NextMissionId == "m99",
                "Showing Missing changed the stored target.");
            Require(section.SecondaryCompletePicker.SelectedItem is CampaignSection.BranchTargetOption specialComplete
                && specialComplete.Value is null,
                "Mission 0 did not show No branch for the secondary complete list.");

            // An earlier branch target shows as Missing too.
            section.MissionList.SelectedIndex = 1;
            var specialFailed = section.SecondaryFailedPicker.Items
                .OfType<CampaignSection.BranchTargetOption>().ToList();
            Require(specialFailed.Select(o => o.Display).SequenceEqual(new[]
                {
                    "No branch", "3: Third", "End of campaign", "Missing: m01"
                })
                && section.SecondaryFailedPicker.SelectedItem is CampaignSection.BranchTargetOption missingBranch
                && missingBranch.IsMissing && missingBranch.Value == "m01",
                "An earlier branch target did not show as Missing.");
            Require(section.BranchConditionsError.Text.Contains("skip"),
                "Unknown condition 'skip' was not shown as a problem.");

            // Changing a list entry keeps the unknown names in the file.
            section.SecondaryFailedPicker.SelectedItem = specialFailed[1]; // "3: Third"
            Require(section.Rows[1].Entry.SecondaryFailedTarget == "m03"
                && section.Rows[1].Entry.UnknownBranchConditionNames().SequenceEqual(new[] { "skip" }),
                "Changing a branch list did not keep the unknown condition names.");
            Require(section.SaveProject(), "Saving with unknown branch conditions failed.");
            var reopenedBranches = CampaignProject.Open(specialBranchFolder);
            var savedBranch1 = reopenedBranches.Missions[1].BranchConditions!.AsObject();
            Require(savedBranch1["on_secondary_failed"]?.GetValue<string>() == "m03"
                && savedBranch1["skip"]?.GetValue<string>() == ""
                && reopenedBranches.Missions[0].NextMissionId == "m99"
                && reopenedBranches.Missions[0].BranchConditions!.AsObject()
                    .ContainsKey("score=100"),
                "Edited branch conditions did not round-trip with the unknown names kept.");

            // Choosing "Next in the list" on a Missing entry clears the stored target.
            section.MissionList.SelectedIndex = 0;
            var clearedNext = section.NextMissionPicker.Items
                .OfType<CampaignSection.BranchTargetOption>().ToList();
            section.NextMissionPicker.SelectedItem = clearedNext[0];
            Require(section.Rows[0].Entry.NextMissionId is null,
                "Choosing Next in the list did not clear the stored target.");

            // Branch picker behavior: loading and switching missions never mark the project
            // edited, a non-text condition value is reported and clearable with "No
            // branch", moving a mission past its target shows Missing and recovers, and
            // removing a targeted mission shows Missing.
            var branchUiFolder = Folder(root, "branch-ui");
            const string branchUiJson = """
                {
                  "format": "MW3_CAMPAIGN_V1",
                  "campaign_id": "branch_ui",
                  "campaign_title": "Branch UI",
                  "version": "1.0.0",
                  "missions": [
                    {
                      "mission_id": "m01",
                      "title": "First",
                      "pack_id": "map_a",
                      "world": "alpha",
                      "mission_number": 1,
                      "pack_version": "1.1.0",
                      "pack_fingerprint": "fp-a2",
                      "next_mission_id": "m02",
                      "branch_conditions": { "on_secondary_complete": "m03" }
                    },
                    {
                      "mission_id": "m02",
                      "title": "Second",
                      "pack_id": "map_a",
                      "world": "alpha",
                      "mission_number": 2,
                      "pack_version": "1.1.0",
                      "pack_fingerprint": "fp-a2"
                    },
                    {
                      "mission_id": "m03",
                      "title": "Third",
                      "pack_id": "map_a",
                      "world": "alpha",
                      "mission_number": 1,
                      "pack_version": "1.1.0",
                      "pack_fingerprint": "fp-a2",
                      "branch_conditions": {
                        "on_secondary_complete": null, "on_secondary_failed": 123
                      }
                    }
                  ]
                }
                """;
            File.WriteAllText(Path.Combine(branchUiFolder, "campaign.json"), branchUiJson);
            await section.UseProjectAsync(CampaignProject.Open(branchUiFolder));
            Require(!section.HasUnsavedChanges && !section.Project!.IsDirty,
                "Opening a saved branching campaign marked the project edited.");
            section.MissionList.SelectedIndex = 1;
            section.MissionList.SelectedIndex = 0;
            Require(!section.HasUnsavedChanges && !section.Project!.IsDirty,
                "Switching the selected mission marked the project edited.");

            // A known condition holding a non-text value is reported beside the lists and
            // shows as an invalid entry instead of "No branch".
            section.MissionList.SelectedIndex = 2;
            Require(section.BranchConditionsError.Text.Contains("on_secondary_failed"),
                "A non-text branch condition value was not reported beside the lists.");
            // JSON null means "no branch", so it is no problem.
            Require(!section.BranchConditionsError.Text.Contains("on_secondary_complete")
                && section.SecondaryCompletePicker.SelectedItem
                    is CampaignSection.BranchTargetOption { IsMissing: false, Value: null },
                "A null branch condition was treated as a broken one.");
            Require(section.SecondaryFailedPicker.SelectedItem is CampaignSection.BranchTargetOption badValue
                && badValue.IsMissing && badValue.Value == "123",
                "A non-text branch condition value did not show as an invalid entry.");
            // Choosing "No branch" clears it.
            var failedOptions = section.SecondaryFailedPicker.Items
                .OfType<CampaignSection.BranchTargetOption>().ToList();
            section.SecondaryFailedPicker.SelectedItem = failedOptions
                .First(option => option.Value is null);
            Require(!section.Project!.Missions[2].BranchConditions!.AsObject()
                    .ContainsKey("on_secondary_failed")
                && section.Project!.Missions[2].GetBranchConditionTarget(
                    CampaignMissionEntry.SecondaryFailedCondition) is null
                && section.HasUnsavedChanges,
                "Choosing 'No branch' did not clear the non-text branch condition value.");

            // Moving a mission past its target makes the stored target Missing, and moving
            // back restores it.
            section.MissionList.SelectedIndex = 0;
            SectionChecks.Click(section.MoveDownButton);
            Require(section.MissionList.SelectedIndex == 1
                && section.NextMissionPicker.SelectedItem is CampaignSection.BranchTargetOption movedMissing
                && movedMissing.IsMissing && movedMissing.Value == "m02",
                "Moving a mission past its target did not show Missing.");
            SectionChecks.Click(section.MoveUpButton);
            Require(section.MissionList.SelectedIndex == 0
                && section.NextMissionPicker.SelectedItem is CampaignSection.BranchTargetOption movedBack
                && !movedBack.IsMissing && movedBack.Value == "m02",
                "Moving the mission back did not restore its target in the list.");

            // Removing a targeted mission leaves the stored target as Missing.
            section.MissionList.SelectedIndex = 2;
            SectionChecks.Click(section.RemoveButton);
            Require(section.Rows.Count == 2, "Remove did not delete the targeted mission.");
            section.MissionList.SelectedIndex = 0;
            Require(section.SecondaryCompletePicker.SelectedItem is CampaignSection.BranchTargetOption removedTarget
                && removedTarget.IsMissing && removedTarget.Value == "m03",
                "Removing a targeted mission did not show its target as Missing.");

            // Later missions with an empty or reserved ID are never offered as targets,
            // and a stored "end" selects "End of campaign", not such a mission.
            var laterIdsFolder = Folder(root, "branch-later-ids");
            const string laterIdsJson = """
                {
                  "format": "MW3_CAMPAIGN_V1",
                  "campaign_id": "later_ids",
                  "campaign_title": "Later IDs",
                  "version": "1.0.0",
                  "missions": [
                    {
                      "mission_id": "m01",
                      "title": "First",
                      "pack_id": "map_a",
                      "world": "alpha",
                      "mission_number": 1,
                      "pack_version": "1.1.0",
                      "pack_fingerprint": "fp-a2",
                      "next_mission_id": "end"
                    },
                    {
                      "mission_id": "",
                      "title": "Blank",
                      "pack_id": "map_a",
                      "world": "alpha",
                      "mission_number": 2,
                      "pack_version": "1.1.0",
                      "pack_fingerprint": "fp-a2"
                    },
                    {
                      "mission_id": "END",
                      "title": "Reserved",
                      "pack_id": "map_a",
                      "world": "alpha",
                      "mission_number": 1,
                      "pack_version": "1.1.0",
                      "pack_fingerprint": "fp-a2"
                    },
                    {
                      "mission_id": "m02",
                      "title": "Real",
                      "pack_id": "map_a",
                      "world": "alpha",
                      "mission_number": 2,
                      "pack_version": "1.1.0",
                      "pack_fingerprint": "fp-a2"
                    }
                  ]
                }
                """;
            File.WriteAllText(Path.Combine(laterIdsFolder, "campaign.json"), laterIdsJson);
            await section.UseProjectAsync(CampaignProject.Open(laterIdsFolder));
            section.MissionList.SelectedIndex = 0;
            var laterIdOptions = section.NextMissionPicker.Items
                .OfType<CampaignSection.BranchTargetOption>().ToList();
            Require(laterIdOptions.Select(o => o.Display).SequenceEqual(
                    new[] { "Next in the list", "4: Real", "End of campaign" }),
                "Later missions with an empty or reserved ID were offered as targets.");
            Require(section.NextMissionPicker.SelectedItem is CampaignSection.BranchTargetOption endSelected
                && endSelected.Display == "End of campaign" && endSelected.Value == "end",
                "A stored 'end' target selected a reserved-ID mission instead of 'End of campaign'.");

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

            // Card picture UI: choose, preview (OnLoad without locking), replace, save, remove,
            // and unreadable/missing picture error handling.
            var picProjectFolder = Path.Combine(root, "card-pic-ui");
            CampaignProject.Create(picProjectFolder, "card_ui", "Card UI");
            var picSources = Folder(root, "card-pic-ui-sources");
            var widePng = WriteTestImage(
                Path.Combine(picSources, "wide.png"), 240, 80, r: 220, g: 60, b: 30);
            var tallPng = WriteTestImage(
                Path.Combine(picSources, "tall.png"), 60, 120, r: 30, g: 160, b: 220);
            var jpgSource = WriteTestImage(
                Path.Combine(picSources, "cover.jpg"), 160, 90, r: 60, g: 200, b: 80);

            await section.UseProjectAsync(CampaignProject.Open(picProjectFolder));
            Require(section.CardPictureName.Text == "No picture"
                && section.CardPicturePreview.Source is null
                && section.CardPictureError.Text == ""
                && section.ChoosePictureButton.IsEnabled
                && !section.RemovePictureButton.IsEnabled,
                "Empty campaign did not initialize card picture controls cleanly.");

            // Cancelled picker makes no edit.
            section.PickPictureFile = () => null;
            SectionChecks.Click(section.ChoosePictureButton);
            Require(!section.HasUnsavedChanges && section.CardPictureName.Text == "No picture",
                "Cancelled picture picker marked the campaign edited.");

            // Choosing a PNG copies it, marks edited, clears CheckedExport and decodes OnLoad.
            var dummyExport = new CampaignExport(
                new ExportRun(picProjectFolder, Path.Combine(picProjectFolder, "a.mw3pack"), "00"),
                "card_ui~card_ui", Array.Empty<string>());
            section.AcceptCheckedExport(dummyExport);
            section.PickPictureFile = () => widePng;
            SectionChecks.Click(section.ChoosePictureButton);
            Require(section.Project!.CardPicture == "card.png"
                && section.CardPictureName.Text == "card.png"
                && section.CardPictureError.Text == ""
                && section.HasUnsavedChanges
                && section.CheckedExport is null
                && section.RemovePictureButton.IsEnabled
                && section.CardPicturePreview.Source is BitmapImage firstBitmap
                && firstBitmap.CacheOption == BitmapCacheOption.OnLoad
                && firstBitmap.PixelWidth == 240 && firstBitmap.PixelHeight == 80,
                "Choose picture did not decode OnLoad preview or mark the project edited.");

            // The preview must not hold card.png open on disk.
            var copiedPng = Path.Combine(picProjectFolder, "card.png");
            using (var exclusive = new FileStream(
                copiedPng, FileMode.Open, FileAccess.ReadWrite, FileShare.None))
            {
                Require(exclusive.Length > 0, "Copied card.png was empty.");
            }

            // A broken file is refused, and the picture already chosen stays.
            var brokenPng = Path.Combine(root, "broken.png");
            File.WriteAllText(brokenPng, "not a valid png");
            section.PickPictureFile = () => brokenPng;
            SectionChecks.Click(section.ChoosePictureButton);
            Require(section.Project.CardPicture == "card.png"
                && section.CardPicturePreview.Source is BitmapImage,
                "A broken picture replaced the good one.");

            // A photo stored on its side previews upright, as the export writes it.
            const ushort turnedRight = 6;
            var turnedJpg = WriteTestImage(Path.Combine(picSources, "turned.jpg"), 32, 16,
                r: 90, g: 90, b: 90, cameraOrientation: turnedRight);
            section.PickPictureFile = () => turnedJpg;
            SectionChecks.Click(section.ChoosePictureButton);
            Require(section.CardPicturePreview.Source is BitmapImage turned
                && turned.PixelWidth == 16 && turned.PixelHeight == 32,
                "A photo stored on its side was not turned upright in the preview.");
            File.Delete(Path.Combine(picProjectFolder, "card.jpg"));

            // Choosing a second PNG updates the preview.
            section.PickPictureFile = () => tallPng;
            SectionChecks.Click(section.ChoosePictureButton);
            Require(section.CardPicturePreview.Source is BitmapImage secondBitmap
                && secondBitmap.PixelWidth == 60 && secondBitmap.PixelHeight == 120,
                "Replacing card.png did not refresh the preview.");

            // Choosing a JPEG sets card.jpg, saves and restores on reopen.
            section.PickPictureFile = () => jpgSource;
            SectionChecks.Click(section.ChoosePictureButton);
            Require(section.Project.CardPicture == "card.jpg"
                && section.CardPictureName.Text == "card.jpg"
                && section.CardPicturePreview.Source is BitmapImage,
                "Choosing a JPEG did not update CardPicture and preview.");
            Require(section.SaveProject(), "Saving campaign with card picture failed.");
            await section.UseProjectAsync(CampaignProject.Open(picProjectFolder));
            Require(section.CardPictureName.Text == "card.jpg"
                && section.CardPicturePreview.Source is BitmapImage
                && section.RemovePictureButton.IsEnabled,
                "Reopening campaign did not restore card picture preview.");

            // Removing clears the field, leaves the file, marks edited and clears CheckedExport.
            section.AcceptCheckedExport(dummyExport);
            SectionChecks.Click(section.RemovePictureButton);
            Require(section.Project!.CardPicture == ""
                && section.CardPictureName.Text == "No picture"
                && section.CardPicturePreview.Source is null
                && section.CardPictureError.Text == ""
                && !section.RemovePictureButton.IsEnabled
                && section.HasUnsavedChanges
                && section.CheckedExport is null
                && File.Exists(Path.Combine(picProjectFolder, "card.jpg")),
                "Remove picture did not clear the field, keep the file or mark edited.");
            Require(section.SaveProject(), "Saving campaign after removing card picture failed.");
            var reopenedRemoved = CampaignProject.Open(picProjectFolder);
            Require(!reopenedRemoved.Document.ContainsKey("card_picture"),
                "Saving after Remove picture left card_picture in campaign.json.");

            // Corrupt and missing card picture files show a message instead of crashing.
            var corruptPicFolder = Path.Combine(root, "corrupt-card-pic");
            var corruptProject = CampaignProject.Create(corruptPicFolder, "bad_pic", "Bad Pic");
            File.WriteAllText(Path.Combine(corruptPicFolder, "card.png"), "not a valid png");
            corruptProject.CardPicture = "card.png";
            corruptProject.Save();
            await section.UseProjectAsync(CampaignProject.Open(corruptPicFolder));
            Require(section.CardPictureName.Text == "card.png"
                && section.CardPicturePreview.Source is null
                && section.CardPictureError.Text.Contains("card.png"),
                "Unreadable card picture did not show its error message cleanly.");

            var missingPicFolder = Path.Combine(root, "missing-card-pic");
            var missingProject = CampaignProject.Create(missingPicFolder, "no_file", "No File");
            missingProject.CardPicture = "missing.png";
            missingProject.Save();
            await section.UseProjectAsync(CampaignProject.Open(missingPicFolder));
            Require(section.CardPictureName.Text == "missing.png"
                && section.CardPicturePreview.Source is null
                && section.CardPictureError.Text.Contains("missing.png"),
                "Missing card picture did not show its error message cleanly.");

            // Plain names: the mission list of a pack and the title of an added mission.
            var currentPacks = section.MapPackPicker.Items.OfType<CampaignSection.MapPackOption>()
                .ToList();
            section.MapPackPicker.SelectedItem =
                currentPacks.Single(option => option.Map.Id == "map_a2");
            Require(section.MapMissionPicker.Items.OfType<CampaignSection.MapMissionOption>()
                    .Select(option => option.DisplayText).SequenceEqual(new[] { "Mission 1" }),
                "A one-mission pack did not list its mission as 'Mission 1'.");
            SectionChecks.Click(section.AddMissionButton);
            var oneMissionRow = section.Rows[section.Rows.Count - 1];
            Require(oneMissionRow.Entry.Title == "Map A"
                && oneMissionRow.SourceSummary == "map_a2, alpha mission 1",
                "A mission from a one-mission pack did not get the pack's plain name as title.");

            section.MapPackPicker.SelectedItem =
                currentPacks.Single(option => option.Map.Id == "map_w");
            Require(section.MapMissionPicker.Items.OfType<CampaignSection.MapMissionOption>()
                    .Select(option => option.DisplayText)
                    .SequenceEqual(new[] { "alpha, mission 1", "beta, mission 1" }),
                "A pack with two worlds did not list 'WORLD, mission N'.");
            SectionChecks.Click(section.AddMissionButton);
            var worldRow = section.Rows[section.Rows.Count - 1];
            Require(worldRow.Entry.Title == "map_w, alpha mission 1"
                && worldRow.SourceSummary == "map_w, alpha mission 1",
                "A mission from a two-world pack did not get 'NAME, WORLD mission N'.");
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
        var window = new MainWindow();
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

            // Refused new campaign in a non-empty folder keeps the open campaign.
            window.PickFolder = _ => campaignSecond;
            Click(window.NewCampaignMenuItem);
            RequireCampaignUnchanged("Refused new campaign");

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
                    ["ok"] = true, ["card_keys_supported"] = false,
                    ["branches_supported"] = false, ["packs"] = new JsonArray()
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

        var window = new MainWindow { AskToSaveChanges = () => MessageBoxResult.No };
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
            Require(section.Details.Text == "Save the campaign project before checking."
                && !section.Details.Text.Contains("   at ")
                && section.TechnicalDetails.Visibility == Visibility.Visible
                && section.TechnicalDetailsText.Text.Contains("   at "),
                "An actionable error showed a stack trace in Details or hid the full text from "
                + "the technical details.");
            await section.ExportCurrentAsync();
            Require(calls.Count == 0 && section.CheckedExport is null
                && section.Status.Text.Contains("Save the campaign"),
                "Export ran on an unsaved campaign.");
            Require(section.SaveProject(), "Could not save before export.");

            // A successful export shows only the archive and the notes in Details; the hash,
            // entry ID and build-folder note sit under the closed Technical details expander.
            await section.ExportCurrentAsync();
            Require(section.CheckedExport is not null && section.InstallButton.IsEnabled
                && !ToolTipService.GetIsEnabled(section.InstallButton),
                "Export did not make the pack installable.");
            var checkedExport = section.CheckedExport!;
            Require(section.Details.Text
                    .StartsWith("Exported and checked: " + checkedExport.Run.Archive, StringComparison.Ordinal)
                && section.Details.Text.Contains("card keys left out")
                && section.Details.Text.Contains("second export note")
                && !section.Details.Text.Contains("SHA-256")
                && !section.Details.Text.Contains("Entry ID")
                && !section.Details.Text.Contains("   at "),
                "Export did not show only the exported file and the notes in Details.");
            Require(!section.TechnicalDetails.IsExpanded
                && section.TechnicalDetails.Visibility == Visibility.Visible
                && section.TechnicalDetailsText.Text.Contains("SHA-256: " + checkedExport.Run.Sha256)
                && section.TechnicalDetailsText.Text.Contains("Entry ID: " + checkedExport.EntryId)
                && section.TechnicalDetailsText.Text.Contains("build folders"),
                "Export did not put the hash, entry ID and build-folder note under Technical details.");
            Require(section.Status.Text.Contains("Export checked: " + checkedExport.Run.Archive),
                "Export did not name the checked archive in the status line.");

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
                && section.OperationPanel.Visibility == Visibility.Visible
                && !window.ProjectMenu.IsEnabled,
                "Building did not disable the menu or enable Cancel.");
            SectionChecks.Click(section.CancelButton);
            await cancelledExport;
            Require(!section.IsBusy && section.CheckedExport is null
                && !section.InstallButton.IsEnabled
                && section.OperationPanel.Visibility == Visibility.Collapsed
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
                && section.Status.Text.Contains("Simulated install fail")
                && section.Details.Text == "Simulated install fail"
                && !section.Details.Text.Contains("   at ")
                && section.TechnicalDetails.Visibility == Visibility.Visible
                && section.TechnicalDetailsText.Text.Contains("   at "),
                "Failed install prevented retry, hid the error or showed a stack trace in Details.");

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
                            "Installed. Installation completed; launch cancelled.",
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
                            "Installed. The game did not start: detail", "detail", null);
                    }
                    return new InstallAndTestResult(installed, true, false,
                        "Installed.", null, sessionEnded.Task);
                };

                section.AcceptCheckedExport(checkedExport);
                var operation = section.InstallCurrentAsync();
                await entered.Task;
                Require(section.IsBusy && section.CancelButton.IsEnabled
                    && !section.ExportButton.IsEnabled && !section.InstallButton.IsEnabled
                    && section.OperationPanel.Visibility == Visibility.Visible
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
                        && section.CancellationNote.Text.Contains("Waiting for installation")
                        && section.OperationPanel.Visibility == Visibility.Visible,
                        "Install cancellation did not wait for transaction or note deferral.");
                }
                finish.SetResult();
                await operation;
                Require(!section.IsBusy && !section.CancelButton.IsEnabled
                    && section.OperationPanel.Visibility == Visibility.Collapsed
                    && window.ProjectMenu.IsEnabled && section.CheckedExport is null,
                    "Install did not restore UI state or clear CheckedExport.");
                string expectedText = mode switch
                {
                    "cancel" => "launch cancelled",
                    "launch-failure" => "did not start",
                    _ => "Installed. The game is starting."
                };
                Require(section.Status.Text.Contains(expectedText),
                    $"Missing expected install status for {mode}: {section.Status.Text}");
                if (mode == "launched")
                {
                    Require(section.Status.Text == "Installed. The game is starting."
                        && section.Details.Text.Contains(
                            "reaching the pilot screen is not confirmed")
                        && section.Details.Text.Contains("Installed.")
                        && section.TechnicalDetails.Visibility == Visibility.Visible
                        && section.TechnicalDetailsText.Text.Contains(
                            "--entry iron_march~iron_march --entry-play")
                        && section.TechnicalDetailsText.Text.Contains(installed.DirectoryPath),
                        "Launched campaign did not show the plain status, the launch arguments and "
                        + "the install path under Technical details.");
                }
                if (mode == "launch-failure")
                {
                    Require(section.Status.Text.Contains("detail")
                        && section.Details.Text.Contains("did not start"),
                        "An install whose game did not start did not say so plainly with the reason.");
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

    // "From map project…" end to end through the section: success, cancel at the source
    // question, and a project closed while the install runs.
    public static async Task CheckAddFromMapProjectFlow(Application application, string root)
    {
        var stock = Folder(root, "flow-stock");
        var library = Folder(root, "flow-library");
        var cache = Folder(root, "flow-cache");
        var layout = MakeLayout(root, "flow-app");
        var runtime = Path.Combine(root, "mw3.exe");
        var inputs = new LauncherInputs(
            new LauncherSettings { GamePath = stock, PackFolder = library }, stock, runtime);
        var installedPackPath = Path.Combine(library, "ridge");

        // The campaign-maps reply lists whatever the fake installer "landed".
        var packs = new JsonArray();
        JsonArray PackReply()
        {
            var missions = new JsonArray(new JsonObject { ["world"] = "ridge", ["number"] = 1 });
            return new JsonArray(new JsonObject
            {
                ["id"] = "ridge", ["name"] = "Ridge", ["version"] = "1.0.0",
                ["fingerprint"] = PackJsonFingerprint("ridge", "1.0.0"),
                ["usable"] = true, ["problem"] = null, ["missions"] = missions
            });
        }
        var campaignBridge = new CampaignBridge("bridge.py", (arguments, _, _) =>
        {
            if (arguments[3] == "campaign-maps")
            {
                return Task.FromResult(new JsonObject
                {
                    ["ok"] = true, ["card_keys_supported"] = false,
                    ["branches_supported"] = false,
                    ["packs"] = (JsonArray)packs.DeepClone()!
                });
            }
            throw new Exception("Unexpected campaign bridge command: " + arguments[3]);
        });
        var mapBridge = new MapBridge("bridge.py", (arguments, _, _) =>
        {
            switch (arguments[3])
            {
                case "map-check-project":
                    return Task.FromResult(new JsonObject
                    {
                        ["ok"] = true, ["pack_id"] = "ridge", ["title"] = "Ridge",
                        ["version"] = "1.0.0", ["instant_action"] = true,
                        ["missions"] = new JsonArray(
                            new JsonObject { ["world"] = "ridge", ["number"] = 1 }),
                        ["problems"] = new JsonArray(), ["not_in_game"] = new JsonArray()
                    });
                case "map-prepare":
                    return Task.FromResult(new JsonObject
                    {
                        ["ok"] = true, ["base"] = "c1",
                        ["caches"] = new JsonObject
                        {
                            ["c1_recon"] = Directory.CreateDirectory(
                                Path.Combine(cache, "c1_recon")).FullName
                        }
                    });
                case "map-extract-assets":
                    return Task.FromResult(new JsonObject
                    {
                        ["ok"] = true, ["base"] = "c1",
                        ["terrain"] = MakeFile(cache, "terrain.json"),
                        ["objects"] = MakeFile(cache, "objects.json"),
                        // Map tools that also read the game's own buildings must name their file.
                        ["scenery"] = MakeFile(cache, "scenery.json"),
                        ["textures"] = Directory.CreateDirectory(
                            Path.Combine(cache, "textures")).FullName,
                        ["missing_textures"] = new JsonArray()
                    });
                case "map-build-pack":
                    var output = ArgValue(arguments, "--output")!;
                    Directory.CreateDirectory(output);
                    var built = Path.Combine(output, "ridge-1.0.0.mw3pack");
                    WritePackZip(built, "ridge", "1.0.0");
                    return Task.FromResult(new JsonObject
                    {
                        ["ok"] = true, ["archive"] = built,
                        ["sha256"] = PackExports.HashArchive(built),
                        ["pack_id"] = "ridge", ["title"] = "Ridge", ["version"] = "1.0.0",
                        ["instant_action"] = true,
                        ["missions"] = new JsonArray(
                            new JsonObject { ["world"] = "ridge", ["number"] = 1 }),
                        ["left_out"] = new JsonArray(), ["not_in_game"] = new JsonArray()
                    });
                default:
                    throw new Exception("Unexpected map command: " + arguments[3]);
            }
        });

        var mapFolder = Path.Combine(root, "flow-map");
        MapProject.Create(mapFolder, MapProject.NewDocument("ridge", "Ridge", "c1"));

        MainWindow NewWindow(out CampaignSection section)
        {
            var window = new MainWindow { AskToSaveChanges = () => MessageBoxResult.No };
            section = window.CampaignEditor;
            section.Layout = layout;
            section.CreateBridge = _ => campaignBridge;
            section.ResolveLauncherInputs = () => inputs;
            section.PickMapProjectFolder = _ => mapFolder;
            section.CreateMapExports = map => new MapExports(map, mapBridge, () => inputs,
                () => new MapToolFolders(stock, root, cache),
                (_, _, _) => Task.CompletedTask);
            return window;
        }

        async Task<(MainWindow Window, CampaignSection Section)> OpenCampaignAsync(string name)
        {
            var window = NewWindow(out var section);
            var folder = Path.Combine(root, name);
            CampaignProject.Create(folder, name, name);
            await section.UseProjectAsync(CampaignProject.Open(folder));
            return (window, section);
        }

        // Success: build, install, refresh, add the mission, report it plainly.
        {
            var (window, section) = await OpenCampaignAsync("flow-ok");
            var choices = new List<(string Title, string Sentence)>();
            var installs = new List<ExportRun>();
            section.AskChoiceQuestion = (title, sentence, _) =>
            {
                choices.Add((title, sentence));
                return 0;
            };
            section.AskYesNoQuestion = (_, _) => true;
            section.InstallOnlyPack = (run, _, _, _) =>
            {
                installs.Add(run);
                packs = PackReply();
                return Task.FromResult(new InstallAndTestResult(
                    new PackManifest { Id = "ridge", Version = "1.0.0", DirectoryPath = installedPackPath },
                    false, false, "Installed.", null, null));
            };
            try
            {
                await section.AddFromMapProjectAsync();
                Require(section.Project!.Missions.Count == 1 && section.Rows.Count == 1
                    && section.Rows[0].Entry.PackId == "ridge"
                    && section.Rows[0].Entry.MissionId == "m01"
                    && section.Status.Text.Contains("Added mission m01")
                    && section.Details.Text.Contains("Installed.")
                    && section.TechnicalDetails.Visibility == Visibility.Visible
                    && section.TechnicalDetailsText.Text.Contains("Installed at: " + installedPackPath)
                    && installs.Count == 1 && choices.Count == 1
                    && choices[0].Title == "Add a mission from a map project"
                    && choices[0].Sentence.Contains("Changes made since that export"),
                    "The from-map-project flow did not build, install, add and report the mission.");
                Require(section.MapPackPicker.Items.OfType<CampaignSection.MapPackOption>()
                        .Any(option => option.Map.Id == "ridge"),
                    "The refreshed installed maps did not reach the pack picker.");
            }
            finally { window.Close(); }
        }

        // Cancel at the source question: nothing is built, installed or added.
        {
            var (window, section) = await OpenCampaignAsync("flow-cancel");
            section.AskChoiceQuestion = (_, _, _) => -1;
            try
            {
                await section.AddFromMapProjectAsync();
                Require(section.Project!.Missions.Count == 0 && section.Rows.Count == 0
                    && section.Status.Text.Contains("no pack source was chosen")
                    && !section.IsBusy && section.TechnicalDetails.Visibility == Visibility.Collapsed,
                    "A cancelled source choice still built, installed or added a mission.");
            }
            finally { window.Close(); }
        }

        // The project is closed while the install runs: nothing is applied to it.
        {
            // The first case left the pack installed, and an installed pack isn't installed again.
            packs = new JsonArray();
            bool installRan = false;
            var (window, section) = await OpenCampaignAsync("flow-replaced");
            section.AskChoiceQuestion = (_, _, _) => 0;
            section.AskYesNoQuestion = (_, _) => true;
            section.InstallOnlyPack = (run, _, _, _) =>
            {
                packs = PackReply();
                installRan = true;
                // The fake runs on a background thread; the project is closed on the UI thread.
                application.Dispatcher.Invoke(() => section.CloseProject());
                return Task.FromResult(new InstallAndTestResult(
                    new PackManifest { Id = "ridge", Version = "1.0.0", DirectoryPath = installedPackPath },
                    false, false, "Installed.", null, null));
            };
            try
            {
                await section.AddFromMapProjectAsync();
                Require(installRan, "The install that closes the project did not run.");
                Require(section.Project is null && section.Rows.Count == 0 && !section.IsBusy,
                    "A project closed during the install was still written to.");
            }
            finally { if (!section.IsClosed) window.Close(); }
        }
    }

    private static CampaignBridge EmptyMapsBridge() =>
        new("bridge.py", (_, _, _) => Task.FromResult(new JsonObject
        {
            ["ok"] = true, ["card_keys_supported"] = false, ["branches_supported"] = false,
            ["packs"] = new JsonArray()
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

    private static string PackJson(string id, string version) =>
        "{\"schema_version\":3,\"game_id\":\"mw3\",\"id\":\"" + id + "\",\"name\":\"" + id
        + "\",\"version\":\"" + version
        + "\",\"author\":\"Tester\",\"description\":\"\",\"gameplay\":{\"root\":\"mod\"}}";

    private static string PackJsonFingerprint(string id, string version) =>
        Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(PackJson(id, version))))
            .ToLowerInvariant();

    private static string WritePackZip(string path, string id, string version)
    {
        Directory.CreateDirectory(Path.GetDirectoryName(path)!);
        using var stream = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.None);
        using var zip = new ZipArchive(stream, ZipArchiveMode.Create);
        var entry = zip.CreateEntry("pack.json");
        using var writer = new StreamWriter(entry.Open());
        writer.Write(PackJson(id, version));
        return path;
    }

    private static string MakeFile(string folder, string name)
    {
        Directory.CreateDirectory(folder);
        var file = Path.Combine(folder, name);
        File.WriteAllText(file, name);
        return file;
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

    private static string WriteTestImage(
        string path, int width, int height, byte r, byte g, byte b,
        ushort? cameraOrientation = null)
    {
        int stride = width * 4;
        var pixels = new byte[stride * height];
        for (int offset = 0; offset < pixels.Length; offset += 4)
        {
            pixels[offset] = b;
            pixels[offset + 1] = g;
            pixels[offset + 2] = r;
            pixels[offset + 3] = 255;
        }
        var source = BitmapSource.Create(
            width, height, 96, 96, PixelFormats.Bgra32, null, pixels, stride);
        BitmapEncoder encoder = Path.GetExtension(path).ToLowerInvariant() switch
        {
            ".jpg" or ".jpeg" => new JpegBitmapEncoder(),
            ".bmp" => new BmpBitmapEncoder(),
            _ => new PngBitmapEncoder()
        };
        BitmapMetadata? metadata = null;
        if (cameraOrientation is { } orientation)
        {
            metadata = new BitmapMetadata("jpg");
            metadata.SetQuery("/app1/ifd/{ushort=274}", orientation);
        }
        encoder.Frames.Add(BitmapFrame.Create(source, null, metadata, null));
        using var stream = File.Create(path);
        encoder.Save(stream);
        return path;
    }
}
