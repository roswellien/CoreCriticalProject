using System.Diagnostics;
using System.IO;
using System.Numerics;
using System.Text;
using System.Text.Json.Nodes;
using CoreCriticalModStudio.Core;
using MW3RemasterLauncher.Core;

/// <summary>
/// An authored game folder, MW3 mech and imported model. The fitter that runs on them is the real
/// one; only reading the mech out of a real game is replaced by copying the authored mech.
/// </summary>
internal sealed class DonorFitFixture
{
    public const string MotionDonor = "bastion";

    private readonly string authored;
    private readonly ModStudioLayout layout;

    public string StockRoot { get; }
    public string ToolsFolder { get; }

    private DonorFitFixture(string root, ModStudioLayout layout)
    {
        this.layout = layout;
        authored = Path.Combine(root, "authored");
        StockRoot = Path.Combine(root, "game");
        ToolsFolder = Path.GetDirectoryName(layout.BridgePath)!;
    }

    public static async Task<DonorFitFixture> CreateAsync(string root, ModStudioLayout layout)
    {
        var fixture = new DonorFitFixture(root, layout);
        string script = Path.Combine(fixture.ToolsFolder, "tests", "authored_donor_fit.py");
        var start = new ProcessStartInfo(layout.PythonExecutable)
        {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardError = true
        };
        foreach (string argument in new[] { "-B", script, fixture.authored })
            start.ArgumentList.Add(argument);
        using var process = Process.Start(start)!;
        string errors = await process.StandardError.ReadToEndAsync();
        await process.WaitForExitAsync();
        if (process.ExitCode != 0)
            throw new Exception("The authored donor was not written: " + errors);

        Directory.CreateDirectory(Path.Combine(fixture.StockRoot, "zbd"));
        File.WriteAllBytes(fixture.ReaderPath, AuthorReader(
            (MotionDonor, true), ("straight", false), ("elemental", false)));
        return fixture;
    }

    public string ReaderPath => Path.Combine(StockRoot, "zbd", "reader.zbd");

    /// <summary>A pending project that holds the authored import and its far-away model.</summary>
    public MechProject CreateProject(string folder)
    {
        var project = MechProject.CreatePending(folder, "authoredmech", layout.InstallRoot);
        string import = Path.Combine(folder, "donor", "import-001");
        CopyFolder(Path.Combine(authored, "donor"), import);
        // With a hand-made far-away model the fit needs no Blender.
        string distanceModel = Path.Combine(folder, "authored-lod1.json");
        File.Copy(Path.Combine(authored, "authored-lod1.json"), distanceModel);
        project.Fit!["donor_import"] = Reference("donor/import-001/donor-import.json",
            Path.Combine(import, "donor-import.json"));
        project.Fit["authored_lod1"] = Reference("authored-lod1.json", distanceModel);
        project.Save();
        return MechProject.Open(folder, layout.InstallRoot);
    }

    /// <summary>
    /// A bridge that runs the real tools, except that it copies the authored MW3 mech.
    /// </summary>
    public BridgeClient CreateBridge(
        Func<string, CancellationToken, Task>? beforeFit = null, string? toolsFolder = null)
    {
        var client = new ContentToolClient(layout.PythonExecutable);
        string bridge = toolsFolder is null ? layout.BridgePath
            : Path.Combine(toolsFolder, "studio_bridge.py");
        return new BridgeClient(bridge, async (arguments, timeout, cancellation) =>
        {
            string operation = arguments[3];
            if (operation == "mw3-read-controller")
            {
                var request = JsonNode.Parse(File.ReadAllText(arguments[5]))!;
                CopyMotionDonor(request["output"]!.GetValue<string>());
                return new JsonObject { ["ok"] = true };
            }
            if (operation == "donor-suggest")
                return Suggest(JsonNode.Parse(File.ReadAllText(arguments[5]))!);
            if (operation == "donor-fit" && beforeFit is not null)
                await beforeFit(arguments[5], cancellation);
            var answer = await client.RunAsync(
                arguments, cancellation, timeout, DonorImportFeature.ChildEnvironment);
            if (operation == "donor-fit" && StepRates is { } rates)
                WriteStepRates(answer["report"]!.GetValue<string>(), rates);
            return answer;
        }, () => new LauncherInputs(
            new LauncherSettings(), StockRoot, Path.Combine(StockRoot, "unused.exe")));
    }

    /// <summary>The authored MW3 mech, and how far the fitter says it reaches.</summary>
    public (JsonObject Controller, JsonObject Stand, Vector3 Minimum, Vector3 Maximum)
        ReadStandingMech()
    {
        JsonObject Read(params string[] parts) =>
            JsonNode.Parse(File.ReadAllText(Path.Combine([authored, .. parts])))!.AsObject();
        Vector3 Point(JsonNode? node) => new(
            node![0]!.GetValue<float>(), node[1]!.GetValue<float>(), node[2]!.GetValue<float>());
        var extents = Read("standing.json");
        return (Read("stock", "controller-0.json"), Read("stock", "stand.json"),
            Point(extents["minimum"]), Point(extents["maximum"]));
    }

