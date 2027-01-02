using System.IO;
using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>Legacy projects are active; only explicit versioned metadata admits a pending mech.</summary>
public enum DonorProjectState
{
    Active,
    Pending
}

internal static class DonorProjectStateReader
{
    public static DonorProjectState Read(JsonObject studio)
    {
        if (studio.ContainsKey("version") && (studio["version"] is not JsonValue declaredVersion
            || !declaredVersion.TryGetValue<int>(out int declaredNumber) || declaredNumber != 1))
            throw new InvalidDataException("Unsupported studio.json version; expected version 1.");
        if (!studio.ContainsKey("state")) return DonorProjectState.Active;
        if (studio["version"] is not JsonValue version || !version.TryGetValue<int>(out var number)
            || number != 1 || studio["type"] is not JsonValue type
            || !type.TryGetValue<string>(out var kind) || kind != "mech"
            || studio["state"] is not JsonValue state || !state.TryGetValue<string>(out var name))
            throw new InvalidDataException("studio.json requires version 1 and a recognized mech state.");
        return name switch
        {
            "active" => DonorProjectState.Active,
            "pending" => DonorProjectState.Pending,
            _ => throw new InvalidDataException("Unknown studio.json mech state.")
        };
    }
}
