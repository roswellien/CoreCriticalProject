using System.IO;
using CoreCriticalModStudio.Core;

/// <summary>
/// Confirm must either activate the whole project or change nothing. Each case gets a fresh copy
/// of one fitted project and compares every file after the refusal.
/// </summary>
internal static class DonorActivationChecks
{
    public static async Task RunAsync(DonorFitFixture fixture, string root)
    {
        var template = fixture.CreateProject(Path.Combine(root, "template"));
        await DonorFitFlow.FitAsync(template, fixture.CreateBridge(),
            new ModStudioSettings(Path.Combine(root, "settings.json")),
            new DonorFitChoices(DonorFitFixture.MotionDonor),
            Mw3MotionDonors.Read(fixture.StockRoot));
        int copies = 0;

        // Changes something after the person looked at the fit, then presses Confirm.
        void Refuse(string name, string expected, Action<string> change,
            ProjectFileAccess.FileAccessHooks? hooks = null, BridgeClient? bridge = null)
        {
            string folder = Path.Combine(root, $"case-{++copies}");
            DonorFitFixture.CopyFolder(template.Folder, folder);
            var project = MechProject.Open(folder);
            var reviewed = DonorFitFlow.LoadCurrent(project)
                ?? throw new Exception("The copied project lost its fit.");
            change(folder);
            var before = Snapshot(folder);
            DonorFitChecks.RequireRefusal(
                () => DonorFitConfirmation.Confirm(
                    project, reviewed, bridge ?? fixture.CreateBridge(), hooks),
                expected, $"{name}: Confirm was not refused with '{expected}'.");
            var after = Snapshot(folder);
            DonorFitChecks.Require(before.Count == after.Count
                && before.All(
                    file => after.TryGetValue(file.Key, out var hash) && hash == file.Value),
                $"{name}: a refused Confirm changed the project.");
        }

        // Confirm opens each document to compare it and again to write it. Failing at every one of
        // those opens covers the moment before each write, whatever their order is.
        int opens = CountFileOpens(fixture, template.Folder, Path.Combine(root, "counted"));
        DonorFitChecks.Require(
            opens >= 3, "Confirm did not open the three documents that it writes.");
        for (int failing = 1; failing <= opens; failing++)
        {
            int opened = 0;
            int target = failing;
            Refuse($"failure at file open {failing} of {opens}", "injected", _ => { },
                new ProjectFileAccess.FileAccessHooks
                {
                    BeforeLeafOpen = _ =>
                    {
                        if (++opened == target) throw new IOException("injected");
                    }
                });
        }
        Refuse("failure before the commit", "injected", _ => { },
            new ProjectFileAccess.FileAccessHooks
        {
            BeforeTransactionCommit = () => throw new IOException("injected")
        });

        Refuse("edited settings", "changed on disk", folder => Append(Path.Combine(folder, "fit.json")));
        Refuse("edited loadout", "changed on disk", folder => Append(Path.Combine(folder, "loadout.json")));
        Refuse("project.json from elsewhere", "appeared on disk",
            folder => File.WriteAllText(Path.Combine(folder, "project.json"), "{}"));
        const string run = "fit/run-001/";
        Refuse("edited report", "report changed", folder =>
            ChangeLastByte(Path.Combine(folder, run + "fit-report.json")));
        string[] runFiles = ["project.candidate.json", "lod0.json", "lod1.json", "preset.json"];
        foreach (string file in runFiles)
            Refuse("edited " + file, file, folder => ChangeLastByte(Path.Combine(folder, run + file)));
        Refuse("edited import", "donor-import.json",
            folder => ChangeLastByte(Path.Combine(folder, "donor/import-001/donor-import.json")));
        Refuse("edited MW3 mech", "stock-summary.json",
            folder => ChangeLastByte(Path.Combine(folder, "mw3/read-001/stock-summary.json")));

        string otherTools = Path.Combine(root, "other-tools");
        string presets = Path.Combine("donor_data", "presets");
        DonorFitFixture.CopyFolder(
            Path.Combine(fixture.ToolsFolder, presets), Path.Combine(otherTools, presets));
        foreach (string preset in Directory.GetFiles(Path.Combine(otherTools, presets)))
            Append(preset);
        Refuse("updated preset", "preset changed", _ => { },
            bridge: fixture.CreateBridge(toolsFolder: otherTools));

        Microsoft.Win32.SafeHandles.SafeFileHandle? otherWriter = null;
        try
        {
            Refuse("another Studio is saving", "another process", folder =>
            {
                using var pinned = ProjectFileAccess.PinDirectory(folder);
                otherWriter = ProjectFileAccess.AcquireWriterLock(pinned);
            });
        }
        finally { otherWriter?.Dispose(); }

        ConfirmOnce(fixture, template.Folder);
        // Last, because it changes the game folder that all cases share.
        var gameFile = File.ReadAllBytes(fixture.ReaderPath);
        string changedGame = Path.Combine(root, "changed-game");
        var late = fixture.CreateProject(changedGame);
        var fitted = await DonorFitFlow.FitAsync(late, fixture.CreateBridge(),
            new ModStudioSettings(Path.Combine(root, "settings.json")),
            new DonorFitChoices(DonorFitFixture.MotionDonor),
            Mw3MotionDonors.Read(fixture.StockRoot));
        File.WriteAllBytes(fixture.ReaderPath, [.. gameFile, 0]);
        DonorFitChecks.RequireRefusal(
            () => DonorFitConfirmation.Confirm(late, fitted, fixture.CreateBridge()),
            "game files changed", "Changed game files were not noticed.");
    }

