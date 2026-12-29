using System.Diagnostics;
using System.IO;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace MW3RemasterLauncher.Core;

public sealed record ContentReportProcessResult(int ExitCode, string Document);
public sealed record ContentReportResult(ContentReport? Report, string Reason)
{
    public string Status => Report == null
        ? "The game's content report is not available: " + Reason
        : "Content reported by the game (runtime " + Report.RuntimeVersion + ")." +
            (Reason.Length == 0 ? "" : " " + Reason);
}

/// <summary>Contract 3 document. Validation happens before any field reaches the interface.</summary>
public sealed class ContentReport
{
    public JsonElement Document { get; }
    public string RuntimeVersion => Document.GetProperty("runtime_version").GetString()!;
    public IReadOnlyList<ContentSource> Sources => Document.GetProperty("sources").EnumerateArray()
        .Select(source => new ContentSource(source)).ToArray();

    private ContentReport(JsonElement document) { Document = document.Clone(); }

    public static ContentReport Parse(string document)
    {
        using var parsed = JsonDocument.Parse(document);
        var root = parsed.RootElement;
        if (root.ValueKind != JsonValueKind.Object ||
            !root.TryGetProperty("report_version", out var version) ||
            version.ValueKind != JsonValueKind.String ||
            !version.GetString()!.StartsWith("1.", StringComparison.Ordinal))
            throw new InvalidDataException("Unsupported content report major version.");

        using var stream = typeof(ContentReport).Assembly.GetManifestResourceStream(
            "MW3RemasterLauncher.Core.content-report-v1.schema.json")
            ?? throw new InvalidDataException("The content report schema is missing.");
        using var schema = JsonDocument.Parse(stream);
        var violations = JsonSchemaSubset.FindViolations(root, schema.RootElement);
        if (violations.Any(violation => violation.Keyword == "additionalProperties"))
            throw new InvalidDataException("The report contains an unknown field (additionalProperties).");
        if (violations.Count != 0)
            // Field names and values are untrusted, and may themselves contain private paths.
            throw new InvalidDataException("The document does not match content report 1.x (" +
                violations[0].Keyword + ").");
        CheckDisplaySafety(root);
        return new ContentReport(root);
    }

    private static void CheckDisplaySafety(JsonElement value, bool isLocation = false)
    {
        // Keep string safety in step with content_report.cpp display_safe_text.
        if (value.ValueKind == JsonValueKind.Object)
        {
            var names = new HashSet<string>(StringComparer.Ordinal);
            foreach (var property in value.EnumerateObject())
            {
                if (!names.Add(property.Name)) throw new InvalidDataException("Repeated report field.");
                if (property.Name == "file")
                {
                    // Pack paths allow punctuation that the free-text path detector rejects.
                    if (!PackCheck.PathIsSafe(property.Value.GetString()!))
                        throw new InvalidDataException("The report contains an unsafe file path.");
                }
                else CheckDisplaySafety(property.Value, property.Name == "location");
            }
        }
        else if (value.ValueKind == JsonValueKind.Array)
        {
            foreach (var item in value.EnumerateArray()) CheckDisplaySafety(item);
        }
        else if (value.ValueKind == JsonValueKind.String && !isLocation)
        {
            var text = value.GetString()!;
            if (text.Any(char.IsControl))
                throw new InvalidDataException("The report contains a control character outside location.");
            // Letters are spelled out because RegexOptions.IgnoreCase follows the player's
            // language: it can also match letters such as the Turkish dotless i, which the
            // runtime cannot predict when it leaves unsafe text out of the report.
            if (Path.IsPathRooted(text) || Regex.IsMatch(text,
                @"[a-zA-Z]:[\\/]|\\\\|[fF][iI][lL][eE]:[\\/]+|(?<![a-zA-Z0-9_:/\\-])/\S"))
                throw new InvalidDataException("The report contains an absolute path outside location.");
        }
    }

    public string ProblemsText => string.Join("\n", Document.GetProperty("problems")
        .EnumerateArray().Select(ProblemText));

