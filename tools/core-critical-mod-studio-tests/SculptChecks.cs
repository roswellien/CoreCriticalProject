using System.Numerics;
using System.Text.Json.Nodes;
using CoreCriticalModStudio.Core;

internal static class SculptChecks
{
    private const int Side = 21;
    private const float Spacing = 10;

    private static void Require(bool condition, string message)
    {
        if (!condition) throw new Exception(message);
    }

    /// <summary>A flat 200 m square at a height of 10 m, with a point every 10 m.</summary>
    private static MapTerrain Flat(params int[] locked)
    {
        var vertices = new List<Vector3>();
        var triangles = new List<int>();
        for (int row = 0; row < Side; row++)
        {
            for (int column = 0; column < Side; column++)
            {
                vertices.Add(new Vector3(column * Spacing, 10, row * Spacing));
                if (row == Side - 1 || column == Side - 1) continue;
                int corner = row * Side + column;
                triangles.AddRange([corner, corner + 1, corner + Side]);
                triangles.AddRange([corner + 1, corner + Side + 1, corner + Side]);
            }
        }
        int count = triangles.Count / 3;
        return new MapTerrain(new MapMesh([.. vertices], [.. triangles]), new string?[count],
            new Vector2[]?[count], locked.ToHashSet(), new MapArea(0, 200, 0, 200),
            vertices.Select(vertex => (vertex.X + 0.0312, (double)vertex.Z)).ToArray());
    }

    private static int At(int column, int row) => row * Side + column;

    private static readonly int Middle = At(10, 10);
    private static readonly Vector3 Start = new(100, 10, 100);

    private static SculptGround Paint(BrushSettings settings, double seconds = 1, int events = 60,
        SculptGround? ground = null, Vector3? start = null)
    {
        ground ??= new SculptGround(Flat());
        var stroke = new BrushStroke(ground, settings, start ?? Start);
        for (int move = 0; move < events; move++)
            stroke.MoveTo(new Vector2(100, 100), seconds / events);
        stroke.Finish();
        return ground;
    }

    public static void RunBrushes()
    {
        var raised = Paint(new BrushSettings(BrushMode.Raise, 30, 20));
        Require(Math.Abs(raised.Height(Middle) - 30) < 0.5, "Raise doesn't move by its strength.");
        Require(raised.Height(At(13, 10)) == 10 && raised.Height(At(0, 0)) == 10,
            "A point at or outside the radius moved.");
        Require(raised.Height(At(11, 10)) is > 10 and < 30, "A brush has no falloff.");
        var lowered = Paint(new BrushSettings(BrushMode.Lower, 30, 20));
        Require(Math.Abs(lowered.Height(Middle) + 10) < 0.5, "Lower doesn't mirror Raise.");

        // Other speeds of events give the same hill.
        foreach (int events in new[] { 30, 120, 250 })
        {
            var other = Paint(new BrushSettings(BrushMode.Raise, 30, 20), events: events);
            for (int point = 0; point < other.Count; point++)
                Require(Math.Abs(other.Height(point) - raised.Height(point)) <= 0.35,
                    $"{events} mouse events in a second give another hill.");
        }

        var levelled = Paint(new BrushSettings(BrushMode.Flatten, 30, 50), 3, ground: raised,
            start: new Vector3(100, 15, 100));
        Require(Math.Abs(levelled.Height(Middle) - 15) < 0.2, "Flatten missed its start height.");

        var spike = new SculptGround(Flat());
        spike.SetHeight(Middle, 50);
        Paint(new BrushSettings(BrushMode.Smooth, 30, 20), ground: spike);
        Require(spike.Height(Middle) is < 45 and > 10 && spike.Height(At(11, 10)) > 10,
            "Smooth didn't spread a spike over its neighbours.");

        Paint(new BrushSettings(BrushMode.Restore, 300, 50), 5, 300, spike);
        Require(Math.Abs(spike.Height(Middle) - 10) < 0.01 && !spike.IsChanged(Middle),
            "Restore didn't bring the original height back.");

        var noise = new BrushSettings(BrushMode.Noise, 60, 20, NoiseSize: 25, Seed: 7);
        var first = Paint(noise).ToJson(null).ToJsonString();
        Require(first == Paint(noise).ToJson(null).ToJsonString()
            && first != Paint(noise with { Seed = 8 }).ToJson(null).ToJsonString(),
            "Noise isn't the same for the same seed.");
        var bumps = Paint(noise);
        Require(Enumerable.Range(0, bumps.Count).Any(point => bumps.Height(point) > 11)
            && Enumerable.Range(0, bumps.Count).Any(point => bumps.Height(point) < 9),
            "Noise only goes one way.");

        var limited = new SculptGround(Flat());
        limited.SetHeight(Middle, 1999);
        Paint(new BrushSettings(BrushMode.Raise, 30, 50), 2, ground: limited);
        Require(limited.Height(Middle) == BrushStroke.MostHeight, "Raise went past the limit.");

        var locked = Paint(new BrushSettings(BrushMode.Raise, 30, 20),
            ground: new SculptGround(Flat(Middle)));
        Require(locked.Height(Middle) == 10 && locked.Height(At(11, 10)) > 10,
            "A locked point moved, or stopped its neighbours.");

        // One late event after a pause counts as a tenth of a second, not as the whole pause.
        var paused = Paint(new BrushSettings(BrushMode.Raise, 30, 20), seconds: 60, events: 1);
        Require(paused.Height(Middle) < 12.5, "A pause made one huge dent.");

        foreach (var falloff in Enum.GetValues<BrushFalloff>())
            Require(BrushStroke.Weight(falloff, 0) == 1 && BrushStroke.Weight(falloff, 1) == 0
                && BrushStroke.Weight(falloff, 0.3) > BrushStroke.Weight(falloff, 0.6),
                $"The {falloff} falloff doesn't fall from 1 to 0.");
    }

    public static void RunSaving()
    {
        var ground = Paint(new BrushSettings(BrushMode.Raise, 15, 20));
        var saved = ground.ToJson(null);
        Require(saved.Count == ground.ChangedCount && saved.ContainsKey("100.0312,100"),
            "A height isn't saved under the exact place of its point.");

        // Another tool's keys: near enough, unknown places and a broken one.
        saved["500,500"] = 20;
        saved["here"] = 3;
        saved["0.1,0.0"] = 12.3;
        var reopened = new SculptGround(Flat());
        reopened.Load(saved);
        Require(reopened.Height(Middle) == ground.Height(Middle)
            && Math.Abs(reopened.Height(0) - 12.3) < 0.001
            && reopened.UnknownKeys.SequenceEqual(["500,500", "here"]),
            "Saved heights weren't read, or an unknown one wasn't named.");
        var again = reopened.ToJson(saved);
        Require(again["500,500"]!.GetValue<int>() == 20 && again.ContainsKey("here")
            && again.ContainsKey("0.0312,0") && !again.ContainsKey("0.1,0.0"),
            "Saving lost a key that this ground doesn't know, or kept two for one point.");

        reopened.Load(null);
        Require(reopened.ChangedCount == 0 && reopened.ToJson(null).Count == 0
            && reopened.UnknownKeys.Count == 0, "Loading nothing didn't restore the ground.");
        Require(reopened.PointsOf("100.0312,100").SequenceEqual([Middle])
            && reopened.PointsOf("x").Count == 0, "A refused key can't be found on the map.");
    }
}
