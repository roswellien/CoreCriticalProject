using System.Globalization;
using System.Text.RegularExpressions;

namespace CoreCriticalModStudio.Core;

public sealed record ConversionObjectTarget(int Lod, string Name);

/// <summary>Resolves converter contexts against known rows, without guessing unknown names.</summary>
public sealed record ConversionErrorTarget(string? Field, IReadOnlyList<ConversionObjectTarget> Objects)
{
    public bool IsAmbiguous => Objects.Select(item => item.Lod).Distinct().Count() > 1;
    public bool IsKnown => Field is not null || Objects.Count > 0;

    public static ConversionErrorTarget Resolve(string context, IReadOnlyList<string> lod0,
        IReadOnlyList<string> lod1)
    {
        if (MechProject.EditableFields.Contains(context)) return new(context, []);
        IReadOnlyList<string>[] names = [lod0, lod1];
        var qualified = Regex.Match(context, @"\ALOD ([01]), (.+)\z");
        if (context.StartsWith("LOD ", StringComparison.Ordinal) && !qualified.Success)
            return new(null, []);
        if (qualified.Success)
        {
            int lod = int.Parse(qualified.Groups[1].Value, CultureInfo.InvariantCulture);
            var label = qualified.Groups[2].Value;
            // First prefer the full known label: object names may contain the suffix markers.
            var name = MatchName(label, names[lod]);
            if (name is null && label.StartsWith("object ", StringComparison.Ordinal))
                name = MatchName(label[7..], names[lod]);
            return new(null, name is null ? [] : [new(lod, name)]);
        }
        var matches = new List<ConversionObjectTarget>();
        for (int lod = 0; lod < names.Length; lod++)
        {
            var name = MatchName(context, names[lod]);
            if (name is not null) matches.Add(new(lod, name));
        }
        return new(null, matches);
    }

    private static string? MatchName(string context, IReadOnlyList<string> names)
    {
        if (names.Contains(context)) return context;
        // Longest known name wins when names overlap; arbitrary trailing text never matches.
        foreach (var name in names.OrderByDescending(name => name.Length))
        {
            if (!context.StartsWith(name, StringComparison.Ordinal)) continue;
            var suffix = context[name.Length..];
            if (Regex.IsMatch(suffix,
                @"\A(?:, (?:material .+|corner [0-9]+|primitive [0-9]+))+\z")) return name;
        }
        return null;
    }
}

/// <summary>Validates all pending editor values before any project field is changed.</summary>
public sealed record ConversionEditorValues(string Model, string MotionDonor,
    double TargetHeight, double DonorHeight)
{
    public static ConversionEditorValues Parse(string model, string motionDonor,
        string targetHeight, string donorHeight)
    {
        ValidateIdentifier("model", model);
        ValidateIdentifier("motion_donor", motionDonor);
        var target = ParseHeight("target_height", targetHeight);
        var donor = ParseHeight("donor_height", donorHeight);
        if (target / donor is < 0.5 or > 2)
            throw new BridgeException("target_height", "Must be 0.5–2 times donor standing height.");
        return new(model, motionDonor, target, donor);
    }

    public void Apply(MechProject project)
    {
        project.SetModel(Model);
        project.SetMotionDonor(MotionDonor);
        project.SetTargetHeight(TargetHeight);
        project.SetDonorHeight(DonorHeight);
    }

    private static void ValidateIdentifier(string field, string value)
    {
        if (!Regex.IsMatch(value, @"\A[a-z][a-z0-9_]{0,14}\z"))
            throw new BridgeException(field, "Use 1–15 lowercase letters, digits or underscores, starting with a letter.");
    }

    private static double ParseHeight(string field, string text)
    {
        if (text != text.Trim() || !double.TryParse(text, NumberStyles.Float,
                CultureInfo.InvariantCulture, out var value) || !double.IsFinite(value) || value <= 0)
            throw new BridgeException(field, "Enter a positive finite number using a decimal point.");
        return value;
    }
}
