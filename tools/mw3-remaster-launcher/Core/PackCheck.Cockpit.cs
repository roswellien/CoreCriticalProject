using System.IO;
using System.Text;
using System.Text.Json;

namespace MW3RemasterLauncher.Core;

// Install-time checks for a cockpit visual's marks file (contract 4, Cockpits).
public static partial class PackCheck
{
    // A marks file names at most 64 glass materials, 16 screens and 64 damage materials,
    // so a few KiB is plenty; the bound only stops the check from reading a huge file
    // into memory.
    private const long MaxCockpitMarksBytes = 65_536;

    internal static JsonDocument LoadCockpitMarksSchemaDocument()
    {
        using var stream = typeof(PackCheck).Assembly.GetManifestResourceStream(
            "MW3RemasterLauncher.Core.cockpit-marks-v1.schema.json") ??
            throw new FileNotFoundException("The launcher is missing its cockpit marks contract.");
        return JsonDocument.Parse(stream);
    }

    // The marked names are not matched against the mesh here: "mesh" and "materials" are
    // binary prepared-model files. The runtime matches them when it loads the cockpit.
    private static List<PackProblem> CockpitMarksProblems(string packFolder, JsonElement visual,
        int index, Dictionary<string, JsonElement> fileTable)
    {
        // visual-role-missing already reports an absent marks role.
        if (!visual.GetProperty("files").TryGetProperty("marks", out var marksElement))
            return new();
        var marksPath = marksElement.GetString()!;
        var path = Path.Combine(packFolder, marksPath);
        var where = $"visual {index}, {marksPath}";
        // An undeclared, unsafe or missing file is already reported under its own code.
        if (!fileTable.ContainsKey(marksPath) || !PathIsSafe(marksPath) || !File.Exists(path))
            return new();

        var limitMessage = $"reduce the marks file to at most {MaxCockpitMarksBytes} bytes";
        JsonDocument document;
        try
        {
            RefuseLinkedFiles(packFolder, marksPath, "marks file");
            if (new FileInfo(path).Length > MaxCockpitMarksBytes)
                throw new InvalidDataException(limitMessage);
            using var stream = File.OpenRead(path);
            // Read one byte past the limit, so a file that grows after the size check
            // still cannot make the check read more than the limit allows.
            var buffer = new byte[MaxCockpitMarksBytes + 1];
            int length = stream.ReadAtLeast(buffer, buffer.Length, throwOnEndOfStream: false);
            if (length > MaxCockpitMarksBytes)
                throw new InvalidDataException(limitMessage);
            var text = new UTF8Encoding(false, true).GetString(buffer, 0, length);
            document = JsonDocument.Parse(text, new JsonDocumentOptions { MaxDepth = 1024 });
            try { PackStorage.ValidateUniqueProperties(document.RootElement); }
            catch { document.Dispose(); throw; }
        }
        catch (Exception error) when (IsPackFault(error))
        {
            return new() { new("cockpit-marks-invalid",
                $"{where}: supply valid marks JSON ({error.Message})") };
        }
        using var marksLifetime = document;
        var marks = document.RootElement;

        using var schema = LoadCockpitMarksSchemaDocument();
        var violations = JsonSchemaSubset.FindViolations(marks, schema.RootElement);
        if (violations.Count > 0)
            return new() { new("cockpit-marks-invalid",
                $"{where}: fix the marks ({ViolationDetails(violations)})") };

        // JSON Schema cannot say "each slot number once", so check it here.
        if (marks.TryGetProperty("screens", out var screens))
        {
            var seenSlots = new HashSet<int>();
            foreach (var screen in screens.EnumerateArray())
            {
                int slot = screen.GetProperty("slot").GetInt32();
                if (!seenSlots.Add(slot))
                    return new() { new("cockpit-marks-invalid",
                        $"{where}: screen slot {slot} appears more than once") };
            }
        }
        // Damage materials: each once, and never also glass or a screen (a damage
        // batch is hidden at rest, so it cannot also be drawn as one of those).
        if (marks.TryGetProperty("damage", out var damage))
        {
            var glassOrScreen = new HashSet<string>(StringComparer.Ordinal);
            foreach (var glass in marks.GetProperty("glass").EnumerateArray())
                glassOrScreen.Add(glass.GetString()!);
            if (marks.TryGetProperty("screens", out var screenList))
                foreach (var screen in screenList.EnumerateArray())
                    glassOrScreen.Add(screen.GetProperty("material").GetString()!);
            var seenDamage = new HashSet<string>(StringComparer.Ordinal);
            foreach (var entry in damage.EnumerateArray())
            {
                var material = entry.GetProperty("material").GetString()!;
                if (!seenDamage.Add(material))
                    return new() { new("cockpit-marks-invalid",
                        $"{where}: damage material '{material}' appears more than once") };
                if (glassOrScreen.Contains(material))
                    return new() { new("cockpit-marks-invalid",
                        $"{where}: damage material '{material}' is also marked as glass or a screen") };
            }
        }
        return new();
    }
}
