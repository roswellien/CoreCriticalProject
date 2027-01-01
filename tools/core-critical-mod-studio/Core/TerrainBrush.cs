using System.Numerics;

namespace CoreCriticalModStudio.Core;

public enum BrushMode { Raise, Lower, Flatten, Smooth, Noise, Restore }

/// <summary>How a brush gets weaker from its middle to its edge.</summary>
public enum BrushFalloff { Smooth, Linear, Sharp }

/// <param name="Strength">Metres per second for Raise, Lower and Noise. The others move towards
/// their height, and get nearer to it in each second with a greater strength.</param>
/// <param name="NoiseSize">The size of one bump, in metres.</param>
public sealed record BrushSettings(BrushMode Mode, double Radius, double Strength,
    BrushFalloff Falloff = BrushFalloff.Smooth, double NoiseSize = 40, int Seed = 1)
{
    public const double LeastRadius = 5;
    public const double MostRadius = 300;
    public const double LeastStrength = 1;
    public const double MostStrength = 50;
}

/// <summary>
/// One stroke of a brush over the ground, from pressing the button to letting it go. It works in
/// fixed steps of time, so the number of mouse events doesn't change what a stroke does.
/// </summary>
public sealed class BrushStroke
{
    public const double LeastHeight = -500;
    public const double MostHeight = 2000;

    private const double StepSeconds = 1.0 / 120;

    // A window that was busy for a while must not make one huge dent when it comes back.
    private const double MostSecondsPerMove = 0.1;

    private readonly SculptGround ground;
    private readonly BrushSettings settings;
    private readonly HashSet<int> touched = [];
    private readonly double startHeight;
    private Vector2 position;
    private double unusedSeconds;

    public BrushStroke(SculptGround ground, BrushSettings settings, Vector3 start)
    {
        this.ground = ground;
        this.settings = settings;
        startHeight = start.Y;
        position = new Vector2(start.X, start.Z);
    }

    /// <summary>The ground points this stroke has moved so far.</summary>
    public IReadOnlyCollection<int> Touched => touched;

    /// <summary>
    /// Moves the brush to a place and paints for the time it took. Gives the points that moved.
    /// </summary>
    public IReadOnlyCollection<int> MoveTo(Vector2 next, double seconds)
    {
        unusedSeconds += Math.Clamp(seconds, 0, MostSecondsPerMove);
        int steps = (int)(unusedSeconds / StepSeconds);
        unusedSeconds -= steps * StepSeconds;
        var from = position;
        var moved = new HashSet<int>();
        for (int step = 1; step <= steps; step++)
        {
            // Spread along the way, so a fast mouse leaves a line and not separate dots.
            position = Vector2.Lerp(from, next, (float)step / steps);
            PaintOnce(moved);
        }
        touched.UnionWith(moved);
        return moved;
    }

    /// <summary>Ends the stroke, and rounds the heights it changed as a project stores them.</summary>
    public IReadOnlyCollection<int> Finish()
    {
        foreach (int point in touched) ground.SetHeight(point, SculptGround.Rounded(ground.Height(point)));
        return touched;
    }

    private void PaintOnce(HashSet<int> moved)
    {
        var changes = new List<(int Point, double Height)>();
        foreach (int point in ground.PointsWithin(position, settings.Radius))
        {
            if (ground.IsLocked(point)) continue;
            var place = ground.Place(point);
            double distance = Vector2.Distance(place, position);
            double weight = Weight(settings.Falloff, distance / settings.Radius);
            double height = ground.Height(point);
            double next = Math.Clamp(
                NextHeight(point, place, height, weight), LeastHeight, MostHeight);
            if (next != height) changes.Add((point, next));
        }
        // Written together, so Smooth reads the neighbours as they were before this step.
        foreach (var (point, height) in changes)
        {
            ground.SetHeight(point, height);
            moved.Add(point);
        }
    }

    private double NextHeight(int point, Vector2 place, double height, double weight)
    {
        double metres = settings.Strength * weight * StepSeconds;
        // The share of the way to a target height that one step covers.
        double share = 1 - Math.Exp(-metres / 5);
        return settings.Mode switch
        {
            BrushMode.Raise => height + metres,
            BrushMode.Lower => height - metres,
            BrushMode.Flatten => height + (startHeight - height) * share,
            BrushMode.Smooth => height + (ground.NeighbourAverage(point) - height) * share,
            BrushMode.Noise => height
                + metres * ValueNoise.At(place / (float)settings.NoiseSize, settings.Seed),
            BrushMode.Restore => height + (ground.StockHeight(point) - height) * share,
            _ => height
        };
    }

    /// <summary>1 in the middle of the brush and 0 at its edge.</summary>
    public static double Weight(BrushFalloff falloff, double fraction)
    {
        double left = 1 - Math.Clamp(fraction, 0, 1);
        return falloff switch
        {
            BrushFalloff.Linear => left,
            BrushFalloff.Sharp => left * left,
            _ => left * left * (3 - 2 * left)
        };
    }
}

/// <summary>Random bumps between -1 and 1 that are the same for the same place and seed.</summary>
public static class ValueNoise
{
    public static double At(Vector2 place, int seed)
    {
        int column = (int)MathF.Floor(place.X), row = (int)MathF.Floor(place.Y);
        double acrossX = Ease(place.X - column), acrossZ = Ease(place.Y - row);
        double north = Mix(Corner(column, row, seed), Corner(column + 1, row, seed), acrossX);
        double south = Mix(Corner(column, row + 1, seed), Corner(column + 1, row + 1, seed), acrossX);
        return Mix(north, south, acrossZ);
    }

    private static double Ease(double value) => value * value * (3 - 2 * value);

    private static double Mix(double from, double to, double share) => from + (to - from) * share;

    // Mixes the bits of the three numbers, so that neighbouring corners have unrelated values.
    private static double Corner(int column, int row, int seed)
    {
        uint bits = unchecked(
            (uint)column * 374761393u + (uint)row * 668265263u + (uint)seed * 2246822519u);
        bits = unchecked((bits ^ (bits >> 13)) * 1274126177u);
        bits ^= bits >> 16;
        return bits / (double)uint.MaxValue * 2 - 1;
    }
}
