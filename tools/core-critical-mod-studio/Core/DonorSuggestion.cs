using System.IO;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// Which installed MW3 mech an import would move most like, and which ones it can't move like.
/// </summary>
/// <param name="Name">The suggested mech; null when none can be suggested.</param>
/// <param name="Explanation">The line that the window shows below the list.</param>
/// <param name="NeedsDirection">True when the person must first say which way the model
/// faces.</param>
/// <param name="Refusals">The reason for every mech that can't be used yet.</param>
public sealed record DonorSuggestion(
    string? Name, string Explanation, bool NeedsDirection,
    IReadOnlyDictionary<string, string> Refusals)
{
    private const string MeasurementsName = "mw3-mech-proportions.json";

    /// <summary>Adds what was found out to the mechs in the list.</summary>
    public IReadOnlyList<Mw3MotionDonor> Mark(IReadOnlyList<Mw3MotionDonor> mechs) => mechs
        .Select(mech => mech with
        {
            IsSuggested = mech.Name == Name,
            Refusal = Refusals.GetValueOrDefault(mech.Name)
        })
        .ToList();

    /// <summary>
    /// Compares the import with every installed mech. The first time, all of them are read from
    /// the game. Their proportions are then kept beside Studio's settings, for every project.
    /// </summary>
    internal static async Task<DonorSuggestion> FindAsync(
        MechProject project,
        BridgeClient bridge,
        ModStudioSettings settings,
        string? modelFaces,
        IReadOnlyList<Mw3MotionDonor> installedMechs,
        CancellationToken cancellation)
    {
        DonorImportFeature.RequireEnabled();
        if (project.Fit?["donor_import"] is not JsonObject donorImport)
            throw new InvalidOperationException("Import a donor model first.");
        // Nothing of this belongs in the project, so the tool works in a folder of its own.
        string work = Path.Combine(
            Path.GetTempPath(), "StudioSuggest-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(work);
        try
        {
            var request = new JsonObject
            {
                ["version"] = 1,
                ["import"] = DonorFitFlow.ResolveReference(project, donorImport, "imported model"),
                ["source_basis"] = modelFaces is null
                    ? null
                    : DonorFitFlow.DescribeDirection(project, modelFaces),
                ["motion_donors"] = new JsonArray(
                    installedMechs.Select(mech => (JsonNode)mech.Name).ToArray()),
                ["measurements"] = Path.Combine(
                    Path.GetDirectoryName(settings.FilePath)!, MeasurementsName)
            };
            string requestPath = Path.Combine(work, "request.json");
            await File.WriteAllTextAsync(requestPath, request.ToJsonString(), cancellation);
            var result = await bridge.SuggestDonorAsync(requestPath, cancellation);
            return Read(result);
        }
        finally { await DonorImportFlow.RemoveOwnedRequestAsync(work); }
    }

    private static DonorSuggestion Read(JsonObject result)
    {
        var refusals = result["refusals"]!.AsArray().ToDictionary(
            refusal => refusal!["name"]!.GetValue<string>(),
            refusal => refusal!["reason"]!.GetValue<string>());
        if (result["problem"] is JsonObject problem)
        {
            bool needsDirection = problem["context"]!.GetValue<string>() == "basis";
            string explanation = needsDirection
                ? "Choose which way the model faces to see which MW3 mech suits it best."
                : "No suggestion: " + problem["message"]!.GetValue<string>();
            return new DonorSuggestion(null, explanation, needsDirection, refusals);
        }
        string name = result["ranking"]![0]!["name"]!.GetValue<string>();
        string bend = result["reverse_knees"]!.GetValue<bool>() ? "backwards" : "forwards";
        return new DonorSuggestion(
            name,
            $"Suggested: {BoneNames.Capitalise(name)}. Its knees bend {bend} like your model's, "
            + "and its legs and body are the closest in proportion.",
            NeedsDirection: false, refusals);
    }
}