    private static int CountFileOpens(DonorFitFixture fixture, string template, string folder)
    {
        DonorFitFixture.CopyFolder(template, folder);
        var project = MechProject.Open(folder);
        int opens = 0;
        DonorFitConfirmation.Confirm(
            project, DonorFitFlow.LoadCurrent(project)!, fixture.CreateBridge(),
            new ProjectFileAccess.FileAccessHooks { BeforeLeafOpen = _ => opens++ });
        return opens;
    }

    private static void ConfirmOnce(DonorFitFixture fixture, string folder)
    {
        var project = MechProject.Open(folder);
        var reviewed = DonorFitFlow.LoadCurrent(project)!;
        var runBefore = Snapshot(Path.Combine(folder, "fit"));
        DonorFitConfirmation.Confirm(project, reviewed, fixture.CreateBridge());
        DonorFitChecks.Require(
            Snapshot(Path.Combine(folder, "fit")).OrderBy(file => file.Key)
                .SequenceEqual(runBefore.OrderBy(file => file.Key)),
            "Confirm changed the fitted run.");

        var active = MechProject.Open(folder);
        var accepted = active.Fit!["accepted"]!;
        DonorFitChecks.Require(!active.IsPending
            && accepted["run"]!.GetValue<string>() == "fit/run-001"
            && accepted["report_sha256"]!.GetValue<string>() == reviewed.ReportSha256,
            "The project doesn't name the fit that was reviewed.");
        foreach (var lod in active.Project["lods"]!.AsArray())
        {
            string source = lod!["source"]!.GetValue<string>();
            DonorFitChecks.Require(
                source.StartsWith("fit/run-001/") && File.Exists(Path.Combine(folder, source)),
                $"project.json names a model that isn't there: {source}");
        }
        DonorFitChecks.RequireRefusal(
            () => DonorFitConfirmation.Confirm(active, reviewed, fixture.CreateBridge()),
            "already", "A confirmed project was confirmed again.");
    }

    /// <summary>Keeps the file's length, so that only its digest can show the change.</summary>
    private static void ChangeLastByte(string path)
    {
        var bytes = File.ReadAllBytes(path);
        bytes[^1] ^= 1;
        File.WriteAllBytes(path, bytes);
    }

    private static void Append(string path) => File.AppendAllText(path, " ");

    private static Dictionary<string, string> Snapshot(string folder) =>
        Directory.GetFiles(folder, "*", SearchOption.AllDirectories)
            // The writer lock is not part of the project.
            .Where(file =>
                !Path.GetFileName(file).EndsWith(".lock", StringComparison.OrdinalIgnoreCase))
            .ToDictionary(file => Path.GetRelativePath(folder, file), DonorRunFiles.HashFile);
}
