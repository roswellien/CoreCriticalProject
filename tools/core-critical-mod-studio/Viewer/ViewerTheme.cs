using System.Windows;
using System.Windows.Media;

namespace CoreCriticalModStudio.Viewer;

/// <summary>What the 3D views take from the theme of the window.</summary>
internal static class ViewerTheme
{
    // The theme's ColorGroundLight, for a view without the theme, as in some checks.
    private static readonly Color Fallback = Color.FromRgb(0x1B, 0x1F, 0x1F);

    /// <summary>
    /// The colour behind the map or the mech. It is neutral, because a colour like water's makes
    /// a hole in the ground look like a part of the map.
    /// </summary>
    public static Color Background =>
        Application.Current?.TryFindResource("ColorGroundLight") is Color colour
            ? colour : Fallback;
}
