using System.Windows.Media.Media3D;

namespace CoreCriticalModStudio.Viewer;

/// <summary>
/// The up and forward axes used for the grid, light and starting camera. It never moves
/// geometry: callers supply points already in this frame, as <c>ViewFrame</c> does for mechs.
/// </summary>
public sealed class ViewBasis
{
    public static ViewBasis YUp { get; } = new(new Vector3D(0, 1, 0), new Vector3D(0, 0, -1));

    public Vector3D Up { get; }
    public Vector3D Forward { get; }
    public Vector3D Right { get; }

    public ViewBasis(Vector3D up, Vector3D forward)
    {
        double upLength = up.Length;
        double forwardLength = forward.Length;
        if (!double.IsFinite(upLength) || !double.IsFinite(forwardLength)
            || upLength == 0 || forwardLength == 0)
            throw new ArgumentException("View axes must be finite and non-zero.");
        Up = up / upLength;
        Forward = forward / forwardLength;
        if (Math.Abs(Vector3D.DotProduct(Up, Forward)) > 1e-6)
            throw new ArgumentException("View axes must be at right angles.");
        Right = Vector3D.CrossProduct(Forward, Up);
    }

    public Vector3D Direction(double right, double up, double forward) =>
        Right * right + Up * up + Forward * forward;
}
