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
using Point3D = System.Windows.Media.Media3D.Point3D;

// Checks what the window adds around the mech editor: the section rail, the File menu and the
// save question. The window is never shown, so no graphics device is needed.
internal static class SectionChecks
{
    public static Task CheckRail(Application application)
    {
        var window = CheckWindows.CreateWindow();
        try
        {
            RequireCannotSelect(window.ContentRailItem);
            Require(window.MechRailItem.IsChecked == true && window.ContentRailItem.IsChecked == false,
                "Content replaced the mech section.");
            // The Map rail item is enabled now and selects the map section.
            Select(window.MapRailItem);
            Require(window.MapRailItem.IsChecked == true
                && window.MapEditor.Visibility == Visibility.Visible
                && window.MechEditor.Visibility == Visibility.Collapsed,
                "Selecting the Map rail item did not show the map section.");
            Select(window.MechRailItem);
            Require(window.MechRailItem.IsChecked == true
                && window.MechEditor.Visibility == Visibility.Visible
                && window.MapEditor.Visibility == Visibility.Collapsed,
                "Selecting the Mech rail item did not show the mech section again.");
            Require(!window.NewContentMenuItem.IsEnabled
                && ((string)window.NewContentMenuItem.Header).Contains("coming soon"),
                "NewContentMenuItem can be used, or does not say that it is coming soon.");
            Require(window.NewMapMenuItem.IsEnabled
                && ((string)window.NewMapMenuItem.Header).Contains("Map"),
                "New project > Map is not available.");
            Require(window.NewMechMenuItem.IsEnabled && window.NewCampaignMenuItem.IsEnabled
                && window.CampaignRailItem.IsEnabled,
                "A new mech or campaign project cannot be created.");
            RequireFitsMinimumWidth(window);
        }
        finally { window.Close(); }
        return Task.CompletedTask;
    }

