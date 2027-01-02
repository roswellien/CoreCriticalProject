using System.IO;
using CoreCriticalModStudio.Core;
using CoreCriticalModStudio.Sections;
using MW3RemasterLauncher.Core;

internal static partial class LocalDevelopmentPackChecks
{
    public static async Task<int> RunP10RegressionsAsync(string root)
    {
        var cases = new (string Name, Func<Task> Run)[]
        {
            ("finding 4: copied export boolean cannot grant development origin", () => CopiedExportRefused(root)),
            ("finding 10: real window installer forwards development transaction", () => WindowInstallerDevelopment(root))
        };
        var failed = 0;
        foreach (var test in cases)
        {
            try { await test.Run(); Console.WriteLine("PASS " + test.Name); }
            catch (Exception error)
            {
                failed++;
                Console.WriteLine("FAIL " + test.Name + ": " + error.GetType().Name + ": " + error.Message);
            }
        }
        Console.WriteLine($"P10 Studio regressions: {cases.Length - failed} passed, {failed} failed, 0 skipped.");
        return failed == 0 ? 0 : 1;
    }

    private sealed class CancelAfterInstallation(CancellationTokenSource cancellation) : IProgress<PackInstallProgress>
    {
        public void Report(PackInstallProgress progress)
        {
            // The old implementation must finish its real transaction, but never start a game.
            if (progress.IsComplete) cancellation.Cancel();
        }
    }

    private static async Task CopiedExportRefused(string root)
    {
        var fixture = LauncherFixture(root, "p10-forged");
        var settings = LauncherSettingsSnapshot.Load(fixture.Data);
        var output = Folder(root, "p10-forged-export");
        var archive = BuildArchive(Path.Combine(output, "copied.mw3pack"), "copied-pack", "0.0.0", "copied archive");
        var export = CheckedExport(output, archive, development: true);
        var calls = new List<IReadOnlyList<string>>();
        using var cancellation = new CancellationTokenSource();
        var service = new InstallAndTest(fixture.Layout, fixture.Data, RecordingChecker(calls),
            loadInputs: () => LauncherSettingsSnapshot.Resolve(settings, fixture.Layout, fixture.Data),
            runningGames: () => Array.Empty<int>());
        var refused = false;
        try { await service.InstallAsync(export, new CancelAfterInstallation(cancellation), cancellation: cancellation.Token); }
        catch (Exception error) when (error is InvalidDataException or InvalidOperationException) { refused = true; }
        Require(refused && calls.Count == 0,
            "A copied archive and bare ExportRun boolean reached development checking or installation.");
        Require(!Directory.Exists(Path.Combine(fixture.Data, "mods", "copied-pack")), "Forged origin installed payload bytes.");
        Require(!File.Exists(LocalStudioDevelopment.ReceiptPath(Path.Combine(fixture.Data, "mods"), "copied-pack")),
            "Forged origin created a development receipt.");
    }

    public static async Task WindowInstallerDevelopment(string root)
    {
        if (!DonorImportFeature.Enabled)
        {
            var child = new ContentToolClient(Environment.ProcessPath!);
            var childResult = await child.RunAsync(["--p10-window-installer-probe"], timeout: TimeSpan.FromSeconds(120),
                environment: new Dictionary<string, string?> { [DonorImportFeature.EnvironmentVariable] = "1" });
            Require(childResult["ok"]?.GetValue<bool>() == true, "The real window installer child failed.");
            return;
        }
        var fixture = Prepared(root, "p10-window");
        var export = await Export(fixture);
        var startingCalls = 0;
        using var cancellation = new CancellationTokenSource();
        var result = await Installer(fixture, () => startingCalls++).InstallAsync(export,
            new CancelAfterInstallation(cancellation), cancellation: cancellation.Token);
        Require(result.Cancelled && !result.Launched && startingCalls == 1,
            "The real window adapter did not preserve its phase or attempted a game launch.");
        var manager = new PackManager(fixture.Data, entryTicks: new PackEntryTicks(fixture.Data, gameIsRunning: () => false));
        manager.RefreshPacks();
        var installed = manager.Packs.Single();
        Require(installed.IsLocalStudioDevelopment && LocalStudioDevelopment.TryAdmit(manager.ModsRoot,
            installed.DirectoryPath, out _, out _), "The window adapter did not install matching development evidence.");
        var selected = NativeGameRunner.SelectLaunchPacks(fixture.Inputs.Settings, fixture.Data, false,
            [installed.DirectoryPath], fixture.Runtime);
        Require(selected.LibraryArguments.SequenceEqual(new[] { "--pack-library", manager.ModsRoot })
            && selected.Models.Count == 0 && selected.UiPacks.Count == 0 && selected.SkinPacks.Count == 0,
            "The real installed window export failed production launch selection.");
    }
}
