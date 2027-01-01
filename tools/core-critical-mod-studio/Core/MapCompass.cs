namespace CoreCriticalModStudio.Core;

/// <summary>
/// Compass directions as the game's own compass shows them. North is +Z on some worlds and -Z on
/// others (<see cref="MapRecon.IsNorthPositiveZ"/>), so the same turn has another name there.
/// </summary>
public static class MapCompass
{
    private static readonly string[] Names = ["N", "NE", "E", "SE", "S", "SW", "W", "NW"];

    /// <summary>
    /// The heading in degrees of something turned by <paramref name="yawDegrees"/>. Without a turn
    /// a mech faces -Z, and a turn goes anticlockwise as seen from above.
    /// </summary>
    public static double Heading(double yawDegrees, bool isNorthPositiveZ)
    {
        double heading = ((isNorthPositiveZ ? 180 : 0) - yawDegrees) % 360;
        return heading < 0 ? heading + 360 : heading;
    }

    /// <summary>The nearest of the eight compass points, such as "NE".</summary>
    public static string PointFor(double yawDegrees, bool isNorthPositiveZ) =>
        Names[(int)Math.Round(Heading(yawDegrees, isNorthPositiveZ) / 45) % Names.Length];
}
