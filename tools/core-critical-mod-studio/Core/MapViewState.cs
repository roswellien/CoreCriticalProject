using System.Text.Json.Nodes;

namespace CoreCriticalModStudio.Core;

/// <summary>The kinds of map view. Top looks straight down with north at the top.</summary>
public enum MapViewMode
{
    Top,
    Free,
    Isometric
}

/// <summary>
/// The map view stored in studio.json. Reading never throws, because a damaged view must not stop
/// a project from opening.
/// </summary>
public sealed record MapViewState(MapViewMode Mode, StudioCamera? Camera, double? Width)
{
    private const double MaxWidth = 100_000;

    public static MapViewState Parse(JsonObject? studio)
    {
        if (studio?["map_view"] is not JsonObject view)
            return new MapViewState(MapViewMode.Top, null, null);
        var savedMode = view["mode"] is JsonValue value && value.TryGetValue<string>(out var name)
            ? name switch
            {
                "top" => MapViewMode.Top,
                "free" => MapViewMode.Free,
                "isometric" => MapViewMode.Isometric,
                _ => (MapViewMode?)null
            }
            : null;
        // The camera belongs to a kind of view, so without that the map is fitted from the top.
        if (savedMode is not { } mode) return new MapViewState(MapViewMode.Top, null, null);
        var camera = view["camera"] is JsonObject saved ? StudioViewSettings.ReadCamera(saved) : null;
        double? width = view["width"] is JsonValue number && number.TryGetValue<double>(out var metres)
            && metres is > 0 and <= MaxWidth ? metres : null;
        // A camera without its width would open at an arbitrary zoom, so the map is fitted instead.
        if (mode != MapViewMode.Free && width is null) camera = null;
        return new MapViewState(mode, camera, width);
    }

    public JsonObject ToJson()
    {
        var view = new JsonObject
        {
            ["mode"] = Mode switch
            {
                MapViewMode.Free => "free",
                MapViewMode.Isometric => "isometric",
                _ => "top"
            }
        };
        if (Camera is not null)
        {
            view["camera"] = new JsonObject
            {
                ["position"] = ToArray(Camera.Position), ["look"] = ToArray(Camera.Look),
                ["up"] = ToArray(Camera.Up)
            };
        }
        if (Width is { } width) view["width"] = width;
        return view;
    }

    private static JsonArray ToArray(double[] values) =>
        new(values.Select(value => (JsonNode?)JsonValue.Create(value)).ToArray());
}
