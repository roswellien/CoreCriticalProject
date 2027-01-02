namespace CoreCriticalModStudio.Core;

/// <summary>
/// What the fitter's bones are called on screen. The fitter uses the same words in its messages;
/// they are in donor_data/joints/canonical-v1.json, and a check compares the two.
/// </summary>
internal static class BoneNames
{
    private static readonly Dictionary<string, string> Centre = new()
    {
        ["Pelvis"] = "hips", ["Torso_Twist"] = "lower torso", ["Torso_Pitch"] = "torso"
    };

    private static readonly Dictionary<string, string> Sided = new()
    {
        ["Upperarm"] = "upper arm", ["Forearm"] = "forearm", ["Hand"] = "hand",
        ["Thigh"] = "thigh", ["Calf"] = "calf", ["Foot0"] = "foot", ["Toe"] = "toes"
    };

    /// <summary>"Left calf" for Calf_Left. A bone without a plain name keeps its own.</summary>
    public static string Describe(string bone)
    {
        if (Centre.TryGetValue(bone, out string? name)) return Capitalise(name);
        foreach (string side in new[] { "Left", "Right" })
        {
            string ending = "_" + side;
            if (bone.EndsWith(ending, StringComparison.Ordinal)
                && Sided.TryGetValue(bone[..^ending.Length], out name))
                return $"{side} {name}";
        }
        return bone;
    }

    public static string Capitalise(string text) =>
        text.Length == 0 ? text : char.ToUpperInvariant(text[0]) + text[1..];
}