    public static async Task CheckProjectReplacement(string root)
    {
        await CheckSaveKeepsUnknownViewFields(root);

        var first = ViewerChecks.CreateProject(root, "section-first", withSources: true, studio: null);
        var second = ViewerChecks.CreateProject(root, "section-second", withSources: false, studio: null);

        var window = CheckWindows.CreateWindow(root);
        var section = window.MechEditor;
        int questions = 0;
        var answer = MessageBoxResult.No;
        window.AskToSaveChanges = () => { questions++; return answer; };
        try
        {
            // Project folders must be outside the install root, so it gets a folder of its own.
            section.Layout = new ModStudioLayout(Path.Combine(root, "section-app"),
                Path.Combine(root, "section-tools"), "python.exe", IsInstalled: false);
            section.CreateBridge = _ => new BridgeClient("bridge.py",
                (arguments, _, _) => Task.FromResult(ViewerChecks.WriteInspection(arguments)));
            await section.UseProjectAsync(MechProject.Open(first));
            var opened = section.Project!;
            section.LodTabs.SelectedIndex = 1;
            var selected = section.Rows(1).Single();
            section.ObjectList.SelectedItem = selected;
            section.ModelEditor.Text = "hatamoto_x";
            var export = new ExportRun("kept", "kept.mw3pack", "kept");
            section.AcceptCheckedExport(export);
            var title = window.Title;

            void RequireUnchanged(string situation)
            {
                Require(ReferenceEquals(section.Project, opened) && section.HasUnsavedChanges
                    && section.ModelEditor.Text == "hatamoto_x" && window.Title == title,
                    $"{situation} lost the open project or its edits.");
                Require(section.LodTabs.SelectedIndex == 1
                    && ReferenceEquals(section.ObjectList.SelectedItem, selected)
                    && section.Rows(0).Count == 1
                    && ReferenceEquals(section.CheckedExport, export)
                    && section.InstallButton.IsEnabled,
                    $"{situation} lost the selection, meshes or checked export.");
            }

            foreach (var (problem, folder) in UnusableProjects(root))
            {
                window.PickFolder = _ => folder;
                section.Status.Text = "";
                Click(window.OpenMenuItem);
                Require(section.Status.Text.Length > 0, $"Opening {problem} showed no error.");
                RequireUnchanged($"Opening {problem}");
            }

            // Without the template no folder would work, so none is asked for.
            window.PickFolder = _ => throw new Exception("A folder was asked for.");
            section.Status.Text = "";
            Click(window.NewMechMenuItem);
            Require(section.Status.Text.Contains("template is missing"),
                "The missing mech template was not reported.");
            RequireUnchanged("Creating a mech without the template");

            // A folder with a project in it, "Choose another folder", then a cancelled picker.
            var template = section.Layout!.TemplatePath;
            Directory.CreateDirectory(template);
            section.Status.Text = "";
            Click(window.NewMechMenuItem);
            Require(section.Status.Text.Contains("template is missing"),
                "A template folder without its project was taken for a template.");
            File.Copy(Path.Combine(second, "project.json"),
                Path.Combine(template, "project.example.json"));
            bool openExisting = false;
            var offered = new List<string>();
            window.AskToOpenExisting = offeredFolder =>
            {
                offered.Add(offeredFolder);
                return openExisting;
            };
            int picks = 0;
            window.PickFolder = _ =>
            {
                picks++;
                return picks == 1 ? second : null;
            };
            Click(window.NewMechMenuItem);
            Require(picks == 2 && offered.SequenceEqual([Path.GetFullPath(second)]),
                "New mech did not ask about the project in the folder, then for another folder.");
            RequireUnchanged("Choosing another folder and cancelling");

            window.PickFolder = _ => null;
            Click(window.OpenMenuItem);
            RequireUnchanged("Cancelling the folder picker");

            answer = MessageBoxResult.Cancel;
            window.PickFolder = _ => throw new Exception("The folder picker opened after Cancel.");
            Click(window.OpenMenuItem);
            RequireUnchanged("Cancelling the save question");
            window.Close();
            Require(!section.IsClosed, "Cancelling the save question still closed the window.");
            RequireUnchanged("Cancelling a close");

            answer = MessageBoxResult.Yes;
            window.PickFolder = _ => second;
            Click(window.OpenMenuItem);
            Require(section.Project!.Folder == Path.GetFullPath(second)
                && !section.HasUnsavedChanges && section.CheckedExport is null
                && section.ObjectList.Items.Count == 0 && window.Title.StartsWith("section-second"),
                "Opening another project kept state from the previous one.");
            Require(MechProject.Open(first).Project["model"]!.GetValue<string>() == "hatamoto_x",
                "Answering Yes did not save the previous project.");

            // A project that can be read but not shown asks for another folder.
            openExisting = true;
            var broken = ViewerChecks.CreateProject(
                root, "section-broken", withSources: false, studio: null);
            var brokenFile = Path.Combine(broken, "project.json");
            var brokenProject = System.Text.Json.Nodes.JsonNode.Parse(File.ReadAllText(brokenFile))!;
            brokenProject["lods"]![1]!["source"] = 5;
            File.WriteAllText(brokenFile, brokenProject.ToJsonString());
            var folderProblems = new List<string>();
            window.ShowFolderProblem = folderProblems.Add;
            var openBefore = section.Project;
            picks = 0;
            window.PickFolder = _ =>
            {
                picks++;
                return picks == 1 ? broken : null;
            };
            Click(window.NewMechMenuItem);
            Require(picks == 2 && folderProblems.Single().Contains("can't be opened")
                && section.Project == openBefore,
                "A damaged project ended New mech, or replaced the open one.");

            // "Open it" opens the mech that is in the folder.
            var third = ViewerChecks.CreateProject(
                root, "section-third", withSources: false, studio: null);
            window.PickFolder = _ => third;
            Click(window.NewMechMenuItem);
            Require(section.Project!.Folder == Path.GetFullPath(third),
                "Open it did not open the mech in the chosen folder.");

            // A folder with other files gets a new folder inside it, and its files stay.
            var occupied = Path.Combine(root, "mech-occupied");
            Directory.CreateDirectory(occupied);
            File.WriteAllText(Path.Combine(occupied, "keep.txt"), "keep");
            window.PickFolder = _ => occupied;
            Click(window.NewMechMenuItem);
            var newMech = Path.GetFullPath(Path.Combine(occupied, "New Mech"));
            Require(section.Project!.Folder == newMech && section.Status.Text.Contains(newMech)
                && File.ReadAllText(Path.Combine(occupied, "keep.txt")) == "keep",
                "New mech did not use a new folder inside the chosen one.");

            int questionsWithEdits = questions;
            window.Close();
            Require(section.IsClosed && questions == questionsWithEdits,
                "A project without edits asked to be saved, or refused to close.");
        }
        finally
        {
            answer = MessageBoxResult.No;
            if (!section.IsClosed) window.Close();
        }
    }

