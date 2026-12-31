using System.ComponentModel;
using System.Windows.Media.Imaging;
using MW3RemasterLauncher.Core;

namespace MW3RemasterLauncher;

/// <summary>One preview on the Photo Mode page. Its picture arrives later.</summary>
public sealed class PhotoTile(PhotoEntry photo) : INotifyPropertyChanged
{
    public event PropertyChangedEventHandler? PropertyChanged;

    public PhotoEntry Photo { get; } = photo;
    public string SavedText { get; } = photo.SavedUtc.ToLocalTime().ToString("g");
    public string Description => "Photo saved " + SavedText;
    public BitmapSource? Preview { get; private set; }
    public bool IsLoaded { get; private set; }
    public bool IsUnreadable => IsLoaded && Preview == null;

    /// <param name="preview">Null when the file can't be shown.</param>
    public void SetPreview(BitmapSource? preview)
    {
        Preview = preview;
        IsLoaded = true;
        // An empty name tells WPF to read every property again.
        PropertyChanged?.Invoke(this, new PropertyChangedEventArgs(""));
    }
}