    /// <summary>
    /// The authored mech has no engine, so the real fitter can't accept its movements. When
    /// this is set, its run says that they were accepted with these step rates.
    /// </summary>
    public DonorStepRates? StepRates { get; set; }

    private static void WriteStepRates(string reportPath, DonorStepRates rates)
    {
        static JsonObject Movement(double rate) =>
            new() { ["visual"] = new JsonObject { ["cadence_factor"] = rate } };
        string gaitPath = Path.Combine(Path.GetDirectoryName(reportPath)!, "gaits", "gait-report.json");
        File.WriteAllText(gaitPath, new JsonObject
        {
            ["accepted"] = true,
            ["movements"] = new JsonObject
            {
                ["walk"] = Movement(rates.Walking), ["run"] = Movement(rates.Running)
            }
        }.ToJsonString());
        var report = JsonNode.Parse(File.ReadAllText(reportPath))!;
        var record = Reference("gaits/gait-report.json", gaitPath);
        record["bytes"] = new FileInfo(gaitPath).Length;
        report["gaits"] = record;
        File.WriteAllText(reportPath, report.ToJsonString());
    }

    /// <summary>The last question for a suggestion.</summary>
    public JsonNode? SuggestionRequest { get; private set; }

    /// <summary>When set, the model's direction must be chosen before anything is suggested.</summary>
    public bool DirectionIsUnknown { get; set; }

    /// <summary>The mech that an import can't move like yet.</summary>
    public string RefusedMech { get; set; } = "straight";

    // How mechs are compared is checked in Python. Here only the window's part matters.
    private JsonObject Suggest(JsonNode request)
    {
        SuggestionRequest = request;
        var answer = new JsonObject
        {
            ["ok"] = true, ["reverse_knees"] = true, ["problem"] = null,
            ["ranking"] = new JsonArray(
                new JsonObject { ["name"] = MotionDonor, ["difference"] = 0.03 }),
            ["refusals"] = new JsonArray(
                new JsonObject { ["name"] = RefusedMech, ["reason"] = "An authored reason." })
        };
        string? problem = null;
        if (RefusedMech == MotionDonor) problem = "refused";
        else if (DirectionIsUnknown && request["source_basis"] is null) problem = "basis";
        if (problem is not null)
        {
            answer["ranking"] = new JsonArray();
            answer["problem"] = new JsonObject
            {
                ["context"] = problem, ["message"] = "An authored problem."
            };
        }
        return answer;
    }

    private void CopyMotionDonor(string output)
    {
        CopyFolder(Path.Combine(authored, "stock"), output);
        string summaryPath = Path.Combine(output, "stock-summary.json");
        var summary = JsonNode.Parse(File.ReadAllText(summaryPath))!.AsObject();
        var reader = new JsonObject
        {
            ["path"] = "zbd/reader.zbd",
            ["sha256"] = DonorRunFiles.HashFile(ReaderPath),
            ["bytes"] = new FileInfo(ReaderPath).Length
        };
        summary["containers"] = new JsonObject { ["reader"] = reader };
        File.WriteAllText(summaryPath, summary.ToJsonString());
    }

    private static JsonObject Reference(string relativePath, string file) => new()
    {
        ["path"] = relativePath, ["sha256"] = DonorRunFiles.HashFile(file)
    };

    public static void CopyFolder(string source, string target)
    {
        Directory.CreateDirectory(target);
        foreach (string folder in Directory.GetDirectories(
            source, "*", SearchOption.AllDirectories))
            Directory.CreateDirectory(Path.Combine(target, Path.GetRelativePath(source, folder)));
        foreach (string file in Directory.GetFiles(source, "*", SearchOption.AllDirectories))
            File.Copy(file, Path.Combine(target, Path.GetRelativePath(source, file)));
    }

    /// <summary>
    /// The smallest reader.zbd with these mech definitions: the files, then a table of 148-byte
    /// entries (offset, length, 64-byte name and 76 unused bytes), then a version and a count.
    /// </summary>
    private static byte[] AuthorReader(params (string Name, bool ReverseKnees)[] mechs)
    {
        using var stream = new MemoryStream();
        using var writer = new BinaryWriter(stream, Encoding.ASCII);
        var places = new List<(string Name, int Offset, int Length)>();
        foreach (var (name, reverseKnees) in mechs)
        {
            int offset = (int)stream.Position;
            WriteText(writer, "chicken");
            writer.Write(4);
            writer.Write(2);
            WriteText(writer, reverseKnees ? "true" : "false");
            places.Add(($"dfn_{name}.zrd", offset, (int)stream.Position - offset));
        }
        foreach (var (name, offset, length) in places)
        {
            writer.Write(offset);
            writer.Write(length);
            writer.Write(Encoding.ASCII.GetBytes(name.PadRight(64, '\0')));
            writer.Write(new byte[76]);
        }
        writer.Write(1);
        writer.Write(mechs.Length);
        return stream.ToArray();
    }

    private static void WriteText(BinaryWriter writer, string text)
    {
        const int textKind = 3;
        writer.Write(textKind);
        writer.Write(text.Length);
        writer.Write(Encoding.ASCII.GetBytes(text));
    }
}