    // A newer Mod Studio, or a person, may add fields inside camera and layout that this
    // version doesn't know. Saving must update its own fields and keep the others as written.
    private static async Task CheckSaveKeepsUnknownViewFields(string root)
    {
        // The unusual number spelling and spacing show that the bytes were not rewritten.
        const string unknownCameraField = "\"lens\": { \"zoom\": 1.50, \"tags\": [\"a\",  null] }";
        const string unknownLayoutField = "\"panels\": { \"open\": true, \"size\": 2e2 }";
        const string studio = "{\"camera\": {" + unknownCameraField
            + ", \"position\": [3, 4, 5], \"look\": [0, 0, -7], \"up\": [0, 1, 0]},"
            + " \"layout\": {\"lod\": 0, " + unknownLayoutField + "}}";
        var folder = ViewerChecks.CreateProject(
            root, "section-unknown-view", withSources: false, studio);
        var window = CheckWindows.CreateWindow(root);
        window.AskToSaveChanges = () => MessageBoxResult.No;
        try
        {
            var section = window.MechEditor;
            await section.UseProjectAsync(MechProject.Open(folder));
            section.SceneView.Camera.Position = new Point3D(7, 8, 9);
            section.LodTabs.SelectedIndex = 1;
            Require(section.SaveProject(), "A project with unknown view fields could not be saved.");

            var savedText = File.ReadAllText(Path.Combine(folder, "studio.json"));
            var saved = StudioViewSettings.Parse(JsonNode.Parse(savedText)!.AsObject());
            Require(saved.Camera is not null
                && saved.Camera.Position.SequenceEqual(new double[] { 7, 8, 9 }) && saved.Lod == 1,
                "Saving did not update the camera and layout.");
            Require(savedText.Contains(unknownCameraField),
                "Saving lost or rewrote an unknown camera field.");
            Require(savedText.Contains(unknownLayoutField),
                "Saving lost or rewrote an unknown layout field.");
        }
        finally { window.Close(); }
    }

    private static Dictionary<string, string> UnusableProjects(string root)
    {
        string Create(string name, string fileName, string json)
        {
            var folder = Path.Combine(root, name);
            Directory.CreateDirectory(folder);
            File.WriteAllText(Path.Combine(folder, fileName), json);
            return folder;
        }
        return new Dictionary<string, string>
        {
            ["a content project"] = Create("section-content", "studio.json",
                """{"type":"content"}"""),
            ["a damaged project"] = Create("section-damaged", "project.json", "{"),
            // Passes detection, so it is only refused once the section reads its LODs.
            ["a project with a damaged source"] = Create("section-source", "project.json",
                """{"version":1,"lods":[{"parts":{}},{"source":5,"parts":{}}]}""")
        };
    }

    // Selects the item the way a screen reader does.
    private static void Select(RadioButton item)
    {
        ISelectionItemProvider provider = new RadioButtonAutomationPeer(item);
        provider.Select();
    }

    // Selects the item the way a screen reader does, which WPF refuses for a disabled control.
    private static void RequireCannotSelect(RadioButton item)
    {
        ISelectionItemProvider provider = new RadioButtonAutomationPeer(item);
        bool refused = false;
        try { provider.Select(); }
        catch (ElementNotEnabledException) { refused = true; }
        Require(refused && !item.IsEnabled, $"{item.Name} can be selected.");
    }

    private static void RequireFitsMinimumWidth(MainWindow window)
    {
        ViewerChecks.Resize((FrameworkElement)window.Content,
            new Size(window.MinWidth, window.MinHeight));
        var section = window.MechEditor;
        foreach (var button in new[] { section.ImportButton, section.ConvertButton,
            section.ExportButton, section.InstallButton })
        {
            var bounds = button.TransformToAncestor(section)
                .TransformBounds(new Rect(button.RenderSize));
            Require(bounds.Width > 0 && bounds.Left >= section.LodTabs.ActualWidth
                && bounds.Right <= section.ActualWidth,
                $"{button.Name} does not fit at the window's minimum width.");
        }
        Require(section.SceneView.ActualWidth >= 300,
            "The rail leaves too little width for the model view.");
    }

    private static void Click(MenuItem item) =>
        item.RaiseEvent(new RoutedEventArgs(MenuItem.ClickEvent));

    internal static void Click(ButtonBase button) =>
        button.RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));

    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }
}