    internal static string ProblemText(JsonElement problem)
    {
        var text = problem.GetProperty("severity").GetString() + " [" +
            problem.GetProperty("code").GetString() + "]: " + problem.GetProperty("message").GetString();
        if (problem.TryGetProperty("file", out var file)) text += " (" + file.GetString() + ")";
        if (problem.TryGetProperty("line", out var line)) text += " line " + line.GetRawText();
        return text;
    }

    public IReadOnlyList<PackCampaignEntry> Entries()
    {
        var entries = new Dictionary<string, PackCampaignEntry>(StringComparer.OrdinalIgnoreCase)
        {
            ["mw3"] = new("mw3", "MechWarrior 3"),
            ["ia"] = new("ia", "Instant Action"),
            ["mp"] = new("mp", "Multiplayer")
        };
        var namedEntries = new HashSet<string>(entries.Keys, StringComparer.OrdinalIgnoreCase);
        foreach (var source in Sources)
        {
            foreach (var entry in source.TickedFor) entries.TryAdd(entry, new(entry, entry));
            if (!source.Used || !source.Document.GetProperty("adds").TryGetProperty("campaigns", out var campaigns))
                continue;
            foreach (var campaign in campaigns.EnumerateArray())
            {
                if (campaign.TryGetProperty("used", out var used) && !used.GetBoolean()) continue;
                var name = campaign.GetProperty("name").GetString()!;
                if (!source.OwnsCampaignEntry(name)) continue;
                // The report supplies the exact tick-folder ID, including whole-mod campaigns.
                var title = name;
                if (campaign.TryGetProperty("title", out var titleValue) && titleValue.GetString()!.Length > 0)
                    title = titleValue.GetString()!;
                // Built-in names are fixed. Preserve the first spelling and label when
                // multiple report IDs refer to the same Windows tick folder.
                if (namedEntries.Add(name)) entries[name] = new(name, title);
            }
        }
        return entries.Values.ToArray();
    }
}

public sealed class ContentSource(JsonElement document)
{
    public JsonElement Document { get; } = document;
    public string Id => Document.GetProperty("id").GetString()!;
    public string Name => Document.TryGetProperty("name", out var name) && name.GetString()!.Length > 0
        ? name.GetString()! : Id;
    public string Version => Document.TryGetProperty("version", out var version) ? version.GetString()! : "";
    public bool IsPlayerMod => Document.GetProperty("origin").GetString() == "player-mod";
    public bool Used => Document.GetProperty("used").GetBoolean();
    public IReadOnlyList<string> TickedFor => Document.GetProperty("ticked_for").EnumerateArray()
        .Select(entry => entry.GetString()!).ToArray();

    internal bool OwnsCampaignEntry(string entryId) => entryId == Id ||
        entryId.StartsWith(Id + "~", StringComparison.Ordinal);

    public string Details
    {
        get
        {
            var lines = new List<string> { Used ? "Used by the game" : "Not used by the game" };
            lines.Add("Location: " + Document.GetProperty("location").GetString());
            lines.Add(TickedFor.Count == 0 ? "Ticked for: none" : "Ticked for: " + string.Join(", ", TickedFor));
            if (Document.TryGetProperty("counts_for_multiplayer", out var multiplayer))
                lines.Add("Counts for multiplayer: " + (multiplayer.GetBoolean() ? "yes" : "no"));
            var itemCount = 0;
            foreach (var kind in Document.GetProperty("adds").EnumerateObject())
            {
                foreach (var item in kind.Value.EnumerateArray())
                {
                    itemCount++;
                    var name = item.GetProperty("name").GetString()!;
                    var text = kind.Name + ": " + name;
                    if (kind.Name == "skins" && item.TryGetProperty("lod", out var lod))
                        text += " (LOD " + lod.GetInt32() + ")";
                    if (item.TryGetProperty("title", out var title)) text += " — " + title.GetString();
                    if (item.TryGetProperty("target", out var target)) text += " → " + target.GetString();
                    if (item.TryGetProperty("kind", out var itemKind)) text += " (" + itemKind.GetString() + ")";
                    if (item.TryGetProperty("used", out var used) && !used.GetBoolean()) text += " — NOT USED";
                    lines.Add(text);
                    if (kind.Name == "campaigns" && !OwnsCampaignEntry(name))
                        lines.Add("Report problem: campaign entry '" + name + "' does not belong to source '" +
                            Id + "' and is not offered as a gameplay entry.");
                }
            }
            if (itemCount == 0) lines.Add("Adds: none reported");
            lines.AddRange(Document.GetProperty("problems").EnumerateArray().Select(ContentReport.ProblemText));
            return string.Join("\n", lines);
        }
    }
}

