using System.Windows;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncher;

/// <summary>Every photo mode control, naming the keys the next game will use.</summary>
public partial class PhotoControlsWindow : Window
{
    public PhotoControlsWindow(PhotoKeyGuide keys)
    {
        InitializeComponent();
        PhotoModeKeyName.Text = keys.PhotoModeKey;
        ScreenshotKeyName.Text = keys.ScreenshotKey;
        KeyNote.Text = keys.Note;
        KeyNote.Visibility = keys.Note.Length > 0 ? Visibility.Visible : Visibility.Collapsed;

        // The keys below are fixed in the runtime's photo_mode_view.cpp.
        PhotoModeText.Text = $"""
            {keys.PhotoModeKey}: Enter or leave photo mode in Campaign, Instant Action or Training.
            Esc: Leave photo mode.
            C: Switch free / orbit camera.
            H: Toggle HUD and cockpit.
            F1: Toggle the key list and status.
            """;
        CameraText.Text = """
            W/A/S/D: Fly; W/S changes orbit radius. Q/E: Down/up.
            Mouse or arrows: Look. Z/X: Roll.
            PgUp/PgDn or wheel: Change FOV (10-120 degrees).
            Shift / Ctrl: Fast / slow. + / -: Change fly speed.
            R: Reset roll and entry FOV.
            Tab or ]: Next target. [: Previous target.
            """;
        ScreenshotText.Text = $"""
            {keys.ScreenshotKey}: Save a PNG during normal mission play or photo mode.
            Saved beneath the writable profile in screenshots/.
            The key list and status are left out of screenshots.
            """;
    }
}
