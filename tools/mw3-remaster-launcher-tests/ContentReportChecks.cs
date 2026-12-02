using System.IO;
using System.IO.Compression;
using System.Diagnostics;
using System.Reflection;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Controls.Primitives;
using System.Windows.Media;
using System.Windows.Threading;
using MW3RemasterLauncher;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncherTests;

public static class ContentReportChecks
{
    private static void Assert(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    private static JsonObject Example() => JsonNode.Parse(File.ReadAllText(Path.Combine(
        PackContractChecks.FindRepositoryRoot(), "tests/fixtures/packs/example-content-report.json")))!.AsObject();

    private static ContentReport Parse(JsonObject document) => ContentReport.Parse(document.ToJsonString());

    private static async Task FollowUpRegressions(string root)
    {
        var failures = new List<string>();
        void Check(bool condition, string message)
        {
            Console.WriteLine((condition ? "PASS: " : "FAIL: ") + message);
            if (!condition) failures.Add(message);
        }

        var document = Example();
        document["sources"]![0]!["adds"]!["campaigns"] = new JsonArray(
            new JsonObject { ["name"] = "example-both~chapter", ["title"] = "Reported chapter" },
            new JsonObject { ["name"] = "example-both~untitled" },
            new JsonObject { ["name"] = "example-both", ["title"] = "Whole mod campaign" },
            new JsonObject { ["name"] = "foreign~chapter", ["title"] = "Wrong source" });
        var report = Parse(document);
        var entries = report.Entries();
        Check(entries.Any(entry => entry.Id == "example-both~chapter" && entry.Name == "Reported chapter"),
            "Full campaign entry ID is used directly with its title.");
        Check(entries.Any(entry => entry.Id == "example-both~untitled" && entry.Name == "example-both~untitled"),
            "A missing title falls back to the full campaign entry ID.");
        Check(entries.Any(entry => entry.Id == "example-both" && entry.Name == "Whole mod campaign"),
            "Whole-mod campaign keeps the source ID as its entry ID.");
        Check(entries.All(entry => !entry.Id.Contains("foreign", StringComparison.Ordinal)),
            "A mismatched campaign is not offered under any constructed ID.");
        Check(report.Sources[0].Details.Contains("does not belong to source") &&
            report.Sources[0].Details.Contains("foreign~chapter"),
            "The source visibly reports the mismatched campaign in plain words.");
        Check(entries.Any(entry => entry.Id == "ia") && report.Sources.Count == 3,
            "A mismatched campaign leaves other entries and sources available.");

        var manager = new PackManager(root, entryTicks: new PackEntryTicks(root, gameIsRunning: () => false));
        manager.ConfigureContentReport(_ => Task.FromResult(new ContentReportResult(report, "")));
        Action brokenSubscriber = () => throw new InvalidOperationException("Injected subscriber failure.");
        manager.ContentReportChanged += brokenSubscriber;
        var healthyNotifications = 0;
        manager.ContentReportChanged += () => healthyNotifications++;
        Exception refreshError = null;
        try { await manager.RefreshContentReportAsync(); }
        catch (Exception error) { refreshError = error; }
        Check(refreshError == null, "An initial synchronous subscriber failure cannot fault the refresh task.");
        Check(manager.ContentReportState.Report == report && manager.ContentReportState.Status.Contains("subscriber"),
            "A subscriber failure is visible while preserving the good report.");
        Check(healthyNotifications > 0, "One failing subscriber does not prevent other subscribers being notified.");
        manager.ContentReportChanged -= brokenSubscriber;
        await manager.RefreshContentReportAsync();
        Check(manager.ContentReportState.Report != null, "Refresh recovers after a failing subscriber is removed.");

        Action finalSubscriber = () =>
        {
            if (manager.ContentReportState.Report != null) throw new InvalidOperationException("Injected final subscriber failure.");
        };
        manager.ContentReportChanged += finalSubscriber;
        refreshError = null;
        try { await manager.RefreshContentReportAsync(); }
        catch (Exception error) { refreshError = error; }
        Check(refreshError == null && manager.ContentReportState.Report == report,
            "A synchronous subscriber failure at completion preserves the good report.");
        manager.ContentReportChanged -= finalSubscriber;
        manager.ConfigureContentReport(_ => throw new IOException("Injected synchronous reader failure."));
        refreshError = null;
        try { await manager.RefreshContentReportAsync(); }
        catch (Exception error) { refreshError = error; }
        Check(refreshError == null && manager.ContentReportState.Status.Contains("not available") &&
            manager.ContentReportState.Reason == "The report command failed.",
            "A synchronous injected reader failure remains a visible unavailable result.");

        foreach (var id in new[] { "mw3", "ia", "mp" })
        {
            var reserved = Example();
            reserved["sources"]![0]!["id"] = id;
            reserved["sources"]![0]!["adds"]!["campaigns"] = new JsonArray(
                new JsonObject { ["name"] = id, ["title"] = "Impersonated label" });
            Check(Parse(reserved).Entries().Single(entry => entry.Id == id).Name != "Impersonated label",
                "Whole-mod campaign preserves built-in label: " + id);
        }
        var caseVariants = Example();
        caseVariants["sources"]![0]!["ticked_for"] = new JsonArray("saved", "SAVED", "IA");
        caseVariants["sources"]![0]!["adds"]!["campaigns"] = new JsonArray(
            new JsonObject { ["name"] = "example-both~First" },
            new JsonObject { ["name"] = "example-both~FIRST" });
        var uniqueEntries = Parse(caseVariants).Entries();
        Check(uniqueEntries.Select(entry => entry.Id).Distinct(StringComparer.OrdinalIgnoreCase).Count() == uniqueEntries.Count,
            "Case variants give one row per Windows tick folder.");
        var tickWarnings = new List<PackEntryWarning>();
        var reportedTicks = manager.EntryTicks.ReadReported(new PackManifest
        { Id = "example-both", SchemaVersion = 3, Gameplay = new() { Root = "mod" } }, Parse(caseVariants), tickWarnings);
        Check(reportedTicks.Single(tick => tick.Entry.Id == "ia").IsTicked,
            "Reported tick spelling variants preserve the built-in tick state.");

        if (failures.Count > 0) throw new Exception("Follow-up regressions failed:\n" + string.Join("\n", failures));
    }

    private static void Refuse(JsonObject document, string expected)
    {
        try { Parse(document); }
        catch (InvalidDataException error)
        {
            Assert(error.Message.Contains(expected), "Wrong refusal reason: " + error.Message);
            return;
        }
        throw new Exception("Invalid report was accepted: " + expected);
    }

    private static void Documents()
    {
        var example = Example();
        var report = Parse(example);
        Assert(report.Sources.Count == 3, "The full example report must parse.");
        Assert(JsonNode.DeepEquals(example, JsonNode.Parse(report.Document.GetRawText())),
            "The example document lost fields while parsing.");
        Assert(report.Sources[0].Details.Contains("mechs: example_thor_b") &&
            report.Sources[0].Details.Contains("visuals: mech-model:thor/model/1"), "Reported additions are missing.");
        Assert(report.Sources[1].Details.Contains("NOT USED") &&
            report.Sources[1].Details.Contains("error [visual-target-unknown]") &&
            report.Sources[2].Details.Contains("warning [mod-needs-missing]") &&
            report.Sources[2].Details.Contains("line 6"), "Usage flags or complete problem details are missing.");

        var future = Example(); future["report_version"] = "2.0"; Refuse(future, "major version");
        future["report_version"] = "1.42"; Parse(future);
        var skinLodExample = File.ReadAllText(Path.Combine(
            PackContractChecks.FindRepositoryRoot(),
            "tests/fixtures/packs/example-content-report-skin-lod.json"));
        var skinLodReport = ContentReport.Parse(skinLodExample);
        Assert(skinLodReport.Document.GetProperty("report_version").GetString() == "1.4" &&
            skinLodReport.Sources.Count == 2, "The report 1.4 skin LOD example must parse.");
        foreach (var source in skinLodReport.Sources)
        {
            foreach (var lod in new[] { 0, 1 })
                Assert(source.Details.Contains($"skins: Example Stripe (LOD {lod})"),
                    $"Report 1.4 lost skin LOD {lod} for {source.Id}.");
        }
        // Punctuation in authored names must not turn an LOD label into a path.
        foreach (var name in new[] { "Desert (Alt)", "Foo.", "Stripe!", "Stripe+", "Stripe ",
            "Tiger/Stripe", "Tiger / ", "Tiger /\u00a0", "Tiger /\u3000" })
        {
            var namedReport = JsonNode.Parse(skinLodExample)!.AsObject();
            foreach (var item in namedReport["sources"]![0]!["adds"]!["skins"]!.AsArray())
            {
                item!["name"] = name;
                item["used"] = item["lod"]!.GetValue<int>() == 0;
            }
            var lines = Parse(namedReport).Sources[0].Details.Split('\n');
            Assert(lines.Any(line => line.StartsWith($"skins: {name} (LOD 0)") &&
                !line.Contains("NOT USED")) &&
                lines.Any(line => line.StartsWith($"skins: {name} (LOD 1)") &&
                line.Contains("NOT USED")), "Skin LOD names or per-item usage lost: " + name);
        }
        foreach (var name in new[] { @"C:\Tiger", "/Tiger", @"\\server\x", "Tiger\u0001",
            "Tiger\u007f", "Tiger\u0085", "C:Tiger", "a C:/Tiger", @"a \\server\x",
            "a FiLe:/Tiger", "a (/Tiger", "a /Tiger" })
        {
            var unsafeReport = JsonNode.Parse(skinLodExample)!.AsObject();
            unsafeReport["sources"]![0]!["adds"]!["skins"]![0]!["name"] = name;
            Refuse(unsafeReport, name.Any(char.IsControl) ? "control character" : "absolute path");
        }
        foreach (var invalidLod in new[] { "-1", "2", "true", "\"0\"", "null", "0.0" })
        {
            var invalidSkinReport = JsonNode.Parse(skinLodExample)!.AsObject();
            invalidSkinReport["sources"]![0]!["adds"]!["skins"]![0]!["lod"] =
                JsonNode.Parse(invalidLod);
            Refuse(invalidSkinReport, invalidLod is "-1" or "2" ? "enum" : "type");
        }
        foreach (var kind in new[]
            { "mechs", "weapons", "maps", "missions", "campaigns", "visuals" })
        {
            var invalidKindReport = Example();
            invalidKindReport["sources"]![0]!["adds"]![kind] = new JsonArray(
                new JsonObject { ["name"] = "fixture", ["lod"] = 0 });
            Refuse(invalidKindReport, "additionalProperties");
        }
        var legacySkinReport = Example();
        legacySkinReport["sources"]![0]!["adds"]!["skins"] = new JsonArray(
            new JsonObject { ["name"] = "Vintage (Alt)", ["kind"] = "skin" });
        var legacyDetails = Parse(legacySkinReport).Sources[0].Details;
        Assert(legacyDetails.Contains("skins: Vintage (Alt)") && !legacyDetails.Contains("(LOD"),
            "A legacy skin without lod must retain its original label.");
        // Contract 4 permits 32 model-name characters and 40 pack-id characters.
        // Parsing runs CheckDisplaySafety before the message reaches Details.
        foreach (var lod in new[] { 0, 1 })
        {
            var model = new string('m', 32);
            var pack = new string('p', 40);
            var message = $"Model {model} uses LOD {lod} from pack {pack} for missing LOD {1 - lod}.";
            var fallback = JsonNode.Parse(skinLodExample)!.AsObject();
            fallback["sources"]![0]!["problems"] = new JsonArray(new JsonObject
            {
                ["code"] = "visual-skin-lod-fallback", ["severity"] = "warning",
                ["message"] = message, ["file"] = "skins/stripe.txt"
            });
            Assert(Parse(fallback).Sources[0].Details.Contains(message),
                "The longest valid fallback message must pass display safety unchanged.");
        }
        foreach (var select in new Func<JsonObject, JsonObject>[]
        {
            root => root,
            root => root["sources"]![0]!.AsObject(),
            root => root["sources"]![0]!["adds"]!.AsObject(),
            root => root["sources"]![0]!["adds"]!["mechs"]![0]!.AsObject(),
            root => root["sources"]![1]!["problems"]![0]!.AsObject()
        })
        {
            var unknown = Example(); select(unknown)["typo"] = true; Refuse(unknown, "additionalProperties");
        }
        var missing = Example(); missing.Remove("sources"); Refuse(missing, "required");
        var invalid = Example(); invalid["sources"]![0]!["used"] = "yes"; Refuse(invalid, "type");
        var repeated = Example(); repeated["sources"]![0]!["ticked_for"]!.AsArray().Add("ia"); Refuse(repeated, "uniqueItems");
        try
        {
            ContentReport.Parse(Example().ToJsonString().Replace("\"report_version\":", "\"report_version\":\"1.0\",\"report_version\":"));
            throw new Exception("Repeated fields were accepted.");
        }
        catch (InvalidDataException) { }

        var cases = Example();
        cases["sources"]![0]!["used"] = false;
        var details = Parse(cases).Sources[0].Details;
        Assert(details.StartsWith("Not used by the game"), "Rejected source looks accepted.");
        foreach (var kind in new[] { "weapons", "skins", "maps", "missions", "campaigns", "visuals" })
        {
            var itemName = kind == "campaigns" ? "example-both~fixture" : kind + "_fixture";
            cases["sources"]![0]!["adds"]![kind] = new JsonArray(new JsonObject
            { ["name"] = itemName, ["title"] = "Fixture", ["used"] = false });
        }
        details = Parse(cases).Sources[0].Details;
        foreach (var kind in new[] { "mechs", "weapons", "skins", "maps", "missions", "campaigns", "visuals" })
            Assert(details.Contains(kind + ":"), "Missing content kind: " + kind);
        cases["sources"]![0]!["adds"]!["skins"] = new JsonArray(
            new JsonObject { ["name"] = "Stripe", ["lod"] = 0, ["kind"] = "skin",
                ["target"] = "mech-model:thor", ["used"] = false },
            new JsonObject { ["name"] = "Stripe", ["lod"] = 1, ["kind"] = "skin",
                ["target"] = "mech-model:thor", ["used"] = true });
        details = Parse(cases).Sources[0].Details;
        Assert(details.Contains("skins: Stripe (LOD 0) \u2192 mech-model:thor (skin) \u2014 NOT USED") &&
            details.Contains("skins: Stripe (LOD 1) \u2192 mech-model:thor (skin)") &&
            !details.Contains("Stripe/lod/"),
            "Per-LOD skins retain names, targets and used states.");
        cases["problems"]!.AsArray().Add(new JsonObject
        { ["code"] = "library-unreadable", ["severity"] = "error", ["message"] = "Cannot read the library." });
        Assert(Parse(cases).ProblemsText.Contains("error [library-unreadable]"), "Global problem hidden.");

        foreach (var global in new[] { false, true })
        {
            foreach (var path in new[] { "skins (v2)/stripe.bwtex", "visuals/é/x.bwtex",
                "visuals/Ã©/x.bwtex", "a+b/c.bwtex", "skins (/stripe.bwtex" })
            {
                var pathDocument = Example();
                var problem = new JsonObject { ["code"] = "visual-skin-lod-fallback",
                    ["severity"] = "warning", ["message"] = "Model thor uses a base texture.",
                    ["file"] = path };
                var problems = global ? pathDocument["problems"]!.AsArray()
                    : pathDocument["sources"]![0]!["problems"]!.AsArray();
                problems.Add(problem);
                var parsed = Parse(pathDocument);
                var text = global ? parsed.ProblemsText : parsed.Sources[0].Details;
                Assert(text.Contains("(" + path + ")"), "Pack-relative file changed: " + path);
            }
            foreach (var path in new[] { "/x", @"C:\x", "C:/x", @"\\server\x", "../x",
                "a/../x", @"a\x", "", "a//x", "./x", "a/./x", "a/", "C:x",
                "a./x", "a /x", "a\n/x", "a?/x", "CON/x" })
            {
                var pathDocument = Example();
                var problems = global ? pathDocument["problems"]!.AsArray()
                    : pathDocument["sources"]![0]!["problems"]!.AsArray();
                problems.Add(new JsonObject { ["code"] = "visual-skin-lod-fallback",
                    ["severity"] = "warning", ["message"] = "Model thor uses a base texture.",
                    ["file"] = path });
                Refuse(pathDocument, "unsafe file path");
            }
        }
        foreach (var path in new[] { @"C:\private\player\pack.json", "C:/private/player/pack.json", "/home/player/pack.json", @"\\server\player\pack.json" })
        {
            var privateDocument = Example();
            privateDocument["sources"]![0]!["location"] = path;
            Assert(Parse(privateDocument).Sources[0].Details.Contains(path), "Location must remain available.");
            privateDocument["sources"]![1]!["problems"]![0]!["message"] = "Cannot read " + path;
            Refuse(privateDocument, "absolute path");
            privateDocument["sources"]![1]!["problems"]![0]!["message"] = "Cannot read '" + path + "'.";
            Refuse(privateDocument, "absolute path");
            privateDocument = Example();
            privateDocument["sources"]![1]!["problems"]![0]!["file"] = path;
            Refuse(privateDocument, "unsafe file path");
        }
    }

    private static async Task Processes(string root)
    {
        var executable = Path.Combine(root, "runtime with spaces", "mw3.exe");
        var game = Path.Combine(root, "game with spaces");
        var write = NativeGameRunner.StandardWriteDirectory(root);
        var library = Path.Combine(GameCatalog.PackBase(root, GameCatalog.Mw3), "mods");
        ProcessStartInfo Command() => NativeGameRunner.CreateContentReportCommand(executable, game, write, library);
        var calls = 0;
        var reader = new ContentReportReader((start, _) =>
        {
            calls++;
            Assert(start.FileName == executable && !start.UseShellExecute && start.CreateNoWindow &&
                start.RedirectStandardOutput && start.RedirectStandardError, "Unsafe report command setup.");
            Assert(start.ArgumentList.SequenceEqual(new[] { "--content-report", "--install", game,
                "--write-dir", write, "--pack-library", library }), "Report folders differ from the native profile/library.");
            return Task.FromResult(new ContentReportProcessResult(0, Example().ToJsonString()));
        });
        Assert((await reader.ReadAsync(Command, () => false)).Report != null, "Injected report was unavailable.");
        Assert((await reader.ReadAsync(Command, () => true)).Status.Contains("Close the game") && calls == 1,
            "A report process was requested while the game was running.");
        var failed = new ContentReportReader((_, _) => Task.FromResult(new ContentReportProcessResult(7, "")));
        Assert((await failed.ReadAsync(Command, () => false)).Status.Contains("not available: The report command failed (exit 7)"),
            "Failed command looked like an empty library.");
        var slow = new ContentReportReader((_, _) => new TaskCompletionSource<ContentReportProcessResult>().Task,
            TimeSpan.FromMilliseconds(40));
        Assert((await slow.ReadAsync(Command, () => false)).Status.Contains("not available: The report command timed out"),
            "An uncooperative process runner escaped the deadline.");
        var malformed = new ContentReportReader((_, _) => Task.FromResult(new ContentReportProcessResult(0, "not JSON")));
        Assert((await malformed.ReadAsync(Command, () => false)).Status.Contains("malformed JSON"), "Malformed JSON was hidden.");
        var unknown = new ContentReportReader((_, _) => Task.FromResult(new ContentReportProcessResult(0,
            Example().ToJsonString().Replace("\"1.0\"", "\"9.0\""))));
        Assert((await unknown.ReadAsync(Command, () => false)).Status.Contains("major version"), "Unknown version was hidden.");
        var throws = new ContentReportReader((_, _) => throw new IOException(@"C:\private\secret"));
        var unavailable = await throws.ReadAsync(Command, () => false);
        Assert(unavailable.Report == null && !unavailable.Status.Contains("secret"), "Process failure leaked a private path.");
        // Use the real process reader for both streams; injected documents bypass its size limit.
        foreach (var stream in new[] { "Out", "Error" })
        {
            var oversized = new ContentReportReader(timeout: TimeSpan.FromSeconds(10));
            var result = await oversized.ReadAsync(() =>
            {
                var start = new ProcessStartInfo(Path.Combine(Environment.SystemDirectory,
                    "WindowsPowerShell", "v1.0", "powershell.exe"))
                {
                    UseShellExecute = false, CreateNoWindow = true,
                    RedirectStandardOutput = true, RedirectStandardError = true
                };
                start.ArgumentList.Add("-NoProfile");
                start.ArgumentList.Add("-NonInteractive");
                start.ArgumentList.Add("-Command");
                start.ArgumentList.Add("[Console]::" + stream + ".Write(('x' * " +
                    (ContentReportReader.MaxDocumentCharacters + 1) + "))");
                return start;
            }, () => false);
            Assert(result.Report == null && result.Reason.Contains("too large"),
                "Real process output cap had no specific reason for " + stream + ": " + result.Reason);
        }
        using var cancelled = new CancellationTokenSource(); cancelled.Cancel();
        Assert((await reader.ReadAsync(Command, () => false, cancelled.Token)).Report == null && calls == 1,
            "Cancelled refresh started a process.");
    }

    private static void MixedPackLibrary(string root)
    {
        var manager = new PackManager(root, entryTicks: new PackEntryTicks(root, gameIsRunning: () => false));
        var legacyFolder = Path.Combine(manager.ModsRoot, "com.corecritical.fixture");
        Directory.CreateDirectory(Path.Combine(legacyFolder, "models"));
        File.WriteAllText(Path.Combine(legacyFolder, "models/models.json"), "{}");
        File.WriteAllText(Path.Combine(legacyFolder, "pack.json"), """
            {"schema_version":2,"game_id":"mw3","id":"com.corecritical.fixture",
             "name":"Legacy fixture mech","version":"0.1.2-preview","author":"Fixture author",
             "category":"Mechs","description":"Legacy prepared asset description.",
             "native_payload":{"profile":"prepared-native-v1","registry":"models/models.json",
               "path_base":"pack-root","required_formats":["BWMESH4","BWTEX1"],
               "required_capabilities":{"prepared-mechs":1}},"provides":{"mechs":["fixture"]},
             "files":{"models/models.json":{"bytes":2,
               "sha256":"44136fa355b3678a1146ad16f7e8649e94fb4fc21fe77e8310c060f61caaff8a"}}}
            """);
        var fixture = Path.Combine(PackContractChecks.FindRepositoryRoot(), "tests/fixtures/packs/valid/gameplay-only");
        var runtimeFolder = Path.Combine(manager.ModsRoot, "example-gameplay");
        foreach (var file in Directory.GetFiles(fixture, "*", SearchOption.AllDirectories))
        {
            var destination = Path.Combine(runtimeFolder, Path.GetRelativePath(fixture, file));
            Directory.CreateDirectory(Path.GetDirectoryName(destination)!);
            File.Copy(file, destination);
        }

        foreach (var enabled in new[] { false, true })
        {
            manager.RefreshPacks(enabled ? ["com.corecritical.fixture"] : []);
            Assert(manager.Packs.Count == 2 && manager.DiscoveryErrors.Count == 0,
                "Mixed legacy/runtime library did not discover both manifests.");
            foreach (var olderRuntime in new[] { false, true })
            {
                var document = Example();
                var runtimeSource = document["sources"]![0]!.DeepClone();
                runtimeSource["id"] = "example-gameplay";
                runtimeSource["name"] = "Runtime reported name";
                runtimeSource["version"] = "1.2.3";
                runtimeSource["adds"] = new JsonObject();
                var sources = new JsonArray(runtimeSource);
                if (olderRuntime)
                {
                    var legacySource = runtimeSource.DeepClone();
                    legacySource["id"] = "com.corecritical.fixture";
                    legacySource["name"] = "";
                    legacySource["version"] = "";
                    legacySource["used"] = false;
                    legacySource["problems"] = new JsonArray(new JsonObject
                    { ["code"] = "manifest-unknown-field", ["severity"] = "error",
                        ["message"] = "A manifest object has an unknown field.", ["file"] = "pack.json" });
                    sources.Add(legacySource);
                }
                document["sources"] = sources;
                var rows = PackContentRow.Build(manager.Packs, Parse(document));
                Assert(rows.Count == 2, "Legacy compatibility created a duplicate or lost a runtime pack.");
                var legacy = rows.Single(row => row.Manifest?.SchemaVersion == 2);
                Assert(legacy.Name == "Legacy fixture mech" && legacy.Version == "0.1.2-preview" &&
                    legacy.Description == "Legacy prepared asset description." && legacy.Author == "Fixture author",
                    "A legacy card lost its installed manifest metadata.");
                Assert(legacy.CanEnableLegacy && legacy.IsEnabled == enabled &&
                    legacy.ReportDetails.StartsWith(enabled ? "Enabled for next launch." : "Disabled for next launch.") &&
                    legacy.ReportDetails.Contains("not reported") && !legacy.ReportDetails.Contains("manifest-unknown-field") &&
                    !legacy.ReportDetails.Contains("Used by the game") && !legacy.ReportDetails.Contains("Not used by the game") &&
                    legacy.RuntimeLabel == legacy.Manifest!.RuntimeLabel,
                    "A legacy card claimed runtime acceptance or lost its launch selection.");
                var runtime = rows.Single(row => row.Manifest?.SchemaVersion == 3);
                Assert(runtime.Name == "Runtime reported name" && runtime.Version == "1.2.3" &&
                    runtime.ReportDetails.StartsWith("Used by the game"), "A schema 3 card stopped using the report.");
                runtimeSource["used"] = false;
                runtimeSource["problems"] = new JsonArray(new JsonObject
                { ["code"] = "manifest-unknown-field", ["severity"] = "error",
                    ["message"] = "A manifest object has an unknown field.", ["file"] = "pack.json" });
                runtime = PackContentRow.Build(manager.Packs, Parse(document)).Single(row => row.Manifest?.SchemaVersion == 3);
                Assert(runtime.ReportDetails.StartsWith("Not used by the game") &&
                    runtime.ReportDetails.Contains("error [manifest-unknown-field]"), "A real schema 3 error was hidden.");
            }
            var unavailable = PackContentRow.Build(manager.Packs, null);
            Assert(unavailable.Single(row => row.Manifest?.SchemaVersion == 2).IsEnabled == enabled &&
                unavailable.Single(row => row.Manifest?.SchemaVersion == 3).ReportDetails.Contains("unknown"),
                "An unavailable report changed pack selection or claimed runtime acceptance.");
        }
        Console.WriteLine("PASS: Mixed schema 2/3 library preserves metadata, selection and runtime errors.");

        var missingFolder = Path.Combine(manager.ModsRoot, "missing-schema");
        Directory.CreateDirectory(missingFolder);
        File.WriteAllText(Path.Combine(missingFolder, "pack.json"), """
            {"game_id":"mw3","id":"missing-schema","name":"Missing schema","version":"1.0.0","files":{}}
            """);
        foreach (var enabled in new[] { false, true })
        {
            manager.RefreshPacks(enabled ? ["missing-schema"] : []);
            var manifest = manager.Packs.Single(pack => pack.Id == "missing-schema");
            Assert(manifest.SchemaVersion == 1 && manifest.IsEnabled == enabled && manager.DiscoveryErrors.Count == 0,
                "Missing schema changed discovery or launch selection compatibility.");
            var document = Example();
            var reported = document["sources"]![0]!.DeepClone();
            reported["id"] = "missing-schema";
            reported["used"] = false;
            reported["problems"] = new JsonArray(new JsonObject
            { ["code"] = "manifest-invalid", ["severity"] = "error",
                ["message"] = "A manifest object is missing a required field.", ["file"] = "pack.json" });
            document["sources"] = new JsonArray(reported);
            var rows = PackContentRow.Build(manager.Packs, Parse(document));
            var row = rows.Single(item => item.Manifest == manifest);
            Assert(rows.Count == manager.Packs.Count && row.CanEnableLegacy &&
                row.ReportDetails.Contains("error [manifest-invalid]") && !row.ReportDetails.Contains("legacy asset packs"),
                "A missing schema_version hid the runtime's genuine manifest-invalid diagnostic.");
        }
        Console.WriteLine("PASS: Missing schema_version retains its runtime error and existing launch selection.");
    }

    private static async Task Lifecycle(string root)
    {
        var running = false;
        var manager = new PackManager(root, entryTicks: new PackEntryTicks(root, gameIsRunning: () => running));
        var calls = 0;
        var refreshed = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        manager.ConfigureContentReport(_ =>
        {
            Interlocked.Increment(ref calls);
            return Task.FromResult(new ContentReportResult(Parse(Example()), ""));
        });
        manager.ContentReportChanged += () => { if (manager.ContentReportState.Report != null) refreshed.TrySetResult(); };
        var archive = Path.Combine(root, "fixture.mw3pack");
        ZipFile.CreateFromDirectory(Path.Combine(PackContractChecks.FindRepositoryRoot(),
            "tests/fixtures/packs/valid/gameplay-only"), archive);
        var pack = manager.InstallPack(archive);
        await refreshed.Task.WaitAsync(TimeSpan.FromSeconds(3));
        Assert(calls == 1, "Install did not refresh exactly once.");

        var document = Example();
        document["sources"]![0]!["id"] = pack.Id;
        document["sources"]![0]!["adds"]!["campaigns"] = new JsonArray(new JsonObject
        { ["name"] = pack.Id + "~chapter", ["title"] = "Reported chapter" });
        document["sources"]![0]!["ticked_for"]!.AsArray().Add("reported-copy");
        manager.ConfigureContentReport(_ => Task.FromResult(new ContentReportResult(Parse(document), "")));
        await manager.RefreshContentReportAsync();
        // A local campaign absent from the document must not influence the available-report path.
        var mod = Path.Combine(manager.EntryTicks.WriteDirectory, "mods", "local-discovery");
        Directory.CreateDirectory(mod);
        File.WriteAllText(Path.Combine(mod, "mod.txt"), "name=Local only\nkind=campaign\n");
        var ticks = manager.ReadEntryTicks(pack);
        Assert(ticks.Any(tick => tick.Entry.Id == pack.Id + "~chapter" && tick.Entry.Name == "Reported chapter") &&
            ticks.Any(tick => tick.Entry.Id == "reported-copy") && ticks.Single(tick => tick.Entry.Id == "ia").IsTicked &&
            ticks.All(tick => tick.Entry.Id != "local-discovery"), "Entry choices were not drawn from the report.");

        var pending = new TaskCompletionSource<ContentReportResult>(TaskCreationOptions.RunContinuationsAsynchronously);
        var started = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var tickRefreshed = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        var pendingCalls = 0;
        manager.ConfigureContentReport(_ =>
        {
            if (Interlocked.Increment(ref pendingCalls) == 2) tickRefreshed.TrySetResult();
            started.TrySetResult(); return pending.Task;
        });
        var refresh = manager.RefreshContentReportAsync();
        await started.Task.WaitAsync(TimeSpan.FromSeconds(3));
        Assert(manager.ContentReportState.Report != null &&
            manager.ReadEntryTicks(pack).Any(tick => tick.Entry.Id == "reported-copy"),
            "A pending refresh discarded the last good report.");
        var watch = Stopwatch.StartNew();
        manager.SetEntryTick(pack, new("ia", "Instant Action"), false);
        Assert(watch.Elapsed < TimeSpan.FromSeconds(1), "A slow report blocked a tick change.");
        await tickRefreshed.Task.WaitAsync(TimeSpan.FromSeconds(3));
        Assert(!File.ReadAllText(Path.Combine(manager.EntryTicks.WriteDirectory, "campaigns/ia/mods.txt"))
            .Contains("mod=" + pack.Id), "Tick writing changed.");
        Assert(manager.ReadEntryTicks(pack).Any(tick => tick.Entry.Id == "reported-copy") &&
            manager.ReadEntryTicks(pack).All(tick => tick.Entry.Id != "local-discovery"),
            "A second pending refresh lost the last good report.");
        manager.SuspendContentReport("Test cancellation.");
        pending.SetResult(new(Parse(document), ""));
        await refresh;
        Assert(manager.ContentReportState.Report == null, "A cancelled stale report replaced current state.");

        manager.ConfigureContentReport(_ => Task.FromResult(new ContentReportResult(null, "Older runtime.")));
        await manager.RefreshContentReportAsync();
        Assert(manager.ContentReportState.Reason == "Older runtime.", "Refresh failed after cancelling a previous one.");
        running = true;
        manager.ConfigureContentReport(_ => throw new Exception("Should never be called while running."));
        await manager.RefreshContentReportAsync();
        Assert(manager.ContentReportState.Reason.Contains("Close the game"), "Running-game refresh was not refused.");
        running = false;
        var uninstallStarted = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        manager.ConfigureContentReport(_ => { uninstallStarted.TrySetResult(); return new TaskCompletionSource<ContentReportResult>().Task; });
        manager.UninstallPack(pack);
        await uninstallStarted.Task.WaitAsync(TimeSpan.FromSeconds(3));
        Assert(!Directory.Exists(pack.DirectoryPath), "A slow report blocked uninstall.");
        manager.SuspendContentReport("Test complete.");

        var failingRoot = Path.Combine(root, "failing-report");
        var failing = new PackManager(failingRoot,
            entryTicks: new PackEntryTicks(failingRoot, gameIsRunning: () => false));
        var failedRefresh = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        failing.ConfigureContentReport(_ => throw new IOException("Injected failure."));
        failing.ContentReportChanged += () =>
        {
            if (failing.ContentReportState.Reason == "The report command failed.") failedRefresh.TrySetResult();
        };
        var installed = failing.InstallPack(archive);
        await failedRefresh.Task.WaitAsync(TimeSpan.FromSeconds(3));
        Assert(Directory.Exists(installed.DirectoryPath) && failing.Packs.Count == 1,
            "A failing report broke installation or listing.");
        failing.SetEntryTick(installed, new("ia", "Instant Action"), false);
        failing.UninstallPack(installed);
        Assert(failing.Packs.Count == 0, "A failing report broke uninstall.");
        failing.SuspendContentReport("Test complete.");
    }

    private static IEnumerable<T> Descendants<T>(DependencyObject parent) where T : DependencyObject
    {
        for (var index = 0; index < VisualTreeHelper.GetChildrenCount(parent); index++)
        {
            var child = VisualTreeHelper.GetChild(parent, index);
            if (child is T match) yield return match;
            foreach (var descendant in Descendants<T>(child)) yield return descendant;
        }
    }

    private static void Window(string root)
    {
        Exception failure = null;
        var thread = new Thread(() =>
        {
            var app = new App(false); app.InitializeComponent();
            var window = new MainWindow(root) { ShowInTaskbar = false, ShowActivated = false };
            var flags = BindingFlags.Instance | BindingFlags.NonPublic;
            // Opening the real surface needs no startup discovery, media, runtime or network.
            var loaded = typeof(MainWindow).GetMethod("MainWindow_Loaded", flags)!;
            window.Loaded -= loaded.CreateDelegate<RoutedEventHandler>(window);
            var manager = (PackManager)typeof(MainWindow).GetField("_packMgr", flags)!.GetValue(window)!;
            typeof(PackEntryTicks).GetField("gameIsRunning", flags)!.SetValue(manager.EntryTicks,
                (Func<bool>)(() => false));
            manager.Packs.Add(new PackManifest
            {
                Id = "example-both",
                Name = "Fixture",
                SchemaVersion = 3,
                Gameplay = new PackGameplay { Root = "mod" },
                Provides = new PackProvides { Mechs = ["must_not_display"] }
            });
            var document = Example(); document["sources"]![0]!["used"] = false;
            manager.ConfigureContentReport(_ => Task.FromResult(new ContentReportResult(Parse(document), "")));
            window.Loaded += async (_, _) =>
            {
                try
                {
                    ((UIElement)window.FindName("ViewPlay")).Visibility = Visibility.Collapsed;
                    ((UIElement)window.FindName("ViewMods")).Visibility = Visibility.Visible;
                    await manager.RefreshContentReportAsync();
                    await Dispatcher.Yield(DispatcherPriority.ApplicationIdle);
                    var list = (ListView)window.FindName("ListPacks");
                    VirtualizingPanel.SetIsVirtualizing(list, false);
                    window.UpdateLayout();
                    var rows = list.Items.Cast<PackContentRow>().ToArray();
                    Assert(rows.Length == 3 && rows[2].Category.Contains("Player's own") && !rows[2].CanManage,
                        "Player mod was not presented read-only.");
                    Assert(rows[1].Manifest == null && rows[1].ReportDetails.Contains("visual-target-unknown"),
                        "Source rejected by launcher discovery disappeared.");
                    var text = string.Join("\n", Descendants<TextBlock>(list).Select(block => block.Text));
                    Assert(text.Contains("Not used by the game") && text.Contains("NOT USED") &&
                        text.Contains("error [visual-target-unknown]") && !text.Contains("must_not_display"),
                        "Mods & Packs did not render report flags/problems instead of provides.");
                    var player = Descendants<ListViewItem>(list).Single(item => ((PackContentRow)item.DataContext).Category.Contains("Player's own"));
                    Assert(Descendants<Button>(player).All(button => !button.IsEnabled || button.Visibility != Visibility.Visible),
                        "Player mod has an enabled mutation action.");

                    document["sources"]![0]!["used"] = true;
                    document["sources"]![0]!["adds"]!["campaigns"] = new JsonArray(new JsonObject
                    { ["name"] = "example-both~chapter", ["title"] = "Chapter from report" });
                    await manager.RefreshContentReportAsync();
                    var entriesWindow = new PackEntriesWindow(manager, manager.Packs[0]) { Owner = window, ShowActivated = false };
                    try
                    {
                        entriesWindow.Show();
                        await Dispatcher.Yield(DispatcherPriority.ApplicationIdle);
                        entriesWindow.UpdateLayout();
                        var chapter = Descendants<CheckBox>(entriesWindow).Single(box => (string)box.ToolTip == "example-both~chapter");
                        Assert((string)chapter.Content == "Chapter from report", "Entry dialog did not show a reported campaign.");
                        chapter.IsChecked = true;
                        document["sources"]![0]!["ticked_for"]!.AsArray().Add("example-both~chapter");
                        chapter.RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));
                        await Dispatcher.Yield(DispatcherPriority.ApplicationIdle);
                        Assert(File.ReadAllText(Path.Combine(manager.EntryTicks.WriteDirectory,
                            "campaigns/example-both~chapter/mods.txt")) == "mod=example-both\n", "Reported entry did not use contract 2 tick writing.");
                    }
                    finally { entriesWindow.Close(); }

                    manager.ConfigureContentReport(_ => Task.FromResult(new ContentReportResult(null, "The report command timed out.")));
                    await manager.RefreshContentReportAsync();
                    await Dispatcher.Yield(DispatcherPriority.ApplicationIdle);
                    Assert(((TextBlock)window.FindName("TxtContentReportStatus")).Text.Contains("not available: The report command timed out") &&
                        list.Items.Count == 1, "An unavailable report hid installed packs or its reason.");

                    var started = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
                    manager.ConfigureContentReport(token =>
                    {
                        started.TrySetResult();
                        return Task.Delay(Timeout.Infinite, token).ContinueWith(_ => new ContentReportResult(Parse(document), ""));
                    });
                    var activeRefresh = manager.RefreshContentReportAsync();
                    await started.Task;
                    var preparing = typeof(MainWindow).GetMethod("SetLaunchPreparing", flags)!;
                    preparing.Invoke(window, [true]);
                    await activeRefresh;
                    Assert(manager.ContentReportState.Report == null && manager.ContentReportState.Reason.Contains("Close the game"),
                        "Launch preparation did not cancel the active report.");
                    preparing.Invoke(window, [false]);
                    await VisualsControls(window, manager, document);
                    await LegacySelectionControls(window, manager);
                    Console.WriteLine("PASS: Mods & Packs opened using only a temporary library and injected report.");
                }
                catch (Exception error) { failure = error; }
                finally { window.Close(); }
            };
            app.Run(window);
        });
        thread.SetApartmentState(ApartmentState.STA); thread.Start(); thread.Join();
        if (failure != null) throw new Exception("Content report window failed.", failure);
    }

    private static async Task LegacySelectionControls(MainWindow window, PackManager manager)
    {
        manager.Packs.Clear();
        manager.Packs.Add(new PackManifest { Id = "legacy-selection", Name = "Legacy selection", SchemaVersion = 2, IsEnabled = false });
        manager.ConfigureContentReport(_ => Task.FromResult(new ContentReportResult(null, "Fixture report unavailable.")));
        await manager.RefreshContentReportAsync();
        await Dispatcher.Yield(DispatcherPriority.ApplicationIdle);
        window.UpdateLayout();
        var list = (ListView)window.FindName("ListPacks");
        var pending = new TaskCompletionSource<ContentReportResult>(TaskCreationOptions.RunContinuationsAsynchronously);
        var started = new TaskCompletionSource(TaskCreationOptions.RunContinuationsAsynchronously);
        manager.ConfigureContentReport(_ => { started.TrySetResult(); return pending.Task; });
        try
        {
            foreach (var enabled in new[] { true, false })
            {
                var checkbox = Descendants<CheckBox>(list).Single(box => box.Visibility == Visibility.Visible);
                checkbox.IsChecked = enabled;
                checkbox.RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));
                await started.Task.WaitAsync(TimeSpan.FromSeconds(3));
                await Dispatcher.Yield(DispatcherPriority.ApplicationIdle);
                var selection = enabled ? "Enabled for next launch." : "Disabled for next launch.";
                Assert(!pending.Task.IsCompleted && manager.Packs[0].IsEnabled == enabled &&
                    Descendants<TextBlock>(list).Any(block => block.Text.StartsWith(selection)),
                    "Legacy selection text stayed stale while the runtime report was pending: " + selection);
            }
        }
        finally
        {
            pending.TrySetResult(new ContentReportResult(null, "Fixture report completed."));
            manager.SuspendContentReport("Fixture finished.");
        }
        Console.WriteLine("PASS: Legacy checkbox updates the displayed selection before the async report completes.");
    }

    private static async Task VisualsControls(MainWindow window, PackManager manager,
        JsonObject document)
    {
        var flags = BindingFlags.Instance | BindingFlags.NonPublic;
        var running = false;
        typeof(PackEntryTicks).GetField("gameIsRunning", flags)!.SetValue(manager.EntryTicks,
            (Func<bool>)(() => running));
        var root = Path.GetDirectoryName(manager.ModsRoot)!;
        manager.Packs.Clear();
        var first = manager.InstallPack(PackVisualsListChecks.Archive(root, "first"));
        var second = manager.InstallPack(PackVisualsListChecks.Archive(root, "second"));
        manager.InstallPack(PackVisualsListChecks.Archive(root, "gameplay", gameplay: true,
            visuals: false));
        document["problems"] = new JsonArray(
            new JsonObject { ["code"] = "pack-visuals-unknown", ["severity"] = "warning",
                ["message"] = "An unknown visual pack was selected.", ["file"] = "visuals.txt",
                    ["line"] = 3 },
            new JsonObject { ["code"] = "pack-visuals-line-invalid", ["severity"] = "warning",
                ["message"] = "A selection line is invalid.", ["file"] = "visuals.txt",
                    ["line"] = 4 });
        manager.ConfigureContentReport(_ => Task.FromResult(new ContentReportResult(Parse(
            document), "")));
        await manager.RefreshContentReportAsync();
        await Dispatcher.Yield(DispatcherPriority.ApplicationIdle);
        window.UpdateLayout();
        var list = (ListView)window.FindName("ListPacks");
        var status = (TextBlock)window.FindName("TxtContentReportStatus");
        Assert(status.Text.Contains("pack-visuals-unknown") && status.Text.Contains(
            "pack-visuals-line-invalid") &&
            status.Text.Contains("visuals.txt") && status.Text.Contains("line 3")
                && status.Text.Contains("line 4"),
            "Visuals report warnings did not reach the visible report status.");
        Assert(list.Items.Cast<PackContentRow>().Where(row => row.Manifest?.HasVisuals == true)
            .Select(row => row.Manifest!.Id).SequenceEqual(new[] { "first", "second" }),
            "Displayed visuals did not follow file priority.");
        var toggles = Descendants<CheckBox>(list).Where(
            box => box.Visibility == Visibility.Visible &&
            box.Content as string == "Visuals").ToArray();
        Assert(toggles.Length == 2 && toggles.All(box => box.IsChecked == true),
            "Visual-only packs lack their enabled whole-pack controls, or gameplay-only " +
            "pack has a visuals toggle.");
        var visualRow = Descendants<ListViewItem>(list).Single(item =>
            ((PackContentRow)item.DataContext).Manifest?.Id == "first");
        Assert(Descendants<Button>(visualRow).All(
            button => button.Content as string != "Gameplay entries..." ||
            button.Visibility != Visibility.Visible),
                "Visual-only pack has a gameplay ticks control.");
        var toggle = toggles.Single(box => ReferenceEquals(box.Tag, first));
        toggle.IsChecked = false;
        toggle.RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));
        await Dispatcher.Yield(DispatcherPriority.ApplicationIdle);
        window.UpdateLayout();
        Assert(File.ReadAllText(manager.Visuals.FilePath) == "pack=second\n",
            "Visuals UI toggle did not persist off.");
        toggle = Descendants<CheckBox>(list).Single(box => box.Content as string == "Visuals"
            && ReferenceEquals(box.Tag, first));
        running = true;
        toggle.IsChecked = true;
        toggle.RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));
        await Dispatcher.Yield(DispatcherPriority.ApplicationIdle);
        window.UpdateLayout();
        Assert(File.ReadAllText(manager.Visuals.FilePath) == "pack=second\n"
            && status.Text.Contains("Close the game"),
            "Visuals UI did not preserve selection and show the running-game refusal.");
        Assert(Descendants<CheckBox>(list).Single(box => box.Content as string == "Visuals" &&
            ReferenceEquals(box.Tag, first)).IsChecked == false,
                "Refused checkbox was not restored from the file.");
        running = false;
        toggle = Descendants<CheckBox>(list).Single(box => box.Content as string == "Visuals"
            && ReferenceEquals(box.Tag, first));
        toggle.IsChecked = true;
        toggle.RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));
        await Dispatcher.Yield(DispatcherPriority.ApplicationIdle);
        window.UpdateLayout();
        // Re-enabling appends after second; the existing buttons edit that file priority.
        var up = Descendants<Button>(list).Single(button => ReferenceEquals(button.Tag, first) &&
            button.ToolTip as string == "Move Up in Priority (Load First)");
        up.RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));
        await Dispatcher.Yield(DispatcherPriority.ApplicationIdle);
        window.UpdateLayout();
        Assert(File.ReadAllText(manager.Visuals.FilePath) == "pack=first\npack=second\n" &&
            list.Items.Cast<PackContentRow>().Where(row => row.Manifest?.HasVisuals == true)
                .Select(row => row.Manifest!.Id).SequenceEqual(new[] { "first", "second" }),
            "Priority UI did not write the same order it displays.");

        var down = Descendants<Button>(list).Single(button => ReferenceEquals(button.Tag, first) &&
            button.ToolTip as string == "Move Down in Priority");
        down.RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));
        await Dispatcher.Yield(DispatcherPriority.ApplicationIdle);
        window.UpdateLayout();
        Assert(File.ReadAllText(manager.Visuals.FilePath) == "pack=second\npack=first\n" &&
            manager.Packs.Take(2).SequenceEqual(new[] { second, first }),
            "Move-down UI did not persist and display its priority.");

        running = true;
        up = Descendants<Button>(list).Single(button => ReferenceEquals(button.Tag, first) &&
            button.ToolTip as string == "Move Up in Priority (Load First)");
        up.RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));
        await Dispatcher.Yield(DispatcherPriority.ApplicationIdle);
        window.UpdateLayout();
        Assert(File.ReadAllText(manager.Visuals.FilePath) == "pack=second\npack=first\n" &&
            manager.Packs.Take(2).SequenceEqual(new[] { second, first }) &&
            status.Text.Contains("Close the game"),
            "Refused priority UI changed the order or omitted the recovery instruction.");
        running = false;

        manager.SetVisualsEnabled(first, false);
        manager.SetVisualsEnabled(second, false);
        manager.SuspendContentReport("Dashboard local tick fixture.");
        typeof(MainWindow).GetMethod("UpdateSummaryDisplay", flags)!.Invoke(window, null);
        Assert(((TextBlock)window.FindName("TxtSummaryPacks")).Text == "1 of 3 Packs Active",
            "Dashboard counted disabled visual-only packs as active.");

        manager.ConfigureContentReport(_ => new TaskCompletionSource<ContentReportResult>().Task);
        Exception dialogFailure = null;
        var editedDialog = false;
        var editDialog = window.Dispatcher.InvokeAsync(() =>
        {
            var dialog = Application.Current.Windows.OfType<PackEntriesWindow>().Single();
            try
            {
                dialog.UpdateLayout();
                var ticked = Descendants<CheckBox>(dialog).Where(box => box.IsChecked == true)
                    .ToArray();
                Assert(ticked.Length > 0, "Gameplay entries dialog had no ticked defaults.");
                foreach (var checkbox in ticked)
                {
                    checkbox.IsChecked = false;
                    checkbox.RaiseEvent(new RoutedEventArgs(ButtonBase.ClickEvent));
                }
                editedDialog = true;
            }
            catch (Exception error) { dialogFailure = error; }
            finally { dialog.Close(); }
        }, DispatcherPriority.ApplicationIdle);
        var gameplay = manager.Packs.Single(pack => pack.Id == "gameplay");
        typeof(MainWindow).GetMethod("BtnPackEntries_Click", flags)!.Invoke(window,
            [new Button { Tag = gameplay }, new RoutedEventArgs()]);
        await editDialog.Task;
        if (dialogFailure != null) throw dialogFailure;
        Assert(editedDialog && !manager.IsPackActive(gameplay) &&
            ((TextBlock)window.FindName("TxtSummaryPacks")).Text == "0 of 3 Packs Active",
            "Dashboard did not refresh after gameplay entries dialog closed.");

        manager.InstallPack(PackVisualsListChecks.Archive(root, "rollback",
            gameplay: true, visuals: false));
        var updated = manager.InstallPack(PackVisualsListChecks.Archive(root, "rollback",
            "2.0.0", gameplay: true));
        await Dispatcher.Yield(DispatcherPriority.ApplicationIdle);
        manager.ConfigureContentReport(_ => new TaskCompletionSource<ContentReportResult>().Task);
        typeof(MainWindow).GetMethod("RollbackPackAndRefresh", flags)!.Invoke(window, [updated]);
        // No dispatcher yield: the row snapshot must change before a report can complete.
        var restoredRow = list.Items.Cast<PackContentRow>().Single(row =>
            row.Manifest?.Id == "rollback");
        Assert(restoredRow.Manifest?.HasVisuals == false,
            "Rollback kept the old row while awaiting the content report.");
        typeof(MainWindow).GetMethod("UninstallPackAndRefresh", flags)!.Invoke(window, [first]);
        Assert(!list.Items.Cast<PackContentRow>().Any(row => row.Manifest?.Id == "first"),
            "Uninstall kept the removed row while awaiting the content report.");
        manager.SuspendContentReport("Test complete.");
        Console.WriteLine(
            "PASS: visuals toggle, priority, refusal and report warnings rendered in Mods & " +
            "Packs.");
    }

    public static async Task Run(bool openWindow = true)
    {
        Documents();
        var temporary = Directory.CreateTempSubdirectory("MW3ContentReport-");
        var failures = new List<Exception>();
        async Task Check(Func<Task> check)
        {
            try { await check(); }
            catch (Exception error) { failures.Add(error); Console.WriteLine("FAIL: " + error.Message); }
        }
        try
        {
            MixedPackLibrary(Path.Combine(temporary.FullName, "mixed"));
            await Check(() => FollowUpRegressions(Path.Combine(temporary.FullName, "follow-up")));
            await Check(() => Processes(temporary.FullName));
            var lifecycle = Path.Combine(temporary.FullName, "lifecycle"); Directory.CreateDirectory(lifecycle);
            await Check(() => Lifecycle(lifecycle));
            if (openWindow) Window(Path.Combine(temporary.FullName, "window"));
        }
        finally { temporary.Delete(recursive: true); }
        if (failures.Count > 0) throw new AggregateException("Content report regressions failed.", failures);
        Console.WriteLine("Content report checks passed.");
    }
}