/// <summary>Runs only the report command. The deadline also bounds injected or older runtimes.</summary>
public sealed class ContentReportReader
{
    private sealed class OutputTooLargeException : IOException;
    public const int MaxDocumentCharacters = 4 * 1024 * 1024;
    private readonly Func<ProcessStartInfo, CancellationToken, Task<ContentReportProcessResult>> runner;
    private readonly TimeSpan timeout;

    public ContentReportReader(
        Func<ProcessStartInfo, CancellationToken, Task<ContentReportProcessResult>>? runner = null,
        TimeSpan? timeout = null)
    {
        this.runner = runner ?? RunProcessAsync;
        this.timeout = timeout ?? TimeSpan.FromSeconds(5);
    }

    public async Task<ContentReportResult> ReadAsync(Func<ProcessStartInfo> command,
        Func<bool> gameIsRunning, CancellationToken cancellationToken = default)
    {
        using var deadline = CancellationTokenSource.CreateLinkedTokenSource(cancellationToken);
        deadline.CancelAfter(timeout);
        try
        {
            if (gameIsRunning()) return new(null, "Close the game to refresh the report.");
            var start = command();
            if (gameIsRunning()) return new(null, "Close the game to refresh the report.");
            deadline.Token.ThrowIfCancellationRequested();
            var result = await runner(start, deadline.Token).WaitAsync(deadline.Token).ConfigureAwait(false);
            if (result.ExitCode != 0) return new(null, "The report command failed (exit " + result.ExitCode + ").");
            if (result.Document.Length > MaxDocumentCharacters) return new(null, "The report is too large.");
            try { return new(ContentReport.Parse(result.Document), ""); }
            catch (InvalidDataException error) { return new(null, error.Message); }
        }
        catch (OperationCanceledException)
        {
            return new(null, cancellationToken.IsCancellationRequested ? "Refresh was cancelled." : "The report command timed out.");
        }
        catch (JsonException) { return new(null, "The report command returned malformed JSON."); }
        catch (OutputTooLargeException) { return new(null, "The report command output is too large."); }
        catch (Exception)
        {
            // OS errors and stderr can include absolute machine paths. Keep them out of the UI.
            return new(null, "The report command could not be read or started.");
        }
    }

    private static async Task<string> ReadBoundedAsync(StreamReader stream, CancellationToken token,
        Action stopProcess)
    {
        var result = new System.Text.StringBuilder();
        var buffer = new char[4096];
        int count;
        while ((count = await stream.ReadAsync(buffer.AsMemory(), token).ConfigureAwait(false)) > 0)
        {
            if (result.Length + count > MaxDocumentCharacters)
            {
                // Do not wait for a writer that can block on a pipe we stopped draining.
                stopProcess();
                throw new OutputTooLargeException();
            }
            result.Append(buffer, 0, count);
        }
        return result.ToString();
    }

    private static async Task<ContentReportProcessResult> RunProcessAsync(ProcessStartInfo start, CancellationToken token)
    {
        using var process = new Process { StartInfo = start };
        token.ThrowIfCancellationRequested();
        process.Start();
        void StopProcess()
        {
            try { if (!process.HasExited) process.Kill(entireProcessTree: true); }
            catch (InvalidOperationException) { }
            catch (System.ComponentModel.Win32Exception) { }
            catch (AggregateException) { }
        }
        using var cancellation = token.Register(StopProcess);
        try
        {
            var output = ReadBoundedAsync(process.StandardOutput, token, StopProcess);
            var errors = ReadBoundedAsync(process.StandardError, token, StopProcess);
            await Task.WhenAll(output, errors, process.WaitForExitAsync(token)).ConfigureAwait(false);
            return new(process.ExitCode, await output.ConfigureAwait(false));
        }
        finally
        {
            StopProcess();
        }
    }
}
